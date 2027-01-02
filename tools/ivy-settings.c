/*
 * ivy-settings — Visual Settings app for Ivy OS, inspired by iPadOS Settings.
 * Built with GTK3, gio-unix-2.0, and json-glib-1.0.
 * Opens as a standard top-level window (fullscreen inside an Ivy Space).
 *
 * Compile:
 *   gcc -O2 -Wall -Wextra tools/ivy-settings.c -o target/release/ivy-settings \
 *       $(pkg-config --cflags --libs gtk+-3.0 gio-unix-2.0 json-glib-1.0)
 */

#define _GNU_SOURCE

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <gio/gdesktopappinfo.h>
#include <gio/gio.h>
#include <glib-unix.h>
#include <gtk/gtk.h>
#include <json-glib/json-glib.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

/* -------------------------------------------------------------------------- */
/* Data model                                                                 */
/* -------------------------------------------------------------------------- */

typedef struct {
    /* [keyboard] */
    char *kb_layout;
    char *kb_variant;
    char *kb_options;
    int kb_repeat_rate;
    int kb_repeat_delay;

    /* [trackpad] */
    gboolean tp_tap_to_click;
    gboolean tp_natural_scroll;
    gboolean tp_clickfinger;
    gboolean tp_middle_emulation;
    gboolean tp_disable_while_typing;
    double tp_speed;

    /* [spaces] */
    int sp_animation_ms;
    double sp_gesture_threshold;
    int sp_gesture_fingers;

    /* [apps] */
    char *app_terminal;
    char *app_launcher;
    char *app_center;
    GPtrArray *autostart; /* char* */

    /* [behavior] */
    gboolean bh_close_on_cmd_w;
    gboolean bh_autohide_menu_bar;
    gboolean bh_macos_shortcuts;
    GPtrArray *dialog_rules; /* char* */
} IvyConfig;

typedef struct {
    char *id;
    char *title;
    char *keywords;
    char *icon_name;
    char *badge_color;
    GtkListBoxRow *row;
} SidebarSection;

typedef struct {
    GtkWidget *window;
    GtkWidget *root_stack;
    GtkWidget *splash_spinner;
    GtkWidget *splash_status;
    GtkWidget *search_entry;
    GtkWidget *sidebar_list;
    GtkWidget *detail_title;
    GtkWidget *toast_label;
    GtkWidget *stack;
    guint toast_timeout_id;
    guint startup_source_id;
    gboolean initializing;

    GPtrArray *sections; /* SidebarSection* */
    IvyConfig cfg;
    gboolean loading_ui;

    /* Wi-Fi & Bluetooth */
    GtkWidget *wifi_switch;
    GtkWidget *wifi_status_lbl;
    GtkWidget *bt_switch;
    GtkWidget *bt_status_lbl;
    gboolean net_updating;

    /* Display & Sound */
    GtkWidget *bri_scale;
    GtkWidget *bri_val_lbl;
    GtkWidget *bri_row_hint;
    int bri_max;
    gboolean has_brightnessctl;
    GtkWidget *vol_scale;
    GtkWidget *vol_val_lbl;
    GtkWidget *mute_switch;
    GtkWidget *sink_name_lbl;
    GtkWidget *dark_theme_switch;
    gboolean sound_updating;
    gboolean use_pactl;

    /* Wallpaper */
    GtkWidget *wp_preview;
    GtkWidget *wp_path_lbl;
    GdkPixbuf *wp_pixbuf;
    char *wp_current_path;

    /* Desktop & Spaces */
    GtkWidget *sw_autohide;
    GtkWidget *sw_macos_shortcuts;
    GtkWidget *sw_close_cmd_w;
    GtkWidget *scale_anim_ms;
    GtkWidget *lbl_anim_ms;
    GtkWidget *combo_fingers;
    GtkWidget *scale_threshold;
    GtkWidget *lbl_threshold;
    GtkWidget *dialog_rules_box;
    GtkWidget *dialog_rule_entry;

    /* Keyboard */
    GtkWidget *combo_kb_layout;
    GtkWidget *combo_kb_variant;
    GtkWidget *entry_kb_options;
    GtkWidget *sw_nocaps;
    GtkWidget *sw_swap_alt_win;
    GtkWidget *scale_repeat_rate;
    GtkWidget *lbl_repeat_rate;
    GtkWidget *scale_repeat_delay;
    GtkWidget *lbl_repeat_delay;

    /* Trackpad */
    GtkWidget *sw_tap;
    GtkWidget *sw_natural;
    GtkWidget *sw_clickfinger;
    GtkWidget *sw_middle_emu;
    GtkWidget *sw_dwt;
    GtkWidget *scale_tp_speed;
    GtkWidget *lbl_tp_speed;

    /* Apps & Startup */
    GtkWidget *entry_terminal;
    GtkWidget *entry_launcher;
    GtkWidget *entry_app_center;
    GtkWidget *autostart_box;
    GtkWidget *autostart_entry;
    GtkWidget *app_vis_search;
    GtkWidget *app_vis_summary;
    GtkWidget *app_vis_list;
    GPtrArray *app_vis_items; /* AppVisItem* */
    gboolean app_vis_updating;

    /* Pamela AI */
    GtkWidget *entry_ai_url;
    GtkWidget *entry_ai_key;
    GtkWidget *btn_ai_key_eye;
    GtkWidget *entry_ai_model;
    GtkWidget *btn_ai_test;
    GtkWidget *btn_ai_setup;
    GtkWidget *ai_test_text;
    GtkWidget *skills_box;
} SettingsApp;

/* -------------------------------------------------------------------------- */
/* CSS Theme (iPadOS insetGrouped + Ivy OS Brand Palette)                     */
/* -------------------------------------------------------------------------- */

static const char *APP_CSS =
    "window, .ivy-root { background-color: #1E232A; color: #F0F3F6; font-family: sans-serif; }\n"
    ".sidebar-pane { background-color: #181C22; border-right: 1px solid rgba(211, 216, 220, 0.08); }\n"
    ".sidebar-heading { font-size: 26px; font-weight: 800; color: #FFFFFF; letter-spacing: -0.4px; }\n"
    ".sidebar-search { background-color: #252B34; color: #F0F3F6; border: 1px solid rgba(211, 216, 220, 0.08);\n"
    "  border-radius: 10px; padding: 6px 10px; min-height: 22px; box-shadow: none; }\n"
    ".sidebar-search:focus { border-color: #1B5E34; }\n"
    ".profile-card { background-color: #252B34; border: 1px solid rgba(211, 216, 220, 0.09);\n"
    "  border-radius: 12px; padding: 12px; transition: background-color 140ms ease; }\n"
    ".profile-card:hover { background-color: #2C333E; }\n"
    ".profile-avatar { background-color: #1B5E34; color: #FFFFFF; border-radius: 999px;\n"
    "  min-width: 44px; min-height: 44px; font-size: 18px; font-weight: 700; }\n"
    ".profile-name { font-size: 15px; font-weight: 700; color: #FFFFFF; }\n"
    ".profile-sub { font-size: 12px; color: #9BA5B2; }\n"
    ".sidebar-list { background: transparent; padding: 0; }\n"
    ".sidebar-row { border-radius: 10px; margin: 2px 0; padding: 6px 10px; background: transparent;\n"
    "  color: #E2E7EC; transition: background-color 120ms ease; }\n"
    ".sidebar-row:hover { background-color: rgba(211, 216, 220, 0.07); }\n"
    ".sidebar-row:selected { background-color: #1B5E34; color: #FFFFFF; }\n"
    ".sidebar-row-title { font-size: 14px; font-weight: 500; }\n"
    ".sidebar-row:selected .sidebar-row-title { font-weight: 600; color: #FFFFFF; }\n"
    ".icon-badge { border-radius: 7px; min-width: 28px; min-height: 28px; color: #FFFFFF; }\n"
    ".detail-header { background-color: #1E232A; border-bottom: 1px solid rgba(211, 216, 220, 0.07);\n"
    "  padding: 14px 28px; }\n"
    ".detail-title { font-size: 20px; font-weight: 700; color: #FFFFFF; letter-spacing: -0.2px; }\n"
    ".toast-pill { border-radius: 999px; padding: 5px 14px; font-size: 12px; font-weight: 600; color: #FFFFFF; }\n"
    ".toast-ok { background-color: #1B5E34; }\n"
    ".toast-err { background-color: #D35400; }\n"
    ".toast-info { background-color: #36404D; }\n"
    ".group-header { font-size: 11px; font-weight: 700; color: #8E99A8; letter-spacing: 0.8px;\n"
    "  margin: 18px 0 6px 14px; }\n"
    ".group-footer { font-size: 12px; color: #8E99A8; margin: 6px 14px 4px 14px; }\n"
    ".inset-card { background-color: #252B34; border: 1px solid rgba(211, 216, 220, 0.09);\n"
    "  border-radius: 12px; }\n"
    ".card-row { padding: 11px 16px; }\n"
    ".row-sep { background-color: rgba(211, 216, 220, 0.07); min-height: 1px; margin-left: 16px; }\n"
    ".row-title { font-size: 14px; font-weight: 500; color: #F0F3F6; }\n"
    ".row-subtitle { font-size: 12px; color: #8E99A8; }\n"
    ".row-value { font-size: 13px; color: #D3D8DC; }\n"
    "switch { background-color: #3B4452; border: none; border-radius: 999px; }\n"
    "switch:checked { background-color: #1B5E34; }\n"
    "switch slider { background-color: #FFFFFF; border-radius: 999px; min-width: 18px; min-height: 18px; margin: 2px; }\n"
    "scale trough { background-color: #3B4452; border-radius: 999px; min-height: 5px; border: none; }\n"
    "scale highlight { background-color: #1B5E34; border-radius: 999px; }\n"
    "scale slider { background-color: #FFFFFF; border: none; border-radius: 999px; min-width: 16px; min-height: 16px; }\n"
    "button.ivy-btn { background-color: #303844; color: #F0F3F6; border: 1px solid rgba(211, 216, 220, 0.12);\n"
    "  border-radius: 8px; padding: 6px 14px; font-size: 13px; font-weight: 600; box-shadow: none; background-image: none; }\n"
    "button.ivy-btn:hover { background-color: #3B4452; }\n"
    "button.ivy-btn-primary { background-color: #1B5E34; color: #FFFFFF; border: 1px solid rgba(255,255,255,0.08);\n"
    "  border-radius: 8px; padding: 6px 16px; font-size: 13px; font-weight: 600; box-shadow: none; background-image: none; }\n"
    "button.ivy-btn-primary:hover { background-color: #217240; }\n"
    "button.ivy-btn-danger { background-color: #A93F00; color: #FFFFFF; border: 1px solid rgba(255,255,255,0.08);\n"
    "  border-radius: 8px; padding: 6px 14px; font-size: 13px; font-weight: 600; box-shadow: none; background-image: none; }\n"
    "button.ivy-btn-danger:hover { background-color: #D35400; }\n"
    "entry.ivy-entry { background-color: #1B2027; color: #F0F3F6; border: 1px solid rgba(211, 216, 220, 0.14);\n"
    "  border-radius: 8px; padding: 5px 10px; min-height: 20px; box-shadow: none; }\n"
    "entry.ivy-entry:focus { border-color: #1B5E34; }\n"
    "combobox button { background-color: #1B2027; color: #F0F3F6; border: 1px solid rgba(211, 216, 220, 0.14);\n"
    "  border-radius: 8px; padding: 4px 10px; background-image: none; box-shadow: none; }\n"
    ".wp-frame { border-radius: 12px; border: 1px solid rgba(211, 216, 220, 0.14); background-color: #181C22; }\n"
    ".mono-out { background-color: #161A20; color: #D3D8DC; font-family: monospace; font-size: 12px;\n"
    "  border: 1px solid rgba(211, 216, 220, 0.10); border-radius: 8px; padding: 8px; }\n"
    ".mono-out text { background-color: #161A20; color: #D3D8DC; }\n"
    ".app-vis-list { background: transparent; }\n"
    ".app-vis-row { padding: 8px 14px; background: transparent; border-bottom: 1px solid rgba(211, 216, 220, 0.06); }\n"
    ".app-vis-row:hover { background-color: rgba(211, 216, 220, 0.05); }\n"
    "scrolledwindow { background: transparent; }\n"
    "scrollbar slider { background-color: rgba(211, 216, 220, 0.20); border-radius: 999px; min-width: 6px; }\n"
    "textview, textview text { background-color: #161A20; color: #F0F3F6; }\n"
    ".splash-root { background-image: linear-gradient(145deg, #1E232A 0%, #192226 60%, #173326 100%); }\n"
    ".splash-title { color: #F0F3F6; font-size: 26px; font-weight: 700; }\n"
    ".splash-subtitle { color: #D3D8DC; font-size: 13px; }\n"
    ".splash-status { color: #95A0AC; font-size: 12px; }\n"
    ".splash-spinner { color: #D3D8DC; }\n";

/* -------------------------------------------------------------------------- */
/* Helpers & Path utilities                                                   */
/* -------------------------------------------------------------------------- */

static char *ivy_config_dir(void) {
    return g_build_filename(g_get_user_config_dir(), "ivy", NULL);
}

static char *ivy_config_path(void) {
    return g_build_filename(g_get_user_config_dir(), "ivy", "config.toml", NULL);
}

static char *ivy_ai_json_path(void) {
    return g_build_filename(g_get_user_config_dir(), "ivy", "ai.json", NULL);
}

static char *ivy_skills_dir(void) {
    return g_build_filename(g_get_user_config_dir(), "ivy", "skills", NULL);
}

static char *gtk3_settings_path(void) {
    return g_build_filename(g_get_user_config_dir(), "gtk-3.0", "settings.ini", NULL);
}

static gboolean write_file_atomic(const char *path, const char *data, gsize len, mode_t mode, GError **err) {
    char *dir = g_path_get_dirname(path);
    if (g_mkdir_with_parents(dir, 0755) != 0) {
        g_set_error(err, G_IO_ERROR, g_io_error_from_errno(errno),
                    "Failed to create directory %s: %s", dir, g_strerror(errno));
        g_free(dir);
        return FALSE;
    }

    char *tmpl = g_build_filename(dir, ".ivy-tmp-XXXXXX", NULL);
    g_free(dir);

    int fd = mkstemp(tmpl);
    if (fd < 0) {
        g_set_error(err, G_IO_ERROR, g_io_error_from_errno(errno),
                    "Failed to create temp file: %s", g_strerror(errno));
        g_free(tmpl);
        return FALSE;
    }

    if (fchmod(fd, mode) != 0) {
        g_set_error(err, G_IO_ERROR, g_io_error_from_errno(errno),
                    "Failed to set permissions: %s", g_strerror(errno));
        close(fd);
        unlink(tmpl);
        g_free(tmpl);
        return FALSE;
    }

    gsize off = 0;
    while (off < len) {
        ssize_t n = write(fd, data + off, len - off);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            g_set_error(err, G_IO_ERROR, g_io_error_from_errno(errno),
                        "Failed to write file: %s", g_strerror(errno));
            close(fd);
            unlink(tmpl);
            g_free(tmpl);
            return FALSE;
        }
        off += (gsize)n;
    }

    if (fsync(fd) != 0 && errno != EINVAL) {
        /* non-fatal on tmpfs/virtual fs only if EINVAL */
    }
    if (close(fd) != 0) {
        g_set_error(err, G_IO_ERROR, g_io_error_from_errno(errno),
                    "Failed to close temp file: %s", g_strerror(errno));
        unlink(tmpl);
        g_free(tmpl);
        return FALSE;
    }

    if (rename(tmpl, path) != 0) {
        g_set_error(err, G_IO_ERROR, g_io_error_from_errno(errno),
                    "Failed to replace %s: %s", path, g_strerror(errno));
        unlink(tmpl);
        g_free(tmpl);
        return FALSE;
    }

    g_free(tmpl);
    return TRUE;
}

static char *run_cmd_sync(const char *const *argv, gboolean *ok_out) {
    char *out = NULL;
    char *err_s = NULL;
    int status = 0;
    GError *err = NULL;
    /* Bound every synchronous helper call: nmcli/bluetoothctl/wpctl can
     * block for a very long time on D-Bus service activation when their
     * services are unavailable (e.g. VMs without Wi-Fi/Bluetooth
     * hardware), which used to freeze the UI on the splash screen
     * forever. `timeout` is part of coreutils on every supported
     * distro; if it is somehow missing, fall back to a direct spawn. */
    gint count = 0;
    while (argv[count] != NULL) {
        count++;
    }
    gchar **wrapped = g_new0(gchar *, count + 3);
    wrapped[0] = (gchar *)"timeout";
    wrapped[1] = (gchar *)"5";
    for (gint i = 0; i < count; i++) {
        wrapped[i + 2] = (gchar *)argv[i];
    }
    gboolean ok = g_spawn_sync(NULL, wrapped, NULL, G_SPAWN_SEARCH_PATH,
                               NULL, NULL, &out, &err_s, &status, &err);
    g_free(wrapped);
    if (!ok) {
        g_clear_error(&err);
        g_free(out);
        out = NULL;
        g_free(err_s);
        err_s = NULL;
        status = 0;
        ok = g_spawn_sync(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH,
                          NULL, NULL, &out, &err_s, &status, &err);
    }
    gboolean success = ok && err == NULL && g_spawn_check_wait_status(status, NULL);
    if (ok_out) {
        *ok_out = success;
    }
    if (err) {
        g_error_free(err);
    }
    g_free(err_s);
    if (out) {
        g_strstrip(out);
    }
    return out;
}

static void spawn_detached(const char *cmdline) {
    if (!cmdline || !*cmdline) {
        return;
    }
    char *wrapped = g_strdup_printf("setsid -f %s >/dev/null 2>&1", cmdline);
    const char *argv[] = {"sh", "-c", wrapped, NULL};
    g_spawn_async(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH,
                  NULL, NULL, NULL, NULL);
    g_free(wrapped);
}

static gboolean hide_toast_cb(gpointer data) {
    SettingsApp *app = data;
    app->toast_timeout_id = 0;
    gtk_widget_set_visible(app->toast_label, FALSE);
    return G_SOURCE_REMOVE;
}

static void show_toast(SettingsApp *app, const char *msg, const char *kind) {
    if (!app || !app->toast_label) {
        return;
    }
    if (app->toast_timeout_id != 0) {
        g_source_remove(app->toast_timeout_id);
        app->toast_timeout_id = 0;
    }
    GtkStyleContext *sc = gtk_widget_get_style_context(app->toast_label);
    gtk_style_context_remove_class(sc, "toast-ok");
    gtk_style_context_remove_class(sc, "toast-err");
    gtk_style_context_remove_class(sc, "toast-info");
    if (g_strcmp0(kind, "err") == 0) {
        gtk_style_context_add_class(sc, "toast-err");
    } else if (g_strcmp0(kind, "info") == 0) {
        gtk_style_context_add_class(sc, "toast-info");
    } else {
        gtk_style_context_add_class(sc, "toast-ok");
    }
    gtk_label_set_text(GTK_LABEL(app->toast_label), msg);
    gtk_widget_set_visible(app->toast_label, TRUE);
    app->toast_timeout_id = g_timeout_add(2500, hide_toast_cb, app);
}

static void on_reload_finished(GObject *source, GAsyncResult *res, gpointer user_data) {
    SettingsApp *app = user_data;
    GSubprocess *proc = G_SUBPROCESS(source);
    GError *err = NULL;
    gboolean ok = g_subprocess_wait_check_finish(proc, res, &err);
    if (ok) {
        show_toast(app, "Saved & Applied", "ok");
    } else {
        show_toast(app, "Saved (Ivy reload unavailable)", "info");
        if (err) {
            g_error_free(err);
        }
    }
}

static void trigger_ivy_reload(SettingsApp *app, gboolean silent_if_missing) {
    (void)silent_if_missing;
    GError *err = NULL;
    GSubprocess *proc = g_subprocess_new(
        G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_SILENCE,
        &err, "ivy", "ctl", "reload-config", NULL);
    if (!proc) {
        if (err) {
            g_error_free(err);
        }
        show_toast(app, "Saved (Ivy not running)", "info");
        return;
    }
    g_subprocess_wait_check_async(proc, NULL, on_reload_finished, app);
    g_object_unref(proc);
}

/* -------------------------------------------------------------------------- */
/* TOML Config Engine (~/.config/ivy/config.toml)                             */
/* -------------------------------------------------------------------------- */

static void ivy_config_init_defaults(IvyConfig *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->kb_layout = g_strdup("us");
    cfg->kb_variant = g_strdup("intl");
    cfg->kb_options = g_strdup("");
    cfg->kb_repeat_rate = 30;
    cfg->kb_repeat_delay = 300;

    cfg->tp_tap_to_click = TRUE;
    cfg->tp_natural_scroll = TRUE;
    cfg->tp_clickfinger = TRUE;
    cfg->tp_middle_emulation = TRUE;
    cfg->tp_disable_while_typing = TRUE;
    cfg->tp_speed = 0.0;

    cfg->sp_animation_ms = 200;
    cfg->sp_gesture_threshold = 50.0;
    cfg->sp_gesture_fingers = 3;

    cfg->app_terminal = g_strdup("foot");
    cfg->app_launcher = g_strdup("ivy-spotlight");
    cfg->app_center = g_strdup("ivy-launchpad");
    cfg->autostart = g_ptr_array_new_with_free_func(g_free);

    cfg->bh_close_on_cmd_w = FALSE;
    cfg->bh_autohide_menu_bar = FALSE;
    cfg->bh_macos_shortcuts = TRUE;
    cfg->dialog_rules = g_ptr_array_new_with_free_func(g_free);
}

static void ivy_config_clear(IvyConfig *cfg) {
    g_free(cfg->kb_layout);
    g_free(cfg->kb_variant);
    g_free(cfg->kb_options);
    g_free(cfg->app_terminal);
    g_free(cfg->app_launcher);
    g_free(cfg->app_center);
    if (cfg->autostart) {
        g_ptr_array_free(cfg->autostart, TRUE);
    }
    if (cfg->dialog_rules) {
        g_ptr_array_free(cfg->dialog_rules, TRUE);
    }
    memset(cfg, 0, sizeof(*cfg));
}

static char *strip_toml_comment(const char *line) {
    gboolean in_dq = FALSE;
    gboolean in_sq = FALSE;
    gboolean escaped = FALSE;
    const char *p = line;
    for (; *p; p++) {
        char c = *p;
        if (escaped) {
            escaped = FALSE;
            continue;
        }
        if (in_dq) {
            if (c == '\\') {
                escaped = TRUE;
            } else if (c == '"') {
                in_dq = FALSE;
            }
            continue;
        }
        if (in_sq) {
            if (c == '\'') {
                in_sq = FALSE;
            }
            continue;
        }
        if (c == '"') {
            in_dq = TRUE;
        } else if (c == '\'') {
            in_sq = TRUE;
        } else if (c == '#') {
            break;
        }
    }
    char *res = g_strndup(line, (gsize)(p - line));
    g_strstrip(res);
    return res;
}

static char *parse_toml_string(const char *s) {
    if (!s) {
        return g_strdup("");
    }
    while (*s && isspace((unsigned char)*s)) {
        s++;
    }
    size_t len = strlen(s);
    if (len >= 2 && s[0] == '"' && s[len - 1] == '"') {
        GString *out = g_string_sized_new(len);
        for (size_t i = 1; i + 1 < len; i++) {
            if (s[i] == '\\' && i + 2 < len) {
                i++;
                switch (s[i]) {
                case '"': g_string_append_c(out, '"'); break;
                case '\\': g_string_append_c(out, '\\'); break;
                case 'n': g_string_append_c(out, '\n'); break;
                case 'r': g_string_append_c(out, '\r'); break;
                case 't': g_string_append_c(out, '\t'); break;
                default: g_string_append_c(out, s[i]); break;
                }
            } else {
                g_string_append_c(out, s[i]);
            }
        }
        return g_string_free(out, FALSE);
    }
    if (len >= 2 && s[0] == '\'' && s[len - 1] == '\'') {
        return g_strndup(s + 1, len - 2);
    }
    return g_strdup(s);
}

static void parse_toml_array_into(const char *raw, GPtrArray *arr) {
    g_ptr_array_set_size(arr, 0);
    const char *p = strchr(raw, '[');
    if (!p) {
        return;
    }
    p++;
    while (*p) {
        while (*p && (isspace((unsigned char)*p) || *p == ',')) {
            p++;
        }
        if (*p == ']' || *p == '\0') {
            break;
        }
        if (*p == '"') {
            p++;
            GString *item = g_string_new("");
            while (*p && *p != '"') {
                if (*p == '\\' && p[1] != '\0') {
                    p++;
                    switch (*p) {
                    case '"': g_string_append_c(item, '"'); break;
                    case '\\': g_string_append_c(item, '\\'); break;
                    case 'n': g_string_append_c(item, '\n'); break;
                    case 'r': g_string_append_c(item, '\r'); break;
                    case 't': g_string_append_c(item, '\t'); break;
                    default: g_string_append_c(item, *p); break;
                    }
                } else {
                    g_string_append_c(item, *p);
                }
                p++;
            }
            if (*p == '"') {
                p++;
            }
            g_ptr_array_add(arr, g_string_free(item, FALSE));
        } else if (*p == '\'') {
            p++;
            const char *start = p;
            while (*p && *p != '\'') {
                p++;
            }
            g_ptr_array_add(arr, g_strndup(start, (gsize)(p - start)));
            if (*p == '\'') {
                p++;
            }
        } else {
            while (*p && *p != ',' && *p != ']') {
                p++;
            }
        }
    }
}

static gboolean parse_toml_bool(const char *v, gboolean fallback) {
    if (g_strcmp0(v, "true") == 0) {
        return TRUE;
    }
    if (g_strcmp0(v, "false") == 0) {
        return FALSE;
    }
    return fallback;
}

static void apply_toml_kv(IvyConfig *cfg, const char *section, const char *key, const char *val) {
    if (g_strcmp0(section, "keyboard") == 0) {
        if (g_strcmp0(key, "layout") == 0) {
            g_free(cfg->kb_layout);
            cfg->kb_layout = parse_toml_string(val);
        } else if (g_strcmp0(key, "variant") == 0) {
            g_free(cfg->kb_variant);
            cfg->kb_variant = parse_toml_string(val);
        } else if (g_strcmp0(key, "options") == 0) {
            g_free(cfg->kb_options);
            cfg->kb_options = parse_toml_string(val);
        } else if (g_strcmp0(key, "repeat_rate") == 0) {
            cfg->kb_repeat_rate = (int)CLAMP(g_ascii_strtoll(val, NULL, 10), 1, 200);
        } else if (g_strcmp0(key, "repeat_delay") == 0) {
            cfg->kb_repeat_delay = (int)CLAMP(g_ascii_strtoll(val, NULL, 10), 50, 2000);
        }
    } else if (g_strcmp0(section, "trackpad") == 0) {
        if (g_strcmp0(key, "tap_to_click") == 0) {
            cfg->tp_tap_to_click = parse_toml_bool(val, cfg->tp_tap_to_click);
        } else if (g_strcmp0(key, "natural_scroll") == 0) {
            cfg->tp_natural_scroll = parse_toml_bool(val, cfg->tp_natural_scroll);
        } else if (g_strcmp0(key, "clickfinger") == 0) {
            cfg->tp_clickfinger = parse_toml_bool(val, cfg->tp_clickfinger);
        } else if (g_strcmp0(key, "middle_emulation") == 0) {
            cfg->tp_middle_emulation = parse_toml_bool(val, cfg->tp_middle_emulation);
        } else if (g_strcmp0(key, "disable_while_typing") == 0) {
            cfg->tp_disable_while_typing = parse_toml_bool(val, cfg->tp_disable_while_typing);
        } else if (g_strcmp0(key, "speed") == 0) {
            cfg->tp_speed = CLAMP(g_ascii_strtod(val, NULL), -1.0, 1.0);
        }
    } else if (g_strcmp0(section, "spaces") == 0) {
        if (g_strcmp0(key, "animation_ms") == 0) {
            cfg->sp_animation_ms = (int)CLAMP(g_ascii_strtoll(val, NULL, 10), 10, 2000);
        } else if (g_strcmp0(key, "gesture_threshold") == 0) {
            cfg->sp_gesture_threshold = CLAMP(g_ascii_strtod(val, NULL), 5.0, 300.0);
        } else if (g_strcmp0(key, "gesture_fingers") == 0) {
            cfg->sp_gesture_fingers = (int)CLAMP(g_ascii_strtoll(val, NULL, 10), 2, 5);
        }
    } else if (g_strcmp0(section, "apps") == 0) {
        if (g_strcmp0(key, "terminal") == 0) {
            g_free(cfg->app_terminal);
            cfg->app_terminal = parse_toml_string(val);
        } else if (g_strcmp0(key, "launcher") == 0) {
            g_free(cfg->app_launcher);
            cfg->app_launcher = parse_toml_string(val);
        } else if (g_strcmp0(key, "app_center") == 0) {
            g_free(cfg->app_center);
            cfg->app_center = parse_toml_string(val);
        } else if (g_strcmp0(key, "autostart") == 0) {
            parse_toml_array_into(val, cfg->autostart);
        }
    } else if (g_strcmp0(section, "behavior") == 0) {
        if (g_strcmp0(key, "close_on_cmd_w") == 0) {
            cfg->bh_close_on_cmd_w = parse_toml_bool(val, cfg->bh_close_on_cmd_w);
        } else if (g_strcmp0(key, "autohide_menu_bar") == 0) {
            cfg->bh_autohide_menu_bar = parse_toml_bool(val, cfg->bh_autohide_menu_bar);
        } else if (g_strcmp0(key, "macos_shortcuts") == 0) {
            cfg->bh_macos_shortcuts = parse_toml_bool(val, cfg->bh_macos_shortcuts);
        } else if (g_strcmp0(key, "dialog_rules") == 0) {
            parse_toml_array_into(val, cfg->dialog_rules);
        }
    }
}

static gboolean array_bracket_closed(const char *s) {
    gboolean in_dq = FALSE, in_sq = FALSE, escaped = FALSE;
    int depth = 0;
    for (const char *p = s; *p; p++) {
        char c = *p;
        if (escaped) { escaped = FALSE; continue; }
        if (in_dq) {
            if (c == '\\') escaped = TRUE;
            else if (c == '"') in_dq = FALSE;
            continue;
        }
        if (in_sq) {
            if (c == '\'') in_sq = FALSE;
            continue;
        }
        if (c == '"') in_dq = TRUE;
        else if (c == '\'') in_sq = TRUE;
        else if (c == '[') depth++;
        else if (c == ']') {
            depth--;
            if (depth <= 0) return TRUE;
        }
    }
    return FALSE;
}

static void ivy_config_load(IvyConfig *cfg) {
    ivy_config_clear(cfg);
    ivy_config_init_defaults(cfg);

    char *path = ivy_config_path();
    char *content = NULL;
    gsize len = 0;
    if (!g_file_get_contents(path, &content, &len, NULL)) {
        g_free(path);
        return;
    }
    g_free(path);

    char **lines = g_strsplit(content, "\n", -1);
    g_free(content);

    char section[64] = "";
    char pending_key[64] = "";
    GString *pending_val = NULL;

    for (int i = 0; lines[i]; i++) {
        char *clean = strip_toml_comment(lines[i]);
        if (clean[0] == '\0') {
            g_free(clean);
            continue;
        }

        if (pending_val) {
            g_string_append_c(pending_val, ' ');
            g_string_append(pending_val, clean);
            if (array_bracket_closed(pending_val->str)) {
                apply_toml_kv(cfg, section, pending_key, pending_val->str);
                g_string_free(pending_val, TRUE);
                pending_val = NULL;
                pending_key[0] = '\0';
            }
            g_free(clean);
            continue;
        }

        if (clean[0] == '[') {
            char *end = strchr(clean, ']');
            if (end) {
                *end = '\0';
                char *sec = g_strstrip(clean + 1);
                g_strlcpy(section, sec, sizeof(section));
            }
            g_free(clean);
            continue;
        }

        char *eq = strchr(clean, '=');
        if (!eq) {
            g_free(clean);
            continue;
        }
        *eq = '\0';
        char *key = g_strstrip(clean);
        char *val = g_strstrip(eq + 1);

        if (val[0] == '[' && !array_bracket_closed(val)) {
            g_strlcpy(pending_key, key, sizeof(pending_key));
            pending_val = g_string_new(val);
        } else {
            apply_toml_kv(cfg, section, key, val);
        }
        g_free(clean);
    }

    if (pending_val) {
        g_string_free(pending_val, TRUE);
    }
    g_strfreev(lines);
}

static void append_toml_escaped(GString *out, const char *s) {
    g_string_append_c(out, '"');
    for (const char *p = s ? s : ""; *p; p++) {
        switch (*p) {
        case '"': g_string_append(out, "\\\""); break;
        case '\\': g_string_append(out, "\\\\"); break;
        case '\n': g_string_append(out, "\\n"); break;
        case '\r': g_string_append(out, "\\r"); break;
        case '\t': g_string_append(out, "\\t"); break;
        default: g_string_append_c(out, *p); break;
        }
    }
    g_string_append_c(out, '"');
}

static void append_toml_array(GString *out, const char *key, GPtrArray *arr) {
    if (!arr || arr->len == 0) {
        g_string_append_printf(out, "%s = []\n", key);
        return;
    }
    g_string_append_printf(out, "%s = [\n", key);
    for (guint i = 0; i < arr->len; i++) {
        g_string_append(out, "  ");
        append_toml_escaped(out, g_ptr_array_index(arr, i));
        g_string_append(out, ",\n");
    }
    g_string_append(out, "]\n");
}

static gboolean ivy_config_save(SettingsApp *app) {
    const IvyConfig *c = &app->cfg;
    GString *out = g_string_sized_new(1024);

    char speed_buf[G_ASCII_DTOSTR_BUF_SIZE];
    char thresh_buf[G_ASCII_DTOSTR_BUF_SIZE];
    g_ascii_formatd(speed_buf, sizeof(speed_buf), "%.2f", c->tp_speed);
    g_ascii_formatd(thresh_buf, sizeof(thresh_buf), "%.1f", c->sp_gesture_threshold);

    g_string_append(out, "# Ivy OS configuration (managed by ivy-settings).\n\n");

    g_string_append(out, "[keyboard]\nlayout = ");
    append_toml_escaped(out, c->kb_layout);
    g_string_append(out, "\nvariant = ");
    append_toml_escaped(out, c->kb_variant);
    g_string_append(out, "\noptions = ");
    append_toml_escaped(out, c->kb_options);
    g_string_append_printf(out, "\nrepeat_rate = %d\nrepeat_delay = %d\n\n",
                           c->kb_repeat_rate, c->kb_repeat_delay);

    g_string_append_printf(out,
        "[trackpad]\n"
        "tap_to_click = %s\n"
        "natural_scroll = %s\n"
        "clickfinger = %s\n"
        "middle_emulation = %s\n"
        "disable_while_typing = %s\n"
        "speed = %s\n\n",
        c->tp_tap_to_click ? "true" : "false",
        c->tp_natural_scroll ? "true" : "false",
        c->tp_clickfinger ? "true" : "false",
        c->tp_middle_emulation ? "true" : "false",
        c->tp_disable_while_typing ? "true" : "false",
        speed_buf);

    g_string_append_printf(out,
        "[spaces]\n"
        "animation_ms = %d\n"
        "gesture_threshold = %s\n"
        "gesture_fingers = %d\n\n",
        c->sp_animation_ms, thresh_buf, c->sp_gesture_fingers);

    g_string_append(out, "[apps]\nterminal = ");
    append_toml_escaped(out, c->app_terminal);
    g_string_append(out, "\nlauncher = ");
    append_toml_escaped(out, c->app_launcher);
    g_string_append(out, "\napp_center = ");
    append_toml_escaped(out, c->app_center);
    g_string_append_c(out, '\n');
    append_toml_array(out, "autostart", c->autostart);
    g_string_append_c(out, '\n');

    g_string_append_printf(out,
        "[behavior]\n"
        "close_on_cmd_w = %s\n"
        "autohide_menu_bar = %s\n"
        "macos_shortcuts = %s\n",
        c->bh_close_on_cmd_w ? "true" : "false",
        c->bh_autohide_menu_bar ? "true" : "false",
        c->bh_macos_shortcuts ? "true" : "false");
    append_toml_array(out, "dialog_rules", c->dialog_rules);

    char *path = ivy_config_path();
    GError *err = NULL;
    gboolean ok = write_file_atomic(path, out->str, out->len, 0644, &err);
    g_free(path);
    g_string_free(out, TRUE);

    if (!ok) {
        show_toast(app, err ? err->message : "Failed to save config", "err");
        if (err) g_error_free(err);
        return FALSE;
    }
    trigger_ivy_reload(app, FALSE);
    return TRUE;
}

/* -------------------------------------------------------------------------- */
/* UI Building Blocks (iPadOS insetGrouped style)                             */
/* -------------------------------------------------------------------------- */

static GtkWidget *make_icon_badge(const char *icon_name, const char *hex_bg) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_size_request(box, 28, 28);
    gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
    gtk_style_context_add_class(gtk_widget_get_style_context(box), "icon-badge");

    GtkCssProvider *prov = gtk_css_provider_new();
    char *css = g_strdup_printf("box.icon-badge { background-color: %s; }", hex_bg);
    gtk_css_provider_load_from_data(prov, css, -1, NULL);
    gtk_style_context_add_provider(gtk_widget_get_style_context(box),
                                   GTK_STYLE_PROVIDER(prov),
                                   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(prov);
    g_free(css);

    GtkWidget *img = gtk_image_new_from_icon_name(icon_name, GTK_ICON_SIZE_BUTTON);
    gtk_image_set_pixel_size(GTK_IMAGE(img), 16);
    gtk_widget_set_halign(img, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(img, GTK_ALIGN_CENTER);
    gtk_box_pack_start(GTK_BOX(box), img, TRUE, TRUE, 0);
    return box;
}

static GtkWidget *make_page_container(GtkWidget **content_out) {
    GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);

    GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_margin_start(outer, 28);
    gtk_widget_set_margin_end(outer, 28);
    gtk_widget_set_margin_top(outer, 8);
    gtk_widget_set_margin_bottom(outer, 36);
    gtk_widget_set_halign(outer, GTK_ALIGN_CENTER);
    gtk_widget_set_size_request(outer, 680, -1);

    gtk_container_add(GTK_CONTAINER(sw), outer);
    *content_out = outer;
    return sw;
}

static GtkWidget *add_group(GtkWidget *page, const char *header, const char *footer) {
    if (header && *header) {
        char *upper = g_ascii_strup(header, -1);
        GtkWidget *hl = gtk_label_new(upper);
        g_free(upper);
        gtk_widget_set_halign(hl, GTK_ALIGN_START);
        gtk_style_context_add_class(gtk_widget_get_style_context(hl), "group-header");
        gtk_box_pack_start(GTK_BOX(page), hl, FALSE, FALSE, 0);
    }

    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(card), "inset-card");
    gtk_box_pack_start(GTK_BOX(page), card, FALSE, FALSE, 0);

    if (footer && *footer) {
        GtkWidget *fl = gtk_label_new(footer);
        gtk_label_set_line_wrap(GTK_LABEL(fl), TRUE);
        gtk_label_set_xalign(GTK_LABEL(fl), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(fl), "group-footer");
        gtk_box_pack_start(GTK_BOX(page), fl, FALSE, FALSE, 0);
    }
    return card;
}

static void maybe_add_sep(GtkWidget *card) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(card));
    if (children != NULL) {
        GtkWidget *sep = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_style_context_add_class(gtk_widget_get_style_context(sep), "row-sep");
        gtk_box_pack_start(GTK_BOX(card), sep, FALSE, FALSE, 0);
        g_list_free(children);
    }
}

static GtkWidget *add_card_row(GtkWidget *card, const char *title, const char *subtitle,
                               GtkWidget *right_widget, GtkWidget **sub_out) {
    maybe_add_sep(card);

    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    gtk_style_context_add_class(gtk_widget_get_style_context(row), "card-row");

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_valign(vbox, GTK_ALIGN_CENTER);

    GtkWidget *tl = gtk_label_new(title);
    gtk_label_set_xalign(GTK_LABEL(tl), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(tl), "row-title");
    gtk_box_pack_start(GTK_BOX(vbox), tl, FALSE, FALSE, 0);

    if (subtitle || sub_out) {
        GtkWidget *sl = gtk_label_new(subtitle ? subtitle : "");
        gtk_label_set_xalign(GTK_LABEL(sl), 0.0f);
        gtk_label_set_line_wrap(GTK_LABEL(sl), TRUE);
        gtk_style_context_add_class(gtk_widget_get_style_context(sl), "row-subtitle");
        gtk_box_pack_start(GTK_BOX(vbox), sl, FALSE, FALSE, 0);
        if (sub_out) {
            *sub_out = sl;
        }
    }

    gtk_box_pack_start(GTK_BOX(row), vbox, TRUE, TRUE, 0);
    if (right_widget) {
        gtk_widget_set_valign(right_widget, GTK_ALIGN_CENTER);
        gtk_box_pack_end(GTK_BOX(row), right_widget, FALSE, FALSE, 0);
    }
    gtk_box_pack_start(GTK_BOX(card), row, FALSE, FALSE, 0);
    return row;
}

static GtkWidget *make_styled_btn(const char *label, const char *style_class) {
    GtkWidget *btn = gtk_button_new_with_label(label);
    gtk_style_context_add_class(gtk_widget_get_style_context(btn),
                                style_class ? style_class : "ivy-btn");
    return btn;
}

static GtkWidget *make_switch_row(GtkWidget *card, const char *title, const char *subtitle,
                                  GtkWidget **sw_out) {
    GtkWidget *sw = gtk_switch_new();
    add_card_row(card, title, subtitle, sw, NULL);
    *sw_out = sw;
    return sw;
}

static GtkWidget *make_slider_row(GtkWidget *card, const char *title, const char *subtitle,
                                  double min, double max, double step,
                                  GtkWidget **scale_out, GtkWidget **val_lbl_out) {
    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, min, max, step);
    gtk_scale_set_draw_value(GTK_SCALE(scale), FALSE);
    gtk_widget_set_size_request(scale, 200, -1);

    GtkWidget *vlbl = gtk_label_new("");
    gtk_widget_set_size_request(vlbl, 64, -1);
    gtk_label_set_xalign(GTK_LABEL(vlbl), 1.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(vlbl), "row-value");

    gtk_box_pack_start(GTK_BOX(hbox), scale, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(hbox), vlbl, FALSE, FALSE, 0);
    add_card_row(card, title, subtitle, hbox, NULL);
    *scale_out = scale;
    if (val_lbl_out) {
        *val_lbl_out = vlbl;
    }
    return scale;
}

static void show_error_dialog(GtkWindow *parent, const char *title, const char *msg) {
    GtkWidget *dlg = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL,
                                            GTK_MESSAGE_ERROR, GTK_BUTTONS_OK,
                                            "%s", title);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dlg), "%s", msg);
    gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
}

static gboolean confirm_dialog(GtkWindow *parent, const char *title, const char *msg,
                               const char *ok_label) {
    GtkWidget *dlg = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL,
                                            GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
                                            "%s", title);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dlg), "%s", msg);
    gtk_dialog_add_button(GTK_DIALOG(dlg), "Cancel", GTK_RESPONSE_CANCEL);
    gtk_dialog_add_button(GTK_DIALOG(dlg), ok_label, GTK_RESPONSE_OK);
    int resp = gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
    return resp == GTK_RESPONSE_OK;
}

/* -------------------------------------------------------------------------- */
/* Pane 1: Wi-Fi & Bluetooth                                                  */
/* -------------------------------------------------------------------------- */

static void refresh_network_status(SettingsApp *app) {
    app->net_updating = TRUE;

    /* Wi-Fi via nmcli */
    gboolean ok = FALSE;
    const char *wifi_radio_argv[] = {"nmcli", "radio", "wifi", NULL};
    char *radio = run_cmd_sync(wifi_radio_argv, &ok);
    if (ok && radio) {
        gboolean enabled = (g_ascii_strcasecmp(radio, "enabled") == 0);
        gtk_switch_set_active(GTK_SWITCH(app->wifi_switch), enabled);
        gtk_widget_set_sensitive(app->wifi_switch, TRUE);
        if (enabled) {
            const char *ssid_argv[] = {"nmcli", "-t", "-f", "ACTIVE,SSID", "dev", "wifi", NULL};
            gboolean sok = FALSE;
            char *list = run_cmd_sync(ssid_argv, &sok);
            char *active_ssid = NULL;
            if (sok && list) {
                char **lines = g_strsplit(list, "\n", -1);
                for (int i = 0; lines[i]; i++) {
                    if (g_str_has_prefix(lines[i], "yes:")) {
                        active_ssid = g_strdup(lines[i] + 4);
                        break;
                    }
                }
                g_strfreev(lines);
            }
            g_free(list);
            if (active_ssid && *active_ssid) {
                char *msg = g_strdup_printf("Connected to %s", active_ssid);
                gtk_label_set_text(GTK_LABEL(app->wifi_status_lbl), msg);
                g_free(msg);
            } else {
                gtk_label_set_text(GTK_LABEL(app->wifi_status_lbl), "On — Not connected");
            }
            g_free(active_ssid);
        } else {
            gtk_label_set_text(GTK_LABEL(app->wifi_status_lbl), "Off");
        }
    } else {
        gtk_widget_set_sensitive(app->wifi_switch, FALSE);
        gtk_label_set_text(GTK_LABEL(app->wifi_status_lbl), "nmcli unavailable");
    }
    g_free(radio);

    /* Bluetooth via bluetoothctl */
    const char *bt_argv[] = {"bluetoothctl", "show", NULL};
    gboolean bok = FALSE;
    char *bt_out = run_cmd_sync(bt_argv, &bok);
    if (bok && bt_out) {
        gboolean powered = (strstr(bt_out, "Powered: yes") != NULL);
        gtk_switch_set_active(GTK_SWITCH(app->bt_switch), powered);
        gtk_widget_set_sensitive(app->bt_switch, TRUE);
        if (powered) {
            const char *dev_argv[] = {"bluetoothctl", "devices", "Connected", NULL};
            gboolean dok = FALSE;
            char *devs = run_cmd_sync(dev_argv, &dok);
            if (dok && devs && *devs) {
                char **lines = g_strsplit(devs, "\n", -1);
                GString *names = g_string_new("Connected: ");
                int count = 0;
                for (int i = 0; lines[i]; i++) {
                    if (g_str_has_prefix(lines[i], "Device ")) {
                        const char *sp = strchr(lines[i] + 7, ' ');
                        if (sp && *(sp + 1)) {
                            if (count > 0) g_string_append(names, ", ");
                            g_string_append(names, sp + 1);
                            count++;
                        }
                    }
                }
                g_strfreev(lines);
                gtk_label_set_text(GTK_LABEL(app->bt_status_lbl),
                                   count > 0 ? names->str : "On — No devices connected");
                g_string_free(names, TRUE);
            } else {
                gtk_label_set_text(GTK_LABEL(app->bt_status_lbl), "On — No devices connected");
            }
            g_free(devs);
        } else {
            gtk_label_set_text(GTK_LABEL(app->bt_status_lbl), "Off");
        }
    } else {
        gtk_widget_set_sensitive(app->bt_switch, FALSE);
        gtk_label_set_text(GTK_LABEL(app->bt_status_lbl), "bluetoothctl unavailable");
    }
    g_free(bt_out);

    app->net_updating = FALSE;
}

static gboolean delayed_net_refresh(gpointer data) {
    refresh_network_status((SettingsApp *)data);
    return G_SOURCE_REMOVE;
}

static gboolean on_wifi_toggled(GtkSwitch *sw, gboolean state, gpointer user_data) {
    (void)sw;
    SettingsApp *app = user_data;
    if (app->net_updating) return FALSE;
    const char *argv[] = {"nmcli", "radio", "wifi", state ? "on" : "off", NULL};
    g_spawn_async(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL);
    g_timeout_add(700, delayed_net_refresh, app);
    show_toast(app, state ? "Turning Wi-Fi On" : "Turning Wi-Fi Off", "info");
    return FALSE;
}

static gboolean on_bt_toggled(GtkSwitch *sw, gboolean state, gpointer user_data) {
    (void)sw;
    SettingsApp *app = user_data;
    if (app->net_updating) return FALSE;
    const char *argv[] = {"bluetoothctl", "power", state ? "on" : "off", NULL};
    g_spawn_async(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL);
    g_timeout_add(700, delayed_net_refresh, app);
    show_toast(app, state ? "Turning Bluetooth On" : "Turning Bluetooth Off", "info");
    return FALSE;
}

static void on_manage_wifi(GtkButton *btn, gpointer user_data) {
    (void)btn; (void)user_data;
    spawn_detached("ivy-network-menu --wifi");
}

static void on_manage_bt(GtkButton *btn, gpointer user_data) {
    (void)btn; (void)user_data;
    spawn_detached("ivy-network-menu --bluetooth");
}

static void on_refresh_net(GtkButton *btn, gpointer user_data) {
    (void)btn;
    refresh_network_status((SettingsApp *)user_data);
    show_toast((SettingsApp *)user_data, "Refreshed", "info");
}

static GtkWidget *build_wifi_bt_page(SettingsApp *app) {
    GtkWidget *page = NULL;
    GtkWidget *sw = make_page_container(&page);

    GtkWidget *wifi_card = add_group(page, "Wi-Fi",
                                     "Use Manage Wi-Fi Networks to join networks or enter passwords.");
    app->wifi_switch = gtk_switch_new();
    add_card_row(wifi_card, "Wi-Fi", "Checking...", app->wifi_switch, &app->wifi_status_lbl);
    g_signal_connect(app->wifi_switch, "state-set", G_CALLBACK(on_wifi_toggled), app);

    GtkWidget *btn_wifi = make_styled_btn("Manage Wi-Fi Networks...", "ivy-btn-primary");
    g_signal_connect(btn_wifi, "clicked", G_CALLBACK(on_manage_wifi), app);
    add_card_row(wifi_card, "Networks", "Open Ivy's Wi-Fi popover menu", btn_wifi, NULL);

    GtkWidget *bt_card = add_group(page, "Bluetooth",
                                   "Use Manage Bluetooth Devices to pair headphones, keyboards, and mice.");
    app->bt_switch = gtk_switch_new();
    add_card_row(bt_card, "Bluetooth", "Checking...", app->bt_switch, &app->bt_status_lbl);
    g_signal_connect(app->bt_switch, "state-set", G_CALLBACK(on_bt_toggled), app);

    GtkWidget *btn_bt = make_styled_btn("Manage Bluetooth Devices...", "ivy-btn");
    g_signal_connect(btn_bt, "clicked", G_CALLBACK(on_manage_bt), app);
    add_card_row(bt_card, "Devices", "Open Ivy's Bluetooth popover menu", btn_bt, NULL);

    GtkWidget *util_card = add_group(page, "Status", NULL);
    GtkWidget *btn_ref = make_styled_btn("Refresh Status", "ivy-btn");
    g_signal_connect(btn_ref, "clicked", G_CALLBACK(on_refresh_net), app);
    add_card_row(util_card, "Connection State", "Re-query NetworkManager and BlueZ", btn_ref, NULL);

    return sw;
}

/* -------------------------------------------------------------------------- */
/* Pane 2: Display & Sound                                                    */
/* -------------------------------------------------------------------------- */

static gboolean read_gtk_dark_theme(void) {
    char *path = gtk3_settings_path();
    GKeyFile *kf = g_key_file_new();
    gboolean dark = TRUE;
    if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL)) {
        GError *err = NULL;
        int val = g_key_file_get_integer(kf, "Settings", "gtk-application-prefer-dark-theme", &err);
        if (!err) {
            dark = (val != 0);
        } else {
            g_error_free(err);
        }
    }
    g_key_file_free(kf);
    g_free(path);
    return dark;
}

static gboolean write_gtk_dark_theme(SettingsApp *app, gboolean dark) {
    char *path = gtk3_settings_path();
    GKeyFile *kf = g_key_file_new();
    g_key_file_load_from_file(kf, path, G_KEY_FILE_KEEP_COMMENTS, NULL);
    g_key_file_set_integer(kf, "Settings", "gtk-application-prefer-dark-theme", dark ? 1 : 0);
    gsize len = 0;
    char *data = g_key_file_to_data(kf, &len, NULL);
    g_key_file_free(kf);

    GError *err = NULL;
    gboolean ok = write_file_atomic(path, data, len, 0644, &err);
    g_free(data);
    g_free(path);
    if (!ok) {
        show_toast(app, err ? err->message : "Failed to save GTK theme", "err");
        if (err) g_error_free(err);
        return FALSE;
    }
    GtkSettings *settings = gtk_settings_get_default();
    if (settings) {
        g_object_set(settings, "gtk-application-prefer-dark-theme", dark, NULL);
    }
    show_toast(app, "Theme Saved", "ok");
    return TRUE;
}

static void refresh_display_sound(SettingsApp *app) {
    app->sound_updating = TRUE;

    /* Brightness */
    gboolean ok = FALSE;
    const char *bget[] = {"brightnessctl", "get", NULL};
    const char *bmax[] = {"brightnessctl", "max", NULL};
    char *s_cur = run_cmd_sync(bget, &ok);
    gboolean ok2 = FALSE;
    char *s_max = run_cmd_sync(bmax, &ok2);
    if (ok && ok2 && s_cur && s_max) {
        int cur = atoi(s_cur);
        int mx = atoi(s_max);
        if (mx > 0) {
            app->has_brightnessctl = TRUE;
            app->bri_max = mx;
            int pct = (int)CLAMP((double)cur * 100.0 / (double)mx + 0.5, 0.0, 100.0);
            gtk_widget_set_sensitive(app->bri_scale, TRUE);
            gtk_range_set_value(GTK_RANGE(app->bri_scale), pct);
            char buf[32];
            snprintf(buf, sizeof(buf), "%d%%", pct);
            gtk_label_set_text(GTK_LABEL(app->bri_val_lbl), buf);
            gtk_label_set_text(GTK_LABEL(app->bri_row_hint), "Built-in backlight level");
        }
    } else {
        app->has_brightnessctl = FALSE;
        gtk_widget_set_sensitive(app->bri_scale, FALSE);
        gtk_label_set_text(GTK_LABEL(app->bri_val_lbl), "N/A");
        gtk_label_set_text(GTK_LABEL(app->bri_row_hint), "brightnessctl unavailable or no backlight");
    }
    g_free(s_cur);
    g_free(s_max);

    /* Volume: prefer wpctl, fallback to pactl */
    const char *wvol[] = {"wpctl", "get-volume", "@DEFAULT_AUDIO_SINK@", NULL};
    gboolean wok = FALSE;
    char *wv = run_cmd_sync(wvol, &wok);
    if (wok && wv && strstr(wv, "Volume:")) {
        app->use_pactl = FALSE;
        double f = 0.0;
        if (sscanf(wv, "Volume: %lf", &f) == 1) {
            int pct = (int)CLAMP(f * 100.0 + 0.5, 0.0, 150.0);
            gboolean muted = (strstr(wv, "MUTED") != NULL);
            gtk_range_set_value(GTK_RANGE(app->vol_scale), pct);
            gtk_switch_set_active(GTK_SWITCH(app->mute_switch), muted);
            char buf[32];
            snprintf(buf, sizeof(buf), "%d%%", pct);
            gtk_label_set_text(GTK_LABEL(app->vol_val_lbl), buf);
            gtk_widget_set_sensitive(app->vol_scale, TRUE);
            gtk_widget_set_sensitive(app->mute_switch, TRUE);
        }
        const char *winsp[] = {"wpctl", "inspect", "@DEFAULT_AUDIO_SINK@", NULL};
        gboolean iok = FALSE;
        char *info = run_cmd_sync(winsp, &iok);
        char *sink_name = NULL;
        if (iok && info) {
            char **lines = g_strsplit(info, "\n", -1);
            for (int i = 0; lines[i]; i++) {
                if (strstr(lines[i], "node.description =")) {
                    const char *eq = strchr(lines[i], '=');
                    if (eq) sink_name = parse_toml_string(eq + 1);
                    break;
                }
            }
            g_strfreev(lines);
        }
        g_free(info);
        gtk_label_set_text(GTK_LABEL(app->sink_name_lbl),
                           (sink_name && *sink_name) ? sink_name : "Default Audio Output");
        g_free(sink_name);
    } else {
        const char *pvol[] = {"pactl", "get-sink-volume", "@DEFAULT_SINK@", NULL};
        gboolean pok = FALSE;
        char *pv = run_cmd_sync(pvol, &pok);
        if (pok && pv) {
            app->use_pactl = TRUE;
            int pct = 0;
            const char *pct_p = strchr(pv, '%');
            if (pct_p) {
                const char *start = pct_p;
                while (start > pv && isdigit((unsigned char)*(start - 1))) start--;
                pct = (int)CLAMP(atoi(start), 0, 150);
            }
            gtk_range_set_value(GTK_RANGE(app->vol_scale), pct);
            char buf[32];
            snprintf(buf, sizeof(buf), "%d%%", pct);
            gtk_label_set_text(GTK_LABEL(app->vol_val_lbl), buf);
            const char *pmute[] = {"pactl", "get-sink-mute", "@DEFAULT_SINK@", NULL};
            gboolean mok = FALSE;
            char *mv = run_cmd_sync(pmute, &mok);
            gtk_switch_set_active(GTK_SWITCH(app->mute_switch),
                                  mok && mv && strstr(mv, "yes") != NULL);
            g_free(mv);
            const char *pname[] = {"pactl", "get-default-sink", NULL};
            gboolean nok = FALSE;
            char *sn = run_cmd_sync(pname, &nok);
            gtk_label_set_text(GTK_LABEL(app->sink_name_lbl),
                               (nok && sn && *sn) ? sn : "Default Audio Sink");
            g_free(sn);
            gtk_widget_set_sensitive(app->vol_scale, TRUE);
            gtk_widget_set_sensitive(app->mute_switch, TRUE);
        } else {
            gtk_widget_set_sensitive(app->vol_scale, FALSE);
            gtk_widget_set_sensitive(app->mute_switch, FALSE);
            gtk_label_set_text(GTK_LABEL(app->vol_val_lbl), "N/A");
            gtk_label_set_text(GTK_LABEL(app->sink_name_lbl), "No audio backend detected");
        }
        g_free(pv);
    }
    g_free(wv);

    gtk_switch_set_active(GTK_SWITCH(app->dark_theme_switch), read_gtk_dark_theme());
    app->sound_updating = FALSE;
}

static void on_bri_changed(GtkRange *range, gpointer user_data) {
    SettingsApp *app = user_data;
    if (app->sound_updating || !app->has_brightnessctl) return;
    int pct = (int)CLAMP(gtk_range_get_value(range) + 0.5, 1.0, 100.0);
    char buf[32];
    snprintf(buf, sizeof(buf), "%d%%", pct);
    gtk_label_set_text(GTK_LABEL(app->bri_val_lbl), buf);
    const char *argv[] = {"brightnessctl", "set", buf, NULL};
    g_spawn_async(NULL, (char **)argv, NULL,
                  G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                  NULL, NULL, NULL, NULL);
}

static void on_vol_changed(GtkRange *range, gpointer user_data) {
    SettingsApp *app = user_data;
    if (app->sound_updating) return;
    int pct = (int)CLAMP(gtk_range_get_value(range) + 0.5, 0.0, 150.0);
    char buf[32];
    snprintf(buf, sizeof(buf), "%d%%", pct);
    gtk_label_set_text(GTK_LABEL(app->vol_val_lbl), buf);
    if (app->use_pactl) {
        const char *argv[] = {"pactl", "set-sink-volume", "@DEFAULT_SINK@", buf, NULL};
        g_spawn_async(NULL, (char **)argv, NULL,
                      G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                      NULL, NULL, NULL, NULL);
    } else {
        char fbuf[G_ASCII_DTOSTR_BUF_SIZE];
        g_ascii_formatd(fbuf, sizeof(fbuf), "%.2f", (double)pct / 100.0);
        const char *argv[] = {"wpctl", "set-volume", "@DEFAULT_AUDIO_SINK@", fbuf, NULL};
        g_spawn_async(NULL, (char **)argv, NULL,
                      G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                      NULL, NULL, NULL, NULL);
    }
}

static gboolean on_mute_toggled(GtkSwitch *sw, gboolean state, gpointer user_data) {
    (void)sw;
    SettingsApp *app = user_data;
    if (app->sound_updating) return FALSE;
    if (app->use_pactl) {
        const char *argv[] = {"pactl", "set-sink-mute", "@DEFAULT_SINK@", state ? "1" : "0", NULL};
        g_spawn_async(NULL, (char **)argv, NULL,
                      G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                      NULL, NULL, NULL, NULL);
    } else {
        const char *argv[] = {"wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", state ? "1" : "0", NULL};
        g_spawn_async(NULL, (char **)argv, NULL,
                      G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                      NULL, NULL, NULL, NULL);
    }
    return FALSE;
}

static gboolean on_dark_theme_toggled(GtkSwitch *sw, gboolean state, gpointer user_data) {
    (void)sw;
    SettingsApp *app = user_data;
    if (app->sound_updating) return FALSE;
    write_gtk_dark_theme(app, state);
    return FALSE;
}

static GtkWidget *build_display_sound_page(SettingsApp *app) {
    GtkWidget *page = NULL;
    GtkWidget *sw = make_page_container(&page);

    GtkWidget *disp_card = add_group(page, "Display", NULL);
    make_slider_row(disp_card, "Brightness", "Built-in backlight level",
                    1.0, 100.0, 1.0, &app->bri_scale, &app->bri_val_lbl);
    /* Grab subtitle label from the last row for dynamic availability text */
    GList *rows = gtk_container_get_children(GTK_CONTAINER(disp_card));
    GtkWidget *last_row = g_list_last(rows)->data;
    GList *rkids = gtk_container_get_children(GTK_CONTAINER(last_row));
    GList *tkids = gtk_container_get_children(GTK_CONTAINER(rkids->data));
    app->bri_row_hint = g_list_nth_data(tkids, 1);
    g_list_free(tkids);
    g_list_free(rkids);
    g_list_free(rows);
    g_signal_connect(app->bri_scale, "value-changed", G_CALLBACK(on_bri_changed), app);

    GtkWidget *app_card = add_group(page, "Appearance",
                                    "Applies to GTK3 apps via ~/.config/gtk-3.0/settings.ini.");
    make_switch_row(app_card, "Dark Theme", "Prefer dark surfaces across GTK applications",
                    &app->dark_theme_switch);
    g_signal_connect(app->dark_theme_switch, "state-set", G_CALLBACK(on_dark_theme_toggled), app);

    GtkWidget *snd_card = add_group(page, "Sound",
                                    "Controls default PipeWire / PulseAudio sink (up to 150% boost).");
    make_slider_row(snd_card, "Output Volume", "Default sink",
                    0.0, 150.0, 1.0, &app->vol_scale, &app->vol_val_lbl);
    rows = gtk_container_get_children(GTK_CONTAINER(snd_card));
    last_row = g_list_last(rows)->data;
    rkids = gtk_container_get_children(GTK_CONTAINER(last_row));
    tkids = gtk_container_get_children(GTK_CONTAINER(rkids->data));
    app->sink_name_lbl = g_list_nth_data(tkids, 1);
    g_list_free(tkids);
    g_list_free(rkids);
    g_list_free(rows);
    g_signal_connect(app->vol_scale, "value-changed", G_CALLBACK(on_vol_changed), app);

    make_switch_row(snd_card, "Mute Output", "Silence audio output", &app->mute_switch);
    g_signal_connect(app->mute_switch, "state-set", G_CALLBACK(on_mute_toggled), app);

    return sw;
}

/* -------------------------------------------------------------------------- */
/* Pane 3: Wallpaper                                                          */
/* -------------------------------------------------------------------------- */

static const char *const WP_EXTS[] = {"jpg", "jpeg", "png", "webp", NULL};

static char *find_current_wallpaper(void) {
    char *dir = ivy_config_dir();
    for (int i = 0; WP_EXTS[i]; i++) {
        char *name = g_strdup_printf("wallpaper.%s", WP_EXTS[i]);
        char *full = g_build_filename(dir, name, NULL);
        g_free(name);
        if (access(full, R_OK) == 0) {
            g_free(dir);
            return full;
        }
        g_free(full);
    }
    g_free(dir);
    return NULL;
}

static void remove_existing_wallpapers(void) {
    char *dir = ivy_config_dir();
    for (int i = 0; WP_EXTS[i]; i++) {
        char *name = g_strdup_printf("wallpaper.%s", WP_EXTS[i]);
        char *full = g_build_filename(dir, name, NULL);
        g_free(name);
        unlink(full);
        g_free(full);
    }
    g_free(dir);
}

static void reload_wallpaper_preview(SettingsApp *app) {
    g_clear_object(&app->wp_pixbuf);
    g_free(app->wp_current_path);
    app->wp_current_path = find_current_wallpaper();

    if (app->wp_current_path) {
        GError *err = NULL;
        app->wp_pixbuf = gdk_pixbuf_new_from_file(app->wp_current_path, &err);
        if (!app->wp_pixbuf && err) {
            g_error_free(err);
        }
        gtk_label_set_text(GTK_LABEL(app->wp_path_lbl), app->wp_current_path);
    } else {
        gtk_label_set_text(GTK_LABEL(app->wp_path_lbl), "Ivy Brand Gradient (#1E232A → #1B5E34)");
    }
    gtk_widget_queue_draw(app->wp_preview);
}

static gboolean on_wp_preview_draw(GtkWidget *widget, cairo_t *cr, gpointer user_data) {
    SettingsApp *app = user_data;
    int w = gtk_widget_get_allocated_width(widget);
    int h = gtk_widget_get_allocated_height(widget);
    if (w <= 0 || h <= 0) return TRUE;

    /* Rounded clip */
    double r = 12.0;
    cairo_new_sub_path(cr);
    cairo_arc(cr, w - r, r, r, -G_PI / 2, 0);
    cairo_arc(cr, w - r, h - r, r, 0, G_PI / 2);
    cairo_arc(cr, r, h - r, r, G_PI / 2, G_PI);
    cairo_arc(cr, r, r, r, G_PI, 3 * G_PI / 2);
    cairo_close_path(cr);
    cairo_clip(cr);

    if (app->wp_pixbuf) {
        int iw = gdk_pixbuf_get_width(app->wp_pixbuf);
        int ih = gdk_pixbuf_get_height(app->wp_pixbuf);
        double sx = (double)w / (double)iw;
        double sy = (double)h / (double)ih;
        double sc = sx > sy ? sx : sy;
        double ox = ((double)w - (double)iw * sc) * 0.5;
        double oy = ((double)h - (double)ih * sc) * 0.5;
        cairo_save(cr);
        cairo_translate(cr, ox, oy);
        cairo_scale(cr, sc, sc);
        gdk_cairo_set_source_pixbuf(cr, app->wp_pixbuf, 0.0, 0.0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
        cairo_paint(cr);
        cairo_restore(cr);
    } else {
        cairo_pattern_t *grad = cairo_pattern_create_linear(0, 0, w, h);
        cairo_pattern_add_color_stop_rgb(grad, 0.0, 0x1E / 255.0, 0x23 / 255.0, 0x2A / 255.0);
        cairo_pattern_add_color_stop_rgb(grad, 1.0, 0x1B / 255.0, 0x5E / 255.0, 0x34 / 255.0);
        cairo_set_source(cr, grad);
        cairo_paint(cr);
        cairo_pattern_destroy(grad);
    }
    return TRUE;
}

static void relaunch_wallpaper_daemon(const char *img_path) {
    if (img_path && *img_path) {
        char *quoted = g_shell_quote(img_path);
        char *cmd = g_strdup_printf("ivy-wallpaper %s", quoted);
        spawn_detached(cmd);
        g_free(cmd);
        g_free(quoted);
    } else {
        spawn_detached("ivy-wallpaper");
    }
}

static void on_choose_wallpaper(GtkButton *btn, gpointer user_data) {
    (void)btn;
    SettingsApp *app = user_data;
    GtkWidget *dlg = gtk_file_chooser_dialog_new(
        "Choose Wallpaper Image", GTK_WINDOW(app->window),
        GTK_FILE_CHOOSER_ACTION_OPEN,
        "Cancel", GTK_RESPONSE_CANCEL,
        "Set Wallpaper", GTK_RESPONSE_ACCEPT, NULL);

    GtkFileFilter *filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, "Images (JPG, PNG, WebP)");
    gtk_file_filter_add_pattern(filter, "*.jpg");
    gtk_file_filter_add_pattern(filter, "*.jpeg");
    gtk_file_filter_add_pattern(filter, "*.png");
    gtk_file_filter_add_pattern(filter, "*.webp");
    gtk_file_filter_add_pattern(filter, "*.JPG");
    gtk_file_filter_add_pattern(filter, "*.JPEG");
    gtk_file_filter_add_pattern(filter, "*.PNG");
    gtk_file_filter_add_pattern(filter, "*.WEBP");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dlg), filter);

    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        char *src = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dlg));
        if (src) {
            const char *dot = strrchr(src, '.');
            const char *ext = "jpg";
            if (dot && dot[1] != '\0') {
                if (g_ascii_strcasecmp(dot + 1, "png") == 0) ext = "png";
                else if (g_ascii_strcasecmp(dot + 1, "webp") == 0) ext = "webp";
                else if (g_ascii_strcasecmp(dot + 1, "jpeg") == 0) ext = "jpeg";
                else ext = "jpg";
            }

            char *dir = ivy_config_dir();
            g_mkdir_with_parents(dir, 0755);
            char *dst_name = g_strdup_printf("wallpaper.%s", ext);
            char *dst = g_build_filename(dir, dst_name, NULL);
            g_free(dst_name);
            g_free(dir);

            GFile *sf = g_file_new_for_path(src);
            GFile *df = g_file_new_for_path(dst);
            char *data = NULL;
            gsize len = 0;
            GError *err = NULL;
            if (g_file_get_contents(src, &data, &len, &err)) {
                remove_existing_wallpapers();
                if (write_file_atomic(dst, data, len, 0644, &err)) {
                    reload_wallpaper_preview(app);
                    relaunch_wallpaper_daemon(dst);
                    show_toast(app, "Wallpaper Updated", "ok");
                } else {
                    show_toast(app, err ? err->message : "Copy failed", "err");
                    if (err) g_error_free(err);
                }
                g_free(data);
            } else {
                show_toast(app, err ? err->message : "Read failed", "err");
                if (err) g_error_free(err);
            }
            g_object_unref(sf);
            g_object_unref(df);
            g_free(dst);
            g_free(src);
        }
    }
    gtk_widget_destroy(dlg);
}

static void on_reset_wallpaper(GtkButton *btn, gpointer user_data) {
    (void)btn;
    SettingsApp *app = user_data;
    remove_existing_wallpapers();
    reload_wallpaper_preview(app);
    relaunch_wallpaper_daemon(NULL);
    show_toast(app, "Brand Gradient Active", "ok");
}

static GtkWidget *build_wallpaper_page(SettingsApp *app) {
    GtkWidget *page = NULL;
    GtkWidget *sw = make_page_container(&page);

    GtkWidget *prev_card = add_group(page, "Preview", NULL);
    GtkWidget *pwrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_start(pwrap, 16);
    gtk_widget_set_margin_end(pwrap, 16);
    gtk_widget_set_margin_top(pwrap, 16);
    gtk_widget_set_margin_bottom(pwrap, 16);

    app->wp_preview = gtk_drawing_area_new();
    gtk_widget_set_size_request(app->wp_preview, 480, 300);
    gtk_style_context_add_class(gtk_widget_get_style_context(app->wp_preview), "wp-frame");
    g_signal_connect(app->wp_preview, "draw", G_CALLBACK(on_wp_preview_draw), app);
    gtk_box_pack_start(GTK_BOX(pwrap), app->wp_preview, FALSE, FALSE, 0);

    app->wp_path_lbl = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(app->wp_path_lbl), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_xalign(GTK_LABEL(app->wp_path_lbl), 0.5f);
    gtk_style_context_add_class(gtk_widget_get_style_context(app->wp_path_lbl), "row-subtitle");
    gtk_box_pack_start(GTK_BOX(pwrap), app->wp_path_lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(prev_card), pwrap, FALSE, FALSE, 0);

    GtkWidget *act_card = add_group(page, "Background Image",
                                    "Selected images are copied to ~/.config/ivy/wallpaper.<ext> and applied immediately via ivy-wallpaper.");
    GtkWidget *btn_choose = make_styled_btn("Choose Image...", "ivy-btn-primary");
    g_signal_connect(btn_choose, "clicked", G_CALLBACK(on_choose_wallpaper), app);
    add_card_row(act_card, "Custom Image", "Select a JPG, PNG, or WebP file", btn_choose, NULL);

    GtkWidget *btn_grad = make_styled_btn("Use Ivy Brand Gradient", "ivy-btn");
    g_signal_connect(btn_grad, "clicked", G_CALLBACK(on_reset_wallpaper), app);
    add_card_row(act_card, "Default Backdrop", "Deep Graphite to Ivy Green gradient", btn_grad, NULL);

    return sw;
}

/* -------------------------------------------------------------------------- */
/* Reusable string list card helper (dialog_rules & autostart)                */
/* -------------------------------------------------------------------------- */

typedef struct {
    SettingsApp *app;
    GPtrArray *arr;
    guint index;
    void (*rebuild_fn)(SettingsApp *);
} ListRemoveCtx;

static void free_list_remove_ctx(gpointer data, GClosure *closure) {
    (void)closure;
    g_free(data);
}

static void on_list_item_remove(GtkButton *btn, gpointer user_data) {
    (void)btn;
    ListRemoveCtx *ctx = user_data;
    if (ctx->index < ctx->arr->len) {
        g_ptr_array_remove_index(ctx->arr, ctx->index);
        ivy_config_save(ctx->app);
        ctx->rebuild_fn(ctx->app);
    }
}

static void populate_string_list_box(SettingsApp *app, GtkWidget *box, GPtrArray *arr,
                                     const char *empty_msg, void (*rebuild_fn)(SettingsApp *)) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(box));
    for (GList *l = children; l; l = l->next) {
        gtk_widget_destroy(GTK_WIDGET(l->data));
    }
    g_list_free(children);

    if (!arr || arr->len == 0) {
        GtkWidget *lbl = gtk_label_new(empty_msg);
        gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(lbl), "row-subtitle");
        GtkWidget *wrap = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_style_context_add_class(gtk_widget_get_style_context(wrap), "card-row");
        gtk_box_pack_start(GTK_BOX(wrap), lbl, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(box), wrap, FALSE, FALSE, 0);
        gtk_widget_show_all(box);
        return;
    }

    for (guint i = 0; i < arr->len; i++) {
        maybe_add_sep(box);
        const char *val = g_ptr_array_index(arr, i);
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
        gtk_style_context_add_class(gtk_widget_get_style_context(row), "card-row");

        GtkWidget *lbl = gtk_label_new(val);
        gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_MIDDLE);
        gtk_style_context_add_class(gtk_widget_get_style_context(lbl), "row-title");
        gtk_box_pack_start(GTK_BOX(row), lbl, TRUE, TRUE, 0);

        GtkWidget *rm = make_styled_btn("Remove", "ivy-btn");
        ListRemoveCtx *ctx = g_new0(ListRemoveCtx, 1);
        ctx->app = app;
        ctx->arr = arr;
        ctx->index = i;
        ctx->rebuild_fn = rebuild_fn;
        g_signal_connect_data(rm, "clicked", G_CALLBACK(on_list_item_remove),
                              ctx, free_list_remove_ctx, 0);
        gtk_box_pack_end(GTK_BOX(row), rm, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(box), row, FALSE, FALSE, 0);
    }
    gtk_widget_show_all(box);
}

/* -------------------------------------------------------------------------- */
/* Pane 4: Desktop & Spaces                                                   */
/* -------------------------------------------------------------------------- */

static void rebuild_dialog_rules(SettingsApp *app) {
    populate_string_list_box(app, app->dialog_rules_box, app->cfg.dialog_rules,
                             "No custom dialog rules configured.", rebuild_dialog_rules);
}

static gboolean on_bh_switch(GtkSwitch *sw, gboolean state, gpointer user_data) {
    SettingsApp *app = user_data;
    if (app->loading_ui) return FALSE;
    if (GTK_WIDGET(sw) == app->sw_autohide) app->cfg.bh_autohide_menu_bar = state;
    else if (GTK_WIDGET(sw) == app->sw_macos_shortcuts) app->cfg.bh_macos_shortcuts = state;
    else if (GTK_WIDGET(sw) == app->sw_close_cmd_w) app->cfg.bh_close_on_cmd_w = state;
    ivy_config_save(app);
    return FALSE;
}

static void on_anim_ms_changed(GtkRange *range, gpointer user_data) {
    SettingsApp *app = user_data;
    int v = (int)(gtk_range_get_value(range) + 0.5);
    char buf[32];
    snprintf(buf, sizeof(buf), "%d ms", v);
    gtk_label_set_text(GTK_LABEL(app->lbl_anim_ms), buf);
    if (app->loading_ui) return;
    app->cfg.sp_animation_ms = v;
    ivy_config_save(app);
}

static void on_threshold_changed(GtkRange *range, gpointer user_data) {
    SettingsApp *app = user_data;
    double v = (double)(int)(gtk_range_get_value(range) + 0.5);
    char buf[32];
    snprintf(buf, sizeof(buf), "%.0f", v);
    gtk_label_set_text(GTK_LABEL(app->lbl_threshold), buf);
    if (app->loading_ui) return;
    app->cfg.sp_gesture_threshold = v;
    ivy_config_save(app);
}

static void on_fingers_changed(GtkComboBox *cb, gpointer user_data) {
    SettingsApp *app = user_data;
    if (app->loading_ui) return;
    int active = gtk_combo_box_get_active(cb);
    app->cfg.sp_gesture_fingers = (active == 1) ? 4 : 3;
    ivy_config_save(app);
}

static void on_add_dialog_rule(GtkButton *btn, gpointer user_data) {
    (void)btn;
    SettingsApp *app = user_data;
    const char *txt = gtk_entry_get_text(GTK_ENTRY(app->dialog_rule_entry));
    if (!txt) return;
    char *trimmed = g_strstrip(g_strdup(txt));
    if (*trimmed) {
        g_ptr_array_add(app->cfg.dialog_rules, trimmed);
        gtk_entry_set_text(GTK_ENTRY(app->dialog_rule_entry), "");
        ivy_config_save(app);
        rebuild_dialog_rules(app);
    } else {
        g_free(trimmed);
    }
}

static GtkWidget *build_desktop_spaces_page(SettingsApp *app) {
    GtkWidget *page = NULL;
    GtkWidget *sw = make_page_container(&page);

    GtkWidget *bh_card = add_group(page, "Desktop Behavior",
                                   "Changes are saved to config.toml and applied live via ivy ctl reload-config.");
    make_switch_row(bh_card, "Auto-Hide Menu Bar",
                    "Hide the top bar until the pointer touches the top edge",
                    &app->sw_autohide);
    make_switch_row(bh_card, "macOS Shortcuts",
                    "Translate Cmd+C/V/X/Z/A/F/S/T/W/R/L/N/P to Ctrl shortcuts",
                    &app->sw_macos_shortcuts);
    make_switch_row(bh_card, "Close Window on Cmd+W",
                    "When off, Cmd+W is forwarded to the app (e.g. close tab)",
                    &app->sw_close_cmd_w);
    g_signal_connect(app->sw_autohide, "state-set", G_CALLBACK(on_bh_switch), app);
    g_signal_connect(app->sw_macos_shortcuts, "state-set", G_CALLBACK(on_bh_switch), app);
    g_signal_connect(app->sw_close_cmd_w, "state-set", G_CALLBACK(on_bh_switch), app);

    GtkWidget *sp_card = add_group(page, "Spaces & Gestures", NULL);
    make_slider_row(sp_card, "Animation Duration", "Slide speed when switching Spaces",
                    50.0, 600.0, 10.0, &app->scale_anim_ms, &app->lbl_anim_ms);
    g_signal_connect(app->scale_anim_ms, "value-changed", G_CALLBACK(on_anim_ms_changed), app);

    app->combo_fingers = gtk_combo_box_text_new();
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(app->combo_fingers), "3 Fingers");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(app->combo_fingers), "4 Fingers");
    add_card_row(sp_card, "Swipe Gesture Fingers", "Horizontal swipe to switch Spaces",
                 app->combo_fingers, NULL);
    g_signal_connect(app->combo_fingers, "changed", G_CALLBACK(on_fingers_changed), app);

    make_slider_row(sp_card, "Swipe Threshold", "Accumulated travel required to switch",
                    20.0, 120.0, 1.0, &app->scale_threshold, &app->lbl_threshold);
    g_signal_connect(app->scale_threshold, "value-changed", G_CALLBACK(on_threshold_changed), app);

    GtkWidget *dr_group = add_group(page, "Floating Dialog Rules",
                                    "Case-insensitive app_id or title substrings forced to open as centered floating dialogs.");
    app->dialog_rules_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_pack_start(GTK_BOX(dr_group), app->dialog_rules_box, FALSE, FALSE, 0);

    maybe_add_sep(dr_group);
    GtkWidget *add_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_style_context_add_class(gtk_widget_get_style_context(add_row), "card-row");
    app->dialog_rule_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(app->dialog_rule_entry), "Substring (e.g. polkit, preferences)");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->dialog_rule_entry), "ivy-entry");
    GtkWidget *btn_add = make_styled_btn("Add", "ivy-btn-primary");
    g_signal_connect(btn_add, "clicked", G_CALLBACK(on_add_dialog_rule), app);
    g_signal_connect(app->dialog_rule_entry, "activate", G_CALLBACK(on_add_dialog_rule), app);
    gtk_box_pack_start(GTK_BOX(add_row), app->dialog_rule_entry, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(add_row), btn_add, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(dr_group), add_row, FALSE, FALSE, 0);

    return sw;
}

/* -------------------------------------------------------------------------- */
/* Pane 5: Keyboard                                                           */
/* -------------------------------------------------------------------------- */

static gboolean xkb_has_option(const char *opts, const char *token) {
    if (!opts || !*opts) return FALSE;
    char **parts = g_strsplit(opts, ",", -1);
    gboolean found = FALSE;
    for (int i = 0; parts[i]; i++) {
        char *p = g_strstrip(parts[i]);
        if (g_strcmp0(p, token) == 0) {
            found = TRUE;
            break;
        }
    }
    g_strfreev(parts);
    return found;
}

static char *xkb_set_option(const char *opts, const char *token, gboolean enabled) {
    GPtrArray *list = g_ptr_array_new_with_free_func(g_free);
    if (opts && *opts) {
        char **parts = g_strsplit(opts, ",", -1);
        for (int i = 0; parts[i]; i++) {
            char *p = g_strstrip(parts[i]);
            if (*p && g_strcmp0(p, token) != 0) {
                g_ptr_array_add(list, g_strdup(p));
            }
        }
        g_strfreev(parts);
    }
    if (enabled) {
        g_ptr_array_add(list, g_strdup(token));
    }
    GString *res = g_string_new("");
    for (guint i = 0; i < list->len; i++) {
        if (i > 0) g_string_append_c(res, ',');
        g_string_append(res, g_ptr_array_index(list, i));
    }
    g_ptr_array_free(list, TRUE);
    return g_string_free(res, FALSE);
}

static void on_kb_apply(GtkButton *btn, gpointer user_data) {
    (void)btn;
    SettingsApp *app = user_data;
    GtkWidget *le = gtk_bin_get_child(GTK_BIN(app->combo_kb_layout));
    GtkWidget *ve = gtk_bin_get_child(GTK_BIN(app->combo_kb_variant));

    g_free(app->cfg.kb_layout);
    g_free(app->cfg.kb_variant);
    g_free(app->cfg.kb_options);
    app->cfg.kb_layout = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(le))));
    app->cfg.kb_variant = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(ve))));
    app->cfg.kb_options = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(app->entry_kb_options))));

    app->loading_ui = TRUE;
    gtk_switch_set_active(GTK_SWITCH(app->sw_nocaps), xkb_has_option(app->cfg.kb_options, "ctrl:nocaps"));
    gtk_switch_set_active(GTK_SWITCH(app->sw_swap_alt_win), xkb_has_option(app->cfg.kb_options, "altwin:swap_alt_win"));
    app->loading_ui = FALSE;

    ivy_config_save(app);
}

static gboolean on_kb_opt_switch(GtkSwitch *sw, gboolean state, gpointer user_data) {
    SettingsApp *app = user_data;
    if (app->loading_ui) return FALSE;
    const char *tok = (GTK_WIDGET(sw) == app->sw_nocaps) ? "ctrl:nocaps" : "altwin:swap_alt_win";
    char *next = xkb_set_option(app->cfg.kb_options, tok, state);
    g_free(app->cfg.kb_options);
    app->cfg.kb_options = next;
    app->loading_ui = TRUE;
    gtk_entry_set_text(GTK_ENTRY(app->entry_kb_options), app->cfg.kb_options);
    app->loading_ui = FALSE;
    ivy_config_save(app);
    return FALSE;
}

static void on_repeat_rate_changed(GtkRange *range, gpointer user_data) {
    SettingsApp *app = user_data;
    int v = (int)(gtk_range_get_value(range) + 0.5);
    char buf[32];
    snprintf(buf, sizeof(buf), "%d /s", v);
    gtk_label_set_text(GTK_LABEL(app->lbl_repeat_rate), buf);
    if (app->loading_ui) return;
    app->cfg.kb_repeat_rate = v;
    ivy_config_save(app);
}

static void on_repeat_delay_changed(GtkRange *range, gpointer user_data) {
    SettingsApp *app = user_data;
    int v = (int)(gtk_range_get_value(range) + 0.5);
    char buf[32];
    snprintf(buf, sizeof(buf), "%d ms", v);
    gtk_label_set_text(GTK_LABEL(app->lbl_repeat_delay), buf);
    if (app->loading_ui) return;
    app->cfg.kb_repeat_delay = v;
    ivy_config_save(app);
}

static GtkWidget *build_keyboard_page(SettingsApp *app) {
    GtkWidget *page = NULL;
    GtkWidget *sw = make_page_container(&page);

    GtkWidget *layout_card = add_group(page, "Input Source",
                                       "MacBook US-Intl uses layout 'us' with variant 'intl'.");
    app->combo_kb_layout = gtk_combo_box_text_new_with_entry();
    const char *layouts[] = {"us", "br", "pt", "gb", "de", "fr", "es", NULL};
    for (int i = 0; layouts[i]; i++) {
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(app->combo_kb_layout), layouts[i]);
    }
    gtk_widget_set_size_request(app->combo_kb_layout, 180, -1);
    add_card_row(layout_card, "XKB Layout", "Primary keyboard layout", app->combo_kb_layout, NULL);

    app->combo_kb_variant = gtk_combo_box_text_new_with_entry();
    const char *variants[] = {"", "intl", "abnt2", "mac", "nodeadkeys", "dvorak", "colemak", NULL};
    for (int i = 0; variants[i]; i++) {
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(app->combo_kb_variant), variants[i]);
    }
    gtk_widget_set_size_request(app->combo_kb_variant, 180, -1);
    add_card_row(layout_card, "Variant", "e.g. intl, abnt2, or empty", app->combo_kb_variant, NULL);

    app->entry_kb_options = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(app->entry_kb_options), "e.g. ctrl:nocaps");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->entry_kb_options), "ivy-entry");
    gtk_widget_set_size_request(app->entry_kb_options, 220, -1);
    add_card_row(layout_card, "XKB Options", "Comma-separated options", app->entry_kb_options, NULL);

    GtkWidget *btn_apply = make_styled_btn("Apply Layout & Options", "ivy-btn-primary");
    g_signal_connect(btn_apply, "clicked", G_CALLBACK(on_kb_apply), app);
    add_card_row(layout_card, "Apply Changes", "Reload XKB keymap live in Ivy", btn_apply, NULL);

    GtkWidget *q_card = add_group(page, "Modifier Shortcuts", NULL);
    make_switch_row(q_card, "Caps Lock as Ctrl", "Adds ctrl:nocaps to XKB options", &app->sw_nocaps);
    make_switch_row(q_card, "Swap Option & Cmd (Alt ↔ Super)",
                    "Adds altwin:swap_alt_win to XKB options", &app->sw_swap_alt_win);
    g_signal_connect(app->sw_nocaps, "state-set", G_CALLBACK(on_kb_opt_switch), app);
    g_signal_connect(app->sw_swap_alt_win, "state-set", G_CALLBACK(on_kb_opt_switch), app);

    GtkWidget *rep_card = add_group(page, "Key Repeat", NULL);
    make_slider_row(rep_card, "Repeat Rate", "Characters per second",
                    10.0, 80.0, 1.0, &app->scale_repeat_rate, &app->lbl_repeat_rate);
    make_slider_row(rep_card, "Delay Until Repeat", "Wait time before repeating",
                    150.0, 800.0, 10.0, &app->scale_repeat_delay, &app->lbl_repeat_delay);
    g_signal_connect(app->scale_repeat_rate, "value-changed", G_CALLBACK(on_repeat_rate_changed), app);
    g_signal_connect(app->scale_repeat_delay, "value-changed", G_CALLBACK(on_repeat_delay_changed), app);

    return sw;
}

/* -------------------------------------------------------------------------- */
/* Pane 6: Trackpad                                                           */
/* -------------------------------------------------------------------------- */

static gboolean on_tp_switch(GtkSwitch *sw, gboolean state, gpointer user_data) {
    SettingsApp *app = user_data;
    if (app->loading_ui) return FALSE;
    if (GTK_WIDGET(sw) == app->sw_tap) app->cfg.tp_tap_to_click = state;
    else if (GTK_WIDGET(sw) == app->sw_natural) app->cfg.tp_natural_scroll = state;
    else if (GTK_WIDGET(sw) == app->sw_clickfinger) app->cfg.tp_clickfinger = state;
    else if (GTK_WIDGET(sw) == app->sw_middle_emu) app->cfg.tp_middle_emulation = state;
    else if (GTK_WIDGET(sw) == app->sw_dwt) app->cfg.tp_disable_while_typing = state;
    ivy_config_save(app);
    return FALSE;
}

static void on_tp_speed_changed(GtkRange *range, gpointer user_data) {
    SettingsApp *app = user_data;
    double v = gtk_range_get_value(range);
    char buf[32];
    snprintf(buf, sizeof(buf), "%.2f", v);
    gtk_label_set_text(GTK_LABEL(app->lbl_tp_speed), buf);
    if (app->loading_ui) return;
    app->cfg.tp_speed = v;
    ivy_config_save(app);
}

static GtkWidget *build_trackpad_page(SettingsApp *app) {
    GtkWidget *page = NULL;
    GtkWidget *sw = make_page_container(&page);

    GtkWidget *card = add_group(page, "Point & Click",
                                "Applied live to all libinput pointer devices in Ivy.");
    make_switch_row(card, "Tap to Click", "Single tap acts as a primary click", &app->sw_tap);
    make_switch_row(card, "Natural Scrolling", "Content follows finger movement (macOS style)",
                    &app->sw_natural);
    make_switch_row(card, "Clickfinger", "2/3-finger clicks map to right/middle click",
                    &app->sw_clickfinger);
    make_switch_row(card, "Middle Button Emulation", "Simultaneous left + right click = middle click",
                    &app->sw_middle_emu);
    make_switch_row(card, "Disable While Typing", "Ignore accidental palm touches while typing",
                    &app->sw_dwt);

    g_signal_connect(app->sw_tap, "state-set", G_CALLBACK(on_tp_switch), app);
    g_signal_connect(app->sw_natural, "state-set", G_CALLBACK(on_tp_switch), app);
    g_signal_connect(app->sw_clickfinger, "state-set", G_CALLBACK(on_tp_switch), app);
    g_signal_connect(app->sw_middle_emu, "state-set", G_CALLBACK(on_tp_switch), app);
    g_signal_connect(app->sw_dwt, "state-set", G_CALLBACK(on_tp_switch), app);

    GtkWidget *spd_card = add_group(page, "Tracking Speed", NULL);
    make_slider_row(spd_card, "Pointer Speed", "libinput acceleration (-1.0 slow to 1.0 fast)",
                    -1.0, 1.0, 0.05, &app->scale_tp_speed, &app->lbl_tp_speed);
    g_signal_connect(app->scale_tp_speed, "value-changed", G_CALLBACK(on_tp_speed_changed), app);

    return sw;
}

/* -------------------------------------------------------------------------- */
/* Pane 7: Apps & Startup (+ App Visibility)                                  */
/* -------------------------------------------------------------------------- */

typedef struct {
    SettingsApp *app;
    char *id;
    char *name;
    char *src_path;
    char *search_blob;
    gboolean visible;
    GtkListBoxRow *row;
} AppVisItem;

static void app_vis_item_free(gpointer data) {
    AppVisItem *item = data;
    if (!item) return;
    g_free(item->id);
    g_free(item->name);
    g_free(item->src_path);
    g_free(item->search_blob);
    g_free(item);
}

static gint compare_app_vis_items(gconstpointer a, gconstpointer b) {
    const AppVisItem *ea = *(const AppVisItem *const *)a;
    const AppVisItem *eb = *(const AppVisItem *const *)b;
    return g_utf8_collate(ea->name, eb->name);
}

static void update_app_vis_summary(SettingsApp *app) {
    if (!app->app_vis_summary || !app->app_vis_items) return;
    guint vis = 0, hid = 0;
    for (guint i = 0; i < app->app_vis_items->len; i++) {
        AppVisItem *item = g_ptr_array_index(app->app_vis_items, i);
        if (item->visible) vis++;
        else hid++;
    }
    char *msg = g_strdup_printf("%u visible · %u hidden", vis, hid);
    gtk_label_set_text(GTK_LABEL(app->app_vis_summary), msg);
    g_free(msg);
}

static char *user_desktop_path(const char *desktop_id) {
    return g_build_filename(g_get_user_data_dir(), "applications", desktop_id, NULL);
}

static gboolean on_app_visibility_toggled(GtkSwitch *sw, gboolean state, gpointer user_data) {
    AppVisItem *item = user_data;
    SettingsApp *app = item->app;
    if (app->app_vis_updating) return FALSE;

    char *user_path = user_desktop_path(item->id);
    gboolean ok = FALSE;
    GError *err = NULL;

    if (!state) {
        /* Hide app by writing a user .desktop override with NoDisplay=true. */
        GKeyFile *kf = g_key_file_new();
        gboolean is_existing_user = g_file_test(user_path, G_FILE_TEST_EXISTS);
        const char *load_from = is_existing_user ? user_path : item->src_path;
        if (!load_from || !g_key_file_load_from_file(
                              kf, load_from,
                              G_KEY_FILE_KEEP_COMMENTS | G_KEY_FILE_KEEP_TRANSLATIONS,
                              &err)) {
            show_toast(app, err ? err->message : "Failed to read .desktop file", "err");
            if (err) g_error_free(err);
            g_key_file_free(kf);
            g_free(user_path);
            app->app_vis_updating = TRUE;
            gtk_switch_set_active(sw, TRUE);
            app->app_vis_updating = FALSE;
            return TRUE;
        }
        g_key_file_set_boolean(kf, G_KEY_FILE_DESKTOP_GROUP, "NoDisplay", TRUE);
        g_key_file_set_boolean(kf, G_KEY_FILE_DESKTOP_GROUP, "X-Ivy-Hidden", TRUE);
        if (g_strcmp0(item->src_path, user_path) != 0 && !is_existing_user) {
            g_key_file_set_boolean(kf, G_KEY_FILE_DESKTOP_GROUP, "X-Ivy-System-Override", TRUE);
        }
        gsize len = 0;
        char *data = g_key_file_to_data(kf, &len, NULL);
        g_key_file_free(kf);
        ok = write_file_atomic(user_path, data, len, 0644, &err);
        g_free(data);
        if (ok) {
            item->visible = FALSE;
            update_app_vis_summary(app);
            char *toast = g_strdup_printf("Hidden %s", item->name);
            show_toast(app, toast, "info");
            g_free(toast);
        } else {
            show_toast(app, err ? err->message : "Failed to hide app", "err");
            if (err) g_error_free(err);
            app->app_vis_updating = TRUE;
            gtk_switch_set_active(sw, TRUE);
            app->app_vis_updating = FALSE;
        }
    } else {
        /* Show app again: remove system override file, or clear flags in user file. */
        if (g_file_test(user_path, G_FILE_TEST_EXISTS)) {
            GKeyFile *kf = g_key_file_new();
            if (g_key_file_load_from_file(
                    kf, user_path,
                    G_KEY_FILE_KEEP_COMMENTS | G_KEY_FILE_KEEP_TRANSLATIONS,
                    &err)) {
                gboolean is_override = g_key_file_get_boolean(
                    kf, G_KEY_FILE_DESKTOP_GROUP, "X-Ivy-System-Override", NULL);
                if (is_override) {
                    if (unlink(user_path) == 0 || errno == ENOENT) {
                        ok = TRUE;
                    } else {
                        g_set_error(&err, G_IO_ERROR, g_io_error_from_errno(errno),
                                    "Failed to remove override: %s", g_strerror(errno));
                    }
                } else {
                    g_key_file_remove_key(kf, G_KEY_FILE_DESKTOP_GROUP, "NoDisplay", NULL);
                    g_key_file_remove_key(kf, G_KEY_FILE_DESKTOP_GROUP, "X-Ivy-Hidden", NULL);
                    gsize len = 0;
                    char *data = g_key_file_to_data(kf, &len, NULL);
                    ok = write_file_atomic(user_path, data, len, 0644, &err);
                    g_free(data);
                }
            }
            g_key_file_free(kf);
        } else {
            ok = TRUE;
        }
        if (ok) {
            item->visible = TRUE;
            update_app_vis_summary(app);
            char *toast = g_strdup_printf("Shown %s", item->name);
            show_toast(app, toast, "ok");
            g_free(toast);
        } else {
            show_toast(app, err ? err->message : "Failed to show app", "err");
            if (err) g_error_free(err);
            app->app_vis_updating = TRUE;
            gtk_switch_set_active(sw, FALSE);
            app->app_vis_updating = FALSE;
        }
    }

    g_free(user_path);
    return !ok;
}

static gboolean app_vis_filter_func(GtkListBoxRow *row, gpointer user_data) {
    SettingsApp *app = user_data;
    if (!app->app_vis_search) return TRUE;
    const char *q = gtk_entry_get_text(GTK_ENTRY(app->app_vis_search));
    if (!q || !*q) return TRUE;
    AppVisItem *item = g_object_get_data(G_OBJECT(row), "app-vis-item");
    if (!item || !item->search_blob) return FALSE;
    char *ql = g_utf8_strdown(q, -1);
    gboolean match = (strstr(item->search_blob, ql) != NULL);
    g_free(ql);
    return match;
}

static void on_app_vis_search_changed(GtkSearchEntry *entry, gpointer user_data) {
    (void)entry;
    SettingsApp *app = user_data;
    gtk_list_box_invalidate_filter(GTK_LIST_BOX(app->app_vis_list));
}

static GdkPixbuf *load_small_app_icon(GtkIconTheme *theme, GAppInfo *info) {
    GIcon *icon = g_app_info_get_icon(info);
    GdkPixbuf *pb = NULL;
    if (icon) {
        GtkIconInfo *ii = gtk_icon_theme_lookup_by_gicon(
            theme, icon, 24, GTK_ICON_LOOKUP_FORCE_SIZE);
        if (ii) {
            pb = gtk_icon_info_load_icon(ii, NULL);
            g_object_unref(ii);
        }
    }
    if (!pb) {
        pb = gtk_icon_theme_load_icon(
            theme, "application-x-executable", 24,
            GTK_ICON_LOOKUP_FORCE_SIZE, NULL);
    }
    return pb;
}

static void populate_app_visibility(SettingsApp *app) {
    if (!app->app_vis_list) return;
    app->app_vis_updating = TRUE;

    GList *children = gtk_container_get_children(GTK_CONTAINER(app->app_vis_list));
    for (GList *l = children; l; l = l->next) {
        gtk_widget_destroy(GTK_WIDGET(l->data));
    }
    g_list_free(children);

    if (!app->app_vis_items) {
        app->app_vis_items = g_ptr_array_new_with_free_func(app_vis_item_free);
    } else {
        g_ptr_array_set_size(app->app_vis_items, 0);
    }

    GtkIconTheme *theme = gtk_icon_theme_get_default();
    GHashTable *info_by_id = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);

    GList *raw = g_app_info_get_all();
    for (GList *l = raw; l; l = l->next) {
        GAppInfo *info = G_APP_INFO(l->data);
        if (!G_IS_DESKTOP_APP_INFO(info)) continue;
        const char *id = g_app_info_get_id(info);
        const char *name = g_app_info_get_display_name(info);
        if (!id || !*id || !name || !*name) continue;

        GDesktopAppInfo *dinfo = G_DESKTOP_APP_INFO(info);
        gboolean should_show = g_app_info_should_show(info);
        gboolean ivy_hidden = g_desktop_app_info_get_boolean(dinfo, "X-Ivy-Hidden");
        if (!should_show && !ivy_hidden) continue;

        const char *exec = g_app_info_get_executable(info);
        char *blob_raw = g_strdup_printf("%s %s %s", name, id, exec ? exec : "");

        AppVisItem *item = g_new0(AppVisItem, 1);
        item->app = app;
        item->id = g_strdup(id);
        item->name = g_strdup(name);
        item->src_path = g_strdup(g_desktop_app_info_get_filename(dinfo));
        item->search_blob = g_utf8_strdown(blob_raw, -1);
        item->visible = should_show && !ivy_hidden;
        g_free(blob_raw);

        g_ptr_array_add(app->app_vis_items, item);
        g_hash_table_replace(info_by_id, g_strdup(id), g_object_ref(info));
    }
    g_list_free_full(raw, g_object_unref);

    g_ptr_array_sort(app->app_vis_items, compare_app_vis_items);

    for (guint i = 0; i < app->app_vis_items->len; i++) {
        AppVisItem *item = g_ptr_array_index(app->app_vis_items, i);
        GAppInfo *info = g_hash_table_lookup(info_by_id, item->id);

        GtkWidget *row = gtk_list_box_row_new();
        gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(row), "app-vis-row");
        g_object_set_data(G_OBJECT(row), "app-vis-item", item);
        item->row = GTK_LIST_BOX_ROW(row);

        GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);

        GdkPixbuf *pb = info ? load_small_app_icon(theme, info) : NULL;
        GtkWidget *img = pb ? gtk_image_new_from_pixbuf(pb)
                            : gtk_image_new_from_icon_name("application-x-executable", GTK_ICON_SIZE_LARGE_TOOLBAR);
        if (pb) g_object_unref(pb);
        gtk_box_pack_start(GTK_BOX(hbox), img, FALSE, FALSE, 0);

        GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
        gtk_widget_set_valign(vbox, GTK_ALIGN_CENTER);
        GtkWidget *tl = gtk_label_new(item->name);
        gtk_label_set_xalign(GTK_LABEL(tl), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(tl), PANGO_ELLIPSIZE_END);
        gtk_style_context_add_class(gtk_widget_get_style_context(tl), "row-title");
        GtkWidget *sl = gtk_label_new(item->id);
        gtk_label_set_xalign(GTK_LABEL(sl), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(sl), PANGO_ELLIPSIZE_END);
        gtk_style_context_add_class(gtk_widget_get_style_context(sl), "row-subtitle");
        gtk_box_pack_start(GTK_BOX(vbox), tl, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(vbox), sl, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(hbox), vbox, TRUE, TRUE, 0);

        GtkWidget *sw = gtk_switch_new();
        gtk_widget_set_valign(sw, GTK_ALIGN_CENTER);
        gtk_switch_set_active(GTK_SWITCH(sw), item->visible);
        g_signal_connect(sw, "state-set", G_CALLBACK(on_app_visibility_toggled), item);
        gtk_box_pack_end(GTK_BOX(hbox), sw, FALSE, FALSE, 0);

        gtk_container_add(GTK_CONTAINER(row), hbox);
        gtk_list_box_insert(GTK_LIST_BOX(app->app_vis_list), row, -1);
    }

    g_hash_table_destroy(info_by_id);
    update_app_vis_summary(app);
    gtk_widget_show_all(app->app_vis_list);
    gtk_list_box_invalidate_filter(GTK_LIST_BOX(app->app_vis_list));
    app->app_vis_updating = FALSE;
}

static void rebuild_autostart_list(SettingsApp *app) {
    populate_string_list_box(app, app->autostart_box, app->cfg.autostart,
                             "No autostart commands configured.", rebuild_autostart_list);
}

static void on_apps_save(GtkButton *btn, gpointer user_data) {
    (void)btn;
    SettingsApp *app = user_data;
    g_free(app->cfg.app_terminal);
    g_free(app->cfg.app_launcher);
    g_free(app->cfg.app_center);
    app->cfg.app_terminal = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(app->entry_terminal))));
    app->cfg.app_launcher = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(app->entry_launcher))));
    app->cfg.app_center = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(app->entry_app_center))));
    ivy_config_save(app);
}

static void on_add_autostart(GtkButton *btn, gpointer user_data) {
    (void)btn;
    SettingsApp *app = user_data;
    const char *txt = gtk_entry_get_text(GTK_ENTRY(app->autostart_entry));
    if (!txt) return;
    char *trimmed = g_strstrip(g_strdup(txt));
    if (*trimmed) {
        g_ptr_array_add(app->cfg.autostart, trimmed);
        gtk_entry_set_text(GTK_ENTRY(app->autostart_entry), "");
        ivy_config_save(app);
        rebuild_autostart_list(app);
    } else {
        g_free(trimmed);
    }
}

static void on_restore_autostart(GtkButton *btn, gpointer user_data) {
    (void)btn;
    SettingsApp *app = user_data;
    g_ptr_array_set_size(app->cfg.autostart, 0);
    g_ptr_array_add(app->cfg.autostart,
                    g_strdup("dbus-update-activation-environment --systemd WAYLAND_DISPLAY XDG_SESSION_TYPE XDG_CURRENT_DESKTOP"));
    g_ptr_array_add(app->cfg.autostart, g_strdup("ivy-wallpaper"));
    g_ptr_array_add(app->cfg.autostart, g_strdup("ivy-spotlight --daemon"));
    g_ptr_array_add(app->cfg.autostart,
                    g_strdup("waybar -c ~/.config/ivy/waybar/config.jsonc -s ~/.config/ivy/waybar/style.css"));
    g_ptr_array_add(app->cfg.autostart,
                    g_strdup("/usr/lib/polkit-gnome/polkit-gnome-authentication-agent-1"));
    ivy_config_save(app);
    rebuild_autostart_list(app);
}

static void on_quick_launch(GtkButton *btn, gpointer user_data) {
    (void)btn;
    spawn_detached((const char *)user_data);
}

static GtkWidget *build_apps_startup_page(SettingsApp *app) {
    GtkWidget *page = NULL;
    GtkWidget *sw = make_page_container(&page);

    GtkWidget *def_card = add_group(page, "Default Applications", NULL);
    app->entry_terminal = gtk_entry_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(app->entry_terminal), "ivy-entry");
    gtk_widget_set_size_request(app->entry_terminal, 240, -1);
    add_card_row(def_card, "Terminal", "Opened by Cmd+Return", app->entry_terminal, NULL);

    app->entry_launcher = gtk_entry_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(app->entry_launcher), "ivy-entry");
    gtk_widget_set_size_request(app->entry_launcher, 240, -1);
    add_card_row(def_card, "Spotlight Launcher", "Opened by Cmd+Space", app->entry_launcher, NULL);

    app->entry_app_center = gtk_entry_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(app->entry_app_center), "ivy-entry");
    gtk_widget_set_size_request(app->entry_app_center, 240, -1);
    add_card_row(def_card, "Application Center", "Opened by F4 (Launchpad)", app->entry_app_center, NULL);

    GtkWidget *btn_save = make_styled_btn("Save Default Apps", "ivy-btn-primary");
    g_signal_connect(btn_save, "clicked", G_CALLBACK(on_apps_save), app);
    add_card_row(def_card, "Apply", "Update default launchers in config.toml", btn_save, NULL);

    GtkWidget *auto_card = add_group(page, "Autostart Commands",
                                     "Commands executed automatically when Ivy starts a session.");
    app->autostart_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_pack_start(GTK_BOX(auto_card), app->autostart_box, FALSE, FALSE, 0);

    maybe_add_sep(auto_card);
    GtkWidget *add_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_style_context_add_class(gtk_widget_get_style_context(add_row), "card-row");
    app->autostart_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(app->autostart_entry), "Command to run on login");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->autostart_entry), "ivy-entry");
    GtkWidget *btn_add = make_styled_btn("Add", "ivy-btn-primary");
    g_signal_connect(btn_add, "clicked", G_CALLBACK(on_add_autostart), app);
    g_signal_connect(app->autostart_entry, "activate", G_CALLBACK(on_add_autostart), app);
    gtk_box_pack_start(GTK_BOX(add_row), app->autostart_entry, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(add_row), btn_add, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(auto_card), add_row, FALSE, FALSE, 0);

    GtkWidget *btn_rec = make_styled_btn("Restore Recommended", "ivy-btn");
    g_signal_connect(btn_rec, "clicked", G_CALLBACK(on_restore_autostart), app);
    add_card_row(auto_card, "Presets", "dbus env, wallpaper, spotlight, waybar, polkit", btn_rec, NULL);

    GtkWidget *vis_card = add_group(page, "App Visibility",
                                    "Toggle apps off to hide them from Launchpad and Spotlight (writes NoDisplay=true overrides in ~/.local/share/applications/).");
    GtkWidget *vis_top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_style_context_add_class(gtk_widget_get_style_context(vis_top), "card-row");
    app->app_vis_search = gtk_search_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(app->app_vis_search), "Filter installed apps...");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->app_vis_search), "ivy-entry");
    g_signal_connect(app->app_vis_search, "search-changed", G_CALLBACK(on_app_vis_search_changed), app);
    app->app_vis_summary = gtk_label_new("");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->app_vis_summary), "row-subtitle");
    gtk_box_pack_start(GTK_BOX(vis_top), app->app_vis_search, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(vis_top), app->app_vis_summary, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vis_card), vis_top, FALSE, FALSE, 0);

    maybe_add_sep(vis_card);
    GtkWidget *vis_sw = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(vis_sw),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(vis_sw, -1, 340);
    app->app_vis_list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(app->app_vis_list), GTK_SELECTION_NONE);
    gtk_list_box_set_filter_func(GTK_LIST_BOX(app->app_vis_list), app_vis_filter_func, app, NULL);
    gtk_style_context_add_class(gtk_widget_get_style_context(app->app_vis_list), "app-vis-list");
    gtk_container_add(GTK_CONTAINER(vis_sw), app->app_vis_list);
    gtk_box_pack_start(GTK_BOX(vis_card), vis_sw, FALSE, FALSE, 0);

    GtkWidget *ql_card = add_group(page, "Ivy Companion Apps", "Quick-launch desktop overlays.");
    static const struct { const char *name; const char *desc; const char *cmd; } quick[] = {
        {"Control Center", "Audio, brightness, battery, media", "ivy-control-center"},
        {"Launchpad", "Fullscreen app launcher grid", "ivy-launchpad"},
        {"Spotlight", "Walker / fuzzel search", "ivy-spotlight"},
        {"Wi-Fi Menu", "NetworkManager popover", "ivy-network-menu --wifi"},
        {"Bluetooth Menu", "BlueZ device popover", "ivy-network-menu --bluetooth"},
    };
    for (size_t i = 0; i < G_N_ELEMENTS(quick); i++) {
        GtkWidget *b = make_styled_btn("Open", "ivy-btn");
        g_signal_connect(b, "clicked", G_CALLBACK(on_quick_launch), (gpointer)quick[i].cmd);
        add_card_row(ql_card, quick[i].name, quick[i].desc, b, NULL);
    }

    return sw;
}

/* -------------------------------------------------------------------------- */
/* Pane 8: Pamela AI (~/.config/ivy/ai.json + custom skills)                 */
/* -------------------------------------------------------------------------- */

static void load_pamela_config(SettingsApp *app) {
    char *path = ivy_ai_json_path();
    JsonParser *parser = json_parser_new();
    const char *url = "";
    const char *key = "";
    const char *model = "";

    if (json_parser_load_from_file(parser, path, NULL)) {
        JsonNode *root = json_parser_get_root(parser);
        if (root && JSON_NODE_HOLDS_OBJECT(root)) {
            JsonObject *obj = json_node_get_object(root);
            if (json_object_has_member(obj, "base_url"))
                url = json_object_get_string_member(obj, "base_url");
            else if (json_object_has_member(obj, "baseURL"))
                url = json_object_get_string_member(obj, "baseURL");
            else if (json_object_has_member(obj, "url"))
                url = json_object_get_string_member(obj, "url");
            if (json_object_has_member(obj, "api_key"))
                key = json_object_get_string_member(obj, "api_key");
            else if (json_object_has_member(obj, "apiKey"))
                key = json_object_get_string_member(obj, "apiKey");
            if (json_object_has_member(obj, "model"))
                model = json_object_get_string_member(obj, "model");
        }
    }
    gtk_entry_set_text(GTK_ENTRY(app->entry_ai_url), url ? url : "");
    gtk_entry_set_text(GTK_ENTRY(app->entry_ai_key), key ? key : "");
    gtk_entry_set_text(GTK_ENTRY(app->entry_ai_model), model ? model : "");
    g_object_unref(parser);
    g_free(path);
}

static void on_pamela_save(GtkButton *btn, gpointer user_data) {
    (void)btn;
    SettingsApp *app = user_data;
    const char *url = gtk_entry_get_text(GTK_ENTRY(app->entry_ai_url));
    const char *key = gtk_entry_get_text(GTK_ENTRY(app->entry_ai_key));
    const char *model = gtk_entry_get_text(GTK_ENTRY(app->entry_ai_model));

    char *path = ivy_ai_json_path();

    JsonBuilder *b = json_builder_new();
    json_builder_begin_object(b);
    /* Preserve unknown keys already in ai.json; the three known keys (and
       their legacy aliases) are rewritten below from the entries. */
    JsonParser *existing = json_parser_new();
    if (json_parser_load_from_file(existing, path, NULL)) {
        JsonNode *eroot = json_parser_get_root(existing);
        if (eroot && JSON_NODE_HOLDS_OBJECT(eroot)) {
            JsonObject *eobj = json_node_get_object(eroot);
            GList *members = json_object_get_members(eobj);
            for (GList *it = members; it; it = it->next) {
                const char *name = it->data;
                if (g_strcmp0(name, "base_url") && g_strcmp0(name, "baseURL") &&
                    g_strcmp0(name, "url") && g_strcmp0(name, "api_key") &&
                    g_strcmp0(name, "apiKey") && g_strcmp0(name, "model")) {
                    json_builder_set_member_name(b, name);
                    json_builder_add_value(b, json_node_copy(json_object_get_member(eobj, name)));
                }
            }
            g_list_free(members);
        }
    }
    g_object_unref(existing);
    json_builder_set_member_name(b, "base_url");
    json_builder_add_string_value(b, url ? url : "");
    json_builder_set_member_name(b, "api_key");
    json_builder_add_string_value(b, key ? key : "");
    json_builder_set_member_name(b, "model");
    json_builder_add_string_value(b, model ? model : "");
    json_builder_end_object(b);

    JsonGenerator *gen = json_generator_new();
    json_generator_set_pretty(gen, TRUE);
    JsonNode *root = json_builder_get_root(b);
    json_generator_set_root(gen, root);
    gsize len = 0;
    char *data = json_generator_to_data(gen, &len);
    GError *err = NULL;
    /* Strict 0600 permissions before rename so API keys are never world-readable. */
    gboolean ok = write_file_atomic(path, data, len, 0600, &err);
    if (ok) {
        show_toast(app, "Pamela Saved (chmod 600) — click Apply to update Pi", "ok");
    } else {
        show_toast(app, err ? err->message : "Failed to save ai.json", "err");
        if (err) g_error_free(err);
    }

    g_free(path);
    g_free(data);
    json_node_free(root);
    g_object_unref(gen);
    g_object_unref(b);
}

static void on_toggle_key_vis(GtkToggleButton *btn, gpointer user_data) {
    SettingsApp *app = user_data;
    gboolean show = gtk_toggle_button_get_active(btn);
    gtk_entry_set_visibility(GTK_ENTRY(app->entry_ai_key), show);
    gtk_button_set_label(GTK_BUTTON(btn), show ? "Hide" : "Show");
}

static void on_ai_test_done(GObject *source, GAsyncResult *res, gpointer user_data) {
    SettingsApp *app = user_data;
    GSubprocess *proc = G_SUBPROCESS(source);
    char *out = NULL;
    char *err_s = NULL;
    GError *err = NULL;
    g_subprocess_communicate_utf8_finish(proc, res, &out, &err_s, &err);

    GString *display = g_string_new("");
    if (out && *out) g_string_append(display, out);
    if (err_s && *err_s) {
        if (display->len > 0) g_string_append_c(display, '\n');
        g_string_append(display, err_s);
    }
    if (err) {
        if (display->len > 0) g_string_append_c(display, '\n');
        g_string_append(display, err->message);
        g_error_free(err);
    }
    if (display->len == 0) {
        g_string_append(display, "(no output)");
    }

    GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(app->ai_test_text));
    gtk_text_buffer_set_text(buf, display->str, -1);
    gtk_widget_set_sensitive(app->btn_ai_test, TRUE);
    gtk_button_set_label(GTK_BUTTON(app->btn_ai_test), "Test Pamela (--check)");
    if (app->btn_ai_setup) {
        gtk_widget_set_sensitive(app->btn_ai_setup, TRUE);
        gtk_button_set_label(GTK_BUTTON(app->btn_ai_setup), "Apply to Pi (--setup)");
    }

    g_string_free(display, TRUE);
    g_free(out);
    g_free(err_s);
}

static char *pamela_binary(void) {
    char *local = g_build_filename(g_get_home_dir(), ".local", "bin", "pamela", NULL);
    if (access(local, X_OK) == 0) return local;
    g_free(local);
    return g_strdup("pamela");
}

static void run_ivy_pi_async(SettingsApp *app, GtkWidget *btn, const char *busy_label,
                             const char *what, const char *arg) {
    gtk_widget_set_sensitive(app->btn_ai_test, FALSE);
    if (app->btn_ai_setup) gtk_widget_set_sensitive(app->btn_ai_setup, FALSE);
    gtk_button_set_label(GTK_BUTTON(btn), busy_label);
    GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(app->ai_test_text));
    char *running = g_strdup_printf("Running pamela %s...", what);
    gtk_text_buffer_set_text(buf, running, -1);
    g_free(running);

    char *bin = pamela_binary();
    GError *err = NULL;
    GSubprocess *proc = g_subprocess_new(
        G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE,
        &err, bin, arg, NULL);
    g_free(bin);

    if (!proc) {
        gtk_text_buffer_set_text(buf, err ? err->message : "Failed to run pamela", -1);
        if (err) g_error_free(err);
        gtk_widget_set_sensitive(app->btn_ai_test, TRUE);
        gtk_button_set_label(GTK_BUTTON(app->btn_ai_test), "Test Pamela (--check)");
        if (app->btn_ai_setup) {
            gtk_widget_set_sensitive(app->btn_ai_setup, TRUE);
            gtk_button_set_label(GTK_BUTTON(app->btn_ai_setup), "Apply to Pi (--setup)");
        }
        return;
    }
    g_subprocess_communicate_utf8_async(proc, NULL, NULL, on_ai_test_done, app);
    g_object_unref(proc);
}

static void on_pamela_test(GtkButton *btn, gpointer user_data) {
    run_ivy_pi_async(user_data, GTK_WIDGET(btn), "Testing...", "--check", "--check");
}

static void on_pamela_setup(GtkButton *btn, gpointer user_data) {
    run_ivy_pi_async(user_data, GTK_WIDGET(btn), "Applying...", "--setup", "--setup");
}

static void rebuild_skills_list(SettingsApp *app);

static void open_skill_editor(SettingsApp *app, const char *existing_filename) {
    GtkWidget *dlg = gtk_dialog_new_with_buttons(
        existing_filename ? "Edit Skill" : "New Skill",
        GTK_WINDOW(app->window), GTK_DIALOG_MODAL,
        "Cancel", GTK_RESPONSE_CANCEL,
        "Save", GTK_RESPONSE_OK, NULL);
    gtk_window_set_default_size(GTK_WINDOW(dlg), 540, 380);

    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
    gtk_container_set_border_width(GTK_CONTAINER(content), 16);
    gtk_box_set_spacing(GTK_BOX(content), 10);

    GtkWidget *name_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(name_entry), "skill-name.md");
    gtk_style_context_add_class(gtk_widget_get_style_context(name_entry), "ivy-entry");
    if (existing_filename) {
        gtk_entry_set_text(GTK_ENTRY(name_entry), existing_filename);
        gtk_widget_set_sensitive(name_entry, FALSE);
    }
    gtk_box_pack_start(GTK_BOX(content), name_entry, FALSE, FALSE, 0);

    GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
    GtkWidget *tv = gtk_text_view_new();
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(tv), GTK_WRAP_WORD_CHAR);
    gtk_style_context_add_class(gtk_widget_get_style_context(tv), "mono-out");
    if (existing_filename) {
        char *dir = ivy_skills_dir();
        char *full = g_build_filename(dir, existing_filename, NULL);
        char *text = NULL;
        if (g_file_get_contents(full, &text, NULL, NULL)) {
            gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(tv)), text, -1);
            g_free(text);
        }
        g_free(full);
        g_free(dir);
    }
    gtk_container_add(GTK_CONTAINER(sw), tv);
    gtk_box_pack_start(GTK_BOX(content), sw, TRUE, TRUE, 0);
    gtk_widget_show_all(dlg);

    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_OK) {
        char *fname = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(name_entry))));
        if (!*fname || strchr(fname, '/') != NULL || strstr(fname, "..") != NULL) {
            show_error_dialog(GTK_WINDOW(app->window), "Invalid filename",
                              "Please enter a simple filename without slashes.");
            g_free(fname);
        } else {
            char *final_name = g_str_has_suffix(fname, ".md")
                                   ? g_strdup(fname)
                                   : g_strdup_printf("%s.md", fname);
            g_free(fname);

            GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(tv));
            GtkTextIter start, end;
            gtk_text_buffer_get_bounds(buf, &start, &end);
            char *body = gtk_text_buffer_get_text(buf, &start, &end, FALSE);

            char *dir = ivy_skills_dir();
            char *full = g_build_filename(dir, final_name, NULL);
            GError *err = NULL;
            if (write_file_atomic(full, body, strlen(body), 0644, &err)) {
                show_toast(app, "Skill Saved", "ok");
                rebuild_skills_list(app);
            } else {
                show_toast(app, err ? err->message : "Failed to save skill", "err");
                if (err) g_error_free(err);
            }
            g_free(body);
            g_free(full);
            g_free(dir);
            g_free(final_name);
        }
    }
    gtk_widget_destroy(dlg);
}

typedef struct {
    SettingsApp *app;
    char *filename;
} SkillCtx;

static void free_skill_ctx(gpointer data, GClosure *closure) {
    (void)closure;
    SkillCtx *ctx = data;
    g_free(ctx->filename);
    g_free(ctx);
}

static void on_skill_edit(GtkButton *btn, gpointer user_data) {
    (void)btn;
    SkillCtx *ctx = user_data;
    open_skill_editor(ctx->app, ctx->filename);
}

static void on_skill_delete(GtkButton *btn, gpointer user_data) {
    (void)btn;
    SkillCtx *ctx = user_data;
    char *msg = g_strdup_printf("Delete custom skill '%s'?", ctx->filename);
    if (confirm_dialog(GTK_WINDOW(ctx->app->window), "Delete Skill", msg, "Delete")) {
        char *dir = ivy_skills_dir();
        char *full = g_build_filename(dir, ctx->filename, NULL);
        unlink(full);
        g_free(full);
        g_free(dir);
        rebuild_skills_list(ctx->app);
        show_toast(ctx->app, "Skill Deleted", "info");
    }
    g_free(msg);
}

static void on_skill_new(GtkButton *btn, gpointer user_data) {
    (void)btn;
    open_skill_editor((SettingsApp *)user_data, NULL);
}

static void rebuild_skills_list(SettingsApp *app) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(app->skills_box));
    for (GList *l = children; l; l = l->next) {
        gtk_widget_destroy(GTK_WIDGET(l->data));
    }
    g_list_free(children);

    char *dir_path = ivy_skills_dir();
    GDir *dir = g_dir_open(dir_path, 0, NULL);
    GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
    if (dir) {
        const char *name;
        while ((name = g_dir_read_name(dir)) != NULL) {
            if (g_str_has_suffix(name, ".md")) {
                g_ptr_array_add(names, g_strdup(name));
            }
        }
        g_dir_close(dir);
    }
    g_free(dir_path);

    if (names->len == 0) {
        GtkWidget *lbl = gtk_label_new("No custom skills in ~/.config/ivy/skills/");
        gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(lbl), "row-subtitle");
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_style_context_add_class(gtk_widget_get_style_context(row), "card-row");
        gtk_box_pack_start(GTK_BOX(row), lbl, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(app->skills_box), row, FALSE, FALSE, 0);
    } else {
        for (guint i = 0; i < names->len; i++) {
            maybe_add_sep(app->skills_box);
            const char *fname = g_ptr_array_index(names, i);
            GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
            gtk_style_context_add_class(gtk_widget_get_style_context(row), "card-row");

            GtkWidget *lbl = gtk_label_new(fname);
            gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
            gtk_style_context_add_class(gtk_widget_get_style_context(lbl), "row-title");
            gtk_box_pack_start(GTK_BOX(row), lbl, TRUE, TRUE, 0);

            GtkWidget *eb = make_styled_btn("Edit", "ivy-btn");
            SkillCtx *ectx = g_new0(SkillCtx, 1);
            ectx->app = app;
            ectx->filename = g_strdup(fname);
            g_signal_connect_data(eb, "clicked", G_CALLBACK(on_skill_edit),
                                  ectx, free_skill_ctx, 0);

            GtkWidget *db = make_styled_btn("Delete", "ivy-btn-danger");
            SkillCtx *dctx = g_new0(SkillCtx, 1);
            dctx->app = app;
            dctx->filename = g_strdup(fname);
            g_signal_connect_data(db, "clicked", G_CALLBACK(on_skill_delete),
                                  dctx, free_skill_ctx, 0);

            gtk_box_pack_end(GTK_BOX(row), db, FALSE, FALSE, 0);
            gtk_box_pack_end(GTK_BOX(row), eb, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(app->skills_box), row, FALSE, FALSE, 0);
        }
    }
    g_ptr_array_free(names, TRUE);
    gtk_widget_show_all(app->skills_box);
}

static GtkWidget *build_pamela_page(SettingsApp *app) {
    GtkWidget *page = NULL;
    GtkWidget *sw = make_page_container(&page);

    GtkWidget *api_card = add_group(page, "AI Endpoint Configuration",
                                    "Credentials are saved to ~/.config/ivy/ai.json with strict chmod 600 permissions.");
    app->entry_ai_url = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(app->entry_ai_url), "https://www.freeai.com/api/v1");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->entry_ai_url), "ivy-entry");
    gtk_widget_set_size_request(app->entry_ai_url, 280, -1);
    add_card_row(api_card, "Base URL", "OpenAI-compatible endpoint", app->entry_ai_url, NULL);

    GtkWidget *key_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    app->entry_ai_key = gtk_entry_new();
    gtk_entry_set_visibility(GTK_ENTRY(app->entry_ai_key), FALSE);
    gtk_entry_set_placeholder_text(GTK_ENTRY(app->entry_ai_key), "sk-...");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->entry_ai_key), "ivy-entry");
    gtk_widget_set_size_request(app->entry_ai_key, 210, -1);
    app->btn_ai_key_eye = gtk_toggle_button_new_with_label("Show");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->btn_ai_key_eye), "ivy-btn");
    g_signal_connect(app->btn_ai_key_eye, "toggled", G_CALLBACK(on_toggle_key_vis), app);
    gtk_box_pack_start(GTK_BOX(key_box), app->entry_ai_key, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(key_box), app->btn_ai_key_eye, FALSE, FALSE, 0);
    add_card_row(api_card, "API Key", "Stored locally (mode 0600)", key_box, NULL);

    app->entry_ai_model = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(app->entry_ai_model), "auto/coding:free");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->entry_ai_model), "ivy-entry");
    gtk_widget_set_size_request(app->entry_ai_model, 280, -1);
    add_card_row(api_card, "Model", "Model identifier or 'auto'", app->entry_ai_model, NULL);

    GtkWidget *btn_save = make_styled_btn("Save Credentials", "ivy-btn-primary");
    g_signal_connect(btn_save, "clicked", G_CALLBACK(on_pamela_save), app);
    add_card_row(api_card, "Save", "Write ~/.config/ivy/ai.json securely", btn_save, NULL);

    GtkWidget *test_card = add_group(page, "Diagnostics", NULL);
    GtkWidget *btn_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    app->btn_ai_test = make_styled_btn("Test Pamela (--check)", "ivy-btn");
    g_signal_connect(app->btn_ai_test, "clicked", G_CALLBACK(on_pamela_test), app);
    gtk_box_pack_start(GTK_BOX(btn_box), app->btn_ai_test, FALSE, FALSE, 0);
    app->btn_ai_setup = make_styled_btn("Apply to Pi (--setup)", "ivy-btn-primary");
    g_signal_connect(app->btn_ai_setup, "clicked", G_CALLBACK(on_pamela_setup), app);
    gtk_box_pack_start(GTK_BOX(btn_box), app->btn_ai_setup, FALSE, FALSE, 0);
    add_card_row(test_card, "Setup & Check",
                 "Apply writes Pi/Roam configs from ai.json; Check verifies pi, arch-mcp and Pamela chat",
                 btn_box, NULL);

    maybe_add_sep(test_card);
    GtkWidget *twrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_margin_start(twrap, 16);
    gtk_widget_set_margin_end(twrap, 16);
    gtk_widget_set_margin_top(twrap, 10);
    gtk_widget_set_margin_bottom(twrap, 14);
    app->ai_test_text = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(app->ai_test_text), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(app->ai_test_text), GTK_WRAP_WORD_CHAR);
    gtk_style_context_add_class(gtk_widget_get_style_context(app->ai_test_text), "mono-out");
    gtk_widget_set_size_request(app->ai_test_text, -1, 88);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(app->ai_test_text)),
                             "Save, then Apply to Pi (--setup) to regenerate ~/.pi/agent configs. "
                             "Test Pamela (--check) verifies the engine, arch-mcp and chat app.", -1);
    gtk_box_pack_start(GTK_BOX(twrap), app->ai_test_text, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(test_card), twrap, FALSE, FALSE, 0);

    GtkWidget *sk_card = add_group(page, "Custom Skills",
                                   "Markdown files in ~/.config/ivy/skills/*.md are read by Pi as extra instructions; the built-in Arch skill is ~/.pi/agent/skills/ivy-arch-agent/.");
    app->skills_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_pack_start(GTK_BOX(sk_card), app->skills_box, FALSE, FALSE, 0);

    GtkWidget *btn_new = make_styled_btn("New Skill...", "ivy-btn-primary");
    g_signal_connect(btn_new, "clicked", G_CALLBACK(on_skill_new), app);
    add_card_row(sk_card, "Add Skill", "Create a new .md instruction file", btn_new, NULL);

    load_pamela_config(app);
    rebuild_skills_list(app);
    return sw;
}

/* -------------------------------------------------------------------------- */
/* Pane 9: General (System Info, Compositor & Power)                          */
/* -------------------------------------------------------------------------- */

static char *read_trimmed_file(const char *path) {
    char *s = NULL;
    if (g_file_get_contents(path, &s, NULL, NULL)) {
        g_strstrip(s);
        return s;
    }
    return NULL;
}

static char *read_cpu_model(void) {
    char *s = NULL;
    if (!g_file_get_contents("/proc/cpuinfo", &s, NULL, NULL)) {
        return g_strdup("Unknown");
    }
    char *res = g_strdup("Unknown");
    char **lines = g_strsplit(s, "\n", -1);
    g_free(s);
    for (int i = 0; lines[i]; i++) {
        if (g_str_has_prefix(lines[i], "model name")) {
            const char *colon = strchr(lines[i], ':');
            if (colon) {
                g_free(res);
                res = g_strstrip(g_strdup(colon + 1));
                break;
            }
        }
    }
    g_strfreev(lines);
    return res;
}

static char *read_ram_total(void) {
    char *s = NULL;
    if (!g_file_get_contents("/proc/meminfo", &s, NULL, NULL)) {
        return g_strdup("Unknown");
    }
    char *res = g_strdup("Unknown");
    char **lines = g_strsplit(s, "\n", -1);
    g_free(s);
    for (int i = 0; lines[i]; i++) {
        if (g_str_has_prefix(lines[i], "MemTotal:")) {
            long kb = 0;
            if (sscanf(lines[i], "MemTotal: %ld kB", &kb) == 1) {
                g_free(res);
                res = g_strdup_printf("%.1f GiB", (double)kb / (1024.0 * 1024.0));
            }
            break;
        }
    }
    g_strfreev(lines);
    return res;
}

static void on_gen_reload_cfg(GtkButton *btn, gpointer user_data) {
    (void)btn;
    trigger_ivy_reload((SettingsApp *)user_data, FALSE);
}

static void on_gen_overview(GtkButton *btn, gpointer user_data) {
    (void)btn; (void)user_data;
    spawn_detached("ivy ctl toggle-overview");
}

static void on_gen_restart_waybar(GtkButton *btn, gpointer user_data) {
    (void)btn;
    SettingsApp *app = user_data;
    spawn_detached("sh -c 'pkill -x waybar || true; sleep 0.2; waybar -c ~/.config/ivy/waybar/config.jsonc -s ~/.config/ivy/waybar/style.css'");
    show_toast(app, "Restarting Waybar", "info");
}

static void on_gen_quit(GtkButton *btn, gpointer user_data) {
    (void)btn;
    SettingsApp *app = user_data;
    if (confirm_dialog(GTK_WINDOW(app->window), "Quit Ivy",
                       "End the current Wayland session and return to the TTY?", "Quit Ivy")) {
        spawn_detached("ivy ctl quit");
    }
}

static void on_gen_reboot(GtkButton *btn, gpointer user_data) {
    (void)btn;
    SettingsApp *app = user_data;
    if (confirm_dialog(GTK_WINDOW(app->window), "Restart Computer",
                       "Are you sure you want to restart the machine?", "Restart")) {
        spawn_detached("systemctl reboot");
    }
}

static void on_gen_poweroff(GtkButton *btn, gpointer user_data) {
    (void)btn;
    SettingsApp *app = user_data;
    if (confirm_dialog(GTK_WINDOW(app->window), "Shut Down Computer",
                       "Are you sure you want to power off the machine?", "Shut Down")) {
        spawn_detached("systemctl poweroff");
    }
}

static GtkWidget *add_info_row(GtkWidget *card, const char *key, const char *val) {
    GtkWidget *vl = gtk_label_new(val && *val ? val : "Unknown");
    gtk_label_set_xalign(GTK_LABEL(vl), 1.0f);
    gtk_label_set_ellipsize(GTK_LABEL(vl), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(vl), "row-value");
    return add_card_row(card, key, NULL, vl, NULL);
}

static GtkWidget *build_general_page(SettingsApp *app) {
    GtkWidget *page = NULL;
    GtkWidget *sw = make_page_container(&page);

    struct utsname uts;
    memset(&uts, 0, sizeof(uts));
    uname(&uts);
    char *model = read_trimmed_file("/sys/class/dmi/id/product_name");
    char *cpu = read_cpu_model();
    char *ram = read_ram_total();
    const char *wl = g_getenv("WAYLAND_DISPLAY");

    GtkWidget *info_card = add_group(page, "About This Mac / Ivy OS",
                                     "The Arch Desktop for Mac Users · Rust · Wayland");
    add_info_row(info_card, "Host Name", g_get_host_name());
    add_info_row(info_card, "Model", model ? model : "Unknown");
    add_info_row(info_card, "Kernel", uts.release[0] ? uts.release : "Unknown");
    add_info_row(info_card, "Processor", cpu);
    add_info_row(info_card, "Memory", ram);
    add_info_row(info_card, "Wayland Display", wl && *wl ? wl : "Not set");

    g_free(model);
    g_free(cpu);
    g_free(ram);

    GtkWidget *comp_card = add_group(page, "Compositor", NULL);
    GtkWidget *b_reload = make_styled_btn("Reload", "ivy-btn-primary");
    g_signal_connect(b_reload, "clicked", G_CALLBACK(on_gen_reload_cfg), app);
    add_card_row(comp_card, "Reload Ivy Configuration", "Apply ~/.config/ivy/config.toml live", b_reload, NULL);

    GtkWidget *b_mc = make_styled_btn("Open", "ivy-btn");
    g_signal_connect(b_mc, "clicked", G_CALLBACK(on_gen_overview), app);
    add_card_row(comp_card, "Mission Control", "Toggle workspace overview", b_mc, NULL);

    GtkWidget *b_wb = make_styled_btn("Restart", "ivy-btn");
    g_signal_connect(b_wb, "clicked", G_CALLBACK(on_gen_restart_waybar), app);
    add_card_row(comp_card, "Restart Top Bar (Waybar)", "Reload bar config and styles", b_wb, NULL);

    GtkWidget *pwr_card = add_group(page, "Session & Power", NULL);
    GtkWidget *b_quit = make_styled_btn("Quit Ivy...", "ivy-btn");
    g_signal_connect(b_quit, "clicked", G_CALLBACK(on_gen_quit), app);
    add_card_row(pwr_card, "Quit Ivy", "Exit the active Wayland session", b_quit, NULL);

    GtkWidget *b_reb = make_styled_btn("Restart...", "ivy-btn-danger");
    g_signal_connect(b_reb, "clicked", G_CALLBACK(on_gen_reboot), app);
    add_card_row(pwr_card, "Restart", "Reboot the computer", b_reb, NULL);

    GtkWidget *b_off = make_styled_btn("Shut Down...", "ivy-btn-danger");
    g_signal_connect(b_off, "clicked", G_CALLBACK(on_gen_poweroff), app);
    add_card_row(pwr_card, "Shut Down", "Power off the computer", b_off, NULL);

    return sw;
}

/* -------------------------------------------------------------------------- */
/* Sync Config -> UI                                                          */
/* -------------------------------------------------------------------------- */

static void sync_config_to_ui(SettingsApp *app) {
    app->loading_ui = TRUE;
    const IvyConfig *c = &app->cfg;

    /* Desktop & Spaces */
    gtk_switch_set_active(GTK_SWITCH(app->sw_autohide), c->bh_autohide_menu_bar);
    gtk_switch_set_active(GTK_SWITCH(app->sw_macos_shortcuts), c->bh_macos_shortcuts);
    gtk_switch_set_active(GTK_SWITCH(app->sw_close_cmd_w), c->bh_close_on_cmd_w);
    gtk_range_set_value(GTK_RANGE(app->scale_anim_ms), c->sp_animation_ms);
    char buf[32];
    snprintf(buf, sizeof(buf), "%d ms", c->sp_animation_ms);
    gtk_label_set_text(GTK_LABEL(app->lbl_anim_ms), buf);
    gtk_combo_box_set_active(GTK_COMBO_BOX(app->combo_fingers), c->sp_gesture_fingers >= 4 ? 1 : 0);
    gtk_range_set_value(GTK_RANGE(app->scale_threshold), c->sp_gesture_threshold);
    snprintf(buf, sizeof(buf), "%.0f", c->sp_gesture_threshold);
    gtk_label_set_text(GTK_LABEL(app->lbl_threshold), buf);
    rebuild_dialog_rules(app);

    /* Keyboard */
    gtk_entry_set_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(app->combo_kb_layout))), c->kb_layout);
    gtk_entry_set_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(app->combo_kb_variant))), c->kb_variant);
    gtk_entry_set_text(GTK_ENTRY(app->entry_kb_options), c->kb_options);
    gtk_switch_set_active(GTK_SWITCH(app->sw_nocaps), xkb_has_option(c->kb_options, "ctrl:nocaps"));
    gtk_switch_set_active(GTK_SWITCH(app->sw_swap_alt_win), xkb_has_option(c->kb_options, "altwin:swap_alt_win"));
    gtk_range_set_value(GTK_RANGE(app->scale_repeat_rate), c->kb_repeat_rate);
    snprintf(buf, sizeof(buf), "%d /s", c->kb_repeat_rate);
    gtk_label_set_text(GTK_LABEL(app->lbl_repeat_rate), buf);
    gtk_range_set_value(GTK_RANGE(app->scale_repeat_delay), c->kb_repeat_delay);
    snprintf(buf, sizeof(buf), "%d ms", c->kb_repeat_delay);
    gtk_label_set_text(GTK_LABEL(app->lbl_repeat_delay), buf);

    /* Trackpad */
    gtk_switch_set_active(GTK_SWITCH(app->sw_tap), c->tp_tap_to_click);
    gtk_switch_set_active(GTK_SWITCH(app->sw_natural), c->tp_natural_scroll);
    gtk_switch_set_active(GTK_SWITCH(app->sw_clickfinger), c->tp_clickfinger);
    gtk_switch_set_active(GTK_SWITCH(app->sw_middle_emu), c->tp_middle_emulation);
    gtk_switch_set_active(GTK_SWITCH(app->sw_dwt), c->tp_disable_while_typing);
    gtk_range_set_value(GTK_RANGE(app->scale_tp_speed), c->tp_speed);
    snprintf(buf, sizeof(buf), "%.2f", c->tp_speed);
    gtk_label_set_text(GTK_LABEL(app->lbl_tp_speed), buf);

    /* Apps & Startup */
    gtk_entry_set_text(GTK_ENTRY(app->entry_terminal), c->app_terminal);
    gtk_entry_set_text(GTK_ENTRY(app->entry_launcher), c->app_launcher);
    gtk_entry_set_text(GTK_ENTRY(app->entry_app_center), c->app_center);
    rebuild_autostart_list(app);

    app->loading_ui = FALSE;
}

/* -------------------------------------------------------------------------- */
/* Sidebar & Navigation                                                       */
/* -------------------------------------------------------------------------- */

static void free_section(gpointer data) {
    SidebarSection *s = data;
    g_free(s->id);
    g_free(s->title);
    g_free(s->keywords);
    g_free(s->icon_name);
    g_free(s->badge_color);
    g_free(s);
}

static SidebarSection *add_sidebar_section(SettingsApp *app, const char *id, const char *title,
                                           const char *keywords, const char *icon_name,
                                           const char *badge_color, GtkWidget *page_widget) {
    SidebarSection *sec = g_new0(SidebarSection, 1);
    sec->id = g_strdup(id);
    sec->title = g_strdup(title);
    sec->keywords = g_strdup(keywords);
    sec->icon_name = g_strdup(icon_name);
    sec->badge_color = g_strdup(badge_color);

    GtkWidget *row = gtk_list_box_row_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(row), "sidebar-row");

    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_pack_start(GTK_BOX(hbox), make_icon_badge(icon_name, badge_color), FALSE, FALSE, 0);

    GtkWidget *lbl = gtk_label_new(title);
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(lbl), "sidebar-row-title");
    gtk_box_pack_start(GTK_BOX(hbox), lbl, TRUE, TRUE, 0);

    gtk_container_add(GTK_CONTAINER(row), hbox);
    g_object_set_data(G_OBJECT(row), "ivy-section", sec);
    sec->row = GTK_LIST_BOX_ROW(row);

    gtk_list_box_insert(GTK_LIST_BOX(app->sidebar_list), row, -1);
    gtk_stack_add_named(GTK_STACK(app->stack), page_widget, id);
    g_ptr_array_add(app->sections, sec);
    return sec;
}

static void on_sidebar_row_selected(GtkListBox *box, GtkListBoxRow *row, gpointer user_data) {
    (void)box;
    SettingsApp *app = user_data;
    if (!row) return;
    SidebarSection *sec = g_object_get_data(G_OBJECT(row), "ivy-section");
    if (!sec) return;
    gtk_label_set_text(GTK_LABEL(app->detail_title), sec->title);
    gtk_stack_set_visible_child_name(GTK_STACK(app->stack), sec->id);
    if (app->initializing) return;

    if (g_strcmp0(sec->id, "wifi-bt") == 0) {
        refresh_network_status(app);
    } else if (g_strcmp0(sec->id, "display-sound") == 0) {
        refresh_display_sound(app);
    } else if (g_strcmp0(sec->id, "wallpaper") == 0) {
        reload_wallpaper_preview(app);
    } else if (g_strcmp0(sec->id, "apps-startup") == 0) {
        populate_app_visibility(app);
    }
}

static void select_section_by_id(SettingsApp *app, const char *id) {
    for (guint i = 0; i < app->sections->len; i++) {
        SidebarSection *sec = g_ptr_array_index(app->sections, i);
        if (g_strcmp0(sec->id, id) == 0) {
            gtk_list_box_select_row(GTK_LIST_BOX(app->sidebar_list), sec->row);
            return;
        }
    }
}

static gboolean sidebar_filter_func(GtkListBoxRow *row, gpointer user_data) {
    SettingsApp *app = user_data;
    const char *q = gtk_entry_get_text(GTK_ENTRY(app->search_entry));
    if (!q || !*q) return TRUE;
    SidebarSection *sec = g_object_get_data(G_OBJECT(row), "ivy-section");
    if (!sec) return FALSE;
    char *ql = g_utf8_strdown(q, -1);
    char *tl = g_utf8_strdown(sec->title, -1);
    char *kl = g_utf8_strdown(sec->keywords, -1);
    gboolean match = (strstr(tl, ql) != NULL || strstr(kl, ql) != NULL);
    g_free(ql);
    g_free(tl);
    g_free(kl);
    return match;
}

static void on_search_changed(GtkSearchEntry *entry, gpointer user_data) {
    (void)entry;
    SettingsApp *app = user_data;
    gtk_list_box_invalidate_filter(GTK_LIST_BOX(app->sidebar_list));
}

static gboolean on_profile_clicked(GtkWidget *w, GdkEventButton *ev, gpointer user_data) {
    (void)w; (void)ev;
    select_section_by_id((SettingsApp *)user_data, "general");
    return TRUE;
}

static gboolean on_unix_quit(gpointer user_data) {
    (void)user_data;
    gtk_main_quit();
    return G_SOURCE_REMOVE;
}

/* -------------------------------------------------------------------------- */
/* Splash screen & Main UI builder                                            */
/* -------------------------------------------------------------------------- */

static GtkWidget *load_settings_splash_icon(void) {
    GtkIconTheme *theme = gtk_icon_theme_get_default();
    if (theme) {
        GdkPixbuf *pb = gtk_icon_theme_load_icon(
            theme, "ivy-settings", 96, GTK_ICON_LOOKUP_FORCE_SIZE, NULL);
        if (pb) {
            GtkWidget *img = gtk_image_new_from_pixbuf(pb);
            g_object_unref(pb);
            return img;
        }
    }

    char *user_svg = g_build_filename(
        g_get_user_data_dir(), "icons", "hicolor", "scalable", "apps", "ivy-settings.svg", NULL);
    char *home_dev_svg = g_build_filename(
        g_get_home_dir(), "projects", "ivy", "resources", "ivy-settings.svg", NULL);
    const char *candidates[] = {
        user_svg,
        "/usr/share/icons/hicolor/scalable/apps/ivy-settings.svg",
        "/opt/ivy/ivy-settings.svg",
        "resources/ivy-settings.svg",
        home_dev_svg,
        NULL,
    };

    for (int i = 0; candidates[i]; i++) {
        if (candidates[i][0] && access(candidates[i], R_OK) == 0) {
            GdkPixbuf *pb = gdk_pixbuf_new_from_file_at_scale(
                candidates[i], 96, 96, TRUE, NULL);
            if (pb) {
                GtkWidget *img = gtk_image_new_from_pixbuf(pb);
                g_object_unref(pb);
                g_free(user_svg);
                g_free(home_dev_svg);
                return img;
            }
        }
    }
    g_free(user_svg);
    g_free(home_dev_svg);
    return gtk_image_new_from_icon_name("preferences-system-symbolic", GTK_ICON_SIZE_DIALOG);
}

static GtkWidget *build_splash_page(SettingsApp *app) {
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(root), "splash-root");

    GtkWidget *center = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_halign(center, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(center, GTK_ALIGN_CENTER);

    GtkWidget *icon = load_settings_splash_icon();
    gtk_widget_set_margin_bottom(icon, 6);
    gtk_box_pack_start(GTK_BOX(center), icon, FALSE, FALSE, 0);

    GtkWidget *title = gtk_label_new("Settings");
    gtk_style_context_add_class(gtk_widget_get_style_context(title), "splash-title");
    gtk_box_pack_start(GTK_BOX(center), title, FALSE, FALSE, 0);

    GtkWidget *subtitle = gtk_label_new("Ivy OS · System Preferences");
    gtk_style_context_add_class(gtk_widget_get_style_context(subtitle), "splash-subtitle");
    gtk_box_pack_start(GTK_BOX(center), subtitle, FALSE, FALSE, 0);

    app->splash_spinner = gtk_spinner_new();
    gtk_widget_set_size_request(app->splash_spinner, 28, 28);
    gtk_widget_set_halign(app->splash_spinner, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_top(app->splash_spinner, 18);
    gtk_style_context_add_class(gtk_widget_get_style_context(app->splash_spinner), "splash-spinner");
    gtk_spinner_start(GTK_SPINNER(app->splash_spinner));
    gtk_box_pack_start(GTK_BOX(center), app->splash_spinner, FALSE, FALSE, 0);

    app->splash_status = gtk_label_new("Loading preferences...");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->splash_status), "splash-status");
    gtk_box_pack_start(GTK_BOX(center), app->splash_status, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(root), center, TRUE, FALSE, 0);
    return root;
}

static GtkWidget *build_main_ui(SettingsApp *app) {
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(root), "ivy-root");

    /* Left Sidebar */
    GtkWidget *sidebar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_size_request(sidebar, 280, -1);
    gtk_style_context_add_class(gtk_widget_get_style_context(sidebar), "sidebar-pane");
    gtk_widget_set_hexpand(sidebar, FALSE);

    GtkWidget *sb_pad = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_start(sb_pad, 16);
    gtk_widget_set_margin_end(sb_pad, 16);
    gtk_widget_set_margin_top(sb_pad, 20);
    gtk_widget_set_margin_bottom(sb_pad, 16);
    gtk_box_pack_start(GTK_BOX(sidebar), sb_pad, TRUE, TRUE, 0);

    GtkWidget *heading = gtk_label_new("Settings");
    gtk_label_set_xalign(GTK_LABEL(heading), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(heading), "sidebar-heading");
    gtk_box_pack_start(GTK_BOX(sb_pad), heading, FALSE, FALSE, 0);

    app->search_entry = gtk_search_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(app->search_entry), "Search");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->search_entry), "sidebar-search");
    g_signal_connect(app->search_entry, "search-changed", G_CALLBACK(on_search_changed), app);
    gtk_box_pack_start(GTK_BOX(sb_pad), app->search_entry, FALSE, FALSE, 0);

    /* Profile / Device Card */
    GtkWidget *prof_ev = gtk_event_box_new();
    GtkWidget *prof_card = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_style_context_add_class(gtk_widget_get_style_context(prof_card), "profile-card");

    const char *uname_s = g_get_real_name();
    if (!uname_s || !*uname_s || g_strcmp0(uname_s, "Unknown") == 0) {
        uname_s = g_get_user_name();
    }
    char initial[8] = "I";
    if (uname_s && *uname_s) {
        gunichar ch = g_utf8_get_char(uname_s);
        ch = g_unichar_toupper(ch);
        int n = g_unichar_to_utf8(ch, initial);
        initial[n] = '\0';
    }
    GtkWidget *avatar = gtk_label_new(initial);
    gtk_style_context_add_class(gtk_widget_get_style_context(avatar), "profile-avatar");
    gtk_box_pack_start(GTK_BOX(prof_card), avatar, FALSE, FALSE, 0);

    GtkWidget *pinfo = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_valign(pinfo, GTK_ALIGN_CENTER);
    GtkWidget *pname = gtk_label_new(uname_s ? uname_s : "User");
    gtk_label_set_xalign(GTK_LABEL(pname), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(pname), "profile-name");
    char *psub_txt = g_strdup_printf("Ivy OS · %s", g_get_host_name());
    GtkWidget *psub = gtk_label_new(psub_txt);
    g_free(psub_txt);
    gtk_label_set_xalign(GTK_LABEL(psub), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(psub), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(psub), "profile-sub");
    gtk_box_pack_start(GTK_BOX(pinfo), pname, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(pinfo), psub, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(prof_card), pinfo, TRUE, TRUE, 0);

    gtk_container_add(GTK_CONTAINER(prof_ev), prof_card);
    g_signal_connect(prof_ev, "button-release-event", G_CALLBACK(on_profile_clicked), app);
    gtk_box_pack_start(GTK_BOX(sb_pad), prof_ev, FALSE, FALSE, 2);

    /* Sidebar List */
    GtkWidget *sb_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sb_scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    app->sidebar_list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(app->sidebar_list), GTK_SELECTION_SINGLE);
    gtk_list_box_set_filter_func(GTK_LIST_BOX(app->sidebar_list), sidebar_filter_func, app, NULL);
    gtk_style_context_add_class(gtk_widget_get_style_context(app->sidebar_list), "sidebar-list");
    gtk_container_add(GTK_CONTAINER(sb_scroll), app->sidebar_list);
    gtk_box_pack_start(GTK_BOX(sb_pad), sb_scroll, TRUE, TRUE, 0);

    /* Right Detail Area */
    GtkWidget *detail = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_style_context_add_class(gtk_widget_get_style_context(header), "detail-header");
    app->detail_title = gtk_label_new("Wi-Fi & Bluetooth");
    gtk_label_set_xalign(GTK_LABEL(app->detail_title), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(app->detail_title), "detail-title");
    gtk_box_pack_start(GTK_BOX(header), app->detail_title, TRUE, TRUE, 0);

    app->toast_label = gtk_label_new("");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->toast_label), "toast-pill");
    gtk_widget_set_no_show_all(app->toast_label, TRUE);
    gtk_box_pack_end(GTK_BOX(header), app->toast_label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(detail), header, FALSE, FALSE, 0);

    app->stack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(app->stack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
    gtk_stack_set_transition_duration(GTK_STACK(app->stack), 160);
    gtk_box_pack_start(GTK_BOX(detail), app->stack, TRUE, TRUE, 0);

    /* Register 9 Settings Panes */
    add_sidebar_section(app, "wifi-bt", "Wi-Fi & Bluetooth",
                        "network wifi wireless bluetooth nmcli bluez pair",
                        "network-wireless-symbolic", "#007AFF", build_wifi_bt_page(app));
    add_sidebar_section(app, "display-sound", "Display & Sound",
                        "brightness backlight screen volume audio mute pipewire dark theme gtk",
                        "audio-volume-high-symbolic", "#FF3B30", build_display_sound_page(app));
    add_sidebar_section(app, "wallpaper", "Wallpaper",
                        "background desktop image picture gradient ivy-wallpaper",
                        "preferences-desktop-wallpaper-symbolic", "#1B5E34", build_wallpaper_page(app));
    add_sidebar_section(app, "desktop-spaces", "Desktop & Spaces",
                        "autohide menu bar waybar shortcuts cmd swipe gesture animation dialog rules",
                        "preferences-desktop-symbolic", "#5856D6", build_desktop_spaces_page(app));
    add_sidebar_section(app, "keyboard", "Keyboard",
                        "layout variant xkb intl abnt2 caps lock ctrl swap alt super repeat",
                        "input-keyboard-symbolic", "#636B78", build_keyboard_page(app));
    add_sidebar_section(app, "trackpad", "Trackpad",
                        "mouse tap click natural scroll clickfinger middle disable typing speed",
                        "input-touchpad-symbolic", "#32ADE6", build_trackpad_page(app));
    add_sidebar_section(app, "apps-startup", "Apps & Startup",
                        "terminal foot launcher spotlight launchpad autostart login companion hide hidden visibility applications list",
                        "applications-other-symbolic", "#D35400", build_apps_startup_page(app));
    add_sidebar_section(app, "pamela", "Pamela AI",
                        "ai assistant pi coding agent arch mcp roam api key model url freeai skills dry run",
                        "system-search-symbolic", "#8E44AD", build_pamela_page(app));
    add_sidebar_section(app, "general", "General",
                        "about system info kernel cpu ram reload waybar quit restart shutdown",
                        "preferences-system-symbolic", "#5E6773", build_general_page(app));

    g_signal_connect(app->sidebar_list, "row-selected", G_CALLBACK(on_sidebar_row_selected), app);

    gtk_box_pack_start(GTK_BOX(root), sidebar, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(root), detail, TRUE, TRUE, 0);
    return root;
}

static gboolean on_startup_stage_probe(gpointer user_data) {
    SettingsApp *app = user_data;
    app->startup_source_id = 0;

    refresh_network_status(app);

    if (app->splash_spinner) {
        gtk_spinner_stop(GTK_SPINNER(app->splash_spinner));
    }
    gtk_stack_set_visible_child_name(GTK_STACK(app->root_stack), "main");
    return G_SOURCE_REMOVE;
}

static gboolean on_startup_stage_build(gpointer user_data) {
    SettingsApp *app = user_data;
    app->startup_source_id = 0;

    ivy_config_load(&app->cfg);
    GtkWidget *main_root = build_main_ui(app);
    gtk_stack_add_named(GTK_STACK(app->root_stack), main_root, "main");
    gtk_widget_show_all(main_root);

    sync_config_to_ui(app);
    app->initializing = TRUE;
    select_section_by_id(app, "wifi-bt");
    app->initializing = FALSE;

    if (app->splash_status) {
        gtk_label_set_text(GTK_LABEL(app->splash_status), "Checking Wi-Fi & Bluetooth...");
    }
    app->startup_source_id = g_timeout_add(20, on_startup_stage_probe, app);
    return G_SOURCE_REMOVE;
}

/* -------------------------------------------------------------------------- */
/* Main                                                                       */
/* -------------------------------------------------------------------------- */

int main(int argc, char **argv) {
    g_set_prgname("ivy-settings");
    g_set_application_name("Settings");
    gtk_init(&argc, &argv);

    g_unix_signal_add(SIGTERM, on_unix_quit, NULL);
    g_unix_signal_add(SIGINT, on_unix_quit, NULL);

    GtkSettings *gsettings = gtk_settings_get_default();
    if (gsettings) {
        g_object_set(gsettings, "gtk-application-prefer-dark-theme", TRUE, NULL);
    }

    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_data(css, APP_CSS, -1, NULL);
    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    SettingsApp app;
    memset(&app, 0, sizeof(app));
    app.sections = g_ptr_array_new_with_free_func(free_section);

    app.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(app.window), "Settings");
    gtk_window_set_icon_name(GTK_WINDOW(app.window), "ivy-settings");
    gtk_window_set_default_size(GTK_WINDOW(app.window), 1100, 720);
    /* No client-side titlebar: Ivy shows the close button in the top system bar (like foot). */
    gtk_window_set_decorated(GTK_WINDOW(app.window), FALSE);
    g_signal_connect(app.window, "destroy", G_CALLBACK(gtk_main_quit), NULL);

    app.root_stack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(app.root_stack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
    gtk_stack_set_transition_duration(GTK_STACK(app.root_stack), 220);
    gtk_stack_add_named(GTK_STACK(app.root_stack), build_splash_page(&app), "splash");
    gtk_stack_set_visible_child_name(GTK_STACK(app.root_stack), "splash");
    gtk_container_add(GTK_CONTAINER(app.window), app.root_stack);

    gtk_widget_show_all(app.window);
    app.startup_source_id = g_timeout_add(30, on_startup_stage_build, &app);
    gtk_main();

    if (app.startup_source_id != 0) {
        g_source_remove(app.startup_source_id);
    }
    if (app.toast_timeout_id != 0) {
        g_source_remove(app.toast_timeout_id);
    }
    g_clear_object(&app.wp_pixbuf);
    g_free(app.wp_current_path);
    if (app.app_vis_items) {
        g_ptr_array_free(app.app_vis_items, TRUE);
    }
    g_ptr_array_free(app.sections, TRUE);
    ivy_config_clear(&app.cfg);
    return 0;
}
