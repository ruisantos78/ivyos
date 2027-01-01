CC          ?= gcc
CFLAGS      ?= -O2 -Wall -Wextra
SUDO        ?= sudo
OPT_DIR     ?= /opt/ivy
LOCAL_BIN   ?= $(HOME)/.local/bin
USER_BIN    ?= $(HOME)/bin
LOCAL_APPS  ?= $(HOME)/.local/share/applications
LOCAL_ICONS ?= $(HOME)/.local/share/icons/hicolor/scalable/apps
SYS_ICONS   ?= /usr/share/icons/hicolor/scalable/apps
OUT_DIR     := target/release

COMPANION_BINS := ivy-app-menu ivy-askpass ivy-control-center ivy-greeter ivy-launchpad ivy-network-menu ivy-pi-chat ivy-screenshot ivy-settings ivy-wallpaper

.DEFAULT_GOAL := help
.PHONY: all build build-ivy apps install-user install-boot update update-all upgrade clean help

all: build

build: build-ivy apps

build-ivy:
	@# Prefer a rustup cargo in ~/.cargo/bin when its rustc is at least
	@# as new as the one on PATH, so a newer rustup toolchain is picked
	@# automatically even when ~/.cargo/bin is not on PATH. On Arch rolling
	@# this is a no-op when the system cargo is equally new or newer.
	@cargo_bin=cargo; \
	 rustup_rustc="$(HOME)/.cargo/bin/rustc"; \
	 if [ -x "$(HOME)/.cargo/bin/cargo" ] && [ -x "$$rustup_rustc" ]; then \
		path_v=$$(rustc --version 2>/dev/null | awk '{print $$2}'); \
		up_v=$$( $(HOME)/.cargo/bin/rustc --version 2>/dev/null | awk '{print $$2}'); \
		newest=$$(printf '%s\n' "$$path_v" "$$up_v" | sort -V 2>/dev/null | tail -n 1); \
		if [ -n "$$newest" ] && [ "$$newest" = "$$up_v" ]; then \
			cargo_bin="$(HOME)/.cargo/bin/cargo"; \
		fi; \
	 fi; \
	 echo "cargo: $$cargo_bin"; \
	 $$cargo_bin build --release

apps:
	mkdir -p $(OUT_DIR)
	$(CC) $(CFLAGS) tools/ivy-app-menu.c -o $(OUT_DIR)/ivy-app-menu \
		$$(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0)
	$(CC) $(CFLAGS) tools/ivy-askpass.c -o $(OUT_DIR)/ivy-askpass \
		$$(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0)
	$(CC) $(CFLAGS) tools/ivy-control-center.c -o $(OUT_DIR)/ivy-control-center \
		$$(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0) -lm
	$(CC) $(CFLAGS) tools/ivy-greeter.c -o $(OUT_DIR)/ivy-greeter \
		$$(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0 json-glib-1.0) -lm
	$(CC) $(CFLAGS) tools/ivy-launchpad.c -o $(OUT_DIR)/ivy-launchpad \
		$$(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0 gio-unix-2.0)
	$(CC) $(CFLAGS) tools/ivy-network-menu.c -o $(OUT_DIR)/ivy-network-menu \
		$$(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0 gio-unix-2.0)
	$(CC) $(CFLAGS) tools/ivy-pi-chat.c -o $(OUT_DIR)/ivy-pi-chat \
		$$(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0 gio-unix-2.0 json-glib-1.0)
	$(CC) $(CFLAGS) tools/ivy-screenshot.c -o $(OUT_DIR)/ivy-screenshot \
		$$(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0) -lm
	@if [ -f tools/ivy-settings.c ]; then \
		echo "$(CC) $(CFLAGS) tools/ivy-settings.c -o $(OUT_DIR)/ivy-settings ..."; \
		$(CC) $(CFLAGS) tools/ivy-settings.c -o $(OUT_DIR)/ivy-settings \
			$$(pkg-config --cflags --libs gtk+-3.0 gio-unix-2.0 json-glib-1.0); \
	fi
	$(CC) $(CFLAGS) tools/ivy-wallpaper.c -o $(OUT_DIR)/ivy-wallpaper \
		$$(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0) -lm

install-user: apps
	install -d $(LOCAL_BIN) $(USER_BIN)
	@for bin in $(COMPANION_BINS); do \
		if [ -x "$(OUT_DIR)/$$bin" ]; then \
			echo "install -m755 $(OUT_DIR)/$$bin $(LOCAL_BIN)/$$bin"; \
			install -m755 "$(OUT_DIR)/$$bin" "$(LOCAL_BIN)/$$bin"; \
		fi; \
	done
	install -m755 scripts/ivy-launch.sh $(USER_BIN)/ivy-launch
	@if [ -f scripts/ivy-spotlight.sh ]; then \
		echo "install -m755 scripts/ivy-spotlight.sh $(LOCAL_BIN)/ivy-spotlight"; \
		install -m755 scripts/ivy-spotlight.sh $(LOCAL_BIN)/ivy-spotlight; \
	fi
	@if [ -f scripts/ivy-pi.py ]; then \
		echo "install -m755 scripts/ivy-pi.py $(LOCAL_BIN)/ivy-pi"; \
		install -m755 scripts/ivy-pi.py $(LOCAL_BIN)/ivy-pi; \
		echo "install -m755 scripts/ivy-ai.py $(LOCAL_BIN)/ivy-ai (Pamela shim)"; \
		install -m755 scripts/ivy-ai.py $(LOCAL_BIN)/ivy-ai; \
		echo "ln -sf ivy-pi $(LOCAL_BIN)/pamela"; \
		ln -sf ivy-pi "$(LOCAL_BIN)/pamela"; \
		echo "ln -sf ivy-pi $(LOCAL_BIN)/pam"; \
		ln -sf ivy-pi "$(LOCAL_BIN)/pam"; \
		echo "install -Dm644 pi/AGENTS.md pi/APPEND_SYSTEM.md pi/skills/ivy-arch-agent/SKILL.md pi/extensions/ivy-ask-user.ts $(HOME)/.local/share/ivy/pi/..."; \
		install -Dm644 pi/AGENTS.md "$(HOME)/.local/share/ivy/pi/AGENTS.md"; \
		install -Dm644 pi/APPEND_SYSTEM.md "$(HOME)/.local/share/ivy/pi/APPEND_SYSTEM.md"; \
		install -Dm644 pi/skills/ivy-arch-agent/SKILL.md "$(HOME)/.local/share/ivy/pi/skills/ivy-arch-agent/SKILL.md"; \
		install -Dm644 pi/extensions/ivy-ask-user.ts "$(HOME)/.local/share/ivy/pi/extensions/ivy-ask-user.ts"; \
		install -Dm755 scripts/ivy-sudo-askpass-shim.sh "$(HOME)/.local/share/ivy/pi/bin/sudo"; \
	fi
	@if [ -f resources/ivy-settings.svg ]; then \
		echo "install -Dm644 resources/ivy-settings.svg $(LOCAL_ICONS)/ivy-settings.svg"; \
		install -Dm644 resources/ivy-settings.svg "$(LOCAL_ICONS)/ivy-settings.svg"; \
		gtk-update-icon-cache -f "$(HOME)/.local/share/icons/hicolor" 2>/dev/null || true; \
	fi
	@if [ -f resources/ivy-settings.desktop ]; then \
		echo "install -Dm644 resources/ivy-settings.desktop $(LOCAL_APPS)/ivy-settings.desktop"; \
		install -Dm644 resources/ivy-settings.desktop "$(LOCAL_APPS)/ivy-settings.desktop"; \
		update-desktop-database "$(LOCAL_APPS)" 2>/dev/null || true; \
	fi
	@if [ -f resources/pamela.desktop ]; then \
		echo "install -Dm644 resources/pamela.desktop $(LOCAL_APPS)/pamela.desktop"; \
		install -Dm644 resources/pamela.desktop "$(LOCAL_APPS)/pamela.desktop"; \
		update-desktop-database "$(LOCAL_APPS)" 2>/dev/null || true; \
	fi

update: install-user
	$(SUDO) install -d $(OPT_DIR)
	@if [ -x "$(OUT_DIR)/ivy" ]; then \
		echo "$(SUDO) install -m755 $(OUT_DIR)/ivy $(OPT_DIR)/ivy"; \
		$(SUDO) install -m755 "$(OUT_DIR)/ivy" "$(OPT_DIR)/ivy"; \
		echo "$(SUDO) install -m755 $(OUT_DIR)/ivy $(OPT_DIR)/ivy.real"; \
		$(SUDO) install -m755 "$(OUT_DIR)/ivy" "$(OPT_DIR)/ivy.real"; \
	fi
	@for bin in $(COMPANION_BINS); do \
		if [ -x "$(OUT_DIR)/$$bin" ]; then \
			echo "$(SUDO) install -m755 $(OUT_DIR)/$$bin $(OPT_DIR)/$$bin"; \
			$(SUDO) install -m755 "$(OUT_DIR)/$$bin" "$(OPT_DIR)/$$bin"; \
		fi; \
	done
	$(SUDO) install -m755 scripts/ivy-launch.sh $(OPT_DIR)/ivy.sh
	@if [ -f scripts/ivy-spotlight.sh ]; then \
		echo "$(SUDO) install -m755 scripts/ivy-spotlight.sh $(OPT_DIR)/ivy-spotlight"; \
		$(SUDO) install -m755 scripts/ivy-spotlight.sh "$(OPT_DIR)/ivy-spotlight"; \
	fi
	@if [ -f scripts/ivy-pi.py ]; then \
		echo "$(SUDO) install -m755 scripts/ivy-pi.py $(OPT_DIR)/ivy-pi"; \
		$(SUDO) install -m755 scripts/ivy-pi.py "$(OPT_DIR)/ivy-pi"; \
		echo "$(SUDO) install -m755 scripts/ivy-ai.py $(OPT_DIR)/ivy-ai (Pamela shim)"; \
		$(SUDO) install -m755 scripts/ivy-ai.py "$(OPT_DIR)/ivy-ai"; \
		echo "$(SUDO) ln -sf ivy-pi $(OPT_DIR)/pamela"; \
		$(SUDO) ln -sf ivy-pi "$(OPT_DIR)/pamela"; \
		echo "$(SUDO) ln -sf ivy-pi $(OPT_DIR)/pam"; \
		$(SUDO) ln -sf ivy-pi "$(OPT_DIR)/pam"; \
		echo "$(SUDO) install -Dm644 pi/AGENTS.md pi/APPEND_SYSTEM.md pi/skills/ivy-arch-agent/SKILL.md pi/extensions/ivy-ask-user.ts $(OPT_DIR)/pi/..."; \
		$(SUDO) install -Dm644 pi/AGENTS.md "$(OPT_DIR)/pi/AGENTS.md"; \
		$(SUDO) install -Dm644 pi/APPEND_SYSTEM.md "$(OPT_DIR)/pi/APPEND_SYSTEM.md"; \
		$(SUDO) install -Dm644 pi/skills/ivy-arch-agent/SKILL.md "$(OPT_DIR)/pi/skills/ivy-arch-agent/SKILL.md"; \
		$(SUDO) install -Dm644 pi/extensions/ivy-ask-user.ts "$(OPT_DIR)/pi/extensions/ivy-ask-user.ts"; \
		$(SUDO) install -Dm755 scripts/ivy-sudo-askpass-shim.sh "$(OPT_DIR)/pi/bin/sudo"; \
	fi
	@if [ -f scripts/ivy-greeter-session.sh ]; then \
		echo "$(SUDO) install -m755 scripts/ivy-greeter-session.sh $(OPT_DIR)/ivy-greeter-session"; \
		$(SUDO) install -m755 scripts/ivy-greeter-session.sh "$(OPT_DIR)/ivy-greeter-session"; \
	fi
	@if [ -f branding/ivy-boot-splash.bmp ]; then \
		echo "$(SUDO) install -m644 branding/ivy-boot-splash.bmp $(OPT_DIR)/splash-ivy.bmp"; \
		$(SUDO) install -m644 branding/ivy-boot-splash.bmp "$(OPT_DIR)/splash-ivy.bmp"; \
	fi
	@if [ -f branding/ivy-os-wallpaper.jpg ]; then \
		echo "$(SUDO) install -m644 branding/ivy-os-wallpaper.jpg $(OPT_DIR)/wallpaper.jpg"; \
		$(SUDO) install -m644 branding/ivy-os-wallpaper.jpg "$(OPT_DIR)/wallpaper.jpg"; \
	fi
	@if [ -f branding/ivy-login-wallpaper.png ]; then \
		echo "$(SUDO) install -m644 branding/ivy-login-wallpaper.png $(OPT_DIR)/login-wallpaper.png"; \
		$(SUDO) install -m644 branding/ivy-login-wallpaper.png "$(OPT_DIR)/login-wallpaper.png"; \
	fi
	@if [ -f branding/ivy-avatar-pamela.png ]; then \
		echo "$(SUDO) install -m644 branding/ivy-avatar-pamela.png $(OPT_DIR)/avatar-pamela.png"; \
		$(SUDO) install -m644 branding/ivy-avatar-pamela.png "$(OPT_DIR)/avatar-pamela.png"; \
	fi
	@if [ -f branding/ivy-wallpaper-gotham.png ]; then \
		echo "$(SUDO) install -m644 branding/ivy-wallpaper-gotham.png $(OPT_DIR)/wallpaper-gotham.png"; \
		$(SUDO) install -m644 branding/ivy-wallpaper-gotham.png "$(OPT_DIR)/wallpaper-gotham.png"; \
	fi
	@if [ -f resources/ivy-settings.svg ]; then \
		echo "$(SUDO) install -Dm644 resources/ivy-settings.svg $(SYS_ICONS)/ivy-settings.svg"; \
		$(SUDO) install -Dm644 resources/ivy-settings.svg "$(SYS_ICONS)/ivy-settings.svg"; \
		$(SUDO) gtk-update-icon-cache -f /usr/share/icons/hicolor 2>/dev/null || true; \
	fi

install-boot: apps
	$(SUDO) ./scripts/ivy-setup-boot.sh

update-all: build-ivy update

upgrade:
	@git rev-parse --is-inside-work-tree >/dev/null 2>&1 || { echo "make upgrade: not a git checkout — update the sources manually instead"; exit 1; }
	git checkout master
	git pull --ff-only origin master
	$(MAKE) update-all

clean:
	@for bin in $(COMPANION_BINS); do \
		rm -f "$(OUT_DIR)/$$bin"; \
	done

help:
	@echo "Ivy OS Makefile targets:"
	@echo "  make build         - Build Ivy compositor (Rust release) and C companion apps"
	@echo "  make build-ivy     - Build Ivy compositor (cargo build --release)"
	@echo "  make apps          - Build all C companion apps in tools/"
	@echo "  make install-user  - Build apps and install binaries/scripts/assets for current user"
	@echo "  make install-boot  - Install silent boot, Plymouth 'ivy' theme, and greetd on TTY1 via sudo"
	@echo "  make update        - Build apps, install for user, and sync $(OPT_DIR)/ + system icon via sudo"
	@echo "  make update-all    - Rebuild compositor (cargo build --release) and run update"
	@echo "  make upgrade       - Checkout master, fast-forward pull, then run update-all"
	@echo "  make clean         - Remove built companion app binaries from $(OUT_DIR)/"
	@echo "  make help          - Show this help message"
