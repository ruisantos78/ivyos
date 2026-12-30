/*
 * ivy-wallpaper — Wayland background wallpaper layer-shell client for Ivy.
 * Uses GTK3 + gtk-layer-shell (Layer::Background) with aspect-fill scaling.
 * Falls back to an Ivy brand gradient (#1E232A -> #1B5E34) when no image is found.
 *
 * Compile:
 *   gcc -O2 -Wall -Wextra tools/ivy-wallpaper.c -o target/release/ivy-wallpaper \
 *       $(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0) -lm
 */

#define _GNU_SOURCE

#include <errno.h>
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
    GdkPixbuf *pixbuf;
} WallpaperApp;

static char *pidfile_path(void) {
    const char *runtime_dir = g_get_user_runtime_dir();
    if (runtime_dir && *runtime_dir) {
        return g_build_filename(runtime_dir, "ivy-wallpaper.pid", NULL);
    }
    return g_strdup_printf("/tmp/ivy-wallpaper-%lu.pid", (unsigned long)getuid());
}

static gboolean pid_is_wallpaper(pid_t pid) {
    if (pid <= 1 || pid == getpid()) {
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
        if (strcmp(comm, "ivy-wallpaper") == 0) {
            ok = TRUE;
        }
    }
    fclose(f);
    return ok;
}

static void replace_existing_instance(const char *pid_path) {
    FILE *f = fopen(pid_path, "r");
    if (!f) {
        return;
    }
    long raw_pid = 0;
    int scanned = fscanf(f, "%ld", &raw_pid);
    fclose(f);
    if (scanned == 1 && pid_is_wallpaper((pid_t)raw_pid)) {
        kill((pid_t)raw_pid, SIGTERM);
    }
}

static void write_pidfile(const char *pid_path) {
    FILE *f = fopen(pid_path, "w");
    if (!f) {
        return;
    }
    fprintf(f, "%ld\n", (long)getpid());
    fclose(f);
}

static char *resolve_wallpaper_path(int argc, char **argv) {
    if (argc >= 2 && argv[1] && argv[1][0] != '\0' && access(argv[1], R_OK) == 0) {
        return g_strdup(argv[1]);
    }
    const char *env_path = g_getenv("IVY_WALLPAPER");
    if (env_path && env_path[0] != '\0' && access(env_path, R_OK) == 0) {
        return g_strdup(env_path);
    }
    const char *home = g_get_home_dir();
    if (home && home[0]) {
        static const char *const user_candidates[] = {
            ".config/ivy/wallpaper.jpg",
            ".config/ivy/wallpaper.jpeg",
            ".config/ivy/wallpaper.png",
            ".config/ivy/wallpaper.webp",
        };
        for (size_t i = 0; i < G_N_ELEMENTS(user_candidates); i++) {
            char *full = g_build_filename(home, user_candidates[i], NULL);
            if (access(full, R_OK) == 0) {
                return full;
            }
            g_free(full);
        }
    }

    static const char *const system_candidates[] = {
        "/opt/ivy/wallpaper.jpg",
        "/usr/share/ivy/wallpaper.jpg",
    };
    for (size_t i = 0; i < G_N_ELEMENTS(system_candidates); i++) {
        if (access(system_candidates[i], R_OK) == 0) {
            return g_strdup(system_candidates[i]);
        }
    }

    if (home && home[0]) {
        char *dev_wp = g_build_filename(home, "projects/ivy/branding/ivy-os-wallpaper.jpg", NULL);
        if (access(dev_wp, R_OK) == 0) {
            return dev_wp;
        }
        g_free(dev_wp);
    }
    return NULL;
}

static gboolean on_draw(GtkWidget *widget, cairo_t *cr, gpointer user_data) {
    WallpaperApp *app = user_data;
    int width = gtk_widget_get_allocated_width(widget);
    int height = gtk_widget_get_allocated_height(widget);
    if (width <= 0 || height <= 0) {
        return TRUE;
    }

    if (app->pixbuf) {
        int img_w = gdk_pixbuf_get_width(app->pixbuf);
        int img_h = gdk_pixbuf_get_height(app->pixbuf);
        if (img_w > 0 && img_h > 0) {
            double sx = (double)width / (double)img_w;
            double sy = (double)height / (double)img_h;
            double scale = sx > sy ? sx : sy;
            double draw_w = (double)img_w * scale;
            double draw_h = (double)img_h * scale;
            double offset_x = ((double)width - draw_w) * 0.5;
            double offset_y = ((double)height - draw_h) * 0.5;

            cairo_save(cr);
            cairo_translate(cr, offset_x, offset_y);
            cairo_scale(cr, scale, scale);
            gdk_cairo_set_source_pixbuf(cr, app->pixbuf, 0.0, 0.0);
            cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
            cairo_paint(cr);
            cairo_restore(cr);
            return TRUE;
        }
    }

    /* Fallback: Ivy brand dark-slate to forest-green gradient. */
    cairo_pattern_t *grad = cairo_pattern_create_linear(0.0, 0.0, (double)width, (double)height);
    cairo_pattern_add_color_stop_rgb(grad, 0.0, 0x1E / 255.0, 0x23 / 255.0, 0x2A / 255.0);
    cairo_pattern_add_color_stop_rgb(grad, 1.0, 0x1B / 255.0, 0x5E / 255.0, 0x34 / 255.0);
    cairo_set_source(cr, grad);
    cairo_paint(cr);
    cairo_pattern_destroy(grad);
    return TRUE;
}

static gboolean on_unix_quit(gpointer user_data) {
    (void)user_data;
    gtk_main_quit();
    return G_SOURCE_REMOVE;
}

int main(int argc, char **argv) {
    char *pid_path = pidfile_path();
    replace_existing_instance(pid_path);

    gtk_init(&argc, &argv);
    write_pidfile(pid_path);

    g_unix_signal_add(SIGTERM, on_unix_quit, NULL);
    g_unix_signal_add(SIGINT, on_unix_quit, NULL);

    WallpaperApp app = {0};
    char *img_path = resolve_wallpaper_path(argc, argv);
    if (img_path) {
        GError *err = NULL;
        app.pixbuf = gdk_pixbuf_new_from_file(img_path, &err);
        if (!app.pixbuf && err) {
            g_warning("ivy-wallpaper: failed to load '%s': %s", img_path, err->message);
            g_error_free(err);
        }
        g_free(img_path);
    }

    app.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(app.window), "Ivy Wallpaper");
    gtk_widget_set_app_paintable(app.window, TRUE);

    gtk_layer_init_for_window(GTK_WINDOW(app.window));
    gtk_layer_set_layer(GTK_WINDOW(app.window), GTK_LAYER_SHELL_LAYER_BACKGROUND);
    gtk_layer_set_namespace(GTK_WINDOW(app.window), "ivy-wallpaper");
    gtk_layer_set_keyboard_mode(GTK_WINDOW(app.window), GTK_LAYER_SHELL_KEYBOARD_MODE_NONE);
    gtk_layer_set_exclusive_zone(GTK_WINDOW(app.window), -1);
    gtk_layer_set_anchor(GTK_WINDOW(app.window), GTK_LAYER_SHELL_EDGE_TOP, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(app.window), GTK_LAYER_SHELL_EDGE_BOTTOM, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(app.window), GTK_LAYER_SHELL_EDGE_LEFT, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(app.window), GTK_LAYER_SHELL_EDGE_RIGHT, TRUE);

    GtkWidget *canvas = gtk_drawing_area_new();
    g_signal_connect(canvas, "draw", G_CALLBACK(on_draw), &app);
    gtk_container_add(GTK_CONTAINER(app.window), canvas);

    g_signal_connect(app.window, "destroy", G_CALLBACK(gtk_main_quit), NULL);
    gtk_widget_show_all(app.window);

    gtk_main();

    g_clear_object(&app.pixbuf);
    unlink(pid_path);
    g_free(pid_path);
    return 0;
}
