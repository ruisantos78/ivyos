#!/usr/bin/env bash
# Ivy OS Level 1 boot experience installer:
#   - Silent boot via systemd-boot (timeout 0) + quiet splash kernel cmdline
#   - Early KMS (i915) + Plymouth Deep Graphite splash (boot & shutdown)
#   - greetd graphical login on TTY1 running Ivy + ivy-greeter (TTY2-6 stay text)
#
# Usage:
#   ./scripts/ivy-setup-boot.sh --dry-run
#   sudo ./scripts/ivy-setup-boot.sh
#   sudo ./scripts/ivy-setup-boot.sh --uninstall

set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd -- "$SCRIPT_DIR/.." && pwd)"

OPT_DIR="/opt/ivy"
PLYMOUTH_THEME_DIR="/usr/share/plymouth/themes/ivy"
BACKUP_DIR="/var/lib/ivy-boot-backups"
BOOT_FLAGS=(
    "quiet"
    "splash"
    "loglevel=3"
    "rd.udev.log_level=3"
    "vt.global_cursor_default=0"
    "i915.fastboot=1"
)

MODE="install"
DRY_RUN=0

for arg in "$@"; do
    case "$arg" in
        --dry-run) DRY_RUN=1 ;;
        --uninstall) MODE="uninstall" ;;
        -h|--help)
            sed -n '2,10p' "$0"
            exit 0
            ;;
        *)
            echo "Unknown option: $arg" >&2
            exit 2
            ;;
    esac
done

log() {
    printf '[ivy-setup-boot] %s\n' "$*"
}

run_cmd() {
    if [[ "$DRY_RUN" -eq 1 ]]; then
        printf '[dry-run] %s\n' "$*"
    else
        "$@"
    fi
}

backup_once() {
    local src="$1"
    local name
    name="$(echo "$src" | tr '/' '_' | sed 's/^_//')"
    local dst="$BACKUP_DIR/$name"
    if [[ -f "$src" && ! -f "$dst" ]]; then
        run_cmd install -d -m700 "$BACKUP_DIR"
        run_cmd cp -a "$src" "$dst"
        log "Backed up $src -> $dst"
    fi
}

restore_if_backed_up() {
    local target="$1"
    local name
    name="$(echo "$target" | tr '/' '_' | sed 's/^_//')"
    local src="$BACKUP_DIR/$name"
    if [[ -f "$src" ]]; then
        run_cmd cp -a "$src" "$target"
        log "Restored $target from $src"
    fi
}

if [[ "$DRY_RUN" -eq 0 && "$EUID" -ne 0 ]]; then
    echo "error: run this script with sudo (or pass --dry-run to preview)." >&2
    exit 1
fi

if [[ "$MODE" == "uninstall" ]]; then
    log "Reverting Ivy OS boot & greetd setup..."
    run_cmd systemctl disable greetd.service || true
    run_cmd systemctl enable getty@tty1.service || true
    run_cmd rm -f /etc/systemd/system/greetd.service.d/ivy-plymouth.conf
    run_cmd rm -f /etc/polkit-1/rules.d/50-ivy-greeter-power.rules
    run_cmd rm -f /etc/ivy/greeter.toml
    restore_if_backed_up /etc/greetd/config.toml
    restore_if_backed_up /etc/mkinitcpio.conf
    restore_if_backed_up /etc/kernel/cmdline
    if [[ -d "$BACKUP_DIR" ]]; then
        for bkp in "$BACKUP_DIR"/etc_mkinitcpio.d_*.preset; do
            [[ -f "$bkp" ]] || continue
            orig_name="${bkp##*/etc_mkinitcpio.d_}"
            run_cmd cp -a "$bkp" "/etc/mkinitcpio.d/$orig_name"
            log "Restored /etc/mkinitcpio.d/$orig_name"
        done
    fi
    restore_if_backed_up /boot/loader/loader.conf
    if [[ -d "$BACKUP_DIR" ]]; then
        for bkp in "$BACKUP_DIR"/boot_loader_entries_*.conf; do
            [[ -f "$bkp" ]] || continue
            orig_name="${bkp##*/boot_loader_entries_}"
            run_cmd cp -a "$bkp" "/boot/loader/entries/$orig_name"
            log "Restored /boot/loader/entries/$orig_name"
        done
    fi
    run_cmd systemctl daemon-reload
    if command -v mkinitcpio >/dev/null 2>&1; then
        run_cmd mkinitcpio -P
    fi
    log "Done. Reboot to return to the previous boot/TTY configuration."
    exit 0
fi

# --- INSTALL ---
log "1/8 Installing plymouth and greetd via pacman..."
run_cmd pacman -S --needed --noconfirm plymouth greetd

log "2/8 Installing ivy-greeter binary, session wrapper, and branding assets into $OPT_DIR..."
run_cmd install -d "$OPT_DIR"
if [[ "$DRY_RUN" -eq 1 || -x "$REPO_ROOT/target/release/ivy-greeter" ]]; then
    run_cmd install -m755 "$REPO_ROOT/target/release/ivy-greeter" "$OPT_DIR/ivy-greeter"
else
    echo "error: $REPO_ROOT/target/release/ivy-greeter not found; run 'make apps' first." >&2
    exit 1
fi
run_cmd install -m755 "$REPO_ROOT/scripts/ivy-greeter-session.sh" "$OPT_DIR/ivy-greeter-session"
run_cmd install -m644 "$REPO_ROOT/branding/ivy-login-wallpaper.png" "$OPT_DIR/login-wallpaper.png"
run_cmd install -m644 "$REPO_ROOT/branding/ivy-avatar-pamela.png" "$OPT_DIR/avatar-pamela.png"
if [[ -f "$REPO_ROOT/branding/ivy-wallpaper-gotham.png" ]]; then
    run_cmd install -m644 "$REPO_ROOT/branding/ivy-wallpaper-gotham.png" "$OPT_DIR/wallpaper-gotham.png"
fi
if [[ -f "$REPO_ROOT/branding/ivy-boot-splash.bmp" ]]; then
    run_cmd install -m644 "$REPO_ROOT/branding/ivy-boot-splash.bmp" "$OPT_DIR/splash-ivy.bmp"
fi

log "3/8 Installing Plymouth theme 'ivy' into $PLYMOUTH_THEME_DIR..."
run_cmd install -d "$PLYMOUTH_THEME_DIR"
run_cmd install -m644 "$REPO_ROOT/plymouth/ivy/ivy.plymouth" "$PLYMOUTH_THEME_DIR/ivy.plymouth"
run_cmd install -m644 "$REPO_ROOT/plymouth/ivy/ivy.script" "$PLYMOUTH_THEME_DIR/ivy.script"
run_cmd install -m644 "$REPO_ROOT/plymouth/ivy/progress_box.png" "$PLYMOUTH_THEME_DIR/progress_box.png"
run_cmd install -m644 "$REPO_ROOT/plymouth/ivy/progress_bar.png" "$PLYMOUTH_THEME_DIR/progress_bar.png"
run_cmd install -m644 "$REPO_ROOT/branding/ivy-boot-logo.png" "$PLYMOUTH_THEME_DIR/logo.png"

log "4/8 Setting default Plymouth theme to 'ivy'..."
run_cmd plymouth-set-default-theme ivy

log "5/8 Updating /etc/mkinitcpio.conf, UKI cmdline/splash (if present), and rebuilding initramfs..."
backup_once /etc/mkinitcpio.conf
if [[ "$DRY_RUN" -eq 1 ]]; then
    printf '[dry-run] Ensure i915 is in MODULES=(...) in /etc/mkinitcpio.conf\n'
    printf '[dry-run] Ensure plymouth is in HOOKS=(...) after kms (or udev) in /etc/mkinitcpio.conf\n'
    if [[ -f /etc/kernel/cmdline ]]; then
        printf '[dry-run] Backup /etc/kernel/cmdline and append missing flags: %s\n' "${BOOT_FLAGS[*]}"
    fi
    shopt -s nullglob
    for preset in /etc/mkinitcpio.d/*.preset; do
        if grep -qE '^[[:space:]]*default_uki=' "$preset"; then
            printf '[dry-run] Backup %s and set default_options --splash %s/splash-ivy.bmp\n' "$preset" "$OPT_DIR"
        fi
    done
    shopt -u nullglob
else
    python3 - <<'PY'
import pathlib, re

p = pathlib.Path("/etc/mkinitcpio.conf")
text = p.read_text()

# Ensure i915 in MODULES=(...)
def add_i915(match):
    items = match.group(1).split()
    if "i915" not in items:
        items.insert(0, "i915")
    return f"MODULES=({' '.join(items)})"

new_text, n = re.subn(r'^MODULES=\(([^)]*)\)', add_i915, text, count=1, flags=re.M)
if n == 0:
    new_text = "MODULES=(i915)\n" + text

# Ensure plymouth right after kms (fallback: after udev)
def add_plymouth(match):
    items = match.group(1).split()
    if "plymouth" not in items:
        if "kms" in items:
            items.insert(items.index("kms") + 1, "plymouth")
        elif "udev" in items:
            items.insert(items.index("udev") + 1, "plymouth")
        else:
            items.append("plymouth")
    return f"HOOKS=({' '.join(items)})"

new_text, n = re.subn(r'^HOOKS=\(([^)]*)\)', add_plymouth, new_text, count=1, flags=re.M)
if n == 0:
    raise SystemExit("Could not find HOOKS=(...) in /etc/mkinitcpio.conf")

p.write_text(new_text)
PY

    if [[ -f /etc/kernel/cmdline ]]; then
        backup_once /etc/kernel/cmdline
        python3 - "${BOOT_FLAGS[@]}" <<'PY'
import pathlib, sys
p = pathlib.Path("/etc/kernel/cmdline")
flags = sys.argv[1:]
tokens = p.read_text().split()
for f in flags:
    if f not in tokens:
        tokens.append(f)
p.write_text(" ".join(tokens) + "\n")
PY
        log "Updated UKI kernel cmdline: /etc/kernel/cmdline"
    fi

    shopt -s nullglob
    presets=(/etc/mkinitcpio.d/*.preset)
    shopt -u nullglob
    for preset in "${presets[@]}"; do
        if grep -qE '^[[:space:]]*default_uki=' "$preset"; then
            backup_once "$preset"
            python3 - "$preset" "$OPT_DIR/splash-ivy.bmp" <<'PY'
import pathlib, re, sys
p = pathlib.Path(sys.argv[1])
splash_path = sys.argv[2]
text = p.read_text()

def patch_options(match):
    opts = match.group(1)
    if re.search(r'--splash\s+\S+', opts):
        opts = re.sub(r'--splash\s+\S+', f'--splash {splash_path}', opts)
    else:
        opts = (opts.strip() + f' --splash {splash_path}').strip()
    return f'default_options="{opts}"'

new_text, n = re.subn(r'^default_options="([^"]*)"', patch_options, text, count=1, flags=re.M)
if n == 0:
    new_text = re.sub(
        r'^(default_uki=.*)$',
        rf'\1\ndefault_options="--splash {splash_path}"',
        text,
        count=1,
        flags=re.M,
    )
p.write_text(new_text)
PY
            log "Updated UKI preset splash: $preset -> $OPT_DIR/splash-ivy.bmp"
        fi
    done
fi
run_cmd mkinitcpio -P

log "6/8 Configuring systemd-boot silent boot (timeout 0 + quiet splash cmdline)..."
if [[ "$DRY_RUN" -eq 1 ]]; then
    printf '[dry-run] Set timeout 0 in /boot/loader/loader.conf (with backup)\n'
    printf '[dry-run] Append missing flags to primary /boot/loader/entries/*.conf: %s\n' "${BOOT_FLAGS[*]}"
else
    if [[ -f /boot/loader/loader.conf ]]; then
        backup_once /boot/loader/loader.conf
        python3 - <<'PY'
import pathlib, re
p = pathlib.Path("/boot/loader/loader.conf")
text = p.read_text()
if re.search(r'^timeout\s+', text, flags=re.M):
    text = re.sub(r'^timeout\s+.*$', 'timeout 0', text, flags=re.M)
else:
    text = text.rstrip("\n") + "\ntimeout 0\n"
p.write_text(text)
PY
    else
        log "Warning: /boot/loader/loader.conf not found; skipping timeout update."
    fi

    shopt -s nullglob
    entries=(/boot/loader/entries/*.conf)
    shopt -u nullglob
    updated_entries=0
    for entry in "${entries[@]}"; do
        [[ "$entry" == *fallback*.conf ]] && continue
        backup_once "$entry"
        python3 - "$entry" "${BOOT_FLAGS[@]}" <<'PY'
import pathlib, re, sys
p = pathlib.Path(sys.argv[1])
flags = sys.argv[2:]
text = p.read_text()

def patch_options(match):
    tokens = match.group(1).split()
    for f in flags:
        if f not in tokens:
            tokens.append(f)
    return "options " + " ".join(tokens)

new_text, n = re.subn(r'^options\s+(.*)$', patch_options, text, count=1, flags=re.M)
if n == 0:
    new_text = text.rstrip("\n") + "\noptions " + " ".join(flags) + "\n"
p.write_text(new_text)
PY
        log "Updated boot entry: $entry"
        updated_entries=$((updated_entries + 1))
    done
    if [[ "$updated_entries" -eq 0 ]]; then
        log "Warning: no non-fallback systemd-boot entries found in /boot/loader/entries/ (UKI systems use /etc/kernel/cmdline instead)."
    fi
fi

log "7/8 Installing greetd, Ivy greeter config, systemd drop-in, and polkit power rule..."
backup_once /etc/greetd/config.toml
run_cmd install -d /etc/ivy /etc/greetd /etc/systemd/system/greetd.service.d /etc/polkit-1/rules.d
run_cmd install -m644 "$REPO_ROOT/system/greetd/greeter.toml" /etc/ivy/greeter.toml
run_cmd install -m644 "$REPO_ROOT/system/greetd/config.toml" /etc/greetd/config.toml
run_cmd install -m644 "$REPO_ROOT/system/greetd/ivy-plymouth.conf" /etc/systemd/system/greetd.service.d/ivy-plymouth.conf
run_cmd install -m644 "$REPO_ROOT/system/polkit/50-ivy-greeter-power.rules" /etc/polkit-1/rules.d/50-ivy-greeter-power.rules

log "8/8 Adding 'greeter' user to hardware groups and enabling greetd on TTY1..."
for grp in video input seat; do
    if getent group "$grp" >/dev/null 2>&1; then
        if id greeter >/dev/null 2>&1 || [[ "$DRY_RUN" -eq 1 ]]; then
            run_cmd usermod -aG "$grp" greeter
        fi
    fi
done
run_cmd systemctl daemon-reload
run_cmd systemctl disable getty@tty1.service
run_cmd systemctl enable greetd.service

log "Setup complete! Reboot to experience silent boot -> Plymouth -> Ivy greeter on TTY1 -> Ivy."
log "TTY2-6 remain standard text consoles (Ctrl+Alt+F2..F6)."
