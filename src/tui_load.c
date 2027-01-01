/* What each screen shows: fetches it and turns it into rows or posts. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "api.h"
#include "html.h"
#include "json.h"
#include "tui_screen.h"

void tui_content_free(Screen *s)
{
    for (size_t i = 0; i < s->count; i++) {
        free(s->items[i].label);
        free(s->items[i].name);
        free(s->items[i].url);
        free(s->items[i].detail);
    }
    free(s->items);
    for (size_t i = 0; i < s->nposts; i++) {
        free(s->posts[i].author);
        attach_list_free(s->posts[i].files, s->posts[i].nfiles);
    }
    free(s->posts);
    s->posts = NULL;
    s->nposts = 0;
    free(s->title);
    sb_free(&s->body);
    s->items = NULL;
    s->title = NULL;
    s->count = 0;
}

/* Takes ownership of label. */
static Item *add_item(Screen *s, char *label, const char *name, long long id, Kind opens)
{
    s->items = xrealloc(s->items, (s->count + 1) * sizeof *s->items);
    s->items[s->count] = (Item){.label = label, .name = str_oneline(name), .id = id, .opens = opens, .page = 1};
    return &s->items[s->count++];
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

/* Loading ----------------------------------------------------------------- */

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
    tui_message(t, "Respuesta inesperada del servidor");
    return NULL;
}

static void forum_item(Screen *s, const Json *node)
{
    const char *type = json_str(json_get(node, "type"));
    int category = type && strcmp(type, "category") == 0;
    sb_t label = {0};
    sb_appendf(&label, "%*s", (int)(json_int(json_get(node, "depth")) % 8) * 2, "");
    add_text(&label, json_get(node, "title"));
    Item *item = add_item(s, label.data, json_str(json_get(node, "title")), json_int(json_get(node, "id")),
                          category ? SCR_NONE : SCR_THREADS);
    sb_t detail = {0};
    if (!category)
        sb_appendf(&detail, "%6lld hilos ", json_int(json_get(node, "threadCount")));
    item->detail = detail.data;
    item->top = json_int(json_get(node, "depth")) == 0;
}

/* Text in exactly cols columns. */
static void add_column(sb_t *sb, const char *text, int cols)
{
    char *line = str_oneline(text);
    tui_fit(sb, line, cols, 1);
    free(line);
}

/* Author, replies and date, under the names that draw_heading gives them. The time comes last, so that it can be left out. */
static char *thread_columns(const Json *thread)
{
    char when[17];
    sb_t out = {0};
    format_date(api_thread_date(thread), when);
    add_column(&out, api_author(json_get(thread, "author")), 12);
    sb_appendf(&out, " %5lld  %-16s ", json_int(json_get(thread, "replyCount")), when);
    return out.data;
}

static void thread_item(Screen *s, const Json *thread)
{
    sb_t label = {0};
    sb_append(&label, json_bool(json_get(thread, "isSticky")) ? "[Fijo] " : "");
    add_text(&label, json_get(thread, "title"));
    add_item(s, label.data, json_str(json_get(thread, "title")), json_int(json_get(thread, "id")), SCR_THREAD)
        ->detail = thread_columns(thread);
}

static void search_item(Screen *s, const Json *hit)
{
    const Json *thread = json_get(hit, "thread");
    sb_t label = {0};
    add_text(&label, json_get(thread, "title"));
    sb_append(&label, ": ");
    add_text(&label, json_get(json_get(hit, "post"), "excerpt"));
    Item *item = add_item(s, label.data, json_str(json_get(thread, "title")), json_int(json_get(thread, "id")),
                          SCR_THREAD);
    const Json *post = json_get(hit, "post");
    item->post = json_int(json_get(post, "id"));
    item->page = json_int(json_get(post, "position")) / PAGE_ITEMS + 1;
}

static void alert_item(Screen *s, const Json *alert)
{
    sb_t label = {0}, detail = {0};
    add_column(&label, json_str(json_get(alert, "type")), 10);
    sb_append(&label, " ");
    add_text(&label, json_get(alert, "contentTitle"));
    Item *item = add_item(s, label.data, json_str(json_get(alert, "contentTitle")),
                          json_int(json_get(alert, "id")), SCR_NONE);
    item->url = str_oneline(json_str(json_get(alert, "url")));
    add_column(&detail, item->url, 30);
    item->detail = detail.data;
    item->post = json_int(json_get(json_get(alert, "data"), "postId"));
    item->mark = !json_bool(json_get(alert, "read"));
}

static void chat_item(Screen *s, const Json *chat)
{
    sb_t label = {0};
    add_text(&label, json_get(chat, "title"));
    sb_append(&label, " — ");
    add_text(&label, api_chat_excerpt(chat));
    Item *item = add_item(s, label.data, json_str(json_get(chat, "title")), json_int(json_get(chat, "id")),
                          SCR_CHAT);
    item->mark = json_bool(json_get(chat, "isUnread"));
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

/* Marks the rows from first on that are the unread threads of list. */
static void mark_threads(const Tui *t, Screen *s, size_t first, const Json *list)
{
    for (size_t i = 0; t->has_key && i < json_len(list); i++)
        if (json_bool(json_get(json_at(list, i), "isUnread")))
            s->items[first + i].mark = 1;
}

static void add_threads(const Tui *t, Screen *s, const Json *list)
{
    size_t first = s->count;
    add_each(s, list, thread_item);
    mark_threads(t, s, first, list);
}

static int has_id(const Json *ids, long long id)
{
    for (size_t i = 0; i < json_len(ids); i++)
        if (json_int(json_at(ids, i)) == id)
            return 1;
    return 0;
}

/* The marks are an extra: without them the list is still good. */
static void mark_forums(const Tui *t, Screen *s)
{
    if (!t->has_key)
        return;
    sb_t ignored = {0};
    Json *j = api_get_json(t->api, "/api/v1/nodes/unread", &ignored);
    for (size_t i = 0; i < s->count; i++)
        if (s->items[i].opens == SCR_THREADS && has_id(json_get(j, "nodeIds"), s->items[i].id))
            s->items[i].mark = 1;
    json_free(j);
    sb_free(&ignored);
}

static int load_forums(Tui *t, Screen *s)
{
    add_item(s, xstrdup("[Recientes]"), "Recientes", 0, SCR_RECENT);
    add_item(s, xstrdup("[Alertas]"), "Alertas", 0, SCR_ALERTS);
    add_item(s, xstrdup("[Chats]"), "Chats", 0, SCR_CHATS);
    if (!load_items(t, s, "/api/v1/nodes", forum_item))
        return 0;
    mark_forums(t, s);
    return 1;
}

static int load_threads(Tui *t, Screen *s)
{
    char path[160];
    snprintf(path, sizeof path, "/api/v1/nodes/%lld/threads?page=%lld&limit=%d", s->id, s->page, PAGE_ITEMS);
    Json *j = get(t, path);
    const Json *items = j ? list_of(t, j, "items") : NULL;
    if (items) {
        add_threads(t, s, json_get(j, "sticky"));
        add_threads(t, s, items);
        /* Without a total, a full page means there may be another one. */
        long long seen = (s->page - 1) * PAGE_ITEMS + (long long)json_len(items);
        s->pages = api_pages(j, seen + (json_len(items) == PAGE_ITEMS), PAGE_ITEMS);
    }
    json_free(j);
    return items != NULL;
}

/* Keeps the cursor that opens the page after this one. */
static void keep_cursor(Screen *s, const char *next)
{
    size_t at = (size_t)s->page;
    if (at >= s->ncursors) {
        s->cursors = xrealloc(s->cursors, (at + 1) * sizeof *s->cursors);
        while (s->ncursors <= at)
            s->cursors[s->ncursors++] = NULL;
    }
    free(s->cursors[at]);
    s->cursors[at] = next ? xstrdup(next) : NULL;
    s->pages = next ? s->page + 1 : s->page;
}

#define FEED_FORUMS_MAX 20 /* the server refuses more */

/* Naming every top forum leaves only threads in the feed; wall posts would fill most of each page. */
static void name_forums(const Screen *forums, sb_t *path)
{
    sb_t names = {0};
    int count = 0;
    for (size_t i = 0; i < forums->count; i++) {
        if (!forums->items[i].top)
            continue;
        sb_appendf(&names, "&forumIds=%lld", forums->items[i].id);
        count++;
    }
    if (count && count <= FEED_FORUMS_MAX)
        sb_append(path, names.data);
    sb_free(&names);
}

/* A thread comes as a "post" entry, with its newest post; anything else is not listed. */
static void feed_item(const Tui *t, Screen *s, const Json *item)
{
    const char *type = json_str(json_get(item, "type"));
    const Json *thread = json_get(item, "thread");
    if (!type || strcmp(type, "post") != 0 || !thread)
        return;
    thread_item(s, thread);
    if (t->has_key && json_bool(json_get(thread, "isUnread")))
        s->items[s->count - 1].mark = 1;
}

static int load_recent(Tui *t, Screen *s)
{
    sb_t path = {0};
    sb_appendf(&path, "/api/v1/feed?scope=latest&limit=%d", PAGE_ITEMS);
    name_forums(&t->stack[0], &path);
    size_t at = (size_t)s->page - 1;
    if (at < s->ncursors && s->cursors[at]) {
        char *cursor = urlencode(s->cursors[at]);
        sb_appendf(&path, "&cursor=%s", cursor);
        free(cursor);
    }
    Json *j = get(t, path.data);
    const Json *items = j ? list_of(t, j, "items") : NULL;
    for (size_t i = 0; i < json_len(items); i++)
        feed_item(t, s, json_at(items, i));
    if (items)
        keep_cursor(s, json_str(json_get(j, "nextCursor")));
    sb_free(&path);
    json_free(j);
    return items != NULL;
}

static int load_search(Tui *t, Screen *s)
{
    char *query = urlencode(s->name);
    sb_t path = {0};
    sb_appendf(&path, "/api/v1/search?q=%s&limit=%d", query, PAGE_ITEMS);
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

/* One line per attachment under the text; the facts stay with the post for [o]. */
static void add_files(sb_t *body, Post *added, const Json *post)
{
    added->nfiles = attach_list(post, &added->files);
    for (size_t i = 0; i < added->nfiles; i++) {
        sb_append(body, "\nAdjunto: ");
        attach_label(&added->files[i], body);
    }
}

/* In the body a post is an empty line for its header, its text and an empty line for the end of its frame. */
static void add_post(Screen *s, const Json *post)
{
    sb_t *body = &s->body;
    sb_append(body, body->len ? "\n" : "");
    s->posts = xrealloc(s->posts, (s->nposts + 1) * sizeof *s->posts);
    Post *added = &s->posts[s->nposts++];
    *added = (Post){.id = json_int(json_get(post, "id")), .position = json_int(json_get(post, "position")),
                    .offset = body->len, .author = str_oneline(api_author(json_get(post, "author")))};
    format_date(json_str(json_get(post, "createdAt")), added->date);
    sb_append(body, "\n");
    char *text = html_to_text(json_str(json_get(post, "bodyHtml")));
    sb_append_body(body, text);
    add_files(body, added, post);
    sb_append(body, "\n");
    free(text);
}

/* Title, page count and messages of one page of a thread or conversation. */
static int fill_page(Tui *t, Screen *s, const Json *title, long long total, const char *path)
{
    Json *j = get(t, path);
    const Json *items = j ? list_of(t, j, "items") : NULL;
    if (items) {
        s->title = str_oneline(json_str(title));
        s->pages = api_pages(j, total, PAGE_ITEMS);
        for (size_t i = 0; i < json_len(items); i++)
            add_post(s, json_at(items, i));
        /* Positions of removed posts can leave a page past the counted ones. */
        if (s->nposts && s->pages < s->page)
            s->pages = s->page;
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
    long long total = api_thread_places(thread);
    s->first_post = json_int(json_get(thread, "firstPostId"));
    s->unread = json_bool(json_get(thread, "isUnread"));
    const Json *read = json_get(thread, "readPosition");
    s->read_position = json_type(read) == JSON_NUMBER ? json_int(read) : -1;
    snprintf(path, sizeof path, "/api/v1/threads/%lld/posts?page=%lld&limit=%d", s->id, s->page, PAGE_ITEMS);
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
             s->page, PAGE_ITEMS);
    s->unread = json_bool(json_get(info, "isUnread"));
    s->loaded_page = s->page;
    s->total = json_int(json_get(info, "messageCount"));
    if (!s->seen || s->seen > s->total)
        s->seen = s->total;
    int ok = fill_page(t, s, json_get(info, "title"), s->total, path);
    json_free(info);
    return ok;
}

static const struct {
    int (*load)(Tui *, Screen *);
    int private;
} kinds[] = {
    [SCR_FORUMS] = {load_forums, 0}, [SCR_THREADS] = {load_threads, 0}, [SCR_THREAD] = {load_thread, 0},
    [SCR_SEARCH] = {load_search, 0}, [SCR_ALERTS] = {load_alerts, 1},   [SCR_CHATS] = {load_chats, 1},
    [SCR_CHAT] = {load_chat, 1},       [SCR_RECENT] = {load_recent, 0},
};

int tui_private(Kind kind)
{
    return kinds[kind].private;
}

/* Fetches the screen into a copy; on failure the screen keeps what it had. */
int tui_load(Tui *t, Screen *s)
{
    Screen fresh = *s;
    fresh.items = NULL;
    fresh.title = NULL;
    fresh.count = 0;
    fresh.posts = NULL;
    fresh.nposts = 0;
    fresh.body = (sb_t){0};
    fresh.bottom = 0; /* not drawn yet */
    if (!kinds[s->kind].load(t, &fresh)) {
        tui_content_free(&fresh);
        return 0;
    }
    tui_content_free(s);
    *s = fresh;
    size_t rows = tui_is_text(s) ? s->nposts : s->count;
    if (s->sel >= rows)
        s->sel = rows ? rows - 1 : 0;
    return 1;
}
