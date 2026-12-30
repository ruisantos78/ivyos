#!/bin/sh
# Ivy Spotlight launcher: uses Vicinae if installed, falling back to fuzzel.
# Use --daemon in autostart to start `vicinae server` inside the Wayland session.
set -eu

resolve_vicinae_bin() {
    if command -v vicinae >/dev/null 2>&1; then
        command -v vicinae
        return 0
    fi
    if [ -x "$HOME/.local/bin/vicinae" ]; then
        printf '%s\n' "$HOME/.local/bin/vicinae"
        return 0
    fi
    return 1
}

start_vicinae_server() {
    vicinae_bin="$1"
    if ! pgrep -u "$(id -u)" -f 'vicinae.*server' >/dev/null 2>&1; then
        "$vicinae_bin" server >/dev/null 2>&1 &
        return 0
    fi
    return 1
}

wait_for_vicinae_socket() {
    sock="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/vicinae/vicinae.sock"
    i=0
    while [ "$i" -lt 20 ]; do
        if [ -S "$sock" ]; then
            return 0
        fi
        sleep 0.05
        i=$((i + 1))
    done
    return 0
}

if VICINAE_BIN=$(resolve_vicinae_bin); then
    if [ "${1:-}" = "--daemon" ]; then
        start_vicinae_server "$VICINAE_BIN" || true
        exit 0
    fi
    if start_vicinae_server "$VICINAE_BIN"; then
        wait_for_vicinae_socket
    fi
    exec "$VICINAE_BIN" toggle
fi

if [ "${1:-}" = "--daemon" ]; then
    exit 0
fi

exec fuzzel
