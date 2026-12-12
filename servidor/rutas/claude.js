// Recibe los eventos de los hooks de Claude Code (desde tu PC). Clave: CLAVE_PC.
// Pensado para gastar poco: 1 comando de Redis por evento (2 solo al empezar/terminar un turno).
import { redis, autorizado, limpio, base, sinRutas, cuerpo, HASH, medido } from './_comun.js';

// quita el contexto que agrega el IDE (<ide_selection>..., <system-reminder>...) y deja solo lo que escribiste
const sinEtiquetas = (s) => String(s || '').replace(/<([a-z_-]+)[^>]*>[\s\S]*?<\/\1>/gi, ' ').replace(/<[^>]+>/g, ' ');

export function herramienta(nombre, i = {}) {
  const extra = i.file_path ? base(i.file_path) : i.description || sinRutas(i.command) || i.pattern || i.url || '';
  return limpio(extra ? `${nombre}: ${extra}` : nombre, 70);
}

async function handler(req, res) {
  if (req.method !== 'POST') return res.status(405).end();
  if (!autorizado(req, 'CLAVE_PC')) return res.status(401).end();
  const ev = cuerpo(req);
  const id = limpio(ev.session_id || 'sin-id', 64);
  const ahora = Date.now();

  // si la sesion siguio adelante (o termino), sus solicitudes pendientes ya no aplican
  if (['UserPromptSubmit', 'Stop', 'SessionEnd'].includes(ev.hook_event_name)) {
    const h = (await redis('HGETALL', HASH)) || [];
    const viejas = [];
    for (let i = 0; i < h.length; i += 2) if (h[i].startsWith('p:') && JSON.parse(h[i + 1]).sesion === id) viejas.push(h[i]);
    if (ev.hook_event_name === 'SessionEnd') viejas.push(`s:${id}`, `t:${id}`);
    if (viejas.length) await redis('HDEL', HASH, ...viejas);
    if (ev.hook_event_name === 'SessionEnd') return res.status(204).end();
  }

  const s = { proyecto: base(ev.cwd), estado: 'iniciada', detalle: '', t: ahora };
  switch (ev.hook_event_name) {
    case 'SessionStart': break;
    case 'UserPromptSubmit': s.estado = 'trabajando'; break;
    case 'PreToolUse': s.estado = 'trabajando'; s.detalle = herramienta(ev.tool_name, ev.tool_input); break;
    case 'Notification': s.estado = 'espera'; s.detalle = limpio(ev.message, 90); break;
    case 'Stop': s.estado = 'termino'; break;
    default: return res.status(204).end();
  }
  const campos = [`s:${id}`, JSON.stringify(s)];
  if (ev.hook_event_name === 'UserPromptSubmit') { const t = limpio(sinEtiquetas(ev.prompt), 90); if (t) campos.push(`t:${id}`, t); }
  await redis('HSET', HASH, ...campos);
  res.status(204).end();
}

export default medido('claude', handler);
