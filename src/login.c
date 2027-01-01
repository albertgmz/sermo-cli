/* Signing in. A password opens a session like a browser's only to approve a device code of our own; the
 * session is closed at once and just the device token is kept. */
#include "login.h"

#include <ctype.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#include "mbedtls/platform_util.h"

#include "http.h"
#include "write.h"

#define CLIENT_ID "sermo-cli"
#define GRANT_TYPE "urn:ietf:params:oauth:grant-type:device_code"
#define CODE_EXPIRED "El código ha caducado. Vuelve a ejecutar: sermo login --web"

typedef struct {
    int status; /* <0 on transport error */
    Json *json; /* NULL when the body is not JSON */
    char *cookies;
} Reply;

typedef enum { TOKEN_OK, TOKEN_PENDING, TOKEN_SLOW, TOKEN_UNREACHABLE, TOKEN_FAILED } TokenState;

/* Sends req, whose path_or_url is a path, to the configured forum. */
static Reply ask(const Config *c, HttpRequest req)
{
    const char *base = c->base_url;
    const char *host = strstr(base, "://");
    size_t origin_len = host ? (size_t)(host + 3 - base) + strcspn(host + 3, "/?") : 0;
    size_t base_len = strlen(base);
    while (base_len && base[base_len - 1] == '/')
        base_len--;
    sb_t url = {0}, origin = {0};
    sb_appendf(&url, "%.*s%s", (int)base_len, base, req.path_or_url);
    sb_appendn(&origin, base, origin_len);
    req.path_or_url = url.data;
    req.origin = origin.data;
    if (req.body)
        req.content_type = "application/json";
    HttpResponse res;
    int rc = http_request(&req, &res);
    Reply r = {.status = rc == 0 ? (int)res.status : -1, .cookies = res.cookies};
    if (res.data)
        r.json = json_parse(res.data, res.len);
    res.cookies = NULL;
    http_response_free(&res);
    sb_free(&url);
    sb_free(&origin);
    return r;
}

static void reply_free(Reply *r)
{
    json_free(r->json);
    free(r->cookies);
}

/* How the server's device login page will name this client. */
static const char *user_agent(void)
{
    static char text[256];
    struct utsname u = {0};
    uname(&u);
    snprintf(text, sizeof text, "sermo-cli/" SERMO_VERSION " (%.64s/%.64s; %.64s)", u.sysname, u.machine, u.nodename);
    char *system = strchr(text, '(');
    for (char *p = system; p && *p && *p != '/'; p++)
        *p = (char)tolower((unsigned char)*p);
    for (char *p = text; *p; p++)
        if (*p < ' ' || *p > '~')
            *p = '?';
    return text;
}

/* Errors ------------------------------------------------------------------ */

static const char *known_refusal(int status, const char *code)
{
    static const struct {
        const char *code, *message;
    } known[] = {
        {"INVALID_USERNAME_OR_PASSWORD", NULL},
        {"INVALID_EMAIL_OR_PASSWORD", NULL},
        {"INVALID_USERNAME", NULL},
        {"USERNAME_TOO_SHORT", NULL},
        {"USERNAME_TOO_LONG", NULL},
        {"INVALID_EMAIL", NULL},
        {"ACCOUNT_BANNED", "Esta cuenta está bloqueada."},
        {"EMAIL_NOT_VERIFIED", "Falta confirmar el correo de la cuenta. Revisa tu buzón."},
        {"PASSWORD_REMOVED", "Esta cuenta ya no tiene contraseña. Usa: sermo login --web"},
    };
    if (status == 429)
        return "Demasiados intentos. Espera un poco y vuelve a probar.";
    if (strncmp(code, "TURNSTILE_", 10) == 0)
        return "El foro pide una comprobación que necesita el navegador. Usa: sermo login --web";
    for (size_t i = 0; i < sizeof known / sizeof known[0]; i++)
        if (strcmp(code, known[i].code) == 0)
            return known[i].message ? known[i].message : "Usuario o contraseña incorrectos";
    return NULL;
}

/* Appends why a request of the sign-in did not get what it asked for. */
static void refused(const Reply *r, sb_t *error)
{
    if (r->status < 0) {
        sb_appendf(error, "Error de conexión: %s", http_last_error());
        return;
    }
    const char *code = json_str(json_get(r->json, "code"));
    const char *known = known_refusal(r->status, code ? code : "");
    if (known) {
        sb_append(error, known);
        return;
    }
    const char *said = json_str(json_get(r->json, "message"));
    if (!said)
        said = json_str(json_get(r->json, "error_description"));
    char *message = str_oneline(said);
    sb_appendf(error, "Error del servidor (%d)%s%s", r->status, message[0] ? ": " : "", message);
    free(message);
}

/* 0 when the reply is a 200; frees it. */
static int accepted(Reply r, sb_t *error)
{
    int rc = r.status == 200 ? 0 : -1;
    if (rc != 0)
        refused(&r, error);
    reply_free(&r);
    return rc;
}

/* Steps ------------------------------------------------------------------- */

/* The cookies of a new session in *cookie (malloc'd). */
static int sign_in(const Config *c, const char *who, const char *password, char **cookie, sb_t *error)
{
    int email = strchr(who, '@') != NULL;
    /* Room for the worst escaping from the start: growing would leave copies of the password behind. */
    sb_t body = {.cap = 80 + 6 * (strlen(who) + strlen(password))};
    body.data = xmalloc(body.cap);
    sb_append(&body, email ? "{\"email\":" : "{\"username\":");
    write_string(&body, who);
    sb_append(&body, ",\"password\":");
    write_string(&body, password);
    sb_append(&body, ",\"rememberMe\":false}");
    Reply r = ask(c, (HttpRequest){.method = "POST",
                                   .path_or_url = email ? "/api/auth/sign-in/email" : "/api/auth/sign-in/username",
                                   .body = body.data,
                                   .secret = 1});
    mbedtls_platform_zeroize(body.data, body.cap);
    sb_free(&body);
    int rc = r.status == 200 && r.cookies ? 0 : -1;
    if (rc == 0) {
        *cookie = r.cookies;
        r.cookies = NULL;
    } else {
        refused(&r, error);
    }
    reply_free(&r);
    return rc;
}

/* A device code of our own (to be freed), or NULL. */
static Json *ask_code(const Config *c, sb_t *error)
{
    Reply r = ask(c, (HttpRequest){.method = "POST",
                                   .path_or_url = "/api/auth/device/code",
                                   .body = "{\"client_id\":\"" CLIENT_ID "\"}",
                                   .user_agent = user_agent(),
                                   .secret = 1});
    Json *grant = NULL;
    if (r.status != 200) {
        refused(&r, error);
    } else if (!json_str(json_get(r.json, "device_code")) || !json_str(json_get(r.json, "user_code")) ||
               !json_str(json_get(r.json, "verification_uri"))) {
        sb_append(error, "Respuesta no válida del servidor");
    } else {
        grant = r.json;
        r.json = NULL;
    }
    reply_free(&r);
    return grant;
}

/* Approves the code with our session; the server wants it looked at first. */
static int approve(const Config *c, const char *cookie, const char *user_code, sb_t *error)
{
    char *query = urlencode(user_code);
    sb_t path = {0}, body = {0};
    sb_appendf(&path, "/api/auth/device?user_code=%s", query);
    int rc = accepted(ask(c, (HttpRequest){.method = "GET", .path_or_url = path.data, .cookie = cookie}), error);
    if (rc == 0) {
        sb_append(&body, "{\"userCode\":");
        write_string(&body, user_code);
        sb_append(&body, "}");
        rc = accepted(ask(c, (HttpRequest){.method = "POST",
                                           .path_or_url = "/api/auth/device/approve",
                                           .body = body.data,
                                           .cookie = cookie}),
                      error);
    }
    sb_free(&body);
    sb_free(&path);
    free(query);
    return rc;
}

/* A key or token that can go in a header and fits in the file. */
static int fits_credential(const char *text)
{
    size_t n = strlen(text);
    if (!n || n >= sizeof(((Config *)0)->token))
        return 0;
    for (size_t i = 0; i < n; i++)
        if (text[i] <= ' ' || text[i] > '~')
            return 0;
    return 1;
}

static TokenState token_state(const Reply *r)
{
    const char *why = json_str(json_get(r->json, "error"));
    if (why && strcmp(why, "authorization_pending") == 0)
        return TOKEN_PENDING;
    if (r->status == 429 || (why && strcmp(why, "slow_down") == 0))
        return TOKEN_SLOW;
    return r->status < 0 || r->status >= 500 ? TOKEN_UNREACHABLE : TOKEN_FAILED;
}

static void token_refused(const Reply *r, sb_t *error)
{
    const char *why = json_str(json_get(r->json, "error"));
    if (why && strcmp(why, "access_denied") == 0)
        sb_append(error, "Se ha denegado el acceso");
    else if (why && (strcmp(why, "expired_token") == 0 || strcmp(why, "invalid_grant") == 0))
        sb_append(error, CODE_EXPIRED);
    else
        refused(r, error);
}

/* Asks once for the token of the code; on TOKEN_OK it is in token, otherwise error says why not. */
static TokenState ask_token(const Config *c, const Json *grant, char *token, sb_t *error)
{
    sb_t body = {0};
    sb_append(&body, "{\"grant_type\":\"" GRANT_TYPE "\",\"client_id\":\"" CLIENT_ID "\",\"device_code\":");
    write_string(&body, json_str(json_get(grant, "device_code")));
    sb_append(&body, "}");
    Reply r = ask(c, (HttpRequest){.method = "POST",
                                   .path_or_url = "/api/auth/device/token",
                                   .body = body.data,
                                   .user_agent = user_agent(),
                                   .secret = 1});
    sb_free(&body);
    const char *got = json_str(json_get(r.json, "access_token"));
    TokenState state = TOKEN_OK;
    if (r.status == 200 && got && fits_credential(got)) {
        strcpy(token, got);
    } else {
        state = token_state(&r);
        token_refused(&r, error);
    }
    reply_free(&r);
    return state;
}

/* Ctrl+C, SIGTERM and SIGHUP wait until sigprocmask puts old back, so that no login is left half done. */
static void hold_signals(sigset_t *old)
{
    sigset_t held;
    sigemptyset(&held);
    sigaddset(&held, SIGINT);
    sigaddset(&held, SIGTERM);
    sigaddset(&held, SIGHUP);
    sigprocmask(SIG_BLOCK, &held, old);
}

/* A number of the server kept within 1..most. */
static long long within(long long value, long long missing, long long most)
{
    if (value < 1)
        return missing;
    return value < most ? value : most;
}

/* On 0 the signals are left held, with the previous mask in old. */
static int wait_for_token(const Config *c, const Json *grant, char *token, sigset_t *old, sb_t *error)
{
    long long wait = within(json_int(json_get(grant, "interval")), 5, 60);
    time_t deadline = time(NULL) + (time_t)within(json_int(json_get(grant, "expires_in")), 1800, 1800);
    while (time(NULL) < deadline) {
        sleep((unsigned)wait);
        sb_free(error); /* the previous "not yet" */
        hold_signals(old);
        TokenState state = ask_token(c, grant, token, error);
        if (state == TOKEN_OK)
            return 0;
        sigprocmask(SIG_SETMASK, old, NULL);
        if (state == TOKEN_FAILED)
            return -1;
        if (state == TOKEN_SLOW)
            wait = within(wait + 5, 5, 60);
    }
    sb_free(error);
    sb_append(error, CODE_EXPIRED);
    return -1;
}

/* A device token for the session of cookie. */
static int own_token(const Config *c, const char *cookie, char *token, sb_t *error)
{
    Json *grant = ask_code(c, error);
    if (!grant)
        return -1;
    int rc = approve(c, cookie, json_str(json_get(grant, "user_code")), error);
    if (rc == 0)
        rc = ask_token(c, grant, token, error) == TOKEN_OK ? 0 : -1;
    json_free(grant);
    return rc;
}

/* Ways in ----------------------------------------------------------------- */

char *login_user(Api *a, sb_t *error)
{
    Json *j = api_get_json(a, "/api/v1/me", error);
    if (!j)
        return NULL;
    const char *name = json_str(json_get(json_get(j, "user"), "username"));
    char *user = name ? str_oneline(name) : NULL;
    if (!user)
        sb_append(error, "Clave API inválida o revocada. Ejecuta: sermo login");
    json_free(j);
    return user;
}

int login_end(const Config *c)
{
    Reply r = ask(c, (HttpRequest){.method = "POST",
                                   .path_or_url = "/api/v1/me/device-login/sign-out",
                                   .body = "{}",
                                   .auth_bearer = c->token});
    /* A refused token is one that is already over. */
    int rc = r.status == 200 || r.status == 401 || r.status == 403 ? 0 : -1;
    reply_free(&r);
    return rc;
}

/* Checks the credential of next and saves it; a new token that cannot be used is ended, not left behind. */
static int finish(Config *c, const Config *next, char **user, sb_t *error)
{
    Api *api = api_new(next);
    *user = login_user(api, error);
    api_free(api);
    int rc = *user ? 0 : -1;
    if (rc == 0) {
        rc = next->token[0] ? config_save_token(next->token, next->base_url)
                            : config_save_key(next->api_key, next->base_url);
        if (rc != 0)
            sb_append(error, "No se pudo guardar la sesión en la configuración");
    }
    if (rc != 0) {
        free(*user);
        *user = NULL;
        if (next->token[0])
            login_end(next);
        return -1;
    }
    if (c->token[0])
        login_end(c);
    *c = *next;
    return 0;
}

static int password_login(Config *c, const char *who, const char *password, char **user, sb_t *error)
{
    char *cookie = NULL;
    if (sign_in(c, who, password, &cookie, error) != 0)
        return -1;
    Config next = *c;
    int rc = own_token(c, cookie, next.token, error);
    Reply out = ask(c, (HttpRequest){.method = "POST",
                                     .path_or_url = "/api/auth/sign-out",
                                     .body = "{}",
                                     .cookie = cookie});
    reply_free(&out);
    free(cookie);
    return rc == 0 ? finish(c, &next, user, error) : -1;
}

int login_password(Config *c, const char *who, const char *password, char **user, sb_t *error)
{
    sigset_t old;
    hold_signals(&old);
    int rc = password_login(c, who, password, user, error);
    sigprocmask(SIG_SETMASK, &old, NULL);
    return rc;
}

int login_web(Config *c, LoginShow *show, char **user, sb_t *error)
{
    Json *grant = ask_code(c, error);
    if (!grant)
        return -1;
    const char *url = json_str(json_get(grant, "verification_uri"));
    const char *direct = json_str(json_get(grant, "verification_uri_complete"));
    char *shown[] = {str_oneline(url), str_oneline(direct ? direct : url),
                     str_oneline(json_str(json_get(grant, "user_code")))};
    show(shown[0], shown[1], shown[2]);
    for (size_t i = 0; i < sizeof shown / sizeof shown[0]; i++)
        free(shown[i]);
    Config next = *c;
    sigset_t old;
    int rc = wait_for_token(c, grant, next.token, &old, error);
    json_free(grant);
    if (rc != 0)
        return -1;
    rc = finish(c, &next, user, error);
    sigprocmask(SIG_SETMASK, &old, NULL);
    return rc;
}

int login_key(Config *c, const char *key, char **user, sb_t *error)
{
    if (!fits_credential(key)) {
        sb_append(error, "Clave API vacía o no válida");
        return -1;
    }
    Config next = *c;
    strcpy(next.api_key, key);
    next.token[0] = '\0';
    sigset_t old;
    hold_signals(&old);
    int rc = finish(c, &next, user, error);
    sigprocmask(SIG_SETMASK, &old, NULL);
    return rc;
}
