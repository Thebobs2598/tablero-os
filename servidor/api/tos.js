// Unica funcion de Vercel del TOS (el plan Hobby permite como mucho 12 por proyecto).
// vercel.json reescribe /api/<ruta> -> /api/tos?__r=<ruta>, asi las direcciones de siempre (/api/estado, /api/permiso...)
// siguen igual para el telefono, los hooks de Claude Code y el puente de la PC. El codigo de cada ruta esta en rutas/.
import ajustes from '../rutas/ajustes.js';
import captura from '../rutas/captura.js';
import chat from '../rutas/chat.js';
import claude from '../rutas/claude.js';
import consumoClaude from '../rutas/consumo-claude.js';
import consumo from '../rutas/consumo.js';
import estado from '../rutas/estado.js';
import galeria from '../rutas/galeria.js';
import linea from '../rutas/linea.js';
import permiso from '../rutas/permiso.js';
import puente from '../rutas/puente.js';
import radios from '../rutas/radios.js';
import responder from '../rutas/responder.js';
import voz from '../rutas/voz.js';

const RUTAS = { ajustes, captura, chat, claude, 'consumo-claude': consumoClaude, consumo, estado, galeria, linea, permiso, puente, radios, responder, voz };

export default function handler(req, res) {
  const u = new URL(req.url, 'http://x');
  const ruta = u.searchParams.get('__r') || u.pathname.replace(/\/+$/, '').split('/').pop();
  const h = RUTAS[ruta];
  if (!h) return res.status(404).send('ruta desconocida');
  return h(req, res);   // no se toca req.body aqui: captura lee el cuerpo crudo
}
