#!/usr/bin/env python3
"""Lemonade AI command assistant for Walker/Elephant on Arch Linux.

Queries an OpenAI-compatible Lemonade server (default http://cortana:13305),
asks for a single Arch Linux shell command + short explanation, and opens an
interactive terminal prompt requiring explicit confirmation before running.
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

DEFAULT_URL = "http://cortana:13305"
FALLBACK_MODEL = "NVIDIA-Nemotron-3.5-Lightning-30B-A3B-GGUF"

SYSTEM_PROMPT = (
    "You are an Arch Linux command assistant. The user describes a task or "
    "package to install/manage. Respond ONLY with a valid JSON object (no "
    "markdown fences, no extra prose) in this exact schema:\n"
    '{"command": "<single safe bash command for Arch Linux, or empty string if no command fits>", '
    '"explanation": "<one short sentence explaining what it does>"}\n'
    "Prefer official pacman packages (e.g. `sudo pacman -S <pkg>`), or `yay -S <pkg>` "
    "for AUR packages. Never chain destructive commands."
)


def detect_model(base_url: str) -> str:
    env_model = os.environ.get("IVY_LEMONADE_MODEL", "").strip()
    if env_model:
        return env_model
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
    return FALLBACK_MODEL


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


def ask_lemonade(base_url: str, model: str, prompt: str) -> tuple[str, str]:
    payload = {
        "model": model,
        "messages": [
            {"role": "system", "content": SYSTEM_PROMPT},
            {"role": "user", "content": prompt},
        ],
        "temperature": 0.1,
    }
    req = urllib.request.Request(
        f"{base_url}/api/v1/chat/completions",
        data=json.dumps(payload).encode("utf-8"),
        headers={"Content-Type": "application/json"},
        method="POST",
    )
    with urllib.request.urlopen(req, timeout=60) as resp:
        data = json.loads(resp.read().decode("utf-8"))
    choice = (data.get("choices") or [{}])[0]
    msg = choice.get("message") or {}
    content = msg.get("content") or ""
    return parse_assistant_reply(content)


def ask_lemonade_stream(base_url: str, model: str, prompt: str, on_thinking) -> tuple[str, str]:
    payload = {
        "model": model,
        "stream": True,
        "messages": [
            {"role": "system", "content": SYSTEM_PROMPT},
            {"role": "user", "content": prompt},
        ],
        "temperature": 0.1,
    }
    req = urllib.request.Request(
        f"{base_url}/api/v1/chat/completions",
        data=json.dumps(payload).encode("utf-8"),
        headers={"Content-Type": "application/json"},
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


def run_in_terminal(base_url: str, prompt: str) -> int:
    model = detect_model(base_url)
    print(f"\033[1;32mLemonade AI\033[0m ({model})", flush=True)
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
        command, explanation = ask_lemonade_stream(base_url, model, prompt, on_thinking)
    except KeyboardInterrupt:
        sys.stdout.write("\033[0m\nAborted.\n")
        sys.stdout.flush()
        return 130
    except urllib.error.HTTPError as err:
        detail = err.read().decode("utf-8", errors="replace")[:300]
        if saw_thinking:
            sys.stdout.write("\033[0m\n")
        print(f"\nError:   HTTP {err.code}: {detail}")
        wait_enter()
        return 1
    except Exception as err:
        if saw_thinking:
            sys.stdout.write("\033[0m\n")
        print(f"\nError:   {err}")
        wait_enter()
        return 1

    if saw_thinking:
        sys.stdout.write("\033[0m\n")
    print("\033[2m--- End of thinking ---\033[0m\n", flush=True)
    if explanation:
        print(f"Notes:   {explanation}")
    if not command:
        print("No command suggested.")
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
                "Ask Lemonade AI (e.g. install vlc)...",
            ]
        )
    if shutil.which("fuzzel"):
        candidates.append(["fuzzel", "--dmenu", "--lines", "0", "--prompt", "Lemonade AI: "])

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
    if not prompt and not dry_run and not in_terminal and (
        prompt_dmenu or not sys.stdin.isatty() or len(sys.argv) == 1
    ):
        prompt = prompt_via_dmenu()
    if not prompt:
        if dry_run:
            print("No prompt provided.", file=sys.stderr)
        return 0

    base_url = os.environ.get("IVY_LEMONADE_URL", DEFAULT_URL).rstrip("/")

    if in_terminal:
        return run_in_terminal(base_url, prompt)

    if not dry_run:
        return spawn_terminal(prompt)

    model = detect_model(base_url)
    try:
        command, explanation = ask_lemonade(base_url, model, prompt)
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
