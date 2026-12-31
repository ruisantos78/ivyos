#!/bin/sh
# Minimal Ivy session wrapper launched by greetd on TTY1.

set -eu

export XDG_SESSION_TYPE=wayland
export XDG_CURRENT_DESKTOP=Ivy
export IVY_GREETER_WALLPAPER="/opt/ivy/login-wallpaper.png"
export IVY_GREETER_AVATAR="/opt/ivy/avatar-pamela.png"
export IVY_GREETER_CMD="/opt/ivy/ivy.sh"

exec /opt/ivy/ivy --tty-udev --config /etc/ivy/greeter.toml >/dev/null 2>&1
