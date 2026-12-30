#!/bin/sh
# Menu do botão ♠ da barra (estilo menu Apple do macOS), via fuzzel em modo
# dmenu ancorado no topo-esquerda. Chamado pelo on-click de custom/apple
# na config da Waybar. Ações de compositor são enviadas via `ivy ctl`
# (toggle-overview = Mission Control, close-focused = fechar app, quit = sair limpo).

choice=$(printf '%s\n' \
    "Terminal" \
    "Spotlight" \
    "Mission Control" \
    "Fechar aplicativo" \
    "—" \
    "Sair do Ivy" \
    "Desligar" \
    "Reiniciar" \
    | fuzzel --dmenu --anchor top-left --y-margin 30 --width 24 --lines 8 \
        --prompt "" 2>/dev/null)

case "$choice" in
    Terminal) foot >/dev/null 2>&1 & ;;
    Spotlight) ivy-spotlight >/dev/null 2>&1 & ;;
    "Mission Control") ivy ctl toggle-overview ;;
    "Fechar aplicativo") ivy ctl close-focused ;;
    "Sair do Ivy") ivy ctl quit || pkill -TERM -x ivy || pkill -TERM -x ivy.real ;;
    Desligar) systemctl poweroff ;;
    Reiniciar) systemctl reboot ;;
esac
