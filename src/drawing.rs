//! Cursor do sistema e cores de fundo (fundo escuro estilo desktop do macOS).

use smithay::{
    backend::{
        allocator::Fourcc,
        renderer::{
            element::{
                memory::{MemoryRenderBuffer, MemoryRenderBufferRenderElement},
                surface::WaylandSurfaceRenderElement,
                AsRenderElements, Kind,
            },
            Color32F, ImportAll, ImportMem, Renderer, Texture,
        },
    },
    input::pointer::CursorImageStatus,
    render_elements,
    utils::{Physical, Point, Scale, Transform},
};

/// Fundo quando não há janela (desktop vazio): cinza-azulado bem escuro, mac-like.
pub static CLEAR_COLOR: Color32F = Color32F::new(0.09, 0.09, 0.12, 1.0);
pub static CLEAR_COLOR_FULLSCREEN: Color32F = Color32F::new(0.0, 0.0, 0.0, 0.0);

/// Diameter (logical px) of the force-kill `×` badge on each overview card.
pub const OVERVIEW_CLOSE_BTN_SIZE: i32 = 24;

/// Render an anti-aliased circular `×` close/kill badge for overview cards.
/// `Fourcc::Argb8888` on little-endian x86_64 uses premultiplied `[B, G, R, A]` bytes.
pub fn create_overview_close_button_buffer(hovered: bool) -> MemoryRenderBuffer {
    let size = OVERVIEW_CLOSE_BTN_SIZE as usize;
    let mut pixels = vec![0u8; size * size * 4];
    let center = (size as f32 - 1.0) * 0.5;
    let radius = size as f32 * 0.5 - 0.8;
    let border_width = 1.25_f32;
    let arm_len = size as f32 * 0.21;
    let stroke_half = 1.05_f32;

    let (bg_r, bg_g, bg_b, bg_a) = if hovered {
        (220.0_f32, 53.0_f32, 69.0_f32, 0.96_f32)
    } else {
        (30.0_f32, 35.0_f32, 42.0_f32, 0.86_f32)
    };
    let (bd_r, bd_g, bd_b, bd_a) = if hovered {
        (255.0_f32, 255.0_f32, 255.0_f32, 0.55_f32)
    } else {
        (211.0_f32, 216.0_f32, 220.0_f32, 0.55_f32)
    };

    for y in 0..size {
        for x in 0..size {
            let dx = x as f32 - center;
            let dy = y as f32 - center;
            let dist = (dx * dx + dy * dy).sqrt();
            let circle_cov = (radius + 0.5 - dist).clamp(0.0, 1.0);
            if circle_cov <= 0.0 {
                continue;
            }

            // Base circle fill.
            let mut a = bg_a * circle_cov;
            let mut r = bg_r * a;
            let mut g = bg_g * a;
            let mut b = bg_b * a;

            // Subtle outer border ring.
            let inner_edge = radius - border_width;
            let ring_cov = ((dist - inner_edge + 0.5).clamp(0.0, 1.0)) * circle_cov;
            if ring_cov > 0.0 {
                let ra = bd_a * ring_cov;
                r = bd_r * ra + r * (1.0 - ra);
                g = bd_g * ra + g * (1.0 - ra);
                b = bd_b * ra + b * (1.0 - ra);
                a = ra + a * (1.0 - ra);
            }

            // Anti-aliased diagonal `×` cross.
            let d1 = line_segment_dist(dx, dy, -arm_len, -arm_len, arm_len, arm_len);
            let d2 = line_segment_dist(dx, dy, -arm_len, arm_len, arm_len, -arm_len);
            let cross_dist = d1.min(d2);
            let cross_cov = (stroke_half + 0.5 - cross_dist).clamp(0.0, 1.0);
            if cross_cov > 0.0 {
                let ca = cross_cov;
                r = 255.0 * ca + r * (1.0 - ca);
                g = 255.0 * ca + g * (1.0 - ca);
                b = 255.0 * ca + b * (1.0 - ca);
                a = ca + a * (1.0 - ca);
            }

            let idx = (y * size + x) * 4;
            pixels[idx] = b.round().clamp(0.0, 255.0) as u8;
            pixels[idx + 1] = g.round().clamp(0.0, 255.0) as u8;
            pixels[idx + 2] = r.round().clamp(0.0, 255.0) as u8;
            pixels[idx + 3] = (a * 255.0).round().clamp(0.0, 255.0) as u8;
        }
    }

    MemoryRenderBuffer::from_slice(
        &pixels,
        Fourcc::Argb8888,
        (OVERVIEW_CLOSE_BTN_SIZE, OVERVIEW_CLOSE_BTN_SIZE),
        1,
        Transform::Normal,
        None,
    )
}

fn line_segment_dist(px: f32, py: f32, ax: f32, ay: f32, bx: f32, by: f32) -> f32 {
    let abx = bx - ax;
    let aby = by - ay;
    let apx = px - ax;
    let apy = py - ay;
    let ab_len_sq = abx * abx + aby * aby;
    let t = if ab_len_sq > 0.0 {
        ((apx * abx + apy * aby) / ab_len_sq).clamp(0.0, 1.0)
    } else {
        0.0
    };
    let cx = ax + abx * t;
    let cy = ay + aby * t;
    ((px - cx) * (px - cx) + (py - cy) * (py - cy)).sqrt()
}

pub struct PointerElement {
    buffer: Option<MemoryRenderBuffer>,
    status: CursorImageStatus,
}

impl Default for PointerElement {
    fn default() -> Self {
        Self {
            buffer: Default::default(),
            status: CursorImageStatus::default_named(),
        }
    }
}

impl PointerElement {
    pub fn set_status(&mut self, status: CursorImageStatus) {
        self.status = status;
    }

    pub fn set_buffer(&mut self, buffer: MemoryRenderBuffer) {
        self.buffer = Some(buffer);
    }
}

render_elements! {
    pub PointerRenderElement<R> where R: ImportAll + ImportMem;
    Surface=WaylandSurfaceRenderElement<R>,
    Memory=MemoryRenderBufferRenderElement<R>,
}

impl<R: Renderer> std::fmt::Debug for PointerRenderElement<R> {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::Surface(arg0) => f.debug_tuple("Surface").field(arg0).finish(),
            Self::Memory(arg0) => f.debug_tuple("Memory").field(arg0).finish(),
            Self::_GenericCatcher(arg0) => f.debug_tuple("_GenericCatcher").field(arg0).finish(),
        }
    }
}

impl<T: Texture + Clone + Send + 'static, R> AsRenderElements<R> for PointerElement
where
    R: Renderer<TextureId = T> + ImportAll + ImportMem,
{
    type RenderElement = PointerRenderElement<R>;
    fn render_elements<E>(
        &self,
        renderer: &mut R,
        location: Point<i32, Physical>,
        scale: Scale<f64>,
        alpha: f32,
    ) -> Vec<E>
    where
        E: From<PointerRenderElement<R>>,
    {
        match &self.status {
            CursorImageStatus::Hidden => vec![],
            CursorImageStatus::Named(_) => {
                if let Some(buffer) = self.buffer.as_ref() {
                    vec![PointerRenderElement::<R>::from(
                        MemoryRenderBufferRenderElement::from_buffer(
                            renderer,
                            location.to_f64(),
                            buffer,
                            None,
                            None,
                            None,
                            Kind::Cursor,
                        )
                        .expect("Lost system pointer buffer"),
                    )
                    .into()]
                } else {
                    vec![]
                }
            }
            CursorImageStatus::Surface(surface) => {
                let elements: Vec<PointerRenderElement<R>> =
                    smithay::backend::renderer::element::surface::render_elements_from_surface_tree(
                        renderer,
                        surface,
                        location,
                        scale,
                        alpha,
                        Kind::Cursor,
                    );
                elements.into_iter().map(E::from).collect()
            }
        }
    }
}
