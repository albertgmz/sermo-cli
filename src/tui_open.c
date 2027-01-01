/* Goes to what an alert or a thread list points at, keeps read marks and refreshes conversations. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "api.h"
#include "json.h"
#include "tui_screen.h"
#include "write.h"

long long tui_now(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* A positive id made only of digits, else 0. */
static long long parse_id(const char *s)
{
    if (!*s || strspn(s, "0123456789") != strlen(s))
        return 0;
    errno = 0;
    long long id = strtoll(s, NULL, 10);
    return errno ? 0 : id;
}

TargetKind tui_target(const char *url, long long *id)
{
    static const struct {
        const char *prefix;
        TargetKind kind;
    } known[] = {{"/threads/", TARGET_THREAD},
                 {"/posts/", TARGET_POST},
                 {"/conversations/messages/", TARGET_MESSAGE},
                 {"/conversations/", TARGET_CHAT},
                 {"/chats/", TARGET_CHAT}};
    *id = 0;
    for (size_t i = 0; url && i < sizeof known / sizeof known[0]; i++) {
        size_t n = strlen(known[i].prefix);
        if (strncmp(url, known[i].prefix, n) == 0 && (*id = parse_id(url + n)) > 0)
            return known[i].kind;
    }
    return TARGET_NONE;
}

void tui_select_post(Tui *t, long long id)
{
    Screen *s = tui_current(t);
    for (size_t i = 0; id && i < s->nposts; i++) {
        if (s->posts[i].id == id) {
            s->sel = i;
            tui_scroll_to_selected(t);
            return;
        }
    }
}

/* Opening alerts ---------------------------------------------------------- */

typedef struct {
    Kind kind;
    long long id, page, post;
} Place;

static Json *fetch(Tui *t, const char *format, long long id)
{
    char path[160];
    snprintf(path, sizeof path, format, id);
    sb_free(&t->message);
    return api_get_json(t->api, path, &t->message);
}

/* The thread and page that hold a post. */
static int find_post(Tui *t, long long post, Place *place)
{
    Json *j = fetch(t, "/api/v1/posts/%lld", post);
    long long thread = json_int(json_get(j, "threadId"));
    *place = (Place){SCR_THREAD, thread, json_int(json_get(j, "position")) / PAGE_ITEMS + 1, post};
    json_free(j);
    return thread > 0;
}

/* The conversation and page that hold a message. */
static int find_message(Tui *t, long long message, Place *place)
{
    /* The limit must be the page size for "page" to mean ours. */
    Json *j = fetch(t, "/api/v1/conversation-messages/%lld/location?limit=20", message);
    long long chat = json_int(json_get(j, "conversationId"));
    long long page = json_int(json_get(j, "page"));
    *place = (Place){SCR_CHAT, chat, page > 0 ? page : 1, message};
    json_free(j);
    return chat > 0;
}

/* The first unread message of a conversation, or the newest one; the first page if the server cannot tell. */
static void find_unread(Tui *t, long long chat, Place *place)
{
    Json *j = fetch(t, "/api/v1/conversations/%lld/unread?limit=20", chat);
    long long page = json_int(json_get(j, "page"));
    *place = (Place){SCR_CHAT, chat, page > 0 ? page : 1, json_int(json_get(j, "messageId"))};
    json_free(j);
}

void tui_open_chat(Tui *t, long long id, const char *name)
{
    Place place;
    find_unread(t, id, &place);
    if (tui_push(t, SCR_CHAT, id, name, place.page))
        tui_select_post(t, place.post);
}

/* Where an alert leads; 0 with a message if nowhere. */
static int locate(Tui *t, const Item *item, Place *place)
{
    long long id;
    TargetKind kind = tui_target(item->url, &id);
    if (kind == TARGET_THREAD && item->post)
        return find_post(t, item->post, place);
    switch (kind) {
    case TARGET_POST:
        return find_post(t, id, place);
    case TARGET_MESSAGE:
        return find_message(t, id, place);
    case TARGET_THREAD:
        *place = (Place){SCR_THREAD, id, 1, 0};
        return 1;
    case TARGET_CHAT:
        find_unread(t, id, place);
        return 1;
    default:
        tui_message(t, "No se puede abrir esta alerta");
        return 0;
    }
}

/* Every screen under the current one shows something that is now out of date. */
static void mark_stale(Tui *t)
{
    for (int i = 0; i < t->depth - 1; i++)
        t->stack[i].stale = 1;
}

/* A read mark is a courtesy: it is sent once and a failure is not reported. */
static int put(Tui *t, const char *path, const char *json)
{
    sb_t ignored = {0};
    int ok = write_send(t->api, "PUT", path, json, NULL, &ignored) > 0;
    sb_free(&ignored);
    return ok;
}

static void mark_alert_read(Tui *t, long long id)
{
    sb_t json = {0};
    sb_appendf(&json, "{\"ids\":[%lld]}", id);
    if (put(t, "/api/v1/notifications/read", json.data))
        mark_stale(t);
    sb_free(&json);
}

void tui_open_alert(Tui *t, const Item *item)
{
    Place place;
    if (!locate(t, item, &place))
        return;
    long long alert = item->id;
    int unread = item->mark != 0;
    if (!tui_push(t, place.kind, place.id, item->name, place.page)) {
        tui_pop(t); /* the message stays on the alert list */
        return;
    }
    tui_select_post(t, place.post);
    if (unread)
        mark_alert_read(t, alert);
}

void tui_open_unread(Tui *t)
{
    Screen *s = tui_current(t);
    if ((s->kind != SCR_THREADS && s->kind != SCR_RECENT) || !s->count)
        return;
    if (!t->has_key) {
        tui_message(t, NEED_KEY);
        return;
    }
    const Item *item = &s->items[s->sel];
    Json *j = fetch(t, "/api/v1/threads/%lld/unread", item->id);
    long long post = json_int(json_get(j, "postId"));
    long long page = json_int(json_get(j, "position")) / PAGE_ITEMS + 1;
    json_free(j);
    if (post && tui_push(t, SCR_THREAD, item->id, item->name, page))
        tui_select_post(t, post);
}

/* Read marks -------------------------------------------------------------- */

static int mark_thread(Tui *t, Screen *s)
{
    long long newest = s->nposts ? s->posts[s->nposts - 1].position : -1;
    if (newest <= s->read_position)
        return 0;
    char path[160], json[64];
    snprintf(path, sizeof path, "/api/v1/threads/%lld/read", s->id);
    snprintf(json, sizeof json, "{\"position\":%lld}", newest);
    if (!put(t, path, json))
        return 0;
    s->read_position = newest;
    return 1;
}

/* The server marks up to the newest message, so that one must have been drawn. */
static int mark_chat(Tui *t, Screen *s)
{
    if (!s->bottom || s->loaded_page != s->pages)
        return 0;
    char path[160];
    snprintf(path, sizeof path, "/api/v1/conversations/%lld/read", s->id);
    s->unread = 0; /* sent once; the next fetch says again if there is something new */
    return put(t, path, "{}");
}

void tui_mark_read(Tui *t)
{
    Screen *s = tui_current(t);
    if (!t->has_key || !tui_is_text(s) || !s->unread)
        return;
    if (s->kind == SCR_THREAD ? mark_thread(t, s) : mark_chat(t, s))
        mark_stale(t);
}

/* Refresh ----------------------------------------------------------------- */

/* Puts the selection back on the same message, or on the newest one if that is where it was. */
static void keep_place(Screen *s, long long selected, int follow_newest)
{
    if (follow_newest && s->nposts)
        s->sel = s->nposts - 1;
    for (size_t i = 0; !follow_newest && i < s->nposts; i++)
        if (s->posts[i].id == selected)
            s->sel = i;
}

/* Loads the conversation; a reader at the end of the last page follows it onto a new one. */
static int reload_following(Tui *t, Screen *s, int at_bottom)
{
    long long page = s->page;
    int at_end = at_bottom && page == s->pages;
    if (!tui_load(t, s))
        return 0;
    if (!at_end || s->pages <= page)
        return 1;
    s->page = s->pages;
    if (tui_load(t, s))
        return 1;
    s->page = page;
    return 0;
}

/* Fetches the open conversation again without "Cargando..." and without moving the reader. */
static void refresh_chat(Tui *t)
{
    Screen *s = tui_current(t);
    long long selected = s->sel < s->nposts ? s->posts[s->sel].id : 0;
    int was_newest = s->sel + 1 >= s->nposts;
    int at_bottom = s->bottom;
    if (t->poll_failed)
        sb_free(&t->message);
    sb_t message = t->message;
    t->message = (sb_t){0};
    int ok = reload_following(t, s, at_bottom);
    if (ok) {
        keep_place(s, selected, at_bottom && was_newest);
        if (at_bottom)
            s->top = (size_t)-1;
    }
    /* A waiting message, such as the path of a kept draft, outranks a failed poll. */
    if (ok || message.len) {
        sb_free(&t->message);
        t->message = message;
    } else {
        sb_free(&message);
    }
    t->poll_failed = !ok && !message.len;
}

int tui_tick(Tui *t)
{
    Screen *s = tui_current(t);
    long long now = tui_now();
    if (s->kind != SCR_CHAT || t->prompt || !t->has_key || now - s->loaded < t->refresh_ms)
        return 0;
    s->loaded = now;
    refresh_chat(t);
    return 1;
}
