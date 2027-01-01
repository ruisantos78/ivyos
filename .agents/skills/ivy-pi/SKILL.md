---
name: ivy-pi
description: Configure, extend, and troubleshoot Ivy Pi (scripts/ivy-pi.py) — Pi CLI + FreeAI models + arch-linux MCP + Pi Roam web UI, integrated with Walker/Elephant Spotlight. Replaces the old Pamela (ivy-ai) assistant.
---

# Ivy Pi (Arch agent for Ivy)

Pi replaced Pamela: instead of a one-shot JSON command suggester, Spotlight
launches the **Pi coding agent** with the full **arch-linux MCP** toolset.

## Architecture & File Map

| Repo file | Installed copy | Role |
| --- | --- | --- |
| `scripts/ivy-pi.py` | `~/.local/bin/ivy-pi` (aliases: `ivy-ai` shim, `pamela`, `pam`) | Launcher: `--setup` (writes all Pi/Roam config), `--chat` (default GUI), TUI/`--print`, `--roam`, `--dry-run`, `--check`, `--prompt-dmenu`, `--hex` |
| `tools/ivy-pi-chat.c` | `~/.local/bin/ivy-pi-chat` / `/opt/ivy/ivy-pi-chat` | Native dark messenger popup (layer-shell Overlay): spawns `pi --mode rpc`, renders bubbles/tool cards, composer (Enter send, Esc close) |
| `waybar/config.jsonc` + `style.css` | `~/.config/ivy/waybar/` | Tray button `custom/pi` (π): click = chat popup, right-click = Pi Roam |
| `scripts/ivy-ai.py` | `~/.local/bin/ivy-ai` | Deprecated shim forwarding to `ivy-pi.py`/`ivy-pi` |
| `pi/AGENTS.md` | `~/.pi/agent/AGENTS.md` (only if missing) | Pi global instructions (Arch-first, Ivy apps, confirm-before-destructive) |
| `pi/skills/ivy-arch-agent/SKILL.md` | `~/.pi/agent/skills/ivy-arch-agent/SKILL.md` | Arch-management skill (research → secure install → safe update) |
| `elephant/menus/ai.lua` | `~/.config/elephant/menus/ai.lua` | Elephant provider `menus:ai`: single clean entry **Ask Pamela** (`@pamela`, `$`; no subtexts/action hints for end users). Never name a Lua function `Terminal` — elephant reads a bool field of that name and panics; use `AskTerminal` |
| `resources/pamela.desktop` | `~/.local/share/applications/pamela.desktop` | Pamela appears as a normal app (Launchpad/Spotlight app grid), Exec=`ivy-pi-chat` |
| `walker/config.toml` | `~/.config/walker/config.toml` | Prefixes `@pi `/`@pamela `/`$`, actions `ask` (default) / `roam` |
| *(not in git)* | `~/.config/ivy/ai.json` | FreeAI base URL + API key (chmod 600) + model; read by everything |
| *(generated)* | `~/.pi/agent/models.json`, `~/.config/pi/server/default/models.json` | Pi/Roam `freeai` provider; `apiKey` is a `!command` reading `ai.json` (no secret duplicated) |
| *(generated)* | `~/.pi/agent/mcp.json`, `~/.config/pi/mcp.json` | `arch-linux` MCP server (`uvx --with mcp<2 arch-ops-server`, direct) |
| *(generated)* | `~/.pi/agent/settings.json` | `defaultProvider/model`, `defaultTools=+codemode` (only fills missing keys) |

External pieces (not vendored): Pi CLI `pi` (https://pi.dev/, Node ≥ 22.19),
Pi Roam `pi-roam` (https://pi.dev/roam, alpha, web UI on port 8799), arch-mcp
via `uvx` (needs `uv`), models from https://www.freeai.com/.

## Key facts

- **Spotlight flow (graphical popup, no terminal)**: `$ Instalar o gimp` →
  elephant `Ask` → `ivy-pi --chat --hex …` → `ivy-pi-chat` (UI name:
  **Pamela**, no window buttons) pops up over the current screen (GTK3
  layer-shell Overlay, dark Spotlight theme, Esc closes) with the prompt
  pre-sent. `--chat-window` / `ivy-pi-chat --window` opens it as a normal
  app window for long conversations. Inside, Pi (RPC engine) uses the
  `ivy-arch-agent` skill + arch-linux MCP tools, rendered as tool cards;
  the skill instructs it to confirm before destructive actions.
- **Pi Roam (secondary)**: `ivy-pi --roam [prompt]` opens the Roam web UI
  (`chrome --app`, fresh `pi-roam login --link` owner sign-in via CDP
  drive to `?app=pi.coding.app`, prompt typed+sent or clipboard fallback).
  Roam has no prompt URL param; its alpha UI/sign-in races make it the
  fallback, not the default. On Linux Roam is web-only (no desktop app).
- **Tray**: Waybar `custom/pi` (green π in the tray area) opens the chat;
  right-click opens Roam. A proper SNI tray daemon (libayatana-appindicator,
  already in the installer packages) is the next step toward a persistent
  "Siri of Ivy" presence — Pamela's evolution.
- **arch-mcp pin**: plain `uvx arch-ops-server` currently crashes
  (`Server.list_resources` removed in mcp SDK 2.x). The generated config
  uses `uvx --with 'mcp<2' arch-ops-server`. Drop the pin when upstream
  fixes their dependency. Verify: `pi mcp list` → `arch-linux: connected, 22 tools`.
- **FreeAI**: base `https://www.freeai.com/api/v1`, default model
  `auto/coding:free`. `ai.json` keys read: `base_url`/`baseURL`/`url`,
  `api_key`/`apiKey`, `model`. Env overrides: `FREEAI_API_KEY`,
  `IVY_AI_API_KEY`, `IVY_AI_URL`, `IVY_AI_MODEL` (legacy `IVY_LEMONADE_*` too).
- **Settings UI**: ivy-settings pane "Pamela AI" edits `ai.json` (0600,
  preserving unknown keys); **Apply to Pi (--setup)** regenerates the
  Pi/Roam configs from it and **Test Pamela (--check)** verifies pi,
  ivy-pi-chat, uvx and arch-mcp (22 tools) — both async with output in-pane.

## Setup & Verification

```sh
# ./install (curl|bash) does all of this automatically: pacman gets
# wl-clipboard + nodejs/npm/uv, then pi + pi-roam via npm into ~/.local,
# then `ivy-pi --setup` after the configs (step 8; --skip-pi to opt out).
curl -fsSL https://pi.dev/install.sh | sh        # or npm i -g --ignore-scripts @earendil-works/pi-coding-agent
sudo pacman -S uv wl-clipboard                   # uvx for arch-mcp; wl-copy for the Roam prompt
curl -fsSL https://pi.dev/roam/install.sh | sh   # optional Pi Roam
make install-user                                # ivy-pi + shim + aliases + pi/ assets + settings
ivy-pi --setup                                   # writes Pi + Roam configs, prints --check
ivy-pi --check                                   # pi / uvx / pi mcp list / pi-roam
python3 -m py_compile scripts/ivy-pi.py scripts/ivy-ai.py
luac -p elephant/menus/ai.lua
python3 -c 'import tomllib; tomllib.load(open("walker/config.toml","rb"))'
ivy-pi --dry-run "Instalar o gimp"
pi -nt --print "Responda apenas a palavra: ok"   # FreeAI smoke test (uses ai.json key)
pi mcp list                                      # arch-linux: connected, 22 tools
pi-roam status                                   # running, port 8799
```

After changing elephant/walker files, restart the daemon to drop the cache:
`pkill -x elephant; ivy-spotlight --daemon`, then verify with
`elephant query "menus:ai;;10;false"` (expect the single "Ask Pamela" entry).

## Troubleshooting

- **`arch-linux: failed` in `pi mcp list`** → run
  `printf '%s\n' '{"jsonrpc":"2.0","id":1,"method":"tools/list"}' | uvx --with 'mcp<2' arch-ops-server`
  and read stderr; usually the mcp pin or missing `uv`.
- **FreeAI auth error from Pi** → the `!command` in models.json must print
  the `ai.json` key: test its length only (never print the key itself).
  Check `~/.config/ivy/ai.json` in Settings → Pi AI.
- **Model duplicated in models.json** → `build_models()` dedupes by id;
  re-run `ivy-pi --setup`.
- **Roam unreachable** → `pi-roam status` (port/PID), `ivy-pi --roam`
  (starts it), log in `~/.local/share/pi/pis/default/logs/server.log`
  (see `pi-roam paths`). First run prints an owner sign-in link — never
  commit or share it.
- **Old "Ask Pamela" still in Spotlight** → elephant daemon cache; restart
  it (above) and confirm `elephant listproviders` shows `menus:ai`.
