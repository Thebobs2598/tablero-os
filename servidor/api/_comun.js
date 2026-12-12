// Utilidades compartidas: autorizacion, Redis (Upstash, via REST, sin dependencias) y limpieza de texto.
const URL = process.env.KV_REST_API_URL || process.env.UPSTASH_REDIS_REST_URL;
const TOKEN = process.env.KV_REST_API_TOKEN || process.env.UPSTASH_REDIS_REST_TOKEN;

export async function redis(...cmd) {
  if (!URL || !TOKEN) throw new Error('Falta conectar Upstash Redis');
  const r = await fetch(URL, { method: 'POST', headers: { Authorization: `Bearer ${TOKEN}` }, body: JSON.stringify(cmd) });
  const j = await r.json();
  if (j.error) throw new Error(j.error);
  return j.result;
}

// compara en tiempo constante para no filtrar la clave
export function autorizado(req, envName) {
  const clave = process.env[envName] || '';
  const h = req.headers.authorization || '';
  const dada = h.startsWith('Bearer ') ? h.slice(7) : '';
  if (!clave || dada.length !== clave.length) return false;
  let d = 0;
  for (let i = 0; i < clave.length; i++) d |= clave.charCodeAt(i) ^ dada.charCodeAt(i);
  return d === 0;
}

export const limpio = (s, n = 90) => String(s ?? '').replace(/[|~\r\n\t]+/g, ' ').replace(/\s+/g, ' ').trim().slice(0, n);
export const base = (p) => String(p || '').split(/[\\/]/).filter(Boolean).pop() || '?';
// rutas completas fuera: solo el nombre final (no mostrar carpetas personales)
export const sinRutas = (s) => String(s || '')
  .replace(/(["'])([^"']*[\\/][^"']*)\1/g, (m, q, p) => base(p))
  .replace(/(?:[a-z]:)?(?:[\\/][^\s"'\\/]+)+[\\/]?/gi, (m) => base(m));

export function cuerpo(req) { return typeof req.body === 'string' ? JSON.parse(req.body || '{}') : req.body || {}; }
// Todo el estado vive en UN solo hash de Redis ("tos") para que el TOS lo lea con un unico comando:
//   s:<sesion> -> estado de la sesion de Claude    t:<sesion> -> ultima tarea    p:<id> -> solicitud pendiente
export const HASH = 'tos';
export const dormir = (ms) => new Promise((r) => setTimeout(r, ms));
