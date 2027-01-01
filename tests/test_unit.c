/* Unit tests. The HTTP cases need FCUBA_BASE_URL pointing at tests/mock_server.py. */
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "api.h"
#include "config.h"
#include "html.h"
#include "http.h"
#include "json.h"
#include "tui.h"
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
    check_fit("a\x1b" "b\xc2\x9b" "c\xff" "d\n", 20, 0, "a?b?c?d?", __LINE__);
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

static void test_config(void)
{
    char root[] = "/tmp/fcuba-test-XXXXXX";
    char dir[600], path[700], nested[512];
    Config c;
    char *env = getenv("FCUBA_BASE_URL");
    char *saved = env ? xstrdup(env) : NULL;

    CHECK(mkdtemp(root) != NULL);
    snprintf(nested, sizeof nested, "%s/xdg", root);
    snprintf(dir, sizeof dir, "%s/fcuba_minimal", nested);
    snprintf(path, sizeof path, "%s/config", dir);
    setenv("XDG_CONFIG_HOME", nested, 1);
    unsetenv("FCUBA_BASE_URL");

    CHECK_STR(config_path(), path);
    CHECK(config_load(&c) == 1);
    CHECK_STR(c.base_url, "https://fcuba.net");
    CHECK(config_clear_key() == 1);

    CHECK(config_save_key("k1") == 0);
    CHECK(mode_of(dir) == 0700);
    CHECK(mode_of(path) == 0600);
    CHECK(config_load(&c) == 0);
    CHECK_STR(c.api_key, "k1");

    write_text(path, "base_url=http://file.test\napi_key=old\n");
    CHECK(config_save_key("k2") == 0);
    CHECK(config_load(&c) == 0);
    CHECK_STR(c.api_key, "k2");
    CHECK_STR(c.base_url, "http://file.test");
    setenv("FCUBA_BASE_URL", "http://env.test", 1);
    CHECK(config_load(&c) == 0);
    CHECK_STR(c.base_url, "http://env.test");
    unsetenv("FCUBA_BASE_URL");

    CHECK(config_clear_key() == 0);
    CHECK(config_load(&c) == 0);
    CHECK_STR(c.api_key, "");
    CHECK_STR(c.base_url, "http://file.test");
    CHECK(config_clear_key() == 1);

    unlink(path);
    CHECK(config_save_key("only") == 0);
    CHECK(config_clear_key() == 0);
    CHECK(access(path, F_OK) != 0);

    rmdir(dir);
    rmdir(nested);
    rmdir(root);
    if (saved)
        setenv("FCUBA_BASE_URL", saved, 1);
    free(saved);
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
    CHECK_STR(r.data, "POST|application/json|Bearer tok|fcuba_minimal/0.1|application/json|{\"ñ\":1}");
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
    snprintf(c.base_url, sizeof c.base_url, "%s/", getenv("FCUBA_BASE_URL"));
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
    CHECK(strcmp(out.data, "[QUOTE=\"a b c, post: 9, member: 3\"]x[PLAIN][/quote][/PLAIN] [QUOTE]y[/QUOTE] "
                           "[PLAIN][Quote=z][/PLAIN][/QUOTE]") == 0);
    sb_free(&out);
    json_free(j);

    post = "{\"id\":1,\"bodySource\":\"[QUOTE=]a[/QUOTE]\"}"; /* an opener as long as a closer */
    j = json_parse(post, strlen(post));
    CHECK(write_quote(&out, j));
    CHECK(strcmp(out.data, "[QUOTE=\"post: 1\"][QUOTE=]a[/QUOTE][/QUOTE]") == 0);
    sb_free(&out);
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

static void test_connect_share(void)
{
    CHECK(http_connect_share(20000, 1) == 20000);
    CHECK(http_connect_share(20000, 4) == 5000);
    CHECK(http_connect_share(6000, 10) == 2000);
    CHECK(http_connect_share(500, 3) == 500);
    CHECK(http_connect_share(-5, 2) <= 0);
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
    test_keys();
    test_target();
    test_invalid_utf8();
    test_write();
    test_connect_share();
    test_config();
    CHECK(http_global_init() == 0);
    if (getenv("FCUBA_BASE_URL")) {
        test_http_status();
        test_http_bodies();
        test_http_errors();
        test_api();
        test_http_targets();
        test_http_cleartext_key();
    } else {
        check(0, "FCUBA_BASE_URL not set; run through make test", __LINE__);
    }
    http_global_free();
    printf("unit tests: %d failure(s)\n", failures);
    return failures != 0;
}
