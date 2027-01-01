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

## F. Attachments: list, download, open
Posts and conversation messages carry `attachments` (up to 30), and `GET /api/v1/files/{id}/metadata` answers the same
facts for one file (`id` instead of `fileId`):

    {"fileId": 191937, "url": "/api/v1/files/191937", "contentType": "image/jpeg", "byteSize": 188393,
     "width": 1344, "height": 756, "filename": "2161B5F7.jpeg", "thumbnailUrl": "/api/v1/files/191938", "widths": [...]}

`filename` may be null. `url` may be absolute, on another host: it is never used. The bytes always come from
`GET <base_url>/api/v1/files/{id}` with the same credential as any other request (none as a guest). It answers 200 with
`Content-Length` and the raw bytes, or a JSON error (401, 403, 404). An attachment in a private message is a 404 to
everybody else.

### Reading
- CLI `thread` and `chat`: under each text, one line per attachment: `Adjunto 191937: foto.jpg (184 KB)`.
- TUI: inside the box, after the text: `Adjunto: foto.jpg (184 KB)`.
- Names go through the same cleaning as any other server text. Null name: `adjunto-<id>`. Sizes in B, KB or MB (1024),
  whole numbers.
- Nothing is downloaded while reading.

### Downloading
- The body goes straight to the file as it arrives, never whole into memory: the 8 MB response limit does not apply to
  it and the client stays small. Exactly `Content-Length` bytes or it is an error, and so is a `Content-Length` other
  than the file's `byteSize`, before a byte of it is written. An answer that is not 200 is read
  as usual (with its limit) and gives the usual message.
- The timeout of a download counts from the last byte received, not from the start (20 s without data is an error).
- Written to a new temporary file (`O_EXCL`, 0600) in the target directory, then put in place without replacing
  anything; removed on any failure, including a full disk.
- File names from the server: basename only, no `/`, `\`, control characters, leading dots or leading dashes, at most 120 bytes cut at
  a whole UTF-8 character and keeping the extension; empty becomes `adjunto-<id>`.

### `sermo attachment <fileId> [--out PATH]`
- Saves as PATH (an existing PATH is an error: `Ya existe: <path>`), or in the current directory with the clean name,
  adding `-1`, `-2`... before the extension while the name is taken. Prints the path of the file.

### `sermo open-attachment <fileId>` and TUI `o`
- Only these types are opened, each with its own fixed extension: image/jpeg, png, gif, webp; video/mp4, webm,
  quicktime; audio/mpeg, mp4, ogg, wav; application/pdf. Not text/plain: text has no signature, and the desktop may
  take it for a script or a web page. The file is `<cache>/sermo/<id>.<ext>`, where
  `<cache>` is `$XDG_CACHE_HOME` or `~/.cache`; directory 0700, file 0600. The extension comes from this table, never
  from the server's name. One already there with the right size is not downloaded again. Files there older than a day
  are deleted on the next open (only names of the form `<digits>.<ext>`).
- The desktop may look at the bytes and not at the extension, so a file is opened only if it starts like its type
  (table below). If it does not, it leaves the cache and is saved like `sermo attachment`:
  `No se pudo abrir; guardado en <path>`.

      jpg  FF D8 FF            png   89 "PNG" 0D 0A 1A 0A      gif  "GIF87a" or "GIF89a"
      webp "RIFF" ???? "WEBP"  wav   "RIFF" ???? "WAVE"        ogg  "OggS" 00
      webm 1A 45 DF A3         pdf   "%PDF-"                   mp3  "ID3", 02 to 04, 00
      mp3  FF, one of F2 F3 FA FB, 10 to EF (a real bit rate)
      mp4, mov, m4a  00 00 ?? ?? "ftyp" (the size of a first box is always small)
- Any other type, or no graphical session (`DISPLAY` and `WAYLAND_DISPLAY` both empty, except on macOS), is saved like
  `sermo attachment` and not opened: `Guardado en <path>`; in the TUI the directory is the home directory.
- The opener is `xdg-open` (`open` on macOS): fork and exec without a shell, detached, with its standard streams on
  /dev/null, no zombie left. It gets the absolute path only. If it cannot be run: `No se pudo abrir; guardado en <path>`.
- TUI `o` on the selected post or message: `Descargando foto.jpg (184 KB)...`, then `Abierto: foto.jpg`. With several,
  each press opens the next one: `Abierto 1 de 3: foto.jpg. Pulsa o para el siguiente`; after the last it starts again,
  and moving to another message starts from the first. None: `Este mensaje no tiene adjuntos`.
- `o` in the help, and in the key bar only when the selected message has attachments; the screen still fits 80x24.

### Server text on the screen
Characters that turn the direction of the text or show nothing are dropped from every server text that is drawn or
used as a file name: U+200B, U+200E, U+200F, U+202A to U+202E, U+2060 to U+2064, U+2066 to U+2069 and U+FEFF. U+200C and
U+200D stay: emoji and some scripts are written with them.

### Tests
Mock with the shapes above and files served with `Content-Length`. Reading lines (CLI and TUI); download byte by byte
equal, binary with NULs; larger than 8 MB works; names `../evil`, `a/b`, control characters, null, very long; taken
names; `--out` on an existing file; short body (connection cut) leaves no file behind; 401, 403 and 404; the credential
goes only to `base_url` when `url` is on another host; open with a fake `xdg-open` in PATH that records its arguments;
type outside the table is not opened; no graphical session; second open does not download; `o` with none, one and two.

## Checks
`make`, `make lint`, `make test`, `make test-live` green; tmux captures at 80x24 of a post with attachment, chat
with edit/quote keys, new-messages notice if reproducible with mock; README updated (Spanish). Do not commit or
push; do not touch the Sermo repo, production or the real forum.
