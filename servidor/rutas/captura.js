// Capturas del TOS a Vercel Blob (privado). Clave: CLAVE_TELEFONO.
//   POST ?tipo=foto                        cuerpo: PNG                      -> tos/capturas/<fecha>.png
//   POST ?tipo=parte&id=ID&n=N             cuerpo: cuadros [u32 largo][JPEG]...  (trozo de video, ~3 MB)
//   POST ?tipo=fin&id=ID&partes=N&fps=F&w=W&h=H                          -> arma tos/videos/<fecha>.avi (MJPEG)
import { autorizado, medido } from './_comun.js';
import { hayBlob, subir, bajar, borrar, urlPrivada, cuerpoCrudo, fechaLocal } from './_blob.js';

export const config = { api: { bodyParser: false } };

// AVI con video MJPEG: lo abren VLC, el reproductor de Windows y la galeria del TOS
function armarAvi(cuadros, fps, w, h) {
  const u32 = (v) => { const b = Buffer.alloc(4); b.writeUInt32LE(v >>> 0); return b; };
  const u16 = (v) => { const b = Buffer.alloc(2); b.writeUInt16LE(v); return b; };
  const fcc = (s) => Buffer.from(s, 'ascii');
  const chunk = (id, data) => Buffer.concat([fcc(id), u32(data.length), data, data.length % 2 ? Buffer.alloc(1) : Buffer.alloc(0)]);
  const list = (tipo, ...hijos) => { const d = Buffer.concat([fcc(tipo), ...hijos]); return Buffer.concat([fcc('LIST'), u32(d.length), d]); };
  const maxc = Math.max(...cuadros.map((c) => c.length));
  const avih = Buffer.concat([u32(Math.round(1e6 / fps)), u32(maxc * fps), u32(0), u32(0x10), u32(cuadros.length), u32(0), u32(1), u32(maxc), u32(w), u32(h), Buffer.alloc(16)]);
  const strh = Buffer.concat([fcc('vids'), fcc('MJPG'), u32(0), u16(0), u16(0), u32(0), u32(1), u32(fps), u32(0), u32(cuadros.length), u32(maxc), u32(0xffffffff), u32(0), u16(0), u16(0), u16(w), u16(h)]);
  const strf = Buffer.concat([u32(40), u32(w), u32(h), u16(1), u16(24), fcc('MJPG'), u32(w * h * 3), u32(0), u32(0), u32(0), u32(0)]);
  const hdrl = list('hdrl', chunk('avih', avih), list('strl', chunk('strh', strh), chunk('strf', strf)));
  const movis = [], idx = []; let off = 4;
  for (const c of cuadros) { const ch = chunk('00dc', c); movis.push(ch); idx.push(Buffer.concat([fcc('00dc'), u32(0x10), u32(off), u32(c.length)])); off += ch.length; }
  const movi = list('movi', ...movis);
  const cuerpo = Buffer.concat([fcc('AVI '), hdrl, movi, chunk('idx1', Buffer.concat(idx))]);
  return Buffer.concat([fcc('RIFF'), u32(cuerpo.length), cuerpo]);
}
export { armarAvi };

async function handler(req, res) {
  if (!autorizado(req, 'CLAVE_TELEFONO')) return res.status(401).send('no autorizado');
  if (!hayBlob()) return res.status(500).send('Falta conectar Vercel Blob al proyecto');
  const q = new URL(req.url, 'http://x').searchParams, tipo = q.get('tipo'), id = (q.get('id') || '').replace(/[^a-z0-9-]/gi, '').slice(0, 40);
  try {
    if (tipo === 'foto') {
      const png = await cuerpoCrudo(req);
      if (png.length < 100 || png.readUInt32BE(0) !== 0x89504e47) return res.status(400).send('no es PNG');
      const r = await subir(`tos/capturas/${fechaLocal()}.png`, png, 'image/png');
      return res.send(`ok ${r.pathname}`);
    }
    if (tipo === 'parte' && id) {
      const n = parseInt(q.get('n'), 10); if (!(n >= 0 && n < 200)) return res.status(400).send('parte invalida');
      const datos = await cuerpoCrudo(req);
      await subir(`tos/tmp/${id}/${String(n).padStart(3, '0')}.bin`, datos, 'application/octet-stream', false);
      return res.send('ok');
    }
    if (tipo === 'fin' && id) {
      const partes = Math.min(parseInt(q.get('partes'), 10) || 0, 200), fps = Math.min(Math.max(parseInt(q.get('fps'), 10) || 4, 1), 30);
      const w = parseInt(q.get('w'), 10) || 480, h = parseInt(q.get('h'), 10) || 800;
      const cuadros = [], rutas = [];
      for (let n = 0; n < partes; n++) {
        const p = `tos/tmp/${id}/${String(n).padStart(3, '0')}.bin`; rutas.push(urlPrivada(p));
        const r = await bajar(p); if (!r.ok) continue;
        const b = Buffer.from(await r.arrayBuffer());
        for (let i = 0; i + 4 <= b.length;) { const L = b.readUInt32LE(i); i += 4; if (L <= 0 || i + L > b.length) break; cuadros.push(b.subarray(i, i + L)); i += L; }
      }
      if (!cuadros.length) { await borrar(rutas); return res.status(400).send('video vacio'); }
      const r = await subir(`tos/videos/${fechaLocal()}.avi`, armarAvi(cuadros, fps, w, h), 'video/x-msvideo');
      await borrar(rutas);
      return res.send(`ok ${r.pathname} ${cuadros.length} cuadros`);
    }
    res.status(400).send('tipo invalido');
  } catch (e) { res.status(500).send(String(e.message).slice(0, 120)); }
}

export default medido('captura', handler);
