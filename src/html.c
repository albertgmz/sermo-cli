#include "html.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

#define MAX_NEWLINES 3 /* two blank lines */
/* Every line repeats one marker per quote level, so both the depth and the whole text are bounded. */
#define MAX_QUOTE_MARKS 16
#define MAX_TEXT (1024u * 1024u)

typedef struct {
    sb_t out;
    sb_t link;  /* text of the open <a> */
    char *href; /* NULL when no link is open */
    int newlines;
    int space;
    int item;
    int quote;
    int pre;
    int code_block;
    const char *code_close; /* cached position of the next "</code" */
    const char *line_break; /* cached position of the next '\n' */
} Render;

typedef struct {
    char name[12];
    int closing;
    const char *attrs;
    const char *attrs_end;
} Tag;

/* Output ------------------------------------------------------------------ */

static int quote_marks(const Render *r)
{
    return r->quote < MAX_QUOTE_MARKS ? r->quote : MAX_QUOTE_MARKS;
}

static void line_prefix(Render *r)
{
    for (int i = 0; i < quote_marks(r); i++)
        sb_append(&r->out, "> ");
    if (r->pre || r->code_block)
        sb_append(&r->out, "    ");
    if (r->item)
        sb_append(&r->out, "- ");
    r->item = 0;
}

/* Writes whatever is pending before the next visible text. */
static void flush_pending(Render *r)
{
    int line_start = r->out.len == 0 || r->newlines > 0;
    if (r->out.len) {
        for (int i = 0; i < r->newlines && r->out.len < MAX_TEXT; i++) {
            if (i > 0)
                for (int q = 0; q < quote_marks(r); q++)
                    sb_append(&r->out, ">");
            sb_append(&r->out, "\n");
        }
    }
    if (line_start)
        line_prefix(r);
    else if (r->space)
        sb_append(&r->out, " ");
    r->newlines = 0;
    r->space = 0;
}

static void emit(Render *r, const char *text, size_t n)
{
    if (r->href) {
        if (r->space || r->newlines)
            sb_append(&r->link, " ");
        sb_appendn(&r->link, text, n);
    }
    flush_pending(r);
    sb_appendn(&r->out, text, n);
}

static void new_line(Render *r)
{
    if (r->newlines < 1)
        r->newlines = 1;
    r->space = 0;
}

static void extra_line(Render *r)
{
    if (r->newlines < MAX_NEWLINES || r->pre || r->code_block)
        r->newlines++;
    r->space = 0;
}

static void text_char(Render *r, char c)
{
    if (r->pre || r->code_block) {
        if (c == '\n')
            extra_line(r);
        else if (c != '\r')
            emit(r, &c, 1);
    } else if (isspace((unsigned char)c)) {
        r->space = 1;
    } else {
        emit(r, &c, 1);
    }
}

/* Entities ---------------------------------------------------------------- */

static int is_control(long cp)
{
    return (cp < 0x20 && cp != '\n' && cp != '\t') || (cp >= 0x7F && cp <= 0x9F);
}

static size_t encode_utf8(long cp, char buf[4])
{
    static const unsigned char lead[] = {0, 0, 0xC0, 0xE0, 0xF0};
    size_t n = cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
    for (size_t i = n - 1; i > 0; i--) {
        buf[i] = (char)(0x80 | (cp & 0x3F));
        cp >>= 6;
    }
    buf[0] = (char)(lead[n] | cp);
    return n;
}

static long sanitize_codepoint(long cp)
{
    int valid = cp > 0 && cp <= 0x10FFFF && !(cp >= 0xD800 && cp <= 0xDFFF);
    return valid ? cp : 0xFFFD;
}

static long numeric_entity(const char *s, size_t n)
{
    int base = 10;
    if (n && (*s == 'x' || *s == 'X')) {
        base = 16;
        s++;
        n--;
    }
    if (!n || !isxdigit((unsigned char)*s))
        return -1;
    char *end;
    long cp = strtol(s, &end, base);
    return end == s + n ? sanitize_codepoint(cp) : -1;
}

static long named_entity(const char *s, size_t n)
{
    static const struct {
        const char *name;
        char value;
    } names[] = {{"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}, {"nbsp", ' '}};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (strlen(names[i].name) == n && memcmp(names[i].name, s, n) == 0)
            return names[i].value;
    return -1;
}

/* Decodes the entity at s ('&'): returns bytes consumed, 0 if it is not one. */
static size_t entity(const char *s, long *cp)
{
    size_t n = strcspn(s + 1, ";& <");
    if (!n || n > 10 || s[1 + n] != ';')
        return 0;
    *cp = s[1] == '#' ? numeric_entity(s + 2, n - 1) : named_entity(s + 1, n);
    return *cp < 0 ? 0 : n + 2;
}

/* Emits one character unless it is one that must not reach the screen. */
static void emit_shown(Render *r, const char *s, size_t n)
{
    if (!utf8_hidden(s, n))
        emit(r, s, n);
}

static size_t render_entity(Render *r, const char *s)
{
    long cp;
    size_t used = entity(s, &cp);
    if (!used) {
        text_char(r, '&');
        return 1;
    }
    if (cp == '\n' || cp == '\t') {
        text_char(r, (char)cp);
    } else if (!is_control(cp)) {
        char buf[4];
        emit_shown(r, buf, encode_utf8(cp, buf));
    }
    return used;
}

/* Copies one non-ASCII character, dropping the C1 controls (C2 80..9F); an invalid byte becomes '?'. */
static size_t render_multibyte(Render *r, const char *s)
{
    if ((unsigned char)s[0] == 0xC2 && (unsigned char)s[1] >= 0x80 && (unsigned char)s[1] <= 0x9F)
        return 2;
    size_t n = utf8_valid(s);
    if (!n) {
        emit(r, "?", 1);
        return 1;
    }
    emit_shown(r, s, n);
    return n;
}

/* Renders one character or entity and returns the bytes consumed. */
static size_t render_text(Render *r, const char *s)
{
    unsigned char c = (unsigned char)*s;
    if (c == '&')
        return render_entity(r, s);
    if (c >= 0x80)
        return render_multibyte(r, s);
    if (c == '\v' || c == '\f')
        text_char(r, ' ');
    else if (c == '\r' || !is_control(c))
        text_char(r, (char)c);
    return 1;
}

/* Attributes -------------------------------------------------------------- */

static char *decode_value(const char *s, size_t n)
{
    char *raw = xmalloc(n + 1);
    memcpy(raw, s, n);
    raw[n] = '\0';
    sb_t out = {0};
    sb_append(&out, "");
    for (const char *p = raw; *p;) {
        long cp;
        size_t used = *p == '&' ? entity(p, &cp) : 0;
        if (used) {
            char buf[4];
            sb_appendn(&out, buf, encode_utf8(cp, buf));
            p += used;
        } else {
            sb_appendn(&out, p++, 1);
        }
    }
    free(raw);
    char *clean = str_oneline(out.data);
    sb_free(&out);
    return clean;
}

static const char *skip_while(const char *p, const char *end, const char *set)
{
    while (p < end && strchr(set, *p))
        p++;
    return p;
}

static const char *skip_until(const char *p, const char *end, const char *set)
{
    while (p < end && !strchr(set, *p))
        p++;
    return p;
}

/* Reads the value after '=' and returns where the next attribute starts. */
static const char *attr_value(const char *p, const char *end, const char **value, size_t *len)
{
    *value = p;
    *len = 0;
    if (p >= end || *p != '=')
        return p;
    p = skip_while(p + 1, end, " \t\r\n");
    char quote = p < end && (*p == '"' || *p == '\'') ? *p++ : 0;
    const char set[] = {quote, 0};
    const char *stop = skip_until(p, end, quote ? set : " \t\r\n");
    *value = p;
    *len = (size_t)(stop - p);
    return quote && stop < end ? stop + 1 : stop;
}

static int same_word(const char *a, size_t n, const char *lower)
{
    if (strlen(lower) != n)
        return 0;
    for (size_t i = 0; i < n; i++)
        if (tolower((unsigned char)a[i]) != lower[i])
            return 0;
    return 1;
}

/* Decoded value of an attribute (malloc'd) or NULL. */
static char *attribute(const Tag *t, const char *name)
{
    const char *p = t->attrs, *end = t->attrs_end;
    while (p < end) {
        p = skip_while(p, end, " \t\r\n/");
        const char *key = p;
        p = skip_until(p, end, " \t\r\n/=");
        size_t key_len = (size_t)(p - key);
        const char *value;
        size_t len;
        p = attr_value(skip_while(p, end, " \t\r\n"), end, &value, &len);
        if (same_word(key, key_len, name))
            return decode_value(value, len);
        if (!key_len && p < end)
            p++;
    }
    return NULL;
}

/* Tags -------------------------------------------------------------------- */

static void on_block(Render *r, const Tag *t)
{
    (void)t;
    new_line(r);
}

static void on_br(Render *r, const Tag *t)
{
    (void)t;
    extra_line(r);
}

static void on_li(Render *r, const Tag *t)
{
    new_line(r);
    r->item = !t->closing;
}

static void on_quote(Render *r, const Tag *t)
{
    new_line(r);
    if (!t->closing)
        r->quote++;
    else if (r->quote)
        r->quote--;
}

static void on_pre(Render *r, const Tag *t)
{
    new_line(r);
    if (!t->closing)
        r->pre++;
    else if (r->pre)
        r->pre--;
}

/* First needle at or after s (the end of the text if none). The last answer is reused, so that many
 * unclosed tags do not rescan the rest of the text each time. */
static const char *next_match(const char **cache, const char *s, const char *needle)
{
    if (!*cache || *cache < s) {
        const char *hit = strstr(s, needle);
        *cache = hit ? hit : s + strlen(s);
    }
    return *cache;
}

/* A <code> element is a block only when its content spans several lines. */
static int has_newline_before_close(Render *r, const char *s)
{
    const char *close = next_match(&r->code_close, s, "</code");
    return *close && next_match(&r->line_break, s, "\n") < close;
}

static void on_code(Render *r, const Tag *t)
{
    if (r->pre)
        return;
    if (!t->closing && has_newline_before_close(r, t->attrs_end)) {
        new_line(r);
        r->code_block = 1;
    } else if (t->closing && r->code_block) {
        new_line(r);
        r->code_block = 0;
    }
}

static int shows_url(const char *href, const char *text)
{
    int linkable = strncmp(href, "http://", 7) == 0 || strncmp(href, "https://", 8) == 0 || href[0] == '/';
    return linkable && strcmp(href, text) != 0;
}

static void close_link(Render *r)
{
    char *href = r->href;
    r->href = NULL;
    if (!href)
        return;
    sb_append(&r->link, "");
    if (shows_url(href, trim(r->link.data))) {
        emit(r, " (", 2);
        emit(r, href, strlen(href));
        emit(r, ")", 1);
    }
    free(href);
}

static void on_link(Render *r, const Tag *t)
{
    close_link(r);
    if (t->closing)
        return;
    sb_free(&r->link);
    r->href = attribute(t, "href");
}

static void on_image(Render *r, const Tag *t)
{
    if (t->closing)
        return;
    char *alt = attribute(t, "alt");
    if (alt && alt[0]) {
        emit(r, "[imagen: ", 9);
        emit(r, alt, strlen(alt));
        emit(r, "]", 1);
    } else {
        emit(r, "[imagen]", 8);
    }
    free(alt);
}

static const struct {
    const char *name;
    void (*handle)(Render *, const Tag *);
} handlers[] = {
    {"p", on_block},  {"div", on_block}, {"tr", on_block}, {"ul", on_block},  {"ol", on_block},
    {"h1", on_block}, {"h2", on_block},  {"h3", on_block}, {"h4", on_block},  {"h5", on_block},
    {"h6", on_block}, {"br", on_br},     {"li", on_li},    {"pre", on_pre},   {"blockquote", on_quote},
    {"code", on_code}, {"a", on_link},   {"img", on_image},
};

static void dispatch(Render *r, const Tag *t)
{
    for (size_t i = 0; i < sizeof handlers / sizeof handlers[0]; i++) {
        if (strcmp(handlers[i].name, t->name) == 0) {
            handlers[i].handle(r, t);
            return;
        }
    }
}

/* Position of the '>' that ends a tag, skipping quoted attribute values. */
static const char *tag_end(const char *p)
{
    char quote = 0;
    for (; *p; p++) {
        if (quote)
            quote = *p == quote ? 0 : quote;
        else if (*p == '>')
            break;
        else if ((*p == '"' || *p == '\'') && p[-1] == '=')
            quote = *p;
    }
    return p;
}

static void read_name(const char **p, Tag *t)
{
    size_t n = 0;
    for (; isalnum((unsigned char)**p); (*p)++)
        if (n + 1 < sizeof t->name)
            t->name[n++] = (char)tolower((unsigned char)**p);
    t->name[n] = '\0';
}

/* Skips the content of <script> or <style>, closing tag included. */
static const char *skip_raw(const char *p, const char *name)
{
    size_t n = strlen(name);
    for (; (p = strstr(p, "</")) != NULL; p += 2) {
        size_t i = 0;
        while (i < n && tolower((unsigned char)p[2 + i]) == name[i])
            i++;
        if (i == n) {
            const char *end = tag_end(p + 2);
            return *end ? end + 1 : end;
        }
    }
    return "";
}

static const char *render_tag(Render *r, const char *s)
{
    Tag t = {.closing = s[1] == '/'};
    const char *p = s + 1 + t.closing;
    read_name(&p, &t);
    const char *end = tag_end(p);
    t.attrs = p;
    t.attrs_end = end;
    if (!*end)
        return end; /* unterminated tag */
    const char *next = end + 1;
    if (!t.closing && (strcmp(t.name, "script") == 0 || strcmp(t.name, "style") == 0))
        return skip_raw(next, t.name);
    dispatch(r, &t);
    /* The newline right after <pre> is not part of the content. */
    if (!t.closing && strcmp(t.name, "pre") == 0) {
        if (strncmp(next, "<code>", 6) == 0)
            next += 6;
        if (*next == '\n')
            next++;
    }
    return next;
}

static int starts_tag(const char *s)
{
    return s[0] == '<' && (isalpha((unsigned char)s[1]) || s[1] == '/' || s[1] == '!');
}

static const char *render_step(Render *r, const char *s)
{
    if (strncmp(s, "<!--", 4) == 0) {
        const char *end = strstr(s + 4, "-->");
        return end ? end + 3 : "";
    }
    if (starts_tag(s))
        return render_tag(r, s);
    return s + render_text(r, s);
}

/* Applies the size limit without splitting a character, trims the end and marks a cut text. */
static void finish_text(sb_t *out, int cut)
{
    if (out->len > MAX_TEXT) {
        size_t n = MAX_TEXT;
        while (n && ((unsigned char)out->data[n] & 0xC0) == 0x80)
            n--;
        out->len = n;
        out->data[n] = '\0';
        cut = 1;
    }
    while (out->len && isspace((unsigned char)out->data[out->len - 1]))
        out->data[--out->len] = '\0';
    if (cut)
        sb_append(out, "\n[texto recortado]");
}

char *html_to_text(const char *html)
{
    Render r = {0};
    sb_append(&r.out, "");
    const char *s = html ? html : "";
    while (*s && r.out.len < MAX_TEXT)
        s = render_step(&r, s);
    close_link(&r);
    sb_free(&r.link);
    finish_text(&r.out, *s != '\0');
    return r.out.data;
}
