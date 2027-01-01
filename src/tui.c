#include "tui.h"

#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#include <wchar.h>

#include "api.h"
#include "html.h"
#include "json.h"

#define STACK_MAX 16
#define PAGE_SIZE 20
#define NEED_KEY "Se necesita una clave API. Ejecuta: fcuba login"
#define HELP "jk mover · AvPág · Enter abrir · b atrás · <> pág · r recargar · / buscar · q"

/* Text -------------------------------------------------------------------- */

/* Length and columns of the first character; columns < 0 if unprintable. */
static size_t glyph(const char *s, size_t left, int *cols)
{
    long wc;
    size_t n = utf8_next(s, left, &wc);
    *cols = wc < 0 ? -1 : wcwidth((wchar_t)wc);
    return n;
}

void tui_fit(sb_t *out, const char *s, int cols, int pad)
{
    size_t left = strlen(s);
    int used = 0;
    sb_append(out, "");
    while (left) {
        int width;
        size_t n = glyph(s, left, &width);
        int shown = width < 0 ? 1 : width;
        if (used + shown > cols)
            break;
        sb_appendn(out, width < 0 ? "?" : s, width < 0 ? 1 : n);
        used += shown;
        s += n;
        left -= n;
    }
    for (; pad && used < cols; used++)
        sb_append(out, " ");
}

/* Bytes of s that fit in width columns; *space is the last place to break at (0 if none). */
static size_t fit_length(const char *s, size_t len, int width, size_t *space)
{
    size_t i = 0;
    int used = 0, word = 0;
    *space = 0;
    while (i < len) {
        int cols;
        size_t n = glyph(s + i, len - i, &cols);
        cols = cols < 0 ? 1 : cols;
        if (i && used + cols > width)
            break;
        if (s[i] != ' ')
            word = 1;
        else if (word)
            *space = i; /* leading indentation is not a break point */
        used += cols;
        i += n;
    }
    return i;
}

/* Bytes of s that go on a line of width columns; *next is where the following line starts. */
static size_t wrap_point(const char *s, size_t len, int width, size_t *next)
{
    size_t space;
    size_t cut = fit_length(s, len, width, &space);
    *next = len;
    if (cut == len)
        return len;
    if (s[cut] != ' ' && space)
        cut = space;
    *next = cut;
    while (*next < len && s[*next] == ' ')
        (*next)++;
    while (cut && s[cut - 1] == ' ')
        cut--;
    return cut;
}

static void wrap_line(const char *s, size_t len, int width, sb_t *out)
{
    int continued = 0;
    do {
        /* A continuation must not pass for a post header either. */
        int guard = continued && len >= 4 && memcmp(s, "--- ", 4) == 0;
        if (guard)
            sb_append(out, " ");
        continued = 1;
        size_t next;
        size_t cut = wrap_point(s, len, width - guard, &next);
        sb_appendn(out, s, cut);
        sb_append(out, "\n");
        s += next;
        len -= next;
    } while (len);
}

void tui_wrap(const char *text, int width, sb_t *out)
{
    sb_t flat = {0};
    sb_append(&flat, "");
    for (; *text; text++) {
        if (*text == '\t')
            sb_append(&flat, "    ");
        else
            sb_appendn(&flat, text, 1);
    }
    const char *line = flat.data;
    for (;;) {
        size_t len = strcspn(line, "\n");
        wrap_line(line, len, width, out);
        if (!line[len])
            break;
        line += len + 1;
    }
    sb_free(&flat);
}

/* Keys -------------------------------------------------------------------- */

static int sequence_key(const char *seq, size_t n)
{
    static const struct {
        const char *tail;
        int key;
    } known[] = {{"A", TUI_UP}, {"B", TUI_DOWN}, {"5~", TUI_PGUP}, {"6~", TUI_PGDN}};
    for (size_t i = 0; i < sizeof known / sizeof known[0]; i++)
        if (strlen(known[i].tail) == n && memcmp(known[i].tail, seq, n) == 0)
            return known[i].key;
    return TUI_NONE;
}

int tui_key(const char *buf, size_t n, size_t *used)
{
    *used = 1;
    if (buf[0] != '\x1b')
        return (unsigned char)buf[0];
    if (n < 2 || (buf[1] != '[' && buf[1] != 'O'))
        return TUI_ESC;
    size_t end = 2;
    while (end < n && (buf[end] < 0x40 || buf[end] > 0x7E))
        end++;
    *used = end < n ? end + 1 : n;
    return sequence_key(buf + 2, *used - 2);
}

/* Terminal ---------------------------------------------------------------- */

static struct termios saved_mode;
static volatile sig_atomic_t raw_active, resized;

static void put_terminal(const char *data, size_t len)
{
    while (len) {
        ssize_t n = write(STDOUT_FILENO, data, len);
        if (n < 0 && errno != EINTR)
            return;
        if (n > 0) {
            data += n;
            len -= (size_t)n;
        }
    }
}

/* Async-signal-safe. */
static void restore_terminal(void)
{
    static const char leave[] = "\x1b[0m\x1b[?25h\x1b[?1049l";
    if (!raw_active)
        return;
    raw_active = 0;
    put_terminal(leave, sizeof leave - 1);
    tcsetattr(STDIN_FILENO, TCSADRAIN, &saved_mode);
}

static void on_fatal_signal(int number)
{
    restore_terminal();
    signal(number, SIG_DFL);
    raise(number);
}

static void on_resize(int number)
{
    (void)number;
    resized = 1;
}

static void handle_signal(int number, void (*handler)(int))
{
    struct sigaction action = {0};
    action.sa_handler = handler;
    sigemptyset(&action.sa_mask);
    sigaction(number, &action, NULL);
}

static int enter_terminal(void)
{
    if (tcgetattr(STDIN_FILENO, &saved_mode) != 0)
        return -1;
    struct termios raw = saved_mode;
    raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO | IEXTEN);
    raw.c_iflag &= ~(tcflag_t)(IXON | ICRNL);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    raw.c_cc[VSUSP] = _POSIX_VDISABLE; /* suspending would leave the terminal raw */
    atexit(restore_terminal);
    handle_signal(SIGINT, on_fatal_signal);
    handle_signal(SIGTERM, on_fatal_signal);
    handle_signal(SIGHUP, on_fatal_signal);
    handle_signal(SIGQUIT, on_fatal_signal);
    handle_signal(SIGWINCH, on_resize);
    raw_active = 1;
    if (tcsetattr(STDIN_FILENO, TCSADRAIN, &raw) != 0)
        return -1;
    static const char enter[] = "\x1b[?1049h\x1b[?25l\x1b[2J";
    put_terminal(enter, sizeof enter - 1);
    return 0;
}

/* Screens ----------------------------------------------------------------- */

typedef enum { SCR_NONE, SCR_FORUMS, SCR_THREADS, SCR_THREAD, SCR_SEARCH, SCR_ALERTS, SCR_CHATS, SCR_CHAT } Kind;

typedef struct {
    char *label;
    char *name; /* heading of the screen it opens */
    long long id;
    Kind opens;
} Item;

typedef struct {
    Kind kind;
    long long id, page, pages;
    char *name;  /* heading given by the parent, or the search query */
    char *title; /* heading given by the server */
    Item *items; /* list screens */
    size_t count;
    sb_t body; /* reading screens */
    size_t sel, top;
} Screen;

typedef struct {
    Api *api;
    int has_key, quit, help, prompting;
    int rows, cols;
    sb_t message, input;
    Screen stack[STACK_MAX];
    int depth;
} Tui;

static Screen *current(Tui *t)
{
    return &t->stack[t->depth - 1];
}

static int is_text(const Screen *s)
{
    return s->kind == SCR_THREAD || s->kind == SCR_CHAT;
}

static void content_free(Screen *s)
{
    for (size_t i = 0; i < s->count; i++) {
        free(s->items[i].label);
        free(s->items[i].name);
    }
    free(s->items);
    free(s->title);
    sb_free(&s->body);
    s->items = NULL;
    s->title = NULL;
    s->count = 0;
}

/* Takes ownership of label. */
static void add_item(Screen *s, char *label, const char *name, long long id, Kind opens)
{
    s->items = xrealloc(s->items, (s->count + 1) * sizeof *s->items);
    s->items[s->count++] = (Item){label, str_oneline(name), id, opens};
}

static void add_raw(sb_t *sb, const char *text)
{
    char *line = str_oneline(text);
    sb_append(sb, line);
    free(line);
}

static void add_text(sb_t *sb, const Json *j)
{
    add_raw(sb, json_str(j));
}

static void add_date(sb_t *sb, const Json *j)
{
    char date[17];
    format_date(json_str(j), date);
    sb_append(sb, date);
}

/* Loading ----------------------------------------------------------------- */

static void set_message(Tui *t, const char *text)
{
    sb_free(&t->message);
    sb_append(&t->message, text);
}

static Json *get(Tui *t, const char *path)
{
    sb_free(&t->message);
    return api_get_json(t->api, path, &t->message);
}

static const Json *list_of(Tui *t, const Json *j, const char *name)
{
    const Json *list = json_get(j, name);
    if (json_type(list) == JSON_ARRAY)
        return list;
    set_message(t, "Respuesta inesperada del servidor");
    return NULL;
}

static void forum_item(Screen *s, const Json *node)
{
    const char *type = json_str(json_get(node, "type"));
    int category = type && strcmp(type, "category") == 0;
    sb_t label = {0};
    sb_appendf(&label, "%*s", (int)(json_int(json_get(node, "depth")) % 8) * 2, "");
    add_text(&label, json_get(node, "title"));
    if (!category)
        sb_appendf(&label, " (%lld)", json_int(json_get(node, "threadCount")));
    add_item(s, label.data, json_str(json_get(node, "title")), json_int(json_get(node, "id")),
             category ? SCR_NONE : SCR_THREADS);
}

static void thread_item(Screen *s, const Json *thread)
{
    sb_t label = {0};
    sb_append(&label, json_bool(json_get(thread, "isSticky")) ? "[Fijo] " : "");
    add_text(&label, json_get(thread, "title"));
    sb_append(&label, " — ");
    add_raw(&label, api_author(json_get(thread, "author")));
    sb_appendf(&label, " · %lld resp. · ", json_int(json_get(thread, "replyCount")));
    const Json *date = json_get(thread, "bumpedAt");
    /* The live API leaves bumpedAt null on most threads. */
    add_date(&label, json_str(date) ? date : json_get(json_get(thread, "lastPost"), "postedAt"));
    add_item(s, label.data, json_str(json_get(thread, "title")), json_int(json_get(thread, "id")), SCR_THREAD);
}

static void search_item(Screen *s, const Json *hit)
{
    const Json *thread = json_get(hit, "thread");
    sb_t label = {0};
    add_text(&label, json_get(thread, "title"));
    sb_append(&label, ": ");
    add_text(&label, json_get(json_get(hit, "post"), "excerpt"));
    add_item(s, label.data, json_str(json_get(thread, "title")), json_int(json_get(thread, "id")), SCR_THREAD);
}

static void alert_item(Screen *s, const Json *alert)
{
    sb_t label = {0};
    sb_append(&label, json_bool(json_get(alert, "read")) ? "  " : "* ");
    add_text(&label, json_get(alert, "type"));
    sb_append(&label, " ");
    add_text(&label, json_get(alert, "contentTitle"));
    sb_append(&label, " ");
    add_text(&label, json_get(alert, "url"));
    add_item(s, label.data, NULL, json_int(json_get(alert, "id")), SCR_NONE);
}

static void chat_item(Screen *s, const Json *chat)
{
    sb_t label = {0};
    sb_append(&label, json_bool(json_get(chat, "isUnread")) ? "* " : "  ");
    add_text(&label, json_get(chat, "title"));
    sb_append(&label, " — ");
    add_text(&label, api_chat_excerpt(chat));
    add_item(s, label.data, json_str(json_get(chat, "title")), json_int(json_get(chat, "id")), SCR_CHAT);
}

static void add_each(Screen *s, const Json *list, void (*add)(Screen *, const Json *))
{
    for (size_t i = 0; i < json_len(list); i++)
        add(s, json_at(list, i));
}

/* GET path and turn every element of "items" into a row. */
static int load_items(Tui *t, Screen *s, const char *path, void (*add)(Screen *, const Json *))
{
    Json *j = get(t, path);
    const Json *items = j ? list_of(t, j, "items") : NULL;
    add_each(s, items, add);
    json_free(j);
    return items != NULL;
}

static int load_forums(Tui *t, Screen *s)
{
    add_item(s, xstrdup("[Alertas]"), "Alertas", 0, SCR_ALERTS);
    add_item(s, xstrdup("[Chats]"), "Chats", 0, SCR_CHATS);
    return load_items(t, s, "/api/v1/nodes", forum_item);
}

static int load_threads(Tui *t, Screen *s)
{
    char path[160];
    snprintf(path, sizeof path, "/api/v1/nodes/%lld/threads?page=%lld&limit=%d", s->id, s->page, PAGE_SIZE);
    Json *j = get(t, path);
    const Json *items = j ? list_of(t, j, "items") : NULL;
    if (items) {
        add_each(s, json_get(j, "sticky"), thread_item);
        add_each(s, items, thread_item);
        /* Without a total, a full page means there may be another one. */
        long long seen = (s->page - 1) * PAGE_SIZE + (long long)json_len(items);
        s->pages = api_pages(j, seen + (json_len(items) == PAGE_SIZE), PAGE_SIZE);
    }
    json_free(j);
    return items != NULL;
}

static int load_search(Tui *t, Screen *s)
{
    char *query = urlencode(s->name);
    sb_t path = {0};
    sb_appendf(&path, "/api/v1/search?q=%s&limit=%d", query, PAGE_SIZE);
    int ok = load_items(t, s, path.data, search_item);
    sb_free(&path);
    free(query);
    return ok;
}

static int load_alerts(Tui *t, Screen *s)
{
    return load_items(t, s, "/api/v1/notifications?limit=20", alert_item);
}

static int load_chats(Tui *t, Screen *s)
{
    return load_items(t, s, "/api/v1/conversations?limit=20", chat_item);
}

static void add_post(sb_t *body, const Json *post, int numbered)
{
    sb_append(body, body->len ? "\n\n--- " : "--- ");
    if (numbered)
        sb_appendf(body, "#%lld ", json_int(json_get(post, "position")));
    add_raw(body, api_author(json_get(post, "author")));
    sb_append(body, " ");
    add_date(body, json_get(post, "createdAt"));
    sb_append(body, "\n");
    char *text = html_to_text(json_str(json_get(post, "bodyHtml")));
    sb_append_body(body, text);
    free(text);
}

/* Title, page count and messages of one page of a thread or conversation. */
static int fill_page(Tui *t, Screen *s, const Json *title, long long total, const char *path)
{
    Json *j = get(t, path);
    const Json *items = j ? list_of(t, j, "items") : NULL;
    if (items) {
        s->title = str_oneline(json_str(title));
        s->pages = api_pages(j, total, PAGE_SIZE);
        for (size_t i = 0; i < json_len(items); i++)
            add_post(&s->body, json_at(items, i), s->kind == SCR_THREAD);
    }
    json_free(j);
    return items != NULL;
}

static int load_thread(Tui *t, Screen *s)
{
    char path[160];
    snprintf(path, sizeof path, "/api/v1/threads/%lld", s->id);
    Json *info = get(t, path);
    if (!info)
        return 0;
    const Json *thread = json_get(info, "thread");
    /* Guests get no "total" for posts: count the opening post plus replies. */
    long long total = json_int(json_get(thread, "replyCount")) + 1;
    snprintf(path, sizeof path, "/api/v1/threads/%lld/posts?page=%lld&limit=%d", s->id, s->page, PAGE_SIZE);
    int ok = fill_page(t, s, json_get(thread, "title"), total, path);
    json_free(info);
    return ok;
}

static int load_chat(Tui *t, Screen *s)
{
    char path[160];
    snprintf(path, sizeof path, "/api/v1/conversations/%lld", s->id);
    Json *info = get(t, path);
    if (!info)
        return 0;
    snprintf(path, sizeof path, "/api/v1/conversations/%lld/messages?order=oldest&page=%lld&limit=%d", s->id,
             s->page, PAGE_SIZE);
    int ok = fill_page(t, s, json_get(info, "title"), json_int(json_get(info, "messageCount")), path);
    json_free(info);
    return ok;
}

static const struct {
    int (*load)(Tui *, Screen *);
    int private;
} kinds[] = {
    [SCR_FORUMS] = {load_forums, 0}, [SCR_THREADS] = {load_threads, 0}, [SCR_THREAD] = {load_thread, 0},
    [SCR_SEARCH] = {load_search, 0}, [SCR_ALERTS] = {load_alerts, 1},   [SCR_CHATS] = {load_chats, 1},
    [SCR_CHAT] = {load_chat, 1},
};

/* Drawing ----------------------------------------------------------------- */

static void read_size(Tui *t)
{
    struct winsize w;
    int ok = ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == 0 && w.ws_col && w.ws_row;
    t->cols = ok ? w.ws_col : 80;
    t->rows = ok ? w.ws_row : 24;
}

static size_t view_height(const Tui *t)
{
    int height = t->rows - 2 - t->help;
    return height > 0 ? (size_t)height : 1;
}

static void put_row(sb_t *frame, int row, const char *text, int cols, int inverse)
{
    sb_appendf(frame, "\x1b[%d;1H\x1b[2K%s", row, inverse ? "\x1b[7m" : "");
    tui_fit(frame, text, cols, inverse);
    sb_append(frame, inverse ? "\x1b[0m" : "");
}

static void draw_title(const Tui *t, const Screen *s, sb_t *frame)
{
    static const char *const names[] = {[SCR_FORUMS] = "Foros", [SCR_SEARCH] = "Búsqueda: "};
    sb_t suffix = {0}, line = {0}, bar = {0};
    sb_append(&suffix, "");
    if (is_text(s) || s->kind == SCR_THREADS)
        sb_appendf(&suffix, " (página %lld de %lld)", s->page, s->pages);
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

static void draw_list(const Tui *t, Screen *s, sb_t *frame)
{
    size_t height = view_height(t);
    if (s->sel < s->top)
        s->top = s->sel;
    if (s->sel >= s->top + height)
        s->top = s->sel - height + 1;
    for (size_t i = 0; i < height; i++) {
        size_t at = s->top + i;
        int selected = at < s->count && at == s->sel;
        put_row(frame, (int)i + 2, at < s->count ? s->items[at].label : "", t->cols, selected);
    }
}

static size_t count_lines(const char *s)
{
    size_t n = 0;
    for (; *s; s++)
        n += *s == '\n';
    return n;
}

static void draw_text(const Tui *t, Screen *s, sb_t *frame)
{
    size_t height = view_height(t);
    sb_t wrapped = {0};
    tui_wrap(s->body.data ? s->body.data : "", t->cols, &wrapped);
    size_t total = count_lines(wrapped.data);
    size_t last = total > height ? total - height : 0;
    if (s->top > last)
        s->top = last;
    char *line = wrapped.data;
    for (size_t i = 0; i < s->top; i++)
        line = strchr(line, '\n') + 1;
    for (size_t i = 0; i < height; i++) {
        char *end = strchr(line, '\n');
        if (end)
            *end = '\0';
        put_row(frame, (int)i + 2, line, t->cols, 0);
        line = end ? end + 1 : line + strlen(line);
    }
    sb_free(&wrapped);
}

static void draw_status(const Tui *t, sb_t *frame)
{
    sb_t line = {0};
    if (t->prompting)
        sb_appendf(&line, "Buscar: %s", t->input.data ? t->input.data : "");
    else
        sb_append(&line, t->message.len ? t->message.data : "? ayuda");
    if (t->help) {
        /* On narrow terminals the help line is simply cut. */
        put_row(frame, t->rows - 1, HELP, t->cols, 0);
    }
    put_row(frame, t->rows, line.data, t->cols, 0);
    sb_free(&line);
}

static void render(Tui *t)
{
    Screen *s = current(t);
    sb_t frame = {0};
    read_size(t);
    draw_title(t, s, &frame);
    if (is_text(s))
        draw_text(t, s, &frame);
    else
        draw_list(t, s, &frame);
    draw_status(t, &frame);
    put_terminal(frame.data, frame.len);
    sb_free(&frame);
}

/* Navigation -------------------------------------------------------------- */

/* Fetches the current screen again; on failure it keeps what it had. */
static int reload(Tui *t)
{
    Screen *s = current(t);
    if (kinds[s->kind].private && !t->has_key) {
        set_message(t, NEED_KEY);
        return 0;
    }
    set_message(t, "Cargando...");
    render(t);
    Screen fresh = *s;
    fresh.items = NULL;
    fresh.title = NULL;
    fresh.count = 0;
    fresh.body = (sb_t){0};
    if (!kinds[s->kind].load(t, &fresh)) {
        content_free(&fresh);
        return 0;
    }
    content_free(s);
    *s = fresh;
    if (s->sel >= s->count)
        s->sel = s->count ? s->count - 1 : 0;
    if (!is_text(s) && !s->count)
        set_message(t, "(sin resultados)");
    return 1;
}

static void push(Tui *t, Kind kind, long long id, const char *name)
{
    if (t->depth == STACK_MAX)
        return;
    t->stack[t->depth++] = (Screen){.kind = kind, .id = id, .page = 1, .pages = 1, .name = xstrdup(name)};
    reload(t);
}

static void pop(Tui *t)
{
    content_free(current(t));
    free(current(t)->name);
    t->depth--;
}

static void go_back(Tui *t)
{
    if (t->depth > 1)
        pop(t);
}

static void quit_or_back(Tui *t)
{
    if (t->depth > 1)
        pop(t);
    else
        t->quit = 1;
}

static void open_item(Tui *t)
{
    Screen *s = current(t);
    if (is_text(s) || !s->count || s->items[s->sel].opens == SCR_NONE)
        return;
    const Item *item = &s->items[s->sel];
    push(t, item->opens, item->id, item->name);
}

static void move(Tui *t, long long delta)
{
    Screen *s = current(t);
    size_t *at = is_text(s) ? &s->top : &s->sel;
    long long limit = is_text(s) ? INT_MAX : (long long)s->count - 1; /* drawing clamps text */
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
    move(t, -(long long)view_height(t));
}

static void page_down(Tui *t)
{
    move(t, (long long)view_height(t));
}

static void turn_page(Tui *t, int delta)
{
    Screen *s = current(t);
    long long to = s->page + delta;
    if (to < 1 || to > s->pages)
        return;
    s->page = to;
    if (reload(t)) {
        current(t)->sel = 0;
        current(t)->top = 0;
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
    reload(t);
}

static void toggle_help(Tui *t)
{
    t->help = !t->help;
}

static void start_search(Tui *t)
{
    if (current(t)->kind != SCR_FORUMS)
        return;
    sb_free(&t->input);
    t->prompting = 1;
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

static void submit_search(Tui *t)
{
    t->prompting = 0;
    const char *query = t->input.data ? trim(t->input.data) : "";
    if (*query)
        push(t, SCR_SEARCH, 0, query);
}

static void prompt_key(Tui *t, int key)
{
    if (key == TUI_ESC) {
        t->prompting = 0;
    } else if (key == '\r' || key == '\n') {
        submit_search(t);
    } else if (key == 127 || key == '\b') {
        erase_input(t);
    } else if (key >= ' ' && key < TUI_NONE) {
        char byte = (char)key;
        sb_appendn(&t->input, &byte, 1);
    }
}

static const struct {
    int key;
    void (*run)(Tui *);
} bindings[] = {
    {TUI_UP, line_up},    {'k', line_up},    {TUI_DOWN, line_down}, {'j', line_down},  {TUI_PGUP, page_up},
    {TUI_PGDN, page_down}, {' ', page_down}, {'\r', open_item},     {'\n', open_item}, {TUI_ESC, go_back},
    {'b', go_back},       {'q', quit_or_back}, {'r', refresh},      {'<', previous_page}, {'>', next_page},
    {'?', toggle_help},   {'/', start_search},
};

static void handle_key(Tui *t, int key)
{
    if (t->prompting) {
        prompt_key(t, key);
        return;
    }
    for (size_t i = 0; i < sizeof bindings / sizeof bindings[0]; i++) {
        if (bindings[i].key == key) {
            sb_free(&t->message);
            bindings[i].run(t);
            return;
        }
    }
}

/* Main loop --------------------------------------------------------------- */

static int input_ready(int timeout_ms)
{
    struct pollfd p = {.fd = STDIN_FILENO, .events = POLLIN};
    return poll(&p, 1, timeout_ms) > 0;
}

static ssize_t read_input(char *buf, size_t size)
{
    ssize_t n = read(STDIN_FILENO, buf, size);
    /* A lone ESC may be the start of a sequence split in two reads. */
    if (n == 1 && buf[0] == '\x1b' && input_ready(30)) {
        ssize_t more = read(STDIN_FILENO, buf + 1, size - 1);
        n += more > 0 ? more : 0;
    }
    return n;
}

/* Reads and runs the pending keys; 0 on end of input. */
static int read_keys(Tui *t)
{
    char buf[256];
    ssize_t n = read_input(buf, sizeof buf);
    if (n <= 0)
        return n < 0 && errno == EINTR;
    for (size_t at = 0, used; at < (size_t)n && !t->quit; at += used)
        handle_key(t, tui_key(buf + at, (size_t)n - at, &used));
    return 1;
}

static void event_loop(Tui *t)
{
    while (!t->quit) {
        /* The timeout bounds the delay if SIGWINCH lands just before poll. */
        int ready = input_ready(250);
        if (ready && !read_keys(t))
            break;
        if (t->quit || (!ready && !resized))
            continue;
        resized = 0;
        render(t);
    }
}

static void select_first_forum(Screen *s)
{
    for (size_t i = s->count; i-- > 0;)
        if (s->items[i].opens == SCR_THREADS)
            s->sel = i;
}

int tui_run(const Config *c)
{
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        fputs("La interfaz necesita un terminal\n", stderr);
        return 1;
    }
    if (MB_CUR_MAX == 1)
        setlocale(LC_CTYPE, "C.UTF-8"); /* the server always sends UTF-8 */
    if (enter_terminal() != 0) {
        restore_terminal();
        fputs("No se pudo configurar el terminal\n", stderr);
        return 1;
    }
    Tui t = {.api = api_new(c), .has_key = c->api_key[0] != '\0'};
    push(&t, SCR_FORUMS, 0, "");
    select_first_forum(current(&t));
    render(&t);
    event_loop(&t);
    restore_terminal();
    while (t.depth)
        pop(&t);
    sb_free(&t.message);
    sb_free(&t.input);
    api_free(t.api);
    return 0;
}
