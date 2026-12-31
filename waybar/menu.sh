#!/bin/sh
# Top-bar ♠ menu (macOS-style Ivy menu), via fuzzel in dmenu mode anchored top-left.
# Invoked by custom/apple in Waybar. Compositor actions are sent via `ivy ctl`.

choice=$(printf '%s\n' \
    "Settings" \
    "App Launcher  ⌘↓" \
    "Mission Board  ⌘↑" \
    "Terminal" \
    "Spotlight" \
    "Screenshot" \
    "Close Application" \
    "—" \
    "Quit Ivy" \
    "Shut Down" \
    "Restart" \
    | fuzzel --dmenu --anchor top-left --y-margin 30 --width 26 --lines 11 \
        --prompt "" 2>/dev/null)

case "$choice" in
    Settings) ivy-settings >/dev/null 2>&1 & ;;
    "App Launcher  ⌘↓") ivy-launchpad >/dev/null 2>&1 & ;;
    "Mission Board  ⌘↑") ivy ctl toggle-overview ;;
    Terminal) foot >/dev/null 2>&1 & ;;
    Spotlight) ivy-spotlight >/dev/null 2>&1 & ;;
    Screenshot) ivy-screenshot >/dev/null 2>&1 & ;;
    "Close Application") ivy ctl close-focused ;;
    "Quit Ivy") ivy ctl quit || pkill -TERM -x ivy || pkill -TERM -x ivy.real ;;
    "Shut Down") systemctl poweroff ;;
    Restart) systemctl reboot ;;
esac
