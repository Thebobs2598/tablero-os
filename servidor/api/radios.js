// Lista de emisoras para la pantalla Radio del TOS (clave: CLAVE_TELEFONO).
// Sale del directorio abierto radio-browser.info: emisoras de Ecuador en MP3 que funcionan, las de Loja primero,
// y luego las mas escuchadas. Se guarda 1 dia en Redis.   S|nombre|url|kbps|ciudad
import { redis, autorizado, limpio, medido } from './_comun.js';

const SERVIDORES = ['de1.api.radio-browser.info', 'nl1.api.radio-browser.info', 'at1.api.radio-browser.info', 'fi1.api.radio-browser.info'];
async function buscar(q) {
  for (const h of SERVIDORES) {
    try {
      const r = await fetch(`https://${h}/json/stations/search?${q}`, { headers: { 'User-Agent': 'tablero-os/1.0' }, signal: AbortSignal.timeout(8000) });
      if (r.ok) return await r.json();
    } catch {}
  }
  return [];
}

async function calcular() {
  const base = 'countrycode=EC&codec=MP3&hidebroken=true&order=clickcount&reverse=true';
  const [loja, todas] = await Promise.all([buscar(`${base}&state=Loja&limit=20`), buscar(`${base}&limit=80`)]);
  const vistos = new Set(), out = [];
  for (const e of [...loja, ...todas]) {
    const url = String(e.url_resolved || e.url || '');
    if (!/^https?:\/\//i.test(url) || url.length > 400 || /[|\s]/.test(url) || vistos.has(url)) continue;
    if (/\.m3u8?(\?|$)|\.pls(\?|$)/i.test(url)) continue;   // listas, no transmisiones directas
    vistos.add(url);
    out.push(['S', limpio(e.name, 40), url, Number(e.bitrate) || 0, limpio(e.state, 20)].join('|'));
    if (out.length >= 60) break;
  }
  return out.length ? out.join('\n') : 'E|No pude obtener la lista de emisoras';
}

async function handler(req, res) {
  if (!autorizado(req, 'CLAVE_TELEFONO')) return res.status(401).send('no autorizado');
  const forzar = new URL(req.url, 'http://x').searchParams.has('forzar');
  let txt;
  try {
    txt = forzar ? null : await redis('GET', 'radios');
    if (!txt) { txt = await calcular(); if (!txt.startsWith('E|')) await redis('SET', 'radios', txt, 'EX', 86400); }
  } catch (e) { txt = `E|${limpio(e.message, 80)}`; }
  res.setHeader('Content-Type', 'text/plain; charset=utf-8'); res.setHeader('Cache-Control', 'no-store');
  res.send(txt + '\n');
}

export default medido('radios', handler);
