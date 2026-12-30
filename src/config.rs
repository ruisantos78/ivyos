//! Configuração do Ivy (`~/.config/ivy/config.toml`).
//!
//! Tudo tem default sensível para MacBookPro9,2 com teclado US-Intl:
//! abrir sem arquivo já deve funcionar.

use serde::Deserialize;
use smithay::input::keyboard::XkbConfig;
use std::path::PathBuf;
use tracing::warn;

#[derive(Debug, Clone, Deserialize)]
#[serde(default)]
pub struct Config {
    pub keyboard: KeyboardConfig,
    pub trackpad: TrackpadConfig,
    pub spaces: SpacesConfig,
    pub apps: AppsConfig,
    pub behavior: BehaviorConfig,
    #[serde(skip)]
    pub source_path: Option<PathBuf>,
}

impl Default for Config {
    fn default() -> Self {
        Self {
            keyboard: KeyboardConfig::default(),
            trackpad: TrackpadConfig::default(),
            spaces: SpacesConfig::default(),
            apps: AppsConfig::default(),
            behavior: BehaviorConfig::default(),
            source_path: None,
        }
    }
}

#[derive(Debug, Clone, Deserialize)]
#[serde(default)]
pub struct KeyboardConfig {
    /// Layout xkb principal. MacBook US: "us".
    pub layout: String,
    /// Variante. Teclado US físico com dead-keys p/ acentos: "intl".
    pub variant: String,
    /// Opções xkb extras, ex.: "ctrl:nocaps" (Caps como Ctrl, bem mac).
    pub options: String,
    pub repeat_rate: i32,
    pub repeat_delay: i32,
}

impl Default for KeyboardConfig {
    fn default() -> Self {
        Self {
            layout: "us".into(),
            variant: "intl".into(),
            options: String::new(),
            repeat_rate: 30,
            repeat_delay: 300,
        }
    }
}

impl KeyboardConfig {
    pub fn xkb_config(&self) -> XkbConfig<'_> {
        XkbConfig {
            rules: "",
            model: "",
            layout: &self.layout,
            variant: &self.variant,
            options: if self.options.is_empty() {
                None
            } else {
                Some(self.options.clone())
            },
        }
    }
}

#[derive(Debug, Clone, Deserialize)]
#[serde(default)]
pub struct TrackpadConfig {
    /// Toque = clique (macOS default).
    pub tap_to_click: bool,
    /// Rolagem natural (conteúdo segue o dedo, como no macOS).
    pub natural_scroll: bool,
    /// Clique com 3 dedos = botão do meio (clickfinger).
    pub clickfinger: bool,
    /// Emulação de botão do meio.
    pub middle_emulation: bool,
    /// Desabilitar trackpad enquanto digita (se o hardware/libinput suportar).
    pub disable_while_typing: bool,
    /// Velocidade do ponteiro (-1.0 a 1.0, libinput).
    pub speed: f64,
}

impl Default for TrackpadConfig {
    fn default() -> Self {
        Self {
            tap_to_click: true,
            natural_scroll: true,
            clickfinger: true,
            middle_emulation: true,
            disable_while_typing: true,
            speed: 0.0,
        }
    }
}

#[derive(Debug, Clone, Deserialize)]
#[serde(default)]
pub struct SpacesConfig {
    /// Duração da animação de deslize entre Spaces (ms).
    pub animation_ms: u64,
    /// Deslocamento acumulado (unidades libinput, ~mm) p/ confirmar o swipe.
    pub gesture_threshold: f64,
    /// Nº de dedos do swipe horizontal de troca de Space (3 ou 4 no macOS).
    pub gesture_fingers: u32,
}

impl Default for SpacesConfig {
    fn default() -> Self {
        Self {
            animation_ms: 200,
            gesture_threshold: 50.0,
            gesture_fingers: 3,
        }
    }
}

fn default_autostart() -> Vec<String> {
    vec![]
}

#[derive(Debug, Clone, Deserialize)]
#[serde(default)]
pub struct AppsConfig {
    /// Terminal aberto por Cmd+Return.
    pub terminal: String,
    /// Launcher aberto por Cmd+Space (layer-shell, ex.: fuzzel/wofi).
    pub launcher: String,
    /// Central de aplicativos (Launchpad) aberta por F4 (XF86LaunchB).
    pub app_center: String,
    /// Comandos shell spawnados ao iniciar (WAYLAND_DISPLAY já setado).
    #[serde(default = "default_autostart")]
    pub autostart: Vec<String>,
}

impl Default for AppsConfig {
    fn default() -> Self {
        Self {
            terminal: "foot".into(),
            launcher: "ivy-spotlight".into(),
            app_center: "ivy-launchpad".into(),
            autostart: default_autostart(),
        }
    }
}

#[derive(Debug, Clone, Deserialize)]
#[serde(default)]
pub struct BehaviorConfig {
    /// Se true, Cmd+W fecha a janela (padrão false: deixamos o app tratar,
    /// ex.: fechar aba no Firefox). Cmd+Q sempre fecha a janela.
    pub close_on_cmd_w: bool,
    /// true: a barra superior (layers `Top`, ex.: Waybar) é escondida e só
    /// reaparece quando o mouse encosta no topo da tela.
    /// false (padrão): barra sempre visível e apps abrem maximizados logo
    /// abaixo dela, preservando barra de janela/abas/botões/endereços.
    pub autohide_menu_bar: bool,
    /// true (padrão): traduz atalhos estilo macOS com Cmd (Super) para Ctrl
    /// (ex.: Cmd+C/V/X/Z/A/F/S/T/W/R/L/N/P -> Ctrl+..., e Ctrl+Shift+C/V/N em terminais).
    pub macos_shortcuts: bool,
    /// Optional case-insensitive app_id/title substrings forced to open as
    /// centered floating dialogs over the active/parent app.
    pub dialog_rules: Vec<String>,
}

impl Default for BehaviorConfig {
    fn default() -> Self {
        Self {
            close_on_cmd_w: false,
            autohide_menu_bar: false,
            macos_shortcuts: true,
            dialog_rules: Vec::new(),
        }
    }
}

impl Config {
    /// Carrega de `explicit` ou de `~/.config/ivy/config.toml`.
    /// Arquivo ausente/ inválido => defaults (com warn no log).
    pub fn load(explicit: Option<&str>) -> Self {
        let path = explicit.map(PathBuf::from).or_else(default_path);
        let Some(path) = path else {
            return Self::default();
        };
        let mut cfg = match std::fs::read_to_string(&path) {
            Ok(text) => match toml::from_str::<Config>(&text) {
                Ok(cfg) => {
                    tracing::info!(?path, "configuracao carregada");
                    cfg
                }
                Err(err) => {
                    warn!(?path, ?err, "config invalida, usando defaults");
                    Self::default()
                }
            },
            Err(_) => {
                tracing::info!(?path, "sem arquivo de config, usando defaults");
                Self::default()
            }
        };
        cfg.source_path = Some(path);
        cfg
    }

    pub fn reload(&self) -> Self {
        Self::load(self.source_path.as_deref().and_then(|p| p.to_str()))
    }

    pub fn spawn_autostart(&self) {
        for cmd in &self.apps.autostart {
            spawn_shell(cmd);
        }
    }
}

/// Exporta o ambiente Wayland para o processo atual, D-Bus e systemd --user,
/// permitindo que apps ativáveis via D-Bus (ex.: pamac-manager) e portais XDG
/// encontrem o compositor.
pub fn export_wayland_environment(socket: &str) {
    std::env::set_var("WAYLAND_DISPLAY", socket);
    std::env::set_var("XDG_SESSION_TYPE", "wayland");
    let desktop_unset = std::env::var_os("XDG_CURRENT_DESKTOP")
        .map(|v| v.is_empty())
        .unwrap_or(true);
    if desktop_unset {
        std::env::set_var("XDG_CURRENT_DESKTOP", "Ivy");
    }

    let vars = ["WAYLAND_DISPLAY", "XDG_SESSION_TYPE", "XDG_CURRENT_DESKTOP"];
    match std::process::Command::new("dbus-update-activation-environment")
        .arg("--systemd")
        .args(vars)
        .status()
    {
        Ok(status) if status.success() => {
            tracing::info!(socket, "ambiente Wayland exportado para D-Bus/systemd");
        }
        Ok(status) => {
            warn!(?status, "dbus-update-activation-environment falhou");
        }
        Err(err) => {
            warn!(?err, "falha ao executar dbus-update-activation-environment, tentando systemctl");
            match std::process::Command::new("systemctl")
                .args(["--user", "import-environment"])
                .args(vars)
                .status()
            {
                Ok(status) if status.success() => {
                    tracing::info!(socket, "ambiente Wayland importado via systemctl --user");
                }
                Ok(status) => warn!(?status, "systemctl --user import-environment falhou"),
                Err(err2) => warn!(?err2, "falha ao executar systemctl --user import-environment"),
            }
        }
    }
}

/// Spawna um comando via shell (herda WAYLAND_DISPLAY etc. do compositor).
pub fn spawn_shell(cmd: &str) {
    let cmd = cmd.trim();
    if cmd.is_empty() {
        return;
    }
    match std::process::Command::new("sh")
        .args(["-c", cmd])
        .spawn()
    {
        Ok(mut child) => {
            tracing::info!(cmd, "spawn");
            // Reap spawned child asynchronously to avoid <defunct> zombies.
            std::thread::spawn(move || {
                let _ = child.wait();
            });
        }
        Err(err) => warn!(cmd, ?err, "falha ao spawnar"),
    }
}

fn default_path() -> Option<PathBuf> {
    let base = std::env::var_os("XDG_CONFIG_HOME")
        .map(PathBuf::from)
        .filter(|p| !p.as_os_str().is_empty())
        .or_else(|| std::env::var_os("HOME").map(|h| PathBuf::from(h).join(".config")))?;
    Some(base.join("ivy").join("config.toml"))
}

#[cfg(test)]
mod tests {
    use super::Config;

    #[test]
    fn default_autostart_is_empty_for_desktop_startup() {
        let cfg = Config::default();
        assert!(cfg.apps.autostart.is_empty());
        assert_eq!(cfg.apps.launcher, "ivy-spotlight");
    }
}
