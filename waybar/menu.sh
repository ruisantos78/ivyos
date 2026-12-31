#!/bin/sh
# Top-bar ♠ menu (macOS-style Ivy menu), via fuzzel in dmenu mode anchored top-left.
# Invoked by custom/apple in Waybar. Compositor actions are sent via `ivy ctl`.

choice=$(printf '%s\n' \
    "Settings" \
    "Terminal" \
    "Spotlight" \
    "Screenshot" \
    "Mission Control" \
    "Close Application" \
    "—" \
    "Quit Ivy" \
    "Shut Down" \
    "Restart" \
    | fuzzel --dmenu --anchor top-left --y-margin 30 --width 24 --lines 10 \
        --prompt "" 2>/dev/null)

case "$choice" in
    Settings) ivy-settings >/dev/null 2>&1 & ;;
    Terminal) foot >/dev/null 2>&1 & ;;
    Spotlight) ivy-spotlight >/dev/null 2>&1 & ;;
    Screenshot) ivy-screenshot >/dev/null 2>&1 & ;;
    "Mission Control") ivy ctl toggle-overview ;;
    "Close Application") ivy ctl close-focused ;;
    "Quit Ivy") ivy ctl quit || pkill -TERM -x ivy || pkill -TERM -x ivy.real ;;
    "Shut Down") systemctl poweroff ;;
    Restart) systemctl reboot ;;
esac
