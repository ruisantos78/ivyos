# AGENTS.md — Ivy (compositor Wayland estilo macOS)

Guia para agentes (e humanos) que vão mexer neste repo. Leia antes de codar.

## O que é

**Ivy** é um compositor Wayland em Rust sobre [Smithay](https://github.com/Smithay/smithay)
(0.7.1, crates.io), desenvolvido em uma CPU **Ivy Bridge** e focado para rodar
**direto no TTY** (KMS/DRM + libinput + libseat) em **MacBooks** (teclado/trackpad
Apple Internal, layout padrão **US-Intl**) com Arch Linux rolling.

Look & feel macOS, simplificado ao essencial:

- Todo app abre **fullscreen** num **Space** (desktop virtual).
- `Cmd+←/→` (e `Ctrl+←/→`) troca de Space; **swipe 3 dedos** idem, com deslize ao vivo.
- `Cmd+Tab` troca de app no Space; `Cmd+Space` = Spotlight (fuzzel);
  `Cmd+Q` fecha; `Cmd+M` minimiza; `F3`/`Ctrl+↑`/swipe 4 dedos ↑ = Mission Control.
- Barra superior e launcher são clientes layer-shell externos (Waybar/fuzzel
  em `waybar/`), não código Rust nosso (ainda).

## Estado atual — onde está tudo (LEIA PRIMEIRO)

Registrado em 2026-12-30 (sessão que fez as mudanças abaixo). Se o contexto
da conversa sumir, este trecho + o `README.md` são a memória do projeto.

- **Fonte**: este diretório, `/home/ruisantos/projects/ivy` (foi movido de
  `/root/projects/ivy`; não procure mais lá). Dono: usuário `ruisantos`.
- **Binário**: `/opt/ivy/ivy`, com symlink `/usr/local/bin/ivy` — roda com
  `ivy` puro, de qualquer usuário/sessão. Para atualizar após buildar:
  `cargo build --release && sudo install -m755 target/release/ivy /opt/ivy/ivy`.
- **Usuário da sessão**: `ruisantos` (uid 1001, grupo primário `root` +
  `wheel,video,input,seat,audio`). Não rodar sessão/dev como root mais.
  `sudo` via grupo `wheel` (senha do próprio usuário). Script de subida:
  `~/iniciar-ivy.sh` na home dele (sobe áudio do usuário + `exec ivy`).
- **Config por usuário**: `~/.config/ivy/config.toml` +
  `~/.config/ivy/waybar/{config.jsonc,style.css,menu.sh}` (cópias instaladas;
  ao mudar algo em `waybar/` no repo, recopiar e manter `menu.sh` executável).
- **Áudio do sistema**: stack **PipeWire** (`pipewire`, `pipewire-pulse`,
  `wireplumber`) instalada e habilitada como serviço de usuário; o antigo
  `pulseaudio` foi removido. Para usuário normal basta
  `systemctl --user enable --now pipewire pipewire-pulse wireplumber`.
  Só a sessão **root** precisa dos drop-ins que removem o `ConditionUser=!root`
  em `/root/.config/systemd/user/{pipewire,pipewire-pulse}.service.d/override.conf`.
- **Chrome**: `google-chrome` 159 do AUR instalado (`google-chrome-stable`);
  como root exige `--no-sandbox`, como `ruisantos` não. Wayland:
  `--ozone-platform=wayland`.

### Funcionalidades adicionadas nesta sessão

- **Menu da espada ♠** (`waybar/menu.sh`, botão `custom/apple` da Waybar):
  fuzzel `--dmenu --anchor top-left` com Terminal, Spotlight, Mission
  Control, Fechar aplicativo, **Sair do Ivy**, Desligar, Reiniciar.
  Ações de compositor são enviadas por **sinal** ao processo do Ivy —
  handlers em `state.rs` (`install_signal_handlers`, chamado no `main`),
  drenados todo frame pelos loops de `udev.rs`/`winit.rs` via
  `process_pending_signals()`: `SIGTERM`/`SIGINT` = sair limpo (não matar
  na hora), `SIGUSR1` = toggle Mission Control, `SIGUSR2` = fechar app focado.
- **Teclas de mídia**: F3 sem Fn chega como `XF86LaunchA` (confirmado no
  keymap `us/intl`: `<I128> → XF86LaunchA`) — mapeado (junto com
  `LaunchB`/`Launch1..4`) para Mission Control em `is_media_key`.
  Volume tem fallback `wpctl … || pactl …` (só `wpctl` quebrava sem PipeWire).
- **Autohide da barra (estilo fullscreen macOS)**: layers `Top` (Waybar)
  são desmapeadas enquanto o ponteiro está longe do topo — o app fica em
  tela cheia **na frente** — e remapeadas ao encostar na faixa superior.
  Lógica em `update_menu_bar_visibility_at()` (`src/shell/mod.rs`), chamada
  nos movimentos de pointer (`input_handler.rs`) e em `new_layer_surface`.
  Guardas: não esconde com popup aberto (menu da própria barra), grab ativo
  ou foco de teclado na layer. Zona morta de 8px anti-flicker. Config:
  `behavior.autohide_menu_bar` (padrão `true`); Waybar com `"exclusive": false`.
- **Pi (assistente de IA do Ivy, substitui a Pamela)** (`scripts/ivy-pi.py`,
  instalado em `~/.local/bin/ivy-pi`; `ivy-ai`/`pamela`/`pam` são shim/aliases):
  agente Arch Linux via **Pi CLI** (https://pi.dev/) com modelos da
  **freeai.com** (`auto/coding:free`) em `~/.pi/agent/models.json` (apiKey via
  `!command` que lê `~/.config/ivy/ai.json`, `chmod 600`, fora do git; nunca
  versionar chaves), ferramentas do **arch-mcp**
  (https://github.com/nihalxkumar/arch-mcp, `uvx --with 'mcp<2' arch-ops-server`
  em `~/.pi/agent/mcp.json` — o pin é necessário, o SDK 2.x quebra o servidor) e
  skill `ivy-arch-agent` (`pi/skills/` no repo → `~/.pi/agent/skills/`).
  `ivy-pi --setup` gera todos os configs (Pi CLI e Pi Roam); `--check` valida
  `pi`/`uvx`/arch-mcp (22 tools)/`pi-roam`. **Padrão do Spotlight (sem
  terminal)**: popup nativo **`ivy-pi-chat`** (`tools/ivy-pi-chat.c`, GTK3
  layer-shell Overlay + tema dark do Spotlight — popup sobre a tela atual,
  não Space, sem botões de janela; Esc fecha; `--window` abre como app
  normal em Space próprio p/ conversas longas), com o Pi só como engine via
  `pi --mode rpc` (bolhas + tool cards). **Ask Pamela** / `ivy-pi --chat`
  abre o chat já com o prompt enviado; no Spotlight fica **só** essa entrada
  (sem subtextos/exemplos/modelo visíveis ao usuário final — o chat também é
  só “Pamela” + composer “Ask Pamela…”, e aparece como app normal via
  `resources/pamela.desktop`). **Pi Roam** (https://pi.dev/roam, alpha,
  `pi-roam` :8799) e o TUI (`ivy-pi --terminal`) ficaram só por CLI
  (`--roam` abre a UI web com sign-in via owner link de
  `pi-roam login --link`, nunca logar o token). **Tray**: botão `π` verde
  na Waybar (`custom/pi`, click = popup, botão direito = janela normal) —
  a evolução “Siri do Ivy” da antiga Pamela; tray SNI de verdade (daemon
  appindicator) é o próximo passo. Integrada ao Walker/Elephant em
  `walker/config.toml` e `elephant/menus/ai.lua` — acionada via
  **Ask Pamela**, `@pamela <pedido>` ou `$ <pedido>`. Cuidado no Lua: função
  global `Terminal`
  colide com o campo bool do Elephant e derruba o daemon — usar `AskTerminal`.
  Overrides por env: `IVY_AI_URL`, `IVY_AI_API_KEY`, `IVY_AI_MODEL` (legados),
  `FREEAI_API_KEY`.
- **Skills do workspace (`.agents/skills/`)**: `.agents/skills/ivy-apps/SKILL.md`
  (build/instalação dos apps C/GTK3/layer-shell em `tools/`, scripts e
  `ivy ctl`) e `.agents/skills/ivy-pi/SKILL.md` (configuração, skills e testes
  do Pi; `.agents/skills/pamela/SKILL.md` ficou como ponteiro deprecated).

### Como foi testado (reproduzir se precisar)

Aninhado no Sway headless (`WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 sway`),
`ivy --winit` dentro, screenshots com `grim`, movimento de ponteiro via
`zwp_virtual_pointer_v1` (cliente C descartável em `/tmp/opencode/vptr`, modo
relativo com clamp funciona melhor que absoluto) e sinais
(`kill -USR1/-TERM $(pgrep -x ivy)`). Confirmados por screenshot+log:
autohide esconde/reaparece, Mission Control por sinal, saída limpa por SIGTERM.

## Mapa do código

| Arquivo | Papel |
|---|---|
| `src/main.rs` | CLI: `--tty-udev` (padrão), `--winit`, `--config PATH` |
| `src/lib.rs` | módulos + re-exports |
| `src/config.rs` | `~/.config/ivy/config.toml` (teclado, trackpad, spaces, apps, behavior) |
| `src/state.rs` | `IvyState<B>` + protocolos Smithay; baseado no Anvil, sem XWayland/tablet |
| `src/shell/mod.rs` | **WM**: Spaces (pilha MRU + foco explícito), transições, Mission Control, layer-shell, commit, **autohide da barra** |
| `src/shell/xdg.rs` | todo toplevel novo entra fullscreen no Space ativo; popups |
| `src/input_handler.rs` | atalhos macOS, gestos (swipe sistema vs pinch p/ app), pointer, teclado, teclas de mídia |
| `src/render.rs` | Space + cursor + DnD + preview (miniaturas) |
| `src/drawing.rs` / `src/cursor.rs` | cursor do sistema (xcursor/fallback) |
| `src/udev.rs` | backend TTY (DRM/KMS, GBM, dmabuf, libseat, VT switch) — adaptado do Anvil |
| `src/winit.rs` | backend winit (dev aninhado) |
| `scripts/ivy-pi.py` | **Pi**, agente Arch do Ivy (Pi CLI + FreeAI + arch-mcp + Pi Roam; instalado em `~/.local/bin/ivy-pi`; `scripts/ivy-ai.py` é shim deprecated; credencial em `~/.config/ivy/ai.json`) |
| `pi/` | Templates instalados por `ivy-pi --setup`: `AGENTS.md` global do Pi + skill `ivy-arch-agent` (gestão Arch via MCP) |
| `branding/` | identidade visual oficial (`ivy-os-brand-sheet.jpg`, `BRAND.md`: `#1B5E34`, `#D35400`, `#D3D8DC`, `#1E232A`) |

## Modelo de dados do WM (não quebrar)

- `IvyState.workspaces: Vec<Workspace>`; `active_workspace` é o Space atual.
- Cada `Workspace` tem `windows` (ordem MRU, último = mais recente) e
  `focused: Option<Window>` **explícito** (`None` = desktop vazio/minimizado,
  mesmo com apps abertos — é assim que `Cmd+M` com 1 app funciona).
- Só a janela focada do Space ativo fica mapeada no `Space<Window>` do
  Smithay (posição = loc do output, tamanho = tamanho do output, estado
  `Fullscreen`). Durante uma transição, origem+destino ficam mapeadas deslizando.
- `cleanup_workspaces()` (chamar nos loops dos backends): remove janelas
  mortas, corrige `focused`, remove Spaces vazios (exceto ativo, sempre ≥1).
- Foco de teclado/pointer é `WlSurface` direto (sem enum tipo Anvil).

## Convenções

- **Não** reintroduzir decoração flutuante/SSD/grabs de move-resize: o WM é
  fullscreen-only. Pedidos de move/resize/unfullscreen são ignorados de propósito.
- `Cmd` = `Super_L` (`modifiers.logo`). Atalho interceptado no press deve ser
  suprimido também no release (`suppressed_keys` em `keyboard_key_to_action`) —
  senão o app recebe key-release órfão.
- Gesto de swipe ≥ `config.spaces.gesture_fingers` (3) é **do sistema**:
  consumido, nunca forwarded ao cliente. Pinch/hold são sempre forwarded.
- Transição de gesto: durante o swipe, `Transition.from_progress == to_progress
  == p` manual; no fim, commit vira `p → 1`, cancel vira `p → 0`. O Space ativo
  **só muda no commit** — não antes.
- Respeitar `keyboard_shortcuts_inhibit`: se o app inibiu, atalhos vão p/ ele.
- Layer com `KeyboardInteractivity::Exclusive` (fuzzel) tem precedência no teclado.

## Build & teste

```sh
cargo check            # rápido
cargo build --release  # binário final (LTO thin)
./target/release/ivy --help
# instalar/atualizar o binário do sistema:
sudo install -m755 target/release/ivy /opt/ivy/ivy   # + symlink /usr/local/bin/ivy
```

Deps Arch: `rust wayland wayland-protocols libinput seatd mesa libdrm
libglvnd egl-wayland libxkbcommon pixman pkgconf` (+ `foot fuzzel waybar
brightnessctl playerctl` p/ uso real; áudio: `pipewire pipewire-pulse
wireplumber`). Sem `libseat`/`xwayland` como pacotes separados no Arch atual
(o `seatd` traz a lib; XWayland é fase 2).

### Cuidado ao testar `--tty-udev`

Rodar o backend TTY **toma a tela/VT da máquina**. Teste com timeout e fora
de sessão importante, ex.:

```sh
timeout -k 2 6s ./target/release/ivy --tty-udev   # deve subir, mapear o foot (autostart), sair limpo
```

Se `LibSeatSession` falhar (sem sessão logind/seatd), ele só loga e sai —
seguro. Para dev sem risco, use `--winit` dentro de outra sessão gráfica.

## Config

`config.example.toml` → copiar p/ `~/.config/ivy/config.toml`. Sem arquivo,
defaults (US-Intl, tap+natural scroll, foot/fuzzel de autostart `foot`).

## Roadmap (prioridade)

1. **XWayland** (feature `xwayland` já no `Cargo.toml`, código desligado):
   seguir o Anvil (`X11Wm`, `start_xwayland`) trocando `WindowElement`→`Window`.
2. `ext-workspace-v1` p/ Waybar mostrar os Spaces.
3. App-switcher visual (Cmd+Tab com ícones), Mission Control multi-Space.
4. Multi-output (Spaces por monitor).
5. Dock/barra próprios substituindo Waybar/fuzzel.

## Armadilhas conhecidas

- Smithay 0.7.1: `seat.add_keyboard(xkb_config, repeat_delay, repeat_rate)`
  (ordem delay→rate). `XkbConfig.options` é `Option<String>`.
- `smithay-drm-extras` sem feature `display-info` (evita dep C do
  libdisplay-info): make/model do output são hardcoded no `udev.rs`.
- HD 4000: se houver tela preta, testar `IVY_DISABLE_DIRECT_SCANOUT=1`.
- Arquivos copiados do Anvil têm `#[cfg(feature = "debug")]`/`"xwayland"`
  mortos/inativos — não assuma que estão ligados.

## Git & PR Workflow

- Create a separate branch from `master` for each distinct task (e.g. `feat/<slug>`, `fix/<slug>`).
- After verifying changes, automatically commit, push, and open a Pull Request targeting `master` on `https://git.rscs.pt/ruisantos/ivyos`.
- **Never merge a PR** until the user explicitly approves it.
- When calling the Gitea REST API (`https://git.rscs.pt/api/v1/repos/ruisantos/ivyos/pulls`), authenticate with the token from `origin` without ever printing it, and always set a custom `User-Agent` header (e.g. `ivy-git-cli/1.0`) to avoid Cloudflare HTTP 403 Error 1010.
- Never commit API keys or secrets (keep local credentials such as `~/.config/ivy/ai.json` outside git with `chmod 600` and verify `git diff --cached` before committing).

## Language Policy

This project documentation is primarily in **English**. Technical decisions, configuration options, and code comments use English to ensure clarity and consistency across contributors.

**Portuguese** is used only for:
- Chat conversations within the development team
- Personal notes or informal communication
- User support in Portuguese when requested

All new documentation, README updates, and configuration examples should be in English. Portuguese translations can be maintained separately if needed.
