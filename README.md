# Tablero OS

Sistema mínimo (sin Android) para convertir un Samsung Galaxy J1 Ace (SM-J111M, Spreadtrum SC9830) en una pantalla de estado.

## Cómo funciona

- **Base** (`base/`): va dentro del `boot.img` y se flashea una sola vez con Odin. Usa el kernel original de Samsung, prepara la pantalla y el táctil, carga el firmware del WiFi con las herramientas que ya están en la partición de sistema (montada en solo lectura), se conecta, pone la hora y descarga la app.
- **App** (`app/`): el tablero en sí. La base revisa `release/manifest.txt` cada 5 minutos; si cambia la versión, descarga `release/tablero-app`, verifica su SHA-256 y la ejecuta. Si la versión nueva se cierra en menos de un minuto, vuelve a la anterior.

## Compilar

Necesitas `pip install ziglang` y mbedTLS 2.28 (`git clone -b v2.28.8 https://github.com/Mbed-TLS/mbedtls`).

```sh
MBEDTLS=ruta/a/mbedtls SECRETS=carpeta/con/secrets.h sh tools/build.sh
sh tools/publicar.sh            # actualiza release/ con la app nueva
sh tools/wpa/build_wpa.sh     # wpa_supplicant propio (HOSTAP=... LIBNL=...)
python3 tools/mkboot.py boot-original.img build/base cacert.pem salida.tar build/wpa_supplicant   # solo para la base
```

`secrets.h` (datos del WiFi) y el `boot.img` original de Samsung **no** se guardan en este repositorio.

## Volver a Android

Flashea en Odin (casilla AP) un `.tar` con el `boot.img` original del firmware. No se toca ninguna otra partición.

## Servidor de estado (`servidor/`)

Funciones de Vercel sin dependencias. Variables de entorno: `VERCEL_TOKEN`, `CLAVE_TELEFONO`, `CLAVE_PC`, y Upstash Redis conectado desde el Marketplace de Vercel (`KV_REST_API_URL`, `KV_REST_API_TOKEN`).

- `POST /api/claude` — recibe los hooks de Claude Code (clave `CLAVE_PC`).
- `GET /api/estado` — lo que lee el teléfono (clave `CLAVE_TELEFONO`).

La dirección del servidor va en `release/config.txt` (`servidor=...`). Las claves nunca se guardan en el repositorio.
