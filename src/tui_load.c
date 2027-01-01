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
    }
    free(s->items);
    for (size_t i = 0; i < s->nposts; i++)
        free(s->posts[i].author);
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

/* Puts the unread mark after the indentation of a row. */
static void mark_item(Item *item)
{
    size_t indent = strspn(item->label, " ");
    sb_t label = {0};
    sb_appendf(&label, "%.*s* %s", (int)indent, item->label, item->label + indent);
    free(item->label);
    item->label = label.data;
    item->mark = indent + 1;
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
    Item *item = add_item(s, label.data, json_str(json_get(thread, "title")), json_int(json_get(thread, "id")),
                          SCR_THREAD);
    const Json *post = json_get(hit, "post");
    item->post = json_int(json_get(post, "id"));
    item->page = json_int(json_get(post, "position")) / PAGE_SIZE + 1;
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
    Item *item = add_item(s, label.data, json_str(json_get(alert, "contentTitle")),
                          json_int(json_get(alert, "id")), SCR_NONE);
    item->url = str_oneline(json_str(json_get(alert, "url")));
    item->post = json_int(json_get(json_get(alert, "data"), "postId"));
    item->mark = json_bool(json_get(alert, "read")) ? 0 : 1;
}

static void chat_item(Screen *s, const Json *chat)
{
    sb_t label = {0};
    sb_append(&label, json_bool(json_get(chat, "isUnread")) ? "* " : "  ");
    add_text(&label, json_get(chat, "title"));
    sb_append(&label, " — ");
    add_text(&label, api_chat_excerpt(chat));
    Item *item = add_item(s, label.data, json_str(json_get(chat, "title")), json_int(json_get(chat, "id")),
                          SCR_CHAT);
    item->mark = json_bool(json_get(chat, "isUnread")) ? 1 : 0;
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
            mark_item(&s->items[first + i]);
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
            mark_item(&s->items[i]);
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
    snprintf(path, sizeof path, "/api/v1/nodes/%lld/threads?page=%lld&limit=%d", s->id, s->page, PAGE_SIZE);
    Json *j = get(t, path);
    const Json *items = j ? list_of(t, j, "items") : NULL;
    if (items) {
        add_threads(t, s, json_get(j, "sticky"));
        add_threads(t, s, items);
        /* Without a total, a full page means there may be another one. */
        long long seen = (s->page - 1) * PAGE_SIZE + (long long)json_len(items);
        s->pages = api_pages(j, seen + (json_len(items) == PAGE_SIZE), PAGE_SIZE);
    }
    json_free(j);
    return items != NULL;
}

static int load_recent(Tui *t, Screen *s)
{
    Json *j = get(t, "/api/v1/thread-rankings?by=latestPosts&limit=20");
    const Json *items = j ? list_of(t, j, "items") : NULL;
    add_threads(t, s, items);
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

static void add_post(Screen *s, const Json *post)
{
    sb_t *body = &s->body;
    int numbered = s->kind == SCR_THREAD;
    sb_append(body, body->len ? "\n\n" : "");
    s->posts = xrealloc(s->posts, (s->nposts + 1) * sizeof *s->posts);
    s->posts[s->nposts++] = (Post){json_int(json_get(post, "id")), json_int(json_get(post, "position")),
                                   body->len, str_oneline(api_author(json_get(post, "author")))};
    sb_append(body, "--- ");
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
    /* Guests get no "total" for posts: count the opening post plus replies. */
    long long total = json_int(json_get(thread, "replyCount")) + 1;
    s->first_post = json_int(json_get(thread, "firstPostId"));
    s->unread = json_bool(json_get(thread, "isUnread"));
    const Json *read = json_get(thread, "readPosition");
    s->read_position = json_type(read) == JSON_NUMBER ? json_int(read) : -1;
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
    s->unread = json_bool(json_get(info, "isUnread"));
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
