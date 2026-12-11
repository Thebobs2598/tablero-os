#!/usr/bin/env python3
"""Arma el boot.img de Tablero OS a partir del boot.img ORIGINAL de Samsung (SM-J111M).
Usa el kernel y el device tree originales; reemplaza solo el ramdisk por el nuestro.
El driver WiFi (sprdwl.ko) se copia del ramdisk original. Nada de Samsung se guarda en el repo.
Uso: mkboot.py boot-original.img build/base certs.pem salida.tar
"""
import gzip, struct, math, hashlib, tarfile, io, time, sys
stock, init, certs, out = sys.argv[1:5]
wpa = sys.argv[5] if len(sys.argv) > 5 else None
ps = 2048; pg = lambda n: math.ceil(n / ps) * ps
st = open(stock, 'rb').read()
hdr = bytearray(st[:ps]); ks, rs, ss, dts = [struct.unpack('<I', hdr[o:o + 4])[0] for o in (8, 16, 24, 40)]
kern = st[ps:ps + ks]; rd_old = st[ps + pg(ks):ps + pg(ks) + rs]; dt = st[ps + pg(ks) + pg(rs) + pg(ss):][:dts]
assert dt[:4] == b'SPRD', 'este no parece el boot.img del SM-J111M'
# extraer sprdwl.ko del ramdisk original (cpio newc)
d = gzip.decompress(rd_old); i = 0; wifi = None
while True:
    f = [int(d[i + 6 + 8 * k:i + 14 + 8 * k], 16) for k in range(13)]
    name = d[i + 110:i + 110 + f[11] - 1].decode(); i = (i + 110 + f[11] + 3) & ~3
    data = d[i:i + f[6]]; i = (i + f[6] + 3) & ~3
    if name == 'TRAILER!!!': break
    if name.endswith('sprdwl.ko'): wifi = data
assert wifi, 'no encontre sprdwl.ko en el boot.img original'
def newc(entries):
    o = b''; ino = 1
    for name, mode, data in entries + [('TRAILER!!!', 0, b'')]:
        nb = name.encode() + b'\0'
        h = '070701' + ''.join('%08X' % v for v in [ino, mode, 0, 0, 1, int(time.time()), len(data), 0, 0, 0, 0, len(nb), 0])
        o += h.encode() + nb; o += b'\0' * ((-len(o)) % 4); o += data; o += b'\0' * ((-len(o)) % 4); ino += 1
    return o
dirs = ['dev', 'proc', 'sys', 'tmp', 'lib', 'lib/modules', 'system', 'efs', 'data', 'productinfo', 'ssl']
ents = [(x, 0o40755, b'') for x in dirs]
ents += [('init', 0o100755, open(init, 'rb').read()), ('lib/modules/sprdwl.ko', 0o100644, wifi),
         ('ssl/cert.pem', 0o100644, open(certs, 'rb').read())]
if wpa:
    ents += [('bin', 0o40755, b''), ('bin/wpa_supplicant', 0o100755, open(wpa, 'rb').read())]
rd = gzip.compress(newc(ents), 9)
struct.pack_into('<I', hdr, 16, len(rd))
sha = hashlib.sha1()
for b in (kern, rd, b'', dt): sha.update(b); sha.update(struct.pack('<I', len(b)))
hdr[576:608] = sha.digest() + b'\0' * 12
pad = lambda b: b + b'\0' * ((-len(b)) % ps)
img = bytes(hdr) + pad(kern) + pad(rd) + pad(dt) + b'SEANDROIDENFORCE'
ti = tarfile.TarInfo('boot.img'); ti.size = len(img); ti.mtime = int(time.time()); ti.mode = 0o644
with tarfile.open(out, 'w', format=tarfile.USTAR_FORMAT) as t: t.addfile(ti, io.BytesIO(img))
print('listo:', out, len(img), 'bytes')
