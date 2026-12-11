#!/bin/sh
# Copia la app compilada a release/ y actualiza manifest.txt (la base del telefono lo revisa cada 5 min).
set -e
cd "$(dirname "$0")/.."
V=$(grep -o 'APP_VERSION "[^"]*"' app/app.c | cut -d'"' -f2)
cp build/tablero-app release/tablero-app
S=$(sha256sum release/tablero-app | cut -d' ' -f1)
printf 'version=%s\nsha256=%s\narchivo=tablero-app\n' "$V" "$S" > release/manifest.txt
cat release/manifest.txt
