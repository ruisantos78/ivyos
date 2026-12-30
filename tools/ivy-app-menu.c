/*
 * ivy-app-menu — Menu compacto do aplicativo ativo estilo macOS para o Ivy.
 * Dropdown escuro translúcido com submenus (Arquivo/Terminal, Editar,
 * Visualizar, Janela e Fechar <App>) via GTK3 + gtk-layer-shell.
 *
 * Compilar:
 *   gcc -O2 -Wall -Wextra tools/ivy-app-menu.c -o target/release/ivy-app-menu \
 *       $(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0)
 */

#define _GNU_SOURCE

#include <ctype.h>
#include <errno.h>
#include <gdk/gdkkeysyms.h>
#include <glib-unix.h>
#include <gtk-layer-shell.h>
#include <gtk/gtk.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef enum {
    PROFILE_GENERIC = 0,
    PROFILE_BROWSER = 1,
    PROFILE_TERMINAL = 2,
} AppProfile;

typedef enum {
    CAT_FILE = 0,
    CAT_EDIT = 1,
    CAT_VIEW = 2,
    CAT_WINDOW = 3,
    CAT_COUNT = 4,
} MenuCategory;

typedef struct {
    const char *label;
    const char *shortcut;
    const char *cmd; /* NULL = separador */
} MenuItemDef;

typedef struct {
    GtkWidget *window;
    GtkWidget *row_box;
    GtkWidget *main_menu;
    GtkWidget *sub_menu;
    GtkWidget *cat_btns[CAT_COUNT];

    AppProfile profile;
    gboolean has_app;
    gboolean is_fullscreen;
    char display_name[128];
    const char *action_cmd;
    int active_cat;
} AppMenu;

static char *pidfile_path(void) {
    const char *runtime_dir = g_get_user_runtime_dir();
    if (runtime_dir && *runtime_dir) {
        return g_build_filename(runtime_dir, "ivy-app-menu.pid", NULL);
    }
    return g_strdup_printf("/tmp/ivy-app-menu-%lu.pid", (unsigned long)getuid());
}

static gboolean pid_is_app_menu(pid_t pid) {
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
        if (strcmp(comm, "ivy-app-menu") == 0) {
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
    if (scanned == 1 && pid_is_app_menu((pid_t)raw_pid)) {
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

static AppProfile classify_profile(const char *app_id) {
    if (!app_id || !*app_id) {
        return PROFILE_GENERIC;
    }
    char *lower = g_ascii_strdown(app_id, -1);
    AppProfile profile = PROFILE_GENERIC;

    if (strcmp(lower, "foot") == 0 || strcmp(lower, "footclient") == 0 ||
        strcmp(lower, "alacritty") == 0 || strcmp(lower, "kitty") == 0 ||
        strcmp(lower, "wezterm") == 0 ||
        strcmp(lower, "org.wezfurlong.wezterm") == 0 ||
        strcmp(lower, "com.mitchellh.ghostty") == 0 ||
        strcmp(lower, "ghostty") == 0 ||
        strcmp(lower, "org.gnome.terminal") == 0) {
        profile = PROFILE_TERMINAL;
    } else if (strstr(lower, "chrome") != NULL ||
               strstr(lower, "chromium") != NULL ||
               strcmp(lower, "brave-browser") == 0 ||
               strcmp(lower, "firefox") == 0 ||
               strcmp(lower, "firefox-esr") == 0 ||
               strcmp(lower, "librewolf") == 0 ||
               strcmp(lower, "zen") == 0 ||
               strcmp(lower, "zen-alpha") == 0 ||
               strcmp(lower, "vivaldi-stable") == 0 ||
               strcmp(lower, "microsoft-edge") == 0 ||
               strcmp(lower, "opera") == 0) {
        profile = PROFILE_BROWSER;
    }

    g_free(lower);
    return profile;
}

static void query_active_app(AppMenu *am) {
    am->profile = PROFILE_GENERIC;
    am->has_app = TRUE;
    am->is_fullscreen = FALSE;
    snprintf(am->display_name, sizeof(am->display_name), "Aplicativo");

    gchar *argv[] = {"sh", "-c", "ivy ctl active-app", NULL};
    gchar *out = NULL;
    gint status = 0;
    if (!g_spawn_sync(NULL, argv, NULL,
                      G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL,
                      NULL, NULL, &out, NULL, &status, NULL) ||
        status != 0 || !out) {
        g_free(out);
        return;
    }

    g_strchomp(out);
    if (out[0] == '\0') {
        g_free(out);
        return;
    }

    char **parts = g_strsplit(out, "\t", 4);
    const char *app_id = parts[0] ? parts[0] : "";
    const char *display = (parts[0] && parts[1]) ? parts[1] : "";
    const char *fs_str = (parts[0] && parts[1] && parts[2]) ? parts[2] : "0";

    if (strcmp(app_id, "NONE") == 0) {
        am->has_app = FALSE;
        snprintf(am->display_name, sizeof(am->display_name), "Ivy");
    } else {
        am->has_app = TRUE;
        am->profile = classify_profile(app_id);
        am->is_fullscreen = (strcmp(fs_str, "1") == 0);
        if (display[0] != '\0') {
            snprintf(am->display_name, sizeof(am->display_name), "%s", display);
        }
    }

    g_strfreev(parts);
    g_free(out);
}

static void clear_container(GtkContainer *container) {
    GList *children = gtk_container_get_children(container);
    for (GList *l = children; l != NULL; l = l->next) {
        gtk_widget_destroy(GTK_WIDGET(l->data));
    }
    g_list_free(children);
}

static GtkWidget *make_separator(void) {
    GtkWidget *sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_style_context_add_class(gtk_widget_get_style_context(sep), "am-sep");
    return sep;
}

static GtkWidget *make_menu_item(const char *label, const char *shortcut, gboolean danger) {
    GtkWidget *btn = gtk_button_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(btn), "am-item");
    if (danger) {
        gtk_style_context_add_class(gtk_widget_get_style_context(btn), "danger");
    }
    gtk_widget_add_events(btn, GDK_ENTER_NOTIFY_MASK);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    GtkWidget *lbl = gtk_label_new(label);
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0);
    gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(lbl), "am-label");
    gtk_box_pack_start(GTK_BOX(box), lbl, TRUE, TRUE, 0);

    if (shortcut && shortcut[0] != '\0') {
        GtkWidget *sc = gtk_label_new(shortcut);
        gtk_style_context_add_class(gtk_widget_get_style_context(sc), "am-shortcut");
        gtk_box_pack_end(GTK_BOX(box), sc, FALSE, FALSE, 0);
    }

    gtk_container_add(GTK_CONTAINER(btn), box);
    return btn;
}

static void on_action_clicked(GtkButton *btn, gpointer user_data) {
    AppMenu *am = user_data;
    const char *cmd = g_object_get_data(G_OBJECT(btn), "ivy-cmd");
    if (cmd && cmd[0] != '\0') {
        am->action_cmd = cmd;
    }
    gtk_widget_hide(am->window);
    gtk_main_quit();
}

static const MenuItemDef *category_items(const AppMenu *am, int cat, size_t *out_len) {
    static const MenuItemDef browser_file[] = {
        {"Nova aba", "⌘T", "file new-tab"},
        {"Nova janela", "⌘N", "file new-window"},
        {"Reabrir aba", "⇧⌘T", "file reopen-tab"},
        {NULL, NULL, NULL},
        {"Abrir arquivo", "⌘O", "file open"},
        {"Salvar página", "⌘S", "file save"},
        {"Imprimir", "⌘P", "file print"},
        {NULL, NULL, NULL},
        {"Fechar aba", "⌘W", "file close-tab"},
    };
    static const MenuItemDef browser_edit[] = {
        {"Desfazer", "⌘Z", "edit undo"},
        {"Refazer", "⇧⌘Z", "edit redo"},
        {NULL, NULL, NULL},
        {"Recortar", "⌘X", "edit cut"},
        {"Copiar", "⌘C", "edit copy"},
        {"Colar", "⌘V", "edit paste"},
        {"Selecionar tudo", "⌘A", "edit select-all"},
        {NULL, NULL, NULL},
        {"Buscar", "⌘F", "edit find"},
    };
    static const MenuItemDef browser_view[] = {
        {"Recarregar", "⌘R", "view reload"},
        {NULL, NULL, NULL},
        {"Aumentar zoom", "⌘+", "view zoom-in"},
        {"Diminuir zoom", "⌘-", "view zoom-out"},
        {"Tamanho real", "⌘0", "view zoom-reset"},
        {NULL, NULL, NULL},
        {"Ferramentas do Dev", "⇧⌘I", "view devtools"},
    };
    static const MenuItemDef term_file[] = {
        {"Nova janela", "⌘N", "file new-window"},
    };
    static const MenuItemDef term_edit[] = {
        {"Copiar", "⌘C", "edit copy"},
        {"Colar", "⌘V", "edit paste"},
        {NULL, NULL, NULL},
        {"Buscar no histórico", "⌘F", "edit find"},
    };
    static const MenuItemDef term_view[] = {
        {"Aumentar fonte", "⌘+", "view zoom-in"},
        {"Diminuir fonte", "⌘-", "view zoom-out"},
        {"Tamanho real", "⌘0", "view zoom-reset"},
    };
    static const MenuItemDef gen_file[] = {
        {"Nova janela", "⌘N", "file new-window"},
        {"Nova aba", "⌘T", "file new-tab"},
        {NULL, NULL, NULL},
        {"Abrir", "⌘O", "file open"},
        {"Salvar", "⌘S", "file save"},
        {"Imprimir", "⌘P", "file print"},
        {NULL, NULL, NULL},
        {"Fechar aba", "⌘W", "file close-tab"},
    };
    static const MenuItemDef gen_edit[] = {
        {"Desfazer", "⌘Z", "edit undo"},
        {"Refazer", "⇧⌘Z", "edit redo"},
        {NULL, NULL, NULL},
        {"Recortar", "⌘X", "edit cut"},
        {"Copiar", "⌘C", "edit copy"},
        {"Colar", "⌘V", "edit paste"},
        {"Selecionar tudo", "⌘A", "edit select-all"},
        {NULL, NULL, NULL},
        {"Buscar", "⌘F", "edit find"},
    };
    static const MenuItemDef gen_view[] = {
        {"Aumentar zoom", "⌘+", "view zoom-in"},
        {"Diminuir zoom", "⌘-", "view zoom-out"},
        {"Tamanho real", "⌘0", "view zoom-reset"},
    };
    static const MenuItemDef common_window[] = {
        {"Minimizar", "⌘M", "window minimize"},
        {"Mission Control", "F3", "window overview"},
    };

    switch (cat) {
    case CAT_FILE:
        if (am->profile == PROFILE_TERMINAL) {
            *out_len = G_N_ELEMENTS(term_file);
            return term_file;
        }
        if (am->profile == PROFILE_BROWSER) {
            *out_len = G_N_ELEMENTS(browser_file);
            return browser_file;
        }
        *out_len = G_N_ELEMENTS(gen_file);
        return gen_file;
    case CAT_EDIT:
        if (am->profile == PROFILE_TERMINAL) {
            *out_len = G_N_ELEMENTS(term_edit);
            return term_edit;
        }
        if (am->profile == PROFILE_BROWSER) {
            *out_len = G_N_ELEMENTS(browser_edit);
            return browser_edit;
        }
        *out_len = G_N_ELEMENTS(gen_edit);
        return gen_edit;
    case CAT_VIEW:
        if (am->profile == PROFILE_TERMINAL) {
            *out_len = G_N_ELEMENTS(term_view);
            return term_view;
        }
        if (am->profile == PROFILE_BROWSER) {
            *out_len = G_N_ELEMENTS(browser_view);
            return browser_view;
        }
        *out_len = G_N_ELEMENTS(gen_view);
        return gen_view;
    case CAT_WINDOW:
    default:
        *out_len = G_N_ELEMENTS(common_window);
        return common_window;
    }
}

static void clear_active_cat_highlight(AppMenu *am) {
    for (int i = 0; i < CAT_COUNT; i++) {
        if (am->cat_btns[i]) {
            gtk_style_context_remove_class(
                gtk_widget_get_style_context(am->cat_btns[i]), "active");
        }
    }
}

static void hide_submenu(AppMenu *am) {
    am->active_cat = -1;
    clear_active_cat_highlight(am);
    gtk_widget_hide(am->sub_menu);
}

static gboolean category_has_commands(const AppMenu *am, int cat) {
    if (cat < 0 || cat >= CAT_COUNT) {
        return FALSE;
    }
    size_t count = 0;
    const MenuItemDef *items = category_items(am, cat, &count);
    for (size_t i = 0; i < count; i++) {
        if (items[i].cmd != NULL) {
            return TRUE;
        }
    }
    if (cat == CAT_VIEW && am->has_app) {
        return TRUE;
    }
    return FALSE;
}

static void show_child_cb(GtkWidget *widget, gpointer user_data) {
    (void)user_data;
    gtk_widget_show_all(widget);
}

static void show_submenu_for(AppMenu *am, int cat) {
    if (cat < 0 || cat >= CAT_COUNT || !am->cat_btns[cat]) {
        hide_submenu(am);
        return;
    }

    clear_active_cat_highlight(am);
    gtk_style_context_add_class(
        gtk_widget_get_style_context(am->cat_btns[cat]), "active");
    am->active_cat = cat;

    clear_container(GTK_CONTAINER(am->sub_menu));

    size_t count = 0;
    const MenuItemDef *items = category_items(am, cat, &count);
    gboolean has_items = FALSE;
    for (size_t i = 0; i < count; i++) {
        if (!items[i].cmd) {
            gtk_box_pack_start(GTK_BOX(am->sub_menu), make_separator(), FALSE, FALSE, 0);
        } else {
            GtkWidget *btn = make_menu_item(items[i].label, items[i].shortcut, FALSE);
            g_object_set_data(G_OBJECT(btn), "ivy-cmd", (gpointer)items[i].cmd);
            g_signal_connect(btn, "clicked", G_CALLBACK(on_action_clicked), am);
            gtk_box_pack_start(GTK_BOX(am->sub_menu), btn, FALSE, FALSE, 0);
            has_items = TRUE;
        }
    }

    if (cat == CAT_VIEW && am->has_app) {
        gtk_box_pack_start(GTK_BOX(am->sub_menu), make_separator(), FALSE, FALSE, 0);
        const char *fs_label = am->is_fullscreen ? "Sair da tela cheia" : "Tela cheia";
        GtkWidget *fs_btn = make_menu_item(fs_label, "", FALSE);
        g_object_set_data(G_OBJECT(fs_btn), "ivy-cmd", (gpointer)"view toggle-fullscreen");
        g_signal_connect(fs_btn, "clicked", G_CALLBACK(on_action_clicked), am);
        gtk_box_pack_start(GTK_BOX(am->sub_menu), fs_btn, FALSE, FALSE, 0);
        has_items = TRUE;
    }

    if (!has_items) {
        hide_submenu(am);
        return;
    }

    gint y = 0;
    if (gtk_widget_translate_coordinates(am->cat_btns[cat], am->main_menu, 0, 0, NULL, &y)) {
        gtk_widget_set_margin_top(am->sub_menu, y > 6 ? y - 6 : 0);
    } else {
        gtk_widget_set_margin_top(am->sub_menu, 0);
    }

    /* sub_menu has no_show_all=TRUE so show_all() on it would be a no-op. */
    gtk_container_foreach(GTK_CONTAINER(am->sub_menu), show_child_cb, NULL);
    gtk_widget_show(am->sub_menu);
}

static gboolean on_cat_enter(GtkWidget *widget, GdkEventCrossing *event, gpointer user_data) {
    (void)event;
    AppMenu *am = user_data;
    int cat = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(widget), "ivy-cat"));
    show_submenu_for(am, cat);
    return FALSE;
}

static void on_cat_clicked(GtkButton *btn, gpointer user_data) {
    AppMenu *am = user_data;
    int cat = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "ivy-cat"));
    if (am->active_cat == cat && gtk_widget_get_visible(am->sub_menu)) {
        hide_submenu(am);
    } else {
        show_submenu_for(am, cat);
    }
}

static gboolean on_close_enter(GtkWidget *widget, GdkEventCrossing *event, gpointer user_data) {
    (void)widget;
    (void)event;
    AppMenu *am = user_data;
    hide_submenu(am);
    return FALSE;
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

static gboolean widget_contains_point(GtkWidget *root, GtkWidget *target, double x, double y) {
    if (!target || !gtk_widget_get_visible(target)) {
        return FALSE;
    }
    gint px = 0, py = 0;
    if (gtk_widget_translate_coordinates(root, target, (gint)x, (gint)y, &px, &py)) {
        GtkAllocation alloc;
        gtk_widget_get_allocation(target, &alloc);
        return (px >= 0 && py >= 0 && px < alloc.width && py < alloc.height);
    }
    return FALSE;
}

static gboolean on_backdrop_button_press(GtkWidget *widget, GdkEventButton *event, gpointer user_data) {
    AppMenu *am = user_data;
    if (event->button != 1) {
        return FALSE;
    }
    if (widget_contains_point(widget, am->main_menu, event->x, event->y) ||
        widget_contains_point(widget, am->sub_menu, event->x, event->y)) {
        return FALSE;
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
        ".am-panel {"
        "  background-color: rgba(30, 30, 36, 0.94);"
        "  border: 1px solid rgba(255, 255, 255, 0.14);"
        "  border-radius: 10px;"
        "  padding: 6px;"
        "  box-shadow: 0 10px 28px rgba(0, 0, 0, 0.45);"
        "}"
        ".am-item {"
        "  background-color: transparent;"
        "  background-image: none;"
        "  border: none;"
        "  border-radius: 6px;"
        "  padding: 6px 12px;"
        "  box-shadow: none;"
        "  color: #ececf1;"
        "  transition: background-color 80ms ease;"
        "}"
        ".am-item:hover,"
        ".am-item.active {"
        "  background-color: #0a84ff;"
        "  color: #ffffff;"
        "}"
        ".am-item.danger:hover {"
        "  background-color: rgba(255, 95, 87, 0.85);"
        "  color: #ffffff;"
        "}"
        ".am-label {"
        "  font-size: 13px;"
        "  font-weight: 500;"
        "  color: inherit;"
        "}"
        ".am-shortcut {"
        "  font-size: 12px;"
        "  font-weight: 500;"
        "  color: #9898a3;"
        "}"
        ".am-item:hover .am-shortcut,"
        ".am-item.active .am-shortcut {"
        "  color: rgba(255, 255, 255, 0.92);"
        "}"
        ".am-sep {"
        "  min-height: 1px;"
        "  margin: 5px 10px;"
        "  background-color: rgba(255, 255, 255, 0.14);"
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

    AppMenu am = {0};
    am.active_cat = -1;
    query_active_app(&am);

    am.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(am.window), "Ivy App Menu");
    gtk_widget_set_app_paintable(am.window, TRUE);
    GdkScreen *screen = gtk_widget_get_screen(am.window);
    GdkVisual *visual = gdk_screen_get_rgba_visual(screen);
    if (visual) {
        gtk_widget_set_visual(am.window, visual);
    }

    gtk_layer_init_for_window(GTK_WINDOW(am.window));
    gtk_layer_set_layer(GTK_WINDOW(am.window), GTK_LAYER_SHELL_LAYER_OVERLAY);
    gtk_layer_set_namespace(GTK_WINDOW(am.window), "ivy-app-menu");
    gtk_layer_set_keyboard_mode(GTK_WINDOW(am.window), GTK_LAYER_SHELL_KEYBOARD_MODE_EXCLUSIVE);
    gtk_layer_set_exclusive_zone(GTK_WINDOW(am.window), -1);
    gtk_layer_set_anchor(GTK_WINDOW(am.window), GTK_LAYER_SHELL_EDGE_TOP, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(am.window), GTK_LAYER_SHELL_EDGE_BOTTOM, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(am.window), GTK_LAYER_SHELL_EDGE_LEFT, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(am.window), GTK_LAYER_SHELL_EDGE_RIGHT, TRUE);

    GtkWidget *backdrop = gtk_event_box_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(backdrop), "backdrop");
    gtk_container_add(GTK_CONTAINER(am.window), backdrop);

    am.row_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_set_halign(am.row_box, GTK_ALIGN_START);
    gtk_widget_set_valign(am.row_box, GTK_ALIGN_START);
    gtk_widget_set_margin_top(am.row_box, 32);
    gtk_widget_set_margin_start(am.row_box, 42);
    gtk_container_add(GTK_CONTAINER(backdrop), am.row_box);

    am.main_menu = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    gtk_widget_set_size_request(am.main_menu, 205, -1);
    gtk_widget_set_valign(am.main_menu, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(am.main_menu), "am-panel");
    gtk_box_pack_start(GTK_BOX(am.row_box), am.main_menu, FALSE, FALSE, 0);

    const char *cat_labels[CAT_COUNT] = {
        am.profile == PROFILE_TERMINAL ? "Terminal" : "Arquivo",
        "Editar",
        "Visualizar",
        "Janela",
    };

    for (int i = 0; i < CAT_COUNT; i++) {
        if (!category_has_commands(&am, i)) {
            am.cat_btns[i] = NULL;
            continue;
        }
        GtkWidget *btn = make_menu_item(cat_labels[i], "›", FALSE);
        g_object_set_data(G_OBJECT(btn), "ivy-cat", GINT_TO_POINTER(i));
        g_signal_connect(btn, "enter-notify-event", G_CALLBACK(on_cat_enter), &am);
        g_signal_connect(btn, "clicked", G_CALLBACK(on_cat_clicked), &am);
        am.cat_btns[i] = btn;
        gtk_box_pack_start(GTK_BOX(am.main_menu), btn, FALSE, FALSE, 0);
    }

    if (am.has_app) {
        gtk_box_pack_start(GTK_BOX(am.main_menu), make_separator(), FALSE, FALSE, 0);
        char close_label[160];
        snprintf(close_label, sizeof(close_label), "Fechar %s", am.display_name);
        GtkWidget *close_btn = make_menu_item(close_label, "⌘Q", TRUE);
        g_object_set_data(G_OBJECT(close_btn), "ivy-cmd", (gpointer)"close-focused");
        g_signal_connect(close_btn, "enter-notify-event", G_CALLBACK(on_close_enter), &am);
        g_signal_connect(close_btn, "clicked", G_CALLBACK(on_action_clicked), &am);
        gtk_box_pack_start(GTK_BOX(am.main_menu), close_btn, FALSE, FALSE, 0);
    }

    am.sub_menu = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    gtk_widget_set_size_request(am.sub_menu, 230, -1);
    gtk_widget_set_valign(am.sub_menu, GTK_ALIGN_START);
    gtk_widget_set_no_show_all(am.sub_menu, TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(am.sub_menu), "am-panel");
    gtk_box_pack_start(GTK_BOX(am.row_box), am.sub_menu, FALSE, FALSE, 0);

    g_signal_connect(am.window, "destroy", G_CALLBACK(gtk_main_quit), NULL);
    g_signal_connect(am.window, "key-press-event", G_CALLBACK(on_key_press), &am);
    g_signal_connect(backdrop, "button-press-event", G_CALLBACK(on_backdrop_button_press), &am);

    gtk_widget_show_all(am.window);
    gtk_main();

    unlink(pid_path);
    g_free(pid_path);
    if (am.action_cmd != NULL) {
        char cmd[256];
        snprintf(cmd, sizeof(cmd), "exec ivy ctl %s", am.action_cmd);
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
    }
    return 0;
}
