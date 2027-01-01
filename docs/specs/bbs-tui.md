# BBS-style terminal UI

Goal: restyle the whole TUI so it looks and feels like a classic 1980s/90s bulletin board system (Wildcat!,
Telegard, Renegade, RBBS, WWIV) while keeping every existing screen, key, network call and behaviour unchanged
(reading, writing, editor, alerts, search, chats, polling, unread marks, help, NO_COLOR).

## Look and feel
- Full-screen panels drawn with UTF-8 box-drawing characters (double line for outer frames, single line inside),
  CP437/ANSI feel, 16-colour CGA/EGA palette only (SGR 30-37 / 40-47, bold, reverse, reset). No 256-colour or
  truecolour escapes, no new dependencies, no images.
- Top banner: classic BBS header box with the board name (`SERMO-CLI` / `FCUBA.NET`), a compact ASCII/CP437
  atlas-style banner or framed title that fits 80 columns, and a status row (user handle or `Invitado`, unread
  indicator, screen name, page/position).
- Menu bar in BBS style: a bracketed hotkey line (like `[F]oros  [R]ecientes  [A]lertas  [C]hats  [/]Buscar  [?]Ayuda`)
  showing the actions of the current screen; the existing keys keep working exactly as today.
- Content panel with a titled border (`╔═ Tema: ... ═╗`), light-bar selection (cyan/black or reverse),
  numbered/bulleted rows with aligned columns, bold yellow `*` unread marks, dotted or single-line separators.
  Lists, threads (posts), conversations, alerts and help all live inside the framed layout.
- Post/conversation rendering: each message inside a classic frame or band such as `╭─ #1 Foros Cuba · date ─╮`
  (or `╔═ ... ═╗`) with the header in highlight colour, quoted lines styled (e.g. cyan/green `│> ...` or `> ...`
  with cyan), code blocks distinct. Text stays wrapped inside the inner width; the 1 MiB per-post cap and all
  sanitising stay.
- Bottom status line: context keys in inverse video, plus a prominent message/prompt line (`¿Enviar? s/n`,
  `Buscar: `, errors, `Borrador: ...`) like a BBS prompt. `?` opens a framed full-screen help panel (any key
  closes).
- NO_COLOR (set and non-empty): no colour SGR at all (no 30-37/40-47/1-6 colour); reverse video for the
  selection/title bars and the box drawing stay. Colour must never be the only way to read something.

## Constraints
- Pure ANSI output already used plus SGR colour codes; terminal restored on every exit path (unchanged).
- Works from 80x24 up to large terminals; resize redraws correctly; on very short or narrow terminals the frame
  degrades gracefully (drop banner/rows, keep content and keys readable); never write past the last column/row.
- UTF-8 content with accents, emoji and wide characters must not break box borders or column alignment
  (existing width helpers). Server text stays sanitised (no escape/control injection; forged post headers stay
  neutralised).
- Key bar must still list every key that works on the current screen at 80 columns.
- Keep memory low (RSS around 4 MB, no big extra buffers), binary size in the same ballpark, no new deps,
  C11, cyclomatic complexity <= 10 per function, cognitive <= 15; keep the module split (tui_draw.c and helpers);
  English code and comments, no AI traces.
- Tests first for new pure helpers (layout/frame/colour helpers) and PTY tests for the visuals. Existing PTY tests
  assert text and an allowed-escape list: update them to the new visuals while keeping every functional
  assertion (navigation, writing, drafts, polling, alerts, search, unread marks, NO_COLOR, signals). Never weaken
  a test; add checks for: frame/box drawing present at 80x24, NO_COLOR emits no colour SGR, resize small/large,
  emoji does not break borders, help panel closes with any key, key bar shows all working keys at 80 columns.
- `make`, `make lint`, `make test`, `make test-live` green; README updated (Spanish; short style section with a
  small ASCII sketch is fine). Do not commit or push; do not touch the Sermo repo, production or the real forum.

## Proof
tmux captures (text and escape-allowed check) at 80x24 and 100x30 for Foros, Hilos, Tema, Conversación, Ayuda
and a confirm prompt, plus RSS/binary size.
