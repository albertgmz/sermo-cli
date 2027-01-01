#include <limits.h>
#include <locale.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#include "mbedtls/platform_util.h"

#include "api.h"
#include "attach.h"
#include "config.h"
#include "html.h"
#include "http.h"
#include "json.h"
#include "login.h"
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
    const char *out;   /* --out of attachment */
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
    if (config_credential(&x->config)[0])
        return 1;
    fputs("Se necesita iniciar sesión. Ejecuta: sermo login\n", stderr);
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

/* One line of standard input, asked for on a terminal, where a hidden one is not echoed. NULL when there is
 * none or it does not fit. */
static char *read_line(const char *label, int hide, char *buf, int size)
{
    struct sigaction old[QUIT_SIGNALS];
    int tty = isatty(STDIN_FILENO);
    int silenced = tty && hide && tcgetattr(STDIN_FILENO, &echo_state) == 0;
    if (silenced) {
        struct termios silent = echo_state;
        silent.c_lflag &= ~(tcflag_t)ECHO;
        guard_echo(old);
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &silent);
    }
    if (tty)
        fputs(label, stderr);
    char *line = fgets(buf, size, stdin);
    if (silenced) {
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &echo_state);
        unguard_echo(old);
        fputs("\n", stderr);
    }
    if (!line || (!strchr(line, '\n') && !feof(stdin)))
        return NULL;
    line[strcspn(line, "\r\n")] = '\0';
    return line;
}

static int ask_key(Config *c, char **user, sb_t *error)
{
    char buf[1024];
    char *key = read_line("Clave API: ", 1, buf, sizeof buf);
    return login_key(c, key ? trim(key) : "", user, error);
}

static int ask_password(Config *c, char **user, sb_t *error)
{
    char name[256], password[513];
    char *who = read_line("Usuario o correo: ", 0, name, sizeof name);
    who = who ? trim(who) : NULL;
    const char *secret = who && *who ? read_line("Contraseña: ", 1, password, sizeof password) : NULL;
    int rc = -1;
    if (secret && *secret)
        rc = login_password(c, who, secret, user, error);
    else
        sb_append(error, "Usuario o contraseña vacíos o demasiado largos");
    mbedtls_platform_zeroize(password, sizeof password);
    return rc;
}

static void show_web_code(const char *url, const char *direct, const char *code)
{
    printf("Abre en el navegador: %s\no abre %s y escribe el código %s\n"
           "Esperando aprobación (Ctrl+C para salir)...\n",
           direct, url, code);
    fflush(stdout);
}

static int cmd_login(Ctx *x)
{
    const char *way = x->arg ? x->arg : "";
    char *user = NULL;
    sb_t error = {0};
    int rc;
    setvbuf(stdin, NULL, _IONBF, 0); /* no copy of what is typed stays in a stdio buffer */
    if (strcmp(way, "--web") == 0)
        rc = login_web(&x->config, show_web_code, &user, &error);
    else if (strcmp(way, "--key") == 0)
        rc = ask_key(&x->config, &user, &error);
    else
        rc = ask_password(&x->config, &user, &error);
    if (rc == 0)
        printf("Sesión iniciada como %s\n", user);
    else
        fprintf(stderr, "%s\n", error.data);
    free(user);
    sb_free(&error);
    return rc != 0;
}

static int cmd_logout(Ctx *x)
{
    const char *said = "Sesión cerrada";
    int device = x->config.token[0] != '\0';
    if (device && login_end(&x->config) != 0)
        said = "Sesión cerrada aquí, pero no se pudo avisar al foro: puede seguir abierta allí";
    if ((device ? config_clear_token(x->config.base_url) : config_clear_key(x->config.base_url)) < 0) {
        fputs("No se pudo borrar la sesión\n", stderr);
        return 1;
    }
    printf("%s%s\n", said, device && x->config.api_key[0] ? ". La clave API guardada se mantiene" : "");
    return 0;
}

static int cmd_whoami(Ctx *x)
{
    if (!need_key(x))
        return 1;
    sb_t error = {0};
    char *user = login_user(x->api, &error);
    if (user)
        puts(user);
    else
        fprintf(stderr, "%s\n", error.data);
    int rc = !user;
    free(user);
    sb_free(&error);
    return rc;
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

static void put_attachments(const Json *m)
{
    Attachment *files;
    size_t n = attach_list(m, &files);
    for (size_t i = 0; i < n; i++) {
        sb_t label = {0};
        attach_label(&files[i], &label);
        printf("Adjunto %lld: %s\n", files[i].id, label.data);
        sb_free(&label);
    }
    attach_list_free(files, n);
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
    put_attachments(m);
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

/* Attachments ------------------------------------------------------------- */

static int cmd_attachment(Ctx *x)
{
    sb_t error = {0};
    Attachment f = {0};
    char *path = NULL;
    if (attach_fetch(x->api, x->id, &f, &error) == 0)
        path = attach_save(x->api, &f, x->out, NULL, &error);
    if (path)
        puts(path);
    else
        fprintf(stderr, "%s\n", error.data);
    int rc = !path;
    free(path);
    attach_clear(&f);
    sb_free(&error);
    return rc;
}

static int report_open(AttachResult result, const Attachment *f, const char *path, const sb_t *error)
{
    switch (result) {
    case ATTACH_OPENED:
        printf("Abierto: %s\n", f->name);
        return 0;
    case ATTACH_SAVED:
        printf("Guardado en %s\n", path);
        return 0;
    case ATTACH_NOT_OPENED:
        fprintf(stderr, "No se pudo abrir; guardado en %s\n", path);
        return 1;
    default:
        fprintf(stderr, "%s\n", error->data);
        return 1;
    }
}

static int cmd_open_attachment(Ctx *x)
{
    sb_t error = {0};
    Attachment f = {0};
    char *path = NULL;
    AttachResult result = ATTACH_FAILED;
    if (attach_fetch(x->api, x->id, &f, &error) == 0)
        result = attach_open(x->api, &f, NULL, &path, &error);
    int rc = report_open(result, &f, path, &error);
    free(path);
    attach_clear(&f);
    sb_free(&error);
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

typedef enum { ARG_NONE, ARG_WAY, ARG_ID, ARG_TEXT, ARG_ID_OUT, ARG_ID_TITLE, ARG_TEXT_TITLE } ArgKind;

typedef struct {
    const char *name;
    int (*run)(Ctx *);
    ArgKind arg;
    int paged;
} Command;

static const Command commands[] = {
    {"login", cmd_login, ARG_WAY, 0},    {"logout", cmd_logout, ARG_NONE, 0},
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
    {"attachment", cmd_attachment, ARG_ID_OUT, 0},
    {"open-attachment", cmd_open_attachment, ARG_ID, 0},
};

static int usage(void)
{
    fputs("Uso: sermo [login [--web | --key] | logout | whoami | forums | threads <nodeId> | thread <threadId> |\n"
          "            search <texto> | alerts | chats | chat <conversationId> | tui]\n"
          "     threads, thread y chat admiten --page N y --limit N (1-100)\n"
          "     sermo new-thread <nodeId> <título> | reply <threadId> | edit <postId> |\n"
          "           send <conversationId> | edit-message <messageId> |\n"
          "           new-chat <usuario> <título>   (el texto, por la entrada)\n"
          "     sermo delete-post <postId> | delete-thread <threadId> | delete-message <messageId>\n"
          "     sermo attachment <fileId> [--out PATH] | open-attachment <fileId>\n",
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

/* The optional argument of login. */
static int parse_way(Ctx *x, char **argv)
{
    if (*argv && (strcmp(*argv, "--web") == 0 || strcmp(*argv, "--key") == 0))
        x->arg = *argv++;
    return !*argv;
}

/* The optional --out PATH of attachment. */
static int parse_out(Ctx *x, char **argv)
{
    if (argv[0] && strcmp(argv[0], "--out") == 0 && argv[1] && argv[1][0]) {
        x->out = argv[1];
        argv += 2;
    }
    return !*argv;
}

/* The first argument: an id or a text. */
static int parse_first(Ctx *x, ArgKind kind, const char *arg)
{
    x->arg = arg;
    int is_id = kind == ARG_ID || kind == ARG_ID_OUT || kind == ARG_ID_TITLE;
    return arg && (!is_id || parse_number(arg, LLONG_MAX, &x->id));
}

static int parse_args(Ctx *x, const Command *cmd, char **argv)
{
    if (cmd->arg == ARG_WAY)
        return parse_way(x, argv);
    if (cmd->arg != ARG_NONE && !parse_first(x, cmd->arg, *argv++))
        return 0;
    if (cmd->arg == ARG_ID_OUT)
        return parse_out(x, argv);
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
