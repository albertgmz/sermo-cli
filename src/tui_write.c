/* The TUI's writing actions: compose in the editor, confirm, send, reload. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "edit.h"
#include "term.h"
#include "tui_screen.h"
#include "write.h"

/* One pending write: where it goes and what to show once done. */
typedef struct {
    const char *method;
    char path[160];
    const char *title;
    long long recipient;
    const char *id_from;
} Draft;

static int can_write(Tui *t)
{
    if (!t->has_key)
        tui_message(t, NEED_KEY);
    return t->has_key;
}

/* s/n question; keys typed before it was shown do not count. */
static int confirm(Tui *t, const char *question)
{
    char key[16];
    ssize_t n;
    term_flush();
    t->drop = 1;
    tui_message(t, question);
    do {
        tui_render(t);
        n = term_read(key, sizeof key);
    } while (n < 0 && errno == EINTR);
    sb_free(&t->message);
    return n > 0 && (key[0] == 's' || key[0] == 'S');
}

/* The draft stays on disk; its path goes first so that a narrow terminal does not cut it. */
static void keep(Tui *t, const char *path, const char *why)
{
    /* The status line has one row: keep the server's reason, drop the generic prefix if it is long. */
    const char *prefix = "Error del servidor (", *short_why = why;
    size_t plen = strlen(prefix);
    if (strncmp(why, prefix, plen) == 0) {
        const char *cut = strstr(why + plen, "): ");
        if (cut)
            short_why = cut + 3;
    }
    sb_t line = {0};
    sb_appendf(&line, "Borrador: %s · %s", path, short_why);
    tui_message(t, line.data);
    sb_free(&line);
}

static void trim_end(sb_t *text)
{
    while (text->len && text->data[text->len - 1] && strchr(" \t\r\n", text->data[text->len - 1]))
        text->data[--text->len] = '\0';
}

/* What the editor left, without trailing whitespace. 0 on success. */
static int read_draft(const char *path, sb_t *out)
{
    if (draft_read(path, out, 8 * BODY_MAX) != 0)
        return -1;
    trim_end(out);
    return 0;
}

/* Runs the editor on initial; the text to send goes to out. The file is returned only when it has one. */
static char *write_text(Tui *t, const char *initial, sb_t *out)
{
    sb_t start = {0};
    sb_appendf(&start, "%s%s", initial, initial[0] ? "\n" : "");
    char *path = draft_create(start.data);
    if (!path) {
        tui_message(t, "No se pudo crear el archivo temporal");
        sb_free(&start);
        return NULL;
    }
    term_leave();
    int failed = editor_run(path);
    t->drop = 1;
    if (term_resume() != 0)
        t->quit = 1;
    trim_end(&start);
    int unread = read_draft(path, out);
    int unchanged = !unread && (!out->len || strcmp(out->data, start.data) == 0);
    sb_free(&start);
    if (unchanged) {
        tui_message(t, failed ? "El editor falló" : "Cancelado");
        unlink(path);
    } else if (unread || failed) {
        keep(t, path, unread ? "no es un archivo privado legible" : "el editor falló");
    } else {
        return path;
    }
    free(path);
    return NULL;
}

/* After a reply the newest message is on the last page. */
static void show_newest(Tui *t)
{
    if (!tui_reload(t))
        return;
    Screen *s = tui_current(t);
    if (s->page < s->pages) {
        s->page = s->pages;
        if (!tui_reload(t))
            return;
        s = tui_current(t);
    }
    s->sel = s->nposts ? s->nposts - 1 : 0;
    s->top = (size_t)-1; /* drawing clamps to the end */
}

static void show_result(Tui *t, const Draft *d)
{
    Screen *s = tui_current(t);
    if (d->id_from && !d->title) { /* a reply */
        show_newest(t);
    } else {
        /* A new thread or conversation comes first in its list. */
        if (d->title)
            s->page = 1;
        tui_reload(t);
    }
}

static void deliver(Tui *t, const Draft *d, const char *draft, const char *text, size_t len)
{
    const char *why = write_check(text, len, BODY_MAX);
    if (why) {
        keep(t, draft, why);
        return;
    }
    if (!confirm(t, "¿Enviar? s/n")) {
        keep(t, draft, "No enviado");
        return;
    }
    tui_message(t, "Enviando...");
    tui_render(t);
    sb_t error = {0};
    char *json = write_json(d->title, d->recipient, text);
    if (write_send(t->api, d->method, d->path, json, d->id_from, &error)) {
        unlink(draft);
        show_result(t, d);
        tui_message(t, "Enviado");
    } else {
        keep(t, draft, error.data);
    }
    free(json);
    sb_free(&error);
}

static void compose(Tui *t, const Draft *d, const char *initial)
{
    sb_t text = {0};
    char *draft = write_text(t, initial, &text);
    if (draft)
        deliver(t, d, draft, text.data, text.len);
    free(draft);
    sb_free(&text);
}

/* New threads and conversations ------------------------------------------- */

static void create(Tui *t, const char *title)
{
    const char *why = write_check(title, strlen(title), TITLE_MAX);
    if (why) {
        tui_message(t, why);
        return;
    }
    Screen *s = tui_current(t);
    Draft d = {.method = "POST", .title = title};
    if (s->kind == SCR_CHATS) {
        d.recipient = t->recipient;
        d.id_from = "conversation";
        snprintf(d.path, sizeof d.path, "/api/v1/conversations");
    } else {
        d.id_from = "thread";
        snprintf(d.path, sizeof d.path, "/api/v1/nodes/%lld/threads", s->id);
    }
    compose(t, &d, "");
}

static void choose_recipient(Tui *t, const char *name)
{
    if (!*name)
        return;
    sb_t error = {0};
    t->recipient = write_find_user(t->api, name, &error);
    if (t->recipient)
        tui_ask(t, "Título: ", create);
    else
        tui_message(t, error.data);
    sb_free(&error);
}

static void reply(Tui *t, const char *initial)
{
    Screen *s = tui_current(t);
    Draft d = {.method = "POST", .id_from = ""};
    const char *format = s->kind == SCR_CHAT ? "/api/v1/conversations/%lld/messages" : "/api/v1/threads/%lld/posts";
    snprintf(d.path, sizeof d.path, format, s->id);
    compose(t, &d, initial);
}

void tui_compose(Tui *t)
{
    Kind kind = tui_current(t)->kind;
    if (kind == SCR_THREAD || kind == SCR_CHAT) {
        if (can_write(t))
            reply(t, "");
    } else if (kind == SCR_THREADS) {
        if (can_write(t))
            tui_ask(t, "Título: ", create);
    } else if (kind == SCR_CHATS) {
        if (can_write(t))
            tui_ask(t, "Destinatario: ", choose_recipient);
    }
}

/* The selected post ------------------------------------------------------- */

static const Post *selected(Tui *t)
{
    Screen *s = tui_current(t);
    return s->sel < s->nposts ? &s->posts[s->sel] : NULL;
}

#define POST_PATH "/api/v1/posts/%lld"
#define MESSAGE_PATH "/api/v1/conversation-messages/%lld"

/* The selected post or message with its BB source, from format and its id; NULL with a message. */
static Json *fetch_source(Tui *t, const char *format, int *status)
{
    *status = 0;
    if (!tui_is_text(tui_current(t)) || !selected(t) || !can_write(t))
        return NULL;
    char path[160];
    snprintf(path, sizeof path, format, selected(t)->id);
    sb_free(&t->message);
    Json *post = api_get_json_status(t->api, path, status, &t->message);
    if (post && !json_str(json_get(post, "bodySource"))) {
        tui_message(t, "El servidor no da el texto de ese mensaje");
        json_free(post);
        return NULL;
    }
    return post;
}

void tui_quote(Tui *t)
{
    int status;
    int chat = tui_current(t)->kind == SCR_CHAT;
    Json *post = fetch_source(t, chat ? MESSAGE_PATH "/quote" : POST_PATH, &status);
    sb_t quote = {0};
    if (post && write_quote(&quote, post)) {
        sb_append(&quote, "\n");
        reply(t, quote.data);
    }
    sb_free(&quote);
    json_free(post);
}

/* A message's source is only given to those who may edit it; anyone else gets "not found". */
static int refused(int chat, int status, const Json *message)
{
    if (!chat)
        return 0;
    return status == 403 || status == 404 || (message && !json_bool(json_get(message, "canEdit")));
}

void tui_edit(Tui *t)
{
    int status;
    int chat = tui_current(t)->kind == SCR_CHAT;
    const char *format = chat ? MESSAGE_PATH : POST_PATH;
    Json *post = fetch_source(t, format, &status);
    if (refused(chat, status, post)) {
        tui_message(t, "No puedes editar ese mensaje");
    } else if (post) {
        sb_t source = {0};
        write_source(&source, json_str(json_get(post, "bodySource")));
        Draft d = {.method = "PATCH"};
        snprintf(d.path, sizeof d.path, format, selected(t)->id);
        compose(t, &d, source.data);
        sb_free(&source);
    }
    json_free(post);
}

/* Reloads after a delete; the page may have gone with its last message. */
static void show_after_delete(Tui *t, int whole_thread)
{
    if (whole_thread)
        tui_pop(t);
    if (!tui_reload(t))
        return;
    Screen *s = tui_current(t);
    if (s->page > s->pages) {
        s->page = s->pages;
        tui_reload(t);
    }
}

#define EXCERPT_CHARS 24

/* The first words under the selected header, so that it is clear which message goes. */
static void append_excerpt(sb_t *out, const Screen *s)
{
    size_t end = s->sel + 1 < s->nposts ? s->posts[s->sel + 1].offset : s->body.len;
    const char *start = s->body.data + s->posts[s->sel].offset;
    const char *text = memchr(start, '\n', end - s->posts[s->sel].offset);
    if (!text)
        return;
    sb_t raw = {0};
    sb_appendn(&raw, text, end - (size_t)(text - s->body.data));
    char *line = str_oneline(raw.data);
    const char *shown = trim(line);
    size_t n = 0, left = strlen(shown);
    for (int chars = 0; n < left && chars < EXCERPT_CHARS; chars++) {
        long wc;
        n += utf8_next(shown + n, left - n, &wc);
    }
    sb_append(out, " («");
    sb_appendn(out, shown, n);
    sb_append(out, n < left ? "…»)" : "»)");
    free(line);
    sb_free(&raw);
}

void tui_delete(Tui *t)
{
    Screen *s = tui_current(t);
    const Post *post = s->kind == SCR_THREAD || s->kind == SCR_CHAT ? selected(t) : NULL;
    if (!post || !can_write(t))
        return;
    int whole = s->kind == SCR_THREAD && post->id == s->first_post;
    char path[160];
    sb_t question = {0}, error = {0};
    if (whole) {
        snprintf(path, sizeof path, "/api/v1/threads/%lld", s->id);
        sb_append(&question, "¿Borrar el hilo entero? s/n");
    } else if (s->kind == SCR_THREAD) {
        snprintf(path, sizeof path, "/api/v1/posts/%lld", post->id);
        sb_appendf(&question, "¿Borrar #%lld de %s? s/n", post->position, post->author);
    } else {
        snprintf(path, sizeof path, "/api/v1/conversation-messages/%lld", post->id);
        sb_appendf(&question, "¿Borrar el mensaje de %s", post->author);
        append_excerpt(&question, s);
        sb_append(&question, "? s/n");
    }
    if (!confirm(t, question.data)) {
        tui_message(t, "Cancelado");
    } else if (write_send(t->api, "DELETE", path, NULL, NULL, &error)) {
        show_after_delete(t, whole);
        tui_message(t, "Borrado");
    } else {
        tui_message(t, error.data);
    }
    sb_free(&question);
    sb_free(&error);
}
