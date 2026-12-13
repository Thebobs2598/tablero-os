#!/bin/sh
# Compila base y app para ARMv7 (musl, estatico) con zig.  Requiere: pip install ziglang
# MBEDTLS: carpeta con mbedTLS v2.28 (git clone -b v2.28.8 https://github.com/Mbed-TLS/mbedtls)
# SECRETS: carpeta con secrets.h (ver base/secrets.h.ejemplo). Nunca se sube al repo.
set -e
cd "$(dirname "$0")/.."
: "${MBEDTLS:=../mbedtls}" "${SECRETS:=base}"
CC="python3 -m ziglang cc -target arm-linux-musleabihf -mcpu=cortex_a7 -Os"
mkdir -p build/mbed
if [ ! -f build/mbed/libmbed.a ]; then
  for f in "$MBEDTLS"/library/*.c; do $CC -I"$MBEDTLS/include" -c "$f" -o build/mbed/$(basename "$f" .c).o; done
  python3 -m ziglang ar rcs build/mbed/libmbed.a build/mbed/*.o
fi
COMMON="common/gfx.c common/net.c -I$MBEDTLS/include build/mbed/libmbed.a -static -s"
$CC -o build/tablero-app app/app.c app/equipo.c app/sonido.c app/radio.c app/temas.c app/memoria.c app/captura.c app/wifi.c app/voz.c $COMMON
if [ -f "$SECRETS/secrets.h" ]; then $CC -I"$SECRETS" -o build/base base/base.c $COMMON; fi
echo "compilado en build/"
