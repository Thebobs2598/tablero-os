# TOS (Tablero OS) — guía para Claude Code

TOS es un sistema propio (sin Android) para un Samsung Galaxy J1 Ace (SM-J111M, Spreadtrum SC9830, kernel 3.10, pantalla 480x800).
Muestra el estado de Claude Code y de Vercel, deja aprobar permisos de Claude, tiene radio, temas, WiFi, capturas y un chat
que llega hasta aquí: muchas veces este mismo proyecto se modifica desde el propio teléfono a través de `pc/tos-puente.mjs`.
El usuario escribe en español: responde y comenta el código en español.

## Reglas que no se rompen

- **El repositorio es público.** Nunca subas datos sensibles: claves (`CLAVE_TELEFONO`, `CLAVE_PC`), WiFi, IPs, MAC, rutas
  personales, nombres de usuario, `base/secrets.h`, `pc/tos-puente.json`, imágenes `.img`/`.tar` ni binarios de Samsung.
  Antes de cada commit revisa `git diff --cached` buscando esos datos.
- **La base no se toca sin avisar.** `base/` va dentro del boot.img y solo se instala con Odin (cable y PC). Un error ahí
  deja el teléfono sin arrancar hasta reflashear. Casi todo se hace en la app, que se actualiza sola por internet.
- No escribas en las particiones de Android (SYSTEM y efs van en solo lectura). La memoria propia es la partición CACHE
  montada en `/persist` (`app/memoria.c`); escribe poco y siempre con archivo temporal + rename.

## Estructura

- `app/` — la app (lo que se ve). `app.c` es el bucle principal y las pantallas; módulos: `sonido.c` (ALSA con ioctl),
  `radio.c` (MP3 con minimp3), `temas.c` (temas y fondos), `memoria.c`, `captura.c` (fotos y video a Vercel Blob),
  `wifi.c` (wpa_supplicant + DHCP), `equipo.c` (botones, vibrador, batería, ahorro), `voz.c` (dictado por voz del chat).
- `common/` — gráficos (`gfx.c`, framebuffer, fuente Latin-1: solo se pueden dibujar caracteres hasta U+00FF), red
  (`net.c`, HTTPS con mbedTLS).
- `base/` — PID 1: dispositivos, WiFi, hora, descarga y supervisión de la app (OTA).
- `servidor/` — servidor en Vercel sin dependencias (Upstash Redis por REST). Se despliega solo al hacer push a `main`.
  Es **una sola función** (`api/tos.js`) porque el plan Hobby permite como mucho 12: `vercel.json` reescribe
  `/api/<ruta>` hacia ella y el código de cada ruta vive en `servidor/rutas/<ruta>.js` (registrarla en `api/tos.js`).
  No crees archivos nuevos dentro de `servidor/api/`.
  Cuida el consumo: cada llamada del teléfono debe costar un solo comando de Redis (usa `EVAL` si necesitas varios).
- `pc/` — puente entre el chat del TOS y Claude Code en la PC.
- `release/` — lo que descarga el teléfono (`manifest.txt` + `tablero-app`). Solo se cambia con `tools/publicar.sh`.

## Compilar, probar y publicar la app

Herramientas: Python 3 con `pip install ziglang`, mbedTLS 2.28 (`git clone -b v2.28.8 https://github.com/Mbed-TLS/mbedtls`),
y un `sh` (en Windows, Git Bash).

```sh
# compilar (sin SECRETS solo se compila la app, que es lo normal)
MBEDTLS=../mbedtls sh tools/build.sh
# publicar: sube APP_VERSION en app/app.c ANTES de compilar, luego
sh tools/publicar.sh
git add -A
git diff --cached      # revísalo antes de seguir: el repositorio es público (ver "Reglas que no se rompen")
# solo si no hay datos sensibles:
git commit -m "..." && git push      # el teléfono la instala en <= 5 min, o al tocar Más -> Buscar actualización
```

- Sube siempre `APP_VERSION` en `app/app.c` cuando publiques; si no cambia, el teléfono no se actualiza.
- La app nueva que se cierra en menos de 60 s se descarta y el teléfono vuelve a la anterior.
- Para ver una pantalla sin el teléfono: compila con `-DSIM` y gcc de la PC (escribe `/tmp/sim.ppm` en el primer
  dibujo). Las funciones de red se pueden simular con stubs.
- El servidor: `node --check servidor/api/*.js servidor/rutas/*.js` antes del push.
