#!/usr/bin/env python3
"""Compatibility shim: Pamela (`ivy-ai`) was replaced by Ivy Pi.

The old one-shot command suggester is gone; requests now go to the Pi
coding agent with the FreeAI provider and the arch-linux MCP server.
This shim forwards every argument to `ivy-pi.py` (sibling in the repo,
or the installed `ivy-pi` on PATH) so existing aliases (`pamela`, `pam`),
scripts, and ivy-settings installs keep working.

Deprecated: use `ivy-pi` directly.
"""

import os
import runpy
import shutil
import sys


def main() -> int:
    sibling = os.path.join(os.path.dirname(os.path.realpath(__file__)), "ivy-pi.py")
    if os.path.isfile(sibling):
        sys.argv[0] = sibling
        runpy.run_path(sibling, run_name="__main__")
        return 0
    installed = shutil.which("ivy-pi")
    if installed:
        os.execv(installed, [installed] + sys.argv[1:])
    print("ivy-ai: ivy-pi not found (Pamela was replaced by Ivy Pi); "
          "install scripts/ivy-pi.py as `ivy-pi`.", file=sys.stderr)
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
