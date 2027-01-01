# Phase 2: writing, and a much better terminal client

Goal: a member can do everyday forum and DM work from `fcuba` (CLI and TUI) without opening a browser.

API contract: https://fcuba.net/api/v1/openapi.json (check every field there, do not guess). Server source for reference
only, read-only: /data/projects/sermo (never change it). Message bodies are BB code, max 10000; titles max 150.

## Task 1: writing (CLI + TUI)
CLI, bodies read from stdin:
`new-thread <nodeId> <title>`, `reply <threadId>`, `edit <postId>`, `delete-post <postId>`, `delete-thread <threadId>`,
`send <conversationId>`, `new-chat <username> <title>`, `delete-message <messageId>`.
- Success prints the new/affected id (threads: also the web URL) and exits 0. Deletes are soft (DELETE routes).
- Server refusals (validation, flood, permission) show the server's message; exit 1. Fix: today a 403 is reported as an
  invalid API key; only 401 means that.
- Bodies and titles are JSON-escaped correctly (quotes, backslashes, newlines, control chars, UTF-8); empty, invalid
  UTF-8 or over-long input is refused before any request.
- A write is never retried automatically.
TUI:
- Thread view has a selected post (`n`/`p` move, marked visibly). `c` reply, `R` reply quoting the selected post (use
  Sermo's quote BB code), `e` edit it (starting from its BB source), `d` delete it (`s/n` confirmation; on the opening
  post it deletes the thread). Conversation view: `c` reply, `d` delete the selected message.
- Thread list: `c` new thread (prompts title). Chat list: `c` new chat (prompts recipient and title).
- Text is written in `$VISUAL`/`$EDITOR` (fallback `nano`, then `vi`) on a private temp file (0600). Empty or unchanged
  file cancels. Ask `¿Enviar? s/n` before sending. The terminal is restored for the editor and re-entered after.
- A draft is never lost: if sending fails or is declined, the file is kept and its path is shown; after success it is
  removed.
- After a write the screen reloads and shows the result.

## Task 2: everyday use
- Enter on an alert opens its thread, post (right page, post selected) or conversation; alerts are marked read.
- Enter on a search result opens the page that holds the matched post, with it selected.
- Root menu adds `[Recientes]` (latest active threads).
- Logged in: unread forums and threads are marked in lists; `u` in a thread list opens the thread at its first unread
  post; viewing a thread or conversation marks it read.
- An open conversation refreshes itself every 15 s (plain REST polling; no WebSocket).
- `g`/`G` top/bottom; position indicator on reading screens; post headers and unread marks in colour (none with
  `NO_COLOR`); the bottom line shows the keys that work on the current screen; `?` full help.

## Rules
- C11, no new dependencies, keep the existing module split, cyclomatic complexity <= 10 per function (split `tui.c` into
  more files where it helps). Server text stays sanitised (terminal controls, forged post headers).
- Tests: extend `tests/mock_server.py` and `tests/run.py` (CLI and PTY, fake `$EDITOR`) and `tests/test_unit.c`; write
  them first. `make`, `make lint`, `make test` green. README updated (Spanish, as today).
- No test may write to the real forum. No AI mentions in code or commits.

## Out of scope
WebSocket, attachments, reactions, polls, moderation other than delete, other platforms.
