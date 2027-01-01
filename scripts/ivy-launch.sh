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

IS_WINIT=0
for arg in "$@"; do
    if [ "$arg" = "--winit" ]; then
        IS_WINIT=1
        break
    fi
done

if [ "${IVY_VERBOSE:-0}" = "1" ] || [ "$IS_WINIT" -eq 1 ]; then
    exec "$BIN" "$@"
fi

# Silence startup chatter on the TTY (like @echo off) so the screen stays
# black after login; logs are captured and only printed if Ivy exits with error.
LOG_DIR="${XDG_STATE_HOME:-$HOME/.local/state}/ivy"
mkdir -p "$LOG_DIR" 2>/dev/null || LOG_DIR=""
if [ -n "$LOG_DIR" ] && [ -w "$LOG_DIR" ]; then
    LOG_FILE="$LOG_DIR/session.log"
else
    LOG_FILE="/tmp/ivy-session-$(id -u).log"
fi
: > "$LOG_FILE" 2>/dev/null || LOG_FILE="/dev/null"

export RUST_LOG="${RUST_LOG:-error}"

if [ -t 1 ]; then
    printf '\033[2J\033[H'
fi

"$BIN" "$@" >>"$LOG_FILE" 2>&1 &
IVY_PID=$!
trap 'kill -TERM "$IVY_PID" 2>/dev/null || true' TERM INT
rc=0
wait "$IVY_PID" || rc=$?
if kill -0 "$IVY_PID" 2>/dev/null; then
    rc=0
    wait "$IVY_PID" || rc=$?
fi
if [ "$rc" -ne 0 ]; then
    printf 'ivy exited with error (code %d). Recent log lines:\n' "$rc" >&2
    if [ "$LOG_FILE" != "/dev/null" ]; then
        tail -n 30 "$LOG_FILE" >&2 2>/dev/null || true
    fi
fi
exit "$rc"
