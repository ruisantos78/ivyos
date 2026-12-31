/*
 * ivy-greeter — Native GTK3 + gtk-layer-shell login greeter for Ivy OS (greetd).
 *
 * Designed to run fullscreen on TTY1 inside a minimal Ivy compositor session
 * started by greetd, providing a clean Deep Graphite login experience without X11.
 *
 * Compile:
 *   gcc -O2 -Wall -Wextra tools/ivy-greeter.c -o target/release/ivy-greeter \
 *       $(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0 json-glib-1.0) -lm
 */

#define _GNU_SOURCE

#include <errno.h>
#include <glib-unix.h>
#include <gtk-layer-shell.h>
#include <gtk/gtk.h>
#include <json-glib/json-glib.h>
#include <math.h>
#include <pwd.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef struct {
    GtkWidget *window;
    GtkWidget *bg_area;
    GtkWidget *avatar_area;
    GtkWidget *clock_label;
    GtkWidget *date_label;
    GtkWidget *user_label;
    GtkWidget *user_combo;
    GtkWidget *password_entry;
    GtkWidget *submit_button;
    GtkWidget *status_label;
    GdkPixbuf *wallpaper;
    GdkPixbuf *avatar;
    GPtrArray *users;
    gchar *session_cmd;
    gchar *greetd_sock;
    gboolean preview_mode;
    gboolean auth_busy;
    guint clock_source_id;
} GreeterApp;

typedef struct {
    GreeterApp *app;
    gchar *username;
    gchar *password;
    gchar *sock_path;
    gchar *session_cmd;
} AuthJob;

typedef struct {
    GreeterApp *app;
    gboolean success;
    gchar *message;
} AuthResult;

static const char *GREETER_CSS =
    "window {"
    "  background-color: #1E232A;"
    "}"
    ".clock-time {"
    "  color: #D3D8DC;"
    "  font-family: Sans;"
    "  font-size: 52px;"
    "  font-weight: 300;"
    "  letter-spacing: 1px;"
    "  text-shadow: 0 2px 12px rgba(0, 0, 0, 0.45);"
    "}"
    ".clock-date {"
    "  color: rgba(211, 216, 220, 0.72);"
    "  font-family: Sans;"
    "  font-size: 14px;"
    "  font-weight: 400;"
    "  letter-spacing: 0.4px;"
    "}"
    ".user-name {"
    "  color: #D3D8DC;"
    "  font-family: Sans;"
    "  font-size: 18px;"
    "  font-weight: 600;"
    "  margin-top: 4px;"
    "  margin-bottom: 6px;"
    "}"
    ".user-combo button {"
    "  background: rgba(30, 35, 42, 0.72);"
    "  color: #D3D8DC;"
    "  border: 1px solid rgba(211, 216, 220, 0.22);"
    "  border-radius: 999px;"
    "  padding: 6px 18px;"
    "  font-size: 14px;"
    "  font-weight: 600;"
    "}"
    ".password-box {"
    "  background: rgba(30, 35, 42, 0.76);"
    "  border: 1px solid rgba(211, 216, 220, 0.22);"
    "  border-radius: 999px;"
    "  padding: 3px 4px 3px 16px;"
    "  box-shadow: 0 8px 28px rgba(0, 0, 0, 0.35);"
    "}"
    ".password-box:focus-within {"
    "  border-color: rgba(211, 84, 0, 0.75);"
    "}"
    ".password-entry {"
    "  background: transparent;"
    "  border: none;"
    "  box-shadow: none;"
    "  color: #D3D8DC;"
    "  caret-color: #D35400;"
    "  font-size: 14px;"
    "  min-width: 210px;"
    "  min-height: 32px;"
    "  padding: 0;"
    "}"
    ".password-entry selection {"
    "  background: rgba(27, 94, 52, 0.65);"
    "  color: #D3D8DC;"
    "}"
    ".submit-btn {"
    "  background: #1B5E34;"
    "  color: #D3D8DC;"
    "  border: none;"
    "  border-radius: 999px;"
    "  min-width: 32px;"
    "  min-height: 32px;"
    "  padding: 0;"
    "  font-size: 15px;"
    "  font-weight: 700;"
    "  box-shadow: none;"
    "}"
    ".submit-btn:hover {"
    "  background: #D35400;"
    "}"
    ".submit-btn:disabled {"
    "  background: rgba(211, 216, 220, 0.16);"
    "  color: rgba(211, 216, 220, 0.45);"
    "}"
    ".status-label {"
    "  color: rgba(211, 216, 220, 0.80);"
    "  font-size: 12px;"
    "  min-height: 18px;"
    "  margin-top: 6px;"
    "}"
    ".status-error {"
    "  color: #F08A4B;"
    "}"
    ".power-bar {"
    "  margin-bottom: 24px;"
    "}"
    ".power-btn {"
    "  background: rgba(30, 35, 42, 0.48);"
    "  color: rgba(211, 216, 220, 0.78);"
    "  border: 1px solid rgba(211, 216, 220, 0.12);"
    "  border-radius: 999px;"
    "  padding: 6px 16px;"
    "  font-size: 12px;"
    "  font-weight: 500;"
    "  box-shadow: none;"
    "}"
    ".power-btn:hover {"
    "  background: rgba(211, 84, 0, 0.22);"
    "  border-color: rgba(211, 84, 0, 0.55);"
    "  color: #D3D8DC;"
    "}";

static char *resolve_asset(const char *env_var,
                           const char *const *candidates,
                           size_t count,
                           const char *dev_rel) {
    if (env_var) {
        const char *v = g_getenv(env_var);
        if (v && v[0] != '\0' && access(v, R_OK) == 0) {
            return g_strdup(v);
        }
    }
    for (size_t i = 0; i < count; i++) {
        if (access(candidates[i], R_OK) == 0) {
            return g_strdup(candidates[i]);
        }
    }
    if (dev_rel) {
        if (access(dev_rel, R_OK) == 0) {
            return g_strdup(dev_rel);
        }
        const char *home = g_get_home_dir();
        if (home && home[0]) {
            char *p = g_build_filename(home, "projects/ivy", dev_rel, NULL);
            if (access(p, R_OK) == 0) {
                return p;
            }
            g_free(p);
        }
    }
    return NULL;
}

static gboolean is_valid_login_shell(const char *shell) {
    if (!shell || shell[0] == '\0') {
        return FALSE;
    }
    if (strstr(shell, "nologin") != NULL) {
        return FALSE;
    }
    if (strcmp(shell, "/bin/false") == 0 || strcmp(shell, "/usr/bin/false") == 0) {
        return FALSE;
    }
    return TRUE;
}

static GPtrArray *discover_users(void) {
    GPtrArray *list = g_ptr_array_new_with_free_func(g_free);
    const char *env_user = g_getenv("IVY_GREETER_USER");

    setpwent();
    struct passwd *pw;
    while ((pw = getpwent()) != NULL) {
        if (pw->pw_uid >= 1000 && pw->pw_uid < 60000 &&
            pw->pw_name && pw->pw_name[0] != '\0' &&
            is_valid_login_shell(pw->pw_shell)) {
            if (env_user && strcmp(pw->pw_name, env_user) == 0) {
                g_ptr_array_insert(list, 0, g_strdup(pw->pw_name));
            } else {
                g_ptr_array_add(list, g_strdup(pw->pw_name));
            }
        }
    }
    endpwent();

    if (list->len == 0 && env_user && env_user[0] != '\0') {
        g_ptr_array_add(list, g_strdup(env_user));
    }
    if (list->len == 0) {
        g_ptr_array_add(list, g_strdup("root"));
    }
    return list;
}

static const char *selected_username(GreeterApp *app) {
    if (app->user_combo) {
        const char *id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(app->user_combo));
        if (id && id[0] != '\0') {
            return id;
        }
    }
    if (app->users && app->users->len > 0) {
        return (const char *)g_ptr_array_index(app->users, 0);
    }
    return "root";
}

static gboolean on_draw_wallpaper(GtkWidget *widget, cairo_t *cr, gpointer user_data) {
    GreeterApp *app = (GreeterApp *)user_data;
    int width = gtk_widget_get_allocated_width(widget);
    int height = gtk_widget_get_allocated_height(widget);

    /* Deep Graphite fallback (#1E232A) */
    cairo_set_source_rgb(cr, 0x1E / 255.0, 0x23 / 255.0, 0x2A / 255.0);
    cairo_paint(cr);

    if (!app->wallpaper || width <= 0 || height <= 0) {
        return TRUE;
    }

    int img_w = gdk_pixbuf_get_width(app->wallpaper);
    int img_h = gdk_pixbuf_get_height(app->wallpaper);
    if (img_w <= 0 || img_h <= 0) {
        return TRUE;
    }

    double scale_x = (double)width / (double)img_w;
    double scale_y = (double)height / (double)img_h;
    double scale = scale_x > scale_y ? scale_x : scale_y;
    double draw_w = img_w * scale;
    double draw_h = img_h * scale;
    double offset_x = (width - draw_w) * 0.5;
    double offset_y = (height - draw_h) * 0.5;

    cairo_save(cr);
    cairo_translate(cr, offset_x, offset_y);
    cairo_scale(cr, scale, scale);
    gdk_cairo_set_source_pixbuf(cr, app->wallpaper, 0.0, 0.0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
    cairo_paint(cr);
    cairo_restore(cr);

    /* Subtle dark vignette for crisp foreground readability */
    cairo_pattern_t *vig = cairo_pattern_create_radial(
        width * 0.5, height * 0.45, width * 0.15,
        width * 0.5, height * 0.5, width * 0.78);
    cairo_pattern_add_color_stop_rgba(vig, 0.0, 0.0, 0.0, 0.0, 0.08);
    cairo_pattern_add_color_stop_rgba(vig, 1.0, 0.0, 0.0, 0.0, 0.36);
    cairo_set_source(cr, vig);
    cairo_paint(cr);
    cairo_pattern_destroy(vig);

    return TRUE;
}

static gboolean on_draw_avatar(GtkWidget *widget, cairo_t *cr, gpointer user_data) {
    GreeterApp *app = (GreeterApp *)user_data;
    int width = gtk_widget_get_allocated_width(widget);
    int height = gtk_widget_get_allocated_height(widget);
    double cx = width * 0.5;
    double cy = height * 0.5;
    double radius = (width < height ? width : height) * 0.5 - 3.0;

    if (radius <= 2.0) {
        return TRUE;
    }

    cairo_save(cr);
    cairo_arc(cr, cx, cy, radius, 0.0, 2.0 * M_PI);
    cairo_clip(cr);

    if (app->avatar) {
        int img_w = gdk_pixbuf_get_width(app->avatar);
        int img_h = gdk_pixbuf_get_height(app->avatar);
        double d = radius * 2.0;
        double scale_x = d / (double)img_w;
        double scale_y = d / (double)img_h;
        double scale = scale_x > scale_y ? scale_x : scale_y;
        double ox = cx - (img_w * scale) * 0.5;
        double oy = cy - (img_h * scale) * 0.5;

        cairo_translate(cr, ox, oy);
        cairo_scale(cr, scale, scale);
        gdk_cairo_set_source_pixbuf(cr, app->avatar, 0.0, 0.0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
        cairo_paint(cr);
    } else {
        cairo_set_source_rgb(cr, 0x1B / 255.0, 0x5E / 255.0, 0x34 / 255.0);
        cairo_paint(cr);
    }
    cairo_restore(cr);

    /* Subtle Aluminum Silver outer ring */
    cairo_set_line_width(cr, 1.5);
    cairo_set_source_rgba(cr, 0xD3 / 255.0, 0xD8 / 255.0, 0xDC / 255.0, 0.38);
    cairo_arc(cr, cx, cy, radius, 0.0, 2.0 * M_PI);
    cairo_stroke(cr);

    return TRUE;
}

static gboolean update_clock(gpointer user_data) {
    GreeterApp *app = (GreeterApp *)user_data;
    time_t now = time(NULL);
    struct tm lt;
    localtime_r(&now, &lt);

    char time_buf[32];
    char date_buf[64];
    strftime(time_buf, sizeof(time_buf), "%H:%M", &lt);
    strftime(date_buf, sizeof(date_buf), "%A, %d %B", &lt);

    gtk_label_set_text(GTK_LABEL(app->clock_label), time_buf);
    gtk_label_set_text(GTK_LABEL(app->date_label), date_buf);
    return G_SOURCE_CONTINUE;
}

static void set_status(GreeterApp *app, const char *text, gboolean is_error) {
    gtk_label_set_text(GTK_LABEL(app->status_label), text ? text : "");
    GtkStyleContext *ctx = gtk_widget_get_style_context(app->status_label);
    if (is_error) {
        gtk_style_context_add_class(ctx, "status-error");
    } else {
        gtk_style_context_remove_class(ctx, "status-error");
    }
}

static void set_busy(GreeterApp *app, gboolean busy) {
    app->auth_busy = busy;
    gtk_widget_set_sensitive(app->password_entry, !busy);
    gtk_widget_set_sensitive(app->submit_button, !busy);
    if (app->user_combo) {
        gtk_widget_set_sensitive(app->user_combo, !busy);
    }
}

static gboolean write_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return FALSE;
        }
        p += n;
        len -= (size_t)n;
    }
    return TRUE;
}

static gboolean read_all(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    while (len > 0) {
        ssize_t n = read(fd, p, len);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) {
                continue;
            }
            return FALSE;
        }
        p += n;
        len -= (size_t)n;
    }
    return TRUE;
}

static gboolean greetd_send(int fd, JsonNode *root) {
    JsonGenerator *gen = json_generator_new();
    json_generator_set_root(gen, root);
    gsize len = 0;
    gchar *json = json_generator_to_data(gen, &len);
    g_object_unref(gen);

    if (!json || len > UINT32_MAX) {
        g_free(json);
        return FALSE;
    }

    uint32_t hdr = (uint32_t)len;
    gboolean ok = write_all(fd, &hdr, sizeof(hdr)) && write_all(fd, json, len);
    g_free(json);
    return ok;
}

static JsonParser *greetd_recv(int fd) {
    uint32_t len = 0;
    if (!read_all(fd, &len, sizeof(len)) || len == 0 || len > 1024 * 1024) {
        return NULL;
    }
    gchar *buf = g_malloc(len + 1);
    if (!read_all(fd, buf, len)) {
        g_free(buf);
        return NULL;
    }
    buf[len] = '\0';

    JsonParser *parser = json_parser_new();
    GError *err = NULL;
    if (!json_parser_load_from_data(parser, buf, (gssize)len, &err)) {
        if (err) {
            g_error_free(err);
        }
        g_object_unref(parser);
        g_free(buf);
        return NULL;
    }
    g_free(buf);
    return parser;
}

static gboolean send_simple_type(int fd, const char *type) {
    JsonBuilder *b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "type");
    json_builder_add_string_value(b, type);
    json_builder_end_object(b);
    JsonNode *root = json_builder_get_root(b);
    gboolean ok = greetd_send(fd, root);
    json_node_free(root);
    g_object_unref(b);
    return ok;
}

static gboolean send_create_session(int fd, const char *username) {
    JsonBuilder *b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "type");
    json_builder_add_string_value(b, "create_session");
    json_builder_set_member_name(b, "username");
    json_builder_add_string_value(b, username);
    json_builder_end_object(b);
    JsonNode *root = json_builder_get_root(b);
    gboolean ok = greetd_send(fd, root);
    json_node_free(root);
    g_object_unref(b);
    return ok;
}

static gboolean send_auth_response(int fd, const char *response) {
    JsonBuilder *b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "type");
    json_builder_add_string_value(b, "post_auth_message_response");
    if (response != NULL) {
        json_builder_set_member_name(b, "response");
        json_builder_add_string_value(b, response);
    }
    json_builder_end_object(b);
    JsonNode *root = json_builder_get_root(b);
    gboolean ok = greetd_send(fd, root);
    json_node_free(root);
    g_object_unref(b);
    return ok;
}

static gboolean send_start_session(int fd, const char *cmd_path) {
    JsonBuilder *b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "type");
    json_builder_add_string_value(b, "start_session");
    json_builder_set_member_name(b, "cmd");
    json_builder_begin_array(b);
    json_builder_add_string_value(b, cmd_path);
    json_builder_end_array(b);
    json_builder_end_object(b);
    JsonNode *root = json_builder_get_root(b);
    gboolean ok = greetd_send(fd, root);
    json_node_free(root);
    g_object_unref(b);
    return ok;
}

static int connect_greetd(const char *sock_path) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(sock_path) >= sizeof(addr.sun_path)) {
        close(fd);
        return -1;
    }
    g_strlcpy(addr.sun_path, sock_path, sizeof(addr.sun_path));
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void request_compositor_quit(void) {
    const char *candidates[] = { "/opt/ivy/ivy", "ivy", NULL };
    for (int i = 0; candidates[i] != NULL; i++) {
        char *argv[] = { (char *)candidates[i], "ctl", "quit", NULL };
        GError *err = NULL;
        gint status = 0;
        if (g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL,
                         NULL, NULL, &status, &err)) {
            if (status == 0) {
                return;
            }
        }
        if (err) {
            g_error_free(err);
        }
    }
}

static gboolean finish_auth_idle(gpointer user_data) {
    AuthResult *res = (AuthResult *)user_data;
    GreeterApp *app = res->app;

    if (res->success) {
        set_status(app, "Starting Ivy…", FALSE);
        request_compositor_quit();
        gtk_main_quit();
    } else {
        set_busy(app, FALSE);
        gtk_entry_set_text(GTK_ENTRY(app->password_entry), "");
        set_status(app, res->message ? res->message : "Authentication failed", TRUE);
        gtk_widget_grab_focus(app->password_entry);
    }

    g_free(res->message);
    g_free(res);
    return G_SOURCE_REMOVE;
}

static const char *json_obj_str(JsonObject *obj, const char *member) {
    if (!json_object_has_member(obj, member) || json_object_get_null_member(obj, member)) {
        return NULL;
    }
    return json_object_get_string_member(obj, member);
}

static gpointer auth_thread_func(gpointer data) {
    AuthJob *job = (AuthJob *)data;
    AuthResult *res = g_new0(AuthResult, 1);
    res->app = job->app;

    int fd = connect_greetd(job->sock_path);
    if (fd < 0) {
        res->message = g_strdup("Could not connect to greetd socket");
        goto done;
    }

    if (!send_create_session(fd, job->username)) {
        res->message = g_strdup("Failed to start login session");
        goto done;
    }

    gboolean sent_password = FALSE;
    gboolean sent_visible = FALSE;
    gboolean ok = FALSE;

    for (int step = 0; step < 12; step++) {
        JsonParser *parser = greetd_recv(fd);
        if (!parser) {
            res->message = g_strdup("Lost connection to greetd");
            break;
        }
        JsonNode *root = json_parser_get_root(parser);
        if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
            g_object_unref(parser);
            res->message = g_strdup("Invalid response from greetd");
            break;
        }
        JsonObject *obj = json_node_get_object(root);
        const char *type = json_obj_str(obj, "type");

        if (g_strcmp0(type, "auth_message") == 0) {
            const char *mtype = json_obj_str(obj, "auth_message_type");
            if (g_strcmp0(mtype, "secret") == 0) {
                if (sent_password) {
                    res->message = g_strdup("Authentication rejected");
                    send_simple_type(fd, "cancel_session");
                    g_object_unref(parser);
                    break;
                }
                sent_password = TRUE;
                if (!send_auth_response(fd, job->password)) {
                    res->message = g_strdup("Failed to send credentials");
                    g_object_unref(parser);
                    break;
                }
            } else if (g_strcmp0(mtype, "visible") == 0) {
                if (sent_visible) {
                    res->message = g_strdup("Unsupported interactive prompt");
                    send_simple_type(fd, "cancel_session");
                    g_object_unref(parser);
                    break;
                }
                sent_visible = TRUE;
                if (!send_auth_response(fd, "")) {
                    res->message = g_strdup("Failed to respond to prompt");
                    g_object_unref(parser);
                    break;
                }
            } else {
                /* info or error message: acknowledge without response payload */
                if (!send_auth_response(fd, NULL)) {
                    res->message = g_strdup("Failed to acknowledge message");
                    g_object_unref(parser);
                    break;
                }
            }
            g_object_unref(parser);
            continue;
        }

        if (g_strcmp0(type, "success") == 0) {
            g_object_unref(parser);
            if (!send_start_session(fd, job->session_cmd)) {
                res->message = g_strdup("Failed to launch Ivy session");
                break;
            }
            JsonParser *start_p = greetd_recv(fd);
            if (!start_p) {
                res->message = g_strdup("No reply after starting session");
                break;
            }
            JsonNode *sroot = json_parser_get_root(start_p);
            if (sroot && JSON_NODE_HOLDS_OBJECT(sroot)) {
                JsonObject *sobj = json_node_get_object(sroot);
                const char *stype = json_obj_str(sobj, "type");
                if (g_strcmp0(stype, "success") == 0) {
                    ok = TRUE;
                } else {
                    const char *desc = json_obj_str(sobj, "description");
                    res->message = g_strdup(desc ? desc : "Session start failed");
                    send_simple_type(fd, "cancel_session");
                }
            } else {
                res->message = g_strdup("Invalid start_session response");
            }
            g_object_unref(start_p);
            break;
        }

        if (g_strcmp0(type, "error") == 0) {
            const char *desc = json_obj_str(obj, "description");
            const char *etype = json_obj_str(obj, "error_type");
            if (g_strcmp0(etype, "auth_error") == 0) {
                res->message = g_strdup("Incorrect password");
            } else {
                res->message = g_strdup(desc ? desc : "Authentication failed");
            }
            send_simple_type(fd, "cancel_session");
            g_object_unref(parser);
            break;
        }

        res->message = g_strdup("Unexpected greetd message");
        send_simple_type(fd, "cancel_session");
        g_object_unref(parser);
        break;
    }

    res->success = ok;

done:
    if (fd >= 0) {
        close(fd);
    }
    if (job->password) {
        memset(job->password, 0, strlen(job->password));
    }
    g_free(job->username);
    g_free(job->password);
    g_free(job->sock_path);
    g_free(job->session_cmd);
    g_free(job);

    g_idle_add(finish_auth_idle, res);
    return NULL;
}

static void on_submit_login(GtkWidget *widget, gpointer user_data) {
    (void)widget;
    GreeterApp *app = (GreeterApp *)user_data;
    if (app->auth_busy) {
        return;
    }

    const char *username = selected_username(app);
    const char *password = gtk_entry_get_text(GTK_ENTRY(app->password_entry));

    if (app->preview_mode) {
        gtk_entry_set_text(GTK_ENTRY(app->password_entry), "");
        char *msg = g_strdup_printf("Preview mode: would log in as %s", username);
        set_status(app, msg, FALSE);
        g_free(msg);
        gtk_widget_grab_focus(app->password_entry);
        return;
    }

    set_busy(app, TRUE);
    set_status(app, "Authenticating…", FALSE);

    AuthJob *job = g_new0(AuthJob, 1);
    job->app = app;
    job->username = g_strdup(username);
    job->password = g_strdup(password ? password : "");
    job->sock_path = g_strdup(app->greetd_sock);
    job->session_cmd = g_strdup(app->session_cmd);

    GThread *thread = g_thread_new("greetd-auth", auth_thread_func, job);
    g_thread_unref(thread);
}

static void run_power_action(const char *action, GreeterApp *app) {
    if (app->preview_mode) {
        char *msg = g_strdup_printf("Preview mode: systemctl %s", action);
        set_status(app, msg, FALSE);
        g_free(msg);
        return;
    }
    char *argv[] = { "systemctl", (char *)action, NULL };
    GError *err = NULL;
    if (!g_spawn_async(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, &err)) {
        set_status(app, err ? err->message : "Power action failed", TRUE);
        if (err) {
            g_error_free(err);
        }
    }
}

static void on_sleep_clicked(GtkWidget *w, gpointer d) {
    (void)w;
    run_power_action("suspend", (GreeterApp *)d);
}

static void on_restart_clicked(GtkWidget *w, gpointer d) {
    (void)w;
    run_power_action("reboot", (GreeterApp *)d);
}

static void on_poweroff_clicked(GtkWidget *w, gpointer d) {
    (void)w;
    run_power_action("poweroff", (GreeterApp *)d);
}

static gboolean on_key_press(GtkWidget *widget, GdkEventKey *event, gpointer user_data) {
    (void)widget;
    GreeterApp *app = (GreeterApp *)user_data;
    if (app->preview_mode && event->keyval == GDK_KEY_Escape) {
        gtk_main_quit();
        return TRUE;
    }
    return FALSE;
}

static gboolean on_signal_quit(gpointer user_data) {
    (void)user_data;
    gtk_main_quit();
    return G_SOURCE_REMOVE;
}

static gboolean on_window_map(GtkWidget *widget, GdkEvent *event, gpointer user_data) {
    (void)widget;
    (void)event;
    GreeterApp *app = (GreeterApp *)user_data;
    gtk_widget_grab_focus(app->password_entry);
    return FALSE;
}

int main(int argc, char **argv) {
    gboolean force_preview = FALSE;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--preview") == 0) {
            force_preview = TRUE;
        }
    }

    gtk_init(&argc, &argv);

    GreeterApp *app = g_new0(GreeterApp, 1);

    const char *sock = g_getenv("GREETD_SOCK");
    if (force_preview || !sock || sock[0] == '\0') {
        app->preview_mode = TRUE;
    } else {
        app->greetd_sock = g_strdup(sock);
    }

    const char *cmd = g_getenv("IVY_GREETER_CMD");
    app->session_cmd = g_strdup((cmd && cmd[0] != '\0') ? cmd : "/opt/ivy/ivy.sh");

    static const char *const wp_candidates[] = {
        "/opt/ivy/login-wallpaper.png",
        "/usr/share/ivy/login-wallpaper.png",
        "/opt/ivy/wallpaper.jpg",
    };
    char *wp_path = resolve_asset("IVY_GREETER_WALLPAPER", wp_candidates,
                                  G_N_ELEMENTS(wp_candidates),
                                  "branding/ivy-login-wallpaper.png");
    if (wp_path) {
        app->wallpaper = gdk_pixbuf_new_from_file(wp_path, NULL);
        g_free(wp_path);
    }

    static const char *const avatar_candidates[] = {
        "/opt/ivy/avatar-pamela.png",
        "/usr/share/ivy/avatar-pamela.png",
    };
    char *avatar_path = resolve_asset("IVY_GREETER_AVATAR", avatar_candidates,
                                      G_N_ELEMENTS(avatar_candidates),
                                      "branding/ivy-avatar-pamela.png");
    if (avatar_path) {
        app->avatar = gdk_pixbuf_new_from_file(avatar_path, NULL);
        g_free(avatar_path);
    }

    app->users = discover_users();

    GtkCssProvider *provider = gtk_css_provider_new();
    gtk_css_provider_load_from_data(provider, GREETER_CSS, -1, NULL);
    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(),
        GTK_STYLE_PROVIDER(provider),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);

    app->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_decorated(GTK_WINDOW(app->window), FALSE);
    gtk_widget_set_app_paintable(app->window, TRUE);

    if (gtk_layer_is_supported()) {
        gtk_layer_init_for_window(GTK_WINDOW(app->window));
        gtk_layer_set_namespace(GTK_WINDOW(app->window), "ivy-greeter");
        gtk_layer_set_layer(GTK_WINDOW(app->window), GTK_LAYER_SHELL_LAYER_OVERLAY);
        gtk_layer_set_anchor(GTK_WINDOW(app->window), GTK_LAYER_SHELL_EDGE_TOP, TRUE);
        gtk_layer_set_anchor(GTK_WINDOW(app->window), GTK_LAYER_SHELL_EDGE_BOTTOM, TRUE);
        gtk_layer_set_anchor(GTK_WINDOW(app->window), GTK_LAYER_SHELL_EDGE_LEFT, TRUE);
        gtk_layer_set_anchor(GTK_WINDOW(app->window), GTK_LAYER_SHELL_EDGE_RIGHT, TRUE);
        gtk_layer_set_exclusive_zone(GTK_WINDOW(app->window), -1);
        gtk_layer_set_keyboard_mode(GTK_WINDOW(app->window),
                                    GTK_LAYER_SHELL_KEYBOARD_MODE_EXCLUSIVE);
    } else {
        gtk_window_set_default_size(GTK_WINDOW(app->window), 1280, 800);
        gtk_window_fullscreen(GTK_WINDOW(app->window));
    }

    GtkWidget *overlay = gtk_overlay_new();
    gtk_container_add(GTK_CONTAINER(app->window), overlay);

    app->bg_area = gtk_drawing_area_new();
    g_signal_connect(app->bg_area, "draw", G_CALLBACK(on_draw_wallpaper), app);
    gtk_container_add(GTK_CONTAINER(overlay), app->bg_area);

    GtkWidget *root_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), root_box);

    /* Top clock */
    GtkWidget *top_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_halign(top_box, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_top(top_box, 64);

    app->clock_label = gtk_label_new("");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->clock_label), "clock-time");
    gtk_box_pack_start(GTK_BOX(top_box), app->clock_label, FALSE, FALSE, 0);

    app->date_label = gtk_label_new("");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->date_label), "clock-date");
    gtk_box_pack_start(GTK_BOX(top_box), app->date_label, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(root_box), top_box, FALSE, FALSE, 0);

    /* Center login column */
    GtkWidget *center_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_halign(center_box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(center_box, GTK_ALIGN_CENTER);

    app->avatar_area = gtk_drawing_area_new();
    gtk_widget_set_size_request(app->avatar_area, 118, 118);
    gtk_widget_set_halign(app->avatar_area, GTK_ALIGN_CENTER);
    g_signal_connect(app->avatar_area, "draw", G_CALLBACK(on_draw_avatar), app);
    gtk_box_pack_start(GTK_BOX(center_box), app->avatar_area, FALSE, FALSE, 0);

    if (app->users->len > 1) {
        app->user_combo = gtk_combo_box_text_new();
        gtk_style_context_add_class(gtk_widget_get_style_context(app->user_combo), "user-combo");
        for (guint i = 0; i < app->users->len; i++) {
            const char *u = (const char *)g_ptr_array_index(app->users, i);
            gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(app->user_combo), u, u);
        }
        gtk_combo_box_set_active(GTK_COMBO_BOX(app->user_combo), 0);
        gtk_widget_set_halign(app->user_combo, GTK_ALIGN_CENTER);
        gtk_box_pack_start(GTK_BOX(center_box), app->user_combo, FALSE, FALSE, 0);
    } else {
        app->user_label = gtk_label_new((const char *)g_ptr_array_index(app->users, 0));
        gtk_style_context_add_class(gtk_widget_get_style_context(app->user_label), "user-name");
        gtk_box_pack_start(GTK_BOX(center_box), app->user_label, FALSE, FALSE, 0);
    }

    GtkWidget *pw_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(pw_box), "password-box");
    gtk_widget_set_halign(pw_box, GTK_ALIGN_CENTER);

    app->password_entry = gtk_entry_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(app->password_entry), "password-entry");
    gtk_entry_set_visibility(GTK_ENTRY(app->password_entry), FALSE);
    gtk_entry_set_has_frame(GTK_ENTRY(app->password_entry), FALSE);
    gtk_entry_set_placeholder_text(GTK_ENTRY(app->password_entry), "Password");
    g_signal_connect(app->password_entry, "activate", G_CALLBACK(on_submit_login), app);
    gtk_box_pack_start(GTK_BOX(pw_box), app->password_entry, TRUE, TRUE, 0);

    app->submit_button = gtk_button_new_with_label("→");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->submit_button), "submit-btn");
    gtk_widget_set_can_focus(app->submit_button, FALSE);
    g_signal_connect(app->submit_button, "clicked", G_CALLBACK(on_submit_login), app);
    gtk_box_pack_start(GTK_BOX(pw_box), app->submit_button, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(center_box), pw_box, FALSE, FALSE, 0);

    app->status_label = gtk_label_new(app->preview_mode ? "Preview mode (Esc to close)" : "");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->status_label), "status-label");
    gtk_box_pack_start(GTK_BOX(center_box), app->status_label, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(root_box), center_box, TRUE, TRUE, 0);

    /* Bottom power actions */
    GtkWidget *power_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_style_context_add_class(gtk_widget_get_style_context(power_box), "power-bar");
    gtk_widget_set_halign(power_box, GTK_ALIGN_CENTER);

    GtkWidget *sleep_btn = gtk_button_new_with_label("Sleep");
    gtk_style_context_add_class(gtk_widget_get_style_context(sleep_btn), "power-btn");
    gtk_widget_set_can_focus(sleep_btn, FALSE);
    g_signal_connect(sleep_btn, "clicked", G_CALLBACK(on_sleep_clicked), app);
    gtk_box_pack_start(GTK_BOX(power_box), sleep_btn, FALSE, FALSE, 0);

    GtkWidget *restart_btn = gtk_button_new_with_label("Restart");
    gtk_style_context_add_class(gtk_widget_get_style_context(restart_btn), "power-btn");
    gtk_widget_set_can_focus(restart_btn, FALSE);
    g_signal_connect(restart_btn, "clicked", G_CALLBACK(on_restart_clicked), app);
    gtk_box_pack_start(GTK_BOX(power_box), restart_btn, FALSE, FALSE, 0);

    GtkWidget *power_btn = gtk_button_new_with_label("Shut Down");
    gtk_style_context_add_class(gtk_widget_get_style_context(power_btn), "power-btn");
    gtk_widget_set_can_focus(power_btn, FALSE);
    g_signal_connect(power_btn, "clicked", G_CALLBACK(on_poweroff_clicked), app);
    gtk_box_pack_start(GTK_BOX(power_box), power_btn, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(root_box), power_box, FALSE, FALSE, 0);

    g_signal_connect(app->window, "destroy", G_CALLBACK(gtk_main_quit), NULL);
    g_signal_connect(app->window, "key-press-event", G_CALLBACK(on_key_press), app);
    g_signal_connect(app->window, "map-event", G_CALLBACK(on_window_map), app);

    g_unix_signal_add(SIGTERM, on_signal_quit, app);
    g_unix_signal_add(SIGINT, on_signal_quit, app);

    update_clock(app);
    app->clock_source_id = g_timeout_add_seconds(1, update_clock, app);

    gtk_widget_show_all(app->window);
    gtk_main();

    if (app->clock_source_id > 0) {
        g_source_remove(app->clock_source_id);
    }
    if (app->wallpaper) {
        g_object_unref(app->wallpaper);
    }
    if (app->avatar) {
        g_object_unref(app->avatar);
    }
    if (app->users) {
        g_ptr_array_free(app->users, TRUE);
    }
    g_free(app->session_cmd);
    g_free(app->greetd_sock);
    g_free(app);

    return 0;
}
