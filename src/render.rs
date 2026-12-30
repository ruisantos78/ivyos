//! Renderização: Space do Smithay + cursor + DnD, com preview (Mission Control).

use smithay::{
    backend::renderer::{
        damage::{Error as OutputDamageTrackerError, OutputDamageTracker, RenderOutputResult},
        element::{
            surface::WaylandSurfaceRenderElement,
            utils::{
                ConstrainAlign, ConstrainScaleBehavior, CropRenderElement, RelocateRenderElement,
                RescaleRenderElement,
            }, RenderElement,
        },
        Color32F, ImportAll, ImportMem, Renderer,
    },
    desktop::{
        space::{constrain_space_element, ConstrainBehavior, ConstrainReference, Space, SpaceRenderElements},
        Window,
    },
    output::Output,
    utils::{Logical, Point, Rectangle, Size},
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

pub const OVERVIEW_MAX_COLS: usize = 3;
pub const OVERVIEW_PADDING: i32 = 16;

/// Compute 3-column grid cell rectangles inside `area` for `count` windows.
pub fn overview_grid_cells(
    area: Rectangle<i32, Logical>,
    count: usize,
) -> Vec<Rectangle<i32, Logical>> {
    if count == 0 {
        return Vec::new();
    }
    let cols = count.min(OVERVIEW_MAX_COLS);
    let rows = count.div_ceil(cols);
    let cell_w = ((area.size.w - OVERVIEW_PADDING * (cols as i32 + 1)) / cols as i32).max(1);
    let cell_h = ((area.size.h - OVERVIEW_PADDING * (rows as i32 + 1)) / rows as i32).max(1);

    (0..count)
        .map(|i| {
            let col = i % cols;
            let row = i / cols;
            let x = area.loc.x + OVERVIEW_PADDING + (col as i32) * (cell_w + OVERVIEW_PADDING);
            let y = area.loc.y + OVERVIEW_PADDING + (row as i32) * (cell_h + OVERVIEW_PADDING);
            Rectangle::new(Point::from((x, y)), Size::from((cell_w, cell_h)))
        })
        .collect()
}

/// Window thumbnails (Mission Control) arranged in a 3-column grid.
pub fn space_preview_elements<'a, R, C>(
    renderer: &'a mut R,
    space: &'a Space<Window>,
    output: &'a Output,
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
    let cells = overview_grid_cells(area, elements_on_space);

    space
        .elements_for_output(output)
        .zip(cells)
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
        // Mission Control: mostra só as miniaturas (sem as janelas em tamanho real).
        output_render_elements.extend(space_preview_elements(renderer, space, output));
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
) -> Result<RenderOutputResult<'d>, OutputDamageTrackerError<R::Error>>
where
    R: Renderer + ImportAll + ImportMem,
    R::TextureId: Clone + 'static,
{
    let (elements, clear_color) =
        output_elements(output, space, custom_elements, renderer, show_window_preview);
    damage_tracker.render_output(renderer, framebuffer, age, &elements, clear_color)
}

#[cfg(test)]
mod tests {
    use super::{overview_grid_cells, OVERVIEW_MAX_COLS};
    use smithay::utils::{Logical, Point, Rectangle, Size};
    use std::collections::BTreeSet;

    #[test]
    fn overview_grid_layout_is_at_most_three_columns() {
        let area = Rectangle::<i32, Logical>::new(Point::from((0, 0)), Size::from((1280, 800)));
        assert!(overview_grid_cells(area, 0).is_empty());

        for count in 1..=7 {
            let cells = overview_grid_cells(area, count);
            assert_eq!(cells.len(), count);

            let distinct_x: BTreeSet<i32> = cells.iter().map(|c| c.loc.x).collect();
            let distinct_y: BTreeSet<i32> = cells.iter().map(|c| c.loc.y).collect();
            let expected_cols = count.min(OVERVIEW_MAX_COLS);
            let expected_rows = count.div_ceil(expected_cols);
            assert_eq!(distinct_x.len(), expected_cols);
            assert_eq!(distinct_y.len(), expected_rows);

            for (i, cell) in cells.iter().enumerate() {
                assert!(cell.size.w > 0 && cell.size.h > 0);
                assert!(cell.loc.x >= area.loc.x);
                assert!(cell.loc.y >= area.loc.y);
                assert!(cell.loc.x + cell.size.w <= area.loc.x + area.size.w);
                assert!(cell.loc.y + cell.size.h <= area.loc.y + area.size.h);

                for other in &cells[i + 1..] {
                    assert!(!cell.overlaps(*other), "cells overlap for count={count}");
                }
            }
        }
    }
}
