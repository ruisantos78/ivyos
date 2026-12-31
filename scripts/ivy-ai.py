#!/usr/bin/env python3
"""Pamela — AI command assistant for Ivy (Walker/Elephant) on Linux.

Queries an OpenAI-compatible chat completions endpoint configured via
~/.config/ivy/ai.json (or IVY_AI_URL / IVY_AI_API_KEY / IVY_AI_MODEL),
asks for a single shell command for this distro + short explanation, and
opens an interactive terminal prompt requiring explicit confirmation
before running.
"""

import json
import os
import re
import shutil
import subprocess
import sys
import time
import urllib.error
import urllib.request

DEFAULT_URL = "https://www.freeai.com/api/v1"
DEFAULT_MODEL = "auto/coding:free"
CONFIG_PATH = os.path.join(
    os.environ.get("XDG_CONFIG_HOME") or os.path.expanduser("~/.config"),
    "ivy",
    "ai.json",
)
SKILLS_DIR = os.path.join(
    os.environ.get("XDG_CONFIG_HOME") or os.path.expanduser("~/.config"),
    "ivy",
    "skills",
)

IVY_SKILLS: list[str] = [
    "- ivy-wallpaper <image_path>: Set/reload desktop wallpaper. Run detached: `setsid -f ivy-wallpaper <image_path> >/dev/null 2>&1`.",
    "- ivy-network-menu --wifi: Open Ivy's Wi-Fi menu popover. Run detached: `setsid -f ivy-network-menu --wifi >/dev/null 2>&1`.",
    "- ivy-network-menu --bluetooth: Open Ivy's Bluetooth menu popover. Run detached: `setsid -f ivy-network-menu --bluetooth >/dev/null 2>&1`.",
    "- ivy-control-center: Open Ivy's Control Center panel. Run detached: `setsid -f ivy-control-center >/dev/null 2>&1`.",
    "- ivy-launchpad: Open Ivy's fullscreen app Launchpad. Run detached: `setsid -f ivy-launchpad >/dev/null 2>&1`.",
    "- ivy-app-menu: Open active application menu dropdown. Run detached: `setsid -f ivy-app-menu >/dev/null 2>&1`.",
    "- ivy-spotlight: Open Spotlight launcher. Run detached: `setsid -f ivy-spotlight >/dev/null 2>&1`.",
    "- ivy-settings: Open Ivy OS visual Settings app (Wi-Fi, Bluetooth, Display, Sound, Wallpaper, Spaces, Keyboard, Trackpad, Apps, Pamela AI, General). Run detached: `setsid -f ivy-settings >/dev/null 2>&1`.",
    "- ivy ctl <cmd>: Control the running Ivy compositor (no setsid needed). Commands: `toggle-overview` (Mission Control), `window minimize`, `window close`, `window toggle-fullscreen`, `reload-config`, `quit`.",
]


def load_extra_skills() -> list[str]:
    if not os.path.isdir(SKILLS_DIR):
        return []
    extras: list[str] = []
    try:
        entries = sorted(os.listdir(SKILLS_DIR))
    except OSError:
        return []
    for name in entries:
        if not name.endswith(".md"):
            continue
        path = os.path.join(SKILLS_DIR, name)
        try:
            with open(path, "r", encoding="utf-8") as fh:
                content = fh.read().strip()
        except OSError:
            continue
        if content:
            extras.append(content)
    return extras


def detect_distro(os_release_path: str = "/etc/os-release") -> dict[str, str]:
    """Identify the host distro from /etc/os-release (for the prompt)."""
    info: dict[str, str] = {}
    try:
        with open(os_release_path, "r", encoding="utf-8") as fh:
            for raw_line in fh:
                line = raw_line.strip()
                if not line or line.startswith("#") or "=" not in line:
                    continue
                key, value = line.split("=", 1)
                info[key.strip()] = value.strip().strip('"')
    except OSError:
        pass

    distro_id = (info.get("ID") or "").lower()
    id_like = (info.get("ID_LIKE") or "").lower().split()
    pretty = info.get("PRETTY_NAME") or info.get("NAME") or "Linux"

    if distro_id == "arch" or "arch" in id_like:
        family = "arch"
    elif distro_id in ("debian", "ubuntu") or "debian" in id_like or "ubuntu" in id_like:
        family = "debian"
    elif shutil.which("pacman") is not None:
        family = "arch"
    elif shutil.which("apt-get") is not None:
        family = "debian"
    else:
        family = "unknown"
    return {"id": distro_id, "pretty": pretty, "family": family}


def build_system_prompt() -> str:
    distro = detect_distro()
    pretty = distro["pretty"]
    if distro["family"] == "arch":
        pkg_guidance = (
            f"The system is {pretty} (Arch Linux). For packages, prefer official "
            "pacman packages (e.g. `sudo pacman -S <pkg>`), or `yay -S <pkg>` "
            "for AUR packages."
        )
    elif distro["family"] == "debian":
        pkg_guidance = (
            f"The system is {pretty} (Debian-based). NEVER suggest pacman, "
            "yay, paru or AUR packages - they do not exist here. For packages "
            "use apt with Debian package names (which often differ from Arch, "
            "e.g. `network-manager`, `python3`, `fonts-dejavu-core`): "
            "`sudo apt-get update && sudo apt-get install -y <pkg>`, search "
            "with `apt-cache search <pkg>`, list installed packages with "
            "`dpkg -l`. If a package is not in apt, suggest the vendor .deb "
            "or building from source instead."
        )
    else:
        pkg_guidance = (
            f"The system is {pretty}. Use that distro's own package manager "
            "and conventions; do not assume pacman/apt/yay specifics you "
            "cannot support from the distro name."
        )
    skills_block = "\n".join(IVY_SKILLS)
    extras = load_extra_skills()
    if extras:
        skills_block = skills_block + "\n\nAdditional user skills:\n" + "\n\n".join(extras)
    return (
        f"You are Pamela, the AI command assistant for Ivy (a macOS-style "
        f"Wayland desktop on {pretty}). The user describes a task, Ivy action, or "
        "package to install/manage. Respond ONLY with a valid JSON object (no "
        "markdown fences, no extra prose) in this exact schema:\n"
        '{"command": "<single safe bash command for this system / Ivy, or empty string if no command fits>", '
        '"explanation": "<one short sentence explaining what it does>"}\n'
        "When the user asks to control Ivy or open an Ivy app, prefer the matching "
        "Ivy skill below:\n"
        f"{skills_block}\n"
        f"{pkg_guidance} Never chain destructive commands."
    )


def load_config() -> tuple[str, str, str]:
    data: dict = {}
    try:
        with open(CONFIG_PATH, "r", encoding="utf-8") as fh:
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
        or DEFAULT_URL
    ).strip().rstrip("/")

    api_key = (
        os.environ.get("IVY_AI_API_KEY")
        or data.get("api_key")
        or data.get("apiKey")
        or ""
    ).strip()

    model = (
        os.environ.get("IVY_AI_MODEL")
        or os.environ.get("IVY_LEMONADE_MODEL")
        or data.get("model")
        or DEFAULT_MODEL
    ).strip()

    return base_url, api_key, model


def chat_completions_url(base_url: str) -> str:
    url = base_url.rstrip("/")
    if url.endswith("/chat/completions"):
        return url
    if url.endswith("/v1"):
        return f"{url}/chat/completions"
    return f"{url}/api/v1/chat/completions"


def build_headers(api_key: str, stream: bool = False) -> dict[str, str]:
    headers = {
        "Content-Type": "application/json",
        "User-Agent": "ivy-ai/1.0",
        "Accept": "text/event-stream" if stream else "application/json",
    }
    if api_key:
        headers["Authorization"] = f"Bearer {api_key}"
    return headers


def detect_model(base_url: str, configured_model: str = "") -> str:
    if configured_model and configured_model.lower() != "auto":
        return configured_model
    try:
        with urllib.request.urlopen(f"{base_url}/api/v1/health", timeout=3) as resp:
            data = json.loads(resp.read().decode("utf-8"))
        loaded = data.get("model_loaded")
        if isinstance(loaded, str) and loaded.strip():
            return loaded.strip()
        all_loaded = data.get("all_models_loaded") or []
        for entry in all_loaded:
            if entry.get("type") == "llm" and entry.get("model_name"):
                return str(entry["model_name"])
    except Exception:
        pass
    return DEFAULT_MODEL


def parse_assistant_reply(raw: str) -> tuple[str, str]:
    # Strip <think>...</think> blocks emitted by reasoning models.
    cleaned = re.sub(r"<think>.*?</think>", "", raw, flags=re.DOTALL).strip()
    # Strip optional ```json ... ``` fences.
    fence = re.search(r"```(?:json)?\s*(.*?)\s*```", cleaned, flags=re.DOTALL)
    candidate = fence.group(1).strip() if fence else cleaned

    # Try parsing JSON directly or extracting the first {...} object.
    for text in (candidate,):
        try:
            obj = json.loads(text)
            if isinstance(obj, dict):
                return (
                    str(obj.get("command", "")).strip(),
                    str(obj.get("explanation", "")).strip(),
                )
        except json.JSONDecodeError:
            pass

    brace = re.search(r"\{.*\}", cleaned, flags=re.DOTALL)
    if brace:
        try:
            obj = json.loads(brace.group(0))
            if isinstance(obj, dict):
                return (
                    str(obj.get("command", "")).strip(),
                    str(obj.get("explanation", "")).strip(),
                )
        except json.JSONDecodeError:
            pass

    # Fallback: treat first non-empty line as command if it looks like one.
    lines = [ln.strip() for ln in cleaned.splitlines() if ln.strip()]
    if lines:
        return lines[0], "Model returned plain text (review carefully before running)."
    return "", "Model returned an empty response."


def ask_assistant(base_url: str, api_key: str, model: str, prompt: str) -> tuple[str, str]:
    payload = {
        "model": model,
        "messages": [
            {"role": "system", "content": build_system_prompt()},
            {"role": "user", "content": prompt},
        ],
        "temperature": 0.1,
    }
    req = urllib.request.Request(
        chat_completions_url(base_url),
        data=json.dumps(payload).encode("utf-8"),
        headers=build_headers(api_key, stream=False),
        method="POST",
    )
    with urllib.request.urlopen(req, timeout=60) as resp:
        data = json.loads(resp.read().decode("utf-8"))
    choice = (data.get("choices") or [{}])[0]
    msg = choice.get("message") or {}
    content = msg.get("content") or ""
    return parse_assistant_reply(content)


def ask_assistant_stream(
    base_url: str, api_key: str, model: str, prompt: str, on_thinking
) -> tuple[str, str]:
    payload = {
        "model": model,
        "stream": True,
        "messages": [
            {"role": "system", "content": build_system_prompt()},
            {"role": "user", "content": prompt},
        ],
        "temperature": 0.1,
    }
    req = urllib.request.Request(
        chat_completions_url(base_url),
        data=json.dumps(payload).encode("utf-8"),
        headers=build_headers(api_key, stream=True),
        method="POST",
    )
    content_parts: list[str] = []
    in_think = False
    pending = ""

    with urllib.request.urlopen(req, timeout=120) as resp:
        for raw_line in resp:
            line = raw_line.decode("utf-8", errors="replace").strip()
            if not line.startswith("data:"):
                continue
            data_str = line[5:].strip()
            if data_str == "[DONE]":
                break
            try:
                chunk = json.loads(data_str)
            except json.JSONDecodeError:
                continue
            delta = (chunk.get("choices") or [{}])[0].get("delta") or {}

            reasoning = delta.get("reasoning_content") or delta.get("reasoning")
            if isinstance(reasoning, str) and reasoning:
                on_thinking(reasoning)

            piece = delta.get("content")
            if isinstance(piece, str) and piece:
                content_parts.append(piece)
                # Also stream inline <think>...</think> blocks emitted inside content.
                pending += piece
                while pending:
                    if in_think:
                        end_idx = pending.find("</think>")
                        if end_idx != -1:
                            if end_idx > 0:
                                on_thinking(pending[:end_idx])
                            pending = pending[end_idx + len("</think>") :]
                            in_think = False
                        elif len(pending) > len("</think>"):
                            flush_len = len(pending) - len("</think>")
                            on_thinking(pending[:flush_len])
                            pending = pending[flush_len:]
                            break
                        else:
                            break
                    else:
                        start_idx = pending.find("<think>")
                        if start_idx != -1:
                            pending = pending[start_idx + len("<think>") :]
                            in_think = True
                        elif "<" in pending:
                            pending = pending[pending.rfind("<") :]
                            if len(pending) > len("<think>"):
                                pending = ""
                            break
                        else:
                            pending = ""
                            break

    return parse_assistant_reply("".join(content_parts))


def wait_enter() -> None:
    try:
        input("\nPress Enter to close...")
    except EOFError:
        pass


def run_in_terminal(
    base_url: str,
    api_key: str,
    model: str,
    prompt: str,
    wait_at_end: bool = True,
) -> int:
    model = detect_model(base_url, model)
    print(f"\033[1;32mPamela\033[0m ({model})", flush=True)
    print(f"Request: {prompt}\n", flush=True)
    print("\033[2m--- Thinking (Ctrl+C to abort) ---\033[0m", flush=True)

    saw_thinking = False

    def on_thinking(piece: str) -> None:
        nonlocal saw_thinking
        if not saw_thinking:
            sys.stdout.write("\033[2m")
            saw_thinking = True
        sys.stdout.write(piece)
        sys.stdout.flush()

    try:
        command, explanation = ask_assistant_stream(base_url, api_key, model, prompt, on_thinking)
    except KeyboardInterrupt:
        sys.stdout.write("\033[0m\nAborted.\n")
        sys.stdout.flush()
        return 130
    except urllib.error.HTTPError as err:
        detail = err.read().decode("utf-8", errors="replace")[:300]
        if saw_thinking:
            sys.stdout.write("\033[0m\n")
        print(f"\nError:   HTTP {err.code}: {detail}")
        if wait_at_end:
            wait_enter()
        return 1
    except Exception as err:
        if saw_thinking:
            sys.stdout.write("\033[0m\n")
        print(f"\nError:   {err}")
        if wait_at_end:
            wait_enter()
        return 1

    if saw_thinking:
        sys.stdout.write("\033[0m\n")
    print("\033[2m--- End of thinking ---\033[0m\n", flush=True)
    if explanation:
        print(f"Notes:   {explanation}")
    if not command:
        print("No command suggested.")
        if wait_at_end:
            wait_enter()
        return 0

    print(f"\033[1;33mCommand:\033[0m {command}\n", flush=True)
    try:
        ans = input("Run this command? [y/N]: ").strip().lower()
    except (EOFError, KeyboardInterrupt):
        ans = ""

    if ans in ("y", "yes"):
        print(flush=True)
        res = subprocess.run(["sh", "-c", command])
        print(f"\nExit status: {res.returncode}")
    else:
        print("Cancelled.")

    if wait_at_end:
        wait_enter()
    return 0


def spawn_terminal(prompt: str) -> int:
    terminal = os.environ.get("IVY_TERMINAL", "foot").strip() or "foot"
    script_path = os.path.abspath(__file__)
    prompt_hex = prompt.encode("utf-8").hex()
    os.execvp(
        terminal,
        [terminal, "-e", sys.executable, script_path, "--in-terminal", "--hex", prompt_hex],
    )
    return 0


def prompt_via_dmenu() -> str:
    # Let Walker finish closing the main launcher overlay before opening input.
    time.sleep(0.15)
    candidates = []
    if shutil.which("walker"):
        candidates.append(
            [
                "walker",
                "--dmenu",
                "--inputonly",
                "-p",
                "Ask Pamela (e.g. install vlc)...",
            ]
        )
    if shutil.which("fuzzel"):
        candidates.append(["fuzzel", "--dmenu", "--lines", "0", "--prompt", "Pamela: "])

    for cmd in candidates:
        try:
            res = subprocess.run(cmd, capture_output=True, text=True)
            if res.returncode == 0:
                return res.stdout.strip()
            # Non-zero exit from a working dmenu usually means user pressed Escape.
            return ""
        except Exception:
            continue
    return ""


def parse_args(argv: list[str]) -> tuple[bool, bool, bool, str]:
    dry_run = False
    in_terminal = False
    prompt_dmenu = False
    hex_mode = False
    parts: list[str] = []
    i = 0
    while i < len(argv):
        arg = argv[i]
        if arg == "--dry-run":
            dry_run = True
        elif arg == "--in-terminal":
            in_terminal = True
        elif arg == "--prompt-dmenu":
            prompt_dmenu = True
        elif arg == "--hex":
            hex_mode = True
            if i + 1 >= len(argv):
                raise SystemExit("ivy-ai: --hex requires an argument")
            i += 1
            parts.append(argv[i])
        else:
            parts.append(arg)
        i += 1

    if hex_mode:
        raw_hex = "".join(parts).strip()
        if not raw_hex:
            return dry_run, in_terminal, prompt_dmenu, ""
        prompt = bytes.fromhex(raw_hex).decode("utf-8", errors="replace").strip()
    else:
        prompt = " ".join(parts).strip()
    return dry_run, in_terminal, prompt_dmenu, prompt


def main() -> int:
    dry_run, in_terminal, prompt_dmenu, prompt = parse_args(sys.argv[1:])
    interactive_tty = sys.stdin.isatty() and sys.stdout.isatty()
    if not prompt and not dry_run and not in_terminal:
        if prompt_dmenu or not interactive_tty:
            prompt = prompt_via_dmenu()
        else:
            try:
                prompt = input("Ask Pamela: ").strip()
            except (EOFError, KeyboardInterrupt):
                return 0
    if not prompt:
        if dry_run:
            print("No prompt provided.", file=sys.stderr)
        return 0

    base_url, api_key, configured_model = load_config()

    if in_terminal:
        return run_in_terminal(base_url, api_key, configured_model, prompt, wait_at_end=True)

    if not dry_run:
        if interactive_tty and not prompt_dmenu:
            return run_in_terminal(base_url, api_key, configured_model, prompt, wait_at_end=False)
        return spawn_terminal(prompt)

    model = detect_model(base_url, configured_model)
    try:
        command, explanation = ask_assistant(base_url, api_key, model, prompt)
    except urllib.error.HTTPError as err:
        detail = err.read().decode("utf-8", errors="replace")[:300]
        print(f"HTTP error {err.code}: {detail}", file=sys.stderr)
        return 1
    except Exception as err:
        print(f"Error contacting {base_url}: {err}", file=sys.stderr)
        return 1

    print(f"model: {model}")
    print(f"command: {command}")
    print(f"explanation: {explanation}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
