/* Ivy Askpass — native dark GTK3 password prompt for SUDO_ASKPASS / SSH_ASKPASS.
 *
 * Launched by `sudo -A` (for example from Pamela's Pi bash tool).
 * Prints the entered password to stdout and exits 0 on submit, or exits 1
 * with no output when cancelled / closed / Esc pressed.
 */
#define _GNU_SOURCE
#include <gtk/gtk.h>
#include <gtk-layer-shell.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    GtkWidget *window;
    GtkWidget *entry;
    int exit_code;
} AskApp;

static const char *ASK_CSS =
    "window { background-color: rgba(18, 18, 24, 0.72); }"
    ".ask-panel { background-color: rgba(28, 28, 34, 0.97);"
    "  border: 1px solid rgba(255, 255, 255, 0.16); border-radius: 16px;"
    "  padding: 20px 22px;"
    "  box-shadow: 0 18px 50px rgba(0, 0, 0, 0.55); }"
    ".ask-title { color: #ececf1; font-size: 15px; font-weight: bold; }"
    ".ask-prompt { color: #b5b5c0; font-size: 12px; }"
    ".ask-cmd { background: rgba(0, 0, 0, 0.42); color: #7ee2a0;"
    "  border: 1px solid rgba(255, 255, 255, 0.12); border-radius: 10px;"
    "  padding: 8px 12px; font-family: monospace; font-size: 12px; }"
    ".ask-entry { background: rgba(255, 255, 255, 0.08);"
    "  border: 1px solid rgba(255, 255, 255, 0.18); border-radius: 10px;"
    "  color: #ececf1; padding: 8px 12px; font-size: 13px; caret-color: #ececf1; }"
    ".ask-entry:focus { border-color: #1B5E34; }"
    ".btn-cancel { background: rgba(255, 255, 255, 0.10); color: #ececf1;"
    "  border: 1px solid rgba(255, 255, 255, 0.14); border-radius: 10px;"
    "  padding: 7px 16px; }"
    ".btn-cancel:hover { background: rgba(255, 255, 255, 0.16); }"
    ".btn-ok { background: #1B5E34; color: #ffffff; border: none;"
    "  border-radius: 10px; padding: 7px 18px; font-weight: bold; }"
    ".btn-ok:hover { background: #227340; }";

static void submit_password(AskApp *app) {
    const char *pw = gtk_entry_get_text(GTK_ENTRY(app->entry));
    size_t len = pw ? strlen(pw) : 0;
    if (len > 0) {
        fwrite(pw, 1, len, stdout);
    }
    fputc('\n', stdout);
    fflush(stdout);
    gtk_entry_set_text(GTK_ENTRY(app->entry), "");
    app->exit_code = 0;
    gtk_main_quit();
}

static void cancel_prompt(AskApp *app) {
    gtk_entry_set_text(GTK_ENTRY(app->entry), "");
    app->exit_code = 1;
    gtk_main_quit();
}

static void on_ok_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    submit_password(data);
}

static void on_cancel_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    cancel_prompt(data);
}

static void on_entry_activate(GtkEntry *entry, gpointer data) {
    (void)entry;
    submit_password(data);
}

static gboolean on_key_press(GtkWidget *widget, GdkEventKey *event, gpointer data) {
    (void)widget;
    if (event->keyval == GDK_KEY_Escape) {
        cancel_prompt(data);
        return TRUE;
    }
    return FALSE;
}

static void on_destroy(GtkWidget *widget, gpointer data) {
    (void)widget;
    AskApp *app = data;
    if (app->exit_code < 0) app->exit_code = 1;
    gtk_main_quit();
}

int main(int argc, char **argv) {
    g_set_prgname("ivy-askpass");
    g_set_application_name("Ivy Authentication");
    gtk_init(&argc, &argv);

    const char *prompt_text = (argc > 1 && argv[1] && *argv[1])
        ? argv[1]
        : "Enter your password to authorize this command:";

    AskApp app = { .window = NULL, .entry = NULL, .exit_code = -1 };

    GtkWidget *window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    app.window = window;
    gtk_window_set_title(GTK_WINDOW(window), "Authentication Required");
    gtk_window_set_decorated(GTK_WINDOW(window), FALSE);
    gtk_window_set_resizable(GTK_WINDOW(window), FALSE);
    gtk_window_set_position(GTK_WINDOW(window), GTK_WIN_POS_CENTER);

    GdkScreen *screen = gdk_screen_get_default();
    GdkVisual *visual = gdk_screen_get_rgba_visual(screen);
    if (visual) gtk_widget_set_visual(window, visual);

    if (gtk_layer_is_supported()) {
        gtk_layer_init_for_window(GTK_WINDOW(window));
        gtk_layer_set_layer(GTK_WINDOW(window), GTK_LAYER_SHELL_LAYER_OVERLAY);
        gtk_layer_set_namespace(GTK_WINDOW(window), "ivy-askpass");
        gtk_layer_set_keyboard_mode(GTK_WINDOW(window), GTK_LAYER_SHELL_KEYBOARD_MODE_EXCLUSIVE);
        gtk_layer_set_exclusive_zone(GTK_WINDOW(window), -1);
        gtk_layer_set_anchor(GTK_WINDOW(window), GTK_LAYER_SHELL_EDGE_TOP, TRUE);
        gtk_layer_set_anchor(GTK_WINDOW(window), GTK_LAYER_SHELL_EDGE_BOTTOM, TRUE);
        gtk_layer_set_anchor(GTK_WINDOW(window), GTK_LAYER_SHELL_EDGE_LEFT, TRUE);
        gtk_layer_set_anchor(GTK_WINDOW(window), GTK_LAYER_SHELL_EDGE_RIGHT, TRUE);
    }

    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_data(css, ASK_CSS, -1, NULL);
    gtk_style_context_add_provider_for_screen(screen,
                                              GTK_STYLE_PROVIDER(css),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_halign(outer, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(outer, GTK_ALIGN_CENTER);
    gtk_container_add(GTK_CONTAINER(window), outer);

    GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_style_context_add_class(gtk_widget_get_style_context(panel), "ask-panel");
    gtk_widget_set_size_request(panel, 400, -1);
    gtk_box_pack_start(GTK_BOX(outer), panel, FALSE, FALSE, 0);

    GtkWidget *title = gtk_label_new("Authentication required");
    gtk_label_set_xalign(GTK_LABEL(title), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(title), "ask-title");
    gtk_box_pack_start(GTK_BOX(panel), title, FALSE, FALSE, 0);

    GtkWidget *prompt = gtk_label_new(prompt_text);
    gtk_label_set_line_wrap(GTK_LABEL(prompt), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(prompt), 50);
    gtk_label_set_xalign(GTK_LABEL(prompt), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(prompt), "ask-prompt");
    gtk_box_pack_start(GTK_BOX(panel), prompt, FALSE, FALSE, 0);

    const char *ask_cmd = g_getenv("IVY_ASKPASS_CMD");
    if (ask_cmd && *ask_cmd) {
        GtkWidget *cmd_lbl = gtk_label_new(ask_cmd);
        gtk_label_set_line_wrap(GTK_LABEL(cmd_lbl), TRUE);
        gtk_label_set_line_wrap_mode(GTK_LABEL(cmd_lbl), PANGO_WRAP_WORD_CHAR);
        gtk_label_set_max_width_chars(GTK_LABEL(cmd_lbl), 52);
        gtk_label_set_selectable(GTK_LABEL(cmd_lbl), TRUE);
        gtk_label_set_xalign(GTK_LABEL(cmd_lbl), 0.0);
        gtk_style_context_add_class(gtk_widget_get_style_context(cmd_lbl), "ask-cmd");
        gtk_box_pack_start(GTK_BOX(panel), cmd_lbl, FALSE, FALSE, 0);
    }

    app.entry = gtk_entry_new();
    gtk_entry_set_visibility(GTK_ENTRY(app.entry), FALSE);
    gtk_entry_set_input_purpose(GTK_ENTRY(app.entry), GTK_INPUT_PURPOSE_PASSWORD);
    gtk_entry_set_placeholder_text(GTK_ENTRY(app.entry), "Password");
    gtk_style_context_add_class(gtk_widget_get_style_context(app.entry), "ask-entry");
    g_signal_connect(app.entry, "activate", G_CALLBACK(on_entry_activate), &app);
    gtk_box_pack_start(GTK_BOX(panel), app.entry, FALSE, FALSE, 0);

    GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_halign(buttons, GTK_ALIGN_END);
    gtk_widget_set_margin_top(buttons, 4);

    GtkWidget *cancel_btn = gtk_button_new_with_label("Cancel");
    gtk_style_context_add_class(gtk_widget_get_style_context(cancel_btn), "btn-cancel");
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_clicked), &app);
    gtk_box_pack_start(GTK_BOX(buttons), cancel_btn, FALSE, FALSE, 0);

    GtkWidget *ok_btn = gtk_button_new_with_label("Unlock");
    gtk_style_context_add_class(gtk_widget_get_style_context(ok_btn), "btn-ok");
    g_signal_connect(ok_btn, "clicked", G_CALLBACK(on_ok_clicked), &app);
    gtk_box_pack_start(GTK_BOX(buttons), ok_btn, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(panel), buttons, FALSE, FALSE, 0);

    g_signal_connect(window, "key-press-event", G_CALLBACK(on_key_press), &app);
    g_signal_connect(window, "destroy", G_CALLBACK(on_destroy), &app);

    gtk_widget_show_all(window);
    gtk_widget_grab_focus(app.entry);
    gtk_main();

    return app.exit_code == 0 ? 0 : 1;
}
