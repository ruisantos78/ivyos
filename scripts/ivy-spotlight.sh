#!/bin/sh
# Ivy Spotlight launcher: uses Vicinae if installed, falling back to fuzzel.
# Use --daemon in autostart to start `vicinae server` inside the Wayland session.
set -eu

start_vicinae_server() {
    if ! pgrep -u "$(id -u)" -f 'vicinae[[:space:]]+server' >/dev/null 2>&1; then
        vicinae server >/dev/null 2>&1 &
        return 0
    fi
    return 1
}

if [ "${1:-}" = "--daemon" ]; then
    if command -v vicinae >/dev/null 2>&1; then
        start_vicinae_server || true
    fi
    exit 0
fi

if command -v vicinae >/dev/null 2>&1; then
    if start_vicinae_server; then
        sleep 0.4
    fi
    exec vicinae toggle
fi

exec fuzzel
