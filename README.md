# sermo

A small terminal client for the fcuba.net forum, written in C11. HTTP and the terminal UI are our own;
TLS is a vendored mbedTLS. No curl, no ncurses.

## Requirements

- Linux, FreeBSD, NetBSD or OpenBSD (it also compiles for macOS, where it has not been run)
- gcc or clang, GNU make (`gmake` on the BSDs)
- python3 (tests only)

## Build

    make            # -> build/sermo

## Login

Reading the forum works without an account. Writing, alerts and chats need you to sign in, in one of three ways:

    ./build/sermo login         # username or email, then password (not echoed)
    ./build/sermo login --web   # approve a code in the browser; for accounts that sign in with Google
    ./build/sermo login --key   # paste an API key from https://fcuba.net/account/api
    ./build/sermo logout

Without a terminal, `login` reads two lines from standard input (name and password) and `login --key` one.
In the terminal UI, `i` asks for the name and password.

With a password or `--web` the client gets its own device token; the password is not kept, and the session opened
to approve the token is closed at once. The token is listed in your account's security page as
`sermo-cli · <host>`, lasts 90 days and ends with `logout`, a password change, "sign out everywhere" or a ban.
A device login only has a member's permissions: no staff powers, and account settings and new terms have to be
handled in the browser.

The token (`token=`) and the API key (`api_key=`) are stored in `$XDG_CONFIG_HOME/sermo/config` (or
`~/.config/...`) with mode 0600. With both, the token is used. `logout` ends and deletes the device login and keeps
the API key; with only a key, it deletes the key. `login --key` replaces a device login.
`SERMO_BASE_URL` (or `base_url` in the config file) points the client at another server. Each credential is used only
with the server that gave it (`token_server=`, `api_key_server=`), so on another one you sign in again.

Security note: the password, the token and the key are sent only over `https://`, or over `http://` to a loopback
host (`localhost`, `::1`, `127.0.0.0/8`) for local tests. They go to whatever `https://` host the base URL names, so
only point it at a server you trust.

## Commands

    sermo                       terminal UI (same as sermo tui)
    sermo whoami
    sermo forums
    sermo threads <nodeId>      [--page N] [--limit N]
    sermo thread <threadId>     [--page N] [--limit N]
    sermo search <query>
    sermo alerts
    sermo chats
    sermo chat <conversationId> [--page N] [--limit N]
    sermo attachment <fileId>   [--out PATH]
    sermo open-attachment <fileId>

`thread` y `chat` muestran una línea por adjunto (`Adjunto 191937: foto.jpg (184 KB)`) y no descargan nada.
`attachment` guarda el archivo en el directorio actual (`foto-1.jpg`, `foto-2.jpg`... si el nombre está ocupado) o en
`PATH`, sin sobrescribir nunca, e imprime dónde. `open-attachment` abre imágenes (JPEG, PNG, GIF, WebP), vídeo (MP4,
WebM, QuickTime), audio (MP3, M4A, Ogg, WAV) y PDF con `xdg-open` (`open` en macOS) desde una copia en
`$XDG_CACHE_HOME/sermo` (o `~/.cache/sermo`), que se borra pasado un día en la siguiente apertura. Cualquier otro tipo
(también el texto), un archivo cuyos primeros bytes no son los de su tipo, o sin sesión gráfica, se guarda y no se abre.

## Escribir

El texto (BB code, máximo 10000 caracteres; títulos, 150) se lee de la entrada estándar:

    sermo new-thread <nodeId> <título>      < texto.txt
    sermo reply <threadId>                  < texto.txt
    sermo edit <postId>                     < texto.txt
    sermo send <conversationId>             < texto.txt
    sermo edit-message <messageId>          < texto.txt
    sermo new-chat <usuario> <título>       < texto.txt
    sermo delete-post <postId>
    sermo delete-thread <threadId>
    sermo delete-message <messageId>

Si va bien se imprime el id (en los hilos, también su dirección web). Los borrados son reversibles en el servidor y
no piden confirmación en la línea de órdenes. Si el servidor rechaza algo se muestra su mensaje y se sale con 1.
Nunca se reintenta un envío: tras un error de conexión, comprueba si llegó antes de repetirlo.

En la interfaz, el texto se escribe en `$VISUAL` o `$EDITOR` (si no, `nano` o `vi`) sobre un archivo temporal privado.
Un archivo vacío o sin cambios cancela, y antes de enviar se pregunta `¿Enviar? s/n`. Si no se envía, el borrador se
conserva y se muestra su ruta.

Nota de seguridad: al citar o editar, el editor abre texto escrito por otras personas, que puede traer *modelines*.
Desactívalos en tu editor: en Vim, `set nomodeline` en `~/.vimrc`, o `EDITOR="vim --cmd 'set nomodeline' -c 'set nomodeline'"`.
El borrador se crea en `$TMPDIR` (en `/tmp` si cualquiera puede escribir en él sin bit *sticky*) y solo se lee si sigue
siendo un archivo privado tuyo.

## Terminal UI keys

| Key                  | Action                                                       |
|----------------------|--------------------------------------------------------------|
| Up/Down, `k`/`j`     | Move or scroll one line                                      |
| PgUp, PgDn, Space    | Scroll one screen                                            |
| `g` / `G`            | Ir al principio / al final                                   |
| Enter                | Open (`[Recientes]`, `[Alertas]` and `[Chats]` are on top)   |
| Esc, `b`             | Back                                                         |
| `q`                  | Back; quit on the forum list                                 |
| `<` `>`              | Previous / next page                                         |
| `/`                  | Search (from the forum list)                                 |
| `r`                  | Reload                                                       |
| `i`                  | Entrar con usuario y contraseña; `Esc` cancela               |
| `?`                  | Ayuda completa; cualquier tecla la cierra (si no cabe, las de moverse la desplazan) |
| `u`                  | Abrir el hilo en el primer mensaje no leído                  |
| `n` `p`              | Seleccionar mensaje siguiente / anterior                     |
| `o`                  | Abrir los adjuntos del mensaje, uno por pulsación (sin sesión gráfica, al directorio personal) |
| `c`                  | Responder; hilo o chat nuevo en las listas                   |
| `R`                  | Responder citando el mensaje seleccionado (hilos y chats)    |
| `e`                  | Editar el mensaje seleccionado (en chats, solo los tuyos)    |
| `d`                  | Borrar el seleccionado (`s/n`); si es el primero, el hilo    |

Las teclas que sirven en la pantalla actual se ven siempre: las de moverse en el borde inferior del marco y las demás
en la barra azul. La última línea es la de órdenes: avisos, preguntas y lo que escribes.

## Aspecto

La interfaz imita a las BBS de los 80 y 90: marcos dobles, 16 colores y barra de selección.

    ╔═[ SERMO-CLI ]═══════════════════════[ FCUBA.NET ]═╗
    ╠═[ Tema: Hola ]═══════[ página 1 de 1 · 1-3 de 3 ]═╣
    ║┌─ #0 alice ─────────────────── 2026-01-02 03:04 ─┐║
    ║│ Hola mundo                                      │║
    ║└─────────────────────────────────────────────────┘║
    ╚═ [↑↓]Línea [n/p]Mensaje ══════════════════════════╝
     [?]Ayuda [r]Recargar [b]Atrás
    Comando: █

- Necesita una terminal UTF-8. Está pensada para 80x24 o más; con menos sitio desaparecen primero el logotipo, luego
  los nombres de las columnas y, por debajo de 40 columnas o 10 filas, los marcos.
- Con `NO_COLOR` (con cualquier valor) no se emite ningún color: quedan los marcos, y lo seleccionado va en vídeo inverso.

## Uso diario

- `[Recientes]` muestra los hilos con actividad más reciente de todos los foros, en páginas de 20 que se recorren
  con `<` y `>` (`GET /api/v1/feed?scope=latest`; las publicaciones de muro no se listan, así que una página puede
  traer menos de 20); funciona sin cuenta. También salen los foros que hayas ocultado en la web.
- Enter en un resultado de búsqueda abre la página del mensaje encontrado y lo deja seleccionado.
- Enter en una alerta abre su hilo, mensaje o conversación y la marca como leída. Las que apuntan a otra cosa
  (créditos, perfiles, recursos...) solo dan un aviso.
- Con la sesión iniciada, los foros e hilos sin leer llevan `*`; ver un hilo lo marca como leído, y una conversación cuando su último
  mensaje llega a verse en pantalla. Una conversación se abre en el primer mensaje sin leer (o en el último). Sin
  cuenta no hay marcas y no se escribe nada.
- La conversación abierta se actualiza sola cada 15 segundos (peticiones normales, sin WebSocket).
- Si llegan mensajes mientras lees más arriba, no se mueve la pantalla ni se marcan como leídos: la línea de órdenes
  avisa con `[N mensajes nuevos ↓]` hasta que llegas al final.
- En hilos y conversaciones el título indica las líneas visibles (`12-31 de 240`) de la página actual.

## Tests

    make test       # unit tests and CLI/TUI tests against a local mock server
    make lint       # strict warnings as errors
    make test-live  # guest checks against fcuba.net (needs network)

## Footprint

Measured on Linux x86-64: binary 802 KiB (821,544 bytes); resident memory of the UI on a thread screen about 4 MB
(guest, over HTTPS).

## Known limits

- Drafts kept after a failure are resent by hand.
- Requests are synchronous; the UI waits while "Cargando..." is shown (20 s timeout).
- The automatic refresh of a conversation follows new messages only when you are at the end of the last page.
- No inline images, no uploading attachments, no mouse, no themes.
- A download cannot be cancelled from the terminal UI, which waits for it to finish.
- The new-message count is the change in the conversation's `messageCount`, so a message deleted in the same
  interval hides one.
