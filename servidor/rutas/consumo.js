// Consumo del servidor de TOS, medido por el propio servidor (ver medido() en _comun.js), para la pantalla "Consumo".
// La API de facturacion de Vercel (/v1/billing/charges) responde 404 en cuentas Hobby, asi que no se usa.
//   R|desde|hasta|minutos_desde_actualizacion
//   L|titulo del desglose          N|nota
//   U|servicio|cantidad|unidad|limite_gratis|costo_usd
//   D|servicio|MM-DD|cantidad      (ultimos 14 dias)
//   J|servicio|funcion|cantidad    (desglose por funcion del servidor)
//   E|mensaje
import { redis, autorizado, limpio, medido, diaLocal } from './_comun.js';

const LEER = "local o={} for i,k in ipairs(KEYS) do o[i]=redis.call('HGETALL',k) end return o";
const FUNCIONES = ['estado', 'claude', 'permiso', 'responder', 'linea', 'radios', 'ajustes', 'captura', 'galeria', 'chat', 'puente', 'voz', 'consumo', 'consumo-claude', 'medicion'];

async function calcular() {
  const dias = []; for (let i = 29; i >= 0; i--) dias.push(diaLocal(Date.now() - i * 86400000));
  const crudo = await redis('EVAL', LEER, String(dias.length), ...dias.map((d) => 'uso:' + d));
  const porDia = dias.map((d, i) => { const h = {}, l = crudo?.[i] || []; for (let j = 0; j < l.length; j += 2) h[l[j]] = Number(l[j + 1]) || 0; return h; });
  const suma = (h, pre) => Object.entries(h).reduce((s, [k, v]) => s + (k.startsWith(pre) ? v : 0), 0);

  const serv = [
    { s: 'Llamadas a funciones', pre: 'c:', u: 'Invocations', lim: 1e6, f: 1 },
    { s: 'Comandos de Upstash', pre: 'r:', u: 'comandos', lim: 500000, f: 1 },
    { s: 'Tiempo en funciones', pre: 'ms:', u: 'Hours', lim: 0, f: 1 / 3600000 },
    { s: 'Instancias nuevas', pre: 'frio', u: 'arranques', lim: 0, f: 1 },
  ];
  const out = [`R|${dias[0]}|${dias[29]}`, 'L|Por función', 'T|Consumo de Vercel', 'N|Servidor TOS'];
  for (const x of serv) x.tot = porDia.reduce((s, h) => s + suma(h, x.pre), 0) * x.f;
  serv.sort((a, b) => (b.lim ? b.tot / b.lim : -1) - (a.lim ? a.tot / a.lim : -1));
  for (const x of serv) out.push(['U', x.s, +x.tot.toPrecision(6), x.u, x.lim, '0.00'].join('|'));
  for (const x of serv) {
    porDia.slice(-14).forEach((h, i) => out.push(['D', x.s, dias[16 + i].slice(5), +(suma(h, x.pre) * x.f).toPrecision(6)].join('|')));
    if (x.pre === 'frio') continue;
    FUNCIONES.map((fn) => [fn, porDia.reduce((s, h) => s + (h[x.pre + fn] || 0), 0) * x.f]).filter(([, v]) => v > 0)
      .sort((a, b) => b[1] - a[1]).slice(0, 5).forEach(([fn, v]) => out.push(['J', x.s, fn, +v.toPrecision(6)].join('|')));
  }
  if (!porDia.some((h) => Object.keys(h).length)) out.push('E|Aún no hay mediciones; empiezan a contarse desde ahora');
  return out.join('\n');
}

async function handler(req, res) {
  if (!autorizado(req, 'CLAVE_TELEFONO')) return res.status(401).send('no autorizado');
  const forzar = new URL(req.url, 'http://x').searchParams.has('forzar');
  let txt, edad = 0;
  try {
    const c = forzar ? null : JSON.parse((await redis('GET', 'consumo')) || 'null');
    if (c && Date.now() - c.t < 15 * 60000) { txt = c.txt; edad = Math.round((Date.now() - c.t) / 60000); }
    else { txt = await calcular(); await redis('SET', 'consumo', JSON.stringify({ t: Date.now(), txt }), 'EX', 3600); }
  } catch (e) { txt = `E|${limpio(e.message, 80)}`; }
  res.setHeader('Content-Type', 'text/plain; charset=utf-8');
  res.setHeader('Cache-Control', 'no-store');
  res.send(txt.replace(/^R\|([^\n]*)/, `R|$1|${edad}`) + '\n');
}

export default medido('consumo', handler);
