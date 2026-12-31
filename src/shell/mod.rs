//! Window manager estilo macOS: **Spaces fullscreen**.
//!
//! Modelo de dados:
//! - `workspaces`: lista de Spaces (desktops virtuais macOS). Cada Space tem
//!   uma pilha de janelas; a última é a focada (MRU, p/ Cmd+Tab alternar).
//! - Só a janela focada do Space ativo fica mapeada no `Space` do Smithay
//!   (fullscreen, em (0,0) do output). Durante a animação de troca de Space,
//!   a janela de origem e a de destino ficam mapeadas, deslizando juntas.
//! - Space vazio é removido (como no macOS), exceto o ativo e o mínimo de 1.

mod xdg;

use std::{
    cell::RefCell,
    time::{Duration, Instant},
};

use smithay::{
    backend::renderer::utils::on_commit_buffer_handler,
    desktop::{
        layer_map_for_output, LayerSurface, PopupKind, PopupManager, Space, Window,
        WindowSurfaceType,
    },
    input::pointer::{CursorImageStatus, CursorImageSurfaceData},
    output::Output,
    reexports::{
        wayland_protocols::xdg::shell::server::xdg_toplevel,
        wayland_server::{
            protocol::{wl_buffer::WlBuffer, wl_output, wl_surface::WlSurface},
            Client,
        },
    },
    utils::{IsAlive, Logical, Point, Rectangle, Size, SERIAL_COUNTER},
    wayland::{
        buffer::BufferHandler,
        compositor::{
            get_parent, is_sync_subsurface, with_states, with_surface_tree_upward,
            CompositorClientState, CompositorHandler, CompositorState, SurfaceAttributes,
            TraversalAction,
        },
        shell::{
            wlr_layer::{
                KeyboardInteractivity, Layer, LayerSurface as WlrLayerSurface,
                LayerSurfaceCachedState, LayerSurfaceData, WlrLayerShellHandler,
                WlrLayerShellState,
            },
            xdg::{PopupSurface, SurfaceCachedState, XdgToplevelSurfaceData},
        },
    },
};
use tracing::{debug, trace};

use crate::{
    state::{Backend, IvyState},
    ClientState,
};

#[derive(Debug, Default, Clone)]
pub struct Workspace {
    /// Pilha de janelas em ordem MRU (a última é a mais recente).
    pub windows: Vec<Window>,
    /// Janela focada deste Space. `None` = desktop vazio/minimizado
    /// (nenhum app em foco, mesmo havendo apps abertos).
    pub focused: Option<Window>,
}

/// Animação de troca de Space (deslize horizontal).
#[derive(Debug, Clone)]
pub struct Transition {
    pub from: Option<Window>,
    pub to: Option<Window>,
    /// +1 = próximo Space (destino entra da direita), -1 = anterior.
    pub dir: i32,
    pub start: Instant,
    pub duration_ms: u64,
    /// Progresso inicial/final da interpolação (gestos usam valores parciais).
    pub from_progress: f64,
    pub to_progress: f64,
}

impl Transition {
    pub fn progress_at(&self, now: Instant) -> f64 {
        if self.duration_ms == 0 {
            return self.to_progress;
        }
        let t = (now.duration_since(self.start).as_millis() as f64 / self.duration_ms as f64).clamp(0.0, 1.0);
        // ease-out cubic
        let eased = 1.0 - (1.0 - t).powi(3);
        self.from_progress + (self.to_progress - self.from_progress) * eased
    }
    pub fn finished(&self, now: Instant) -> bool {
        self.duration_ms == 0 || now.duration_since(self.start).as_millis() >= self.duration_ms as u128
    }
}

/// Estado de um swipe de trackpad em andamento (3/4 dedos).
#[derive(Debug, Clone)]
pub struct GestureState {
    pub fingers: u32,
    pub dx: f64,
    pub dy: f64,
    /// Space de destino previsto (peek), se o gesto for horizontal.
    pub target: Option<usize>,
    pub dir: i32,
    pub consumed: bool,
}

fn same_window(a: &Window, b: &Window) -> bool {
    a.toplevel()
        .map(|t| t.wl_surface())
        .zip(b.toplevel().map(|t| t.wl_surface()))
        .is_some_and(|(x, y)| x == y)
}

#[derive(Debug)]
pub struct DialogHints<'a> {
    pub has_parent: bool,
    pub app_id: &'a str,
    pub title: &'a str,
    pub min_size: Size<i32, Logical>,
    pub max_size: Size<i32, Logical>,
    pub output_size: Size<i32, Logical>,
    pub extra_patterns: &'a [String],
}

/// Decide whether a newly committed `xdg_toplevel` should open as a centered
/// floating dialog over its parent/active app instead of claiming a new Space.
pub fn should_open_as_dialog(hints: &DialogHints<'_>) -> bool {
    if hints.has_parent {
        return true;
    }

    let has_max = hints.max_size.w > 0 && hints.max_size.h > 0;
    let fixed_size = has_max
        && hints.min_size.w > 0
        && hints.min_size.h > 0
        && hints.min_size == hints.max_size;
    if fixed_size && (hints.max_size.w < hints.output_size.w || hints.max_size.h < hints.output_size.h)
    {
        return true;
    }
    if has_max
        && hints.max_size.w <= (hints.output_size.w * 85) / 100
        && hints.max_size.h <= (hints.output_size.h * 85) / 100
    {
        return true;
    }

    let app_id = hints.app_id.trim().to_ascii_lowercase();
    let title = hints.title.trim().to_ascii_lowercase();

    const DIALOG_APP_PATTERNS: &[&str] = &[
        "polkit",
        "pinentry",
        "xdg-desktop-portal",
        "gcr-prompter",
        "ssh-askpass",
        "zenity",
        "kdialog",
    ];
    if DIALOG_APP_PATTERNS.iter().any(|p| app_id.contains(p)) {
        return true;
    }

    const DIALOG_HOST_IDS: &[&str] = &[
        "chrome",
        "chromium",
        "brave",
        "vivaldi",
        "edge",
        "code",
        "code-oss",
        "codium",
        "cursor",
        "visual-studio-code",
        "electron",
    ];
    if DIALOG_HOST_IDS.iter().any(|b| app_id.contains(b))
        && (title.starts_with("extension:")
            || title.contains("do you want to save")
            || matches!(
                title.as_str(),
                "bitwarden"
                    | "open file"
                    | "open files"
                    | "open folder"
                    | "open workspace"
                    | "select file"
                    | "select folder"
                    | "save"
                    | "save file"
                    | "save files"
                    | "save as"
                    | "save workspace"
                    | "save changes"
                    | "confirm"
                    | "about"
                    | "process explorer"
                    | "issue reporter"
            ))
    {
        return true;
    }

    for pat in hints.extra_patterns {
        let p = pat.trim().to_ascii_lowercase();
        if !p.is_empty() && (app_id.contains(&p) || title.contains(&p)) {
            return true;
        }
    }

    false
}

/// Center a dialog of `win_size` inside `area`, clamped so its origin stays inside `area`.
pub fn dialog_center_location(
    area: Rectangle<i32, Logical>,
    win_size: Size<i32, Logical>,
) -> Point<i32, Logical> {
    let x = area.loc.x + ((area.size.w - win_size.w.max(0)) / 2).max(0);
    let y = area.loc.y + ((area.size.h - win_size.h.max(0)) / 2).max(0);
    Point::from((x, y))
}

#[derive(Default)]
pub struct SurfaceData {
    pub geometry: Option<Rectangle<i32, Logical>>,
}

impl<BackendData: Backend> BufferHandler for IvyState<BackendData> {
    fn buffer_destroyed(&mut self, _buffer: &WlBuffer) {}
}

impl<BackendData: Backend> CompositorHandler for IvyState<BackendData> {
    fn compositor_state(&mut self) -> &mut CompositorState {
        &mut self.compositor_state
    }
    fn client_compositor_state<'a>(&self, client: &'a Client) -> &'a CompositorClientState {
        &client.get_data::<ClientState>().unwrap().compositor_state
    }

    fn commit(&mut self, surface: &WlSurface) {
        on_commit_buffer_handler::<Self>(surface);
        self.backend_data.early_import(surface);

        if !is_sync_subsurface(surface) {
            let mut root = surface.clone();
            while let Some(parent) = get_parent(&root) {
                root = parent;
            }
            if let Some(window) = self.window_for_surface(&root) {
                window.on_commit();

                if &root == surface {
                    let buffer_offset = with_states(surface, |states| {
                        states
                            .cached_state
                            .get::<SurfaceAttributes>()
                            .current()
                            .buffer_delta
                            .take()
                    });

                    // Só reposiciona se estiver mapeada (focada/em transição).
                    if let Some(buffer_offset) = buffer_offset {
                        if let Some(current_loc) = self.space.element_location(&window) {
                            self.space.map_element(window, current_loc + buffer_offset, false);
                        }
                    }
                }
            }
        }
        self.popups.commit(surface);

        if matches!(&self.cursor_status, CursorImageStatus::Surface(cursor_surface) if cursor_surface == surface)
        {
            with_states(surface, |states| {
                let cursor_image_attributes = states.data_map.get::<CursorImageSurfaceData>();

                if let Some(mut cursor_image_attributes) =
                    cursor_image_attributes.map(|attrs| attrs.lock().unwrap())
                {
                    let buffer_delta = states
                        .cached_state
                        .get::<SurfaceAttributes>()
                        .current()
                        .buffer_delta
                        .take();
                    if let Some(buffer_delta) = buffer_delta {
                        trace!(hotspot = ?cursor_image_attributes.hotspot, ?buffer_delta, "decrementing cursor hotspot");
                        cursor_image_attributes.hotspot -= buffer_delta;
                    }
                }
            });
        }

        if matches!(&self.dnd_icon, Some(icon) if &icon.surface == surface) {
            let dnd_icon = self.dnd_icon.as_mut().unwrap();
            with_states(&dnd_icon.surface, |states| {
                let buffer_delta = states
                    .cached_state
                    .get::<SurfaceAttributes>()
                    .current()
                    .buffer_delta
                    .take()
                    .unwrap_or_default();
                trace!(offset = ?dnd_icon.offset, ?buffer_delta, "moving dnd offset");
                dnd_icon.offset += buffer_delta;
            });
        }

        if let Some(pos) = self
            .pending_toplevels
            .iter()
            .position(|w| w.toplevel().is_some_and(|t| t.wl_surface() == surface))
        {
            let window = self.pending_toplevels.remove(pos);
            let (as_dialog, parent) = self.classify_window_as_dialog(&window);
            if as_dialog {
                self.add_dialog(window, parent);
            } else {
                self.add_window(window);
            }
        } else {
            self.maybe_promote_late_dialog(surface);
        }

        let window = self.window_for_surface(surface);
        let window_cfg = window.as_ref().map(|w| {
            (
                self.window_area_for(w).size,
                self.is_window_fullscreen(w),
                self.is_window_dialog(w),
            )
        });
        let zone_changed = ensure_initial_configure(
            surface,
            &self.space,
            &mut self.popups,
            window.as_ref(),
            window_cfg,
        );
        if zone_changed && self.transition.is_none() && !self.show_window_preview {
            self.map_active_focused();
        }
        if let Some(ref w) = window {
            if self.is_window_dialog(w)
                && self.transition.is_none()
                && !self.show_window_preview
                && self.space.element_location(w).is_some()
            {
                let desired = self.dialog_location(w);
                if self.space.element_location(w) != Some(desired) {
                    let is_focused = self
                        .focused_window()
                        .is_some_and(|f| same_window(&f, w));
                    self.space.map_element(w.clone(), desired, is_focused);
                }
            }
        }
        // Auto-focus exclusive Top/Overlay layer surfaces (e.g. Walker, fuzzel)
        // as soon as they commit a buffer, and restore app focus when hidden.
        let layer_info = self.space.outputs().find_map(|o| {
            let map = layer_map_for_output(o);
            let _layer = map.layer_for_surface(surface, WindowSurfaceType::TOPLEVEL)?;
            let cached = with_states(surface, |states| {
                *states.cached_state.get::<LayerSurfaceCachedState>().current()
            });
            Some((cached.layer, cached.keyboard_interactivity))
        });
        if let Some((layer, interactivity)) = layer_info {
            if matches!(layer, Layer::Top | Layer::Overlay) {
                let has_buffer = surface_has_buffer(surface);
                if interactivity == KeyboardInteractivity::Exclusive && has_buffer {
                    if let Some(keyboard) = self.seat.get_keyboard() {
                        if keyboard.current_focus().as_ref() != Some(surface) {
                            let serial = SERIAL_COUNTER.next_serial();
                            keyboard.set_focus(self, Some(surface.clone()), serial);
                        }
                    }
                } else if (interactivity == KeyboardInteractivity::None || !has_buffer)
                    && self
                        .seat
                        .get_keyboard()
                        .and_then(|kb| kb.current_focus())
                        .as_ref()
                        == Some(surface)
                {
                    self.refocus_active_window();
                }
            }
        }
        self.sync_close_button_watchers();
    }
}

impl<BackendData: Backend> WlrLayerShellHandler for IvyState<BackendData> {
    fn shell_state(&mut self) -> &mut WlrLayerShellState {
        &mut self.layer_shell_state
    }

    fn new_layer_surface(
        &mut self,
        surface: WlrLayerSurface,
        wl_output: Option<wl_output::WlOutput>,
        _layer: Layer,
        namespace: String,
    ) {
        let output = wl_output
            .as_ref()
            .and_then(Output::from_resource)
            .unwrap_or_else(|| self.space.outputs().next().unwrap().clone());
        {
            let mut map = layer_map_for_output(&output);
            map.map_layer(&LayerSurface::new(surface, namespace)).unwrap();
        }
        // Barra nova já nasce escondida se o ponteiro estiver longe do topo.
        let pos = self.pointer.current_location();
        self.update_menu_bar_visibility_at(pos);
    }

    fn new_popup(&mut self, _parent: WlrLayerSurface, popup: PopupSurface) {
        self.unconstrain_popup(&popup);
        if let Err(err) = self.popups.track_popup(PopupKind::Xdg(popup)) {
            tracing::warn!(?err, "falha ao rastrear popup de layer");
        }
    }

    fn layer_destroyed(&mut self, surface: WlrLayerSurface) {
        let mut closed_launchpad = false;
        if let Some((mut map, layer)) = self.space.outputs().find_map(|o| {
            let map = layer_map_for_output(o);
            let layer = map
                .layers()
                .find(|&layer| layer.layer_surface() == &surface)
                .cloned();
            layer.map(|layer| (map, layer))
        }) {
            if layer.namespace() == "ivy-launchpad" {
                closed_launchpad = true;
            }
            map.unmap_layer(&layer);
            map.arrange();
        }
        // Drop reference if it was hidden by autohide.
        self.hidden_menu_layers.retain(|(_, l)| {
            if l.layer_surface() == &surface {
                if l.namespace() == "ivy-launchpad" {
                    closed_launchpad = true;
                }
                false
            } else {
                true
            }
        });
        if closed_launchpad {
            self.show_installed_apps_overview = false;
        }
        // Return keyboard focus to the active Space's focused window.
        self.refocus_active_window();
    }
}

impl<BackendData: Backend> IvyState<BackendData> {
    pub fn window_for_surface(&self, surface: &WlSurface) -> Option<Window> {
        self.pending_toplevels
            .iter()
            .find(|w| w.toplevel().is_some_and(|t| t.wl_surface() == surface))
            .cloned()
            .or_else(|| {
                self.workspaces
                    .iter()
                    .flat_map(|ws| ws.windows.iter())
                    .find(|w| w.toplevel().is_some_and(|t| t.wl_surface() == surface))
                    .cloned()
            })
            .or_else(|| {
                self.space
                    .elements()
                    .find(|w| w.toplevel().is_some_and(|t| t.wl_surface() == surface))
                    .cloned()
            })
    }

    pub fn is_dialog_surface(&self, surface: &WlSurface) -> bool {
        self.dialog_windows.contains_key(surface)
    }

    pub fn is_window_dialog(&self, window: &Window) -> bool {
        window
            .toplevel()
            .is_some_and(|t| self.is_dialog_surface(t.wl_surface()))
    }

    pub fn dialog_location(&self, window: &Window) -> Point<i32, Logical> {
        dialog_center_location(self.maximized_area(), window.geometry().size)
    }

    /// Return the primary non-dialog window for workspace `idx` (used as the base layer
    /// behind floating dialogs, during Space slides, and in Mission Control).
    pub fn base_window_in(&self, idx: usize) -> Option<Window> {
        let ws = self.workspaces.get(idx)?;
        if let Some(focused) = ws.focused.as_ref().filter(|w| w.alive()) {
            if !self.is_window_dialog(focused) {
                return Some(focused.clone());
            }
            if let Some(parent_surf) = focused
                .toplevel()
                .and_then(|t| self.dialog_windows.get(t.wl_surface()))
                .and_then(|p| p.as_ref())
            {
                if let Some(parent_win) = ws
                    .windows
                    .iter()
                    .find(|w| w.alive() && !self.is_window_dialog(w) && w.toplevel().is_some_and(|t| t.wl_surface() == parent_surf))
                {
                    return Some(parent_win.clone());
                }
            }
        }
        ws.windows
            .iter()
            .rev()
            .find(|w| w.alive() && !self.is_window_dialog(w))
            .cloned()
    }

    fn classify_window_as_dialog(&self, window: &Window) -> (bool, Option<WlSurface>) {
        let Some(toplevel) = window.toplevel() else {
            return (false, None);
        };
        let parent = toplevel.parent();
        let surface = toplevel.wl_surface();
        let (app_id, title, min_size, max_size) = with_states(surface, |states| {
            let (app_id, title) = states
                .data_map
                .get::<XdgToplevelSurfaceData>()
                .map(|d| {
                    let g = d.lock().unwrap();
                    (
                        g.app_id.clone().unwrap_or_default(),
                        g.title.clone().unwrap_or_default(),
                    )
                })
                .unwrap_or_default();
            let mut binding = states.cached_state.get::<SurfaceCachedState>();
            let cached = binding.current();
            (app_id, title, cached.min_size, cached.max_size)
        });
        let output_size = self.maximized_area().size;
        let as_dialog = should_open_as_dialog(&DialogHints {
            has_parent: parent.is_some(),
            app_id: &app_id,
            title: &title,
            min_size,
            max_size,
            output_size,
            extra_patterns: &self.config.behavior.dialog_rules,
        });
        debug!(
            app_id = %app_id,
            title = %title,
            has_parent = parent.is_some(),
            ?min_size,
            ?max_size,
            as_dialog,
            "classified new toplevel"
        );
        (as_dialog, parent)
    }

    pub fn workspace_index_of(&self, window: &Window) -> Option<usize> {
        self.workspaces
            .iter()
            .position(|ws| ws.windows.iter().any(|w| same_window(w, window)))
    }

    pub fn focused_window(&self) -> Option<Window> {
        self.focused_window_in(self.active_workspace)
    }

    pub fn focused_window_in(&self, idx: usize) -> Option<Window> {
        let ws = self.workspaces.get(idx)?;
        ws.focused
            .clone()
            .filter(|w| w.alive() && ws.windows.iter().any(|x| same_window(x, w)))
    }

    pub fn output_geometry_first(&self) -> Option<Rectangle<i32, Logical>> {
        let output = self.space.outputs().next()?;
        self.space.output_geometry(output)
    }

    pub fn output_area(&self) -> Rectangle<i32, Logical> {
        self.output_geometry_first()
            .unwrap_or_else(|| Rectangle::new((0, 0).into(), (1280, 800).into()))
    }

    pub fn maximized_area(&self) -> Rectangle<i32, Logical> {
        let Some(output) = self.space.outputs().next() else {
            return Rectangle::new((0, 0).into(), (1280, 800).into());
        };
        let Some(output_geo) = self.space.output_geometry(output) else {
            return Rectangle::new((0, 0).into(), (1280, 800).into());
        };
        if self.config.behavior.autohide_menu_bar {
            return output_geo;
        }
        let zone = layer_map_for_output(output).non_exclusive_zone();
        if zone.size.w > 0 && zone.size.h > 0 {
            Rectangle::new(output_geo.loc + zone.loc, zone.size)
        } else {
            output_geo
        }
    }

    pub fn is_window_fullscreen(&self, window: &Window) -> bool {
        window
            .toplevel()
            .is_some_and(|t| self.fullscreen_windows.iter().any(|s| s == t.wl_surface()))
    }

    pub fn active_window_is_fullscreen(&self) -> bool {
        self.focused_window()
            .is_some_and(|w| self.is_window_fullscreen(&w))
    }

    pub fn window_area_for(&self, window: &Window) -> Rectangle<i32, Logical> {
        if self.is_window_fullscreen(window) {
            self.output_area()
        } else {
            self.maximized_area()
        }
    }

    /// Configure a window as `Maximized`, `Fullscreen`, or floating dialog
    /// (natural size bounded to the usable area, no maximized/fullscreen states).
    pub fn configure_window(&self, window: &Window) {
        let Some(toplevel) = window.toplevel() else { return };
        if self.is_window_dialog(window) {
            let area = self.maximized_area();
            toplevel.with_pending_state(|state| {
                state.size = None;
                state.bounds = Some(area.size);
                state.states.unset(xdg_toplevel::State::Maximized);
                state.states.unset(xdg_toplevel::State::Fullscreen);
                state.states.unset(xdg_toplevel::State::Resizing);
            });
            if toplevel.is_initial_configure_sent() {
                toplevel.send_pending_configure();
            }
            return;
        }
        let fullscreen = self.is_window_fullscreen(window);
        let area = self.window_area_for(window);
        toplevel.with_pending_state(|state| {
            state.size = Some(area.size);
            state.bounds = Some(area.size);
            if fullscreen {
                state.states.set(xdg_toplevel::State::Fullscreen);
                state.states.unset(xdg_toplevel::State::Maximized);
            } else {
                state.states.set(xdg_toplevel::State::Maximized);
                state.states.unset(xdg_toplevel::State::Fullscreen);
            }
            state.states.unset(xdg_toplevel::State::Resizing);
        });
        if toplevel.is_initial_configure_sent() {
            toplevel.send_pending_configure();
        }
    }

    /// Alterna o estado de fullscreen explícito de uma janela (ex.: F11 ou vídeo).
    pub fn set_window_fullscreen(&mut self, window: &Window, fullscreen: bool) {
        let Some(surface) = window.toplevel().map(|t| t.wl_surface().clone()) else {
            return;
        };
        if fullscreen {
            if !self.fullscreen_windows.iter().any(|s| s == &surface) {
                self.fullscreen_windows.push(surface);
            }
        } else {
            self.fullscreen_windows.retain(|s| s != &surface);
        }
        let pos = self.pointer.current_location();
        self.update_menu_bar_visibility_at(pos);
        if self.transition.is_none() && !self.show_window_preview {
            self.map_active_focused();
        } else {
            self.configure_window(window);
        }
    }

    fn set_keyboard_focus(&mut self, window: Option<&Window>) {
        let serial = SERIAL_COUNTER.next_serial();
        let keyboard = self.seat.get_keyboard().unwrap();
        match window.and_then(|w| w.toplevel().map(|t| t.wl_surface().clone())) {
            Some(surface) => keyboard.set_focus(self, Some(surface), serial),
            None => keyboard.set_focus(self, Option::<WlSurface>::None, serial),
        }
    }

    /// Foca a janela do Space ativo (sem animação). Se ela estiver mapeada
    /// durante uma transição, apenas termina a transição na hora.
    pub fn refocus_active_window(&mut self) {
        self.finish_transition_instant();
        let focused = self.focused_window();
        self.map_active_focused();
        self.set_keyboard_focus(focused.as_ref());
        self.sync_close_button_watchers();
    }

    /// Map the active Space's base window (maximized/fullscreen) and any open
    /// floating dialogs centered on top of it, unmapping everything else.
    pub fn map_active_focused(&mut self) {
        let pos = self.pointer.current_location();
        self.update_menu_bar_visibility_at(pos);
        let focused = self.focused_window();
        let base = self.base_window_in(self.active_workspace);
        let mut dialogs: Vec<Window> = self
            .workspaces
            .get(self.active_workspace)
            .map(|ws| {
                ws.windows
                    .iter()
                    .filter(|w| w.alive() && self.is_window_dialog(w))
                    .cloned()
                    .collect()
            })
            .unwrap_or_default();
        if let Some(ref f) = focused {
            if let Some(idx) = dialogs.iter().position(|d| same_window(d, f)) {
                let d = dialogs.remove(idx);
                dialogs.push(d);
            }
        }

        let mapped: Vec<Window> = self.space.elements().cloned().collect();
        for window in &mapped {
            let keep = base.as_ref().is_some_and(|b| same_window(b, window))
                || dialogs.iter().any(|d| same_window(d, window));
            if !keep {
                window.set_activated(false);
                if let Some(t) = window.toplevel() {
                    if t.is_initial_configure_sent() {
                        t.send_pending_configure();
                    }
                }
                self.space.unmap_elem(window);
            }
        }
        if let Some(ref window) = base {
            let area = self.window_area_for(window);
            let active = focused.as_ref().is_some_and(|f| same_window(f, window));
            self.space.map_element(window.clone(), area.loc, active);
            self.configure_window(window);
        }
        for dialog in &dialogs {
            let loc = self.dialog_location(dialog);
            let active = focused.as_ref().is_some_and(|f| same_window(f, dialog));
            self.space.map_element(dialog.clone(), loc, active);
            self.configure_window(dialog);
        }
        self.sync_close_button_watchers();
    }

    /// Garante que exista um Space com índice `idx` (cria vazios no fim).
    pub fn ensure_workspace(&mut self, idx: usize) {
        while self.workspaces.len() <= idx {
            self.workspaces.push(Workspace::default());
        }
    }

    pub fn is_recent_window(&self, surface: &WlSurface) -> bool {
        self.window_created_at
            .get(surface)
            .is_some_and(|t| t.elapsed() <= Duration::from_secs(2))
    }

    pub fn maybe_promote_late_dialog(&mut self, surface: &WlSurface) {
        if self
            .pending_toplevels
            .iter()
            .any(|w| w.toplevel().is_some_and(|t| t.wl_surface() == surface))
        {
            return;
        }
        if self.is_dialog_surface(surface) || !self.is_recent_window(surface) {
            return;
        }
        let Some(window) = self.window_for_surface(surface) else {
            return;
        };
        let (as_dialog, parent) = self.classify_window_as_dialog(&window);
        if as_dialog {
            self.promote_window_to_dialog(&window, parent);
        }
    }

    fn window_client_pid(&self, window: &Window) -> Option<i32> {
        use smithay::reexports::wayland_server::Resource;
        let toplevel = window.toplevel()?;
        let client = self
            .display_handle
            .get_client(toplevel.wl_surface().id())
            .ok()?;
        let creds = client.get_credentials(&self.display_handle).ok()?;
        (creds.pid > 1).then_some(creds.pid)
    }

    fn resolve_dialog_parent(
        &self,
        window: &Window,
        explicit_parent: Option<WlSurface>,
        fallback_prev_space: bool,
    ) -> (Option<WlSurface>, Option<usize>) {
        if let Some(ref parent_surf) = explicit_parent {
            if let Some(p_ws) = self
                .window_for_surface(parent_surf)
                .and_then(|pw| self.workspace_index_of(&pw))
            {
                return (Some(parent_surf.clone()), Some(p_ws));
            }
        }

        let cur_ws = self.workspace_index_of(window);

        if let Some(pid) = self.window_client_pid(window) {
            let mut candidate_spaces: Vec<usize> = Vec::with_capacity(self.workspaces.len());
            if self.active_workspace < self.workspaces.len() {
                candidate_spaces.push(self.active_workspace);
            }
            if let Some(c) = cur_ws {
                if c > 0 {
                    let prev = c - 1;
                    if !candidate_spaces.contains(&prev) {
                        candidate_spaces.push(prev);
                    }
                }
            }
            for idx in (0..self.workspaces.len()).rev() {
                if !candidate_spaces.contains(&idx) {
                    candidate_spaces.push(idx);
                }
            }

            for ws_idx in candidate_spaces {
                let Some(ws) = self.workspaces.get(ws_idx) else {
                    continue;
                };
                if let Some(parent_win) = ws.windows.iter().rev().find(|w| {
                    w.alive()
                        && !same_window(w, window)
                        && !self.is_window_dialog(w)
                        && self.window_client_pid(w) == Some(pid)
                }) {
                    let parent_surf = parent_win
                        .toplevel()
                        .map(|t| t.wl_surface().clone());
                    return (parent_surf, Some(ws_idx));
                }
            }
        }

        if fallback_prev_space {
            if let Some(c) = cur_ws {
                if c > 0
                    && self.workspaces[c].windows.len() == 1
                    && !self.workspaces[c - 1].windows.is_empty()
                {
                    return (explicit_parent, Some(c - 1));
                }
            }
        }

        (explicit_parent, None)
    }

    /// Open a window as a centered floating dialog on its parent's Space (or active Space).
    pub fn add_dialog(&mut self, window: Window, parent: Option<WlSurface>) {
        self.finish_transition_instant();
        let Some(surface) = window.toplevel().map(|t| t.wl_surface().clone()) else {
            return;
        };
        let (resolved_parent, parent_ws) = self.resolve_dialog_parent(&window, parent, false);
        self.dialog_windows.insert(surface, resolved_parent);
        let target_ws = parent_ws.unwrap_or(self.active_workspace);
        self.ensure_workspace(target_ws);
        self.active_workspace = target_ws;
        self.show_window_preview = false;
        let ws = &mut self.workspaces[target_ws];
        ws.windows.retain(|w| !same_window(w, &window));
        ws.windows.push(window.clone());
        ws.focused = Some(window.clone());
        self.map_active_focused();
        self.set_keyboard_focus(Some(&window));
        self.sync_close_button_watchers();
        debug!(space = target_ws, "dialog added over parent window");
    }

    /// Promote an already-created window to a floating dialog when `set_parent` or
    /// late dialog metadata (title, app_id, size constraints) arrives after first commit.
    pub fn promote_window_to_dialog(&mut self, window: &Window, explicit_parent: Option<WlSurface>) {
        let Some(surface) = window.toplevel().map(|t| t.wl_surface().clone()) else {
            return;
        };
        let (resolved_parent, parent_ws) =
            self.resolve_dialog_parent(window, explicit_parent, true);
        self.dialog_windows.insert(surface.clone(), resolved_parent);
        self.fullscreen_windows.retain(|s| s != &surface);

        let cur_ws = self.workspace_index_of(window);
        if let (Some(c), Some(p)) = (cur_ws, parent_ws) {
            if c != p {
                self.finish_transition_instant();
                self.workspaces[c].windows.retain(|w| !same_window(w, window));
                if self.workspaces[c]
                    .focused
                    .as_ref()
                    .is_some_and(|f| same_window(f, window))
                {
                    self.workspaces[c].focused = self.workspaces[c].windows.last().cloned();
                }
                self.workspaces[p].windows.retain(|w| !same_window(w, window));
                self.workspaces[p].windows.push(window.clone());
                self.workspaces[p].focused = Some(window.clone());
                self.active_workspace = p;
                self.cleanup_empty_spaces();
            }
        }
        self.map_active_focused();
        self.set_keyboard_focus(Some(window));
        self.sync_close_button_watchers();
        debug!("promoted window to floating dialog");
    }

    /// Registra uma janela nova: no Space vazio atual ou num Space dedicado.
    pub fn add_window(&mut self, window: Window) {
        self.finish_transition_instant();
        if self.workspaces[self.active_workspace].windows.is_empty() {
            let ws = &mut self.workspaces[self.active_workspace];
            ws.windows.push(window.clone());
            ws.focused = Some(window.clone());
            self.map_active_focused();
            self.set_keyboard_focus(Some(&window));
        } else {
            let from = self.focused_window();
            let new_idx = self.active_workspace + 1;
            self.workspaces.insert(
                new_idx,
                Workspace {
                    windows: vec![window.clone()],
                    focused: Some(window.clone()),
                },
            );
            self.active_workspace = new_idx;
            self.show_window_preview = false;
            self.start_transition(from, Some(window.clone()), 1, 0.0, 1.0);
            self.set_keyboard_focus(Some(&window));
        }
        self.sync_close_button_watchers();
        debug!(spaces = self.workspaces.len(), "janela adicionada ao Space {}", self.active_workspace);
    }

    /// Move uma janela para um Space próprio quando ela é maximizada/fullscreen.
    pub fn move_window_to_dedicated_space(&mut self, window: &Window) {
        self.finish_transition_instant();
        let Some(idx) = self.workspace_index_of(window) else {
            return;
        };
        if self.workspaces[idx].windows.len() <= 1 {
            return;
        }
        self.workspaces[idx]
            .windows
            .retain(|w| !same_window(w, window));
        if self.workspaces[idx]
            .focused
            .as_ref()
            .is_some_and(|f| same_window(f, window))
        {
            self.workspaces[idx].focused = self.workspaces[idx].windows.last().cloned();
        }
        let new_idx = idx + 1;
        self.workspaces.insert(
            new_idx,
            Workspace {
                windows: vec![window.clone()],
                focused: Some(window.clone()),
            },
        );
        if idx == self.active_workspace {
            let from = self.workspaces[idx].focused.clone();
            self.active_workspace = new_idx;
            self.show_window_preview = false;
            self.start_transition(from, Some(window.clone()), 1, 0.0, 1.0);
            self.set_keyboard_focus(Some(window));
        } else if new_idx <= self.active_workspace {
            self.active_workspace += 1;
        }
    }

    /// Foca uma janela (troca de Space se necessário, com animação).
    pub fn activate_window(&mut self, window: Window) {
        self.finish_transition_instant();
        let Some(idx) = self.workspace_index_of(&window) else {
            return;
        };
        // MRU: joga para o fim da pilha e marca como focada.
        let ws = &mut self.workspaces[idx];
        if let Some(pos) = ws.windows.iter().position(|w| same_window(w, &window)) {
            let w = ws.windows.remove(pos);
            ws.windows.push(w);
        }
        ws.focused = Some(window.clone());
        if idx == self.active_workspace {
            self.map_active_focused();
            self.set_keyboard_focus(Some(&window));
        } else {
            let dir = if idx > self.active_workspace { 1 } else { -1 };
            self.switch_to_workspace(idx, dir);
        }
    }

    /// Troca de Space (direção para a animação). Cria o destino se preciso.
    pub fn switch_to_workspace(&mut self, idx: usize, dir: i32) {
        self.finish_transition_instant();
        self.ensure_workspace(idx);
        if idx == self.active_workspace {
            return;
        }
        let from = self
            .base_window_in(self.active_workspace)
            .or_else(|| self.focused_window());
        let prev_active = self.active_workspace;
        self.active_workspace = idx;
        let to = self.base_window_in(idx).or_else(|| self.focused_window());
        self.show_window_preview = false;
        self.start_transition(from, to, dir, 0.0, 1.0);
        self.set_keyboard_focus(self.focused_window().as_ref());
        let _ = prev_active;
        self.cleanup_empty_spaces();
        self.sync_close_button_watchers();
    }

    pub fn switch_space_relative(&mut self, dir: i32) {
        if dir > 0
            && self.active_workspace + 1 >= self.workspaces.len()
            && self
                .workspaces
                .get(self.active_workspace)
                .is_some_and(|ws| ws.windows.is_empty())
        {
            return;
        }
        let target = (self.active_workspace as i32 + dir).max(0) as usize;
        // Moving right past the last non-empty Space creates one empty Space (macOS behavior).
        // Moving left past the first Space or right past an already-empty last Space is a no-op.
        if dir > 0 {
            self.switch_to_workspace(target, dir);
        } else if target != self.active_workspace {
            self.switch_to_workspace(target, dir);
        }
    }

    /// Cmd+Tab / Cmd+Shift+Tab: cicla todos os apps abertos nos Spaces.
    pub fn cycle_app(&mut self, dir: i32) {
        self.finish_transition_instant();
        let all: Vec<Window> = self
            .workspaces
            .iter()
            .flat_map(|ws| ws.windows.iter().cloned())
            .collect();
        if all.is_empty() {
            return;
        }
        // Sem app focado (minimizado), Cmd+Tab foca o mais recente.
        let Some(focused) = self.focused_window() else {
            let window = self.workspaces[self.active_workspace]
                .windows
                .last()
                .cloned()
                .unwrap_or_else(|| all.last().unwrap().clone());
            self.activate_window(window);
            return;
        };
        if all.len() < 2 {
            return;
        }
        let cur = all
            .iter()
            .position(|w| same_window(w, &focused))
            .unwrap_or(all.len() - 1);
        let next = (cur as i32 + dir).rem_euclid(all.len() as i32) as usize;
        let window = all[next].clone();
        self.activate_window(window);
    }

    /// Move o app focado para o Space vizinho (Cmd+Shift+←/→) e segue com ele.
    pub fn move_focused_to_space_relative(&mut self, dir: i32) {
        self.finish_transition_instant();
        let Some(window) = self.focused_window() else { return };
        let target = self.active_workspace as i32 + dir;
        if target < 0 {
            return;
        }
        let target = target as usize;
        self.ensure_workspace(target);
        let from = self.active_workspace;
        self.workspaces[from]
            .windows
            .retain(|w| !same_window(w, &window));
        if self.workspaces[from]
            .focused
            .as_ref()
            .is_some_and(|f| same_window(f, &window))
        {
            self.workspaces[from].focused = self.workspaces[from].windows.last().cloned();
        }
        self.workspaces[target].windows.push(window.clone());
        self.workspaces[target].focused = Some(window);
        self.active_workspace = target;
        self.map_active_focused();
        self.set_keyboard_focus(self.focused_window().as_ref());
        self.cleanup_empty_spaces();
    }

    pub fn close_focused(&mut self) {
        if let Some(window) = self.focused_window() {
            if let Some(toplevel) = window.toplevel() {
                toplevel.send_close();
            }
        }
    }

    /// Minimiza (Cmd+M): desfoca o app atual (volta o anterior da pilha,
    /// ou desktop vazio). O app continua no Space — Cmd+Tab volta nele.
    pub fn minimize_focused(&mut self) {
        self.finish_transition_instant();
        let Some(focused) = self.focused_window() else { return };
        let ws = &mut self.workspaces[self.active_workspace];
        // O minimizado vai para o início da pilha; foca o próximo (ou desktop).
        if let Some(pos) = ws.windows.iter().position(|w| same_window(w, &focused)) {
            let w = ws.windows.remove(pos);
            ws.windows.insert(0, w);
        }
        ws.focused = if ws.windows.len() >= 2 {
            ws.windows.last().cloned()
        } else {
            None // único app minimizado: desktop vazio
        };
        let focused = self.focused_window();
        self.map_active_focused();
        self.set_keyboard_focus(focused.as_ref());
        self.sync_close_button_watchers();
    }

    /// Return true if any mapped layer surface has the given namespace.
    pub fn has_layer_namespace(&self, namespace: &str) -> bool {
        self.space.outputs().any(|o| {
            let map = layer_map_for_output(o);
            let found = map.layers().any(|l| l.namespace() == namespace);
            found
        })
    }

    /// Ordered list of windows shown in Mission Control (one pass across all Spaces).
    pub fn overview_windows(&self) -> Vec<Window> {
        let mut windows: Vec<Window> = Vec::new();
        for ws in &self.workspaces {
            let mut ws_base: Vec<Window> = ws
                .windows
                .iter()
                .filter(|w| w.alive() && !self.is_window_dialog(w))
                .cloned()
                .collect();
            if ws_base.is_empty() {
                ws_base = ws.windows.iter().filter(|w| w.alive()).cloned().collect();
            }
            windows.extend(ws_base);
        }
        windows
    }

    /// Re-map `self.space` so element order matches `overview_windows()`.
    pub fn remap_overview_windows(&mut self) {
        let windows = self.overview_windows();
        let mapped: Vec<Window> = self.space.elements().cloned().collect();
        for w in &mapped {
            self.space.unmap_elem(w);
        }
        for window in &windows {
            let area = self.window_area_for(window);
            self.configure_window(window);
            self.space.map_element(window.clone(), area.loc, false);
        }
    }

    /// Reorder a card inside Mission Control by moving `from_idx` to `to_idx`.
    /// When dragging a single-window Space across Spaces, the Space itself moves
    /// so Space order stays aligned with the overview grid.
    pub fn reorder_overview_window(&mut self, from_idx: usize, to_idx: usize) {
        if from_idx == to_idx {
            return;
        }
        let mut entries: Vec<(usize, usize)> = Vec::new();
        let mut ws_overview_counts: Vec<usize> = Vec::with_capacity(self.workspaces.len());
        for (ws_idx, ws) in self.workspaces.iter().enumerate() {
            let mut idxs: Vec<usize> = ws
                .windows
                .iter()
                .enumerate()
                .filter(|(_, w)| w.alive() && !self.is_window_dialog(w))
                .map(|(i, _)| i)
                .collect();
            if idxs.is_empty() {
                idxs = ws
                    .windows
                    .iter()
                    .enumerate()
                    .filter(|(_, w)| w.alive())
                    .map(|(i, _)| i)
                    .collect();
            }
            ws_overview_counts.push(idxs.len());
            for win_idx in idxs {
                entries.push((ws_idx, win_idx));
            }
        }
        let (Some(&(from_ws, from_win)), Some(&(to_ws, to_win))) =
            (entries.get(from_idx), entries.get(to_idx))
        else {
            return;
        };

        if from_ws == to_ws {
            let w = self.workspaces[from_ws].windows.remove(from_win);
            let insert_at = to_win.min(self.workspaces[from_ws].windows.len());
            self.workspaces[from_ws].windows.insert(insert_at, w);
        } else if ws_overview_counts[from_ws] == 1 {
            let active = self.active_workspace;
            let ws = self.workspaces.remove(from_ws);
            let insert_ws = to_ws.min(self.workspaces.len());
            self.workspaces.insert(insert_ws, ws);
            self.active_workspace = if active == from_ws {
                insert_ws
            } else if from_ws < active && active <= insert_ws {
                active - 1
            } else if insert_ws <= active && active < from_ws {
                active + 1
            } else {
                active
            };
        } else {
            let w = self.workspaces[from_ws].windows.remove(from_win);
            let focused_removed = self.workspaces[from_ws]
                .focused
                .as_ref()
                .is_some_and(|f| same_window(f, &w));
            if focused_removed {
                self.workspaces[from_ws].focused = self.workspaces[from_ws].windows.last().cloned();
            }
            let insert_at = to_win.min(self.workspaces[to_ws].windows.len());
            self.workspaces[to_ws].windows.insert(insert_at, w);
        }

        self.remap_overview_windows();
    }

    /// Force-kill the Wayland client backing `window` (SIGKILL), falling back to
    /// `xdg_toplevel::close` if the client PID cannot be resolved.
    pub fn force_kill_window(&mut self, window: &Window) {
        let mut killed = false;
        if let Some(toplevel) = window.toplevel() {
            use smithay::reexports::wayland_server::Resource;
            if let Ok(client) = self.display_handle.get_client(toplevel.wl_surface().id()) {
                if let Ok(creds) = client.get_credentials(&self.display_handle) {
                    if creds.pid > 1 && creds.pid != std::process::id() as i32 {
                        tracing::info!(pid = creds.pid, "force-killing window from overview");
                        unsafe {
                            libc::kill(creds.pid, libc::SIGKILL);
                        }
                        killed = true;
                    }
                }
            }
            if !killed {
                tracing::warn!("could not resolve window client PID; sending graceful close");
                toplevel.send_close();
            }
        }

        for ws in &mut self.workspaces {
            ws.windows.retain(|w| !same_window(w, window));
            if ws
                .focused
                .as_ref()
                .is_some_and(|f| !ws.windows.iter().any(|w| same_window(w, f)))
            {
                ws.focused = ws.windows.last().cloned();
            }
        }
        self.space.unmap_elem(window);
        self.overview_drag = None;
        self.cleanup_workspaces();

        if self.show_window_preview {
            let remaining = self.overview_windows();
            if remaining.is_empty() {
                self.set_overview(false, false);
            } else {
                self.overview_selected = Some(
                    self.overview_selected
                        .unwrap_or(0)
                        .min(remaining.len() - 1),
                );
                let area = self.output_area();
                let max_scroll = crate::render::overview_max_scroll_x(area, remaining.len());
                self.overview_scroll_x = self.overview_scroll_x.clamp(0.0, max_scroll);
                self.remap_overview_windows();
                self.ensure_overview_selected_visible();
            }
        }
    }

    /// Mission Control: map all apps across all Spaces for thumbnail preview
    /// (rendered in an iPadOS-style 3x2 grid by `render::output_elements`), or
    /// return to normal view (only the focused app).
    /// Window sizes are preserved; `output_elements` scales thumbnails.
    pub fn set_overview(&mut self, on: bool, _grid: bool) {
        self.finish_transition_instant();
        self.overview_scroll_x = 0.0;
        self.overview_drag = None;
        if on {
            let windows = self.overview_windows();
            if windows.is_empty() {
                self.show_window_preview = false;
                self.overview_selected = None;
                self.sync_close_button_watchers();
                return;
            }
            let target_win = self.focused_window().or_else(|| {
                self.workspaces
                    .get(self.active_workspace)
                    .and_then(|ws| ws.windows.iter().rev().find(|w| w.alive()).cloned())
            });
            let initial_idx = target_win
                .as_ref()
                .and_then(|target| windows.iter().position(|w| same_window(w, target)))
                .unwrap_or(0);
            self.show_window_preview = true;
            self.overview_selected = Some(initial_idx);
            self.set_keyboard_focus(None);
            self.remap_overview_windows();
            self.ensure_overview_selected_visible();
        } else {
            self.show_window_preview = false;
            self.overview_selected = None;
            self.map_active_focused();
            let focused = self.focused_window();
            self.set_keyboard_focus(focused.as_ref());
        }
        self.sync_close_button_watchers();
    }

    /// Open or close the installed apps overview (Launchpad overlay).
    pub fn set_installed_apps_overview(&mut self, on: bool) {
        self.finish_transition_instant();
        let launchpad_open = self.has_layer_namespace("ivy-launchpad");
        if on {
            if self.show_window_preview {
                self.set_overview(false, false);
            }
            self.show_installed_apps_overview = true;
            if !launchpad_open {
                let cmd = if self.config.apps.app_center.trim().is_empty() {
                    self.config.apps.launcher.clone()
                } else {
                    self.config.apps.app_center.clone()
                };
                tracing::info!(cmd = %cmd, "opening installed apps overview");
                crate::config::spawn_shell(&cmd);
            }
        } else {
            self.show_installed_apps_overview = false;
            if launchpad_open && !self.config.apps.app_center.trim().is_empty() {
                let cmd = self.config.apps.app_center.clone();
                tracing::info!(cmd = %cmd, "closing installed apps overview");
                crate::config::spawn_shell(&cmd);
            }
            self.map_active_focused();
            let focused = self.focused_window();
            self.set_keyboard_focus(focused.as_ref());
        }
        self.sync_close_button_watchers();
    }

    pub fn toggle_overview(&mut self) {
        let on = !self.show_window_preview;
        self.set_overview(on, true);
    }

    pub fn show_installed_apps_overview(&mut self) {
        let is_open = self.has_layer_namespace("ivy-launchpad");
        self.set_installed_apps_overview(!is_open);
    }

    /// Scroll the iPadOS-style 3x2 overview grid horizontally when > 6 windows are open.
    pub fn scroll_overview(&mut self, delta_x: f64) {
        let count = self
            .space
            .outputs()
            .next()
            .map(|o| self.space.elements_for_output(o).count())
            .unwrap_or(0);
        let area = self.output_area();
        let max_scroll = crate::render::overview_max_scroll_x(area, count);
        self.overview_scroll_x = (self.overview_scroll_x + delta_x).clamp(0.0, max_scroll);
    }

    /// Ensure the keyboard-selected overview card is horizontally visible within the margins.
    pub fn ensure_overview_selected_visible(&mut self) {
        let count = self.overview_windows().len();
        let Some(idx) = self.overview_selected else {
            return;
        };
        if count == 0 || idx >= count {
            return;
        }
        let area = self.output_area();
        let cells = crate::render::overview_grid_cells(area, count, self.overview_scroll_x);
        let Some(cell) = cells.get(idx) else {
            return;
        };
        let left_bound = area.loc.x + crate::render::OVERVIEW_MARGIN_X;
        let right_bound = area.loc.x + area.size.w - crate::render::OVERVIEW_MARGIN_X;
        if cell.loc.x < left_bound {
            self.overview_scroll_x -= (left_bound - cell.loc.x) as f64;
        } else if cell.loc.x + cell.size.w > right_bound {
            self.overview_scroll_x += (cell.loc.x + cell.size.w - right_bound) as f64;
        }
        let max_scroll = crate::render::overview_max_scroll_x(area, count);
        self.overview_scroll_x = self.overview_scroll_x.clamp(0.0, max_scroll);
    }

    /// Move keyboard selection inside Mission Control by grid delta `(dx, dy)`.
    pub fn select_overview_delta(&mut self, dx: i32, dy: i32) {
        let count = self.overview_windows().len();
        if count == 0 {
            return;
        }
        let idx = self.overview_selected.unwrap_or(0).min(count - 1);
        if let Some(next) = crate::render::overview_grid_neighbor(idx, count, dx, dy) {
            self.overview_selected = Some(next);
            self.ensure_overview_selected_visible();
        }
    }

    /// Cycle keyboard selection linearly across Mission Control cards (`Tab` / `Shift+Tab`).
    pub fn cycle_overview_selected(&mut self, step: i32) {
        let count = self.overview_windows().len();
        if count == 0 {
            return;
        }
        let idx = self.overview_selected.unwrap_or(0).min(count - 1);
        let next = (idx as i32 + step).rem_euclid(count as i32) as usize;
        self.overview_selected = Some(next);
        self.ensure_overview_selected_visible();
    }

    /// Reorder the selected Mission Control card/Space using `Cmd+Arrows`.
    pub fn move_overview_selected(&mut self, dx: i32, dy: i32) {
        let count = self.overview_windows().len();
        if count <= 1 {
            return;
        }
        let idx = self.overview_selected.unwrap_or(0).min(count - 1);
        if let Some(target) = crate::render::overview_reorder_target(idx, count, dx, dy) {
            self.reorder_overview_window(idx, target);
            self.overview_selected = Some(target);
            self.ensure_overview_selected_visible();
        }
    }

    /// Exit Mission Control and activate the currently selected window/Space.
    pub fn activate_overview_selected(&mut self) {
        let windows = self.overview_windows();
        let idx = self
            .overview_selected
            .unwrap_or(0)
            .min(windows.len().saturating_sub(1));
        if let Some(window) = windows.get(idx).cloned() {
            self.set_overview(false, false);
            self.activate_window(window);
        } else {
            self.set_overview(false, false);
        }
    }

    pub fn restore_hidden_menu_layers(&mut self) {
        self.hidden_menu_layers.retain(|(_, l)| l.alive());
        let hidden = std::mem::take(&mut self.hidden_menu_layers);
        for (output, layer) in hidden {
            let mut map = layer_map_for_output(&output);
            if map
                .layer_for_surface(layer.wl_surface(), WindowSurfaceType::TOPLEVEL)
                .is_none()
            {
                let _ = map.map_layer(&layer);
            }
            map.arrange();
        }
        self.menu_bar_visible = true;
    }

    /// Autohide da barra superior, estilo fullscreen do macOS: as layers
    /// `Top` (ex.: Waybar) ficam desmapeadas — logo fora da renderização e
    /// dos cliques, com o app donando a tela inteira — enquanto o ponteiro
    /// estiver longe do topo. Encostar na faixa superior as remapeia por
    /// cima do app. Não esconde layer com popup aberto (menu da própria
    /// barra, ex.: tray), com foco de teclado ou durante um grab.
    pub fn update_menu_bar_visibility_at(&mut self, pos: Point<f64, Logical>) {
        let should_autohide =
            self.config.behavior.autohide_menu_bar || self.active_window_is_fullscreen();
        if !should_autohide {
            if !self.hidden_menu_layers.is_empty() || !self.menu_bar_visible {
                self.restore_hidden_menu_layers();
            }
            return;
        }
        if self.pointer.is_grabbed() {
            return;
        }
        self.hidden_menu_layers.retain(|(_, l)| l.alive());
        let outputs: Vec<Output> = self.space.outputs().cloned().collect();
        if outputs.is_empty() {
            return;
        }

        // Decide pela posição: quando escondida, só mostra ao encostar na borda
        // superior (<= 2px) para não cobrir cliques nas abas/botões do app;
        // 8px abaixo dela (zona morta anti-flicker) mantém o estado anterior.
        let mut want_visible = self.menu_bar_visible;
        let mut top_layers: Vec<(Output, Vec<LayerSurface>)> = Vec::new();
        for output in &outputs {
            let Some(geo) = self.space.output_geometry(output) else {
                continue;
            };
            let mut bottom = geo.loc.y + 28;
            let mut layers = Vec::new();
            {
                let map = layer_map_for_output(output);
                for layer in map.layers_on(Layer::Top) {
                    let interactivity = with_states(layer.wl_surface(), |states| {
                        states
                            .cached_state
                            .get::<LayerSurfaceCachedState>()
                            .current()
                            .keyboard_interactivity
                    });
                    let ns = layer.namespace();
                    if interactivity != KeyboardInteractivity::None
                        || ns == "walker"
                        || ns == "launcher"
                    {
                        // Never auto-hide or measure interactive overlays (e.g. Walker/fuzzel) as the menu bar.
                        continue;
                    }
                    layers.push(layer.clone());
                    if let Some(g) = map.layer_geometry(layer) {
                        bottom = bottom.max(geo.loc.y + g.loc.y + g.size.h);
                    }
                }
            }
            for (_, l) in self
                .hidden_menu_layers
                .iter()
                .filter(|(o, _)| o == output)
            {
                bottom = bottom.max(geo.loc.y + l.bbox().size.h);
            }
            top_layers.push((output.clone(), layers));

            let in_x = pos.x >= geo.loc.x as f64
                && pos.x < (geo.loc.x + geo.size.w) as f64;
            if !in_x {
                continue;
            }
            let local_y = pos.y - geo.loc.y as f64;
            let strip = (bottom - geo.loc.y) as f64;
            if !self.menu_bar_visible {
                if local_y <= 2.0 {
                    want_visible = true;
                }
            } else if local_y >= strip + 8.0 {
                want_visible = false;
            }
        }
        let was_visible = self.menu_bar_visible;
        self.menu_bar_visible = want_visible;
        tracing::debug!(pos_x = pos.x, pos_y = pos.y, want_visible, "autohide da barra");
        if want_visible != was_visible {
            tracing::info!(want_visible, "barra superior {}", if want_visible { "reapareceu" } else { "escondida" });
        }

        if want_visible {
            let hidden = std::mem::take(&mut self.hidden_menu_layers);
            for (output, layer) in hidden {
                let mut map = layer_map_for_output(&output);
                if map
                    .layer_for_surface(layer.wl_surface(), WindowSurfaceType::TOPLEVEL)
                    .is_none()
                {
                    let _ = map.map_layer(&layer);
                }
                map.arrange();
            }
            return;
        }

        let kbd_focus = self
            .seat
            .get_keyboard()
            .and_then(|kb| kb.current_focus());
        for (output, layers) in top_layers {
            for layer in layers {
                if PopupManager::popups_for_surface(layer.wl_surface())
                    .next()
                    .is_some()
                {
                    continue;
                }
                if kbd_focus.as_ref() == Some(layer.wl_surface()) {
                    continue;
                }
                {
                    let mut map = layer_map_for_output(&output);
                    map.unmap_layer(&layer);
                    map.arrange();
                }
                self.hidden_menu_layers.push((output.clone(), layer));
            }
        }
    }

    pub fn start_transition(
        &mut self,
        from: Option<Window>,
        to: Option<Window>,
        dir: i32,
        from_progress: f64,
        to_progress: f64,
    ) {
        let mapped: Vec<Window> = self.space.elements().cloned().collect();
        for w in &mapped {
            let keep = from.as_ref().is_some_and(|f| same_window(f, w))
                || to.as_ref().is_some_and(|t| same_window(t, w));
            if !keep {
                w.set_activated(false);
                self.space.unmap_elem(w);
            }
        }
        let base = self.config.spaces.animation_ms.max(1) as f64;
        let span = (to_progress - from_progress).abs();
        let duration_ms = (base * span).max(1.0) as u64;
        self.transition = Some(Transition {
            from,
            to,
            dir,
            start: Instant::now(),
            duration_ms,
            from_progress,
            to_progress,
        });
        self.update_transition();
    }

    fn transition_locations(&self, tr: &Transition, progress: f64) -> (Point<i32, Logical>, Point<i32, Logical>) {
        let output_area = self.output_area();
        let base_x = output_area.loc.x;
        let w = output_area.size.w as f64;
        let dir = tr.dir as f64;
        let from_x = base_x + (-dir * progress * w).round() as i32;
        let to_x = base_x + (dir * (1.0 - progress) * w).round() as i32;
        let from_y = tr
            .from
            .as_ref()
            .map(|w| self.window_area_for(w).loc.y)
            .unwrap_or(output_area.loc.y);
        let to_y = tr
            .to
            .as_ref()
            .map(|w| self.window_area_for(w).loc.y)
            .unwrap_or(output_area.loc.y);
        (Point::from((from_x, from_y)), Point::from((to_x, to_y)))
    }

    /// Avança a animação corrente. Chamado todo frame pelos backends.
    pub fn update_transition(&mut self) {
        let Some(tr) = self.transition.clone() else { return };
        let now = Instant::now();
        let progress = tr.progress_at(now);
        let (from_loc, to_loc) = self.transition_locations(&tr, progress);
        if let Some(window) = &tr.from {
            self.configure_window(window);
            self.space.map_element(window.clone(), from_loc, false);
        }
        if let Some(window) = &tr.to {
            self.configure_window(window);
            self.space.map_element(window.clone(), to_loc, false);
        }
        if tr.finished(now) {
            self.finish_transition();
        }
    }

    pub fn finish_transition(&mut self) {
        let Some(tr) = self.transition.take() else { return };
        let pos = self.pointer.current_location();
        self.update_menu_bar_visibility_at(pos);
        if tr.to_progress >= 1.0 {
            if let Some(window) = &tr.from {
                window.set_activated(false);
                self.space.unmap_elem(window);
            }
        } else if let Some(window) = &tr.to {
            // Reverted animation (cancelled gesture): unmap destination.
            window.set_activated(false);
            self.space.unmap_elem(window);
        }
        self.map_active_focused();
        self.cleanup_empty_spaces();
    }

    pub fn finish_transition_instant(&mut self) {
        if self.transition.is_some() {
            self.finish_transition();
        }
    }

    /// Remove janelas mortas das pilhas e Spaces vazios (exceto o ativo).
    /// Re-mapeia o focado se o focado anterior tiver morrido.
    pub fn cleanup_workspaces(&mut self) {
        self.fullscreen_windows.retain(|s| s.alive());
        self.client_decorations.retain(|s, _| s.alive());
        self.pending_toplevels.retain(|w| w.alive());
        self.window_created_at.retain(|s, _| s.alive());
        self.dialog_windows.retain(|s, _| s.alive());
        for parent in self.dialog_windows.values_mut() {
            if parent.as_ref().is_some_and(|p| !p.alive()) {
                *parent = None;
            }
        }
        if self.workspaces.is_empty() {
            self.workspaces.push(Workspace::default());
        }
        self.active_workspace = self.active_workspace.min(self.workspaces.len() - 1);
        let prev_focus_surface = self
            .focused_window()
            .and_then(|w| w.toplevel().map(|t| t.wl_surface().clone()));
        let active_before = self.workspaces[self.active_workspace].windows.len();
        let mut changed = false;
        for ws in &mut self.workspaces {
            let before = ws.windows.len();
            ws.windows.retain(|w| w.alive());
            if ws.windows.len() != before {
                changed = true;
            }
            let focused_dead = ws
                .focused
                .as_ref()
                .is_some_and(|f| !ws.windows.iter().any(|w| same_window(w, f)));
            if focused_dead {
                ws.focused = ws.windows.last().cloned();
            }
        }
        let active_died_empty = active_before > 0
            && self.workspaces[self.active_workspace].windows.is_empty()
            && self.workspaces.len() > 1;
        if active_died_empty {
            self.workspaces.remove(self.active_workspace);
            self.active_workspace = self
                .active_workspace
                .saturating_sub(1)
                .min(self.workspaces.len() - 1);
            changed = true;
        }
        self.cleanup_empty_spaces();
        if self.active_workspace >= self.workspaces.len() {
            self.active_workspace = self.workspaces.len() - 1;
        }
        let new_focus_surface = self
            .focused_window()
            .and_then(|w| w.toplevel().map(|t| t.wl_surface().clone()));
        if prev_focus_surface != new_focus_surface {
            changed = true;
        }
        if changed && self.transition.is_none() {
            if self.show_window_preview {
                let remaining = self.overview_windows();
                if remaining.is_empty() {
                    self.set_overview(false, false);
                } else {
                    self.overview_selected = Some(
                        self.overview_selected
                            .unwrap_or(0)
                            .min(remaining.len() - 1),
                    );
                    self.remap_overview_windows();
                    self.ensure_overview_selected_visible();
                }
            } else {
                self.map_active_focused();
                let focused = self.focused_window();
                self.set_keyboard_focus(focused.as_ref());
            }
        }
        self.sync_close_button_watchers();
    }

    pub fn cleanup_empty_spaces(&mut self) {
        // Never remove empty trailing workspaces while a gesture or transition
        // references a target workspace index.
        if self.gesture.is_some() || self.transition.is_some() {
            return;
        }
        if self.workspaces.len() <= 1 {
            return;
        }
        let active = self.active_workspace;
        let mut new_active = 0;
        let mut kept = Vec::with_capacity(self.workspaces.len());
        for (i, ws) in self.workspaces.iter().enumerate() {
            if i == active || !ws.windows.is_empty() {
                if i == active {
                    new_active = kept.len();
                }
                kept.push(ws.clone());
            }
        }
        if kept.is_empty() {
            kept.push(Workspace::default());
            new_active = 0;
        }
        self.workspaces = kept;
        self.active_workspace = new_active;
    }
}

/// Return true if the Wayland surface currently has an attached buffer.
pub fn surface_has_buffer(surface: &WlSurface) -> bool {
    smithay::backend::renderer::utils::with_renderer_surface_state(surface, |state| {
        state.buffer().is_some()
    })
    .unwrap_or(false)
}

fn ensure_initial_configure(
    surface: &WlSurface,
    space: &Space<Window>,
    popups: &mut PopupManager,
    window: Option<&Window>,
    window_cfg: Option<(Size<i32, Logical>, bool, bool)>,
) -> bool {
    with_surface_tree_upward(
        surface,
        (),
        |_, _, _| TraversalAction::DoChildren(()),
        |_, states, _| {
            states
                .data_map
                .insert_if_missing(|| RefCell::new(SurfaceData::default()));
        },
        |_, _, _| true,
    );

    if let Some(window) = window {
        if let Some(toplevel) = window.toplevel() {
            let initial_configure_sent = with_states(surface, |states| {
                states
                    .data_map
                    .get::<XdgToplevelSurfaceData>()
                    .unwrap()
                    .lock()
                    .unwrap()
                    .initial_configure_sent
            });
            if !initial_configure_sent {
                let (size, is_fullscreen, is_dialog) = window_cfg.unwrap_or_else(|| {
                    let s = space
                        .outputs()
                        .next()
                        .and_then(|o| space.output_geometry(o))
                        .map(|g| g.size)
                        .unwrap_or_else(|| Size::from((1280, 800)));
                    (s, false, false)
                });
                toplevel.with_pending_state(|state| {
                    if is_dialog {
                        state.size = None;
                        state.bounds = Some(size);
                        state.states.unset(xdg_toplevel::State::Maximized);
                        state.states.unset(xdg_toplevel::State::Fullscreen);
                    } else {
                        state.size = Some(size);
                        state.bounds = Some(size);
                        if is_fullscreen {
                            state.states.set(xdg_toplevel::State::Fullscreen);
                            state.states.unset(xdg_toplevel::State::Maximized);
                        } else {
                            state.states.set(xdg_toplevel::State::Maximized);
                            state.states.unset(xdg_toplevel::State::Fullscreen);
                        }
                    }
                    state.states.unset(xdg_toplevel::State::Resizing);
                });
                toplevel.send_configure();
            }
        }
        return false;
    }

    if let Some(popup) = popups.find_popup(surface) {
        let popup = match popup {
            PopupKind::Xdg(ref popup) => popup,
            PopupKind::InputMethod(ref _input_popup) => {
                return false;
            }
        };

        if !popup.is_initial_configure_sent() {
            popup.send_configure().expect("initial configure failed");
        }

        return false;
    };

    if let Some(output) = space.outputs().find(|o| {
        let map = layer_map_for_output(o);
        map.layer_for_surface(surface, WindowSurfaceType::TOPLEVEL)
            .is_some()
    }) {
        let initial_configure_sent = with_states(surface, |states| {
            states
                .data_map
                .get::<LayerSurfaceData>()
                .unwrap()
                .lock()
                .unwrap()
                .initial_configure_sent
        });

        let mut map = layer_map_for_output(output);
        let before = map.non_exclusive_zone();
        map.arrange();
        let after = map.non_exclusive_zone();
        if !initial_configure_sent {
            let layer = map
                .layer_for_surface(surface, WindowSurfaceType::TOPLEVEL)
                .unwrap();

            layer.layer_surface().send_configure();
        }
        return before != after;
    };

    false
}

/// Reorganiza outputs lado a lado e redesenha em fullscreen o app focado.
/// Chamado em resize/hotplug (winit/udev).
pub fn fixup_positions(space: &mut Space<Window>) {
    let mut offset = Point::<i32, Logical>::from((0, 0));
    for output in space.outputs().cloned().collect::<Vec<_>>().into_iter() {
        let size = space
            .output_geometry(&output)
            .map(|geo| geo.size)
            .unwrap_or_else(|| Size::from((0, 0)));
        space.map_output(&output, offset);
        layer_map_for_output(&output).arrange();
        offset.x += size.w;
    }
}

#[cfg(test)]
mod tests {
    use super::{dialog_center_location, should_open_as_dialog, DialogHints};
    use smithay::utils::{Logical, Point, Rectangle, Size};

    #[test]
    fn dialog_classification_rules() {
        let output = Size::<i32, Logical>::from((1280, 772));
        let none = Size::<i32, Logical>::from((0, 0));

        // Explicit parent always opens as dialog.
        assert!(should_open_as_dialog(&DialogHints {
            has_parent: true,
            app_id: "code",
            title: "Open File",
            min_size: none,
            max_size: none,
            output_size: output,
            extra_patterns: &[],
        }));

        // Fixed small size or bounded max_size opens as dialog.
        assert!(should_open_as_dialog(&DialogHints {
            has_parent: false,
            app_id: "google-chrome",
            title: "",
            min_size: Size::from((375, 600)),
            max_size: Size::from((375, 600)),
            output_size: output,
            extra_patterns: &[],
        }));
        assert!(should_open_as_dialog(&DialogHints {
            has_parent: false,
            app_id: "custom-app",
            title: "Preferences",
            min_size: none,
            max_size: Size::from((800, 600)),
            output_size: output,
            extra_patterns: &[],
        }));

        // Built-in dialog patterns.
        assert!(should_open_as_dialog(&DialogHints {
            has_parent: false,
            app_id: "polkit-gnome-authentication-agent-1",
            title: "Authenticate",
            min_size: none,
            max_size: none,
            output_size: output,
            extra_patterns: &[],
        }));
        assert!(should_open_as_dialog(&DialogHints {
            has_parent: false,
            app_id: "google-chrome",
            title: "Extension: Bitwarden",
            min_size: none,
            max_size: none,
            output_size: output,
            extra_patterns: &[],
        }));

        // VS Code / Electron dialogs open as dialogs.
        assert!(should_open_as_dialog(&DialogHints {
            has_parent: false,
            app_id: "code-oss",
            title: "Do you want to save the changes you made to main.rs?",
            min_size: none,
            max_size: none,
            output_size: output,
            extra_patterns: &[],
        }));
        assert!(should_open_as_dialog(&DialogHints {
            has_parent: false,
            app_id: "code",
            title: "Open Folder",
            min_size: none,
            max_size: none,
            output_size: output,
            extra_patterns: &[],
        }));
        assert!(should_open_as_dialog(&DialogHints {
            has_parent: false,
            app_id: "code",
            title: "Save As",
            min_size: none,
            max_size: none,
            output_size: output,
            extra_patterns: &[],
        }));
        assert!(should_open_as_dialog(&DialogHints {
            has_parent: false,
            app_id: "code-oss",
            title: "Process Explorer",
            min_size: none,
            max_size: none,
            output_size: output,
            extra_patterns: &[],
        }));
        assert!(should_open_as_dialog(&DialogHints {
            has_parent: false,
            app_id: "code",
            title: "Issue Reporter",
            min_size: none,
            max_size: none,
            output_size: output,
            extra_patterns: &[],
        }));

        // User-defined dialog_rules.
        let rules = vec!["my-popup".to_string()];
        assert!(should_open_as_dialog(&DialogHints {
            has_parent: false,
            app_id: "org.example.My-Popup",
            title: "Main",
            min_size: none,
            max_size: none,
            output_size: output,
            extra_patterns: &rules,
        }));

        // Normal full-size apps stay in dedicated Spaces.
        assert!(!should_open_as_dialog(&DialogHints {
            has_parent: false,
            app_id: "code",
            title: "ivy - Visual Studio Code",
            min_size: none,
            max_size: none,
            output_size: output,
            extra_patterns: &[],
        }));
        assert!(!should_open_as_dialog(&DialogHints {
            has_parent: false,
            app_id: "code-oss",
            title: "main.rs - ivy - Code - OSS",
            min_size: none,
            max_size: none,
            output_size: output,
            extra_patterns: &[],
        }));
        assert!(!should_open_as_dialog(&DialogHints {
            has_parent: false,
            app_id: "code",
            title: "Welcome - Visual Studio Code",
            min_size: none,
            max_size: none,
            output_size: output,
            extra_patterns: &[],
        }));
        assert!(!should_open_as_dialog(&DialogHints {
            has_parent: false,
            app_id: "google-chrome",
            title: "GitHub - Google Chrome",
            min_size: none,
            max_size: none,
            output_size: output,
            extra_patterns: &[],
        }));
    }

    #[test]
    fn dialog_center_location_centers_and_clamps() {
        let area = Rectangle::<i32, Logical>::new(Point::from((0, 28)), Size::from((1280, 772)));
        assert_eq!(
            dialog_center_location(area, Size::from((380, 600))),
            Point::from((450, 114))
        );
        // Oversized dialogs clamp cleanly to area origin instead of negative coords.
        assert_eq!(
            dialog_center_location(area, Size::from((1600, 1000))),
            Point::from((0, 28))
        );
    }
}
