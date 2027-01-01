#include "write.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <wctype.h>

static long ascii_lower(long c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

/* ASCII case-insensitive compare, independent of the locale. */
static int ci_eq(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        unsigned char x = (unsigned char)a[i], y = (unsigned char)b[i];
        if (x >= 'A' && x <= 'Z')
            x = (unsigned char)(x + 32);
        if (y >= 'A' && y <= 'Z')
            y = (unsigned char)(y + 32);
        if (x != y)
            return 0;
    }
    return 1;
}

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

void write_string(sb_t *out, const char *s)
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
        write_string(&out, title);
        sb_append(&out, ",");
    }
    if (recipient)
        sb_appendf(&out, "\"recipientIds\":[%lld],", recipient);
    sb_append(&out, "\"body\":");
    write_string(&out, body);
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
        int same = ca < 0x80 && cb < 0x80 ? ascii_lower(ca) == ascii_lower(cb)
                                           : towlower((wint_t)ca) == towlower((wint_t)cb);
        if (!same)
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

/* Sermo reads more than [QUOTE] pairs: literal tags, tag options and other closers change which
 * closer belongs to which opener. Instead of copying all of it, an inner pair is kept only when
 * nothing around it can make the server read it differently; every other quote tag is broken. */
typedef struct {
    size_t at;
    int closing, kept;
} Tag;

/* Whether a quote tag starts at s; *closing tells which. */
static int quote_tag(const char *s, int *closing)
{
    *closing = ci_eq(s, "[/QUOTE]", 8);
    return *closing || (ci_eq(s, "[QUOTE", 6) && (s[6] == ']' || s[6] == '='));
}

/* An opener the server accepts for certain, with nothing odd inside its option. */
static int sure_opener(const char *s)
{
    if (s[6] == ']')
        return 1;
    int quoted = s[7] == '"';
    const char *option = s + 7 + quoted;
    size_t n = strcspn(option, quoted ? "\"[]\n" : "\"'[]\n");
    if (n > 190) /* the server gives up at 200 */
        return 0;
    return quoted ? option[n] == '"' && option[n + 1] == ']' : option[n] == ']';
}

static size_t name_length(const char *s)
{
    size_t n = 0;
    while ((s[n] >= 'a' && s[n] <= 'z') || (s[n] >= 'A' && s[n] <= 'Z'))
        n++;
    return n;
}

static int is_literal_name(const char *name, size_t n)
{
    static const char *const names[] = {"PLAIN", "CODE", "ICODE", "IMG", "URL", "EMAIL", "MEDIA", "ATTACH", "USER"};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (strlen(names[i]) == n && ci_eq(name, names[i], n))
            return 1;
    return 0;
}

/* Where the content of the literal tag "[name" ends: its first closer, or 0 without one. */
static size_t literal_end(const char *s, size_t at, size_t n)
{
    for (size_t i = at + n + 1; s[i]; i++)
        if (s[i] == '[' && s[i + 1] == '/' && ci_eq(s + i + 2, s + at + 1, n) && s[i + n + 2] == ']')
            return i;
    return 0;
}

/* Where an option starting at s[from] (after '=') may end: at "] or '] if quoted, else at ]. */
static size_t option_end(const char *s, size_t from)
{
    char mark = s[from] == '"' || s[from] == '\'' ? s[from] : 0;
    size_t i = from + (mark != 0);
    while (s[i] && s[i] != '\n' && !(mark ? s[i] == mark && s[i + 1] == ']' : s[i] == ']'))
        i++;
    return i;
}

/* How far the tag starting at s[at] may keep the server from seeing other tags, or 0. */
static size_t reach_of(const char *s, size_t at)
{
    size_t n = s[at] == '[' ? name_length(s + at + 1) : 0;
    char next = n ? s[at + n + 1] : '\0';
    size_t end = 0;
    if (next && strchr("]= ", next) && is_literal_name(s + at + 1, n))
        end = literal_end(s, at, n);
    if (next == '=') {
        size_t option = option_end(s, at + n + 2);
        end = option > end ? option : end;
    }
    return end;
}

/* Marks the positions where the server may not see a tag: literal content and tag options. */
static void hide(const char *s, char *hidden, size_t len)
{
    for (size_t at = 0; at < len; at++) {
        size_t end = reach_of(s, at);
        if (end > at)
            memset(hidden + at + 1, 1, end - at - 1);
    }
}

typedef struct {
    size_t pos;
    char name[11];
} Open;

/* Name and direction of the tag head at s[i], space for its end (only present/absent matters). */
static size_t tag_head(const char *s, size_t i, int *closing, char name[11])
{
    if (s[i] != '[')
        return 0;
    *closing = s[i + 1] == '/';
    size_t p = i + 1 + (size_t)*closing, n = 0;
    while (n < 10 && ((s[p + n] >= 'a' && s[p + n] <= 'z') || (s[p + n] >= 'A' && s[p + n] <= 'Z'))) {
        char c = s[p + n];
        name[n++] = c >= 'a' && c <= 'z' ? (char)(c - 32) : c;
    }
    name[n] = '\0';
    p += n;
    if (!n)
        return 0;
    if (*closing)
        return s[p] == ']' ? p + 1 - i : 0;
    if (s[p] == ']' || s[p] == '=')
        return p + 1 - i;
    return 0;
}

/* For each closer, the opener it closes in Sermo's stack pairing (a closer closes and drops
 * anything opened inside it), or SIZE_MAX. QUOTE closers are left to pair(). */
static size_t *closer_reach(const char *s, size_t len, const char *hidden)
{
    size_t *reach = xmalloc((len + 1) * sizeof *reach);
    Open *stack = NULL;
    size_t depth = 0;
    for (size_t i = 0; i < len; i++) {
        reach[i] = SIZE_MAX;
        char name[11];
        int closing;
        if (hidden[i] || !tag_head(s, i, &closing, name))
            continue;
        if (!closing) {
            stack = xrealloc(stack, (depth + 1) * sizeof *stack);
            stack[depth].pos = i;
            memcpy(stack[depth].name, name, sizeof name);
            depth++;
            continue;
        }
        size_t d = depth;
        while (d > 0 && strcmp(stack[d - 1].name, name) != 0)
            d--;
        if (d > 0) {
            if (strcmp(name, "QUOTE") != 0)
                reach[i] = stack[d - 1].pos;
            depth = d - 1;
        }
    }
    free(stack);
    return reach;
}

static int undisturbed(const size_t *reach, size_t from, size_t to)
{
    for (size_t i = from; i < to; i++)
        if (reach[i] != SIZE_MAX && reach[i] < from)
            return 0;
    return 1;
}

/* Position of the first opener of rich code, or SIZE_MAX. */
static size_t first_rich(const char *s)
{
    for (size_t i = 0; s[i]; i++) {
        if (s[i] != '[')
            continue;
        size_t n = name_length(s + i + 1);
        const char *option = s + i + n + 1;
        int code = (n == 4 && ci_eq(s + i + 1, "CODE", n)) ||
                   (n == 5 && ci_eq(s + i + 1, "ICODE", n));
        if (code && *option == '=' && ci_eq(option + 1 + strspn(option + 1, "\"' "), "rich", 4))
            return i;
    }
    return SIZE_MAX;
}

static size_t find_tags(const char *s, Tag **tags)
{
    size_t count = 0;
    for (size_t i = 0; s[i]; i++) {
        int closing;
        if (!quote_tag(s + i, &closing))
            continue;
        *tags = xrealloc(*tags, (count + 1) * sizeof **tags);
        (*tags)[count++] = (Tag){i, closing, 0};
    }
    return count;
}

/* Marks the pairs that are safe to keep. */
static void pair(const char *s, size_t len, Tag *tags, size_t count, const char *hidden)
{
    size_t *reach = closer_reach(s, len, hidden);
    /* Inside rich code the server ignores quote openers. */
    size_t rich = first_rich(s);
    size_t *open = xmalloc((count + 1) * sizeof *open), depth = 0;
    for (size_t k = 0; k < count; k++) {
        size_t at = tags[k].at;
        if (hidden[at])
            continue;
        if (!tags[k].closing) {
            if (at < rich && sure_opener(s + at))
                open[depth++] = k;
        } else if (depth && undisturbed(reach, tags[open[depth - 1]].at, at)) {
            tags[open[--depth]].kept = tags[k].kept = 1;
        } else {
            depth = 0;
        }
    }
    free(open);
    free(reach);
}

/* Appends source with every quote tag outside a safe pair broken by a space after its bracket,
 * which no reader takes for a tag, so that it cannot break out of the quote. */
static void add_break(size_t **breaks, size_t *count, size_t at)
{
    *breaks = xrealloc(*breaks, (*count + 1) * sizeof **breaks);
    (*breaks)[(*count)++] = at;
}

static int by_position(const void *a, const void *b)
{
    size_t x = *(const size_t *)a, y = *(const size_t *)b;
    return (x > y) - (x < y);
}

/* An unclosed literal opener would swallow our closing tag, so it is broken as well. */
static void add_dangling_literals(const char *s, size_t len, const char *hidden, size_t **breaks, size_t *count)
{
    for (size_t i = 0; i < len; i++) {
        if (hidden[i])
            continue;
        size_t n = s[i] == '[' ? name_length(s + i + 1) : 0;
        char next = n ? s[i + n + 1] : '\0';
        if (n && next && strchr("]= ", next) && is_literal_name(s + i + 1, n) && !literal_end(s, i, n))
            add_break(breaks, count, i);
    }
}

static void append_balanced(sb_t *out, const char *source)
{
    Tag *tags = NULL;
    size_t len = strlen(source), done = 0;
    char *hidden = xmalloc(len + 1);
    memset(hidden, 0, len + 1);
    hide(source, hidden, len);
    size_t count = find_tags(source, &tags);
    pair(source, len, tags, count, hidden);
    size_t *breaks = NULL, total = 0;
    for (size_t i = 0; i < count; i++)
        if (!tags[i].kept)
            add_break(&breaks, &total, tags[i].at);
    add_dangling_literals(source, len, hidden, &breaks, &total);
    free(hidden);
    if (total)
        qsort(breaks, total, sizeof *breaks, by_position);
    for (size_t i = 0; i < total; i++) {
        sb_appendn(out, source + done, breaks[i] + 1 - done);
        sb_append(out, " ");
        done = breaks[i] + 1;
    }
    sb_append(out, source + done);
    free(breaks);
    free(tags);
    /* A head left open on the last line would take the closing tag as its option. */
    const char *line = strrchr(source, '\n');
    line = line ? line : source;
    const char *open = strrchr(line, '['), *close = strrchr(line, ']');
    if (open && (!close || open > close))
        sb_append(out, "\n");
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
    const Json *message = json_get(post, "messageId"); /* only the quote of a conversation message has it */
    sb_appendf(out, "%s: %lld", message ? "convMessage" : "post", json_int(message ? message : json_get(post, "id")));
    if (json_type(json_get(author, "id")) == JSON_NUMBER)
        sb_appendf(out, ", member: %lld", json_int(json_get(author, "id")));
    sb_append(out, "\"]");
    append_balanced(out, trim(source.data));
    sb_append(out, "[/QUOTE]");
    sb_free(&source);
    return 1;
}
