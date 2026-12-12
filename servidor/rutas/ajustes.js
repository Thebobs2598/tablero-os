// Ajustes del TOS (tema, fondo, volumen, modo de alarma, brillo, bloqueo automatico). Clave: CLAVE_TELEFONO.
// Se guardan en el mismo hash "tos" (campo "ajustes"), asi /api/estado los manda sin comandos extra (linea A|...).
import { redis, autorizado, HASH, medido } from './_comun.js';

async function handler(req, res) {
  if (!autorizado(req, 'CLAVE_TELEFONO')) return res.status(401).send('no autorizado');
  if (req.method !== 'POST') return res.status(405).send('usa POST');
  const txt = typeof req.body === 'string' ? req.body : Buffer.isBuffer(req.body) ? req.body.toString() : '';
  if (!/^(?:[a-z]=\d{1,3};){0,11}[a-z]=\d{1,3}$/.test(txt.trim())) return res.status(400).send('formato invalido');
  await redis('HSET', HASH, 'ajustes', txt.trim());
  res.send('ok');
}

export default medido('ajustes', handler);
