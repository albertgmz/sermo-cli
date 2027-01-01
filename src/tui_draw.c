/* Draws the current screen: title, list or posts, status line and help. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "term.h"
#include "tui_screen.h"

#define RESET "\x1b[0m"
#define MARK_COLOUR "\x1b[1;33m"
#define HEADER_COLOUR "\x1b[1;36m"

static void read_size(Tui *t)
{
    struct winsize w;
    int ok = ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == 0 && w.ws_col && w.ws_row;
    t->cols = ok ? w.ws_col : 80;
    t->rows = ok ? w.ws_row : 24;
}

size_t tui_view_height(const Tui *t)
{
    return t->rows > 2 ? (size_t)t->rows - 2 : 1;
}

static void put_row(sb_t *frame, int row, const char *text, int cols, int inverse)
{
    sb_appendf(frame, "\x1b[%d;1H\x1b[2K%s", row, inverse ? "\x1b[7m" : "");
    tui_fit(frame, text, cols, inverse);
    sb_append(frame, inverse ? RESET : "");
}

/* A row with its first `colored` bytes after `from` in colour; what does not fit is left out. */
static void put_colored(sb_t *frame, int row, const char *text, int cols, size_t from, size_t colored,
                        const char *colour)
{
    sb_t fit = {0};
    tui_fit(&fit, text, cols, 0);
    sb_appendf(frame, "\x1b[%d;1H\x1b[2K", row);
    if (from >= fit.len) {
        sb_append(frame, fit.data);
    } else {
        size_t n = colored < fit.len - from ? colored : fit.len - from;
        sb_appendn(frame, fit.data, from);
        sb_append(frame, colour);
        sb_appendn(frame, fit.data + from, n);
        sb_append(frame, RESET);
        sb_append(frame, fit.data + from + n);
    }
    sb_free(&fit);
}

static void draw_title(const Tui *t, const Screen *s, sb_t *frame)
{
    static const char *const names[] = {[SCR_FORUMS] = "Foros", [SCR_SEARCH] = "Búsqueda: "};
    sb_t suffix = {0}, line = {0}, bar = {0};
    sb_append(&suffix, "");
    if (tui_is_text(s) || s->kind == SCR_THREADS)
        sb_appendf(&suffix, " (página %lld de %lld)", s->page, s->pages);
    if (tui_is_text(s) && s->lines) {
        size_t end = s->top + tui_view_height(t);
        sb_appendf(&suffix, " %zu-%zu de %zu", s->top + 1, end < s->lines ? end : s->lines, s->lines);
    }
    sb_append(&line, "fcuba · ");
    if (s->kind == SCR_FORUMS || s->kind == SCR_SEARCH)
        sb_append(&line, names[s->kind]);
    sb_append(&line, s->title ? s->title : s->name);
    int room = t->cols - (int)utf8_width(suffix.data);
    tui_fit(&bar, line.data, room > 0 ? room : 0, 0);
    sb_append(&bar, suffix.data);
    put_row(frame, 1, bar.data, t->cols, 1);
    sb_free(&suffix);
    sb_free(&line);
    sb_free(&bar);
}

static void draw_item(const Tui *t, const Item *item, int row, int selected, sb_t *frame)
{
    if (item->mark && t->colour && !selected)
        put_colored(frame, row, item->label, t->cols, item->mark - 1, 1, MARK_COLOUR);
    else
        put_row(frame, row, item->label, t->cols, selected);
}

static void draw_list(const Tui *t, Screen *s, sb_t *frame)
{
    size_t height = tui_view_height(t);
    if (s->sel < s->top)
        s->top = s->sel;
    if (s->sel >= s->top + height)
        s->top = s->sel - height + 1;
    for (size_t i = 0; i < height; i++) {
        size_t at = s->top + i;
        if (at < s->count)
            draw_item(t, &s->items[at], (int)i + 2, at == s->sel, frame);
        else
            put_row(frame, (int)i + 2, "", t->cols, 0);
    }
}

static size_t count_lines(const char *s)
{
    size_t n = 0;
    for (; *s; s++)
        n += *s == '\n';
    return n;
}

/* Wraps the body post by post; starts[i] receives the line of the header of post i. */
static void wrap_posts(Screen *s, int cols, sb_t *out, size_t *starts)
{
    char *body = s->body.data ? s->body.data : "";
    size_t from = 0, lines = 0, seen = 0;
    sb_append(out, "");
    for (size_t i = 0; i < s->nposts; i++) {
        size_t at = s->posts[i].offset;
        if (at) {
            body[at - 1] = '\0'; /* the second newline before a header */
            tui_wrap(body + from, cols, out);
            body[at - 1] = '\n';
            lines += count_lines(out->data + seen);
            seen = out->len;
            from = at;
        }
        starts[i] = lines;
    }
    tui_wrap(body + from, cols, out);
}

/* Keeps the selected post on screen: else the first header in view, else the post being read. */
static void follow_selection(Screen *s, const size_t *starts, size_t height)
{
    if (s->sel < s->nposts && starts[s->sel] >= s->top && starts[s->sel] < s->top + height)
        return;
    size_t i = 0;
    while (i < s->nposts && starts[i] < s->top)
        i++;
    if (i < s->nposts && starts[i] < s->top + height)
        s->sel = i;
    else
        s->sel = i ? i - 1 : 0;
}

/* Only real post headers start at starts[], so server text cannot get their colour. */
static void draw_line(const Tui *t, const Screen *s, const size_t *starts, size_t at, const char *text, int row,
                      sb_t *frame)
{
    size_t post = 0;
    while (post < s->nposts && starts[post] != at)
        post++;
    int header = post < s->nposts;
    if (header && post != s->sel && t->colour)
        put_colored(frame, row, text, t->cols, 0, (size_t)-1, HEADER_COLOUR);
    else
        put_row(frame, row, text, t->cols, header && post == s->sel);
}

static void draw_text(const Tui *t, Screen *s, sb_t *frame)
{
    size_t height = tui_view_height(t);
    sb_t wrapped = {0};
    size_t *starts = xmalloc((s->nposts + 1) * sizeof *starts);
    wrap_posts(s, t->cols, &wrapped, starts);
    s->lines = count_lines(wrapped.data);
    size_t last = s->lines > height ? s->lines - height : 0;
    if (s->top > last)
        s->top = last;
    s->bottom = s->top == last;
    follow_selection(s, starts, height);
    char *line = wrapped.data;
    for (size_t i = 0; i < s->top; i++)
        line = strchr(line, '\n') + 1;
    for (size_t i = 0; i < height; i++) {
        char *end = strchr(line, '\n');
        if (end)
            *end = '\0';
        draw_line(t, s, starts, s->top + i, line, (int)i + 2, frame);
        line = end ? end + 1 : line + strlen(line);
    }
    free(starts);
    sb_free(&wrapped);
}

void tui_scroll_to_selected(Tui *t)
{
    Screen *s = tui_current(t);
    if (s->sel >= s->nposts)
        return;
    size_t *starts = xmalloc((s->nposts + 1) * sizeof *starts);
    sb_t wrapped = {0};
    wrap_posts(s, t->cols, &wrapped, starts);
    s->top = starts[s->sel];
    free(starts);
    sb_free(&wrapped);
}

/* Help -------------------------------------------------------------------- */

static void draw_help(const Tui *t, sb_t *frame)
{
    static const char *const lines[] = {
        "Flechas, j k    mover o desplazar una línea",
        "AvPág, RePág    una pantalla (también Espacio)",
        "g G             primero / último",
        "Enter           abrir",
        "Esc, b          atrás        q  atrás; salir en Foros",
        "< >             página anterior / siguiente",
        "r               recargar     /  buscar (en Foros)",
        "u               abrir el hilo en el primer mensaje no leído",
        "n p             mensaje siguiente / anterior",
        "c               responder; hilo o chat nuevo en las listas",
        "R e d           citar, editar, borrar el mensaje seleccionado",
        "",
        "Cualquier tecla cierra esta ayuda.",
    };
    size_t count = sizeof lines / sizeof lines[0];
    for (size_t i = 0; i < tui_view_height(t); i++)
        put_row(frame, (int)i + 2, i < count ? lines[i] : "", t->cols, 0);
}

/* The keys that do something on this screen. */
static void add_hints(const Tui *t, const Screen *s, sb_t *line)
{
    static const char *const keys[] = {
        [SCR_FORUMS] = "Enter abrir · / buscar · r · q salir",
        [SCR_THREADS] = "Enter abrir · r · b atrás",
        [SCR_RECENT] = "Enter abrir · r · b atrás",
        [SCR_SEARCH] = "Enter abrir · r · b atrás",
        [SCR_ALERTS] = "Enter abrir · r · b atrás",
        [SCR_CHATS] = "Enter abrir · r · b atrás",
        [SCR_THREAD] = "n/p g/G · r · b atrás",
        [SCR_CHAT] = "n/p mensaje · g/G · r · b atrás",
    };
    static const char *const writing[] = {
        [SCR_THREADS] = " · c nuevo · u no leído",
        [SCR_RECENT] = " · u no leído",
        [SCR_CHATS] = " · c nuevo",
        [SCR_THREAD] = " · c resp · R citar · e edit · d borrar",
        [SCR_CHAT] = " · c responder · d borrar",
    };
    sb_appendf(line, "? ayuda · %s", keys[s->kind]);
    if (s->pages > 1)
        sb_append(line, " · <> pág");
    if (t->has_key && s->kind < sizeof writing / sizeof writing[0] && writing[s->kind])
        sb_append(line, writing[s->kind]);
}

static void draw_status(const Tui *t, const Screen *s, sb_t *frame)
{
    sb_t line = {0};
    if (t->prompt)
        sb_appendf(&line, "%s%s", t->prompt, t->input.data ? t->input.data : "");
    else if (t->message.len)
        sb_append(&line, t->message.data);
    else
        add_hints(t, s, &line);
    put_row(frame, t->rows, line.data, t->cols, 0);
    sb_free(&line);
}

void tui_render(Tui *t)
{
    Screen *s = tui_current(t);
    sb_t frame = {0};
    read_size(t);
    if (t->help)
        draw_help(t, &frame);
    else if (tui_is_text(s)) {
        draw_text(t, s, &frame);
        if (s->kind == SCR_CHAT)
            tui_mark_read(t); /* read once its end is drawn; threads are marked on load */
    } else
        draw_list(t, s, &frame);
    /* The title goes last: the position it shows comes from drawing the text. */
    draw_title(t, s, &frame);
    draw_status(t, s, &frame);
    term_write(frame.data, frame.len);
    sb_free(&frame);
}
