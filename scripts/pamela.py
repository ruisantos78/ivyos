#!/usr/bin/env python3
"""Pamela — Arch Linux agent assistant for Ivy (Walker/Elephant Spotlight).

Uses AMD GAIA (`gaiacpp`) as the native C++ agent engine:
- Model provider: configured in ~/.config/ivy/ai.json (FreeAI by default,
  or any local/cloud OpenAI-compatible server such as Lemonade or llama-server).
- System management: the Arch Linux MCP server (`uvx --with 'mcp<2' arch-ops-server`)
  registered in ~/.config/ivy/gaia/mcp.json, plus the `ivy-arch-agent` skill
  installed in ~/.gaia/skills/ivy-arch-agent/SKILL.md.
- Messenger-style UI (default from Spotlight): the native `pamela-chat`
  popup (tools/pamela-chat.c, GTK3 layer-shell Overlay with the dark
  Spotlight theme), spawning `gaiacpp --stdio --stdio-questions` inside it.

Credentials stay in ~/.config/ivy/ai.json (mode 0600, written by
ivy-settings) and are passed to `gaiacpp` via `GAIA_API_KEY` at runtime.
"""

import http.server
import json
import os
import shutil
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request

DEFAULT_BASE_URL = "https://www.freeai.com/api/v1"
DEFAULT_MODEL = "auto/coding:free"
PROVIDER_ID = "freeai"
MCP_SERVER_NAME = "arch-linux"

CONFIG_HOME = os.environ.get("XDG_CONFIG_HOME") or os.path.expanduser("~/.config")
AI_CONFIG_PATH = os.path.join(CONFIG_HOME, "ivy", "ai.json")
GAIA_CONFIG_DIR = os.path.join(CONFIG_HOME, "ivy", "gaia")
GAIA_MCP_PATH = os.path.join(GAIA_CONFIG_DIR, "mcp.json")
GAIA_HOME_DIR = os.path.expanduser("~/.gaia")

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
        or os.environ.get("GAIA_BASE_URL")
        or os.environ.get("IVY_LEMONADE_URL")
        or data.get("base_url")
        or data.get("baseURL")
        or data.get("url")
        or DEFAULT_BASE_URL
    ).strip().rstrip("/")
    model = (
        os.environ.get("IVY_AI_MODEL")
        or os.environ.get("GAIA_MODEL_ID")
        or os.environ.get("IVY_LEMONADE_MODEL")
        or data.get("model")
        or DEFAULT_MODEL
    ).strip()
    has_key = bool(
        os.environ.get("GAIA_API_KEY")
        or os.environ.get("FREEAI_API_KEY")
        or os.environ.get("IVY_AI_API_KEY")
        or data.get("api_key")
        or data.get("apiKey")
    )
    return {"base_url": base_url, "model": model, "has_key": has_key}


def load_api_key() -> str:
    env_key = (
        os.environ.get("GAIA_API_KEY")
        or os.environ.get("FREEAI_API_KEY")
        or os.environ.get("IVY_AI_API_KEY")
    )
    if env_key:
        return env_key.strip()
    data = read_json(AI_CONFIG_PATH)
    return str(data.get("api_key") or data.get("apiKey") or "").strip()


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


def gaia_assets_dir() -> str | None:
    script_dir = os.path.dirname(os.path.realpath(__file__))
    candidates = [
        os.path.join(script_dir, "..", "gaia"),
        os.path.expanduser("~/.local/share/ivy/gaia"),
        "/opt/ivy/gaia",
        "/usr/share/ivy/gaia",
    ]
    for cand in candidates:
        if os.path.isfile(os.path.join(cand, "skills", "ivy-arch-agent", "SKILL.md")):
            return os.path.normpath(cand)
    return None


def build_mcp() -> dict:
    uvx = shutil.which("uvx") or "uvx"
    return {
        "mcpServers": {
            MCP_SERVER_NAME: {
                "command": uvx,
                # arch-ops-server currently breaks on mcp SDK 2.x
                # (Server.list_resources removed); pin the 1.x series.
                "args": ["--with", "mcp<2", "arch-ops-server"],
            }
        }
    }


def run_setup(ai: dict | None = None, quiet: bool = False) -> list[str]:
    """Write GAIA config: arch-mcp + ivy-arch-agent skill."""
    del ai
    written: list[str] = []

    mcp = build_mcp()
    data = read_json(GAIA_MCP_PATH)
    servers = data.get("mcpServers") if isinstance(data.get("mcpServers"), dict) else {}
    servers.update(mcp["mcpServers"])
    data["mcpServers"] = servers
    write_json(GAIA_MCP_PATH, data)
    written.append(GAIA_MCP_PATH)

    assets = gaia_assets_dir()
    skill_src = (
        os.path.join(assets, "skills", "ivy-arch-agent", "SKILL.md") if assets else None
    )
    if skill_src and os.path.isfile(skill_src):
        with open(skill_src, "r", encoding="utf-8") as fh:
            content = fh.read()
    else:
        content = FALLBACK_SKILL_MD

    skill_dst = os.path.join(GAIA_HOME_DIR, "skills", "ivy-arch-agent", "SKILL.md")
    os.makedirs(os.path.dirname(skill_dst), exist_ok=True)
    with open(skill_dst, "w", encoding="utf-8") as fh:
        fh.write(content)
    written.append(skill_dst)

    if not quiet:
        for path in written:
            print(f"wrote {path}")
    return written


def ensure_setup(ai: dict) -> None:
    needed = [
        GAIA_MCP_PATH,
        os.path.join(GAIA_HOME_DIR, "skills", "ivy-arch-agent", "SKILL.md"),
    ]
    if not all(os.path.isfile(p) for p in needed):
        run_setup(ai, quiet=True)


def find_binary(name: str) -> str | None:
    found = shutil.which(name)
    if found:
        return found
    for prefix in ("~/.local/bin", "/opt/ivy"):
        cand = os.path.join(os.path.expanduser(prefix), name)
        if os.path.isfile(cand) and os.access(cand, os.X_OK):
            return cand
    return None


def needs_openai_bridge(base_url: str) -> bool:
    u = base_url.rstrip("/")
    if not u.endswith("/api/v1"):
        return False
    return not u.startswith(("http://127.0.0.1", "http://localhost", "https://127.0.0.1", "https://localhost"))


def start_openai_bridge_server(upstream_url: str) -> tuple[http.server.ThreadingHTTPServer, int]:
    upstream = upstream_url.rstrip("/")

    class BridgeHandler(http.server.BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def _forward(self, method: str) -> None:
            path = self.path
            if path.startswith("/v1"):
                path = path[3:]
            length = int(self.headers.get("Content-Length", "0"))
            body = self.rfile.read(length) if length > 0 else None
            headers = {"User-Agent": "ivy-gaia-bridge/1.0"}
            if self.headers.get("Content-Type"):
                headers["Content-Type"] = self.headers["Content-Type"]
            if self.headers.get("Authorization"):
                headers["Authorization"] = self.headers["Authorization"]
            req = urllib.request.Request(upstream + path, data=body, method=method, headers=headers)
            try:
                with urllib.request.urlopen(req, timeout=180) as resp:
                    self.send_response(resp.status)
                    for k, v in resp.headers.items():
                        if k.lower() in ("content-type", "cache-control"):
                            self.send_header(k, v)
                    self.end_headers()
                    while True:
                        chunk = resp.read(4096)
                        if not chunk:
                            break
                        self.wfile.write(chunk)
                        self.wfile.flush()
            except urllib.error.HTTPError as err:
                err_body = err.read()
                self.send_response(err.code)
                self.send_header("Content-Type", err.headers.get("Content-Type", "application/json"))
                self.end_headers()
                if err_body:
                    self.wfile.write(err_body)
            except Exception as err:
                msg = json.dumps({"error": {"message": str(err)}}).encode("utf-8")
                self.send_response(502)
                self.send_header("Content-Type", "application/json")
                self.end_headers()
                self.wfile.write(msg)

        def do_POST(self):
            self._forward("POST")

        def do_GET(self):
            self._forward("GET")

    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), BridgeHandler)
    port = srv.server_address[1]
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv, port


def run_openai_bridge(upstream_url: str) -> int:
    srv, port = start_openai_bridge_server(upstream_url)
    print(f"http://127.0.0.1:{port}/v1", flush=True)
    try:
        while True:
            time.sleep(3600)
    except (KeyboardInterrupt, SystemExit):
        pass
    finally:
        srv.shutdown()
    return 0


def thinking_message() -> str:
    lang = (
        os.environ.get("LC_ALL")
        or os.environ.get("LC_MESSAGES")
        or os.environ.get("LANG")
        or "en"
    ).lower()
    if lang.startswith("pt"):
        return "Deixe-me pensar no assunto…"
    if lang.startswith("es"):
        return "Déjame pensar en ello…"
    if lang.startswith("fr"):
        return "Laissez-moi y réfléchir…"
    if lang.startswith("de"):
        return "Lass mich darüber nachdenken…"
    return "Let me think about that…"


def run_stdio_oneshot(gaia_bin: str, ai: dict, base_url: str, prompt: str, env: dict) -> int:
    print(thinking_message(), flush=True)
    cmd = [
        gaia_bin,
        "--stdio",
        "--stdio-questions",
        "--base-url", base_url,
        "-m", ai["model"],
        "--ctx-size", "32768",
        "--max-tokens", "8192",
        "--native-tools", "always",
        "--no-memory",
        "--no-documents",
        "--no-vision",
        "--no-image-generation",
        "--no-step-list",
        "--allow-dir", os.path.expanduser("~"),
    ]
    if ai["has_key"]:
        cmd.extend(["--api-key-env", "GAIA_API_KEY"])
    if os.path.isfile(GAIA_MCP_PATH):
        cmd.extend(["--mcp-config", GAIA_MCP_PATH])

    proc = subprocess.Popen(
        cmd,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
        text=True,
        encoding="utf-8",
        env=env,
    )
    assert proc.stdin is not None and proc.stdout is not None
    proc.stdin.write(json.dumps({"gaia_query": prompt}) + "\n")
    proc.stdin.flush()

    streamed = False
    ended_with_nl = True
    rc = 0
    try:
        for raw in proc.stdout:
            raw = raw.strip()
            if not raw:
                continue
            try:
                ev = json.loads(raw)
            except json.JSONDecodeError:
                continue
            etype = ev.get("type")
            if etype == "token":
                delta = ev.get("delta") or ""
                if delta:
                    if not streamed:
                        print()
                    sys.stdout.write(delta)
                    sys.stdout.flush()
                    streamed = True
                    ended_with_nl = delta.endswith("\n")
            elif etype == "needs_confirmation":
                if streamed and not ended_with_nl:
                    print()
                    ended_with_nl = True
                summary = ev.get("summary") or ev.get("action") or "tool"
                cid = ev.get("confirm_id") or ""
                has_always = bool(ev.get("always_scope"))
                opts_txt = "[y/N/a]" if has_always else "[y/N]"
                try:
                    ans = input(f"\nApprove {summary}? {opts_txt} ").strip().lower()
                except (EOFError, KeyboardInterrupt):
                    ans = "n"
                dec = "always" if (has_always and ans in ("a", "always")) else (
                    "allow" if ans in ("y", "yes", "s", "sim") else "deny"
                )
                proc.stdin.write(json.dumps({
                    "gaia_control": "tool_decision",
                    "decision": dec,
                    "confirm_id": cid,
                }) + "\n")
                proc.stdin.flush()
            elif etype == "needs_input":
                if streamed and not ended_with_nl:
                    print()
                    ended_with_nl = True
                q = ev.get("question") or "Question:"
                rid = ev.get("request_id") or ""
                try:
                    ans = input(f"\n{q} ").strip()
                except (EOFError, KeyboardInterrupt):
                    ans = None
                proc.stdin.write(json.dumps({
                    "gaia_control": "question_answer",
                    "request_id": rid,
                    "value": ans,
                }) + "\n")
                proc.stdin.flush()
            elif etype == "final":
                answer = ev.get("answer") or ""
                if not streamed and answer:
                    print(f"\n{answer}")
                    ended_with_nl = True
                elif streamed and not ended_with_nl:
                    print()
                    ended_with_nl = True
                if ev.get("failed"):
                    rc = 1
                break
            elif etype == "error":
                detail = ev.get("detail") or "Error"
                print(f"\n{detail}", file=sys.stderr)
                rc = 1
                break
    finally:
        try:
            proc.stdin.close()
        except OSError:
            pass
        proc.wait()
    return rc


def gaia_command(gaia_bin: str, ai: dict, base_url: str, prompt: str, mode_print: bool) -> list[str]:
    cmd = [
        gaia_bin,
        "--base-url", base_url,
        "-m", ai["model"],
        "--ctx-size", "32768",
        "--max-tokens", "8192",
        "--native-tools", "always",
        "--no-memory",
        "--no-documents",
        "--no-vision",
        "--no-image-generation",
        "--no-step-list",
        "--allow-dir", os.path.expanduser("~"),
    ]
    if ai["has_key"]:
        cmd.extend(["--api-key-env", "GAIA_API_KEY"])
    if os.path.isfile(GAIA_MCP_PATH):
        cmd.extend(["--mcp-config", GAIA_MCP_PATH])
    if mode_print or prompt:
        cmd.extend(["-p", prompt] if prompt else ["-p"])
    return cmd


def find_chat_binary() -> str | None:
    found = find_binary("pamela-chat")
    if found:
        return found
    script_dir = os.path.dirname(os.path.realpath(__file__))
    repo_build = os.path.normpath(os.path.join(script_dir, "..", "target", "release", "pamela-chat"))
    return repo_build if os.path.isfile(repo_build) and os.access(repo_build, os.X_OK) else None


def spawn_chat(prompt: str, window: bool = False) -> bool:
    """Launch the native graphical messenger (pamela-chat.c) detached, GAIA (--stdio) inside it."""
    chat = find_chat_binary()
    if not chat:
        return False
    argv = [chat] + (["--window"] if window else []) + ([prompt] if prompt else [])
    try:
        subprocess.Popen(
            argv, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            start_new_session=True, cwd=os.path.expanduser("~"),
        )
        return True
    except OSError:
        return False


def spawn_terminal(gaia_bin: str, ai: dict, prompt: str) -> int:
    terminal = os.environ.get("IVY_TERMINAL", "foot").strip() or "foot"
    os.chdir(os.path.expanduser("~"))
    env = os.environ.copy()
    key = load_api_key()
    if key:
        env["GAIA_API_KEY"] = key
    bridge_srv = None
    base_url = ai["base_url"]
    if needs_openai_bridge(base_url):
        bridge_srv, port = start_openai_bridge_server(base_url)
        base_url = f"http://127.0.0.1:{port}/v1"
    argv = [terminal, "-e"] + gaia_command(gaia_bin, ai, base_url, prompt, mode_print=False)
    if bridge_srv is None:
        os.execvpe(argv[0], argv, env)
        return 0
    res = subprocess.run(argv, env=env)
    bridge_srv.shutdown()
    return res.returncode


def prompt_via_dmenu() -> str:
    time.sleep(0.15)
    candidates = []
    if shutil.which("walker"):
        candidates.append(
            ["walker", "--dmenu", "--inputonly", "-p", "Ask Pamela (e.g. instalar o gimp)..."]
        )
    if shutil.which("fuzzel"):
        candidates.append(["fuzzel", "--dmenu", "--lines", "0", "--prompt", "Pamela: "])
    for cmd in candidates:
        try:
            res = subprocess.run(cmd, capture_output=True, text=True)
            return res.stdout.strip() if res.returncode == 0 else ""
        except Exception:
            continue
    return ""


def clean_prompt(prompt: str) -> str:
    prompt = prompt.strip()
    for prefix in ("@pamela", "@pi", "pamela,", "pamela", "pam,", "$"):
        if prompt.lower().startswith(prefix):
            rest = prompt[len(prefix) :]
            if rest == "" or rest[0].isspace():
                return rest.strip()
    return prompt


def print_dry_run(ai: dict, prompt: str) -> int:
    gaia_bin = find_binary("gaiacpp") or "gaiacpp (not found)"
    uvx_bin = find_binary("uvx") or "uvx (not found — sudo pacman -S uv)"
    print("Ivy Pamela (GAIA) dry-run (nothing executed)")
    print(f"provider: {PROVIDER_ID} (OpenAI-compatible)")
    print(f"model: {ai['model']}")
    print(f"base_url: {ai['base_url']}")
    print(f"api_key: {'set in ~/.config/ivy/ai.json' if ai['has_key'] else 'MISSING — set it in ivy-settings > Pamela AI'}")
    print(f"gaiacpp: {gaia_bin}")
    print(f"arch-mcp ({MCP_SERVER_NAME}): uvx arch-ops-server [{uvx_bin}]")
    print(f"gaia mcp config: {GAIA_MCP_PATH}")
    print(f"gaia skills: {GAIA_HOME_DIR}/skills/ivy-arch-agent/SKILL.md")
    if prompt:
        print(f"prompt: {prompt}")
        _gaia = find_binary("gaiacpp") or "gaiacpp"
        print("spotlight (default): pamela-chat dark popup messenger (gaiacpp --stdio engine)")
        print(f"chat: {find_chat_binary() or 'pamela-chat (not found — make install-user)'}")
        print(f"terminal command (--terminal): foot -e {' '.join(gaia_command(_gaia, ai, ai['base_url'], prompt, False))}")
        print(f"print command: {' '.join(gaia_command(_gaia, ai, ai['base_url'], prompt, True))}")
    return 0


def print_check(ai: dict) -> int:
    failures = 0
    for name, hint in (
        ("gaiacpp", "curl -fL https://github.com/amd/gaia/releases/latest/download/gaiacpp-linux-x64.tar.gz | tar xz -C ~/.local/bin"),
        ("pamela-chat", "make install-user  (builds tools/pamela-chat.c)"),
        ("ivy-askpass", "make install-user  (builds tools/ivy-askpass.c)"),
        ("uvx", "sudo pacman -S uv"),
    ):
        found = find_chat_binary() if name == "pamela-chat" else find_binary(name)
        print(f"{name}: {found or 'NOT FOUND'}")
        if not found:
            print(f"  install: {hint}")
            failures += 1
    if find_binary("gaiacpp"):
        try:
            res = subprocess.run(
                [find_binary("gaiacpp"), "--version"],
                capture_output=True, text=True, timeout=10,
            )
            out = (res.stdout + res.stderr).strip()
            print(f"gaiacpp --version: {out.splitlines()[0] if out else '(no output)'}")
        except Exception as err:
            print(f"gaiacpp --version: error: {err}")
    print(f"model: {ai['model']} @ {ai['base_url']} (key {'set' if ai['has_key'] else 'missing'})")
    return 1 if failures else 0


def parse_args(argv: list[str]) -> dict:
    opts = {
        "dry_run": False, "in_terminal": False, "prompt_dmenu": False,
        "hex_mode": False, "setup": False, "print": False,
        "check": False, "terminal": False, "chat": False, "chat_window": False,
        "openai_bridge": None, "parts": [],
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
        elif arg in ("-p", "--print"):
            opts["print"] = True
        elif arg == "--check":
            opts["check"] = True
        elif arg == "--openai-bridge":
            if i + 1 >= len(argv):
                raise SystemExit("pamela: --openai-bridge requires an upstream URL")
            i += 1
            opts["openai_bridge"] = argv[i]
        elif arg == "--terminal":
            opts["terminal"] = True
        elif arg == "--chat":
            opts["chat"] = True
        elif arg == "--chat-window":
            opts["chat"] = True
            opts["chat_window"] = True
        elif arg == "--hex":
            opts["hex_mode"] = True
            if i + 1 >= len(argv):
                raise SystemExit("pamela: --hex requires an argument")
            i += 1
            opts["parts"].append(argv[i])
        elif arg in ("-h", "--help"):
            print(__doc__)
            print("usage: pamela [--setup|--check|--chat|--chat-window|--terminal|--print|-p] [--dry-run] [prompt...]")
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
    invoked_as_pam = os.path.basename(sys.argv[0]) in ("pam", "pam,")
    opts = parse_args(sys.argv[1:])
    if opts["openai_bridge"]:
        return run_openai_bridge(opts["openai_bridge"])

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
    if invoked_as_pam and not opts["chat"] and not opts["print"]:
        opts["in_terminal"] = True
        if not interactive_tty:
            opts["terminal"] = True

    if not prompt and not opts["in_terminal"] and not opts["chat"]:
        if opts["prompt_dmenu"] or not interactive_tty:
            prompt = prompt_via_dmenu()
        else:
            try:
                prompt = input("Ask Pamela: ").strip()
            except (EOFError, KeyboardInterrupt):
                return 0
        prompt = clean_prompt(prompt)
    if not prompt and not opts["chat"] and not opts["in_terminal"]:
        return 0

    # Default from Spotlight (detached): native graphical messenger
    # (pamela-chat, gaiacpp --stdio as engine).
    detached = not interactive_tty and not opts["in_terminal"] and not opts["print"]
    if opts["chat"] or (detached and not opts["terminal"]):
        ensure_setup(ai)
        if spawn_chat(prompt, window=opts["chat_window"]):
            return 0
        print("pamela-chat is not installed (run make install-user)", file=sys.stderr)
        return 1

    ensure_setup(ai)
    gaia_bin = find_binary("gaiacpp")
    if not gaia_bin:
        hint = (
            "gaiacpp is not installed. Install with:\n"
            "  curl -fL https://github.com/amd/gaia/releases/latest/download/gaiacpp-linux-x64.tar.gz | tar xz -C ~/.local/bin\n"
            "For Arch management also: sudo pacman -S uv"
        )
        if interactive_tty or opts["in_terminal"]:
            print(hint, file=sys.stderr)
            return 1
        terminal = os.environ.get("IVY_TERMINAL", "foot").strip() or "foot"
        subprocess.run([terminal, "-e", "sh", "-c", f"printf '%s\\n' '{hint}'; exec sh"])
        return 1

    if opts["terminal"]:
        return spawn_terminal(gaia_bin, ai, prompt)

    env = os.environ.copy()
    key = load_api_key()
    if key:
        env["GAIA_API_KEY"] = key
    bridge_srv = None
    base_url = ai["base_url"]
    if needs_openai_bridge(base_url):
        bridge_srv, port = start_openai_bridge_server(base_url)
        base_url = f"http://127.0.0.1:{port}/v1"

    try:
        if opts["print"] or (opts["in_terminal"] and prompt):
            return run_stdio_oneshot(gaia_bin, ai, base_url, prompt, env)
        if opts["in_terminal"] or (interactive_tty and not opts["prompt_dmenu"]):
            os.chdir(os.path.expanduser("~"))
            cmd = gaia_command(gaia_bin, ai, base_url, prompt, mode_print=False)
            if bridge_srv is None:
                os.execvpe(gaia_bin, cmd, env)
                return 0
            res = subprocess.run(cmd, env=env)
            return res.returncode
    finally:
        if bridge_srv is not None:
            bridge_srv.shutdown()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
