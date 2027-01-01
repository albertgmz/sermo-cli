/* Unit tests. The HTTP cases need SERMO_BASE_URL pointing at tests/mock_server.py. */
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <locale.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "api.h"
#include "attach.h"
#include "config.h"
#include "edit.h"
#include "html.h"
#include "http.h"
#include "json.h"
#include "tui.h"
#include "tui_frame.h"
#include "util.h"
#include "write.h"

static int failures;

#define CHECK(cond) check((cond), #cond, __LINE__)
#define CHECK_STR(got, want) check_str((got), (want), __LINE__)

static void check(int ok, const char *what, int line)
{
    if (!ok) {
        fprintf(stderr, "FAIL line %d: %s\n", line, what);
        failures++;
    }
}

static void check_str(const char *got, const char *want, int line)
{
    if (!got || strcmp(got, want) != 0) {
        fprintf(stderr, "FAIL line %d: got \"%s\", want \"%s\"\n", line, got ? got : "(null)", want);
        failures++;
    }
}

static Json *parse(const char *s)
{
    return json_parse(s, strlen(s));
}

static void test_json_values(void)
{
    Json *j = parse(" {\"a\":[1,-20,2.5e1,true,false,null,{\"b\":\"x\"}],\"n\":9007199254740991} ");
    const Json *a = json_get(j, "a");
    CHECK(json_type(j) == JSON_OBJECT && json_len(j) == 2);
    CHECK_STR(json_key(j, 1), "n");
    CHECK(json_type(a) == JSON_ARRAY && json_len(a) == 7);
    CHECK(json_int(json_at(a, 1)) == -20);
    CHECK(json_int(json_at(a, 2)) == 25);
    CHECK(json_bool(json_at(a, 3)) && !json_bool(json_at(a, 4)));
    CHECK(json_type(json_at(a, 5)) == JSON_NULL);
    CHECK_STR(json_str(json_get(json_at(a, 6), "b")), "x");
    CHECK(json_int(json_get(j, "n")) == 9007199254740991LL);
    CHECK(json_get(j, "missing") == NULL && json_str(NULL) == NULL && json_at(a, 7) == NULL);
    json_free(j);
}

static void test_json_strings(void)
{
    Json *j = parse("\"q\\\" \\\\ \\/ \\b\\f\\n\\r\\t \\u00e9 \\u20ac \\ud83d\\ude00 ñ\"");
    CHECK_STR(json_str(j), "q\" \\ / \b\f\n\r\t é € 😀 ñ");
    json_free(j);
    j = parse("\"a\\u0000b\\ud800c\"");
    CHECK_STR(json_str(j), "a\xef\xbf\xbd" "b\xef\xbf\xbd" "c");
    json_free(j);
}

static void test_json_invalid(void)
{
    static const char *const bad[] = {"", "{", "[1,]", "{\"a\":}", "{a:1}", "\"open", "\"\\x\"",
                                      "\"\\u12g4\"", "01", "1.", "-", "tru", "[] []", "{\"a\" 1}",
                                      "\"tab\there\""};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        Json *j = parse(bad[i]);
        check(j == NULL, bad[i], __LINE__);
        json_free(j);
    }
    char deep[4001];
    memset(deep, '[', 4000);
    deep[4000] = '\0';
    CHECK(parse(deep) == NULL);
}

static void test_html(void)
{
    static const struct {
        const char *in, *out;
    } cases[] = {
        {"a &amp; b &lt;c&gt; &quot;d&quot; &#39;e&apos;&nbsp;f", "a & b <c> \"d\" 'e' f"},
        {"&#241;&#x20AC;&#x1F600; &bogus; & x", "ñ€😀 &bogus; & x"},
        {"<p>uno</p>\n<p>dos<br>tres</p>", "uno\ndos\ntres"},
        {"<h1>T</h1><div>d</div>", "T\nd"},
        {"<ul>\n <li>a</li>\n <li><p>b</p></li>\n</ul>", "- a\n- b"},
        {"<blockquote><p>q1</p><p>q2</p></blockquote><p>r</p>", "> q1\n> q2\nr"},
        {"<blockquote><blockquote>x</blockquote></blockquote>", "> > x"},
        {"<p>x</p><pre><code>\nif (a)  b;\n\n  c &lt; d\n</code></pre><p>y</p>",
         "x\n    if (a)  b;\n\n      c < d\ny"},
        {"run <code>make</code> now", "run make now"},
        {"<p>see:</p><code>a  1\nb  2</code>", "see:\n    a  1\n    b  2"},
        {"<strong>b</strong> <em>i</em> <span class=\"x>y\">s</span><custom>c</custom>", "b i sc"},
        {"<a href=\"https://x.test/a?b=1&amp;c=2\">link</a>", "link (https://x.test/a?b=1&c=2)"},
        {"<a href=\"https://x.test/\">https://x.test/</a>", "https://x.test/"},
        {"<a href=\"/hilos/1\">hilo</a> <a href=\"mailto:a@b\">m</a>", "hilo (/hilos/1) m"},
        {"<img src=\"a.png\"> <IMG alt=\"gato &amp; perro\" src=b>", "[imagen] [imagen: gato & perro]"},
        {"a<script>var x = '<p>';</script><STYLE>p{}</style>b<!-- <p>no</p> -->c", "abc"},
        {"  a \t\n  b  ", "a b"},
        {"a<br><br><br><br><br><br>b", "a\n\n\nb"},
        {"<p>1 < 2</p>", "1 < 2"},
        {"esc&#27;[31m&#13;x\x1b" "y\xc2\x9b" "z", "esc[31mxyz"},
        {"<p></p>", ""},
        {"<a href=\"https://open", ""},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        char *text = html_to_text(cases[i].in);
        check_str(text, cases[i].out, 1000 + (int)i);
        free(text);
    }
}

/* head, then unit repeated n times, then tail (malloc'd). */
static char *repeated(const char *head, const char *unit, int n, const char *tail)
{
    sb_t out = {0};
    sb_append(&out, head);
    for (int i = 0; i < n; i++)
        sb_append(&out, unit);
    sb_append(&out, tail);
    return out.data;
}

/* Renders html (freeing it) and fails if that takes a second of CPU. */
static char *render_fast(char *html, int line)
{
    clock_t start = clock();
    char *text = html_to_text(html);
    check(clock() - start < CLOCKS_PER_SEC, "renders in under a second", line);
    free(html);
    return text;
}

static void test_html_limits(void)
{
    static const char mark[] = "\n[texto recortado]";
    char *deep = repeated("", "<blockquote>", 20, "x");
    char *want = repeated("", "> ", 16, "x");
    char *text = render_fast(deep, __LINE__);
    CHECK_STR(text, want);
    free(want);
    free(text);

    char *pre = repeated("", "\n", 100000, "x");
    char *nested = repeated("", "<blockquote>", 5000, "<pre>a");
    char *bomb = repeated(nested, pre, 1, "");
    free(nested);
    free(pre);
    text = render_fast(bomb, __LINE__);
    size_t len = strlen(text);
    CHECK(len <= 1024 * 1024 + sizeof mark);
    CHECK(len > sizeof mark && strcmp(text + len - (sizeof mark - 1), mark) == 0);
    free(text);

    /* The cut never splits a character: "a" plus two-byte characters puts the limit inside one. */
    text = render_fast(repeated("a", "\xc3\xb1", 600000, ""), __LINE__);
    len = strlen(text);
    CHECK(len == 1024 * 1024 - 1 + sizeof mark - 1);
    CHECK(strstr(text, "\xc3\n") == NULL);
    free(text);

    text = render_fast(repeated("", "<code>x", 200000, ""), __LINE__);
    CHECK(strlen(text) == 200000);
    free(text);
    text = render_fast(repeated("", "<code>x", 200000, "</code>"), __LINE__);
    CHECK(strlen(text) == 200000);
    free(text);
}

static void test_body_headers(void)
{
    sb_t out = {0};
    sb_append_body(&out, "--- #5 admin\nok\n--- 99 #5 admin\n---no\na --- b");
    CHECK_STR(out.data, " --- #5 admin\nok\n --- 99 #5 admin\n ---no\na --- b");
    sb_free(&out);
    sb_t tricky = {0};
    /* Dash lookalikes and invisible leading characters must not pass for a post header. */
    sb_append_body(&tricky, "---\xC2\xA0" "99 #5 admin\n\xE2\x80\x8B--- 99 #5 admin\n"
                            "\xE2\x80\x90\xE2\x80\x90\xE2\x80\x90 99 #5 admin\n--");
    CHECK_STR(tricky.data, " ---\xC2\xA0" "99 #5 admin\n \xE2\x80\x8B--- 99 #5 admin\n"
                           " \xE2\x80\x90\xE2\x80\x90\xE2\x80\x90 99 #5 admin\n --");
    sb_free(&tricky);
}

static void test_util(void)
{
    char *enc = urlencode("a b&c=ñ~-._/");
    CHECK_STR(enc, "a%20b%26c%3D%C3%B1~-._%2F");
    free(enc);

    char buf[] = "  \t key \r\n";
    CHECK_STR(trim(buf), "key");

    char *line = str_oneline("a\tb\nc\x1b[d\xc2\x9b" "e");
    CHECK_STR(line, "a b c [d e");
    free(line);

    char date[17];
    format_date("2026-12-31T00:57:26.226Z", date);
    CHECK_STR(date, "2026-12-31 00:57");
    format_date(NULL, date);
    CHECK_STR(date, "");

    CHECK(utf8_width("añ") == 2);
    CHECK(utf8_width("漢字") == 4);
    CHECK(utf8_width("\u2764") == 1);
    CHECK(utf8_width("\u2764\uFE0F") == 2); /* emoji selector */
    CHECK(utf8_width("😀\uFE0F\uFE0F") == 2);

    sb_t sb = {0};
    sb_append(&sb, "ab");
    sb_appendn(&sb, "cdef", 2);
    sb_appendf(&sb, "-%d-%s", 7, "z");
    CHECK_STR(sb.data, "abcd-7-z");
    sb_free(&sb);
}

static void check_wrap(const char *in, int width, const char *want, int line)
{
    sb_t out = {0};
    tui_wrap(in, width, &out);
    check_str(out.data, want, line);
    sb_free(&out);
}

static void test_wrap(void)
{
    check_wrap("uno dos tres", 7, "uno dos\ntres\n", __LINE__);
    check_wrap("uno dos tres", 8, "uno dos\ntres\n", __LINE__);
    check_wrap("abcdefgh ij", 3, "abc\ndef\ngh\nij\n", __LINE__);
    check_wrap("a\n\nb", 10, "a\n\nb\n", __LINE__);
    check_wrap("    ab cd", 7, "    ab\ncd\n", __LINE__);
    check_wrap("\tx", 10, "    x\n", __LINE__);
    check_wrap("漢字漢字", 5, "漢字\n漢字\n", __LINE__);
    check_wrap("漢", 1, "漢\n", __LINE__);
    check_wrap("", 10, "\n", __LINE__);
    /* A wrapped continuation must not look like a post header either. */
    check_wrap("abcdefg --- 99 x", 10, "abcdefg\n --- 99 x\n", __LINE__);
    check_wrap("abcdefghij--- 9", 10, "abcdefghij\n --- 9\n", __LINE__);
    /* Quotes and code keep their prefix on every line, unless it would take most of the width. */
    check_wrap("> uno dos tres", 9, "> uno dos\n> tres\n", __LINE__);
    check_wrap("> > uno dos\nx", 8, "> > uno\n> > dos\nx\n", __LINE__);
    check_wrap(">     ab cd", 12, ">     ab cd\n", __LINE__);
    check_wrap("    ab cdef", 8, "    ab\n    cdef\n", __LINE__);
    check_wrap("> > ab cd", 6, "> > ab\ncd\n", __LINE__);
    check_wrap("> abcdefgh--- 9 x", 10, "> abcdefgh\n>  --- 9 x\n", __LINE__);
}

static void check_fit(const char *in, int cols, int pad, const char *want, int line)
{
    sb_t out = {0};
    tui_fit(&out, in, cols, pad);
    check_str(out.data, want, line);
    sb_free(&out);
}

static void test_fit(void)
{
    check_fit("abcdef", 4, 0, "abcd", __LINE__);
    check_fit("ab", 4, 1, "ab  ", __LINE__);
    check_fit("ab", 4, 0, "ab", __LINE__);
    check_fit("a漢字", 4, 1, "a漢 ", __LINE__);
    check_fit("ñandú", 3, 0, "ñan", __LINE__);
    check_fit("a\u2764\uFE0F", 2, 1, "a ", __LINE__);
    check_fit("a\u2764\uFE0F", 4, 1, "a\u2764\uFE0F ", __LINE__);
    check_fit("a\x1b" "b\xc2\x9b" "c\xff" "d\n", 20, 0, "a?b?c?d?", __LINE__);
}

static void check_layout(int rows, int cols, int heading, Layout want, int line)
{
    Layout got = tui_layout(rows, cols, heading);
    check(got.framed == want.framed && got.banner == want.banner && got.heading == want.heading &&
              got.top == want.top && got.height == want.height && got.width == want.width,
          "tui_layout", line);
}

static void test_layout(void)
{
    check_layout(24, 80, 0, (Layout){1, 1, 0, 5, 17, 78}, __LINE__);
    check_layout(24, 80, 1, (Layout){1, 1, 1, 6, 16, 78}, __LINE__);
    check_layout(30, 100, 0, (Layout){1, 1, 0, 5, 23, 98}, __LINE__);
    check_layout(24, 60, 1, (Layout){1, 0, 1, 3, 19, 58}, __LINE__); /* too narrow for the banner */
    check_layout(12, 80, 1, (Layout){1, 0, 0, 2, 8, 78}, __LINE__);  /* too short for it */
    check_layout(9, 80, 1, (Layout){0, 0, 0, 2, 7, 80}, __LINE__);
    check_layout(24, 30, 0, (Layout){0, 0, 0, 2, 22, 30}, __LINE__);
    check_layout(1, 1, 0, (Layout){0, 0, 0, 2, 1, 1}, __LINE__);
    for (int rows = 3; rows < 70; rows++) {
        Layout l = tui_layout(rows, 80, 1);
        CHECK(l.height >= 1 && l.top + l.height - 1 < rows);
    }
}

/* A canvas row never goes past the terminal, whatever is put on it. */
static void test_canvas(void)
{
    Canvas c = {.rows = 2, .cols = 6};
    canvas_at(&c, 1, 3);
    canvas_put(&c, ST_TEXT, "a\xE6\xBC\xA2\xE5\xAD\x97", 10, 1); /* the second wide character does not fit */
    canvas_fill(&c, ST_TEXT, "=", 5);
    CHECK_STR(c.out.data, "\x1b[1;3H\x1b[0ma\xE6\xBC\xA2 \x1b[0m");
    sb_free(&c.out);
    canvas_at(&c, 3, 1); /* past the last row */
    canvas_put(&c, ST_SELECTED, "x", 5, 1);
    CHECK_STR(c.out.data, "\x1b[0;7m");
    sb_free(&c.out);
    canvas_at(&c, 1, 7); /* past the last column */
    canvas_put(&c, ST_TEXT, "x", 5, 1);
    CHECK_STR(c.out.data, "\x1b[0m");
    sb_free(&c.out);
}

/* Without colour every style is either plain or reverse video. */
static void test_styles(void)
{
    for (int style = 0; style < ST_COUNT; style++) {
        Canvas c = {.rows = 1, .cols = 1};
        canvas_put(&c, (Style)style, "", 0, 0);
        CHECK(strcmp(c.out.data, "\x1b[0m") == 0 || strcmp(c.out.data, "\x1b[0;7m") == 0);
        sb_free(&c.out);
    }
}

static void check_rule(int cols, const char *title, const char *info, const char *want, int line)
{
    Canvas c = {.rows = 1, .cols = cols};
    canvas_rule(&c, 1, "<", ">", title, info);
    sb_t plain = {0};
    sb_append(&plain, "");
    for (const char *p = c.out.data; *p; p++) {
        if (*p == '\x1b')
            p += strcspn(p, "HKm");
        else
            sb_appendn(&plain, p, 1);
    }
    check_str(plain.data, want, line);
    sb_free(&plain);
    sb_free(&c.out);
}

static void test_rule(void)
{
    check_rule(30, "Foros", "1/3", "<═[ Foros ]══════════[ 1/3 ]═>", __LINE__);
    check_rule(20, "Foros", "", "<═[ Foros ]════════>", __LINE__);
    check_rule(20, "Un título muy largo", "", "<═[ Un título mu ]═>", __LINE__);
    check_rule(20, "漢字漢字漢字漢字", "", "<═[ 漢字漢字漢字 ]═>", __LINE__);
    check_rule(20, "Foros", "página 1 de 2", "<═[ Foros ]════════>", __LINE__); /* no room for both */
}

/* The right end has a place of its own, however wide the terminal draws the title. */
static void test_rule_end(void)
{
    Canvas c = {.rows = 1, .cols = 30};
    canvas_rule(&c, 1, "<", ">", "Foros", "1/3");
    CHECK(strstr(c.out.data, "\x1b[1;22H\x1b[0m[ ") != NULL);
    sb_free(&c.out);
    canvas_rule(&c, 1, "<", ">", "Foros", "");
    CHECK(strstr(c.out.data, "\x1b[1;30H\x1b[0m>") != NULL);
    sb_free(&c.out);
}

static void test_compact_keys(void)
{
    sb_t out = {0};
    tui_fit_keys(&out, "[?]Ayuda [<>]Pág", 16);
    CHECK_STR(out.data, "[?]Ayuda [<>]Pág");
    sb_free(&out);
    tui_fit_keys(&out, "[?]Ayuda [<>]Pág", 15);
    CHECK_STR(out.data, "[?][<>]");
    sb_free(&out);
}

static void test_keys(void)
{
    static const struct {
        const char *in;
        int key;
        size_t used;
    } cases[] = {
        {"j", 'j', 1},           {"\r", '\r', 1},          {"\x1b", TUI_ESC, 1},
        {"\x1b[A", TUI_UP, 3},   {"\x1b[B", TUI_DOWN, 3},  {"\x1bOA", TUI_UP, 3},
        {"\x1bOB", TUI_DOWN, 3}, {"\x1b[5~", TUI_PGUP, 4}, {"\x1b[6~", TUI_PGDN, 4},
        {"\x1b[1;5C", TUI_NONE, 6}, {"\x1bq", TUI_ESC, 1}, {"\x1b[", TUI_NONE, 2},
        {"\xc3\xb1", 0xc3, 1},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        size_t used = 0;
        int key = tui_key(cases[i].in, strlen(cases[i].in), &used);
        check(key == cases[i].key && used == cases[i].used, "tui_key", 2000 + (int)i);
    }
}

static int mode_of(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? (int)(st.st_mode & 0777) : -1;
}

static void check_target(const char *url, TargetKind kind, long long id, int line)
{
    long long got = -1;
    check(tui_target(url, &got) == kind && got == id, url ? url : "(null)", line);
}

static void test_target(void)
{
    check_target("/threads/10", TARGET_THREAD, 10, __LINE__);
    check_target("/posts/1521", TARGET_POST, 1521, __LINE__);
    check_target("/conversations/3", TARGET_CHAT, 3, __LINE__);
    check_target("/chats/3", TARGET_CHAT, 3, __LINE__);
    check_target("/conversations/messages/61", TARGET_MESSAGE, 61, __LINE__);
    const char *const none[] = {NULL,          "",           "/x",           "/threads/",  "/threads/0",
                                "/threads/1x", "/threads/-1", "/posts/1/../2", "/credits",
                                "https://evil/threads/1", "/threads/99999999999999999999"};
    for (size_t i = 0; i < sizeof none / sizeof none[0]; i++)
        check_target(none[i], TARGET_NONE, 0, __LINE__);
}

static void write_text(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

#define SERVER CONFIG_DEFAULT_BASE_URL

/* Run by test_config, without SERMO_BASE_URL. */
static void test_config_token(void)
{
    char root[] = "/tmp/sermo-test-XXXXXX";
    char dir[600], path[700];
    Config c;
    CHECK(mkdtemp(root) != NULL);
    snprintf(dir, sizeof dir, "%s/sermo", root);
    snprintf(path, sizeof path, "%s/config", dir);
    setenv("XDG_CONFIG_HOME", root, 1);

    CHECK(config_clear_token(SERVER) == 1);
    CHECK(config_save_token("t1", SERVER) == 0);
    CHECK(mode_of(path) == 0600);
    CHECK(config_load(&c) == 0);
    CHECK_STR(c.token, "t1");
    CHECK_STR(config_credential(&c), "t1");
    CHECK(config_clear_token(SERVER) == 0);
    CHECK(access(path, F_OK) != 0);

    /* The token is used before the key, and neither saving nor clearing it touches the key. */
    CHECK(config_save_key("k1", SERVER) == 0);
    CHECK(config_load(&c) == 0);
    CHECK_STR(config_credential(&c), "k1");
    CHECK(config_save_token("t2", SERVER) == 0);
    CHECK(config_load(&c) == 0);
    CHECK_STR(c.api_key, "k1");
    CHECK_STR(config_credential(&c), "t2");
    CHECK(config_clear_token(SERVER) == 0);
    CHECK(config_load(&c) == 0);
    CHECK_STR(c.api_key, "k1");
    /* A new key replaces a device login. */
    CHECK(config_save_token("t3", SERVER) == 0);
    CHECK(config_save_key("k2", SERVER) == 0);
    CHECK(config_load(&c) == 0);
    CHECK_STR(c.token, "");
    CHECK_STR(c.api_key, "k2");

    unlink(path);
    rmdir(dir);
    rmdir(root);
}

static void test_config(void)
{
    char root[] = "/tmp/sermo-test-XXXXXX";
    char dir[600], path[700], nested[512];
    Config c;
    char *env = getenv("SERMO_BASE_URL");
    char *saved = env ? xstrdup(env) : NULL;

    CHECK(mkdtemp(root) != NULL);
    snprintf(nested, sizeof nested, "%s/xdg", root);
    snprintf(dir, sizeof dir, "%s/sermo", nested);
    snprintf(path, sizeof path, "%s/config", dir);
    setenv("XDG_CONFIG_HOME", nested, 1);
    unsetenv("SERMO_BASE_URL");

    CHECK_STR(config_path(), path);
    CHECK(config_load(&c) == 1);
    CHECK_STR(c.base_url, "https://fcuba.net");
    CHECK(config_clear_key(SERVER) == 1);

    CHECK(config_save_key("k1", SERVER) == 0);
    CHECK(mode_of(dir) == 0700);
    CHECK(mode_of(path) == 0600);
    CHECK(config_load(&c) == 0);
    CHECK_STR(c.api_key, "k1");

    write_text(path, "base_url=http://file.test\napi_key=old\n");
    CHECK(config_save_key("k2", "http://file.test/") == 0);
    CHECK(config_load(&c) == 0);
    CHECK_STR(c.api_key, "k2");
    CHECK_STR(c.base_url, "http://file.test");
    setenv("SERMO_BASE_URL", "http://env.test", 1);
    CHECK(config_load(&c) == 0);
    CHECK_STR(c.base_url, "http://env.test");
    CHECK_STR(c.api_key, ""); /* of another server */
    CHECK(config_clear_key("http://env.test") == 1);
    unsetenv("SERMO_BASE_URL");

    CHECK(config_clear_key("http://file.test") == 0);
    CHECK(config_load(&c) == 0);
    CHECK_STR(c.api_key, "");
    CHECK_STR(c.base_url, "http://file.test");
    CHECK(config_clear_key("http://file.test") == 1);

    unlink(path);
    CHECK(config_save_key("only", SERVER) == 0);
    CHECK(config_clear_key(SERVER) == 0);
    CHECK(access(path, F_OK) != 0);

    rmdir(dir);
    rmdir(nested);
    rmdir(root);
    test_config_token();
    if (saved)
        setenv("SERMO_BASE_URL", saved, 1);
    free(saved);
}

static void test_http_cookies(void)
{
    HttpRequest req = {.method = "GET", .path_or_url = "/test/cookies", .timeout_ms = 2000};
    HttpResponse r = {0};
    CHECK(http_request(&req, &r) == 0);
    CHECK_STR(r.cookies, "a=1; __Secure-d=4=");
    http_response_free(&r);

    req.path_or_url = "/test/json";
    CHECK(http_request(&req, &r) == 0);
    CHECK(r.cookies == NULL);
    http_response_free(&r);
}

static void test_http_login_headers(void)
{
    /* Line breaks would start another header. */
    static const char bad[] = "x\r\nX-Injected: 1";
    const HttpRequest broken[] = {
        {.method = "GET", .path_or_url = "/test/json", .cookie = bad},
        {.method = "GET", .path_or_url = "/test/json", .origin = bad},
        {.method = "GET", .path_or_url = "/test/json", .user_agent = bad},
    };
    for (size_t i = 0; i < sizeof broken / sizeof broken[0]; i++) {
        HttpResponse r = {0};
        CHECK(http_request(&broken[i], &r) < 0 && r.data == NULL);
    }
    /* A cookie or a password never travels unencrypted to another host. */
    const HttpRequest remote[] = {
        {.method = "GET", .path_or_url = "http://192.0.2.1/", .cookie = "a=1"},
        {.method = "POST", .path_or_url = "http://192.0.2.1/", .body = "{}", .secret = 1},
    };
    for (size_t i = 0; i < sizeof remote / sizeof remote[0]; i++) {
        HttpResponse r = {0};
        CHECK(http_request(&remote[i], &r) < 0);
        CHECK(strstr(http_last_error(), "sin cifrar") != NULL);
    }
    HttpResponse r = {0};
    HttpRequest post = {.method = "POST", .path_or_url = "/test/echo", .body = "x", .content_type = "t/x",
                        .user_agent = "sermo-cli/9 (a; b c)", .secret = 1};
    CHECK(http_request(&post, &r) == 0);
    CHECK_STR(r.data, "POST|t/x|None|sermo-cli/9 (a; b c)|application/json|x");
    http_response_free(&r);
}

static int get(const char *path, const char *bearer, HttpResponse *out)
{
    HttpRequest req = {.method = "GET", .path_or_url = path, .auth_bearer = bearer, .timeout_ms = 2000};
    return http_request(&req, out);
}

static void test_http_status(void)
{
    static const struct {
        const char *path;
        long status;
        const char *body;
    } cases[] = {
        {"/test/json", 200, "{\"ok\":true}"},
        {"/test/chunked", 200, "hello chunked world"},
        {"/test/eof", 200, "until close"},
        {"/test/401", 401, "{\"error\":{\"message\":\"no\"}}"},
        {"/test/404", 404, "{\"error\":{\"message\":\"nada\"}}"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        HttpResponse r = {0};
        check(get(cases[i].path, NULL, &r) == 0, cases[i].path, __LINE__);
        CHECK(r.status == cases[i].status);
        CHECK_STR(r.data, cases[i].body);
        http_response_free(&r);
    }
}

static void test_http_bodies(void)
{
    HttpResponse r = {0};
    CHECK(get("/test/big", NULL, &r) == 0);
    CHECK(r.len == 200000 && r.data && strspn(r.data, "x") == 200000);
    http_response_free(&r);

    HttpRequest post = {.method = "POST", .path_or_url = "/test/echo", .body = "{\"ñ\":1}",
                        .content_type = "application/json", .auth_bearer = "tok"};
    CHECK(http_request(&post, &r) == 0);
    CHECK_STR(r.data, "POST|application/json|Bearer tok|sermo/0.1|application/json|{\"ñ\":1}");
    http_response_free(&r);
}

static void test_http_errors(void)
{
    static const char *const broken[] = {"/test/short", "/test/badchunk", "/test/slow", "/test/huge",
                                         "ftp://x/y", "http://127.0.0.1:1/"};
    for (size_t i = 0; i < sizeof broken / sizeof broken[0]; i++) {
        HttpResponse r = {0};
        check(get(broken[i], NULL, &r) < 0, broken[i], __LINE__);
        CHECK(http_last_error()[0] != '\0' && r.data == NULL);
    }
    HttpResponse r = {0};
    CHECK(get("/test/json", "bad\r\nX-Injected: 1", &r) < 0);
}

static void test_http_cleartext_key(void)
{
    static const char refusal[] = "No se envía la clave por http:// sin cifrar; usa https://";
    static const char *const remote[] = {"http://example.invalid/", "http://192.0.2.1/", "http://0.0.0.0:1/",
                                         "http://127.0.0.1.example.invalid/", "http://127.0.0.1@example.invalid/",
                                         "http://[2001:db8::1]/"};
    for (size_t i = 0; i < sizeof remote / sizeof remote[0]; i++) {
        HttpResponse r = {0};
        check(get(remote[i], "good-key", &r) < 0, remote[i], __LINE__);
        CHECK_STR(http_last_error(), refusal);
    }
    /* Loopback may carry the key: these reach the connection and fail there. */
    static const char *const local[] = {"http://127.0.0.1:1/", "http://127.9.8.7:1/", "http://LocalHost:1/",
                                        "http://[::1]:1/"};
    for (size_t i = 0; i < sizeof local / sizeof local[0]; i++) {
        HttpResponse r = {0};
        check(get(local[i], "good-key", &r) < 0, local[i], __LINE__);
        check(strstr(http_last_error(), "no se pudo conectar") != NULL, local[i], __LINE__);
    }
}

static void test_api(void)
{
    Config c = {.api_key = "good-key"};
    snprintf(c.base_url, sizeof c.base_url, "%s/", getenv("SERMO_BASE_URL"));
    Api *api = api_new(&c);
    char *body = NULL;
    CHECK(api_call(api, "GET", "/api/v1/me", NULL, &body) == 200);
    CHECK(body && strstr(body, "tester") != NULL);
    free(body);
    api_free(api);
}

static void test_write(void)
{
    CHECK(write_check("hola", 4, BODY_MAX) == NULL);
    CHECK(write_check(" \n\t", 3, BODY_MAX) != NULL);
    CHECK(write_check("a\0b", 3, BODY_MAX) != NULL);
    CHECK(write_check("a\xff", 2, BODY_MAX) != NULL);
    CHECK(write_check("\xc3\xb1\xc3\xb1", 4, 2) == NULL);
    CHECK(write_check("\xc3\xb1\xc3\xb1\xc3\xb1", 6, 2) != NULL);
    CHECK(write_check("\xf0\x9f\x8e\x89", 4, 1) != NULL); /* two UTF-16 units, as the server counts */

    char *json = write_json("t\"", 5, "a\\b\n\r\t\x01 \xc3\xb1");
    CHECK(strcmp(json, "{\"title\":\"t\\\"\",\"recipientIds\":[5],"
                       "\"body\":\"a\\\\b\\n\\r\\t\\u0001 \xc3\xb1\"}") == 0);
    free(json);

    const char *post = "{\"id\":9,\"author\":{\"kind\":\"member\",\"id\":3,\"username\":\"a \\\"b], c\"},"
                       "\"bodySource\":\" x[/quote] [QUOTE]y[/QUOTE] [Quote=z] \"}";
    Json *j = json_parse(post, strlen(post));
    sb_t out = {0};
    CHECK(write_quote(&out, j));
    CHECK(strcmp(out.data, "[QUOTE=\"a b c, post: 9, member: 3\"]x[ /quote] [QUOTE]y[/QUOTE] "
                           "[ Quote=z][/QUOTE]") == 0);
    sb_free(&out);
    json_free(j);

    post = "{\"id\":1,\"bodySource\":\"[QUOTE=]a[/QUOTE]\"}"; /* an opener as long as a closer */
    j = json_parse(post, strlen(post));
    CHECK(write_quote(&out, j));
    CHECK(strcmp(out.data, "[QUOTE=\"post: 1\"][QUOTE=]a[/QUOTE][/QUOTE]") == 0);
    sb_free(&out);
    json_free(j);
}

/* A small copy of how Sermo reads tags: literal tags swallow up to their closer, a head may swallow
 * what its option holds, and a closer drops whatever was opened after the tag it closes. */
static size_t sermo_head(const char *s, int *closing, char name[12])
{
    *closing = s[1] == '/';
    size_t p = 1 + (size_t)*closing, n = 0;
    while (n < 10 && isalpha((unsigned char)s[p + n])) {
        name[n] = (char)toupper((unsigned char)s[p + n]);
        n++;
    }
    name[n] = '\0';
    p += n;
    if (!n || (s[p] != ']' && (s[p] != '=' || *closing)))
        return 0;
    if (s[p] == ']')
        return p + 1;
    char mark = s[p + 1];
    if (mark == '"' || mark == '\'') {
        const char end[3] = {mark, ']', '\0'};
        const char *q = strstr(s + p + 2, end);
        return q && q < s + p + 2 + strcspn(s + p + 2, "\n") ? (size_t)(q - s) + 2 : 0;
    }
    size_t q = p + strcspn(s + p, "]\n");
    return s[q] == ']' ? q + 1 : 0;
}

/* Bytes taken by a literal tag's content and closer, or 0. */
static size_t sermo_literal(const char *s, const char *name)
{
    if (strcmp(name, "PLAIN") && strcmp(name, "CODE") && strcmp(name, "ICODE"))
        return 0;
    char closer[16];
    size_t n = (size_t)snprintf(closer, sizeof closer, "[/%s]", name);
    for (const char *p = s; *p; p++)
        if (strncasecmp(p, closer, n) == 0)
            return (size_t)(p - s) + n;
    return 0;
}

static void sermo_close(char stack[][12], int *depth, const char *name)
{
    for (int i = *depth - 1; i >= 0; i--) {
        if (strcmp(stack[i], name) == 0) {
            *depth = i;
            return;
        }
    }
}

/* Whether the first quote of text is closed by the closer at its very end, and not before. */
static int quote_holds(const char *text)
{
    char stack[64][12], name[12];
    int depth = 0, closing, rich = 0;
    size_t len = strlen(text);
    for (size_t i = 0; i < len;) {
        size_t n = text[i] == '[' ? sermo_head(text + i, &closing, name) : 0;
        if (!n) {
            i++;
            continue;
        }
        int plain = !closing && text[i + n - 2] != '=' && !memchr(text + i, '=', n);
        size_t literal = plain ? sermo_literal(text + i + n, name) : 0;
        rich |= !closing && !plain && strstr(name, "CODE") != NULL;
        if (closing) {
            sermo_close(stack, &depth, name);
            if (!depth)
                return i + n == len;
        } else if (!literal && depth < 64 && !(rich && depth && strcmp(name, "QUOTE") == 0)) {
            strcpy(stack[depth++], name);
        }
        i += n + literal;
    }
    return 0;
}

static char *quoted(const char *source)
{
    char *json = write_json(NULL, 0, source); /* {"body":"..."} */
    sb_t post = {0}, out = {0};
    sb_appendf(&post, "{\"id\":1,\"bodySource\":%.*s}", (int)strlen(json) - 9, json + 8);
    Json *j = parse(post.data);
    write_quote(&out, j);
    json_free(j);
    sb_free(&post);
    free(json);
    return out.data;
}

static void test_quote_breakout(void)
{
    static const char *const hostile[] = {
        "hola [PLAIN][QUOTE][/PLAIN][/QUOTE] TEXTO FUERA [QUOTE]x[PLAIN][/QUOTE][/PLAIN]",
        "[plain][quote][/Plain][/quote] fuera [quote]x[PLAIN][/quote]",
        "[CODE][QUOTE][/CODE][/QUOTE] fuera",
        "[ICODE][QUOTE=a][/ICODE][/QUOTE] fuera",
        "[PLAIN][/QUOTE] fuera",
        "[QUOTE][PLAIN][/QUOTE] fuera",
        "[QUOTE=\"x\"]a[QUOTE]b[/QUOTE][/QUOTE][/QUOTE] fuera",
        "[B][QUOTE][/B][/QUOTE] fuera",
        "[SPOILER][QUOTE][/SPOILER][/QUOTE] fuera",
        "[CODE=rich][QUOTE][/QUOTE] fuera[/CODE]",
        "[SPOILER=\"[QUOTE]\"]a[/QUOTE] fuera",
        "[SPOILER=[QUOTE]a[/QUOTE] fuera",
        "[QUOTE=\"a]a[/QUOTE] fuera",
        "[QUOTE='a]a[/QUOTE] fuera",
        "fuera [SPOILER=",
        "[SPOILER=abc",
    };
    for (size_t i = 0; i < sizeof hostile / sizeof hostile[0]; i++) {
        char *out = quoted(hostile[i]);
        check(quote_holds(out), hostile[i], __LINE__);
        free(out);
    }
    CHECK(!quote_holds("[QUOTE]a[/QUOTE]b[/QUOTE]")); /* the helper does see a break-out */
    static const char *const kept[] = {
        "[QUOTE=\"bob, post: 2\"][B]a[/B][/QUOTE] b [SPOILER]c[/SPOILER]",
        "[PLAIN]a[/PLAIN] [QUOTE]b[/QUOTE]",
    };
    for (size_t i = 0; i < sizeof kept / sizeof kept[0]; i++) {
        char *out = quoted(kept[i]);
        CHECK(strstr(out, kept[i]) != NULL && quote_holds(out));
        free(out);
    }
    /* A nested quote with ordinary formatting that also appeared earlier must be kept. */
    char *nested_ok = quoted("[B]hi[/B] [QUOTE=x][B]a[/B][/QUOTE]");
    CHECK(strstr(nested_ok, "[QUOTE=x][B]a[/B][/QUOTE]") != NULL);
    free(nested_ok);
    /* Text inside a closed code block is literal for Sermo: brackets there are not tags. */
    char *code_ok = quoted("[CODE]$_POST[email]; row[url][/CODE]");
    CHECK(strstr(code_ok, "$_POST[email]; row[url][/CODE]") != NULL);
    free(code_ok);
    /* An unclosed literal tag in the post must not swallow the closing tag of our quote. */
    static const char *const dangling[][2] = {{"texto [CODE]", "[ CODE]"}, {"texto [PLAIN]", "[ PLAIN]"},
                                              {"texto [CODE=rich]", "[ CODE=rich]"}, {"texto [icode]", "[ icode]"}};
    for (size_t i = 0; i < sizeof dangling / sizeof dangling[0]; i++) {
        char *out = quoted(dangling[i][0]);
        CHECK(strstr(out, dangling[i][1]) != NULL);
        free(out);
    }
    /* Matching tags must not depend on the locale (only runs where tr_TR.UTF-8 is installed). */
    if (setlocale(LC_CTYPE, "tr_TR.UTF-8")) {
        char *out = quoted("[plain][QUOTE][/PLAIN][/QUOTE] FUERA");
        setlocale(LC_CTYPE, "C"); /* the test helper, like Sermo, is locale-independent */
        check(quote_holds(out), "tr_TR.UTF-8", __LINE__);
        free(out);
    }
}

static int draft_refused(const char *path)
{
    sb_t out = {0};
    int rc = draft_read(path, &out, BODY_MAX);
    sb_free(&out);
    return rc != 0;
}

static void test_drafts(void)
{
    char dir[] = "/tmp/sermo-test-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    const char *old = getenv("TMPDIR");
    char *saved = old ? xstrdup(old) : NULL;
    setenv("TMPDIR", dir, 1);
    char *path = draft_create("hola");
    sb_t out = {0}, other = {0};
    CHECK(path && !strncmp(path, dir, strlen(dir)) && mode_of(path) == 0600);
    CHECK(draft_read(path, &out, BODY_MAX) == 0);
    CHECK_STR(out.data, "hola");
    sb_appendf(&other, "%s.other", path);

    CHECK(chmod(path, 0644) == 0);
    CHECK(draft_refused(path)); /* replaced by a file others can read */
    CHECK(chmod(path, 0600) == 0);
    CHECK(link(path, other.data) == 0);
    CHECK(draft_refused(path)); /* a hard link to some other file */
    CHECK(unlink(other.data) == 0 && rename(path, other.data) == 0);
    CHECK(symlink(other.data, path) == 0);
    CHECK(draft_refused(path));
    CHECK(unlink(path) == 0 && mkdir(path, 0700) == 0);
    CHECK(draft_refused(path));
    CHECK(rmdir(path) == 0 && mkfifo(path, 0600) == 0);
    CHECK(draft_refused(path)); /* and does not block */
    if (geteuid() != 0)
        CHECK(draft_refused("/etc/hostname")); /* another user's */
    unlink(path);
    unlink(other.data);
    free(path);

    CHECK(chmod(dir, 0777) == 0); /* anyone could swap files here */
    path = draft_create("x");
    CHECK(path && !strncmp(path, "/tmp/sermo-", 11));
    unlink(path);
    free(path);
    CHECK(chmod(dir, 01777) == 0);
    path = draft_create("x");
    CHECK(path && !strncmp(path, dir, strlen(dir)));
    unlink(path);
    free(path);

    rmdir(dir);
    if (saved)
        setenv("TMPDIR", saved, 1);
    else
        unsetenv("TMPDIR");
    free(saved);
    sb_free(&out);
    sb_free(&other);
}

static void test_thread_places(void)
{
    Json *j = parse("{\"lastPost\":{\"position\":9223372036854775807}}");
    CHECK(api_thread_places(j) == LLONG_MAX);
    json_free(j);
    j = parse("{\"replyCount\":4}");
    CHECK(api_thread_places(j) == 5);
    json_free(j);
}

static void test_invalid_utf8(void)
{
    static const struct {
        const char *in;
        const char *want;
    } cases[] = {
        {"a\x9b" "31mb", "a?31mb"},                    /* lone C1 byte */
        {"a\xc0\x9b" "b", "a??b"},                     /* overlong */
        {"a\xe0\x82\x9b" "b", "a???b"},                /* overlong */
        {"a\xe2\x82", "a??"},                          /* truncated */
        {"\xc3" "b", "?b"},                            /* missing continuation */
        {"a\xed\xa0\x80" "b", "a???b"},                /* surrogate */
        {"a\xf4\x90\x80\x80" "b", "a????b"},           /* above U+10FFFF */
        {"\xc3\xb1 \xe2\x82\xac \xf0\x9f\x98\x80", "\xc3\xb1 \xe2\x82\xac \xf0\x9f\x98\x80"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        char *line = str_oneline(cases[i].in);
        char *text = html_to_text(cases[i].in);
        check_str(line, cases[i].want, 3000 + (int)i);
        check_str(text, cases[i].want, 3100 + (int)i);
        free(line);
        free(text);
    }
    char *text = html_to_text("<a href=\"/\x9b\">\xc0\x9b</a>&#xD800;&#x110000;");
    CHECK_STR(text, "?? (/?)\xef\xbf\xbd\xef\xbf\xbd");
    free(text);
    char date[17];
    format_date("2026-01-02T03:\x9b" "4", date);
    CHECK_STR(date, "");
    format_date("2026-01-02T03:\x1b" "4", date);
    CHECK_STR(date, "");
}

/* Characters that turn the direction of a text or show nothing go; the joiners of emoji stay. */
static void test_hidden_characters(void)
{
    static const char *const dropped[] = {
        "\xe2\x80\x8b", "\xe2\x80\x8e", "\xe2\x80\x8f", "\xe2\x80\xaa", "\xe2\x80\xae", "\xe2\x81\xa0",
        "\xe2\x81\xa4", "\xe2\x81\xa6", "\xe2\x81\xa9", "\xef\xbb\xbf",
    };
    /* U+200A, U+200C, U+200D, U+2010, U+202F, U+2065, U+206A, and a family of emoji */
    static const char *const kept[] = {
        "\xe2\x80\x8a", "\xe2\x80\x8c", "\xe2\x80\x8d", "\xe2\x80\x90", "\xe2\x80\xaf", "\xe2\x81\xa5",
        "\xe2\x81\xaa", "\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa7",
    };
    for (size_t i = 0; i < sizeof dropped / sizeof dropped[0] + sizeof kept / sizeof kept[0]; i++) {
        int gone = i < sizeof dropped / sizeof dropped[0];
        const char *c = gone ? dropped[i] : kept[i - sizeof dropped / sizeof dropped[0]];
        char in[64], want[64];
        snprintf(in, sizeof in, "a%sb", c);
        snprintf(want, sizeof want, "a%sb", gone ? "" : c);
        char *line = str_oneline(in);
        char *text = html_to_text(in);
        check_str(line, want, 5000 + (int)i);
        check_str(text, want, 5100 + (int)i);
        free(line);
        free(text);
    }
    char *text = html_to_text("a&#x202E;b&#8203;c&#x200D;d<img alt=\"e&#x2066;f\">");
    CHECK_STR(text, "abc\xe2\x80\x8d" "d[imagen: ef]");
    free(text);
}

typedef struct {
    struct sockaddr_storage addr;
    socklen_t len;
} Target;

static int held[256]; /* sockets open until the end of the race tests */
static int held_count;

static int hold(int fd)
{
    if (fd >= 0 && held_count < (int)(sizeof held / sizeof held[0]))
        held[held_count++] = fd;
    return fd;
}

static long long clock_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* A socket on a free port of the loopback, whose address goes to t. */
static int bound(int family, Target *t)
{
    struct sockaddr_in v4 = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    struct sockaddr_in6 v6 = {.sin6_family = AF_INET6, .sin6_addr = in6addr_loopback};
    *t = (Target){.len = family == AF_INET ? sizeof v4 : sizeof v6};
    memcpy(&t->addr, family == AF_INET ? (void *)&v4 : (void *)&v6, t->len);
    int fd = socket(family, SOCK_STREAM, 0);
    if (fd < 0 || bind(fd, (struct sockaddr *)&t->addr, t->len) != 0)
        return -1;
    return getsockname(fd, (struct sockaddr *)&t->addr, &t->len) == 0 ? fd : -1;
}

static int make_live(int family, Target *t)
{
    int fd = hold(bound(family, t));
    return fd >= 0 && listen(fd, 8) == 0;
}

static int make_refused(Target *t)
{
    return close(bound(AF_INET, t)) == 0;
}

static int silent(const Target *t)
{
    struct pollfd p = {.fd = hold(socket(t->addr.ss_family, SOCK_STREAM, 0)), .events = POLLOUT};
    fcntl(p.fd, F_SETFL, O_NONBLOCK);
    return connect(p.fd, (const struct sockaddr *)&t->addr, t->len) != 0 && errno == EINPROGRESS &&
           poll(&p, 1, 100) == 0;
}

/* An address nobody answers at. NetBSD and OpenBSD say nothing for a port that is taken but does not listen, and Linux
 * for a listener whose queue is full. */
static int make_dead(int family, Target *t)
{
    int server = hold(bound(family, t));
    if (server < 0 || silent(t))
        return server >= 0;
    listen(server, 0);
    for (int i = 0; i < 8; i++)
        if (silent(t))
            return 1;
    return 0;
}

/* Connects to the targets in this order; *took is in milliseconds and *port the one reached, or 0. */
static int race(const Target *const *to, int n, int timeout_ms, long long *took, int *port)
{
    struct addrinfo list[8] = {{0}};
    for (int i = 0; i < n; i++) {
        list[i].ai_family = to[i]->addr.ss_family;
        list[i].ai_socktype = SOCK_STREAM;
        list[i].ai_addr = (struct sockaddr *)&to[i]->addr;
        list[i].ai_addrlen = to[i]->len;
        list[i].ai_next = i + 1 < n ? &list[i + 1] : NULL;
    }
    long long start = clock_ms();
    int fd = http_connect(list, timeout_ms);
    int error = errno;
    *took = clock_ms() - start;
    struct sockaddr_in peer = {0}; /* the port of an IPv6 address is in the same place */
    socklen_t len = sizeof peer;
    if (fd >= 0)
        getpeername(fd, (struct sockaddr *)&peer, &len);
    *port = peer.sin_port;
    if (fd >= 0)
        close(fd);
    return fd >= 0 ? 0 : error;
}

static int port_of(const Target *t)
{
    return ((const struct sockaddr_in *)&t->addr)->sin_port;
}

static void test_race_refused(void)
{
    Target live, refused;
    CHECK(make_live(AF_INET, &live) && make_refused(&refused));
    long long took;
    int port;
    CHECK(race((const Target *[]){&refused, &live}, 2, 5000, &took, &port) == 0);
    CHECK(took < 200 && port == port_of(&live)); /* a refusal does not wait for the turn of the next one */
    CHECK(race((const Target *[]){&refused}, 1, 5000, &took, &port) == ECONNREFUSED);
    const Target *last[8] = {&refused, &refused, &refused, &refused, &refused, &refused, &refused, &live};
    CHECK(race(last, 8, 5000, &took, &port) == 0 && port == port_of(&live));
}

static void test_race_silent(void)
{
    Target live, dead, refused;
    CHECK(make_live(AF_INET, &live) && make_dead(AF_INET, &dead) && make_refused(&refused));
    long long took;
    int port;
    CHECK(race((const Target *[]){&dead, &live}, 2, 5000, &took, &port) == 0);
    CHECK(took < 1000 && port == port_of(&live));
    CHECK(race((const Target *[]){&dead}, 1, 400, &took, &port) == ETIMEDOUT);
    CHECK(took >= 350 && took < 1500);
    CHECK(race((const Target *[]){&dead, &refused}, 2, 400, &took, &port) == ETIMEDOUT); /* one could still answer */
}

static void test_race_two_families(void)
{
    Target live4, live6, dead[2];
    if (!make_live(AF_INET6, &live6)) {
        puts("no IPv6 loopback: its connection test is skipped");
        return;
    }
    CHECK(make_live(AF_INET, &live4) && make_dead(AF_INET6, &dead[0]) && make_dead(AF_INET6, &dead[1]));
    long long took;
    int port;
    CHECK(race((const Target *[]){&live6}, 1, 5000, &took, &port) == 0 && port == port_of(&live6));
    const Target *list[] = {&dead[0], &dead[1], &live4};
    CHECK(race(list, 3, 5000, &took, &port) == 0 && port == port_of(&live4));
    CHECK(took >= 200 && took < 450); /* IPv4 is the second try, not the third */
    CHECK(race(list, 3, 5000, &took, &port) == 0 && port == port_of(&live4));
    CHECK(took < 200); /* and then the first */
}

/* FreeBSD answers every connection to itself, if only to reset it, unless net.inet.tcp.blackhole is set. */
static int always_answers(void)
{
#ifdef __FreeBSD__
    Target t;
    return !make_dead(AF_INET, &t);
#else
    return 0;
#endif
}

static void test_connect_race(void)
{
    test_race_refused();
    if (always_answers()) {
        puts("no silent address on this system: those connection tests are skipped");
    } else {
        test_race_silent();
        test_race_two_families();
    }
    while (held_count > 0)
        close(held[--held_count]);
}

static void test_http_targets(void)
{
    static const char *const bad[] = {"/test/a b", "/test/json\r\nX-Injected: 1"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        HttpResponse r = {0};
        check(get(bad[i], "good-key", &r) < 0, bad[i], __LINE__);
    }
    /* A base_url without a scheme must never be glued to the default host. */
    Config c = {.api_key = "good-key", .base_url = "key.invalid"};
    Api *api = api_new(&c);
    char *body = NULL;
    CHECK(api_call(api, "GET", "/api/v1/me", NULL, &body) < 0);
    CHECK(strstr(http_last_error(), "URL no admitida") != NULL);
    CHECK(strstr(http_last_error(), "good-key") == NULL);
    free(body);
    api_free(api);
}

static void test_attach_names(void)
{
    static const struct {
        const char *in, *want;
    } cases[] = {
        {"foto.jpg", "foto.jpg"},     {"../evil", "evil"},         {"a/b", "b"},
        {"..\\..\\.oculto", "oculto"}, {"x\x1b\ny.txt", "x  y.txt"}, {NULL, "adjunto-7"},
        {"", "adjunto-7"},            {"..", "adjunto-7"},         {"a/", "adjunto-7"},
        {" . .bashrc ", "bashrc"},    {"mal\xc3.txt", "mal?.txt"},  {"-rf", "rf"},
        {"--x.sh", "x.sh"},           {"- .-a", "a"},              {"---", "adjunto-7"},
        {"a-b.txt", "a-b.txt"},       {"\xe2\x80\xae\xef\xbb\xbf", "adjunto-7"},
        {"\xe2\x80\x8b-rf", "rf"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        char *name = attach_name(cases[i].in, 7);
        check_str(name, cases[i].want, 4000 + (int)i);
        free(name);
    }
    /* 120 bytes at most, cut between characters, with the extension kept. */
    char *in = repeated("a", "\xc3\xb1", 100, ".jpeg");
    char *want = repeated("a", "\xc3\xb1", 57, ".jpeg");
    char *got = attach_name(in, 7);
    CHECK_STR(got, want);
    CHECK(strlen(got) == 120);
    free(in);
    free(want);
    free(got);
    in = repeated("", "\xc3\xb1", 100, "");
    got = attach_name(in, 7);
    CHECK(strlen(got) == 120);
    free(in);
    free(got);
    in = repeated("a.", "x", 300, ""); /* too long to be an extension */
    got = attach_name(in, 7);
    CHECK(strlen(got) == 120 && got[0] == 'a');
    free(in);
    free(got);
}

static void test_attach_sizes(void)
{
    static const struct {
        long long bytes;
        const char *want;
    } cases[] = {
        {0, "0 B"},           {1023, "1023 B"},    {1024, "1 KB"},           {188393, "184 KB"},
        {1048575, "1 MB"},    {1048576, "1 MB"},   {9437191, "9 MB"},        {5368709120, "5120 MB"},
        {LLONG_MAX, "8796093022208 MB"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        char out[32];
        attach_size(cases[i].bytes, out, sizeof out);
        check_str(out, cases[i].want, 4100 + (int)i);
    }
}

static void test_attach_parse(void)
{
    Json *j = parse("{\"attachments\":[{\"fileId\":5,\"byteSize\":2,\"contentType\":\"video/quicktime\","
                    "\"filename\":\"v.exe\"},{\"id\":6,\"contentType\":\"text/plain\"},{\"fileId\":\"x\"}]}");
    Attachment *files;
    size_t n = attach_list(j, &files);
    CHECK(n == 2);
    CHECK(files[0].id == 5 && files[0].size == 2);
    CHECK_STR(files[0].ext, "mov");
    CHECK(files[1].id == 6 && files[1].ext == NULL);
    CHECK_STR(files[1].name, "adjunto-6");
    attach_list_free(files, n);
    json_free(j);
}

static int sunk(const char *path, long long size, int fd, HttpResponse *r)
{
    HttpRequest req = {.method = "GET", .path_or_url = path, .timeout_ms = 1000, .sink = fd, .has_sink = 1,
                       .sink_size = size};
    return http_request(&req, r);
}

static void test_http_sink(void)
{
    static const char *const broken[] = {"/test/cut", "/test/longer", "/test/sunk-chunked", "/test/nolength",
                                         "/test/stall"};
    HttpResponse r = {0};
    FILE *f = tmpfile();
    CHECK(f && sunk("/test/binary", 76800, fileno(f), &r) == 0);
    CHECK(r.status == 200 && r.len == 76800);
    http_response_free(&r);
    static unsigned char got[80000];
    CHECK(f && fseek(f, 0, SEEK_SET) == 0 && fread(got, 1, sizeof got, f) == 76800);
    CHECK(got[0] == 0 && got[255] == 255 && got[76799] == 255);
    /* Longer in all than the timeout, but never that long without a byte. */
    CHECK(sunk("/test/drip", 6, fileno(f), &r) == 0 && r.len == 6);
    http_response_free(&r);
    for (size_t i = 0; i < sizeof broken / sizeof broken[0]; i++) {
        long long size = strcmp(broken[i], "/test/stall") == 0 ? 8 : 7;
        check(sunk(broken[i], size, fileno(f), &r) == -1, broken[i], __LINE__);
        CHECK(http_last_error()[0] != '\0' && r.data == NULL);
    }
    CHECK(sunk("/test/401", 7, fileno(f), &r) == 0 && r.status == 401);
    CHECK_STR(r.data, "{\"error\":{\"message\":\"no\"}}");
    http_response_free(&r);
    fclose(f);
    FILE *empty = tmpfile(); /* another length than expected: nothing is written */
    static const long long other[] = {0, 76799, 76801};
    for (size_t i = 0; i < sizeof other / sizeof other[0]; i++) {
        CHECK(empty && sunk("/test/binary", other[i], fileno(empty), &r) == -1);
        CHECK_STR(http_last_error(), "el archivo no mide lo anunciado");
    }
    CHECK(empty && fseek(empty, 0, SEEK_END) == 0 && ftell(empty) == 0);
    fclose(empty);
    int full = open("/dev/full", O_WRONLY); /* Linux only */
    if (full >= 0) {
        CHECK(sunk("/test/binary", 76800, full, &r) == -2);
        CHECK(strstr(http_last_error(), "No se pudo escribir") != NULL);
        close(full);
    }
}

int main(void)
{
    setlocale(LC_CTYPE, "C.UTF-8");
    test_json_values();
    test_json_strings();
    test_json_invalid();
    test_html();
    test_util();
    test_html_limits();
    test_body_headers();
    test_wrap();
    test_fit();
    test_layout();
    test_canvas();
    test_styles();
    test_rule();
    test_rule_end();
    test_compact_keys();
    test_keys();
    test_target();
    test_invalid_utf8();
    test_write();
    test_quote_breakout();
    test_drafts();
    test_thread_places();
    test_attach_names();
    test_attach_sizes();
    test_attach_parse();
    test_hidden_characters();
    test_connect_race();
    test_config();
    CHECK(http_global_init() == 0);
    if (getenv("SERMO_BASE_URL")) {
        test_http_status();
        test_http_bodies();
        test_http_errors();
        test_api();
        test_http_targets();
        test_http_cleartext_key();
        test_http_cookies();
        test_http_login_headers();
        test_http_sink();
    } else {
        check(0, "SERMO_BASE_URL not set; run through make test", __LINE__);
    }
    http_global_free();
    printf("unit tests: %d failure(s)\n", failures);
    return failures != 0;
}
