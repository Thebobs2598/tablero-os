// Vercel Blob por HTTP, sin dependencias (mismas llamadas que hace @vercel/blob 2.9). Todo se guarda PRIVADO:
// solo se puede ver a traves de /api/galeria, con contrasena.
const API = 'https://vercel.com/api/blob';
const token = () => process.env.BLOB_READ_WRITE_TOKEN || '';
const tienda = () => token().split('_')[3] || '';
const cab = (extra = {}) => ({ authorization: `Bearer ${token()}`, 'x-api-version': '13', 'x-vercel-blob-store-id': tienda(), ...extra });

export const hayBlob = () => !!token();
export const urlPrivada = (pathname) => `https://${tienda()}.private.blob.vercel-storage.com/${pathname}`;

export async function subir(pathname, cuerpo, tipo, sufijo = true) {
  const r = await fetch(`${API}/?${new URLSearchParams({ pathname })}`, {
    method: 'PUT', body: cuerpo,
    headers: cab({ 'x-vercel-blob-access': 'private', 'x-add-random-suffix': sufijo ? '1' : '0', 'x-allow-overwrite': '1', 'x-content-type': tipo }),
  });
  const j = await r.json().catch(() => ({}));
  if (!r.ok) throw new Error(`Blob ${r.status}: ${j?.error?.message || j?.error?.code || ''}`);
  return j;   // { url, pathname, ... }
}
export async function listar(prefix) {
  const out = []; let cursor = '';
  do {
    const q = new URLSearchParams({ prefix, limit: '1000' }); if (cursor) q.set('cursor', cursor);
    const r = await fetch(`${API}/?${q}`, { headers: cab() }); const j = await r.json();
    if (!r.ok) throw new Error(`Blob ${r.status}: ${j?.error?.message || ''}`);
    out.push(...(j.blobs || [])); cursor = j.hasMore ? j.cursor : '';
  } while (cursor);
  return out;   // [{ url, pathname, size, uploadedAt }]
}
export async function bajar(pathname) {
  return fetch(urlPrivada(pathname), { headers: { authorization: `Bearer ${token()}` } });
}
export async function borrar(urls) {
  if (!urls.length) return;
  await fetch(`${API}/delete`, { method: 'POST', headers: cab({ 'content-type': 'application/json' }), body: JSON.stringify({ urls }) });
}
// cuerpo crudo de la peticion (imagenes y video: no pasar por el parser de Vercel)
export function cuerpoCrudo(req, max = 4.4 * 1024 * 1024) {
  return new Promise((ok, mal) => {
    const partes = []; let n = 0;
    req.on('data', (c) => { n += c.length; if (n > max) { mal(new Error('demasiado grande')); req.destroy(); } else partes.push(c); });
    req.on('end', () => ok(Buffer.concat(partes))); req.on('error', mal);
  });
}
export const fechaLocal = () => new Date(Date.now() - 5 * 3600000).toISOString().slice(0, 19).replace('T', '_').replace(/:/g, '-');
