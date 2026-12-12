// Utilidades del chat TOS <-> Claude Code en la PC.
// Redis: chat:t:<proyecto> lista con "id|item" (ultimos 300), chat:n:<proyecto> contador, chat:cola ordenes para el
// puente (JSON), chat:proy proyectos que reporta el puente, chat:visto ultima vez que el puente llamo, chat:act ultima
// vez que el TOS miro el chat. Cada llamada del puente o del TOS hace UN solo comando (EVAL).
// Item: U|texto (tu)  A|texto (Claude)  H|herramienta|detalle  R|ok o error|costo|segundos  S|aviso  E|error
// Los saltos de linea viajan como \r (el TOS lee linea por linea).
import { sinRutas } from './_comun.js';

const CAMBIOS = { '•': '-', '·': '·', '—': '-', '–': '-', '“': '"', '”': '"', '‘': "'", '’': "'", '…': '...', '→': '->', '←': '<-', '✓': 'ok', '✔': 'ok', '✗': 'x', '❌': 'x', '✅': 'ok', '─': '-', '│': '|', '├': '|', '└': '\\', '≥': '>=', '≤': '<=', '≠': '!=', '×': 'x' };
// texto que el TOS puede dibujar (Latin-1), sin markdown pesado ni rutas personales
export function paraTos(s, max = 1500) {
  // rutas de Windows con espacios (C:\\Users\\Nombre Apellido\\...\\archivo): dejar solo el archivo
  let t = String(s ?? '').replace(/[A-Za-z]:[\\/](?:[^\\/\r\n"'|<>*?]+[\\/])+/g, '').replace(/~[\\/](?:[^\\/\s]+[\\/])+/g, '');
  t = sinRutas(t).replace(/\r\n?/g, '\n');
  t = t.replace(/```[a-z]*\n?/gi, '').replace(/\*\*(.+?)\*\*/g, '$1').replace(/`([^`\n]+)`/g, '$1').replace(/^#{1,6}\s+/gm, '');
  t = [...t].map((c) => CAMBIOS[c] ?? (c.codePointAt(0) <= 0xff ? c : '')).join('');
  t = t.replace(/\|/g, '¦').replace(/\n{3,}/g, '\n\n').trim();
  if (t.length > max) t = t.slice(0, max) + '...';
  return t.replace(/\n/g, '\r');
}
export const nombreProyecto = (s) => String(s || '').replace(/[^\w .-]/g, '').trim().slice(0, 40);
