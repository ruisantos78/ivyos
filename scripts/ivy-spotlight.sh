#!/bin/sh
# Ivy Spotlight launcher:
# Supports IVY_SPOTLIGHT=walker|fuzzel; default auto-order is
# Walker (with Elephant daemon) -> fuzzel.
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
    else
        echo "ivy-spotlight: elephant not found; Elephant menus (e.g. Ask Pamela) will be unavailable — install elephant plus its menus provider from the AUR (elephant-menus)" >&2
    fi
    if ! pgrep -u "$(id -u)" -f 'walker.*--gapplication-service' >/dev/null 2>&1; then
        "$walker_bin" --gapplication-service >/dev/null 2>&1 &
    fi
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

MODE="${1:-}"
CHOICE="${IVY_SPOTLIGHT:-auto}"

case "$CHOICE" in
    walker)
        if WALKER_BIN=$(resolve_bin walker); then
            run_walker "$WALKER_BIN" "$MODE"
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
        ;;
esac

if [ "$MODE" = "--daemon" ]; then
    exit 0
fi

exec fuzzel
