#!/bin/sh
# Compila wpa_supplicant (hostap 2.9, codigo abierto) estatico para ARMv7, sin nada de Android.
# HOSTAP: carpeta de hostap_2_9   LIBNL: carpeta de libnl 3.9 (thom311/libnl, tag libnl3_9_0)
set -e
cd "$(dirname "$0")"
: "${HOSTAP:?}" "${LIBNL:?}"
OUT=../../build/wpa; mkdir -p $OUT/obj $OUT/nl $OUT/gen/netlink
CC="python3 -m ziglang cc -target arm-linux-musleabihf -mcpu=cortex_a7 -Os -w"
cp libnl-config.h $OUT/gen/config.h
sed -e 's/@PACKAGE_STRING@/libnl 3.9.0/;s/@PACKAGE_VERSION@/3.9.0/;s/@MAJ_VERSION@/3/;s/@MIN_VERSION@/9/;s/@MIC_VERSION@/0/;s/@LT_CURRENT@/226/;s/@LT_REVISION@/0/;s/@LT_AGE@/26/' \
  "$LIBNL/include/netlink/version.h.in" > $OUT/gen/netlink/version.h
for f in addr attr cache cache_mngr cache_mngt data error handlers hash hashtable msg nl object socket utils version mpls genl/ctrl genl/family genl/genl genl/mngt; do
  $CC -I$OUT/gen -I"$LIBNL/include" -I"$LIBNL/lib" -c "$LIBNL/lib/$f.c" -o $OUT/nl/$(echo $f | tr / _).o
done
DEFS="-DCONFIG_DRIVER_NL80211 -DCONFIG_LIBNL32 -DCONFIG_LIBNL20 -DCONFIG_DRIVER_WEXT -DCONFIG_CTRL_IFACE -DCONFIG_CTRL_IFACE_UNIX -DCONFIG_SME -DCONFIG_CRYPTO_INTERNAL -DCONFIG_NO_RADIUS -DCONFIG_NO_ACCOUNTING -DCONFIG_NO_VLAN -DCONFIG_SHA256 -DCONFIG_NO_CONFIG_BLOBS -DCONFIG_BACKEND_FILE -DCONFIG_NO_RANDOM_POOL -DCONFIG_RFKILL"
INC="-I$HOSTAP/src -I$HOSTAP/src/utils -I$HOSTAP/wpa_supplicant -I$LIBNL/include -I$OUT/gen"
for f in $(cat fuentes.txt); do $CC $DEFS $INC -c "$HOSTAP/$f" -o $OUT/obj/$(echo $f | tr / _ | sed 's/\.c$/.o/'); done
$CC -c stubs.c -o $OUT/obj/stubs.o
$CC -static -s -o ../../build/wpa_supplicant $OUT/obj/*.o $OUT/nl/*.o
echo "listo: build/wpa_supplicant"
