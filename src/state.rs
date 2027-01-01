//! Estado global do compositor: protocolos Smithay + Spaces do Ivy.
//!
//! Baseado na arquitetura do Anvil (Smithay), com simplificações:
//! foco de teclado/pointer é direto no `WlSurface` (sem enum próprio),
//! nada de XWayland/tablet/SSD — janelas são sempre fullscreen num Space.

use std::{
    collections::HashMap,
    os::unix::io::OwnedFd,
    sync::{atomic::AtomicBool, Arc},
    time::Duration,
};

use tracing::{info, warn};

use smithay::{
    backend::renderer::element::{
        default_primary_scanout_output_compare, utils::select_dmabuf_feedback, RenderElementStates,
    },
    delegate_compositor, delegate_data_control, delegate_data_device, delegate_fractional_scale,
    delegate_input_method_manager, delegate_keyboard_shortcuts_inhibit, delegate_layer_shell,
    delegate_output, delegate_pointer_constraints, delegate_pointer_gestures, delegate_presentation,
    delegate_primary_selection, delegate_relative_pointer, delegate_seat, delegate_security_context,
    delegate_shm, delegate_text_input_manager, delegate_viewporter, delegate_virtual_keyboard_manager,
    delegate_xdg_activation, delegate_xdg_decoration, delegate_xdg_foreign, delegate_xdg_shell,
    desktop::{
        utils::{
            surface_presentation_feedback_flags_from_states, surface_primary_scanout_output,
            update_surface_primary_scanout_output, with_surfaces_surface_tree, OutputPresentationFeedback,
        },
        PopupKind, PopupManager, Space, Window,
    },
    input::{
        keyboard::{Keycode, LedState},
        pointer::{CursorImageStatus, CursorImageSurfaceData, PointerHandle},
        Seat, SeatHandler, SeatState,
    },
    output::Output,
    reexports::{
        calloop::{generic::Generic, Interest, LoopHandle, Mode, PostAction},
        wayland_server::{
            backend::{ClientData, ClientId, DisconnectReason},
            protocol::{wl_data_source::WlDataSource, wl_surface::WlSurface},
            Client, Display, DisplayHandle, Resource,
        },
    },
    utils::{Clock, Logical, Monotonic, Point, Rectangle, Time},
    wayland::{
        commit_timing::{CommitTimerBarrierStateUserData, CommitTimingManagerState},
        compositor::{get_parent, with_states, CompositorClientState, CompositorHandler, CompositorState},
        dmabuf::DmabufFeedback,
        fifo::{FifoBarrierCachedState, FifoManagerState},
        fractional_scale::{with_fractional_scale, FractionalScaleHandler, FractionalScaleManagerState},
        input_method::{InputMethodHandler, InputMethodManagerState, PopupSurface},
        keyboard_shortcuts_inhibit::{
            KeyboardShortcutsInhibitHandler, KeyboardShortcutsInhibitState, KeyboardShortcutsInhibitor,
        },
        output::{OutputHandler, OutputManagerState},
        pointer_constraints::{with_pointer_constraint, PointerConstraintsHandler, PointerConstraintsState},
        pointer_gestures::PointerGesturesState,
        presentation::PresentationState,
        relative_pointer::RelativePointerManagerState,
        security_context::{
            SecurityContext, SecurityContextHandler, SecurityContextListenerSource, SecurityContextState,
        },
        selection::{
            data_device::{
                set_data_device_focus, ClientDndGrabHandler, DataDeviceHandler, DataDeviceState,
                ServerDndGrabHandler,
            },
            primary_selection::{set_primary_focus, PrimarySelectionHandler, PrimarySelectionState},
            wlr_data_control::{DataControlHandler, DataControlState},
            SelectionHandler,
        },
        shell::{
            wlr_layer::WlrLayerShellState,
            xdg::{
                decoration::{XdgDecorationHandler, XdgDecorationState},
                ToplevelSurface, XdgShellState,
            },
        },
        shm::{ShmHandler, ShmState},
        single_pixel_buffer::SinglePixelBufferState,
        socket::ListeningSocketSource,
        text_input::TextInputManagerState,
        viewporter::ViewporterState,
        virtual_keyboard::VirtualKeyboardManagerState,
        xdg_activation::{
            XdgActivationHandler, XdgActivationState, XdgActivationToken, XdgActivationTokenData,
        },
        xdg_foreign::{XdgForeignHandler, XdgForeignState},
    },
};

use crate::{
    config::Config,
    shell::{GestureState, Transition, Workspace},
};

#[derive(Debug, Default)]
pub struct ClientState {
    pub compositor_state: CompositorClientState,
    pub security_context: Option<SecurityContext>,
}
impl ClientData for ClientState {
    fn initialized(&self, _client_id: ClientId) {}
    fn disconnected(&self, _client_id: ClientId, _reason: DisconnectReason) {}
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ClientDecoration {
    ServerSide,
    ClientSide,
}

fn should_show_close_for_app(app_id: &str, deco: Option<ClientDecoration>) -> bool {
    let id = app_id.to_ascii_lowercase();
    if id.contains("chrome") || id.contains("chromium") {
        return false;
    }
    if matches!(
        id.as_str(),
        "google-chrome"
            | "google-chrome-stable"
            | "google-chrome-beta"
            | "google-chrome-unstable"
            | "chromium"
            | "chromium-browser"
            | "brave-browser"
            | "vivaldi-stable"
            | "microsoft-edge"
            | "opera"
            | "firefox"
            | "firefox-esr"
            | "librewolf"
            | "zen"
            | "zen-alpha"
            | "code"
            | "code-oss"
            | "codium"
            | "discord"
            | "vesktop"
            | "slack"
            | "spotify"
    ) {
        return false;
    }
    match deco {
        Some(ClientDecoration::ServerSide) => true,
        Some(ClientDecoration::ClientSide) => false,
        None => matches!(
            id.as_str(),
            "foot"
                | "footclient"
                | "alacritty"
                | "kitty"
                | "wezterm"
                | "com.mitchellh.ghostty"
                | "ivy-settings"
                | "ivy-pi-chat"
        ),
    }
}

fn truncate_chars(s: &str, max_chars: usize) -> String {
    let mut chars = s.chars();
    let collected: String = chars.by_ref().take(max_chars).collect();
    if chars.next().is_some() {
        format!("{collected}…")
    } else {
        collected
    }
}

fn json_escape(s: &str) -> String {
    let mut out = String::with_capacity(s.len());
    for ch in s.chars() {
        match ch {
            '\\' => out.push_str("\\\\"),
            '"' => out.push_str("\\\""),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            c if (c as u32) < 0x20 => {}
            c => out.push(c),
        }
    }
    out
}

fn sanitize_tsv(s: &str) -> String {
    s.chars()
        .map(|c| match c {
            '\t' | '\r' | '\n' => ' ',
            other => other,
        })
        .collect()
}

fn format_app_display_name(app_id: &str, title: &str) -> String {
    let raw = app_id.trim();
    let id = raw.to_ascii_lowercase();
    if id.starts_with("google-chrome") {
        return "Google Chrome".to_string();
    }
    if id.starts_with("chromium") {
        return "Chromium".to_string();
    }
    if id.starts_with("firefox") {
        return "Firefox".to_string();
    }
    if id.starts_with("brave-browser") {
        return "Brave".to_string();
    }
    if id.starts_with("zen") {
        return "Zen".to_string();
    }
    if id.starts_with("vivaldi") {
        return "Vivaldi".to_string();
    }
    if id.starts_with("microsoft-edge") {
        return "Edge".to_string();
    }
    if id.starts_with("opera") {
        return "Opera".to_string();
    }
    if id.starts_with("gimp") {
        return "GIMP".to_string();
    }
    match id.as_str() {
        "foot" | "footclient" => return "Terminal".to_string(),
        "alacritty" => return "Alacritty".to_string(),
        "kitty" => return "Kitty".to_string(),
        "wezterm" | "org.wezfurlong.wezterm" => return "WezTerm".to_string(),
        "com.mitchellh.ghostty" | "ghostty" => return "Ghostty".to_string(),
        "code" | "code-oss" | "codium" => return "VS Code".to_string(),
        "discord" | "vesktop" => return "Discord".to_string(),
        "slack" => return "Slack".to_string(),
        "spotify" => return "Spotify".to_string(),
        "libreoffice-writer" => return "LibreOffice Writer".to_string(),
        "libreoffice-calc" => return "LibreOffice Calc".to_string(),
        "libreoffice-impress" => return "LibreOffice Impress".to_string(),
        _ => {}
    }

    if !raw.is_empty() {
        let stripped = raw.strip_suffix(".desktop").unwrap_or(raw);
        let segment = stripped.rsplit('.').next().unwrap_or(stripped);
        let spaced = segment.replace(['-', '_'], " ");
        let words: Vec<String> = spaced
            .split_whitespace()
            .map(|word| {
                let mut chars = word.chars();
                match chars.next() {
                    Some(first) => first.to_uppercase().collect::<String>() + chars.as_str(),
                    None => String::new(),
                }
            })
            .collect();
        let joined = words.join(" ");
        if !joined.is_empty() {
            return joined;
        }
    }

    let t = title.trim();
    if !t.is_empty() {
        return truncate_chars(t, 24);
    }

    "Application".to_string()
}

/// Estado físico dos modificadores relevantes para síntese segura de atalhos.
#[derive(Debug, Default, Clone, Copy)]
pub struct PhysicalModifiers {
    pub left_meta: bool,
    pub right_meta: bool,
    pub left_shift: bool,
    pub right_shift: bool,
    pub left_ctrl: bool,
    pub right_ctrl: bool,
}

/// Active pointer press / drag state inside Mission Control.
#[derive(Debug, Clone)]
pub struct OverviewDragState {
    pub window: Window,
    pub origin_index: usize,
    pub press_pos: Point<f64, Logical>,
    pub current_pos: Point<f64, Logical>,
    pub grab_offset: Point<f64, Logical>,
    pub dragging: bool,
}

#[derive(Debug)]
pub struct IvyState<BackendData: Backend + 'static> {
    pub backend_data: BackendData,
    pub socket_name: Option<String>,
    pub display_handle: DisplayHandle,
    pub running: Arc<AtomicBool>,
    pub handle: LoopHandle<'static, IvyState<BackendData>>,

    pub config: Config,

    // desktop: UM Space do Smithay; só a janela focada do Space ativo
    // (mais a outra durante a animação) fica mapeada nele.
    pub space: Space<Window>,
    pub popups: PopupManager,

    // Spaces estilo macOS: sequencia de desktops, cada um com sua pilha
    // de apps fullscreen. O último da pilha é o app focado (MRU).
    pub workspaces: Vec<Workspace>,
    pub active_workspace: usize,
    pub transition: Option<Transition>,
    pub gesture: Option<GestureState>,
    pub show_installed_apps_overview: bool,

    // smithay state
    pub compositor_state: CompositorState,
    pub data_device_state: DataDeviceState,
    pub layer_shell_state: WlrLayerShellState,
    pub output_manager_state: OutputManagerState,
    pub primary_selection_state: PrimarySelectionState,
    pub data_control_state: DataControlState,
    pub seat_state: SeatState<IvyState<BackendData>>,
    pub keyboard_shortcuts_inhibit_state: KeyboardShortcutsInhibitState,
    pub shm_state: ShmState,
    pub viewporter_state: ViewporterState,
    pub xdg_activation_state: XdgActivationState,
    pub xdg_decoration_state: XdgDecorationState,
    pub xdg_foreign_state: XdgForeignState,
    pub xdg_shell_state: XdgShellState,
    pub presentation_state: PresentationState,
    pub fractional_scale_manager_state: FractionalScaleManagerState,
    pub single_pixel_buffer_state: SinglePixelBufferState,
    pub fifo_manager_state: FifoManagerState,
    pub commit_timing_manager_state: CommitTimingManagerState,
    pub screencopy_state: crate::screencopy::ScreencopyManagerState,
    pub pending_screencopies: Vec<crate::screencopy::PendingScreencopy>,

    pub dnd_icon: Option<DndIcon>,

    // input-related fields
    pub suppressed_keys: Vec<Keycode>,
    pub physical_modifiers: PhysicalModifiers,
    pub cursor_status: CursorImageStatus,
    pub seat_name: String,
    pub seat: Seat<IvyState<BackendData>>,
    pub clock: Clock<Monotonic>,
    pub pointer: PointerHandle<IvyState<BackendData>>,

    /// Mission Control (preview of open windows across Spaces).
    pub show_window_preview: bool,
    /// Horizontal scroll offset (logical px) for the 3x2 overview grid when > 6 windows.
    pub overview_scroll_x: f64,
    /// Currently selected card index inside Mission Control for keyboard navigation.
    pub overview_selected: Option<usize>,
    /// Active pointer press / drag state inside Mission Control.
    pub overview_drag: Option<OverviewDragState>,
    /// Pre-rendered `×` badge buffers for Mission Control cards (normal & hovered).
    pub overview_close_btn_normal: smithay::backend::renderer::element::memory::MemoryRenderBuffer,
    pub overview_close_btn_hover: smithay::backend::renderer::element::memory::MemoryRenderBuffer,

    /// Autohide da barra superior (layer `Top`): visível só com o ponteiro
    /// no topo do output, estilo fullscreen do macOS.
    pub menu_bar_visible: bool,
    /// Layers `Top` desmapeadas pelo autohide (output, layer) — remapeia
    /// quando o ponteiro volta ao topo.
    pub hidden_menu_layers: Vec<(Output, smithay::desktop::LayerSurface)>,

    /// Janelas que pediram fullscreen explícito (ex.: F11 ou vídeo no Chrome).
    /// Por padrão, apps abrem maximizados (mantendo barra de janela/abas/botões).
    pub fullscreen_windows: Vec<WlSurface>,
    /// Newly created toplevels awaiting their first commit before dialog vs Space placement.
    pub pending_toplevels: Vec<Window>,
    /// Floating modal/popup dialog surfaces mapped to their optional parent surface.
    pub dialog_windows: HashMap<WlSurface, Option<WlSurface>>,
    /// Creation timestamp for toplevel surfaces (used to bound late dialog promotion).
    pub window_created_at: HashMap<WlSurface, std::time::Instant>,

    /// Modo de decoração negociado via `xdg-decoration` por janela.
    pub client_decorations: HashMap<WlSurface, ClientDecoration>,
    /// Clientes `ivy ctl watch-close-button` conectados (ex.: Waybar).
    pub close_button_watchers: Vec<std::os::unix::net::UnixStream>,
    /// Último estado enviado aos watchers do botão de fechar na barra.
    pub last_close_button_visible: Option<bool>,
    /// Clientes `ivy ctl watch-active-app` conectados (ex.: Waybar).
    pub active_app_watchers: Vec<std::os::unix::net::UnixStream>,
    /// Último JSON enviado aos watchers do nome/menu da app ativa.
    pub last_active_app_json: Option<String>,
}

/// Canal de controle vindo de fora do compositor (menu da barra, scripts):
/// o menu ♠ da Waybar manda sinais ao processo do Ivy e os loops drenam
/// estes flags a cada frame.
pub static SIGNAL_QUIT: AtomicBool = AtomicBool::new(false);
pub static SIGNAL_TOGGLE_OVERVIEW: AtomicBool = AtomicBool::new(false);
pub static SIGNAL_CLOSE_FOCUSED: AtomicBool = AtomicBool::new(false);

extern "C" fn on_signal_quit(_sig: libc::c_int) {
    SIGNAL_QUIT.store(true, std::sync::atomic::Ordering::SeqCst);
}
extern "C" fn on_signal_toggle_overview(_sig: libc::c_int) {
    SIGNAL_TOGGLE_OVERVIEW.store(true, std::sync::atomic::Ordering::SeqCst);
}
extern "C" fn on_signal_close_focused(_sig: libc::c_int) {
    SIGNAL_CLOSE_FOCUSED.store(true, std::sync::atomic::Ordering::SeqCst);
}

/// Caminho do socket Unix usado por `ivy ctl <comando>`.
pub fn ctl_socket_path() -> std::path::PathBuf {
    if let Some(dir) = std::env::var_os("XDG_RUNTIME_DIR").filter(|d| !d.is_empty()) {
        std::path::PathBuf::from(dir).join("ivy-ctl.sock")
    } else {
        let uid = unsafe { libc::getuid() };
        std::path::PathBuf::from(format!("/tmp/ivy-ctl-{uid}.sock"))
    }
}

/// Instala os manipuladores de sinal. O padrão do SIGTERM/SIGINT (matar o
/// processo na hora) é trocado por uma saída limpa do loop principal
/// (restaura o VT, fecha os clientes com calma).
pub fn install_signal_handlers() {
    unsafe {
        libc::signal(libc::SIGTERM, on_signal_quit as *const () as libc::sighandler_t);
        libc::signal(libc::SIGINT, on_signal_quit as *const () as libc::sighandler_t);
        // USR1 = Mission Control, USR2 = fechar app focado (menu da barra).
        libc::signal(libc::SIGUSR1, on_signal_toggle_overview as *const () as libc::sighandler_t);
        libc::signal(libc::SIGUSR2, on_signal_close_focused as *const () as libc::sighandler_t);
    }
}

#[derive(Debug)]
pub struct DndIcon {
    pub surface: WlSurface,
    pub offset: Point<i32, Logical>,
}

delegate_compositor!(@<BackendData: Backend + 'static> IvyState<BackendData>);

impl<BackendData: Backend> DataDeviceHandler for IvyState<BackendData> {
    fn data_device_state(&self) -> &DataDeviceState {
        &self.data_device_state
    }
}

impl<BackendData: Backend> ClientDndGrabHandler for IvyState<BackendData> {
    fn started(&mut self, _source: Option<WlDataSource>, icon: Option<WlSurface>, _seat: Seat<Self>) {
        let offset = if let CursorImageStatus::Surface(ref surface) = self.cursor_status {
            with_states(surface, |states| {
                let hotspot = states
                    .data_map
                    .get::<CursorImageSurfaceData>()
                    .unwrap()
                    .lock()
                    .unwrap()
                    .hotspot;
                Point::from((-hotspot.x, -hotspot.y))
            })
        } else {
            (0, 0).into()
        };
        self.dnd_icon = icon.map(|surface| DndIcon { surface, offset });
    }
    fn dropped(&mut self, _target: Option<WlSurface>, _validated: bool, _seat: Seat<Self>) {
        self.dnd_icon = None;
    }
}
impl<BackendData: Backend> ServerDndGrabHandler for IvyState<BackendData> {
    fn send(&mut self, _mime_type: String, _fd: OwnedFd, _seat: Seat<Self>) {
        unreachable!("Ivy doesn't do server-side grabs");
    }
}
delegate_data_device!(@<BackendData: Backend + 'static> IvyState<BackendData>);

impl<BackendData: Backend> OutputHandler for IvyState<BackendData> {}
delegate_output!(@<BackendData: Backend + 'static> IvyState<BackendData>);

impl<BackendData: Backend> SelectionHandler for IvyState<BackendData> {
    type SelectionUserData = ();
}

impl<BackendData: Backend> PrimarySelectionHandler for IvyState<BackendData> {
    fn primary_selection_state(&self) -> &PrimarySelectionState {
        &self.primary_selection_state
    }
}
delegate_primary_selection!(@<BackendData: Backend + 'static> IvyState<BackendData>);

impl<BackendData: Backend> DataControlHandler for IvyState<BackendData> {
    fn data_control_state(&self) -> &DataControlState {
        &self.data_control_state
    }
}
delegate_data_control!(@<BackendData: Backend + 'static> IvyState<BackendData>);

impl<BackendData: Backend> ShmHandler for IvyState<BackendData> {
    fn shm_state(&self) -> &ShmState {
        &self.shm_state
    }
}
delegate_shm!(@<BackendData: Backend + 'static> IvyState<BackendData>);

impl<BackendData: Backend> SeatHandler for IvyState<BackendData> {
    type KeyboardFocus = WlSurface;
    type PointerFocus = WlSurface;
    type TouchFocus = WlSurface;

    fn seat_state(&mut self) -> &mut SeatState<IvyState<BackendData>> {
        &mut self.seat_state
    }

    fn focus_changed(&mut self, seat: &Seat<Self>, target: Option<&WlSurface>) {
        let dh = &self.display_handle;
        let focus = target.and_then(|s| dh.get_client(s.id()).ok());
        set_data_device_focus(dh, seat, focus.clone());
        set_primary_focus(dh, seat, focus);
    }
    fn cursor_image(&mut self, _seat: &Seat<Self>, image: CursorImageStatus) {
        self.cursor_status = image;
    }

    fn led_state_changed(&mut self, _seat: &Seat<Self>, led_state: LedState) {
        self.backend_data.update_led_state(led_state)
    }
}
delegate_seat!(@<BackendData: Backend + 'static> IvyState<BackendData>);

delegate_text_input_manager!(@<BackendData: Backend + 'static> IvyState<BackendData>);

impl<BackendData: Backend> InputMethodHandler for IvyState<BackendData> {
    fn new_popup(&mut self, surface: PopupSurface) {
        if let Err(err) = self.popups.track_popup(PopupKind::from(surface)) {
            warn!("Failed to track popup: {}", err);
        }
    }

    fn popup_repositioned(&mut self, _: PopupSurface) {}

    fn dismiss_popup(&mut self, surface: PopupSurface) {
        if let Some(parent) = surface.get_parent().map(|parent| parent.surface.clone()) {
            let _ = PopupManager::dismiss_popup(&parent, &PopupKind::from(surface));
        }
    }

    fn parent_geometry(&self, parent: &WlSurface) -> Rectangle<i32, smithay::utils::Logical> {
        self.window_for_surface(parent)
            .map(|window| window.geometry())
            .unwrap_or_default()
    }
}

delegate_input_method_manager!(@<BackendData: Backend + 'static> IvyState<BackendData>);

impl<BackendData: Backend> KeyboardShortcutsInhibitHandler for IvyState<BackendData> {
    fn keyboard_shortcuts_inhibit_state(&mut self) -> &mut KeyboardShortcutsInhibitState {
        &mut self.keyboard_shortcuts_inhibit_state
    }

    fn new_inhibitor(&mut self, inhibitor: KeyboardShortcutsInhibitor) {
        inhibitor.activate();
    }
}

delegate_keyboard_shortcuts_inhibit!(@<BackendData: Backend + 'static> IvyState<BackendData>);

delegate_virtual_keyboard_manager!(@<BackendData: Backend + 'static> IvyState<BackendData>);

delegate_pointer_gestures!(@<BackendData: Backend + 'static> IvyState<BackendData>);

delegate_relative_pointer!(@<BackendData: Backend + 'static> IvyState<BackendData>);

impl<BackendData: Backend> PointerConstraintsHandler for IvyState<BackendData> {
    fn new_constraint(&mut self, surface: &WlSurface, pointer: &PointerHandle<Self>) {
        let Some(current_focus) = pointer.current_focus() else {
            return;
        };
        if &current_focus == surface {
            with_pointer_constraint(surface, pointer, |constraint| {
                constraint.unwrap().activate();
            });
        }
    }

    fn cursor_position_hint(
        &mut self,
        surface: &WlSurface,
        pointer: &PointerHandle<Self>,
        location: Point<f64, Logical>,
    ) {
        if with_pointer_constraint(surface, pointer, |constraint| {
            constraint.is_some_and(|c| c.is_active())
        }) {
            let origin = self
                .window_for_surface(surface)
                .map(|window| window.geometry())
                .unwrap_or_default()
                .loc
                .to_f64();

            pointer.set_location(origin + location);
        }
    }
}
delegate_pointer_constraints!(@<BackendData: Backend + 'static> IvyState<BackendData>);

delegate_viewporter!(@<BackendData: Backend + 'static> IvyState<BackendData>);

impl<BackendData: Backend> XdgActivationHandler for IvyState<BackendData> {
    fn activation_state(&mut self) -> &mut XdgActivationState {
        &mut self.xdg_activation_state
    }

    fn token_created(&mut self, _token: XdgActivationToken, data: XdgActivationTokenData) -> bool {
        if let Some((serial, seat)) = data.serial {
            let keyboard = self.seat.get_keyboard().unwrap();
            Seat::from_resource(&seat) == Some(self.seat.clone())
                && keyboard
                    .last_enter()
                    .map(|last_enter| serial.is_no_older_than(&last_enter))
                    .unwrap_or(false)
        } else {
            false
        }
    }

    fn request_activation(
        &mut self,
        _token: XdgActivationToken,
        token_data: XdgActivationTokenData,
        surface: WlSurface,
    ) {
        if token_data.timestamp.elapsed().as_secs() < 10 {
            if let Some(window) = self.window_for_surface(&surface) {
                self.activate_window(window);
            }
        }
    }
}
delegate_xdg_activation!(@<BackendData: Backend + 'static> IvyState<BackendData>);

impl<BackendData: Backend> XdgDecorationHandler for IvyState<BackendData> {
    fn new_decoration(&mut self, toplevel: ToplevelSurface) {
        use smithay::reexports::wayland_protocols::xdg::decoration::zv1::server::zxdg_toplevel_decoration_v1::Mode as DecorationMode;
        // Apps que suportam SSD abrem sem titlebar própria (fechar fica na barra do sistema).
        toplevel.with_pending_state(|state| {
            state.decoration_mode = Some(DecorationMode::ServerSide);
        });
        self.client_decorations
            .insert(toplevel.wl_surface().clone(), ClientDecoration::ServerSide);
        self.sync_close_button_watchers();
    }
    fn request_mode(
        &mut self,
        toplevel: ToplevelSurface,
        mode: smithay::reexports::wayland_protocols::xdg::decoration::zv1::server::zxdg_toplevel_decoration_v1::Mode,
    ) {
        use smithay::reexports::wayland_protocols::xdg::decoration::zv1::server::zxdg_toplevel_decoration_v1::Mode as DecorationMode;
        let client_deco = match mode {
            DecorationMode::ClientSide => ClientDecoration::ClientSide,
            _ => ClientDecoration::ServerSide,
        };
        toplevel.with_pending_state(|state| {
            state.decoration_mode = Some(match client_deco {
                ClientDecoration::ClientSide => DecorationMode::ClientSide,
                ClientDecoration::ServerSide => DecorationMode::ServerSide,
            });
        });
        self.client_decorations
            .insert(toplevel.wl_surface().clone(), client_deco);

        if toplevel.is_initial_configure_sent() {
            toplevel.send_pending_configure();
        }
        self.sync_close_button_watchers();
    }
    fn unset_mode(&mut self, toplevel: ToplevelSurface) {
        use smithay::reexports::wayland_protocols::xdg::decoration::zv1::server::zxdg_toplevel_decoration_v1::Mode as DecorationMode;
        toplevel.with_pending_state(|state| {
            state.decoration_mode = Some(DecorationMode::ServerSide);
        });
        self.client_decorations
            .insert(toplevel.wl_surface().clone(), ClientDecoration::ServerSide);

        if toplevel.is_initial_configure_sent() {
            toplevel.send_pending_configure();
        }
        self.sync_close_button_watchers();
    }
}
delegate_xdg_decoration!(@<BackendData: Backend + 'static> IvyState<BackendData>);

impl<BackendData: Backend> XdgForeignHandler for IvyState<BackendData> {
    fn xdg_foreign_state(&mut self) -> &mut XdgForeignState {
        &mut self.xdg_foreign_state
    }
}
delegate_xdg_foreign!(@<BackendData: Backend + 'static> IvyState<BackendData>);

delegate_xdg_shell!(@<BackendData: Backend + 'static> IvyState<BackendData>);
delegate_layer_shell!(@<BackendData: Backend + 'static> IvyState<BackendData>);
delegate_presentation!(@<BackendData: Backend + 'static> IvyState<BackendData>);

impl<BackendData: Backend> FractionalScaleHandler for IvyState<BackendData> {
    fn new_fractional_scale(&mut self, surface: WlSurface) {
        let mut root = surface.clone();
        while let Some(parent) = get_parent(&root) {
            root = parent;
        }

        with_states(&surface, |states| {
            let primary_scanout_output = surface_primary_scanout_output(&surface, states)
                .or_else(|| {
                    if root != surface {
                        with_states(&root, |states| {
                            surface_primary_scanout_output(&root, states).or_else(|| {
                                self.window_for_surface(&root).and_then(|window| {
                                    self.space.outputs_for_element(&window).first().cloned()
                                })
                            })
                        })
                    } else {
                        self.window_for_surface(&root)
                            .and_then(|window| self.space.outputs_for_element(&window).first().cloned())
                    }
                })
                .or_else(|| self.space.outputs().next().cloned());
            if let Some(output) = primary_scanout_output {
                with_fractional_scale(states, |fractional_scale| {
                    fractional_scale.set_preferred_scale(output.current_scale().fractional_scale());
                });
            }
        });
    }
}
delegate_fractional_scale!(@<BackendData: Backend + 'static> IvyState<BackendData>);

impl<BackendData: Backend + 'static> SecurityContextHandler for IvyState<BackendData> {
    fn context_created(&mut self, source: SecurityContextListenerSource, security_context: SecurityContext) {
        self.handle
            .insert_source(source, move |client_stream, _, data| {
                let client_state = ClientState {
                    security_context: Some(security_context.clone()),
                    ..ClientState::default()
                };
                if let Err(err) = data
                    .display_handle
                    .insert_client(client_stream, Arc::new(client_state))
                {
                    warn!("Error adding wayland client: {}", err);
                };
            })
            .expect("Failed to init wayland socket source");
    }
}
delegate_security_context!(@<BackendData: Backend + 'static> IvyState<BackendData>);

smithay::delegate_single_pixel_buffer!(@<BackendData: Backend + 'static> IvyState<BackendData>);
smithay::delegate_fifo!(@<BackendData: Backend + 'static> IvyState<BackendData>);
smithay::delegate_commit_timing!(@<BackendData: Backend + 'static> IvyState<BackendData>);

impl<BackendData: Backend + 'static> IvyState<BackendData> {
    pub fn init(
        display: Display<IvyState<BackendData>>,
        handle: LoopHandle<'static, IvyState<BackendData>>,
        backend_data: BackendData,
        config: Config,
    ) -> IvyState<BackendData> {
        let dh = display.handle();
        let clock = Clock::new();

        let source = ListeningSocketSource::new_auto().unwrap();
        let socket_name = source.socket_name().to_string_lossy().into_owned();
        handle
            .insert_source(source, |client_stream, _, data| {
                if let Err(err) = data
                    .display_handle
                    .insert_client(client_stream, Arc::new(ClientState::default()))
                {
                    warn!("Error adding wayland client: {}", err);
                };
            })
            .expect("Failed to init wayland socket source");
        info!(name = socket_name, "Listening on wayland socket");

        handle
            .insert_source(
                Generic::new(display, Interest::READ, Mode::Level),
                |_, display, data| {
                    unsafe {
                        display.get_mut().dispatch_clients(data).unwrap();
                    }
                    Ok(PostAction::Continue)
                },
            )
            .expect("Failed to init wayland server source");

        let ctl_path = ctl_socket_path();
        let _ = std::fs::remove_file(&ctl_path);
        match std::os::unix::net::UnixListener::bind(&ctl_path) {
            Ok(listener) => {
                if let Err(err) = listener.set_nonblocking(true) {
                    warn!(?err, "falha ao colocar socket ctl em non-blocking");
                }
                handle
                    .insert_source(
                        Generic::new(listener, Interest::READ, Mode::Level),
                        |_, listener, data| {
                            use std::io::{BufRead, Write};
                            while let Ok((mut stream, _)) = listener.accept() {
                                let _ = stream.set_read_timeout(Some(Duration::from_millis(50)));
                                let mut line = String::new();
                                {
                                    let mut reader = std::io::BufReader::new(&stream);
                                    if reader.read_line(&mut line).is_err() {
                                        continue;
                                    }
                                    match line.trim() {
                                        "watch-close-button" => {
                                            drop(reader);
                                            data.register_close_button_watcher(stream);
                                            continue;
                                        }
                                        "close-button" => {
                                            drop(reader);
                                            let json = Self::close_button_json(
                                                data.should_show_system_close_button(),
                                            );
                                            let _ = stream.write_all(json.as_bytes());
                                            let _ = stream.flush();
                                            continue;
                                        }
                                        "watch-active-app" => {
                                            drop(reader);
                                            data.register_active_app_watcher(stream);
                                            continue;
                                        }
                                        "active-app" => {
                                            drop(reader);
                                            let line = data.active_app_tsv();
                                            let _ = stream.write_all(line.as_bytes());
                                            let _ = stream.flush();
                                            continue;
                                        }
                                        cmd => {
                                            data.handle_ctl_command(cmd);
                                        }
                                    }
                                    let mut rest = String::new();
                                    while let Ok(n) = reader.read_line(&mut rest) {
                                        if n == 0 {
                                            break;
                                        }
                                        data.handle_ctl_command(rest.trim());
                                        rest.clear();
                                    }
                                }
                            }
                            Ok(PostAction::Continue)
                        },
                    )
                    .expect("Failed to init ctl socket source");
                info!(path = ?ctl_path, "socket de controle ativo");
            }
            Err(err) => {
                warn!(path = ?ctl_path, ?err, "falha ao criar socket de controle");
            }
        }

        let compositor_state = CompositorState::new::<Self>(&dh);
        let data_device_state = DataDeviceState::new::<Self>(&dh);
        let layer_shell_state = WlrLayerShellState::new::<Self>(&dh);
        let output_manager_state = OutputManagerState::new_with_xdg_output::<Self>(&dh);
        let primary_selection_state = PrimarySelectionState::new::<Self>(&dh);
        let data_control_state =
            DataControlState::new::<Self, _>(&dh, Some(&primary_selection_state), |_| true);
        let mut seat_state = SeatState::new();
        let shm_state = ShmState::new::<Self>(&dh, vec![]);
        let viewporter_state = ViewporterState::new::<Self>(&dh);
        let xdg_activation_state = XdgActivationState::new::<Self>(&dh);
        let xdg_decoration_state = XdgDecorationState::new::<Self>(&dh);
        let xdg_foreign_state = XdgForeignState::new::<Self>(&dh);
        let mut wm_caps = smithay::wayland::shell::xdg::WmCapabilitySet::default();
        wm_caps.set(
            smithay::reexports::wayland_protocols::xdg::shell::server::xdg_toplevel::WmCapabilities::Fullscreen,
        );
        let xdg_shell_state = XdgShellState::new_with_capabilities::<Self>(&dh, wm_caps);
        let presentation_state = PresentationState::new::<Self>(&dh, clock.id() as u32);
        let fractional_scale_manager_state = FractionalScaleManagerState::new::<Self>(&dh);
        let single_pixel_buffer_state = SinglePixelBufferState::new::<Self>(&dh);
        let fifo_manager_state = FifoManagerState::new::<Self>(&dh);
        let commit_timing_manager_state = CommitTimingManagerState::new::<Self>(&dh);
        TextInputManagerState::new::<Self>(&dh);
        InputMethodManagerState::new::<Self, _>(&dh, |_client| true);
        VirtualKeyboardManagerState::new::<Self, _>(&dh, |_client| true);
        if BackendData::HAS_RELATIVE_MOTION {
            RelativePointerManagerState::new::<Self>(&dh);
        }
        PointerConstraintsState::new::<Self>(&dh);
        if BackendData::HAS_GESTURES {
            PointerGesturesState::new::<Self>(&dh);
        }
        SecurityContextState::new::<Self, _>(&dh, |client| {
            client
                .get_data::<ClientState>()
                .map_or(true, |client_state| client_state.security_context.is_none())
        });

        let seat_name = backend_data.seat_name();
        let mut seat = seat_state.new_wl_seat(&dh, seat_name.clone());

        let pointer = seat.add_pointer();
        seat.add_keyboard(
            config.keyboard.xkb_config(),
            config.keyboard.repeat_delay,
            config.keyboard.repeat_rate,
        )
        .expect("Failed to initialize the keyboard");

        let keyboard_shortcuts_inhibit_state = KeyboardShortcutsInhibitState::new::<Self>(&dh);
        let screencopy_state = crate::screencopy::ScreencopyManagerState::new::<Self>(&dh);

        IvyState {
            backend_data,
            display_handle: dh,
            socket_name: Some(socket_name),
            running: Arc::new(AtomicBool::new(true)),
            handle,
            config,
            space: Space::default(),
            popups: PopupManager::default(),
            workspaces: vec![Workspace::default()],
            active_workspace: 0,
            transition: None,
            gesture: None,
            show_installed_apps_overview: false,
            compositor_state,
            data_device_state,
            layer_shell_state,
            output_manager_state,
            primary_selection_state,
            data_control_state,
            seat_state,
            keyboard_shortcuts_inhibit_state,
            shm_state,
            viewporter_state,
            xdg_activation_state,
            xdg_decoration_state,
            xdg_foreign_state,
            xdg_shell_state,
            presentation_state,
            fractional_scale_manager_state,
            single_pixel_buffer_state,
            fifo_manager_state,
            commit_timing_manager_state,
            screencopy_state,
            pending_screencopies: Vec::new(),
            dnd_icon: None,
            suppressed_keys: Vec::new(),
            physical_modifiers: PhysicalModifiers::default(),
            cursor_status: CursorImageStatus::default_named(),
            seat_name,
            seat,
            pointer,
            clock,
            show_window_preview: false,
            overview_scroll_x: 0.0,
            overview_selected: None,
            overview_drag: None,
            overview_close_btn_normal: crate::drawing::create_overview_close_button_buffer(false),
            overview_close_btn_hover: crate::drawing::create_overview_close_button_buffer(true),
            menu_bar_visible: true,
            hidden_menu_layers: Vec::new(),
            fullscreen_windows: Vec::new(),
            pending_toplevels: Vec::new(),
            dialog_windows: HashMap::new(),
            window_created_at: HashMap::new(),
            client_decorations: HashMap::new(),
            close_button_watchers: Vec::new(),
            last_close_button_visible: None,
            active_app_watchers: Vec::new(),
            last_active_app_json: None,
        }
    }

    pub fn overview_drag_visual(&self) -> Option<crate::render::OverviewDragVisual> {
        let drag = self.overview_drag.as_ref()?;
        if !drag.dragging {
            return None;
        }
        Some(crate::render::OverviewDragVisual {
            index: drag.origin_index,
            loc: (drag.current_pos - drag.grab_offset).to_i32_round(),
        })
    }

    pub fn should_show_system_close_button(&self) -> bool {
        use smithay::wayland::shell::xdg::XdgToplevelSurfaceData;

        if self.show_window_preview {
            return false;
        }
        let Some(focused) = self.focused_window() else {
            return false;
        };
        let Some(toplevel) = focused.toplevel() else {
            return false;
        };
        let surface = toplevel.wl_surface();
        let app_id = with_states(surface, |states| {
            states
                .data_map
                .get::<XdgToplevelSurfaceData>()
                .and_then(|d| d.lock().unwrap().app_id.clone())
        })
        .unwrap_or_default();
        let deco = self.client_decorations.get(surface).copied();
        should_show_close_for_app(&app_id, deco)
    }

    pub fn close_button_json(visible: bool) -> &'static str {
        if visible {
            "{\"text\":\"✕\",\"tooltip\":\"Close active application (Cmd+Q)\"}\n"
        } else {
            "{\"text\":\"\"}\n"
        }
    }

    pub fn register_close_button_watcher(&mut self, mut stream: std::os::unix::net::UnixStream) {
        use std::io::Write;
        let _ = stream.set_nonblocking(true);
        let _ = stream.set_write_timeout(Some(Duration::from_millis(50)));
        let visible = self.should_show_system_close_button();
        self.last_close_button_visible = Some(visible);
        if stream.write_all(Self::close_button_json(visible).as_bytes()).is_ok() {
            let _ = stream.flush();
            self.close_button_watchers.push(stream);
        }
    }

    pub fn sync_close_button_watchers(&mut self) {
        use std::io::Write;
        self.sync_active_app_watchers();
        let visible = self.should_show_system_close_button();
        if self.last_close_button_visible == Some(visible) {
            return;
        }
        self.last_close_button_visible = Some(visible);
        let payload = Self::close_button_json(visible).as_bytes();
        self.close_button_watchers.retain_mut(|stream| {
            stream.write_all(payload).is_ok() && stream.flush().is_ok()
        });
    }

    pub fn active_app_info(&self) -> Option<(String, String, bool, String)> {
        use smithay::wayland::shell::xdg::XdgToplevelSurfaceData;

        if self.show_window_preview {
            return None;
        }
        let focused = self.focused_window()?;
        let toplevel = focused.toplevel()?;
        let surface = toplevel.wl_surface();
        let (app_id, title) = with_states(surface, |states| {
            states
                .data_map
                .get::<XdgToplevelSurfaceData>()
                .map(|d| {
                    let guard = d.lock().unwrap();
                    (
                        guard.app_id.clone().unwrap_or_default(),
                        guard.title.clone().unwrap_or_default(),
                    )
                })
                .unwrap_or_default()
        });
        let display = format_app_display_name(&app_id, &title);
        let is_fs = self.is_window_fullscreen(&focused);
        Some((app_id, display, is_fs, title))
    }

    pub fn active_app_json(&self) -> String {
        let Some((_, display, _, title)) = self.active_app_info() else {
            return "{\"text\":\"\"}\n".to_string();
        };
        let text = truncate_chars(&display, 26);
        let tooltip = if title.is_empty() || title == display {
            display
        } else {
            format!("{display} — {}", truncate_chars(&title, 80))
        };
        format!(
            "{{\"text\":\"{}\",\"tooltip\":\"{}\",\"class\":\"active\"}}\n",
            json_escape(&text),
            json_escape(&tooltip)
        )
    }

    pub fn active_app_tsv(&self) -> String {
        let Some((app_id, display, is_fs, title)) = self.active_app_info() else {
            return "NONE\tIvy\t0\t\n".to_string();
        };
        format!(
            "{}\t{}\t{}\t{}\n",
            sanitize_tsv(&app_id),
            sanitize_tsv(&display),
            if is_fs { 1 } else { 0 },
            sanitize_tsv(&truncate_chars(&title, 100))
        )
    }

    pub fn register_active_app_watcher(&mut self, mut stream: std::os::unix::net::UnixStream) {
        use std::io::Write;
        let _ = stream.set_nonblocking(true);
        let _ = stream.set_write_timeout(Some(Duration::from_millis(50)));
        let json = self.active_app_json();
        self.last_active_app_json = Some(json.clone());
        if stream.write_all(json.as_bytes()).is_ok() {
            let _ = stream.flush();
            self.active_app_watchers.push(stream);
        }
    }

    pub fn sync_active_app_watchers(&mut self) {
        use std::io::Write;
        let json = self.active_app_json();
        if self.last_active_app_json.as_deref() == Some(json.as_str()) {
            return;
        }
        self.last_active_app_json = Some(json.clone());
        let payload = json.as_bytes();
        self.active_app_watchers.retain_mut(|stream| {
            stream.write_all(payload).is_ok() && stream.flush().is_ok()
        });
    }

    /// Drena os sinais externos (menu da barra/scripts) — chamado todo frame
    /// pelos loops dos backends.
    pub fn process_pending_signals(&mut self) {
        use std::sync::atomic::Ordering::SeqCst;
        if SIGNAL_QUIT.swap(false, SeqCst) {
            info!("saindo do Ivy (sinal SIGTERM/SIGINT)");
            self.running.store(false, SeqCst);
        }
        if SIGNAL_TOGGLE_OVERVIEW.swap(false, SeqCst) {
            self.toggle_overview();
        }
        if SIGNAL_CLOSE_FOCUSED.swap(false, SeqCst) {
            self.close_focused();
        }
    }

    /// Processa comandos recebidos via `ivy ctl <comando>`.
    pub fn handle_ctl_command(&mut self, cmd: &str) {
        match cmd {
            "" => {}
            "quit" => {
                info!("saindo do Ivy (ivy ctl)");
                self.running.store(false, std::sync::atomic::Ordering::SeqCst);
            }
            "toggle-overview" => self.toggle_overview(),
            "close-focused" => self.close_focused(),
            "edit undo" => self.inject_app_action("edit-undo"),
            "edit redo" => self.inject_app_action("edit-redo"),
            "edit cut" => self.inject_app_action("edit-cut"),
            "edit copy" => self.inject_app_action("edit-copy"),
            "edit paste" => self.inject_app_action("edit-paste"),
            "edit select-all" => self.inject_app_action("edit-select-all"),
            "edit find" => self.inject_app_action("edit-find"),
            "file new-window" => self.inject_app_action("file-new-window"),
            "file new-tab" => self.inject_app_action("file-new-tab"),
            "file reopen-tab" => self.inject_app_action("file-reopen-tab"),
            "file open" => self.inject_app_action("file-open"),
            "file save" => self.inject_app_action("file-save"),
            "file print" => self.inject_app_action("file-print"),
            "file close-tab" => self.inject_app_action("file-close-tab"),
            "view zoom-in" => self.inject_app_action("view-zoom-in"),
            "view zoom-out" => self.inject_app_action("view-zoom-out"),
            "view zoom-reset" => self.inject_app_action("view-zoom-reset"),
            "view reload" => self.inject_app_action("view-reload"),
            "view devtools" => self.inject_app_action("view-devtools"),
            "view toggle-fullscreen" | "window toggle-fullscreen" => {
                if let Some(window) = self.focused_window() {
                    let next = !self.is_window_fullscreen(&window);
                    self.set_window_fullscreen(&window, next);
                    self.sync_active_app_watchers();
                }
            }
            "window minimize" => self.minimize_focused(),
            "window overview" => self.toggle_overview(),
            "window close" => self.close_focused(),
            "reload-config" => self.reload_config(),
            other => warn!(cmd = other, "comando ctl desconhecido"),
        }
    }

    /// Reloads `~/.config/ivy/config.toml` (or the explicit `--config` path)
    /// and applies keyboard, trackpad, and menu-bar visibility settings live.
    pub fn reload_config(&mut self) {
        let new_cfg = self.config.reload();
        if let Some(keyboard) = self.seat.get_keyboard() {
            let kb = new_cfg.keyboard.clone();
            if let Err(err) = keyboard.set_xkb_config(self, kb.xkb_config()) {
                warn!(?err, "failed to reload xkb keyboard config");
            }
            keyboard.change_repeat_info(kb.repeat_rate, kb.repeat_delay);
        }
        self.backend_data.apply_trackpad_config(&new_cfg.trackpad);
        self.config = new_cfg;
        let pos = self.pointer.current_location();
        self.update_menu_bar_visibility_at(pos);
        self.map_active_focused();
        info!("configuracao recarregada via ivy ctl");
    }

    pub fn update_physical_modifier(&mut self, keycode: Keycode, pressed: bool) {
        match keycode.raw() {
            133 => self.physical_modifiers.left_meta = pressed,  // KEY_LEFTMETA (125) + 8
            134 => self.physical_modifiers.right_meta = pressed, // KEY_RIGHTMETA (126) + 8
            50 => self.physical_modifiers.left_shift = pressed,  // KEY_LEFTSHIFT (42) + 8
            62 => self.physical_modifiers.right_shift = pressed, // KEY_RIGHTSHIFT (54) + 8
            37 => self.physical_modifiers.left_ctrl = pressed,   // KEY_LEFTCTRL (29) + 8
            105 => self.physical_modifiers.right_ctrl = pressed, // KEY_RIGHTCTRL (97) + 8
            _ => {}
        }
    }

    fn is_focused_terminal(&self) -> bool {
        use smithay::wayland::shell::xdg::XdgToplevelSurfaceData;

        let Some(keyboard) = self.seat.get_keyboard() else {
            return false;
        };
        let Some(focus_surface) = keyboard.current_focus() else {
            return false;
        };
        let Some(window) = self
            .space
            .elements()
            .find(|w| w.toplevel().map(|t| t.wl_surface()) == Some(&focus_surface))
        else {
            // Foco em layer-shell overlay (ex.: fuzzel, ivy-launchpad, ivy-network-menu).
            return false;
        };

        let app_id = window
            .toplevel()
            .and_then(|t| {
                with_states(t.wl_surface(), |states| {
                    states
                        .data_map
                        .get::<XdgToplevelSurfaceData>()
                        .and_then(|d| d.lock().unwrap().app_id.clone())
                })
            })
            .unwrap_or_default()
            .to_ascii_lowercase();

        matches!(
            app_id.as_str(),
            "foot"
                | "footclient"
                | "alacritty"
                | "kitty"
                | "wezterm"
                | "org.wezfurlong.wezterm"
                | "com.mitchellh.ghostty"
                | "org.gnome.terminal"
        )
    }

    /// Injeta `Ctrl+<keycode>` (ou `Ctrl+Shift+<keycode>` quando aplicável),
    /// soltando temporariamente `Meta`/`Super` físicos para que o app não receba
    /// `Super+Ctrl+<tecla>` e mantendo o estado XKB consistente.
    pub fn inject_ctrl_keycode(
        &mut self,
        keycode: Keycode,
        extra_shift_in_terminal: bool,
        force_shift: bool,
    ) {
        use smithay::{
            backend::input::KeyState,
            input::keyboard::FilterResult,
            utils::SERIAL_COUNTER,
        };

        let Some(keyboard) = self.seat.get_keyboard() else {
            return;
        };

        let need_extra_shift =
            force_shift || (extra_shift_in_terminal && self.is_focused_terminal());
        let pm = self.physical_modifiers;
        let time = self.clock.now().as_millis();

        const XKB_LEFT_META: u32 = 125 + 8;
        const XKB_RIGHT_META: u32 = 126 + 8;
        const XKB_LEFT_CTRL: u32 = 29 + 8;
        const XKB_LEFT_SHIFT: u32 = 42 + 8;

        let mut send_key = |code: Keycode, key_state: KeyState| {
            let serial = SERIAL_COUNTER.next_serial();
            keyboard.input::<(), _>(self, code, key_state, serial, time, |_, _, _| {
                FilterResult::Forward
            });
        };

        // 1. Solta temporariamente Meta físico para não vazar Super+Ctrl+<tecla>.
        if pm.left_meta {
            send_key(Keycode::new(XKB_LEFT_META), KeyState::Released);
        }
        if pm.right_meta {
            send_key(Keycode::new(XKB_RIGHT_META), KeyState::Released);
        }

        // 2. Garante Ctrl pressionado.
        let injected_ctrl = !pm.left_ctrl && !pm.right_ctrl;
        if injected_ctrl {
            send_key(Keycode::new(XKB_LEFT_CTRL), KeyState::Pressed);
        }

        // 3. Garante Shift extra quando necessário (ex.: Ctrl+Shift+C/V/N no terminal ou redo).
        let injected_shift = need_extra_shift && !pm.left_shift && !pm.right_shift;
        if injected_shift {
            send_key(Keycode::new(XKB_LEFT_SHIFT), KeyState::Pressed);
        }

        // 4. Pressiona e solta a tecla alvo.
        send_key(keycode, KeyState::Pressed);
        send_key(keycode, KeyState::Released);

        // 5-6. Solta Shift/Ctrl que foram injetados.
        if injected_shift {
            send_key(Keycode::new(XKB_LEFT_SHIFT), KeyState::Released);
        }
        if injected_ctrl {
            send_key(Keycode::new(XKB_LEFT_CTRL), KeyState::Released);
        }

        // 7. Restaura Meta físico ainda pressionado pelo usuário.
        if pm.left_meta {
            send_key(Keycode::new(XKB_LEFT_META), KeyState::Pressed);
        }
        if pm.right_meta {
            send_key(Keycode::new(XKB_RIGHT_META), KeyState::Pressed);
        }

        let _ = self.display_handle.flush_clients();
    }

    fn inject_app_action(&mut self, action: &str) {
        if self.focused_window().is_none() {
            return;
        }
        self.refocus_active_window();

        let (evdev_key, extra_shift_in_terminal, force_shift): (u32, bool, bool) = match action {
            "edit-undo" => (44, false, false),       // Z
            "edit-redo" => (44, false, true),        // Shift+Z
            "edit-cut" => (45, false, false),        // X
            "edit-copy" => (46, true, false),        // C (Shift+C em terminal)
            "edit-paste" => (47, true, false),       // V (Shift+V em terminal)
            "edit-select-all" => (30, false, false), // A
            "edit-find" => {
                if self.is_focused_terminal() {
                    (19, false, true) // Ctrl+Shift+R (busca no histórico do terminal)
                } else {
                    (33, false, false) // Ctrl+F
                }
            }
            "file-new-window" => (49, true, false),  // N (Shift+N em terminal)
            "file-new-tab" => (20, false, false),    // T
            "file-reopen-tab" => (20, false, true),  // Shift+T
            "file-open" => (24, false, false),       // O
            "file-save" => (31, false, false),       // S
            "file-print" => (25, false, false),      // P
            "file-close-tab" => (17, false, false),  // W
            "view-zoom-in" => (13, false, false),    // =
            "view-zoom-out" => (12, false, false),   // -
            "view-zoom-reset" => (11, false, false), // 0
            "view-reload" => (19, false, false),     // R
            "view-devtools" => (23, false, true),    // Shift+I
            _ => return,
        };

        self.inject_ctrl_keycode(
            Keycode::new(evdev_key + 8),
            extra_shift_in_terminal,
            force_shift,
        );
    }

    pub fn pre_repaint(&mut self, output: &Output, frame_target: impl Into<Time<Monotonic>>) {
        let frame_target = frame_target.into();

        #[allow(clippy::mutable_key_type)]
        let mut clients: HashMap<ClientId, Client> = HashMap::new();
        self.space.elements().for_each(|window| {
            window.with_surfaces(|surface, states| {
                if let Some(mut commit_timer_state) = states
                    .data_map
                    .get::<CommitTimerBarrierStateUserData>()
                    .map(|commit_timer| commit_timer.lock().unwrap())
                {
                    commit_timer_state.signal_until(frame_target);
                    let client = surface.client().unwrap();
                    clients.insert(client.id(), client);
                }
            });
        });

        let map = smithay::desktop::layer_map_for_output(output);
        for layer_surface in map.layers() {
            layer_surface.with_surfaces(|surface, states| {
                if let Some(mut commit_timer_state) = states
                    .data_map
                    .get::<CommitTimerBarrierStateUserData>()
                    .map(|commit_timer| commit_timer.lock().unwrap())
                {
                    commit_timer_state.signal_until(frame_target);
                    let client = surface.client().unwrap();
                    clients.insert(client.id(), client);
                }
            });
        }
        std::mem::drop(map);

        if let CursorImageStatus::Surface(ref surface) = self.cursor_status {
            with_surfaces_surface_tree(surface, |surface, states| {
                if let Some(mut commit_timer_state) = states
                    .data_map
                    .get::<CommitTimerBarrierStateUserData>()
                    .map(|commit_timer| commit_timer.lock().unwrap())
                {
                    commit_timer_state.signal_until(frame_target);
                    let client = surface.client().unwrap();
                    clients.insert(client.id(), client);
                }
            });
        }

        if let Some(surface) = self.dnd_icon.as_ref().map(|icon| &icon.surface) {
            with_surfaces_surface_tree(surface, |surface, states| {
                if let Some(mut commit_timer_state) = states
                    .data_map
                    .get::<CommitTimerBarrierStateUserData>()
                    .map(|commit_timer| commit_timer.lock().unwrap())
                {
                    commit_timer_state.signal_until(frame_target);
                    let client = surface.client().unwrap();
                    clients.insert(client.id(), client);
                }
            });
        }

        let dh = self.display_handle.clone();
        for client in clients.into_values() {
            self.client_compositor_state(&client).blocker_cleared(self, &dh);
        }
    }

    pub fn post_repaint(
        &mut self,
        output: &Output,
        time: impl Into<Duration>,
        dmabuf_feedback: Option<SurfaceDmabufFeedback>,
        render_element_states: &RenderElementStates,
    ) {
        let time = time.into();
        let throttle = Some(Duration::from_secs(1));

        #[allow(clippy::mutable_key_type)]
        let mut clients: HashMap<ClientId, Client> = HashMap::new();

        self.space.elements().for_each(|window| {
            window.with_surfaces(|surface, states| {
                let primary_scanout_output = surface_primary_scanout_output(surface, states);

                if let Some(output) = primary_scanout_output.as_ref() {
                    with_fractional_scale(states, |fraction_scale| {
                        fraction_scale.set_preferred_scale(output.current_scale().fractional_scale());
                    });
                }

                if primary_scanout_output
                    .as_ref()
                    .map(|o| o == output)
                    .unwrap_or(true)
                {
                    let fifo_barrier = states
                        .cached_state
                        .get::<FifoBarrierCachedState>()
                        .current()
                        .barrier
                        .take();

                    if let Some(fifo_barrier) = fifo_barrier {
                        fifo_barrier.signal();
                        let client = surface.client().unwrap();
                        clients.insert(client.id(), client);
                    }
                }
            });

            if self.space.outputs_for_element(window).contains(output) {
                window.send_frame(output, time, throttle, surface_primary_scanout_output);
                if let Some(dmabuf_feedback) = dmabuf_feedback.as_ref() {
                    window.send_dmabuf_feedback(output, surface_primary_scanout_output, |surface, _| {
                        select_dmabuf_feedback(
                            surface,
                            render_element_states,
                            &dmabuf_feedback.render_feedback,
                            &dmabuf_feedback.scanout_feedback,
                        )
                    });
                }
            }
        });
        let map = smithay::desktop::layer_map_for_output(output);
        for layer_surface in map.layers() {
            layer_surface.with_surfaces(|surface, states| {
                let primary_scanout_output = surface_primary_scanout_output(surface, states);

                if let Some(output) = primary_scanout_output.as_ref() {
                    with_fractional_scale(states, |fraction_scale| {
                        fraction_scale.set_preferred_scale(output.current_scale().fractional_scale());
                    });
                }

                if primary_scanout_output
                    .as_ref()
                    .map(|o| o == output)
                    .unwrap_or(true)
                {
                    let fifo_barrier = states
                        .cached_state
                        .get::<FifoBarrierCachedState>()
                        .current()
                        .barrier
                        .take();

                    if let Some(fifo_barrier) = fifo_barrier {
                        fifo_barrier.signal();
                        let client = surface.client().unwrap();
                        clients.insert(client.id(), client);
                    }
                }
            });

            layer_surface.send_frame(output, time, throttle, surface_primary_scanout_output);
            if let Some(dmabuf_feedback) = dmabuf_feedback.as_ref() {
                layer_surface.send_dmabuf_feedback(output, surface_primary_scanout_output, |surface, _| {
                    select_dmabuf_feedback(
                        surface,
                        render_element_states,
                        &dmabuf_feedback.render_feedback,
                        &dmabuf_feedback.scanout_feedback,
                    )
                });
            }
        }
        std::mem::drop(map);

        if let CursorImageStatus::Surface(ref surface) = self.cursor_status {
            with_surfaces_surface_tree(surface, |surface, states| {
                let primary_scanout_output = surface_primary_scanout_output(surface, states);

                if let Some(output) = primary_scanout_output.as_ref() {
                    with_fractional_scale(states, |fraction_scale| {
                        fraction_scale.set_preferred_scale(output.current_scale().fractional_scale());
                    });
                }

                if primary_scanout_output
                    .as_ref()
                    .map(|o| o == output)
                    .unwrap_or(true)
                {
                    let fifo_barrier = states
                        .cached_state
                        .get::<FifoBarrierCachedState>()
                        .current()
                        .barrier
                        .take();

                    if let Some(fifo_barrier) = fifo_barrier {
                        fifo_barrier.signal();
                        let client = surface.client().unwrap();
                        clients.insert(client.id(), client);
                    }
                }
            });
        }

        if let Some(surface) = self.dnd_icon.as_ref().map(|icon| &icon.surface) {
            with_surfaces_surface_tree(surface, |surface, states| {
                let primary_scanout_output = surface_primary_scanout_output(surface, states);

                if let Some(output) = primary_scanout_output.as_ref() {
                    with_fractional_scale(states, |fraction_scale| {
                        fraction_scale.set_preferred_scale(output.current_scale().fractional_scale());
                    });
                }

                if primary_scanout_output
                    .as_ref()
                    .map(|o| o == output)
                    .unwrap_or(true)
                {
                    let fifo_barrier = states
                        .cached_state
                        .get::<FifoBarrierCachedState>()
                        .current()
                        .barrier
                        .take();

                    if let Some(fifo_barrier) = fifo_barrier {
                        fifo_barrier.signal();
                        let client = surface.client().unwrap();
                        clients.insert(client.id(), client);
                    }
                }
            });
        }

        let dh = self.display_handle.clone();
        for client in clients.into_values() {
            self.client_compositor_state(&client).blocker_cleared(self, &dh);
        }
    }
}

pub fn update_primary_scanout_output(
    space: &Space<Window>,
    output: &Output,
    dnd_icon: &Option<DndIcon>,
    cursor_status: &CursorImageStatus,
    render_element_states: &RenderElementStates,
) {
    space.elements().for_each(|window| {
        window.with_surfaces(|surface, states| {
            update_surface_primary_scanout_output(
                surface,
                output,
                states,
                render_element_states,
                default_primary_scanout_output_compare,
            );
        });
    });
    let map = smithay::desktop::layer_map_for_output(output);
    for layer_surface in map.layers() {
        layer_surface.with_surfaces(|surface, states| {
            update_surface_primary_scanout_output(
                surface,
                output,
                states,
                render_element_states,
                default_primary_scanout_output_compare,
            );
        });
    }

    if let CursorImageStatus::Surface(ref surface) = cursor_status {
        with_surfaces_surface_tree(surface, |surface, states| {
            update_surface_primary_scanout_output(
                surface,
                output,
                states,
                render_element_states,
                default_primary_scanout_output_compare,
            );
        });
    }

    if let Some(surface) = dnd_icon.as_ref().map(|icon| &icon.surface) {
        with_surfaces_surface_tree(surface, |surface, states| {
            update_surface_primary_scanout_output(
                surface,
                output,
                states,
                render_element_states,
                default_primary_scanout_output_compare,
            );
        });
    }
}

#[derive(Debug, Clone)]
pub struct SurfaceDmabufFeedback {
    pub render_feedback: DmabufFeedback,
    pub scanout_feedback: DmabufFeedback,
}

pub fn take_presentation_feedback(
    output: &Output,
    space: &Space<Window>,
    render_element_states: &RenderElementStates,
) -> OutputPresentationFeedback {
    let mut output_presentation_feedback = OutputPresentationFeedback::new(output);

    space.elements().for_each(|window| {
        if space.outputs_for_element(window).contains(output) {
            window.take_presentation_feedback(
                &mut output_presentation_feedback,
                surface_primary_scanout_output,
                |surface, _| surface_presentation_feedback_flags_from_states(surface, render_element_states),
            );
        }
    });
    let map = smithay::desktop::layer_map_for_output(output);
    for layer_surface in map.layers() {
        layer_surface.take_presentation_feedback(
            &mut output_presentation_feedback,
            surface_primary_scanout_output,
            |surface, _| surface_presentation_feedback_flags_from_states(surface, render_element_states),
        );
    }

    output_presentation_feedback
}

pub trait Backend {
    const HAS_RELATIVE_MOTION: bool = false;
    const HAS_GESTURES: bool = false;
    fn seat_name(&self) -> String;
    fn reset_buffers(&mut self, output: &Output);
    fn early_import(&mut self, surface: &WlSurface);
    fn update_led_state(&mut self, led_state: LedState);
    fn apply_trackpad_config(&mut self, _cfg: &crate::config::TrackpadConfig) {}
}

#[cfg(test)]
mod tests {
    use super::{format_app_display_name, json_escape, should_show_close_for_app, ClientDecoration};

    #[test]
    fn close_button_visibility_rules() {
        assert!(!should_show_close_for_app("google-chrome", Some(ClientDecoration::ServerSide)));
        assert!(!should_show_close_for_app("Google-chrome", None));
        assert!(!should_show_close_for_app("chromium-browser", Some(ClientDecoration::ServerSide)));
        assert!(!should_show_close_for_app("", None));
        assert!(!should_show_close_for_app("org.example.csd", None));
        assert!(!should_show_close_for_app("dev.noctalia.luciole", Some(ClientDecoration::ClientSide)));
        assert!(should_show_close_for_app("foot", Some(ClientDecoration::ServerSide)));
        assert!(should_show_close_for_app("dev.noctalia.luciole", Some(ClientDecoration::ServerSide)));
        assert!(should_show_close_for_app("foot", None));
        assert!(should_show_close_for_app("ivy-settings", None));
        assert!(should_show_close_for_app("ivy-pi-chat", None));
    }

    #[test]
    fn app_display_name_formatting() {
        assert_eq!(format_app_display_name("google-chrome", "GitHub"), "Google Chrome");
        assert_eq!(format_app_display_name("foot", "bash"), "Terminal");
        assert_eq!(format_app_display_name("org.gnome.Nautilus", "Home"), "Nautilus");
        assert_eq!(format_app_display_name("my-cool_app.desktop", ""), "My Cool App");
        assert_eq!(format_app_display_name("", "Minha Janela"), "Minha Janela");
        assert_eq!(format_app_display_name("", ""), "Application");
    }

    #[test]
    fn json_escaping_handles_special_chars() {
        assert_eq!(json_escape("a\"b\\c\nd\te\r\x07"), "a\\\"b\\\\c\\nd\\te\\r");
    }
}
