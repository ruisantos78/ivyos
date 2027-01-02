#!/bin/sh
# Private sudo shim used only inside Pamela's Pi subprocess PATH.
# Adds -A when running non-interactively so SUDO_ASKPASS (ivy-askpass)
# displays a GUI password dialog when authentication is required.

REAL_SUDO=/usr/bin/sudo

if [ -t 0 ]; then
    exec "$REAL_SUDO" "$@"
fi

if [ -z "${SUDO_ASKPASS:-}" ]; then
    for cand in "$HOME/.local/bin/ivy-askpass" "/opt/ivy/ivy-askpass"; do
        if [ -x "$cand" ]; then
            export SUDO_ASKPASS="$cand"
            break
        fi
    done
    if [ -z "${SUDO_ASKPASS:-}" ]; then
        SUDO_ASKPASS="$(command -v ivy-askpass 2>/dev/null || true)"
        [ -n "$SUDO_ASKPASS" ] && export SUDO_ASKPASS
    fi
fi

if [ -z "${SUDO_ASKPASS:-}" ]; then
    exec "$REAL_SUDO" "$@"
fi

export IVY_ASKPASS_CMD="sudo $*"
if [ "$*" = "-v" ] && command -v ps >/dev/null 2>&1; then
    PARENT_CMD="$(ps -o args= -p "$PPID" 2>/dev/null || true)"
    [ -n "$PARENT_CMD" ] && export IVY_ASKPASS_CMD="$PARENT_CMD"
fi

for arg in "$@"; do
    case "$arg" in
        --) break ;;
        -A|-S|-n|-k|-K|-V|-h|--askpass|--stdin|--non-interactive|--version|--help)
            exec "$REAL_SUDO" "$@"
            ;;
        -[!-]*[ASnkKVh]*)
            exec "$REAL_SUDO" "$@"
            ;;
    esac
done

exec "$REAL_SUDO" -A "$@"
