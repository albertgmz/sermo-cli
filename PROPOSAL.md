# fcuba_minimal — propuesta (nada construido; espera aprobación del dueño)

## Qué es
Un cliente nativo para fcuba.net escrito en C, con la menor RAM posible, para Linux, BSD, Windows,
macOS y BASIC-OS. No es un navegador ni Electron: habla solo con la API de Sermo y dibuja texto,
hilos, mensajes y avisos.

## Qué hace la primera versión
- Entrar con la cuenta de fcuba.net con una clave API que el miembro crea en `/account/api` y pega
  una vez en la app (se guarda en un archivo local solo legible por su dueño). El alta, la
  contraseña, la verificación por correo y crear la clave siguen en la web (Turnstile, `Origin`).
- Leer: foros, últimos/hot, lista de hilos, hilos con páginas, búsqueda, notificaciones y mensajes
  directos (lista y conversación).
- Escribir: responder, crear hilo, editar lo propio, marcar leído, enviar mensajes (los chats usan
  el WebSocket de la API).
- El HTML que ya devuelve la API se convierte en texto con formato (citas, código, enlaces,
  listas). Imágenes y vídeos apagados y ni se descargan.
- Fuera de la v1: tienda, créditos, encuestas, subir fotos, administración/moderación, editor
  visual, y avisos con la app cerrada (se refresca mientras está abierta).

## Cómo se divide
- **Núcleo en C** (sin cosas del sistema): HTTP/1.1, TLS, JSON, modelo del foro, sesión, caché de
  pantallas y conversor HTML→lista de dibujo. Una conexión a la vez, buffers fijos, sin hilos.
- **Interfaz fina por sistema**: dibuja la lista que le da el núcleo y traduce teclas/ratón a
  acciones. Primero la de terminal (ANSI, teclado); después una nativa por sistema.

## Librerías
| Pieza | Elección | Motivo |
| --- | --- | --- |
| TLS | mbedTLS 3.6 LTS con certificados raíz de Mozilla incrustados. En BASIC-OS no: su módulo BN ya hace HTTPS con los suyos | un solo código para los 4 sistemas; ~60–120 KB de RAM por conexión |
| HTTP/1.1 y WebSocket | propios (~500 y ~200 líneas) sobre TLS | libcurl pesa y arrastra dependencias |
| JSON | jsmn (una cabecera) o parser propio | cero reservas |
| GUI | ninguna compartida: terminal (termios/ANSI), Windows Win32 GDI, Linux/BSD X11+Xft, macOS Cocoa, BASIC-OS WTK (su kit de ventanas en C) | sin GTK/Qt/Electron; WTK ya es del SO |
| Compilador | C11; gcc/clang; `bos-gcc` para BASIC-OS (solo x86-64) | |

## Lo que la API ya da y lo que falta (OpenAPI en vivo, versión 0.1.497)
Ya da: REST `/api/v1` (415 rutas) para nodos, hilos, posts con paginación y `afterPosition` para
pedir solo lo nuevo, búsqueda, conversaciones y mensajes, notificaciones, `me`, vigilados,
marcadores, miembros, perfiles y subida de archivos; `Authorization: Bearer <clave API>`;
WebSocket `/api/v1/realtime` para chats (mensajes, escribiendo, leído); OpenAPI público.

Falta o no encaja del todo:
1. El login por dispositivo (OAuth) solo acepta `client_id=sermo-cli`. Un cliente nuevo no puede
   usarlo: o se pega la clave API (sin tocar Sermo) o el equipo de Sermo añade un cliente
   `fcuba_minimal` (cambio pequeño, pero es otro repo y equipo).
2. Tiempo real solo para chats; respuestas nuevas y notificaciones van por polling (pide
   peticiones y no es instantáneo).
3. Sin push nativo: Sermo solo tiene Web Push (VAPID + JS). Sin avisos con la app cerrada.
4. No hay texto plano por post: sí `bodyHtml` ya renderizado (leer) y BB code (editar), así que
   el cliente necesita su conversor de un subconjunto seguro de HTML.
5. Cuenta (alta con Turnstile, correos, contraseña, crear la clave, aceptar términos nuevos) solo
   por web. La app asume cuenta existente con términos aceptados.
6. Límites: unos 300 lecturas/min, 60 escrituras/min y 30 búsquedas/min por clave/miembro.

## RAM esperada (estimada; se mide en la fase 1)
- Terminal: 2–4 MB
- Windows (Win32): 8–15 MB
- Linux/BSD (X11+Xft): 10–20 MB
- macOS (Cocoa): 20–35 MB (lo pone el sistema)
- BASIC-OS: la app ~1–2 MB, pero su red BN reserva un banco grande (~180 MB de RAM libre, según
  la documentación del SO; limitación suya, no del cliente)
- (La web en un navegador suele ocupar 150–400 MB.)

## Fases (días de trabajo del equipo)
1. Núcleo + interfaz de terminal (leer, entrar con clave): 2–3 días. Prueba contra fcuba.net y
   medida de RAM.
2. Escribir: responder, crear hilo, editar, mensajes con WebSocket, notificaciones por polling:
   2–3 días.
3. Windows nativa (Win32): 3–4 días.
4. Linux/BSD nativa (X11+Xft): 3–4 días.
5. macOS nativa (Cocoa): 3–4 días.
6. BASIC-OS nativa (WTK + BN, probada en QEMU): 2–3 días. No bloquea al resto.
Total: unos 13–20 días.

## Recomendación
- **A (recomendada):** aprobar la v1 con clave API y empezar por la fase 1 (núcleo + terminal).
  Da algo usable en Linux, BSD, macOS y Windows en 2–3 días y mide la RAM real antes de invertir
  en las interfaces gráficas. Luego Windows, Linux/BSD, macOS y BASIC-OS.
- **B:** empezar directo por una gráfica (Windows); se ve antes, pero tarda más en servir en todas
  partes y no mide la RAM primero.

No recomiendo tocar Sermo por el login por dispositivo ahora; si luego molesta pegar la clave se
pide a su equipo.
