//! The window's own OLE drop target. It receives links from a browser, files
//! from Explorer and text from an editor, copies the bytes of the formats that
//! dwso knows, and posts them to the window. It reads no file and parses no
//! URL: that happens in the engine, so the source of a drag is held up only for
//! as long as its own data takes to copy.
//!
//! OLE calls the target on the window's thread, from inside the message loop
//! that runs while the user drags. So nothing here may block for long or
//! panic: a panic in an `extern "system"` function aborts the process.

use crate::ui::url_source::Captured;
use anyhow::{Context, Result};
use egui::Pos2;
use std::cell::Cell;
use std::ffi::c_void;
use std::path::PathBuf;
use std::rc::Rc;
use windows::Win32::Foundation::{HGLOBAL, HWND, POINT, POINTL};
use windows::Win32::Graphics::Gdi::ScreenToClient;
use windows::Win32::System::Com::{
    CoTaskMemFree, DATADIR_GET, FORMATETC, IDataObject, STGMEDIUM, STREAM_SEEK_SET, TYMED_HGLOBAL,
    TYMED_ISTREAM,
};
use windows::Win32::System::DataExchange::RegisterClipboardFormatW;
use windows::Win32::System::Memory::{GlobalLock, GlobalSize, GlobalUnlock};
use windows::Win32::System::Ole::{
    DROPEFFECT, DROPEFFECT_COPY, DROPEFFECT_LINK, DROPEFFECT_NONE, IDropTarget, IDropTarget_Impl,
    RegisterDragDrop, ReleaseStgMedium, RevokeDragDrop,
};
use windows::Win32::System::SystemServices::MODIFIERKEYS_FLAGS;
use windows::core::{implement, w};
use winit::raw_window_handle::{HasWindowHandle, RawWindowHandle};
use winit::window::Window;

/// The most that is read from one format. A larger one is counted and left out.
const MAX_BYTES: usize = 1024 * 1024;

/// The most paths that one drop hands over; the rest is counted.
const MAX_PATHS: usize = 64;

/// The most formats that are read from a data object's list, against a source
/// that never ends it.
const MAX_FORMATS: usize = 512;

/// A stream is read in pieces of this size, and in at most
/// `MAX_STREAM_READS` calls, so that a stream that gives a few bytes per call
/// cannot hold the window.
const STREAM_PIECE: usize = 64 * 1024;
const MAX_STREAM_READS: usize = 1024;

const CF_UNICODETEXT: u16 = 13;
const CF_HDROP: u16 = 15;

/// What the target tells the window.
#[derive(Debug, Clone, PartialEq)]
pub enum DragEvent {
    /// The pointer is over the window, at this position.
    Over(Pos2),
    /// The drag ended without a drop, or can no longer be dropped.
    Leave,
    Drop {
        pos: Pos2,
        data: Captured,
    },
}

/// What the target takes from the window and gives to it.
pub struct DropHooks {
    /// False while a dialog is open: then nothing is accepted.
    pub accepts: Rc<Cell<bool>>,
    /// Screen pixels to egui points.
    pub to_points: Box<dyn Fn(i32, i32) -> Pos2>,
    pub post: Box<dyn Fn(DragEvent)>,
}

/// The ids of the registered clipboard formats that dwso reads. Zero means
/// that the system refused to register the name, so the format is never found.
struct FormatIds {
    url_w: u16,
    moz_url: u16,
    url_a: u16,
}

impl FormatIds {
    fn register() -> Self {
        // SAFETY: the names are valid, NUL-terminated wide strings.
        unsafe {
            Self {
                url_w: RegisterClipboardFormatW(w!("UniformResourceLocatorW")) as u16,
                moz_url: RegisterClipboardFormatW(w!("text/x-moz-url")) as u16,
                url_a: RegisterClipboardFormatW(w!("UniformResourceLocator")) as u16,
            }
        }
    }

    /// The formats that a drop reads, in the order that the URL is taken from.
    fn wanted(&self) -> [u16; 5] {
        [
            self.url_w,
            self.moz_url,
            CF_HDROP,
            CF_UNICODETEXT,
            self.url_a,
        ]
    }
}

/// One entry of a data object's list of formats.
#[derive(Clone, Copy)]
struct Offered {
    format: u16,
    aspect: u32,
    index: i32,
    /// The media that the source offers and dwso reads.
    tymed: u32,
}

const READ_MEDIA: u32 = TYMED_HGLOBAL.0 as u32 | TYMED_ISTREAM.0 as u32;

/// The formats of the data object that dwso could read, as it lists them.
fn offered(data: &IDataObject) -> Vec<Offered> {
    // SAFETY: plain COM calls on a live object; the buffers are ours.
    unsafe {
        let Ok(list) = data.EnumFormatEtc(DATADIR_GET.0 as u32) else {
            return Vec::new();
        };
        let mut out = Vec::new();
        for _ in 0..MAX_FORMATS {
            let mut item = [Default::default()];
            let mut fetched = 0u32;
            // S_OK for an item; S_FALSE at the end, which is not an error value.
            if list.Next(&mut item, Some(&mut fetched)).0 != 0 || fetched != 1 {
                break;
            }
            let item = item[0];
            if !item.ptd.is_null() {
                CoTaskMemFree(Some(item.ptd as *const c_void));
            }
            if item.tymed & READ_MEDIA != 0 {
                out.push(Offered {
                    format: item.cfFormat,
                    aspect: item.dwAspect,
                    index: item.lindex,
                    tymed: item.tymed & READ_MEDIA,
                });
            }
        }
        out
    }
}

/// A medium that is released whichever way it is left.
struct Medium(STGMEDIUM);

impl Drop for Medium {
    fn drop(&mut self) {
        // SAFETY: the medium came from a successful `GetData`, and nothing
        // else releases it.
        unsafe { ReleaseStgMedium(&mut self.0) };
    }
}

/// At most `MAX_BYTES` of a medium, and whether there is more after them. The
/// size of a global block is only an upper bound for the data in it.
fn read_medium(medium: &Medium) -> Option<(Vec<u8>, bool)> {
    // SAFETY: the union member that is read is the one that `tymed` names; a
    // global block is locked while it is read, and no more than its size is
    // read.
    unsafe {
        if medium.0.tymed == TYMED_HGLOBAL.0 as u32 {
            let handle: HGLOBAL = medium.0.u.hGlobal;
            let size = GlobalSize(handle);
            let pointer = GlobalLock(handle);
            if pointer.is_null() {
                return None;
            }
            let bytes =
                std::slice::from_raw_parts(pointer as *const u8, size.min(MAX_BYTES)).to_vec();
            let _ = GlobalUnlock(handle);
            Some((bytes, size > MAX_BYTES))
        } else if medium.0.tymed == TYMED_ISTREAM.0 as u32 {
            let stream = (*medium.0.u.pstm).as_ref()?;
            // A source may hand over a stream that is not at its start.
            stream.Seek(0, STREAM_SEEK_SET, None).ok()?;
            let mut bytes = Vec::new();
            let mut finished = false;
            for _ in 0..MAX_STREAM_READS {
                if bytes.len() > MAX_BYTES {
                    finished = true;
                    break;
                }
                let start = bytes.len();
                bytes.resize(start + STREAM_PIECE, 0);
                let mut got = 0u32;
                let result = stream.Read(
                    bytes[start..].as_mut_ptr() as *mut c_void,
                    STREAM_PIECE as u32,
                    Some(&mut got),
                );
                bytes.truncate(start + (got as usize).min(STREAM_PIECE));
                if result.is_err() {
                    return None;
                }
                if got == 0 {
                    finished = true;
                    break;
                }
            }
            if !finished {
                return None;
            }
            let more = bytes.len() > MAX_BYTES;
            bytes.truncate(MAX_BYTES);
            Some((bytes, more))
        } else {
            // Another medium (a bitmap, a storage): nothing here reads it.
            None
        }
    }
}

/// The text of a format: its bytes up to the first NUL. Without a NUL, the
/// whole of it, unless more follows than was read.
fn text_of(bytes: &[u8], more: bool, wide: bool) -> Option<Vec<u8>> {
    let end = if wide {
        bytes
            .as_chunks::<2>()
            .0
            .iter()
            .position(|unit| unit == &[0, 0])
            .map(|unit| unit * 2)
    } else {
        bytes.iter().position(|&byte| byte == 0)
    };
    match end {
        Some(end) => Some(bytes[..end].to_vec()),
        None if more => None,
        None if wide => Some(bytes[..bytes.len() & !1].to_vec()),
        None => Some(bytes.to_vec()),
    }
}

/// The paths of a `CF_HDROP` block: a header with the offset of the list and
/// a flag for wide text, then names ending in a NUL, and a last empty one.
fn paths_of(bytes: &[u8]) -> Vec<PathBuf> {
    let word = |at: usize| {
        bytes
            .get(at..at + 4)
            .map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
    };
    let (Some(start), Some(wide)) = (word(0), word(16)) else {
        return Vec::new();
    };
    let Some(body) = bytes.get(start as usize..) else {
        return Vec::new();
    };
    let mut paths = Vec::new();
    if wide != 0 {
        use std::os::windows::ffi::OsStringExt;
        let units: Vec<u16> = body
            .as_chunks::<2>()
            .0
            .iter()
            .map(|pair| u16::from_le_bytes(*pair))
            .collect();
        for name in units.split(|&unit| unit == 0) {
            if name.is_empty() {
                break;
            }
            paths.push(PathBuf::from(std::ffi::OsString::from_wide(name)));
        }
    } else {
        for name in body.split(|&byte| byte == 0) {
            if name.is_empty() {
                break;
            }
            paths.push(PathBuf::from(String::from_utf8_lossy(name).into_owned()));
        }
    }
    paths
}

/// Copies what the data object offers in the formats that dwso reads. A format
/// that cannot be fetched or read is left out, and the next one is tried; a
/// format above the limit is counted.
fn capture(data: &IDataObject, ids: &FormatIds, offers: &[Offered]) -> Captured {
    let mut captured = Captured::default();
    for format in ids.wanted() {
        if format == 0 {
            continue;
        }
        let Some(offer) = offers.iter().find(|offer| offer.format == format) else {
            continue;
        };
        let request = FORMATETC {
            cfFormat: offer.format,
            ptd: std::ptr::null_mut(),
            dwAspect: offer.aspect,
            lindex: offer.index,
            tymed: offer.tymed,
        };
        // SAFETY: `request` is valid for the call.
        let Ok(medium) = (unsafe { data.GetData(&request) }) else {
            continue;
        };
        let medium = Medium(medium);
        let Some((bytes, more)) = read_medium(&medium) else {
            continue;
        };
        if format == CF_HDROP {
            if more {
                captured.too_large += 1;
                continue;
            }
            let mut paths = paths_of(&bytes);
            captured.skipped_paths += paths.len().saturating_sub(MAX_PATHS);
            paths.truncate(MAX_PATHS);
            captured.paths = paths;
            continue;
        }
        let wide = format != ids.url_a;
        match text_of(&bytes, more, wide) {
            None => captured.too_large += 1,
            Some(text) if text.is_empty() => {}
            Some(text) => {
                let slot = if format == ids.url_w {
                    &mut captured.url_w
                } else if format == ids.moz_url {
                    &mut captured.moz_url
                } else if format == CF_UNICODETEXT {
                    &mut captured.text_w
                } else {
                    &mut captured.url_a
                };
                *slot = Some(text);
            }
        }
    }
    captured
}

/// Never a move: the source may delete the original after one.
fn effect_for(allowed: DROPEFFECT) -> DROPEFFECT {
    if allowed.0 & DROPEFFECT_COPY.0 != 0 {
        DROPEFFECT_COPY
    } else if allowed.0 & DROPEFFECT_LINK.0 != 0 {
        DROPEFFECT_LINK
    } else {
        DROPEFFECT_NONE
    }
}

#[implement(IDropTarget)]
struct Target {
    hooks: DropHooks,
    ids: FormatIds,
    /// The drag in progress offers a format that is read. Decided in
    /// `DragEnter` from the list of formats alone, without fetching data.
    supported: Cell<bool>,
    /// The last position that was posted.
    last: Cell<Option<Pos2>>,
    /// `Over` was posted and `Leave` was not.
    shown: Cell<bool>,
}

impl Target {
    fn effect(&self, allowed: DROPEFFECT) -> DROPEFFECT {
        if self.hooks.accepts.get() && self.supported.get() {
            effect_for(allowed)
        } else {
            DROPEFFECT_NONE
        }
    }

    fn leave(&self) {
        self.last.set(None);
        if self.shown.replace(false) {
            (self.hooks.post)(DragEvent::Leave);
        }
    }

    /// The effect for the pointer at `pt`; posts the position when it changed.
    fn over(&self, pt: &POINTL, allowed: DROPEFFECT) -> DROPEFFECT {
        let effect = self.effect(allowed);
        if effect == DROPEFFECT_NONE {
            self.leave();
            return effect;
        }
        let pos = (self.hooks.to_points)(pt.x, pt.y);
        if !self.shown.get() || self.last.get() != Some(pos) {
            self.last.set(Some(pos));
            self.shown.set(true);
            (self.hooks.post)(DragEvent::Over(pos));
        }
        effect
    }

    fn knows_a_format(&self, offers: &[Offered]) -> bool {
        let wanted = self.ids.wanted();
        offers
            .iter()
            .any(|offer| offer.format != 0 && wanted.contains(&offer.format))
    }
}

/// What the caller allows, from the in/out parameter of a call.
fn allowed_by(effect: *mut DROPEFFECT) -> DROPEFFECT {
    // SAFETY: OLE passes a pointer to a value, or null.
    unsafe { effect.as_ref() }
        .copied()
        .unwrap_or(DROPEFFECT_NONE)
}

fn answer(effect: *mut DROPEFFECT, value: DROPEFFECT) {
    // SAFETY: as in `allowed_by`.
    if let Some(effect) = unsafe { effect.as_mut() } {
        *effect = value;
    }
}

impl IDropTarget_Impl for Target_Impl {
    fn DragEnter(
        &self,
        pdataobj: windows::core::Ref<IDataObject>,
        _grfkeystate: MODIFIERKEYS_FLAGS,
        pt: &POINTL,
        pdweffect: *mut DROPEFFECT,
    ) -> windows::core::Result<()> {
        // A drag that was never ended by the previous source.
        self.leave();
        let known = pdataobj
            .as_ref()
            .is_some_and(|data| self.knows_a_format(&offered(data)));
        self.supported.set(known);
        let effect = self.over(pt, allowed_by(pdweffect));
        answer(pdweffect, effect);
        Ok(())
    }

    fn DragOver(
        &self,
        _grfkeystate: MODIFIERKEYS_FLAGS,
        pt: &POINTL,
        pdweffect: *mut DROPEFFECT,
    ) -> windows::core::Result<()> {
        let effect = self.over(pt, allowed_by(pdweffect));
        answer(pdweffect, effect);
        Ok(())
    }

    fn DragLeave(&self) -> windows::core::Result<()> {
        self.supported.set(false);
        self.leave();
        Ok(())
    }

    fn Drop(
        &self,
        pdataobj: windows::core::Ref<IDataObject>,
        _grfkeystate: MODIFIERKEYS_FLAGS,
        pt: &POINTL,
        pdweffect: *mut DROPEFFECT,
    ) -> windows::core::Result<()> {
        let data = pdataobj.as_ref();
        // The list at the time of the drop is the one that counts.
        let offers = data.map(offered).unwrap_or_default();
        self.supported.set(self.knows_a_format(&offers));
        let effect = self.effect(allowed_by(pdweffect));
        self.supported.set(false);
        let Some(data) = data.filter(|_| effect != DROPEFFECT_NONE) else {
            self.leave();
            answer(pdweffect, DROPEFFECT_NONE);
            return Ok(());
        };
        let captured = capture(data, &self.ids, &offers);
        tracing::debug!(
            url_w = captured.url_w.is_some(),
            moz_url = captured.moz_url.is_some(),
            text_w = captured.text_w.is_some(),
            url_a = captured.url_a.is_some(),
            paths = captured.paths.len(),
            too_large = captured.too_large,
            "drop captured"
        );
        let pos = (self.hooks.to_points)(pt.x, pt.y);
        self.last.set(None);
        self.shown.set(false);
        (self.hooks.post)(DragEvent::Drop {
            pos,
            data: captured,
        });
        answer(pdweffect, effect);
        Ok(())
    }
}

/// The drop target of a window, not yet registered.
pub fn drop_target(hooks: DropHooks) -> IDropTarget {
    Target {
        hooks,
        ids: FormatIds::register(),
        supported: Cell::new(false),
        last: Cell::new(None),
        shown: Cell::new(false),
    }
    .into()
}

pub(crate) fn hwnd_of(window: &Window) -> Result<HWND> {
    match window
        .window_handle()
        .context("the window has no handle")?
        .as_raw()
    {
        RawWindowHandle::Win32(handle) => Ok(HWND(handle.hwnd.get() as *mut c_void)),
        other => anyhow::bail!("the window handle is not a Win32 one: {other:?}"),
    }
}

/// Converts a screen position to egui points in the client area of `window`.
/// `scale` is the window's pixels per point, which the window keeps up to date.
/// It holds the handle, not the window, so it does not keep the window alive.
pub fn screen_to_points(
    window: &Window,
    scale: Rc<Cell<f32>>,
) -> Result<Box<dyn Fn(i32, i32) -> Pos2>> {
    let hwnd = hwnd_of(window)?;
    Ok(Box::new(move |x, y| {
        let mut point = POINT { x, y };
        // SAFETY: `point` is valid; a handle of a window that is gone only
        // makes the call fail.
        if !unsafe { ScreenToClient(hwnd, &mut point) }.as_bool() {
            return Pos2::ZERO;
        }
        let scale = scale.get().max(f32::EPSILON);
        Pos2::new(point.x as f32 / scale, point.y as f32 / scale)
    }))
}

/// The target as registered for a window. It is revoked when this is dropped,
/// which has to happen before the window is destroyed: OLE must not call a
/// target for a window that is gone.
pub struct DropRegistration {
    hwnd: HWND,
}

impl DropRegistration {
    /// Needs OLE initialised on this thread.
    pub fn new(window: &Window, hooks: DropHooks) -> Result<Self> {
        let hwnd = hwnd_of(window)?;
        let target = drop_target(hooks);
        // SAFETY: the window is alive; OLE keeps its own reference to the target.
        unsafe { RegisterDragDrop(hwnd, &target) }.context("register the drop target")?;
        Ok(Self { hwnd })
    }
}

impl Drop for DropRegistration {
    fn drop(&mut self) {
        // SAFETY: pairs the successful registration of `new`.
        if let Err(error) = unsafe { RevokeDragDrop(self.hwnd) } {
            tracing::warn!("cannot revoke the drop target: {error}");
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::RefCell;
    use std::mem::ManuallyDrop;
    use std::sync::Arc;
    use std::sync::atomic::{AtomicUsize, Ordering};
    use windows::Win32::Foundation::{E_NOTIMPL, GlobalFree, OLE_E_ADVISENOTSUPPORTED, S_OK};
    use windows::Win32::System::Com::{
        DVASPECT_CONTENT, IAdviseSink, IDataObject_Impl, IEnumFORMATETC, IEnumSTATDATA, IPersist,
        IPersist_Impl, STGMEDIUM_0, TYMED_GDI,
    };
    use windows::Win32::System::Memory::{GMEM_MOVEABLE, GlobalAlloc};
    use windows::Win32::System::Ole::DROPEFFECT_MOVE;
    use windows::Win32::System::SystemServices::MK_LBUTTON;
    use windows::Win32::UI::Shell::{SHCreateMemStream, SHCreateStdEnumFmtEtc};
    use windows::core::{GUID, HRESULT, IUnknown};

    /// What a fake source answers to `GetData` for one format.
    enum Payload {
        /// A global block of this size, which starts with the bytes.
        Global(Vec<u8>, usize),
        Stream(Vec<u8>),
        /// A medium that dwso does not read.
        Bitmap,
        Fail,
    }

    /// Stands for the source's ownership of a medium. `ReleaseStgMedium` of a
    /// medium that names an owner leaves a global block to it, so it frees the
    /// block, and counting its drops shows that every medium was released.
    #[implement(IPersist)]
    struct Owner {
        released: Arc<AtomicUsize>,
        global: Option<HGLOBAL>,
    }

    impl IPersist_Impl for Owner_Impl {
        fn GetClassID(&self) -> windows::core::Result<GUID> {
            Err(E_NOTIMPL.into())
        }
    }

    impl Drop for Owner {
        fn drop(&mut self) {
            if let Some(global) = self.global {
                // SAFETY: allocated by `GetData` below and freed once.
                let _ = unsafe { GlobalFree(Some(global)) };
            }
            self.released.fetch_add(1, Ordering::SeqCst);
        }
    }

    #[implement(IDataObject)]
    struct Source {
        formats: Vec<(FORMATETC, Payload)>,
        released: Arc<AtomicUsize>,
        issued: Arc<AtomicUsize>,
    }

    impl IDataObject_Impl for Source_Impl {
        fn GetData(&self, request: *const FORMATETC) -> windows::core::Result<STGMEDIUM> {
            // SAFETY: the caller passes a valid pointer.
            let request = unsafe { *request };
            let Some((_, payload)) = self
                .formats
                .iter()
                .find(|(format, _)| format.cfFormat == request.cfFormat)
            else {
                return Err(HRESULT(0x8004_0064u32 as i32).into());
            };
            if matches!(payload, Payload::Fail) {
                return Err(HRESULT(0x8004_0069u32 as i32).into());
            }
            let mut owner = Owner {
                released: self.released.clone(),
                global: None,
            };
            let (tymed, union) = match payload {
                Payload::Fail => unreachable!("answered above"),
                Payload::Bitmap => (
                    TYMED_GDI.0 as u32,
                    STGMEDIUM_0 {
                        hBitmap: Default::default(),
                    },
                ),
                Payload::Global(bytes, size) => {
                    // SAFETY: the block is `size` bytes at least, and the copy
                    // is shorter.
                    let handle = unsafe {
                        let handle = GlobalAlloc(GMEM_MOVEABLE, (*size).max(bytes.len()))?;
                        let pointer = GlobalLock(handle) as *mut u8;
                        std::ptr::write_bytes(pointer, 0, (*size).max(bytes.len()));
                        std::ptr::copy_nonoverlapping(bytes.as_ptr(), pointer, bytes.len());
                        let _ = GlobalUnlock(handle);
                        handle
                    };
                    owner.global = Some(handle);
                    (TYMED_HGLOBAL.0 as u32, STGMEDIUM_0 { hGlobal: handle })
                }
                Payload::Stream(bytes) => {
                    // SAFETY: plain call; the stream is ours.
                    let stream = unsafe { SHCreateMemStream(Some(bytes.as_slice())) }
                        .ok_or(windows::core::Error::from(HRESULT(0x8007_000Eu32 as i32)))?;
                    // Not at the start, as some sources leave it.
                    unsafe { stream.Seek(2, STREAM_SEEK_SET, None)? };
                    // Unlike a global block, a stream is released with the
                    // medium even if the medium names an owner.
                    (
                        TYMED_ISTREAM.0 as u32,
                        STGMEDIUM_0 {
                            pstm: ManuallyDrop::new(Some(stream)),
                        },
                    )
                }
            };
            self.issued.fetch_add(1, Ordering::SeqCst);
            let owner: IPersist = owner.into();
            Ok(STGMEDIUM {
                tymed,
                u: union,
                pUnkForRelease: ManuallyDrop::new(Some(IUnknown::from(owner))),
            })
        }
        fn GetDataHere(&self, _: *const FORMATETC, _: *mut STGMEDIUM) -> windows::core::Result<()> {
            Err(E_NOTIMPL.into())
        }
        fn QueryGetData(&self, _: *const FORMATETC) -> HRESULT {
            S_OK
        }
        fn GetCanonicalFormatEtc(&self, _: *const FORMATETC, _: *mut FORMATETC) -> HRESULT {
            E_NOTIMPL
        }
        fn SetData(
            &self,
            _: *const FORMATETC,
            _: *const STGMEDIUM,
            _: windows::core::BOOL,
        ) -> windows::core::Result<()> {
            Err(E_NOTIMPL.into())
        }
        fn EnumFormatEtc(&self, direction: u32) -> windows::core::Result<IEnumFORMATETC> {
            if direction != DATADIR_GET.0 as u32 {
                return Err(E_NOTIMPL.into());
            }
            let list: Vec<FORMATETC> = self.formats.iter().map(|(format, _)| *format).collect();
            // SAFETY: plain call with a list that is copied.
            unsafe { SHCreateStdEnumFmtEtc(&list) }
        }
        fn DAdvise(
            &self,
            _: *const FORMATETC,
            _: u32,
            _: windows::core::Ref<IAdviseSink>,
        ) -> windows::core::Result<u32> {
            Err(OLE_E_ADVISENOTSUPPORTED.into())
        }
        fn DUnadvise(&self, _: u32) -> windows::core::Result<()> {
            Err(OLE_E_ADVISENOTSUPPORTED.into())
        }
        fn EnumDAdvise(&self) -> windows::core::Result<IEnumSTATDATA> {
            Err(OLE_E_ADVISENOTSUPPORTED.into())
        }
    }

    fn format_of(id: u16, tymed: i32) -> FORMATETC {
        FORMATETC {
            cfFormat: id,
            ptd: std::ptr::null_mut(),
            dwAspect: DVASPECT_CONTENT.0,
            lindex: -1,
            tymed: tymed as u32,
        }
    }

    fn wide(text: &str) -> Vec<u8> {
        text.encode_utf16().flat_map(u16::to_le_bytes).collect()
    }

    fn wide_z(text: &str) -> Vec<u8> {
        let mut bytes = wide(text);
        bytes.extend([0, 0]);
        bytes
    }

    /// A `CF_HDROP` block of wide names.
    fn hdrop(paths: &[String]) -> Vec<u8> {
        let mut bytes = vec![0u8; 20];
        bytes[0] = 20;
        bytes[16] = 1;
        for path in paths {
            bytes.extend(wide_z(path));
        }
        bytes.extend([0, 0]);
        bytes
    }

    struct Rig {
        target: IDropTarget,
        events: Rc<RefCell<Vec<DragEvent>>>,
        accepts: Rc<Cell<bool>>,
        ids: FormatIds,
    }

    impl Rig {
        fn new() -> Self {
            let events = Rc::new(RefCell::new(Vec::new()));
            let accepts = Rc::new(Cell::new(true));
            let sink = events.clone();
            let target = drop_target(DropHooks {
                accepts: accepts.clone(),
                // Halved, so that a test sees that the conversion was applied.
                to_points: Box::new(|x, y| Pos2::new(x as f32 / 2.0, y as f32 / 2.0)),
                post: Box::new(move |event| sink.borrow_mut().push(event)),
            });
            Self {
                target,
                events,
                accepts,
                ids: FormatIds::register(),
            }
        }

        fn take(&self) -> Vec<DragEvent> {
            std::mem::take(&mut *self.events.borrow_mut())
        }

        fn enter(&self, data: &IDataObject, allowed: DROPEFFECT, x: i32) -> DROPEFFECT {
            let mut effect = allowed;
            unsafe {
                self.target
                    .DragEnter(data, MK_LBUTTON, POINTL { x, y: 10 }, &mut effect)
            }
            .unwrap();
            effect
        }

        fn over(&self, allowed: DROPEFFECT, x: i32) -> DROPEFFECT {
            let mut effect = allowed;
            unsafe {
                self.target
                    .DragOver(MK_LBUTTON, POINTL { x, y: 10 }, &mut effect)
            }
            .unwrap();
            effect
        }

        fn drop_on(&self, data: &IDataObject, allowed: DROPEFFECT) -> DROPEFFECT {
            let mut effect = allowed;
            unsafe {
                self.target
                    .Drop(data, MK_LBUTTON, POINTL { x: 40, y: 20 }, &mut effect)
            }
            .unwrap();
            effect
        }
    }

    /// A source, and how many media it issued and how many were released.
    struct Fake {
        data: IDataObject,
        issued: Arc<AtomicUsize>,
        released: Arc<AtomicUsize>,
    }

    fn fake(formats: Vec<(FORMATETC, Payload)>) -> Fake {
        let issued = Arc::new(AtomicUsize::new(0));
        let released = Arc::new(AtomicUsize::new(0));
        let data = Source {
            formats,
            released: released.clone(),
            issued: issued.clone(),
        }
        .into();
        Fake {
            data,
            issued,
            released,
        }
    }

    fn copy_or_move() -> DROPEFFECT {
        DROPEFFECT(DROPEFFECT_COPY.0 | DROPEFFECT_MOVE.0)
    }

    fn dropped(rig: &Rig) -> Captured {
        match rig.take().pop() {
            Some(DragEvent::Drop { data, .. }) => data,
            other => panic!("no drop was posted: {other:?}"),
        }
    }

    const HG: i32 = TYMED_HGLOBAL.0;
    const STM: i32 = TYMED_ISTREAM.0;

    #[test]
    fn a_url_is_captured_from_a_block_and_from_a_stream_and_every_medium_is_released() {
        let rig = Rig::new();
        let url = "https://example.com/a.bin";
        // The block is larger than its data, and holds more text after the NUL.
        let mut block = wide_z(url);
        block.extend(wide("https://example.com/not-this"));
        let source = fake(vec![
            (format_of(rig.ids.url_w, HG), Payload::Global(block, 4096)),
            (
                format_of(rig.ids.moz_url, STM),
                Payload::Stream(wide("https://example.com/m\nTitle")),
            ),
            // A medium that is not read, and a fetch that fails: both are
            // passed over.
            (format_of(CF_HDROP, HG), Payload::Bitmap),
            (format_of(CF_UNICODETEXT, HG), Payload::Fail),
            (
                format_of(rig.ids.url_a, HG),
                Payload::Global(b"https://example.com/ansi\0xyz".to_vec(), 0),
            ),
        ]);
        rig.enter(&source.data, copy_or_move(), 10);
        rig.take();
        rig.drop_on(&source.data, copy_or_move());
        let captured = dropped(&rig);
        assert_eq!(captured.url_w, Some(wide(url)));
        assert_eq!(captured.moz_url, Some(wide("https://example.com/m\nTitle")));
        assert_eq!(captured.url_a, Some(b"https://example.com/ansi".to_vec()));
        assert_eq!(captured.text_w, None);
        assert!(captured.paths.is_empty());
        assert_eq!(captured.too_large, 0);
        // Four were issued (the failed fetch gave none), and all were released.
        assert_eq!(source.issued.load(Ordering::SeqCst), 4);
        assert_eq!(source.released.load(Ordering::SeqCst), 4);
    }

    #[test]
    fn the_effect_is_never_a_move_and_what_cannot_be_read_gets_none() {
        let rig = Rig::new();
        let url = || {
            fake(vec![(
                format_of(rig.ids.url_w, HG),
                Payload::Global(wide_z("https://example.com/"), 0),
            )])
        };
        let source = url();
        assert_eq!(rig.enter(&source.data, copy_or_move(), 10), DROPEFFECT_COPY);
        assert_eq!(rig.drop_on(&source.data, copy_or_move()), DROPEFFECT_COPY);
        rig.take();

        for (allowed, expected) in [
            (DROPEFFECT_LINK, DROPEFFECT_LINK),
            (DROPEFFECT_MOVE, DROPEFFECT_NONE),
            (DROPEFFECT_NONE, DROPEFFECT_NONE),
        ] {
            let source = url();
            assert_eq!(rig.enter(&source.data, allowed, 10), expected);
            assert_eq!(rig.over(allowed, 12), expected);
            assert_eq!(rig.drop_on(&source.data, allowed), expected);
            let posted = rig.take();
            assert_eq!(
                posted.iter().any(|e| matches!(e, DragEvent::Drop { .. })),
                expected != DROPEFFECT_NONE
            );
        }

        // Formats that dwso does not read: nothing is accepted, fetched or posted.
        let source = fake(vec![
            (format_of(2, TYMED_GDI.0), Payload::Bitmap),
            (format_of(1, HG), Payload::Global(b"text\0".to_vec(), 0)),
        ]);
        assert_eq!(rig.enter(&source.data, copy_or_move(), 10), DROPEFFECT_NONE);
        assert_eq!(rig.over(copy_or_move(), 12), DROPEFFECT_NONE);
        assert_eq!(rig.drop_on(&source.data, copy_or_move()), DROPEFFECT_NONE);
        assert!(rig.take().is_empty());
        assert_eq!(source.issued.load(Ordering::SeqCst), 0);

        // While a dialog is open.
        rig.accepts.set(false);
        let source = url();
        assert_eq!(rig.enter(&source.data, copy_or_move(), 10), DROPEFFECT_NONE);
        assert_eq!(rig.drop_on(&source.data, copy_or_move()), DROPEFFECT_NONE);
        assert!(rig.take().is_empty());
        assert_eq!(source.issued.load(Ordering::SeqCst), 0);
    }

    #[test]
    fn the_position_is_posted_when_it_changes_and_a_leave_only_after_one() {
        let rig = Rig::new();
        let source = fake(vec![(
            format_of(rig.ids.url_w, HG),
            Payload::Global(wide_z("https://example.com/"), 0),
        )]);
        rig.enter(&source.data, copy_or_move(), 10);
        rig.over(copy_or_move(), 10);
        rig.over(copy_or_move(), 20);
        rig.over(copy_or_move(), 20);
        assert_eq!(
            rig.take(),
            [
                DragEvent::Over(Pos2::new(5.0, 5.0)),
                DragEvent::Over(Pos2::new(10.0, 5.0)),
            ]
        );
        unsafe { rig.target.DragLeave() }.unwrap();
        unsafe { rig.target.DragLeave() }.unwrap();
        assert_eq!(rig.take(), [DragEvent::Leave]);

        // A dialog that opens during the drag ends the highlight.
        rig.enter(&source.data, copy_or_move(), 10);
        rig.take();
        rig.accepts.set(false);
        assert_eq!(rig.over(copy_or_move(), 30), DROPEFFECT_NONE);
        assert_eq!(rig.take(), [DragEvent::Leave]);

        rig.accepts.set(true);
        rig.enter(&source.data, copy_or_move(), 10);
        rig.take();
        rig.drop_on(&source.data, copy_or_move());
        let posted = rig.take();
        assert!(matches!(
            posted.as_slice(),
            [DragEvent::Drop { pos, .. }] if *pos == Pos2::new(20.0, 10.0)
        ));
    }

    #[test]
    fn data_above_the_limit_is_counted_and_paths_are_cut_at_64() {
        let rig = Rig::new();
        let big = vec![b'a'; MAX_BYTES + 100];
        let mut big_wide = wide(&"a".repeat(MAX_BYTES / 2 + 50));
        big_wide.extend([0, 0]);
        let mut early_nul = wide_z("https://example.com/early");
        early_nul.resize(MAX_BYTES + 100, b'x');
        let source = fake(vec![
            // No NUL within the limit.
            (format_of(rig.ids.url_w, HG), Payload::Global(big_wide, 0)),
            (format_of(rig.ids.moz_url, STM), Payload::Stream(big)),
            // The NUL comes early, so the size past the limit is no matter.
            (format_of(CF_UNICODETEXT, HG), Payload::Global(early_nul, 0)),
            (
                format_of(CF_HDROP, HG),
                Payload::Global(
                    hdrop(
                        &(0..65)
                            .map(|n| format!("dropped\\file{n}.url"))
                            .collect::<Vec<_>>(),
                    ),
                    0,
                ),
            ),
        ]);
        rig.enter(&source.data, copy_or_move(), 10);
        rig.take();
        rig.drop_on(&source.data, copy_or_move());
        let captured = dropped(&rig);
        assert_eq!(captured.url_w, None);
        assert_eq!(captured.moz_url, None);
        assert_eq!(captured.too_large, 2);
        assert_eq!(captured.text_w, Some(wide("https://example.com/early")));
        assert_eq!(captured.paths.len(), 64);
        assert_eq!(captured.skipped_paths, 1);
        assert_eq!(captured.paths[0], PathBuf::from("dropped\\file0.url"));
        assert_eq!(
            source.issued.load(Ordering::SeqCst),
            source.released.load(Ordering::SeqCst)
        );
    }
}
