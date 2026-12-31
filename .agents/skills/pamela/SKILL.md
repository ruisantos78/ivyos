---
name: pamela
description: Configure, extend, and troubleshoot Pamela (scripts/ivy-ai.py), Ivy's local AI command assistant integrated with Walker/Elephant and Ivy app skills.
---

# Pamela (Ivy AI Command Assistant)

Guide for configuring, extending, installing, and testing **Pamela** (`scripts/ivy-ai.py`).

## Architecture & File Map

| Repo file | Installed copy | Role |
| --- | --- | --- |
| `scripts/ivy-ai.py` | `~/.local/bin/ivy-ai` | CLI & terminal UI querying any OpenAI-compatible chat completions endpoint |
| `elephant/menus/ai.lua` | `~/.config/elephant/menus/ai.lua` | Elephant menu provider (`Ask Pamela`, `@pamela`, `$`) |
| `walker/config.toml` | `~/.config/walker/config.toml` | Walker placeholders, `@pamela ` and `$` prefixes, action bindings |
| *(not in git)* | `~/.config/ivy/ai.json` | Endpoint URL, API key (`chmod 600`), and default model |
| *(optional, not in git)* | `~/.config/ivy/skills/*.md` | User drop-in skill files appended to Pamela's system prompt |

## Configuration & Secrets

`~/.config/ivy/ai.json` (must remain `chmod 600`, never committed to git or printed in logs/replies):

```json
{
  "base_url": "https://example.com/api/v1",
  "api_key": "<secret>",
  "model": "<model-id>"
}
```

Precedence in `load_config()`:
1. `base_url`: `IVY_AI_URL` → `IVY_LEMONADE_URL` (legacy) → `ai.json` (`base_url` / `baseURL`) → `DEFAULT_URL`
2. `api_key`: `IVY_AI_API_KEY` → `ai.json` (`api_key` / `apiKey`) → `""`
3. `model`: `IVY_AI_MODEL` → `IVY_LEMONADE_MODEL` (legacy) → `ai.json` (`model`) → `DEFAULT_MODEL`

Request helpers:
- `chat_completions_url(base_url)` avoids double `/api/v1` (appends `/chat/completions` when ending in `/v1`, otherwise `/api/v1/chat/completions`, or keeps URL unchanged if it already ends in `/chat/completions`).
- `build_headers(api_key, stream)` sets `Content-Type`, `User-Agent: ivy-ai/1.0`, `Accept`, and `Authorization: Bearer <api_key>` when configured.
- `detect_model(base_url, configured_model)` returns the configured model directly unless empty or `"auto"`.

## Pamela's Ivy Skills

Pamela's system prompt is built dynamically by `build_system_prompt()` from:

1. **Built-in `IVY_SKILLS`** in `scripts/ivy-ai.py`:
   - `ivy-wallpaper <image_path>`
   - `ivy-network-menu --wifi` / `ivy-network-menu --bluetooth`
   - `ivy-control-center`
   - `ivy-launchpad`
   - `ivy-app-menu`
   - `ivy-spotlight`
   - `ivy ctl <cmd>` (`toggle-overview`, `window minimize`, `window close`, `window toggle-fullscreen`, `quit`)
2. **Optional drop-in skills** in `~/.config/ivy/skills/*.md` (sorted by filename; unreadable files skipped silently).

When adding a new Ivy app or `ivy ctl` action:
- Add its concise one-line spec to `IVY_SKILLS` in `scripts/ivy-ai.py` (detached GUI commands use `setsid -f <cmd> >/dev/null 2>&1`).
- Keep the strict JSON output requirement intact: `{"command": "...", "explanation": "..."}`.

## Sync & Verification Workflow

After editing any Pamela files:

```sh
install -m755 scripts/ivy-ai.py ~/.local/bin/ivy-ai
install -m644 elephant/menus/ai.lua ~/.config/elephant/menus/ai.lua
install -m644 walker/config.toml ~/.config/walker/config.toml

python3 -m py_compile scripts/ivy-ai.py
luac -p elephant/menus/ai.lua
python3 -c 'import tomllib; tomllib.load(open("walker/config.toml","rb"))'

~/.local/bin/ivy-ai --dry-run "open bluetooth menu"
~/.local/bin/ivy-ai --dry-run "toggle mission control"
~/.local/bin/ivy-ai --dry-run "install vlc"
```

Always check that no API key or secret appears in `git diff` before committing.

## Troubleshooting

- **HTTP 403**: Check `User-Agent` header and API key permissions in `~/.config/ivy/ai.json`.
- **HTTP 404**: Check `base_url` (should typically end in `/v1` or `/api/v1`) and verify `chat_completions_url()`.
- **Model ignored / unexpected output**: Ensure the model ID is valid on the configured endpoint and check `parse_assistant_reply()` if the model emits `<think>` blocks or markdown fences.
- **Walker/Elephant stale menu**: Restart `elephant` / `walker --gapplication-service` or re-run `ivy-spotlight --daemon`.
- **"Ask Pamela" missing from Spotlight**: Elephant loads no Lua menus without the separate `elephant-menus` provider package (not bundled with the elephant core). Check with `elephant listproviders` — it must list `menus:ai`; if it only shows `desktopapplications`, install `elephant-menus` from the AUR and restart the elephant daemon (`pkill -x elephant; ivy-spotlight --daemon`). Verify with `elephant query "menus:ai;;10;false"`.
