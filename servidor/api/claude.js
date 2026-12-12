// Recibe los eventos de los hooks de Claude Code (desde tu PC). Clave: CLAVE_PC.
import { redis, autorizado, limpio, base, sinRutas, cuerpo, cambio } from './_comun.js';

// quita el contexto que agrega el IDE (<ide_selection>..., <system-reminder>...) y deja solo lo que escribiste
const sinEtiquetas = (s) => String(s || '').replace(/<([a-z_-]+)[^>]*>[\s\S]*?<\/\1>/gi, ' ').replace(/<[^>]+>/g, ' ');

export function herramienta(nombre, i = {}) {
  const extra = i.file_path ? base(i.file_path) : i.description || sinRutas(i.command) || i.pattern || i.url || '';
  return limpio(extra ? `${nombre}: ${extra}` : nombre, 70);
}

export default async function handler(req, res) {
  if (req.method !== 'POST') return res.status(405).end();
  if (!autorizado(req, 'CLAVE_PC')) return res.status(401).end();
  const ev = cuerpo(req);
  const id = limpio(ev.session_id || 'sin-id', 64);
  // si la sesion siguio adelante (o termino), sus solicitudes pendientes ya no aplican
  if (['UserPromptSubmit', 'Stop', 'SessionEnd'].includes(ev.hook_event_name)) {
    const pend = (await redis('HGETALL', 'pend')) || [];
    for (let i = 0; i < pend.length; i += 2) if (JSON.parse(pend[i + 1]).sesion === id) await redis('HDEL', 'pend', pend[i]);
  }
  if (ev.hook_event_name === 'SessionEnd') { await redis('HDEL', 'claude', id); await cambio(); return res.status(204).end(); }

  const prev = JSON.parse((await redis('HGET', 'claude', id)) || '{}');
  const s = { proyecto: ev.cwd ? base(ev.cwd) : prev.proyecto || '?', estado: prev.estado || 'iniciada', detalle: prev.detalle || '', tarea: prev.tarea || '', t: Date.now() };
  switch (ev.hook_event_name) {
    case 'SessionStart': s.estado = 'iniciada'; s.detalle = ''; break;
    case 'UserPromptSubmit': s.estado = 'trabajando'; s.tarea = limpio(sinEtiquetas(ev.prompt), 90) || s.tarea; s.detalle = ''; break;
    case 'PreToolUse': s.estado = 'trabajando'; s.detalle = herramienta(ev.tool_name, ev.tool_input); break;
    case 'Notification': s.estado = 'espera'; s.detalle = limpio(ev.message, 90); break;
    case 'Stop': s.estado = 'termino'; s.detalle = ''; break;
  }
  await redis('HSET', 'claude', id, JSON.stringify(s));
  await cambio();
  res.status(204).end();
}
