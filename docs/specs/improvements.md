# Improvements batch: command name, quick fixes, attachments

Owner orders (2027-01-01): "ve haciendo los arreglos pero haz el fix para que el comando sera sermo y no
sermo_cli" and on attachments: viewing them in the browser is fine, but the browser is not authenticated.

API contract: https://fcuba.net/api/v1/openapi.json (check every field there, do not guess). Sermo source is
read-only reference at /data/projects/sermo (never change it). No AI mentions in code or commits. C11, no new
dependencies, complexity limits (cyclomatic <= 10, cognitive <= 15), English code/comments, low RAM.

## A. Command name `sermo`
Rename the command from `sermo_cli` to `sermo` everywhere user-visible: binary `build/sermo`, Makefile targets,
usage/help text, error hints (`Ejecuta: sermo login`), README, tests. For consistency also: config file
`$XDG_CONFIG_HOME/sermo/config` (or `~/.config/sermo/config`), env vars `SERMO_BASE_URL` and
`SERMO_REFRESH_MS`, draft files `sermo-XXXXXX`, User-Agent `sermo/0.1`. Repo stays sermo-cli; fcuba.net domain
and FCUBA.NET banner stay.

## B. `threads` date
CLI `sermo threads` prints an empty date when the server sends no `bumpedAt` (usual on fcuba.net). Use
`lastPost.postedAt` (or whatever field the live response has) and fall back to `createdAt`, like the TUI does.
Add a test with bumpedAt null.

## C. [Recientes] with pages
The current `GET /api/v1/thread-rankings?by=latestPosts` is capped at 20 and has no cursor. Use
`GET /api/v1/feed?scope=latest&limit=20[&cursor=...]` (cursor paging, works for guests) and keep only items of
type `post` (item.thread with its newest post; ignore profilePost/other types). Name the top forums with
`forumIds` so the server lists threads only: without it wall posts fill most of each page. `<` / `>` move pages; the title/border shows the
page (e.g. `página 2`), the last page has no next. Tests with a mocked two-page feed and a foreign item type.

## D. New messages notice in an open conversation
When the 15 s poll finds new messages while the reader is not at the end of the last page, do not jump, do not
mark read; show a visible notice such as `[N mensajes nuevos ↓]` in the BBS prompt/status area. Going to the end
(newest page, bottom) clears it and marks read as today. When at the end, new messages still appear (follow with
`afterMessageId` or by reloading and staying at the end without losing the selection). Tests first with the
refresh hook: scrolled up + new message shows the notice and sends no mark-read; moving to the end clears it.

## E. Edit and quote conversation messages
- CLI: `sermo edit-message <messageId>` reads the new BB body from stdin and `PATCH /api/v1/conversation-messages/{id}`
  (`{"body": ...}`), prints the id on success; same validation/escaping/error handling as other writes (401 vs 403,
  no retries).
- TUI conversation: the selected message is marked (n/p as in threads); `e` edits it starting from its BB source
  (`GET /api/v1/conversation-messages/{id}`, only when canEdit; otherwise a clear message), `R` quotes the selected
  message (`GET /api/v1/conversation-messages/{id}/quote`, build the same quote BB the forum uses for quotes in
  conversations — check Sermo's rendering read-only; neutralise unsafe quote tags as write_quote does), same
  editor/confirm/draft rules as replying. Contextual key bar and `?` help updated and still fit 80 columns.
Tests for CLI and PTY flows (edit own, refuse others, quote content) against the mock.

## F. Attachments: list, download with the API key, open locally
- API posts and conversation messages carry `attachments`: `[{fileId, url, contentType, byteSize, filename, ...}]`.
  Show them in reading output: TUI under each post/message inside its box, e.g. `Adjunto: foto.jpg (120 KB)` (and
  a marker on the selected message); CLI `sermo thread` / `sermo chat` list an attachments line per post/message
  when present. Never download during normal reading.
- CLI `sermo attachment <fileId> [--out PATH]`: authenticated `GET /api/v1/files/{fileId}` (Bearer key; the file
  may be private, e.g. in a DM) and save it: to PATH if given, else `~/Descargas/sermo-<fileId>-<name>` (or
  `~/Downloads` if it exists; create the directory), using a safe basename from the attachment metadata (filename
  from the message when known, else ask `/api/v1/files/{fileId}/metadata`; strip path separators and control
  chars, fall back to `adjunto-<fileId>`), mode 0644, atomic temp+rename, never overwrite an existing different
  file silently (add -1, -2...), print the saved path. Refuse files over the HTTP response cap with a clear
  Spanish message (check byteSize first when known).
- CLI `sermo open-attachment <fileId>`: downloads to a private temp/cache dir like the above and opens the LOCAL
  file with the system opener: `xdg-open` (Linux/BSD), `open` (macOS), via fork/exec without a shell; if no opener
  works, print the saved path with a note. Never pass the API key to the browser/opener or put it in a URL.
- TUI: key `o` on a selected post/message with attachments downloads and opens them (all of them, sequentially;
  show `Descargando adjunto…`, then `Abierto: <path>` or the error). With no attachments: `Este mensaje no tiene adjuntos`.
  Contextual key bar/help updated (still fits 80 cols; show `o adjunto` only where relevant or always on reading screens).
- No inline images; browser/opener sees a local file and needs no authentication.
Tests: mock binary endpoint (`/api/v1/files/{id}`) with attachment metadata in posts/messages, CLI download,
safe filename (attempt `../evil`, control chars), collision naming, too-large refusal, missing key 401,
fake `xdg-open` in PATH for the PTY/CLI open test; guest/403 message.

## Checks
`make`, `make lint`, `make test`, `make test-live` green; tmux captures at 80x24 of a post with attachment, chat
with edit/quote keys, new-messages notice if reproducible with mock; README updated (Spanish). Do not commit or
push; do not touch the Sermo repo, production or the real forum.
