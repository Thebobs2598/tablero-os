// Hook HTTP de Claude Code (desde tu PC). Clave: CLAVE_PC.
//  - PermissionRequest: Claude pide permiso para usar una herramienta -> se responde desde el TOS
//  - PreToolUse de AskUserQuestion: Claude hace una pregunta con opciones -> se elige en el TOS
// Espera la respuesta hasta ~50 s. Si nadie responde, devuelve vacio y Claude Code
// muestra la pregunta normal en la PC (no se bloquea nada).
import crypto from 'node:crypto';
import { redis, autorizado, limpio, base, sinRutas, cuerpo, dormir, HASH, medido } from './_comun.js';
import { herramienta } from './claude.js';

const ESPERA_MS = 50000;

// lo que el TOS muestra para decidir: el comando real (sin rutas personales) o el archivo
function detallePermiso(nombre, i) {
  if (i.command) return limpio((i.description ? i.description + ' · ' : '') + '$ ' + sinRutas(i.command), 150);
  if (i.file_path) return limpio(base(i.file_path), 150);
  return herramienta(nombre, i);
}

async function handler(req, res) {
  if (req.method !== 'POST') return res.status(405).end();
  if (!autorizado(req, 'CLAVE_PC')) return res.status(401).end();
  const ev = cuerpo(req);
  const pregunta = ev.tool_name === 'AskUserQuestion';
  if (ev.hook_event_name === 'PermissionRequest' && pregunta) return res.status(200).end();   // las preguntas van por PreToolUse
  if (ev.hook_event_name === 'PreToolUse' && !pregunta) return res.status(200).end();

  const id = crypto.randomBytes(6).toString('hex');
  const p = {
    id, tipo: pregunta ? 'pregunta' : 'permiso', sesion: limpio(ev.session_id, 64),
    proyecto: base(ev.cwd), herramienta: limpio(ev.tool_name, 40),
    detalle: pregunta ? '' : detallePermiso(ev.tool_name, ev.tool_input || {}), t: Date.now(),
    preguntas: pregunta ? (ev.tool_input?.questions || []).slice(0, 4).map((q) => ({
      q: limpio(q.question, 160), h: limpio(q.header, 20), multi: !!q.multiSelect,
      o: (q.options || []).slice(0, 4).map((o) => limpio(o.label, 40)),
    })) : [],
  };
  await redis('HSET', HASH, `p:${id}`, JSON.stringify(p));

  // revisar cada 2 s si el TOS respondio (unos 25 comandos como maximo por solicitud)
  let r = null;
  for (const fin = Date.now() + ESPERA_MS; Date.now() < fin;) {
    await dormir(2000);
    r = await redis('GET', `resp:${id}`);
    if (r) break;
  }
  await redis('HDEL', HASH, `p:${id}`);
  if (r) await redis('DEL', `resp:${id}`);
  if (!r) return res.status(200).end();   // sin respuesta: Claude Code pregunta en la PC como siempre

  const resp = JSON.parse(r);
  if (pregunta) {
    const qs = ev.tool_input.questions || [];
    const answers = {};
    qs.forEach((q, i) => {
      const elegidas = (resp.r?.[i] || []).map((k) => q.options?.[k]?.label).filter(Boolean);
      if (elegidas.length) answers[q.question] = elegidas.join(', ');
    });
    return res.status(200).json({ hookSpecificOutput: { hookEventName: 'PreToolUse', permissionDecision: 'allow', updatedInput: { ...ev.tool_input, answers } } });
  }
  const decision = resp.d === 'allow' ? { behavior: 'allow' } : { behavior: 'deny', message: 'El usuario lo denegó desde el TOS (Tablero OS).' };
  return res.status(200).json({ hookSpecificOutput: { hookEventName: 'PermissionRequest', decision } });
}

export default medido('permiso', handler);
