#!/bin/sh
# Ivy Spotlight launcher:
# Supports IVY_SPOTLIGHT=walker|vicinae|fuzzel; default auto-order is
# Walker (with Elephant daemon) -> Vicinae -> fuzzel.
set -eu

resolve_bin() {
    name="$1"
    if command -v "$name" >/dev/null 2>&1; then
        command -v "$name"
        return 0
    fi
    if [ -x "$HOME/.local/bin/$name" ]; then
        printf '%s\n' "$HOME/.local/bin/$name"
        return 0
    fi
    return 1
}

start_walker_services() {
    walker_bin="$1"
    if elephant_bin=$(resolve_bin elephant); then
        if ! pgrep -u "$(id -u)" -x elephant >/dev/null 2>&1; then
            "$elephant_bin" >/dev/null 2>&1 &
        fi
    fi
    if ! pgrep -u "$(id -u)" -f 'walker.*--gapplication-service' >/dev/null 2>&1; then
        "$walker_bin" --gapplication-service >/dev/null 2>&1 &
    fi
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

run_walker() {
    walker_bin="$1"
    mode="${2:-}"
    start_walker_services "$walker_bin"
    if [ "$mode" = "--daemon" ]; then
        exit 0
    fi
    exec "$walker_bin"
}

run_vicinae() {
    vicinae_bin="$1"
    mode="${2:-}"
    if [ "$mode" = "--daemon" ]; then
        start_vicinae_server "$vicinae_bin" || true
        exit 0
    fi
    if start_vicinae_server "$vicinae_bin"; then
        wait_for_vicinae_socket
    fi
    exec "$vicinae_bin" toggle
}

MODE="${1:-}"
CHOICE="${IVY_SPOTLIGHT:-auto}"

case "$CHOICE" in
    walker)
        if WALKER_BIN=$(resolve_bin walker); then
            run_walker "$WALKER_BIN" "$MODE"
        fi
        ;;
    vicinae)
        if VICINAE_BIN=$(resolve_bin vicinae); then
            run_vicinae "$VICINAE_BIN" "$MODE"
        fi
        ;;
    fuzzel)
        [ "$MODE" = "--daemon" ] && exit 0
        exec fuzzel
        ;;
    *)
        if WALKER_BIN=$(resolve_bin walker); then
            run_walker "$WALKER_BIN" "$MODE"
        fi
        if VICINAE_BIN=$(resolve_bin vicinae); then
            run_vicinae "$VICINAE_BIN" "$MODE"
        fi
        ;;
esac

if [ "$MODE" = "--daemon" ]; then
    exit 0
fi

exec fuzzel
