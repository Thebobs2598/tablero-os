// Linea de estado de Claude Code -> TOS. Clave: CLAVE_PC.
// Claude Code manda por stdin el JSON de la linea de estado; se reenvia tal cual con curl (--data-binary @-)
// y lo que responde este endpoint es el texto que aparece en la linea de estado.
// Para no gastar, solo se escribe en Redis (GET + SET de la clave "cl") como mucho 1 vez por minuto por sesion,
// o antes si el uso del limite de 5 horas cambia en 1 punto o mas.
import { redis, autorizado, limpio, base, cuerpo, medido, diaLocal } from './_comun.js';

const ultimo = {};   // sesion -> { t, cinco } (por instancia)
const num = (x) => (Number.isFinite(Number(x)) ? Number(x) : null);

async function guardar(d, sesion) {
  const c = JSON.parse((await redis('GET', 'cl')) || '{}');
  c.ses ??= {}; c.dias ??= {};
  const rl = d.rate_limits || {}, ahora = Date.now(), dia = diaLocal();
  if (rl.five_hour) c.cinco = { p: num(rl.five_hour.used_percentage), r: num(rl.five_hour.resets_at), t: ahora };
  if (rl.seven_day) c.siete = { p: num(rl.seven_day.used_percentage), r: num(rl.seven_day.resets_at), t: ahora };
  const proy = limpio(base(d.workspace?.project_dir || d.workspace?.current_dir || d.cwd), 30);
  const costo = num(d.cost?.total_cost_usd) || 0, prev = c.ses[sesion];
  const delta = prev ? (costo >= prev.costo ? costo - prev.costo : costo) : costo;
  const hd = (c.dias[dia] ??= {});
  hd[proy] = +((hd[proy] || 0) + delta).toFixed(4);
  if (c.cinco?.p != null) hd['~5h'] = Math.max(hd['~5h'] || 0, c.cinco.p);
  if (c.siete?.p != null) hd['~7d'] = Math.max(hd['~7d'] || 0, c.siete.p);
  c.ses[sesion] = { proy, costo, modelo: limpio(d.model?.display_name, 24), ctx: num(d.context_window?.used_percentage), t: ahora };
  // limpieza: sesiones de mas de 2 dias y dias de mas de 31
  for (const [k, v] of Object.entries(c.ses)) if (ahora - v.t > 2 * 86400000) delete c.ses[k];
  for (const k of Object.keys(c.dias).sort().slice(0, -31)) delete c.dias[k];
  await redis('SET', 'cl', JSON.stringify(c), 'EX', 40 * 86400);
}

async function handler(req, res) {
  if (!autorizado(req, 'CLAVE_PC')) return res.status(401).send('TOS: clave incorrecta');
  let d = {}; try { d = cuerpo(req); } catch {}
  const sesion = limpio(d.session_id, 64) || 'sin-sesion';
  const cinco = num(d.rate_limits?.five_hour?.used_percentage), siete = num(d.rate_limits?.seven_day?.used_percentage);
  const u = ultimo[sesion], ahora = Date.now();
  if (!u || ahora - u.t > 60000 || (cinco != null && Math.abs(cinco - (u.cinco ?? -9)) >= 1)) {
    ultimo[sesion] = { t: ahora, cinco };
    try { await guardar(d, sesion); } catch {}
  }
  const partes = [`${limpio(d.model?.display_name, 20) || 'Claude'}`];
  if (cinco != null) partes.push(`5h ${Math.round(cinco)}%`);
  if (siete != null) partes.push(`semana ${Math.round(siete)}%`);
  const ctx = num(d.context_window?.used_percentage); if (ctx != null) partes.push(`contexto ${Math.round(ctx)}%`);
  res.setHeader('Content-Type', 'text/plain; charset=utf-8');
  res.send(partes.join(' · '));
}

export default medido('linea', handler);
