/*
 * ivy-screenshot — macOS-style screenshot utility & floating toolbar for Ivy.
 * Captures full screen or interactive region via `grim` (+ `slurp`) using
 * Ivy's `zwlr_screencopy_manager_v1` protocol.
 *
 * Build:
 *   gcc -O2 -Wall -Wextra tools/ivy-screenshot.c -o target/release/ivy-screenshot \
 *       $(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0) -lm
 */

#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <gdk/gdkkeysyms.h>
#include <glib-unix.h>
#include <gtk-layer-shell.h>
#include <gtk/gtk.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef enum {
    MODE_TOOLBAR = 0,
    MODE_FULL = 1,
    MODE_AREA = 2,
} CaptureMode;

typedef struct {
    GtkWidget *window;
    GtkWidget *delay_btn;
    GtkWidget *cursor_btn;
    int delay_sec;
    gboolean include_cursor;
    gboolean no_sound;
    char *output_path;
    CaptureMode pending_mode;
    gboolean should_capture;
} ScreenshotApp;

static const int DELAY_OPTIONS[] = {0, 3, 5};
static const size_t DELAY_COUNT = sizeof(DELAY_OPTIONS) / sizeof(DELAY_OPTIONS[0]);

static char *pidfile_path(void) {
    const char *runtime_dir = g_get_user_runtime_dir();
    if (runtime_dir && *runtime_dir) {
        return g_build_filename(runtime_dir, "ivy-screenshot.pid", NULL);
    }
    return g_strdup_printf("/tmp/ivy-screenshot-%lu.pid", (unsigned long)getuid());
}

static gboolean pid_is_screenshot(pid_t pid) {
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
        if (strcmp(comm, "ivy-screenshot") == 0) {
            ok = TRUE;
        }
    }
    fclose(f);
    return ok;
}

static gboolean toggle_existing_instance(void) {
    char *path = pidfile_path();
    FILE *f = fopen(path, "r");
    g_free(path);
    if (!f) {
        return FALSE;
    }
    long pid_val = 0;
    if (fscanf(f, "%ld", &pid_val) == 1 && pid_val > 1) {
        pid_t pid = (pid_t)pid_val;
        if (pid != getpid() && pid_is_screenshot(pid) && kill(pid, 0) == 0) {
            kill(pid, SIGUSR1);
            fclose(f);
            return TRUE;
        }
    }
    fclose(f);
    return FALSE;
}

static void write_pidfile(void) {
    char *path = pidfile_path();
    FILE *f = fopen(path, "w");
    if (f) {
        fprintf(f, "%ld\n", (long)getpid());
        fclose(f);
    }
    g_free(path);
}

static void remove_pidfile(void) {
    char *path = pidfile_path();
    FILE *f = fopen(path, "r");
    if (f) {
        long pid_val = 0;
        if (fscanf(f, "%ld", &pid_val) == 1 && (pid_t)pid_val == getpid()) {
            fclose(f);
            unlink(path);
            g_free(path);
            return;
        }
        fclose(f);
    }
    g_free(path);
}

static void print_usage(FILE *out) {
    fprintf(out,
            "Usage: ivy-screenshot [OPTIONS]\n"
            "\n"
            "Options:\n"
            "  --full, full       Capture the entire screen immediately\n"
            "  --area, area       Select a region with slurp and capture it\n"
            "  --delay <sec>      Wait <sec> seconds before capturing (0-30)\n"
            "  --cursor           Include the mouse cursor in the capture\n"
            "  --no-sound         Disable the camera shutter sound effect\n"
            "  --output <path>    Save PNG to <path> instead of ~/Pictures/Screenshots/\n"
            "  -h, --help         Show this help message\n"
            "\n"
            "Running with no mode opens the floating macOS-style toolbar.\n");
}

static char *resolve_output_path(const char *explicit_path) {
    if (explicit_path && *explicit_path) {
        char *dir = g_path_get_dirname(explicit_path);
        if (dir && *dir && strcmp(dir, ".") != 0) {
            g_mkdir_with_parents(dir, 0755);
        }
        g_free(dir);
        return g_strdup(explicit_path);
    }

    const char *home = g_get_home_dir();
    char *dir = g_build_filename(home, "Pictures", "Screenshots", NULL);
    g_mkdir_with_parents(dir, 0755);

    time_t now = time(NULL);
    struct tm tm_buf;
    localtime_r(&now, &tm_buf);
    char name[64];
    strftime(name, sizeof(name), "ivy-%Y-%m-%d_%H-%M-%S.png", &tm_buf);

    char *full = g_build_filename(dir, name, NULL);
    g_free(dir);
    return full;
}

static uint32_t xorshift32(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static void write_le16(uint8_t *dst, uint16_t v) {
    dst[0] = (uint8_t)(v & 0xffu);
    dst[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void write_le32(uint8_t *dst, uint32_t v) {
    dst[0] = (uint8_t)(v & 0xffu);
    dst[1] = (uint8_t)((v >> 8) & 0xffu);
    dst[2] = (uint8_t)((v >> 16) & 0xffu);
    dst[3] = (uint8_t)((v >> 24) & 0xffu);
}

static char *shutter_cache_path(void) {
    const char *runtime_dir = g_get_user_runtime_dir();
    if (runtime_dir && *runtime_dir) {
        return g_build_filename(runtime_dir, "ivy-shutter.wav", NULL);
    }
    return g_strdup_printf("/tmp/ivy-shutter-%lu.wav", (unsigned long)getuid());
}

static gboolean generate_shutter_wav(const char *path) {
    const uint32_t sample_rate = 44100;
    const uint32_t num_samples = (sample_rate * 145) / 1000; /* ~145 ms */
    const uint32_t data_bytes = num_samples * 2;
    const uint32_t file_bytes = 44 + data_bytes;

    uint8_t *buf = g_malloc(file_bytes);
    memcpy(buf + 0, "RIFF", 4);
    write_le32(buf + 4, 36 + data_bytes);
    memcpy(buf + 8, "WAVE", 4);
    memcpy(buf + 12, "fmt ", 4);
    write_le32(buf + 16, 16);              /* PCM chunk size */
    write_le16(buf + 20, 1);               /* PCM format */
    write_le16(buf + 22, 1);               /* mono */
    write_le32(buf + 24, sample_rate);     /* sample rate */
    write_le32(buf + 28, sample_rate * 2); /* byte rate */
    write_le16(buf + 32, 2);               /* block align */
    write_le16(buf + 34, 16);              /* bits per sample */
    memcpy(buf + 36, "data", 4);
    write_le32(buf + 40, data_bytes);

    uint32_t rng = 0x9e3779b9u;
    double prev_n1 = 0.0;
    double prev_n2 = 0.0;
    const double two_pi = 6.28318530717958647692;

    for (uint32_t i = 0; i < num_samples; i++) {
        double t = (double)i / (double)sample_rate;
        double sample = 0.0;

        /* Stage 1 (0-35 ms): crisp initial shutter release click. */
        if (t <= 0.045) {
            double attack = t < 0.0012 ? (t / 0.0012) : 1.0;
            double env_noise = attack * exp(-t / 0.0045);
            double env_metal = attack * exp(-t / 0.0075);
            double env_body = attack * exp(-t / 0.0110);

            double raw_n = ((double)(xorshift32(&rng) & 0xffffu) / 32767.5) - 1.0;
            double hp = raw_n - 0.85 * prev_n1;
            prev_n1 = raw_n;

            double metal = 0.55 * sin(two_pi * 1850.0 * t) + 0.45 * sin(two_pi * 3400.0 * t);
            double body = sin(two_pi * 210.0 * t);

            sample += 0.65 * env_noise * hp + 0.30 * env_metal * metal + 0.28 * env_body * body;
        }

        /* Stage 2 (50-125 ms): slightly softer, deeper curtain/mirror return click. */
        if (t >= 0.050 && t <= 0.135) {
            double ts = t - 0.050;
            double attack = ts < 0.0015 ? (ts / 0.0015) : 1.0;
            double env_noise = attack * exp(-ts / 0.0065);
            double env_metal = attack * exp(-ts / 0.0110);
            double env_body = attack * exp(-ts / 0.0160);

            double raw_n = ((double)(xorshift32(&rng) & 0xffffu) / 32767.5) - 1.0;
            double hp = raw_n - 0.82 * prev_n2;
            prev_n2 = raw_n;

            double metal = 0.55 * sin(two_pi * 1450.0 * ts) + 0.45 * sin(two_pi * 2700.0 * ts);
            double body = sin(two_pi * 170.0 * ts);

            sample += 0.42 * env_noise * hp + 0.22 * env_metal * metal + 0.24 * env_body * body;
        }

        /* Smooth fade-out over the last 10 ms to avoid any trailing pop. */
        if (t > 0.135) {
            double fade = (0.145 - t) / 0.010;
            if (fade < 0.0) {
                fade = 0.0;
            }
            sample *= fade;
        }

        /* Soft clip and scale to ~65% of full scale. */
        double clipped = tanh(sample * 1.4) * 0.65;
        int32_t pcm = (int32_t)lrint(clipped * 32767.0);
        if (pcm > 32767) {
            pcm = 32767;
        } else if (pcm < -32768) {
            pcm = -32768;
        }
        write_le16(buf + 44 + i * 2, (uint16_t)(int16_t)pcm);
    }

    char *dir = g_path_get_dirname(path);
    if (dir && *dir && strcmp(dir, ".") != 0) {
        g_mkdir_with_parents(dir, 0700);
    }
    g_free(dir);

    gboolean ok = g_file_set_contents(path, (const gchar *)buf, (gssize)file_bytes, NULL);
    g_free(buf);
    return ok;
}

static char *resolve_shutter_sound(void) {
    const char *env_sound = g_getenv("IVY_SCREENSHOT_SOUND");
    if (env_sound && *env_sound && access(env_sound, R_OK) == 0) {
        return g_strdup(env_sound);
    }

    char *user_sound = g_build_filename(g_get_home_dir(), ".config", "ivy", "sounds",
                                        "screenshot.wav", NULL);
    if (access(user_sound, R_OK) == 0) {
        return user_sound;
    }
    g_free(user_sound);

    char *cached = shutter_cache_path();
    struct stat st;
    if (stat(cached, &st) == 0 && st.st_size > 44 && access(cached, R_OK) == 0) {
        return cached;
    }
    if (generate_shutter_wav(cached)) {
        return cached;
    }
    g_free(cached);
    return NULL;
}

static void play_shutter_sound(void) {
    static const char *const PLAYERS[] = {"pw-play", "paplay", "aplay"};
    char *player = NULL;
    for (size_t i = 0; i < sizeof(PLAYERS) / sizeof(PLAYERS[0]); i++) {
        player = g_find_program_in_path(PLAYERS[i]);
        if (player) {
            break;
        }
    }
    if (!player) {
        return;
    }

    char *sound_path = resolve_shutter_sound();
    if (!sound_path) {
        g_free(player);
        return;
    }

    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        pid_t inner = fork();
        if (inner == 0) {
            int devnull = open("/dev/null", O_RDWR);
            if (devnull >= 0) {
                dup2(devnull, STDIN_FILENO);
                dup2(devnull, STDOUT_FILENO);
                dup2(devnull, STDERR_FILENO);
                if (devnull > STDERR_FILENO) {
                    close(devnull);
                }
            }
            char *argv[] = {player, sound_path, NULL};
            execv(player, argv);
            _exit(127);
        }
        _exit(0);
    } else if (pid > 0) {
        int status = 0;
        waitpid(pid, &status, 0);
    }

    g_free(sound_path);
    g_free(player);
}

static void copy_png_to_clipboard(const char *path) {
    char *wl_copy = g_find_program_in_path("wl-copy");
    if (!wl_copy) {
        return;
    }

    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        g_free(wl_copy);
        return;
    }

    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        dup2(fd, STDIN_FILENO);
        if (fd > STDERR_FILENO) {
            close(fd);
        }
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) {
                close(devnull);
            }
        }
        char *argv[] = {wl_copy, "--type", "image/png", NULL};
        execv(wl_copy, argv);
        _exit(127);
    }

    close(fd);
    if (pid > 0) {
        int status = 0;
        waitpid(pid, &status, 0);
    }
    g_free(wl_copy);
}

static void send_saved_notification(const char *path) {
    char *notify_send = g_find_program_in_path("notify-send");
    if (!notify_send) {
        return;
    }
    char *base = g_path_get_basename(path);
    char *argv[] = {
        notify_send,
        "-a",
        "Ivy Screenshot",
        "-i",
        (char *)path,
        "Screenshot saved",
        base,
        NULL,
    };
    gint exit_status = 0;
    g_spawn_sync(NULL, argv, NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL, NULL,
                 NULL, NULL, NULL, &exit_status, NULL);
    g_free(base);
    g_free(notify_send);
}

static void sleep_ms(guint ms) {
    if (ms == 0) {
        return;
    }
    g_usleep((gulong)ms * 1000UL);
}

static int run_capture(CaptureMode mode, int delay_sec, gboolean include_cursor,
                       gboolean no_sound, const char *explicit_output,
                       gboolean wait_after_hide) {
    if (mode != MODE_FULL && mode != MODE_AREA) {
        return 1;
    }

    char *grim = g_find_program_in_path("grim");
    if (!grim) {
        fprintf(stderr, "ivy-screenshot: 'grim' not found in PATH\n");
        return 1;
    }

    if (wait_after_hide) {
        sleep_ms(180);
    }

    char *geometry = NULL;
    if (mode == MODE_AREA) {
        char *slurp = g_find_program_in_path("slurp");
        if (!slurp) {
            fprintf(stderr, "ivy-screenshot: 'slurp' not found in PATH\n");
            g_free(grim);
            return 1;
        }
        char *slurp_argv[] = {slurp, NULL};
        gchar *slurp_out = NULL;
        gchar *slurp_err = NULL;
        gint slurp_status = 0;
        GError *err = NULL;
        gboolean ok = g_spawn_sync(NULL, slurp_argv, NULL, G_SPAWN_DEFAULT, NULL, NULL, &slurp_out,
                                   &slurp_err, &slurp_status, &err);
        g_free(slurp);
        if (!ok) {
            fprintf(stderr, "ivy-screenshot: failed to run slurp: %s\n",
                    err ? err->message : "unknown error");
            g_clear_error(&err);
            g_free(slurp_out);
            g_free(slurp_err);
            g_free(grim);
            return 1;
        }
        g_free(slurp_err);
        if (!g_spawn_check_wait_status(slurp_status, NULL) || !slurp_out) {
            g_free(slurp_out);
            g_free(grim);
            return 0; /* Cancelled by user. */
        }
        g_strstrip(slurp_out);
        if (*slurp_out == '\0') {
            g_free(slurp_out);
            g_free(grim);
            return 0;
        }
        geometry = slurp_out;
    }

    if (delay_sec > 0) {
        sleep_ms((guint)delay_sec * 1000U);
    }

    char *output = resolve_output_path(explicit_output);

    GPtrArray *argv = g_ptr_array_new();
    g_ptr_array_add(argv, grim);
    if (include_cursor) {
        g_ptr_array_add(argv, "-c");
    }
    if (geometry) {
        g_ptr_array_add(argv, "-g");
        g_ptr_array_add(argv, geometry);
    }
    g_ptr_array_add(argv, output);
    g_ptr_array_add(argv, NULL);

    gchar *grim_err = NULL;
    gint grim_status = 0;
    GError *err = NULL;
    gboolean ok = g_spawn_sync(NULL, (gchar **)argv->pdata, NULL, G_SPAWN_STDOUT_TO_DEV_NULL, NULL,
                               NULL, NULL, &grim_err, &grim_status, &err);
    g_ptr_array_free(argv, TRUE);
    g_free(geometry);
    g_free(grim);

    if (!ok) {
        fprintf(stderr, "ivy-screenshot: failed to run grim: %s\n",
                err ? err->message : "unknown error");
        g_clear_error(&err);
        g_free(grim_err);
        g_free(output);
        return 1;
    }

    if (!g_spawn_check_wait_status(grim_status, NULL)) {
        if (grim_err && *grim_err) {
            fprintf(stderr, "ivy-screenshot: grim failed: %s", grim_err);
        } else {
            fprintf(stderr, "ivy-screenshot: grim failed\n");
        }
        g_free(grim_err);
        g_free(output);
        return 1;
    }
    g_free(grim_err);

    if (!no_sound) {
        play_shutter_sound();
    }
    copy_png_to_clipboard(output);
    send_saved_notification(output);
    printf("%s\n", output);
    fflush(stdout);

    g_free(output);
    return 0;
}

static gboolean on_signal_exit(gpointer user_data) {
    (void)user_data;
    gtk_main_quit();
    return G_SOURCE_REMOVE;
}

static gboolean on_key_press(GtkWidget *widget, GdkEventKey *event, gpointer user_data) {
    (void)widget;
    ScreenshotApp *app = (ScreenshotApp *)user_data;
    if (event->keyval == GDK_KEY_Escape) {
        app->should_capture = FALSE;
        gtk_main_quit();
        return TRUE;
    }
    return FALSE;
}

static void on_close_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    ScreenshotApp *app = (ScreenshotApp *)user_data;
    app->should_capture = FALSE;
    gtk_main_quit();
}

static void update_delay_label(ScreenshotApp *app) {
    char label[32];
    if (app->delay_sec == 0) {
        snprintf(label, sizeof(label), "Delay: 0s");
    } else {
        snprintf(label, sizeof(label), "Delay: %ds", app->delay_sec);
    }
    gtk_button_set_label(GTK_BUTTON(app->delay_btn), label);
    GtkStyleContext *ctx = gtk_widget_get_style_context(app->delay_btn);
    if (app->delay_sec > 0) {
        gtk_style_context_add_class(ctx, "active-opt");
    } else {
        gtk_style_context_remove_class(ctx, "active-opt");
    }
}

static void on_delay_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    ScreenshotApp *app = (ScreenshotApp *)user_data;
    size_t next = 0;
    for (size_t i = 0; i < DELAY_COUNT; i++) {
        if (DELAY_OPTIONS[i] == app->delay_sec) {
            next = (i + 1) % DELAY_COUNT;
            break;
        }
    }
    app->delay_sec = DELAY_OPTIONS[next];
    update_delay_label(app);
}

static void update_cursor_label(ScreenshotApp *app) {
    gtk_button_set_label(GTK_BUTTON(app->cursor_btn),
                         app->include_cursor ? "Cursor: On" : "Cursor: Off");
    GtkStyleContext *ctx = gtk_widget_get_style_context(app->cursor_btn);
    if (app->include_cursor) {
        gtk_style_context_add_class(ctx, "active-opt");
    } else {
        gtk_style_context_remove_class(ctx, "active-opt");
    }
}

static void on_cursor_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    ScreenshotApp *app = (ScreenshotApp *)user_data;
    app->include_cursor = !app->include_cursor;
    update_cursor_label(app);
}

static void trigger_capture(ScreenshotApp *app, CaptureMode mode) {
    app->pending_mode = mode;
    app->should_capture = TRUE;
    gtk_widget_hide(app->window);
    gtk_main_quit();
}

static void on_full_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    trigger_capture((ScreenshotApp *)user_data, MODE_FULL);
}

static void on_area_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    trigger_capture((ScreenshotApp *)user_data, MODE_AREA);
}

static void apply_toolbar_css(void) {
    static const char *css =
        "window, .toolbar-shell {"
        "  background: transparent;"
        "}"
        ".pill {"
        "  background: rgba(30, 35, 42, 0.94);"
        "  border: 1px solid rgba(211, 216, 220, 0.22);"
        "  border-radius: 14px;"
        "  padding: 6px 10px;"
        "}"
        "button.tool-btn {"
        "  background: transparent;"
        "  color: #D3D8DC;"
        "  border: 1px solid transparent;"
        "  border-radius: 9px;"
        "  padding: 7px 12px;"
        "  font-size: 13px;"
        "  font-weight: 500;"
        "  box-shadow: none;"
        "  text-shadow: none;"
        "}"
        "button.tool-btn:hover {"
        "  background: rgba(211, 216, 220, 0.14);"
        "  border-color: rgba(211, 216, 220, 0.2);"
        "}"
        "button.primary-btn {"
        "  background: #1B5E34;"
        "  color: #FFFFFF;"
        "  border-color: rgba(255, 255, 255, 0.14);"
        "}"
        "button.primary-btn:hover {"
        "  background: #237642;"
        "}"
        "button.active-opt {"
        "  background: rgba(211, 84, 0, 0.28);"
        "  border-color: #D35400;"
        "  color: #FFFFFF;"
        "}"
        "button.close-btn {"
        "  padding: 7px 10px;"
        "  color: #D3D8DC;"
        "}"
        "button.close-btn:hover {"
        "  background: rgba(211, 84, 0, 0.85);"
        "  color: #FFFFFF;"
        "}"
        "separator.vsep {"
        "  background: rgba(211, 216, 220, 0.18);"
        "  min-width: 1px;"
        "  margin: 4px 2px;"
        "}";

    GtkCssProvider *provider = gtk_css_provider_new();
    gtk_css_provider_load_from_data(provider, css, -1, NULL);
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(),
                                              GTK_STYLE_PROVIDER(provider),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
}

static GtkWidget *make_button(const char *label, const char *extra_class, GCallback cb,
                              ScreenshotApp *app) {
    GtkWidget *btn = gtk_button_new_with_label(label);
    gtk_widget_set_can_focus(btn, TRUE);
    GtkStyleContext *ctx = gtk_widget_get_style_context(btn);
    gtk_style_context_add_class(ctx, "tool-btn");
    if (extra_class && *extra_class) {
        gtk_style_context_add_class(ctx, extra_class);
    }
    g_signal_connect(btn, "clicked", cb, app);
    return btn;
}

static int run_toolbar(ScreenshotApp *app) {
    if (toggle_existing_instance()) {
        return 0;
    }

    gtk_init(NULL, NULL);
    write_pidfile();

    guint sigusr1_id = g_unix_signal_add(SIGUSR1, on_signal_exit, app);
    guint sigterm_id = g_unix_signal_add(SIGTERM, on_signal_exit, app);
    guint sigint_id = g_unix_signal_add(SIGINT, on_signal_exit, app);

    apply_toolbar_css();

    GtkWidget *win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    app->window = win;
    gtk_window_set_title(GTK_WINDOW(win), "Ivy Screenshot");
    gtk_window_set_decorated(GTK_WINDOW(win), FALSE);
    gtk_window_set_resizable(GTK_WINDOW(win), FALSE);
    gtk_widget_set_app_paintable(win, TRUE);
    GdkScreen *screen = gtk_widget_get_screen(win);
    GdkVisual *visual = gdk_screen_get_rgba_visual(screen);
    if (visual) {
        gtk_widget_set_visual(win, visual);
    }

    gtk_layer_init_for_window(GTK_WINDOW(win));
    gtk_layer_set_namespace(GTK_WINDOW(win), "ivy-screenshot");
    gtk_layer_set_layer(GTK_WINDOW(win), GTK_LAYER_SHELL_LAYER_OVERLAY);
    gtk_layer_set_anchor(GTK_WINDOW(win), GTK_LAYER_SHELL_EDGE_BOTTOM, TRUE);
    gtk_layer_set_margin(GTK_WINDOW(win), GTK_LAYER_SHELL_EDGE_BOTTOM, 36);
    gtk_layer_set_keyboard_mode(GTK_WINDOW(win), GTK_LAYER_SHELL_KEYBOARD_MODE_ON_DEMAND);

    g_signal_connect(win, "key-press-event", G_CALLBACK(on_key_press), app);
    g_signal_connect(win, "destroy", G_CALLBACK(gtk_main_quit), NULL);

    GtkWidget *pill = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(pill), "pill");
    gtk_container_add(GTK_CONTAINER(win), pill);

    GtkWidget *full_btn = make_button("Full Screen", "primary-btn", G_CALLBACK(on_full_clicked), app);
    GtkWidget *area_btn = make_button("Select Area", NULL, G_CALLBACK(on_area_clicked), app);
    GtkWidget *sep1 = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
    gtk_style_context_add_class(gtk_widget_get_style_context(sep1), "vsep");

    app->delay_btn = make_button("Delay: 0s", NULL, G_CALLBACK(on_delay_clicked), app);
    update_delay_label(app);
    app->cursor_btn = make_button("Cursor: Off", NULL, G_CALLBACK(on_cursor_clicked), app);
    update_cursor_label(app);

    GtkWidget *sep2 = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
    gtk_style_context_add_class(gtk_widget_get_style_context(sep2), "vsep");
    GtkWidget *close_btn = make_button("×", "close-btn", G_CALLBACK(on_close_clicked), app);

    gtk_box_pack_start(GTK_BOX(pill), full_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(pill), area_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(pill), sep1, FALSE, FALSE, 2);
    gtk_box_pack_start(GTK_BOX(pill), app->delay_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(pill), app->cursor_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(pill), sep2, FALSE, FALSE, 2);
    gtk_box_pack_start(GTK_BOX(pill), close_btn, FALSE, FALSE, 0);

    gtk_widget_show_all(win);
    gtk_main();

    if (app->window) {
        gtk_widget_destroy(app->window);
        app->window = NULL;
    }
    while (gtk_events_pending()) {
        gtk_main_iteration();
    }

    g_source_remove(sigusr1_id);
    g_source_remove(sigterm_id);
    g_source_remove(sigint_id);
    remove_pidfile();

    if (app->should_capture) {
        return run_capture(app->pending_mode, app->delay_sec, app->include_cursor, app->no_sound,
                           app->output_path, TRUE);
    }
    return 0;
}

int main(int argc, char **argv) {
    CaptureMode mode = MODE_TOOLBAR;
    int delay_sec = 0;
    gboolean include_cursor = FALSE;
    gboolean no_sound = FALSE;
    char *output_path = NULL;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            print_usage(stdout);
            return 0;
        } else if (strcmp(arg, "--full") == 0 || strcmp(arg, "full") == 0) {
            mode = MODE_FULL;
        } else if (strcmp(arg, "--area") == 0 || strcmp(arg, "area") == 0) {
            mode = MODE_AREA;
        } else if (strcmp(arg, "--cursor") == 0) {
            include_cursor = TRUE;
        } else if (strcmp(arg, "--no-sound") == 0) {
            no_sound = TRUE;
        } else if (strcmp(arg, "--delay") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "ivy-screenshot: --delay requires an integer value (0-30)\n");
                return 2;
            }
            char *end = NULL;
            long val = strtol(argv[++i], &end, 10);
            if (!end || *end != '\0' || val < 0 || val > 30) {
                fprintf(stderr, "ivy-screenshot: invalid --delay value (expected 0-30)\n");
                return 2;
            }
            delay_sec = (int)val;
        } else if (strcmp(arg, "--output") == 0) {
            if (i + 1 >= argc || *argv[i + 1] == '\0') {
                fprintf(stderr, "ivy-screenshot: --output requires a file path\n");
                return 2;
            }
            output_path = argv[++i];
        } else {
            fprintf(stderr, "ivy-screenshot: unknown option '%s'\n", arg);
            print_usage(stderr);
            return 2;
        }
    }

    if (mode != MODE_TOOLBAR) {
        return run_capture(mode, delay_sec, include_cursor, no_sound, output_path, FALSE);
    }

    ScreenshotApp app = {0};
    app.delay_sec = delay_sec;
    app.include_cursor = include_cursor;
    app.no_sound = no_sound;
    app.output_path = output_path;
    return run_toolbar(&app);
}
