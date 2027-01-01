---
name: ivy-apps
description: Build, modify, install, and test Ivy's native companion apps (tools/ivy-*.c, scripts/ivy-*.sh) and ivy ctl IPC commands.
---

# Ivy Companion Apps

Guide for working on Ivy's native desktop companion apps (`tools/ivy-*.c`), session scripts (`scripts/ivy-*.sh`), and compositor IPC (`ivy ctl`).

## Native C Apps (`tools/`)

All native UI helpers are built with **GTK3** (`gtk+-3.0`) and **gtk-layer-shell** (`gtk-layer-shell-0`).

| Source | Binary | Extra deps | Purpose |
| --- | --- | --- | --- |
| `tools/ivy-app-menu.c` | `ivy-app-menu` | — | macOS-style active app dropdown menu (File/Edit/View/Window/Quit) |
| `tools/ivy-control-center.c` | `ivy-control-center` | `-lm` | macOS-style Control Center / media panel |
| `tools/ivy-greeter.c` | `ivy-greeter` | `json-glib-1.0 -lm` | Fullscreen `greetd` graphical login greeter on TTY1 |
| `tools/ivy-launchpad.c` | `ivy-launchpad` | `gio-unix-2.0` | Fullscreen app launcher overlay |
| `tools/ivy-network-menu.c` | `ivy-network-menu` | `gio-unix-2.0` | Wi-Fi (`--wifi`, default) and Bluetooth (`--bluetooth`) popover |
| `tools/ivy-screenshot.c` | `ivy-screenshot` | `-lm` | macOS-style screenshot toolbar & CLI (`--full`, `--area`, `--delay`, `--cursor`, `--no-sound`, `--output`) via `grim`/`slurp` with shutter sound |
| `tools/ivy-settings.c` | `ivy-settings` | `gio-unix-2.0 json-glib-1.0` | iPadOS-style visual Settings app (top-level window, no layer-shell) |
| `tools/ivy-wallpaper.c` | `ivy-wallpaper` | `-lm` | Background layer-shell wallpaper client (`IVY_WALLPAPER` or arg; brand gradient fallback) |

### Build commands

```sh
gcc -O2 -Wall -Wextra tools/ivy-app-menu.c -o target/release/ivy-app-menu \
    $(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0)

gcc -O2 -Wall -Wextra tools/ivy-control-center.c -o target/release/ivy-control-center \
    $(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0) -lm

gcc -O2 -Wall -Wextra tools/ivy-greeter.c -o target/release/ivy-greeter \
    $(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0 json-glib-1.0) -lm

gcc -O2 -Wall -Wextra tools/ivy-launchpad.c -o target/release/ivy-launchpad \
    $(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0 gio-unix-2.0)

gcc -O2 -Wall -Wextra tools/ivy-network-menu.c -o target/release/ivy-network-menu \
    $(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0 gio-unix-2.0)

gcc -O2 -Wall -Wextra tools/ivy-screenshot.c -o target/release/ivy-screenshot \
    $(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0) -lm

gcc -O2 -Wall -Wextra tools/ivy-settings.c -o target/release/ivy-settings \
    $(pkg-config --cflags --libs gtk+-3.0 gio-unix-2.0 json-glib-1.0)

gcc -O2 -Wall -Wextra tools/ivy-wallpaper.c -o target/release/ivy-wallpaper \
    $(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0) -lm
```

### Install targets

- Per-user: `install -m755 target/release/ivy-<name> ~/.local/bin/ivy-<name>`
- System-wide (when updating `/opt/ivy`): `sudo install -m755 target/release/ivy-<name> /opt/ivy/ivy-<name>`

Check which copies exist (`ls -la ~/.local/bin/ivy-* /opt/ivy/ivy-*`) and keep them in sync when updating an app.

## Helper Scripts (`scripts/`)

- `scripts/ivy-launch.sh`: Session launch wrapper. Forwards `ctl` and `--help` directly to `ivy`; otherwise starts PipeWire audio, exports `IVY_WALLPAPER`, and launches `ivy`.
- `scripts/ivy-spotlight.sh` (installed as `~/.local/bin/ivy-spotlight`): Spotlight launcher supporting `IVY_SPOTLIGHT=walker|fuzzel` (auto order: **Walker + Elephant** → **fuzzel**). Supports `--daemon` to warm up Walker/Elephant services.
- `scripts/ivy-pi.py` (installed as `~/.local/bin/ivy-pi`, aliases `ivy-ai` shim/`pamela`/`pam`): **Pi**, Ivy's Arch Linux agent (Pi CLI + FreeAI + arch-mcp + Pi Roam). `scripts/ivy-ai.py` is a deprecated shim forwarding to it. See the `ivy-pi` skill for details.

## Compositor IPC (`ivy ctl`)

Handled by `IvyState::handle_ctl_command()` in `src/state.rs`. Sends commands to the active Ivy socket:

- Lifecycle / window management:
  - `ivy ctl quit`
  - `ivy ctl reload-config` (reload `~/.config/ivy/config.toml` and apply keyboard, trackpad, and menu bar settings live)
  - `ivy ctl toggle-overview` / `ivy ctl window overview` (Mission Control)
  - `ivy ctl close-focused` / `ivy ctl window close`
  - `ivy ctl window minimize`
  - `ivy ctl window toggle-fullscreen` / `ivy ctl view toggle-fullscreen`
- App actions (forwarded via keyboard shortcuts):
  - `edit undo|redo|cut|copy|paste|select-all|find`
  - `file new-window|new-tab|reopen-tab|open|save|print|close-tab`
  - `view zoom-in|zoom-out|zoom-reset|reload|devtools`

## Conventions & Brand Palette

From `branding/BRAND.md`:

- Primary green: `#1B5E34`
- Accent orange: `#D35400`
- Light neutral: `#D3D8DC`
- Dark surface: `#1E232A`

Guidelines:
- Keep GTK3 + `gtk-layer-shell` compatibility (do not mix GTK4 APIs into these C apps).
- Respect `SIGUSR1` / `SIGTERM` / `SIGINT` clean shutdown patterns already used in each file.
- When launching GUI/layer-shell helpers from scripts or Pamela, detach them with `setsid -f <cmd> >/dev/null 2>&1` so they outlive the spawning terminal.
- Test nested under `--winit` or an existing Wayland session before installing system-wide to `/opt/ivy`.
