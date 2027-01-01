#!/bin/sh
# Private sudo shim used only inside Pamela's Pi subprocess PATH.
# Adds -A when running non-interactively so SUDO_ASKPASS (ivy-askpass)
# displays a GUI password dialog when authentication is required.

REAL_SUDO=/usr/bin/sudo

if [ -t 0 ] || [ -z "${SUDO_ASKPASS:-}" ]; then
    exec "$REAL_SUDO" "$@"
fi

export IVY_ASKPASS_CMD="sudo $*"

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
