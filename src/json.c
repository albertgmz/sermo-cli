#include "json.h"

#include <stdlib.h>
#include <string.h>

#include "util.h"

#define MAX_DEPTH 128

struct Json {
    JsonType type;
    long long num;
    char *str;
    Json **items;
    char **keys;
    size_t len;
};

typedef struct {
    const char *p;
    const char *end;
    int depth;
} Parser;

static Json *parse_value(Parser *ps);

static void skip_space(Parser *ps)
{
    while (ps->p < ps->end && *ps->p && strchr(" \t\r\n", *ps->p))
        ps->p++;
}

static int eat(Parser *ps, char c)
{
    skip_space(ps);
    if (ps->p >= ps->end || *ps->p != c)
        return 0;
    ps->p++;
    return 1;
}

static Json *new_node(JsonType type)
{
    Json *j = xmalloc(sizeof *j);
    *j = (Json){.type = type};
    return j;
}

void json_free(Json *j)
{
    if (!j)
        return;
    for (size_t i = 0; i < j->len; i++) {
        json_free(j->items[i]);
        if (j->keys)
            free(j->keys[i]);
    }
    free(j->items);
    free(j->keys);
    free(j->str);
    free(j);
}

static int hex_value(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static long read_hex4(Parser *ps)
{
    if (ps->end - ps->p < 4)
        return -1;
    long value = 0;
    for (int i = 0; i < 4; i++) {
        int digit = hex_value(*ps->p++);
        if (digit < 0)
            return -1;
        value = value * 16 + digit;
    }
    return value;
}

static void append_utf8(sb_t *out, long cp)
{
    char buf[4];
    size_t n;
    if (cp < 0x80) {
        buf[0] = (char)cp;
        n = 1;
    } else if (cp < 0x800) {
        buf[0] = (char)(0xC0 | (cp >> 6));
        n = 2;
    } else if (cp < 0x10000) {
        buf[0] = (char)(0xE0 | (cp >> 12));
        n = 3;
    } else {
        buf[0] = (char)(0xF0 | (cp >> 18));
        n = 4;
    }
    for (size_t i = 1; i < n; i++)
        buf[i] = (char)(0x80 | ((cp >> (6 * (n - 1 - i))) & 0x3F));
    sb_appendn(out, buf, n);
}

/* Joins a high surrogate with the following \uXXXX low surrogate, if any. */
static long join_surrogate(Parser *ps, long high)
{
    if (ps->end - ps->p < 6 || ps->p[0] != '\\' || ps->p[1] != 'u')
        return 0xFFFD;
    const char *mark = ps->p;
    ps->p += 2;
    long low = read_hex4(ps);
    if (low >= 0xDC00 && low <= 0xDFFF)
        return 0x10000 + ((high - 0xD800) << 10) + (low - 0xDC00);
    ps->p = mark;
    return 0xFFFD;
}

static int parse_unicode(Parser *ps, sb_t *out)
{
    long cp = read_hex4(ps);
    if (cp < 0)
        return 0;
    if (cp >= 0xD800 && cp <= 0xDBFF)
        cp = join_surrogate(ps, cp);
    else if (cp == 0 || (cp >= 0xDC00 && cp <= 0xDFFF))
        cp = 0xFFFD; /* NUL would truncate the C string */
    append_utf8(out, cp);
    return 1;
}

static int parse_escape(Parser *ps, sb_t *out)
{
    static const char names[] = "\"\\/bfnrt";
    static const char values[] = "\"\\/\b\f\n\r\t";
    if (ps->p >= ps->end)
        return 0;
    char c = *ps->p++;
    if (c == 'u')
        return parse_unicode(ps, out);
    const char *found = c ? strchr(names, c) : NULL;
    if (!found)
        return 0;
    sb_appendn(out, values + (found - names), 1);
    return 1;
}

static char *parse_string(Parser *ps)
{
    if (!eat(ps, '"'))
        return NULL;
    sb_t out = {0};
    sb_append(&out, "");
    while (ps->p < ps->end && (unsigned char)*ps->p >= 0x20) {
        char c = *ps->p++;
        if (c == '"')
            return out.data;
        if (c != '\\')
            sb_appendn(&out, &c, 1);
        else if (!parse_escape(ps, &out))
            break;
    }
    sb_free(&out);
    return NULL;
}

static size_t skip_digits(Parser *ps)
{
    const char *start = ps->p;
    while (ps->p < ps->end && *ps->p >= '0' && *ps->p <= '9')
        ps->p++;
    return (size_t)(ps->p - start);
}

static int skip_char(Parser *ps, const char *set)
{
    if (ps->p >= ps->end || !*ps->p || !strchr(set, *ps->p))
        return 0;
    ps->p++;
    return 1;
}

static int skip_fraction_exponent(Parser *ps)
{
    if (skip_char(ps, ".") && !skip_digits(ps))
        return 0;
    if (!skip_char(ps, "eE"))
        return 1;
    skip_char(ps, "+-");
    return skip_digits(ps) > 0;
}

static long long to_integer(const char *text, size_t len)
{
    char *copy = xmalloc(len + 1);
    memcpy(copy, text, len);
    copy[len] = '\0';
    long long value;
    if (strpbrk(copy, ".eE")) {
        double d = strtod(copy, NULL);
        value = d > -9.2e18 && d < 9.2e18 ? (long long)d : 0;
    } else {
        value = strtoll(copy, NULL, 10);
    }
    free(copy);
    return value;
}

static Json *parse_number(Parser *ps)
{
    const char *start = ps->p;
    skip_char(ps, "-");
    const char *first = ps->p;
    size_t digits = skip_digits(ps);
    if (!digits || (digits > 1 && *first == '0') || !skip_fraction_exponent(ps))
        return NULL;
    Json *j = new_node(JSON_NUMBER);
    j->num = to_integer(start, (size_t)(ps->p - start));
    return j;
}

static Json *parse_literal(Parser *ps, const char *word, JsonType type, int value)
{
    size_t n = strlen(word);
    if ((size_t)(ps->end - ps->p) < n || memcmp(ps->p, word, n) != 0)
        return NULL;
    ps->p += n;
    Json *j = new_node(type);
    j->num = value;
    return j;
}

/* Capacity doubles whenever len reaches a power of two. */
static void push(Json *j, char *key, Json *value)
{
    if ((j->len & (j->len - 1)) == 0) {
        size_t cap = j->len ? j->len * 2 : 1;
        j->items = xrealloc(j->items, cap * sizeof *j->items);
        if (j->type == JSON_OBJECT)
            j->keys = xrealloc(j->keys, cap * sizeof *j->keys);
    }
    if (j->keys)
        j->keys[j->len] = key;
    j->items[j->len++] = value;
}

static int parse_member(Parser *ps, Json *j)
{
    char *key = NULL;
    if (j->type == JSON_OBJECT) {
        key = parse_string(ps);
        if (!key || !eat(ps, ':')) {
            free(key);
            return 0;
        }
    }
    Json *value = parse_value(ps);
    if (!value) {
        free(key);
        return 0;
    }
    push(j, key, value);
    return 1;
}

static Json *parse_container(Parser *ps, JsonType type, char close)
{
    if (ps->depth >= MAX_DEPTH)
        return NULL;
    ps->depth++;
    ps->p++;
    Json *j = new_node(type);
    int ok = 1;
    if (!eat(ps, close)) {
        do
            ok = parse_member(ps, j);
        while (ok && eat(ps, ','));
        ok = ok && eat(ps, close);
    }
    ps->depth--;
    if (ok)
        return j;
    json_free(j);
    return NULL;
}

static Json *parse_string_node(Parser *ps)
{
    char *text = parse_string(ps);
    if (!text)
        return NULL;
    Json *j = new_node(JSON_STRING);
    j->str = text;
    return j;
}

static Json *parse_value(Parser *ps)
{
    skip_space(ps);
    if (ps->p >= ps->end)
        return NULL;
    switch (*ps->p) {
    case '{':
        return parse_container(ps, JSON_OBJECT, '}');
    case '[':
        return parse_container(ps, JSON_ARRAY, ']');
    case '"':
        return parse_string_node(ps);
    case 't':
        return parse_literal(ps, "true", JSON_BOOL, 1);
    case 'f':
        return parse_literal(ps, "false", JSON_BOOL, 0);
    case 'n':
        return parse_literal(ps, "null", JSON_NULL, 0);
    default:
        return parse_number(ps);
    }
}

Json *json_parse(const char *text, size_t len)
{
    Parser ps = {text, text + len, 0};
    Json *j = parse_value(&ps);
    skip_space(&ps);
    if (j && ps.p != ps.end) {
        json_free(j);
        return NULL;
    }
    return j;
}

JsonType json_type(const Json *j)
{
    return j ? j->type : JSON_NULL;
}

size_t json_len(const Json *j)
{
    return j ? j->len : 0;
}

const Json *json_at(const Json *j, size_t i)
{
    return j && i < j->len ? j->items[i] : NULL;
}

const char *json_key(const Json *j, size_t i)
{
    return j && j->keys && i < j->len ? j->keys[i] : NULL;
}

const Json *json_get(const Json *j, const char *key)
{
    if (json_type(j) != JSON_OBJECT)
        return NULL;
    for (size_t i = 0; i < j->len; i++)
        if (strcmp(j->keys[i], key) == 0)
            return j->items[i];
    return NULL;
}

const char *json_str(const Json *j)
{
    return json_type(j) == JSON_STRING ? j->str : NULL;
}

long long json_int(const Json *j)
{
    return json_type(j) == JSON_NUMBER ? j->num : 0;
}

int json_bool(const Json *j)
{
    return json_type(j) == JSON_BOOL && j->num;
}
