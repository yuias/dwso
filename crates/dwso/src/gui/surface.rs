//! The painter of the window: wgpu on DX12, one surface. It creates the
//! painter, which needs the async runtime, and decides what happens when a
//! frame cannot be presented.

use egui::{TexturesDelta, ViewportId};
use egui_wgpu::winit::Painter;
use egui_wgpu::{RendererOptions, SurfaceErrorAction, WgpuConfiguration, WgpuSetupCreateNew};
use std::num::NonZeroU32;
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};
use tokio::runtime::Handle;
use winit::dpi::PhysicalSize;
use winit::event_loop::OwnedDisplayHandle;
use winit::window::Window;

/// What is needed to create a [`Surface`]. `Painter::new` and `set_window` are
/// async, so the runtime's handle runs them.
pub struct Starter {
    runtime: Handle,
    /// Makes [`Surface::create`] fail after the window exists. For tests of the
    /// way out of a failed start.
    refuse: bool,
}

impl Starter {
    pub fn new(runtime: Handle, refuse: bool) -> Self {
        Self { runtime, refuse }
    }
}

/// The surface of the window, its painter, and the textures that were not
/// uploaded yet.
pub struct Surface {
    painter: Painter,
    runtime: Handle,
    /// What egui sent for frames that were not painted, and what the painter
    /// left over. Egui sends each glyph once, so dropping it would leave holes
    /// in the text for good.
    pending: TexturesDelta,
    /// Set by the painter's callback when the last frame got no surface texture.
    unpresented: Arc<AtomicBool>,
}

/// What to do with a frame that got no surface texture.
///
/// A lost surface needs a new `wgpu::Surface`, and configuring the same object
/// again leaves it lost; the painter creates one at the start of the next
/// frame. Only an outdated surface is cured by configuring it again. The other
/// statuses (a timeout, an occluded window) pass by themselves, so the frame is
/// skipped.
fn surface_action(status: &wgpu::CurrentSurfaceTexture) -> SurfaceErrorAction {
    match status {
        wgpu::CurrentSurfaceTexture::Lost => SurfaceErrorAction::RecreateSurface,
        wgpu::CurrentSurfaceTexture::Outdated => SurfaceErrorAction::Reconfigure,
        _ => SurfaceErrorAction::SkipFrame,
    }
}

/// The size to give the surface, or `None` for a size with a zero side.
/// `Surface::configure` panics on a zero side, and a minimised window reports
/// one.
pub fn resize_target(size: PhysicalSize<u32>) -> Option<(NonZeroU32, NonZeroU32)> {
    Some((NonZeroU32::new(size.width)?, NonZeroU32::new(size.height)?))
}

impl Surface {
    /// Creates the painter and the surface of `window`. `device_lost` is called
    /// from any thread when the graphics device is lost, which no frame
    /// recovers from.
    pub fn create(
        starter: &Starter,
        ctx: &egui::Context,
        window: &Arc<Window>,
        display: OwnedDisplayHandle,
        device_lost: impl Fn(String) + Send + Sync + 'static,
    ) -> Result<Self, String> {
        if starter.refuse {
            return Err("graphics start refused for a test".into());
        }
        let mut setup = WgpuSetupCreateNew::from_display_handle(display);
        // The default reads `WGPU_*` variables, and any other backend would
        // add its own libraries.
        setup.instance_descriptor.backends = wgpu::Backends::DX12;
        // `Auto` loads any `dxcompiler.dll` found on PATH.
        setup
            .instance_descriptor
            .backend_options
            .dx12
            .shader_compiler = wgpu::Dx12Compiler::Fxc;

        // The default hint makes DX12 reserve large blocks up front, about 180
        // MiB of private bytes for a window that draws a few small textures.
        //
        // DX12 sizes its shader-visible descriptor heap from
        // `max_non_sampler_bindings`: the default of one million takes about 30
        // MiB of GPU memory mapped into the process. Each texture uses two
        // slots, and running out loses the device, which aborts the process.
        // Icon textures are kept per pixel size, so zoom and DPI changes add to
        // them: an estimated 16,000 slots for every zoom level at 400% DPI.
        let base = setup.device_descriptor.clone();
        setup.device_descriptor = Arc::new(move |adapter| {
            let mut descriptor = base(adapter);
            descriptor.memory_hints = wgpu::MemoryHints::MemoryUsage;
            descriptor.required_limits.max_non_sampler_bindings = 65_536;
            descriptor
        });

        let unpresented = Arc::new(AtomicBool::new(false));
        let seen = unpresented.clone();
        let configuration = WgpuConfiguration {
            wgpu_setup: setup.into(),
            on_surface_status: Arc::new(move |status| {
                seen.store(true, Ordering::Relaxed);
                surface_action(status)
            }),
            ..WgpuConfiguration::default()
        };
        let mut painter = starter.runtime.block_on(Painter::new(
            ctx.clone(),
            configuration,
            false,
            RendererOptions::default(),
        ));
        starter
            .runtime
            .block_on(painter.set_window(ViewportId::ROOT, Some(window.clone())))
            .map_err(|error| format!("cannot draw in the window: {error}"))?;

        if let Some(state) = painter.render_state() {
            // The default handler panics on any error that is not caught, and
            // the process aborts on a panic. A frame that failed is skipped.
            state
                .device
                .on_uncaptured_error(Arc::new(|error: wgpu::Error| {
                    tracing::error!("graphics error: {error}");
                }));
            state
                .device
                .set_device_lost_callback(move |reason, message| {
                    // Destroying the device on the way out is no loss.
                    if reason == wgpu::DeviceLostReason::Unknown {
                        device_lost(message);
                    }
                });
        }
        Ok(Self {
            painter,
            runtime: starter.runtime.clone(),
            pending: TexturesDelta::default(),
            unpresented,
        })
    }

    pub fn max_texture_side(&self) -> Option<usize> {
        self.painter.max_texture_side()
    }

    /// Gives the surface the new size of the window. Does nothing for a size
    /// with a zero side, so that a minimised window leaves it as it was.
    pub fn resized(&mut self, size: PhysicalSize<u32>) {
        if let Some((width, height)) = resize_target(size) {
            self.painter
                .on_window_resized(ViewportId::ROOT, width, height);
        }
    }

    /// Keeps what egui sent for a frame that is not painted, for the next one.
    pub fn keep(&mut self, textures: TexturesDelta) {
        self.pending.append(textures);
    }

    /// Paints a frame. Returns false when it got no surface texture, so nothing
    /// was shown, or when the painter could not start it.
    pub fn paint(
        &mut self,
        window: &Arc<Window>,
        pixels_per_point: f32,
        clear: [f32; 4],
        primitives: &[egui::ClippedPrimitive],
        textures: TexturesDelta,
    ) -> bool {
        self.keep(textures);
        // The painter drops a lost surface before it creates the new one. If
        // that fails it has none left and returns without a word from every
        // later frame, so the surface is asked for here; an existing one stays.
        if let Err(error) = self.runtime.block_on(
            self.painter
                .set_window(ViewportId::ROOT, Some(window.clone())),
        ) {
            tracing::error!("cannot draw in the window: {error}");
            return false;
        }
        self.unpresented.store(false, Ordering::Relaxed);
        self.painter.paint_and_update_textures(
            ViewportId::ROOT,
            pixels_per_point,
            clear,
            primitives,
            &mut self.pending,
            Vec::new(),
            window,
        );
        !self.unpresented.load(Ordering::Relaxed)
    }
}

impl Drop for Surface {
    fn drop(&mut self) {
        // A delta that is not empty panics when it is dropped in a debug build.
        self.pending.clear();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_size_with_a_zero_side_is_not_given_to_the_surface() {
        assert!(resize_target(PhysicalSize::new(0, 480)).is_none());
        assert!(resize_target(PhysicalSize::new(640, 0)).is_none());
        assert!(resize_target(PhysicalSize::new(0, 0)).is_none());
        let (width, height) = resize_target(PhysicalSize::new(640, 480)).unwrap();
        assert_eq!((width.get(), height.get()), (640, 480));
    }

    #[test]
    fn only_a_lost_or_outdated_surface_asks_the_painter_to_act() {
        use wgpu::CurrentSurfaceTexture as Status;
        let action = |status| match surface_action(&status) {
            SurfaceErrorAction::SkipFrame => "skip",
            SurfaceErrorAction::Reconfigure => "reconfigure",
            SurfaceErrorAction::RecreateSurface => "recreate",
        };
        assert_eq!(action(Status::Lost), "recreate");
        assert_eq!(action(Status::Outdated), "reconfigure");
        assert_eq!(action(Status::Occluded), "skip");
        assert_eq!(action(Status::Timeout), "skip");
        assert_eq!(action(Status::Validation), "skip");
    }
}
