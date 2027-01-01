# Manual Installation Guide (Arch Linux)

[← Back to README](../README.md) · [Screenshots](screenshots.md)

This guide contains the step-by-step manual equivalent of the
[One-Liner Installer](../README.md#one-liner-installer-arch-linux), along with
the full `Makefile` target reference.

## Contents

- [Prerequisites (Arch Linux)](#prerequisites-arch-linux)
  - [Required User Groups & Services](#required-user-groups--services)
- [Quick Start (Clone, Build & Install)](#quick-start-clone-build--install)
- [Makefile Targets](#makefile-targets)
- [Next Steps](#next-steps)

---

## Prerequisites (Arch Linux)

Install all required build, compositor, companion app, Spotlight, screenshot,
audio, network, and desktop packages:

```sh
# Official repositories
sudo pacman -S --needed \
  rust git base-devel pkgconf \
  wayland wayland-protocols libinput seatd \
  mesa libdrm libglvnd egl-wayland libxkbcommon pixman \
  gtk3 gtk-layer-shell glib2 json-glib librsvg \
  gtk4 gtk4-layer-shell poppler-glib \
  foot waybar fuzzel grim slurp wl-clipboard libnotify \
  brightnessctl playerctl alsa-utils \
  pipewire pipewire-pulse wireplumber \
  networkmanager bluez bluez-utils python ttf-dejavu

# Spotlight backend (AUR — Walker + Elephant; ivy-spotlight falls back to fuzzel if omitted)
yay -S --needed elephant elephant-menus elephant-desktopapplications walker-bin
```

| Group | Packages | Purpose |
| --- | --- | --- |
| **Compositor & build** | `rust`, `git`, `base-devel`, `pkgconf`, `wayland`, `wayland-protocols`, `libinput`, `seatd`, `mesa`, `libdrm`, `libglvnd`, `egl-wayland`, `libxkbcommon`, `pixman` | Building and running the Rust/Smithay compositor on TTY/KMS |
| **Native C companion apps** | `gtk3`, `gtk-layer-shell`, `glib2`, `json-glib`, `librsvg` | Compiling and running `ivy-settings`, `ivy-wallpaper`, `ivy-launchpad`, `ivy-control-center`, `ivy-network-menu`, `ivy-app-menu`, `ivy-screenshot`, and SVG icons |
| **Spotlight (Walker + Elephant)** | `gtk4`, `gtk4-layer-shell`, `poppler-glib`, plus AUR `walker-bin` (or `walker`), `elephant`, `elephant-menus`, `elephant-desktopapplications` | Spotlight launcher with Pi AI (`Ask Pi`, `@pi`, `$`) + Pi Roam entry; falls back to `fuzzel` if unavailable |
| **Shell, screenshot, media & scripts** | `foot`, `waybar`, `fuzzel`, `grim`, `slurp`, `wl-clipboard`, `libnotify`, `brightnessctl`, `playerctl`, `alsa-utils`, `pipewire`, `pipewire-pulse`, `wireplumber`, `networkmanager`, `bluez`, `bluez-utils`, `python`, `ttf-dejavu` | Terminal, top bar, fallback launcher, screenshots, backlight, media/audio, Wi-Fi/Bluetooth controls, and Pi (`scripts/ivy-pi.py`; needs Pi CLI, Node >= 22.19, and `uv` for arch-mcp — see README) |

### Required User Groups & Services

```sh
# Grant access to GPU, input devices, seat, and audio (log out and back in after)
sudo usermod -aG video,input,seat,audio "$USER"

# System services
sudo systemctl enable --now seatd          # if not using logind
sudo systemctl enable --now NetworkManager # Wi-Fi panel / nmcli
sudo systemctl enable --now bluetooth      # Bluetooth panel / bluetoothctl

# User audio stack (PipeWire)
systemctl --user enable --now pipewire pipewire-pulse wireplumber
```

---

## Quick Start (Clone, Build & Install)

```sh
# 1. Clone the repository
git clone https://github.com/ruisantos78/ivyos.git
cd ivyos

# 2. Build compositor + all companion apps, install for user, and sync /opt/ivy/
make update-all

# 3. Expose the launch wrapper on PATH as `ivy` (one-time setup)
sudo ln -sf /opt/ivy/ivy.sh /usr/local/bin/ivy

# 4. Copy starter configuration files
mkdir -p ~/.config/ivy/waybar ~/.config/fuzzel ~/.config/walker ~/.config/elephant/menus
cp config.example.toml ~/.config/ivy/config.toml
cp waybar/config.jsonc waybar/style.css waybar/menu.sh waybar/menu.xml ~/.config/ivy/waybar/
cp fuzzel/fuzzel.ini ~/.config/fuzzel/fuzzel.ini
cp walker/config.toml ~/.config/walker/config.toml
cp elephant/elephant.toml ~/.config/elephant/elephant.toml
cp elephant/menus/ai.lua ~/.config/elephant/menus/ai.lua
chmod +x ~/.config/ivy/waybar/menu.sh
```

Configuration lives in `~/.config/ivy/config.toml` (keyboard layout/variant,
trackpad gestures/tap/natural scroll, Space animation timing, autostart apps,
menu bar autohide, and dialog rules).

> Note: `make` with no arguments prints the help menu rather than starting a
> build. See all targets below.

---

## Makefile Targets

| Command | Description |
| --- | --- |
| `make` / `make help` | Show available targets (default target) |
| `make build` / `make all` | Build the Ivy compositor (`cargo build --release`) and all C companion apps |
| `make build-ivy` | Build only the Rust compositor (`cargo build --release`) |
| `make apps` | Build all C companion apps in `tools/` into `target/release/` |
| `make install-user` | Build apps and install binaries, scripts, icon, and `.desktop` file into `~/.local/bin/`, `~/bin/`, `~/.local/share/icons/`, and `~/.local/share/applications/` |
| `make install-boot` | Optional: install silent boot, Plymouth `ivy` splash (boot & shutdown), and `greetd` graphical login on TTY1 via `sudo ./scripts/ivy-setup-boot.sh` |
| `make update` | Build apps, run `install-user`, and sync `/opt/ivy/` (compositor binaries if built, companion binaries, `ivy.sh`, official `wallpaper.jpg` if present) and the system Settings icon via `sudo install` |
| `make update-all` | Rebuild the compositor (`cargo build --release`) and run `make update` |
| `make upgrade` | Checkout `master`, fast-forward pull (`git pull --ff-only origin master`), then run `make update-all` |
| `make clean` | Remove built companion app binaries from `target/release/` |

---

## Next Steps

- Start a session or run nested for development: [Running Ivy](../README.md#running-ivy)
- Browse system previews: [Ivy OS Screenshots](screenshots.md)
