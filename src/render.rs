//! Renderização: Space do Smithay + cursor + DnD, com preview (Mission Control).

use smithay::{
    backend::renderer::{
        damage::{Error as OutputDamageTrackerError, OutputDamageTracker, RenderOutputResult},
        element::{
            surface::WaylandSurfaceRenderElement,
            utils::{
                ConstrainAlign, ConstrainScaleBehavior, CropRenderElement, RelocateRenderElement,
                RescaleRenderElement,
            },
            AsRenderElements, RenderElement,
        },
        Color32F, ImportAll, ImportMem, Renderer,
    },
    desktop::{
        layer_map_for_output,
        space::{constrain_space_element, ConstrainBehavior, ConstrainReference, Space, SpaceRenderElements},
        Window,
    },
    output::Output,
    utils::{Logical, Point, Rectangle, Scale, Size},
    wayland::shell::wlr_layer::Layer,
};

use crate::drawing::{PointerRenderElement, CLEAR_COLOR};

smithay::backend::renderer::element::render_elements! {
    pub CustomRenderElements<R> where
        R: ImportAll + ImportMem;
    Pointer=PointerRenderElement<R>,
    Surface=WaylandSurfaceRenderElement<R>,
}

impl<R: Renderer> std::fmt::Debug for CustomRenderElements<R> {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::Pointer(arg0) => f.debug_tuple("Pointer").field(arg0).finish(),
            Self::Surface(arg0) => f.debug_tuple("Surface").field(arg0).finish(),
            Self::_GenericCatcher(arg0) => f.debug_tuple("_GenericCatcher").field(arg0).finish(),
        }
    }
}

smithay::backend::renderer::element::render_elements! {
    pub OutputRenderElements<R, E> where R: ImportAll + ImportMem;
    Space=SpaceRenderElements<R, E>,
    Custom=CustomRenderElements<R>,
    Preview=CropRenderElement<RelocateRenderElement<RescaleRenderElement<WaylandSurfaceRenderElement<R>>>>,
}

impl<R: Renderer + ImportAll + ImportMem, E: RenderElement<R> + std::fmt::Debug> std::fmt::Debug
    for OutputRenderElements<R, E>
{
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::Space(arg0) => f.debug_tuple("Space").field(arg0).finish(),
            Self::Custom(arg0) => f.debug_tuple("Custom").field(arg0).finish(),
            Self::Preview(arg0) => f.debug_tuple("Preview").field(arg0).finish(),
            Self::_GenericCatcher(arg0) => f.debug_tuple("_GenericCatcher").field(arg0).finish(),
        }
    }
}

pub const OVERVIEW_COLS: usize = 3;
pub const OVERVIEW_ROWS: usize = 2;
pub const OVERVIEW_PER_PAGE: usize = OVERVIEW_COLS * OVERVIEW_ROWS;
pub const OVERVIEW_MARGIN_X: i32 = 48;
pub const OVERVIEW_MARGIN_Y: i32 = 56;
pub const OVERVIEW_GAP_X: i32 = 32;
pub const OVERVIEW_GAP_Y: i32 = 32;

fn overview_card_size(area: Rectangle<i32, Logical>) -> (i32, i32) {
    let cell_w = ((area.size.w - 2 * OVERVIEW_MARGIN_X - (OVERVIEW_COLS as i32 - 1) * OVERVIEW_GAP_X)
        / OVERVIEW_COLS as i32)
        .max(1);
    let cell_h = ((area.size.h - 2 * OVERVIEW_MARGIN_Y - (OVERVIEW_ROWS as i32 - 1) * OVERVIEW_GAP_Y)
        / OVERVIEW_ROWS as i32)
        .max(1);
    (cell_w, cell_h)
}

/// Maximum horizontal scroll offset (logical px) for the iPadOS-style 3x2 overview grid.
pub fn overview_max_scroll_x(area: Rectangle<i32, Logical>, count: usize) -> f64 {
    if count <= OVERVIEW_PER_PAGE {
        return 0.0;
    }
    let (cell_w, _) = overview_card_size(area);
    let max_col = (0..count)
        .map(|i| {
            let page = i / OVERVIEW_PER_PAGE;
            let in_page = i % OVERVIEW_PER_PAGE;
            page * OVERVIEW_COLS + (in_page % OVERVIEW_COLS)
        })
        .max()
        .unwrap_or(0);
    let total_cols = max_col + 1;
    let content_w = 2 * OVERVIEW_MARGIN_X
        + total_cols as i32 * cell_w
        + (total_cols as i32 - 1) * OVERVIEW_GAP_X;
    (content_w - area.size.w).max(0) as f64
}

/// Compute iPadOS-style 3x2 grid cell rectangles inside `area` for `count` windows,
/// paged horizontally when `count > 6` and shifted by `scroll_x`.
pub fn overview_grid_cells(
    area: Rectangle<i32, Logical>,
    count: usize,
    scroll_x: f64,
) -> Vec<Rectangle<i32, Logical>> {
    if count == 0 {
        return Vec::new();
    }
    let (cell_w, cell_h) = overview_card_size(area);
    let scroll = scroll_x
        .clamp(0.0, overview_max_scroll_x(area, count))
        .round() as i32;

    (0..count)
        .map(|i| {
            let page = i / OVERVIEW_PER_PAGE;
            let in_page = i % OVERVIEW_PER_PAGE;
            let col = page * OVERVIEW_COLS + (in_page % OVERVIEW_COLS);
            let row = in_page / OVERVIEW_COLS;
            let x = area.loc.x
                + OVERVIEW_MARGIN_X
                + (col as i32) * (cell_w + OVERVIEW_GAP_X)
                - scroll;
            let y = area.loc.y + OVERVIEW_MARGIN_Y + (row as i32) * (cell_h + OVERVIEW_GAP_Y);
            Rectangle::new(Point::from((x, y)), Size::from((cell_w, cell_h)))
        })
        .collect()
}

/// Window thumbnails (Mission Control) arranged in an iPadOS-style 3x2 grid
/// with margins between cards and horizontal scrolling when > 6 windows.
pub fn space_preview_elements<'a, R, C>(
    renderer: &'a mut R,
    space: &'a Space<Window>,
    output: &'a Output,
    overview_scroll_x: f64,
) -> impl Iterator<Item = C> + 'a
where
    R: Renderer + ImportAll + ImportMem,
    R::TextureId: Clone + 'static,
    C: From<CropRenderElement<RelocateRenderElement<RescaleRenderElement<WaylandSurfaceRenderElement<R>>>>> + 'a,
{
    let constrain_behavior = ConstrainBehavior {
        reference: ConstrainReference::BoundingBox,
        behavior: ConstrainScaleBehavior::Fit,
        align: ConstrainAlign::CENTER,
    };

    let elements_on_space = space.elements_for_output(output).count();
    let output_scale = output.current_scale().fractional_scale();
    let output_transform = output.current_transform();
    let output_size = output
        .current_mode()
        .map(|mode| {
            output_transform
                .transform_size(mode.size)
                .to_f64()
                .to_logical(output_scale)
        })
        .unwrap_or_default();

    let area = Rectangle::new(Point::from((0, 0)), output_size.to_i32_round());
    let cells = overview_grid_cells(area, elements_on_space, overview_scroll_x);

    space
        .elements_for_output(output)
        .zip(cells)
        .filter(move |(_, cell)| {
            cell.loc.x + cell.size.w > area.loc.x && cell.loc.x < area.loc.x + area.size.w
        })
        .flat_map(move |(window, constrain)| {
            constrain_space_element(
                renderer,
                window,
                constrain.loc,
                1.0,
                output_scale,
                constrain,
                constrain_behavior,
            )
        })
}

pub fn output_elements<R>(
    output: &Output,
    space: &Space<Window>,
    custom_elements: impl IntoIterator<Item = CustomRenderElements<R>>,
    renderer: &mut R,
    show_window_preview: bool,
    overview_scroll_x: f64,
) -> (Vec<OutputRenderElements<R, WaylandSurfaceRenderElement<R>>>, Color32F)
where
    R: Renderer + ImportAll + ImportMem,
    R::TextureId: Clone + 'static,
{
    let mut output_render_elements = custom_elements
        .into_iter()
        .map(OutputRenderElements::from)
        .collect::<Vec<_>>();

    if show_window_preview && space.elements_for_output(output).count() > 0 {
        // Mission Control: draw 3x2 cards on top of the background wallpaper layer.
        output_render_elements.extend(space_preview_elements(
            renderer,
            space,
            output,
            overview_scroll_x,
        ));
        let output_scale = output.current_scale().fractional_scale();
        let layer_map = layer_map_for_output(output);
        let bg_elements: Vec<_> = layer_map
            .layers_on(Layer::Background)
            .rev()
            .filter_map(|surface| layer_map.layer_geometry(surface).map(|geo| (geo.loc, surface)))
            .flat_map(|(loc, surface)| {
                AsRenderElements::<R>::render_elements::<WaylandSurfaceRenderElement<R>>(
                    surface,
                    renderer,
                    loc.to_physical_precise_round(output_scale),
                    Scale::from(output_scale),
                    1.0,
                )
                .into_iter()
                .map(|e| OutputRenderElements::Custom(CustomRenderElements::Surface(e)))
            })
            .collect();
        output_render_elements.extend(bg_elements);
        return (output_render_elements, CLEAR_COLOR);
    }

    let space_elements = smithay::desktop::space::space_render_elements::<_, Window, _>(
        renderer,
        [space],
        output,
        1.0,
    )
    .expect("output without mode?");
    output_render_elements.extend(space_elements.into_iter().map(OutputRenderElements::Space));

    (output_render_elements, CLEAR_COLOR)
}

#[allow(clippy::too_many_arguments)]
pub fn render_output<'a, 'd, R>(
    output: &'a Output,
    space: &'a Space<Window>,
    custom_elements: impl IntoIterator<Item = CustomRenderElements<R>>,
    renderer: &'a mut R,
    framebuffer: &'a mut R::Framebuffer<'_>,
    damage_tracker: &'d mut OutputDamageTracker,
    age: usize,
    show_window_preview: bool,
    overview_scroll_x: f64,
) -> Result<RenderOutputResult<'d>, OutputDamageTrackerError<R::Error>>
where
    R: Renderer + ImportAll + ImportMem,
    R::TextureId: Clone + 'static,
{
    let (elements, clear_color) = output_elements(
        output,
        space,
        custom_elements,
        renderer,
        show_window_preview,
        overview_scroll_x,
    );
    damage_tracker.render_output(renderer, framebuffer, age, &elements, clear_color)
}

#[cfg(test)]
mod tests {
    use super::{
        overview_grid_cells, overview_max_scroll_x, OVERVIEW_GAP_X, OVERVIEW_GAP_Y,
        OVERVIEW_MARGIN_X, OVERVIEW_MARGIN_Y, OVERVIEW_PER_PAGE,
    };
    use smithay::utils::{Logical, Point, Rectangle, Size};

    #[test]
    fn overview_grid_is_ipados_3x2_with_margins_and_horizontal_scroll() {
        let area = Rectangle::<i32, Logical>::new(Point::from((0, 0)), Size::from((1280, 800)));
        assert!(overview_grid_cells(area, 0, 0.0).is_empty());
        assert_eq!(overview_max_scroll_x(area, 0), 0.0);

        for count in 1..=12 {
            let cells = overview_grid_cells(area, count, 0.0);
            assert_eq!(cells.len(), count);
            let max_scroll = overview_max_scroll_x(area, count);
            if count <= OVERVIEW_PER_PAGE {
                assert_eq!(max_scroll, 0.0, "no scroll expected for count={count}");
                for cell in &cells {
                    assert!(cell.loc.x >= OVERVIEW_MARGIN_X);
                    assert!(cell.loc.y >= OVERVIEW_MARGIN_Y);
                    assert!(cell.loc.x + cell.size.w <= area.size.w - OVERVIEW_MARGIN_X);
                    assert!(cell.loc.y + cell.size.h <= area.size.h - OVERVIEW_MARGIN_Y);
                }
            } else {
                assert!(max_scroll > 0.0, "scroll expected for count={count}");
                let scrolled = overview_grid_cells(area, count, max_scroll);
                let last = scrolled.last().unwrap();
                assert!(last.loc.x >= area.loc.x);
                assert!(last.loc.x + last.size.w <= area.size.w);
            }

            // Ensure cards keep uniform 3x2 dimensions and never overlap.
            let first_size = cells[0].size;
            assert!(first_size.w > 0 && first_size.h > 0);
            for (i, cell) in cells.iter().enumerate() {
                assert_eq!(cell.size, first_size);
                for other in &cells[i + 1..] {
                    assert!(!cell.overlaps(*other), "cells overlap for count={count}");
                }
            }
            if count >= 2 {
                assert_eq!(cells[1].loc.x - (cells[0].loc.x + cells[0].size.w), OVERVIEW_GAP_X);
            }
            if count >= 4 {
                assert_eq!(cells[3].loc.y - (cells[0].loc.y + cells[0].size.h), OVERVIEW_GAP_Y);
            }
        }
    }
}
