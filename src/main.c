#include <limits.h>
#include <locale.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#include "api.h"
#include "config.h"
#include "html.h"
#include "http.h"
#include "json.h"
#include "tui.h"
#include "util.h"
#include "write.h"

#define EXIT_USAGE 2
#define LIST_LIMIT 20

typedef struct {
    Config config;
    Api *api;
    const char *arg;
    const char *title; /* second argument of new-thread and new-chat */
    long long id;
    long long page;
    long long limit;
} Ctx;

/* API --------------------------------------------------------------------- */

/* GET returning parsed JSON; NULL after printing why. */
static Json *fetch(const Ctx *x, const char *path)
{
    sb_t error = {0};
    Json *j = api_get_json(x->api, path, &error);
    if (!j)
        fprintf(stderr, "%s\n", error.data);
    sb_free(&error);
    return j;
}

/* A list response must carry the array; anything else means the API changed. */
static const Json *list_of(const Json *j, const char *name)
{
    const Json *list = json_get(j, name);
    if (json_type(list) == JSON_ARRAY)
        return list;
    fputs("Respuesta inesperada del servidor\n", stderr);
    return NULL;
}

static int need_key(const Ctx *x)
{
    if (x->config.api_key[0])
        return 1;
    fputs("Se necesita una clave API. Ejecuta: sermo login\n", stderr);
    return 0;
}

/* Output ------------------------------------------------------------------ */

/* Server text on one line, followed by sep. */
static void put_text(const Json *j, char sep)
{
    char *text = str_oneline(json_str(j));
    printf("%s%c", text, sep);
    free(text);
}

static void put_number(const Json *j, char sep)
{
    printf("%lld%c", json_int(j), sep);
}

static void put_flag(const Json *j, char sep)
{
    printf("%d%c", json_bool(j), sep);
}

static void put_date(const Json *j, char sep)
{
    char date[17];
    format_date(json_str(j), date);
    printf("%s%c", date, sep);
}

static void put_author(const Json *author, char sep)
{
    char *name = str_oneline(api_author(author));
    printf("%s%c", name, sep);
    free(name);
}

/* Commands ---------------------------------------------------------------- */

/* Username of the key's owner (malloc'd), or NULL after printing why. */
static char *current_user(const Ctx *x)
{
    Json *j = fetch(x, "/api/v1/me");
    if (!j)
        return NULL;
    const char *name = json_str(json_get(json_get(j, "user"), "username"));
    char *user = name ? str_oneline(name) : NULL;
    if (!user)
        fputs("Clave API inválida o revocada. Ejecuta: sermo login\n", stderr);
    json_free(j);
    return user;
}

static const int quit_signals[] = {SIGINT, SIGTERM, SIGHUP, SIGQUIT};
#define QUIT_SIGNALS (sizeof quit_signals / sizeof quit_signals[0])
static struct termios echo_state;

static void restore_echo_and_die(int number)
{
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &echo_state);
    signal(number, SIG_DFL);
    raise(number);
}

/* Catches the quit signals that are not ignored; old receives the previous actions. */
static void guard_echo(struct sigaction old[])
{
    struct sigaction guard = {.sa_handler = restore_echo_and_die};
    sigemptyset(&guard.sa_mask);
    for (size_t i = 0; i < QUIT_SIGNALS; i++) {
        sigaction(quit_signals[i], NULL, &old[i]);
        if (old[i].sa_handler != SIG_IGN)
            sigaction(quit_signals[i], &guard, NULL);
    }
}

static void unguard_echo(const struct sigaction old[])
{
    for (size_t i = 0; i < QUIT_SIGNALS; i++)
        sigaction(quit_signals[i], &old[i], NULL);
}

/* Reads one line without echoing it when stdin is a terminal. */
static char *read_secret(char *buf, int size)
{
    struct sigaction old[QUIT_SIGNALS];
    int tty = isatty(STDIN_FILENO) && tcgetattr(STDIN_FILENO, &echo_state) == 0;
    if (tty) {
        struct termios silent = echo_state;
        silent.c_lflag &= ~(tcflag_t)ECHO;
        guard_echo(old);
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &silent);
        fputs("Clave API: ", stderr);
    }
    char *line = fgets(buf, size, stdin);
    if (tty) {
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &echo_state);
        unguard_echo(old);
        fputs("\n", stderr);
    }
    return line ? trim(line) : NULL;
}

static int valid_key(const char *key)
{
    size_t n = strlen(key);
    if (!n || n >= sizeof(((Config *)0)->api_key))
        return 0;
    for (size_t i = 0; i < n; i++)
        if (key[i] <= ' ' || key[i] > '~')
            return 0;
    return 1;
}

static int cmd_login(Ctx *x)
{
    char buf[1024];
    const char *key = read_secret(buf, sizeof buf);
    if (!key || !valid_key(key)) {
        fputs("Clave API vacía o no válida\n", stderr);
        return 1;
    }
    strcpy(x->config.api_key, key);
    api_free(x->api);
    x->api = api_new(&x->config);
    char *user = current_user(x);
    if (!user)
        return 1;
    int rc = config_save_key(key);
    if (rc == 0)
        printf("Sesión iniciada como %s\n", user);
    else
        fputs("No se pudo guardar la clave\n", stderr);
    free(user);
    return rc != 0;
}

static int cmd_logout(Ctx *x)
{
    (void)x;
    if (config_clear_key() < 0) {
        fputs("No se pudo borrar la clave\n", stderr);
        return 1;
    }
    puts("Sesión cerrada");
    return 0;
}

static int cmd_whoami(Ctx *x)
{
    if (!need_key(x))
        return 1;
    char *user = current_user(x);
    if (!user)
        return 1;
    puts(user);
    free(user);
    return 0;
}

/* Fetches path and prints one row per element of "items". */
static int print_list(const Ctx *x, const char *path, void (*row)(const Json *))
{
    Json *j = fetch(x, path);
    if (!j)
        return 1;
    const Json *items = list_of(j, "items");
    for (size_t i = 0; i < json_len(items); i++)
        row(json_at(items, i));
    int rc = items ? 0 : 1;
    json_free(j);
    return rc;
}

static void node_row(const Json *n)
{
    put_number(json_get(n, "id"), '\t');
    put_text(json_get(n, "type"), '\t');
    put_number(json_get(n, "depth"), '\t');
    put_text(json_get(n, "title"), '\t');
    put_number(json_get(n, "threadCount"), '\n');
}

static void thread_row(const Json *t)
{
    put_number(json_get(t, "id"), '\t');
    put_number(json_get(t, "replyCount"), '\t');
    put_flag(json_get(t, "isSticky"), '\t');
    put_text(json_get(t, "title"), '\t');
    put_author(json_get(t, "author"), '\t');
    char date[17];
    format_date(api_thread_date(t), date);
    printf("%s\n", date);
}

static void search_row(const Json *hit)
{
    const Json *thread = json_get(hit, "thread");
    const Json *post = json_get(hit, "post");
    put_number(json_get(thread, "id"), '\t');
    put_number(json_get(post, "id"), '\t');
    put_text(json_get(thread, "title"), '\t');
    put_text(json_get(post, "excerpt"), '\n');
}

static void alert_row(const Json *n)
{
    put_number(json_get(n, "id"), '\t');
    put_flag(json_get(n, "read"), '\t');
    put_text(json_get(n, "type"), '\t');
    put_text(json_get(n, "contentTitle"), '\t');
    put_text(json_get(n, "url"), '\n');
}

static void chat_row(const Json *c)
{
    put_number(json_get(c, "id"), '\t');
    put_flag(json_get(c, "isUnread"), '\t');
    put_text(json_get(c, "title"), '\t');
    put_text(api_chat_excerpt(c), '\n');
}

static int cmd_forums(Ctx *x)
{
    return print_list(x, "/api/v1/nodes", node_row);
}

static int cmd_threads(Ctx *x)
{
    char path[160];
    snprintf(path, sizeof path, "/api/v1/nodes/%lld/threads?page=%lld&limit=%lld", x->id, x->page, x->limit);
    Json *j = fetch(x, path);
    if (!j)
        return 1;
    const Json *items = list_of(j, "items");
    const Json *sticky = json_get(j, "sticky");
    for (size_t i = 0; items && i < json_len(sticky); i++)
        thread_row(json_at(sticky, i));
    for (size_t i = 0; i < json_len(items); i++)
        thread_row(json_at(items, i));
    int rc = items ? 0 : 1;
    json_free(j);
    return rc;
}

static int cmd_search(Ctx *x)
{
    char *query = urlencode(x->arg);
    sb_t path = {0};
    sb_appendf(&path, "/api/v1/search?q=%s&limit=%d", query, LIST_LIMIT);
    int rc = print_list(x, path.data, search_row);
    sb_free(&path);
    free(query);
    return rc;
}

static int cmd_alerts(Ctx *x)
{
    return need_key(x) ? print_list(x, "/api/v1/notifications?limit=20", alert_row) : 1;
}

static int cmd_chats(Ctx *x)
{
    return need_key(x) ? print_list(x, "/api/v1/conversations?limit=20", chat_row) : 1;
}

static void put_message(const Json *m, int with_position)
{
    fputs("--- ", stdout);
    put_number(json_get(m, "id"), ' ');
    if (with_position) {
        putchar('#');
        put_number(json_get(m, "position"), ' ');
    }
    put_author(json_get(m, "author"), ' ');
    put_date(json_get(m, "createdAt"), '\n');
    char *text = html_to_text(json_str(json_get(m, "bodyHtml")));
    sb_t body = {0};
    sb_append_body(&body, text);
    puts(body.data);
    sb_free(&body);
    free(text);
}

/* Prints "#id title (página N de pages)" and the messages of one page. */
static int print_page(const Ctx *x, const Json *title, long long total, const Json *list, int with_position)
{
    const Json *items = list_of(list, "items");
    if (!items || !json_str(title)) {
        if (items)
            fputs("Respuesta inesperada del servidor\n", stderr);
        return 1;
    }
    long long pages = api_pages(list, total, x->limit);
    printf("#%lld ", x->id);
    put_text(title, ' ');
    printf("(página %lld de %lld)\n", x->page, pages);
    for (size_t i = 0; i < json_len(items); i++)
        put_message(json_at(items, i), with_position);
    return 0;
}

static int cmd_thread(Ctx *x)
{
    char path[160];
    snprintf(path, sizeof path, "/api/v1/threads/%lld", x->id);
    Json *info = fetch(x, path);
    if (!info)
        return 1;
    snprintf(path, sizeof path, "/api/v1/threads/%lld/posts?page=%lld&limit=%lld", x->id, x->page, x->limit);
    Json *posts = fetch(x, path);
    const Json *thread = json_get(info, "thread");
    long long total = api_thread_places(thread);
    int rc = posts ? print_page(x, json_get(thread, "title"), total, posts, 1) : 1;
    json_free(posts);
    json_free(info);
    return rc;
}

static int cmd_chat(Ctx *x)
{
    if (!need_key(x))
        return 1;
    char path[160];
    snprintf(path, sizeof path, "/api/v1/conversations/%lld", x->id);
    Json *info = fetch(x, path);
    if (!info)
        return 1;
    snprintf(path, sizeof path, "/api/v1/conversations/%lld/messages?order=oldest&page=%lld&limit=%lld", x->id,
             x->page, x->limit);
    Json *messages = fetch(x, path);
    long long total = json_int(json_get(info, "messageCount"));
    int rc = messages ? print_page(x, json_get(info, "title"), total, messages, 0) : 1;
    json_free(messages);
    json_free(info);
    return rc;
}

/* Writing ----------------------------------------------------------------- */

/* Standard input without trailing whitespace, checked; 0 after printing why not. */
static int read_body(sb_t *body)
{
    char block[4096];
    size_t n;
    sb_append(body, "");
    /* No text within the limit takes more than four bytes per unit: stop reading well past that. */
    while (body->len <= 8 * BODY_MAX && (n = fread(block, 1, sizeof block, stdin)) > 0)
        sb_appendn(body, block, n);
    while (body->len && body->data[body->len - 1] && strchr(" \t\r\n", body->data[body->len - 1]))
        body->data[--body->len] = '\0';
    const char *why = ferror(stdin) ? "No se pudo leer el texto" : write_check(body->data, body->len, BODY_MAX);
    if (why)
        fprintf(stderr, "%s\n", why);
    return !why;
}

/* Performs one write and prints its id, plus its web address when url_base is given. */
static int submit(const Ctx *x, const char *method, const char *path, const char *json, const char *id_from,
                  const char *url_base)
{
    sb_t error = {0};
    long long id = write_send(x->api, method, path, json, id_from, &error);
    if (!id) {
        fprintf(stderr, "%s\n", error.data);
    } else {
        printf("%lld", id_from ? id : x->id);
        if (url_base) {
            int n = (int)strlen(url_base);
            while (n && url_base[n - 1] == '/')
                n--;
            printf("\t%.*s/threads/%lld", n, url_base, id_from ? id : x->id);
        }
        putchar('\n');
    }
    sb_free(&error);
    return !id;
}

/* Sends the text on standard input to path (a format taking the id argument). */
static int send_text(const Ctx *x, const char *method, const char *format, const char *id_from)
{
    if (!need_key(x))
        return 1;
    char path[160];
    snprintf(path, sizeof path, format, x->id);
    sb_t body = {0};
    int rc = 1;
    if (read_body(&body)) {
        char *json = write_json(NULL, 0, body.data);
        rc = submit(x, method, path, json, id_from, NULL);
        free(json);
    }
    sb_free(&body);
    return rc;
}

static int cmd_reply(Ctx *x)
{
    return send_text(x, "POST", "/api/v1/threads/%lld/posts", "");
}

static int cmd_edit(Ctx *x)
{
    return send_text(x, "PATCH", "/api/v1/posts/%lld", NULL);
}

static int cmd_send(Ctx *x)
{
    return send_text(x, "POST", "/api/v1/conversations/%lld/messages", "");
}

static int cmd_edit_message(Ctx *x)
{
    return send_text(x, "PATCH", "/api/v1/conversation-messages/%lld", NULL);
}

static int valid_title(const char *title)
{
    const char *why = write_check(title, strlen(title), TITLE_MAX);
    if (why)
        fprintf(stderr, "Título: %s\n", why);
    return !why;
}

static int cmd_new_thread(Ctx *x)
{
    if (!need_key(x) || !valid_title(x->title))
        return 1;
    char path[160];
    snprintf(path, sizeof path, "/api/v1/nodes/%lld/threads", x->id);
    sb_t body = {0};
    int rc = 1;
    if (read_body(&body)) {
        char *json = write_json(x->title, 0, body.data);
        rc = submit(x, "POST", path, json, "thread", x->config.base_url);
        free(json);
    }
    sb_free(&body);
    return rc;
}

static int cmd_new_chat(Ctx *x)
{
    if (!need_key(x) || !valid_title(x->title))
        return 1;
    sb_t body = {0}, error = {0};
    int rc = 1;
    if (read_body(&body)) {
        long long user = write_find_user(x->api, x->arg, &error);
        if (user) {
            char *json = write_json(x->title, user, body.data);
            rc = submit(x, "POST", "/api/v1/conversations", json, "conversation", NULL);
            free(json);
        } else {
            fprintf(stderr, "%s\n", error.data);
        }
    }
    sb_free(&error);
    sb_free(&body);
    return rc;
}

static int delete_item(const Ctx *x, const char *format, const char *url_base)
{
    if (!need_key(x))
        return 1;
    char path[160];
    snprintf(path, sizeof path, format, x->id);
    return submit(x, "DELETE", path, NULL, NULL, url_base);
}

static int cmd_delete_post(Ctx *x)
{
    return delete_item(x, "/api/v1/posts/%lld", NULL);
}

static int cmd_delete_thread(Ctx *x)
{
    return delete_item(x, "/api/v1/threads/%lld", x->config.base_url);
}

static int cmd_delete_message(Ctx *x)
{
    return delete_item(x, "/api/v1/conversation-messages/%lld", NULL);
}

static int cmd_tui(Ctx *x)
{
    return tui_run(&x->config);
}

/* Arguments --------------------------------------------------------------- */

typedef enum { ARG_NONE, ARG_ID, ARG_TEXT, ARG_ID_TITLE, ARG_TEXT_TITLE } ArgKind;

typedef struct {
    const char *name;
    int (*run)(Ctx *);
    ArgKind arg;
    int paged;
} Command;

static const Command commands[] = {
    {"login", cmd_login, ARG_NONE, 0},    {"logout", cmd_logout, ARG_NONE, 0},
    {"whoami", cmd_whoami, ARG_NONE, 0},  {"forums", cmd_forums, ARG_NONE, 0},
    {"threads", cmd_threads, ARG_ID, 1},  {"thread", cmd_thread, ARG_ID, 1},
    {"search", cmd_search, ARG_TEXT, 0},  {"alerts", cmd_alerts, ARG_NONE, 0},
    {"chats", cmd_chats, ARG_NONE, 0},    {"chat", cmd_chat, ARG_ID, 1},
    {"tui", cmd_tui, ARG_NONE, 0},        {"reply", cmd_reply, ARG_ID, 0},
    {"edit", cmd_edit, ARG_ID, 0},        {"send", cmd_send, ARG_ID, 0},
    {"edit-message", cmd_edit_message, ARG_ID, 0},
    {"new-thread", cmd_new_thread, ARG_ID_TITLE, 0},
    {"new-chat", cmd_new_chat, ARG_TEXT_TITLE, 0},
    {"delete-post", cmd_delete_post, ARG_ID, 0},
    {"delete-thread", cmd_delete_thread, ARG_ID, 0},
    {"delete-message", cmd_delete_message, ARG_ID, 0},
};

static int usage(void)
{
    fputs("Uso: sermo [login | logout | whoami | forums | threads <nodeId> | thread <threadId> |\n"
          "            search <texto> | alerts | chats | chat <conversationId> | tui]\n"
          "     threads, thread y chat admiten --page N y --limit N (1-100)\n"
          "     sermo new-thread <nodeId> <título> | reply <threadId> | edit <postId> |\n"
          "           send <conversationId> | edit-message <messageId> |\n"
          "           new-chat <usuario> <título>   (el texto, por la entrada)\n"
          "     sermo delete-post <postId> | delete-thread <threadId> | delete-message <messageId>\n",
          stderr);
    return EXIT_USAGE;
}

/* Whole string as a number in [1, max]. */
static int parse_number(const char *s, long long max, long long *out)
{
    if (!s || *s < '0' || *s > '9')
        return 0;
    char *end;
    *out = strtoll(s, &end, 10);
    return !*end && *out >= 1 && *out <= max;
}

static int parse_options(Ctx *x, char **argv)
{
    for (; argv[0]; argv += 2) {
        int ok = 0;
        if (strcmp(argv[0], "--page") == 0)
            ok = parse_number(argv[1], INT_MAX, &x->page);
        else if (strcmp(argv[0], "--limit") == 0)
            ok = parse_number(argv[1], 100, &x->limit);
        if (!ok)
            return 0;
    }
    return 1;
}

static int parse_args(Ctx *x, const Command *cmd, char **argv)
{
    if (cmd->arg != ARG_NONE) {
        x->arg = *argv;
        int is_id = cmd->arg == ARG_ID || cmd->arg == ARG_ID_TITLE;
        if (!x->arg || (is_id && !parse_number(x->arg, LLONG_MAX, &x->id)))
            return 0;
        argv++;
    }
    if (cmd->arg >= ARG_ID_TITLE && !(x->title = *argv++))
        return 0;
    return cmd->paged ? parse_options(x, argv) : !*argv;
}

static const Command *find_command(const char *name)
{
    for (size_t i = 0; i < sizeof commands / sizeof commands[0]; i++)
        if (strcmp(commands[i].name, name) == 0)
            return &commands[i];
    return NULL;
}

static int run(const Command *cmd, Ctx *x)
{
    if (config_load(&x->config) < 0) {
        fputs("No se pudo leer la configuración\n", stderr);
        return 1;
    }
    if (http_global_init() != 0) {
        fprintf(stderr, "%s\n", http_last_error());
        http_global_free();
        return 1;
    }
    x->api = api_new(&x->config);
    int rc = cmd->run(x);
    api_free(x->api);
    http_global_free();
    return rc;
}

int main(int argc, char **argv)
{
    static char *no_args[] = {NULL};
    setlocale(LC_CTYPE, "");
    if (MB_CUR_MAX == 1)
        setlocale(LC_CTYPE, "C.UTF-8"); /* the server always sends UTF-8 */
    const Command *cmd = find_command(argc > 1 ? argv[1] : "tui");
    Ctx x = {.page = 1, .limit = LIST_LIMIT};
    if (!cmd || !parse_args(&x, cmd, argc > 2 ? argv + 2 : no_args))
        return usage();
    return run(cmd, &x);
}
