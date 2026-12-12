// Puente TOS <-> Claude Code en tu PC.
// Recibe los mensajes que escribes en el TOS (a traves de tu servidor), ejecuta Claude Code en la carpeta del
// proyecto elegido y manda de vuelta lo que Claude responde y hace. Los permisos (Permitir / Denegar) siguen
// llegando al TOS por tus hooks, igual que en VS Code.
//
// Uso:   node tos-puente.mjs            (Node 18 o mas nuevo, sin instalar nada)
// Config: tos-puente.json junto a este archivo (ver tos-puente.ejemplo.json). No lo subas a ningun repositorio.
import { spawn, execFile } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import readline from 'node:readline';
import { fileURLToPath } from 'node:url';

const AQUI = path.dirname(fileURLToPath(import.meta.url));
const CONFIG = path.join(AQUI, 'tos-puente.json'), SESIONES = path.join(AQUI, 'tos-puente-sesiones.json');
const cfg = JSON.parse(fs.readFileSync(CONFIG, 'utf8'));
const servidor = String(cfg.servidor || '').replace(/\/+$/, '');
if (!servidor || !cfg.clave) { console.error('Falta "servidor" o "clave" en tos-puente.json'); process.exit(1); }
const hora = () => new Date().toLocaleTimeString();
const log = (...a) => console.log(`[${hora()}]`, ...a);

// ---- proyectos: subcarpetas de "carpeta" + los que se nombren en "proyectos"
function proyectos() {
  const out = {};
  if (cfg.carpeta) {
    try { for (const d of fs.readdirSync(cfg.carpeta, { withFileTypes: true })) if (d.isDirectory() && !d.name.startsWith('.')) out[d.name] = path.join(cfg.carpeta, d.name); }
    catch (e) { log('No pude leer la carpeta de proyectos:', e.message); }
  }
  for (const [n, p] of Object.entries(cfg.proyectos || {})) out[n] = p;
  const limpio = {}; for (const [n, p] of Object.entries(out)) limpio[n.replace(/[^\w .-]/g, '').trim().slice(0, 40)] = p;
  return limpio;
}
let sesiones = {}; try { sesiones = JSON.parse(fs.readFileSync(SESIONES, 'utf8')); } catch {}
const guardarSesiones = () => fs.writeFileSync(SESIONES, JSON.stringify(sesiones, null, 2));

// ---- eventos hacia el TOS
const eventos = [];
const ev = (proyecto, item) => eventos.push({ proyecto, item });
const corto = (s, n = 70) => { s = String(s ?? '').replace(/\s+/g, ' ').trim(); return s.length > n ? s.slice(0, n - 1) + '…' : s; };
function resumenHerramienta(nombre, e = {}) {
  if (e.command) return corto(e.description || e.command);
  if (e.file_path) return path.basename(e.file_path);
  if (e.pattern) return corto(e.pattern);
  if (e.url) return corto(e.url);
  if (e.query) return corto(e.query);
  if (e.prompt) return corto(e.description || e.prompt);
  if (nombre === 'TodoWrite' && Array.isArray(e.todos)) { const a = e.todos.find((t) => t.status === 'in_progress'); return corto(a ? a.content : `${e.todos.length} tareas`); }
  return '';
}

// ---- ejecucion de Claude Code (una a la vez por proyecto, los mensajes extra esperan en fila)
const corriendo = {}, filas = {};
function ejecutar(proyecto, texto, nueva, reintento = false) {
  const cwd = proyectos()[proyecto];
  if (!cwd || !fs.existsSync(cwd)) { ev(proyecto, 'E|No encuentro ese proyecto en la PC'); return; }
  const args = ['-p', '--output-format', 'stream-json', '--verbose'];
  if (!nueva) { if (sesiones[proyecto]) args.push('--resume', sesiones[proyecto]); else args.push('--continue'); }
  log(`${proyecto}: ${nueva ? 'conversación nueva' : sesiones[proyecto] ? 'sigue su conversación' : 'continúa la última de la PC'}`);
  const hijo = spawn(cfg.claude || 'claude', args, { cwd, shell: process.platform === 'win32', windowsHide: true, env: { ...process.env, TOS_PUENTE: '1' } });
  corriendo[proyecto] = hijo;
  let hubo_resultado = false, err = '';
  hijo.stdin.end(texto);
  hijo.stderr.on('data', (d) => { err = (err + d).slice(-2000); });
  readline.createInterface({ input: hijo.stdout }).on('line', (l) => {
    let j; try { j = JSON.parse(l); } catch { return; }
    if (j.type === 'system' && j.subtype === 'init') {
      if (j.session_id) { sesiones[proyecto] = j.session_id; guardarSesiones(); }
      ev(proyecto, `S|Claude trabajando${j.model ? ' (' + j.model + ')' : ''}`);
    } else if (j.type === 'assistant' && !j.parent_tool_use_id) {
      for (const c of j.message?.content || []) {
        if (c.type === 'text' && c.text.trim()) ev(proyecto, `A|${c.text}`);
        if (c.type === 'tool_use') ev(proyecto, `H|${c.name}|${resumenHerramienta(c.name, c.input)}`);
      }
    } else if (j.type === 'user' && !j.parent_tool_use_id) {
      for (const c of j.message?.content || []) if (c.type === 'tool_result' && c.is_error) {
        const t = Array.isArray(c.content) ? c.content.map((x) => x.text || '').join(' ') : String(c.content || '');
        ev(proyecto, `E|${corto(t, 160)}`);
      }
    } else if (j.type === 'result') {
      hubo_resultado = true;
      if (j.session_id) { sesiones[proyecto] = j.session_id; guardarSesiones(); }
      ev(proyecto, `R|${j.is_error ? 'error' : 'ok'}|${(j.total_cost_usd || 0).toFixed(2)}|${Math.round((j.duration_ms || 0) / 1000)}`);
      if (j.is_error && j.result) ev(proyecto, `E|${corto(j.result, 300)}`);
    }
  });
  hijo.on('close', (code) => {
    delete corriendo[proyecto];
    if (!hubo_resultado) {
      if (!reintento && /no conversation|not found|no se encontr/i.test(err)) { delete sesiones[proyecto]; guardarSesiones(); return ejecutar(proyecto, texto, true, true); }
      ev(proyecto, code === null || code === 143 || code === 130 ? 'S|Detenido' : `E|Claude Code terminó con código ${code}: ${corto(err.split('\n').filter(Boolean).pop(), 200)}`);
    }
    log(`${proyecto}: terminó (${code})`);
    const sig = (filas[proyecto] || []).shift(); if (sig) ejecutar(proyecto, sig.texto, sig.nueva);
  });
  hijo.on('error', (e) => { ev(proyecto, `E|No pude abrir Claude Code: ${e.message}. ¿Está "claude" en el PATH?`); });
}
function detener(proyecto) {
  const h = corriendo[proyecto]; filas[proyecto] = [];
  if (!h) return;
  if (process.platform === 'win32') execFile('taskkill', ['/pid', String(h.pid), '/T', '/F'], () => {});
  else h.kill('SIGINT');
}

// ---- ciclo con el servidor
async function ciclo() {
  const lista = Object.keys(proyectos()).map((nombre) => ({ nombre, ocupado: !!corriendo[nombre] }));
  const enviar = eventos.splice(0, 200);
  try {
    const r = await fetch(`${servidor}/api/puente`, {
      method: 'POST', headers: { Authorization: `Bearer ${cfg.clave}`, 'Content-Type': 'application/json' },
      body: JSON.stringify({ proyectos: lista, eventos: enviar }), signal: AbortSignal.timeout(20000),
    });
    if (r.status === 401) { log('El servidor rechazó la clave: revisa "clave" (es tu CLAVE_PC)'); return 30; }
    if (!r.ok) throw new Error(`servidor ${r.status}`);
    const { ordenes = [], intervalo = 30 } = await r.json();
    for (const o of ordenes) {
      log(`orden: ${o.tipo} en ${o.proyecto}`);
      if (o.tipo === 'detener') detener(o.proyecto);
      else if (corriendo[o.proyecto]) { (filas[o.proyecto] ??= []).push({ texto: o.texto, nueva: o.tipo === 'nueva' }); ev(o.proyecto, 'S|En fila: Claude lo verá al terminar lo actual'); }
      else ejecutar(o.proyecto, o.texto, o.tipo === 'nueva');
    }
    return Object.keys(corriendo).length || eventos.length ? 2 : intervalo;
  } catch (e) {
    eventos.unshift(...enviar);   // reintentar en el siguiente ciclo
    log('Sin conexión con el servidor:', e.message); return 15;
  }
}
log(`Puente TOS listo. Proyectos: ${Object.keys(proyectos()).join(', ') || '(ninguno: revisa "carpeta" o "proyectos")'}`);
for (;;) { const s = await ciclo(); await new Promise((r) => setTimeout(r, s * 1000)); }
