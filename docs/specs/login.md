# Sign in from the client with username and password

Goal: a member signs in inside `sermo` (command line or the open terminal interface, also when it was opened as
a guest) with username and password, with no browser and without touching their API key.

API contract: "Device login for terminal clients" in `docs/api.md` of the Sermo source (read-only reference) and
https://fcuba.net/api/v1/openapi.json. The client id stays `sermo-cli`; the server accepts no other.

## How it works
The password opens a short browser-like session, which approves the client's own device code and is then closed.
What is saved is the device token (90 days, member permissions only), never the password nor the session cookie.

1. `POST /api/auth/sign-in/username` `{username, password, rememberMe:false}`, or `/sign-in/email`
   `{email, ...}` when the name has an `@`. Keep the `Set-Cookie` pairs.
2. `POST /api/auth/device/code` `{client_id:"sermo-cli"}`.
3. `GET /api/auth/device?user_code=<code>` with the cookie (claims the code; approving fails without it).
4. `POST /api/auth/device/approve` `{userCode}` with the cookie.
5. `POST /api/auth/device/token` `{grant_type, device_code, client_id}`: `access_token`.
6. `POST /api/auth/sign-out` with the cookie, always once step 1 worked, also when 2-5 failed.
7. `GET /api/v1/me` with the token: the name to greet. Only then save.

Requests that carry the cookie send `Origin: <origin of base_url>`. Steps 2 and 5 send
`User-Agent: sermo-cli/<version> (<os>/<arch>; <hostname>)`, the name shown in the member's security page.

## Acceptance criteria
Command line
- `sermo login` asks `Usuario o correo:` and `Contraseña:` (not echoed), then prints `Sesión iniciada como X`.
  Without a terminal it reads the two lines from stdin.
- `sermo login --web` shows the address and the code and waits for the approval, polling at the server's
  `interval` (`slow_down` adds 5 s). For members who sign in with Google and have no password. Ctrl+C leaves.
- `sermo login --key` is today's API key login.
- `sermo logout` ends the login on the server (`POST /api/v1/me/device-login/sign-out`) and deletes the token. A
  saved API key stays and the message says so; `logout` with only a key deletes the key, as today. If the server
  cannot be reached the token is deleted here anyway and the message says it may still be open there.

Terminal interface
- `i` asks for the username and then the password in the prompt line (drawn as `*`), on any screen. On success
  it stays on the same screen, loaded again as the member (unread marks, Alertas, Chats, writing). Esc cancels.
  On failure the error is shown and the guest goes on reading.
- Guests see `i entrar` in the key bar, and the messages that asked for an API key say `Pulsa i para entrar`.
  An ended or expired login says so and `i` signs in again.

Credentials
- The config file holds `token=` beside `api_key=`; the token is used when both exist. Signing in with a
  password or `--web` never changes `api_key`; `login --key` drops the token. A login that replaces another one
  ends the old one on the server (best effort).
- The password is never saved, never an argument or environment variable, never in a message, and its buffers
  (typed line, JSON body, request) are wiped. Password, cookie and token are refused over `http://` except to
  loopback, like the key today. Cookies are never sent to another host.
- A credential belongs to the server that gave it. The file holds `token_server=` and `api_key_server=` beside each
  one, and a credential whose server is not the one in use (`SERMO_BASE_URL`, else `base_url`, else the default) is
  ignored: never sent, never ended, never deleted. Trailing slashes do not count. A file from before, without those
  lines, belongs to its `base_url`, or to the default server. A `SERMO_BASE_URL` of 256 characters or more is an error.
- Once the password is accepted (or, with `--web`, once a token is asked for; or while `--key` saves the key), Ctrl+C,
  SIGTERM and SIGHUP wait until the login is saved or ended, so that no session or token is left behind. They still
  work while waiting for `--web`.
- The server's `interval` is taken as 1 to 60 seconds and `expires_in` as 1 to 1800.
- Messages in Spanish: wrong name or password (without saying which), 429, banned account, unconfirmed email. A
  `TURNSTILE_*` answer says the forum asks for a check that needs the browser: `sermo login --web`.

## Tests (first, against `tests/mock_server.py`)
The mock enforces cookie, `Origin`, client id and claim-before-approve. Cover: both sign-in forms, each error, the
session closed after success and after a failure in the middle, nothing saved on failure, `api_key` untouched,
logout with token / key / both / no network, `--web` (pending, slow_down, denied, expired), PTY login as a guest
from a thread and from the forum list, Esc, password not on screen nor in the config file.

## Out of scope
Registration, password reset, several accounts, staff permissions (the server gives a device login none),
renewing the token by itself.

## Files
`src/main.c`, `src/config.*`, `src/http.*`, `src/api.*`, new `src/login.*`, `src/tui.c`, `src/tui_draw.c`,
`src/tui_screen.h`, tests, README. Starts from main after improvements A-E are merged (same files).
