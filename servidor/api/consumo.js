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
// si no hay VERCEL_TEAM_ID, se busca en /v2/user (defaultTeamId) y luego en /v2/teams.
let equipoCache = null;
async function equipo(token) {
  if (process.env.VERCEL_TEAM_ID) return process.env.VERCEL_TEAM_ID;
  if (equipoCache) return equipoCache;
  const h = { headers: { Authorization: `Bearer ${token}` } };
  try { const u = await (await fetch('https://api.vercel.com/v2/user', h)).json(); equipoCache = u?.user?.defaultTeamId || null; } catch {}
  if (!equipoCache) try { const t = await (await fetch('https://api.vercel.com/v2/teams?limit=1', h)).json(); equipoCache = t?.teams?.[0]?.id || null; } catch {}
  return equipoCache;
}

async function calcular() {
  const token = process.env.VERCEL_TOKEN;
  if (!token) return 'E|Falta VERCEL_TOKEN';
  const hasta = new Date(), desde = new Date(Date.now() - 30 * 86400000);
  const q = new URLSearchParams({ from: desde.toISOString(), to: hasta.toISOString() });
  const team = await equipo(token);
  if (team) q.set('teamId', team);
  const r = await fetch(`https://api.vercel.com/v1/billing/charges?${q}`, { headers: { Authorization: `Bearer ${token}` } });
  if (!r.ok) {
    let det = ''; try { const j = JSON.parse(await r.text()); det = j?.error?.code || j?.error?.message || ''; } catch {}
    const pista = r.status === 403 ? 'el token no tiene permiso de facturación' : r.status === 404 && !team ? 'no encontré el equipo; pon VERCEL_TEAM_ID' : det;
    return `E|La API de consumo de Vercel respondió ${r.status}${pista ? ' (' + limpio(pista, 50) + ')' : ''}`;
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
