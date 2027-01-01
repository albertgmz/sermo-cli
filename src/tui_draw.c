/* Draws the current screen like an old bulletin board: banner, framed panel, key bar and prompt. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "term.h"
#include "tui_frame.h"
#include "tui_screen.h"

#define CURSOR "█"
#define COLUMNS_MIN 38 /* narrower lists and posts go without numbers, columns and frames */
#define TIME_COLS 6    /* " 03:04", the end of the date column */

static void read_size(Tui *t)
{
    struct winsize w;
    int ok = ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == 0 && w.ws_col && w.ws_row;
    t->cols = ok ? w.ws_col : 80;
    t->rows = ok ? w.ws_row : 24;
}

static int lists_threads(const Screen *s)
{
    return s->kind == SCR_THREADS || s->kind == SCR_RECENT;
}

static Layout layout_of(const Tui *t)
{
    return tui_layout(t->rows, t->cols, !t->help && lists_threads(&t->stack[t->depth - 1]));
}

size_t tui_view_height(const Tui *t)
{
    return (size_t)layout_of(t).height;
}

/* Starts a row inside the panel; end_row closes it at a fixed column, whatever the width of its text. */
static void begin_row(Canvas *c, const Layout *l, int row)
{
    canvas_row(c, row);
    if (l->framed) {
        canvas_print(c, ST_BORDER, "║");
        c->left--;
    }
}

static void end_row(Canvas *c, const Layout *l, int row)
{
    if (!l->framed)
        return;
    canvas_at(c, row, c->cols);
    canvas_print(c, ST_BORDER, "║");
}

/* Lists ------------------------------------------------------------------- */

/* The right-hand columns that fit next to a readable label. */
static int detail_cols(const Screen *s, const Item *item, int width)
{
    int cols = item->detail ? (int)utf8_width(item->detail) : 0;
    if (lists_threads(s) && width < 98)
        cols -= TIME_COLS;
    return width - cols >= COLUMNS_MIN ? cols : 0;
}

static int is_category(const Screen *s, const Item *item)
{
    return s->kind == SCR_FORUMS && item->opens == SCR_NONE;
}

/* The selected row or header is a single bar: every part of it has the same style. */
static Style barred(Style style, int selected)
{
    return selected ? ST_SELECTED : style;
}

static void draw_label(Canvas *c, const Screen *s, const Item *item, int detail, int selected)
{
    Style style = item->mark ? ST_BRIGHT : ST_TEXT;
    const char *leader = s->kind == SCR_FORUMS && detail ? "." : " ";
    int category = is_category(s, item);
    if (category) {
        style = ST_TITLE;
        leader = "─";
    }
    canvas_put(c, barred(style, selected), item->label, detail ? c->left - detail - 1 : c->left, 0);
    canvas_print(c, barred(ST_LINE, selected), " ");
    canvas_fill(c, barred(ST_LINE, selected), leader, c->left - detail - category);
}

/* number: text for the first column. Without colour the mark is still a "*". */
static void draw_item(Canvas *c, const Screen *s, const Item *item, const char *number, int selected)
{
    int wide = c->left >= COLUMNS_MIN;
    int detail = detail_cols(s, item, c->left);
    if (wide)
        canvas_print(c, barred(ST_LINE, selected), number);
    if (wide || item->mark)
        canvas_print(c, barred(ST_MARK, selected), item->mark ? "* " : "  ");
    draw_label(c, s, item, detail, selected);
    if (detail)
        canvas_put(c, barred(ST_DETAIL, selected), item->detail, detail, 0);
    canvas_fill(c, barred(ST_TEXT, selected), " ", c->left);
}

static void draw_row(Canvas *c, const Layout *l, const Screen *s, size_t at, int row)
{
    char number[24] = "     ";
    begin_row(c, l, row);
    if (at < s->count) {
        const Item *item = &s->items[at];
        if (!is_category(s, item))
            snprintf(number, sizeof number, "%3zu. ", at + 1);
        draw_item(c, s, item, number, at == s->sel);
    }
    end_row(c, l, row);
}

/* The names of the columns that thread_columns in tui_load.c fills. */
static void draw_heading(Canvas *c, const Layout *l, const Screen *s)
{
    static char label[] = "Tema", detail[] = "Autor        Resp.  Fecha            ";
    static const Item names = {.label = label, .detail = detail};
    int columns = detail_cols(s, &names, l->width);
    begin_row(c, l, l->top - 1);
    canvas_print(c, ST_HEADER, "  Nº   ");
    canvas_put(c, ST_HEADER, names.label, c->left - columns, 1);
    canvas_put(c, ST_HEADER, names.detail, columns, 0);
    end_row(c, l, l->top - 1);
}

static void draw_list(Canvas *c, const Layout *l, Screen *s)
{
    size_t height = (size_t)l->height;
    if (s->sel < s->top)
        s->top = s->sel;
    if (s->sel >= s->top + height)
        s->top = s->sel - height + 1;
    if (l->heading)
        draw_heading(c, l, s);
    for (size_t i = 0; i < height; i++)
        draw_row(c, l, s, s->top + i, l->top + (int)i);
}

/* Posts ------------------------------------------------------------------- */

static size_t count_lines(const char *s)
{
    size_t n = 0;
    for (; *s; s++)
        n += *s == '\n';
    return n;
}

/* Columns for the text of a post: its own frame takes two on each side. */
static int text_cols(const Layout *l)
{
    return l->width >= COLUMNS_MIN ? l->width - 4 : l->width;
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

/* The line on top of a post. The selected one is inverted, which needs no colour. */
static void draw_post_header(Canvas *c, const Screen *s, const Post *post, int selected, int boxed)
{
    Style corner = selected ? ST_PROMPT : ST_LINE, line = barred(ST_LINE, selected);
    Style date = barred(ST_DETAIL, selected);
    int date_cols = (int)strlen(post->date);
    sb_t who = {0};
    sb_append(&who, boxed ? "─ " : "--- ");
    if (s->kind == SCR_THREAD)
        sb_appendf(&who, "#%lld ", post->position);
    sb_append(&who, post->author);
    if (boxed)
        canvas_print(c, corner, "┌");
    canvas_put(c, barred(ST_HEADER, selected), who.data, c->left - date_cols - 5, 0);
    canvas_print(c, line, " ");
    if (boxed) {
        canvas_fill(c, line, "─", c->left - date_cols - 4);
        canvas_print(c, line, " ");
    }
    canvas_print(c, date, post->date);
    if (boxed) {
        canvas_print(c, line, " ─");
        canvas_print(c, corner, "┐");
    }
    sb_free(&who);
}

static Style text_style(const char *text)
{
    if (*text == '>')
        return ST_QUOTE;
    return strncmp(text, "    ", 4) == 0 ? ST_CODE : ST_TEXT;
}

/* One line of a post that is not its header; the last one closes its frame. */
static void draw_post_line(Canvas *c, const Layout *l, const char *text, int row, int selected, int last)
{
    Style line = selected ? ST_PROMPT : ST_LINE;
    int width = c->left;
    if (last) {
        canvas_print(c, line, "└");
        canvas_fill(c, line, "─", width - 2);
        canvas_print(c, line, "┘");
        return;
    }
    canvas_print(c, line, "│ ");
    canvas_put(c, text_style(text), text, width - 4, 1);
    canvas_at(c, row, l->framed + width);
    canvas_print(c, line, "│");
}

/* Only real posts start at starts[], so server text can get neither a header nor a frame. */
static void draw_line(Canvas *c, const Layout *l, const Screen *s, const size_t *starts, size_t at, const char *text,
                      int row)
{
    size_t post = 0;
    while (post + 1 < s->nposts && starts[post + 1] <= at)
        post++;
    int boxed = l->width >= COLUMNS_MIN;
    size_t end = post + 1 < s->nposts ? starts[post + 1] : s->lines;
    begin_row(c, l, row);
    if (s->nposts && at == starts[post]) {
        draw_post_header(c, s, &s->posts[post], post == s->sel, boxed);
    } else if (s->nposts && boxed && at < s->lines) {
        draw_post_line(c, l, text, row, post == s->sel, at + 1 == end);
    } else {
        canvas_print(c, text_style(text), text);
    }
    end_row(c, l, row);
}

static void draw_text(Canvas *c, const Layout *l, Screen *s)
{
    size_t height = (size_t)l->height;
    sb_t wrapped = {0};
    size_t *starts = xmalloc((s->nposts + 1) * sizeof *starts);
    wrap_posts(s, text_cols(l), &wrapped, starts);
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
        draw_line(c, l, s, starts, s->top + i, line, l->top + (int)i);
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
    Layout l = layout_of(t);
    size_t *starts = xmalloc((s->nposts + 1) * sizeof *starts);
    sb_t wrapped = {0};
    wrap_posts(s, text_cols(&l), &wrapped, starts);
    s->top = starts[s->sel];
    free(starts);
    sb_free(&wrapped);
}

/* Help -------------------------------------------------------------------- */

static void draw_help(Canvas *c, const Layout *l)
{
    static const struct {
        const char *keys, *what; /* what: NULL for a section */
    } lines[] = {
        {"Moverse", NULL},
        {"Flechas, j k", "mover o desplazar una línea"},
        {"AvPág, RePág", "una pantalla (también Espacio)"},
        {"g G", "primero / último"},
        {"n p", "mensaje siguiente / anterior"},
        {"< >", "página anterior / siguiente"},
        {"Abrir y volver", NULL},
        {"Enter", "abrir"},
        {"Esc, b, q", "atrás; q sale del programa en Foros"},
        {"u", "abrir el hilo en el primer mensaje no leído"},
        {"/", "buscar (en Foros)"},
        {"r", "recargar"},
        {"Escribir", NULL},
        {"c", "responder; hilo o chat nuevo en las listas"},
        {"R e d", "citar, editar, borrar el mensaje seleccionado"},
    };
    size_t count = sizeof lines / sizeof lines[0];
    for (size_t i = 0; i < (size_t)l->height; i++) {
        int row = l->top + (int)i;
        begin_row(c, l, row);
        if (i < count && !lines[i].what) {
            canvas_print(c, ST_LINE, "── ");
            canvas_print(c, ST_HEADER, lines[i].keys);
            canvas_print(c, ST_LINE, " ");
            canvas_fill(c, ST_LINE, "─", c->left);
        } else if (i < count) {
            canvas_print(c, ST_TITLE, l->framed ? "   " : "");
            canvas_put(c, ST_TITLE, lines[i].keys, 16, 1);
            canvas_print(c, ST_TEXT, lines[i].what);
        }
        end_row(c, l, row);
    }
}

/* Around the panel -------------------------------------------------------- */

static size_t unread_forums(const Tui *t)
{
    const Screen *forums = &t->stack[0];
    size_t n = 0;
    for (size_t i = 0; i < forums->count; i++)
        n += forums->items[i].mark != 0;
    return n;
}

static void draw_banner(const Tui *t, Canvas *c)
{
    static const char *const logo[] = {"  █▀▀ █▀▀ █▀█ █▀▄▀█ █▀█ ▄▄ █▀▀ █   █  ", "  ▄▄█ ██▄ █▀▄ █ ▀ █ █▄█    █▄▄ █▄▄ █  "};
    static const char *const name[] = {"░▒▓█ FCUBA.NET █▓▒░", "Foro en modo texto"};
    enum { INFO_COLS = 20 };
    char info[2][48];
    snprintf(info[0], sizeof info[0], "Usuario: %s", t->has_key ? "Miembro" : "Invitado");
    if (t->has_key)
        snprintf(info[1], sizeof info[1], "Foros sin leer: %zu", unread_forums(t));
    else
        snprintf(info[1], sizeof info[1], "Solo lectura");
    canvas_rule(c, 1, "╔", "╗", "SERMO-CLI", "FCUBA.NET");
    for (int i = 0; i < 2; i++) {
        canvas_row(c, i + 2);
        canvas_print(c, ST_BORDER, "║");
        canvas_print(c, ST_LOGO, logo[i]);
        canvas_put(c, ST_BANNER, name[i], c->left - 1 - INFO_COLS, 1);
        canvas_put(c, ST_BANNER, info[i], INFO_COLS, 1);
        canvas_print(c, ST_BORDER, "║");
    }
}

static void screen_name(const Tui *t, const Screen *s, sb_t *out)
{
    static const char *const names[] = {
        [SCR_FORUMS] = "Foros", [SCR_THREADS] = "Foro: ", [SCR_THREAD] = "Tema: ", [SCR_SEARCH] = "Búsqueda: ",
        [SCR_ALERTS] = "",      [SCR_CHATS] = "",          [SCR_CHAT] = "Chat: ",   [SCR_RECENT] = "",
    };
    if (t->help) {
        sb_append(out, "Ayuda");
        return;
    }
    sb_append(out, names[s->kind]);
    sb_append(out, s->title ? s->title : s->name);
}

/* Page, and lines in view or selected row. */
static void position(const Tui *t, const Screen *s, sb_t *out)
{
    sb_append(out, "");
    if (t->help)
        return;
    if (tui_is_text(s) || s->kind == SCR_THREADS)
        sb_appendf(out, "página %lld de %lld", s->page, s->pages);
    const char *dot = out->len ? " · " : "";
    if (tui_is_text(s) && s->lines) {
        size_t end = s->top + tui_view_height(t);
        sb_appendf(out, "%s%zu-%zu de %zu", dot, s->top + 1, end < s->lines ? end : s->lines, s->lines);
    } else if (s->count) {
        sb_appendf(out, "%s%zu/%zu", dot, s->sel + 1, s->count);
    }
}

static void draw_title(const Tui *t, const Layout *l, const Screen *s, Canvas *c)
{
    sb_t name = {0}, info = {0};
    screen_name(t, s, &name);
    position(t, s, &info);
    if (l->banner) {
        canvas_rule(c, 4, "╠", "╣", name.data, info.data);
    } else if (l->framed) {
        canvas_rule(c, 1, "╔", "╗", name.data, info.data);
    } else {
        canvas_row(c, 1);
        int room = c->left - (int)utf8_width(info.data) - 1;
        canvas_put(c, ST_BAR, name.data, room > 0 ? room : 0, 1);
        canvas_print(c, ST_BAR, " ");
        canvas_put(c, ST_BAR, info.data, c->left, 1);
    }
    sb_free(&name);
    sb_free(&info);
}

/* The keys that do something on this screen. */
static void add_hints(const Tui *t, const Screen *s, sb_t *line)
{
    static const char *const keys[] = {
        [SCR_FORUMS] = "[Enter]Abrir [/]Buscar [r]Recargar [q]Salir",
        [SCR_THREADS] = "[Enter]Abrir [r]Recargar [b]Atrás",
        [SCR_RECENT] = "[Enter]Abrir [r]Recargar [b]Atrás",
        [SCR_SEARCH] = "[Enter]Abrir [r]Recargar [b]Atrás",
        [SCR_ALERTS] = "[Enter]Abrir [r]Recargar [b]Atrás",
        [SCR_CHATS] = "[Enter]Abrir [r]Recargar [b]Atrás",
        [SCR_THREAD] = "[r]Recargar [b]Atrás",
        [SCR_CHAT] = "[r]Recargar [b]Atrás",
    };
    static const char *const writing[] = {
        [SCR_THREADS] = " [c]Nuevo [u]No leído",
        [SCR_RECENT] = " [u]No leído",
        [SCR_CHATS] = " [c]Nuevo",
        [SCR_THREAD] = " [c]Responder [R]Citar [e]Editar [d]Borrar",
        [SCR_CHAT] = " [c]Responder [d]Borrar",
    };
    sb_appendf(line, "[?]Ayuda %s", keys[s->kind]);
    if (s->pages > 1)
        sb_append(line, " [<>]Pág");
    if (t->has_key && s->kind < sizeof writing / sizeof writing[0] && writing[s->kind])
        sb_append(line, writing[s->kind]);
}

static const char *moving_hints(const Screen *s)
{
    return tui_is_text(s) ? "[↑↓]Línea [AvPág/RePág]Pantalla [g/G]Inicio/Fin [n/p]Mensaje"
                          : "[↑↓]Mover [AvPág/RePág]Pantalla [g/G]Inicio/Fin";
}

/* The keys that move go on the lower side of the frame, and the others on a bar under it. */
static void draw_keys(const Tui *t, const Screen *s, Canvas *c)
{
    sb_t all = {0}, moving = {0}, bar = {0};
    tui_fit_keys(&moving, moving_hints(s), c->cols - 6);
    canvas_row(c, t->rows - 2);
    canvas_print(c, ST_BORDER, t->help ? "╚" : "╚═ ");
    canvas_keys(c, ST_TITLE, ST_LINE, t->help ? "" : moving.data);
    canvas_print(c, ST_BORDER, t->help ? "" : " ");
    canvas_fill(c, ST_BORDER, "═", c->left - 1);
    canvas_print(c, ST_BORDER, "╝");
    add_hints(t, s, &all);
    tui_fit_keys(&bar, all.data, c->cols - 1);
    canvas_row(c, t->rows - 1);
    canvas_print(c, ST_BAR, " ");
    canvas_keys(c, ST_BAR_KEY, ST_BAR, t->help ? "[Cualquier tecla]Cerrar la ayuda" : bar.data);
    canvas_fill(c, ST_BAR, " ", c->left);
    sb_free(&all);
    sb_free(&moving);
    sb_free(&bar);
}

/* Without a frame the last row also has the keys. */
static void draw_idle(const Tui *t, const Layout *l, const Screen *s, Canvas *c)
{
    sb_t all = {0}, line = {0};
    if (l->framed) {
        canvas_print(c, ST_PROMPT, "Comando: ");
        canvas_print(c, ST_BRIGHT, CURSOR);
        return;
    }
    add_hints(t, s, &all);
    sb_appendf(&all, " %s", moving_hints(s));
    tui_fit_keys(&line, all.data, c->cols);
    canvas_keys(c, ST_TITLE, ST_TEXT, line.data);
    sb_free(&all);
    sb_free(&line);
}

static void draw_prompt(const Tui *t, const Layout *l, const Screen *s, Canvas *c)
{
    canvas_row(c, t->rows);
    if (t->prompt) {
        canvas_print(c, ST_PROMPT, t->prompt);
        canvas_print(c, ST_BRIGHT, t->input.data ? t->input.data : "");
        canvas_print(c, ST_BRIGHT, CURSOR);
    } else if (t->message.len) {
        int room = c->left - (int)utf8_width(t->message.data);
        canvas_print(c, ST_PROMPT, l->framed && room >= 2 ? "» " : "");
        canvas_print(c, ST_TITLE, t->message.data);
    } else if (t->help) {
        canvas_print(c, ST_PROMPT, "Pulsa cualquier tecla para volver ");
        canvas_print(c, ST_BRIGHT, CURSOR);
    } else {
        draw_idle(t, l, s, c);
    }
}

void tui_render(Tui *t)
{
    Screen *s = tui_current(t);
    read_size(t);
    Layout l = layout_of(t);
    Canvas c = {.rows = t->rows, .cols = t->cols, .colour = t->colour};
    if (t->help)
        draw_help(&c, &l);
    else if (tui_is_text(s)) {
        draw_text(&c, &l, s);
        if (s->kind == SCR_CHAT)
            tui_mark_read(t); /* read once its end is drawn; threads are marked on load */
    } else
        draw_list(&c, &l, s);
    /* The title goes after the text: the position it shows comes from drawing it. */
    if (l.banner)
        draw_banner(t, &c);
    draw_title(t, &l, s, &c);
    if (l.framed)
        draw_keys(t, s, &c);
    draw_prompt(t, &l, s, &c);
    term_write(c.out.data, c.out.len);
    sb_free(&c.out);
}
