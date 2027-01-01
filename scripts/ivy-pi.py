#!/usr/bin/env python3
"""Ivy Pi — Arch Linux agent assistant for Ivy (Walker/Elephant Spotlight).

Replaces the old Pamela one-shot command suggester (`ivy-ai.py`, kept as a
compatibility shim) with the Pi coding agent (https://pi.dev/):

- Engine: Pi CLI (`pi`), interactive TUI by default, models from
  https://www.freeai.com/ configured in ~/.pi/agent/models.json.
- System management: the Arch Linux MCP server
  (https://github.com/nihalxkumar/arch-mcp, run via `uvx arch-ops-server`)
  registered in ~/.pi/agent/mcp.json, plus the `ivy-arch-agent` Pi skill.
- Messenger-style UI (default from Spotlight): Pi Roam
  (https://pi.dev/roam), a local web server (`pi-roam`, port 8799) opened
  as a graphical app window (`chrome --app=…`, no terminal). Roam has no
  URL param to prefill a prompt (verified in its page code: only
  app/view/from/state), so the Spotlight prompt is copied to the clipboard
  to paste into the Roam composer. `--terminal` keeps the Pi TUI in foot
  as a fallback.

Credentials stay in ~/.config/ivy/ai.json (mode 0600, written by
ivy-settings); models.json only references them via a `!command` lookup,
so no secret is ever duplicated or committed.
"""

import json
import os
import re
import shutil
import subprocess
import sys
import time

DEFAULT_BASE_URL = "https://www.freeai.com/api/v1"
DEFAULT_MODEL = "auto/coding:free"
PROVIDER_ID = "freeai"
MCP_SERVER_NAME = "arch-linux"
ROAM_DEFAULT_PORT = 8799

CONFIG_HOME = os.environ.get("XDG_CONFIG_HOME") or os.path.expanduser("~/.config")
AI_CONFIG_PATH = os.path.join(CONFIG_HOME, "ivy", "ai.json")
IVY_SKILLS_DIR = os.path.join(CONFIG_HOME, "ivy", "skills")
PI_AGENT_DIR = os.environ.get("PI_CODING_AGENT_DIR") or os.path.expanduser("~/.pi/agent")
ROAM_SERVER_DIR = os.path.join(CONFIG_HOME, "pi", "server", "default")
ROAM_MACHINE_MCP_PATH = os.path.join(CONFIG_HOME, "pi", "mcp.json")

FALLBACK_AGENTS_MD = """\
# Ivy Pi — Arch Linux agent
You are Pi, managing this Arch Linux system for Ivy OS (macOS-style Wayland desktop).
- For package/system tasks prefer the `arch-linux` MCP tools (search_archwiki,
  get_official_package_info, search_aur, install_package_secure,
  check_updates_dry_run, ...) following the `ivy-arch-agent` skill.
- Never install AUR packages without the MCP security audit; confirm with the
  user before installs, removals, updates, or anything destructive.
- Ivy apps: ivy-wallpaper, ivy-network-menu (--wifi/--bluetooth),
  ivy-control-center, ivy-launchpad, ivy-app-menu, ivy-spotlight, ivy-settings
  (run detached with `setsid -f <cmd> >/dev/null 2>&1`), and
  `ivy ctl toggle-overview|window minimize|window close|window toggle-fullscreen|reload-config|quit`.
- Extra user instructions may live in ~/.config/ivy/skills/*.md — read them when relevant.
- Reply in the user's language.
"""

FALLBACK_SKILL_MD = """\
---
name: ivy-arch-agent
description: Manage this Arch Linux system (packages, updates, AUR audits, Wiki lookup, diagnostics) via the arch-linux MCP server, and control Ivy OS apps. Use for install/remove/update/troubleshoot requests.
---
# Ivy Arch agent
- Research first: `search_archwiki`, `get_official_package_info`, `search_aur`.
- Install with `install_package_secure` (official repos first, AUR PKGBUILD audit).
- Updates: `check_updates_dry_run` + critical news before applying anything.
- Confirm before destructive actions. Never suggest `pacman -Rdd` unprompted.
"""


def load_ai_config() -> dict:
    """Read ~/.config/ivy/ai.json (never log/print the API key)."""
    data: dict = {}
    try:
        with open(AI_CONFIG_PATH, "r", encoding="utf-8") as fh:
            loaded = json.load(fh)
        if isinstance(loaded, dict):
            data = loaded
    except (OSError, json.JSONDecodeError):
        pass
    base_url = (
        os.environ.get("IVY_AI_URL")
        or os.environ.get("IVY_LEMONADE_URL")
        or data.get("base_url")
        or data.get("baseURL")
        or data.get("url")
        or DEFAULT_BASE_URL
    ).strip().rstrip("/")
    model = (
        os.environ.get("IVY_AI_MODEL")
        or os.environ.get("IVY_LEMONADE_MODEL")
        or data.get("model")
        or DEFAULT_MODEL
    ).strip()
    has_key = bool(
        os.environ.get("FREEAI_API_KEY")
        or os.environ.get("IVY_AI_API_KEY")
        or data.get("api_key")
        or data.get("apiKey")
    )
    return {"base_url": base_url, "model": model, "has_key": has_key}


def api_key_command() -> str:
    """Pi `!command` resolving the FreeAI key at request time (no secret on disk)."""
    snippet = (
        "import json,os;"
        'print(os.environ.get("FREEAI_API_KEY") or os.environ.get("IVY_AI_API_KEY") or '
        'json.load(open(os.path.expanduser("~/.config/ivy/ai.json"))).get("api_key",""))'
    )
    return f"!python3 -c '{snippet}'"


def read_json(path: str) -> dict:
    try:
        with open(path, "r", encoding="utf-8") as fh:
            data = json.load(fh)
        return data if isinstance(data, dict) else {}
    except (OSError, json.JSONDecodeError):
        return {}


def write_json(path: str, data: dict, mode: int = 0o644) -> None:
    os.makedirs(os.path.dirname(path), exist_ok=True)
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as fh:
        json.dump(data, fh, indent=2)
        fh.write("\n")
    os.chmod(tmp, mode)
    os.replace(tmp, path)


def merge_json(path: str, updates: dict, mode: int = 0o644) -> dict:
    data = read_json(path)
    data.update(updates)
    write_json(path, data, mode)
    return data


def pi_assets_dir() -> str | None:
    script_dir = os.path.dirname(os.path.realpath(__file__))
    candidates = [
        os.path.join(script_dir, "..", "pi"),  # repo layout: scripts/ + pi/
        os.path.expanduser("~/.local/share/ivy/pi"),
        "/opt/ivy/pi",
        "/usr/share/ivy/pi",
    ]
    for cand in candidates:
        if os.path.isfile(os.path.join(cand, "skills", "ivy-arch-agent", "SKILL.md")):
            return os.path.normpath(cand)
    return None


def write_text_if_missing(path: str, content: str) -> bool:
    if os.path.exists(path):
        return False
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as fh:
        fh.write(content)
    return True


def build_models(ai: dict) -> dict:
    return {
        "providers": {
            PROVIDER_ID: {
                "baseUrl": ai["base_url"],
                "api": "openai-completions",
                "apiKey": api_key_command(),
                "authHeader": True,
                "compat": {"supportsDeveloperRole": False},
                "models": list(
                    {
                        m["id"]: m
                        for m in (
                            {"id": ai["model"], "name": f"FreeAI {ai['model']}"},
                            {"id": DEFAULT_MODEL, "name": "FreeAI auto/coding (free)"},
                        )
                    }.values()
                ),
            }
        }
    }


def build_mcp() -> dict:
    uvx = shutil.which("uvx") or "uvx"
    return {
        "mcpServers": {
            MCP_SERVER_NAME: {
                "command": uvx,
                # arch-ops-server currently breaks on mcp SDK 2.x
                # (Server.list_resources removed); pin the 1.x series.
                "args": ["--with", "mcp<2", "arch-ops-server"],
                "exposure": "direct",
            }
        }
    }


def run_setup(ai: dict | None = None, quiet: bool = False) -> list[str]:
    """Write Pi (and Pi Roam) config: FreeAI provider + arch-mcp + skill."""
    ai = ai or load_ai_config()
    written: list[str] = []

    models = build_models(ai)
    merge_json(os.path.join(PI_AGENT_DIR, "models.json"), models, mode=0o600)
    written.append(os.path.join(PI_AGENT_DIR, "models.json"))
    merge_json(os.path.join(ROAM_SERVER_DIR, "models.json"), models, mode=0o600)
    written.append(os.path.join(ROAM_SERVER_DIR, "models.json"))

    mcp = build_mcp()
    for path in (os.path.join(PI_AGENT_DIR, "mcp.json"), ROAM_MACHINE_MCP_PATH):
        data = read_json(path)
        servers = data.get("mcpServers") if isinstance(data.get("mcpServers"), dict) else {}
        servers.update(mcp["mcpServers"])
        data["mcpServers"] = servers
        write_json(path, data)
        written.append(path)

    settings_path = os.path.join(PI_AGENT_DIR, "settings.json")
    settings = read_json(settings_path)
    changed = False
    for key, value in (
        ("defaultProvider", PROVIDER_ID),
        ("defaultModel", ai["model"]),
        ("defaultTools", "+codemode"),
    ):
        if key not in settings:
            settings[key] = value
            changed = True
    if changed or not os.path.exists(settings_path):
        write_json(settings_path, settings)
        written.append(settings_path)

    assets = pi_assets_dir()
    skill_src = (
        os.path.join(assets, "skills", "ivy-arch-agent", "SKILL.md") if assets else None
    )
    skill_dst = os.path.join(PI_AGENT_DIR, "skills", "ivy-arch-agent", "SKILL.md")
    os.makedirs(os.path.dirname(skill_dst), exist_ok=True)
    if skill_src and os.path.isfile(skill_src):
        with open(skill_src, "r", encoding="utf-8") as fh:
            content = fh.read()
    else:
        content = FALLBACK_SKILL_MD
    with open(skill_dst, "w", encoding="utf-8") as fh:
        fh.write(content)
    written.append(skill_dst)

    agents_src = os.path.join(assets, "AGENTS.md") if assets else None
    agents_default = FALLBACK_AGENTS_MD
    if agents_src and os.path.isfile(agents_src):
        with open(agents_src, "r", encoding="utf-8") as fh:
            agents_default = fh.read()
    agents_dst = os.path.join(PI_AGENT_DIR, "AGENTS.md")
    if write_text_if_missing(agents_dst, agents_default):
        written.append(agents_dst)

    if not quiet:
        for path in written:
            print(f"wrote {path}")
    return written


def ensure_setup(ai: dict) -> None:
    needed = [
        os.path.join(PI_AGENT_DIR, "models.json"),
        os.path.join(PI_AGENT_DIR, "mcp.json"),
        os.path.join(PI_AGENT_DIR, "skills", "ivy-arch-agent", "SKILL.md"),
    ]
    if not all(os.path.isfile(p) for p in needed):
        run_setup(ai, quiet=True)


def find_binary(name: str) -> str | None:
    found = shutil.which(name)
    if found:
        return found
    local = os.path.expanduser(f"~/.local/bin/{name}")
    return local if os.path.isfile(local) and os.access(local, os.X_OK) else None


def roam_url(pi_roam: str) -> str:
    port = ROAM_DEFAULT_PORT
    try:
        res = subprocess.run(
            [pi_roam, "status"], capture_output=True, text=True, timeout=10
        )
        match = re.search(r"\bport[:\s]+(\d{2,5})\b", res.stdout + res.stderr)
        if match:
            port = int(match.group(1))
    except Exception:
        pass
    return f"http://localhost:{port}/"


def notify(title: str, body: str) -> None:
    if shutil.which("notify-send"):
        try:
            subprocess.Popen(
                ["notify-send", title, body],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                start_new_session=True,
            )
        except Exception:
            pass


def copy_prompt(prompt: str) -> bool:
    """Best-effort clipboard copy; falls back to a cache file the user can read."""
    for cmd in (["wl-copy"], ["xclip", "-selection", "clipboard"], ["xsel", "--clipboard", "--input"]):
        if shutil.which(cmd[0]):
            try:
                subprocess.run(cmd, input=prompt, text=True, timeout=5, check=False)
                return True
            except Exception:
                pass
    try:
        cache = os.path.join(
            os.environ.get("XDG_CACHE_HOME") or os.path.expanduser("~/.cache"),
            "ivy-pi", "roam-prompt.txt",
        )
        os.makedirs(os.path.dirname(cache), exist_ok=True)
        with open(cache, "w", encoding="utf-8") as fh:
            fh.write(prompt)
    except OSError:
        pass
    return False


def capture_owner_link(pi_roam: str) -> str | None:
    """Fresh one-time owner sign-in link from `pi-roam login --link` (starts server if needed)."""
    try:
        res = subprocess.run(
            [pi_roam, "login", "--link"], capture_output=True, text=True, timeout=60
        )
        match = re.search(r"https?://[^\s\"']*sign-in/owner[^\s\"']*", res.stdout + res.stderr)
        if match:
            return match.group(0)
    except Exception:
        pass
    return None


def launch_roam_gui(url: str) -> None:
    """Open Roam as a frameless app window (like the pi.dev/roam screenshot), no terminal."""
    override = os.environ.get("IVY_PI_BROWSER", "").strip()
    candidates: list[list[str]] = []
    if override:
        candidates.append([override, url])
    for name in ("google-chrome-stable", "google-chrome", "chromium", "chromium-browser"):
        found = find_binary(name)
        if found:
            candidates.append([found, f"--app={url}"])
    if shutil.which("xdg-open"):
        candidates.append([shutil.which("xdg-open"), url])
    for cmd in candidates:
        try:
            subprocess.Popen(
                cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                start_new_session=True,
            )
            return
        except Exception:
            continue


def open_roam(prompt: str) -> int:
    """Open the Pi Roam graphical messenger UI (web app window), prompt on the clipboard."""
    pi_roam = find_binary("pi-roam")
    terminal = os.environ.get("IVY_TERMINAL", "foot").strip() or "foot"
    if not pi_roam:
        hint = (
            "Pi Roam is not installed. Install it with:\n"
            "  curl -fsSL https://pi.dev/roam/install.sh | sh\n"
            "then run: ivy-pi --roam"
        )
        notify("Pi Roam não instalado", "curl -fsSL https://pi.dev/roam/install.sh | sh")
        if sys.stdin.isatty() and sys.stdout.isatty():
            print(hint)
            return 1
        subprocess.run(
            [terminal, "-e", "sh", "-c", f"printf '%s\\n' '{hint}'; exec sh"]
        )
        return 1

    # Fresh owner link signs the browser in even on first run; Roam has no
    # URL param to prefill a prompt, so the prompt goes to the clipboard.
    url = capture_owner_link(pi_roam) or roam_url(pi_roam)
    copied = copy_prompt(prompt) if prompt else False
    launch_roam_gui(url)
    print(f"Pi Roam: {roam_url(pi_roam)}")
    if prompt:
        where = "clipboard" if copied else "~/.cache/ivy-pi/roam-prompt.txt (instale wl-clipboard p/ copiar)"
        print(f"Prompt ({where}): {prompt}")
        notify(
            "Pi Roam aberto",
            f"Cole o pedido (Ctrl+V) no composer e envie: {prompt}",
        )
    return 0


def pi_command(pi_bin: str, prompt: str, mode_print: bool) -> list[str]:
    cmd = [pi_bin]
    if mode_print:
        cmd.append("--print")
    if prompt:
        cmd.append(prompt)
    return cmd


def spawn_terminal(pi_bin: str, prompt: str) -> int:
    terminal = os.environ.get("IVY_TERMINAL", "foot").strip() or "foot"
    os.chdir(os.path.expanduser("~"))
    argv = [terminal, "-e"] + pi_command(pi_bin, prompt, mode_print=False)
    os.execvp(argv[0], argv)
    return 0


def prompt_via_dmenu() -> str:
    time.sleep(0.15)
    candidates = []
    if shutil.which("walker"):
        candidates.append(
            ["walker", "--dmenu", "--inputonly", "-p", "Ask Pi (e.g. instalar o gimp)..."]
        )
    if shutil.which("fuzzel"):
        candidates.append(["fuzzel", "--dmenu", "--lines", "0", "--prompt", "Pi: "])
    for cmd in candidates:
        try:
            res = subprocess.run(cmd, capture_output=True, text=True)
            return res.stdout.strip() if res.returncode == 0 else ""
        except Exception:
            continue
    return ""


def clean_prompt(prompt: str) -> str:
    prompt = prompt.strip()
    for prefix in ("@pamela", "@pi", "pamela", "$"):
        if prompt.lower().startswith(prefix):
            rest = prompt[len(prefix) :]
            if rest == "" or rest[0].isspace():
                return rest.strip()
    return prompt


def print_dry_run(ai: dict, prompt: str) -> int:
    pi_bin = find_binary("pi") or "pi (not found)"
    roam_bin = find_binary("pi-roam") or "pi-roam (not found)"
    uvx_bin = find_binary("uvx") or "uvx (not found — sudo pacman -S uv)"
    print("Ivy Pi dry-run (nothing executed)")
    print(f"provider: {PROVIDER_ID} (FreeAI)")
    print(f"model: {ai['model']}")
    print(f"base_url: {ai['base_url']}")
    print(f"api_key: {'set in ~/.config/ivy/ai.json' if ai['has_key'] else 'MISSING — set it in ivy-settings > Pi AI'}")
    print(f"pi: {pi_bin}")
    print(f"pi-roam: {roam_bin}")
    print(f"arch-mcp ({MCP_SERVER_NAME}): uvx arch-ops-server [{uvx_bin}]")
    print(f"pi config: {PI_AGENT_DIR}/{{models.json,mcp.json,settings.json,AGENTS.md,skills/ivy-arch-agent/}}")
    print(f"roam config: {ROAM_SERVER_DIR}/models.json, {ROAM_MACHINE_MCP_PATH}")
    if prompt:
        print(f"prompt: {prompt}")
        _pi = find_binary("pi") or "pi"
        print(f"spotlight (default): Pi Roam graphical window, prompt to clipboard")
        print(f"terminal command (--terminal): foot -e {' '.join(pi_command(_pi, prompt, False))}")
        print(f"print command: {' '.join(pi_command(_pi, prompt, True))}")
        print(f"roam: {roam_url(find_binary('pi-roam')) if find_binary('pi-roam') else 'not installed'}")
    return 0


def print_check(ai: dict) -> int:
    failures = 0
    for name, hint in (
        ("pi", "curl -fsSL https://pi.dev/install.sh | sh  (or npm i -g --ignore-scripts @earendil-works/pi-coding-agent)"),
        ("uvx", "sudo pacman -S uv"),
        ("pi-roam", "curl -fsSL https://pi.dev/roam/install.sh | sh  (optional, web UI)"),
    ):
        found = find_binary(name)
        print(f"{name}: {found or 'NOT FOUND'}")
        if not found:
            print(f"  install: {hint}")
            if name != "pi-roam":
                failures += 1
    if find_binary("pi"):
        try:
            res = subprocess.run(
                [find_binary("pi"), "mcp", "list"],
                capture_output=True, text=True, timeout=30,
            )
            out = (res.stdout + res.stderr).strip()
            print(f"pi mcp list: {out.splitlines()[0] if out else '(no output)'}")
        except Exception as err:
            print(f"pi mcp list: error: {err}")
    print(f"model: {ai['model']} @ {ai['base_url']} (key {'set' if ai['has_key'] else 'missing'})")
    return 1 if failures else 0


def parse_args(argv: list[str]) -> dict:
    opts = {
        "dry_run": False, "in_terminal": False, "prompt_dmenu": False,
        "hex_mode": False, "setup": False, "roam": False, "print": False,
        "check": False, "terminal": False, "parts": [],
    }
    i = 0
    while i < len(argv):
        arg = argv[i]
        if arg == "--dry-run":
            opts["dry_run"] = True
        elif arg == "--in-terminal":
            opts["in_terminal"] = True
        elif arg == "--prompt-dmenu":
            opts["prompt_dmenu"] = True
        elif arg == "--setup":
            opts["setup"] = True
        elif arg == "--roam":
            opts["roam"] = True
        elif arg in ("-p", "--print"):
            opts["print"] = True
        elif arg == "--check":
            opts["check"] = True
        elif arg == "--terminal":
            opts["terminal"] = True
        elif arg == "--hex":
            opts["hex_mode"] = True
            if i + 1 >= len(argv):
                raise SystemExit("ivy-pi: --hex requires an argument")
            i += 1
            opts["parts"].append(argv[i])
        elif arg in ("-h", "--help"):
            print(__doc__)
            print("usage: ivy-pi [--setup|--check|--roam|--terminal|--print|-p] [--dry-run] [prompt...]")
            raise SystemExit(0)
        else:
            opts["parts"].append(arg)
        i += 1
    if opts["hex_mode"]:
        raw = "".join(opts["parts"]).strip()
        prompt = bytes.fromhex(raw).decode("utf-8", errors="replace").strip() if raw else ""
    else:
        prompt = " ".join(opts["parts"]).strip()
    opts["prompt"] = clean_prompt(prompt)
    return opts


def main() -> int:
    opts = parse_args(sys.argv[1:])
    prompt = opts["prompt"]
    ai = load_ai_config()

    if opts["setup"]:
        run_setup(ai)
        print_check(ai)
        return 0
    if opts["check"]:
        return print_check(ai)
    if opts["dry_run"]:
        return print_dry_run(ai, prompt)

    interactive_tty = sys.stdin.isatty() and sys.stdout.isatty()
    if not prompt and not opts["in_terminal"]:
        if opts["prompt_dmenu"] or not interactive_tty:
            prompt = prompt_via_dmenu()
        else:
            try:
                prompt = input("Ask Pi: ").strip()
            except (EOFError, KeyboardInterrupt):
                return 0
        prompt = clean_prompt(prompt)
    if not prompt and not opts["roam"]:
        return 0

    if opts["roam"]:
        return open_roam(prompt)

    ensure_setup(ai)
    pi_bin = find_binary("pi")
    if not pi_bin:
        hint = (
            "Pi is not installed. Install with:\n"
            "  curl -fsSL https://pi.dev/install.sh | sh\n"
            "or: npm install -g --ignore-scripts @earendil-works/pi-coding-agent\n"
            "For Arch management also: sudo pacman -S uv"
        )
        if interactive_tty or opts["in_terminal"]:
            print(hint, file=sys.stderr)
            return 1
        terminal = os.environ.get("IVY_TERMINAL", "foot").strip() or "foot"
        subprocess.run([terminal, "-e", "sh", "-c", f"printf '%s\\n' '{hint}'; exec sh"])
        return 1

    if opts["print"]:
        res = subprocess.run(pi_command(pi_bin, prompt, mode_print=True))
        return res.returncode
    if opts["in_terminal"] or (interactive_tty and not opts["prompt_dmenu"] and not opts["terminal"]):
        os.chdir(os.path.expanduser("~"))
        os.execvp(pi_bin, pi_command(pi_bin, prompt, mode_print=False))
        return 0
    if opts["terminal"]:
        return spawn_terminal(pi_bin, prompt)
    # Spotlight / detached launch: graphical Pi Roam messenger window, no terminal.
    return open_roam(prompt)


if __name__ == "__main__":
    raise SystemExit(main())


