//! Handler XDG shell: todo toplevel novo vira fullscreen no Space ativo.

use smithay::{
    desktop::{
        find_popup_root_surface, get_popup_toplevel_coords, layer_map_for_output,
        PopupKeyboardGrab, PopupKind, PopupPointerGrab, PopupUngrabStrategy, Window,
    },
    input::{pointer::Focus, Seat},
    reexports::{
        wayland_protocols::xdg::shell::server::xdg_toplevel,
        wayland_server::protocol::wl_seat,
    },
    utils::{Point, Rectangle, Serial, Size},
    wayland::shell::xdg::{
        PopupSurface, PositionerState, ToplevelSurface, XdgShellHandler, XdgShellState,
    },
};
use tracing::debug;

use crate::{state::Backend, IvyState};

impl<BackendData: Backend> XdgShellHandler for IvyState<BackendData> {
    fn xdg_shell_state(&mut self) -> &mut XdgShellState {
        &mut self.xdg_shell_state
    }

    fn new_toplevel(&mut self, surface: ToplevelSurface) {
        self.window_created_at
            .insert(surface.wl_surface().clone(), std::time::Instant::now());
        let window = Window::new_wayland_window(surface);
        debug!("new toplevel pending initial commit");
        self.pending_toplevels.push(window);
    }

    fn parent_changed(&mut self, surface: ToplevelSurface) {
        let is_pending = self
            .pending_toplevels
            .iter()
            .any(|w| w.toplevel().is_some_and(|t| t.wl_surface() == surface.wl_surface()));
        if is_pending {
            return;
        }
        if let Some(parent_surf) = surface.parent() {
            if let Some(window) = self.window_for_surface(surface.wl_surface()) {
                if !self.is_window_dialog(&window) {
                    self.promote_window_to_dialog(&window, Some(parent_surf));
                }
            }
        }
    }

    fn title_changed(&mut self, surface: ToplevelSurface) {
        self.maybe_promote_late_dialog(surface.wl_surface());
    }

    fn app_id_changed(&mut self, surface: ToplevelSurface) {
        self.maybe_promote_late_dialog(surface.wl_surface());
    }

    fn new_popup(&mut self, surface: PopupSurface, _positioner: PositionerState) {
        self.unconstrain_popup(&surface);
        let _ = self.popups.track_popup(PopupKind::Xdg(surface));
    }

    fn reposition_request(&mut self, surface: PopupSurface, positioner: PositionerState, token: u32) {
        surface.with_pending_state(|state| {
            let geometry = positioner.get_geometry();
            state.geometry = geometry;
            state.positioner = positioner;
        });
        self.unconstrain_popup(&surface);
        surface.send_repositioned(token);
    }

    fn move_request(&mut self, _surface: ToplevelSurface, _seat: wl_seat::WlSeat, _serial: Serial) {
        // WM fullscreen sem arrastar: ignora pedidos de move (como apps fullscreen no macOS).
    }

    fn resize_request(
        &mut self,
        surface: ToplevelSurface,
        _seat: wl_seat::WlSeat,
        _serial: Serial,
        _edges: xdg_toplevel::ResizeEdge,
    ) {
        // Tamanho é sempre o da área útil (ou output em fullscreen explícito).
        if let Some(window) = self.window_for_surface(surface.wl_surface()) {
            self.configure_window(&window);
        }
    }

    fn grab(&mut self, surface: PopupSurface, seat: wl_seat::WlSeat, serial: Serial) {
        let Some(seat): Option<Seat<Self>> = Seat::from_resource(&seat) else {
            return;
        };
        let kind = PopupKind::Xdg(surface);
        let Ok(root) = find_popup_root_surface(&kind) else {
            return;
        };
        if let Ok(mut grab) = self.popups.grab_popup(root, kind, &seat, serial) {
            if let Some(keyboard) = seat.get_keyboard() {
                if keyboard.is_grabbed()
                    && !(keyboard.has_grab(serial)
                        || keyboard.has_grab(grab.previous_serial().unwrap_or(serial)))
                {
                    grab.ungrab(PopupUngrabStrategy::All);
                    return;
                }
                keyboard.set_focus(self, grab.current_grab(), serial);
                keyboard.set_grab(self, PopupKeyboardGrab::new(&grab), serial);
            }
            if let Some(pointer) = seat.get_pointer() {
                pointer.set_grab(self, PopupPointerGrab::new(&grab), serial, Focus::Keep);
            }
        }
    }

    fn fullscreen_request(
        &mut self,
        surface: ToplevelSurface,
        _output: Option<smithay::reexports::wayland_server::protocol::wl_output::WlOutput>,
    ) {
        if let Some(window) = self.window_for_surface(surface.wl_surface()) {
            if self.is_window_dialog(&window) {
                self.configure_window(&window);
                return;
            }
            self.move_window_to_dedicated_space(&window);
            self.set_window_fullscreen(&window, true);
        }
    }

    fn unfullscreen_request(&mut self, surface: ToplevelSurface) {
        if let Some(window) = self.window_for_surface(surface.wl_surface()) {
            self.set_window_fullscreen(&window, false);
        }
    }

    fn maximize_request(&mut self, surface: ToplevelSurface) {
        if let Some(window) = self.window_for_surface(surface.wl_surface()) {
            if self.is_window_dialog(&window) {
                self.configure_window(&window);
                return;
            }
            self.move_window_to_dedicated_space(&window);
            self.set_window_fullscreen(&window, false);
        }
    }

    fn unmaximize_request(&mut self, surface: ToplevelSurface) {
        if let Some(window) = self.window_for_surface(surface.wl_surface()) {
            self.set_window_fullscreen(&window, false);
        }
    }

    fn minimize_request(&mut self, surface: ToplevelSurface) {
        // Se o pedido é da janela focada, comporta-se como Cmd+M.
        if let Some(focused) = self.focused_window() {
            if focused.toplevel().map(|t| t.wl_surface()) == Some(surface.wl_surface()) {
                self.minimize_focused();
            }
        }
    }
}

impl<BackendData: Backend> IvyState<BackendData> {
    pub(super) fn unconstrain_popup(&self, popup: &PopupSurface) {
        let Ok(root) = find_popup_root_surface(&PopupKind::Xdg(popup.clone())) else {
            return;
        };
        if let Some(window) = self.window_for_surface(&root) {
            let mut target = self.window_area_for(&window);
            let window_loc = self.space.element_location(&window).unwrap_or(target.loc);
            target.loc -= get_popup_toplevel_coords(&PopupKind::Xdg(popup.clone()));
            target.loc -= window_loc;

            popup.with_pending_state(|state| {
                state.geometry = state.positioner.get_unconstrained_geometry(target);
            });
            return;
        }

        for output in self.space.outputs() {
            let map = layer_map_for_output(output);
            let layer_geo = map
                .layers()
                .find(|l| l.wl_surface() == &root)
                .and_then(|layer| map.layer_geometry(layer));
            if let Some(layer_geo) = layer_geo {
                let Some(output_geo) = self.space.output_geometry(output) else {
                    return;
                };
                let is_top_bar_direct_popup = layer_geo.loc.y == 0
                    && layer_geo.size.h > 0
                    && layer_geo.size.h <= 64
                    && popup.get_parent_surface().as_ref() == Some(&root);
                let bar_bottom = if is_top_bar_direct_popup {
                    layer_geo.size.h + 2
                } else {
                    0
                };
                let mut target = Rectangle::new(
                    Point::from((0, bar_bottom)),
                    Size::from((output_geo.size.w, (output_geo.size.h - bar_bottom).max(1))),
                );
                target.loc -= get_popup_toplevel_coords(&PopupKind::Xdg(popup.clone()));
                target.loc -= layer_geo.loc;

                popup.with_pending_state(|state| {
                    let mut geo = state.positioner.get_unconstrained_geometry(target);
                    if is_top_bar_direct_popup {
                        if geo.loc.y < bar_bottom {
                            geo.loc.y = bar_bottom;
                        }
                        // Waybar usa gtk_menu_popup_at_pointer (anchor_rect 1x1 no cursor);
                        // desloca levemente para a esquerda para alinhar abaixo do ícone/rótulo
                        // na metade esquerda da barra (estilo macOS), respeitando margem mínima.
                        let anchor_sz = state.positioner.anchor_rect.size;
                        if anchor_sz.w <= 2 && anchor_sz.h <= 2 && geo.loc.x < output_geo.size.w / 2 {
                            let min_x = 6;
                            let max_x = (output_geo.size.w - geo.size.w - 6).max(min_x);
                            geo.loc.x = (geo.loc.x - 12).clamp(min_x, max_x);
                        }
                    }
                    state.geometry = geo;
                });
                return;
            }
        }
    }
}
