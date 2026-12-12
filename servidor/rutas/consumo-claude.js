// Consumo de Claude para la pantalla "Consumo" del TOS (pestana Claude). Clave: CLAVE_TELEFONO.
// Lee la clave "cl" que llena /api/linea. Mismo formato que /api/consumo:
//   T|titulo  N|subtitulo  R|desde|hasta|minutos_desde_ultimo_reporte  L|titulo del desglose
//   U|servicio|cantidad|unidad|limite|costo   X|servicio|texto bajo el anillo
//   D|servicio|MM-DD|cantidad   J|servicio|proyecto|cantidad   E|mensaje
import { redis, autorizado, limpio, medido, diaLocal } from './_comun.js';

const hora = (s) => new Date(s * 1000 - 5 * 3600000).toISOString().slice(11, 16);
function reinicio(r) {
  if (!r) return '';
  const min = Math.round((r * 1000 - Date.now()) / 60000); if (min <= 0) return 'ya se reinició';
  if (min < 60) return `reinicia en ${min} min`;
  if (min < 24 * 60) return `reinicia ${hora(r)} (${Math.floor(min / 60)}h ${min % 60}m)`;
  const dias = ['dom', 'lun', 'mar', 'mié', 'jue', 'vie', 'sáb'][new Date(r * 1000 - 5 * 3600000).getUTCDay()];
  return `reinicia ${dias} ${hora(r)}`;
}

async function handler(req, res) {
  if (!autorizado(req, 'CLAVE_TELEFONO')) return res.status(401).send('no autorizado');
  const out = ['T|Consumo de Claude'];
  try {
    const c = JSON.parse((await redis('GET', 'cl')) || '{}');
    const ses = Object.values(c.ses || {}).sort((a, b) => b.t - a.t);
    const tUlt = Math.max(c.cinco?.t || 0, ses[0]?.t || 0);
    const dias = []; for (let i = 29; i >= 0; i--) dias.push(diaLocal(Date.now() - i * 86400000));
    out.push('N|Claude Code', `R|${dias[0]}|${dias[29]}|${tUlt ? Math.round((Date.now() - tUlt) / 60000) : 0}`, 'L|Costo por proyecto');
    if (!tUlt) { out.push('E|Aún no hay datos: configura la línea de estado de Claude Code'); return enviar(res, out); }
    const vigente = (w) => w && w.p != null && (!w.r || w.r * 1000 > Date.now());
    const anillos = [];
    if (c.cinco) anillos.push(['Límite de 5 horas', vigente(c.cinco) ? c.cinco.p : 0, vigente(c.cinco) ? reinicio(c.cinco.r) : 'ventana nueva, sin uso', '~5h']);
    if (c.siete) anillos.push(['Límite semanal', vigente(c.siete) ? c.siete.p : 0, vigente(c.siete) ? reinicio(c.siete.r) : 'semana nueva, sin uso', '~7d']);
    const porProy = {}, porDia = dias.map((d) => { let s = 0; for (const [p, v] of Object.entries(c.dias?.[d] || {})) if (!p.startsWith('~')) { s += v; porProy[p] = (porProy[p] || 0) + v; } return s; });
    const total = porDia.reduce((a, b) => a + b, 0);
    for (const [n, p, x] of anillos) out.push(['U', n, +(+p).toFixed(1), '%', 100, '0.00'].join('|'), `X|${n}|${limpio(x, 34)}`);
    out.push(['U', 'Costo estimado API', +total.toFixed(2), 'USD', 0, total.toFixed(2)].join('|'));
    if (ses[0] && ses[0].ctx != null && Date.now() - ses[0].t < 3600000)
      out.push(['U', `Contexto · ${limpio(ses[0].proy, 16)}`, Math.round(ses[0].ctx), '%', 0, '0.00'].join('|'));
    const proys = Object.entries(porProy).filter(([, v]) => v > 0).sort((a, b) => b[1] - a[1]).slice(0, 5);
    for (const [n, , , clave] of anillos) {
      dias.slice(-14).forEach((d) => out.push(['D', n, d.slice(5), +(c.dias?.[d]?.[clave] || 0).toFixed(1)].join('|')));
      proys.forEach(([p, v]) => out.push(['J', n, p, +v.toFixed(4)].join('|')));
    }
    dias.slice(-14).forEach((d, i) => out.push(['D', 'Costo estimado API', d.slice(5), +porDia[16 + i].toFixed(4)].join('|')));
    proys.forEach(([p, v]) => out.push(['J', 'Costo estimado API', p, +v.toFixed(4)].join('|')));
  } catch (e) { out.push(`E|${limpio(e.message, 80)}`); }
  enviar(res, out);
}
function enviar(res, out) {
  res.setHeader('Content-Type', 'text/plain; charset=utf-8'); res.setHeader('Cache-Control', 'no-store');
  res.send(out.join('\n') + '\n');
}

export default medido('consumo-claude', handler);
