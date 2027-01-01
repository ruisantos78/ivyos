/* Ivy Pi Chat — graphical messenger UI for the Pi agent (engine only).
 *
 * Pi (https://pi.dev/) runs as a long-lived RPC subprocess
 * (`pi --mode rpc`) using the FreeAI provider and the arch-linux MCP
 * server configured by `ivy-pi --setup`; this window is just the
 * messenger-style front-end: bubbles for user/assistant turns (with
 * Markdown + fenced code block rendering), tool cards for MCP/bash
 * executions, inline ask/confirm/select/input cards for Pi extension UI
 * requests, and a composer at the bottom.
 *
 * Launched by Spotlight (`$ <request>`, ivy-pi default flow) or directly:
 *   ivy-pi-chat [prompt...]   (prompt is auto-sent)
 *   ivy-pi-chat --hex <hex>   (Spotlight/elephant encoding)
 *   ivy-pi-chat --window      (normal app window instead of Overlay popup)
 */
#define _GNU_SOURCE
#include <gtk/gtk.h>
#include <gtk-layer-shell.h>
#include <json-glib/json-glib.h>
#include <ctype.h>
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
    gboolean popup_mode;
    GPid pid;
    FILE *to_pi;
    FILE *from_pi;
    GMutex write_lock;
    GString *assistant_text;
    GtkWidget *assistant_box; /* inner GtkBox inside the current assistant bubble */
    guint render_timer_id;
    GHashTable *tools; /* toolCallId -> GtkLabel* */
    volatile int dead;
    gboolean busy;
    int seq;
} ChatApp;

/* Dark popup theme matching Spotlight/Waybar (rgba(28,28,34) bar).
 * NOTE: In GTK3, inner spacing inside rounded borders MUST use CSS `padding`,
 * not `gtk_widget_set_margin_*` (which only adds space outside the border). */
static const char *APP_CSS =
    "window { background-color: rgba(18, 18, 24, 0.86); }"
    ".popup-panel { background-color: rgba(28, 28, 34, 0.96);"
    "  border: 1px solid rgba(255, 255, 255, 0.14); border-radius: 18px;"
    "  box-shadow: 0 18px 50px rgba(0, 0, 0, 0.45); }"
    ".header { background: transparent; border-bottom: 1px solid rgba(255, 255, 255, 0.08);"
    "  padding: 12px 16px; }"
    ".header label { color: #ececf1; font-size: 14px; }"
    ".dim-label { color: #9a9aa5; }"
    ".bubble-user { background: #1B5E34; border-radius: 16px; padding: 11px 16px; }"
    ".bubble-user label { color: #ffffff; }"
    ".bubble-assistant { background: rgba(255, 255, 255, 0.08);"
    "  border: 1px solid rgba(255, 255, 255, 0.14); border-radius: 16px;"
    "  padding: 12px 16px; }"
    ".bubble-assistant label { color: #ececf1; }"
    ".code-block { background: rgba(12, 14, 18, 0.92);"
    "  border: 1px solid rgba(255, 255, 255, 0.12); border-radius: 12px;"
    "  padding: 0; margin-top: 4px; margin-bottom: 4px; }"
    ".code-header { background: rgba(255, 255, 255, 0.05);"
    "  border-bottom: 1px solid rgba(255, 255, 255, 0.08);"
    "  border-top-left-radius: 12px; border-top-right-radius: 12px;"
    "  padding: 5px 12px; }"
    ".code-lang { color: #9a9aa5; font-family: monospace; font-size: 11px; }"
    ".code-copy-btn { background: rgba(255, 255, 255, 0.08); color: #d8d8e0;"
    "  border: 1px solid rgba(255, 255, 255, 0.10); border-radius: 6px;"
    "  padding: 2px 8px; font-size: 11px; min-height: 0; min-width: 0; }"
    ".code-copy-btn:hover { background: rgba(255, 255, 255, 0.16); }"
    ".code-body { color: #d7f5e1; font-family: monospace; font-size: 12px;"
    "  padding: 10px 12px; }"
    ".tool-card { background: rgba(0, 0, 0, 0.42);"
    "  border: 1px solid rgba(255, 255, 255, 0.12); border-radius: 12px;"
    "  padding: 10px 14px; }"
    ".tool-card label { color: #7ee2a0; font-family: monospace; font-size: 11px; }"
    ".ask-card { background: rgba(30, 42, 36, 0.92);"
    "  border: 1px solid rgba(126, 226, 160, 0.35); border-radius: 14px;"
    "  padding: 12px 16px; }"
    ".ask-title { color: #ececf1; font-weight: bold; font-size: 13px; }"
    ".ask-msg { color: #b5b5c0; font-size: 12px; }"
    ".ask-btn { background: rgba(255, 255, 255, 0.10); color: #ececf1;"
    "  border: 1px solid rgba(255, 255, 255, 0.16); border-radius: 10px;"
    "  padding: 6px 14px; }"
    ".ask-btn:hover { background: rgba(255, 255, 255, 0.18); }"
    ".ask-btn-primary { background: #1B5E34; color: #ffffff;"
    "  border: none; border-radius: 10px; padding: 6px 14px; font-weight: bold; }"
    ".ask-btn-primary:hover { background: #227340; }"
    ".ask-btn-cancel { background: rgba(255, 255, 255, 0.06); color: #9a9aa5;"
    "  border: 1px solid rgba(255, 255, 255, 0.10); border-radius: 10px;"
    "  padding: 6px 12px; }"
    ".ask-entry { background: rgba(0, 0, 0, 0.35); color: #ececf1;"
    "  border: 1px solid rgba(255, 255, 255, 0.18); border-radius: 10px;"
    "  padding: 7px 10px; caret-color: #ececf1; }"
    ".ask-editor { background: rgba(0, 0, 0, 0.35); color: #ececf1;"
    "  border: 1px solid rgba(255, 255, 255, 0.18); border-radius: 10px;"
    "  padding: 8px 10px; }"
    ".composer-box { background: rgba(255, 255, 255, 0.07);"
    "  border: 1px solid rgba(255, 255, 255, 0.16); border-radius: 18px;"
    "  padding: 8px 12px; }"
    ".composer-box textview { background: transparent; border: none; color: #ececf1; }"
    ".composer-box textview text { background: transparent; }"
    "textview { background: transparent; color: #ececf1; }"
    "textview text { background: transparent; }"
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

/* ---------- Markdown -> GTK widgets (Pango + fenced code blocks) ---------- */

static void append_xml_escaped(GString *out, const char *s, gsize len) {
    for (gsize i = 0; i < len; i++) {
        char c = s[i];
        if (c == '&') g_string_append(out, "&amp;");
        else if (c == '<') g_string_append(out, "&lt;");
        else if (c == '>') g_string_append(out, "&gt;");
        else if (c == '"') g_string_append(out, "&quot;");
        else g_string_append_c(out, c);
    }
}

/* Convert inline markdown (**bold**, *italic*, ***both***, `code`, [label](url))
 * into safe Pango markup. Always XML-escapes literal text. */
static void append_inline_pango(GString *out, const char *s, gsize len) {
    gsize i = 0;
    while (i < len) {
        /* Inline code: `...` */
        if (s[i] == '`') {
            const char *end = memchr(s + i + 1, '`', len - i - 1);
            if (end && end > s + i + 1) {
                gsize clen = (gsize)(end - (s + i + 1));
                g_string_append(out, "<tt><span foreground='#7ee2a0' background='#1b2220'> ");
                append_xml_escaped(out, s + i + 1, clen);
                g_string_append(out, " </span></tt>");
                i = (gsize)(end - s) + 1;
                continue;
            }
        }
        /* Bold+Italic: ***...*** */
        if (i + 2 < len && s[i] == '*' && s[i + 1] == '*' && s[i + 2] == '*') {
            const char *end = g_strstr_len(s + i + 3, (gssize)(len - i - 3), "***");
            if (end && end > s + i + 3) {
                g_string_append(out, "<b><i>");
                append_inline_pango(out, s + i + 3, (gsize)(end - (s + i + 3)));
                g_string_append(out, "</i></b>");
                i = (gsize)(end - s) + 3;
                continue;
            }
        }
        /* Bold: **...** or __...__ */
        if (i + 1 < len && ((s[i] == '*' && s[i + 1] == '*') || (s[i] == '_' && s[i + 1] == '_'))) {
            char marker[3] = {s[i], s[i + 1], '\0'};
            const char *end = g_strstr_len(s + i + 2, (gssize)(len - i - 2), marker);
            if (end && end > s + i + 2) {
                g_string_append(out, "<b>");
                append_inline_pango(out, s + i + 2, (gsize)(end - (s + i + 2)));
                g_string_append(out, "</b>");
                i = (gsize)(end - s) + 2;
                continue;
            }
        }
        /* Italic: *...* (avoid matching spaces right after *) */
        if (s[i] == '*' && i + 1 < len && !isspace((unsigned char)s[i + 1])) {
            const char *end = memchr(s + i + 1, '*', len - i - 1);
            if (end && end > s + i + 1 && !isspace((unsigned char)end[-1])) {
                g_string_append(out, "<i>");
                append_inline_pango(out, s + i + 1, (gsize)(end - (s + i + 1)));
                g_string_append(out, "</i>");
                i = (gsize)(end - s) + 1;
                continue;
            }
        }
        /* Link: [text](url) */
        if (s[i] == '[') {
            const char *close_b = memchr(s + i + 1, ']', len - i - 1);
            if (close_b && (gsize)(close_b - s) + 1 < len && close_b[1] == '(') {
                gsize after_open = (gsize)(close_b - s) + 2;
                const char *close_p = memchr(s + after_open, ')', len - after_open);
                if (close_p) {
                    gsize tlen = (gsize)(close_b - (s + i + 1));
                    gsize ulen = (gsize)(close_p - (s + after_open));
                    const char *url = s + after_open;
                    if (ulen > 8 && (g_str_has_prefix(url, "https://") || g_str_has_prefix(url, "http://"))) {
                        g_string_append(out, "<a href=\"");
                        append_xml_escaped(out, url, ulen);
                        g_string_append(out, "\">");
                        append_xml_escaped(out, s + i + 1, tlen);
                        g_string_append(out, "</a>");
                    } else {
                        g_string_append(out, "<span foreground='#7ee2a0'>");
                        append_xml_escaped(out, s + i + 1, tlen);
                        g_string_append(out, "</span>");
                    }
                    i = (gsize)(close_p - s) + 1;
                    continue;
                }
            }
        }
        append_xml_escaped(out, s + i, 1);
        i++;
    }
}

static char *prose_to_pango(const char *prose, gsize len) {
    GString *out = g_string_new("");
    const char *p = prose;
    const char *end = prose + len;
    gboolean first = TRUE;

    while (p < end) {
        const char *nl = memchr(p, '\n', (gsize)(end - p));
        const char *line_end = nl ? nl : end;
        gsize llen = (gsize)(line_end - p);
        while (llen > 0 && p[llen - 1] == '\r') llen--;

        if (!first) g_string_append_c(out, '\n');
        first = FALSE;

        /* Skip leading spaces for structural checks */
        gsize lead = 0;
        while (lead < llen && p[lead] == ' ') lead++;
        const char *t = p + lead;
        gsize tlen = llen - lead;

        /* Horizontal rule: --- or *** */
        if (tlen >= 3 && (t[0] == '-' || t[0] == '*' || t[0] == '_')) {
            gboolean hr = TRUE;
            for (gsize k = 0; k < tlen; k++) {
                if (t[k] != t[0] && t[k] != ' ') { hr = FALSE; break; }
            }
            if (hr) {
                g_string_append(out, "<span foreground='#555562'>──────────────────────────</span>");
                p = nl ? nl + 1 : end;
                continue;
            }
        }

        /* Headings: # .. ###### */
        if (tlen > 1 && t[0] == '#') {
            gsize hashes = 0;
            while (hashes < tlen && hashes < 6 && t[hashes] == '#') hashes++;
            if (hashes < tlen && t[hashes] == ' ') {
                const char *htext = t + hashes + 1;
                gsize hlen = tlen - hashes - 1;
                const char *sz = (hashes == 1) ? "large" : (hashes == 2) ? "medium" : "medium";
                g_string_append_printf(out, "<span weight='bold' size='%s'>", sz);
                append_inline_pango(out, htext, hlen);
                g_string_append(out, "</span>");
                p = nl ? nl + 1 : end;
                continue;
            }
        }

        /* Blockquote: > ... */
        if (tlen >= 1 && t[0] == '>' && (tlen == 1 || t[1] == ' ')) {
            const char *q = tlen > 1 ? t + 2 : t + 1;
            gsize qlen = tlen > 1 ? tlen - 2 : 0;
            g_string_append(out, "<span foreground='#9a9aa5'>│ <i>");
            append_inline_pango(out, q, qlen);
            g_string_append(out, "</i></span>");
            p = nl ? nl + 1 : end;
            continue;
        }

        /* Bullet list: - item or * item */
        if (tlen >= 2 && (t[0] == '-' || t[0] == '*') && t[1] == ' ') {
            for (gsize k = 0; k < lead; k++) g_string_append_c(out, ' ');
            g_string_append(out, "<span foreground='#7ee2a0'>•</span> ");
            append_inline_pango(out, t + 2, tlen - 2);
            p = nl ? nl + 1 : end;
            continue;
        }

        append_inline_pango(out, p, llen);
        p = nl ? nl + 1 : end;
    }

    return g_string_free(out, FALSE);
}

static void free_closure_data(gpointer data, GClosure *closure) {
    (void)closure;
    g_free(data);
}

static void on_copy_code_clicked(GtkButton *btn, gpointer data) {
    const char *code = data;
    GtkClipboard *cb = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
    if (cb && code) {
        gtk_clipboard_set_text(cb, code, -1);
    }
    gtk_button_set_label(btn, "Copied!");
}

static GtkWidget *make_code_block_widget(const char *lang, const char *code) {
    GtkWidget *frame = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(frame), "code-block");
    gtk_widget_set_hexpand(frame, TRUE);

    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_style_context_add_class(gtk_widget_get_style_context(header), "code-header");
    GtkWidget *lang_lbl = gtk_label_new((lang && *lang) ? lang : "code");
    gtk_label_set_xalign(GTK_LABEL(lang_lbl), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(lang_lbl), "code-lang");
    gtk_box_pack_start(GTK_BOX(header), lang_lbl, TRUE, TRUE, 0);

    GtkWidget *copy_btn = gtk_button_new_with_label("Copy");
    gtk_style_context_add_class(gtk_widget_get_style_context(copy_btn), "code-copy-btn");
    g_signal_connect_data(copy_btn, "clicked", G_CALLBACK(on_copy_code_clicked),
                          g_strdup(code), free_closure_data, 0);
    gtk_box_pack_start(GTK_BOX(header), copy_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(frame), header, FALSE, FALSE, 0);

    GtkWidget *scroller = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
    GtkWidget *code_lbl = gtk_label_new(code);
    gtk_label_set_selectable(GTK_LABEL(code_lbl), TRUE);
    gtk_label_set_xalign(GTK_LABEL(code_lbl), 0.0);
    gtk_label_set_line_wrap(GTK_LABEL(code_lbl), FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(code_lbl), "code-body");
    gtk_container_add(GTK_CONTAINER(scroller), code_lbl);
    gtk_box_pack_start(GTK_BOX(frame), scroller, FALSE, FALSE, 0);

    return frame;
}

static void add_prose_label(GtkWidget *box, const char *text, gsize len) {
    /* Trim leading/trailing blank lines around code blocks. */
    while (len > 0 && (*text == '\n' || *text == '\r')) { text++; len--; }
    while (len > 0 && (text[len - 1] == '\n' || text[len - 1] == '\r')) { len--; }
    if (len == 0) return;

    char *markup = prose_to_pango(text, len);
    GtkWidget *lbl = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(lbl), markup);
    gtk_label_set_line_wrap(GTK_LABEL(lbl), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(lbl), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(lbl), 68);
    gtk_label_set_selectable(GTK_LABEL(lbl), TRUE);
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0);
    gtk_box_pack_start(GTK_BOX(box), lbl, FALSE, FALSE, 0);
    g_free(markup);
}

static void populate_markdown_box(GtkWidget *box, const char *md) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(box));
    for (GList *l = children; l; l = l->next) {
        gtk_widget_destroy(GTK_WIDGET(l->data));
    }
    g_list_free(children);

    if (!md || !*md) {
        gtk_widget_show_all(box);
        return;
    }

    const char *p = md;
    const char *end = md + strlen(md);
    const char *prose_start = p;

    while (p < end) {
        /* Fenced code block only starts at beginning of a line (optional leading spaces). */
        gboolean at_line_start = (p == md || p[-1] == '\n');
        const char *fence = p;
        if (at_line_start) {
            while (fence < end && *fence == ' ') fence++;
            if (end - fence >= 3 && fence[0] == '`' && fence[1] == '`' && fence[2] == '`') {
                if (p > prose_start) {
                    add_prose_label(box, prose_start, (gsize)(p - prose_start));
                }
                const char *lang_start = fence + 3;
                const char *nl = memchr(lang_start, '\n', (gsize)(end - lang_start));
                char *lang = NULL;
                const char *code_start = end;
                if (nl) {
                    gsize llen = (gsize)(nl - lang_start);
                    while (llen > 0 && lang_start[llen - 1] == '\r') llen--;
                    lang = g_strstrip(g_strndup(lang_start, llen));
                    code_start = nl + 1;
                } else {
                    lang = g_strstrip(g_strdup(lang_start));
                }

                /* Find closing ``` at the start of a line; if streaming (unclosed), consume to end. */
                const char *q = code_start;
                const char *code_end = end;
                const char *next_pos = end;
                while (q < end) {
                    const char *line_nl = memchr(q, '\n', (gsize)(end - q));
                    const char *line_end = line_nl ? line_nl : end;
                    const char *s = q;
                    while (s < line_end && *s == ' ') s++;
                    if (line_end - s >= 3 && s[0] == '`' && s[1] == '`' && s[2] == '`') {
                        code_end = q;
                        next_pos = line_nl ? line_nl + 1 : end;
                        break;
                    }
                    q = line_nl ? line_nl + 1 : end;
                }
                gsize clen = (gsize)(code_end - code_start);
                if (clen > 0 && code_start[clen - 1] == '\n') clen--;
                char *code = g_strndup(code_start, clen);
                GtkWidget *cb = make_code_block_widget(lang, code);
                gtk_box_pack_start(GTK_BOX(box), cb, FALSE, FALSE, 0);
                g_free(code);
                g_free(lang);

                p = next_pos;
                prose_start = p;
                continue;
            }
        }
        const char *nl = memchr(p, '\n', (gsize)(end - p));
        p = nl ? nl + 1 : end;
    }

    if (end > prose_start) {
        add_prose_label(box, prose_start, (gsize)(end - prose_start));
    }

    gtk_widget_show_all(box);
}

static gboolean flush_assistant_render_cb(gpointer data) {
    ChatApp *app = data;
    app->render_timer_id = 0;
    if (g_atomic_int_get(&app->dead) || !app->assistant_box) return G_SOURCE_REMOVE;
    populate_markdown_box(app->assistant_box, app->assistant_text->str);
    scroll_bottom(app);
    return G_SOURCE_REMOVE;
}

static void schedule_assistant_render(ChatApp *app, gboolean immediate) {
    if (!app->assistant_box) return;
    if (immediate) {
        if (app->render_timer_id) {
            g_source_remove(app->render_timer_id);
            app->render_timer_id = 0;
        }
        populate_markdown_box(app->assistant_box, app->assistant_text->str);
        scroll_bottom(app);
        return;
    }
    if (!app->render_timer_id) {
        app->render_timer_id = g_timeout_add(40, flush_assistant_render_cb, app);
    }
}

/* ---------- Message bubbles ---------- */

static GtkWidget *make_bubble(ChatApp *app, const char *text, gboolean user,
                              const char *style_class, GtkLabel **label_out) {
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_margin_start(row, 14);
    gtk_widget_set_margin_end(row, 14);
    gtk_widget_set_margin_top(row, 4);
    gtk_widget_set_margin_bottom(row, 4);

    GtkWidget *bubble = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(bubble), style_class);
    gtk_widget_set_halign(bubble, user ? GTK_ALIGN_END : GTK_ALIGN_START);
    if (!user) {
        gtk_widget_set_hexpand(bubble, TRUE);
        gtk_widget_set_halign(bubble, GTK_ALIGN_FILL);
    }

    GtkLabel *label = NULL;
    if (text) {
        label = GTK_LABEL(gtk_label_new(text));
        gtk_label_set_line_wrap(label, TRUE);
        gtk_label_set_line_wrap_mode(label, PANGO_WRAP_WORD_CHAR);
        gtk_label_set_max_width_chars(label, user ? 52 : 68);
        gtk_label_set_selectable(label, TRUE);
        gtk_label_set_xalign(label, 0.0);
        gtk_box_pack_start(GTK_BOX(bubble), GTK_WIDGET(label), FALSE, FALSE, 0);
    }

    gtk_box_pack_start(GTK_BOX(row), bubble, !user, !user, 0);
    gtk_box_pack_start(GTK_BOX(app->messages), row, FALSE, FALSE, 0);
    gtk_widget_show_all(row);
    if (label_out) *label_out = label;
    scroll_bottom(app);
    return bubble;
}

static void add_system_message(ChatApp *app, const char *text) {
    GtkLabel *label = GTK_LABEL(gtk_label_new(text));
    gtk_label_set_line_wrap(label, TRUE);
    gtk_label_set_selectable(label, TRUE);
    gtk_label_set_xalign(label, 0.5);
    gtk_widget_set_halign(GTK_WIDGET(label), GTK_ALIGN_CENTER);
    gtk_widget_set_margin_start(GTK_WIDGET(label), 32);
    gtk_widget_set_margin_end(GTK_WIDGET(label), 32);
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
        add_system_message(app, "Pamela não está rodando no momento.");
        return;
    }
    make_bubble(app, text, TRUE, "bubble-user", NULL);
    char *line = build_command(app, "prompt", text);
    send_line(app, line);
    g_free(line);
    app->busy = TRUE;
    set_status(app, "Pamela trabalhando…");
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
    if (app->assistant_box) return;
    g_string_truncate(app->assistant_text, 0);
    app->assistant_box = make_bubble(app, NULL, FALSE, "bubble-assistant", NULL);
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

/* ---------- Interactive extension UI requests (ask_user / confirm / select / input) ---------- */

static void send_ext_response_value(ChatApp *app, const char *id, const char *value) {
    JsonBuilder *b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "type");
    json_builder_add_string_value(b, "extension_ui_response");
    json_builder_set_member_name(b, "id");
    json_builder_add_string_value(b, id);
    json_builder_set_member_name(b, "value");
    json_builder_add_string_value(b, value);
    json_builder_end_object(b);
    JsonGenerator *gen = json_generator_new();
    json_generator_set_root(gen, json_builder_get_root(b));
    char *line = json_generator_to_data(gen, NULL);
    send_line(app, line);
    g_free(line);
    g_object_unref(gen);
    g_object_unref(b);
}

static void send_ext_response_confirm(ChatApp *app, const char *id, gboolean confirmed) {
    JsonBuilder *b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "type");
    json_builder_add_string_value(b, "extension_ui_response");
    json_builder_set_member_name(b, "id");
    json_builder_add_string_value(b, id);
    json_builder_set_member_name(b, "confirmed");
    json_builder_add_boolean_value(b, confirmed);
    json_builder_end_object(b);
    JsonGenerator *gen = json_generator_new();
    json_generator_set_root(gen, json_builder_get_root(b));
    char *line = json_generator_to_data(gen, NULL);
    send_line(app, line);
    g_free(line);
    g_object_unref(gen);
    g_object_unref(b);
}

static void send_ext_response_cancel(ChatApp *app, const char *id) {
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

typedef struct {
    ChatApp *app;
    char *id;
    char *value;
    gboolean is_confirm;
    gboolean confirmed;
    gboolean cancelled;
    GtkWidget *controls;
    GtkWidget *result_lbl;
    GtkWidget *input_widget; /* GtkEntry or GtkTextView */
    gboolean is_editor;
    gboolean answered;
} AskCtx;

static void finalize_ask(AskCtx *ctx, const char *summary) {
    ctx->answered = TRUE;
    gtk_widget_set_sensitive(ctx->controls, FALSE);
    gtk_widget_hide(ctx->controls);
    gtk_label_set_text(GTK_LABEL(ctx->result_lbl), summary);
    gtk_widget_show(ctx->result_lbl);
    set_status(ctx->app, "Pamela trabalhando…");
    scroll_bottom(ctx->app);
}

static void on_ask_option_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    AskCtx *ctx = data;
    if (ctx->answered) return;
    if (ctx->cancelled) {
        send_ext_response_cancel(ctx->app, ctx->id);
        finalize_ask(ctx, "✗ Cancelled");
    } else if (ctx->is_confirm) {
        send_ext_response_confirm(ctx->app, ctx->id, ctx->confirmed);
        finalize_ask(ctx, ctx->confirmed ? "✓ Yes" : "✗ No");
    } else {
        send_ext_response_value(ctx->app, ctx->id, ctx->value);
        char *msg = g_strdup_printf("✓ %s", ctx->value);
        finalize_ask(ctx, msg);
        g_free(msg);
    }
}

static void submit_ask_input(AskCtx *ctx) {
    if (ctx->answered) return;
    char *val = NULL;
    if (ctx->is_editor) {
        GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(ctx->input_widget));
        GtkTextIter start, end;
        gtk_text_buffer_get_bounds(buf, &start, &end);
        val = gtk_text_buffer_get_text(buf, &start, &end, FALSE);
    } else {
        val = g_strdup(gtk_entry_get_text(GTK_ENTRY(ctx->input_widget)));
    }
    send_ext_response_value(ctx->app, ctx->id, val ? val : "");
    char *shown = truncate_str(val ? val : "", 120);
    char *msg = g_strdup_printf("✓ %s", shown);
    finalize_ask(ctx, msg);
    g_free(msg);
    g_free(shown);
    g_free(val);
}

static void on_ask_send_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    submit_ask_input(data);
}

static void on_ask_entry_activate(GtkEntry *entry, gpointer data) {
    (void)entry;
    submit_ask_input(data);
}

static void on_ask_cancel_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    AskCtx *ctx = data;
    if (ctx->answered) return;
    send_ext_response_cancel(ctx->app, ctx->id);
    finalize_ask(ctx, "✗ Cancelled");
}

static void handle_extension_ui_request(ChatApp *app, JsonObject *root) {
    const char *id = json_object_get_string_member(root, "id");
    const char *method = json_object_get_string_member(root, "method");
    if (!id || !method) return;

    if (strcmp(method, "notify") == 0) {
        const char *msg = json_object_has_member(root, "message")
            ? json_object_get_string_member(root, "message") : NULL;
        if (msg && *msg) add_system_message(app, msg);
        return;
    }

    if (strcmp(method, "select") && strcmp(method, "confirm") &&
        strcmp(method, "input") && strcmp(method, "editor")) {
        return; /* fire-and-forget: no response expected */
    }

    /* Flush any streaming markdown before showing the interactive card. */
    if (app->assistant_box) {
        schedule_assistant_render(app, TRUE);
        app->assistant_box = NULL;
    }

    const char *title = json_object_has_member(root, "title")
        ? json_object_get_string_member(root, "title") : "Pamela is asking:";
    const char *message = json_object_has_member(root, "message")
        ? json_object_get_string_member(root, "message") : NULL;

    GtkWidget *card = make_bubble(app, NULL, FALSE, "ask-card", NULL);
    GtkWidget *title_lbl = gtk_label_new(title ? title : "Question");
    gtk_label_set_line_wrap(GTK_LABEL(title_lbl), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(title_lbl), 64);
    gtk_label_set_xalign(GTK_LABEL(title_lbl), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(title_lbl), "ask-title");
    gtk_box_pack_start(GTK_BOX(card), title_lbl, FALSE, FALSE, 0);

    if (message && *message) {
        GtkWidget *msg_lbl = gtk_label_new(message);
        gtk_label_set_line_wrap(GTK_LABEL(msg_lbl), TRUE);
        gtk_label_set_max_width_chars(GTK_LABEL(msg_lbl), 64);
        gtk_label_set_xalign(GTK_LABEL(msg_lbl), 0.0);
        gtk_style_context_add_class(gtk_widget_get_style_context(msg_lbl), "ask-msg");
        gtk_box_pack_start(GTK_BOX(card), msg_lbl, FALSE, FALSE, 0);
    }

    GtkWidget *controls = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_margin_top(controls, 4);
    gtk_box_pack_start(GTK_BOX(card), controls, FALSE, FALSE, 0);

    GtkWidget *result_lbl = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(result_lbl), 0.0);
    gtk_label_set_line_wrap(GTK_LABEL(result_lbl), TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(result_lbl), "dim-label");
    gtk_box_pack_start(GTK_BOX(card), result_lbl, FALSE, FALSE, 0);
    gtk_widget_hide(result_lbl);

    if (strcmp(method, "select") == 0) {
        GtkWidget *btn_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        JsonArray *opts = json_object_has_member(root, "options")
            ? json_object_get_array_member(root, "options") : NULL;
        guint n = opts ? json_array_get_length(opts) : 0;
        for (guint i = 0; i < n; i++) {
            const char *opt = json_array_get_string_element(opts, i);
            if (!opt) continue;
            GtkWidget *btn = gtk_button_new_with_label(opt);
            gtk_widget_set_halign(btn, GTK_ALIGN_FILL);
            gtk_style_context_add_class(gtk_widget_get_style_context(btn), "ask-btn");
            AskCtx *ctx = g_new0(AskCtx, 1);
            ctx->app = app;
            ctx->id = g_strdup(id);
            ctx->value = g_strdup(opt);
            ctx->controls = controls;
            ctx->result_lbl = result_lbl;
            g_signal_connect(btn, "clicked", G_CALLBACK(on_ask_option_clicked), ctx);
            gtk_box_pack_start(GTK_BOX(btn_box), btn, FALSE, FALSE, 0);
        }
        GtkWidget *cancel = gtk_button_new_with_label("Cancel");
        gtk_widget_set_halign(cancel, GTK_ALIGN_START);
        gtk_style_context_add_class(gtk_widget_get_style_context(cancel), "ask-btn-cancel");
        AskCtx *cctx = g_new0(AskCtx, 1);
        cctx->app = app;
        cctx->id = g_strdup(id);
        cctx->cancelled = TRUE;
        cctx->controls = controls;
        cctx->result_lbl = result_lbl;
        g_signal_connect(cancel, "clicked", G_CALLBACK(on_ask_cancel_clicked), cctx);
        gtk_box_pack_start(GTK_BOX(controls), btn_box, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(controls), cancel, FALSE, FALSE, 0);
    } else if (strcmp(method, "confirm") == 0) {
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        GtkWidget *yes = gtk_button_new_with_label("Yes");
        gtk_style_context_add_class(gtk_widget_get_style_context(yes), "ask-btn-primary");
        AskCtx *yctx = g_new0(AskCtx, 1);
        yctx->app = app;
        yctx->id = g_strdup(id);
        yctx->is_confirm = TRUE;
        yctx->confirmed = TRUE;
        yctx->controls = controls;
        yctx->result_lbl = result_lbl;
        g_signal_connect(yes, "clicked", G_CALLBACK(on_ask_option_clicked), yctx);
        gtk_box_pack_start(GTK_BOX(row), yes, FALSE, FALSE, 0);

        GtkWidget *no = gtk_button_new_with_label("No");
        gtk_style_context_add_class(gtk_widget_get_style_context(no), "ask-btn-cancel");
        AskCtx *nctx = g_new0(AskCtx, 1);
        nctx->app = app;
        nctx->id = g_strdup(id);
        nctx->is_confirm = TRUE;
        nctx->confirmed = FALSE;
        nctx->controls = controls;
        nctx->result_lbl = result_lbl;
        g_signal_connect(no, "clicked", G_CALLBACK(on_ask_option_clicked), nctx);
        gtk_box_pack_start(GTK_BOX(row), no, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(controls), row, FALSE, FALSE, 0);
    } else if (strcmp(method, "input") == 0) {
        const char *ph = json_object_has_member(root, "placeholder")
            ? json_object_get_string_member(root, "placeholder") : "Type your answer…";
        GtkWidget *entry = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(entry), ph ? ph : "Type your answer…");
        gtk_style_context_add_class(gtk_widget_get_style_context(entry), "ask-entry");
        AskCtx *ctx = g_new0(AskCtx, 1);
        ctx->app = app;
        ctx->id = g_strdup(id);
        ctx->controls = controls;
        ctx->result_lbl = result_lbl;
        ctx->input_widget = entry;
        g_signal_connect(entry, "activate", G_CALLBACK(on_ask_entry_activate), ctx);
        gtk_box_pack_start(GTK_BOX(controls), entry, FALSE, FALSE, 0);

        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        GtkWidget *send = gtk_button_new_with_label("Send");
        gtk_style_context_add_class(gtk_widget_get_style_context(send), "ask-btn-primary");
        g_signal_connect(send, "clicked", G_CALLBACK(on_ask_send_clicked), ctx);
        gtk_box_pack_start(GTK_BOX(row), send, FALSE, FALSE, 0);

        GtkWidget *cancel = gtk_button_new_with_label("Cancel");
        gtk_style_context_add_class(gtk_widget_get_style_context(cancel), "ask-btn-cancel");
        g_signal_connect(cancel, "clicked", G_CALLBACK(on_ask_cancel_clicked), ctx);
        gtk_box_pack_start(GTK_BOX(row), cancel, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(controls), row, FALSE, FALSE, 0);
        gtk_widget_show_all(card);
        gtk_widget_hide(result_lbl);
        gtk_widget_grab_focus(entry);
        set_status(app, "Waiting for your answer…");
        scroll_bottom(app);
        return;
    } else if (strcmp(method, "editor") == 0) {
        const char *prefill = json_object_has_member(root, "prefill")
            ? json_object_get_string_member(root, "prefill") : "";
        GtkWidget *tv = gtk_text_view_new();
        gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(tv), GTK_WRAP_WORD_CHAR);
        gtk_widget_set_size_request(tv, -1, 90);
        gtk_style_context_add_class(gtk_widget_get_style_context(tv), "ask-editor");
        if (prefill && *prefill) {
            gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(tv)), prefill, -1);
        }
        AskCtx *ctx = g_new0(AskCtx, 1);
        ctx->app = app;
        ctx->id = g_strdup(id);
        ctx->controls = controls;
        ctx->result_lbl = result_lbl;
        ctx->input_widget = tv;
        ctx->is_editor = TRUE;
        gtk_box_pack_start(GTK_BOX(controls), tv, FALSE, FALSE, 0);

        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        GtkWidget *send = gtk_button_new_with_label("Send");
        gtk_style_context_add_class(gtk_widget_get_style_context(send), "ask-btn-primary");
        g_signal_connect(send, "clicked", G_CALLBACK(on_ask_send_clicked), ctx);
        gtk_box_pack_start(GTK_BOX(row), send, FALSE, FALSE, 0);

        GtkWidget *cancel = gtk_button_new_with_label("Cancel");
        gtk_style_context_add_class(gtk_widget_get_style_context(cancel), "ask-btn-cancel");
        g_signal_connect(cancel, "clicked", G_CALLBACK(on_ask_cancel_clicked), ctx);
        gtk_box_pack_start(GTK_BOX(row), cancel, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(controls), row, FALSE, FALSE, 0);
        gtk_widget_show_all(card);
        gtk_widget_hide(result_lbl);
        gtk_widget_grab_focus(tv);
        set_status(app, "Waiting for your answer…");
        scroll_bottom(app);
        return;
    }

    gtk_widget_show_all(card);
    gtk_widget_hide(result_lbl);
    set_status(app, "Waiting for your answer…");
    scroll_bottom(app);
}

static gboolean handle_eof_idle(gpointer data) {
    ChatApp *app = data;
    if (g_atomic_int_get(&app->dead)) return G_SOURCE_REMOVE;
    app->busy = FALSE;
    if (app->assistant_box) {
        schedule_assistant_render(app, TRUE);
        app->assistant_box = NULL;
    }
    set_status(app, NULL);
    if (app->to_pi) {
        add_system_message(app, "Pamela encerrou. Feche a janela e abra o Ask Pamela de novo.");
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
                    char *text = g_strdup_printf("Erro da Pamela: %s", err ? err : "falha ao enviar");
                    add_system_message(app, text);
                    g_free(text);
                    app->busy = FALSE;
                    set_status(app, NULL);
                }
            } else if (g_strcmp0(type, "agent_start") == 0) {
                app->busy = TRUE;
                set_status(app, "Pamela trabalhando…");
            } else if (g_strcmp0(type, "message_update") == 0) {
                JsonObject *ame = json_object_get_object_member(root, "assistantMessageEvent");
                const char *ame_type = ame ? json_object_get_string_member(ame, "type") : NULL;
                const char *delta = ame ? json_object_get_string_member(ame, "delta") : NULL;
                if (g_strcmp0(ame_type, "text_delta") == 0 && delta) {
                    ensure_assistant_bubble(app);
                    g_string_append(app->assistant_text, delta);
                    schedule_assistant_render(app, FALSE);
                } else if (g_strcmp0(ame_type, "thinking_delta") == 0) {
                    set_status(app, "Pamela pensando…");
                }
            } else if (g_strcmp0(type, "tool_execution_start") == 0) {
                if (app->assistant_box) {
                    schedule_assistant_render(app, TRUE);
                    app->assistant_box = NULL;
                }
                on_tool_start(app, root);
                set_status(app, "Pamela executando ferramenta…");
            } else if (g_strcmp0(type, "tool_execution_update") == 0) {
                on_tool_update(app, root);
            } else if (g_strcmp0(type, "tool_execution_end") == 0) {
                on_tool_end(app, root);
                set_status(app, app->busy ? "Pamela trabalhando…" : NULL);
            } else if (g_strcmp0(type, "agent_settled") == 0) {
                app->busy = FALSE;
                if (app->assistant_box) {
                    schedule_assistant_render(app, TRUE);
                    app->assistant_box = NULL;
                }
                set_status(app, NULL);
                gtk_widget_grab_focus(app->composer);
            } else if (g_strcmp0(type, "extension_ui_request") == 0) {
                handle_extension_ui_request(app, root);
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
    char *ext = g_build_filename(g_get_home_dir(), ".pi", "agent", "extensions", "ivy-ask-user.ts", NULL);
    gboolean exists = g_file_test(models, G_FILE_TEST_IS_REGULAR) &&
                      g_file_test(ext, G_FILE_TEST_IS_REGULAR);
    g_free(models);
    g_free(ext);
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

static gchar **build_pi_envp(void) {
    gchar **envp = g_get_environ();
    char *askpass = find_program("ivy-askpass");
    if (askpass) {
        envp = g_environ_setenv(envp, "SUDO_ASKPASS", askpass, TRUE);
        envp = g_environ_setenv(envp, "SSH_ASKPASS", askpass, TRUE);
        envp = g_environ_setenv(envp, "SSH_ASKPASS_REQUIRE", "force", TRUE);
        g_free(askpass);
    }

    /* Prepend private sudo shim dir so non-interactive `sudo <cmd>` uses -A. */
    char *shim_dir = g_build_filename(g_get_home_dir(), ".local", "share", "ivy", "pi", "bin", NULL);
    char *shim = g_build_filename(shim_dir, "sudo", NULL);
    if (!g_file_test(shim, G_FILE_TEST_IS_EXECUTABLE)) {
        g_free(shim_dir);
        g_free(shim);
        shim_dir = g_strdup("/opt/ivy/pi/bin");
        shim = g_build_filename(shim_dir, "sudo", NULL);
    }
    if (g_file_test(shim, G_FILE_TEST_IS_EXECUTABLE)) {
        const char *old_path = g_environ_getenv(envp, "PATH");
        char *new_path = old_path
            ? g_strdup_printf("%s:%s", shim_dir, old_path)
            : g_strdup(shim_dir);
        envp = g_environ_setenv(envp, "PATH", new_path, TRUE);
        g_free(new_path);
    }
    g_free(shim_dir);
    g_free(shim);
    return envp;
}

static gboolean spawn_pi(ChatApp *app) {
    ensure_pi_setup();
    char *pi = find_program("pi");
    if (!pi) {
        add_system_message(app, "Pamela não está disponível no momento.");
        return FALSE;
    }
    int stdin_fd = -1, stdout_fd = -1, stderr_fd = -1;
    gchar *argv[] = {pi, "--mode", "rpc", NULL};
    gchar **envp = build_pi_envp();
    GError *err = NULL;
    if (!g_spawn_async_with_pipes(g_get_home_dir(), argv, envp,
                                  G_SPAWN_DO_NOT_REAP_CHILD,
                                  NULL, NULL, &app->pid,
                                  &stdin_fd, &stdout_fd, &stderr_fd, &err)) {
        char *text = g_strdup_printf("Pamela não está disponível no momento.%s%s",
                                     err ? " " : "", err ? err->message : "");
        add_system_message(app, text);
        g_free(text);
        if (err) g_error_free(err);
        g_strfreev(envp);
        g_free(pi);
        return FALSE;
    }
    g_strfreev(envp);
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
    if (app->render_timer_id) {
        g_source_remove(app->render_timer_id);
        app->render_timer_id = 0;
    }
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
    gtk_main_quit();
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
    gtk_window_set_title(GTK_WINDOW(window), "Pamela");
    gtk_window_set_default_size(GTK_WINDOW(window), 760, 880);
    gtk_window_set_decorated(GTK_WINDOW(window), FALSE);

    if (app->popup_mode && gtk_layer_is_supported()) {
        /* Popup over the current screen (like Spotlight), not a Space window:
           layer-shell Overlay surface with an RGBA visual for translucency.
           --window mode skips this and opens as a normal app window. */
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
    }

    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_data(css, APP_CSS, -1, NULL);
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(),
                                              GTK_STYLE_PROVIDER(css),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(vbox), "popup-panel");
    if (app->popup_mode && gtk_layer_is_supported()) {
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
    }
    gtk_container_add(GTK_CONTAINER(window), vbox);

    /* Header: centered Pamela title only (no window buttons — Esc closes,
       like Spotlight; --window mode is a normal app window). */
    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_style_context_add_class(gtk_widget_get_style_context(header), "header");

    GtkWidget *titles = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(titles, TRUE);
    GtkWidget *title = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(title), "<b>Pamela</b>");
    gtk_widget_set_halign(title, GTK_ALIGN_CENTER);
    gtk_box_pack_start(GTK_BOX(titles), title, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(header), titles, TRUE, TRUE, 0);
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
    gtk_widget_set_margin_start(app->status, 18);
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
    gtk_widget_set_hexpand(composer_box, TRUE);
    app->composer = gtk_text_view_new();
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(app->composer), GTK_WRAP_WORD_CHAR);
    gtk_widget_set_size_request(app->composer, -1, 44);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(app->composer), 4);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(app->composer), 4);
    g_signal_connect(app->composer, "key-press-event", G_CALLBACK(on_composer_key), app);
    /* GtkTextView has no placeholder API in GTK3: overlay a dim label. */
    GtkWidget *overlay = gtk_overlay_new();
    gtk_container_add(GTK_CONTAINER(overlay), app->composer);
    GtkWidget *placeholder = gtk_label_new("Ask Pamela…");
    gtk_widget_set_halign(placeholder, GTK_ALIGN_START);
    gtk_widget_set_valign(placeholder, GTK_ALIGN_START);
    gtk_widget_set_margin_start(placeholder, 6);
    gtk_widget_set_margin_top(placeholder, 6);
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

static char *parse_prompt_argv(int argc, char **argv, gboolean *popup_mode) {
    GString *out = g_string_new("");
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--window") == 0) {
            *popup_mode = FALSE;
        } else if (strcmp(argv[i], "--popup") == 0) {
            *popup_mode = TRUE;
        } else if (strcmp(argv[i], "--hex") == 0 && i + 1 < argc) {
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
    g_set_prgname("ivy-pi-chat");
    g_set_application_name("Pamela");
    gtk_init(&argc, &argv);

    ChatApp *app = g_new0(ChatApp, 1);
    app->assistant_text = g_string_new("");
    app->tools = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);
    app->pid = 0;
    app->popup_mode = TRUE;

    char *initial = parse_prompt_argv(argc, argv, &app->popup_mode);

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
