# Ivy — compositor Wayland estilo macOS no MacBookPro9,2

Compositor Wayland em **Rust** sobre **Smithay 0.7** (`tty-udev` KMS/DRM +
libinput + libseat), desenhado para o MacBook Pro 9,2 (13", Intel HD 4000
1280×800): **todo app abre em tela cheia num Space**, e você navega entre
Spaces/apps com **Cmd+setas**, **Cmd+Tab** e **swipe de 3 dedos** — igual ao
macOS. Sem janelas flutuantes, sem bordas: o "desktop" é o app.

O shell visual (barra superior, launcher) fica com clientes layer-shell
externos e configuráveis (**Waybar** + **fuzzel**, já incluídos em `waybar/`).

## Atalhos e gestos

| Ação | Teclado | Trackpad |
|---|---|---|
| Próximo/anterior Space | `Cmd+←/→` ou `Ctrl+←/→` | swipe 3 dedos ←/→ (com deslize) |
| Mover app p/ Space vizinho | `Cmd+Shift+←/→` | — |
| Trocar de app no Space | `Cmd+Tab` / `Cmd+Shift+Tab` | — |
| Spotlight (launcher) | `Cmd+Space` | — |
| Terminal novo | `Cmd+Return` | — |
| Fechar app | `Cmd+Q` | — |
| Minimizar (p/ "Dock" = pilha) | `Cmd+M` | — |
| Mission Control (miniaturas) | `F3` (sem Fn chega como `XF86LaunchA`), `Ctrl+↑`, `Cmd+↑` | swipe 4 dedos ↑ |
| Sair do Ivy | menu ♠ da barra (`Sair do Ivy`), `Ctrl+Alt+Backspace` | — |
| Trocar de VT | `Ctrl+Alt+F1…F12` | — |
| Brilho / volume / mídia | `Fn+F1/F2`, `Fn+F10…F12`, play | — |

`Cmd+W` por padrão **não** fecha a janela (vai para o app fechar a aba,
como no macOS); ligue `behavior.close_on_cmd_w = true` no config se preferir.

A barra superior tem **autohide estilo fullscreen do macOS**: ela só
aparece quando o mouse encosta no topo da tela (`behavior.autohide_menu_bar`,
padrão `true`); fora isso, o app ocupa a tela inteira, na frente. O botão
♠ abre o menu do Ivy (terminal, Spotlight, Mission Control, fechar app,
sair, desligar/reiniciar) — as ações de compositor são enviadas por sinal
ao processo do Ivy (`SIGUSR1`/`SIGUSR2`/`SIGTERM`).

## Build

```sh
# Arch: deps já necessárias
sudo pacman -S rust git wayland wayland-protocols libinput seatd mesa \
  libdrm libglvnd egl-wayland libxkbcommon pixman foot fuzzel waybar \
  brightnessctl alsa-utils pkgconf \
  pipewire pipewire-pulse wireplumber   # áudio: wpctl + módulo pulseaudio da barra
systemctl --user enable --now pipewire pipewire-pulse wireplumber

cargo build --release
sudo install -m755 target/release/ivy /opt/ivy/ivy
sudo ln -sf /opt/ivy/ivy /usr/local/bin/ivy   # roda com `ivy` de qualquer usuário

mkdir -p ~/.config/ivy/waybar
cp config.example.toml ~/.config/ivy/config.toml
cp waybar/config.jsonc waybar/style.css waybar/menu.sh ~/.config/ivy/waybar/
chmod +x ~/.config/ivy/waybar/menu.sh
```

Configuração em `~/.config/ivy/config.toml`: layout (`us`/`intl` padrão p/
este MacBook), trackpad (tap-to-click, rolagem natural, clickfinger, DWT,
velocidade), animação/gesto dos Spaces, terminal/launcher/autostart.

## Rodar

Direto no TTY (requer libseat/logind ou seatd, e acesso a `/dev/dri` +
`/dev/input` — grupos `video`/`input`/`seat`):

```sh
sudo systemctl enable --now seatd   # se não usar logind
ivy                                  # --tty-udev é o padrão
```

Aninhado (dev, dentro de outra sessão gráfica — requer um compositor X11/Wayland hospedeiro):

```sh
ivy --winit
```

For starting a session with PipeWire audio and wallpaper (via `ivy-wallpaper` reading `IVY_WALLPAPER`), use `scripts/ivy-launch.sh`. All CLI arguments (including `ctl ...`, `--help`, and `--winit`) are forwarded directly to the `ivy` binary; `ctl` and help calls skip audio/wallpaper setup.

Spotlight (`Cmd+Space`) invokes `ivy-spotlight`, which supports `IVY_SPOTLIGHT=walker|vicinae|fuzzel` with automatic order **Walker (+ Elephant)** → **Vicinae** → **fuzzel**. Reference configs for Walker + Elephant + **Pamela** (the local AI command assistant, `scripts/ivy-ai.py`, configured via `~/.config/ivy/ai.json` for any OpenAI-compatible endpoint) live in `walker/config.toml`, `elephant/elephant.toml`, and `elephant/menus/ai.lua`: press `Enter` on **Ask Pamela** or type `@pamela <request>` / `$ <request>` to open `foot` immediately with live streamed reasoning (`thinking`), `Ctrl+C` abort, and explicit `[y/N]` confirmation before running any suggested command.

By default, Ivy starts directly on the desktop (empty `apps.autostart` in defaults; example configs start `ivy-wallpaper`, `ivy-spotlight --daemon`, and `waybar`). Open a terminal anytime with `Cmd+Return`, Spotlight, or the top bar menu.

## Arquitetura

Fork enxuto da arquitetura do **Anvil** (compositor-exemplo do Smithay),
sem X11/XWayland/tablet/SSD, com WM próprio em `src/shell/`:

- `src/state.rs` — protocolos Wayland (xdg-shell, layer-shell, data-device,
  presentation, fractional-scale, fifo, …) e estado global
- `src/shell/mod.rs` — **Spaces**: pilha MRU por Space, só o app focado
  mapeado (fullscreen); deslize animado entre Spaces; limpeza de Space vazio;
  Mission Control; minimizar
- `src/shell/xdg.rs` — todo toplevel novo entra fullscreen no Space ativo
- `src/input_handler.rs` — atalhos macOS, gestos do trackpad (swipe 3 dedos
  consumido pelo sistema com deslize ao vivo; pinch/hold vão p/ o app),
  pointer relativo/absoluto, layer exclusiva (fuzzel) com precedência
- `src/udev.rs` / `src/winit.rs` — backends TTY (DRM/KMS, GBM, dmabuf,
  libinput, VT-switch) e winit; ambos compartilham estado/input/render
- `src/render.rs` — Space + cursor + DnD + preview

Atalhos do sistema não são repassados ao app (o keypress é "suprimido" nos
dois sentidos press/release), exceto se o app usar
`keyboard_shortcuts_inhibit`.

## Roadmap

1. **XWayland** (feature `xwayland` no Cargo já preparada) p/ apps X11
   (Thunar, Chrome antigo, Steam…).
2. Protocolo `ext-workspace-v1` p/ a Waybar mostrar os Spaces (dots).
3. Barra própria/SF Symbols, App Switcher visual (Cmd+Tab com ícones),
   Mission Control com todos os Spaces e busca.
4. Multi-output completo (Spaces por monitor), telas externas.
5. Ícone do app no Dock/barra, Exposé por app (Cmd+↓).

## Troubleshooting (HD 4000)

- Tela preta no TTY: rode com `IVY_DISABLE_DIRECT_SCANOUT=1` uma vez p/
  isolar scanout direto; confira `journalctl` e `dmesg`.
- Sem permissão em `/dev/dri/card*`: `sudo usermod -aG video,input,seat $USER`
  e relogue.
- Trackpad sem gesto: confira se `libinput list-devices` mostra o
  "Apple Internal Trackpad" com `Gesture` e se o `seatd`/logind o entrega.
