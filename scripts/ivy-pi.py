#!/usr/bin/env python3
"""Ivy Pi — Arch Linux agent assistant for Ivy (Walker/Elephant Spotlight).

Replaces the old Pamela one-shot command suggester (`ivy-ai.py`, kept as a
compatibility shim) with the Pi coding agent (https://pi.dev/):

- Engine: Pi CLI (`pi`), interactive TUI by default, models from
  https://www.freeai.com/ configured in ~/.pi/agent/models.json.
- System management: the Arch Linux MCP server
  (https://github.com/nihalxkumar/arch-mcp, run via `uvx arch-ops-server`)
  registered in ~/.pi/agent/mcp.json, plus the `ivy-arch-agent` Pi skill.
- Messenger-style UI (default from Spotlight): the native `ivy-pi-chat`
  popup (tools/ivy-pi-chat.c, GTK3 layer-shell Overlay with the dark
  Spotlight theme — a popup over the current screen, not a new Space).
  Pi is only the engine: the chat spawns `pi --mode rpc` and renders
  user/assistant bubbles + tool cards from its event stream. Pi Roam
  (`--roam`, https://pi.dev/roam web UI) remains as a secondary entry,
  and `--terminal` keeps the Pi TUI in foot as a fallback.

Credentials stay in ~/.config/ivy/ai.json (mode 0600, written by
ivy-settings); models.json only references them via a `!command` lookup,
so no secret is ever duplicated or committed.
"""

import base64
import glob
import http.server
import json
import os
import re
import shutil
import socket
import struct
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
ROAM_DEFAULT_PORT = 8799

CONFIG_HOME = os.environ.get("XDG_CONFIG_HOME") or os.path.expanduser("~/.config")
AI_CONFIG_PATH = os.path.join(CONFIG_HOME, "ivy", "ai.json")
IVY_SKILLS_DIR = os.path.join(CONFIG_HOME, "ivy", "skills")
GAIA_CONFIG_DIR = os.path.join(CONFIG_HOME, "ivy", "gaia")
GAIA_MCP_PATH = os.path.join(GAIA_CONFIG_DIR, "mcp.json")
GAIA_HOME_DIR = os.path.expanduser("~/.gaia")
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
        ("defaultTools", ["+codemode"]),
    ):
        if key not in settings:
            settings[key] = value
            changed = True
    # Migrate legacy string value (e.g. "+codemode") to list format so Pi
    # keeps default built-in tools (read, bash, edit, write) enabled.
    if isinstance(settings.get("defaultTools"), str):
        settings["defaultTools"] = [settings["defaultTools"]]
        changed = True
    if changed or not os.path.exists(settings_path):
        write_json(settings_path, settings)
        written.append(settings_path)

    data = read_json(GAIA_MCP_PATH)
    servers = data.get("mcpServers") if isinstance(data.get("mcpServers"), dict) else {}
    servers.update(mcp["mcpServers"])
    data["mcpServers"] = servers
    write_json(GAIA_MCP_PATH, data)
    written.append(GAIA_MCP_PATH)

    assets = pi_assets_dir()
    skill_src = (
        os.path.join(assets, "skills", "ivy-arch-agent", "SKILL.md") if assets else None
    )
    if skill_src and os.path.isfile(skill_src):
        with open(skill_src, "r", encoding="utf-8") as fh:
            content = fh.read()
    else:
        content = FALLBACK_SKILL_MD
    for skill_dst in (
        os.path.join(GAIA_HOME_DIR, "skills", "ivy-arch-agent", "SKILL.md"),
        os.path.join(PI_AGENT_DIR, "skills", "ivy-arch-agent", "SKILL.md"),
    ):
        os.makedirs(os.path.dirname(skill_dst), exist_ok=True)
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

    append_src = os.path.join(assets, "APPEND_SYSTEM.md") if assets else None
    if append_src and os.path.isfile(append_src):
        append_dst = os.path.join(PI_AGENT_DIR, "APPEND_SYSTEM.md")
        os.makedirs(os.path.dirname(append_dst), exist_ok=True)
        with open(append_src, "r", encoding="utf-8") as fh:
            append_content = fh.read()
        with open(append_dst, "w", encoding="utf-8") as fh:
            fh.write(append_content)
        written.append(append_dst)

    ext_src = os.path.join(assets, "extensions", "ivy-ask-user.ts") if assets else None
    if ext_src and os.path.isfile(ext_src):
        ext_dst = os.path.join(PI_AGENT_DIR, "extensions", "ivy-ask-user.ts")
        os.makedirs(os.path.dirname(ext_dst), exist_ok=True)
        with open(ext_src, "r", encoding="utf-8") as fh:
            ext_content = fh.read()
        with open(ext_dst, "w", encoding="utf-8") as fh:
            fh.write(ext_content)
        written.append(ext_dst)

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


def _free_tcp_port() -> int:
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def find_running_roam_cdp(profile_dir: str) -> int | None:
    """Port of an already-open Roam app window using our dedicated profile.

    Chrome's profile singleton means a second launch with the same
    --user-data-dir just delegates the URL to the running instance and
    exits without opening its own debugging port — so reuse that window.
    """
    for cmdline in glob.glob("/proc/[0-9]*/cmdline"):
        try:
            with open(cmdline, "rb") as fh:
                cmd = fh.read().decode("utf-8", "replace")
        except OSError:
            continue
        if profile_dir in cmd:
            match = re.search(r"remote-debugging-port=(\d+)", cmd)
            if match:
                return int(match.group(1))
    return None


class _CDP:
    """Minimal Chrome DevTools client (stdlib websocket) for Roam automation."""

    def __init__(self, ws_url: str):
        match = re.match(r"ws://([^/:]+):(\d+)(/.*)", ws_url)
        if not match:
            raise ValueError("bad CDP websocket url")
        self.sock = socket.create_connection((match.group(1), int(match.group(2))), timeout=30)
        key = base64.b64encode(os.urandom(16)).decode()
        self.sock.sendall((
            f"GET {match.group(3)} HTTP/1.1\r\nHost: {match.group(1)}:{match.group(2)}\r\n"
            f"Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: {key}\r\n"
            "Sec-WebSocket-Version: 13\r\n\r\n").encode())
        buf = b""
        while b"\r\n\r\n" not in buf:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise RuntimeError("CDP handshake closed")
            buf += chunk
        self._id = 0

    def _send(self, text: str) -> None:
        data = text.encode()
        mask = os.urandom(4)
        header = bytearray([0x81])
        if len(data) < 126:
            header.append(0x80 | len(data))
        elif len(data) < 65536:
            header.append(0x80 | 126); header += struct.pack(">H", len(data))
        else:
            header.append(0x80 | 127); header += struct.pack(">Q", len(data))
        header += mask
        self.sock.sendall(bytes(header) + bytes(b ^ mask[i % 4] for i, b in enumerate(data)))

    def _recv(self) -> str:
        payload = b""
        while True:
            head = self.sock.recv(2)
            if len(head) < 2:
                raise RuntimeError("CDP socket closed")
            fin, opcode, ln = head[0] & 0x80, head[0] & 0x0F, head[1] & 0x7F
            if ln == 126:
                ln = struct.unpack(">H", self.sock.recv(2))[0]
            elif ln == 127:
                ln = struct.unpack(">Q", self.sock.recv(8))[0]
            if head[1] & 0x80:
                self.sock.recv(4)
            data = b""
            while len(data) < ln:
                chunk = self.sock.recv(min(65536, ln - len(data)))
                if not chunk:
                    raise RuntimeError("CDP socket closed mid-frame")
                data += chunk
            if opcode == 9:  # ping -> pong
                mask = os.urandom(4)
                self.sock.sendall(bytes([0x8A, 0x80 | len(data)]) + mask
                                   + bytes(b ^ mask[i % 4] for i, b in enumerate(data)))
                continue
            if opcode in (0, 1, 2):
                payload += data
                if fin:
                    return payload.decode("utf-8", "replace")

    def call(self, method: str, params: dict | None = None, timeout: float = 60):
        self._id += 1
        self._send(json.dumps({"id": self._id, "method": method, "params": params or {}}))
        self.sock.settimeout(timeout)
        while True:
            msg = json.loads(self._recv())
            if msg.get("id") == self._id:
                return msg

    def eval(self, expr: str):
        res = self.call("Runtime.evaluate", {"expression": expr, "returnByValue": True})
        result = res.get("result", {}).get("result", {})
        return result.get("value")

    def close(self) -> None:
        try:
            self.sock.close()
        except OSError:
            pass


def _cdp_wait_ready(cdp: _CDP, seconds: int = 15) -> None:
    for _ in range(seconds * 2):
        time.sleep(0.5)
        if cdp.eval("document.readyState") == "complete":
            return


def drive_roam_to_session(port: int, owner_url: str | None, base_url: str, prompt: str) -> bool:
    """Sign in, open Coding app, focus composer, type+send prompt. Best-effort."""
    ws_url = None
    for _ in range(60):
        time.sleep(0.5)
        try:
            targets = json.load(urllib.request.urlopen(
                f"http://127.0.0.1:{port}/json/list", timeout=3))
            ws_url = next((t["webSocketDebuggerUrl"] for t in targets
                           if t.get("type") == "page" and t.get("webSocketDebuggerUrl")), None)
        except Exception:
            pass
        if ws_url:
            break
    if not ws_url:
        return False
    cdp = _CDP(ws_url)
    try:
        cdp.call("Page.enable"); cdp.call("Runtime.enable")
        try:
            cdp.call("Page.bringToFront", timeout=10)
        except Exception:
            pass
        # Chrome was launched with --app=<owner_url>, so the sign-in flow may
        # already be running; re-navigating to the one-time link could abort
        # it mid-POST. Only navigate when not already signing in / signed in.
        current = cdp.eval("location.href") or ""
        if owner_url and "sign-in/owner" not in current and "app=" not in current:
            cdp.call("Page.navigate", {"url": owner_url})
            _cdp_wait_ready(cdp)
        if owner_url or "sign-in/owner" in current:
            # Sign-in JS redirects to ?app=pi.home.app after load; wait for
            # the app param instead of racing the redirect with a fixed sleep
            # (navigating away early lands on the "Signed out" page).
            for _ in range(40):
                if "app=" in (cdp.eval("location.href") or ""):
                    break
                time.sleep(0.5)
            time.sleep(1)
        current = cdp.eval("location.href") or ""
        if "pi.coding.app" not in current:
            cdp.call("Page.navigate", {"url": base_url + "?app=pi.coding.app"})
            _cdp_wait_ready(cdp); time.sleep(1.5)
        # Wait for the Coding start-screen composer (contenteditable).
        focus_expr = (
            "(() => { const els=[...document.querySelectorAll('[contenteditable=true],textarea,[role=textbox]')];"
            " const el = els.find(e => !e.readOnly && e.offsetParent !== null);"
            " if (el) { el.focus(); return true; } return false; })()"
        )
        for _ in range(50):
            if cdp.eval(focus_expr):
                break
            time.sleep(0.5)
        else:
            return False
        if not prompt:
            return True
        time.sleep(0.3)
        cdp.call("Input.insertText", {"text": prompt})
        time.sleep(0.5)
        typed = cdp.eval("document.activeElement && (document.activeElement.innerText || document.activeElement.value)") or ""
        if prompt[:20] not in typed:
            return False  # insert failed; caller falls back to clipboard + Cmd+V
        for kind in ("keyDown", "keyUp"):
            cdp.call("Input.dispatchKeyEvent", {
                "type": kind, "key": "Enter", "code": "Enter",
                "windowsVirtualKeyCode": 13, "nativeVirtualKeyCode": 13,
            })
        # Enter creates the session (/w/<pi>/<session>); creating it involves
        # a chord sync round-trip, so poll instead of a fixed sleep.
        for _ in range(24):
            if "/w/" in (cdp.eval("location.href") or ""):
                return True
            time.sleep(0.5)
        return False
    finally:
        cdp.close()


def open_roam(prompt: str) -> int:
    """Open the Pi Roam graphical messenger UI and send the prompt into a new session."""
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
    # URL param to prefill a prompt, so drive its Coding-app composer via CDP.
    owner_url = capture_owner_link(pi_roam)
    base_url = roam_url(pi_roam)
    copied = copy_prompt(prompt) if prompt else False

    chrome = None
    for name in ("google-chrome-stable", "google-chrome", "chromium", "chromium-browser"):
        chrome = find_binary(name)
        if chrome:
            break
    cdp_enabled = (
        chrome
        and not os.environ.get("IVY_PI_BROWSER", "").strip()
        and os.environ.get("IVY_PI_ROAM_CDP", "1") != "0"
    )
    sent = False
    if cdp_enabled:
        profile_dir = os.path.join(
            os.environ.get("XDG_CACHE_HOME") or os.path.expanduser("~/.cache"),
            "ivy-pi", "roam-profile",
        )
        os.makedirs(profile_dir, exist_ok=True)
        try:
            running_port = find_running_roam_cdp(profile_dir)
            if running_port:
                sent = drive_roam_to_session(running_port, owner_url, base_url, prompt)
            else:
                port = _free_tcp_port()
                subprocess.Popen(
                    [chrome, f"--remote-debugging-port={port}", f"--user-data-dir={profile_dir}",
                     "--no-first-run", "--no-default-browser-check",
                     f"--app={owner_url or base_url}"],
                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True,
                )
                sent = drive_roam_to_session(port, owner_url, base_url, prompt)
        except Exception:
            sent = False
    if not cdp_enabled:
        launch_roam_gui(owner_url or base_url)

    print(f"Pi Roam: {base_url}?app=pi.coding.app")
    if prompt:
        if sent:
            print(f"Prompt enviado na sessão do Pi Roam: {prompt}")
            notify("Pi Roam", f"Pedido enviado: {prompt}")
        else:
            where = "clipboard" if copied else "~/.cache/ivy-pi/roam-prompt.txt (instale wl-clipboard p/ copiar)"
            print(f"Prompt ({where}): {prompt}")
            notify(
                "Pi Roam aberto",
                f"Cole o pedido (Cmd+V) no composer e envie: {prompt}",
            )
    return 0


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
            headers = {
                "User-Agent": "ivy-gaia-bridge/1.0",
            }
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
    if mode_print:
        cmd.extend(["-p", prompt] if prompt else ["-p"])
    elif prompt:
        cmd.append(prompt)
    return cmd


def find_chat_binary() -> str | None:
    found = find_binary("ivy-pi-chat")
    if found:
        return found
    script_dir = os.path.dirname(os.path.realpath(__file__))
    repo_build = os.path.normpath(os.path.join(script_dir, "..", "target", "release", "ivy-pi-chat"))
    return repo_build if os.path.isfile(repo_build) and os.access(repo_build, os.X_OK) else None


def spawn_chat(prompt: str, window: bool = False) -> bool:
    """Launch the native graphical messenger (ivy-pi-chat.c) detached, GAIA (--stdio) inside it.

    Default is the dark layer-shell popup (like Spotlight); window=True
    opens it as a normal app window for a longer chat session.
    """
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
        print("spotlight (default): ivy-pi-chat dark popup messenger (gaiacpp --stdio engine)")
        print(f"chat: {find_chat_binary() or 'ivy-pi-chat (not found — make install-user)'}")
        print(f"terminal command (--terminal): foot -e {' '.join(gaia_command(_gaia, ai, ai['base_url'], prompt, False))}")
        print(f"print command: {' '.join(gaia_command(_gaia, ai, ai['base_url'], prompt, True))}")
    return 0


def print_check(ai: dict) -> int:
    failures = 0
    for name, hint in (
        ("gaiacpp", "curl -fL https://github.com/amd/gaia/releases/latest/download/gaiacpp-linux-x64.tar.gz | tar xz -C ~/.local/bin"),
        ("ivy-pi-chat", "make install-user  (builds tools/ivy-pi-chat.c)"),
        ("ivy-askpass", "make install-user  (builds tools/ivy-askpass.c)"),
        ("uvx", "sudo pacman -S uv"),
    ):
        found = find_chat_binary() if name == "ivy-pi-chat" else find_binary(name)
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
        "hex_mode": False, "setup": False, "roam": False, "print": False,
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
        elif arg == "--roam":
            opts["roam"] = True
        elif arg in ("-p", "--print"):
            opts["print"] = True
        elif arg == "--check":
            opts["check"] = True
        elif arg == "--openai-bridge":
            if i + 1 >= len(argv):
                raise SystemExit("ivy-pi: --openai-bridge requires an upstream URL")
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
                raise SystemExit("ivy-pi: --hex requires an argument")
            i += 1
            opts["parts"].append(argv[i])
        elif arg in ("-h", "--help"):
            print(__doc__)
            print("usage: ivy-pi [--setup|--check|--chat|--chat-window|--roam|--terminal|--print|-p] [--dry-run] [prompt...]")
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
    if not prompt and not opts["in_terminal"] and not opts["chat"]:
        if opts["prompt_dmenu"] or not interactive_tty:
            prompt = prompt_via_dmenu()
        else:
            try:
                prompt = input("Ask Pamela: ").strip()
            except (EOFError, KeyboardInterrupt):
                return 0
        prompt = clean_prompt(prompt)
    if not prompt and not opts["roam"] and not opts["chat"]:
        return 0

    if opts["roam"]:
        return open_roam(prompt)

    # Default from Spotlight (detached): native graphical messenger
    # (ivy-pi-chat, gaiacpp --stdio as engine).
    detached = not interactive_tty and not opts["in_terminal"] and not opts["print"]
    if opts["chat"] or (detached and not opts["terminal"]):
        ensure_setup(ai)
        if spawn_chat(prompt, window=opts["chat_window"]):
            return 0
        return open_roam(prompt)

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
        if opts["print"]:
            res = subprocess.run(gaia_command(gaia_bin, ai, base_url, prompt, mode_print=True), env=env)
            return res.returncode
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
    return open_roam(prompt)


if __name__ == "__main__":
    raise SystemExit(main())


