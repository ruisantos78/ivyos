/* Ivy Pi Chat — graphical messenger UI for the Pi agent (engine only).
 *
 * Pi (https://pi.dev/) runs as a long-lived RPC subprocess
 * (`pi --mode rpc`) using the FreeAI provider and the arch-linux MCP
 * server configured by `ivy-pi --setup`; this window is just the
 * messenger-style front-end: bubbles for user/assistant turns, tool
 * cards for MCP/bash executions, and a composer at the bottom.
 * Launched by Spotlight (`$ <request>`, ivy-pi default flow) or directly:
 *   ivy-pi-chat [prompt...]   (prompt is auto-sent)
 *   ivy-pi-chat --hex <hex>   (Spotlight/elephant encoding)
 */
#define _GNU_SOURCE
#include <gtk/gtk.h>
#include <gtk-layer-shell.h>
#include <json-glib/json-glib.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    GtkWidget *window;
    GtkWidget *messages;
    GtkWidget *scrolled;
    GtkWidget *composer;
    GtkWidget *placeholder;
    GtkWidget *send_btn;
    GtkWidget *stop_btn;
    GtkWidget *status;
    GPid pid;
    FILE *to_pi;
    FILE *from_pi;
    GMutex write_lock;
    GString *assistant_text;
    GtkLabel *assistant_label;
    GHashTable *tools; /* toolCallId -> GtkLabel* */
    volatile int dead;
    gboolean busy;
    int seq;
} ChatApp;

/* Dark popup theme matching Spotlight/Waybar (rgba(28,28,34) bar). */
static const char *APP_CSS =
    "window { background-color: rgba(18, 18, 24, 0.86); }"
    ".popup-panel { background-color: rgba(28, 28, 34, 0.96);"
    "  border: 1px solid rgba(255, 255, 255, 0.14); border-radius: 18px;"
    "  box-shadow: 0 18px 50px rgba(0, 0, 0, 0.45); }"
    ".header { background: transparent; border-bottom: 1px solid rgba(255, 255, 255, 0.08); }"
    ".header label { color: #ececf1; }"
    ".dim-label { color: #9a9aa5; }"
    ".dot { min-width: 12px; min-height: 12px; border-radius: 999px; border: none; padding: 0; }"
    ".dot-red { background: #FF5F57; }"
    ".dot-yellow { background: #FEBC2E; }"
    ".dot-green { background: #28C840; }"
    ".bubble-user { background: #1B5E34; border-radius: 16px; }"
    ".bubble-user label { color: #ffffff; }"
    ".bubble-assistant { background: rgba(255, 255, 255, 0.08);"
    "  border: 1px solid rgba(255, 255, 255, 0.14); border-radius: 16px; }"
    ".bubble-assistant label { color: #ececf1; }"
    ".tool-card { background: rgba(0, 0, 0, 0.40); border: 1px solid rgba(255, 255, 255, 0.10);"
    "  border-radius: 12px; }"
    ".tool-card label { color: #7ee2a0; font-family: monospace; font-size: 11px; }"
    ".composer-box { background: rgba(255, 255, 255, 0.07);"
    "  border: 1px solid rgba(255, 255, 255, 0.16); border-radius: 18px; }"
    ".composer-box textview { background-color: transparent; color: #ececf1; }"
    "textview { background-color: transparent; color: #ececf1; }"
    ".send-btn { background: #1B5E34; color: #ffffff; border-radius: 999px; border: none; }"
    ".stop-btn { background: #D35400; color: #ffffff; border-radius: 999px; border: none; }"
    "scrollbar slider { background: rgba(255, 255, 255, 0.25); border-radius: 6px; }";

static gboolean scroll_idle_cb(gpointer data) {
    ChatApp *app = data;
    if (g_atomic_int_get(&app->dead)) return G_SOURCE_REMOVE;
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(app->scrolled));
    gtk_adjustment_set_value(adj, gtk_adjustment_get_upper(adj));
    return G_SOURCE_REMOVE;
}

static void scroll_bottom(ChatApp *app) {
    g_timeout_add(30, scroll_idle_cb, app);
}

static void set_status(ChatApp *app, const char *text) {
    if (g_atomic_int_get(&app->dead)) return;
    if (text) {
        gtk_label_set_text(GTK_LABEL(app->status), text);
        gtk_widget_show(app->status);
        gtk_widget_set_sensitive(app->stop_btn, TRUE);
        gtk_widget_show(app->stop_btn);
    } else {
        gtk_widget_hide(app->status);
        gtk_widget_set_sensitive(app->stop_btn, FALSE);
        gtk_widget_hide(app->stop_btn);
    }
}

static GtkWidget *make_bubble(ChatApp *app, const char *text, gboolean user,
                              const char *style_class, GtkLabel **label_out) {
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_margin_start(row, 14);
    gtk_widget_set_margin_end(row, 14);
    gtk_widget_set_margin_top(row, 5);
    gtk_widget_set_margin_bottom(row, 5);

    GtkWidget *bubble = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_margin_start(bubble, 12);
    gtk_widget_set_margin_end(bubble, 12);
    gtk_widget_set_margin_top(bubble, 9);
    gtk_widget_set_margin_bottom(bubble, 9);
    gtk_style_context_add_class(gtk_widget_get_style_context(bubble), style_class);
    gtk_widget_set_size_request(bubble, 560, -1);
    gtk_widget_set_halign(bubble, user ? GTK_ALIGN_END : GTK_ALIGN_START);

    GtkLabel *label = GTK_LABEL(gtk_label_new(text));
    gtk_label_set_line_wrap(label, TRUE);
    gtk_label_set_selectable(label, TRUE);
    gtk_label_set_xalign(label, 0.0);
    gtk_box_pack_start(GTK_BOX(bubble), GTK_WIDGET(label), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), bubble, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(app->messages), row, FALSE, FALSE, 0);
    gtk_widget_show_all(row);
    if (label_out) *label_out = label;
    scroll_bottom(app);
    return row;
}

static void add_system_message(ChatApp *app, const char *text) {
    GtkLabel *label = GTK_LABEL(gtk_label_new(text));
    gtk_label_set_line_wrap(label, TRUE);
    gtk_label_set_selectable(label, TRUE);
    gtk_label_set_xalign(label, 0.5);
    gtk_widget_set_halign(GTK_WIDGET(label), GTK_ALIGN_CENTER);
    gtk_widget_set_margin_start(GTK_WIDGET(label), 40);
    gtk_widget_set_margin_end(GTK_WIDGET(label), 40);
    gtk_widget_set_margin_top(GTK_WIDGET(label), 6);
    gtk_widget_set_margin_bottom(GTK_WIDGET(label), 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(GTK_WIDGET(label)), "dim-label");
    gtk_box_pack_start(GTK_BOX(app->messages), GTK_WIDGET(label), FALSE, FALSE, 0);
    gtk_widget_show_all(GTK_WIDGET(label));
    scroll_bottom(app);
}

static void send_line(ChatApp *app, const char *line) {
    if (!app->to_pi) return;
    g_mutex_lock(&app->write_lock);
    fputs(line, app->to_pi);
    fputc('\n', app->to_pi);
    fflush(app->to_pi);
    g_mutex_unlock(&app->write_lock);
}

static char *build_command(ChatApp *app, const char *type, const char *message) {
    JsonBuilder *b = json_builder_new();
    json_builder_begin_object(b);
    if (message) {
        char *id = g_strdup_printf("msg-%d", ++app->seq);
        json_builder_set_member_name(b, "id");
        json_builder_add_string_value(b, id);
        g_free(id);
        json_builder_set_member_name(b, "type");
        json_builder_add_string_value(b, type);
        json_builder_set_member_name(b, "message");
        json_builder_add_string_value(b, message);
    } else {
        json_builder_set_member_name(b, "type");
        json_builder_add_string_value(b, type);
    }
    json_builder_end_object(b);
    JsonGenerator *gen = json_generator_new();
    json_generator_set_root(gen, json_builder_get_root(b));
    char *line = json_generator_to_data(gen, NULL);
    g_object_unref(gen);
    g_object_unref(b);
    return line;
}

static void send_prompt(ChatApp *app, const char *text) {
    if (!app->to_pi) {
        add_system_message(app, "Pi não está rodando (binário ausente?). "
                                 "Instale com: curl -fsSL https://pi.dev/install.sh | sh");
        return;
    }
    make_bubble(app, text, TRUE, "bubble-user", NULL);
    char *line = build_command(app, "prompt", text);
    send_line(app, line);
    g_free(line);
    app->busy = TRUE;
    set_status(app, "Pi trabalhando…");
}

static char *node_to_string(JsonNode *node) {
    if (!node) return g_strdup("");
    JsonGenerator *gen = json_generator_new();
    json_generator_set_root(gen, node);
    char *s = json_generator_to_data(gen, NULL);
    g_object_unref(gen);
    return s ? s : g_strdup("");
}

static char *truncate_str(const char *s, gsize max_chars) {
    if (!s) return g_strdup("");
    char *copy = g_strdup(s);
    if (g_utf8_strlen(copy, -1) > (glong)max_chars) {
        char *end = g_utf8_offset_to_pointer(copy, (glong)max_chars);
        *end = '\0';
        char *out = g_strdup_printf("%s…", copy);
        g_free(copy);
        return out;
    }
    return copy;
}

static char *result_text(JsonNode *result) {
    GString *out = g_string_new("");
    if (result && JSON_NODE_HOLDS_OBJECT(result)) {
        JsonArray *content = json_object_get_array_member(json_node_get_object(result), "content");
        if (content) {
            guint n = json_array_get_length(content);
            for (guint i = 0; i < n; i++) {
                JsonObject *item = json_array_get_object_element(content, i);
                const char *t = item ? json_object_get_string_member(item, "text") : NULL;
                if (t && *t) {
                    if (out->len > 0) g_string_append(out, "\n");
                    g_string_append(out, t);
                }
            }
        }
    }
    if (out->len == 0 && result) {
        char *s = node_to_string(result);
        g_string_append(out, s);
        g_free(s);
    }
    return g_string_free(out, FALSE);
}

static void ensure_assistant_bubble(ChatApp *app) {
    if (app->assistant_label) return;
    g_string_truncate(app->assistant_text, 0);
    make_bubble(app, "", FALSE, "bubble-assistant", &app->assistant_label);
}

static void on_tool_start(ChatApp *app, JsonObject *root) {
    const char *id = json_object_get_string_member(root, "toolCallId");
    const char *name = json_object_get_string_member(root, "toolName");
    JsonNode *args = json_object_get_member(root, "args");
    char *summary = NULL;
    if (args && JSON_NODE_HOLDS_OBJECT(args)) {
        const char *cmd = json_object_get_string_member(json_node_get_object(args), "command");
        if (cmd) summary = g_strdup(cmd);
    }
    if (!summary) summary = node_to_string(args);
    char *shown = truncate_str(summary, 220);
    char *text = g_strdup_printf("⚙ %s\n%s", name ? name : "tool", shown);
    GtkLabel *label = NULL;
    make_bubble(app, text, FALSE, "tool-card", &label);
    if (id && label) g_hash_table_insert(app->tools, g_strdup(id), g_object_ref(label));
    g_free(text); g_free(shown); g_free(summary);
}

static void on_tool_update(ChatApp *app, JsonObject *root) {
    const char *id = json_object_get_string_member(root, "toolCallId");
    const char *name = json_object_get_string_member(root, "toolName");
    GtkLabel *label = id ? g_hash_table_lookup(app->tools, id) : NULL;
    if (!label) return;
    char *partial = result_text(json_object_get_member(root, "partialResult"));
    char *shown = truncate_str(partial, 300);
    char *text = g_strdup_printf("⚙ %s\n%s", name ? name : "tool", shown);
    gtk_label_set_text(label, text);
    g_free(text); g_free(shown); g_free(partial);
    scroll_bottom(app);
}

static void on_tool_end(ChatApp *app, JsonObject *root) {
    const char *id = json_object_get_string_member(root, "toolCallId");
    const char *name = json_object_get_string_member(root, "toolName");
    gboolean is_error = json_object_get_boolean_member(root, "isError");
    double dur_ms = json_object_get_double_member(root, "durationMs");
    char *res = result_text(json_object_get_member(root, "result"));
    char *shown = truncate_str(res, 400);
    char *text = g_strdup_printf("%s %s (%.1fs)\n%s", is_error ? "✗" : "✓",
                                 name ? name : "tool", dur_ms / 1000.0, shown);
    GtkLabel *label = id ? g_hash_table_lookup(app->tools, id) : NULL;
    if (label) {
        gtk_label_set_text(label, text);
        g_hash_table_remove(app->tools, id);
    } else {
        make_bubble(app, text, FALSE, "tool-card", NULL);
    }
    g_free(text); g_free(shown); g_free(res);
    scroll_bottom(app);
}

static void respond_extension_cancel(ChatApp *app, JsonObject *root) {
    const char *id = json_object_get_string_member(root, "id");
    const char *method = json_object_get_string_member(root, "method");
    if (!id || !method) return;
    if (strcmp(method, "select") && strcmp(method, "confirm") &&
        strcmp(method, "input") && strcmp(method, "editor")) {
        return; /* fire-and-forget: no response expected */
    }
    JsonBuilder *b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "type");
    json_builder_add_string_value(b, "extension_ui_response");
    json_builder_set_member_name(b, "id");
    json_builder_add_string_value(b, id);
    json_builder_set_member_name(b, "cancelled");
    json_builder_add_boolean_value(b, TRUE);
    json_builder_end_object(b);
    JsonGenerator *gen = json_generator_new();
    json_generator_set_root(gen, json_builder_get_root(b));
    char *line = json_generator_to_data(gen, NULL);
    send_line(app, line);
    g_free(line);
    g_object_unref(gen);
    g_object_unref(b);
}

static gboolean handle_eof_idle(gpointer data) {
    ChatApp *app = data;
    if (g_atomic_int_get(&app->dead)) return G_SOURCE_REMOVE;
    app->busy = FALSE;
    app->assistant_label = NULL;
    set_status(app, NULL);
    if (app->to_pi) {
        add_system_message(app, "Pi encerrou. Feche a janela e abra o Ask Pi de novo.");
    }
    return G_SOURCE_REMOVE;
}

typedef struct {
    ChatApp *app;
    char *line;
} EventMsg;

static gboolean handle_event_idle(gpointer data) {
    EventMsg *msg = data;
    ChatApp *app = msg->app;
    char *line = msg->line;
    g_free(msg);
    if (g_atomic_int_get(&app->dead)) {
        g_free(line);
        return G_SOURCE_REMOVE;
    }

    JsonParser *parser = json_parser_new();
    if (json_parser_load_from_data(parser, line, -1, NULL)) {
        JsonNode *root_node = json_parser_get_root(parser);
        if (root_node && JSON_NODE_HOLDS_OBJECT(root_node)) {
            JsonObject *root = json_node_get_object(root_node);
            const char *type = json_object_get_string_member(root, "type");

            if (g_strcmp0(type, "response") == 0) {
                const char *command = json_object_get_string_member(root, "command");
                gboolean success = json_object_get_boolean_member(root, "success");
                if (g_strcmp0(command, "prompt") == 0 && !success) {
                    const char *err = json_object_get_string_member(root, "error");
                    char *text = g_strdup_printf("Erro do Pi: %s", err ? err : "falha ao enviar");
                    add_system_message(app, text);
                    g_free(text);
                    app->busy = FALSE;
                    set_status(app, NULL);
                }
            } else if (g_strcmp0(type, "agent_start") == 0) {
                app->busy = TRUE;
                set_status(app, "Pi trabalhando…");
            } else if (g_strcmp0(type, "message_update") == 0) {
                JsonObject *ame = json_object_get_object_member(root, "assistantMessageEvent");
                const char *ame_type = ame ? json_object_get_string_member(ame, "type") : NULL;
                const char *delta = ame ? json_object_get_string_member(ame, "delta") : NULL;
                if (g_strcmp0(ame_type, "text_delta") == 0 && delta) {
                    ensure_assistant_bubble(app);
                    g_string_append(app->assistant_text, delta);
                    gtk_label_set_text(app->assistant_label, app->assistant_text->str);
                    scroll_bottom(app);
                } else if (g_strcmp0(ame_type, "thinking_delta") == 0) {
                    set_status(app, "Pi pensando…");
                }
            } else if (g_strcmp0(type, "tool_execution_start") == 0) {
                on_tool_start(app, root);
                set_status(app, "Pi executando ferramenta…");
            } else if (g_strcmp0(type, "tool_execution_update") == 0) {
                on_tool_update(app, root);
            } else if (g_strcmp0(type, "tool_execution_end") == 0) {
                on_tool_end(app, root);
                set_status(app, app->busy ? "Pi trabalhando…" : NULL);
            } else if (g_strcmp0(type, "agent_settled") == 0) {
                app->busy = FALSE;
                app->assistant_label = NULL;
                set_status(app, NULL);
                gtk_widget_grab_focus(app->composer);
            } else if (g_strcmp0(type, "extension_ui_request") == 0) {
                respond_extension_cancel(app, root);
            }
        }
    }
    g_object_unref(parser);
    g_free(line);
    return G_SOURCE_REMOVE;
}

static gpointer reader_main(gpointer data) {
    ChatApp *app = data;
    char *line = NULL;
    size_t cap = 0;
    while (getline(&line, &cap, app->from_pi) != -1) {
        EventMsg *msg = g_new0(EventMsg, 1);
        msg->app = app;
        msg->line = g_strdup(line);
        g_idle_add(handle_event_idle, msg);
    }
    free(line);
    g_idle_add(handle_eof_idle, app);
    return NULL;
}

static gpointer drain_main(gpointer data) {
    FILE *errf = data;
    char *line = NULL;
    size_t cap = 0;
    while (getline(&line, &cap, errf) != -1) {
        /* Pi diagnostics: drained so the child never blocks on a full pipe. */
    }
    free(line);
    fclose(errf);
    return NULL;
}

static char *find_program(const char *name) {
    char *in_path = g_find_program_in_path(name);
    if (in_path) return in_path;
    char *local = g_build_filename(g_get_home_dir(), ".local", "bin", name, NULL);
    if (g_file_test(local, G_FILE_TEST_IS_EXECUTABLE)) return local;
    char *opt = g_build_filename("/opt/ivy", name, NULL);
    if (g_file_test(opt, G_FILE_TEST_IS_EXECUTABLE)) return opt;
    g_free(local);
    g_free(opt);
    return NULL;
}

static void ensure_pi_setup(void) {
    char *models = g_build_filename(g_get_home_dir(), ".pi", "agent", "models.json", NULL);
    gboolean exists = g_file_test(models, G_FILE_TEST_IS_REGULAR);
    g_free(models);
    if (exists) return;
    char *ivy_pi = find_program("ivy-pi");
    if (!ivy_pi) return;
    gchar *argv[] = {ivy_pi, "--setup", NULL};
    int status = 0;
    g_spawn_sync(NULL, argv, NULL,
                 G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                 NULL, NULL, NULL, NULL, &status, NULL);
    g_free(ivy_pi);
}

static gboolean spawn_pi(ChatApp *app) {
    ensure_pi_setup();
    char *pi = find_program("pi");
    if (!pi) {
        add_system_message(app, "Pi não encontrado. Instale com: "
                                "curl -fsSL https://pi.dev/install.sh | sh");
        return FALSE;
    }
    int stdin_fd = -1, stdout_fd = -1, stderr_fd = -1;
    gchar *argv[] = {pi, "--mode", "rpc", NULL};
    GError *err = NULL;
    if (!g_spawn_async_with_pipes(g_get_home_dir(), argv, NULL,
                                  G_SPAWN_DO_NOT_REAP_CHILD,
                                  NULL, NULL, &app->pid,
                                  &stdin_fd, &stdout_fd, &stderr_fd, &err)) {
        char *text = g_strdup_printf("Falha ao iniciar o Pi: %s", err ? err->message : "erro");
        add_system_message(app, text);
        g_free(text);
        if (err) g_error_free(err);
        g_free(pi);
        return FALSE;
    }
    g_free(pi);
    app->to_pi = fdopen(stdin_fd, "w");
    app->from_pi = fdopen(stdout_fd, "r");
    FILE *errf = fdopen(stderr_fd, "r");
    if (errf) g_thread_new("pi-stderr", drain_main, errf);
    g_thread_new("pi-rpc-reader", reader_main, app);
    return TRUE;
}

static char *composer_text(ChatApp *app) {
    GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(app->composer));
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buf, &start, &end);
    char *raw = gtk_text_buffer_get_text(buf, &start, &end, FALSE);
    char *trimmed = g_strstrip(raw);
    char *result = g_strdup(trimmed);
    g_free(raw);
    return result;
}

static void send_from_composer(ChatApp *app) {
    char *text = composer_text(app);
    if (!*text) {
        g_free(text);
        return;
    }
    GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(app->composer));
    gtk_text_buffer_set_text(buf, "", -1);
    send_prompt(app, text);
    g_free(text);
}

static gboolean on_composer_key(GtkWidget *widget, GdkEventKey *event, gpointer data) {
    (void)widget;
    ChatApp *app = data;
    if (event->keyval == GDK_KEY_Escape) {
        gtk_widget_destroy(app->window);
        return TRUE;
    }
    if ((event->keyval == GDK_KEY_Return || event->keyval == GDK_KEY_KP_Enter) &&
        !(event->state & GDK_SHIFT_MASK)) {
        send_from_composer(app);
        return TRUE;
    }
    return FALSE;
}

static void on_send_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    send_from_composer(data);
}

static void on_stop_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    ChatApp *app = data;
    char *line = build_command(app, "abort", NULL);
    send_line(app, line);
    g_free(line);
}

static void on_destroy(GtkWidget *widget, gpointer data) {
    (void)widget;
    ChatApp *app = data;
    g_atomic_int_set(&app->dead, 1);
    if (app->to_pi) {
        fclose(app->to_pi); /* stdin EOF = orderly Pi shutdown */
        app->to_pi = NULL;
    }
    if (app->pid > 0) {
        kill(app->pid, SIGTERM);
        g_spawn_close_pid(app->pid);
        app->pid = 0;
    }
    if (app->from_pi) fclose(app->from_pi);
    /* ChatApp and its widgets are intentionally leaked: reader/idle
       callbacks may still be queued and check app->dead first. */
}

typedef struct {
    ChatApp *app;
    char *prompt;
} InitialPrompt;

static gboolean send_initial_idle(gpointer data) {
    InitialPrompt *ip = data;
    if (!g_atomic_int_get(&ip->app->dead) && ip->prompt && *ip->prompt) {
        send_prompt(ip->app, ip->prompt);
    }
    g_free(ip->prompt);
    g_free(ip);
    return G_SOURCE_REMOVE;
}

static char *read_model_label(void) {
    char *path = g_build_filename(g_get_home_dir(), ".pi", "agent", "settings.json", NULL);
    const char *model = "auto/coding:free";
    JsonParser *parser = json_parser_new();
    if (json_parser_load_from_file(parser, path, NULL)) {
        JsonNode *root = json_parser_get_root(parser);
        if (root && JSON_NODE_HOLDS_OBJECT(root)) {
            const char *m = json_object_get_string_member(json_node_get_object(root), "defaultModel");
            if (m && *m) model = m;
        }
    }
    char *label = g_strdup_printf("Arch agent · %s", model);
    g_object_unref(parser);
    g_free(path);
    return label;
}

static GtkWidget *make_dot(const char *style_class, ChatApp *app, gboolean is_close) {
    GtkWidget *btn = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
    gtk_widget_set_size_request(btn, 12, 12);
    gtk_widget_set_valign(btn, GTK_ALIGN_CENTER);
    gtk_style_context_add_class(gtk_widget_get_style_context(btn), "dot");
    gtk_style_context_add_class(gtk_widget_get_style_context(btn), style_class);
    if (is_close) {
        g_signal_connect_swapped(btn, "clicked", G_CALLBACK(gtk_widget_destroy), app->window);
    }
    return btn;
}

static void on_composer_changed(GtkTextBuffer *buf, gpointer data) {
    ChatApp *app = data;
    if (g_atomic_int_get(&app->dead) || !app->placeholder) return;
    if (gtk_text_buffer_get_char_count(buf) == 0) {
        gtk_widget_show(app->placeholder);
    } else {
        gtk_widget_hide(app->placeholder);
    }
}

static void build_ui(ChatApp *app) {
    GtkWidget *window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    app->window = window;
    gtk_window_set_title(GTK_WINDOW(window), "Pi");
    gtk_window_set_default_size(GTK_WINDOW(window), 760, 880);

    /* Popup over the current screen (like Spotlight), not a Space window:
       layer-shell Overlay surface with an RGBA visual for translucency. */
    GdkScreen *screen = gdk_screen_get_default();
    GdkVisual *visual = gdk_screen_get_rgba_visual(screen);
    if (visual) gtk_widget_set_visual(window, visual);
    gtk_layer_init_for_window(GTK_WINDOW(window));
    gtk_layer_set_layer(GTK_WINDOW(window), GTK_LAYER_SHELL_LAYER_OVERLAY);
    gtk_layer_set_namespace(GTK_WINDOW(window), "ivy-pi-chat");
    gtk_layer_set_keyboard_mode(GTK_WINDOW(window), GTK_LAYER_SHELL_KEYBOARD_MODE_EXCLUSIVE);
    gtk_layer_set_exclusive_zone(GTK_WINDOW(window), -1);
    gtk_layer_set_anchor(GTK_WINDOW(window), GTK_LAYER_SHELL_EDGE_TOP, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(window), GTK_LAYER_SHELL_EDGE_BOTTOM, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(window), GTK_LAYER_SHELL_EDGE_LEFT, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(window), GTK_LAYER_SHELL_EDGE_RIGHT, TRUE);

    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_data(css, APP_CSS, -1, NULL);
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(),
                                              GTK_STYLE_PROVIDER(css),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(vbox), "popup-panel");
    /* Centered narrow panel: inset by margins (launchpad pattern). */
    int margin_lr = 320;
    GdkMonitor *monitor = gdk_display_get_primary_monitor(gdk_display_get_default());
    if (monitor) {
        GdkRectangle geo;
        gdk_monitor_get_geometry(monitor, &geo);
        margin_lr = (geo.width - 720) / 2;
        if (margin_lr < 16) margin_lr = 16;
        if (margin_lr > 520) margin_lr = 520;
    }
    gtk_widget_set_margin_top(vbox, 40);
    gtk_widget_set_margin_bottom(vbox, 40);
    gtk_widget_set_margin_start(vbox, margin_lr);
    gtk_widget_set_margin_end(vbox, margin_lr);
    gtk_container_add(GTK_CONTAINER(window), vbox);

    /* Header: traffic-light dots + centered title (like pi.dev/roam). */
    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_style_context_add_class(gtk_widget_get_style_context(header), "header");
    gtk_widget_set_margin_start(header, 12);
    gtk_widget_set_margin_end(header, 12);
    gtk_widget_set_margin_top(header, 10);
    gtk_widget_set_margin_bottom(header, 10);
    GtkWidget *dots = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(dots), make_dot("dot-red", app, TRUE), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(dots), make_dot("dot-yellow", app, FALSE), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(dots), make_dot("dot-green", app, FALSE), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(header), dots, FALSE, FALSE, 0);

    GtkWidget *titles = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(titles, TRUE);
    GtkWidget *title = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(title), "<b>Pi</b>");
    gtk_widget_set_halign(title, GTK_ALIGN_CENTER);
    char *model = read_model_label();
    GtkWidget *subtitle = gtk_label_new(model);
    gtk_widget_set_halign(subtitle, GTK_ALIGN_CENTER);
    gtk_style_context_add_class(gtk_widget_get_style_context(subtitle), "dim-label");
    gtk_box_pack_start(GTK_BOX(titles), title, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(titles), subtitle, FALSE, FALSE, 0);
    g_free(model);
    gtk_box_pack_start(GTK_BOX(header), titles, TRUE, TRUE, 0);
    GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_size_request(spacer, 52, 1);
    gtk_box_pack_start(GTK_BOX(header), spacer, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), header, FALSE, FALSE, 0);

    /* Messages. */
    app->scrolled = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(app->scrolled),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(app->scrolled, TRUE);
    app->messages = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_margin_top(app->messages, 10);
    gtk_widget_set_margin_bottom(app->messages, 10);
    gtk_container_add(GTK_CONTAINER(app->scrolled), app->messages);
    gtk_box_pack_start(GTK_BOX(vbox), app->scrolled, TRUE, TRUE, 0);

    /* Status line. */
    app->status = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(app->status), 0.0);
    gtk_widget_set_margin_start(app->status, 16);
    gtk_widget_set_margin_top(app->status, 2);
    gtk_style_context_add_class(gtk_widget_get_style_context(app->status), "dim-label");
    gtk_box_pack_start(GTK_BOX(vbox), app->status, FALSE, FALSE, 0);
    gtk_widget_hide(app->status);

    /* Composer. */
    GtkWidget *composer_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_margin_start(composer_row, 14);
    gtk_widget_set_margin_end(composer_row, 14);
    gtk_widget_set_margin_top(composer_row, 8);
    gtk_widget_set_margin_bottom(composer_row, 12);
    GtkWidget *composer_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(composer_box), "composer-box");
    gtk_widget_set_margin_start(composer_box, 10);
    gtk_widget_set_margin_end(composer_box, 6);
    gtk_widget_set_margin_top(composer_box, 6);
    gtk_widget_set_margin_bottom(composer_box, 6);
    gtk_widget_set_hexpand(composer_box, TRUE);
    app->composer = gtk_text_view_new();
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(app->composer), GTK_WRAP_WORD_CHAR);
    gtk_widget_set_size_request(app->composer, -1, 52);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(app->composer), 6);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(app->composer), 4);
    g_signal_connect(app->composer, "key-press-event", G_CALLBACK(on_composer_key), app);
    /* GtkTextView has no placeholder API in GTK3: overlay a dim label. */
    GtkWidget *overlay = gtk_overlay_new();
    gtk_container_add(GTK_CONTAINER(overlay), app->composer);
    GtkWidget *placeholder = gtk_label_new("Ask Pi… (ex.: Instalar o gimp)");
    gtk_widget_set_halign(placeholder, GTK_ALIGN_START);
    gtk_widget_set_valign(placeholder, GTK_ALIGN_START);
    gtk_widget_set_margin_start(placeholder, 12);
    gtk_widget_set_margin_top(placeholder, 10);
    gtk_style_context_add_class(gtk_widget_get_style_context(placeholder), "dim-label");
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), placeholder);
    app->placeholder = placeholder;
    g_signal_connect(gtk_text_view_get_buffer(GTK_TEXT_VIEW(app->composer)), "changed",
                     G_CALLBACK(on_composer_changed), app);
    gtk_box_pack_start(GTK_BOX(composer_box), overlay, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(composer_row), composer_box, TRUE, TRUE, 0);

    app->send_btn = gtk_button_new_with_label("↑");
    gtk_widget_set_size_request(app->send_btn, 40, 40);
    gtk_widget_set_valign(app->send_btn, GTK_ALIGN_CENTER);
    gtk_style_context_add_class(gtk_widget_get_style_context(app->send_btn), "send-btn");
    g_signal_connect(app->send_btn, "clicked", G_CALLBACK(on_send_clicked), app);
    gtk_box_pack_start(GTK_BOX(composer_row), app->send_btn, FALSE, FALSE, 0);

    app->stop_btn = gtk_button_new_with_label("■");
    gtk_widget_set_size_request(app->stop_btn, 40, 40);
    gtk_widget_set_valign(app->stop_btn, GTK_ALIGN_CENTER);
    gtk_style_context_add_class(gtk_widget_get_style_context(app->stop_btn), "stop-btn");
    gtk_widget_set_sensitive(app->stop_btn, FALSE);
    g_signal_connect(app->stop_btn, "clicked", G_CALLBACK(on_stop_clicked), app);
    gtk_box_pack_start(GTK_BOX(composer_row), app->stop_btn, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(vbox), composer_row, FALSE, FALSE, 0);

    g_signal_connect(window, "destroy", G_CALLBACK(on_destroy), app);
    gtk_widget_show_all(window);
    gtk_widget_hide(app->status);
    gtk_widget_hide(app->stop_btn);
    gtk_widget_grab_focus(app->composer);
}

static char *hex_decode(const char *hex) {
    size_t len = strlen(hex);
    if (len % 2 != 0) return g_strdup("");
    char *out = g_malloc(len / 2 + 1);
    for (size_t i = 0; i < len / 2; i++) {
        unsigned int byte = 0;
        if (sscanf(hex + i * 2, "%2x", &byte) != 1) byte = '?';
        out[i] = (char)byte;
    }
    out[len / 2] = '\0';
    return out;
}

static char *clean_prompt(char *prompt) {
    char *p = g_strstrip(prompt);
    const char *prefixes[] = {"@pamela ", "@pi ", "pamela ", "$", NULL};
    for (int i = 0; prefixes[i]; i++) {
        gsize n = strlen(prefixes[i]);
        if (g_ascii_strncasecmp(p, prefixes[i], n) == 0 &&
            (p[n] == '\0' || g_ascii_isspace((unsigned char)p[n]))) {
            char *rest = g_strstrip(g_strdup(p + n));
            g_free(prompt);
            return rest;
        }
    }
    return p;
}

static char *parse_prompt_argv(int argc, char **argv) {
    GString *out = g_string_new("");
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--hex") == 0 && i + 1 < argc) {
            char *decoded = hex_decode(argv[++i]);
            if (out->len > 0) g_string_append(out, " ");
            g_string_append(out, decoded);
            g_free(decoded);
        } else {
            if (out->len > 0) g_string_append(out, " ");
            g_string_append(out, argv[i]);
        }
    }
    char *prompt = g_string_free(out, FALSE);
    return clean_prompt(prompt);
}

int main(int argc, char **argv) {
    gtk_init(&argc, &argv);

    ChatApp *app = g_new0(ChatApp, 1);
    app->assistant_text = g_string_new("");
    app->tools = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);
    app->pid = 0;

    char *initial = parse_prompt_argv(argc, argv);

    build_ui(app);
    if (!spawn_pi(app)) {
        /* error bubble already shown */
    }
    if (initial && *initial) {
        InitialPrompt *ip = g_new0(InitialPrompt, 1);
        ip->app = app;
        ip->prompt = initial;
        initial = NULL;
        g_timeout_add(500, send_initial_idle, ip);
    }
    g_free(initial);

    gtk_main();
    return 0;
}
