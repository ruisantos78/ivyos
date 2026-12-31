#!/bin/sh
# Ivy launch wrapper: forwards CLI/ctl calls directly, starts PipeWire audio,
# and exports IVY_WALLPAPER for the in-session ivy-wallpaper client.

set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)

prepend_path() {
    dir="$1"
    [ -d "$dir" ] || return 0
    case ":${PATH:-}:" in
        *":$dir:"*) ;;
        *) PATH="$dir${PATH:+:$PATH}" ;;
    esac
}

prepend_path "/opt/ivy"
prepend_path "$HOME/bin"
prepend_path "$HOME/.local/bin"
export PATH

resolve_ivy_bin() {
    if [ -n "${IVY_BIN:-}" ] && [ -x "${IVY_BIN}" ]; then
        printf '%s\n' "${IVY_BIN}"
        return 0
    fi
    for candidate in \
        "$SCRIPT_DIR/../target/release/ivy" \
        "$HOME/projects/ivy/target/release/ivy" \
        "/opt/ivy/ivy" \
        "/opt/ivy/ivy.real"
    do
        if [ -x "$candidate" ]; then
            printf '%s\n' "$candidate"
            return 0
        fi
    done
    return 1
}

if ! BIN=$(resolve_ivy_bin); then
    echo "ivy-launch: could not find an executable ivy binary" >&2
    exit 127
fi

case "${1:-}" in
    ctl|-h|--help)
        exec "$BIN" "$@"
        ;;
esac

export XDG_SESSION_TYPE=wayland
export XDG_CURRENT_DESKTOP=Ivy

if command -v systemctl >/dev/null 2>&1; then
    systemctl --user enable --now pipewire pipewire-pulse wireplumber >/dev/null 2>&1 || true
fi

if [ -z "${IVY_WALLPAPER:-}" ]; then
    for wp in \
        "$HOME/.config/ivy/wallpaper.jpg" \
        "$HOME/.config/ivy/wallpaper.jpeg" \
        "$HOME/.config/ivy/wallpaper.png" \
        "$HOME/.config/ivy/wallpaper.webp" \
        "/opt/ivy/wallpaper.jpg" \
        "/usr/share/ivy/wallpaper.jpg" \
        "$SCRIPT_DIR/../branding/ivy-os-wallpaper.jpg" \
        "$HOME/projects/ivy/branding/ivy-os-wallpaper.jpg"
    do
        if [ -r "$wp" ]; then
            export IVY_WALLPAPER="$wp"
            break
        fi
    done
fi

exec "$BIN" "$@"
