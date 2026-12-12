// Galeria de capturas del TOS. Se abre en el navegador: https://<servidor>/api/galeria
// Pide usuario y contrasena (el navegador muestra su ventana): usuario cualquiera, contrasena = CLAVE_PC.
//   GET                 pagina con fotos y videos (mas nuevos primero)
//   GET ?ver=<ruta>     archivo privado (a traves del servidor)
//   POST ?borrar=<ruta> borra un archivo
import { medido } from './_comun.js';
import { hayBlob, listar, bajar, borrar, urlPrivada } from './_blob.js';

function permitido(req) {
  const h = req.headers.authorization || ''; if (!h.startsWith('Basic ')) return false;
  const clave = process.env.CLAVE_PC || '', dada = Buffer.from(h.slice(6), 'base64').toString().split(':').slice(1).join(':');
  if (!clave || dada.length !== clave.length) return false;
  let d = 0; for (let i = 0; i < clave.length; i++) d |= clave.charCodeAt(i) ^ dada.charCodeAt(i); return d === 0;
}
const esc = (s) => String(s).replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
const rutaValida = (p) => /^tos\/(capturas|videos)\/[\w.-]+$/.test(p || '');

async function handler(req, res) {
  if (!permitido(req)) { res.setHeader('WWW-Authenticate', 'Basic realm="Galeria TOS", charset="UTF-8"'); return res.status(401).send('Contrasena: la CLAVE_PC del TOS'); }
  if (!hayBlob()) return res.status(500).send('Falta conectar Vercel Blob al proyecto');
  const q = new URL(req.url, 'http://x').searchParams;
  if (req.method === 'POST' && rutaValida(q.get('borrar'))) { await borrar([urlPrivada(q.get('borrar'))]); return res.send('ok'); }
  if (rutaValida(q.get('ver'))) {
    const r = await bajar(q.get('ver')); if (!r.ok) return res.status(404).send('no existe');
    res.setHeader('Content-Type', r.headers.get('content-type') || 'application/octet-stream');
    res.setHeader('Cache-Control', 'private, max-age=86400');
    if (q.has('descargar')) res.setHeader('Content-Disposition', `attachment; filename="${q.get('ver').split('/').pop()}"`);
    return res.send(Buffer.from(await r.arrayBuffer()));
  }
  const items = (await listar('tos/')).filter((b) => rutaValida(b.pathname)).sort((a, b) => String(b.uploadedAt).localeCompare(String(a.uploadedAt)));
  const total = items.reduce((s, b) => s + (b.size || 0), 0);
  const tarjeta = (b) => {
    const v = b.pathname.startsWith('tos/videos/'), nombre = b.pathname.split('/').pop().replace(/-[A-Za-z0-9]{20,}(?=\.)/, ''), src = `?ver=${encodeURIComponent(b.pathname)}`;
    const fecha = nombre.slice(0, 19).replace('_', ' ').replace(/-(\d\d)-(\d\d)$/, ':$1:$2');
    return `<figure data-ruta="${esc(b.pathname)}">${v ? `<div class="vid" data-src="${src}"><span>▶ Video</span></div>` : `<a href="${src}" target="_blank"><img loading="lazy" src="${src}" alt=""></a>`}
      <figcaption><span>${esc(fecha)} · ${(b.size / 1024 / 1024).toFixed(1)} MB</span><span><a href="${src}&descargar=1">Descargar</a> <button class="del">Borrar</button></span></figcaption></figure>`;
  };
  res.setHeader('Content-Type', 'text/html; charset=utf-8'); res.setHeader('Cache-Control', 'no-store');
  res.send(`<!doctype html><html lang="es"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Galería TOS</title>
<style>body{margin:0;background:#0b0d12;color:#e6e6e6;font:15px system-ui,sans-serif}header{padding:20px 24px;border-bottom:1px solid #222}h1{margin:0;font-size:22px;color:#50c8ff}
small{color:#888}main{display:grid;grid-template-columns:repeat(auto-fill,minmax(200px,1fr));gap:16px;padding:24px}figure{margin:0;background:#151821;border:1px solid #262a35;border-radius:10px;overflow:hidden}
img,.vid{display:block;width:100%;aspect-ratio:3/5;object-fit:cover;background:#000}.vid{display:flex;align-items:center;justify-content:center;cursor:pointer;color:#50c8ff;font-size:18px}.vid img{aspect-ratio:auto;height:100%;object-fit:contain}
figcaption{display:flex;flex-direction:column;gap:6px;padding:10px 12px;font-size:13px;color:#aaa}a{color:#50c8ff}button{background:none;border:1px solid #533;color:#e57373;border-radius:6px;cursor:pointer;margin-left:8px}
.vacio{padding:40px 24px;color:#888}</style>
<header><h1>Galería del TOS</h1><small>${items.length} archivos · ${(total / 1024 / 1024).toFixed(1)} MB de 1 GB gratis en Vercel Blob</small></header>
${items.length ? `<main>${items.map(tarjeta).join('')}</main>` : '<p class="vacio">Aún no hay capturas. En el TOS: botón Inicio = foto, tecla Recientes = empezar o terminar un video.</p>'}
<script>
// reproductor de los AVI (MJPEG): separa los cuadros JPEG y los muestra al ritmo del video
document.querySelectorAll('.vid').forEach(function (d) { d.onclick = async function () {
  if (d.dataset.play) return; d.dataset.play = 1; d.innerHTML = '<span>Cargando…</span>';
  var b = new Uint8Array(await (await fetch(d.dataset.src)).arrayBuffer()), dv = new DataView(b.buffer), fps = 1e6 / dv.getUint32(32, true), cuadros = [];
  for (var i = 12; i + 8 <= b.length;) { var id = String.fromCharCode(b[i], b[i + 1], b[i + 2], b[i + 3]), n = dv.getUint32(i + 4, true);
    if (id === 'LIST') { i += 12; continue; } if (id === '00dc') cuadros.push(URL.createObjectURL(new Blob([b.subarray(i + 8, i + 8 + n)], { type: 'image/jpeg' }))); i += 8 + n + (n % 2); }
  var img = document.createElement('img'); d.innerHTML = ''; d.appendChild(img); var k = 0;
  setInterval(function () { img.src = cuadros[k]; k = (k + 1) % cuadros.length; }, 1000 / fps);
}; });
document.querySelectorAll('.del').forEach(function (bt) { bt.onclick = async function () {
  var f = bt.closest('figure'); if (!confirm('¿Borrar este archivo?')) return;
  if ((await fetch('?borrar=' + encodeURIComponent(f.dataset.ruta), { method: 'POST' })).ok) f.remove();
}; });
</script></html>`);
}

export default medido('galeria', handler);
