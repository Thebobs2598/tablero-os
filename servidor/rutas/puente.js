// Puente de la PC (clave: CLAVE_PC). El script tos-puente.mjs llama aqui en un ciclo:
//   POST JSON { proyectos: [{ nombre, ocupado }], eventos: [{ proyecto, item }] }
//   -> JSON { ordenes: [...], intervalo: segundos }
// Un solo comando de Redis por llamada. Intervalo corto mientras alguien usa el chat en el TOS.
import { redis, autorizado, medido } from './_comun.js';
import { paraTos, nombreProyecto } from './_chat.js';

const CICLO = `if ARGV[1] ~= '' then redis.call('SET','chat:proy',ARGV[1]) end
redis.call('SET','chat:visto',ARGV[2])
for i = 3, #ARGV, 2 do
  local p = ARGV[i] local n = redis.call('INCR','chat:n:'..p)
  redis.call('RPUSH','chat:t:'..p, n..'|'..ARGV[i+1]) redis.call('LTRIM','chat:t:'..p,-300,-1)
end
local cola = redis.call('LRANGE','chat:cola',0,-1) redis.call('DEL','chat:cola')
return {cola, redis.call('GET','chat:act') or ''}`;
const TIPOS = new Set(['U', 'A', 'H', 'R', 'S', 'E']);

async function handler(req, res) {
  if (!autorizado(req, 'CLAVE_PC')) return res.status(401).send('no autorizado');
  let d = {}; try { d = typeof req.body === 'string' ? JSON.parse(req.body) : req.body || {}; } catch {}
  const ahora = Date.now();
  const proys = Array.isArray(d.proyectos) ? d.proyectos.slice(0, 30).map((x) => `${nombreProyecto(x.nombre)}:${x.ocupado ? 1 : 0}`).filter((x) => x[0] !== ':').join(';') : '';
  const args = [];
  for (const e of Array.isArray(d.eventos) ? d.eventos.slice(0, 200) : []) {
    const p = nombreProyecto(e.proyecto), it = String(e.item || ''), tipo = it[0];
    if (!p || !TIPOS.has(tipo) || it[1] !== '|') continue;
    const partes = it.slice(2).split('|').map((x, i, a) => paraTos(x, i === a.length - 1 ? 1500 : 80));
    args.push(p, `${tipo}|${partes.join('|')}`);
  }
  const [cola, act] = await redis('EVAL', CICLO, '0', proys, String(ahora), ...args);
  const ordenes = (cola || []).map((x) => { try { return JSON.parse(x); } catch { return null; } }).filter(Boolean);
  const activo = act && ahora - Number(act) < 120000;
  res.setHeader('Content-Type', 'application/json'); res.setHeader('Cache-Control', 'no-store');
  res.send(JSON.stringify({ ordenes, intervalo: activo || d.proyectos?.some?.((x) => x.ocupado) ? 3 : 30 }));
}

export default medido('puente', handler);
