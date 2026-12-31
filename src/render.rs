//! Renderização: Space do Smithay + cursor + DnD, com preview (Mission Control).

use smithay::{
    backend::renderer::{
        damage::{Error as OutputDamageTrackerError, OutputDamageTracker, RenderOutputResult},
        element::{
            memory::{MemoryRenderBuffer, MemoryRenderBufferRenderElement},
            solid::SolidColorRenderElement,
            surface::WaylandSurfaceRenderElement,
            utils::{
                ConstrainAlign, ConstrainScaleBehavior, CropRenderElement, RelocateRenderElement,
                RescaleRenderElement,
            },
            AsRenderElements, Id, Kind, RenderElement,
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

use crate::drawing::{PointerRenderElement, CLEAR_COLOR, OVERVIEW_CLOSE_BTN_SIZE};

smithay::backend::renderer::element::render_elements! {
    pub CustomRenderElements<R> where
        R: ImportAll + ImportMem;
    Pointer=PointerRenderElement<R>,
    Surface=WaylandSurfaceRenderElement<R>,
    Memory=MemoryRenderBufferRenderElement<R>,
    Solid=SolidColorRenderElement,
}

impl<R: Renderer> std::fmt::Debug for CustomRenderElements<R> {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::Pointer(arg0) => f.debug_tuple("Pointer").field(arg0).finish(),
            Self::Surface(arg0) => f.debug_tuple("Surface").field(arg0).finish(),
            Self::Memory(arg0) => f.debug_tuple("Memory").field(arg0).finish(),
            Self::Solid(arg0) => f.debug_tuple("Solid").field(arg0).finish(),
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
pub const OVERVIEW_CLOSE_BTN_INSET: i32 = 6;

/// Visual state for a card currently being dragged inside Mission Control.
#[derive(Debug, Clone, Copy)]
pub struct OverviewDragVisual {
    pub index: usize,
    pub loc: Point<i32, Logical>,
}

/// Overview rendering inputs passed from both DRM/udev and winit backends.
pub struct OverviewRenderParams<'a> {
    pub show_window_preview: bool,
    pub scroll_x: f64,
    pub selected: Option<usize>,
    pub pointer_loc: Point<f64, Logical>,
    pub drag: Option<OverviewDragVisual>,
    pub close_btn_normal: &'a MemoryRenderBuffer,
    pub close_btn_hover: &'a MemoryRenderBuffer,
}

#[inline]
fn overview_index_from_col_row(col: usize, row: usize) -> usize {
    (col / OVERVIEW_COLS) * OVERVIEW_PER_PAGE + row * OVERVIEW_COLS + (col % OVERVIEW_COLS)
}

/// Move selection inside the paged 3x2 Mission Control grid by `(dx, dy)`.
pub fn overview_grid_neighbor(idx: usize, count: usize, dx: i32, dy: i32) -> Option<usize> {
    if idx >= count || count == 0 {
        return None;
    }
    let page = idx / OVERVIEW_PER_PAGE;
    let in_page = idx % OVERVIEW_PER_PAGE;
    let col = page * OVERVIEW_COLS + (in_page % OVERVIEW_COLS);
    let row = in_page / OVERVIEW_COLS;

    if dx < 0 {
        if col == 0 {
            return None;
        }
        let target = overview_index_from_col_row(col - 1, row);
        return (target < count).then_some(target);
    }
    if dx > 0 {
        let target = overview_index_from_col_row(col + 1, row);
        if target < count {
            return Some(target);
        }
        if row == 1 {
            let fallback = overview_index_from_col_row(col + 1, 0);
            if fallback < count {
                return Some(fallback);
            }
        }
        return None;
    }
    if dy < 0 {
        return (row == 1).then(|| overview_index_from_col_row(col, 0));
    }
    if dy > 0 && row == 0 {
        let target = overview_index_from_col_row(col, 1);
        return (target < count).then_some(target);
    }
    None
}

/// Compute target slot when reordering the selected card in Mission Control via `Cmd+Arrows`.
/// Horizontal moves step linearly across row/page boundaries; vertical moves jump rows.
pub fn overview_reorder_target(idx: usize, count: usize, dx: i32, dy: i32) -> Option<usize> {
    if idx >= count || count <= 1 {
        return None;
    }
    if dx < 0 {
        return idx.checked_sub(1);
    }
    if dx > 0 {
        return (idx + 1 < count).then_some(idx + 1);
    }
    if dy != 0 {
        return overview_grid_neighbor(idx, count, 0, dy);
    }
    None
}

/// Rectangle (logical px) of the window thumbnail after `Fit` + `CENTER` scaling inside `cell`.
pub fn overview_preview_rect(
    cell: Rectangle<i32, Logical>,
    window_size: Size<i32, Logical>,
) -> Rectangle<i32, Logical> {
    if window_size.w <= 0 || window_size.h <= 0 || cell.size.w <= 0 || cell.size.h <= 0 {
        return cell;
    }
    let scale = (cell.size.w as f64 / window_size.w as f64)
        .min(cell.size.h as f64 / window_size.h as f64);
    let scaled_w = window_size.w as f64 * scale;
    let scaled_h = window_size.h as f64 * scale;
    let fitted_w = scaled_w.round().clamp(1.0, cell.size.w as f64) as i32;
    let fitted_h = scaled_h.round().clamp(1.0, cell.size.h as f64) as i32;
    let left_offset = ((cell.size.w as f64 - scaled_w) * 0.5).round() as i32;
    let top_offset = ((cell.size.h as f64 - scaled_h) * 0.5).round() as i32;
    Rectangle::new(
        Point::from((cell.loc.x + left_offset, cell.loc.y + top_offset)),
        Size::from((fitted_w, fitted_h)),
    )
}

/// Rectangle (logical px) for the top-right `×` force-kill button overlaid on an overview preview.
pub fn overview_close_button_rect(preview: Rectangle<i32, Logical>) -> Rectangle<i32, Logical> {
    let size = OVERVIEW_CLOSE_BTN_SIZE;
    let x = (preview.loc.x + preview.size.w - size - OVERVIEW_CLOSE_BTN_INSET).max(preview.loc.x);
    let y = preview.loc.y + OVERVIEW_CLOSE_BTN_INSET;
    Rectangle::new(Point::from((x, y)), Size::from((size, size)))
}

/// Return the grid slot index to drop a dragged card at `pos`.
/// Prefers the cell containing `pos`; otherwise picks the nearest cell center.
pub fn overview_drop_target_index(
    area: Rectangle<i32, Logical>,
    count: usize,
    scroll_x: f64,
    pos: Point<f64, Logical>,
) -> Option<usize> {
    let cells = overview_grid_cells(area, count, scroll_x);
    if cells.is_empty() {
        return None;
    }
    if let Some((idx, _)) = cells
        .iter()
        .enumerate()
        .find(|(_, cell)| cell.to_f64().contains(pos))
    {
        return Some(idx);
    }
    cells
        .iter()
        .enumerate()
        .min_by(|(_, a), (_, b)| {
            let acx = a.loc.x as f64 + a.size.w as f64 * 0.5;
            let acy = a.loc.y as f64 + a.size.h as f64 * 0.5;
            let bcx = b.loc.x as f64 + b.size.w as f64 * 0.5;
            let bcy = b.loc.y as f64 + b.size.h as f64 * 0.5;
            let da = (pos.x - acx).powi(2) + (pos.y - acy).powi(2);
            let db = (pos.x - bcx).powi(2) + (pos.y - bcy).powi(2);
            da.partial_cmp(&db).unwrap_or(std::cmp::Ordering::Equal)
        })
        .map(|(idx, _)| idx)
}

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
    overview: OverviewRenderParams<'_>,
) -> (Vec<OutputRenderElements<R, WaylandSurfaceRenderElement<R>>>, Color32F)
where
    R: Renderer + ImportAll + ImportMem,
    R::TextureId: Clone + Send + 'static,
{
    let mut output_render_elements = custom_elements
        .into_iter()
        .map(OutputRenderElements::from)
        .collect::<Vec<_>>();

    let windows: Vec<&Window> = space.elements_for_output(output).collect();
    if overview.show_window_preview && !windows.is_empty() {
        let constrain_behavior = ConstrainBehavior {
            reference: ConstrainReference::BoundingBox,
            behavior: ConstrainScaleBehavior::Fit,
            align: ConstrainAlign::CENTER,
        };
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
        let cells = overview_grid_cells(area, windows.len(), overview.scroll_x);

        // Front-to-back: dragged card renders first so it floats above all others.
        if let Some(drag) = overview.drag {
            if let (Some(window), Some(cell)) = (windows.get(drag.index), cells.get(drag.index)) {
                let constrain = Rectangle::new(drag.loc, cell.size);
                output_render_elements.extend(
                    constrain_space_element(
                        renderer,
                        *window,
                        constrain.loc,
                        1.0,
                        output_scale,
                        constrain,
                        constrain_behavior,
                    )
                    .map(OutputRenderElements::Preview),
                );
            }
        }

        // Remaining visible cards with top-right `×` force-kill badge above each card.
        for (idx, (window, cell)) in windows.iter().zip(cells.iter()).enumerate() {
            if overview.drag.is_some_and(|d| d.index == idx) {
                continue;
            }
            if cell.loc.x + cell.size.w <= area.loc.x || cell.loc.x >= area.loc.x + area.size.w {
                continue;
            }
            let preview = overview_preview_rect(*cell, window.bbox().size);
            let btn_rect = overview_close_button_rect(preview);
            let is_hovered =
                overview.drag.is_none() && btn_rect.to_f64().contains(overview.pointer_loc);
            let btn_buf = if is_hovered {
                overview.close_btn_hover
            } else {
                overview.close_btn_normal
            };
            if let Ok(elem) = MemoryRenderBufferRenderElement::from_buffer(
                renderer,
                btn_rect.loc.to_physical_precise_round(output_scale),
                btn_buf,
                None,
                None,
                None,
                Kind::Unspecified,
            ) {
                output_render_elements.push(OutputRenderElements::Custom(
                    CustomRenderElements::Memory(elem),
                ));
            }
            let is_selected = overview.selected == Some(idx);
            if is_selected {
                const BORDER_PX: i32 = 3;
                let outer_x = preview.loc.x - BORDER_PX;
                let outer_y = preview.loc.y - BORDER_PX;
                let outer_w = preview.size.w + 2 * BORDER_PX;
                let outer_h = preview.size.h + 2 * BORDER_PX;
                let border_color = Color32F::new(0.04, 0.52, 1.0, 0.95);
                let strips = [
                    // Top
                    Rectangle::new(Point::from((outer_x, outer_y)), Size::from((outer_w, BORDER_PX))),
                    // Bottom
                    Rectangle::new(
                        Point::from((outer_x, outer_y + outer_h - BORDER_PX)),
                        Size::from((outer_w, BORDER_PX)),
                    ),
                    // Left
                    Rectangle::new(
                        Point::from((outer_x, outer_y + BORDER_PX)),
                        Size::from((BORDER_PX, (outer_h - 2 * BORDER_PX).max(0))),
                    ),
                    // Right
                    Rectangle::new(
                        Point::from((outer_x + outer_w - BORDER_PX, outer_y + BORDER_PX)),
                        Size::from((BORDER_PX, (outer_h - 2 * BORDER_PX).max(0))),
                    ),
                ];
                for strip in strips {
                    let elem = SolidColorRenderElement::new(
                        Id::new(),
                        strip.to_physical_precise_round(output_scale),
                        0,
                        border_color,
                        Kind::Unspecified,
                    );
                    output_render_elements.push(OutputRenderElements::Custom(
                        CustomRenderElements::Solid(elem),
                    ));
                }
            }
            output_render_elements.extend(
                constrain_space_element(
                    renderer,
                    *window,
                    cell.loc,
                    1.0,
                    output_scale,
                    *cell,
                    constrain_behavior,
                )
                .map(OutputRenderElements::Preview),
            );
            if is_selected {
                let fill_color = Color32F::new(0.04, 0.52, 1.0, 0.12);
                let elem = SolidColorRenderElement::new(
                    Id::new(),
                    preview.to_physical_precise_round(output_scale),
                    0,
                    fill_color,
                    Kind::Unspecified,
                );
                output_render_elements.push(OutputRenderElements::Custom(
                    CustomRenderElements::Solid(elem),
                ));
            }
        }

        // Mission Control: draw 3x2 cards on top of the background wallpaper layer.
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
    overview: OverviewRenderParams<'_>,
) -> Result<RenderOutputResult<'d>, OutputDamageTrackerError<R::Error>>
where
    R: Renderer + ImportAll + ImportMem,
    R::TextureId: Clone + Send + 'static,
{
    let (elements, clear_color) = output_elements(
        output,
        space,
        custom_elements,
        renderer,
        overview,
    );
    damage_tracker.render_output(renderer, framebuffer, age, &elements, clear_color)
}

#[cfg(test)]
mod tests {
    use super::{
        overview_close_button_rect, overview_drop_target_index, overview_grid_cells,
        overview_grid_neighbor, overview_max_scroll_x, overview_preview_rect,
        overview_reorder_target, OVERVIEW_CLOSE_BTN_INSET, OVERVIEW_GAP_X, OVERVIEW_GAP_Y,
        OVERVIEW_MARGIN_X, OVERVIEW_MARGIN_Y, OVERVIEW_PER_PAGE,
    };
    use crate::drawing::{create_overview_close_button_buffer, OVERVIEW_CLOSE_BTN_SIZE};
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

    #[test]
    fn overview_preview_rect_fits_window_inside_cell() {
        let cell = Rectangle::<i32, Logical>::new(Point::from((48, 56)), Size::from((373, 328)));

        // 16:10 landscape window fills width and is vertically centered.
        let landscape = overview_preview_rect(cell, Size::from((1280, 800)));
        assert_eq!(landscape, Rectangle::new(Point::from((48, 103)), Size::from((373, 233))));

        // Portrait window fills height and is horizontally centered.
        let portrait = overview_preview_rect(cell, Size::from((600, 800)));
        assert_eq!(portrait.size, Size::from((246, 328)));
        assert_eq!(portrait.loc.y, cell.loc.y);
        assert_eq!(portrait.loc.x, cell.loc.x + 64);

        // Zero-sized window falls back to the outer cell.
        assert_eq!(overview_preview_rect(cell, Size::from((0, 0))), cell);
    }

    #[test]
    fn overview_close_button_is_inside_top_right_of_preview() {
        let cell = Rectangle::<i32, Logical>::new(Point::from((48, 56)), Size::from((373, 328)));
        let preview = overview_preview_rect(cell, Size::from((1280, 800)));
        let btn = overview_close_button_rect(preview);
        assert_eq!(btn.size.w, OVERVIEW_CLOSE_BTN_SIZE);
        assert_eq!(btn.size.h, OVERVIEW_CLOSE_BTN_SIZE);
        assert_eq!(
            btn.loc.x + btn.size.w,
            preview.loc.x + preview.size.w - OVERVIEW_CLOSE_BTN_INSET
        );
        assert_eq!(btn.loc.y, preview.loc.y + OVERVIEW_CLOSE_BTN_INSET);
        assert!(preview.contains_rect(btn));
        assert!(btn.loc.y > cell.loc.y + OVERVIEW_CLOSE_BTN_INSET);
    }

    #[test]
    fn overview_drop_target_index_maps_positions_to_expected_cells() {
        let area = Rectangle::<i32, Logical>::new(Point::from((0, 0)), Size::from((1280, 800)));
        assert_eq!(overview_drop_target_index(area, 0, 0.0, Point::from((10.0, 10.0))), None);

        let cells = overview_grid_cells(area, 4, 0.0);
        for (idx, cell) in cells.iter().enumerate() {
            let center = Point::from((
                cell.loc.x as f64 + cell.size.w as f64 * 0.5,
                cell.loc.y as f64 + cell.size.h as f64 * 0.5,
            ));
            assert_eq!(overview_drop_target_index(area, 4, 0.0, center), Some(idx));
        }

        // Far outside the top-left corner should snap to cell 0.
        assert_eq!(overview_drop_target_index(area, 4, 0.0, Point::from((0.0, 0.0))), Some(0));
    }

    #[test]
    fn overview_close_button_buffer_builds() {
        let _normal = create_overview_close_button_buffer(false);
        let _hover = create_overview_close_button_buffer(true);
    }

    #[test]
    fn overview_grid_neighbor_handles_single_and_multi_page_grids() {
        assert_eq!(overview_grid_neighbor(0, 0, 1, 0), None);
        assert_eq!(overview_grid_neighbor(0, 6, -1, 0), None);
        assert_eq!(overview_grid_neighbor(0, 6, 0, -1), None);
        assert_eq!(overview_grid_neighbor(0, 6, 1, 0), Some(1));
        assert_eq!(overview_grid_neighbor(1, 6, 1, 0), Some(2));
        assert_eq!(overview_grid_neighbor(2, 6, 1, 0), None);
        assert_eq!(overview_grid_neighbor(0, 6, 0, 1), Some(3));
        assert_eq!(overview_grid_neighbor(4, 6, 0, -1), Some(1));
        assert_eq!(overview_grid_neighbor(4, 6, 0, 1), None);
        assert_eq!(overview_grid_neighbor(5, 6, -1, 0), Some(4));

        // 8 windows: page 0 has [0,1,2 / 3,4,5], page 1 has [6,7 / -,-]
        assert_eq!(overview_grid_neighbor(2, 8, 1, 0), Some(6));
        assert_eq!(overview_grid_neighbor(6, 8, -1, 0), Some(2));
        assert_eq!(overview_grid_neighbor(5, 8, 1, 0), Some(6)); // row-1 fallback to page-2 row-0
        assert_eq!(overview_grid_neighbor(6, 8, 1, 0), Some(7));
        assert_eq!(overview_grid_neighbor(6, 8, 0, 1), None);
    }

    #[test]
    fn overview_reorder_target_moves_linearly_horizontally_and_jumps_rows_vertically() {
        assert_eq!(overview_reorder_target(0, 1, 1, 0), None);
        assert_eq!(overview_reorder_target(0, 8, -1, 0), None);
        assert_eq!(overview_reorder_target(0, 8, 1, 0), Some(1));
        assert_eq!(overview_reorder_target(2, 8, 1, 0), Some(3));
        assert_eq!(overview_reorder_target(5, 8, 1, 0), Some(6));
        assert_eq!(overview_reorder_target(6, 8, -1, 0), Some(5));
        assert_eq!(overview_reorder_target(7, 8, 1, 0), None);
        assert_eq!(overview_reorder_target(1, 8, 0, 1), Some(4));
        assert_eq!(overview_reorder_target(4, 8, 0, -1), Some(1));
        assert_eq!(overview_reorder_target(6, 8, 0, 1), None);
    }
}
