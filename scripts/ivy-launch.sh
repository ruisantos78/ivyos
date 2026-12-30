#!/bin/sh
# Ivy launch wrapper: forwards CLI/ctl calls directly, and starts PipeWire
# audio (plus optional Wayland wallpaper via IVY_WALLPAPER + swaybg) when
# launching a compositor session.

set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)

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

if command -v systemctl >/dev/null 2>&1; then
    systemctl --user enable --now pipewire pipewire-pulse wireplumber >/dev/null 2>&1 || true
fi

if [ -n "${IVY_WALLPAPER:-}" ] && [ -r "${IVY_WALLPAPER}" ] && command -v swaybg >/dev/null 2>&1; then
    swaybg -i "$IVY_WALLPAPER" -m fill >/dev/null 2>&1 &
fi

exec "$BIN" "$@"
