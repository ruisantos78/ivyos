/*
 * ivy-launchpad — Central de aplicativos estilo Launchpad (macOS) para o Ivy.
 * Overlay fullscreen via GTK3 + gtk-layer-shell + GIO.
 *
 * Compilar:
 *   gcc -O2 -Wall -Wextra tools/ivy-launchpad.c -o target/release/ivy-launchpad \
 *       $(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0 gio-unix-2.0)
 */

#define _GNU_SOURCE

#include <errno.h>
#include <gdk/gdkkeysyms.h>
#include <gio/gdesktopappinfo.h>
#include <gio/gio.h>
#include <glib-unix.h>
#include <gtk-layer-shell.h>
#include <gtk/gtk.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    GAppInfo *info;
    char *display_name;
    char *search_blob;
} AppEntry;

typedef struct {
    GtkWidget *window;
    GtkWidget *search_entry;
    GtkWidget *flow_box;
    GtkWidget *scrolled;
    GtkWidget *content_box;
    GPtrArray *entries; /* AppEntry* */
    char *query_lower;
} LaunchpadApp;

static char *pidfile_path(void) {
    const char *runtime_dir = g_get_user_runtime_dir();
    if (runtime_dir && *runtime_dir) {
        return g_build_filename(runtime_dir, "ivy-launchpad.pid", NULL);
    }
    return g_strdup_printf("/tmp/ivy-launchpad-%lu.pid", (unsigned long)getuid());
}

static gboolean pid_is_launchpad(pid_t pid) {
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
        if (strcmp(comm, "ivy-launchpad") == 0) {
            ok = TRUE;
        }
    }
    fclose(f);
    return ok;
}

/* Retorna TRUE se havia uma instância ativa e ela foi sinalizada para fechar. */
static gboolean toggle_existing_instance(const char *pid_path) {
    FILE *f = fopen(pid_path, "r");
    if (!f) {
        return FALSE;
    }
    long raw_pid = 0;
    int scanned = fscanf(f, "%ld", &raw_pid);
    fclose(f);
    if (scanned == 1 && pid_is_launchpad((pid_t)raw_pid)) {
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

static void app_entry_free(gpointer data) {
    AppEntry *e = data;
    if (!e) {
        return;
    }
    g_clear_object(&e->info);
    g_free(e->display_name);
    g_free(e->search_blob);
    g_free(e);
}

static gint compare_app_entries(gconstpointer a, gconstpointer b) {
    const AppEntry *ea = *(const AppEntry *const *)a;
    const AppEntry *eb = *(const AppEntry *const *)b;
    return g_utf8_collate(ea->display_name, eb->display_name);
}

static gboolean is_field_code(const char *arg) {
    return arg && arg[0] == '%' && strlen(arg) == 2 &&
           strchr("fFuUdDnNickvm", arg[1]) != NULL;
}

static void launch_app_entry(AppEntry *entry) {
    if (!entry || !entry->info) {
        return;
    }

    gboolean needs_terminal = FALSE;
    if (G_IS_DESKTOP_APP_INFO(entry->info)) {
        needs_terminal = g_desktop_app_info_get_boolean(
            G_DESKTOP_APP_INFO(entry->info), "Terminal");
    }

    if (needs_terminal) {
        const char *cmdline = g_app_info_get_commandline(entry->info);
        gint argc = 0;
        gchar **argv = NULL;
        GError *err = NULL;
        if (cmdline && g_shell_parse_argv(cmdline, &argc, &argv, &err)) {
            GPtrArray *term_argv = g_ptr_array_new_with_free_func(g_free);
            g_ptr_array_add(term_argv, g_strdup("foot"));
            g_ptr_array_add(term_argv, g_strdup("-e"));
            for (gint i = 0; i < argc; i++) {
                if (!is_field_code(argv[i])) {
                    g_ptr_array_add(term_argv, g_strdup(argv[i]));
                }
            }
            g_ptr_array_add(term_argv, NULL);
            g_spawn_async(NULL, (gchar **)term_argv->pdata, NULL,
                          G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL |
                              G_SPAWN_STDERR_TO_DEV_NULL,
                          NULL, NULL, NULL, &err);
            g_ptr_array_unref(term_argv);
            g_strfreev(argv);
        }
        if (err) {
            g_warning("Falha ao abrir '%s' no terminal: %s",
                      entry->display_name, err->message);
            g_error_free(err);
        }
    } else {
        GError *err = NULL;
        if (!g_app_info_launch(entry->info, NULL, NULL, &err) && err) {
            g_warning("Falha ao abrir '%s': %s",
                      entry->display_name, err->message);
            g_error_free(err);
        }
    }
    gtk_main_quit();
}

static GdkPixbuf *load_app_icon(GtkIconTheme *theme, GAppInfo *app) {
    GIcon *icon = g_app_info_get_icon(app);
    GdkPixbuf *pixbuf = NULL;
    const gint size = 64;

    if (icon) {
        GtkIconInfo *icon_info = gtk_icon_theme_lookup_by_gicon(
            theme, icon, size, GTK_ICON_LOOKUP_FORCE_SIZE);
        if (icon_info) {
            pixbuf = gtk_icon_info_load_icon(icon_info, NULL);
            g_object_unref(icon_info);
        }
    }
    if (!pixbuf) {
        pixbuf = gtk_icon_theme_load_icon(
            theme, "application-x-executable", size,
            GTK_ICON_LOOKUP_FORCE_SIZE, NULL);
    }
    return pixbuf;
}

static gboolean flow_filter_func(GtkFlowBoxChild *child, gpointer user_data) {
    LaunchpadApp *app = user_data;
    if (!app->query_lower || app->query_lower[0] == '\0') {
        return TRUE;
    }
    AppEntry *entry = g_object_get_data(G_OBJECT(child), "app-entry");
    if (!entry || !entry->search_blob) {
        return FALSE;
    }
    return strstr(entry->search_blob, app->query_lower) != NULL;
}

static void on_search_changed(GtkSearchEntry *entry, gpointer user_data) {
    LaunchpadApp *app = user_data;
    const char *text = gtk_entry_get_text(GTK_ENTRY(entry));
    g_free(app->query_lower);
    app->query_lower = g_utf8_strdown(text ? text : "", -1);
    gtk_flow_box_invalidate_filter(GTK_FLOW_BOX(app->flow_box));
}

static void on_search_activate(GtkSearchEntry *entry, gpointer user_data) {
    (void)entry;
    LaunchpadApp *app = user_data;
    GList *children = gtk_container_get_children(GTK_CONTAINER(app->flow_box));
    for (GList *l = children; l != NULL; l = l->next) {
        GtkFlowBoxChild *child = GTK_FLOW_BOX_CHILD(l->data);
        if (flow_filter_func(child, app)) {
            AppEntry *e = g_object_get_data(G_OBJECT(child), "app-entry");
            g_list_free(children);
            launch_app_entry(e);
            return;
        }
    }
    g_list_free(children);
}

static void on_child_activated(GtkFlowBox *box, GtkFlowBoxChild *child, gpointer user_data) {
    (void)box;
    (void)user_data;
    AppEntry *entry = g_object_get_data(G_OBJECT(child), "app-entry");
    launch_app_entry(entry);
}

static gboolean on_key_press(GtkWidget *widget, GdkEventKey *event, gpointer user_data) {
    (void)widget;
    (void)user_data;
    if (event->keyval == GDK_KEY_Escape || event->keyval == GDK_KEY_LaunchB ||
        ((event->state & GDK_SUPER_MASK) && event->keyval == GDK_KEY_Down)) {
        gtk_main_quit();
        return TRUE;
    }
    return FALSE;
}

static gboolean on_backdrop_button_press(GtkWidget *widget, GdkEventButton *event, gpointer user_data) {
    LaunchpadApp *app = user_data;
    if (event->button != 1 || event->type != GDK_BUTTON_PRESS) {
        return FALSE;
    }

    /* Converte as coordenadas do GdkWindow de origem para o backdrop, já que
       cliques em filhos (viewport/flowbox) borbulham com event->x/y relativos
       à janela filha e não ao backdrop. */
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

    /* Se o clique caiu dentro da caixa de busca, não fecha. */
    gint sx = 0, sy = 0;
    if (gtk_widget_translate_coordinates(widget, app->search_entry,
                                         (gint)bx, (gint)by, &sx, &sy)) {
        GtkAllocation salloc;
        gtk_widget_get_allocation(app->search_entry, &salloc);
        if (sx >= 0 && sy >= 0 && sx < salloc.width && sy < salloc.height) {
            return FALSE;
        }
    }

    /* Se o clique caiu na barra de rolagem vertical, não fecha. */
    GtkWidget *vbar = gtk_scrolled_window_get_vscrollbar(GTK_SCROLLED_WINDOW(app->scrolled));
    if (vbar && gtk_widget_get_visible(vbar)) {
        gint vx = 0, vy = 0;
        if (gtk_widget_translate_coordinates(widget, vbar,
                                             (gint)bx, (gint)by, &vx, &vy)) {
            GtkAllocation valloc;
            gtk_widget_get_allocation(vbar, &valloc);
            if (vx >= 0 && vy >= 0 && vx < valloc.width && vy < valloc.height) {
                return FALSE;
            }
        }
    }

    /* Se o clique caiu em cima de um app na grade, deixa o flowbox ativar. */
    gint fx = 0, fy = 0;
    if (gtk_widget_translate_coordinates(widget, app->flow_box,
                                         (gint)bx, (gint)by, &fx, &fy)) {
        if (gtk_flow_box_get_child_at_pos(GTK_FLOW_BOX(app->flow_box), fx, fy) != NULL) {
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
        "  background-color: rgba(18, 18, 24, 0.86);"
        "  color: #ececf1;"
        "  font-family: 'Adwaita Sans', 'Noto Sans', sans-serif;"
        "}"
        "entry.search-pill {"
        "  min-height: 40px;"
        "  padding: 0 18px;"
        "  border-radius: 20px;"
        "  background-color: rgba(255, 255, 255, 0.12);"
        "  color: #ffffff;"
        "  border: 1px solid rgba(255, 255, 255, 0.18);"
        "  font-size: 14px;"
        "  caret-color: #0a84ff;"
        "  box-shadow: none;"
        "}"
        "entry.search-pill:focus {"
        "  border-color: rgba(10, 132, 255, 0.85);"
        "  background-color: rgba(255, 255, 255, 0.16);"
        "}"
        "scrolledwindow, viewport, flowbox {"
        "  background-color: transparent;"
        "  border: none;"
        "}"
        "flowboxchild {"
        "  padding: 14px 10px;"
        "  border-radius: 14px;"
        "  background-color: transparent;"
        "  outline: none;"
        "  transition: background-color 110ms ease;"
        "}"
        "flowboxchild:hover {"
        "  background-color: rgba(255, 255, 255, 0.12);"
        "}"
        "flowboxchild:selected, flowboxchild:focus {"
        "  background-color: rgba(10, 132, 255, 0.35);"
        "  box-shadow: inset 0 0 0 1px rgba(10, 132, 255, 0.75);"
        "}"
        ".app-label {"
        "  color: #f2f2f7;"
        "  font-size: 12.5px;"
        "  font-weight: 500;"
        "  text-shadow: 0 1px 2px rgba(0, 0, 0, 0.45);"
        "}";

    GtkCssProvider *provider = gtk_css_provider_new();
    gtk_css_provider_load_from_data(provider, css, -1, NULL);
    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(),
        GTK_STYLE_PROVIDER(provider),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
}

static void populate_apps(LaunchpadApp *app) {
    GList *raw = g_app_info_get_all();
    for (GList *l = raw; l != NULL; l = l->next) {
        GAppInfo *info = G_APP_INFO(l->data);
        if (!g_app_info_should_show(info)) {
            continue;
        }
        const char *name = g_app_info_get_display_name(info);
        if (!name || !*name) {
            continue;
        }
        const char *exec = g_app_info_get_executable(info);
        const char *desc = g_app_info_get_description(info);
        const char *generic = NULL;
        if (G_IS_DESKTOP_APP_INFO(info)) {
            generic = g_desktop_app_info_get_generic_name(G_DESKTOP_APP_INFO(info));
        }

        char *combined = g_strdup_printf(
            "%s %s %s %s",
            name,
            exec ? exec : "",
            generic ? generic : "",
            desc ? desc : "");
        AppEntry *entry = g_new0(AppEntry, 1);
        entry->info = g_object_ref(info);
        entry->display_name = g_strdup(name);
        entry->search_blob = g_utf8_strdown(combined, -1);
        g_free(combined);
        g_ptr_array_add(app->entries, entry);
    }
    g_list_free_full(raw, g_object_unref);

    g_ptr_array_sort(app->entries, compare_app_entries);

    GtkIconTheme *theme = gtk_icon_theme_get_default();
    for (guint i = 0; i < app->entries->len; i++) {
        AppEntry *entry = g_ptr_array_index(app->entries, i);

        GtkWidget *tile = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_widget_set_size_request(tile, 128, 112);
        gtk_widget_set_halign(tile, GTK_ALIGN_CENTER);
        gtk_widget_set_valign(tile, GTK_ALIGN_CENTER);

        GdkPixbuf *pixbuf = load_app_icon(theme, entry->info);
        GtkWidget *img = pixbuf ? gtk_image_new_from_pixbuf(pixbuf)
                                : gtk_image_new_from_icon_name(
                                      "application-x-executable", GTK_ICON_SIZE_DIALOG);
        if (pixbuf) {
            g_object_unref(pixbuf);
        }
        gtk_widget_set_halign(img, GTK_ALIGN_CENTER);
        gtk_box_pack_start(GTK_BOX(tile), img, FALSE, FALSE, 0);

        GtkWidget *label = gtk_label_new(entry->display_name);
        gtk_label_set_justify(GTK_LABEL(label), GTK_JUSTIFY_CENTER);
        gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
        gtk_label_set_line_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
        gtk_label_set_lines(GTK_LABEL(label), 2);
        gtk_label_set_max_width_chars(GTK_LABEL(label), 14);
        gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
        gtk_style_context_add_class(gtk_widget_get_style_context(label), "app-label");
        gtk_box_pack_start(GTK_BOX(tile), label, FALSE, FALSE, 0);

        GtkWidget *child = gtk_flow_box_child_new();
        g_object_set_data(G_OBJECT(child), "app-entry", entry);
        gtk_container_add(GTK_CONTAINER(child), tile);
        gtk_container_add(GTK_CONTAINER(app->flow_box), child);
    }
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

    LaunchpadApp app = {0};
    app.entries = g_ptr_array_new_with_free_func(app_entry_free);
    app.query_lower = g_strdup("");

    app.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(app.window), "Ivy Launchpad");
    gtk_widget_set_app_paintable(app.window, TRUE);
    GdkScreen *screen = gtk_widget_get_screen(app.window);
    GdkVisual *visual = gdk_screen_get_rgba_visual(screen);
    if (visual) {
        gtk_widget_set_visual(app.window, visual);
    }

    gtk_layer_init_for_window(GTK_WINDOW(app.window));
    gtk_layer_set_layer(GTK_WINDOW(app.window), GTK_LAYER_SHELL_LAYER_OVERLAY);
    gtk_layer_set_namespace(GTK_WINDOW(app.window), "ivy-launchpad");
    gtk_layer_set_keyboard_mode(GTK_WINDOW(app.window), GTK_LAYER_SHELL_KEYBOARD_MODE_EXCLUSIVE);
    gtk_layer_set_exclusive_zone(GTK_WINDOW(app.window), -1);
    gtk_layer_set_anchor(GTK_WINDOW(app.window), GTK_LAYER_SHELL_EDGE_TOP, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(app.window), GTK_LAYER_SHELL_EDGE_BOTTOM, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(app.window), GTK_LAYER_SHELL_EDGE_LEFT, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(app.window), GTK_LAYER_SHELL_EDGE_RIGHT, TRUE);

    GtkWidget *backdrop = gtk_event_box_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(backdrop), "backdrop");
    gtk_container_add(GTK_CONTAINER(app.window), backdrop);

    app.content_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 28);
    gtk_widget_set_margin_top(app.content_box, 54);
    gtk_widget_set_margin_bottom(app.content_box, 42);
    gtk_widget_set_margin_start(app.content_box, 72);
    gtk_widget_set_margin_end(app.content_box, 72);
    gtk_container_add(GTK_CONTAINER(backdrop), app.content_box);

    app.search_entry = gtk_search_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(app.search_entry), "Search applications...");
    gtk_widget_set_size_request(app.search_entry, 360, 40);
    gtk_widget_set_halign(app.search_entry, GTK_ALIGN_CENTER);
    gtk_style_context_add_class(gtk_widget_get_style_context(app.search_entry), "search-pill");
    gtk_box_pack_start(GTK_BOX(app.content_box), app.search_entry, FALSE, FALSE, 0);

    app.scrolled = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(app.scrolled),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(app.scrolled, TRUE);
    gtk_widget_set_hexpand(app.scrolled, TRUE);
    gtk_box_pack_start(GTK_BOX(app.content_box), app.scrolled, TRUE, TRUE, 0);

    app.flow_box = gtk_flow_box_new();
    gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(app.flow_box), 6);
    gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(app.flow_box), 2);
    gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(app.flow_box), TRUE);
    gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(app.flow_box), 20);
    gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(app.flow_box), 18);
    gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(app.flow_box), GTK_SELECTION_SINGLE);
    gtk_flow_box_set_activate_on_single_click(GTK_FLOW_BOX(app.flow_box), TRUE);
    gtk_flow_box_set_filter_func(GTK_FLOW_BOX(app.flow_box), flow_filter_func, &app, NULL);
    gtk_widget_set_halign(app.flow_box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(app.flow_box, GTK_ALIGN_START);
    gtk_container_add(GTK_CONTAINER(app.scrolled), app.flow_box);

    populate_apps(&app);

    g_signal_connect(app.window, "destroy", G_CALLBACK(gtk_main_quit), NULL);
    g_signal_connect(app.window, "key-press-event", G_CALLBACK(on_key_press), &app);
    g_signal_connect(backdrop, "button-press-event", G_CALLBACK(on_backdrop_button_press), &app);
    g_signal_connect(app.search_entry, "search-changed", G_CALLBACK(on_search_changed), &app);
    g_signal_connect(app.search_entry, "activate", G_CALLBACK(on_search_activate), &app);
    g_signal_connect(app.flow_box, "child-activated", G_CALLBACK(on_child_activated), &app);

    gtk_widget_show_all(app.window);
    gtk_widget_grab_focus(app.search_entry);

    gtk_main();

    g_free(app.query_lower);
    g_ptr_array_unref(app.entries);
    unlink(pid_path);
    g_free(pid_path);
    return 0;
}
