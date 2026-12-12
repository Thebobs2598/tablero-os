# Puente TOS ↔ Claude Code

Deja que el chat del TOS use Claude Code en esta PC. Necesita Node 18+ y el comando `claude` funcionando en la terminal.

1. Copia `tos-puente.ejemplo.json` como `tos-puente.json` y completa:
   - `clave`: tu CLAVE_PC (la misma de los hooks).
   - `carpeta`: la carpeta donde están tus proyectos (cada subcarpeta aparece en el TOS), y/o `proyectos` con nombre → ruta.
2. Abre `iniciar-puente.cmd` (o `node tos-puente.mjs`). Déjalo abierto mientras quieras usar el chat.
3. Para que arranque con Windows: Win+R → `shell:startup` → pon ahí un acceso directo a `iniciar-puente.cmd`.

Los permisos de Claude (Permitir/Denegar) y sus preguntas llegan al TOS por los hooks de `settings.json`, igual que siempre.
`tos-puente.json` y `tos-puente-sesiones.json` no se suben al repositorio.
