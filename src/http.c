#include "http.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"

#include "ca_bundle.h"
#include "config.h"
#include "util.h"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define DEFAULT_TIMEOUT_MS 20000
#define NEXT_TRY_MS 250 /* how long an address may keep the others waiting */
#define MAX_TRIES 8     /* shortcut: further addresses are ignored, raise it for a server with more */

static char last_error[256];
static int good_family; /* of the last address that connected, 0 at first */

static struct {
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_x509_crt roots;
    mbedtls_ssl_config config;
} tls;

typedef struct {
    int tls;
    char host[256];
    char port[8];
    char authority[272];
    const char *path;
} Url;

typedef struct {
    int fd;
    int use_tls;
    long long deadline;
    int idle_ms; /* not 0: the deadline restarts with every byte received */
    mbedtls_ssl_context ssl;
} Conn;

static int fail(const char *what, const char *detail)
{
    snprintf(last_error, sizeof last_error, "%s%s%s", what, detail ? ": " : "", detail ? detail : "");
    return -1;
}

static int fail_tls(const char *what, int code)
{
    char detail[160];
    mbedtls_strerror(code, detail, sizeof detail);
    return fail(what, detail);
}

const char *http_last_error(void)
{
    return last_error;
}

static int load_roots(void)
{
    for (size_t i = 0; i < ca_bundle_count; i++) {
        const char *pem = ca_bundle[i];
        int rc = mbedtls_x509_crt_parse(&tls.roots, (const unsigned char *)pem, strlen(pem) + 1);
        if (rc != 0)
            return fail_tls("no se pudo cargar un certificado raíz", rc);
    }
    return 0;
}

int http_global_init(void)
{
    mbedtls_entropy_init(&tls.entropy);
    mbedtls_ctr_drbg_init(&tls.drbg);
    mbedtls_x509_crt_init(&tls.roots);
    mbedtls_ssl_config_init(&tls.config);
    int rc = mbedtls_ctr_drbg_seed(&tls.drbg, mbedtls_entropy_func, &tls.entropy, NULL, 0);
    if (rc == 0)
        rc = mbedtls_ssl_config_defaults(&tls.config, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                         MBEDTLS_SSL_PRESET_DEFAULT);
    if (rc != 0)
        return fail_tls("no se pudo iniciar TLS", rc);
    mbedtls_ssl_conf_rng(&tls.config, mbedtls_ctr_drbg_random, &tls.drbg);
    mbedtls_ssl_conf_authmode(&tls.config, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&tls.config, &tls.roots, NULL);
    return load_roots();
}

void http_global_free(void)
{
    mbedtls_ssl_config_free(&tls.config);
    mbedtls_x509_crt_free(&tls.roots);
    mbedtls_ctr_drbg_free(&tls.drbg);
    mbedtls_entropy_free(&tls.entropy);
}

/* URL --------------------------------------------------------------------- */

static int has_control_or_space(const char *s)
{
    for (; *s; s++)
        if ((unsigned char)*s <= ' ' || *s == 0x7F)
            return 1;
    return 0;
}

/* Finds the host, bracketed if it is an IPv6 literal, and returns what follows it (NULL if unclosed). */
static const char *split_host(const char *s, const char **host, size_t *len)
{
    int bracket = *s == '[';
    *host = s + bracket;
    *len = strcspn(*host, bracket ? "]" : ":");
    const char *stop = *host + *len;
    if (!bracket)
        return stop;
    return *stop == ']' ? stop + 1 : NULL;
}

static int split_port(Url *u, const char *s)
{
    if (*s && *s != ':')
        return fail("URL no válida", NULL);
    const char *port = *s ? s + 1 : (u->tls ? "443" : "80");
    if (!*port || strlen(port) >= sizeof u->port)
        return fail("URL no válida", NULL);
    strcpy(u->port, port);
    return 0;
}

static int split_authority(Url *u, const char *s, size_t n)
{
    if (!n || n >= sizeof u->authority)
        return fail("URL no válida", NULL);
    memcpy(u->authority, s, n);
    u->authority[n] = '\0';
    const char *host;
    size_t host_len;
    const char *rest = split_host(u->authority, &host, &host_len);
    if (!rest || !host_len || host_len >= sizeof u->host)
        return fail("URL no válida", NULL);
    memcpy(u->host, host, host_len);
    u->host[host_len] = '\0';
    return split_port(u, rest);
}

static int parse_url(const char *url, Url *u)
{
    *u = (Url){0};
    if (strncmp(url, "https://", 8) == 0)
        u->tls = 1;
    else if (strncmp(url, "http://", 7) != 0)
        return fail("URL no admitida", url);
    url += u->tls ? 8 : 7;
    size_t n = strcspn(url, "/?");
    u->path = url[n] == '/' ? url + n : "/";
    return split_authority(u, url, n);
}

static int is_loopback(const char *host)
{
    struct in_addr v4;
    if (strcasecmp(host, "localhost") == 0 || strcmp(host, "::1") == 0)
        return 1;
    return inet_pton(AF_INET, host, &v4) == 1 && ntohl(v4.s_addr) >> 24 == 127;
}

static const char *text_of(const char *s)
{
    return s ? s : "";
}

/* Why sending this request would put a credential on the network unencrypted, or NULL. */
static const char *cleartext_refusal(const HttpRequest *req, const Url *u)
{
    if (u->tls || is_loopback(u->host))
        return NULL;
    if (req->secret)
        return "No se envía la contraseña por http:// sin cifrar; usa https://";
    if (text_of(req->auth_bearer)[0] || text_of(req->cookie)[0])
        return "No se envía la clave por http:// sin cifrar; usa https://";
    return NULL;
}

/* Connection -------------------------------------------------------------- */

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* 0 when fd is ready before the deadline. */
static int wait_fd(int fd, short events, long long deadline)
{
    struct pollfd p = {.fd = fd, .events = events};
    for (;;) {
        long long left = deadline - now_ms();
        int rc = left > 0 ? poll(&p, 1, (int)left) : 0;
        if (rc > 0)
            return 0;
        if (rc == 0) {
            errno = ETIMEDOUT;
            return -1;
        }
        if (errno != EINTR)
            return -1;
    }
}

typedef struct {
    const struct addrinfo *order[MAX_TRIES];
    struct pollfd fds[MAX_TRIES]; /* fd -1: it failed, and poll skips it */
    int total;
    int started;
    int pending;
    int error;
    long long next_at;
} Race;

static int start_connect(const struct addrinfo *a)
{
    int fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
    if (fd < 0)
        return -1;
#ifdef SO_NOSIGPIPE
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    if (connect(fd, a->ai_addr, a->ai_addrlen) == 0 || errno == EINPROGRESS)
        return fd;
    int saved = errno;
    close(fd);
    errno = saved;
    return -1;
}

static const struct addrinfo *next_of(const struct addrinfo *a, int family, int same)
{
    while (a && (a->ai_family == family) != same)
        a = a->ai_next;
    return a;
}

/* One address of each family in turn, first the family that worked last time. */
static void race_order(Race *r, const struct addrinfo *list)
{
    int family = good_family ? good_family : list->ai_family;
    const struct addrinfo *next[2] = {next_of(list, family, 1), next_of(list, family, 0)};
    for (int other = 0; (next[0] || next[1]) && r->total < MAX_TRIES; other = !other) {
        if (!next[other])
            continue;
        r->order[r->total++] = next[other];
        next[other] = next_of(next[other]->ai_next, family, !other);
    }
}

/* Starts an address if it is time for one, and returns how long to wait for an answer. */
static int race_step(Race *r, long long now, long long deadline)
{
    if (r->started < r->total && (now >= r->next_at || !r->pending)) {
        int fd = start_connect(r->order[r->started]);
        if (fd >= 0)
            r->pending++;
        else
            r->error = errno;
        r->fds[r->started++] = (struct pollfd){.fd = fd, .events = POLLOUT};
        r->next_at = now + NEXT_TRY_MS;
    }
    return (int)((r->started < r->total && r->next_at < deadline ? r->next_at : deadline) - now);
}

static int race_winner(Race *r)
{
    for (int i = 0; i < r->started; i++) {
        int fd = r->fds[i].fd;
        if (fd < 0 || !r->fds[i].revents)
            continue;
        int error = 0;
        socklen_t size = sizeof error;
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) != 0)
            error = errno;
        r->fds[i].fd = -1;
        r->pending--;
        if (!error) {
            good_family = r->order[i]->ai_family;
            return fd;
        }
        r->error = error;
        close(fd);
    }
    return -1;
}

static void race_close(const Race *r)
{
    for (int i = 0; i < r->started; i++)
        if (r->fds[i].fd >= 0)
            close(r->fds[i].fd);
}

int http_connect(const struct addrinfo *list, int timeout_ms)
{
    Race r = {.error = ETIMEDOUT};
    race_order(&r, list);
    int fd = -1;
    long long now = now_ms(), deadline = now + timeout_ms;
    for (; fd < 0 && now < deadline && (r.started < r.total || r.pending); now = now_ms()) {
        int wait = race_step(&r, now, deadline);
        if (r.pending && poll(r.fds, (nfds_t)r.started, wait) > 0)
            fd = race_winner(&r);
    }
    race_close(&r);
    if (fd < 0)
        errno = r.pending ? ETIMEDOUT : r.error;
    return fd;
}

static int tcp_connect(const Url *u, long long deadline)
{
    struct addrinfo hints = {.ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM};
    struct addrinfo *list = NULL;
    int rc = getaddrinfo(u->host, u->port, &hints, &list);
    if (rc != 0)
        return fail("no se pudo resolver el servidor", gai_strerror(rc));
    int fd = http_connect(list, (int)(deadline - now_ms()));
    int saved = errno;
    freeaddrinfo(list);
    return fd >= 0 ? fd : fail("no se pudo conectar", strerror(saved));
}

static int received(Conn *c, int got)
{
    if (got > 0 && c->idle_ms)
        c->deadline = now_ms() + c->idle_ms;
    return got;
}

/* Bytes moved, 0 on EOF, -1 on error or timeout. */
static int socket_io(Conn *c, void *buf, size_t n, short events)
{
    for (;;) {
        if (wait_fd(c->fd, events, c->deadline) != 0)
            return -1;
        ssize_t got = events == POLLIN ? recv(c->fd, buf, n, 0) : send(c->fd, buf, n, MSG_NOSIGNAL);
        if (got >= 0)
            return events == POLLIN ? received(c, (int)got) : (int)got;
        if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)
            return -1;
    }
}

static int bio_send(void *ctx, const unsigned char *buf, size_t n)
{
    int rc = socket_io(ctx, (void *)buf, n, POLLOUT);
    return rc < 0 ? MBEDTLS_ERR_SSL_TIMEOUT : rc;
}

static int bio_recv(void *ctx, unsigned char *buf, size_t n)
{
    int rc = socket_io(ctx, buf, n, POLLIN);
    return rc < 0 ? MBEDTLS_ERR_SSL_TIMEOUT : rc;
}

static int tls_start(Conn *c, const char *host)
{
    int rc = mbedtls_ssl_setup(&c->ssl, &tls.config);
    if (rc == 0)
        rc = mbedtls_ssl_set_hostname(&c->ssl, host);
    if (rc != 0)
        return fail_tls("error de TLS", rc);
    mbedtls_ssl_set_bio(&c->ssl, c, bio_send, bio_recv, NULL);
    do
        rc = mbedtls_ssl_handshake(&c->ssl);
    while (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE);
    return rc == 0 ? 0 : fail_tls("falló la conexión TLS", rc);
}

static void conn_close(Conn *c)
{
    mbedtls_ssl_free(&c->ssl);
    if (c->fd >= 0)
        close(c->fd);
}

static int conn_open(Conn *c, const Url *u, int timeout_ms)
{
    *c = (Conn){.fd = -1, .use_tls = u->tls, .deadline = now_ms() + timeout_ms};
    mbedtls_ssl_init(&c->ssl);
    c->fd = tcp_connect(u, c->deadline);
    if (c->fd < 0)
        return -1;
    return u->tls ? tls_start(c, u->host) : 0;
}

static int conn_write(Conn *c, const char *buf, size_t n)
{
    while (n) {
        int rc = c->use_tls ? mbedtls_ssl_write(&c->ssl, (const unsigned char *)buf, n)
                            : socket_io(c, (void *)buf, n, POLLOUT);
        if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE)
            continue;
        if (rc <= 0)
            return fail("error al enviar la petición", NULL);
        buf += rc;
        n -= (size_t)rc;
    }
    return 0;
}

static int tls_read(Conn *c, char *buf, size_t n)
{
    int rc;
    do
        rc = mbedtls_ssl_read(&c->ssl, (unsigned char *)buf, n);
    while (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE ||
           rc == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET);
    if (rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || rc == MBEDTLS_ERR_SSL_CONN_EOF)
        return 0;
    return rc >= 0 ? rc : fail_tls("error al leer la respuesta", rc);
}

static int conn_read(Conn *c, char *buf, size_t n)
{
    if (c->use_tls)
        return tls_read(c, buf, n);
    int rc = socket_io(c, buf, n, POLLIN);
    return rc >= 0 ? rc : fail("error al leer la respuesta", strerror(errno));
}

/* Request ----------------------------------------------------------------- */

/* Whether s could end its header line and start another. */
static int has_control(const char *s)
{
    for (; s && *s; s++)
        if ((unsigned char)*s < ' ' || *s == 0x7F)
            return 1;
    return 0;
}

static int valid_request(const HttpRequest *req, const char *url)
{
    if (has_control_or_space(req->method) || has_control_or_space(url) ||
        has_control_or_space(text_of(req->auth_bearer)) || has_control_or_space(text_of(req->origin)))
        return 0;
    return !has_control(req->content_type) && !has_control(req->cookie) && !has_control(req->user_agent);
}

static void add_header(sb_t *out, const char *name, const char *value)
{
    if (value && value[0])
        sb_appendf(out, "%s: %s\r\n", name, value);
}

/* The request line and headers; the body is sent from where it is, so that no copy of it is made. */
static void build_head(sb_t *out, const HttpRequest *req, const Url *u)
{
    sb_appendf(out, "%s %s HTTP/1.1\r\nHost: %s\r\n", req->method, u->path, u->authority);
    add_header(out, "User-Agent", req->user_agent ? req->user_agent : "sermo/" SERMO_VERSION);
    sb_append(out, "Accept: application/json\r\nConnection: close\r\n");
    add_header(out, "Cookie", req->cookie);
    add_header(out, "Origin", req->origin);
    if (req->auth_bearer && req->auth_bearer[0])
        sb_appendf(out, "Authorization: Bearer %s\r\n", req->auth_bearer);
    if (req->content_type)
        sb_appendf(out, "Content-Type: %s\r\n", req->content_type);
    if (req->body)
        sb_appendf(out, "Content-Length: %zu\r\n", strlen(req->body));
    sb_append(out, "\r\n");
}

/* Response ---------------------------------------------------------------- */

typedef struct {
    long status;
    long long length; /* -1 when not given */
    int chunked;
    size_t body; /* offset of the body in the raw buffer */
} Head;

/* Value of a header inside the NUL-terminated head, or NULL. */
static const char *header_value(const char *head, const char *name)
{
    size_t n = strlen(name);
    for (const char *p = strstr(head, "\r\n"); p; p = strstr(p, "\r\n")) {
        p += 2;
        if (strncasecmp(p, name, n) == 0 && p[n] == ':')
            return p + n + 1 + strspn(p + n + 1, " \t");
    }
    return NULL;
}

static int check_head(const Head *h, const char *length, int sink)
{
    if (h->status < 100 || (length && !h->chunked && h->length < 0))
        return fail("respuesta HTTP no válida", NULL);
    if (h->length > (long long)HTTP_MAX_RESPONSE && !(sink && h->status == 200))
        return fail("respuesta demasiado grande", NULL);
    return 0;
}

/* 0 parsed, 1 incomplete, -1 invalid. */
static int parse_head(char *raw, Head *h, int sink)
{
    char *end = strstr(raw, "\r\n\r\n");
    if (!end)
        return 1;
    if (strncmp(raw, "HTTP/1.", 7) != 0 || strlen(raw) < 12)
        return fail("respuesta HTTP no válida", NULL);
    *end = '\0';
    h->status = strtol(raw + 9, NULL, 10);
    const char *length = header_value(raw, "Content-Length");
    const char *encoding = header_value(raw, "Transfer-Encoding");
    h->chunked = encoding && strncasecmp(encoding, "chunked", 7) == 0;
    h->length = length && !h->chunked ? strtoll(length, NULL, 10) : -1;
    h->body = (size_t)(end - raw) + 4;
    *end = '\r';
    return check_head(h, length, sink);
}

/* Decodes a chunked body into out: 0 complete, 1 incomplete, -1 invalid. */
static int dechunk(const char *p, const char *end, sb_t *out)
{
    for (;;) {
        const char *line_end = strstr(p, "\r\n");
        if (!line_end)
            return 1;
        char *digits_end;
        unsigned long long size = strtoull(p, &digits_end, 16);
        if (digits_end == p || *p == '-' || size > HTTP_MAX_RESPONSE)
            return -1;
        p = line_end + 2;
        if (size == 0)
            return 0;
        if ((size_t)(end - p) < size + 2)
            return 1;
        if (memcmp(p + size, "\r\n", 2) != 0)
            return -1;
        sb_appendn(out, p, (size_t)size);
        p += size + 2;
    }
}

static int ends_with_last_chunk(const sb_t *raw)
{
    return raw->len >= 4 && memcmp(raw->data + raw->len - 4, "\r\n\r\n", 4) == 0;
}

/* Whether the message is complete without waiting for the server to close. */
static int is_complete(const sb_t *raw, const Head *h)
{
    if (h->length >= 0)
        return raw->len - h->body >= (size_t)h->length;
    if (!h->chunked || !ends_with_last_chunk(raw))
        return 0;
    sb_t probe = {0};
    int done = dechunk(raw->data + h->body, raw->data + raw->len, &probe) == 0;
    sb_free(&probe);
    return done;
}

/* Whether the attributes of a cookie, from attr to the end of the line, expire it at once. */
static int is_expired(const char *attr, const char *end)
{
    while (attr < end && *attr == ';') {
        attr++;
        attr += strspn(attr, " \t");
        if (strncasecmp(attr, "Max-Age=", 8) == 0)
            return strtoll(attr + 8, NULL, 10) <= 0;
        attr += strcspn(attr, ";\r");
    }
    return 0;
}

static void add_cookie(sb_t *out, const char *value, const char *end)
{
    value += strspn(value, " \t");
    size_t n = strcspn(value, ";\r");
    const char *eq = memchr(value, '=', n);
    if (!eq || eq == value || eq + 1 == value + n || is_expired(value + n, end))
        return;
    if (out->len)
        sb_append(out, "; ");
    sb_appendn(out, value, n);
}

/* The live cookies of a head that ends at end, where its blank line starts. */
static char *collect_cookies(const char *head, const char *end)
{
    sb_t out = {0};
    for (const char *p = strstr(head, "\r\n"); p < end; p = strstr(p, "\r\n")) {
        p += 2;
        if (strncasecmp(p, "Set-Cookie:", 11) == 0)
            add_cookie(&out, p + 11, strstr(p, "\r\n"));
    }
    return out.data;
}

static int finish_body(const sb_t *raw, const Head *h, HttpResponse *out)
{
    const char *body = raw->data + h->body;
    size_t len = raw->len - h->body;
    sb_t data = {0};
    sb_append(&data, "");
    if (h->chunked) {
        if (dechunk(body, raw->data + raw->len, &data) != 0) {
            sb_free(&data);
            return fail("respuesta incompleta o no válida", NULL);
        }
    } else if (h->length >= 0 && len < (size_t)h->length) {
        sb_free(&data);
        return fail("respuesta incompleta", NULL);
    } else {
        sb_appendn(&data, body, h->length >= 0 ? (size_t)h->length : len);
    }
    *out = (HttpResponse){.data = data.data, .len = data.len, .status = h->status,
                          .cookies = collect_cookies(raw->data, body - 4)};
    return 0;
}

/* Reads one more block: 1 more data, 0 EOF, -1 error. */
static int read_block(Conn *c, sb_t *raw)
{
    char block[16384];
    int n = conn_read(c, block, sizeof block);
    if (n <= 0)
        return n;
    if (raw->len + (size_t)n > HTTP_MAX_RESPONSE)
        return fail("respuesta demasiado grande", NULL);
    sb_appendn(raw, block, (size_t)n);
    return 1;
}

static int write_all(int fd, const char *p, size_t n)
{
    while (n) {
        ssize_t put = write(fd, p, n);
        if (put < 0 && errno == EINTR)
            continue;
        if (put <= 0) {
            fail("No se pudo escribir el archivo", strerror(errno));
            return -2;
        }
        p += put;
        n -= (size_t)put;
    }
    return 0;
}

/* Writes a piece of a body of which *left bytes are still due. */
static int sink_piece(int fd, const char *p, size_t n, long long *left)
{
    if ((long long)n > *left)
        return fail("respuesta más larga de lo anunciado", NULL);
    *left -= (long long)n;
    return write_all(fd, p, n);
}

/* Sends to fd the body that starts in raw, through a fixed buffer. */
static int sink_body(Conn *c, const sb_t *raw, const Head *h, const HttpRequest *req, HttpResponse *out)
{
    if (h->chunked || h->length < 0)
        return fail("respuesta HTTP no válida", NULL);
    if (h->length != req->sink_size)
        return fail("el archivo no mide lo anunciado", NULL);
    int fd = req->sink;
    char block[16384];
    long long left = h->length;
    int got = 0;
    int rc = sink_piece(fd, raw->data + h->body, raw->len - h->body, &left);
    while (rc == 0 && (got = conn_read(c, block, sizeof block)) > 0)
        rc = sink_piece(fd, block, (size_t)got, &left);
    if (rc != 0)
        return rc;
    if (left)
        return got < 0 ? -1 : fail("respuesta incompleta", NULL);
    *out = (HttpResponse){.data = xstrdup(""), .len = (size_t)h->length, .status = h->status};
    return 0;
}

/* Reads one more block and parses the head once it is all there: 1 more data, 0 EOF, -1 error. */
static int read_more(Conn *c, sb_t *raw, Head *head, int *have_head, int sink)
{
    int more = read_block(c, raw);
    if (more >= 0 && !*have_head && raw->len) {
        int rc = parse_head(raw->data, head, sink);
        if (rc < 0)
            return -1;
        *have_head = rc == 0;
    }
    return more;
}

static int receive(Conn *c, const HttpRequest *req, sb_t *raw, HttpResponse *out)
{
    Head head = {0};
    int have_head = 0;
    for (;;) {
        int more = read_more(c, raw, &head, &have_head, req->has_sink);
        if (more < 0)
            return -1;
        if (have_head && req->has_sink && head.status == 200)
            return sink_body(c, raw, &head, req, out);
        if (!more || (have_head && is_complete(raw, &head)))
            break;
    }
    return have_head ? finish_body(raw, &head, out) : fail("el servidor no respondió", NULL);
}

static int exchange(const HttpRequest *req, const Url *u, HttpResponse *out)
{
    Conn c;
    sb_t request = {0}, raw = {0};
    int rc = conn_open(&c, u, req->timeout_ms > 0 ? req->timeout_ms : DEFAULT_TIMEOUT_MS);
    if (req->has_sink)
        c.idle_ms = req->timeout_ms > 0 ? req->timeout_ms : DEFAULT_TIMEOUT_MS;
    if (rc == 0) {
        build_head(&request, req, u);
        rc = conn_write(&c, request.data, request.len);
    }
    if (rc == 0 && req->body)
        rc = conn_write(&c, req->body, strlen(req->body));
    if (rc == 0)
        rc = receive(&c, req, &raw, out);
    conn_close(&c);
    sb_free(&request);
    sb_free(&raw);
    return rc;
}

static char *full_url(const char *path_or_url)
{
    /* Only a bare path gets the default host: anything else must carry its own scheme. */
    if (path_or_url[0] != '/')
        return xstrdup(path_or_url);
    const char *base = getenv("SERMO_BASE_URL");
    sb_t out = {0};
    sb_appendf(&out, "%s%s", base && base[0] ? base : CONFIG_DEFAULT_BASE_URL, path_or_url);
    return out.data;
}

int http_request(const HttpRequest *req, HttpResponse *out)
{
    *out = (HttpResponse){0};
    last_error[0] = '\0';
    char *url = full_url(req->path_or_url);
    Url u;
    int rc = valid_request(req, url) ? parse_url(url, &u) : fail("petición no válida", NULL);
    const char *refusal = rc == 0 ? cleartext_refusal(req, &u) : NULL;
    if (refusal)
        rc = fail(refusal, NULL);
    if (rc == 0)
        rc = exchange(req, &u, out);
    free(url);
    return rc;
}

void http_response_free(HttpResponse *r)
{
    free(r->data);
    free(r->cookies);
    *r = (HttpResponse){0};
}
