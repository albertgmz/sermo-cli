# sermo_cli

A small terminal client for the fcuba.net forum, written in C11. HTTP and the terminal UI are our own;
TLS is a vendored mbedTLS. No curl, no ncurses.

## Requirements

- gcc or clang, make
- python3 (tests only)

## Build

    make            # -> build/sermo_cli

## Login

Reading the forum works without an account. Writing, alerts and chats need an API key from
<https://fcuba.net/account/api>:

    ./build/sermo_cli login     # paste the key when asked (not echoed)
    ./build/sermo_cli logout

The key is stored in `$XDG_CONFIG_HOME/sermo_cli/config` (or `~/.config/...`) with mode 0600.
`SERMO_CLI_BASE_URL` (or `base_url` in the config file) points the client at another server.

Security note: the key is sent only over `https://`, or over `http://` to a loopback host (`localhost`, `::1`,
`127.0.0.0/8`) for local tests. The key goes to whatever `https://` host the base URL names, so only point it at
a server you trust.

## Commands

    sermo_cli                       terminal UI (same as sermo_cli tui)
    sermo_cli whoami
    sermo_cli forums
    sermo_cli threads <nodeId>      [--page N] [--limit N]
    sermo_cli thread <threadId>     [--page N] [--limit N]
    sermo_cli search <query>
    sermo_cli alerts
    sermo_cli chats
    sermo_cli chat <conversationId> [--page N] [--limit N]

## Escribir

El texto (BB code, máximo 10000 caracteres; títulos, 150) se lee de la entrada estándar:

    sermo_cli new-thread <nodeId> <título>      < texto.txt
    sermo_cli reply <threadId>                  < texto.txt
    sermo_cli edit <postId>                     < texto.txt
    sermo_cli send <conversationId>             < texto.txt
    sermo_cli new-chat <usuario> <título>       < texto.txt
    sermo_cli delete-post <postId>
    sermo_cli delete-thread <threadId>
    sermo_cli delete-message <messageId>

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
| `?`                  | Ayuda completa; cualquier tecla la cierra (si no cabe, las de moverse la desplazan) |
| `u`                  | Abrir el hilo en el primer mensaje no leído                  |
| `n` `p`              | Seleccionar mensaje siguiente / anterior                     |
| `c`                  | Responder; hilo o chat nuevo en las listas                   |
| `R`                  | Responder citando el mensaje seleccionado                    |
| `e`                  | Editar el mensaje seleccionado (hilos)                       |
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

- `[Recientes]` muestra los 20 hilos con actividad más reciente de todos los foros
  (`GET /api/v1/thread-rankings?by=latestPosts`); funciona sin cuenta.
- Enter en un resultado de búsqueda abre la página del mensaje encontrado y lo deja seleccionado.
- Enter en una alerta abre su hilo, mensaje o conversación y la marca como leída. Las que apuntan a otra cosa
  (créditos, perfiles, recursos...) solo dan un aviso.
- Con clave, los foros e hilos sin leer llevan `*`; ver un hilo lo marca como leído, y una conversación cuando su último
  mensaje llega a verse en pantalla. Una conversación se abre en el primer mensaje sin leer (o en el último). Sin
  cuenta no hay marcas y no se escribe nada.
- La conversación abierta se actualiza sola cada 15 segundos (peticiones normales, sin WebSocket).
- En hilos y conversaciones el título indica las líneas visibles (`12-31 de 240`) de la página actual.

## Tests

    make test       # unit tests and CLI/TUI tests against a local mock server
    make lint       # strict warnings as errors
    make test-live  # guest checks against fcuba.net (needs network)

## Footprint

Measured on Linux x86-64: binary 778 KiB (796,968 bytes); resident memory of the UI on a thread screen about 4 MB
(guest, over HTTPS).

## Known limits

- Conversation messages cannot be edited or quoted; drafts kept after a failure are resent by hand.
- Requests are synchronous; the UI waits while "Cargando..." is shown (20 s timeout).
- The automatic refresh of a conversation follows new messages only when you are at the end of the last page.
- `[Recientes]` is a single page of 20 threads.
- No images or attachments, no mouse, no themes.
- `sermo_cli threads` leaves the date column empty when the server sends no `bumpedAt`.
