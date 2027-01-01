#include "write.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <wctype.h>

const char *write_check(const char *text, size_t len, size_t max)
{
    size_t units = 0;
    if (strlen(text) != len)
        return "El texto contiene un byte nulo";
    for (size_t i = 0, n; i < len; i += n) {
        n = utf8_valid(text + i);
        if (!n)
            return "El texto no es UTF-8 válido";
        units += n == 4 ? 2 : 1; /* the server counts UTF-16 units */
    }
    if (!text[strspn(text, " \t\r\n\f\v")])
        return "El texto está vacío";
    return units > max ? "El texto es demasiado largo" : NULL;
}

static void put_string(sb_t *out, const char *s)
{
    sb_append(out, "\"");
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\')
            sb_appendf(out, "\\%c", c);
        else if (c == '\n')
            sb_append(out, "\\n");
        else if (c == '\r')
            sb_append(out, "\\r");
        else if (c == '\t')
            sb_append(out, "\\t");
        else if (c < 0x20)
            sb_appendf(out, "\\u%04x", c);
        else
            sb_appendn(out, s, 1);
    }
    sb_append(out, "\"");
}

char *write_json(const char *title, long long recipient, const char *body)
{
    sb_t out = {0};
    sb_append(&out, "{");
    if (title) {
        sb_append(&out, "\"title\":");
        put_string(&out, title);
        sb_append(&out, ",");
    }
    if (recipient)
        sb_appendf(&out, "\"recipientIds\":[%lld],", recipient);
    sb_append(&out, "\"body\":");
    put_string(&out, body);
    sb_append(&out, "}");
    return out.data;
}

static long long response_id(const char *body, const char *id_from, sb_t *error)
{
    Json *j = body ? json_parse(body, strlen(body)) : NULL;
    const Json *holder = id_from[0] ? json_get(j, id_from) : j;
    long long id = json_int(json_get(holder, "id"));
    json_free(j);
    if (id > 0)
        return id;
    sb_append(error, "El servidor aceptó el envío, pero su respuesta no es válida");
    return 0;
}

long long write_send(Api *a, const char *method, const char *path, const char *json, const char *id_from,
                     sb_t *error)
{
    char *body = NULL;
    long long id = 0;
    int status = api_call(a, method, path, json, &body);
    if (status == 200 || status == 201)
        id = id_from ? response_id(body, id_from, error) : 1;
    else
        api_error(a, status, body, error);
    free(body);
    return id;
}

static int same_name(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    while (la && lb) {
        long ca, cb;
        size_t na = utf8_next(a, la, &ca), nb = utf8_next(b, lb, &cb);
        if (ca < 0 || towlower((wint_t)ca) != towlower((wint_t)cb))
            return 0;
        a += na;
        la -= na;
        b += nb;
        lb -= nb;
    }
    return !la && !lb;
}

long long write_find_user(Api *a, const char *name, sb_t *error)
{
    char *query = urlencode(name);
    sb_t path = {0};
    sb_appendf(&path, "/api/v1/users?prefix=%s&limit=20", query);
    Json *j = api_get_json(a, path.data, error);
    const Json *items = json_get(j, "items");
    long long id = 0;
    for (size_t i = 0; !id && i < json_len(items); i++) {
        const char *found = json_str(json_get(json_at(items, i), "username"));
        if (found && same_name(found, name))
            id = json_int(json_get(json_at(items, i), "id"));
    }
    if (j && !id) {
        char *shown = str_oneline(name);
        sb_appendf(error, "No existe el usuario %s", shown);
        free(shown);
    }
    json_free(j);
    sb_free(&path);
    free(query);
    return id;
}

void write_source(sb_t *out, const char *source)
{
    sb_append(out, "");
    while (*source) {
        const unsigned char *u = (const unsigned char *)source;
        size_t n = utf8_valid(source);
        int c1 = u[0] == 0xC2 && u[1] <= 0x9F;
        int c0 = (u[0] < 0x20 && u[0] != '\n' && u[0] != '\t') || u[0] == 0x7F;
        if (n && !c0 && !c1)
            sb_appendn(out, source, n);
        source += n ? n : 1;
    }
}

/* Quoting ----------------------------------------------------------------- */

typedef struct {
    size_t at, len;
    int closing, paired;
} Tag;

/* Length of the [QUOTE...] or [/QUOTE] tag at s, 0 if there is none; *closing tells which. */
static size_t quote_tag(const char *s, int *closing)
{
    *closing = strncasecmp(s, "[/QUOTE]", 8) == 0;
    if (*closing)
        return 8;
    if (strncasecmp(s, "[QUOTE", 6) != 0 || (s[6] != ']' && s[6] != '='))
        return 0;
    size_t n = strcspn(s, "]\n");
    return s[n] == ']' ? n + 1 : 0;
}

/* Marks each closing tag together with the nearest opener still waiting for one. */
static void pair(Tag *tags, size_t count)
{
    for (size_t k = 0; k < count; k++) {
        if (!tags[k].closing)
            continue;
        for (size_t i = k; i-- > 0;) {
            if (!tags[i].closing && !tags[i].paired) {
                tags[i].paired = tags[k].paired = 1;
                break;
            }
        }
    }
}

/* Appends source with unpaired QUOTE tags made plain text, so they cannot break out of the quote.
 * shortcut: Sermo also neutralises other unclosed tags; port that if quotes render badly. */
static void append_balanced(sb_t *out, const char *source)
{
    Tag *tags = NULL;
    size_t count = 0, done = 0;
    for (size_t i = 0; source[i]; i++) {
        int closing;
        size_t n = quote_tag(source + i, &closing);
        if (!n)
            continue;
        tags = xrealloc(tags, (count + 1) * sizeof *tags);
        tags[count++] = (Tag){i, n, closing, 0};
    }
    pair(tags, count);
    for (size_t i = 0; i < count; i++) {
        if (tags[i].paired)
            continue;
        sb_appendn(out, source + done, tags[i].at - done);
        sb_append(out, "[PLAIN]");
        sb_appendn(out, source + tags[i].at, tags[i].len);
        sb_append(out, "[/PLAIN]");
        done = tags[i].at + tags[i].len;
    }
    sb_append(out, source + done);
    free(tags);
}

/* The name as the quote header can hold it: no quotes, brackets or commas. */
static void append_name(sb_t *out, const Json *author)
{
    const char *raw = json_str(json_get(author, "username"));
    char *name = str_oneline(raw ? raw : json_str(json_get(author, "name")));
    const char *sep = "";
    for (char *word = strtok(name, "\"[], \t"); word; word = strtok(NULL, "\"[], \t")) {
        sb_appendf(out, "%s%s", sep, word);
        sep = " ";
    }
    if (*sep)
        sb_append(out, ", ");
    free(name);
}

int write_quote(sb_t *out, const Json *post)
{
    const char *raw = json_str(json_get(post, "bodySource"));
    if (!raw)
        return 0;
    const Json *author = json_get(post, "author");
    sb_t source = {0};
    write_source(&source, raw);
    sb_append(out, "[QUOTE=\"");
    append_name(out, author);
    sb_appendf(out, "post: %lld", json_int(json_get(post, "id")));
    if (json_type(json_get(author, "id")) == JSON_NUMBER)
        sb_appendf(out, ", member: %lld", json_int(json_get(author, "id")));
    sb_append(out, "\"]");
    append_balanced(out, trim(source.data));
    sb_append(out, "[/QUOTE]");
    sb_free(&source);
    return 1;
}
