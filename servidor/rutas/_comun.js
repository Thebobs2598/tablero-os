// Utilidades compartidas: autorizacion, Redis (Upstash, via REST, sin dependencias), medicion de consumo y limpieza de texto.
import { AsyncLocalStorage } from 'node:async_hooks';
const URL = process.env.KV_REST_API_URL || process.env.UPSTASH_REDIS_REST_URL;
const TOKEN = process.env.KV_REST_API_TOKEN || process.env.UPSTASH_REDIS_REST_TOKEN;

export async function redis(...cmd) {
  if (!URL || !TOKEN) throw new Error('Falta conectar Upstash Redis');
  sumar('r:' + (actual.getStore() || 'otro'), 1);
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

// ---- Medicion de consumo propia (la API de facturacion de Vercel no existe para cuentas Hobby).
// Cada instancia suma en memoria y vuelca a Redis con UN solo comando (EVAL) cada 25 llamadas o 5 minutos.
// Por dia (hora de Ecuador) en el hash uso:AAAA-MM-DD:  c:<funcion> llamadas, ms:<funcion> tiempo,
// r:<funcion> comandos de Redis, frio arranques de instancia nuevas. Se borra solo a los 40 dias.
const actual = new AsyncLocalStorage();
const pend = {}; let pendN = 0, ultimoVolcado = Date.now(), frio = true;
function sumar(k, v) { pend[k] = (pend[k] || 0) + v; }
export const diaLocal = (t = Date.now()) => new Date(t - 5 * 3600000).toISOString().slice(0, 10);
const VOLCAR = "for i=1,#ARGV,2 do redis.call('HINCRBY',KEYS[1],ARGV[i],ARGV[i+1]) end redis.call('EXPIRE',KEYS[1],3456000) return 1";
async function volcar() {
  const args = Object.entries(pend).flatMap(([k, v]) => [k, String(Math.round(v))]);
  for (const k in pend) delete pend[k]; pendN = 0; ultimoVolcado = Date.now();
  if (!args.length) return;
  await actual.run('medicion', () => redis('EVAL', VOLCAR, '1', 'uso:' + diaLocal(), ...args));
}
export function medido(nombre, fn) {
  return (req, res) => actual.run(nombre, async () => {
    const t0 = Date.now();
    try { return await fn(req, res); } finally {
      sumar('c:' + nombre, 1); sumar('ms:' + nombre, Date.now() - t0); pendN++;
      if (frio) { sumar('frio', 1); frio = false; }
      if (pendN >= 25 || Date.now() - ultimoVolcado > 300000) await volcar().catch(() => {});
    }
  });
}
