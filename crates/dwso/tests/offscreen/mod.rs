//! Draws the output of an `egui_kittest` harness to pixels with wgpu on DX12, so
//! that the GUI can be compared with its mock without showing a window.
//!
//! `egui_kittest` is built without its `wgpu` feature, because that would add
//! the Vulkan and GL backends. Its harness therefore only hands texture updates
//! to a [`egui_kittest::TestRenderer`]; drawing is done here from the shapes of
//! the harness output.

use std::collections::HashSet;
use std::path::Path;
use std::sync::{Arc, Mutex, PoisonError};
use std::time::Duration;

/// How long to wait for the graphics adapter and for the GPU.
const GPU_WAIT: Duration = Duration::from_secs(20);

const FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba8Unorm;

struct Gpu {
    device: wgpu::Device,
    queue: wgpu::Queue,
    renderer: egui_wgpu::Renderer,
}

/// Keeps the textures of the harness. Clones share them: give one clone to
/// `HarnessBuilder::renderer` and keep another to call [`Self::draw`].
#[derive(Clone)]
pub struct OffscreenRenderer {
    gpu: Arc<Mutex<Gpu>>,
}

/// A drawn frame, RGBA with straight alpha, no padding between rows.
pub struct Image {
    pub width: u32,
    pub height: u32,
    pub rgba: Vec<u8>,
}

impl Image {
    pub fn distinct_colours(&self) -> usize {
        self.rgba
            .as_chunks::<4>()
            .0
            .iter()
            .collect::<HashSet<_>>()
            .len()
    }

    pub fn save_png(&self, path: &Path) -> Result<(), String> {
        if let Some(dir) = path.parent() {
            std::fs::create_dir_all(dir).map_err(|e| format!("{}: {e}", dir.display()))?;
        }
        let file = std::fs::File::create(path).map_err(|e| format!("{}: {e}", path.display()))?;
        let mut encoder = png::Encoder::new(std::io::BufWriter::new(file), self.width, self.height);
        encoder.set_color(png::ColorType::Rgba);
        encoder.set_depth(png::BitDepth::Eight);
        encoder
            .write_header()
            .and_then(|mut writer| writer.write_image_data(&self.rgba))
            .map_err(|e| format!("{}: {e}", path.display()))
    }
}

impl OffscreenRenderer {
    /// Fails with a message that names the cause when no DX12 adapter answers
    /// within [`GPU_WAIT`].
    pub fn new() -> Result<Self, String> {
        let runtime = tokio::runtime::Builder::new_current_thread()
            .enable_time()
            .build()
            .map_err(|e| format!("cannot start a runtime for the graphics adapter: {e}"))?;
        // `Backends::DX12` alone, because the default also reads `WGPU_*`
        // variables; FXC, because `Auto` loads any `dxcompiler.dll` on PATH.
        let mut descriptor = wgpu::InstanceDescriptor::new_without_display_handle();
        descriptor.backends = wgpu::Backends::DX12;
        descriptor.backend_options.dx12.shader_compiler = wgpu::Dx12Compiler::Fxc;
        let instance = wgpu::Instance::new(descriptor);

        let (device, queue) = runtime.block_on(async {
            let adapter = tokio::time::timeout(
                GPU_WAIT,
                instance.request_adapter(&wgpu::RequestAdapterOptions::default()),
            )
            .await
            .map_err(|_| format!("no DX12 adapter answered within {GPU_WAIT:?}"))?
            .map_err(|e| format!("no DX12 graphics adapter: {e}"))?;
            tokio::time::timeout(
                GPU_WAIT,
                adapter.request_device(&wgpu::DeviceDescriptor::default()),
            )
            .await
            .map_err(|_| format!("the DX12 device was not created within {GPU_WAIT:?}"))?
            .map_err(|e| format!("cannot create a DX12 device: {e}"))
        })?;

        let renderer =
            egui_wgpu::Renderer::new(&device, FORMAT, egui_wgpu::RendererOptions::PREDICTABLE);
        Ok(Self {
            gpu: Arc::new(Mutex::new(Gpu {
                device,
                queue,
                renderer,
            })),
        })
    }

    /// Draws the last pass of `harness` at its scale.
    pub fn draw<S>(&self, harness: &egui_kittest::Harness<'_, S>) -> Result<Image, String> {
        let ctx = &harness.ctx;
        let ppp = ctx.pixels_per_point();
        let size = ctx.content_rect().size() * ppp;
        let (width, height) = (size.x.round() as u32, size.y.round() as u32);
        if width == 0 || height == 0 {
            return Err("the harness has no area to draw".to_string());
        }
        let jobs = ctx.tessellate(harness.output().shapes.clone(), ppp);
        let screen = egui_wgpu::ScreenDescriptor {
            size_in_pixels: [width, height],
            pixels_per_point: ppp,
        };

        let mut gpu = self.gpu.lock().unwrap_or_else(PoisonError::into_inner);
        let Gpu {
            device,
            queue,
            renderer,
        } = &mut *gpu;
        let texture = device.create_texture(&wgpu::TextureDescriptor {
            label: None,
            size: wgpu::Extent3d {
                width,
                height,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: FORMAT,
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::COPY_SRC,
            view_formats: &[],
        });
        let view = texture.create_view(&Default::default());
        let mut encoder = device.create_command_encoder(&Default::default());
        let extra = renderer.update_buffers(device, queue, &mut encoder, &jobs, &screen);
        {
            let mut pass = encoder
                .begin_render_pass(&wgpu::RenderPassDescriptor {
                    color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                        view: &view,
                        depth_slice: None,
                        resolve_target: None,
                        ops: wgpu::Operations {
                            load: wgpu::LoadOp::Clear(wgpu::Color::BLACK),
                            store: wgpu::StoreOp::Store,
                        },
                    })],
                    ..Default::default()
                })
                .forget_lifetime();
            renderer.render(&mut pass, &jobs, &screen);
        }

        let row = (width * 4).next_multiple_of(wgpu::COPY_BYTES_PER_ROW_ALIGNMENT);
        let buffer = device.create_buffer(&wgpu::BufferDescriptor {
            label: None,
            size: u64::from(row) * u64::from(height),
            usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
            mapped_at_creation: false,
        });
        encoder.copy_texture_to_buffer(
            texture.as_image_copy(),
            wgpu::TexelCopyBufferInfo {
                buffer: &buffer,
                layout: wgpu::TexelCopyBufferLayout {
                    offset: 0,
                    bytes_per_row: Some(row),
                    rows_per_image: None,
                },
            },
            texture.size(),
        );
        queue.submit(extra.into_iter().chain([encoder.finish()]));
        buffer.map_async(wgpu::MapMode::Read, .., |_| {});
        device
            .poll(wgpu::PollType::Wait {
                submission_index: None,
                timeout: Some(GPU_WAIT),
            })
            .map_err(|e| format!("the GPU did not finish within {GPU_WAIT:?}: {e}"))?;
        let data = buffer
            .get_mapped_range(..)
            .map_err(|e| format!("cannot read the drawn frame: {e}"))?;
        let mut rgba = Vec::with_capacity(width as usize * height as usize * 4);
        for line in data.chunks_exact(row as usize) {
            rgba.extend_from_slice(&line[..width as usize * 4]);
        }
        Ok(Image {
            width,
            height,
            rgba,
        })
    }
}

impl egui_kittest::TestRenderer for OffscreenRenderer {
    fn handle_delta(&mut self, delta: &mut egui::TexturesDelta) {
        let mut gpu = self.gpu.lock().unwrap_or_else(PoisonError::into_inner);
        let Gpu {
            device,
            queue,
            renderer,
        } = &mut *gpu;
        // A delta that is not empty panics when dropped in a debug build, so it is
        // emptied here.
        for (id, images) in delta.set.drain() {
            for image in images {
                renderer.update_texture(device, queue, id, &image);
            }
        }
        for id in delta.free.drain() {
            renderer.free_texture(&id);
        }
    }
}
