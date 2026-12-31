//! Implementation of `zwlr_screencopy_manager_v1` (v3) for Ivy.
//!
//! Allows Wayland screenshot tools such as `grim` (and `slurp`-driven region
//! captures) to capture full outputs or logical sub-regions via `wl_shm`.

use std::sync::Mutex;

use smithay::{
    backend::{
        allocator::Fourcc,
        renderer::{
            damage::OutputDamageTracker,
            element::{
                memory::MemoryRenderBuffer,
                AsRenderElements,
            },
            gles::GlesRenderbuffer,
            ExportMem, ImportAll, ImportMem, Offscreen, Renderer, TextureMapping,
        },
    },
    desktop::{space::SurfaceTree, Space, Window},
    input::pointer::{CursorImageStatus, CursorImageSurfaceData},
    output::Output,
    reexports::{
        wayland_protocols_wlr::screencopy::v1::server::{
            zwlr_screencopy_frame_v1::{self, ZwlrScreencopyFrameV1},
            zwlr_screencopy_manager_v1::{self, ZwlrScreencopyManagerV1},
        },
        wayland_server::{
            backend::GlobalId,
            protocol::{wl_buffer::WlBuffer, wl_shm},
            Client, DataInit, Dispatch, DisplayHandle, GlobalDispatch, New, Resource,
        },
    },
    utils::{
        Buffer as BufferCoord, IsAlive, Logical, Monotonic, Physical, Point, Rectangle, Scale,
        Size, Time, Transform,
    },
    wayland::{
        compositor,
        shm::{with_buffer_contents, with_buffer_contents_mut},
    },
};
use tracing::warn;

use crate::{
    drawing::PointerElement,
    render::{output_elements, CustomRenderElements, OverviewRenderParams},
    state::{Backend, DndIcon, IvyState},
};

const SCREENCOPY_VERSION: u32 = 3;
const SHM_FORMAT: wl_shm::Format = wl_shm::Format::Abgr8888;
const RENDER_FOURCC: Fourcc = Fourcc::Abgr8888;

/// Global manager state holding the registered `zwlr_screencopy_manager_v1` global.
#[derive(Debug)]
pub struct ScreencopyManagerState {
    global: GlobalId,
}

impl ScreencopyManagerState {
    pub fn new<D>(dh: &DisplayHandle) -> Self
    where
        D: GlobalDispatch<ZwlrScreencopyManagerV1, ()> + 'static,
    {
        let global = dh.create_global::<D, ZwlrScreencopyManagerV1, ()>(SCREENCOPY_VERSION, ());
        Self { global }
    }

    pub fn global(&self) -> &GlobalId {
        &self.global
    }
}

/// Per-frame state attached to each `ZwlrScreencopyFrameV1` resource.
pub struct ScreencopyFrameState {
    output: Option<Output>,
    overlay_cursor: bool,
    /// Capture region in physical output coordinates (top-left origin).
    region: Rectangle<i32, Physical>,
    copied: bool,
}

/// A validated copy request queued until the compositor renders the target output.
#[derive(Debug)]
pub struct PendingScreencopy {
    pub frame: ZwlrScreencopyFrameV1,
    pub buffer: WlBuffer,
    pub output: Output,
    pub overlay_cursor: bool,
    /// Capture region in physical output coordinates (top-left origin).
    pub region: Rectangle<i32, Physical>,
    pub with_damage: bool,
}

fn output_physical_size(output: &Output) -> Option<Size<i32, Physical>> {
    let mode = output.current_mode()?;
    Some(output.current_transform().transform_size(mode.size))
}

fn send_frame_buffer_info(frame: &ZwlrScreencopyFrameV1, size: Size<i32, Physical>) {
    let w = size.w as u32;
    let h = size.h as u32;
    let stride = w * 4;
    frame.buffer(SHM_FORMAT, w, h, stride);
    if frame.version() >= zwlr_screencopy_frame_v1::EVT_BUFFER_DONE_SINCE {
        frame.buffer_done();
    }
}

fn clip_region_to_physical(
    output: &Output,
    x: i32,
    y: i32,
    width: i32,
    height: i32,
) -> Option<Rectangle<i32, Physical>> {
    if width <= 0 || height <= 0 {
        return None;
    }
    let phys_size = output_physical_size(output)?;
    let scale = output.current_scale().fractional_scale();
    let logical_size = phys_size.to_f64().to_logical(scale);
    let logical_w = logical_size.w.round() as i32;
    let logical_h = logical_size.h.round() as i32;

    let lx0 = x.clamp(0, logical_w);
    let ly0 = y.clamp(0, logical_h);
    let lx1 = x.saturating_add(width).clamp(0, logical_w);
    let ly1 = y.saturating_add(height).clamp(0, logical_h);
    if lx1 <= lx0 || ly1 <= ly0 {
        return None;
    }

    let px0 = (lx0 as f64 * scale).floor() as i32;
    let py0 = (ly0 as f64 * scale).floor() as i32;
    let px1 = (lx1 as f64 * scale).ceil() as i32;
    let py1 = (ly1 as f64 * scale).ceil() as i32;

    let clamped_x0 = px0.clamp(0, phys_size.w);
    let clamped_y0 = py0.clamp(0, phys_size.h);
    let clamped_x1 = px1.clamp(0, phys_size.w);
    let clamped_y1 = py1.clamp(0, phys_size.h);

    let rw = clamped_x1 - clamped_x0;
    let rh = clamped_y1 - clamped_y0;
    if rw <= 0 || rh <= 0 {
        return None;
    }

    Some(Rectangle::new(Point::from((clamped_x0, clamped_y0)), Size::from((rw, rh))))
}

fn queue_copy<BackendData: Backend + 'static>(
    state: &mut IvyState<BackendData>,
    frame: &ZwlrScreencopyFrameV1,
    frame_state: &Mutex<ScreencopyFrameState>,
    buffer: WlBuffer,
    with_damage: bool,
) {
    let mut guard = frame_state.lock().unwrap();
    if guard.copied {
        frame.post_error(
            zwlr_screencopy_frame_v1::Error::AlreadyUsed,
            "screencopy frame has already been used",
        );
        return;
    }

    let Some(output) = guard.output.clone() else {
        guard.copied = true;
        frame.failed();
        return;
    };

    let region = guard.region;
    let valid = with_buffer_contents(&buffer, |_, _, data| {
        data.format == SHM_FORMAT
            && data.width == region.size.w
            && data.height == region.size.h
            && data.stride >= region.size.w * 4
    });

    match valid {
        Ok(true) => {
            guard.copied = true;
            state.pending_screencopies.push(PendingScreencopy {
                frame: frame.clone(),
                buffer,
                output,
                overlay_cursor: guard.overlay_cursor,
                region,
                with_damage,
            });
        }
        Ok(false) => {
            frame.post_error(
                zwlr_screencopy_frame_v1::Error::InvalidBuffer,
                "invalid shm buffer format, dimensions, or stride",
            );
        }
        Err(_) => {
            frame.post_error(
                zwlr_screencopy_frame_v1::Error::InvalidBuffer,
                "buffer is not a valid wl_shm buffer",
            );
        }
    }
}

impl<BackendData: Backend + 'static> GlobalDispatch<ZwlrScreencopyManagerV1, ()>
    for IvyState<BackendData>
{
    fn bind(
        _state: &mut Self,
        _handle: &DisplayHandle,
        _client: &Client,
        resource: New<ZwlrScreencopyManagerV1>,
        _global_data: &(),
        data_init: &mut DataInit<'_, Self>,
    ) {
        data_init.init(resource, ());
    }
}

impl<BackendData: Backend + 'static> Dispatch<ZwlrScreencopyManagerV1, ()>
    for IvyState<BackendData>
{
    fn request(
        _state: &mut Self,
        _client: &Client,
        _resource: &ZwlrScreencopyManagerV1,
        request: zwlr_screencopy_manager_v1::Request,
        _data: &(),
        _dh: &DisplayHandle,
        data_init: &mut DataInit<'_, Self>,
    ) {
        match request {
            zwlr_screencopy_manager_v1::Request::CaptureOutput {
                frame,
                overlay_cursor,
                output,
            } => {
                let resolved = Output::from_resource(&output);
                let size = resolved.as_ref().and_then(output_physical_size);
                let region = size.map(Rectangle::from_size).unwrap_or_default();
                let frame = data_init.init(
                    frame,
                    Mutex::new(ScreencopyFrameState {
                        output: resolved.filter(|_| size.is_some()),
                        overlay_cursor: overlay_cursor != 0,
                        region,
                        copied: false,
                    }),
                );
                if let Some(size) = size {
                    send_frame_buffer_info(&frame, size);
                } else {
                    frame.failed();
                }
            }
            zwlr_screencopy_manager_v1::Request::CaptureOutputRegion {
                frame,
                overlay_cursor,
                output,
                x,
                y,
                width,
                height,
            } => {
                let resolved = Output::from_resource(&output);
                let clipped = resolved
                    .as_ref()
                    .and_then(|o| clip_region_to_physical(o, x, y, width, height));
                let region = clipped.unwrap_or_default();
                let frame = data_init.init(
                    frame,
                    Mutex::new(ScreencopyFrameState {
                        output: resolved.filter(|_| clipped.is_some()),
                        overlay_cursor: overlay_cursor != 0,
                        region,
                        copied: false,
                    }),
                );
                if let Some(region) = clipped {
                    send_frame_buffer_info(&frame, region.size);
                } else {
                    frame.failed();
                }
            }
            zwlr_screencopy_manager_v1::Request::Destroy => {}
            _ => {}
        }
    }
}

impl<BackendData: Backend + 'static>
    Dispatch<ZwlrScreencopyFrameV1, Mutex<ScreencopyFrameState>> for IvyState<BackendData>
{
    fn request(
        state: &mut Self,
        _client: &Client,
        resource: &ZwlrScreencopyFrameV1,
        request: zwlr_screencopy_frame_v1::Request,
        data: &Mutex<ScreencopyFrameState>,
        _dh: &DisplayHandle,
        _data_init: &mut DataInit<'_, Self>,
    ) {
        match request {
            zwlr_screencopy_frame_v1::Request::Copy { buffer } => {
                queue_copy(state, resource, data, buffer, false);
            }
            zwlr_screencopy_frame_v1::Request::CopyWithDamage { buffer } => {
                queue_copy(state, resource, data, buffer, true);
            }
            zwlr_screencopy_frame_v1::Request::Destroy => {}
            _ => {}
        }
    }
}

/// Optional cursor/DnD inputs used when `overlay_cursor` is requested.
pub struct ScreencopyCursorParams<'a> {
    pub pointer_element: &'a mut PointerElement,
    pub pointer_location: Point<f64, Logical>,
    pub pointer_image: Option<&'a MemoryRenderBuffer>,
    pub cursor_status: &'a CursorImageStatus,
    pub dnd_icon: Option<&'a DndIcon>,
}

/// Render and fulfill all queued screencopy requests targeting `output`.
pub fn fulfill_screencopies<R>(
    renderer: &mut R,
    output: &Output,
    space: &Space<Window>,
    pending: &mut Vec<PendingScreencopy>,
    cursor: ScreencopyCursorParams<'_>,
    overview: OverviewRenderParams<'_>,
    timestamp: Time<Monotonic>,
) where
    R: Renderer + ImportAll + ImportMem + Offscreen<GlesRenderbuffer> + ExportMem,
    R::TextureId: Clone + Send + 'static,
{
    if pending.is_empty() {
        return;
    }

    let mut ready_requests = Vec::new();
    let mut i = 0;
    while i < pending.len() {
        if pending[i].output == *output {
            ready_requests.push(pending.swap_remove(i));
        } else {
            i += 1;
        }
    }
    if ready_requests.is_empty() {
        return;
    }

    let Some(phys_size) = output_physical_size(output) else {
        for req in ready_requests {
            req.frame.failed();
        }
        return;
    };

    let output_geometry = space.output_geometry(output).unwrap_or_else(|| {
        let scale = output.current_scale().fractional_scale();
        Rectangle::from_size(phys_size.to_f64().to_logical(scale).to_i32_round())
    });
    let scale = Scale::from(output.current_scale().fractional_scale());
    let buf_size: Size<i32, BufferCoord> = Size::from((phys_size.w, phys_size.h));
    let copy_rect: Rectangle<i32, BufferCoord> = Rectangle::from_size(buf_size);

    let dur: std::time::Duration = timestamp.into();
    let tv_sec = dur.as_secs();
    let tv_sec_hi = (tv_sec >> 32) as u32;
    let tv_sec_lo = (tv_sec & 0xffff_ffff) as u32;
    let tv_nsec = dur.subsec_nanos();

    let ScreencopyCursorParams {
        pointer_element,
        pointer_location,
        pointer_image,
        cursor_status,
        dnd_icon,
    } = cursor;

    for req in ready_requests {
        if !req.frame.is_alive() || !req.buffer.is_alive() {
            continue;
        }

        let res = (|| -> Result<(), String> {
            let mut rbo: GlesRenderbuffer = renderer
                .create_buffer(RENDER_FOURCC, buf_size)
                .map_err(|e| format!("create_buffer failed: {e:?}"))?;
            let mut target = renderer
                .bind(&mut rbo)
                .map_err(|e| format!("bind failed: {e:?}"))?;

            let mut custom_elements: Vec<CustomRenderElements<R>> = Vec::new();
            if req.overlay_cursor && output_geometry.to_f64().contains(pointer_location) {
                let cursor_hotspot = if let CursorImageStatus::Surface(ref surface) = cursor_status {
                    compositor::with_states(surface, |states| {
                        states
                            .data_map
                            .get::<CursorImageSurfaceData>()
                            .map(|d| d.lock().unwrap().hotspot)
                            .unwrap_or_default()
                    })
                } else {
                    (0, 0).into()
                };
                let cursor_pos = pointer_location - output_geometry.loc.to_f64();
                if let Some(img) = pointer_image {
                    pointer_element.set_buffer(img.clone());
                }
                pointer_element.set_status(cursor_status.clone());
                custom_elements.extend(pointer_element.render_elements(
                    renderer,
                    (cursor_pos - cursor_hotspot.to_f64())
                        .to_physical(scale)
                        .to_i32_round(),
                    scale,
                    1.0,
                ));

                if let Some(icon) = dnd_icon {
                    if icon.surface.alive() {
                        let dnd_pos = (cursor_pos + icon.offset.to_f64())
                            .to_physical(scale)
                            .to_i32_round();
                        custom_elements.extend(AsRenderElements::<R>::render_elements(
                            &SurfaceTree::from_surface(&icon.surface),
                            renderer,
                            dnd_pos,
                            scale,
                            1.0,
                        ));
                    }
                }
            }

            let overview_params = OverviewRenderParams {
                show_window_preview: overview.show_window_preview,
                scroll_x: overview.scroll_x,
                pointer_loc: overview.pointer_loc,
                drag: overview.drag,
                close_btn_normal: overview.close_btn_normal,
                close_btn_hover: overview.close_btn_hover,
            };

            let (elements, clear_color) =
                output_elements(output, space, custom_elements, renderer, overview_params);

            // Always render into the offscreen buffer with `Transform::Normal` so
            // `winit` (`Transform::Flipped180`) and `udev` (`Transform::Normal`)
            // produce identical top-down coordinates after handling `mapping.flipped()`.
            let mut tracker = OutputDamageTracker::new(phys_size, scale, Transform::Normal);
            tracker
                .render_output(renderer, &mut target, 0, &elements, clear_color)
                .map_err(|e| format!("render_output failed: {e:?}"))?;

            let mapping = renderer
                .copy_framebuffer(&target, copy_rect, RENDER_FOURCC)
                .map_err(|e| format!("copy_framebuffer failed: {e:?}"))?;
            let flipped = mapping.flipped();
            let pixels = renderer
                .map_texture(&mapping)
                .map_err(|e| format!("map_texture failed: {e:?}"))?;

            let full_w = phys_size.w as usize;
            let full_h = phys_size.h as usize;
            let src_stride = full_w * 4;
            let rx = req.region.loc.x as usize;
            let ry = req.region.loc.y as usize;
            let rw = req.region.size.w as usize;
            let rh = req.region.size.h as usize;
            let row_bytes = rw * 4;

            if rx + rw > full_w || ry + rh > full_h || pixels.len() < src_stride * full_h {
                return Err("captured pixel buffer smaller than expected".into());
            }

            with_buffer_contents_mut(&req.buffer, |ptr, len, data| {
                let dst_stride = data.stride as usize;
                let dst_slice = unsafe { std::slice::from_raw_parts_mut(ptr, len) };
                let required = dst_stride
                    .checked_mul(rh.saturating_sub(1))
                    .and_then(|v| v.checked_add(row_bytes))
                    .unwrap_or(usize::MAX);
                if len < required {
                    return;
                }
                for y in 0..rh {
                    let src_y = if flipped { full_h - 1 - (ry + y) } else { ry + y };
                    let src_off = src_y * src_stride + rx * 4;
                    let dst_off = y * dst_stride;
                    dst_slice[dst_off..dst_off + row_bytes]
                        .copy_from_slice(&pixels[src_off..src_off + row_bytes]);
                }
            })
            .map_err(|e| format!("with_buffer_contents_mut failed: {e:?}"))?;

            Ok(())
        })();

        match res {
            Ok(()) => {
                req.frame.flags(zwlr_screencopy_frame_v1::Flags::empty());
                if req.with_damage {
                    req.frame.damage(
                        0,
                        0,
                        req.region.size.w as u32,
                        req.region.size.h as u32,
                    );
                }
                req.frame.ready(tv_sec_hi, tv_sec_lo, tv_nsec);
            }
            Err(err) => {
                warn!("screencopy failed: {}", err);
                req.frame.failed();
            }
        }
    }
}
