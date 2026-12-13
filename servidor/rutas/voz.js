// Dictado del TOS (clave: CLAVE_TELEFONO). Recibe un WAV y devuelve el texto en espanol, listo para el teclado del chat.
// Usa cualquier servicio con la API de transcripcion de OpenAI. Por defecto Groq (Whisper, con cuota gratis):
//   STT_CLAVE   clave del servicio (obligatoria)
//   STT_URL     por defecto https://api.groq.com/openai/v1/audio/transcriptions
//   STT_MODELO  por defecto whisper-large-v3-turbo   (con OpenAI: STT_URL .../v1/audio/transcriptions y STT_MODELO whisper-1)
// El audio no se guarda en ninguna parte.
import { autorizado, medido } from './_comun.js';
import { cuerpoCrudo } from './_blob.js';

const CAMBIOS = { '“': '"', '”': '"', '‘': "'", '’': "'", '…': '...', '—': '-', '–': '-' };
const latin1 = (t) => [...t].map((c) => CAMBIOS[c] ?? (c.codePointAt(0) <= 0xff ? c : '')).join('');

async function handler(req, res) {
  if (!autorizado(req, 'CLAVE_TELEFONO')) return res.status(401).send('no autorizado');
  const clave = process.env.STT_CLAVE;
  if (!clave) return res.status(500).send('Falta STT_CLAVE en Vercel (clave de Groq)');
  res.setHeader('Content-Type', 'text/plain; charset=utf-8'); res.setHeader('Cache-Control', 'no-store');
  try {
    const wav = await cuerpoCrudo(req);
    if (wav.length < 1000 || wav.toString('ascii', 0, 4) !== 'RIFF') return res.status(400).send('audio invalido');
    const f = new FormData();
    f.append('file', new Blob([wav], { type: 'audio/wav' }), 'dictado.wav');
    f.append('model', process.env.STT_MODELO || 'whisper-large-v3-turbo');
    f.append('language', 'es'); f.append('response_format', 'json'); f.append('temperature', '0');
    // palabras de este proyecto, para que Whisper las escriba bien
    f.append('prompt', 'Claude, Claude Code, TOS, Vercel, commit, push, deploy, app.c, servidor, Upstash, GitHub, tmercator.');
    const r = await fetch(process.env.STT_URL || 'https://api.groq.com/openai/v1/audio/transcriptions', {
      method: 'POST', headers: { Authorization: `Bearer ${clave}` }, body: f, signal: AbortSignal.timeout(45000),
    });
    const j = await r.json().catch(() => ({}));
    if (!r.ok) return res.status(502).send(`El servicio de voz respondio ${r.status}: ${String(j?.error?.message || '').slice(0, 100)}`);
    res.send(latin1(String(j.text || '').trim()).slice(0, 1000) + '\n');
  } catch (e) { res.status(500).send(String(e.message).slice(0, 120)); }
}

export default medido('voz', handler);
