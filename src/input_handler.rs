//! Entrada: teclado (atalhos estilo macOS), pointer/trackpad e gestos.
//!
//! Atalhos principais (Cmd = Super_L nos teclados Apple):
//! - Cmd+←/→ e Ctrl+←/→: troca de Space (Spaces do macOS)
//! - Cmd+Shift+←/→: move o app focado para o Space vizinho
//! - Cmd+Tab / Cmd+Shift+Tab: troca de app no Space atual
//! - Cmd+Space: launcher (Spotlight) · Cmd+Return: terminal
//! - Cmd+Q: fecha o app · Cmd+M: minimiza · F3 / Ctrl+↑ / Cmd+↑: Mission Control
//! - Swipe 3 dedos ←/→: troca de Space · swipe 4 dedos ↑: Mission Control
//! - Barra superior (layer Top) tem autohide: só aparece com o mouse no topo

use tracing::{debug, info, warn};

use smithay::{
    backend::input::{
        AbsolutePositionEvent, Axis, AxisSource, Event, GesturePinchUpdateEvent,
        GestureBeginEvent, GestureEndEvent, GestureSwipeUpdateEvent, InputBackend, InputEvent, KeyState, KeyboardKeyEvent,
        PointerAxisEvent, PointerButtonEvent, PointerMotionEvent,
    },
    desktop::{layer_map_for_output, WindowSurfaceType},
    input::{
        keyboard::{keysyms as xkb, FilterResult, Keycode, Keysym, ModifiersState},
        pointer::{AxisFrame, ButtonEvent, MotionEvent, RelativeMotionEvent},
    },
    backend::session::Session as _,
    output::Output,
    reexports::wayland_server::protocol::{wl_pointer, wl_surface::WlSurface},
    utils::{Logical, Point, Serial, SERIAL_COUNTER as SCOUNTER},
    wayland::{
        compositor::with_states,
        keyboard_shortcuts_inhibit::KeyboardShortcutsInhibitorSeat,
        pointer_constraints::{
            with_pointer_constraint, PointerConstraint,
        },
        shell::wlr_layer::{KeyboardInteractivity, Layer as WlrLayer, LayerSurfaceCachedState},
    },
};

use crate::{
    config::spawn_shell,
    shell::{GestureState, Transition},
    state::Backend,
    IvyState,
};

#[derive(Debug, Clone, PartialEq)]
pub enum KeyAction {
    None,
    Quit,
    SwitchSpace(i32),
    CycleApp(i32),
    MoveAppToSpace(i32),
    CloseFocused,
    MinimizeFocused,
    LaunchTerminal,
    LaunchLauncher,
    LaunchAppCenter,
    ToggleOverview,
    CloseOverview,
    ScrollOverview(i32),
    SelectOverview(i32, i32),
    CycleOverview(i32),
    MoveOverviewSelected(i32, i32),
    ActivateOverviewSelected,
    InjectCtrlShortcut {
        keycode: Keycode,
        extra_shift_in_terminal: bool,
    },
    VtSwitch(u32),
    Run(String),
    ShowInstalledAppsOverview,
}

fn is_media_key(raw: u32) -> Option<KeyAction> {
    // Códigos XF86 (xkbcommon raw) — Fn+F1/F2 (brilho) e Fn+F10..F12 (áudio)
    // do MacBook chegam aqui como XF86MonBrightness*/XF86Audio*.
    // Volume tem fallback pactl p/ funcionar também sem PipeWire/wpctl.
    let action = match raw {
        // F3 (Mission Control) sem Fn chega como XF86LaunchA.
        x if x == xkb::KEY_XF86LaunchA => KeyAction::ToggleOverview,
        // F4 (Application Center / Launchpad) sem Fn chega como XF86LaunchB.
        x if x == xkb::KEY_XF86LaunchB
            || (xkb::KEY_XF86Launch1..=xkb::KEY_XF86Launch4).contains(&x) =>
        {
            KeyAction::LaunchAppCenter
        }
        x if x == xkb::KEY_XF86MonBrightnessUp => KeyAction::Run("brightnessctl set 5%+".into()),
        x if x == xkb::KEY_XF86MonBrightnessDown => KeyAction::Run("brightnessctl set 5%-".into()),
        x if x == xkb::KEY_XF86AudioRaiseVolume => KeyAction::Run(
            "wpctl set-volume @DEFAULT_AUDIO_SINK@ 5%+ 2>/dev/null || pactl set-sink-volume @DEFAULT_SINK@ +5%".into(),
        ),
        x if x == xkb::KEY_XF86AudioLowerVolume => KeyAction::Run(
            "wpctl set-volume @DEFAULT_AUDIO_SINK@ 5%- 2>/dev/null || pactl set-sink-volume @DEFAULT_SINK@ -5%".into(),
        ),
        x if x == xkb::KEY_XF86AudioMute => KeyAction::Run(
            "wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle 2>/dev/null || pactl set-sink-mute @DEFAULT_SINK@ toggle".into(),
        ),
        x if x == xkb::KEY_XF86AudioPlay => KeyAction::Run("playerctl play-pause 2>/dev/null || true".into()),
        x if x == xkb::KEY_XF86AudioNext => KeyAction::Run("playerctl next 2>/dev/null || true".into()),
        x if x == xkb::KEY_XF86AudioPrev => KeyAction::Run("playerctl previous 2>/dev/null || true".into()),
        x if x == xkb::KEY_XF86AudioStop => KeyAction::Run("playerctl stop 2>/dev/null || true".into()),
        _ => return None,
    };
    Some(action)
}

/// Cmd+Esc: abre o popup da Pamela (chat nativo, Pi como engine via RPC).
const PAMELA_CHAT_CMD: &str =
    "command -v pamela-chat >/dev/null 2>&1 && pamela-chat || $HOME/.local/bin/pamela-chat";

fn match_macos_edit_shortcut(
    modifiers: ModifiersState,
    keysym: Keysym,
    keycode: Keycode,
) -> Option<KeyAction> {
    if !modifiers.logo || modifiers.ctrl || modifiers.alt {
        return None;
    }
    let extra_shift_in_terminal = match keysym {
        Keysym::c | Keysym::C | Keysym::v | Keysym::V => true,
        Keysym::x | Keysym::X | Keysym::z | Keysym::Z | Keysym::a | Keysym::A => false,
        _ => return None,
    };
    Some(KeyAction::InjectCtrlShortcut {
        keycode,
        extra_shift_in_terminal,
    })
}

fn match_macos_app_shortcut(
    modifiers: ModifiersState,
    keysym: Keysym,
    keycode: Keycode,
) -> Option<KeyAction> {
    if let Some(edit) = match_macos_edit_shortcut(modifiers, keysym, keycode) {
        return Some(edit);
    }
    if !modifiers.logo || modifiers.ctrl || modifiers.alt {
        return None;
    }
    let extra_shift_in_terminal = match keysym {
        Keysym::n | Keysym::N => true,
        Keysym::f
        | Keysym::F
        | Keysym::s
        | Keysym::S
        | Keysym::t
        | Keysym::T
        | Keysym::w
        | Keysym::W
        | Keysym::r
        | Keysym::R
        | Keysym::l
        | Keysym::L
        | Keysym::p
        | Keysym::P => false,
        _ => return None,
    };
    Some(KeyAction::InjectCtrlShortcut {
        keycode,
        extra_shift_in_terminal,
    })
}

fn process_overview_key(modifiers: ModifiersState, keysym: Keysym) -> Option<KeyAction> {
    if keysym == Keysym::Escape {
        return Some(KeyAction::CloseOverview);
    }
    let no_mod = !modifiers.logo && !modifiers.ctrl && !modifiers.alt;
    if no_mod {
        match keysym {
            Keysym::Return | Keysym::KP_Enter | Keysym::space => {
                return Some(KeyAction::ActivateOverviewSelected);
            }
            Keysym::Tab => {
                return Some(KeyAction::CycleOverview(if modifiers.shift { -1 } else { 1 }));
            }
            Keysym::ISO_Left_Tab => {
                return Some(KeyAction::CycleOverview(-1));
            }
            Keysym::Left => return Some(KeyAction::SelectOverview(-1, 0)),
            Keysym::Right => return Some(KeyAction::SelectOverview(1, 0)),
            Keysym::Up => return Some(KeyAction::SelectOverview(0, -1)),
            Keysym::Down => return Some(KeyAction::SelectOverview(0, 1)),
            _ => {}
        }
    }
    if modifiers.logo && !modifiers.ctrl && !modifiers.alt {
        match keysym {
            Keysym::Left => return Some(KeyAction::MoveOverviewSelected(-1, 0)),
            Keysym::Right => return Some(KeyAction::MoveOverviewSelected(1, 0)),
            Keysym::Up => return Some(KeyAction::MoveOverviewSelected(0, -1)),
            Keysym::Down => return Some(KeyAction::MoveOverviewSelected(0, 1)),
            _ => {}
        }
    }
    None
}

fn process_keyboard_shortcut(
    modifiers: ModifiersState,
    keysym: Keysym,
    keycode: Keycode,
    close_on_cmd_w: bool,
    macos_shortcuts: bool,
) -> Option<KeyAction> {
    let raw = keysym.raw();
    if let Some(action) = is_media_key(raw) {
        return Some(action);
    }
    if (xkb::KEY_XF86Switch_VT_1..=xkb::KEY_XF86Switch_VT_12).contains(&raw) {
        return Some(KeyAction::VtSwitch((raw - xkb::KEY_XF86Switch_VT_1 + 1) as u32));
    }

    let logo = modifiers.logo;
    let ctrl = modifiers.ctrl;
    let shift = modifiers.shift;
    let alt = modifiers.alt;

    // Pamela (assistente): Cmd+Esc abre o popup de chat por cima da tela
    // atual, como o Spotlight abre com Cmd+Space. As guardas !ctrl/!alt
    // mantêm os quits Cmd+Opt+Esc / Cmd+Ctrl+Esc logo abaixo intactos.
    if logo && !ctrl && !alt && keysym == Keysym::Escape {
        return Some(KeyAction::Run(PAMELA_CHAT_CMD.into()));
    }

    // Sair do compositor: Ctrl+Alt+Backspace (padrão anvil/sway) ou Cmd+Opt+Esc.
    if (ctrl && alt && keysym == Keysym::BackSpace) || (logo && alt && keysym == Keysym::Escape) {
        return Some(KeyAction::Quit);
    }

    if logo && ctrl && keysym == Keysym::Escape {
        return Some(KeyAction::Quit);
    }

    // Mission Control overview.
    if keysym == Keysym::F3 || (ctrl && keysym == Keysym::Up) || (logo && keysym == Keysym::Up) {
        return Some(KeyAction::ToggleOverview);
    }

    // Spaces: Cmd+←/→ (pedido) e Ctrl+←/→ (padrão macOS). Shift move o app.
    if !shift && keysym == Keysym::Left && (logo || ctrl) {
        return Some(KeyAction::SwitchSpace(-1));
    }
    if !shift && keysym == Keysym::Right && (logo || ctrl) {
        return Some(KeyAction::SwitchSpace(1));
    }
    if shift && logo && keysym == Keysym::Left {
        return Some(KeyAction::MoveAppToSpace(-1));
    }
    if shift && logo && keysym == Keysym::Right {
        return Some(KeyAction::MoveAppToSpace(1));
    }

    if logo && keysym == Keysym::Tab {
        return Some(KeyAction::CycleApp(if shift { -1 } else { 1 }));
    }
    if logo && keysym == Keysym::ISO_Left_Tab {
        return Some(KeyAction::CycleApp(-1));
    }

    if logo && keysym == Keysym::space {
        return Some(KeyAction::LaunchLauncher);
    }
    if logo && keysym == Keysym::Return {
        return Some(KeyAction::LaunchTerminal);
    }
    if logo && keysym == Keysym::q {
        return Some(KeyAction::CloseFocused);
    }
    if logo && keysym == Keysym::w && close_on_cmd_w {
        return Some(KeyAction::CloseFocused);
    }
    if logo && keysym == Keysym::m {
        return Some(KeyAction::MinimizeFocused);
    }
    if logo && keysym == Keysym::Down {
        return Some(KeyAction::ShowInstalledAppsOverview);
    }

    // Screenshots estilo macOS: Cmd+Shift+3 (tela), Cmd+Shift+4 (área), Cmd+Shift+5 (toolbar).
    if logo && shift && !ctrl && !alt {
        match keysym {
            Keysym::_3 | Keysym::numbersign => {
                return Some(KeyAction::Run("ivy-screenshot --full".into()));
            }
            Keysym::_4 | Keysym::dollar => {
                return Some(KeyAction::Run("ivy-screenshot --area".into()));
            }
            Keysym::_5 | Keysym::percent => {
                return Some(KeyAction::Run("ivy-screenshot".into()));
            }
            _ => {}
        }
    }
    if keysym == Keysym::Print {
        return Some(KeyAction::Run(if shift {
            "ivy-screenshot --area".into()
        } else {
            "ivy-screenshot".into()
        }));
    }

    if macos_shortcuts {
        if let Some(action) = match_macos_app_shortcut(modifiers, keysym, keycode) {
            return Some(action);
        }
    }

    None
}

impl<BackendData: Backend> IvyState<BackendData> {
    fn process_common_key_action(&mut self, action: KeyAction) {
        match action {
            KeyAction::None => {}
            KeyAction::Quit => {
                info!("saindo do Ivy (atalho)");
                self.running.store(false, std::sync::atomic::Ordering::SeqCst);
            }
            KeyAction::SwitchSpace(dir) => self.switch_space_relative(dir),
            KeyAction::CycleApp(dir) => self.cycle_app(dir),
            KeyAction::MoveAppToSpace(dir) => self.move_focused_to_space_relative(dir),
            KeyAction::CloseFocused => self.close_focused(),
            KeyAction::MinimizeFocused => self.minimize_focused(),
            KeyAction::LaunchTerminal => {
                let cmd = self.config.apps.terminal.clone();
                spawn_shell(&cmd);
            }
            KeyAction::LaunchLauncher => {
                let cmd = self.config.apps.launcher.clone();
                spawn_shell(&cmd);
            }
            KeyAction::LaunchAppCenter => {
                let cmd = self.config.apps.app_center.clone();
                spawn_shell(&cmd);
            }
            KeyAction::ToggleOverview => self.toggle_overview(),
            KeyAction::CloseOverview => self.set_overview(false, false),
            KeyAction::ScrollOverview(dir) => {
                let step = (self.output_area().size.w as f64 / 3.0).max(120.0);
                self.scroll_overview(dir as f64 * step);
            }
            KeyAction::SelectOverview(dx, dy) => self.select_overview_delta(dx, dy),
            KeyAction::CycleOverview(dir) => self.cycle_overview_selected(dir),
            KeyAction::MoveOverviewSelected(dx, dy) => self.move_overview_selected(dx, dy),
            KeyAction::ActivateOverviewSelected => self.activate_overview_selected(),
            KeyAction::ShowInstalledAppsOverview => self.show_installed_apps_overview(),
            KeyAction::InjectCtrlShortcut {
                keycode,
                extra_shift_in_terminal,
            } => self.inject_ctrl_keycode(keycode, extra_shift_in_terminal, false),
            KeyAction::Run(cmd) => spawn_shell(&cmd),
            KeyAction::VtSwitch(_) => {
                warn!("VtSwitch nao suportado neste backend");
            }
        }
    }

    fn keyboard_key_to_action<B: InputBackend>(&mut self, evt: B::KeyboardKeyEvent) -> KeyAction {
        let keycode = evt.key_code();
        let state = evt.state();
        debug!(?keycode, ?state, "key");
        let serial = SCOUNTER.next_serial();
        let time = Event::time_msec(&evt);
        self.update_physical_modifier(keycode, state == KeyState::Pressed);
        let macos_shortcuts = self.config.behavior.macos_shortcuts;
        let mut suppressed_keys = self.suppressed_keys.clone();
        let keyboard = self.seat.get_keyboard().unwrap();

        // Layer exclusiva no topo (ex.: fuzzel, ivy-launchpad, ivy-network-menu) recebe tudo primeiro,
        // exceto atalhos básicos de edição com Cmd (C/V/X/Z/A) quando macos_shortcuts está ativo.
        for layer in self.layer_shell_state.layer_surfaces().rev() {
            let data = with_states(layer.wl_surface(), |states| {
                *states.cached_state.get::<LayerSurfaceCachedState>().current()
            });
            if data.keyboard_interactivity == KeyboardInteractivity::Exclusive
                && (data.layer == WlrLayer::Top || data.layer == WlrLayer::Overlay)
            {
                let surface = self.space.outputs().find_map(|o| {
                    let map = layer_map_for_output(o);
                    let cloned = map.layers().find(|l| l.layer_surface() == &layer).cloned();
                    cloned
                });
                if let Some(surface) = surface {
                    if !crate::shell::surface_has_buffer(surface.wl_surface()) {
                        continue;
                    }
                    keyboard.set_focus(self, Some(surface.wl_surface().clone()), serial);
                    let action = keyboard
                        .input(self, keycode, state, serial, time, |_, modifiers, handle| {
                            if state == KeyState::Pressed {
                                let keysym = handle.modified_sym();
                                if modifiers.logo
                                    && !modifiers.ctrl
                                    && !modifiers.alt
                                    && keysym == Keysym::space
                                {
                                    suppressed_keys.push(keycode);
                                    return FilterResult::Intercept(KeyAction::LaunchLauncher);
                                }
                                if modifiers.logo
                                    && !modifiers.ctrl
                                    && !modifiers.alt
                                    && keysym == Keysym::Escape
                                {
                                    suppressed_keys.push(keycode);
                                    return FilterResult::Intercept(KeyAction::Run(
                                        PAMELA_CHAT_CMD.into(),
                                    ));
                                }
                                if macos_shortcuts {
                                    if let Some(act) =
                                        match_macos_edit_shortcut(*modifiers, keysym, keycode)
                                    {
                                        suppressed_keys.push(keycode);
                                        return FilterResult::Intercept(act);
                                    }
                                }
                                FilterResult::Forward
                            } else if suppressed_keys.contains(&keycode) {
                                suppressed_keys.retain(|k| *k != keycode);
                                FilterResult::Intercept(KeyAction::None)
                            } else {
                                FilterResult::Forward
                            }
                        })
                        .unwrap_or(KeyAction::None);
                    self.suppressed_keys = suppressed_keys;
                    return action;
                };
            }
        }

        let inhibited = self
            .surface_under(self.pointer.current_location())
            .and_then(|(surface, _)| {
                self.seat.keyboard_shortcuts_inhibitor_for_surface(&surface)
            })
            .map(|inhibitor| inhibitor.is_active())
            .unwrap_or(false);

        let close_on_cmd_w = self.config.behavior.close_on_cmd_w;
        let show_window_preview = self.show_window_preview;
        let action = keyboard
            .input(self, keycode, state, serial, time, |_, modifiers, handle| {
                let keysym = handle.modified_sym();

                if let KeyState::Pressed = state {
                    if show_window_preview {
                        if let Some(action) = process_overview_key(*modifiers, keysym) {
                            suppressed_keys.push(keycode);
                            return FilterResult::Intercept(action);
                        }
                    }
                    if !inhibited {
                        let action = process_keyboard_shortcut(
                            *modifiers,
                            keysym,
                            keycode,
                            close_on_cmd_w,
                            macos_shortcuts,
                        );

                        if action.is_some() {
                            suppressed_keys.push(keycode);
                        }

                        action
                            .map(FilterResult::Intercept)
                            .unwrap_or(FilterResult::Forward)
                    } else {
                        FilterResult::Forward
                    }
                } else {
                    let suppressed = suppressed_keys.contains(&keycode);
                    if suppressed {
                        suppressed_keys.retain(|k| *k != keycode);
                        FilterResult::Intercept(KeyAction::None)
                    } else {
                        FilterResult::Forward
                    }
                }
            })
            .unwrap_or(KeyAction::None);

        self.suppressed_keys = suppressed_keys;
        action
    }

    fn on_pointer_button<B: InputBackend>(&mut self, evt: B::PointerButtonEvent) {
        let serial = SCOUNTER.next_serial();
        let button = evt.button_code();
        let state = wl_pointer::ButtonState::from(evt.state());
        let pos = self.pointer.current_location();

        // Interação no Mission Control: botão `×` faz force-kill, drag reordena,
        // clique curto seleciona o app da célula e sai.
        if self.show_window_preview {
            const BTN_LEFT: u32 = 0x110;
            match state {
                wl_pointer::ButtonState::Pressed if button == BTN_LEFT => {
                    if let Some((idx, cell, window, hit_close)) = self.overview_hit_test(pos) {
                        if hit_close {
                            self.force_kill_window(&window);
                        } else {
                            self.overview_selected = Some(idx);
                            self.overview_drag = Some(crate::state::OverviewDragState {
                                window,
                                origin_index: idx,
                                press_pos: pos,
                                current_pos: pos,
                                grab_offset: pos - cell.loc.to_f64(),
                                dragging: false,
                            });
                        }
                    } else {
                        self.set_overview(false, false);
                    }
                }
                wl_pointer::ButtonState::Released if button == BTN_LEFT => {
                    if let Some(drag) = self.overview_drag.take() {
                        if !drag.dragging {
                            self.set_overview(false, false);
                            self.activate_window(drag.window);
                        }
                    }
                }
                _ => {}
            }
            return;
        }

        if wl_pointer::ButtonState::Pressed == state {
            self.update_keyboard_focus(pos, serial);
        };
        let pointer = self.pointer.clone();
        pointer.button(
            self,
            &ButtonEvent {
                button,
                state: state.try_into().unwrap(),
                serial,
                time: evt.time_msec(),
            },
        );
        pointer.frame(self);
    }

    /// Hit-test a pointer position against the Mission Control 3x2 grid.
    /// Returns `(index, cell_rect, window, hit_close_button)`.
    fn overview_hit_test(
        &self,
        pos: Point<f64, Logical>,
    ) -> Option<(
        usize,
        smithay::utils::Rectangle<i32, Logical>,
        smithay::desktop::Window,
        bool,
    )> {
        let output = self.space.outputs().next()?;
        let geo = self.space.output_geometry(output)?;
        if !geo.to_f64().contains(pos) {
            return None;
        }
        let windows: Vec<_> = self.space.elements_for_output(output).collect();
        if windows.is_empty() {
            return None;
        }
        let cells = crate::render::overview_grid_cells(geo, windows.len(), self.overview_scroll_x);
        windows
            .into_iter()
            .zip(cells)
            .enumerate()
            .find_map(|(idx, (window, cell))| {
                let preview = crate::render::overview_preview_rect(cell, window.bbox().size);
                let btn_rect = crate::render::overview_close_button_rect(preview);
                let hit_close = btn_rect.to_f64().contains(pos);
                if hit_close || preview.to_f64().contains(pos) {
                    Some((idx, cell, window.clone(), hit_close))
                } else {
                    None
                }
            })
    }

    fn update_overview_drag(&mut self, pos: Point<f64, Logical>) {
        const OVERVIEW_DRAG_THRESHOLD_PX: f64 = 8.0;
        if !self.show_window_preview {
            self.overview_drag = None;
            return;
        }
        if self.overview_drag.is_none() {
            return;
        }
        let area = self.output_area();
        let count = self
            .space
            .outputs()
            .next()
            .map(|o| self.space.elements_for_output(o).count())
            .unwrap_or(0);
        let scroll_x = self.overview_scroll_x;
        let reorder = {
            let Some(drag) = self.overview_drag.as_mut() else {
                return;
            };
            drag.current_pos = pos;
            if !drag.dragging {
                let dist = (pos.x - drag.press_pos.x).hypot(pos.y - drag.press_pos.y);
                if dist >= OVERVIEW_DRAG_THRESHOLD_PX {
                    drag.dragging = true;
                }
            }
            if !drag.dragging {
                return;
            }
            let from_idx = drag.origin_index;
            let target = crate::render::overview_drop_target_index(area, count, scroll_x, pos);
            if let Some(target_idx) = target.filter(|&i| i != from_idx) {
                drag.origin_index = target_idx;
                Some((from_idx, target_idx))
            } else {
                None
            }
        };
        if let Some((from_idx, target_idx)) = reorder {
            self.reorder_overview_window(from_idx, target_idx);
            self.overview_selected = Some(target_idx);
        }
    }

    fn update_keyboard_focus(&mut self, location: Point<f64, Logical>, serial: Serial) {
        let keyboard = self.seat.get_keyboard().unwrap();
        if self.pointer.is_grabbed() {
            return;
        }
        let output = self.space.output_under(location).next().cloned();
        if let Some(output) = output.as_ref() {
            let output_geo = self.space.output_geometry(output).unwrap();
            let layers = layer_map_for_output(output);
            if let Some(layer) = layers
                .layer_under(WlrLayer::Overlay, location - output_geo.loc.to_f64())
                .or_else(|| layers.layer_under(WlrLayer::Top, location - output_geo.loc.to_f64()))
            {
                if layer.can_receive_keyboard_focus() {
                    if let Some((_, _)) = layer.surface_under(
                        location
                            - output_geo.loc.to_f64()
                            - layers.layer_geometry(layer).unwrap().loc.to_f64(),
                        WindowSurfaceType::ALL,
                    ) {
                        keyboard.set_focus(self, Some(layer.wl_surface().clone()), serial);
                        return;
                    }
                }
            }
        }

        if let Some((window, _)) = self.space.element_under(location).map(|(w, p)| (w.clone(), p)) {
            if let Some(idx) = self.workspace_index_of(&window) {
                let ws = &mut self.workspaces[idx];
                if let Some(pos) = ws.windows.iter().position(|w| w.toplevel().map(|t| t.wl_surface()) == window.toplevel().map(|t| t.wl_surface())) {
                    let w = ws.windows.remove(pos);
                    ws.windows.push(w);
                }
                ws.focused = Some(window.clone());
            }
            if !self.show_window_preview && self.transition.is_none() {
                self.map_active_focused();
            }
            keyboard.set_focus(
                self,
                window.toplevel().map(|t| t.wl_surface().clone()),
                serial,
            );
        }
    }

    pub fn surface_under(
        &self,
        pos: Point<f64, Logical>,
    ) -> Option<(WlSurface, Point<f64, Logical>)> {
        let output = self.space.outputs().find(|o| {
            let geometry = self.space.output_geometry(o).unwrap();
            geometry.contains(pos.to_i32_round())
        })?;
        let output_geo = self.space.output_geometry(output).unwrap();
        let layers = layer_map_for_output(output);

        let mut under = None;
        if let Some(focus) = layers
            .layer_under(WlrLayer::Overlay, pos - output_geo.loc.to_f64())
            .or_else(|| layers.layer_under(WlrLayer::Top, pos - output_geo.loc.to_f64()))
            .and_then(|layer| {
                let layer_loc = layers.layer_geometry(layer).unwrap().loc;
                layer
                    .surface_under(
                        pos - output_geo.loc.to_f64() - layer_loc.to_f64(),
                        WindowSurfaceType::ALL,
                    )
                    .map(|(surface, loc)| (surface, loc + layer_loc + output_geo.loc))
            })
        {
            under = Some(focus);
        } else if let Some(focus) = self.space.element_under(pos).and_then(|(window, loc)| {
            window
                .surface_under(pos - loc.to_f64(), WindowSurfaceType::ALL)
                .map(|(surface, surf_loc)| (surface, surf_loc + loc))
        }) {
            under = Some(focus);
        } else if let Some(focus) = layers
            .layer_under(WlrLayer::Bottom, pos - output_geo.loc.to_f64())
            .or_else(|| layers.layer_under(WlrLayer::Background, pos - output_geo.loc.to_f64()))
            .and_then(|layer| {
                let layer_loc = layers.layer_geometry(layer).unwrap().loc;
                layer
                    .surface_under(
                        pos - output_geo.loc.to_f64() - layer_loc.to_f64(),
                        WindowSurfaceType::ALL,
                    )
                    .map(|(surface, loc)| (surface, loc + layer_loc + output_geo.loc))
            })
        {
            under = Some(focus)
        };
        under.map(|(s, l)| (s, l.to_f64()))
    }

    fn on_pointer_axis<B: InputBackend>(&mut self, evt: B::PointerAxisEvent) {
        let horizontal_amount = evt
            .amount(Axis::Horizontal)
            .unwrap_or_else(|| evt.amount_v120(Axis::Horizontal).unwrap_or(0.0) * 15.0 / 120.);
        let vertical_amount = evt
            .amount(Axis::Vertical)
            .unwrap_or_else(|| evt.amount_v120(Axis::Vertical).unwrap_or(0.0) * 15.0 / 120.);
        let horizontal_amount_discrete = evt.amount_v120(Axis::Horizontal);
        let vertical_amount_discrete = evt.amount_v120(Axis::Vertical);

        if self.show_window_preview {
            let delta = if horizontal_amount != 0.0 {
                horizontal_amount
            } else {
                vertical_amount
            };
            if delta != 0.0 {
                self.scroll_overview(delta * 8.0);
            }
            return;
        }

        let mut frame = AxisFrame::new(evt.time_msec()).source(evt.source());
        if horizontal_amount != 0.0 {
            frame = frame.relative_direction(Axis::Horizontal, evt.relative_direction(Axis::Horizontal));
            frame = frame.value(Axis::Horizontal, horizontal_amount);
            if let Some(discrete) = horizontal_amount_discrete {
                frame = frame.v120(Axis::Horizontal, discrete as i32);
            }
        }
        if vertical_amount != 0.0 {
            frame = frame.relative_direction(Axis::Vertical, evt.relative_direction(Axis::Vertical));
            frame = frame.value(Axis::Vertical, vertical_amount);
            if let Some(discrete) = vertical_amount_discrete {
                frame = frame.v120(Axis::Vertical, discrete as i32);
            }
        }
        if evt.source() == AxisSource::Finger {
            if evt.amount(Axis::Horizontal) == Some(0.0) {
                frame = frame.stop(Axis::Horizontal);
            }
            if evt.amount(Axis::Vertical) == Some(0.0) {
                frame = frame.stop(Axis::Vertical);
            }
        }
        let pointer = self.pointer.clone();
        pointer.axis(self, frame);
        pointer.frame(self);
    }

    fn on_pointer_move_absolute<B: InputBackend>(
        &mut self,
        evt: B::PointerMotionAbsoluteEvent,
        output: &Output,
    ) {
        let output_geo = self.space.output_geometry(output).unwrap();
        let pos = evt.position_transformed(output_geo.size) + output_geo.loc.to_f64();
        self.update_menu_bar_visibility_at(pos);
        self.update_overview_drag(pos);
        let serial = SCOUNTER.next_serial();
        let pointer = self.pointer.clone();
        let under = self.surface_under(pos);
        pointer.motion(
            self,
            under,
            &MotionEvent {
                location: pos,
                serial,
                time: evt.time_msec(),
            },
        );
        pointer.frame(self);
    }

    fn on_pointer_move<B: InputBackend>(&mut self, evt: B::PointerMotionEvent) {
        let mut pointer_location = self.pointer.current_location();
        let serial = SCOUNTER.next_serial();
        let pointer = self.pointer.clone();
        let under = self.surface_under(pointer_location);

        let mut pointer_locked = false;
        let mut pointer_confined = false;
        let mut confine_region = None;
        if let Some((surface, surface_loc)) = under.clone() {
            with_pointer_constraint(&surface, &pointer, |constraint| match constraint {
                Some(constraint) if constraint.is_active() => {
                    if !constraint.region().map_or(true, |x| {
                        x.contains((pointer_location - surface_loc).to_i32_round())
                    }) {
                        return;
                    }
                    match &*constraint {
                        PointerConstraint::Locked(_locked) => {
                            pointer_locked = true;
                        }
                        PointerConstraint::Confined(confine) => {
                            pointer_confined = true;
                            confine_region = confine.region().cloned();
                        }
                    }
                }
                _ => {}
            });
        }

        pointer.relative_motion(
            self,
            under.clone(),
            &RelativeMotionEvent {
                delta: evt.delta(),
                delta_unaccel: evt.delta_unaccel(),
                utime: evt.time(),
            },
        );

        if pointer_locked {
            pointer.frame(self);
            return;
        }

        pointer_location += evt.delta();
        pointer_location = self.clamp_coords(pointer_location);
        self.update_menu_bar_visibility_at(pointer_location);
        self.update_overview_drag(pointer_location);
        let new_under = self.surface_under(pointer_location);

        if pointer_confined {
            if let Some((surface, _surface_loc)) = &under {
                if new_under.as_ref().map(|(u, _)| u) != Some(surface) {
                    pointer.frame(self);
                    return;
                }
                if let Some(region) = confine_region {
                    if !region.contains((pointer_location - *_surface_loc).to_i32_round()) {
                        pointer.frame(self);
                        return;
                    }
                }
            }
        }

        pointer.motion(
            self,
            new_under.clone(),
            &MotionEvent {
                location: pointer_location,
                serial,
                time: evt.time_msec(),
            },
        );
        pointer.frame(self);

        if let Some((under_surf, surface_location)) = new_under {
            with_pointer_constraint(&under_surf, &pointer, |constraint| match constraint {
                Some(constraint) if !constraint.is_active() => {
                    let point = (pointer_location - surface_location).to_i32_round();
                    if constraint.region().map_or(true, |region| region.contains(point)) {
                        constraint.activate();
                    }
                }
                _ => {}
            });
        }
    }

    fn clamp_coords(&self, pos: Point<f64, Logical>) -> Point<f64, Logical> {
        if self.space.outputs().next().is_none() {
            return pos;
        }
        let (pos_x, pos_y) = pos.into();
        let max_x = self
            .space
            .outputs()
            .fold(0, |acc, o| acc + self.space.output_geometry(o).unwrap().size.w);
        let clamped_x = pos_x.clamp(0.0, max_x as f64);
        let max_y = self
            .space
            .outputs()
            .find(|o| {
                let geo = self.space.output_geometry(o).unwrap();
                geo.contains((clamped_x as i32, 0))
            })
            .map(|o| self.space.output_geometry(o).unwrap().size.h);

        if let Some(max_y) = max_y {
            let clamped_y = pos_y.clamp(0.0, max_y as f64);
            (clamped_x, clamped_y).into()
        } else {
            (clamped_x, pos_y).into()
        }
    }

    pub fn release_all_keys(&mut self) {
        let keyboard = self.seat.get_keyboard().unwrap();
        for keycode in keyboard.pressed_keys() {
            keyboard.input(
                self,
                keycode,
                KeyState::Released,
                SCOUNTER.next_serial(),
                0,
                |_, _, _| FilterResult::Forward::<bool>,
            );
        }
    }

    // ---- Trackpad gestures (system) ----

    fn on_gesture_swipe_begin<B: InputBackend>(&mut self, evt: B::GestureSwipeBeginEvent) {
        let fingers = evt.fingers();
        let needed = self.config.spaces.gesture_fingers.max(2);
        let consumed = fingers >= needed;
        debug!(fingers, needed, consumed, "gesture swipe begin");
        if consumed {
            self.gesture = Some(GestureState {
                fingers,
                dx: 0.0,
                dy: 0.0,
                target: None,
                dir: 0,
                consumed: true,
            });
            return;
        }
        let serial = SCOUNTER.next_serial();
        let pointer = self.pointer.clone();
        pointer.gesture_swipe_begin(
            self,
            &smithay::input::pointer::GestureSwipeBeginEvent {
                serial,
                time: evt.time_msec(),
                fingers,
            },
        );
    }

    fn gesture_progress(&self, dx: f64) -> f64 {
        let width = self
            .output_geometry_first()
            .map(|g| g.size.w as f64)
            .unwrap_or(1280.0);
        (dx.abs() / (width * 0.35)).clamp(0.0, 1.0)
    }

    fn on_gesture_swipe_update<B: InputBackend>(&mut self, evt: B::GestureSwipeUpdateEvent) {
        if self.gesture.as_ref().is_some_and(|g| g.consumed) {
            let delta = evt.delta();
            let mut gesture = self.gesture.take().unwrap();
            gesture.dx += delta.x;
            gesture.dy += delta.y;

            // Dominant vertical swipe (e.g. 3/4-finger Mission Control / Launchpad)
            // does not start a horizontal Space transition.
            let horizontal = gesture.dx.abs() >= gesture.dy.abs();
            debug!(
                fingers = gesture.fingers,
                delta_x = delta.x,
                delta_y = delta.y,
                dx = gesture.dx,
                dy = gesture.dy,
                horizontal,
                target = ?gesture.target,
                "gesture swipe update"
            );
            if self.show_window_preview && horizontal {
                self.scroll_overview(-delta.x * 2.0);
                self.gesture = Some(gesture);
                return;
            }

            if gesture.target.is_none() && horizontal && gesture.dx.abs() > 10.0 {
                let dir = if gesture.dx < 0.0 { 1 } else { -1 };
                let at_empty_last = dir > 0
                    && self.active_workspace + 1 >= self.workspaces.len()
                    && self
                        .workspaces
                        .get(self.active_workspace)
                        .is_some_and(|ws| ws.windows.is_empty());
                let target = self.active_workspace as i32 + dir;
                if target >= 0 && !at_empty_last {
                    let target = target as usize;
                    self.ensure_workspace(target);
                    debug!(fingers = gesture.fingers, target, dir, "gesture swipe target selected");
                    gesture.dir = dir;
                    gesture.target = Some(target);
                    let from = self
                        .base_window_in(self.active_workspace)
                        .or_else(|| self.focused_window());
                    let to = self
                        .base_window_in(target)
                        .or_else(|| self.focused_window_in(target));
                    self.transition = Some(Transition {
                        from,
                        to,
                        dir,
                        start: std::time::Instant::now(),
                        duration_ms: 10_000,
                        from_progress: 0.0,
                        to_progress: 0.0,
                    });
                }
            }

            if gesture.target.is_some() && horizontal {
                let p = self.gesture_progress(gesture.dx);
                if let Some(tr) = &mut self.transition {
                    tr.from_progress = p;
                    tr.to_progress = p;
                    tr.start = std::time::Instant::now();
                }
                self.gesture = Some(gesture);
                self.update_transition();
                return;
            }

            self.gesture = Some(gesture);
            return;
        }

        let pointer = self.pointer.clone();
        pointer.gesture_swipe_update(
            self,
            &smithay::input::pointer::GestureSwipeUpdateEvent {
                time: evt.time_msec(),
                delta: evt.delta(),
            },
        );
    }

    fn on_gesture_swipe_end<B: InputBackend>(&mut self, evt: B::GestureSwipeEndEvent) {
        if self.gesture.as_ref().is_some_and(|g| g.consumed) {
            let gesture = self.gesture.take().unwrap();
            let threshold = self.config.spaces.gesture_threshold;
            let cancelled = evt.cancelled();
            let outcome = classify_swipe_end(
                gesture.fingers,
                gesture.dx,
                gesture.dy,
                gesture.dir,
                gesture.target,
                threshold,
                cancelled,
            );
            debug!(
                fingers = gesture.fingers,
                dx = gesture.dx,
                dy = gesture.dy,
                dir = gesture.dir,
                target = ?gesture.target,
                threshold,
                cancelled,
                ?outcome,
                "gesture swipe end"
            );

            match outcome {
                SwipeEndOutcome::Cancelled | SwipeEndOutcome::CancelWorkspace => {
                    if let Some(mut tr) = self.transition.clone() {
                        let p = self.gesture_progress(gesture.dx);
                        let base = self.config.spaces.animation_ms.max(1) as f64;
                        tr.from_progress = p;
                        tr.to_progress = 0.0;
                        tr.start = std::time::Instant::now();
                        tr.duration_ms = (p * base).max(1.0) as u64;
                        self.transition = Some(tr);
                        self.update_transition();
                    }
                }
                SwipeEndOutcome::OpenAppsOverview => {
                    if self.transition.is_some() {
                        self.transition = None;
                    }
                    info!(fingers = gesture.fingers, "gesture opening window overview");
                    self.set_overview(true, true);
                }
                SwipeEndOutcome::InstalledAppsOverview => {
                    if self.transition.is_some() {
                        self.transition = None;
                    }
                    info!(
                        fingers = gesture.fingers,
                        "gesture opening installed apps overview"
                    );
                    self.set_installed_apps_overview(true);
                }
                SwipeEndOutcome::CloseOverview => {
                    if self.transition.is_some() {
                        self.transition = None;
                    }
                    if self.show_window_preview {
                        self.set_overview(false, false);
                    } else if self.show_installed_apps_overview
                        || self.has_layer_namespace("ivy-launchpad")
                    {
                        self.set_installed_apps_overview(false);
                    }
                }
                SwipeEndOutcome::CommitWorkspace(target) => {
                    info!(
                        target,
                        fingers = gesture.fingers,
                        "gesture committing workspace switch"
                    );
                    let tr = self.transition.clone();
                    let p = self.gesture_progress(gesture.dx);
                    self.ensure_workspace(target);
                    self.active_workspace = target;
                    if let Some(mut tr) = tr {
                        let base = self.config.spaces.animation_ms.max(1) as f64;
                        tr.from_progress = p;
                        tr.to_progress = 1.0;
                        tr.start = std::time::Instant::now();
                        tr.duration_ms = ((1.0 - p) * base).max(1.0) as u64;
                        self.transition = Some(tr);
                    }
                    let focused = self.focused_window();
                    // Move keyboard focus to destination immediately while the slide finishes.
                    let serial = SCOUNTER.next_serial();
                    let keyboard = self.seat.get_keyboard().unwrap();
                    keyboard.set_focus(
                        self,
                        focused.and_then(|w| w.toplevel().map(|t| t.wl_surface().clone())),
                        serial,
                    );
                    self.update_transition();
                    self.sync_close_button_watchers();
                }
                SwipeEndOutcome::None => {}
            }
            return;
        }

        let serial = SCOUNTER.next_serial();
        let pointer = self.pointer.clone();
        pointer.gesture_swipe_end(
            self,
            &smithay::input::pointer::GestureSwipeEndEvent {
                serial,
                time: evt.time_msec(),
                cancelled: evt.cancelled(),
            },
        );
    }

    fn on_gesture_pinch_begin<B: InputBackend>(&mut self, evt: B::GesturePinchBeginEvent) {
        let serial = SCOUNTER.next_serial();
        let pointer = self.pointer.clone();
        pointer.gesture_pinch_begin(
            self,
            &smithay::input::pointer::GesturePinchBeginEvent {
                serial,
                time: evt.time_msec(),
                fingers: evt.fingers(),
            },
        );
    }

    fn on_gesture_pinch_update<B: InputBackend>(&mut self, evt: B::GesturePinchUpdateEvent) {
        let pointer = self.pointer.clone();
        pointer.gesture_pinch_update(
            self,
            &smithay::input::pointer::GesturePinchUpdateEvent {
                time: evt.time_msec(),
                delta: evt.delta(),
                scale: evt.scale(),
                rotation: evt.rotation(),
            },
        );
    }

    fn on_gesture_pinch_end<B: InputBackend>(&mut self, evt: B::GesturePinchEndEvent) {
        let serial = SCOUNTER.next_serial();
        let pointer = self.pointer.clone();
        pointer.gesture_pinch_end(
            self,
            &smithay::input::pointer::GesturePinchEndEvent {
                serial,
                time: evt.time_msec(),
                cancelled: evt.cancelled(),
            },
        );
    }

    fn on_gesture_hold_begin<B: InputBackend>(&mut self, evt: B::GestureHoldBeginEvent) {
        let serial = SCOUNTER.next_serial();
        let pointer = self.pointer.clone();
        pointer.gesture_hold_begin(
            self,
            &smithay::input::pointer::GestureHoldBeginEvent {
                serial,
                time: evt.time_msec(),
                fingers: evt.fingers(),
            },
        );
    }

    fn on_gesture_hold_end<B: InputBackend>(&mut self, evt: B::GestureHoldEndEvent) {
        let serial = SCOUNTER.next_serial();
        let pointer = self.pointer.clone();
        pointer.gesture_hold_end(
            self,
            &smithay::input::pointer::GestureHoldEndEvent {
                serial,
                time: evt.time_msec(),
                cancelled: evt.cancelled(),
            },
        );
    }
}

// ---- Backend windowed (winit) ----

impl<BackendData: Backend> IvyState<BackendData> {
    pub fn process_input_event_windowed<B: InputBackend>(&mut self, event: InputEvent<B>, _output_name: &str) {
        match event {
            InputEvent::Keyboard { event } => {
                let action = self.keyboard_key_to_action::<B>(event);
                self.process_common_key_action(action);
            }
            InputEvent::PointerMotionAbsolute { event } => {
                let output = self.space.outputs().next().unwrap().clone();
                self.on_pointer_move_absolute::<B>(event, &output);
            }
            InputEvent::PointerButton { event } => self.on_pointer_button::<B>(event),
            InputEvent::PointerAxis { event } => self.on_pointer_axis::<B>(event),
            _ => {}
        }
    }
}

// ---- Backend TTY/udev (libinput) ----

impl IvyState<crate::udev::UdevData> {
    pub fn process_input_event<B: InputBackend>(&mut self, event: InputEvent<B>) {
        match event {
            InputEvent::Keyboard { event, .. } => match self.keyboard_key_to_action::<B>(event) {
                KeyAction::VtSwitch(vt) => {
                    info!(to = vt, "Trying to switch vt");
                    if let Err(err) = self.backend_data.session.change_vt(vt as i32) {
                        tracing::error!(vt, "Error switching vt: {}", err);
                    }
                }
                action => self.process_common_key_action(action),
            },
            InputEvent::PointerMotion { event, .. } => self.on_pointer_move::<B>(event),
            InputEvent::PointerMotionAbsolute { event, .. } => {
                let output = self.space.outputs().next().unwrap().clone();
                self.on_pointer_move_absolute::<B>(event, &output);
            }
            InputEvent::PointerButton { event, .. } => self.on_pointer_button::<B>(event),
            InputEvent::PointerAxis { event, .. } => self.on_pointer_axis::<B>(event),
            InputEvent::GestureSwipeBegin { event, .. } => self.on_gesture_swipe_begin::<B>(event),
            InputEvent::GestureSwipeUpdate { event, .. } => self.on_gesture_swipe_update::<B>(event),
            InputEvent::GestureSwipeEnd { event, .. } => self.on_gesture_swipe_end::<B>(event),
            InputEvent::GesturePinchBegin { event, .. } => self.on_gesture_pinch_begin::<B>(event),
            InputEvent::GesturePinchUpdate { event, .. } => self.on_gesture_pinch_update::<B>(event),
            InputEvent::GesturePinchEnd { event, .. } => self.on_gesture_pinch_end::<B>(event),
            InputEvent::GestureHoldBegin { event, .. } => self.on_gesture_hold_begin::<B>(event),
            InputEvent::GestureHoldEnd { event, .. } => self.on_gesture_hold_end::<B>(event),
            _ => {}
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum SwipeEndOutcome {
    Cancelled,
    OpenAppsOverview,
    InstalledAppsOverview,
    CloseOverview,
    CommitWorkspace(usize),
    CancelWorkspace,
    None,
}

fn classify_swipe_end(
    fingers: u32,
    dx: f64,
    dy: f64,
    dir: i32,
    target: Option<usize>,
    threshold: f64,
    cancelled: bool,
) -> SwipeEndOutcome {
    if cancelled {
        return SwipeEndOutcome::Cancelled;
    }
    let vertical = dy.abs() > dx.abs();
    if vertical && fingers >= 3 && dy.abs() >= threshold {
        if dy < 0.0 {
            if fingers >= 4 {
                return SwipeEndOutcome::InstalledAppsOverview;
            }
            return SwipeEndOutcome::OpenAppsOverview;
        }
        return SwipeEndOutcome::CloseOverview;
    }
    if let Some(target) = target {
        let committed = dx.abs() >= threshold && (dx < 0.0) == (dir > 0);
        if committed {
            SwipeEndOutcome::CommitWorkspace(target)
        } else {
            SwipeEndOutcome::CancelWorkspace
        }
    } else {
        SwipeEndOutcome::None
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn mods(logo: bool, ctrl: bool, shift: bool, alt: bool) -> ModifiersState {
        ModifiersState {
            logo,
            ctrl,
            shift,
            alt,
            ..Default::default()
        }
    }

    #[test]
    fn macos_edit_and_app_shortcuts() {
        let cmd = mods(true, false, false, false);
        let cmd_shift = mods(true, false, true, false);

        for (sym, code, expect_term_shift) in [
            (Keysym::c, 46 + 8, true),
            (Keysym::v, 47 + 8, true),
            (Keysym::x, 45 + 8, false),
            (Keysym::z, 44 + 8, false),
            (Keysym::a, 30 + 8, false),
            (Keysym::f, 33 + 8, false),
            (Keysym::s, 31 + 8, false),
            (Keysym::t, 20 + 8, false),
            (Keysym::w, 17 + 8, false),
            (Keysym::r, 19 + 8, false),
            (Keysym::l, 38 + 8, false),
            (Keysym::n, 49 + 8, true),
            (Keysym::p, 25 + 8, false),
        ] {
            let kc = Keycode::new(code);
            assert_eq!(
                process_keyboard_shortcut(cmd, sym, kc, false, true),
                Some(KeyAction::InjectCtrlShortcut {
                    keycode: kc,
                    extra_shift_in_terminal: expect_term_shift,
                })
            );
        }

        // Cmd+Shift+Z and Cmd+Shift+T (uppercase keysyms).
        assert_eq!(
            process_keyboard_shortcut(cmd_shift, Keysym::Z, Keycode::new(44 + 8), false, true),
            Some(KeyAction::InjectCtrlShortcut {
                keycode: Keycode::new(44 + 8),
                extra_shift_in_terminal: false,
            })
        );
        assert_eq!(
            process_keyboard_shortcut(cmd_shift, Keysym::T, Keycode::new(20 + 8), false, true),
            Some(KeyAction::InjectCtrlShortcut {
                keycode: Keycode::new(20 + 8),
                extra_shift_in_terminal: false,
            })
        );

        // close_on_cmd_w = true keeps CloseFocused for Cmd+W.
        assert_eq!(
            process_keyboard_shortcut(cmd, Keysym::w, Keycode::new(17 + 8), true, true),
            Some(KeyAction::CloseFocused)
        );
    }

    #[test]
    fn macos_shortcuts_disabled_and_native_passthrough() {
        let cmd = mods(true, false, false, false);
        let ctrl = mods(false, true, false, false);
        let cmd_ctrl = mods(true, true, false, false);
        let cmd_alt = mods(true, false, false, true);

        assert_eq!(
            process_keyboard_shortcut(cmd, Keysym::c, Keycode::new(46 + 8), false, false),
            None
        );
        assert_eq!(
            process_keyboard_shortcut(cmd, Keysym::v, Keycode::new(47 + 8), false, false),
            None
        );
        assert_eq!(
            process_keyboard_shortcut(ctrl, Keysym::c, Keycode::new(46 + 8), false, true),
            None
        );
        assert_eq!(
            process_keyboard_shortcut(cmd_ctrl, Keysym::c, Keycode::new(46 + 8), false, true),
            None
        );
        assert_eq!(
            process_keyboard_shortcut(cmd_alt, Keysym::c, Keycode::new(46 + 8), false, true),
            None
        );
    }

    #[test]
    fn system_shortcuts_preserved() {
        let cmd = mods(true, false, false, false);
        assert_eq!(
            process_keyboard_shortcut(cmd, Keysym::q, Keycode::new(16 + 8), false, true),
            Some(KeyAction::CloseFocused)
        );
        assert_eq!(
            process_keyboard_shortcut(cmd, Keysym::m, Keycode::new(50 + 8), false, true),
            Some(KeyAction::MinimizeFocused)
        );
        assert_eq!(
            process_keyboard_shortcut(cmd, Keysym::space, Keycode::new(57 + 8), false, true),
            Some(KeyAction::LaunchLauncher)
        );
        assert_eq!(
            process_keyboard_shortcut(cmd, Keysym::Tab, Keycode::new(15 + 8), false, true),
            Some(KeyAction::CycleApp(1))
        );
        assert_eq!(
            process_keyboard_shortcut(cmd, Keysym::Left, Keycode::new(105 + 8), false, true),
            Some(KeyAction::SwitchSpace(-1))
        );
        assert_eq!(
            process_keyboard_shortcut(cmd, Keysym::Right, Keycode::new(106 + 8), false, true),
            Some(KeyAction::SwitchSpace(1))
        );
    }

    #[test]
    fn cmd_escape_opens_pamela_chat() {
        let cmd = mods(true, false, false, false);
        assert_eq!(
            process_keyboard_shortcut(cmd, Keysym::Escape, Keycode::new(1 + 8), false, true),
            Some(KeyAction::Run(PAMELA_CHAT_CMD.into()))
        );
        // Cmd+Opt+Esc and Cmd+Ctrl+Esc stay Quit (checked before Pamela).
        let cmd_alt = mods(true, false, false, true);
        assert_eq!(
            process_keyboard_shortcut(cmd_alt, Keysym::Escape, Keycode::new(1 + 8), false, true),
            Some(KeyAction::Quit)
        );
        let cmd_ctrl = mods(true, true, false, false);
        assert_eq!(
            process_keyboard_shortcut(cmd_ctrl, Keysym::Escape, Keycode::new(1 + 8), false, true),
            Some(KeyAction::Quit)
        );
    }

    #[test]
    fn cmd_down_opens_installed_apps_overview() {
        let cmd = mods(true, false, false, false);
        assert_eq!(
            process_keyboard_shortcut(cmd, Keysym::Down, Keycode::new(108 + 8), false, true),
            Some(KeyAction::ShowInstalledAppsOverview)
        );
    }

    #[test]
    fn gesture_3_vs_4_finger_distinction() {
        let threshold = 50.0;

        // 3-finger vertical swipe up always opens window overview regardless of distance.
        assert_eq!(
            classify_swipe_end(3, 0.0, -60.0, 0, None, threshold, false),
            SwipeEndOutcome::OpenAppsOverview
        );
        assert_eq!(
            classify_swipe_end(3, 0.0, -250.0, 0, None, threshold, false),
            SwipeEndOutcome::OpenAppsOverview
        );

        // 4+ finger vertical swipe up opens installed apps overview.
        assert_eq!(
            classify_swipe_end(4, 0.0, -60.0, 0, None, threshold, false),
            SwipeEndOutcome::InstalledAppsOverview
        );

        // Vertical swipe down closes overview for both 3 and 4 fingers.
        assert_eq!(
            classify_swipe_end(3, 0.0, 60.0, 0, None, threshold, false),
            SwipeEndOutcome::CloseOverview
        );
        assert_eq!(
            classify_swipe_end(4, 0.0, 60.0, 0, None, threshold, false),
            SwipeEndOutcome::CloseOverview
        );

        // Horizontal workspace swipe commit / cancel / no target.
        assert_eq!(
            classify_swipe_end(3, -80.0, 5.0, 1, Some(1), threshold, false),
            SwipeEndOutcome::CommitWorkspace(1)
        );
        assert_eq!(
            classify_swipe_end(3, -20.0, 5.0, 1, Some(1), threshold, false),
            SwipeEndOutcome::CancelWorkspace
        );
        assert_eq!(
            classify_swipe_end(3, 20.0, 5.0, 0, None, threshold, false),
            SwipeEndOutcome::None
        );

        // Cancelled gesture always cancels.
        assert_eq!(
            classify_swipe_end(3, 0.0, -120.0, 0, None, threshold, true),
            SwipeEndOutcome::Cancelled
        );
        assert_eq!(
            classify_swipe_end(3, -120.0, 0.0, 1, Some(1), threshold, true),
            SwipeEndOutcome::Cancelled
        );
    }

    #[test]
    fn overview_keyboard_select_activate_and_cmd_reorder() {
        let none = mods(false, false, false, false);
        let shift = mods(false, false, true, false);
        let cmd = mods(true, false, false, false);

        assert_eq!(process_overview_key(none, Keysym::Escape), Some(KeyAction::CloseOverview));
        assert_eq!(process_overview_key(none, Keysym::Return), Some(KeyAction::ActivateOverviewSelected));
        assert_eq!(process_overview_key(none, Keysym::KP_Enter), Some(KeyAction::ActivateOverviewSelected));
        assert_eq!(process_overview_key(none, Keysym::space), Some(KeyAction::ActivateOverviewSelected));
        assert_eq!(process_overview_key(none, Keysym::Tab), Some(KeyAction::CycleOverview(1)));
        assert_eq!(process_overview_key(shift, Keysym::Tab), Some(KeyAction::CycleOverview(-1)));
        assert_eq!(process_overview_key(none, Keysym::ISO_Left_Tab), Some(KeyAction::CycleOverview(-1)));

        assert_eq!(process_overview_key(none, Keysym::Left), Some(KeyAction::SelectOverview(-1, 0)));
        assert_eq!(process_overview_key(none, Keysym::Right), Some(KeyAction::SelectOverview(1, 0)));
        assert_eq!(process_overview_key(none, Keysym::Up), Some(KeyAction::SelectOverview(0, -1)));
        assert_eq!(process_overview_key(none, Keysym::Down), Some(KeyAction::SelectOverview(0, 1)));

        assert_eq!(process_overview_key(cmd, Keysym::Left), Some(KeyAction::MoveOverviewSelected(-1, 0)));
        assert_eq!(process_overview_key(cmd, Keysym::Right), Some(KeyAction::MoveOverviewSelected(1, 0)));
        assert_eq!(process_overview_key(cmd, Keysym::Up), Some(KeyAction::MoveOverviewSelected(0, -1)));
        assert_eq!(process_overview_key(cmd, Keysym::Down), Some(KeyAction::MoveOverviewSelected(0, 1)));

        // Non-overview shortcuts like F3 fall through to process_keyboard_shortcut.
        assert_eq!(process_overview_key(none, Keysym::F3), None);
    }
}
