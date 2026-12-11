// Recibe los eventos de los hooks de Claude Code (desde tu PC). Clave: CLAVE_PC.
import { redis, autorizado, limpio } from './_comun.js';

const base = (p) => String(p || '').split(/[\\/]/).filter(Boolean).pop() || '?';

// quita el contexto que agrega el IDE (<ide_selection>..., <system-reminder>...) y deja solo lo que escribiste
const sinEtiquetas = (s) => String(s || '').replace(/<([a-z_-]+)[^>]*>[\s\S]*?<\/\1>/gi, ' ').replace(/<[^>]+>/g, ' ');
// rutas completas fuera: solo el nombre final (no mostrar carpetas personales)
const sinRutas = (s) => String(s || '')
  .replace(/(["'])([^"']*[\\/][^"']*)\1/g, (m, q, p) => base(p))          // rutas entre comillas (pueden tener espacios)
  .replace(/(?:[a-z]:)?(?:[\\/][^\s"'\\/]+)+[\\/]?/gi, (m) => base(m));   // rutas sin comillas

function herramienta(ev) {
  const i = ev.tool_input || {};
  const extra = i.file_path ? base(i.file_path) : i.description || sinRutas(i.command) || i.pattern || i.url || '';
  return limpio(extra ? `${ev.tool_name}: ${extra}` : ev.tool_name, 70);
}

export default async function handler(req, res) {
  if (req.method !== 'POST') return res.status(405).end();
  if (!autorizado(req, 'CLAVE_PC')) return res.status(401).end();
  const ev = typeof req.body === 'string' ? JSON.parse(req.body || '{}') : req.body || {};
  const id = limpio(ev.session_id || 'sin-id', 64);
  if (ev.hook_event_name === 'SessionEnd') { await redis('HDEL', 'claude', id); return res.status(204).end(); }

  const prev = JSON.parse((await redis('HGET', 'claude', id)) || '{}');
  const s = { proyecto: ev.cwd ? base(ev.cwd) : prev.proyecto || '?', estado: prev.estado || 'iniciada', detalle: prev.detalle || '', tarea: prev.tarea || '', t: Date.now() };
  switch (ev.hook_event_name) {
    case 'SessionStart': s.estado = 'iniciada'; s.detalle = ''; break;
    case 'UserPromptSubmit': s.estado = 'trabajando'; s.tarea = limpio(sinEtiquetas(ev.prompt), 90) || s.tarea; s.detalle = ''; break;
    case 'PreToolUse': s.estado = 'trabajando'; s.detalle = herramienta(ev); break;
    case 'Notification': s.estado = 'espera'; s.detalle = limpio(ev.message, 90); break;
    case 'Stop': s.estado = 'termino'; s.detalle = ''; break;
  }
  await redis('HSET', 'claude', id, JSON.stringify(s));
  res.status(204).end();
}
