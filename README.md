# Ivy OS — macOS-Style Wayland Compositor for MacBooks

[![Rust](https://img.shields.io/badge/Rust-2021-orange.svg?logo=rust)](https://www.rust-lang.org/)
[![Smithay](https://img.shields.io/badge/Smithay-0.7.1-1B5E34.svg)](https://github.com/Smithay/smithay)
[![Wayland](https://img.shields.io/badge/Wayland-KMS%2FDRM-blue.svg)](https://wayland.freedesktop.org/)
[![Platform](https://img.shields.io/badge/Arch%20Linux-x86__64-1793D1.svg?logo=archlinux)](https://archlinux.org/)
[![Pamela AI](https://img.shields.io/badge/Pamela-AMD%20GAIA-D35400.svg)](https://github.com/amd/gaia)
[![License](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

**Ivy OS** is a fullscreen-only Wayland compositor written in **Rust** on top of
[**Smithay 0.7**](https://github.com/Smithay/smithay) (`tty-udev` KMS/DRM +
libinput + libseat). Developed on an **Ivy Bridge** CPU, it is focused on
providing a clean, macOS-inspired experience for **MacBooks** running Arch Linux.

Every application opens fullscreen in a **Space** (virtual desktop). You switch
between Spaces and apps with **Cmd+arrows**, **Cmd+Tab**, and **3-finger
trackpad swipes** — just like macOS. No floating chrome, no window borders:
the app *is* the desktop.

The visual shell combines **Waybar** (top menu bar with macOS-style autohide),
**Spotlight** (Walker + Elephant / fuzzel), native GTK3/layer-shell
companion apps (including **Settings**), the official wallpaper (`branding/`),
and **Pamela** (Ivy's Arch Linux agent assistant, powered by
[**AMD GAIA (`gaiacpp`)**](https://github.com/amd/gaia) +
[arch-mcp](https://github.com/nihalxkumar/arch-mcp) on OpenAI-compatible
models such as FreeAI).

---

## Screenshots

See the [**System Screenshots Gallery**](docs/screenshots.md) for previews of
the Plymouth boot splash, `ivy-greeter` login screen, desktop & top menu bar,
Ivy menu, Spotlight with Pi AI, App Launcher, Mission Board, and Ivy
Settings.

---

## One-Liner Installer (Arch Linux)

On a fresh Arch Linux install, run (as your normal user — the script uses `sudo`
itself, do not run it as root). The script verifies that the host is an
Arch-based distribution and aborts otherwise:

```sh
curl -fsSL https://ruisantos78.github.io/ivyos/install | bash
```

This automates the full setup from the [Manual Installation Guide](docs/installation.md): `pacman -Syu --needed` for official packages,
AUR installation of **Walker + Elephant** (`walker-bin`/`walker`, `elephant`,
`elephant-menus`, `elephant-desktopapplications`), user groups,
`seatd`/`NetworkManager`/`bluetooth`/PipeWire services, `git clone` (or
`git pull --ff-only` if already cloned), `make update-all`, the
`/usr/local/bin/ivy` symlink, and the starter configs in `~/.config/ivy/`,
`~/.config/fuzzel/`, `~/.config/walker/`, and `~/.config/elephant/`. Existing
config files are kept unless you pass `--overwrite-config` (the old files are
backed up to `*.bak.<timestamp>`). Log out and back in afterwards so the new
group memberships take effect.

Preview the commands first, or adjust the checkout:

```sh
curl -fsSL https://ruisantos78.github.io/ivyos/install | bash -s -- --dry-run
curl -fsSL https://ruisantos78.github.io/ivyos/install | bash -s -- --install-dir ~/ivyos --branch master
```

> The installer clones `https://github.com/ruisantos78/ivyos.git`, and the
> `github.io` URL is published by `.github/workflows/pages.yml` (GitHub
> Pages, source: GitHub Actions), which deploys only `install` to `/install`
> on every push to `master`. The same script is also available raw from GitHub:
> `curl -fsSL https://raw.githubusercontent.com/ruisantos78/ivyos/master/install | bash`

### Manual Step-by-Step Installation

Prefer to install manually or customize each step? See the
[**Manual Installation Guide**](docs/installation.md) for step-by-step Arch
Linux prerequisites, user groups & services, building from source, starter
configuration files, and `Makefile` targets.

---

## Running Ivy

### Directly on TTY (`--tty-udev`, default)

Requires `seatd`/logind and membership in `video`, `input`, and `seat`:

```sh
ivy                  # launches /opt/ivy/ivy.sh -> starts PipeWire, sets IVY_WALLPAPER, execs ivy
```

Or run directly from the repo checkout:

```sh
./scripts/ivy-launch.sh
```

All CLI arguments (including `ctl ...`, `--help`, and `--winit`) are forwarded
directly to the `ivy` binary; `ctl` and `--help` skip audio/wallpaper setup.

### Nested Development Session (`--winit`)

Run Ivy inside an existing Wayland or X11 session:

```sh
ivy --winit
```

### Compositor IPC (`ivy ctl`)

Control a running Ivy session from a terminal, script, or companion app:

- **Lifecycle & window management:** `ivy ctl quit`, `ivy ctl reload-config`,
  `ivy ctl toggle-overview`, `ivy ctl close-focused`, `ivy ctl window minimize`,
  `ivy ctl window toggle-fullscreen`
- **App actions:** `edit undo|redo|cut|copy|paste|select-all|find`,
  `file new-window|new-tab|reopen-tab|open|save|print|close-tab`,
  `view zoom-in|zoom-out|zoom-reset|reload|devtools`

By default, Ivy starts directly on the desktop (empty `apps.autostart` in code
defaults; `config.example.toml` starts `ivy-wallpaper`,
`ivy-spotlight --daemon`, and `waybar`). Open a terminal anytime with
`Cmd+Return`, Spotlight (`Cmd+Space`), or the top bar menu.

---

## Optional: Graphical Login (TTY1) & Boot/Shutdown Splash

This step is **opt-in** and is **not** run by the base installer. If you want a
complete appliance-like boot experience — silent boot, Ivy Plymouth splash
during boot and shutdown, and a graphical login screen (`ivy-greeter`) on
**TTY1** via `greetd` (while keeping **TTY2–6** as standard text consoles via
`Ctrl+Alt+F2..F6`) — use `scripts/ivy-setup-boot.sh` (or `make install-boot`):

```sh
# 1. Preview every change without modifying the system
./scripts/ivy-setup-boot.sh --dry-run

# 2. Install (builds companion apps if needed and runs with sudo)
make install-boot
# or directly:
sudo ./scripts/ivy-setup-boot.sh

# 3. Reboot to test: silent boot -> Plymouth splash -> Ivy greeter on TTY1 -> Ivy
sudo reboot
```

What it configures (original files are backed up to `/var/lib/ivy-boot-backups`):

- Installs `plymouth` and `greetd` via `pacman`.
- Installs `ivy-greeter`, `/opt/ivy/ivy-greeter-session`, and login branding
  assets into `/opt/ivy/`.
- Installs and enables the Plymouth `ivy` theme (`plymouth/ivy/`) for boot and
  shutdown, adds `i915` to `MODULES` and `plymouth` to `HOOKS` in
  `/etc/mkinitcpio.conf`, and rebuilds initramfs (`mkinitcpio -P`).
- Configures silent boot (`timeout 0` + `quiet splash loglevel=3
  rd.udev.log_level=3 vt.global_cursor_default=0`) on `systemd-boot`
  (`/boot/loader/`) or UKI (`/etc/kernel/cmdline`). *(Systems using GRUB need
  those kernel flags added to `/etc/default/grub` + `grub-mkconfig` manually.)*
- Installs `greetd` config (`system/greetd/`), Plymouth handoff drop-in, and
  Polkit power rules (`system/polkit/50-ivy-greeter-power.rules`), adds the
  `greeter` user to `video`/`input`/`seat`, disables `getty@tty1`, and enables
  `greetd.service`.

To revert all changes and restore the previous TTY1 login and boot config:

```sh
sudo ./scripts/ivy-setup-boot.sh --uninstall
sudo reboot
```

---

## Settings Module (`ivy-settings`) & Companion Apps

### Settings (`ivy-settings`)

**Ivy Settings** (`tools/ivy-settings.c`) is an iPadOS-inspired visual settings
application built with GTK3, `gio-unix-2.0`, and `json-glib-1.0`. Launch it from
Spotlight, Launchpad, the top bar menu, or a terminal (`ivy-settings`).

Key features:
- **Instant startup splash screen** with branded gradient, high-contrast
  light-silver gear icon (`resources/ivy-settings.svg`), spinner, and staged
  initialization so the window paints immediately while config and hardware
  status load (non-visible tabs refresh on demand).
- **Live reload** via `ivy ctl reload-config` for compositor settings (keyboard,
  trackpad, Spaces, menu bar autohide, shortcuts, dialog rules).
- **High-contrast light-silver icon** (`resources/ivy-settings.svg`) designed to
  stand out clearly on dark/black backgrounds.

Settings panes (9 sections):

| Pane | Controls |
| --- | --- |
| **Wi-Fi & Bluetooth** | Toggle radios and inspect status (`nmcli` / `bluetoothctl`) |
| **Display & Sound** | Backlight brightness, volume/mute (PipeWire/`wpctl` with `pactl` fallback), GTK dark theme |
| **Wallpaper** | Preview, pick custom JPG/PNG/WebP image (`~/.config/ivy/wallpaper.<ext>`), or reset to the Ivy brand gradient |
| **Desktop & Spaces** | Menu bar autohide, macOS shortcuts, `Cmd+W` behavior, Space animation duration, gesture fingers/threshold, dialog rules |
| **Keyboard** | XKB layout/variant, options (Caps→Ctrl, Alt/Super swap), repeat rate and delay |
| **Trackpad** | Tap-to-click, natural scrolling, clickfinger, middle-click emulation, disable-while-typing, pointer speed |
| **Apps & Startup** | Default terminal/launcher/control center, autostart list, and desktop app visibility |
| **Pamela AI** | Base URL, API key (`~/.config/ivy/ai.json`, mode `0600`), model, skills, and GAIA check (`pamela --setup/--check`) |
| **General** | About/system info (kernel, CPU, RAM), reload Waybar/config, quit, restart, and shutdown |

### All Companion Apps & Scripts

| Source | Installed Command | Purpose |
| --- | --- | --- |
| `tools/ivy-settings.c` | `ivy-settings` | Visual Settings app (top-level GTK3 window, splash screen, live reload) |
| `tools/ivy-wallpaper.c` | `ivy-wallpaper` | Layer-shell background wallpaper client (`IVY_WALLPAPER` → `~/.config/ivy/wallpaper.*` → `/opt/ivy/wallpaper.jpg` → `/usr/share/ivy/wallpaper.jpg` → repo `branding/ivy-os-wallpaper.jpg` → brand gradient) |
| `tools/ivy-launchpad.c` | `ivy-launchpad` | Fullscreen app launcher overlay |
| `tools/ivy-control-center.c` | `ivy-control-center` | macOS-style Control Center / media panel |
| `tools/ivy-network-menu.c` | `ivy-network-menu` | Wi-Fi (`--wifi`, default) and Bluetooth (`--bluetooth`) popover |
| `tools/ivy-app-menu.c` | `ivy-app-menu` | macOS-style active app dropdown menu (File/Edit/View/Window/Quit) |
| `tools/ivy-greeter.c` | `ivy-greeter` | Graphical login screen launched by `greetd` on TTY1 (`make install-boot`) |
| `tools/ivy-screenshot.c` | `ivy-screenshot` | Fullscreen / region screenshot helper (`grim` + `slurp` + `wl-copy`) |
| `scripts/ivy-launch.sh` | `ivy-launch` / `/opt/ivy/ivy.sh` | Session wrapper (starts PipeWire, exports `IVY_WALLPAPER`, execs `ivy`) |
| `scripts/ivy-setup-boot.sh` | `make install-boot` | Optional installer/uninstaller for silent boot, Plymouth `ivy` splash, and `greetd` on TTY1 |
| `scripts/ivy-spotlight.sh` | `ivy-spotlight` | Spotlight launcher (`IVY_SPOTLIGHT=walker|fuzzel`, auto order: **Walker + Elephant** → **fuzzel**) |
| `scripts/pamela.py` | `pamela` (symlinks `pam`, `pam,`) | **Pamela**, Arch Linux agent powered by **AMD GAIA (`gaiacpp`)** + OpenAI-compatible models + `arch-linux` MCP (`uvx arch-ops-server`); `pam` / `pam,` open terminal chat |
| `tools/pamela-chat.c` | `pamela-chat` | Native dark GTK3 layer-shell popup messenger (`gaiacpp --stdio`) with macOS green maximize-to-Space dot |
| `gaia/skills/ivy-arch-agent/SKILL.md` | `~/.gaia/skills/ivy-arch-agent/` (via `pamela --setup`) | Arch-management skill (Wiki/AUR research, secure install, safe updates) |

Reference configs for **Walker + Elephant + Pamela** live in
`walker/config.toml`, `elephant/elephant.toml`, and `elephant/menus/ai.lua`:
press `Enter` on **Ask Pamela** or type `@pamela <request>` / `$ <request>`
to open the **Pamela chat popup** — a native dark messenger window
(`tools/pamela-chat.c`, GTK3 layer-shell Overlay over the current screen,
like Spotlight; Esc closes it, and the green macOS dot moves the chat into
its own fullscreen Space) with **AMD GAIA** (`gaiacpp --stdio`) as the
native C++ engine underneath (OpenAI-compatible models such as FreeAI,
Lemonade, or `llama-server`, plus `arch-linux` MCP tools rendered as tool
cards). The request is auto-sent. You can also summon Pamela from anywhere
with **`Cmd+Esc`**, or chat directly in a terminal with `pam` / `pam,`.
Spotlight shows only **Ask Pamela**; Pamela also appears as a normal app
(`resources/pamela.desktop`).

One-time setup:

```sh
# Native GAIA agent (gaiacpp) + uv for arch-mcp
curl -fL https://github.com/amd/gaia/releases/download/v0.28.3-rc18/gaiacpp-linux-x64.tar.gz | tar xz -C ~/.local/bin
sudo pacman -S uv
make install-user   # installs pamela, pam, pam,, pamela-chat, and gaia/ skills
pamela --setup      # writes ~/.config/ivy/gaia/mcp.json and ~/.gaia/skills/
pamela --check      # verifies gaiacpp / pamela-chat / ivy-askpass / uvx
```

Models come from [freeai.com](https://www.freeai.com/) by default
(OpenAI-compatible, `auto/coding:free`), or any local/cloud
OpenAI-compatible endpoint configured in `~/.config/ivy/ai.json`
(Settings → Pamela AI) — never commit secrets.

---

## Keyboard Shortcuts & Trackpad Gestures

| Action | Keyboard | Trackpad |
| --- | --- | --- |
| Next / previous Space | `Cmd+←/→` or `Ctrl+←/→` | 3-finger swipe ←/→ (live slide) |
| Move app to adjacent Space | `Cmd+Shift+←/→` | — |
| Switch app in Space | `Cmd+Tab` / `Cmd+Shift+Tab` | — |
| Spotlight (launcher) | `Cmd+Space` | — |
| Pamela (assistant chat) | `Cmd+Esc` | — |
| New terminal | `Cmd+Return` | — |
| Close app | `Cmd+Q` | — |
| Minimize (hide to Space stack) | `Cmd+M` | — |
| Mission Control (overview) | `F3` (`XF86LaunchA`), `Ctrl+↑`, `Cmd+↑` | 4-finger swipe ↑ |
| Quit Ivy | Top bar ♠ menu (`Quit Ivy`), `Ctrl+Alt+Backspace` | — |
| Switch VT | `Ctrl+Alt+F1…F12` | — |
| Brightness / volume / media | `Fn+F1/F2`, `Fn+F10…F12`, play | — |

By default, `Cmd+W` is forwarded to the application to close a tab (matching
macOS). Set `behavior.close_on_cmd_w = true` in `~/.config/ivy/config.toml` if
you prefer it to close the window.

The top bar uses **macOS-style fullscreen autohide**: it appears only when the
pointer hits the top edge (`behavior.autohide_menu_bar = true`). Otherwise the
focused app occupies the full screen. The ♠ button opens the Ivy menu
(Terminal, Spotlight, Mission Control, Close app, Quit, Shut down/Restart).

---

## Architecture

Lean fork of Smithay's **Anvil** architecture without X11/XWayland/tablet/SSD,
with a custom fullscreen-only window manager in `src/shell/`:

- `src/state.rs` — Wayland protocols (`xdg-shell`, `layer-shell`,
  `data-device`, `presentation`, `fractional-scale`, `fifo`, …), IPC
  (`ivy ctl`), signal handlers, and global state
- `src/shell/mod.rs` — **Spaces**: per-Space MRU stack, only the focused app
  mapped fullscreen; animated Space transitions; empty Space cleanup; Mission
  Control; minimize; top bar autohide
- `src/shell/xdg.rs` — every new toplevel enters fullscreen in the active Space
- `src/input_handler.rs` — macOS shortcuts, trackpad gestures (3-finger swipe
  consumed by the compositor with live drag; pinch/hold forwarded to apps),
  pointer/keyboard handling, exclusive layer-shell focus precedence
- `src/udev.rs` / `src/winit.rs` — TTY (DRM/KMS, GBM, dmabuf, libinput, VT
  switching) and nested winit backends sharing state/input/render
- `src/render.rs` — Space composition, cursor, DnD, and overview previews

System shortcuts are suppressed on both press and release so apps never receive
orphaned events, unless the client requests `keyboard_shortcuts_inhibit`.

---

## Roadmap

1. **XWayland** (`xwayland` Cargo feature already stubbed) for legacy X11 apps.
2. `ext-workspace-v1` protocol so Waybar can display Space indicators.
3. Custom bar / visual App Switcher (`Cmd+Tab` with icons) and searchable
   multi-Space Mission Control.
4. Full multi-output support (independent Spaces per monitor).
5. Dock/bar app icons and per-app Exposé (`Cmd+↓`).

---

## Troubleshooting (Intel HD 4000)

- **Black screen on TTY:** test with `IVY_DISABLE_DIRECT_SCANOUT=1` to isolate
  direct scanout; inspect `journalctl` and `dmesg`.
- **Permission denied on `/dev/dri/card*`:** run
  `sudo usermod -aG video,input,seat "$USER"` and log in again.
- **Trackpad gestures not firing:** verify `libinput list-devices` lists the
  Apple Internal Trackpad with `Gesture` capability and that `seatd`/logind is
  active.
- **No audio or volume controls:** confirm
  `systemctl --user status pipewire pipewire-pulse wireplumber` is active.

---

## Acknowledgments & Third-Party Licenses

Ivy OS builds on the following open-source projects and tools, in respect to
their authors and licenses:

| Component | License | Role in Ivy OS |
| --- | --- | --- |
| [Smithay](https://github.com/Smithay/smithay) | MIT | Wayland compositor library (`Anvil` architecture) |
| [AMD GAIA (`gaiacpp`)](https://github.com/amd/gaia) | MIT | Native C++17 agent engine powering **Pamela** |
| [arch-mcp (`arch-ops-server`)](https://github.com/nihalxkumar/arch-mcp) | MIT | Arch Linux MCP server (Wiki, AUR audit, `pacman` tools) |
| [Walker](https://github.com/abenz1267/walker) & [Elephant](https://github.com/abenz1267/elephant) | MIT / GPL-3.0 | Spotlight launcher and custom menu provider |
| [GTK3](https://gtk.org/) & [gtk-layer-shell](https://github.com/wmww/gtk-layer-shell) | LGPL-2.1 / MIT | Native companion apps and layer-shell overlays |
| [Waybar](https://github.com/Alexays/Waybar) & [Fuzzel](https://codeberg.org/dnkl/fuzzel) | MIT | Top menu bar and fallback launcher |
| [Foot](https://codeberg.org/dnkl/foot), [grim](https://sr.ht/~emersion/grim/), [slurp](https://github.com/emersion/slurp), [wl-clipboard](https://github.com/bugaevc/wl-clipboard) | MIT / GPL-3.0 | Default terminal, screenshots, and clipboard |
| [PipeWire](https://pipewire.org/), [seatd](https://git.sr.ht/~kennylevinsen/seatd), [libinput](https://wayland.freedesktop.org/libinput/doc/latest/) | MIT | Audio stack, TTY seat management, and trackpad gestures |

---

## License

This project is licensed under the **MIT License** — see [LICENSE](LICENSE) for details.
