// Consumo de Vercel de los ultimos 30 dias, resumido para la pantalla "Consumo" del TOS. Clave: CLAVE_TELEFONO.
// Usa GET /v1/billing/charges (formato FOCUS, una fila por dia, servicio y proyecto).
//   R|desde|hasta|minutos_desde_actualizacion
//   U|servicio|cantidad|unidad|limite_gratis|costo_usd        (total por servicio, ordenado por uso)
//   D|servicio|MM-DD|cantidad                                 (por dia, ultimos 14 dias, servicios principales)
//   J|servicio|proyecto|cantidad                              (por proyecto, servicios principales)
//   E|mensaje
// Se guarda 15 min en Redis para no llamar a la API de facturacion en cada vistazo.
import { redis, autorizado, limpio } from './_comun.js';

// lo que incluye gratis el plan Hobby (por mes) para los servicios que mas importan aqui
function limiteHobby(servicio, unidad) {
  const s = servicio.toLowerCase(), u = String(unidad || '').toLowerCase();
  if (s.includes('active cpu')) return u.includes('second') ? 4 * 3600 : u.includes('minute') ? 240 : 4;
  if (s.includes('provisioned memory')) return u.includes('mb') ? 360 * 1024 : 360;
  if (s.includes('invocation')) return 1e6;
  return 0;
}

// La API de facturacion es por equipo. Las cuentas Hobby tambien tienen un equipo por defecto:
// se prueba VERCEL_TEAM_ID, luego defaultTeamId de /v2/user, luego los equipos de /v2/teams y al final sin equipo.
let elegido = null;   // forma que funciono la ultima vez (por instancia)
async function candidatos(token) {
  const h = { headers: { Authorization: `Bearer ${token}` } }, c = [];
  if (process.env.VERCEL_TEAM_ID) c.push({ teamId: process.env.VERCEL_TEAM_ID });
  try { const u = await (await fetch('https://api.vercel.com/v2/user', h)).json();
    if (u?.user?.defaultTeamId) c.push({ teamId: u.user.defaultTeamId }); } catch {}
  try { const t = await (await fetch('https://api.vercel.com/v2/teams?limit=5', h)).json();
    for (const x of t?.teams || []) { c.push({ teamId: x.id, plan: x.billing?.plan }); c.push({ slug: x.slug, plan: x.billing?.plan }); } } catch {}
  c.push({});
  const vistos = new Set(); return c.filter((x) => { const k = x.teamId || x.slug || '-'; if (vistos.has(k)) return false; vistos.add(k); return true; });
}

async function calcular() {
  const token = process.env.VERCEL_TOKEN;
  if (!token) return 'E|Falta VERCEL_TOKEN';
  // dias completos: desde la medianoche UTC de hace 30 dias hasta la de manana
  const dia0 = new Date(); dia0.setUTCHours(0, 0, 0, 0);
  const desde = new Date(dia0 - 30 * 86400000), hasta = new Date(+dia0 + 86400000);
  const lista = elegido ? [elegido] : await candidatos(token);
  let r = null; const intentos = [];
  for (const c of lista) {
    const q = new URLSearchParams({ from: desde.toISOString(), to: hasta.toISOString() });
    if (c.teamId) q.set('teamId', c.teamId); if (c.slug) q.set('slug', c.slug);
    r = await fetch(`https://api.vercel.com/v1/billing/charges?${q}`, { headers: { Authorization: `Bearer ${token}` } });
    if (r.ok) { elegido = c; break; }
    let det = ''; try { const j = JSON.parse(await r.text()); det = j?.error?.code || ''; } catch {}
    const quien = c.teamId ? 'id ' + c.teamId.slice(0, 9) + '…' : c.slug ? 'slug' : 'sin equipo';
    intentos.push(`${quien}${c.plan ? ' (' + c.plan + ')' : ''}: ${r.status}${det && det !== 'not_found' ? ' ' + det : ''}`);
    r = null;
  }
  if (!r) {
    elegido = null;
    const todo403 = intentos.length && intentos.every((x) => x.includes(': 403'));
    return `E|Vercel no dio el consumo. ${todo403 ? 'El token no tiene permiso de facturación. ' : ''}Intentos: ${limpio(intentos.join('; '), 200)}`;
  }
  const filas = (await r.text()).split('\n').filter(Boolean).map((l) => { try { return JSON.parse(l); } catch { return null; } }).filter(Boolean);

  const total = {}, dia = {}, proy = {};
  for (const f of filas) {
    const s = limpio(f.ServiceName || f.ChargeDescription, 40); if (!s) continue;
    const cant = Number(f.ConsumedQuantity) || 0, costo = Number(f.EffectiveCost ?? f.BilledCost) || 0;
    const t = (total[s] ??= { cant: 0, costo: 0, unidad: limpio(f.ConsumedUnit || '', 16) });
    t.cant += cant; t.costo += costo;
    const d = String(f.ChargePeriodStart || '').slice(5, 10);
    (dia[s] ??= {})[d] = (dia[s][d] || 0) + cant;
    let tags = f.Tags; if (typeof tags === 'string') { try { tags = JSON.parse(tags); } catch { tags = {}; } }
    const p = limpio(tags?.ProjectName || tags?.projectName || 'otros', 30);
    (proy[s] ??= {})[p] = (proy[s][p] || 0) + cant;
  }
  // ordenar: primero lo que mas se acerca a su limite gratis, luego lo que mas cuesta, luego por cantidad
  const servicios = Object.entries(total).map(([s, t]) => ({ s, ...t, lim: limiteHobby(s, t.unidad) }))
    .sort((a, b) => (b.lim ? b.cant / b.lim : -1) - (a.lim ? a.cant / a.lim : -1) || b.costo - a.costo || b.cant - a.cant);
  const out = [`R|${desde.toISOString().slice(0, 10)}|${hasta.toISOString().slice(0, 10)}`];
  for (const x of servicios.slice(0, 8)) out.push(['U', x.s, +x.cant.toPrecision(6), x.unidad, x.lim, x.costo.toFixed(2)].join('|'));
  const dias = []; for (let i = 13; i >= 0; i--) dias.push(new Date(Date.now() - i * 86400000).toISOString().slice(5, 10));
  for (const x of servicios.slice(0, 6)) {
    for (const d of dias) out.push(['D', x.s, d, +(dia[x.s]?.[d] || 0).toPrecision(6)].join('|'));
    Object.entries(proy[x.s] || {}).sort((a, b) => b[1] - a[1]).slice(0, 5).forEach(([p, c]) => out.push(['J', x.s, p, +c.toPrecision(6)].join('|')));
  }
  if (!filas.length) out.push('E|Vercel todavía no reporta consumo en estos 30 días');
  return out.join('\n');
}

export default async function handler(req, res) {
  if (!autorizado(req, 'CLAVE_TELEFONO')) return res.status(401).send('no autorizado');
  const forzar = new URL(req.url, 'http://x').searchParams.has('forzar');
  let txt, edad = 0;
  try {
    const c = forzar ? null : JSON.parse((await redis('GET', 'consumo')) || 'null');
    if (c && Date.now() - c.t < 15 * 60000) { txt = c.txt; edad = Math.round((Date.now() - c.t) / 60000); }
    else { txt = await calcular(); if (!txt.startsWith('E|')) await redis('SET', 'consumo', JSON.stringify({ t: Date.now(), txt }), 'EX', 3600); }
  } catch (e) { txt = `E|${limpio(e.message, 80)}`; }
  res.setHeader('Content-Type', 'text/plain; charset=utf-8');
  res.setHeader('Cache-Control', 'no-store');
  res.send(txt.replace(/^R\|([^\n]*)/, `R|$1|${edad}`) + '\n');
}
