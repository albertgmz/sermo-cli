#include "tui.h"

#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "mbedtls/platform_util.h"

#include "api.h"
#include "term.h"
#include "tui_screen.h"

/* Screens ----------------------------------------------------------------- */

Screen *tui_current(Tui *t)
{
    return &t->stack[t->depth - 1];
}

int tui_is_text(const Screen *s)
{
    return s->kind == SCR_THREAD || s->kind == SCR_CHAT;
}

void tui_message(Tui *t, const char *text)
{
    sb_free(&t->message);
    sb_append(&t->message, text);
}

/* Navigation -------------------------------------------------------------- */

/* Fetches the current screen again; on failure it keeps what it had. */
int tui_reload(Tui *t)
{
    Screen *s = tui_current(t);
    s->loaded = tui_now();
    if (tui_private(s->kind) && !t->has_key) {
        tui_message(t, NEED_KEY);
        return 0;
    }
    tui_message(t, "Cargando...");
    tui_render(t);
    if (!tui_load(t, s))
        return 0;
    if (!tui_is_text(s) && !s->count)
        tui_message(t, "(sin resultados)");
    tui_mark_read(t);
    return 1;
}

int tui_push(Tui *t, Kind kind, long long id, const char *name, long long page)
{
    if (t->depth == STACK_MAX) {
        tui_message(t, "Demasiadas pantallas abiertas; vuelve atrás");
        return 0;
    }
    t->stack[t->depth++] = (Screen){.kind = kind, .id = id, .page = page, .pages = page, .name = xstrdup(name)};
    return tui_reload(t);
}

void tui_pop(Tui *t)
{
    Screen *s = tui_current(t);
    tui_content_free(s);
    for (size_t i = 0; i < s->ncursors; i++)
        free(s->cursors[i]);
    free(s->cursors);
    free(tui_current(t)->name);
    t->depth--;
}

/* Back to the previous screen, fetched again if something on it has been read since. */
static void go_back(Tui *t)
{
    if (t->depth == 1)
        return;
    tui_pop(t);
    if (tui_current(t)->stale) {
        tui_current(t)->stale = 0;
        tui_reload(t);
    }
}

static void quit_or_back(Tui *t)
{
    if (t->depth > 1)
        go_back(t);
    else
        t->quit = 1;
}

static void open_item(Tui *t)
{
    Screen *s = tui_current(t);
    if (tui_is_text(s) || !s->count)
        return;
    const Item *item = &s->items[s->sel];
    if (s->kind == SCR_ALERTS)
        tui_open_alert(t, item);
    else if (item->opens == SCR_CHAT)
        tui_open_chat(t, item->id, item->name);
    else if (item->opens != SCR_NONE && tui_push(t, item->opens, item->id, item->name, item->page))
        tui_select_post(t, item->post);
}

static void move(Tui *t, long long delta)
{
    Screen *s = tui_current(t);
    size_t *at = tui_is_text(s) ? &s->top : &s->sel;
    long long limit = tui_is_text(s) ? INT_MAX : (long long)s->count - 1; /* drawing clamps text */
    if (t->help) {
        at = &t->help_top;
        limit = (long long)tui_help_hidden(t);
    }
    long long to = (long long)*at + delta;
    if (to > limit)
        to = limit;
    *at = to > 0 ? (size_t)to : 0;
}

static void line_up(Tui *t)
{
    move(t, -1);
}

static void line_down(Tui *t)
{
    move(t, 1);
}

static void page_up(Tui *t)
{
    move(t, -(long long)tui_view_height(t));
}

static void page_down(Tui *t)
{
    move(t, (long long)tui_view_height(t));
}

static void to_top(Tui *t)
{
    move(t, -(long long)INT_MAX);
}

static void to_bottom(Tui *t)
{
    move(t, INT_MAX);
}

/* Moves the selection to another post and scrolls to its header. */
static void step_post(Tui *t, int delta)
{
    Screen *s = tui_current(t);
    if (!tui_is_text(s) || (delta < 0 ? !s->sel : s->sel + 1 >= s->nposts))
        return;
    s->sel = delta < 0 ? s->sel - 1 : s->sel + 1;
    tui_scroll_to_selected(t);
}

static void previous_post(Tui *t)
{
    step_post(t, -1);
}

static void next_post(Tui *t)
{
    step_post(t, 1);
}

static void turn_page(Tui *t, int delta)
{
    Screen *s = tui_current(t);
    long long to = s->page + delta;
    if (to < 1 || to > s->pages)
        return;
    s->page = to;
    if (tui_reload(t)) {
        tui_current(t)->sel = 0;
        tui_current(t)->top = 0;
    } else {
        s->page = to - delta;
    }
}

static void previous_page(Tui *t)
{
    turn_page(t, -1);
}

static void next_page(Tui *t)
{
    turn_page(t, 1);
}

static void refresh(Tui *t)
{
    tui_reload(t);
}

static void show_help(Tui *t)
{
    t->help = 1;
    t->help_top = 0;
}

void tui_ask(Tui *t, const char *label, void (*submit)(Tui *, const char *))
{
    sb_free(&t->input);
    t->prompt = label;
    t->submit = submit;
}

void tui_ask_secret(Tui *t, const char *label, void (*submit)(Tui *, const char *))
{
    tui_ask(t, label, submit);
    /* All the room at once: growing would leave copies behind. */
    t->input = (sb_t){.data = xmalloc(SECRET_MAX), .cap = SECRET_MAX};
    t->input.data[0] = '\0';
    t->secret = 1;
}

static void wipe(sb_t *secret)
{
    mbedtls_platform_zeroize(secret->data, secret->cap);
    sb_free(secret);
}

static void erase_input(Tui *t)
{
    sb_t *in = &t->input;
    while (in->len && ((unsigned char)in->data[in->len - 1] & 0xC0) == 0x80)
        in->len--;
    if (in->len)
        in->len--;
    if (in->data)
        in->data[in->len] = '\0';
}

static void search(Tui *t, const char *query)
{
    if (*query)
        tui_push(t, SCR_SEARCH, 0, query, 1);
}

static void start_search(Tui *t)
{
    if (tui_current(t)->kind == SCR_FORUMS)
        tui_ask(t, "Buscar: ", search);
}

static void submit_secret(Tui *t)
{
    sb_t typed = t->input;
    t->input = (sb_t){0};
    t->prompt = NULL;
    t->secret = 0;
    t->submit(t, typed.data);
    wipe(&typed);
}

static void submit_prompt(Tui *t)
{
    /* The handler may ask for something else, which reuses the input. */
    char *text = xstrdup(t->input.data ? trim(t->input.data) : "");
    t->prompt = NULL;
    t->submit(t, text);
    free(text);
}

static void cancel_prompt(Tui *t)
{
    if (t->secret)
        wipe(&t->input);
    t->secret = 0;
    t->prompt = NULL;
}

static void type_byte(Tui *t, char byte)
{
    if (!t->secret || t->input.len + 2 <= t->input.cap)
        sb_appendn(&t->input, &byte, 1);
}

static void prompt_key(Tui *t, int key)
{
    if (key == TUI_ESC)
        cancel_prompt(t);
    else if (key == '\r' || key == '\n')
        (t->secret ? submit_secret : submit_prompt)(t);
    else if (key == 127 || key == '\b')
        erase_input(t);
    else if (key >= ' ' && key < TUI_NONE)
        type_byte(t, (char)key);
}

static const struct {
    int key;
    void (*run)(Tui *);
    int moves; /* it also scrolls the help */
} bindings[] = {
    {TUI_UP, line_up, 1},      {'k', line_up, 1},      {TUI_DOWN, line_down, 1}, {'j', line_down, 1},
    {TUI_PGUP, page_up, 1},    {TUI_PGDN, page_down, 1}, {' ', page_down, 1},    {'g', to_top, 1},
    {'G', to_bottom, 1},       {'\r', open_item, 0},   {'\n', open_item, 0},     {TUI_ESC, go_back, 0},
    {'b', go_back, 0},         {'q', quit_or_back, 0}, {'r', refresh, 0},        {'<', previous_page, 0},
    {'>', next_page, 0},       {'?', show_help, 0},    {'/', start_search, 0},   {'n', next_post, 0},
    {'p', previous_post, 0},   {'c', tui_compose, 0},  {'R', tui_quote, 0},      {'e', tui_edit, 0},
    {'d', tui_delete, 0},      {'u', tui_open_unread, 0}, {'i', tui_sign_in, 0},
    {'o', tui_open_attachment, 0},
};

static void handle_key(Tui *t, int key)
{
    if (t->prompt) {
        prompt_key(t, key);
        return;
    }
    size_t count = sizeof bindings / sizeof bindings[0], i = 0;
    while (i < count && bindings[i].key != key)
        i++;
    /* Any key closes the help, except those that scroll it when it does not fit. */
    if (t->help && !(i < count && bindings[i].moves && tui_help_hidden(t))) {
        t->help = 0;
        return;
    }
    if (i < count) {
        sb_free(&t->message);
        t->poll_failed = 0;
        bindings[i].run(t);
    }
}

/* Main loop --------------------------------------------------------------- */

/* Reads and runs the pending keys; 0 on end of input. */
static int read_keys(Tui *t)
{
    char buf[256];
    ssize_t n = term_read(buf, sizeof buf);
    if (n <= 0)
        return n < 0 && errno == EINTR;
    t->drop = 0;
    for (size_t at = 0, used; at < (size_t)n && !t->quit && !t->drop; at += used)
        handle_key(t, tui_key(buf + at, (size_t)n - at, &used));
    mbedtls_platform_zeroize(buf, sizeof buf); /* it may have held a password */
    return 1;
}

static void event_loop(Tui *t)
{
    while (!t->quit) {
        /* The timeout bounds the delay if SIGWINCH lands just before poll. */
        int ready = term_ready(250);
        if (ready && !read_keys(t))
            break;
        int resized = term_resized();
        int refreshed = !t->quit && tui_tick(t);
        if (!t->quit && (ready || resized || refreshed))
            tui_render(t);
    }
}

static void select_first_forum(Screen *s)
{
    for (size_t i = s->count; i-- > 0;)
        if (s->items[i].opens == SCR_THREADS)
            s->sel = i;
}

/* SERMO_REFRESH_MS is only for the tests, so that they need not wait for a real poll. */
static long long refresh_interval(void)
{
    const char *set = getenv("SERMO_REFRESH_MS");
    long long ms = set ? atoll(set) : 0;
    return ms > 0 ? ms : 15000;
}

int tui_run(const Config *c)
{
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        fputs("La interfaz necesita un terminal\n", stderr);
        return 1;
    }
    if (MB_CUR_MAX == 1)
        setlocale(LC_CTYPE, "C.UTF-8"); /* the server always sends UTF-8 */
    if (term_start() != 0) {
        term_leave();
        fputs("No se pudo configurar el terminal\n", stderr);
        return 1;
    }
    const char *no_color = getenv("NO_COLOR");
    Tui t = {.api = api_new(c), .config = *c, .has_key = config_credential(c)[0] != '\0',
             .colour = !no_color || !*no_color, .refresh_ms = refresh_interval()};
    api_set_hint(t.api, SIGN_IN_HINT);
    tui_push(&t, SCR_FORUMS, 0, "", 1);
    select_first_forum(tui_current(&t));
    tui_render(&t);
    event_loop(&t);
    term_leave();
    while (t.depth)
        tui_pop(&t);
    sb_free(&t.message);
    cancel_prompt(&t);
    sb_free(&t.input);
    api_free(t.api);
    return 0;
}
