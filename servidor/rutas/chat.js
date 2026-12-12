// Chat desde el TOS (clave: CLAVE_TELEFONO).
//   GET  ?proyecto=X&desde=N   ->  B|1 o 0 (puente conectado)  P|nombre|ocupado  T|id|item...  I|segundos
//   POST cuerpo "mensaje\nproyecto\ntexto" | "nueva\nproyecto\ntexto" | "detener\nproyecto"
import { redis, autorizado, medido } from './_comun.js';
import { paraTos, nombreProyecto } from './_chat.js';

const LEER = `redis.call('SET','chat:act',ARGV[1])
local t = {} if ARGV[2] ~= '' then t = redis.call('LRANGE','chat:t:'..ARGV[2],0,-1) end
return {redis.call('GET','chat:proy') or '', redis.call('GET','chat:visto') or '', t}`;
const ENVIAR = `local p = ARGV[1]
if ARGV[3] ~= '' then local n = redis.call('INCR','chat:n:'..p) redis.call('RPUSH','chat:t:'..p, n..'|'..ARGV[3]) redis.call('LTRIM','chat:t:'..p,-300,-1) end
redis.call('RPUSH','chat:cola',ARGV[2]) redis.call('LTRIM','chat:cola',-20,-1) redis.call('SET','chat:act',ARGV[4]) return 1`;

async function handler(req, res) {
  if (!autorizado(req, 'CLAVE_TELEFONO')) return res.status(401).send('no autorizado');
  res.setHeader('Content-Type', 'text/plain; charset=utf-8'); res.setHeader('Cache-Control', 'no-store');
  const ahora = Date.now();
  if (req.method === 'POST') {
    const txt = typeof req.body === 'string' ? req.body : Buffer.isBuffer(req.body) ? req.body.toString() : '';
    const [tipo, proy, ...resto] = txt.split('\n'), p = nombreProyecto(proy), texto = resto.join('\n').trim().slice(0, 4000);
    if (!p || !['mensaje', 'nueva', 'detener'].includes(tipo) || (tipo !== 'detener' && !texto)) return res.status(400).send('pedido invalido');
    const orden = JSON.stringify({ tipo, proyecto: p, texto, t: ahora });
    const item = tipo === 'detener' ? 'S|Pediste detener a Claude' : `U|${tipo === 'nueva' ? '(conversación nueva) ' : ''}${paraTos(texto, 4000)}`;
    await redis('EVAL', ENVIAR, '0', p, orden, item, String(ahora));
    return res.send('ok\n');
  }
  const q = new URL(req.url, 'http://x').searchParams, p = nombreProyecto(q.get('proyecto')), desde = parseInt(q.get('desde'), 10) || 0;
  const [proys, visto, items] = await redis('EVAL', LEER, '0', String(ahora), p);
  const conectado = visto && ahora - Number(visto) < 90000;
  const out = [`B|${conectado ? 1 : 0}`];
  let ocupado = false;
  for (const x of String(proys).split(';').filter(Boolean)) { const [n, o] = x.split(':'); out.push(`P|${n}|${o === '1' ? 1 : 0}`); if (n === p && o === '1') ocupado = true; }
  for (const it of items || []) { const i = it.indexOf('|'), id = parseInt(it.slice(0, i), 10); if (id > desde) out.push(`T|${id}|${it.slice(i + 1)}`); }
  out.push(`I|${ocupado ? 2 : 5}`);
  res.send(out.join('\n') + '\n');
}

export default medido('chat', handler);
