# Phase 1: core + terminal client (read-only)

## Result
`make` builds `build/fcuba`, a C11 program for Linux terminals (macOS/BSD terminals should also work: only POSIX
termios and BSD sockets are used). It signs in with a fcuba.net API key and reads the forum through
`https://fcuba.net/api/v1`. Phase 1 does not write anything to the forum.

## Constraints
- C11. No libcurl, GTK, Qt, Electron or ncurses: HTTP and WebSocket (phase 2) are ours, the terminal UI is ours
  (ANSI escapes + termios).
- TLS: vendored mbedTLS 3.6.4 under `third_party/mbedtls/` (only `include/`, `library/`, `LICENSE`; drop tests, programs,
  docs). Build the three static libraries with a custom minimal `mbedtls_config.h` (TLS 1.2 client, X.509 parse;
  disable samples, timing, net_sockets, asm if it complicates; nothing else needed). CA roots: the Mozilla bundle
  (113 certificates) embedded as a C string, generated once from `cacert.pem` and committed. Sources to copy are
  already downloaded on this machine: `/tmp/opencode/mbedtls.tar.bz2` (sha256
  `ec35b18a6c593cf98c3e30db8b98ff93e8940a8c4e690e66b41dfc011d678110`) and `/tmp/opencode/cacert.pem`. No network
  needed to build after this.
- HTTP/1.1 client of our own: methods GET/POST/PUT/PATCH/DELETE, Content-Length and chunked bodies, one connection
  per request (no keep-alive needed in phase 1), no redirects followed (the API has none), 20 s timeout, response cap
  8 MiB, `User-Agent: fcuba_minimal/0.1`, `Accept: application/json`. Request bodies are UTF-8 JSON or form data.
- Base URL: `https://fcuba.net`, overridable with env `FCUBA_BASE_URL`. Plain `http://` URLs must work without TLS
  (used by the local mock server in tests).
- Config file: `$XDG_CONFIG_HOME/fcuba_minimal/config` or `~/.config/fcuba_minimal/config`, `key=value` lines
  (`api_key=...`, optional `base_url=...`). Directory 0700, file 0600, atomic write (temp + rename). The API key is
  only read from the config file; never passed on the command line.
- No images, no attachments downloaded. `bodyHtml` is converted to text.
- Code, comments and commit messages in English. No mention of AI tools in the repo. No `.env` files.
- Cyclomatic complexity ≤ 10 and cognitive complexity ≤ 15 per function; split helpers instead of nesting.

## Module contracts

```
src/util.c/.h    dynamic string buffer (sb_t: append, appendf, appendn, free), xmalloc/xrealloc, trim, urlencode,
                 UTF-8 display-width helper (setlocale + mbrtowc/wcwidth), ISO date -> "YYYY-MM-DD HH:MM"
src/config.c/.h  int config_load(Config *c);    // 0 found, 1 absent, <0 error; env FCUBA_BASE_URL overrides base_url
                 int config_save_key(const char *key); // 0 ok; creates dir 0700, file 0600
                 int config_clear_key(void);    // 0 removed, 1 absent, <0 error
                 const char *config_path(void);
src/http.c/.h    int http_global_init(void); void http_global_free(void);
                 int http_request(const HttpRequest *req, HttpResponse *out); // 0 = response received (any status), <0 = transport error
                 void http_response_free(HttpResponse *r);
                 const char *http_last_error(void);
                 HttpRequest { const char *method, *path_or_url, *body, *content_type, *auth_bearer; int timeout_ms; }
                 HttpResponse { char *data; size_t len; long status; }
src/json.c/.h    Json *json_parse(const char *text, size_t len); void json_free(Json *);
                 json_type, json_len, json_at, json_key, json_get, json_str, json_int, json_bool
                 (full UTF-8 incl. \\uXXXX + surrogate pairs; numbers as long long; invalid JSON -> NULL)
src/html.c/.h    char *html_to_text(const char *html);   // malloc'd UTF-8 text
src/api.c/.h     typedef struct Api Api;
                 Api *api_new(const Config *c); void api_free(Api *);
                 int api_call(Api *a, const char *method, const char *path, const char *json_body, char **resp_body);
                 // returns HTTP status (or <0 transport error); adds Authorization: Bearer <key> when key is set.
src/tui.c/.h     int tui_run(const Config *c);   // full-screen terminal UI (task 2)
src/main.c       command dispatch (see CLI)
```

## HTML → text rules (`html_to_text`)
- Decode `&amp; &lt; &gt; &quot; &#39; &apos; &nbsp;` and numeric `&#N;` / `&#xH;` (UTF-8 output).
- Block tags (`p`, `div`, `br`, `li`, `tr`, `h1`–`h6`, `blockquote`, `pre`) start new lines; `<li>` prefixes `- `;
  `<blockquote>` prefixes every line with `> `; `<pre>`/`<code>` blocks keep whitespace and are indented 4 spaces.
- Inline tags (`strong`, `em`, `b`, `i`, `u`, `s`, `span`, `a`): keep the text. For `<a href="...">text</a>`,
  append ` (url)` when the URL differs from the text and starts with `http://`, `https://` or `/`.
- `<img>` → `[imagen]` or `[imagen: alt]`; `<script>`/`<style>` contents are dropped; unknown tags are stripped.
- Outside `<pre>`, collapse runs of whitespace to one space and at most two consecutive blank lines. Trim the end.

## CLI (non-interactive; used by proof and tests)
- `fcuba login` — reads one line (API key) from stdin, trims it, validates with `GET /api/v1/me` (needs HTTP 200 with a
  non-null `user`), then saves it; prints `Sesión iniciada como <username>`. Refuses empty or invalid keys, saves
  nothing, exit 1.
- `fcuba logout` — removes the saved key; prints `Sesión cerrada`. Exit 0.
- `fcuba whoami` — prints the username from `GET /api/v1/me` (exit 1 if no key or 401/403).
- `fcuba forums` — tree from `GET /api/v1/nodes`: `id<TAB>type<TAB>depth<TAB>title<TAB>threadCount`.
- `fcuba threads <nodeId> [--page N] [--limit N]` — from `GET /api/v1/nodes/{id}/threads`: one line per thread
  (sticky first, as the server orders them): `id<TAB>replyCount<TAB>sticky[0/1]<TAB>title<TAB>author<TAB>bumpedAt`.
- `fcuba thread <threadId> [--page N] [--limit N]` — from `GET /api/v1/threads/{id}` (title) and
  `GET /api/v1/threads/{id}/posts`: header `#<threadId> <title> (página <N> de <pages>)`, then per post
  `--- <postId> #<position> <author> <createdAt>` followed by `html_to_text(bodyHtml)`.
- `fcuba search <query>` — from `GET /api/v1/search?q=...&limit=20`: `threadId<TAB>postId<TAB>threadTitle<TAB>excerpt`
  (`post.excerpt` is plain text; print it as is).
- `fcuba alerts` — from `GET /api/v1/notifications?limit=20`:
  `id<TAB>leída[0/1]<TAB>type<TAB>contentTitle<TAB>url`.
- `fcuba chats` — from `GET /api/v1/conversations?limit=20`:
  `id<TAB>noLeída[0/1]<TAB>title<TAB>lastMessage excerpt (plain text, one line)`.
- `fcuba chat <conversationId> [--page N] [--limit N]` — from `GET /api/v1/conversations/{id}/messages?order=oldest`:
  header `#<conversationId> <title> (página <N> de <pages>)` then per message `--- <messageId> <author> <createdAt>`
  followed by `html_to_text(bodyHtml)`.
- `fcuba tui` (or `fcuba` with no arguments) — full-screen terminal UI (task 2).
- Unknown command or missing argument: usage line to stderr, exit 2.
- Any API error: human message to stderr, exit 1. 401/403 on a request with a key:
  `Clave API inválida o revocada. Ejecuta: fcuba login`.

Field notes from the live API (0.1.497): author objects are `{"kind":"member","id":..,"username":"..","isBot":false}`;
thread list returns `items` (and `sticky`) with `title`, `replyCount`, `isSticky`, `bumpedAt`, `author`;
posts return `items` with `id`, `position`, `author`, `createdAt`, `bodyHtml` and a `total` count;
notifications have `id`, `type`, `read`, `contentTitle`, `url`, `actors`, `excerpt`;
conversation `lastMessage` has `messageId`, `sentAt`, `user`, and a plain-text excerpt/message field (inspect the live
response; render an empty line if absent). A default Python-urllib User-Agent gets 403 from the site: always use
`fcuba_minimal/0.1`.

## Terminal UI (task 2)
- Alternate screen, raw mode, cursor hidden; restore terminal on every exit path and on SIGINT/SIGTERM.
- Size via `ioctl(TIOCGWINSZ)` (fallback 80x24); re-read on each render; SIGWINCH sets a redraw flag.
- Screen stack (max 16): Foros (node tree) → Hilos (threads of a forum, page navigation with sticky first) → Tema
  (posts of a thread, page x of y) ; Alertas ; Chats → Conversación ; Búsqueda (prompt `/` from Foros).
- Keys: arrows or `j`/`k` move; PgUp/PgDn/Space scroll; Enter opens; Esc or `b` goes back; `q` quits from the root
  screen (on other screens `q` also goes back); `/` opens search from Foros; `r` reloads; `<`/`>` previous/next page
  in Hilos and Tema/Conversación; `?` toggles the key help line. Selection in inverse video; status bar with
  title/breadcrumb and message/error line. Loading is synchronous with a "Cargando..." frame.
- UTF-8 text: truncate/pad by display columns (wide chars count 2). `bodyHtml` always rendered through
  `html_to_text`, then wrapped to the content width on spaces (hard break words longer than the width).
- Guests can browse; Alertas and Chats require a key and say so.
- Complexity limits apply; keep drawing and key handling in small helpers.

## Checks
- `make` → `build/fcuba` (binary under 3 MB).
- `make test` → unit tests, no network: JSON parser, HTML→text, URL encoding, config permissions/paths, HTTP client
  against a local Python mock server (`tests/mock_server.py`, free port) covering 200 JSON, chunked, 401, 404,
  a >64 KiB body, and `http://` base URL. Tests are written before the code.
- `make lint` → compiles `src/` with `-std=c11 -Wall -Wextra -Wpedantic -Werror -Wshadow -Wconversion
  -Wno-sign-conversion` (third_party built without those flags).
- `make test-live` → guest integration against `https://fcuba.net` (no key needed): forums, threads of node 44,
  first page of a thread, search.
- `make clean`.

## Out of scope (phase 1)
Writing anything (replies, new threads, edits, DMs), WebSocket/realtime, images/avatars/attachments, notifications
push, Windows/macOS/BSD/BASIC-OS native GUIs, TUI theming/mouse, network keep-alive, HTTP/2.
