/*
 * ivy-control-center — Central de Controle / Media Center estilo macOS para o Ivy.
 * Painel dropdown escuro translúcido via GTK3 + gtk-layer-shell.
 *
 * Compilar:
 *   gcc -O2 -Wall -Wextra tools/ivy-control-center.c -o target/release/ivy-control-center \
 *       $(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0)
 */

#define _GNU_SOURCE

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <gdk/gdkkeysyms.h>
#include <glib-unix.h>
#include <gtk-layer-shell.h>
#include <gtk/gtk.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    GtkWidget *window;
    GtkWidget *panel;

    /* Conectividade (Wi-Fi e Bluetooth) */
    GtkWidget *wifi_btn;
    GtkWidget *wifi_icon_box;
    GtkWidget *wifi_icon;
    GtkWidget *wifi_sub;
    GtkWidget *bt_btn;
    GtkWidget *bt_icon_box;
    GtkWidget *bt_icon;
    GtkWidget *bt_sub;
    const char *launch_after_quit;

    /* Som */
    GtkWidget *vol_scale;
    GtkWidget *vol_pct;
    GtkWidget *mute_btn;
    gboolean vol_muted;
    gboolean updating_ui;

    /* Brilho */
    GtkWidget *bri_scale;
    GtkWidget *bri_pct;

    /* Bateria */
    GtkWidget *bat_status;
    GtkWidget *bat_pct;
    GtkWidget *bat_bar;

    /* Mídia */
    GtkWidget *media_title;
    GtkWidget *media_status;
    GtkWidget *play_btn;
} ControlCenter;

static char *pidfile_path(void) {
    const char *runtime_dir = g_get_user_runtime_dir();
    if (runtime_dir && *runtime_dir) {
        return g_build_filename(runtime_dir, "ivy-control-center.pid", NULL);
    }
    return g_strdup_printf("/tmp/ivy-control-center-%lu.pid", (unsigned long)getuid());
}

static gboolean pid_is_control_center(pid_t pid) {
    if (pid <= 1) {
        return FALSE;
    }
    char path[64];
    snprintf(path, sizeof(path), "/proc/%ld/comm", (long)pid);
    FILE *f = fopen(path, "r");
    if (!f) {
        return FALSE;
    }
    char comm[128] = {0};
    gboolean ok = FALSE;
    if (fgets(comm, sizeof(comm), f)) {
        size_t len = strlen(comm);
        while (len > 0 && (comm[len - 1] == '\n' || comm[len - 1] == '\r')) {
            comm[--len] = '\0';
        }
        /* Linux trunca /proc/<pid>/comm para 15 bytes ("ivy-control-cen"). */
        if (strncmp(comm, "ivy-control-cen", 15) == 0) {
            ok = TRUE;
        }
    }
    fclose(f);
    return ok;
}

static gboolean toggle_existing_instance(const char *pid_path) {
    FILE *f = fopen(pid_path, "r");
    if (!f) {
        return FALSE;
    }
    long raw_pid = 0;
    int scanned = fscanf(f, "%ld", &raw_pid);
    fclose(f);
    if (scanned == 1 && pid_is_control_center((pid_t)raw_pid)) {
        if (kill((pid_t)raw_pid, SIGTERM) == 0) {
            return TRUE;
        }
    }
    unlink(pid_path);
    return FALSE;
}

static void write_pidfile(const char *pid_path) {
    FILE *f = fopen(pid_path, "w");
    if (!f) {
        return;
    }
    fprintf(f, "%ld\n", (long)getpid());
    fclose(f);
}

static char *run_cmd_capture(const char *cmd) {
    /* Bound synchronous helpers (nmcli/bluetoothctl/wpctl/playerctl):
     * they can block on D-Bus activation when their services are
     * unavailable, which used to stall startup before the window was
     * ever shown. `timeout` is coreutils on every supported distro;
     * status 124 (timeout) is treated like any other failure below. */
    gchar *argv[] = {"timeout", "5", "sh", "-c", (gchar *)cmd, NULL};
    gchar *out = NULL;
    gint status = 0;
    if (!g_spawn_sync(NULL, argv, NULL,
                      G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL,
                      NULL, NULL, &out, NULL, &status, NULL) ||
        status != 0) {
        g_free(out);
        return NULL;
    }
    if (out) {
        g_strstrip(out);
    }
    return out;
}

static void run_cmd_async(const char *cmd) {
    gchar *argv[] = {"sh", "-c", (gchar *)cmd, NULL};
    g_spawn_async(NULL, argv, NULL,
                  G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL |
                      G_SPAWN_STDERR_TO_DEV_NULL,
                  NULL, NULL, NULL, NULL);
}

static char *read_first_line(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) {
        return NULL;
    }
    char buf[256] = {0};
    if (!fgets(buf, sizeof(buf), f)) {
        fclose(f);
        return NULL;
    }
    fclose(f);
    char *res = g_strdup(buf);
    g_strstrip(res);
    return res;
}

static void unescape_nmcli_colons(char *s) {
    if (!s) {
        return;
    }
    char *r = s;
    char *w = s;
    while (*r) {
        if (r[0] == '\\' && (r[1] == ':' || r[1] == '\\')) {
            *w++ = r[1];
            r += 2;
        } else {
            *w++ = *r++;
        }
    }
    *w = '\0';
}

static void refresh_wifi(ControlCenter *cc) {
    gboolean active = FALSE;
    const char *icon_name = "network-wireless-offline-symbolic";
    char subtitle[128] = "Off";

    char *radio = run_cmd_capture("nmcli -t -f WIFI g 2>/dev/null");
    char *devs = run_cmd_capture("nmcli -t -f TYPE,STATE,CONNECTION dev 2>/dev/null");

    gboolean found_conn = FALSE;
    if (devs) {
        char **lines = g_strsplit(devs, "\n", -1);
        for (int i = 0; lines[i] != NULL; i++) {
            if (strncmp(lines[i], "wifi:connected:", 15) == 0) {
                char *ssid = g_strdup(lines[i] + 15);
                unescape_nmcli_colons(ssid);
                g_strstrip(ssid);
                active = TRUE;
                icon_name = "network-wireless-signal-excellent-symbolic";
                snprintf(subtitle, sizeof(subtitle), "%s",
                         ssid[0] != '\0' ? ssid : "Connected");
                g_free(ssid);
                found_conn = TRUE;
                break;
            }
        }
        if (!found_conn) {
            for (int i = 0; lines[i] != NULL; i++) {
                if (strncmp(lines[i], "ethernet:connected:", 19) == 0) {
                    active = TRUE;
                    icon_name = "network-wired-symbolic";
                    snprintf(subtitle, sizeof(subtitle), "Ethernet");
                    found_conn = TRUE;
                    break;
                }
            }
        }
        g_strfreev(lines);
    }

    if (!found_conn && radio && strncmp(radio, "enabled", 7) == 0) {
        active = TRUE;
        icon_name = "network-wireless-signal-excellent-symbolic";
        snprintf(subtitle, sizeof(subtitle), "On");
    }

    g_free(radio);
    g_free(devs);

    gtk_image_set_from_icon_name(GTK_IMAGE(cc->wifi_icon), icon_name, GTK_ICON_SIZE_MENU);
    gtk_label_set_text(GTK_LABEL(cc->wifi_sub), subtitle);

    GtkStyleContext *icon_ctx = gtk_widget_get_style_context(cc->wifi_icon_box);
    GtkStyleContext *btn_ctx = gtk_widget_get_style_context(cc->wifi_btn);
    if (active) {
        gtk_style_context_add_class(icon_ctx, "active");
        gtk_style_context_add_class(btn_ctx, "active");
    } else {
        gtk_style_context_remove_class(icon_ctx, "active");
        gtk_style_context_remove_class(btn_ctx, "active");
    }
}

static void refresh_bluetooth(ControlCenter *cc) {
    gboolean powered = FALSE;
    const char *icon_name = "bluetooth-disabled-symbolic";
    char subtitle[128] = "Off";

    char *show = run_cmd_capture("bluetoothctl show 2>/dev/null");
    if (show && strstr(show, "Powered: yes") != NULL) {
        powered = TRUE;
    }
    g_free(show);

    if (powered) {
        icon_name = "bluetooth-active-symbolic";
        char *conn = run_cmd_capture("bluetoothctl devices Connected 2>/dev/null");
        int count = 0;
        char first_name[128] = {0};
        if (conn) {
            char **lines = g_strsplit(conn, "\n", -1);
            for (int i = 0; lines[i] != NULL; i++) {
                if (strncmp(lines[i], "Device ", 7) == 0) {
                    count++;
                    if (count == 1) {
                        const char *p = lines[i] + 7;
                        const char *sp = strchr(p, ' ');
                        if (sp && sp[1] != '\0') {
                            snprintf(first_name, sizeof(first_name), "%s", sp + 1);
                            g_strstrip(first_name);
                        }
                    }
                }
            }
            g_strfreev(lines);
            g_free(conn);
        }
        if (count == 1 && first_name[0] != '\0') {
            snprintf(subtitle, sizeof(subtitle), "%s", first_name);
        } else if (count > 1) {
            snprintf(subtitle, sizeof(subtitle), "%d connected", count);
        } else {
            snprintf(subtitle, sizeof(subtitle), "On");
        }
    }

    gtk_image_set_from_icon_name(GTK_IMAGE(cc->bt_icon), icon_name, GTK_ICON_SIZE_MENU);
    gtk_label_set_text(GTK_LABEL(cc->bt_sub), subtitle);

    GtkStyleContext *icon_ctx = gtk_widget_get_style_context(cc->bt_icon_box);
    GtkStyleContext *btn_ctx = gtk_widget_get_style_context(cc->bt_btn);
    if (powered) {
        gtk_style_context_add_class(icon_ctx, "active");
        gtk_style_context_add_class(btn_ctx, "active");
    } else {
        gtk_style_context_remove_class(icon_ctx, "active");
        gtk_style_context_remove_class(btn_ctx, "active");
    }
}

static void refresh_volume(ControlCenter *cc) {
    int pct = 50;
    gboolean muted = FALSE;

    char *out = run_cmd_capture("wpctl get-volume @DEFAULT_AUDIO_SINK@ 2>/dev/null");
    if (out) {
        double vol = 0.5;
        if (sscanf(out, "Volume: %lf", &vol) == 1) {
            pct = (int)lround(vol * 100.0);
        }
        if (strstr(out, "[MUTED]") != NULL) {
            muted = TRUE;
        }
        g_free(out);
    } else {
        char *pout = run_cmd_capture("pactl get-sink-volume @DEFAULT_SINK@ 2>/dev/null");
        if (pout) {
            const char *p = strchr(pout, '%');
            while (p && p > pout && isdigit((unsigned char)*(p - 1))) {
                p--;
            }
            if (p && isdigit((unsigned char)*p)) {
                pct = atoi(p);
            }
            g_free(pout);
        }
        char *mout = run_cmd_capture("pactl get-sink-mute @DEFAULT_SINK@ 2>/dev/null");
        if (mout) {
            if (strstr(mout, "yes") != NULL) {
                muted = TRUE;
            }
            g_free(mout);
        }
    }

    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;

    cc->vol_muted = muted;
    cc->updating_ui = TRUE;
    gtk_range_set_value(GTK_RANGE(cc->vol_scale), pct);
    cc->updating_ui = FALSE;

    char label[32];
    if (muted) {
        snprintf(label, sizeof(label), "Muted");
        gtk_button_set_label(GTK_BUTTON(cc->mute_btn), "Unmute");
        gtk_style_context_add_class(gtk_widget_get_style_context(cc->mute_btn), "active");
    } else {
        snprintf(label, sizeof(label), "%d%%", pct);
        gtk_button_set_label(GTK_BUTTON(cc->mute_btn), "Mute");
        gtk_style_context_remove_class(gtk_widget_get_style_context(cc->mute_btn), "active");
    }
    gtk_label_set_text(GTK_LABEL(cc->vol_pct), label);
}

static void refresh_brightness(ControlCenter *cc) {
    char *cur_s = run_cmd_capture("brightnessctl g 2>/dev/null");
    char *max_s = run_cmd_capture("brightnessctl m 2>/dev/null");
    int pct = 100;
    if (cur_s && max_s) {
        double cur = atof(cur_s);
        double max = atof(max_s);
        if (max > 0.0) {
            pct = (int)lround((cur / max) * 100.0);
        }
    }
    g_free(cur_s);
    g_free(max_s);

    if (pct < 5) pct = 5;
    if (pct > 100) pct = 100;

    cc->updating_ui = TRUE;
    gtk_range_set_value(GTK_RANGE(cc->bri_scale), pct);
    cc->updating_ui = FALSE;

    char label[16];
    snprintf(label, sizeof(label), "%d%%", pct);
    gtk_label_set_text(GTK_LABEL(cc->bri_pct), label);
}

static void refresh_battery(ControlCenter *cc) {
    DIR *dir = opendir("/sys/class/power_supply");
    char bat_dir[512] = {0};
    if (dir) {
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL) {
            if (strncmp(ent->d_name, "BAT", 3) == 0) {
                snprintf(bat_dir, sizeof(bat_dir), "/sys/class/power_supply/%s", ent->d_name);
                break;
            }
        }
        closedir(dir);
    }

    GtkStyleContext *bar_ctx = gtk_widget_get_style_context(cc->bat_bar);
    gtk_style_context_remove_class(bar_ctx, "warn");
    gtk_style_context_remove_class(bar_ctx, "crit");

    if (bat_dir[0] == '\0') {
        gtk_label_set_text(GTK_LABEL(cc->bat_status), "AC Power");
        gtk_label_set_text(GTK_LABEL(cc->bat_pct), "—");
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(cc->bat_bar), 1.0);
        return;
    }

    char cap_path[600];
    char st_path[600];
    snprintf(cap_path, sizeof(cap_path), "%s/capacity", bat_dir);
    snprintf(st_path, sizeof(st_path), "%s/status", bat_dir);

    char *cap_s = read_first_line(cap_path);
    char *st_s = read_first_line(st_path);
    int cap = cap_s ? atoi(cap_s) : 0;
    if (cap < 0) cap = 0;
    if (cap > 100) cap = 100;

    const char *status_en = "On Battery";
    gboolean charging = FALSE;
    if (st_s) {
        if (strcmp(st_s, "Charging") == 0) {
            status_en = "Charging";
            charging = TRUE;
        } else if (strcmp(st_s, "Full") == 0) {
            status_en = "Full";
            charging = TRUE;
        } else if (strcmp(st_s, "Not charging") == 0) {
            status_en = "Plugged In";
            charging = TRUE;
        }
    }

    char pct_label[16];
    snprintf(pct_label, sizeof(pct_label), "%d%%", cap);
    gtk_label_set_text(GTK_LABEL(cc->bat_status), status_en);
    gtk_label_set_text(GTK_LABEL(cc->bat_pct), pct_label);
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(cc->bat_bar), (double)cap / 100.0);

    if (!charging) {
        if (cap <= 15) {
            gtk_style_context_add_class(bar_ctx, "crit");
        } else if (cap <= 30) {
            gtk_style_context_add_class(bar_ctx, "warn");
        }
    }

    g_free(cap_s);
    g_free(st_s);
}

static void refresh_media(ControlCenter *cc) {
    char *meta = run_cmd_capture(
        "playerctl metadata --format '{{title}} — {{artist}}' 2>/dev/null");
    char *status = run_cmd_capture("playerctl status 2>/dev/null");

    if (meta && meta[0] != '\0') {
        size_t len = strlen(meta);
        /* Remove " — " sobrando quando não há artista. */
        if (len >= 5 && strcmp(meta + len - 5, " — ") == 0) {
            meta[len - 5] = '\0';
        }
        if (strncmp(meta, "— ", 4) == 0) {
            gtk_label_set_text(GTK_LABEL(cc->media_title), meta + 4);
        } else {
            gtk_label_set_text(GTK_LABEL(cc->media_title), meta);
        }
    } else {
        gtk_label_set_text(GTK_LABEL(cc->media_title), "No media playing");
    }

    if (status && strcmp(status, "Playing") == 0) {
        gtk_label_set_text(GTK_LABEL(cc->media_status), "Playing");
    } else if (status && strcmp(status, "Paused") == 0) {
        gtk_label_set_text(GTK_LABEL(cc->media_status), "Paused");
    } else {
        gtk_label_set_text(GTK_LABEL(cc->media_status), "Stopped");
    }

    g_free(meta);
    g_free(status);
}

static gboolean delayed_refresh_media(gpointer user_data) {
    refresh_media(user_data);
    return G_SOURCE_REMOVE;
}

static gboolean delayed_refresh_volume(gpointer user_data) {
    refresh_volume(user_data);
    return G_SOURCE_REMOVE;
}

/* Initial refreshes run via idle callbacks after the window is shown,
 * so a slow helper (see run_cmd_capture) can never keep the panel from
 * appearing at all. */
static gboolean idle_refresh_wifi(gpointer user_data) {
    refresh_wifi(user_data);
    return G_SOURCE_REMOVE;
}

static gboolean idle_refresh_bluetooth(gpointer user_data) {
    refresh_bluetooth(user_data);
    return G_SOURCE_REMOVE;
}

static gboolean idle_refresh_brightness(gpointer user_data) {
    refresh_brightness(user_data);
    return G_SOURCE_REMOVE;
}

static gboolean idle_refresh_battery(gpointer user_data) {
    refresh_battery(user_data);
    return G_SOURCE_REMOVE;
}

static void on_wifi_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    ControlCenter *cc = user_data;
    cc->launch_after_quit = "--wifi";
    gtk_widget_hide(cc->window);
    gtk_main_quit();
}

static void on_bt_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    ControlCenter *cc = user_data;
    cc->launch_after_quit = "--bluetooth";
    gtk_widget_hide(cc->window);
    gtk_main_quit();
}

static void on_vol_changed(GtkRange *range, gpointer user_data) {
    ControlCenter *cc = user_data;
    if (cc->updating_ui) {
        return;
    }
    int pct = (int)lround(gtk_range_get_value(range));
    char pct_label[16];
    snprintf(pct_label, sizeof(pct_label), "%d%%", pct);
    gtk_label_set_text(GTK_LABEL(cc->vol_pct), pct_label);

    char cmd[192];
    snprintf(cmd, sizeof(cmd),
             "wpctl set-volume @DEFAULT_AUDIO_SINK@ %d%% 2>/dev/null || "
             "pactl set-sink-volume @DEFAULT_SINK@ %d%%",
             pct, pct);
    run_cmd_async(cmd);
}

static void on_mute_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    ControlCenter *cc = user_data;
    run_cmd_async("wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle 2>/dev/null || "
                  "pactl set-sink-mute @DEFAULT_SINK@ toggle");
    g_timeout_add(120, delayed_refresh_volume, cc);
}

static void on_bri_changed(GtkRange *range, gpointer user_data) {
    ControlCenter *cc = user_data;
    if (cc->updating_ui) {
        return;
    }
    int pct = (int)lround(gtk_range_get_value(range));
    char pct_label[16];
    snprintf(pct_label, sizeof(pct_label), "%d%%", pct);
    gtk_label_set_text(GTK_LABEL(cc->bri_pct), pct_label);

    char cmd[96];
    snprintf(cmd, sizeof(cmd), "brightnessctl set %d%%", pct);
    run_cmd_async(cmd);
}

static void on_media_prev(GtkButton *btn, gpointer user_data) {
    (void)btn;
    run_cmd_async("playerctl previous");
    g_timeout_add(150, delayed_refresh_media, user_data);
}

static void on_media_play(GtkButton *btn, gpointer user_data) {
    (void)btn;
    run_cmd_async("playerctl play-pause");
    g_timeout_add(150, delayed_refresh_media, user_data);
}

static void on_media_next(GtkButton *btn, gpointer user_data) {
    (void)btn;
    run_cmd_async("playerctl next");
    g_timeout_add(150, delayed_refresh_media, user_data);
}

static gboolean on_key_press(GtkWidget *widget, GdkEventKey *event, gpointer user_data) {
    (void)widget;
    (void)user_data;
    if (event->keyval == GDK_KEY_Escape) {
        gtk_main_quit();
        return TRUE;
    }
    return FALSE;
}

static gboolean on_backdrop_button_press(GtkWidget *widget, GdkEventButton *event, gpointer user_data) {
    ControlCenter *cc = user_data;
    if (event->button != 1) {
        return FALSE;
    }
    gint px = 0, py = 0;
    if (gtk_widget_translate_coordinates(widget, cc->panel,
                                         (gint)event->x, (gint)event->y, &px, &py)) {
        GtkAllocation alloc;
        gtk_widget_get_allocation(cc->panel, &alloc);
        if (px >= 0 && py >= 0 && px < alloc.width && py < alloc.height) {
            return FALSE;
        }
    }
    gtk_main_quit();
    return TRUE;
}

static gboolean on_unix_quit(gpointer user_data) {
    (void)user_data;
    gtk_main_quit();
    return G_SOURCE_REMOVE;
}

static void apply_css(void) {
    const char *css =
        "window, .backdrop {"
        "  background-color: rgba(0, 0, 0, 0.0);"
        "  font-family: 'Adwaita Sans', 'Noto Sans', sans-serif;"
        "  color: #ececf1;"
        "}"
        ".cc-panel {"
        "  background-color: rgba(28, 28, 34, 0.93);"
        "  border: 1px solid rgba(255, 255, 255, 0.14);"
        "  border-radius: 16px;"
        "  padding: 14px;"
        "  box-shadow: 0 14px 36px rgba(0, 0, 0, 0.45);"
        "}"
        ".cc-card {"
        "  background-color: rgba(255, 255, 255, 0.07);"
        "  border: 1px solid rgba(255, 255, 255, 0.08);"
        "  border-radius: 12px;"
        "  padding: 10px 12px;"
        "}"
        ".cc-tile {"
        "  background-color: rgba(255, 255, 255, 0.07);"
        "  border: 1px solid rgba(255, 255, 255, 0.08);"
        "  border-radius: 12px;"
        "  padding: 9px 10px;"
        "  box-shadow: none;"
        "}"
        ".cc-tile:hover {"
        "  background-color: rgba(255, 255, 255, 0.13);"
        "}"
        ".cc-tile-icon {"
        "  min-width: 30px;"
        "  min-height: 30px;"
        "  border-radius: 15px;"
        "  background-color: rgba(255, 255, 255, 0.12);"
        "  color: #ececf1;"
        "}"
        ".cc-tile-icon.active {"
        "  background-color: #0a84ff;"
        "  color: #ffffff;"
        "}"
        ".cc-tile-title {"
        "  font-size: 12.5px;"
        "  font-weight: 700;"
        "  color: #f5f5f7;"
        "}"
        ".cc-tile-sub {"
        "  font-size: 11px;"
        "  color: #9898a3;"
        "}"
        ".cc-title {"
        "  font-size: 12.5px;"
        "  font-weight: 700;"
        "  color: #f5f5f7;"
        "}"
        ".cc-value {"
        "  font-size: 12px;"
        "  font-weight: 600;"
        "  color: #a8a8b3;"
        "}"
        ".cc-media-title {"
        "  font-size: 12.5px;"
        "  font-weight: 600;"
        "  color: #f5f5f7;"
        "}"
        ".cc-media-sub {"
        "  font-size: 11px;"
        "  color: #9898a3;"
        "}"
        ".cc-pill {"
        "  background-color: rgba(255, 255, 255, 0.10);"
        "  color: #f2f2f7;"
        "  border: 1px solid rgba(255, 255, 255, 0.10);"
        "  border-radius: 8px;"
        "  padding: 4px 10px;"
        "  font-size: 12px;"
        "  font-weight: 600;"
        "  box-shadow: none;"
        "}"
        ".cc-pill:hover {"
        "  background-color: rgba(255, 255, 255, 0.18);"
        "}"
        ".cc-pill.active {"
        "  background-color: #0a84ff;"
        "  border-color: #0a84ff;"
        "  color: #ffffff;"
        "}"
        "scale trough {"
        "  min-height: 8px;"
        "  border-radius: 6px;"
        "  background-color: rgba(255, 255, 255, 0.14);"
        "}"
        "scale highlight {"
        "  min-height: 8px;"
        "  border-radius: 6px;"
        "  background-color: #0a84ff;"
        "}"
        "scale slider {"
        "  min-width: 16px;"
        "  min-height: 16px;"
        "  border-radius: 50%;"
        "  background-color: #ffffff;"
        "  box-shadow: 0 1px 4px rgba(0, 0, 0, 0.4);"
        "  margin: -4px 0;"
        "}"
        "progressbar trough {"
        "  min-height: 8px;"
        "  border-radius: 6px;"
        "  background-color: rgba(255, 255, 255, 0.14);"
        "}"
        "progressbar progress {"
        "  min-height: 8px;"
        "  border-radius: 6px;"
        "  background-color: #30d158;"
        "}"
        "progressbar.warn progress {"
        "  background-color: #ffb340;"
        "}"
        "progressbar.crit progress {"
        "  background-color: #ff5f57;"
        "}";

    GtkCssProvider *provider = gtk_css_provider_new();
    gtk_css_provider_load_from_data(provider, css, -1, NULL);
    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(),
        GTK_STYLE_PROVIDER(provider),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
}

static GtkWidget *make_card(void) {
    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_style_context_add_class(gtk_widget_get_style_context(card), "cc-card");
    return card;
}

static GtkWidget *make_conn_tile(const char *title, const char *icon_name, const char *tooltip,
                                 GtkWidget **out_icon_box, GtkWidget **out_icon,
                                 GtkWidget **out_sub) {
    GtkWidget *btn = gtk_button_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(btn), "cc-tile");
    gtk_widget_set_tooltip_text(btn, tooltip);

    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *icon_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(icon_box), "cc-tile-icon");
    gtk_widget_set_valign(icon_box, GTK_ALIGN_CENTER);
    GtkWidget *icon = gtk_image_new_from_icon_name(icon_name, GTK_ICON_SIZE_MENU);
    gtk_box_pack_start(GTK_BOX(icon_box), icon, TRUE, FALSE, 0);

    GtkWidget *text_col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    gtk_widget_set_valign(text_col, GTK_ALIGN_CENTER);
    GtkWidget *title_lbl = gtk_label_new(title);
    gtk_label_set_xalign(GTK_LABEL(title_lbl), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(title_lbl), "cc-tile-title");
    GtkWidget *sub_lbl = gtk_label_new("—");
    gtk_label_set_xalign(GTK_LABEL(sub_lbl), 0.0);
    gtk_label_set_ellipsize(GTK_LABEL(sub_lbl), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(sub_lbl), 12);
    gtk_style_context_add_class(gtk_widget_get_style_context(sub_lbl), "cc-tile-sub");

    gtk_box_pack_start(GTK_BOX(text_col), title_lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(text_col), sub_lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), icon_box, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), text_col, TRUE, TRUE, 0);
    gtk_container_add(GTK_CONTAINER(btn), row);

    *out_icon_box = icon_box;
    *out_icon = icon;
    *out_sub = sub_lbl;
    return btn;
}

int main(int argc, char **argv) {
    char *pid_path = pidfile_path();
    if (toggle_existing_instance(pid_path)) {
        g_free(pid_path);
        return 0;
    }

    gtk_init(&argc, &argv);
    write_pidfile(pid_path);

    g_unix_signal_add(SIGTERM, on_unix_quit, NULL);
    g_unix_signal_add(SIGINT, on_unix_quit, NULL);

    apply_css();

    ControlCenter cc = {0};
    cc.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(cc.window), "Ivy Control Center");
    gtk_widget_set_app_paintable(cc.window, TRUE);
    GdkScreen *screen = gtk_widget_get_screen(cc.window);
    GdkVisual *visual = gdk_screen_get_rgba_visual(screen);
    if (visual) {
        gtk_widget_set_visual(cc.window, visual);
    }

    gtk_layer_init_for_window(GTK_WINDOW(cc.window));
    gtk_layer_set_layer(GTK_WINDOW(cc.window), GTK_LAYER_SHELL_LAYER_OVERLAY);
    gtk_layer_set_namespace(GTK_WINDOW(cc.window), "ivy-control-center");
    gtk_layer_set_keyboard_mode(GTK_WINDOW(cc.window), GTK_LAYER_SHELL_KEYBOARD_MODE_EXCLUSIVE);
    gtk_layer_set_exclusive_zone(GTK_WINDOW(cc.window), -1);
    gtk_layer_set_anchor(GTK_WINDOW(cc.window), GTK_LAYER_SHELL_EDGE_TOP, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(cc.window), GTK_LAYER_SHELL_EDGE_BOTTOM, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(cc.window), GTK_LAYER_SHELL_EDGE_LEFT, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(cc.window), GTK_LAYER_SHELL_EDGE_RIGHT, TRUE);

    GtkWidget *backdrop = gtk_event_box_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(backdrop), "backdrop");
    gtk_container_add(GTK_CONTAINER(cc.window), backdrop);

    cc.panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_size_request(cc.panel, 324, -1);
    gtk_widget_set_halign(cc.panel, GTK_ALIGN_END);
    gtk_widget_set_valign(cc.panel, GTK_ALIGN_START);
    gtk_widget_set_margin_top(cc.panel, 34);
    gtk_widget_set_margin_end(cc.panel, 10);
    gtk_style_context_add_class(gtk_widget_get_style_context(cc.panel), "cc-panel");
    gtk_container_add(GTK_CONTAINER(backdrop), cc.panel);

    /* 0. Conectividade (Wi-Fi e Bluetooth) */
    GtkWidget *conn_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_set_homogeneous(GTK_BOX(conn_row), TRUE);
    cc.wifi_btn = make_conn_tile("Wi-Fi", "network-wireless-offline-symbolic",
                                 "Click to manage Wi-Fi networks",
                                 &cc.wifi_icon_box, &cc.wifi_icon, &cc.wifi_sub);
    cc.bt_btn = make_conn_tile("Bluetooth", "bluetooth-disabled-symbolic",
                               "Click to manage Bluetooth devices",
                               &cc.bt_icon_box, &cc.bt_icon, &cc.bt_sub);
    gtk_box_pack_start(GTK_BOX(conn_row), cc.wifi_btn, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(conn_row), cc.bt_btn, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(cc.panel), conn_row, FALSE, FALSE, 0);

    /* 1. Som */
    GtkWidget *vol_card = make_card();
    GtkWidget *vol_hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *vol_lbl = gtk_label_new("Sound");
    gtk_style_context_add_class(gtk_widget_get_style_context(vol_lbl), "cc-title");
    cc.vol_pct = gtk_label_new("50%");
    gtk_style_context_add_class(gtk_widget_get_style_context(cc.vol_pct), "cc-value");
    cc.mute_btn = gtk_button_new_with_label("Mute");
    gtk_style_context_add_class(gtk_widget_get_style_context(cc.mute_btn), "cc-pill");
    gtk_box_pack_start(GTK_BOX(vol_hdr), vol_lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vol_hdr), cc.vol_pct, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(vol_hdr), cc.mute_btn, FALSE, FALSE, 0);
    cc.vol_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 100, 1);
    gtk_scale_set_draw_value(GTK_SCALE(cc.vol_scale), FALSE);
    gtk_box_pack_start(GTK_BOX(vol_card), vol_hdr, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vol_card), cc.vol_scale, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(cc.panel), vol_card, FALSE, FALSE, 0);

    /* 2. Brilho */
    GtkWidget *bri_card = make_card();
    GtkWidget *bri_hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *bri_lbl = gtk_label_new("Brightness");
    gtk_style_context_add_class(gtk_widget_get_style_context(bri_lbl), "cc-title");
    cc.bri_pct = gtk_label_new("100%");
    gtk_style_context_add_class(gtk_widget_get_style_context(cc.bri_pct), "cc-value");
    gtk_box_pack_start(GTK_BOX(bri_hdr), bri_lbl, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(bri_hdr), cc.bri_pct, FALSE, FALSE, 0);
    cc.bri_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 5, 100, 1);
    gtk_scale_set_draw_value(GTK_SCALE(cc.bri_scale), FALSE);
    gtk_box_pack_start(GTK_BOX(bri_card), bri_hdr, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bri_card), cc.bri_scale, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(cc.panel), bri_card, FALSE, FALSE, 0);

    /* 3. Bateria */
    GtkWidget *bat_card = make_card();
    GtkWidget *bat_hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *bat_lbl = gtk_label_new("Battery");
    gtk_style_context_add_class(gtk_widget_get_style_context(bat_lbl), "cc-title");
    cc.bat_status = gtk_label_new("On Battery");
    gtk_style_context_add_class(gtk_widget_get_style_context(cc.bat_status), "cc-media-sub");
    cc.bat_pct = gtk_label_new("—");
    gtk_style_context_add_class(gtk_widget_get_style_context(cc.bat_pct), "cc-value");
    gtk_box_pack_start(GTK_BOX(bat_hdr), bat_lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bat_hdr), cc.bat_status, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(bat_hdr), cc.bat_pct, FALSE, FALSE, 0);
    cc.bat_bar = gtk_progress_bar_new();
    gtk_box_pack_start(GTK_BOX(bat_card), bat_hdr, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bat_card), cc.bat_bar, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(cc.panel), bat_card, FALSE, FALSE, 0);

    /* 4. Mídia */
    GtkWidget *med_card = make_card();
    cc.media_title = gtk_label_new("No media playing");
    gtk_label_set_xalign(GTK_LABEL(cc.media_title), 0.0);
    gtk_label_set_ellipsize(GTK_LABEL(cc.media_title), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(cc.media_title), "cc-media-title");
    cc.media_status = gtk_label_new("Stopped");
    gtk_label_set_xalign(GTK_LABEL(cc.media_status), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(cc.media_status), "cc-media-sub");
    GtkWidget *med_btns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_set_homogeneous(GTK_BOX(med_btns), TRUE);
    GtkWidget *prev_btn = gtk_button_new_with_label("⏮");
    cc.play_btn = gtk_button_new_with_label("⏯");
    GtkWidget *next_btn = gtk_button_new_with_label("⏭");
    gtk_style_context_add_class(gtk_widget_get_style_context(prev_btn), "cc-pill");
    gtk_style_context_add_class(gtk_widget_get_style_context(cc.play_btn), "cc-pill");
    gtk_style_context_add_class(gtk_widget_get_style_context(next_btn), "cc-pill");
    gtk_box_pack_start(GTK_BOX(med_btns), prev_btn, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(med_btns), cc.play_btn, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(med_btns), next_btn, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(med_card), cc.media_title, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(med_card), cc.media_status, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(med_card), med_btns, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(cc.panel), med_card, FALSE, FALSE, 0);

    /* Status refreshes are deferred to idle callbacks below, after
     * the window is shown, so slow system helpers cannot delay or
     * prevent the panel from appearing. */

    g_signal_connect(cc.window, "destroy", G_CALLBACK(gtk_main_quit), NULL);
    g_signal_connect(cc.window, "key-press-event", G_CALLBACK(on_key_press), &cc);
    g_signal_connect(backdrop, "button-press-event", G_CALLBACK(on_backdrop_button_press), &cc);
    g_signal_connect(cc.wifi_btn, "clicked", G_CALLBACK(on_wifi_clicked), &cc);
    g_signal_connect(cc.bt_btn, "clicked", G_CALLBACK(on_bt_clicked), &cc);
    g_signal_connect(cc.vol_scale, "value-changed", G_CALLBACK(on_vol_changed), &cc);
    g_signal_connect(cc.mute_btn, "clicked", G_CALLBACK(on_mute_clicked), &cc);
    g_signal_connect(cc.bri_scale, "value-changed", G_CALLBACK(on_bri_changed), &cc);
    g_signal_connect(prev_btn, "clicked", G_CALLBACK(on_media_prev), &cc);
    g_signal_connect(cc.play_btn, "clicked", G_CALLBACK(on_media_play), &cc);
    g_signal_connect(next_btn, "clicked", G_CALLBACK(on_media_next), &cc);

    gtk_widget_show_all(cc.window);

    g_idle_add(idle_refresh_wifi, &cc);
    g_idle_add(idle_refresh_bluetooth, &cc);
    g_idle_add(delayed_refresh_volume, &cc);
    g_idle_add(idle_refresh_brightness, &cc);
    g_idle_add(idle_refresh_battery, &cc);
    g_idle_add(delayed_refresh_media, &cc);

    gtk_main();

    unlink(pid_path);
    g_free(pid_path);
    if (cc.launch_after_quit != NULL) {
        char cmd[256];
        snprintf(cmd, sizeof(cmd),
                 "if [ -x \"$HOME/.local/bin/ivy-network-menu\" ]; then "
                 "exec \"$HOME/.local/bin/ivy-network-menu\" %s; "
                 "else exec ivy-network-menu %s; fi",
                 cc.launch_after_quit, cc.launch_after_quit);
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
    }
    return 0;
}
