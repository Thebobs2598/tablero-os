// Lo que lee el TOS: texto simple, una linea por elemento. Clave: CLAVE_TELEFONO.
//   I|segundos                                              cada cuanto conviene volver a preguntar
//   P|id|tipo|proyecto|herramienta|detalle|segundos         solicitud pendiente de Claude
//   Q|id|n|pregunta|encabezado|multi|opcion1~opcion2~...    preguntas de esa solicitud
//   C|proyecto|estado|segundos|detalle|tarea                sesiones de Claude Code
//   V|proyecto|estado|destino|segundos|mensaje|rama         ultimo despliegue de cada proyecto de Vercel
// Gasto: 1 comando de Redis por consulta; la lista de Vercel se guarda 30 s en memoria.
import { redis, autorizado, limpio, dormir, HASH, medido } from './_comun.js';

const SEIS_HORAS = 6 * 3600 * 1000;
let vercelCache = { t: 0, lineas: [] };
const MAX_PROYECTOS = 16;   // el TOS lee como mucho 8 KB por consulta

// La cuenta tiene dos espacios: el personal y el equipo por defecto de Vercel (los proyectos nuevos suelen quedar en el
// equipo). Se piden los ultimos 100 despliegues de cada espacio (en paralelo) y se toma el mas reciente de cada
// proyecto. El id del equipo se averigua una vez por instancia con /v2/user (o se fija con VERCEL_TEAM_ID).
let equipos = null;
async function espacios(token) {
  if (equipos) return equipos;
  const h = { headers: { Authorization: `Bearer ${token}` } }, ids = new Set();
  if (process.env.VERCEL_TEAM_ID) ids.add(process.env.VERCEL_TEAM_ID);
  try { const u = await (await fetch('https://api.vercel.com/v2/user', h)).json(); if (u?.user?.defaultTeamId) ids.add(u.user.defaultTeamId); } catch {}
  try { const t = await (await fetch('https://api.vercel.com/v2/teams?limit=10', h)).json(); for (const x of t?.teams || []) ids.add(x.id); } catch {}
  equipos = ['', ...ids];   // '' = espacio personal
  return equipos;
}
async function vercel() {
  if (Date.now() - vercelCache.t < 30000) return vercelCache.lineas;
  const token = process.env.VERCEL_TOKEN;
  if (!token) return [{ creado: 0, l: 'E|Falta VERCEL_TOKEN' }];
  const lotes = await Promise.all((await espacios(token)).map(async (team) => {
    const q = new URLSearchParams({ limit: '100' }); if (team) q.set('teamId', team);
    try { const r = await fetch(`https://api.vercel.com/v6/deployments?${q}`, { headers: { Authorization: `Bearer ${token}` } });
      return r.ok ? { deps: (await r.json()).deployments || [] } : { error: r.status }; } catch { return { error: 'red' }; }
  }));
  const todos = lotes.flatMap((l) => l.deps || []);
  if (!todos.length && lotes.some((l) => l.error)) return [{ creado: 0, l: `E|Vercel respondio ${lotes.find((l) => l.error).error}` }];
  const vistos = new Set(), lineas = [];
  const deps = todos.sort((a, b) => (b.created || b.createdAt || 0) - (a.created || a.createdAt || 0));
  for (const d of deps) {
    const clave = d.projectId || d.name;
    if (vistos.has(clave)) continue;
    vistos.add(clave);
    const m = d.meta || {};
    lineas.push({ creado: d.created || d.createdAt || Date.now(), l: ['V', limpio(d.name, 40), limpio(d.state || d.readyState, 20), d.target === 'production' ? 'prod' : 'preview',
      '%S%', limpio(m.githubCommitMessage || m.gitlabCommitMessage || m.bitbucketCommitMessage, 60), limpio(m.githubCommitRef || m.gitlabCommitRef || m.bitbucketCommitRef || '', 30)].join('|') });
    if (lineas.length >= MAX_PROYECTOS) break;
  }
  vercelCache = { t: Date.now(), lineas };
  return lineas;
}

async function handler(req, res) {
  if (!autorizado(req, 'CLAVE_TELEFONO')) return res.status(401).send('no autorizado');
  // la app v17 pedia "esperar" y volvia a preguntar sin pausa: frenarla hasta que se actualice a v18
  if (new URL(req.url, 'http://x').searchParams.has('esperar')) await dormir(15000);
  const ahora = Date.now(), lineas = [], sesiones = [], pend = [], tareas = {}, viejas = []; let ajustes = '';
  try {
    const h = (await redis('HGETALL', HASH)) || [];
    for (let i = 0; i < h.length; i += 2) {
      const k = h[i], v = h[i + 1];
      if (k === 'ajustes') ajustes = /^[a-z0-9=;]{1,60}$/.test(v) ? v : '';
      else if (k.startsWith('t:')) tareas[k.slice(2)] = v;
      else if (k.startsWith('p:')) pend.push(JSON.parse(v));
      else if (k.startsWith('s:')) { const s = JSON.parse(v); if (ahora - s.t > SEIS_HORAS) viejas.push(k, `t:${k.slice(2)}`); else sesiones.push({ id: k.slice(2), ...s }); }
    }
    if (viejas.length) await redis('HDEL', HASH, ...viejas);
  } catch (e) { lineas.push(`E|claude: ${limpio(e.message, 60)}`); }

  // con actividad reciente de Claude, el TOS pregunta seguido (para no perder solicitudes); si no, cada 30 s
  const activa = pend.length || sesiones.some((s) => s.estado !== 'termino' && ahora - s.t < 10 * 60 * 1000);
  lineas.push(`I|${activa ? 5 : 30}`);
  if (ajustes) lineas.push(`A|${ajustes}`);

  pend.sort((a, b) => a.t - b.t);
  for (const p of pend.slice(0, 3)) {
    lineas.push(['P', p.id, p.tipo, limpio(p.proyecto, 30), limpio(p.herramienta, 30), limpio(p.detalle, 150), Math.round((ahora - p.t) / 1000)].join('|'));
    p.preguntas.forEach((q, n) => lineas.push(['Q', p.id, n, limpio(q.q, 160), limpio(q.h, 20), q.multi ? 1 : 0, q.o.map((o) => limpio(o, 40)).join('~')].join('|')));
  }
  sesiones.sort((a, b) => b.t - a.t);
  for (const s of sesiones.slice(0, 4))
    lineas.push(['C', limpio(s.proyecto, 30), s.estado, Math.round((ahora - s.t) / 1000), limpio(s.detalle, 70), limpio(tareas[s.id], 90)].join('|'));

  try { for (const v of await vercel()) lineas.push(v.l.replace('%S%', Math.max(0, Math.round((ahora - v.creado) / 1000)))); }
  catch (e) { lineas.push(`E|vercel: ${limpio(e.message, 60)}`); }

  res.setHeader('Content-Type', 'text/plain; charset=utf-8');
  res.setHeader('Cache-Control', 'no-store');
  res.send(lineas.join('\n') + '\n');
}

export default medido('estado', handler);
