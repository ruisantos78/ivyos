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

COMPANION_BINS := ivy-app-menu ivy-control-center ivy-launchpad ivy-network-menu ivy-screenshot ivy-settings ivy-wallpaper

.DEFAULT_GOAL := help
.PHONY: all build build-ivy apps install-user update update-all clean help

all: build

build: build-ivy apps

build-ivy:
	cargo build --release

apps:
	mkdir -p $(OUT_DIR)
	$(CC) $(CFLAGS) tools/ivy-app-menu.c -o $(OUT_DIR)/ivy-app-menu \
		$$(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0)
	$(CC) $(CFLAGS) tools/ivy-control-center.c -o $(OUT_DIR)/ivy-control-center \
		$$(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0) -lm
	$(CC) $(CFLAGS) tools/ivy-launchpad.c -o $(OUT_DIR)/ivy-launchpad \
		$$(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0 gio-unix-2.0)
	$(CC) $(CFLAGS) tools/ivy-network-menu.c -o $(OUT_DIR)/ivy-network-menu \
		$$(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0 gio-unix-2.0)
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
	@if [ -f scripts/ivy-ai.py ]; then \
		echo "install -m755 scripts/ivy-ai.py $(LOCAL_BIN)/ivy-ai"; \
		install -m755 scripts/ivy-ai.py $(LOCAL_BIN)/ivy-ai; \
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
	@if [ -f branding/ivy-os-wallpaper.jpg ]; then \
		echo "$(SUDO) install -m644 branding/ivy-os-wallpaper.jpg $(OPT_DIR)/wallpaper.jpg"; \
		$(SUDO) install -m644 branding/ivy-os-wallpaper.jpg "$(OPT_DIR)/wallpaper.jpg"; \
	fi
	@if [ -f resources/ivy-settings.svg ]; then \
		echo "$(SUDO) install -Dm644 resources/ivy-settings.svg $(SYS_ICONS)/ivy-settings.svg"; \
		$(SUDO) install -Dm644 resources/ivy-settings.svg "$(SYS_ICONS)/ivy-settings.svg"; \
		$(SUDO) gtk-update-icon-cache -f /usr/share/icons/hicolor 2>/dev/null || true; \
	fi

update-all: build-ivy update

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
	@echo "  make update        - Build apps, install for user, and sync $(OPT_DIR)/ + system icon via sudo"
	@echo "  make update-all    - Rebuild compositor (cargo build --release) and run update"
	@echo "  make clean         - Remove built companion app binaries from $(OUT_DIR)/"
	@echo "  make help          - Show this help message"
