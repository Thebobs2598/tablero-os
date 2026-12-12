// Lo que lee el telefono: texto simple, una linea por elemento. Clave: CLAVE_TELEFONO.
//   V|proyecto|estado|destino|segundos|mensaje|rama
//   C|proyecto|estado|segundos|detalle|tarea
//   P|id|tipo|proyecto|herramienta|detalle|segundos        (solicitud pendiente de Claude)
//   Q|id|n|pregunta|encabezado|multi|opcion1~opcion2~...   (preguntas de esa solicitud)
//   N|version                                              (cambia con cada novedad)
// ?v=<version>&esperar=25: si no hay novedades espera hasta 25 s antes de responder
import { redis, autorizado, limpio, dormir } from './_comun.js';

const SEIS_HORAS = 6 * 3600 * 1000;

async function vercel() {
  const token = process.env.VERCEL_TOKEN;
  if (!token) return ['E|Falta VERCEL_TOKEN'];
  const q = new URLSearchParams({ limit: '6' });
  if (process.env.VERCEL_TEAM_ID) q.set('teamId', process.env.VERCEL_TEAM_ID);
  const r = await fetch(`https://api.vercel.com/v6/deployments?${q}`, { headers: { Authorization: `Bearer ${token}` } });
  if (!r.ok) return [`E|Vercel respondio ${r.status}`];
  const j = await r.json();
  return (j.deployments || []).map((d) => {
    const m = d.meta || {};
    const seg = Math.max(0, Math.round((Date.now() - (d.created || d.createdAt || Date.now())) / 1000));
    return ['V', limpio(d.name, 40), limpio(d.state || d.readyState, 20), d.target === 'production' ? 'prod' : 'preview', seg,
      limpio(m.githubCommitMessage || m.gitlabCommitMessage || m.bitbucketCommitMessage, 80), limpio(m.githubCommitRef || '', 30)].join('|');
  });
}

async function claude() {
  const h = (await redis('HGETALL', 'claude')) || [];
  const out = [], ahora = Date.now();
  for (let i = 0; i < h.length; i += 2) {
    const s = JSON.parse(h[i + 1]);
    if (ahora - s.t > SEIS_HORAS) { await redis('HDEL', 'claude', h[i]); continue; }
    out.push(s);
  }
  out.sort((a, b) => b.t - a.t);
  return out.slice(0, 4).map((s) => ['C', limpio(s.proyecto, 30), s.estado, Math.round((ahora - s.t) / 1000), limpio(s.detalle, 70), limpio(s.tarea, 90)].join('|'));
}

async function pendientes() {
  const h = (await redis('HGETALL', 'pend')) || [];
  const out = [], ahora = Date.now();
  const lista = [];
  for (let i = 0; i < h.length; i += 2) lista.push(JSON.parse(h[i + 1]));
  lista.sort((a, b) => a.t - b.t);
  for (const p of lista.slice(0, 3)) {
    out.push(['P', p.id, p.tipo, limpio(p.proyecto, 30), limpio(p.herramienta, 30), limpio(p.detalle, 150), Math.round((ahora - p.t) / 1000)].join('|'));
    p.preguntas.forEach((q, n) => out.push(['Q', p.id, n, limpio(q.q, 160), limpio(q.h, 20), q.multi ? 1 : 0, q.o.map((o) => limpio(o, 40)).join('~')].join('|')));
  }
  return out;
}

export default async function handler(req, res) {
  if (!autorizado(req, 'CLAVE_TELEFONO')) return res.status(401).send('no autorizado');
  const q = new URL(req.url, 'http://x').searchParams;
  const esperar = Math.min(Number(q.get('esperar')) || 0, 25) * 1000, vista = q.get('v');
  for (const fin = Date.now() + esperar; esperar && vista && Date.now() < fin;) {
    if (String(await redis('GET', 'ver')) !== vista) break;
    await dormir(1000);
  }
  const lineas = [`N|${(await redis('GET', 'ver')) || 0}`];
  for (const [nombre, f] of [['pendientes', pendientes], ['claude', claude], ['vercel', vercel]]) {
    try { lineas.push(...(await f())); } catch (e) { lineas.push(`E|${nombre}: ${limpio(e.message, 60)}`); }
  }
  res.setHeader('Content-Type', 'text/plain; charset=utf-8');
  res.setHeader('Cache-Control', 'no-store');
  res.send(lineas.join('\n') + '\n');
}
