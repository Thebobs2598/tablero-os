// El TOS responde una solicitud pendiente. Clave: CLAVE_TELEFONO.
// Cuerpo: {"id":"...","d":"allow"|"deny"}  o  {"id":"...","r":[[indices de la pregunta 1],[...]]}
import { redis, autorizado, cuerpo, HASH, medido } from './_comun.js';

async function handler(req, res) {
  if (req.method !== 'POST') return res.status(405).end();
  if (!autorizado(req, 'CLAVE_TELEFONO')) return res.status(401).end();
  const b = cuerpo(req);
  const id = String(b.id || '').replace(/[^a-f0-9]/g, '').slice(0, 16);
  if (!id || !(await redis('HEXISTS', HASH, `p:${id}`))) return res.status(404).send('ya no esta pendiente');
  const r = b.d ? { d: b.d === 'allow' ? 'allow' : 'deny' } : { r: (b.r || []).map((x) => (Array.isArray(x) ? x : [x]).map(Number)) };
  await redis('SET', `resp:${id}`, JSON.stringify(r), 'EX', 120);
  res.status(200).send('ok');
}

export default medido('responder', handler);
