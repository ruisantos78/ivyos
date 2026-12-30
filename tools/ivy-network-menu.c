/*
 * ivy-network-menu — Menu popover estilo macOS para Wi-Fi e Bluetooth no Ivy.
 * Overlay dropdown escuro translúcido via GTK3 + gtk-layer-shell + GIO/BlueZ/nmcli.
 *
 * Uso:
 *   ivy-network-menu --wifi        (padrão)
 *   ivy-network-menu --bluetooth
 *
 * Compilar:
 *   gcc -O2 -Wall -Wextra tools/ivy-network-menu.c -o target/release/ivy-network-menu \
 *       $(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0 gio-unix-2.0)
 */

#define _GNU_SOURCE

#include <ctype.h>
#include <errno.h>
#include <gdk/gdkkeysyms.h>
#include <gio/gio.h>
#include <glib-unix.h>
#include <gtk-layer-shell.h>
#include <gtk/gtk.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef enum {
    MODE_WIFI = 0,
    MODE_BLUETOOTH = 1,
} MenuMode;

typedef struct {
    char *ssid;
    int signal;
    char *security;
    gboolean active;
    gboolean saved;
} WifiNet;

typedef struct {
    char *path;
    char *address;
    char *name;
    char *alias;
    char *icon;
    gboolean paired;
    gboolean trusted;
    gboolean connected;
    gboolean has_rssi;
    gint16 rssi;
    gboolean has_battery;
    guchar battery_pct;
} BtDevice;

typedef struct {
    MenuMode mode;
    char *pid_path;
    gboolean quitting;
    GCancellable *cancellable;

    GtkWidget *window;
    GtkWidget *backdrop;
    GtkWidget *panel;

    /* Comum */
    GtkWidget *header_icon;
    GtkWidget *header_title;
    GtkWidget *header_action_btn;
    GtkWidget *power_switch;
    GtkWidget *status_label;
    GtkWidget *list_box;
    GtkWidget *scrolled;
    gboolean updating_switch;

    /* Wi-Fi */
    GtkWidget *wifi_active_card;
    GtkWidget *wifi_active_ssid;
    GtkWidget *wifi_active_sub;
    GtkWidget *wifi_pwd_card;
    GtkWidget *wifi_pwd_label;
    GtkWidget *wifi_pwd_entry;
    GtkWidget *wifi_pwd_toggle;
    char *wifi_active_name; /* SSID da rede ativa */
    char *wifi_active_conn; /* Nome do perfil NM ativo (se obtido) */
    char *wifi_pwd_target;
    gboolean wifi_enabled;
    gboolean wifi_scanning;
    guint wifi_load_gen;
    char *wifi_tmp_radio;
    GHashTable *wifi_tmp_saved;
    guint wifi_pending_calls;
    char *wifi_tmp_list;
    char *wifi_tmp_active_conn;
    guint wifi_on_timer;

    /* Bluetooth */
    GDBusConnection *sys_bus;
    guint bt_agent_reg_id;
    gboolean bt_agent_registered;
    char *bt_adapter_path;
    gboolean bt_powered;
    gboolean bt_discovering;
    gboolean bt_we_started_scan;
    guint bt_refresh_timer;
    guint bt_scan_stop_timer;
} NetworkMenu;

/* =========================================================================
 * Utilitários gerais / pidfile / single-instance
 * ========================================================================= */

static char *pidfile_path(void) {
    const char *runtime_dir = g_get_user_runtime_dir();
    if (runtime_dir && *runtime_dir) {
        return g_build_filename(runtime_dir, "ivy-network-menu.pid", NULL);
    }
    return g_strdup_printf("/tmp/ivy-network-menu-%lu.pid", (unsigned long)getuid());
}

static const char *mode_name(MenuMode mode) {
    return mode == MODE_BLUETOOTH ? "bluetooth" : "wifi";
}

static gboolean pid_is_network_menu(pid_t pid) {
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
        /* Linux trunca /proc/<pid>/comm para 15 bytes ("ivy-network-men"). */
        if (strncmp(comm, "ivy-network-men", 15) == 0) {
            ok = TRUE;
        }
    }
    fclose(f);
    return ok;
}

/*
 * Retorna TRUE se havia instância do MESMO modo e ela foi fechada (toggle).
 * Se havia instância de OUTRO modo, sinaliza SIGTERM, aguarda ~50ms, apaga o
 * pidfile e retorna FALSE para que esta instância assuma.
 */
static gboolean handle_existing_instance(const char *pid_path, MenuMode requested) {
    FILE *f = fopen(pid_path, "r");
    if (!f) {
        return FALSE;
    }
    long raw_pid = 0;
    char existing_mode[32] = {0};
    int scanned = fscanf(f, "%ld %31s", &raw_pid, existing_mode);
    fclose(f);

    if (scanned >= 1 && pid_is_network_menu((pid_t)raw_pid)) {
        if (kill((pid_t)raw_pid, SIGTERM) == 0) {
            if (scanned >= 2 && strcmp(existing_mode, mode_name(requested)) == 0) {
                return TRUE;
            }
            usleep(50000);
            unlink(pid_path);
            return FALSE;
        }
    }
    unlink(pid_path);
    return FALSE;
}

static void write_pidfile(const char *pid_path, MenuMode mode) {
    FILE *f = fopen(pid_path, "w");
    if (!f) {
        return;
    }
    fprintf(f, "%ld %s\n", (long)getpid(), mode_name(mode));
    fclose(f);
}

static void set_status(NetworkMenu *app, const char *text, gboolean is_error) {
    if (!app->status_label) {
        return;
    }
    GtkStyleContext *ctx = gtk_widget_get_style_context(app->status_label);
    gtk_style_context_remove_class(ctx, "error");
    if (!text || text[0] == '\0') {
        gtk_label_set_text(GTK_LABEL(app->status_label), "");
        gtk_widget_hide(app->status_label);
        return;
    }
    if (is_error) {
        gtk_style_context_add_class(ctx, "error");
    }
    gtk_label_set_text(GTK_LABEL(app->status_label), text);
    gtk_widget_show(app->status_label);
}

static void clear_container(GtkContainer *container) {
    GList *children = gtk_container_get_children(container);
    for (GList *l = children; l != NULL; l = l->next) {
        gtk_widget_destroy(GTK_WIDGET(l->data));
    }
    g_list_free(children);
}

static GtkWidget *make_empty_label(const char *text) {
    GtkWidget *lbl = gtk_label_new(text);
    gtk_label_set_line_wrap(GTK_LABEL(lbl), TRUE);
    gtk_label_set_justify(GTK_LABEL(lbl), GTK_JUSTIFY_CENTER);
    gtk_widget_set_margin_top(lbl, 16);
    gtk_widget_set_margin_bottom(lbl, 16);
    gtk_widget_set_margin_start(lbl, 8);
    gtk_widget_set_margin_end(lbl, 8);
    gtk_style_context_add_class(gtk_widget_get_style_context(lbl), "net-empty");
    return lbl;
}

static GtkWidget *make_section_label(const char *text) {
    GtkWidget *lbl = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0);
    gtk_widget_set_margin_top(lbl, 6);
    gtk_widget_set_margin_bottom(lbl, 2);
    gtk_widget_set_margin_start(lbl, 4);
    gtk_style_context_add_class(gtk_widget_get_style_context(lbl), "net-section");
    return lbl;
}

static gboolean is_cancelled_error(GError *err) {
    return err && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED);
}

/* =========================================================================
 * Helper GSubprocess (sempre argv[], nunca sh -c)
 * ========================================================================= */

typedef void (*SubprocCallback)(NetworkMenu *app, gboolean ok, const char *stdout_buf,
                                const char *stderr_buf, gpointer user_data);

typedef struct {
    NetworkMenu *app;
    SubprocCallback cb;
    gpointer user_data;
} SubprocCtx;

static void on_subproc_done(GObject *source, GAsyncResult *res, gpointer data) {
    SubprocCtx *ctx = data;
    GSubprocess *proc = G_SUBPROCESS(source);
    char *out = NULL;
    char *err_buf = NULL;
    GError *err = NULL;

    gboolean finished = g_subprocess_communicate_utf8_finish(proc, res, &out, &err_buf, &err);
    gboolean ok = FALSE;
    if (finished && !err) {
        ok = g_subprocess_get_successful(proc);
    }

    if (!ctx->app->quitting && !is_cancelled_error(err) && ctx->cb) {
        const char *msg_err = (err_buf && err_buf[0] != '\0')
                                  ? err_buf
                                  : (err ? err->message : "");
        ctx->cb(ctx->app, ok, out ? out : "", msg_err, ctx->user_data);
    }

    g_clear_error(&err);
    g_free(out);
    g_free(err_buf);
    g_free(ctx);
}

static void run_argv_async(NetworkMenu *app, const char *const *argv,
                           SubprocCallback cb, gpointer user_data) {
    GError *err = NULL;
    GSubprocess *proc = g_subprocess_newv(
        argv,
        G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE,
        &err);
    if (!proc) {
        if (cb && !app->quitting) {
            cb(app, FALSE, "", err ? err->message : "Falha ao executar comando", user_data);
        }
        g_clear_error(&err);
        return;
    }

    SubprocCtx *ctx = g_new0(SubprocCtx, 1);
    ctx->app = app;
    ctx->cb = cb;
    ctx->user_data = user_data;
    g_subprocess_communicate_utf8_async(proc, NULL, app->cancellable, on_subproc_done, ctx);
    g_object_unref(proc);
}

/* =========================================================================
 * Parser terse do nmcli (respeita \: e \\)
 * ========================================================================= */

static GPtrArray *split_nmcli_terse(const char *line) {
    GPtrArray *fields = g_ptr_array_new_with_free_func(g_free);
    GString *cur = g_string_new("");
    for (const char *p = line; *p != '\0'; p++) {
        if (*p == '\\' && p[1] != '\0') {
            p++;
            g_string_append_c(cur, *p);
        } else if (*p == ':') {
            g_ptr_array_add(fields, g_string_free(cur, FALSE));
            cur = g_string_new("");
        } else {
            g_string_append_c(cur, *p);
        }
    }
    g_ptr_array_add(fields, g_string_free(cur, FALSE));
    return fields;
}

/* =========================================================================
 * Wi-Fi Mode (nmcli)
 * ========================================================================= */

static void wifi_net_free(gpointer data) {
    WifiNet *n = data;
    if (!n) {
        return;
    }
    g_free(n->ssid);
    g_free(n->security);
    g_free(n);
}

static const char *wifi_signal_icon_name(int signal) {
    if (signal >= 80) return "network-wireless-signal-excellent-symbolic";
    if (signal >= 60) return "network-wireless-signal-good-symbolic";
    if (signal >= 40) return "network-wireless-signal-ok-symbolic";
    if (signal >= 15) return "network-wireless-signal-weak-symbolic";
    return "network-wireless-signal-none-symbolic";
}

static gboolean wifi_is_open(const char *security) {
    return !security || security[0] == '\0' || strcmp(security, "--") == 0;
}

static gint compare_wifi_nets(gconstpointer a, gconstpointer b) {
    const WifiNet *na = *(const WifiNet *const *)a;
    const WifiNet *nb = *(const WifiNet *const *)b;
    if (na->active != nb->active) {
        return na->active ? -1 : 1;
    }
    if (na->saved != nb->saved) {
        return na->saved ? -1 : 1;
    }
    if (na->signal != nb->signal) {
        return nb->signal - na->signal;
    }
    return g_utf8_collate(na->ssid, nb->ssid);
}

static void wifi_hide_password_card(NetworkMenu *app) {
    g_clear_pointer(&app->wifi_pwd_target, g_free);
    gtk_entry_set_text(GTK_ENTRY(app->wifi_pwd_entry), "");
    gtk_entry_set_visibility(GTK_ENTRY(app->wifi_pwd_entry), FALSE);
    gtk_button_set_label(GTK_BUTTON(app->wifi_pwd_toggle), "Mostrar");
    gtk_widget_hide(app->wifi_pwd_card);
}

static void wifi_show_password_card(NetworkMenu *app, const char *ssid, const char *msg) {
    g_free(app->wifi_pwd_target);
    app->wifi_pwd_target = g_strdup(ssid);

    char *title = g_strdup_printf("Senha para %s", ssid);
    gtk_label_set_text(GTK_LABEL(app->wifi_pwd_label), title);
    g_free(title);

    gtk_entry_set_text(GTK_ENTRY(app->wifi_pwd_entry), "");
    gtk_entry_set_visibility(GTK_ENTRY(app->wifi_pwd_entry), FALSE);
    gtk_button_set_label(GTK_BUTTON(app->wifi_pwd_toggle), "Mostrar");
    gtk_widget_show_all(app->wifi_pwd_card);
    gtk_widget_grab_focus(app->wifi_pwd_entry);

    if (msg && msg[0] != '\0') {
        set_status(app, msg, TRUE);
    }
}

static void wifi_refresh(NetworkMenu *app);

static void on_wifi_action_done(NetworkMenu *app, gboolean ok, const char *out,
                                const char *err_buf, gpointer user_data) {
    (void)out;
    gboolean from_pwd = GPOINTER_TO_INT(user_data) == 1;
    if (ok) {
        set_status(app, NULL, FALSE);
        if (from_pwd) {
            wifi_hide_password_card(app);
        }
        wifi_refresh(app);
        return;
    }

    char *msg = g_strdup(err_buf ? err_buf : "Erro na operação de Wi-Fi");
    g_strstrip(msg);
    if (msg[0] == '\0') {
        g_free(msg);
        msg = g_strdup("Falha ao conectar à rede");
    }
    set_status(app, msg, TRUE);
    g_free(msg);
    wifi_refresh(app);
}

static void on_wifi_saved_connect_done(NetworkMenu *app, gboolean ok, const char *out,
                                       const char *err_buf, gpointer user_data) {
    (void)out;
    char *ssid = user_data;
    if (ok) {
        set_status(app, NULL, FALSE);
        wifi_hide_password_card(app);
        wifi_refresh(app);
        g_free(ssid);
        return;
    }

    char *msg = g_strdup(err_buf ? err_buf : "");
    g_strstrip(msg);
    char *lower = g_ascii_strdown(msg, -1);
    gboolean needs_secret = strstr(lower, "secret") != NULL ||
                            strstr(lower, "password") != NULL ||
                            strstr(lower, "senha") != NULL ||
                            strstr(lower, "segredo") != NULL ||
                            strstr(lower, "802-11-wireless-security") != NULL ||
                            strstr(lower, "no suitable") != NULL;
    g_free(lower);

    if (needs_secret) {
        wifi_show_password_card(app, ssid, "Autenticação necessária — digite a senha.");
    } else {
        set_status(app, msg[0] ? msg : "Não foi possível conectar à rede salva.", TRUE);
    }
    g_free(msg);
    g_free(ssid);
}

static void wifi_connect_open(NetworkMenu *app, const char *ssid) {
    char *msg = g_strdup_printf("Conectando a %s...", ssid);
    set_status(app, msg, FALSE);
    g_free(msg);

    const char *argv[] = {"nmcli", "device", "wifi", "connect", ssid, NULL};
    run_argv_async(app, argv, on_wifi_action_done, GINT_TO_POINTER(0));
}

static void wifi_connect_saved(NetworkMenu *app, const char *ssid) {
    char *msg = g_strdup_printf("Conectando a %s...", ssid);
    set_status(app, msg, FALSE);
    g_free(msg);

    const char *argv[] = {"nmcli", "connection", "up", ssid, NULL};
    run_argv_async(app, argv, on_wifi_saved_connect_done, g_strdup(ssid));
}

static void on_wifi_pwd_submit(GtkWidget *widget, gpointer user_data) {
    (void)widget;
    NetworkMenu *app = user_data;
    if (!app->wifi_pwd_target) {
        return;
    }
    const char *pwd = gtk_entry_get_text(GTK_ENTRY(app->wifi_pwd_entry));
    if (!pwd || pwd[0] == '\0') {
        set_status(app, "Digite a senha da rede.", TRUE);
        return;
    }
    char *msg = g_strdup_printf("Conectando a %s...", app->wifi_pwd_target);
    set_status(app, msg, FALSE);
    g_free(msg);

    const char *argv[] = {
        "nmcli", "device", "wifi", "connect", app->wifi_pwd_target, "password", pwd, NULL
    };
    run_argv_async(app, argv, on_wifi_action_done, GINT_TO_POINTER(1));
}

static void on_wifi_pwd_cancel(GtkButton *btn, gpointer user_data) {
    (void)btn;
    NetworkMenu *app = user_data;
    wifi_hide_password_card(app);
    set_status(app, NULL, FALSE);
}

static void on_wifi_pwd_toggle(GtkButton *btn, gpointer user_data) {
    NetworkMenu *app = user_data;
    gboolean vis = gtk_entry_get_visibility(GTK_ENTRY(app->wifi_pwd_entry));
    gtk_entry_set_visibility(GTK_ENTRY(app->wifi_pwd_entry), !vis);
    gtk_button_set_label(btn, vis ? "Mostrar" : "Ocultar");
}

static void on_wifi_disconnect_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    NetworkMenu *app = user_data;
    const char *target = (app->wifi_active_conn && app->wifi_active_conn[0])
                             ? app->wifi_active_conn
                             : app->wifi_active_name;
    if (!target || target[0] == '\0') {
        return;
    }
    set_status(app, "Desconectando...", FALSE);
    const char *argv[] = {"nmcli", "connection", "down", target, NULL};
    run_argv_async(app, argv, on_wifi_action_done, GINT_TO_POINTER(0));
}

static void on_wifi_forget_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    NetworkMenu *app = user_data;
    const char *target = (app->wifi_active_conn && app->wifi_active_conn[0])
                             ? app->wifi_active_conn
                             : app->wifi_active_name;
    if (!target || target[0] == '\0') {
        return;
    }
    set_status(app, "Removendo rede salva...", FALSE);
    const char *argv[] = {"nmcli", "connection", "delete", "id", target, NULL};
    run_argv_async(app, argv, on_wifi_action_done, GINT_TO_POINTER(0));
}

static void on_wifi_row_clicked(GtkButton *btn, gpointer user_data) {
    NetworkMenu *app = user_data;
    const char *ssid = g_object_get_data(G_OBJECT(btn), "ssid");
    const char *security = g_object_get_data(G_OBJECT(btn), "security");
    gboolean saved = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "saved")) != 0;

    if (!ssid || ssid[0] == '\0') {
        return;
    }
    if (saved) {
        wifi_connect_saved(app, ssid);
    } else if (wifi_is_open(security)) {
        wifi_connect_open(app, ssid);
    } else {
        wifi_show_password_card(app, ssid, NULL);
    }
}

static GtkWidget *make_wifi_row(NetworkMenu *app, WifiNet *net) {
    GtkWidget *btn = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
    gtk_style_context_add_class(gtk_widget_get_style_context(btn), "net-row");
    g_object_set_data_full(G_OBJECT(btn), "ssid", g_strdup(net->ssid), g_free);
    g_object_set_data_full(G_OBJECT(btn), "security", g_strdup(net->security ? net->security : ""), g_free);
    g_object_set_data(G_OBJECT(btn), "saved", GINT_TO_POINTER(net->saved ? 1 : 0));

    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_container_add(GTK_CONTAINER(btn), hbox);

    GtkWidget *sig_icon = gtk_image_new_from_icon_name(
        wifi_signal_icon_name(net->signal), GTK_ICON_SIZE_MENU);
    gtk_style_context_add_class(gtk_widget_get_style_context(sig_icon), "net-icon");
    gtk_box_pack_start(GTK_BOX(hbox), sig_icon, FALSE, FALSE, 0);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    GtkWidget *name_lbl = gtk_label_new(net->ssid);
    gtk_label_set_xalign(GTK_LABEL(name_lbl), 0.0);
    gtk_label_set_ellipsize(GTK_LABEL(name_lbl), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(name_lbl), "net-row-title");

    const char *sub_text = net->saved
                               ? "Salva"
                               : (wifi_is_open(net->security) ? "Aberta" : net->security);
    GtkWidget *sub_lbl = gtk_label_new(sub_text);
    gtk_label_set_xalign(GTK_LABEL(sub_lbl), 0.0);
    gtk_label_set_ellipsize(GTK_LABEL(sub_lbl), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(sub_lbl), "net-row-sub");

    gtk_box_pack_start(GTK_BOX(vbox), name_lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), sub_lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hbox), vbox, TRUE, TRUE, 0);

    if (!wifi_is_open(net->security)) {
        GtkWidget *lock_icon = gtk_image_new_from_icon_name(
            "network-wireless-encrypted-symbolic", GTK_ICON_SIZE_MENU);
        gtk_style_context_add_class(gtk_widget_get_style_context(lock_icon), "net-icon-dim");
        gtk_box_pack_start(GTK_BOX(hbox), lock_icon, FALSE, FALSE, 0);
    }

    char pct_buf[16];
    snprintf(pct_buf, sizeof(pct_buf), "%d%%", net->signal);
    GtkWidget *pct_lbl = gtk_label_new(pct_buf);
    gtk_style_context_add_class(gtk_widget_get_style_context(pct_lbl), "net-pct");
    gtk_box_pack_start(GTK_BOX(hbox), pct_lbl, FALSE, FALSE, 0);

    g_signal_connect(btn, "clicked", G_CALLBACK(on_wifi_row_clicked), app);
    return btn;
}

static void wifi_render_snapshot(NetworkMenu *app) {
    char *radio = app->wifi_tmp_radio ? g_strdup(app->wifi_tmp_radio) : g_strdup("");
    g_strstrip(radio);
    gboolean enabled = (g_ascii_strcasecmp(radio, "enabled") == 0);
    g_free(radio);

    app->wifi_enabled = enabled;
    app->updating_switch = TRUE;
    gtk_switch_set_active(GTK_SWITCH(app->power_switch), enabled);
    gtk_widget_set_sensitive(app->header_action_btn, enabled);
    app->updating_switch = FALSE;

    clear_container(GTK_CONTAINER(app->list_box));
    g_clear_pointer(&app->wifi_active_name, g_free);
    g_clear_pointer(&app->wifi_active_conn, g_free);

    if (!enabled) {
        gtk_widget_hide(app->wifi_active_card);
        wifi_hide_password_card(app);
        gtk_box_pack_start(GTK_BOX(app->list_box),
                           make_empty_label("Wi-Fi desativado"), FALSE, FALSE, 0);
        gtk_widget_show_all(app->list_box);
        return;
    }

    /* Descobre nome da conexão ativa de Wi-Fi se houver */
    if (app->wifi_tmp_active_conn && app->wifi_tmp_active_conn[0] != '\0') {
        char **alines = g_strsplit(app->wifi_tmp_active_conn, "\n", -1);
        for (int i = 0; alines[i] != NULL; i++) {
            if (alines[i][0] == '\0') continue;
            GPtrArray *f = split_nmcli_terse(alines[i]);
            if (f->len >= 2) {
                const char *cname = g_ptr_array_index(f, 0);
                const char *ctype = g_ptr_array_index(f, 1);
                if (strcmp(ctype, "802-11-wireless") == 0 && cname[0] != '\0') {
                    app->wifi_active_conn = g_strdup(cname);
                    g_ptr_array_unref(f);
                    break;
                }
            }
            g_ptr_array_unref(f);
        }
        g_strfreev(alines);
    }

    /* Deduplica redes por SSID */
    GHashTable *by_ssid = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, wifi_net_free);
    if (app->wifi_tmp_list && app->wifi_tmp_list[0] != '\0') {
        char **lines = g_strsplit(app->wifi_tmp_list, "\n", -1);
        for (int i = 0; lines[i] != NULL; i++) {
            if (lines[i][0] == '\0') continue;
            GPtrArray *f = split_nmcli_terse(lines[i]);
            if (f->len >= 4) {
                const char *in_use = g_ptr_array_index(f, 0);
                const char *ssid = g_ptr_array_index(f, 1);
                const char *sig_s = g_ptr_array_index(f, 2);
                const char *sec = g_ptr_array_index(f, 3);
                if (ssid[0] != '\0') {
                    gboolean active = (strcmp(in_use, "*") == 0);
                    int sig = atoi(sig_s);
                    if (sig < 0) sig = 0;
                    if (sig > 100) sig = 100;

                    WifiNet *existing = g_hash_table_lookup(by_ssid, ssid);
                    if (!existing) {
                        WifiNet *n = g_new0(WifiNet, 1);
                        n->ssid = g_strdup(ssid);
                        n->signal = sig;
                        n->security = g_strdup(sec);
                        n->active = active;
                        n->saved = app->wifi_tmp_saved &&
                                   g_hash_table_contains(app->wifi_tmp_saved, ssid);
                        g_hash_table_insert(by_ssid, n->ssid, n);
                    } else if ((active && !existing->active) ||
                               (active == existing->active && sig > existing->signal)) {
                        existing->active = active;
                        existing->signal = sig;
                        g_free(existing->security);
                        existing->security = g_strdup(sec);
                    }
                }
            }
            g_ptr_array_unref(f);
        }
        g_strfreev(lines);
    }

    GPtrArray *nets = g_ptr_array_new();
    GHashTableIter iter;
    gpointer k, v;
    WifiNet *active_net = NULL;
    g_hash_table_iter_init(&iter, by_ssid);
    while (g_hash_table_iter_next(&iter, &k, &v)) {
        WifiNet *n = v;
        if (n->active) {
            active_net = n;
        } else {
            g_ptr_array_add(nets, n);
        }
    }
    g_ptr_array_sort(nets, compare_wifi_nets);

    if (active_net) {
        app->wifi_active_name = g_strdup(active_net->ssid);
        gtk_label_set_text(GTK_LABEL(app->wifi_active_ssid), active_net->ssid);
        char sub[64];
        if (wifi_is_open(active_net->security)) {
            snprintf(sub, sizeof(sub), "Conectada • %d%% • Aberta", active_net->signal);
        } else {
            snprintf(sub, sizeof(sub), "Conectada • %d%% • %s", active_net->signal, active_net->security);
        }
        gtk_label_set_text(GTK_LABEL(app->wifi_active_sub), sub);
        gtk_widget_show_all(app->wifi_active_card);
    } else {
        gtk_widget_hide(app->wifi_active_card);
    }

    if (nets->len == 0) {
        gtk_box_pack_start(
            GTK_BOX(app->list_box),
            make_empty_label(active_net ? "Nenhuma outra rede disponível"
                                        : (app->wifi_scanning ? "Procurando redes..."
                                                              : "Nenhuma rede encontrada")),
            FALSE, FALSE, 0);
    } else {
        gtk_box_pack_start(GTK_BOX(app->list_box),
                           make_section_label("Redes disponíveis"), FALSE, FALSE, 0);
        for (guint i = 0; i < nets->len; i++) {
            WifiNet *n = g_ptr_array_index(nets, i);
            gtk_box_pack_start(GTK_BOX(app->list_box), make_wifi_row(app, n), FALSE, FALSE, 0);
        }
    }

    gtk_widget_show_all(app->list_box);
    g_ptr_array_unref(nets);
    g_hash_table_destroy(by_ssid);
}

static void wifi_maybe_finish_load(NetworkMenu *app, guint gen) {
    if (gen != app->wifi_load_gen) {
        return;
    }
    if (app->wifi_pending_calls > 0) {
        app->wifi_pending_calls--;
    }
    if (app->wifi_pending_calls == 0) {
        wifi_render_snapshot(app);
    }
}

static void on_wifi_radio_cb(NetworkMenu *app, gboolean ok, const char *out,
                             const char *err_buf, gpointer user_data) {
    (void)err_buf;
    guint gen = GPOINTER_TO_UINT(user_data);
    if (gen != app->wifi_load_gen) return;
    g_free(app->wifi_tmp_radio);
    app->wifi_tmp_radio = g_strdup(ok ? out : "disabled");
    wifi_maybe_finish_load(app, gen);
}

static void on_wifi_saved_cb(NetworkMenu *app, gboolean ok, const char *out,
                             const char *err_buf, gpointer user_data) {
    (void)err_buf;
    guint gen = GPOINTER_TO_UINT(user_data);
    if (gen != app->wifi_load_gen) return;
    if (app->wifi_tmp_saved) {
        g_hash_table_destroy(app->wifi_tmp_saved);
    }
    app->wifi_tmp_saved = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    if (ok && out) {
        char **lines = g_strsplit(out, "\n", -1);
        for (int i = 0; lines[i] != NULL; i++) {
            if (lines[i][0] == '\0') continue;
            GPtrArray *f = split_nmcli_terse(lines[i]);
            if (f->len >= 2) {
                const char *name = g_ptr_array_index(f, 0);
                const char *type = g_ptr_array_index(f, 1);
                if (strcmp(type, "802-11-wireless") == 0 && name[0] != '\0') {
                    g_hash_table_add(app->wifi_tmp_saved, g_strdup(name));
                }
            }
            g_ptr_array_unref(f);
        }
        g_strfreev(lines);
    }
    wifi_maybe_finish_load(app, gen);
}

static void on_wifi_active_conn_cb(NetworkMenu *app, gboolean ok, const char *out,
                                   const char *err_buf, gpointer user_data) {
    (void)err_buf;
    guint gen = GPOINTER_TO_UINT(user_data);
    if (gen != app->wifi_load_gen) return;
    g_free(app->wifi_tmp_active_conn);
    app->wifi_tmp_active_conn = g_strdup(ok ? out : "");
    wifi_maybe_finish_load(app, gen);
}

static void on_wifi_list_cb(NetworkMenu *app, gboolean ok, const char *out,
                            const char *err_buf, gpointer user_data) {
    (void)err_buf;
    guint gen = GPOINTER_TO_UINT(user_data);
    if (gen != app->wifi_load_gen) return;
    g_free(app->wifi_tmp_list);
    app->wifi_tmp_list = g_strdup(ok ? out : "");
    wifi_maybe_finish_load(app, gen);
}

static void wifi_refresh(NetworkMenu *app) {
    app->wifi_load_gen++;
    guint gen = app->wifi_load_gen;
    app->wifi_pending_calls = 4;

    const char *argv_radio[] = {"nmcli", "-t", "-f", "WIFI", "g", NULL};
    const char *argv_saved[] = {"nmcli", "-t", "-f", "NAME,TYPE", "connection", "show", NULL};
    const char *argv_active[] = {"nmcli", "-t", "-f", "NAME,TYPE", "connection", "show", "--active", NULL};
    const char *argv_list[] = {
        "nmcli", "-t", "-f", "IN-USE,SSID,SIGNAL,SECURITY",
        "device", "wifi", "list", "--rescan", "no", NULL
    };

    run_argv_async(app, argv_radio, on_wifi_radio_cb, GUINT_TO_POINTER(gen));
    run_argv_async(app, argv_saved, on_wifi_saved_cb, GUINT_TO_POINTER(gen));
    run_argv_async(app, argv_active, on_wifi_active_conn_cb, GUINT_TO_POINTER(gen));
    run_argv_async(app, argv_list, on_wifi_list_cb, GUINT_TO_POINTER(gen));
}

static void on_wifi_rescan_done(NetworkMenu *app, gboolean ok, const char *out,
                                const char *err_buf, gpointer user_data) {
    (void)out;
    (void)user_data;
    app->wifi_scanning = FALSE;
    gtk_widget_set_sensitive(app->header_action_btn, app->wifi_enabled);
    if (!ok && err_buf && err_buf[0] != '\0') {
        /* Ignora mensagens benignas se o rádio foi desligado durante o scan */
        if (app->wifi_enabled) {
            char *msg = g_strdup(err_buf);
            g_strstrip(msg);
            set_status(app, msg, TRUE);
            g_free(msg);
        }
    } else if (!app->wifi_pwd_target) {
        set_status(app, NULL, FALSE);
    }
    wifi_refresh(app);
}

static void wifi_trigger_rescan(NetworkMenu *app, gboolean show_msg) {
    if (app->wifi_scanning) {
        return;
    }
    app->wifi_scanning = TRUE;
    if (show_msg) {
        set_status(app, "Escaneando redes...", FALSE);
    }
    const char *argv[] = {"nmcli", "device", "wifi", "rescan", NULL};
    run_argv_async(app, argv, on_wifi_rescan_done, NULL);
}

static gboolean on_wifi_power_on_delayed(gpointer user_data) {
    NetworkMenu *app = user_data;
    app->wifi_on_timer = 0;
    if (app->quitting) return G_SOURCE_REMOVE;
    wifi_refresh(app);
    wifi_trigger_rescan(app, TRUE);
    return G_SOURCE_REMOVE;
}

static void on_wifi_radio_toggle_done(NetworkMenu *app, gboolean ok, const char *out,
                                      const char *err_buf, gpointer user_data) {
    (void)out;
    gboolean want_on = GPOINTER_TO_INT(user_data) != 0;
    if (!ok) {
        char *msg = g_strdup(err_buf ? err_buf : "Falha ao alterar estado do Wi-Fi");
        g_strstrip(msg);
        set_status(app, msg, TRUE);
        g_free(msg);
        wifi_refresh(app);
        return;
    }
    if (want_on) {
        if (app->wifi_on_timer) {
            g_source_remove(app->wifi_on_timer);
        }
        set_status(app, "Ativando Wi-Fi...", FALSE);
        app->wifi_on_timer = g_timeout_add(800, on_wifi_power_on_delayed, app);
    } else {
        set_status(app, NULL, FALSE);
        wifi_refresh(app);
    }
}

/* =========================================================================
 * Bluetooth Mode (org.bluez via GDBusConnection)
 * ========================================================================= */

static const char *bt_agent_xml =
    "<node>"
    "  <interface name='org.bluez.Agent1'>"
    "    <method name='Release'/>"
    "    <method name='RequestConfirmation'>"
    "      <arg type='o' name='device' direction='in'/>"
    "      <arg type='u' name='passkey' direction='in'/>"
    "    </method>"
    "    <method name='RequestAuthorization'>"
    "      <arg type='o' name='device' direction='in'/>"
    "    </method>"
    "    <method name='AuthorizeService'>"
    "      <arg type='o' name='device' direction='in'/>"
    "      <arg type='s' name='uuid' direction='in'/>"
    "    </method>"
    "    <method name='Cancel'/>"
    "  </interface>"
    "</node>";

static void bt_agent_method_call(GDBusConnection *conn, const gchar *sender,
                                 const gchar *object_path, const gchar *interface_name,
                                 const gchar *method_name, GVariant *parameters,
                                 GDBusMethodInvocation *invocation, gpointer user_data) {
    (void)conn;
    (void)sender;
    (void)object_path;
    (void)interface_name;
    (void)parameters;
    (void)user_data;

    if (strcmp(method_name, "RequestConfirmation") == 0 ||
        strcmp(method_name, "RequestAuthorization") == 0 ||
        strcmp(method_name, "AuthorizeService") == 0 ||
        strcmp(method_name, "Release") == 0 ||
        strcmp(method_name, "Cancel") == 0) {
        g_dbus_method_invocation_return_value(invocation, NULL);
        return;
    }
    g_dbus_method_invocation_return_error(
        invocation, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD,
        "Método desconhecido: %s", method_name);
}

static const GDBusInterfaceVTable bt_agent_vtable = {
    .method_call = bt_agent_method_call,
    .get_property = NULL,
    .set_property = NULL,
};

static void bt_register_agent(NetworkMenu *app) {
    if (!app->sys_bus) return;
    GError *err = NULL;
    GDBusNodeInfo *intro = g_dbus_node_info_new_for_xml(bt_agent_xml, &err);
    if (!intro) {
        g_warning("Bluetooth agent XML inválido: %s", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    app->bt_agent_reg_id = g_dbus_connection_register_object(
        app->sys_bus, "/org/ivy/BluetoothAgent", intro->interfaces[0],
        &bt_agent_vtable, app, NULL, &err);
    g_dbus_node_info_unref(intro);
    if (app->bt_agent_reg_id == 0) {
        g_warning("Falha ao registrar objeto Agent1: %s", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }

    GVariant *res = g_dbus_connection_call_sync(
        app->sys_bus,
        "org.bluez",
        "/org/bluez",
        "org.bluez.AgentManager1",
        "RegisterAgent",
        g_variant_new("(os)", "/org/ivy/BluetoothAgent", "DisplayYesNo"),
        NULL,
        G_DBUS_CALL_FLAGS_NONE,
        2000,
        NULL,
        &err);
    if (res) {
        g_variant_unref(res);
        app->bt_agent_registered = TRUE;
    } else {
        g_warning("Falha ao registrar Agent1 no BlueZ: %s", err ? err->message : "?");
        g_clear_error(&err);
    }
}

static void bt_unregister_agent(NetworkMenu *app) {
    if (!app->sys_bus) return;
    if (app->bt_agent_registered) {
        GVariant *res = g_dbus_connection_call_sync(
            app->sys_bus,
            "org.bluez",
            "/org/bluez",
            "org.bluez.AgentManager1",
            "UnregisterAgent",
            g_variant_new("(o)", "/org/ivy/BluetoothAgent"),
            NULL,
            G_DBUS_CALL_FLAGS_NONE,
            1000,
            NULL,
            NULL);
        if (res) g_variant_unref(res);
        app->bt_agent_registered = FALSE;
    }
    if (app->bt_agent_reg_id != 0) {
        g_dbus_connection_unregister_object(app->sys_bus, app->bt_agent_reg_id);
        app->bt_agent_reg_id = 0;
    }
}

static void bt_device_free(gpointer data) {
    BtDevice *d = data;
    if (!d) return;
    g_free(d->path);
    g_free(d->address);
    g_free(d->name);
    g_free(d->alias);
    g_free(d->icon);
    g_free(d);
}

static gboolean looks_like_mac(const char *s) {
    if (!s || strlen(s) != 17) return FALSE;
    for (int i = 0; i < 17; i++) {
        if ((i + 1) % 3 == 0) {
            if (s[i] != ':' && s[i] != '-') return FALSE;
        } else {
            if (!isxdigit((unsigned char)s[i])) return FALSE;
        }
    }
    return TRUE;
}

static const char *bt_icon_name(GtkIconTheme *theme, const char *bluez_icon) {
    if (bluez_icon && bluez_icon[0] != '\0') {
        char *sym = g_strdup_printf("%s-symbolic", bluez_icon);
        if (gtk_icon_theme_has_icon(theme, sym)) {
            const char *interned = g_intern_string(sym);
            g_free(sym);
            return interned;
        }
        g_free(sym);
        if (gtk_icon_theme_has_icon(theme, bluez_icon)) {
            return g_intern_string(bluez_icon);
        }
    }
    return "bluetooth-active-symbolic";
}

static gint compare_bt_devices(gconstpointer a, gconstpointer b) {
    const BtDevice *da = *(const BtDevice *const *)a;
    const BtDevice *db = *(const BtDevice *const *)b;
    if (da->connected != db->connected) return da->connected ? -1 : 1;
    if (da->paired != db->paired) return da->paired ? -1 : 1;
    if (da->has_rssi != db->has_rssi) return da->has_rssi ? -1 : 1;
    if (da->has_rssi && db->has_rssi && da->rssi != db->rssi) {
        return db->rssi - da->rssi;
    }
    const char *na = (da->alias && da->alias[0]) ? da->alias : (da->name ? da->name : da->address);
    const char *nb = (db->alias && db->alias[0]) ? db->alias : (db->name ? db->name : db->address);
    return g_utf8_collate(na ? na : "", nb ? nb : "");
}

static void bt_refresh(NetworkMenu *app);

static void bt_stop_scan_timers(NetworkMenu *app) {
    if (app->bt_refresh_timer) {
        g_source_remove(app->bt_refresh_timer);
        app->bt_refresh_timer = 0;
    }
    if (app->bt_scan_stop_timer) {
        g_source_remove(app->bt_scan_stop_timer);
        app->bt_scan_stop_timer = 0;
    }
}

static void on_bt_stop_discovery_done(GObject *source, GAsyncResult *res, gpointer data) {
    NetworkMenu *app = data;
    GError *err = NULL;
    GVariant *v = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
    if (v) g_variant_unref(v);
    g_clear_error(&err);
    if (!app->quitting) {
        app->bt_we_started_scan = FALSE;
        bt_refresh(app);
    }
}

static void bt_stop_discovery(NetworkMenu *app, gboolean sync_mode) {
    bt_stop_scan_timers(app);
    if (!app->sys_bus || !app->bt_adapter_path || !app->bt_we_started_scan) {
        return;
    }
    if (sync_mode) {
        GVariant *v = g_dbus_connection_call_sync(
            app->sys_bus, "org.bluez", app->bt_adapter_path,
            "org.bluez.Adapter1", "StopDiscovery", NULL, NULL,
            G_DBUS_CALL_FLAGS_NONE, 1000, NULL, NULL);
        if (v) g_variant_unref(v);
        app->bt_we_started_scan = FALSE;
    } else {
        g_dbus_connection_call(
            app->sys_bus, "org.bluez", app->bt_adapter_path,
            "org.bluez.Adapter1", "StopDiscovery", NULL, NULL,
            G_DBUS_CALL_FLAGS_NONE, 3000, app->cancellable,
            on_bt_stop_discovery_done, app);
    }
}

static gboolean on_bt_periodic_refresh(gpointer user_data) {
    NetworkMenu *app = user_data;
    if (app->quitting) {
        app->bt_refresh_timer = 0;
        return G_SOURCE_REMOVE;
    }
    bt_refresh(app);
    return G_SOURCE_CONTINUE;
}

static gboolean on_bt_scan_timeout(gpointer user_data) {
    NetworkMenu *app = user_data;
    app->bt_scan_stop_timer = 0;
    if (!app->quitting) {
        bt_stop_discovery(app, FALSE);
        set_status(app, NULL, FALSE);
    }
    return G_SOURCE_REMOVE;
}

static void on_bt_start_discovery_done(GObject *source, GAsyncResult *res, gpointer data) {
    NetworkMenu *app = data;
    GError *err = NULL;
    GVariant *v = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
    if (v) g_variant_unref(v);
    if (app->quitting || is_cancelled_error(err)) {
        g_clear_error(&err);
        return;
    }
    if (err) {
        set_status(app, err->message, TRUE);
        g_clear_error(&err);
        app->bt_we_started_scan = FALSE;
        bt_stop_scan_timers(app);
    } else {
        app->bt_we_started_scan = TRUE;
        set_status(app, "Procurando dispositivos próximos...", FALSE);
        bt_stop_scan_timers(app);
        app->bt_refresh_timer = g_timeout_add(1500, on_bt_periodic_refresh, app);
        app->bt_scan_stop_timer = g_timeout_add(20000, on_bt_scan_timeout, app);
    }
    bt_refresh(app);
}

static void bt_start_discovery(NetworkMenu *app) {
    if (!app->sys_bus || !app->bt_adapter_path || !app->bt_powered) {
        return;
    }
    set_status(app, "Iniciando busca...", FALSE);
    g_dbus_connection_call(
        app->sys_bus, "org.bluez", app->bt_adapter_path,
        "org.bluez.Adapter1", "StartDiscovery", NULL, NULL,
        G_DBUS_CALL_FLAGS_NONE, 4000, app->cancellable,
        on_bt_start_discovery_done, app);
}

typedef struct {
    NetworkMenu *app;
    char *path;
    char *label;
} BtDevAction;

static void bt_dev_action_free(BtDevAction *a) {
    if (!a) return;
    g_free(a->path);
    g_free(a->label);
    g_free(a);
}

static void on_bt_simple_call_done(GObject *source, GAsyncResult *res, gpointer data) {
    BtDevAction *act = data;
    GError *err = NULL;
    GVariant *v = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
    if (v) g_variant_unref(v);
    if (!act->app->quitting && !is_cancelled_error(err)) {
        if (err) {
            set_status(act->app, err->message, TRUE);
        } else {
            set_status(act->app, NULL, FALSE);
        }
        bt_refresh(act->app);
    }
    g_clear_error(&err);
    bt_dev_action_free(act);
}

static void on_bt_pair_done(GObject *source, GAsyncResult *res, gpointer data) {
    BtDevAction *act = data;
    GError *err = NULL;
    GVariant *v = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
    if (v) g_variant_unref(v);
    if (act->app->quitting || is_cancelled_error(err)) {
        g_clear_error(&err);
        bt_dev_action_free(act);
        return;
    }

    if (err && strstr(err->message, "AlreadyExists") == NULL) {
        set_status(act->app, err->message, TRUE);
        g_clear_error(&err);
        bt_dev_action_free(act);
        return;
    }
    g_clear_error(&err);

    char *msg = g_strdup_printf("Conectando a %s...", act->label);
    set_status(act->app, msg, FALSE);
    g_free(msg);

    g_dbus_connection_call(
        act->app->sys_bus, "org.bluez", act->path,
        "org.bluez.Device1", "Connect", NULL, NULL,
        G_DBUS_CALL_FLAGS_NONE, 15000, act->app->cancellable,
        on_bt_simple_call_done, act);
}

static void on_bt_connect_clicked(GtkButton *btn, gpointer user_data) {
    NetworkMenu *app = user_data;
    const char *path = g_object_get_data(G_OBJECT(btn), "dev-path");
    const char *label = g_object_get_data(G_OBJECT(btn), "dev-label");
    gboolean connected = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "dev-connected")) != 0;
    gboolean paired = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "dev-paired")) != 0;
    if (!app->sys_bus || !path) return;

    BtDevAction *act = g_new0(BtDevAction, 1);
    act->app = app;
    act->path = g_strdup(path);
    act->label = g_strdup(label ? label : "dispositivo");

    if (connected) {
        char *msg = g_strdup_printf("Desconectando %s...", act->label);
        set_status(app, msg, FALSE);
        g_free(msg);
        g_dbus_connection_call(
            app->sys_bus, "org.bluez", path,
            "org.bluez.Device1", "Disconnect", NULL, NULL,
            G_DBUS_CALL_FLAGS_NONE, 10000, app->cancellable,
            on_bt_simple_call_done, act);
    } else if (paired) {
        char *msg = g_strdup_printf("Conectando a %s...", act->label);
        set_status(app, msg, FALSE);
        g_free(msg);
        g_dbus_connection_call(
            app->sys_bus, "org.bluez", path,
            "org.bluez.Device1", "Connect", NULL, NULL,
            G_DBUS_CALL_FLAGS_NONE, 15000, app->cancellable,
            on_bt_simple_call_done, act);
    } else {
        char *msg = g_strdup_printf("Pareando com %s...", act->label);
        set_status(app, msg, FALSE);
        g_free(msg);
        /* Marca Trusted = true (best-effort assíncrono) */
        g_dbus_connection_call(
            app->sys_bus, "org.bluez", path,
            "org.freedesktop.DBus.Properties", "Set",
            g_variant_new("(ssv)", "org.bluez.Device1", "Trusted",
                          g_variant_new_boolean(TRUE)),
            NULL, G_DBUS_CALL_FLAGS_NONE, 5000, app->cancellable, NULL, NULL);
        g_dbus_connection_call(
            app->sys_bus, "org.bluez", path,
            "org.bluez.Device1", "Pair", NULL, NULL,
            G_DBUS_CALL_FLAGS_NONE, 20000, app->cancellable,
            on_bt_pair_done, act);
    }
}

static void on_bt_remove_clicked(GtkButton *btn, gpointer user_data) {
    NetworkMenu *app = user_data;
    const char *path = g_object_get_data(G_OBJECT(btn), "dev-path");
    const char *label = g_object_get_data(G_OBJECT(btn), "dev-label");
    if (!app->sys_bus || !app->bt_adapter_path || !path) return;

    BtDevAction *act = g_new0(BtDevAction, 1);
    act->app = app;
    act->path = g_strdup(path);
    act->label = g_strdup(label ? label : "dispositivo");

    set_status(app, "Removendo dispositivo...", FALSE);
    g_dbus_connection_call(
        app->sys_bus, "org.bluez", app->bt_adapter_path,
        "org.bluez.Adapter1", "RemoveDevice",
        g_variant_new("(o)", path),
        NULL, G_DBUS_CALL_FLAGS_NONE, 8000, app->cancellable,
        on_bt_simple_call_done, act);
}

static GtkWidget *make_bt_row(NetworkMenu *app, GtkIconTheme *theme, BtDevice *dev) {
    const char *title = (dev->alias && dev->alias[0])
                            ? dev->alias
                            : ((dev->name && dev->name[0]) ? dev->name : dev->address);
    if (!title) title = "Dispositivo";

    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_style_context_add_class(gtk_widget_get_style_context(row), "net-row-box");

    GtkWidget *icon = gtk_image_new_from_icon_name(
        bt_icon_name(theme, dev->icon), GTK_ICON_SIZE_MENU);
    gtk_style_context_add_class(
        gtk_widget_get_style_context(icon),
        dev->connected ? "net-icon-accent" : "net-icon");
    gtk_box_pack_start(GTK_BOX(row), icon, FALSE, FALSE, 0);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    GtkWidget *name_lbl = gtk_label_new(title);
    gtk_label_set_xalign(GTK_LABEL(name_lbl), 0.0);
    gtk_label_set_ellipsize(GTK_LABEL(name_lbl), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(name_lbl), "net-row-title");

    char sub[80];
    if (dev->connected) {
        if (dev->has_battery) {
            snprintf(sub, sizeof(sub), "Conectado • %u%%", (unsigned)dev->battery_pct);
        } else {
            snprintf(sub, sizeof(sub), "Conectado");
        }
    } else if (dev->paired) {
        snprintf(sub, sizeof(sub), "Pareado");
    } else {
        snprintf(sub, sizeof(sub), "%s", dev->address ? dev->address : "Disponível");
    }
    GtkWidget *sub_lbl = gtk_label_new(sub);
    gtk_label_set_xalign(GTK_LABEL(sub_lbl), 0.0);
    gtk_label_set_ellipsize(GTK_LABEL(sub_lbl), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(sub_lbl), "net-row-sub");

    gtk_box_pack_start(GTK_BOX(vbox), name_lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), sub_lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), vbox, TRUE, TRUE, 0);

    GtkWidget *action_btn = gtk_button_new_with_label(dev->connected ? "Desconectar" : "Conectar");
    gtk_style_context_add_class(gtk_widget_get_style_context(action_btn), "net-pill");
    if (dev->connected) {
        gtk_style_context_add_class(gtk_widget_get_style_context(action_btn), "accent");
    }
    g_object_set_data_full(G_OBJECT(action_btn), "dev-path", g_strdup(dev->path), g_free);
    g_object_set_data_full(G_OBJECT(action_btn), "dev-label", g_strdup(title), g_free);
    g_object_set_data(G_OBJECT(action_btn), "dev-connected", GINT_TO_POINTER(dev->connected ? 1 : 0));
    g_object_set_data(G_OBJECT(action_btn), "dev-paired", GINT_TO_POINTER(dev->paired ? 1 : 0));
    g_signal_connect(action_btn, "clicked", G_CALLBACK(on_bt_connect_clicked), app);
    gtk_box_pack_start(GTK_BOX(row), action_btn, FALSE, FALSE, 0);

    if (dev->paired) {
        GtkWidget *rm_btn = gtk_button_new_with_label("×");
        gtk_widget_set_tooltip_text(rm_btn, "Esquecer dispositivo");
        gtk_style_context_add_class(gtk_widget_get_style_context(rm_btn), "net-pill");
        gtk_style_context_add_class(gtk_widget_get_style_context(rm_btn), "danger");
        g_object_set_data_full(G_OBJECT(rm_btn), "dev-path", g_strdup(dev->path), g_free);
        g_object_set_data_full(G_OBJECT(rm_btn), "dev-label", g_strdup(title), g_free);
        g_signal_connect(rm_btn, "clicked", G_CALLBACK(on_bt_remove_clicked), app);
        gtk_box_pack_start(GTK_BOX(row), rm_btn, FALSE, FALSE, 0);
    }

    return row;
}

static void on_bt_objects_cb(GObject *source, GAsyncResult *res, gpointer data) {
    NetworkMenu *app = data;
    GError *err = NULL;
    GVariant *result = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
    if (app->quitting || is_cancelled_error(err)) {
        if (result) g_variant_unref(result);
        g_clear_error(&err);
        return;
    }

    clear_container(GTK_CONTAINER(app->list_box));

    if (!result) {
        set_status(app, err ? err->message : "Erro ao consultar BlueZ", TRUE);
        g_clear_error(&err);
        gtk_box_pack_start(GTK_BOX(app->list_box),
                           make_empty_label("Serviço Bluetooth indisponível"), FALSE, FALSE, 0);
        gtk_widget_show_all(app->list_box);
        return;
    }

    GVariant *objects = g_variant_get_child_value(result, 0);
    g_clear_pointer(&app->bt_adapter_path, g_free);
    app->bt_powered = FALSE;
    app->bt_discovering = FALSE;

    GPtrArray *devices = g_ptr_array_new_with_free_func(bt_device_free);
    GVariantIter obj_iter;
    const gchar *obj_path = NULL;
    GVariant *ifaces = NULL;
    g_variant_iter_init(&obj_iter, objects);
    while (g_variant_iter_next(&obj_iter, "{&o@a{sa{sv}}}", &obj_path, &ifaces)) {
        GVariant *adapter_props = g_variant_lookup_value(
            ifaces, "org.bluez.Adapter1", G_VARIANT_TYPE("a{sv}"));
        if (adapter_props) {
            if (!app->bt_adapter_path) {
                app->bt_adapter_path = g_strdup(obj_path);
                gboolean pwr = FALSE, disc = FALSE;
                g_variant_lookup(adapter_props, "Powered", "b", &pwr);
                g_variant_lookup(adapter_props, "Discovering", "b", &disc);
                app->bt_powered = pwr;
                app->bt_discovering = disc;
            }
            g_variant_unref(adapter_props);
        }

        GVariant *dev_props = g_variant_lookup_value(
            ifaces, "org.bluez.Device1", G_VARIANT_TYPE("a{sv}"));
        if (dev_props) {
            BtDevice *d = g_new0(BtDevice, 1);
            d->path = g_strdup(obj_path);
            g_variant_lookup(dev_props, "Address", "s", &d->address);
            g_variant_lookup(dev_props, "Name", "s", &d->name);
            g_variant_lookup(dev_props, "Alias", "s", &d->alias);
            g_variant_lookup(dev_props, "Icon", "s", &d->icon);
            g_variant_lookup(dev_props, "Paired", "b", &d->paired);
            g_variant_lookup(dev_props, "Trusted", "b", &d->trusted);
            g_variant_lookup(dev_props, "Connected", "b", &d->connected);
            if (g_variant_lookup(dev_props, "RSSI", "n", &d->rssi)) {
                d->has_rssi = TRUE;
            }
            g_variant_unref(dev_props);

            GVariant *bat_props = g_variant_lookup_value(
                ifaces, "org.bluez.Battery1", G_VARIANT_TYPE("a{sv}"));
            if (bat_props) {
                if (g_variant_lookup(bat_props, "Percentage", "y", &d->battery_pct)) {
                    d->has_battery = TRUE;
                }
                g_variant_unref(bat_props);
            }

            /* Filtra ruído BLE sem nome quando não pareado/conectado */
            gboolean keep = d->connected || d->paired ||
                            (d->name && d->name[0] != '\0') ||
                            (d->alias && d->alias[0] != '\0' && !looks_like_mac(d->alias));
            if (keep) {
                g_ptr_array_add(devices, d);
            } else {
                bt_device_free(d);
            }
        }
        g_variant_unref(ifaces);
    }

    g_variant_unref(objects);
    g_variant_unref(result);

    app->updating_switch = TRUE;
    gtk_switch_set_active(GTK_SWITCH(app->power_switch), app->bt_powered);
    gtk_widget_set_sensitive(app->power_switch, app->bt_adapter_path != NULL);
    gtk_widget_set_sensitive(app->header_action_btn, app->bt_adapter_path != NULL && app->bt_powered);
    gtk_button_set_label(GTK_BUTTON(app->header_action_btn),
                         app->bt_discovering ? "Parar" : "Procurar");
    app->updating_switch = FALSE;

    if (!app->bt_adapter_path) {
        gtk_box_pack_start(GTK_BOX(app->list_box),
                           make_empty_label("Nenhum adaptador Bluetooth encontrado"),
                           FALSE, FALSE, 0);
        gtk_widget_show_all(app->list_box);
        g_ptr_array_unref(devices);
        return;
    }

    if (!app->bt_powered) {
        gtk_box_pack_start(GTK_BOX(app->list_box),
                           make_empty_label("Bluetooth desativado"), FALSE, FALSE, 0);
        gtk_widget_show_all(app->list_box);
        g_ptr_array_unref(devices);
        return;
    }

    g_ptr_array_sort(devices, compare_bt_devices);

    GPtrArray *my_devs = g_ptr_array_new();
    GPtrArray *nearby_devs = g_ptr_array_new();
    for (guint i = 0; i < devices->len; i++) {
        BtDevice *d = g_ptr_array_index(devices, i);
        if (d->connected || d->paired) {
            g_ptr_array_add(my_devs, d);
        } else {
            g_ptr_array_add(nearby_devs, d);
        }
    }

    GtkIconTheme *theme = gtk_icon_theme_get_default();
    if (my_devs->len == 0 && nearby_devs->len == 0) {
        gtk_box_pack_start(
            GTK_BOX(app->list_box),
            make_empty_label(app->bt_discovering
                                 ? "Procurando dispositivos próximos..."
                                 : "Nenhum dispositivo encontrado — clique em Procurar"),
            FALSE, FALSE, 0);
    } else {
        if (my_devs->len > 0) {
            gtk_box_pack_start(GTK_BOX(app->list_box),
                               make_section_label("Meus dispositivos"), FALSE, FALSE, 0);
            for (guint i = 0; i < my_devs->len; i++) {
                gtk_box_pack_start(GTK_BOX(app->list_box),
                                   make_bt_row(app, theme, g_ptr_array_index(my_devs, i)),
                                   FALSE, FALSE, 0);
            }
        }
        if (nearby_devs->len > 0) {
            gtk_box_pack_start(GTK_BOX(app->list_box),
                               make_section_label("Dispositivos próximos"), FALSE, FALSE, 0);
            for (guint i = 0; i < nearby_devs->len; i++) {
                gtk_box_pack_start(GTK_BOX(app->list_box),
                                   make_bt_row(app, theme, g_ptr_array_index(nearby_devs, i)),
                                   FALSE, FALSE, 0);
            }
        }
    }

    gtk_widget_show_all(app->list_box);
    g_ptr_array_unref(my_devs);
    g_ptr_array_unref(nearby_devs);
    g_ptr_array_unref(devices);
}

static void bt_refresh(NetworkMenu *app) {
    if (!app->sys_bus) {
        clear_container(GTK_CONTAINER(app->list_box));
        gtk_box_pack_start(GTK_BOX(app->list_box),
                           make_empty_label("D-Bus do sistema indisponível"), FALSE, FALSE, 0);
        gtk_widget_show_all(app->list_box);
        return;
    }
    g_dbus_connection_call(
        app->sys_bus,
        "org.bluez",
        "/",
        "org.freedesktop.DBus.ObjectManager",
        "GetManagedObjects",
        NULL,
        G_VARIANT_TYPE("(a{oa{sa{sv}}})"),
        G_DBUS_CALL_FLAGS_NONE,
        3000,
        app->cancellable,
        on_bt_objects_cb,
        app);
}

static void on_bt_set_powered_done(GObject *source, GAsyncResult *res, gpointer data) {
    NetworkMenu *app = data;
    GError *err = NULL;
    GVariant *v = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
    if (v) g_variant_unref(v);
    if (!app->quitting && !is_cancelled_error(err)) {
        if (err) {
            set_status(app, err->message, TRUE);
        } else {
            set_status(app, NULL, FALSE);
        }
        bt_refresh(app);
    }
    g_clear_error(&err);
}

static void on_rfkill_unblock_done(NetworkMenu *app, gboolean ok, const char *out,
                                   const char *err_buf, gpointer user_data) {
    (void)ok;
    (void)out;
    (void)err_buf;
    (void)user_data;
    if (!app->sys_bus || !app->bt_adapter_path) return;
    g_dbus_connection_call(
        app->sys_bus, "org.bluez", app->bt_adapter_path,
        "org.freedesktop.DBus.Properties", "Set",
        g_variant_new("(ssv)", "org.bluez.Adapter1", "Powered",
                      g_variant_new_boolean(TRUE)),
        NULL, G_DBUS_CALL_FLAGS_NONE, 4000, app->cancellable,
        on_bt_set_powered_done, app);
}

/* =========================================================================
 * Callbacks comuns de UI
 * ========================================================================= */

static gboolean on_power_switch_state_set(GtkSwitch *sw, gboolean state, gpointer user_data) {
    (void)sw;
    NetworkMenu *app = user_data;
    if (app->updating_switch) {
        return FALSE;
    }

    if (app->mode == MODE_WIFI) {
        const char *argv[] = {"nmcli", "radio", "wifi", state ? "on" : "off", NULL};
        run_argv_async(app, argv, on_wifi_radio_toggle_done, GINT_TO_POINTER(state ? 1 : 0));
    } else {
        if (!app->sys_bus || !app->bt_adapter_path) {
            return TRUE;
        }
        if (state) {
            const char *argv[] = {"rfkill", "unblock", "bluetooth", NULL};
            run_argv_async(app, argv, on_rfkill_unblock_done, NULL);
        } else {
            bt_stop_discovery(app, FALSE);
            g_dbus_connection_call(
                app->sys_bus, "org.bluez", app->bt_adapter_path,
                "org.freedesktop.DBus.Properties", "Set",
                g_variant_new("(ssv)", "org.bluez.Adapter1", "Powered",
                              g_variant_new_boolean(FALSE)),
                NULL, G_DBUS_CALL_FLAGS_NONE, 4000, app->cancellable,
                on_bt_set_powered_done, app);
        }
    }
    return TRUE;
}

static void on_header_action_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    NetworkMenu *app = user_data;
    if (app->mode == MODE_WIFI) {
        wifi_trigger_rescan(app, TRUE);
    } else {
        if (app->bt_discovering || app->bt_we_started_scan) {
            bt_stop_discovery(app, FALSE);
            set_status(app, NULL, FALSE);
        } else {
            bt_start_discovery(app);
        }
    }
}

static gboolean on_key_press(GtkWidget *widget, GdkEventKey *event, gpointer user_data) {
    (void)widget;
    NetworkMenu *app = user_data;
    if (event->keyval == GDK_KEY_Escape) {
        if (app->mode == MODE_WIFI && gtk_widget_get_visible(app->wifi_pwd_card)) {
            wifi_hide_password_card(app);
            set_status(app, NULL, FALSE);
            return TRUE;
        }
        gtk_main_quit();
        return TRUE;
    }
    return FALSE;
}

static gboolean on_backdrop_button_press(GtkWidget *widget, GdkEventButton *event, gpointer user_data) {
    NetworkMenu *app = user_data;
    if (event->button != 1 || event->type != GDK_BUTTON_PRESS) {
        return FALSE;
    }

    /* Converte coordenadas do GdkWindow de origem para o backdrop, pois cliques
       em filhos (scrolledwindow, entry, switch) borbulham com event->x/y relativos
       à janela filha. */
    GdkWindow *backdrop_win = gtk_widget_get_window(widget);
    GdkWindow *cur_win = event->window;
    gdouble bx = event->x;
    gdouble by = event->y;
    while (cur_win && cur_win != backdrop_win) {
        gdk_window_coords_to_parent(cur_win, bx, by, &bx, &by);
        cur_win = gdk_window_get_parent(cur_win);
    }
    if (cur_win != backdrop_win) {
        return FALSE;
    }

    gint px = 0, py = 0;
    if (gtk_widget_translate_coordinates(widget, app->panel, (gint)bx, (gint)by, &px, &py)) {
        GtkAllocation alloc;
        gtk_widget_get_allocation(app->panel, &alloc);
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
        ".net-panel {"
        "  background-color: rgba(28, 28, 34, 0.94);"
        "  border: 1px solid rgba(255, 255, 255, 0.14);"
        "  border-radius: 16px;"
        "  padding: 14px;"
        "  box-shadow: 0 14px 36px rgba(0, 0, 0, 0.48);"
        "}"
        ".net-title {"
        "  font-size: 14px;"
        "  font-weight: 700;"
        "  color: #f5f5f7;"
        "}"
        ".net-card {"
        "  background-color: rgba(255, 255, 255, 0.07);"
        "  border: 1px solid rgba(255, 255, 255, 0.08);"
        "  border-radius: 12px;"
        "  padding: 10px 12px;"
        "}"
        ".net-section {"
        "  font-size: 11px;"
        "  font-weight: 700;"
        "  color: #9898a3;"
        "}"
        ".net-status {"
        "  font-size: 11.5px;"
        "  color: #c8c8d2;"
        "  background-color: rgba(255, 255, 255, 0.06);"
        "  border-radius: 8px;"
        "  padding: 6px 10px;"
        "}"
        ".net-status.error {"
        "  color: #ff9c97;"
        "  background-color: rgba(255, 95, 87, 0.16);"
        "  border: 1px solid rgba(255, 95, 87, 0.30);"
        "}"
        ".net-empty {"
        "  font-size: 12px;"
        "  color: #9898a3;"
        "}"
        "button.net-row {"
        "  background: transparent;"
        "  border: none;"
        "  border-radius: 10px;"
        "  padding: 8px 10px;"
        "  box-shadow: none;"
        "  color: #ececf1;"
        "  transition: background-color 100ms ease;"
        "}"
        "button.net-row:hover {"
        "  background-color: rgba(255, 255, 255, 0.12);"
        "}"
        ".net-row-box {"
        "  border-radius: 10px;"
        "  padding: 7px 10px;"
        "  transition: background-color 100ms ease;"
        "}"
        ".net-row-box:hover {"
        "  background-color: rgba(255, 255, 255, 0.09);"
        "}"
        ".net-row-title {"
        "  font-size: 12.5px;"
        "  font-weight: 600;"
        "  color: #f2f2f7;"
        "}"
        ".net-row-sub {"
        "  font-size: 11px;"
        "  color: #9898a3;"
        "}"
        ".net-pct {"
        "  font-size: 11px;"
        "  font-weight: 600;"
        "  color: #a8a8b3;"
        "  min-width: 30px;"
        "}"
        ".net-icon {"
        "  color: #ececf1;"
        "}"
        ".net-icon-dim {"
        "  color: #9898a3;"
        "}"
        ".net-icon-accent {"
        "  color: #0a84ff;"
        "}"
        ".net-pill {"
        "  background-color: rgba(255, 255, 255, 0.10);"
        "  color: #f2f2f7;"
        "  border: 1px solid rgba(255, 255, 255, 0.10);"
        "  border-radius: 8px;"
        "  padding: 4px 10px;"
        "  font-size: 11.5px;"
        "  font-weight: 600;"
        "  box-shadow: none;"
        "  min-height: 0;"
        "}"
        ".net-pill:hover {"
        "  background-color: rgba(255, 255, 255, 0.18);"
        "}"
        ".net-pill:disabled {"
        "  opacity: 0.45;"
        "}"
        ".net-pill.accent {"
        "  background-color: #0a84ff;"
        "  border-color: #0a84ff;"
        "  color: #ffffff;"
        "}"
        ".net-pill.accent:hover {"
        "  background-color: #2191ff;"
        "}"
        ".net-pill.danger {"
        "  background-color: rgba(255, 95, 87, 0.22);"
        "  border-color: rgba(255, 95, 87, 0.28);"
        "  color: #ffb4b0;"
        "}"
        ".net-pill.danger:hover {"
        "  background-color: #ff5f57;"
        "  border-color: #ff5f57;"
        "  color: #ffffff;"
        "}"
        "button.net-icon-btn {"
        "  background-color: rgba(255, 255, 255, 0.08);"
        "  border: 1px solid rgba(255, 255, 255, 0.08);"
        "  border-radius: 8px;"
        "  padding: 4px 8px;"
        "  min-height: 0;"
        "  min-width: 0;"
        "  color: #ececf1;"
        "  box-shadow: none;"
        "}"
        "button.net-icon-btn:hover {"
        "  background-color: rgba(255, 255, 255, 0.16);"
        "}"
        "entry.net-pwd {"
        "  min-height: 32px;"
        "  padding: 0 10px;"
        "  border-radius: 8px;"
        "  background-color: rgba(255, 255, 255, 0.12);"
        "  color: #ffffff;"
        "  border: 1px solid rgba(255, 255, 255, 0.18);"
        "  font-size: 12.5px;"
        "  caret-color: #0a84ff;"
        "  box-shadow: none;"
        "}"
        "entry.net-pwd:focus {"
        "  border-color: #0a84ff;"
        "  background-color: rgba(255, 255, 255, 0.16);"
        "}"
        "switch {"
        "  min-width: 42px;"
        "  min-height: 22px;"
        "  border-radius: 12px;"
        "  background-color: rgba(255, 255, 255, 0.18);"
        "  border: none;"
        "  box-shadow: none;"
        "}"
        "switch:checked {"
        "  background-color: #0a84ff;"
        "}"
        "switch slider {"
        "  min-width: 18px;"
        "  min-height: 18px;"
        "  border-radius: 50%;"
        "  background-color: #ffffff;"
        "  margin: 2px;"
        "  box-shadow: 0 1px 3px rgba(0, 0, 0, 0.35);"
        "}"
        "scrolledwindow, viewport {"
        "  background-color: transparent;"
        "  border: none;"
        "}";

    GtkCssProvider *provider = gtk_css_provider_new();
    gtk_css_provider_load_from_data(provider, css, -1, NULL);
    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(),
        GTK_STYLE_PROVIDER(provider),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
}

int main(int argc, char **argv) {
    MenuMode mode = MODE_WIFI;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--bluetooth") == 0 || strcmp(argv[i], "--bt") == 0) {
            mode = MODE_BLUETOOTH;
        } else if (strcmp(argv[i], "--wifi") == 0) {
            mode = MODE_WIFI;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("Uso: %s [--wifi | --bluetooth]\n", argv[0]);
            return 0;
        }
    }

    char *pid_path = pidfile_path();
    if (handle_existing_instance(pid_path, mode)) {
        g_free(pid_path);
        return 0;
    }

    gtk_init(&argc, &argv);
    write_pidfile(pid_path, mode);

    g_unix_signal_add(SIGTERM, on_unix_quit, NULL);
    g_unix_signal_add(SIGINT, on_unix_quit, NULL);

    apply_css();

    NetworkMenu app = {0};
    app.mode = mode;
    app.pid_path = pid_path;
    app.cancellable = g_cancellable_new();

    if (mode == MODE_BLUETOOTH) {
        GError *err = NULL;
        app.sys_bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &err);
        if (!app.sys_bus) {
            g_warning("Falha ao conectar ao D-Bus do sistema: %s", err ? err->message : "?");
            g_clear_error(&err);
        } else {
            bt_register_agent(&app);
        }
    }

    app.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(app.window),
                         mode == MODE_BLUETOOTH ? "Ivy Bluetooth" : "Ivy Wi-Fi");
    gtk_widget_set_app_paintable(app.window, TRUE);
    GdkScreen *screen = gtk_widget_get_screen(app.window);
    GdkVisual *visual = gdk_screen_get_rgba_visual(screen);
    if (visual) {
        gtk_widget_set_visual(app.window, visual);
    }

    gtk_layer_init_for_window(GTK_WINDOW(app.window));
    gtk_layer_set_layer(GTK_WINDOW(app.window), GTK_LAYER_SHELL_LAYER_OVERLAY);
    gtk_layer_set_namespace(GTK_WINDOW(app.window), "ivy-network-menu");
    gtk_layer_set_keyboard_mode(GTK_WINDOW(app.window), GTK_LAYER_SHELL_KEYBOARD_MODE_EXCLUSIVE);
    gtk_layer_set_exclusive_zone(GTK_WINDOW(app.window), -1);
    gtk_layer_set_anchor(GTK_WINDOW(app.window), GTK_LAYER_SHELL_EDGE_TOP, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(app.window), GTK_LAYER_SHELL_EDGE_BOTTOM, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(app.window), GTK_LAYER_SHELL_EDGE_LEFT, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(app.window), GTK_LAYER_SHELL_EDGE_RIGHT, TRUE);

    app.backdrop = gtk_event_box_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(app.backdrop), "backdrop");
    gtk_container_add(GTK_CONTAINER(app.window), app.backdrop);

    app.panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_size_request(app.panel, 340, -1);
    gtk_widget_set_halign(app.panel, GTK_ALIGN_END);
    gtk_widget_set_valign(app.panel, GTK_ALIGN_START);
    gtk_widget_set_margin_top(app.panel, 34);
    gtk_widget_set_margin_end(app.panel, 10);
    gtk_style_context_add_class(gtk_widget_get_style_context(app.panel), "net-panel");
    gtk_container_add(GTK_CONTAINER(app.backdrop), app.panel);

    /* Cabeçalho */
    GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    app.header_icon = gtk_image_new_from_icon_name(
        mode == MODE_BLUETOOTH ? "bluetooth-active-symbolic"
                               : "network-wireless-signal-excellent-symbolic",
        GTK_ICON_SIZE_MENU);
    gtk_style_context_add_class(gtk_widget_get_style_context(app.header_icon), "net-icon-accent");

    app.header_title = gtk_label_new(mode == MODE_BLUETOOTH ? "Bluetooth" : "Wi-Fi");
    gtk_style_context_add_class(gtk_widget_get_style_context(app.header_title), "net-title");

    if (mode == MODE_WIFI) {
        app.header_action_btn = gtk_button_new_from_icon_name("view-refresh-symbolic", GTK_ICON_SIZE_MENU);
        gtk_widget_set_tooltip_text(app.header_action_btn, "Atualizar redes");
        gtk_style_context_add_class(gtk_widget_get_style_context(app.header_action_btn), "net-icon-btn");
    } else {
        app.header_action_btn = gtk_button_new_with_label("Procurar");
        gtk_style_context_add_class(gtk_widget_get_style_context(app.header_action_btn), "net-pill");
    }

    app.power_switch = gtk_switch_new();
    gtk_widget_set_valign(app.power_switch, GTK_ALIGN_CENTER);

    gtk_box_pack_start(GTK_BOX(hdr), app.header_icon, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hdr), app.header_title, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(hdr), app.power_switch, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(hdr), app.header_action_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(app.panel), hdr, FALSE, FALSE, 0);

    /* Banner de status (oculto quando ocioso) */
    app.status_label = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(app.status_label), 0.0);
    gtk_label_set_line_wrap(GTK_LABEL(app.status_label), TRUE);
    gtk_widget_set_no_show_all(app.status_label, TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(app.status_label), "net-status");
    gtk_box_pack_start(GTK_BOX(app.panel), app.status_label, FALSE, FALSE, 0);

    /* Card da rede ativa (Wi-Fi) */
    if (mode == MODE_WIFI) {
        app.wifi_active_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_widget_set_no_show_all(app.wifi_active_card, TRUE);
        gtk_style_context_add_class(gtk_widget_get_style_context(app.wifi_active_card), "net-card");

        GtkWidget *ainfo = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        GtkWidget *aicon = gtk_image_new_from_icon_name(
            "network-wireless-signal-excellent-symbolic", GTK_ICON_SIZE_MENU);
        gtk_style_context_add_class(gtk_widget_get_style_context(aicon), "net-icon-accent");
        GtkWidget *atext = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
        app.wifi_active_ssid = gtk_label_new("");
        gtk_label_set_xalign(GTK_LABEL(app.wifi_active_ssid), 0.0);
        gtk_label_set_ellipsize(GTK_LABEL(app.wifi_active_ssid), PANGO_ELLIPSIZE_END);
        gtk_style_context_add_class(gtk_widget_get_style_context(app.wifi_active_ssid), "net-row-title");
        app.wifi_active_sub = gtk_label_new("");
        gtk_label_set_xalign(GTK_LABEL(app.wifi_active_sub), 0.0);
        gtk_style_context_add_class(gtk_widget_get_style_context(app.wifi_active_sub), "net-row-sub");
        gtk_box_pack_start(GTK_BOX(atext), app.wifi_active_ssid, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(atext), app.wifi_active_sub, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(ainfo), aicon, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(ainfo), atext, TRUE, TRUE, 0);

        GtkWidget *abtns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        GtkWidget *disc_btn = gtk_button_new_with_label("Desconectar");
        GtkWidget *forget_btn = gtk_button_new_with_label("Esquecer");
        gtk_style_context_add_class(gtk_widget_get_style_context(disc_btn), "net-pill");
        gtk_style_context_add_class(gtk_widget_get_style_context(forget_btn), "net-pill");
        gtk_style_context_add_class(gtk_widget_get_style_context(forget_btn), "danger");
        gtk_box_pack_start(GTK_BOX(abtns), disc_btn, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(abtns), forget_btn, FALSE, FALSE, 0);

        gtk_box_pack_start(GTK_BOX(app.wifi_active_card), ainfo, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(app.wifi_active_card), abtns, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(app.panel), app.wifi_active_card, FALSE, FALSE, 0);

        g_signal_connect(disc_btn, "clicked", G_CALLBACK(on_wifi_disconnect_clicked), &app);
        g_signal_connect(forget_btn, "clicked", G_CALLBACK(on_wifi_forget_clicked), &app);

        /* Card inline de senha */
        app.wifi_pwd_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_widget_set_no_show_all(app.wifi_pwd_card, TRUE);
        gtk_style_context_add_class(gtk_widget_get_style_context(app.wifi_pwd_card), "net-card");

        app.wifi_pwd_label = gtk_label_new("Senha");
        gtk_label_set_xalign(GTK_LABEL(app.wifi_pwd_label), 0.0);
        gtk_label_set_ellipsize(GTK_LABEL(app.wifi_pwd_label), PANGO_ELLIPSIZE_END);
        gtk_style_context_add_class(gtk_widget_get_style_context(app.wifi_pwd_label), "net-row-title");

        GtkWidget *entry_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        app.wifi_pwd_entry = gtk_entry_new();
        gtk_entry_set_visibility(GTK_ENTRY(app.wifi_pwd_entry), FALSE);
        gtk_entry_set_placeholder_text(GTK_ENTRY(app.wifi_pwd_entry), "Digite a senha...");
        gtk_style_context_add_class(gtk_widget_get_style_context(app.wifi_pwd_entry), "net-pwd");
        app.wifi_pwd_toggle = gtk_button_new_with_label("Mostrar");
        gtk_style_context_add_class(gtk_widget_get_style_context(app.wifi_pwd_toggle), "net-pill");
        gtk_box_pack_start(GTK_BOX(entry_row), app.wifi_pwd_entry, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(entry_row), app.wifi_pwd_toggle, FALSE, FALSE, 0);

        GtkWidget *pbtns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        GtkWidget *cancel_btn = gtk_button_new_with_label("Cancelar");
        GtkWidget *connect_btn = gtk_button_new_with_label("Conectar");
        gtk_style_context_add_class(gtk_widget_get_style_context(cancel_btn), "net-pill");
        gtk_style_context_add_class(gtk_widget_get_style_context(connect_btn), "net-pill");
        gtk_style_context_add_class(gtk_widget_get_style_context(connect_btn), "accent");
        gtk_box_pack_end(GTK_BOX(pbtns), connect_btn, FALSE, FALSE, 0);
        gtk_box_pack_end(GTK_BOX(pbtns), cancel_btn, FALSE, FALSE, 0);

        gtk_box_pack_start(GTK_BOX(app.wifi_pwd_card), app.wifi_pwd_label, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(app.wifi_pwd_card), entry_row, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(app.wifi_pwd_card), pbtns, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(app.panel), app.wifi_pwd_card, FALSE, FALSE, 0);

        g_signal_connect(app.wifi_pwd_entry, "activate", G_CALLBACK(on_wifi_pwd_submit), &app);
        g_signal_connect(app.wifi_pwd_toggle, "clicked", G_CALLBACK(on_wifi_pwd_toggle), &app);
        g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_wifi_pwd_cancel), &app);
        g_signal_connect(connect_btn, "clicked", G_CALLBACK(on_wifi_pwd_submit), &app);
    }

    /* Lista rolável */
    app.scrolled = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(app.scrolled),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(app.scrolled), TRUE);
    gtk_scrolled_window_set_max_content_height(
        GTK_SCROLLED_WINDOW(app.scrolled), mode == MODE_BLUETOOTH ? 320 : 300);

    app.list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_container_add(GTK_CONTAINER(app.scrolled), app.list_box);
    gtk_box_pack_start(GTK_BOX(app.panel), app.scrolled, TRUE, TRUE, 0);

    g_signal_connect(app.window, "destroy", G_CALLBACK(gtk_main_quit), NULL);
    g_signal_connect(app.window, "key-press-event", G_CALLBACK(on_key_press), &app);
    g_signal_connect(app.backdrop, "button-press-event", G_CALLBACK(on_backdrop_button_press), &app);
    g_signal_connect(app.power_switch, "state-set", G_CALLBACK(on_power_switch_state_set), &app);
    g_signal_connect(app.header_action_btn, "clicked", G_CALLBACK(on_header_action_clicked), &app);

    gtk_widget_show_all(app.window);

    if (mode == MODE_WIFI) {
        wifi_refresh(&app);
        wifi_trigger_rescan(&app, FALSE);
    } else {
        bt_refresh(&app);
    }

    gtk_main();

    /* Limpeza */
    app.quitting = TRUE;
    if (app.wifi_on_timer) {
        g_source_remove(app.wifi_on_timer);
        app.wifi_on_timer = 0;
    }
    bt_stop_discovery(&app, TRUE);
    bt_unregister_agent(&app);
    g_cancellable_cancel(app.cancellable);

    g_clear_object(&app.cancellable);
    g_clear_object(&app.sys_bus);
    g_free(app.bt_adapter_path);
    g_free(app.wifi_active_name);
    g_free(app.wifi_active_conn);
    g_free(app.wifi_pwd_target);
    g_free(app.wifi_tmp_radio);
    g_free(app.wifi_tmp_list);
    g_free(app.wifi_tmp_active_conn);
    if (app.wifi_tmp_saved) {
        g_hash_table_destroy(app.wifi_tmp_saved);
    }

    unlink(pid_path);
    g_free(pid_path);
    return 0;
}
