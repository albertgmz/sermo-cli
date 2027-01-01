# sermo

Cliente de terminal para [fcuba.net](https://fcuba.net), hecho en C. Lees, escribes y chateas en el foro sin abrir el
navegador, con una interfaz al estilo de las BBS. Gasta unos 4 MB de RAM.

    ╔═[ SERMO-CLI ]═══════════════════════[ FCUBA.NET ]═╗
    ╠═[ Tema: Hola ]═══════[ página 1 de 1 · 1-3 de 3 ]═╣
    ║┌─ #0 alice ─────────────────── 2026-01-02 03:04 ─┐║
    ║│ Hola mundo                                      │║
    ║└─────────────────────────────────────────────────┘║
    ╚═ [↑↓]Línea [n/p]Mensaje ══════════════════════════╝
     [?]Ayuda [r]Recargar [b]Atrás
    Comando: █

## Compilar

    git clone https://github.com/albertgmz/sermo-cli
    cd sermo-cli
    make
    ./build/sermo

Solo necesitas gcc o clang y GNU make (en los BSD, `gmake`). Está probado en Linux, FreeBSD, NetBSD y OpenBSD. Para
macOS compila, pero ahí no lo hemos ejecutado. Si lo quieres siempre a mano, copia `build/sermo` a una carpeta de tu
`PATH`.

## Entrar

Para leer no hace falta cuenta. Para escribir, ver tus alertas y chatear, sí:

    sermo login          usuario o correo, y contraseña
    sermo login --web    apruebas un código en el navegador (si entras con Google)
    sermo login --key    pegas una clave API de https://fcuba.net/account/api
    sermo logout

Desde la interfaz también puedes entrar, con la tecla `i`.

La contraseña no se guarda. Al entrar con ella o con `--web` se guarda un token que dura 90 días y aparece en la página
de seguridad de tu cuenta como `sermo-cli · <equipo>`. No sirve para moderar ni para cambiar los ajustes de la cuenta.
Si pierdes el equipo, cambia la contraseña o cierra todas las sesiones desde la web y deja de valer. Si habías puesto
una clave API, bórrala en `/account/api`.

El token y la clave API están en `~/.config/sermo/config` (o en `$XDG_CONFIG_HOME`), que solo puede leer tu usuario. Si
tienes los dos se usa el token, y `logout` borra primero el token.

## Órdenes

Sin nada más, `sermo` abre la interfaz. Para usarlo en scripts o ver algo rápido:

    sermo whoami
    sermo forums
    sermo threads <foro>
    sermo thread <hilo>
    sermo search <texto>
    sermo alerts
    sermo chats
    sermo chat <chat>
    sermo attachment <archivo> [--out RUTA]
    sermo open-attachment <archivo>

`<foro>`, `<hilo>` y los demás son los números que salen en los listados. `threads`, `thread` y `chat` aceptan
`--page N` y `--limit N`.

`attachment` descarga un adjunto sin pisar nunca un archivo que ya exista. `open-attachment` lo abre con el programa de
tu escritorio si es JPEG, PNG, GIF, WebP, MP4, WebM, MOV, MP3, M4A, Ogg, WAV o PDF. Lo demás se guarda sin abrirlo, y
también si el contenido no coincide con el tipo o no hay escritorio (por SSH, por ejemplo). Lo que abres deja una copia
en `~/.cache/sermo`; las de más de un día se borran la siguiente vez que abres otro.

Lo que escribes se lee de la entrada estándar, en BB code:

    sermo new-thread <foro> <título>     < texto.txt
    sermo reply <hilo>                   < texto.txt
    sermo edit <mensaje>                 < texto.txt
    sermo new-chat <usuario> <título>    < texto.txt
    sermo send <chat>                    < texto.txt
    sermo edit-message <mensaje>         < texto.txt
    sermo delete-post <mensaje>
    sermo delete-thread <hilo>
    sermo delete-message <mensaje>

Los `delete` no piden confirmación. Si se corta la conexión al enviar, mira si el mensaje llegó antes de repetirlo: el
programa no reintenta solo.

## Teclas

| Tecla                 | Qué hace                                                                     |
|-----------------------|------------------------------------------------------------------------------|
| flechas, `j` `k`      | moverse una línea                                                            |
| AvPág, RePág, Espacio | moverse una pantalla                                                         |
| `g` `G`               | principio, final                                                             |
| Enter                 | abrir                                                                        |
| Esc, `b`              | volver                                                                       |
| `q`                   | volver; en la lista de foros, salir                                          |
| `<` `>`               | página anterior, siguiente                                                   |
| `/`                   | buscar (en la lista de foros)                                                |
| `u`                   | en los hilos de un foro o en Recientes, abrir por el primer mensaje sin leer |
| `n` `p`               | elegir el mensaje siguiente, anterior                                        |
| `o`                   | abrir los adjuntos del mensaje elegido                                       |
| `c`                   | responder; hilo nuevo dentro de un foro, chat nuevo en la lista de chats     |
| `R` `e`               | citar, editar el mensaje elegido                                             |
| `d`                   | borrarlo; si es el primero, se borra el hilo entero                          |
| `r`                   | recargar                                                                     |
| `i`                   | entrar con tu cuenta                                                         |
| `?`                   | ayuda                                                                        |

Los mensajes se escriben en tu editor (`$VISUAL`, `$EDITOR`, `nano` o `vi`). Para cancelar, sal sin cambiar nada o deja
el archivo vacío. Si falla el envío, el borrador se conserva y se te dice dónde está.

Si usas Vim, pon `set nomodeline` en tu `~/.vimrc`: al citar o editar abres texto que ha escrito otra persona.

Los hilos y chats sin leer llevan un `*`. El chat abierto se actualiza cada 15 segundos. Hace falta una terminal UTF-8,
mejor de 80x24 o más, y con `NO_COLOR` sale sin colores.

## Otro servidor

`SERMO_BASE_URL` apunta el programa a otro foro con Sermo:

    SERMO_BASE_URL=http://localhost:3000 sermo

Hazlo solo con un servidor en el que confíes: si entras, recibe tu contraseña o tu clave. Lo que ya tengas guardado se
usa solo con el servidor que lo dio, y nada de eso viaja por `http://` salvo a tu propia máquina.

## Pruebas

    make test         pruebas contra un servidor local de mentira (necesita python3)
    make lint         compila con todos los avisos como errores
    make test-live    lee fcuba.net como invitado

## Lo que no hace

No muestra imágenes dentro de la terminal, no sube adjuntos y no usa el ratón. Tampoco se puede cancelar una descarga a
medias desde la interfaz.

El TLS es [mbedTLS](https://github.com/Mbed-TLS/mbedtls), incluido en `third_party/`.
