// Tablero OS - APP del tablero. La base la descarga de release/ y la ejecuta.
// v4: reloj, Claude Code y Vercel + botones tactiles, alarma cuando Claude te necesita y modo bloqueado.
// El servidor se configura en release/config.txt (servidor=...) y la clave viene de la base (TABLERO_CLAVE).
#define _GNU_SOURCE
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <unistd.h>
#include <linux/input.h>
#include "../common/gfx.h"
#include "../common/net.h"
#include "equipo.h"
#include "sonido.h"
#include "radio.h"
#include "temas.h"
#include "memoria.h"
#include "captura.h"
#include "wifi.h"
#include "voz.h"
#include <fcntl.h>
#include <sys/reboot.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include "mbedtls/sha256.h"

#define APP_VERSION "37"
#define REPO_HOST "raw.githubusercontent.com"
#define CONFIG_PATH "/Thebobs2598/tablero-os/main/release/config.txt"

static volatile int salir;
static char tarjeta_proy[3][48];   // proyectos de las tarjetas de Claude que se ven (para abrir su chat)
static int ajustes_aplicados;   // ya se aplicaron (de la memoria o del servidor): el servidor no los pisa
static volatile int datos_de_memoria;   // lo que se ve vino de la memoria (sin conexion): no hacer sonar alarmas viejas
static time_t guardar_en;   // ajustes: se guardan en el servidor unos segundos despues del ultimo cambio
static void on_term(int s) { (void)s; salir = 1; }

// ------------------------------------------------------------ datos compartidos con el hilo de red
static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
static char datos[8192];          // ultima respuesta del servidor
static char aviso[96] = "Conectando con el servidor...";
static time_t datos_t;            // cuando llego

static void leer_estado(const char *clave, char *out, int n) {
  out[0] = 0; FILE *f = fopen("/tmp/estado.txt", "r"); if (!f) return;
  char l[256]; int k = strlen(clave);
  while (fgets(l, sizeof l, f)) if (!strncmp(l, clave, k) && l[k] == '=') {
    snprintf(out, n, "%s", l + k + 1); char *z = strchr(out, '\n'); if (z) *z = 0; break;
  }
  fclose(f);
}


// ------------------------------------------------------------ actualizacion pedida a mano (pantalla "Más")
enum { ACT_NADA, ACT_REVISANDO, ACT_DESCARGANDO, ACT_VERIFICANDO, ACT_INSTALAR, ACT_AL_DIA, ACT_ERROR };
static volatile int pedir_act, act_fase;
static char act_msg[96], act_nueva[32], act_ruta[64];
static void actualizar_ahora(void) {
  unsigned char *b; size_t n; char err[96], ruta[160];
  act_fase = ACT_REVISANDO; snprintf(act_msg, sizeof act_msg, "Revisando GitHub...");
  // raw.githubusercontent guarda copias por ~5 min; para ver lo ultimo pido a la API el commit actual
  // de main y leo los archivos de ESE commit (esas direcciones nunca quedan viejas)
  char commit[48] = "main";
  if (https_get_hdr("api.github.com", "/repos/Thebobs2598/tablero-os/commits/main", "Accept: application/vnd.github.sha", &b, &n, 4096, err, sizeof err) == 200 && n >= 40) {
    snprintf(commit, sizeof commit, "%.40s", (char *)b);
  }
  free(b);
  snprintf(ruta, sizeof ruta, "/Thebobs2598/tablero-os/%s/release/manifest.txt", commit);
  int code = https_get(REPO_HOST, ruta, &b, &n, 4096, err, sizeof err);
  if (code != 200) { act_fase = ACT_ERROR; if (code < 0) snprintf(act_msg, sizeof act_msg, "Error: %.70s", err); else snprintf(act_msg, sizeof act_msg, "GitHub respondió %d", code); free(b); return; }
  char ver[32] = "", sha[80] = "", archivo[64] = "tablero-app";
  for (char *l = strtok((char *)b, "\n"); l; l = strtok(0, "\n")) { sscanf(l, "version=%31s", ver); sscanf(l, "sha256=%79s", sha); sscanf(l, "archivo=%63s", archivo); }
  free(b);
  if (!ver[0] || strlen(sha) != 64) { act_fase = ACT_ERROR; snprintf(act_msg, sizeof act_msg, "El manifiesto está incompleto"); return; }
  if (!strcmp(ver, APP_VERSION)) { act_fase = ACT_AL_DIA; snprintf(act_msg, sizeof act_msg, "Ya tienes la última versión (v%s)", ver); return; }
  snprintf(act_nueva, sizeof act_nueva, "%s", ver);
  act_fase = ACT_DESCARGANDO; snprintf(act_msg, sizeof act_msg, "Descargando la versión %s...", ver);
  snprintf(ruta, sizeof ruta, "/Thebobs2598/tablero-os/%s/release/%s", commit, archivo);
  code = https_get(REPO_HOST, ruta, &b, &n, 8 << 20, err, sizeof err);
  if (code != 200) { act_fase = ACT_ERROR; if (code < 0) snprintf(act_msg, sizeof act_msg, "Descarga: %.70s", err); else snprintf(act_msg, sizeof act_msg, "Descarga: GitHub respondió %d", code); free(b); return; }
  act_fase = ACT_VERIFICANDO; snprintf(act_msg, sizeof act_msg, "Verificando la descarga...");
  unsigned char hsh[32]; char hex[65]; mbedtls_sha256_ret(b, n, hsh, 0);
  for (int i = 0; i < 32; i++) sprintf(hex + 2 * i, "%02x", hsh[i]);
  if (strcmp(hex, sha)) { act_fase = ACT_ERROR; snprintf(act_msg, sizeof act_msg, "La descarga llegó dañada, intenta de nuevo"); free(b); return; }
  snprintf(act_ruta, sizeof act_ruta, "/tmp/app-%s", ver);
  int fd = open(act_ruta, O_WRONLY | O_CREAT | O_TRUNC, 0755);
  if (fd < 0 || write(fd, b, n) != (ssize_t)n) { act_fase = ACT_ERROR; snprintf(act_msg, sizeof act_msg, "No pude guardar la versión nueva"); if (fd >= 0) close(fd); free(b); return; }
  close(fd); free(b);
  act_fase = ACT_INSTALAR; snprintf(act_msg, sizeof act_msg, "Instalando la versión %s...", ver);
}

static char servidor[128];
static void *hilo_actualizar(void *arg) { (void)arg; actualizar_ahora(); return 0; }

// respuesta del TOS a una solicitud de Claude (se envia en un hilo aparte para no trabar la pantalla)
static char resp_cuerpo[256], resp_id[24];
static volatile int refrescar;
static volatile int resp_estado;   // 0 nada, 1 enviando, 2 enviado, 3 error
static void *hilo_responder(void *arg) {
  (void)arg; unsigned char *b; size_t n; char err[96];
  const char *clave = getenv("TABLERO_CLAVE");
  int code = https_post_auth(servidor, "/api/responder", clave, "application/json", (unsigned char *)resp_cuerpo, strlen(resp_cuerpo), &b, &n, 4096, err, sizeof err);
  free(b);
  resp_estado = code == 200 ? 2 : 3;
  refrescar = 1;   // pedir el estado de nuevo enseguida
  return 0;
}
static void responder(const char *id, const char *cuerpo_json) {
  snprintf(resp_id, sizeof resp_id, "%s", id); snprintf(resp_cuerpo, sizeof resp_cuerpo, "%s", cuerpo_json);
  resp_estado = 1; pthread_t t; pthread_create(&t, 0, hilo_responder, 0); pthread_detach(t);
}

static void *hilo_red(void *arg) {
  (void)arg;
  char err[96]; time_t cfg_t = 0; int intervalo = 20;
  const char *clave = getenv("TABLERO_CLAVE");
  while (!salir) {
    unsigned char *b; size_t n;
    if (!servidor[0] || time(0) - cfg_t > 600) {   // la direccion del servidor vive en el repo
      if (https_get(REPO_HOST, CONFIG_PATH, &b, &n, 4096, err, sizeof err) == 200) {
        cfg_t = time(0);
        for (char *l = strtok((char *)b, "\n"); l; l = strtok(0, "\n")) sscanf(l, "servidor=%127s", servidor);
        if (servidor[0]) memoria_guardar("servidor.txt", servidor, strlen(servidor));
      }
      free(b);
    }
    char msg[96] = "";
    if (!clave || !clave[0]) snprintf(msg, sizeof msg, "Falta la clave del telefono (base)");
    else if (!servidor[0] || !strcmp(servidor, "pendiente")) snprintf(msg, sizeof msg, "Falta configurar el servidor de estado");
    else {
      // el servidor dice cada cuanto volver a preguntar: 5 s si Claude esta activo, 30 s si no (asi se gasta poco)
      int code = https_get_auth(servidor, "/api/estado", clave, &b, &n, 12000, err, sizeof err);
      if (code == 200) {
        char *iv = strstr((char *)b, "I|"); if (iv) { int s = atoi(iv + 2); if (s >= 3 && s <= 120) intervalo = s; }
        pthread_mutex_lock(&mx); snprintf(datos, sizeof datos, "%s", (char *)b); datos_t = time(0); aviso[0] = 0; datos_de_memoria = 0; pthread_mutex_unlock(&mx);
        static time_t guardado; if (time(0) - guardado > 120) {   // copia en memoria cada 2 min (sin solicitudes pendientes)
          guardado = time(0); static char c[8192]; int k = 0;
          for (char *l = (char *)b; *l && k < (int)sizeof c - 200; ) { char *z = strchr(l, '\n'); int len = z ? (int)(z - l) : (int)strlen(l);
            if (!(l[0] == 'P' || l[0] == 'Q') && k + len + 1 < (int)sizeof c) { memcpy(c + k, l, len); c[k + len] = '\n'; k += len + 1; }
            l += len + (z ? 1 : 0); }
          memoria_guardar("datos.txt", c, k);
        }
      } else if (code == 401) snprintf(msg, sizeof msg, "El servidor rechazo la clave");
      else if (code < 0) snprintf(msg, sizeof msg, "Red: %.60s", err);
      else snprintf(msg, sizeof msg, "Servidor respondio %d", code);
      free(b);
    }
    if (msg[0]) { pthread_mutex_lock(&mx); snprintf(aviso, sizeof aviso, "%s", msg); pthread_mutex_unlock(&mx); }
    int espera = msg[0] ? 10 : intervalo;
    for (int i = 0; i < espera * 4 && !salir && !refrescar; i++) usleep(250000);
    refrescar = 0;
  }
  return 0;
}

// ------------------------------------------------------------ dibujo
static void hace(int seg, char *out, int n) {
  if (seg < 60) snprintf(out, n, "hace %d s", seg);
  else if (seg < 3600) snprintf(out, n, "hace %d min", seg / 60);
  else if (seg < 86400) snprintf(out, n, "hace %d h", seg / 3600);
  else snprintf(out, n, "hace %d d", seg / 86400);
}
static int campos(char *l, char **f, int max) { int k = 0; f[k++] = l; for (char *p = l; *p && k < max; p++) if (*p == '|') { *p = 0; f[k++] = p + 1; } return k; }
static void recortar(char *s, int cols) { if ((int)strlen(s) > cols) { s[cols - 1] = 0; strcat(s, "~"); } }
static void badge(int xr, int y, const char *t, int r, int g, int b) {
  int w = text_w(F_SML, t) + 16; rect(xr - w, y, w, 26, r / 4, g / 4, b / 4); frame(xr - w, y, w, 26, 2, r, g, b); text(xr - w + 8, y + 3, F_SML, r, g, b, t);
}


// ------------------------------------------------------------ alarma (hilo aparte: vibra y pita)
static volatile int alarma_on, alarma_fuerte, solo_vibrar, volumen = 7, vista_previa;
static char alarma_txt[96], alarma_proy[48];
static void *hilo_alarma(void *arg) {
  (void)arg;
  int hay_sonido = -1;
  while (!salir) {
    static int vol_puesto = -1;
    if (vista_previa && !solo_vibrar) {   // al cambiar el volumen: un bip corto de muestra
      vista_previa = 0;
      if (hay_sonido < 0) hay_sonido = sonido_preparar() == 0;
      if (hay_sonido) { sonido_volumen(volumen); vol_puesto = volumen; sonido_pitido(1760, 150); sonido_silencio(100); sonido_cerrar(); }
      hay_sonido = -1;   // la proxima vez se abre de nuevo desde cero
      continue;
    }
    vista_previa = 0;
    static int sonando;
    if (!alarma_on) { if (sonando) { sonido_cerrar(); sonando = 0; hay_sonido = -1; } usleep(100000); continue; }
    if (!sonando) sonando = 1;
    if (!solo_vibrar && hay_sonido < 0) hay_sonido = sonido_preparar() == 0;
    if (hay_sonido > 0 && vol_puesto != volumen) { sonido_volumen(volumen); vol_puesto = volumen; }
    if (hay_sonido > 0 && sonando == 1) { sonido_volumen(volumen); sonando = 2; }   // reaplicar volumen al abrir
    for (int i = 0; i < 3 && alarma_on; i++) {   // bip-bip-bip con vibracion
      vibrar(350);
      if (hay_sonido > 0 && !solo_vibrar) { sonido_pitido(1760, 180); sonido_silencio(120); sonido_kernel(); } else usleep(300000);
    }
    if (!alarma_fuerte) alarma_on = 0;          // aviso suave: una sola rafaga
    // pausa entre rafagas: si hay sonido se rellena con silencio para que el audio no se corte y se trabe
    for (int i = 0; i < 9 && alarma_on; i++) { if (hay_sonido > 0 && !solo_vibrar) sonido_silencio(100); else usleep(100000); }
  }
  return 0;
}

// ------------------------------------------------------------ botones en pantalla
typedef struct { int x, y, w, h; } Caja;
static int dentro(Caja c, int x, int y) { return x >= c.x && x < c.x + c.w && y >= c.y && y < c.y + c.h; }
static void boton(Caja c, const char *t, int activo) {
  rect(c.x, c.y, c.w, c.h, activo ? 40 : 22, activo ? 40 : 22, activo ? 48 : 26);
  frame(c.x, c.y, c.w, c.h, 1, 70, 70, 80);
  text(c.x + (c.w - text_w(F_SML, t)) / 2, c.y + (c.h - 20) / 2, F_SML, 220, 220, 220, t);
}


// ------------------------------------------------------------ solicitudes de Claude (permisos y preguntas)
static char pend_id[24], pend_tipo[16], pend_proy[48], pend_herr[40], pend_det[200], visto_id[24], respondido_id[24];
static int pend_seg, nq, q_actual, q_sel[4], alarma_por_pend;
static char q_txt[4][170], q_head[4][24], q_opt[4][4][44]; static int q_multi[4], q_nopt[4];
static void leer_pendiente(const char *d) {
  static char c[8192]; snprintf(c, sizeof c, "%s", d);
  pend_id[0] = 0; nq = 0;
  for (char *l = strtok(c, "\n"); l; l = strtok(0, "\n")) {
    char *f[8]; int k = 0; f[k++] = l; for (char *p = l; *p && k < 8; p++) if (*p == '|') { *p = 0; f[k++] = p + 1; }
    if (l[0] == 'P' && k >= 7 && !pend_id[0]) {
      snprintf(pend_id, sizeof pend_id, "%s", f[1]); snprintf(pend_tipo, sizeof pend_tipo, "%s", f[2]);
      snprintf(pend_proy, sizeof pend_proy, "%s", f[3]); snprintf(pend_herr, sizeof pend_herr, "%s", f[4]);
      snprintf(pend_det, sizeof pend_det, "%s", f[5]); pend_seg = atoi(f[6]);
    } else if (l[0] == 'Q' && k >= 7 && pend_id[0] && !strcmp(f[1], pend_id) && nq < 4) {
      int i = nq++;
      snprintf(q_txt[i], sizeof q_txt[i], "%s", f[3]); snprintf(q_head[i], sizeof q_head[i], "%s", f[4]); q_multi[i] = atoi(f[5]);
      q_nopt[i] = 0; char *o = f[6];
      while (o && *o && q_nopt[i] < 4) { char *z = strchr(o, '~'); if (z) *z = 0; snprintf(q_opt[i][q_nopt[i]++], 44, "%s", o); o = z ? z + 1 : 0; }
    }
  }
}
static int texto_envuelto(int x, int y, int font, int cols, int maxl, int r, int g, int b, const char *s) {
  int n = strlen(s), alto = font == F_BIG ? 34 : 22;
  for (int i = 0, l = 0; i < n && l < maxl; l++) {
    int k = n - i > cols ? cols : n - i;
    if (n - i > cols) { int j = k; while (j > cols / 2 && s[i + j] != ' ') j--; if (s[i + j] == ' ') k = j; }
    char t[128]; snprintf(t, sizeof t, "%.*s", k, s + i); text(x, y, font, r, g, b, t);
    y += alto; i += k; while (s[i] == ' ') i++;
  }
  return y;
}
static Caja caja_opcion(int k) { Caja c = {30, 400 + k * 80, W - 60, 68}; return c; }
static Caja b_permitir = {30, 560, 420, 90}, b_denegar = {30, 670, 420, 90}, b_enviar = {30, 720, 420, 64};
static void enviar_pregunta(void) {
  char j[256]; int o = snprintf(j, sizeof j, "{\"id\":\"%s\",\"r\":[", pend_id);
  for (int i = 0; i < nq; i++) {
    o += snprintf(j + o, sizeof j - o, "%s[", i ? "," : ""); int first = 1;
    for (int k = 0; k < 4; k++) if (q_sel[i] & (1 << k)) { o += snprintf(j + o, sizeof j - o, "%s%d", first ? "" : ",", k); first = 0; }
    o += snprintf(j + o, sizeof j - o, "]");
  }
  snprintf(j + o, sizeof j - o, "]}");
  snprintf(respondido_id, sizeof respondido_id, "%s", pend_id); responder(pend_id, j);
}


// ------------------------------------------------------------ pantalla "Consumo de Vercel"
static pthread_mutex_t mxc = PTHREAD_MUTEX_INITIALIZER;
static char consumo_txt[16384], consumo_err[96]; static volatile int consumo_estado, consumo_forzar, consumo_pestana;   // 0 Vercel, 1 Claude
static void *hilo_consumo(void *arg) {
  (void)arg; unsigned char *b; size_t n; char err[96];
  const char *clave = getenv("TABLERO_CLAVE");
  const char *ruta = consumo_pestana ? "/api/consumo-claude" : consumo_forzar ? "/api/consumo?forzar=1" : "/api/consumo";
  int code = https_get_auth(servidor, ruta, clave, &b, &n, 16000, err, sizeof err);
  const char *arch = consumo_pestana ? "consumo-claude.txt" : "consumo-vercel.txt";
  if (code == 200) memoria_guardar(arch, b, n);
  static char g[16384]; int hay_copia = code != 200 && memoria_leer(arch, g, sizeof g, 0) > 0;
  pthread_mutex_lock(&mxc);
  if (hay_copia) { snprintf(consumo_txt, sizeof consumo_txt, "%sE|Sin conexión: datos guardados\n", g); consumo_estado = 2; }
  else if (code == 200) { snprintf(consumo_txt, sizeof consumo_txt, "%s", (char *)b); consumo_estado = 2; }
  else { if (code < 0) snprintf(consumo_err, sizeof consumo_err, "%.80s", err); else snprintf(consumo_err, sizeof consumo_err, "El servidor respondió %d", code); consumo_estado = 3; }
  pthread_mutex_unlock(&mxc);
  free(b); return 0;
}
static void pedir_consumo(int forzar) {
  if (consumo_estado == 1 || !servidor[0]) return;
  consumo_forzar = forzar; consumo_estado = 1; pthread_t t; pthread_create(&t, 0, hilo_consumo, 0); pthread_detach(t);
}
// ------------------------------------------------------------ modo streamer
// Cuando esta activo, los datos se censuran apenas se copian para dibujar: nombres de proyecto -> "Proyecto A",
// tareas, comandos, commits, preguntas, errores, WiFi e IP -> textos genericos. Los ids no se tocan (las
// respuestas a Claude siguen funcionando). Asi ninguna pantalla, alarma ni captura puede mostrar el dato real.
static volatile int streamer;
static char alias_nom[16][48]; static int nalias;
static const char *alias(const char *nom) {
  static char out[16][24];
  if (!nom[0]) return "";
  for (int i = 0; i < nalias; i++) if (!strcmp(alias_nom[i], nom)) { snprintf(out[i], 24, "Proyecto %c", 'A' + i); return out[i]; }
  if (nalias < 16) { int i = nalias++; snprintf(alias_nom[i], 48, "%s", nom); snprintf(out[i], 24, "Proyecto %c", 'A' + i); return out[i]; }
  return "Proyecto";
}
static void censurar(char *buf, size_t tam) {
  if (!streamer) return;
  static char ent[8192], sal[8192]; snprintf(ent, sizeof ent, "%s", buf); int k = 0; sal[0] = 0;
  for (char *l = strtok(ent, "\n"); l; l = strtok(0, "\n")) {
    char *f[8]; int n = 0; f[n++] = l; for (char *p = l; *p && n < 8; p++) if (*p == '|') { *p = 0; f[n++] = p + 1; }
    char lin[400];
    if (l[0] == 'C' && n >= 6) {
      const char *det = strcasestr(f[4], "permission") || strcasestr(f[4], "permiso") ? "Necesita tu permiso"
                      : !strcmp(f[2], "espera") ? "Esperando tu respuesta" : !strcmp(f[2], "termino") ? "Tarea terminada" : "Trabajando en una tarea";
      snprintf(lin, sizeof lin, "C|%s|%s|%s|%s|", alias(f[1]), f[2], f[3], det);
      for (int i = 6; i < n; i++) { strncat(lin, "|", sizeof lin - strlen(lin) - 1); }
    } else if (l[0] == 'V' && n >= 7) snprintf(lin, sizeof lin, "V|%s|%s|%s|%s|Despliegue|", alias(f[1]), f[2], f[3], f[4]);
    else if (l[0] == 'P' && n >= 7) snprintf(lin, sizeof lin, "P|%s|%s|%s|%s|Detalle oculto (modo streamer)|%s", f[1], f[2], alias(f[3]), f[4], f[6]);
    else if (l[0] == 'Q' && n >= 7) {
      int no = 1; for (char *p = f[6]; *p; p++) if (*p == '~') no++;
      char op[200] = ""; for (int i = 0; i < no && i < 4; i++) { char t[16]; snprintf(t, sizeof t, "%sOpción %d", i ? "~" : "", i + 1); strncat(op, t, sizeof op - strlen(op) - 1); }
      snprintf(lin, sizeof lin, "Q|%s|%s|Pregunta oculta (modo streamer)|Pregunta|%s|%s", f[1], f[2], f[5], op);
    } else if (l[0] == 'E' && n >= 2) snprintf(lin, sizeof lin, "E|Un servicio no respondió");
    else { for (int i = 1; i < n; i++) f[i][-1] = '|'; snprintf(lin, sizeof lin, "%s", l); }
    int L = strlen(lin); if (k + L + 2 >= (int)sizeof sal) break;
    memcpy(sal + k, lin, L); sal[k + L] = '\n'; k += L + 1; sal[k] = 0;
  }
  snprintf(buf, tam, "%s", sal);
}
// consumo: proyectos de la pestana Claude y mensajes de error
static void censurar_consumo(char *buf, size_t tam) {
  if (!streamer) return;
  static char ent[16384], sal[16384]; snprintf(ent, sizeof ent, "%s", buf); int k = 0;
  for (char *l = strtok(ent, "\n"); l; l = strtok(0, "\n")) {
    char lin[300];
    if (l[0] == 'J') { char *a = strchr(l, '|'), *b = a ? strchr(a + 1, '|') : 0, *c = b ? strchr(b + 1, '|') : 0;
      if (c) { *b = 0; *c = 0; snprintf(lin, sizeof lin, "%s|%s|%s", l, consumo_pestana ? alias(b + 1) : b + 1, c + 1); } else snprintf(lin, sizeof lin, "%s", l); }
    else if (l[0] == 'U' && strstr(l, "Contexto · ")) { char *p = strstr(l, "Contexto · ") + strlen("Contexto · "), *z = strchr(p, '|');
      char nom[48]; snprintf(nom, sizeof nom, "%.*s", z ? (int)(z - p) : (int)strlen(p), p); *p = 0; snprintf(lin, sizeof lin, "%s%s%s", l, alias(nom), z ? z : ""); }
    else if (l[0] == 'E' && !strstr(l, "Sin conexión") && !strstr(l, "Aún no hay")) snprintf(lin, sizeof lin, "E|No disponible en este momento");
    else snprintf(lin, sizeof lin, "%s", l);
    int L = strlen(lin); if (k + L + 2 >= (int)sizeof sal) break; memcpy(sal + k, lin, L); sal[k + L] = '\n'; k += L + 1;
  }
  sal[k] = 0; snprintf(buf, tam, "%s", sal);
}
// numeros legibles: 382200 -> "382 mil", 0.2184 horas -> "13 min"
static void cifra(double v, const char *unidad, char *out, int n) {
  char u[24]; snprintf(u, sizeof u, "%s", unidad);
  if (!strcmp(u, "%")) { snprintf(out, n, v < 10 && v != (int)v ? "%.1f %%" : "%.0f %%", v); return; }
  if (!strcmp(u, "USD")) { snprintf(out, n, "$%.2f", v); return; }
  if (strstr(u, "Hour") && !strstr(u, "GB") && v < 1) { snprintf(out, n, "%.0f min", v * 60); return; }
  if (!strcmp(u, "Invocations")) snprintf(u, sizeof u, "llamadas"); else if (!strcmp(u, "Requests")) snprintf(u, sizeof u, "pedidos");
  else if (!strcmp(u, "Hours")) snprintf(u, sizeof u, "h"); else if (!strcmp(u, "GB-Hours")) snprintf(u, sizeof u, "GB-h");
  if (v >= 1e6) snprintf(out, n, "%.2f M %s", v / 1e6, u);
  else if (v >= 1e4) snprintf(out, n, "%.0f mil %s", v / 1e3, u);
  else if (v >= 100) snprintf(out, n, "%.0f %s", v, u);
  else snprintf(out, n, "%.2f %s", v, u);
}
#define NSERV 6
static struct { char nom[44], uni[20]; double cant, lim, costo; double dia[14]; char dlab[14][6]; int nd; char proy[5][34]; double pc[5]; int np; char extra[40]; } serv[NSERV];
static int nserv, serv_sel; static char cons_desde[12], cons_hasta[12], cons_titulo[32] = "Por proyecto", cons_nota[100], cons_tit[40]; static int cons_edad;
static void leer_consumo(void) {
  static char c[16384]; pthread_mutex_lock(&mxc); snprintf(c, sizeof c, "%s", consumo_txt); pthread_mutex_unlock(&mxc);
  censurar_consumo(c, sizeof c);
  nserv = 0; consumo_err[0] = 0; cons_nota[0] = 0; cons_tit[0] = 0; snprintf(cons_titulo, sizeof cons_titulo, "Por proyecto");
  for (char *l = strtok(c, "\n"); l; l = strtok(0, "\n")) {
    char *f[7]; int k = 0; f[k++] = l; for (char *p = l; *p && k < 7; p++) if (*p == '|') { *p = 0; f[k++] = p + 1; }
    if (l[0] == 'R' && k >= 4) { snprintf(cons_desde, sizeof cons_desde, "%s", f[1]); snprintf(cons_hasta, sizeof cons_hasta, "%s", f[2]); cons_edad = atoi(f[3]); }
    else if (l[0] == 'E' && k >= 2) snprintf(consumo_err, sizeof consumo_err, "%.90s", f[1]);
    else if (l[0] == 'L' && k >= 2) snprintf(cons_titulo, sizeof cons_titulo, "%s", f[1]);
    else if (l[0] == 'N' && k >= 2) snprintf(cons_nota, sizeof cons_nota, "%s", f[1]);
    else if (l[0] == 'T' && k >= 2) snprintf(cons_tit, sizeof cons_tit, "%s", f[1]);
    else if (l[0] == 'X' && k >= 3) { for (int i = 0; i < nserv; i++) if (!strcmp(serv[i].nom, f[1])) snprintf(serv[i].extra, sizeof serv[i].extra, "%s", f[2]); }
    else if (l[0] == 'U' && k >= 6 && nserv < NSERV) {
      int i = nserv++; memset(&serv[i], 0, sizeof serv[i]);
      snprintf(serv[i].nom, sizeof serv[i].nom, "%s", f[1]); serv[i].cant = atof(f[2]); snprintf(serv[i].uni, sizeof serv[i].uni, "%s", f[3]);
      serv[i].lim = atof(f[4]); serv[i].costo = atof(f[5]);
    } else if ((l[0] == 'D' || l[0] == 'J') && k >= 4) {
      for (int i = 0; i < nserv; i++) if (!strcmp(serv[i].nom, f[1])) {
        if (l[0] == 'D' && serv[i].nd < 14) { snprintf(serv[i].dlab[serv[i].nd], 6, "%s", f[2]); serv[i].dia[serv[i].nd++] = atof(f[3]); }
        if (l[0] == 'J' && serv[i].np < 5) { snprintf(serv[i].proy[serv[i].np], 34, "%s", f[2]); serv[i].pc[serv[i].np++] = atof(f[3]); }
      }
    }
  }
  if (serv_sel >= nserv) serv_sel = 0;
}
static void color_uso(double pct, int *r, int *g, int *b) {
  if (pct >= 0.8) { *r = 239; *g = 83; *b = 80; } else if (pct >= 0.5) { *r = 253; *g = 216; *b = 53; } else { *r = 102; *g = 187; *b = 106; }
}
static Caja b_cons_act = {20, 730, 214, 56}, b_cons_volver = {246, 730, 214, 56}, b_tab_vercel = {20, 6, 214, 42}, b_tab_claude = {246, 6, 214, 42};
// ---- graficos circulares (fondo negro: el borde suave se logra escalando el color)
// arco de anillo: desde las 12 en sentido horario, de la fraccion f0 a f1 (0..1)
static void arco(int cx, int cy, int ro, int grosor, double f0, double f1, int r, int g, int b) {
  double ri = ro - grosor;
  for (int y = -ro - 1; y <= ro + 1; y++) for (int x = -ro - 1; x <= ro + 1; x++) {
    double d = sqrt((double)x * x + (double)y * y);
    double cob = fmin(ro + 0.5 - d, d - ri + 0.5); if (cob <= 0) continue; if (cob > 1) cob = 1;
    double ang = atan2((double)x, (double)-y) / (2 * M_PI); if (ang < 0) ang += 1;
    if (ang < f0 || ang >= f1) continue;
    px(cx + x, cy + y, (int)(r * cob), (int)(g * cob), (int)(b * cob));
  }
}
static const int PALETA[6][3] = {{66, 165, 245}, {255, 167, 38}, {171, 71, 188}, {38, 198, 218}, {239, 83, 80}, {156, 204, 101}};
// posicion de cada servicio: los que tienen limite van como anillo arriba (hasta 3), el resto como fila compacta
static int n_anillos(void) { int n = 0; for (int i = 0; i < nserv; i++) if (serv[i].lim > 0 && n < 3) n++; return n; }
static Caja fila_serv(int i) {
  int na = n_anillos(), k = 0, fila = 0;
  for (int j = 0; j < i; j++) { if (serv[j].lim > 0 && k < na) k++; else fila++; }
  if (serv[i].lim > 0 && k < na) { int w = W / (na ? na : 1); Caja c = {k * w, 80, w, 214}; return c; }
  Caja c = {14, (na ? 300 : 84) + fila * 44, 452, 42}; return c;
}
static void dibujar_consumo(void) {
  char t[128], v[64];
  gfx_clear(0, 0, 0);
  boton(b_tab_vercel, "Vercel", consumo_pestana == 0); boton(b_tab_claude, "Claude", consumo_pestana == 1);
  { Caja p = consumo_pestana ? b_tab_claude : b_tab_vercel; frame(p.x, p.y, p.w, p.h, 3, 66, 165, 245); rect(p.x + 3, p.y + p.h - 6, p.w - 6, 3, 66, 165, 245); }
  if (consumo_estado == 1 && !nserv) snprintf(t, sizeof t, "Cargando...");
  else if (consumo_estado == 3) snprintf(t, sizeof t, "Error: %.40s", consumo_err);
  else snprintf(t, sizeof t, "%s%s30 días · hace %d min%s", cons_nota, cons_nota[0] ? " · " : "", cons_edad, consumo_estado == 1 ? " · actualizando" : "");
  text(20, 54, F_SML, 150, 150, 150, t);
  int na = n_anillos(), ultimo_y = 84;
  for (int i = 0; i < nserv; i++) {
    Caja c = fila_serv(i); int sel = i == serv_sel, r, g, b;
    if (serv[i].lim > 0 && c.h > 100) {   // ---- anillo de progreso
      double pct = serv[i].cant / serv[i].lim; color_uso(pct, &r, &g, &b);
      int ro = na >= 3 ? 58 : 66, cx = c.x + c.w / 2, cy = c.y + 12 + ro;
      if (sel) arco(cx, cy, ro + 6, 3, 0, 1, 66, 165, 245);
      arco(cx, cy, ro, 14, 0, 1, 40, 40, 48);
      arco(cx, cy, ro, 14, 0, pct > 1 ? 1 : pct, r, g, b);
      snprintf(t, sizeof t, pct < 0.1 && pct > 0 ? "%.1f%%" : "%.0f%%", pct * 100);
      text(cx - text_w(F_BIG, t) / 2, cy - 16, F_BIG, r, g, b, t);
      snprintf(t, sizeof t, "%s", serv[i].nom); recortar(t, na >= 3 ? 15 : 22);
      text(cx - text_w(F_SML, t) / 2, cy + ro + 10, F_SML, sel ? 255 : 230, sel ? 255 : 230, sel ? 255 : 230, t);
      if (serv[i].extra[0]) snprintf(v, sizeof v, "%s", serv[i].extra); else cifra(serv[i].cant, serv[i].uni, v, sizeof v);
      recortar(v, na >= 3 ? 15 : 23);
      text(cx - text_w(F_SML, v) / 2, cy + ro + 32, F_SML, 150, 150, 150, v);
      if (c.y + c.h > ultimo_y) ultimo_y = c.y + c.h;
    } else {                               // ---- fila compacta
      rect(c.x, c.y, c.w, c.h - 4, sel ? 30 : 16, sel ? 34 : 16, sel ? 48 : 20);
      if (sel) frame(c.x, c.y, c.w, c.h - 4, 2, 66, 165, 245);
      snprintf(t, sizeof t, "%s", serv[i].nom); recortar(t, 24); text(c.x + 10, c.y + 9, F_SML, 240, 240, 240, t);
      cifra(serv[i].cant, serv[i].uni, v, sizeof v);
      if (serv[i].costo > 0 && strcmp(serv[i].uni, "USD")) snprintf(v + strlen(v), sizeof v - strlen(v), " $%.2f", serv[i].costo);
      text(c.x + c.w - 10 - text_w(F_SML, v), c.y + 9, F_SML, 200, 200, 200, v);
      if (c.y + c.h > ultimo_y) ultimo_y = c.y + c.h;
    }
  }
  if (consumo_err[0] && consumo_estado == 2) { texto_envuelto(20, ultimo_y + 4, F_SML, 44, 2, 239, 83, 80, consumo_err); ultimo_y += 48; }
  if (!nserv) return;
  // ---- grafico por dia del servicio elegido
  int i = serv_sel, y0 = ultimo_y + 8, gh = 120; if (y0 < 396) { gh += 396 - y0 > 40 ? 40 : 396 - y0; }
  snprintf(t, sizeof t, "Por día: %s", serv[i].nom); recortar(t, 32); text(20, y0, F_SML, 255, 200, 80, t);
  double mx = 0; for (int d = 0; d < serv[i].nd; d++) if (serv[i].dia[d] > mx) mx = serv[i].dia[d];
  int gy = y0 + 26, bw = (W - 60) / 14;
  if (serv[i].lim > 0 && strcmp(serv[i].uni, "%")) {   // "ritmo maximo": el limite mensual repartido en 30 dias
    double ritmo = serv[i].lim / 30; if (ritmo > mx) mx = ritmo;
    int ly = gy + gh - (int)(gh * ritmo / (mx ? mx : 1));
    for (int x = 40; x < W - 20; x += 8) rect(x, ly, 4, 1, 239, 83, 80);
    text(W - 20 - text_w(F_SML, "ritmo máximo"), ly + 4, F_SML, 239, 83, 80, "ritmo máximo");
  }
  for (int d = 0; d < serv[i].nd; d++) {
    int h = mx > 0 ? (int)(gh * serv[i].dia[d] / mx) : 0, hoy = d == serv[i].nd - 1;
    rect(40 + d * bw, gy + gh - h, bw - 4, h, hoy ? 102 : 66, hoy ? 187 : 165, hoy ? 106 : 245);
    if (d % 4 == 1 || hoy) text(40 + d * bw - 8, gy + gh + 4, F_SML, 110, 110, 110, serv[i].dlab[d]);
  }
  cifra(mx, serv[i].uni, v, sizeof v); text(W - 20 - text_w(F_SML, v), y0, F_SML, 110, 110, 110, v);
  rect(38, gy + gh, W - 58, 1, 70, 70, 80);
  // ---- desglose como dona + leyenda
  int py = gy + gh + 30; double tot = 0; for (int p = 0; p < serv[i].np; p++) tot += serv[i].pc[p];
  if (serv[i].np == 0 || tot <= 0 || py + 120 > 726) return;
  text(20, py, F_SML, 255, 200, 80, cons_titulo);
  int ro = 48, cx = 20 + ro + 6, cy = py + 28 + ro > 726 - ro ? 726 - ro : py + 28 + ro; double f0 = 0;
  for (int p = 0; p < serv[i].np; p++) {
    double f1 = f0 + serv[i].pc[p] / tot; if (p == serv[i].np - 1) f1 = 1;
    arco(cx, cy, ro, 20, f0, f1, PALETA[p % 6][0], PALETA[p % 6][1], PALETA[p % 6][2]); f0 = f1;
  }
  snprintf(t, sizeof t, "%d", serv[i].np); 
  int ly = cy - serv[i].np * 12;
  for (int p = 0; p < serv[i].np; p++, ly += 24) {
    rect(150, ly + 5, 12, 12, PALETA[p % 6][0], PALETA[p % 6][1], PALETA[p % 6][2]);
    snprintf(t, sizeof t, "%s", serv[i].proy[p]); recortar(t, 20); text(172, ly, F_SML, 230, 230, 230, t);
    snprintf(t, sizeof t, "%.0f%%", serv[i].pc[p] / tot * 100); text(W - 20 - text_w(F_SML, t), ly, F_SML, 230, 230, 230, t);
  }
}
// ------------------------------------------------------------ volumen unico (alarmas y radio)
static time_t vol_aviso_hasta;
static void cambiar_volumen(int d, int aviso) {
  int v = volumen + d; if (v < 1) v = 1; if (v > 10) v = 10; volumen = v;
  radio_volumen(v);
  if (!radio_activa() && !solo_vibrar) vista_previa = 1;   // sin radio: bip de muestra
  if (aviso) vol_aviso_hasta = time(0) + 2;
  guardar_en = time(0) + 3;
}
// cuadro flotante "Volumen N" (botones fisicos) encima de cualquier pantalla
static char tecla_aviso[64]; static time_t tecla_aviso_hasta;
// notificacion "Claude terminó": arriba, unos segundos, con el prompt de la tarea; luego se quita sola
static char noti_proy[48], noti_txt[96]; static time_t noti_hasta; static int noti_rebloquear;
static void flip(void) {
  if (time(0) < noti_hasta) {
    rect(14, 40, W - 28, 96, 18, 30, 22); frame(14, 40, W - 28, 96, 2, 102, 187, 106);
    char t[96]; snprintf(t, sizeof t, "Claude terminó%s%s", noti_proy[0] ? " · " : "", noti_proy); recortar(t, 40);
    text(28, 48, F_SML, 102, 187, 106, t);
    // el prompt en dos lineas (cortando en un espacio si se puede)
    char a[64] = "", b[64] = ""; const char *p = noti_txt; int n = strlen(p);
    if (n <= 40) snprintf(a, sizeof a, "%s", p);
    else { int c = 40; while (c > 20 && p[c] != ' ') c--; if (p[c] != ' ') c = 40;
           snprintf(a, sizeof a, "%.*s", c, p); snprintf(b, sizeof b, "%s", p + c + (p[c] == ' ')); recortar(b, 40); }
    text(28, 76, F_SML, 240, 240, 240, a);
    if (b[0]) text(28, 102, F_SML, 240, 240, 240, b);
  }
  int seg = captura_grabando();
  if (seg) {   // grabando: punto rojo y tiempo arriba a la derecha
    char t[24]; snprintf(t, sizeof t, "REC %d:%02d", (seg - 1) / 60, (seg - 1) % 60);
    int x = W - 22 - text_w(F_SML, t); rect(x - 34, 6, text_w(F_SML, t) + 46, 30, 20, 0, 0); frame(x - 34, 6, text_w(F_SML, t) + 46, 30, 1, 239, 83, 80);
    if (seg % 2) for (int dy = -7; dy <= 7; dy++) for (int dx = -7; dx <= 7; dx++) if (dx * dx + dy * dy <= 49) px(x - 18 + dx, 21 + dy, 239, 83, 80);
    text(x, 11, F_SML, 255, 255, 255, t);
  }
  {   // avisos de captura o de teclas, abajo
    char t[96]; int c = 0; captura_aviso(t, sizeof t, &c);
    if (streamer && c == 2) snprintf(t, sizeof t, "No se pudo subir");
    if (!t[0] && time(0) <= tecla_aviso_hasta) snprintf(t, sizeof t, "%s", tecla_aviso);
    if (t[0]) {
      int w = text_w(F_SML, t) + 32; if (w > W - 20) w = W - 20;
      rect((W - w) / 2, H - 120, w, 40, 24, 26, 34);
      frame((W - w) / 2, H - 120, w, 40, 2, c == 1 ? 102 : c == 2 ? 239 : 66, c == 1 ? 187 : c == 2 ? 83 : 165, c == 1 ? 106 : c == 2 ? 80 : 245);
      text((W - text_w(F_SML, t)) / 2 > 14 ? (W - text_w(F_SML, t)) / 2 : 14, H - 110, F_SML, 240, 240, 240, t);
    }
  }
  if (time(0) <= vol_aviso_hasta) {
    rect(90, 330, 300, 110, 20, 22, 30); frame(90, 330, 300, 110, 2, 66, 165, 245);
    char t[24]; snprintf(t, sizeof t, "Volumen %d", volumen); text(240 - text_w(F_BIG, t) / 2, 346, F_BIG, 255, 255, 255, t);
    for (int i = 0; i < 10; i++) rect(140 + i * 20, 400, 16, 14, i < volumen ? 66 : 50, i < volumen ? 165 : 50, i < volumen ? 245 : 60);
  }
  gfx_flip();
}

// ------------------------------------------------------------ apagar / reiniciar
// Se deja todo en orden antes: radio y audio cerrados, memoria guardada y en solo lectura.
static void apagar_tos(int reiniciar) {
  gfx_clear(0, 0, 0);
  const char *t = reiniciar ? "Reiniciando..." : "Apagando...";
  text((W - text_w(F_BIG, t)) / 2, H / 2 - 16, F_BIG, 255, 255, 255, t); gfx_flip();
  if (captura_grabando()) { captura_video(); sleep(8); }   // terminar y subir el video en curso
  radio_parar(); usleep(400000); sonido_cerrar();
  sync(); mount(0, "/persist", 0, MS_REMOUNT | MS_RDONLY, 0); sync();
  sleep(1);
  if (!reiniciar) { gfx_backlight(0); pantalla(0); }
  reboot(reiniciar ? RB_AUTOBOOT : RB_POWER_OFF);
  // si el kernel no apago (no deberia pasar), al menos avisar
  pantalla(1); gfx_backlight(60); gfx_clear(0, 0, 0); text(20, H / 2, F_SML, 239, 83, 80, "No pude apagar: usa el botón de encendido"); gfx_flip(); sleep(5);
}

// ------------------------------------------------------------ pantalla "Tema y fondo"
static int tema_sel, fondo_sel;
#define MW 136
#define MH 92
static unsigned mini[NFONDOS][MW * MH]; static int mini_tema = -1;
static Caja caja_tema(int i) { Caja c = {20 + (i % 2) * 226, 92 + (i / 2) * 56, 214, 50}; return c; }
static Caja caja_fondo(int i) { Caja c = {20 + (i % 3) * 152, 352 + (i / 3) * 122, MW + 8, MH + 26}; return c; }
static Caja b_tvolver = {20, 730, 440, 56};
static void dibujar_tema(void) {
  char t[64];
  gfx_clear(0, 0, 0);
  text(20, 16, F_BIG, 80, 200, 255, "Tema y fondo");
  text(20, 64, F_SML, 255, 200, 80, "TEMA");
  for (int i = 0; i < NTEMAS; i++) {
    Caja c = caja_tema(i); int sel = i == tema_sel, col[3][3]; tema_colores(i, col);
    rect(c.x, c.y, c.w, c.h, 22, 22, 26);
    for (int k = 0; k < 3; k++) {   // muestra de colores del tema
      int cc[3]; for (int q = 0; q < 3; q++) cc[q] = k == 0 ? col[1][q] : k == 1 ? col[2][q] : (col[2][q] + 255) / 2;
      rect(c.x + 10 + k * 18, c.y + 15, 14, 20, cc[0], cc[1], cc[2]);
    }
    text(c.x + 72, c.y + 15, F_SML, 230, 230, 230, tema_nombre[i]);
    if (sel) frame(c.x, c.y, c.w, c.h, 3, 66, 165, 245); else frame(c.x, c.y, c.w, c.h, 1, 70, 70, 80);
  }
  text(20, 326, F_SML, 255, 200, 80, "FONDO");
  if (mini_tema != tema_sel) { for (int f = 0; f < NFONDOS; f++) fondo_generar(tema_sel, f, mini[f], MW, MH); mini_tema = tema_sel; }
  for (int f = 0; f < NFONDOS; f++) {
    Caja c = caja_fondo(f); int sel = f == fondo_sel;
    rect(c.x, c.y, c.w, c.h, 22, 22, 26);
    for (int y = 0; y < MH; y++) for (int x = 0; x < MW; x++) { unsigned v = mini[f][y * MW + x]; px(c.x + 4 + x, c.y + 4 + y, v >> 16, (v >> 8) & 255, v & 255); }
    snprintf(t, sizeof t, "%s", fondo_nombre[f]); text(c.x + (c.w - text_w(F_SML, t)) / 2, c.y + MH + 5, F_SML, 230, 230, 230, t);
    if (sel) frame(c.x, c.y, c.w, c.h, 3, 66, 165, 245); else frame(c.x, c.y, c.w, c.h, 1, 70, 70, 80);
  }
  boton(b_tvolver, "Volver", 0);
}

// ------------------------------------------------------------ ajustes guardados en el servidor (sobreviven a reinicios)
static void *hilo_guardar(void *arg) {
  char *cuerpo = arg; unsigned char *b; size_t n; char err[64];
  https_post_auth(servidor, "/api/ajustes", getenv("TABLERO_CLAVE"), "text/plain", (unsigned char *)cuerpo, strlen(cuerpo), &b, &n, 4096, err, sizeof err);
  free(b); free(cuerpo); return 0;
}
static void guardar_ajustes(int bi, int ai) {
  char *c = malloc(96); snprintf(c, 96, "t=%d;f=%d;v=%d;m=%d;b=%d;a=%d;s=%d", tema_sel, fondo_sel, volumen, solo_vibrar, bi, ai, streamer);
  memoria_guardar("ajustes.txt", c, strlen(c));
  if (!servidor[0]) { free(c); return; }
  pthread_t th; pthread_create(&th, 0, hilo_guardar, c); pthread_detach(th);
}

// ------------------------------------------------------------ pantalla "WiFi" y teclado
static WifiRed wred[WIFI_MAX]; static int nwred, wpag, wmenu = -1, wteclado; static char wsel[33], wclave[64]; static int wmodo, wver;
static Caja b_wbuscar = {300, 12, 164, 44}, b_want = {20, 730, 100, 56}, b_wvolver = {130, 730, 220, 56}, b_wsig = {360, 730, 100, 56};
static Caja b_wm1 = {40, 380, 400, 62}, b_wm2 = {40, 452, 400, 62}, b_wm3 = {40, 524, 400, 62};
static Caja fila_wifi(int i) { Caja c = {14, 120 + i * 60, 452, 56}; return c; }
static const char *nombre_red(int i) {   // en modo streamer los nombres de red no se muestran
  static char t[WIFI_MAX][16]; if (!streamer) return wred[i].ssid; snprintf(t[i], 16, "Red %d", i + 1); return t[i];
}
typedef struct { int x, y, w, c; char l[12]; } Tecla;
static int kb_chat;   // 1: teclado del chat (con ñ, coma y "Enviar"); 0: el de las contrasenas WiFi
static int teclas(Tecla *k) {   // c: caracter (0xF1 = ñ), -1 mayus, -2 borrar, -3 simbolos, -5 conectar/enviar
  static const char *f0 = "1234567890", *min[3] = {"qwertyuiop", "asdfghjkl_", "zxcvbnm"}, *sim[3] = {"!@#$%^&*()", "-_=+[]{};:", "'\",<>?/"};
  int n = 0, y0 = 420, h = 62;
  for (int r = 0; r < 4; r++) {
    const char *s = r == 0 ? f0 : wmodo == 2 ? sim[r - 1] : min[r - 1]; int x = r == 3 ? 72 : 0;
    if (r == 3) { k[n] = (Tecla){0, y0 + r * h, 72, -1, ""}; snprintf(k[n].l, 12, "%s", wmodo == 1 ? "MAYÚS" : "Mayús"); n++; }
    for (int i = 0; s[i]; i++) {
      int ch = (unsigned char)s[i]; if (kb_chat && r == 2 && wmodo != 2 && ch == '_') ch = 0xF1;   // ñ en el teclado del chat
      if (wmodo == 1 && ch >= 'a' && ch <= 'z') ch -= 32; if (wmodo == 1 && ch == 0xF1) ch = 0xD1;
      k[n] = (Tecla){x + i * 48, y0 + r * h, 48, ch, ""};
      if (ch >= 0x80) { k[n].l[0] = 0xC0 | (ch >> 6); k[n].l[1] = 0x80 | (ch & 63); } else k[n].l[0] = ch; n++; }
    if (r == 3) { k[n] = (Tecla){408, y0 + r * h, 72, -2, "Borrar"}; n++; }
  }
  int y = y0 + 4 * h;
  k[n++] = (Tecla){0, y, 72, -3, ""}; snprintf(k[n - 1].l, 12, "%s", wmodo == 2 ? "abc" : "?123");
  k[n++] = (Tecla){72, y, 48, ',', ","}; k[n++] = (Tecla){120, y, 168, ' ', "Espacio"}; k[n++] = (Tecla){288, y, 48, '.', "."};
  k[n++] = (Tecla){336, y, 144, -5, ""}; snprintf(k[n - 1].l, 12, "%s", kb_chat ? "Enviar" : "Conectar");
  return n;
}
static void dibujar_wifi(void) {
  char t[128], s[40], ip[20], m[96]; int oc;
  gfx_clear(0, 0, 0);
  wifi_estado(s, sizeof s, ip, sizeof ip, m, sizeof m, &oc);
  kb_chat = 0;
  if (wteclado) {   // ---- escribir la contrasena
    text(20, 16, F_BIG, 80, 200, 255, "Contraseña");
    snprintf(t, sizeof t, "Red: %s", streamer ? "(oculta)" : wsel); recortar(t, 44); text(20, 60, F_SML, 200, 200, 200, t);
    rect(14, 100, 452, 60, 22, 22, 26); frame(14, 100, 452, 60, 2, 66, 165, 245);
    int n = strlen(wclave); char v[70];
    if (wver && !streamer) snprintf(v, sizeof v, "%s", wclave); else { for (int i = 0; i < n && i < 63; i++) v[i] = '*'; v[n < 63 ? n : 63] = 0; }
    const char *vis = n > 40 ? v + n - 40 : v; text(26, 114, F_BIG, 255, 255, 255, vis);
    rect(26 + text_w(F_BIG, vis) + 2, 112, 3, 34, 66, 165, 245);
    snprintf(t, sizeof t, "%d caracteres (mínimo 8)", n); text(20, 172, F_SML, n >= 8 ? 130 : 239, n >= 8 ? 130 : 83, n >= 8 ? 130 : 80, t);
    if (!streamer) boton((Caja){300, 196, 164, 44}, wver ? "Ocultar" : "Ver", wver);
    boton((Caja){20, 330, 160, 56}, "Cancelar", 0);
    if (m[0]) { recortar(m, 44); text(20, 260, F_SML, 255, 200, 80, m); }
    Tecla k[48]; int nk = teclas(k);
    for (int i = 0; i < nk; i++) { Caja c = {k[i].x + 2, k[i].y + 2, k[i].w - 4, 58}; boton(c, k[i].l, (k[i].c == -1 && wmodo == 1) || (k[i].c == -3 && wmodo == 2)); }
    return;
  }
  text(20, 16, F_BIG, 80, 200, 255, "WiFi");
  boton(b_wbuscar, oc ? "Conectando..." : "Buscar redes", 0);
  if (s[0]) snprintf(t, sizeof t, "Conectado a %s · IP %s", streamer ? "la red" : s, streamer ? "oculta" : ip[0] ? ip : "..."); else snprintf(t, sizeof t, "Sin conexión WiFi");
  recortar(t, 44); text(20, 62, F_SML, s[0] ? 102 : 239, s[0] ? 187 : 83, s[0] ? 106 : 80, t);
  if (m[0]) { if (streamer && strstr(m, " a ")) snprintf(m, sizeof m, "%s", oc ? "Conectando..." : "Listo"); recortar(m, 44); text(20, 88, F_SML, 255, 200, 80, m); }
  nwred = wifi_lista(wred, WIFI_MAX);
  int paginas = (nwred + 9) / 10; if (paginas < 1) paginas = 1; if (wpag >= paginas) wpag = paginas - 1;
  if (!nwred) text(20, 140, F_SML, 150, 150, 150, "Toca \"Buscar redes\" para ver las que hay cerca");
  for (int i = 0; i < 10; i++) {
    int k = wpag * 10 + i; if (k >= nwred) break; if (i >= 10 || 120 + i * 60 + 56 > 720) break;
    Caja c = fila_wifi(i); WifiRed *r = &wred[k];
    rect(c.x, c.y, c.w, c.h - 4, r->conectada ? 24 : 16, r->conectada ? 36 : 16, r->conectada ? 28 : 20);
    if (r->conectada) frame(c.x, c.y, c.w, c.h - 4, 2, 102, 187, 106);
    snprintf(t, sizeof t, "%s", nombre_red(k)); recortar(t, 30); text(c.x + 10, c.y + 4, F_SML, r->cerca ? 240 : 140, r->cerca ? 240 : 140, r->cerca ? 240 : 140, t);
    snprintf(t, sizeof t, "%s%s%s", r->conectada ? "Conectada" : r->principal ? "Principal" : r->guardada ? "Guardada" : r->segura ? "Con contraseña" : "Abierta",
             r->cerca ? "" : " · no está cerca", r->segura && (r->conectada || r->guardada) ? " · con contraseña" : "");
    text(c.x + 10, c.y + 28, F_SML, r->conectada ? 102 : 130, r->conectada ? 187 : 130, r->conectada ? 106 : 130, t);
    if (r->cerca) {   // senal en 4 barras
      int nb = r->senal >= -55 ? 4 : r->senal >= -67 ? 3 : r->senal >= -78 ? 2 : 1;
      for (int b = 0; b < 4; b++) rect(c.x + c.w - 52 + b * 11, c.y + 38 - b * 8 - 8, 8, 8 + b * 8, b < nb ? 230 : 60, b < nb ? 230 : 60, b < nb ? 230 : 70);
    }
  }
  boton(b_want, "<", 0); boton(b_wvolver, "Volver", 0); boton(b_wsig, ">", 0);
  if (wmenu >= 0 && wmenu < nwred) {   // opciones de una red guardada
    WifiRed *r = &wred[wmenu];
    rect(20, 290, 440, 320, 30, 30, 38); frame(20, 290, 440, 320, 2, 66, 165, 245);
    snprintf(t, sizeof t, "%s", nombre_red(wmenu)); recortar(t, 26); text((W - text_w(F_BIG, t)) / 2, 318, F_BIG, 255, 255, 255, t);
    boton(b_wm1, r->conectada ? "Ya estás conectado" : "Conectar", 0);
    boton(b_wm2, r->principal ? "La principal no se puede olvidar" : "Olvidar esta red", 0);
    boton(b_wm3, "Cancelar", 0);
  }
}
static void toque_wifi(int tx, int ty, int *salir_pantalla) {
  kb_chat = 0;
  if (wteclado) {
    if (!streamer && dentro((Caja){300, 196, 164, 44}, tx, ty)) { wver = !wver; return; }
    if (dentro((Caja){20, 330, 160, 56}, tx, ty)) { wteclado = 0; memset(wclave, 0, sizeof wclave); return; }
    Tecla k[48]; int nk = teclas(k);
    for (int i = 0; i < nk; i++) if (tx >= k[i].x && tx < k[i].x + k[i].w && ty >= k[i].y && ty < k[i].y + 62) {
      int n = strlen(wclave), c = k[i].c;
      if (c == -1) wmodo = wmodo == 1 ? 0 : 1;
      else if (c == -3) wmodo = wmodo == 2 ? 0 : 2;
      else if (c == -2) { if (n) wclave[n - 1] = 0; }
      else if (c == -5) { if (n >= 8) { wifi_conectar(wsel, wclave); memset(wclave, 0, sizeof wclave); wteclado = 0; } }
      else if (n < 63 && c < 0x80) { wclave[n] = c; wclave[n + 1] = 0; if (wmodo == 1) wmodo = 0; }
      return;
    }
    return;
  }
  if (wmenu >= 0) {
    if (wmenu < nwred) {
      WifiRed *r = &wred[wmenu];
      if (dentro(b_wm1, tx, ty) && !r->conectada) wifi_conectar(r->ssid, "");
      else if (dentro(b_wm2, tx, ty) && !r->principal) wifi_olvidar(r->ssid);
      else if (!dentro(b_wm3, tx, ty)) return;
    }
    wmenu = -1; return;
  }
  int paginas = (nwred + 9) / 10;
  if (dentro(b_wvolver, tx, ty)) { *salir_pantalla = 1; return; }
  if (dentro(b_wbuscar, tx, ty)) { wifi_buscar(); return; }
  if (dentro(b_want, tx, ty)) { if (wpag > 0) wpag--; return; }
  if (dentro(b_wsig, tx, ty)) { if (wpag + 1 < paginas) wpag++; return; }
  for (int i = 0; i < 10; i++) { int k = wpag * 10 + i; if (k >= nwred || 120 + i * 60 + 56 > 720) break;
    if (dentro(fila_wifi(i), tx, ty)) {
      WifiRed *r = &wred[k];
      if (r->guardada || r->conectada) wmenu = k;
      else if (!r->segura) wifi_conectar(r->ssid, "");
      else { snprintf(wsel, sizeof wsel, "%s", r->ssid); wteclado = 1; wmodo = 0; wver = 0; memset(wclave, 0, sizeof wclave); }
      return;
    } }
}

// ------------------------------------------------------------ pantalla "Chat con Claude" (Claude Code en la PC)
// El TOS escribe al servidor; el puente de la PC (pc/tos-puente.mjs) ejecuta Claude Code en la carpeta del proyecto
// y devuelve lo que Claude dice y hace. Mientras el chat esta abierto se consulta cada 2-5 s; cerrado, nada.
#define NCHAT 160
static struct { int id; char tipo; char txt[1520]; } chat_it[NCHAT]; static int nchat_it;
static char chat_proy[44], chat_proys[16][44], chat_buf[1200]; static int chat_nproys, chat_proy_ocup[16];
static volatile int chat_activo, chat_desde, chat_ocupado, chat_puente = -1, chat_espera;
static int chat_scroll, chat_elegir, chat_teclado, chat_nueva, voz_error_visible;
static pthread_mutex_t mxch = PTHREAD_MUTEX_INITIALIZER;
static void chat_agregar(int id, char tipo, const char *t) {
  if (nchat_it == NCHAT) { memmove(chat_it, chat_it + 1, sizeof chat_it[0] * (NCHAT - 1)); nchat_it--; }
  chat_it[nchat_it].id = id; chat_it[nchat_it].tipo = tipo; snprintf(chat_it[nchat_it].txt, sizeof chat_it[0].txt, "%s", t); nchat_it++;
}
static void *hilo_chat(void *arg) {
  (void)arg;
  while (chat_activo) {
    char ruta[160]; unsigned char *b; size_t n; char err[96]; int espera = 5;
    pthread_mutex_lock(&mxch); snprintf(ruta, sizeof ruta, "/api/chat?proyecto=%s&desde=%d", chat_proy, chat_desde); pthread_mutex_unlock(&mxch);
    for (char *p = ruta; *p; p++) if (*p == ' ') *p = '+';
    int code = https_get_auth(servidor, ruta, getenv("TABLERO_CLAVE"), &b, &n, 200000, err, sizeof err);
    if (code == 200) {
      pthread_mutex_lock(&mxch); chat_nproys = 0;
      for (char *l = strtok((char *)b, "\n"); l; l = strtok(0, "\n")) {
        if (l[0] == 'B' && l[1] == '|') chat_puente = atoi(l + 2);
        else if (l[0] == 'I' && l[1] == '|') espera = atoi(l + 2);
        else if (l[0] == 'P' && l[1] == '|' && chat_nproys < 16) { char *z = strrchr(l, '|'); if (z) { *z = 0; snprintf(chat_proys[chat_nproys], 44, "%s", l + 2); chat_proy_ocup[chat_nproys++] = atoi(z + 1); } }
        else if (l[0] == 'T' && l[1] == '|') { int id = atoi(l + 2); char *t = strchr(l + 2, '|'); if (t && id > chat_desde) { chat_agregar(id, t[1], t + 3); chat_desde = id; } }
      }
      chat_ocupado = 0; for (int i = 0; i < chat_nproys; i++) if (!strcmp(chat_proys[i], chat_proy)) chat_ocupado = chat_proy_ocup[i];
      pthread_mutex_unlock(&mxch);
    } else chat_puente = -2;
    free(b);
    if (espera < 2) espera = 2;
    for (int i = 0; i < espera * 10 && chat_activo && !chat_espera; i++) usleep(100000);
    chat_espera = 0;
  }
  return 0;
}
static void chat_abrir(const char *proy) {
  pthread_mutex_lock(&mxch);
  if (proy && strcmp(proy, chat_proy)) { snprintf(chat_proy, sizeof chat_proy, "%s", proy); nchat_it = 0; chat_desde = 0; chat_scroll = 0; }
  pthread_mutex_unlock(&mxch);
  chat_elegir = !chat_proy[0]; chat_teclado = 0;
  if (!chat_activo) { chat_activo = 1; pthread_t t; pthread_create(&t, 0, hilo_chat, 0); pthread_detach(t); } else chat_espera = 1;
}
static void *hilo_chat_enviar(void *arg) {
  char *c = arg; unsigned char *b; size_t n; char err[96];
  int code = https_post_auth(servidor, "/api/chat", getenv("TABLERO_CLAVE"), "text/plain", (unsigned char *)c, strlen(c), &b, &n, 4096, err, sizeof err);
  if (code != 200) { pthread_mutex_lock(&mxch); chat_agregar(chat_desde, 'E', code < 0 ? "No se pudo enviar: sin conexión" : "El servidor no aceptó el mensaje"); pthread_mutex_unlock(&mxch); }
  free(b); free(c); chat_espera = 1; return 0;
}
static void chat_enviar(const char *tipo, const char *texto) {
  if (!chat_proy[0]) return;
  size_t L = strlen(tipo) + strlen(chat_proy) + strlen(texto) + 4; char *c = malloc(L);
  snprintf(c, L, "%s\n%s\n%s", tipo, chat_proy, texto); chat_scroll = 0;
  pthread_t t; pthread_create(&t, 0, hilo_chat_enviar, c); pthread_detach(t);
}
static Caja b_cproy = {300, 12, 164, 44}, b_crap[4] = {{10, 604, 110, 48}, {128, 604, 110, 48}, {246, 604, 110, 48}, {364, 604, 106, 48}};
static Caja b_csube = {10, 730, 64, 56}, b_cbaja = {80, 730, 64, 56}, b_chablar = {150, 730, 110, 56}, b_cescribir = {266, 730, 110, 56}, b_cvolver = {382, 730, 88, 56};
static Caja b_vlisto = {40, 452, 190, 64}, b_vcancelar = {250, 452, 190, 64}, b_khablar = {170, 352, 150, 52};
static void dictar(void) { voz_config(servidor, getenv("TABLERO_CLAVE")); voz_empezar(); }
// ventana del dictado (grabando / transcribiendo / error) encima del chat
static void dibujar_voz(void) {
  int seg, niv, e = voz_estado(&seg, &niv); char t[200];
  if (e == 3) {   // listo: el texto va al teclado para revisarlo y enviarlo
    char x[1100]; voz_tomar_texto(x, sizeof x); int n = strlen(chat_buf);
    snprintf(chat_buf + n, sizeof chat_buf - n, "%s%s", n && chat_buf[n - 1] != ' ' ? " " : "", x);
    chat_teclado = 1; wmodo = 0; return;
  }
  static char ultimo_error[300];
  if (e == 4) { voz_tomar_texto(ultimo_error, sizeof ultimo_error); voz_error_visible = 1; e = 0; }   // el error queda en pantalla hasta "Cerrar"
  if (e == 0 && !voz_error_visible) return;
  int err = e == 0;
  rect(20, 250, 440, 290, 26, 26, 34); frame(20, 250, 440, 290, 2, err ? 239 : 66, err ? 83 : 165, err ? 80 : 245);
  if (e == 1) {
    text(40, 270, F_BIG, 255, 255, 255, "Escuchando...");
    snprintf(t, sizeof t, "%d:%02d / 1:00", seg / 60, seg % 60); text(W - 40 - text_w(F_SML, t), 280, F_SML, 180, 180, 180, t);
    text(40, 312, F_SML, 180, 180, 180, "Habla cerca del teléfono.");
    text(40, 334, F_SML, 180, 180, 180, "Toca Listo al terminar.");
    rect(40, 372, 400, 28, 40, 40, 48); rect(40, 372, 400 * niv / 100, 28, niv > 85 ? 239 : 102, niv > 85 ? 83 : 187, niv > 85 ? 80 : 106);
    { int cx = W - 40 - text_w(F_SML, t) - 18; if (seg % 2 == 0) for (int dy = -7; dy <= 7; dy++) for (int dx = -7; dx <= 7; dx++) if (dx * dx + dy * dy <= 49) px(cx + dx, 290 + dy, 239, 83, 80); }
    boton(b_vlisto, "Listo", 0); boton(b_vcancelar, "Cancelar", 0);
  } else if (e == 2) {
    text(40, 270, F_BIG, 255, 255, 255, "Transcribiendo...");
    text(40, 330, F_SML, 180, 180, 180, "Convirtiendo tu voz en texto");
  } else {
    text(40, 270, F_BIG, 239, 83, 80, "No se pudo");
    texto_envuelto(40, 320, F_SML, 40, 5, 220, 220, 220, ultimo_error);
    boton(b_vcancelar, "Cerrar", 0);
  }
}
static const char *RAPIDO[4] = {"Sí, hazlo", "Continúa", "Detener", "Nueva"};
// lineas ya envueltas para dibujar
typedef struct { char t[64]; int r, g, b, br, bg, bb; } LineaChat;
static int chat_lineas(LineaChat *L, int max) {
  int n = 0;
  pthread_mutex_lock(&mxch);
  for (int i = 0; i < nchat_it && n < max; i++) {
    char tx[1600]; int r = 230, g = 230, b = 230, br = 0, bg = 0, bb = 0; const char *t = chat_it[i].txt;
    switch (chat_it[i].tipo) {
      case 'U': snprintf(tx, sizeof tx, "Tú: %s", t); r = 160; g = 210; b = 255; br = 66; bg = 165; bb = 245; break;
      case 'A': snprintf(tx, sizeof tx, "%s", t); br = 217; bg = 119; bb = 87; break;
      case 'H': { const char *d = strchr(t, '|'); snprintf(tx, sizeof tx, "  » %.*s%s%s", d ? (int)(d - t) : (int)strlen(t), t, d && d[1] ? " · " : "", d ? d + 1 : ""); r = g = b = 140; break; }
      case 'R': { char ok[8] = "", c[16] = "", s[16] = ""; sscanf(t, "%7[^|]|%15[^|]|%15s", ok, c, s);
        int sg = atoi(s); char dur[24]; if (sg >= 60) snprintf(dur, sizeof dur, "%d min %d s", sg / 60, sg % 60); else snprintf(dur, sizeof dur, "%d s", sg);
        snprintf(tx, sizeof tx, "  %s · tardó %s", strcmp(ok, "ok") ? "Terminó con error" : "Listo", dur); r = strcmp(ok, "ok") ? 239 : 102; g = strcmp(ok, "ok") ? 83 : 187; b = strcmp(ok, "ok") ? 80 : 106; break; }
      case 'S': snprintf(tx, sizeof tx, "  %s", t); r = g = b = 130; break;
      default: snprintf(tx, sizeof tx, "  %s", t); r = 239; g = 83; b = 80; break;
    }
    // envolver a 43 columnas respetando los saltos (\r)
    const char *p = tx;
    while (*p && n < max) {
      int lim = 43, k = 0, ult_esp = -1, cols = 0;
      while (p[k] && p[k] != '\r' && cols < lim) { if (p[k] == ' ') ult_esp = k; if (((unsigned char)p[k] & 0xC0) != 0x80) cols++; k++; }
      if (p[k] && p[k] != '\r' && ult_esp > 10) k = ult_esp;
      L[n] = (LineaChat){"", r, g, b, br, bg, bb}; snprintf(L[n].t, sizeof L[n].t, "%.*s", k, p); n++;
      p += k; while (*p == ' ') p++; if (*p == '\r') p++;
    }
    char sig = i + 1 < nchat_it ? chat_it[i + 1].tipo : 0, yo = chat_it[i].tipo;
    int pegado = (yo == 'H' || yo == 'S') && (sig == 'H' || sig == 'S' || sig == 'R');   // pasos seguidos: sin linea en blanco
    if (!pegado && n < max) { L[n] = (LineaChat){"", 0, 0, 0, 0, 0, 0}; n++; }   // espacio entre mensajes
  }
  pthread_mutex_unlock(&mxch);
  return n;
}
static void dibujar_chat(void) {
  char t[160];
  gfx_clear(0, 0, 0);
  kb_chat = 1;
  if (chat_teclado) {   // ---- escribir un mensaje
    text(20, 16, F_BIG, 80, 200, 255, chat_nueva ? "Conversación nueva" : "Mensaje");
    snprintf(t, sizeof t, "para Claude en %s", streamer ? "el proyecto" : chat_proy); recortar(t, 44); text(20, 56, F_SML, 150, 150, 150, t);
    rect(14, 84, 452, 258, 22, 22, 26); frame(14, 84, 452, 258, 2, 66, 165, 245);
    // ultimas 10 lineas del texto, envuelto a 42 columnas
    int len = strlen(chat_buf), ini[64], nl = 0; for (int i = 0; i < len && nl < 64; ) { ini[nl++] = i; int cols = 0; while (i < len && cols < 42) { if (((unsigned char)chat_buf[i] & 0xC0) != 0x80) cols++; i++; } }
    if (!nl) ini[nl++] = 0;
    int desde = nl > 10 ? nl - 10 : 0, yy = 94;
    for (int i = desde; i < nl; i++) { int fin = i + 1 < nl ? ini[i + 1] : len; snprintf(t, sizeof t, "%.*s", fin - ini[i], chat_buf + ini[i]); text(24, yy, F_SML, 240, 240, 240, t);
      if (i == nl - 1) rect(24 + text_w(F_SML, t) + 1, yy, 2, 20, 66, 165, 245); yy += 24; }
    boton((Caja){14, 352, 150, 52}, "Cancelar", 0); boton(b_khablar, "Hablar", 0);
    snprintf(t, sizeof t, "%d / 1000", len); text(W - 20 - text_w(F_SML, t), 368, F_SML, 130, 130, 130, t);
    Tecla k[48]; int nk = teclas(k);
    for (int i = 0; i < nk; i++) { Caja c = {k[i].x + 2, k[i].y + 2, k[i].w - 4, 58}; boton(c, k[i].l, (k[i].c == -1 && wmodo == 1) || (k[i].c == -3 && wmodo == 2)); }
    dibujar_voz();
    return;
  }
  snprintf(t, sizeof t, "%s", !chat_proy[0] ? "Chat" : streamer ? "Proyecto" : chat_proy); recortar(t, 16); text(20, 16, F_BIG, 80, 200, 255, t);
  boton(b_cproy, "Proyectos", 0);
  if (chat_puente == 0) snprintf(t, sizeof t, "PC desconectada: abre el puente en tu PC");
  else if (chat_puente == -2) snprintf(t, sizeof t, "Sin conexión con el servidor");
  else if (chat_puente < 0) snprintf(t, sizeof t, "Conectando...");
  else snprintf(t, sizeof t, "PC conectada · %s", chat_ocupado ? "Claude está trabajando..." : "Claude espera tu mensaje");
  int ok = chat_puente == 1; text(20, 60, F_SML, ok ? (chat_ocupado ? 66 : 102) : 239, ok ? (chat_ocupado ? 165 : 187) : 83, ok ? (chat_ocupado ? 245 : 106) : 80, t);
  static LineaChat L[700]; int n = chat_lineas(L, 700), vis = 22;
  int maxs = n > vis ? n - vis : 0; if (chat_scroll > maxs) chat_scroll = maxs;
  int ini = n - vis - chat_scroll; if (ini < 0) ini = 0;
  if (!n) text(20, 120, F_SML, 130, 130, 130, chat_proy[0] ? "Escribe un mensaje: Claude trabaja en tu PC" : "Elige un proyecto");
  for (int i = ini, yy = 92; i < n && i < ini + vis; i++, yy += 22) {
    if (L[i].br || L[i].bg || L[i].bb) rect(14, yy, 4, 22, L[i].br, L[i].bg, L[i].bb);
    text(24, yy + 1, F_SML, L[i].r, L[i].g, L[i].b, L[i].t);
  }
  if (chat_scroll) { snprintf(t, sizeof t, "(%d líneas más abajo)", chat_scroll); text(W - 20 - text_w(F_SML, t), 578, F_SML, 255, 200, 80, t); }
  for (int i = 0; i < 4; i++) boton(b_crap[i], RAPIDO[i], 0);
  boton(b_csube, "Subir", 0); boton(b_cbaja, "Bajar", 0); boton(b_chablar, "Hablar", 0); boton(b_cescribir, "Escribir", 0); boton(b_cvolver, "Volver", 0);
  if (chat_elegir) {   // ---- elegir proyecto
    rect(20, 80, 440, 520, 26, 26, 34); frame(20, 80, 440, 520, 2, 66, 165, 245);
    text(40, 96, F_BIG, 255, 255, 255, "Proyectos de la PC");
    pthread_mutex_lock(&mxch);
    if (!chat_nproys) text(40, 150, F_SML, 150, 150, 150, chat_puente == 0 ? "La PC no está conectada" : "Esperando la lista...");
    for (int i = 0; i < chat_nproys && i < 8; i++) {
      Caja c = {36, 140 + i * 56, 408, 50}; boton(c, streamer ? alias(chat_proys[i]) : chat_proys[i], !strcmp(chat_proys[i], chat_proy));
      if (chat_proy_ocup[i]) text(c.x + c.w - 14 - text_w(F_SML, "trabajando"), c.y + 15, F_SML, 66, 165, 245, "trabajando");
    }
    pthread_mutex_unlock(&mxch);
  }
  dibujar_voz();
}
static void toque_chat(int tx, int ty, int *salir) {
  kb_chat = 1;
  { int seg, niv, e = voz_estado(&seg, &niv);
    if (e == 1) { if (dentro(b_vlisto, tx, ty)) voz_terminar(); else if (dentro(b_vcancelar, tx, ty)) voz_cancelar(); return; }
    if (e == 2) return;
    if (voz_error_visible) { if (dentro(b_vcancelar, tx, ty)) voz_error_visible = 0; return; } }
  if (chat_teclado) {
    if (dentro((Caja){14, 352, 150, 52}, tx, ty)) { chat_teclado = 0; return; }
    if (dentro(b_khablar, tx, ty)) { dictar(); return; }
    Tecla k[48]; int nk = teclas(k);
    for (int i = 0; i < nk; i++) if (tx >= k[i].x && tx < k[i].x + k[i].w && ty >= k[i].y && ty < k[i].y + 62) {
      int n = strlen(chat_buf), c = k[i].c;
      if (c == -1) wmodo = wmodo == 1 ? 0 : 1;
      else if (c == -3) wmodo = wmodo == 2 ? 0 : 2;
      else if (c == -2) { if (n) { n--; while (n && ((unsigned char)chat_buf[n] & 0xC0) == 0x80) n--; chat_buf[n] = 0; } }
      else if (c == -5) { if (n) { chat_enviar(chat_nueva ? "nueva" : "mensaje", chat_buf); chat_buf[0] = 0; chat_teclado = 0; } }
      else if (n < 1000) {
        if (c >= 0x80) { chat_buf[n] = 0xC0 | (c >> 6); chat_buf[n + 1] = 0x80 | (c & 63); chat_buf[n + 2] = 0; } else { chat_buf[n] = c; chat_buf[n + 1] = 0; }
        if (wmodo == 1) wmodo = 0;
      }
      return;
    }
    return;
  }
  if (chat_elegir) {
    pthread_mutex_lock(&mxch); char elegido[44] = "";
    for (int i = 0; i < chat_nproys && i < 8; i++) if (dentro((Caja){36, 140 + i * 56, 408, 50}, tx, ty)) snprintf(elegido, sizeof elegido, "%s", chat_proys[i]);
    pthread_mutex_unlock(&mxch);
    if (elegido[0]) chat_abrir(elegido); else if (chat_proy[0]) chat_elegir = 0;
    return;
  }
  if (dentro(b_cvolver, tx, ty)) { *salir = 1; return; }
  if (dentro(b_cproy, tx, ty)) { chat_elegir = 1; return; }
  if (dentro(b_csube, tx, ty)) { chat_scroll += 15; return; }
  if (dentro(b_cbaja, tx, ty)) { chat_scroll = chat_scroll > 15 ? chat_scroll - 15 : 0; return; }
  if (!chat_proy[0]) { chat_elegir = 1; return; }
  if (dentro(b_cescribir, tx, ty)) { chat_teclado = 1; chat_nueva = 0; wmodo = 0; return; }
  if (dentro(b_chablar, tx, ty)) { chat_nueva = 0; chat_buf[0] = 0; dictar(); return; }
  if (dentro(b_crap[0], tx, ty)) chat_enviar("mensaje", "Sí, adelante.");
  else if (dentro(b_crap[1], tx, ty)) chat_enviar("mensaje", "Continúa.");
  else if (dentro(b_crap[2], tx, ty)) chat_enviar("detener", "-");
  else if (dentro(b_crap[3], tx, ty)) { chat_teclado = 1; chat_nueva = 1; wmodo = 0; }
}

// ------------------------------------------------------------ pantalla "Radio"
#define NRAD 60
static char rad_nom[NRAD][44], rad_url[NRAD][404], rad_ciudad[NRAD][24]; static int rad_kbps[NRAD], nrad;
static volatile int radios_estado; static char radios_err[96]; static int rad_pag;
static void *hilo_radios(void *arg) {
  (void)arg; unsigned char *b; size_t n; char err[96];
  int code = https_get_auth(servidor, "/api/radios", getenv("TABLERO_CLAVE"), &b, &n, 65536, err, sizeof err);
  if (code == 200 && !strncmp((char *)b, "S|", 2)) memoria_guardar("radios.txt", b, n);
  int de_memoria = 0;
  if (code != 200) {   // sin conexion: usar la lista guardada
    static char g[65536]; if (memoria_leer("radios.txt", g, sizeof g, 0) > 0) { free(b); b = (unsigned char *)strdup(g); code = 200; de_memoria = 1; }
  }
  if (code == 200) {
    int k = 0;
    for (char *l = strtok((char *)b, "\n"); l && k < NRAD; l = strtok(0, "\n")) {
      if (l[0] == 'E' && l[1] == '|') { snprintf(radios_err, sizeof radios_err, "%.90s", l + 2); continue; }
      if (l[0] != 'S' || l[1] != '|') continue;
      char *f[5]; int c = 0; f[c++] = l; for (char *p = l; *p && c < 5; p++) if (*p == '|') { *p = 0; f[c++] = p + 1; }
      if (c < 5) continue;
      snprintf(rad_nom[k], 44, "%s", f[1]); snprintf(rad_url[k], 404, "%s", f[2]); rad_kbps[k] = atoi(f[3]); snprintf(rad_ciudad[k], 24, "%s", f[4]); k++;
    }
    nrad = k; radios_estado = k ? 2 : 3; if (!k && !radios_err[0]) snprintf(radios_err, sizeof radios_err, "La lista llegó vacía");
    if (de_memoria) radios_estado = 3, snprintf(radios_err, sizeof radios_err, "Sin conexión: lista guardada");
  } else { if (code < 0) snprintf(radios_err, sizeof radios_err, "%.80s", err); else snprintf(radios_err, sizeof radios_err, "El servidor respondió %d", code); radios_estado = 3; }
  free(b); return 0;
}
static void pedir_radios(void) { if (radios_estado == 1 || !servidor[0]) return; radios_estado = 1; pthread_t t; pthread_create(&t, 0, hilo_radios, 0); pthread_detach(t); }
static Caja b_rdetener = {20, 206, 210, 56}, b_rmenos = {246, 206, 64, 56}, b_rmas = {396, 206, 64, 56};
static Caja b_rant = {20, 730, 100, 56}, b_rvolver = {130, 730, 220, 56}, b_rsig = {360, 730, 100, 56};
static Caja fila_radio(int i) { Caja c = {14, 276 + i * 52, 452, 50}; return c; }
static void dibujar_radio(void) {
  char t[160], nom[64], est[80], tit[128];
  gfx_clear(0, 0, 0);
  text(20, 16, F_BIG, 80, 200, 255, "Radio");
  int paginas = (nrad + 7) / 8; if (paginas < 1) paginas = 1;
  snprintf(t, sizeof t, "%d/%d", rad_pag + 1, paginas); text(W - 20 - text_w(F_SML, t), 24, F_SML, 150, 150, 150, t);
  // tarjeta de lo que suena
  radio_info(nom, sizeof nom, est, sizeof est, tit, sizeof tit);
  rect(14, 60, 452, 136, 16, 18, 26); frame(14, 60, 452, 136, 1, 50, 60, 80);
  if (radio_activa()) {
    snprintf(t, sizeof t, "%s", nom); recortar(t, 26); text(28, 70, F_BIG, 255, 255, 255, t);
    int ok = !strncmp(est, "Sonando", 7);
    text(28, 108, F_SML, ok ? 102 : 255, ok ? 187 : 200, ok ? 106 : 80, est);
    if (tit[0]) texto_envuelto(28, 136, F_SML, 42, 2, 255, 220, 140, tit);
  } else {
    text(28, 80, F_BIG, 150, 150, 150, "Sin reproducir");
    text(28, 124, F_SML, 120, 120, 120, est[0] && strcmp(est, "Detenida") ? est : "Toca una emisora para escucharla");
  }
  boton(b_rdetener, radio_activa() ? "Detener" : "Detenida", 0);
  boton(b_rmenos, "-", 0); boton(b_rmas, "+", 0);
  snprintf(t, sizeof t, "Vol %d", volumen); text(353 - text_w(F_SML, t) / 2, 224, F_SML, 230, 230, 230, t);
  // lista
  if (radios_estado == 1 && !nrad) text(20, 290, F_SML, 150, 150, 150, "Cargando emisoras...");
  if (radios_estado == 3) texto_envuelto(20, 290, F_SML, 44, 3, 239, 83, 80, radios_err);
  for (int i = 0; i < 8; i++) {
    int k = rad_pag * 8 + i; if (k >= nrad) break;
    Caja c = fila_radio(i); int suena = radio_activa() && !strcmp(nom, rad_nom[k]);
    rect(c.x, c.y, c.w, c.h - 4, suena ? 30 : 16, suena ? 40 : 16, suena ? 34 : 20);
    if (suena) frame(c.x, c.y, c.w, c.h - 4, 2, 102, 187, 106);
    snprintf(t, sizeof t, "%s", rad_nom[k]); recortar(t, 42); text(c.x + 10, c.y + 3, F_SML, 240, 240, 240, t);
    if (rad_ciudad[k][0] && rad_kbps[k]) snprintf(t, sizeof t, "%s · %d kbps", rad_ciudad[k], rad_kbps[k]);
    else if (rad_kbps[k]) snprintf(t, sizeof t, "%d kbps", rad_kbps[k]); else snprintf(t, sizeof t, "%s", rad_ciudad[k]);
    text(c.x + 10, c.y + 24, F_SML, 130, 130, 130, t);
  }
  boton(b_rant, "<", 0); boton(b_rvolver, "Volver", 0); boton(b_rsig, ">", 0);
}

// ------------------------------------------------------------ Vercel: una fila por proyecto (inicio y lista completa)
// f: V|proyecto|estado|destino|segundos|mensaje|rama. Ocupa 54 px de alto.
static void fila_vercel(char **f, int x, int y, int ancho, int edad) {
  char l1[128], l2[64], h[32];
  const char *et = f[2]; int r = 130, g = 130, b = 130;
  if (!strcmp(f[2], "READY")) { et = "Listo"; r = 102; g = 187; b = 106; }
  else if (!strcmp(f[2], "BUILDING") || !strcmp(f[2], "INITIALIZING") || !strcmp(f[2], "QUEUED")) { et = "Construyendo"; r = 253; g = 216; b = 53; }
  else if (!strcmp(f[2], "ERROR")) { et = "Error"; r = 239; g = 83; b = 80; }
  else if (!strcmp(f[2], "CANCELED")) et = "Cancelado";
  for (int j = -6; j <= 6; j++) for (int i = -6; i <= 6; i++) if (i * i + j * j <= 36) px(x + 10 + i, y + 12 + j, r, g, b);
  snprintf(l2, sizeof l2, "%s%s", strcmp(f[3], "prod") ? "" : "prod · ", et);
  int xr = x + ancho - 4 - text_w(F_SML, l2); text(xr, y + 2, F_SML, r, g, b, l2);
  snprintf(l1, sizeof l1, "%s", f[1]); recortar(l1, 28);
  while (l1[0] && x + 26 + text_w(F_SML, l1) > xr - 10) { int n = strlen(l1); if (n < 3) break; l1[n - 2] = 0; strcat(l1, "~"); }
  text(x + 26, y + 2, F_SML, 255, 255, 255, l1);
  hace(atoi(f[4]) + edad, h, sizeof h);
  snprintf(l1, sizeof l1, "%s · %s", h, f[5][0] ? f[5] : f[6]); recortar(l1, 42);
  text(x + 26, y + 24, F_SML, 130, 130, 130, l1);
}

#define VER_POR_PAG 11
static int ver_pag;
static Caja b_vant = {20, 730, 100, 56}, b_vvolver = {130, 730, 220, 56}, b_vsig = {360, 730, 100, 56};
static int contar_vercel(const char *d) {
  int n = 0; for (const char *p = d; p && *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : 0) if (p[0] == 'V' && p[1] == '|') n++;
  return n;
}
static void dibujar_vercel(const char *d, int edad) {
  static char copia[8192]; char t[64];
  gfx_clear(0, 0, 0);
  text(20, 16, F_BIG, 80, 200, 255, "Vercel");
  int n = contar_vercel(d), paginas = (n + VER_POR_PAG - 1) / VER_POR_PAG; if (paginas < 1) paginas = 1;
  if (ver_pag >= paginas) ver_pag = paginas - 1;
  snprintf(t, sizeof t, "%d proyecto%s · %d/%d", n, n == 1 ? "" : "s", ver_pag + 1, paginas);
  text(W - 20 - text_w(F_SML, t), 24, F_SML, 150, 150, 150, t);
  text(20, 54, F_SML, 120, 120, 120, "Último despliegue de cada proyecto");
  int k = 0, y = 84; snprintf(copia, sizeof copia, "%s", d);
  for (char *l = strtok(copia, "\n"); l; l = strtok(0, "\n")) {
    if (l[0] != 'V') continue;
    char *f[7]; if (campos(l, f, 7) < 7) continue;
    if (k++ / VER_POR_PAG != ver_pag) continue;
    rect(14, y - 4, W - 28, 52, 14, 14, 18);
    fila_vercel(f, 20, y + 2, W - 40, edad); y += 58;
  }
  if (!n) text(20, 100, F_SML, 110, 110, 110, "Sin despliegues");
  boton(b_vant, "<", 0); boton(b_vvolver, "Volver", 0); boton(b_vsig, ">", 0);
}

// recuerda el ultimo estado de cada proyecto para detectar cuando pasa a "Te espera"
// (48: ahora llegan hasta 16 proyectos de Vercel ademas de las sesiones de Claude; al llenarse se reemplaza en rueda)
#define NMEM 48
static struct { char clave[128]; char estado[16]; } mem[NMEM]; static int nmem, mem_rueda, primera_carga = 1;
static const char *antes(const char *clave, const char *nuevo) {
  static char prev[16];
  for (int i = 0; i < nmem; i++) if (!strcmp(mem[i].clave, clave)) {
    snprintf(prev, sizeof prev, "%s", mem[i].estado); snprintf(mem[i].estado, sizeof mem[i].estado, "%s", nuevo); return prev;
  }
  int i = nmem < NMEM ? nmem++ : (mem_rueda++ % NMEM);
  snprintf(mem[i].clave, sizeof mem[i].clave, "%s", clave); snprintf(mem[i].estado, sizeof mem[i].estado, "%s", nuevo);
  return 0;
}

int main(void) {
  // al actualizar con "Buscar actualizacion" la version vieja se reemplaza con execve y deja abiertos
  // sus archivos (audio, pantalla, tactil). Se cierran aqui para que el audio no quede "ocupado".
  for (int fd = 3; fd < 256; fd++) close(fd);
  signal(SIGTERM, on_term);
  setenv("TZ", "UTC+5", 1); tzset();      // Ecuador continental, sin horario de verano
  if (gfx_open() < 0) return 1;
  touch_open(); botones_abrir();
  { char ssid[64] = ""; leer_estado("ssid", ssid, sizeof ssid); memoria_iniciar(); wifi_iniciar(ssid); }
  if (memoria_iniciar() == 0) {
    char g[8192]; time_t cuando;
    if (memoria_leer("servidor.txt", g, 128, 0) > 0) sscanf(g, "%127s", servidor);
    if (memoria_leer("datos.txt", g, sizeof g, &cuando) > 0) { snprintf(datos, sizeof datos, "%s", g); datos_t = cuando; datos_de_memoria = 1; }
  }
#ifdef SIM
  snprintf(datos, sizeof datos, "C|tmercator|trabajando|12|Edit: page.tsx|arregla el panel administrativo de pedidos\nC|replicador-ninjatrader|espera|95|Claude needs your permission to use Bash|sube la version 2.1\nV|tmercator|READY|prod|420|arregla panel admin|main\nV|tablero-os-servidor|BUILDING|preview|30|servidor de estado|main\n");
  if (getenv("SIM_VERCEL") || getenv("SIM_VARIOS"))   // muchos proyectos: el inicio muestra los que caben y "y N mas"
    for (int i = 0; i < 12; i++) { char l[96]; snprintf(l, sizeof l, "V|proyecto-%d|%s|%s|%d|cambio numero %d|main\n", i + 1, i % 5 == 2 ? "ERROR" : "READY", i % 3 ? "prod" : "preview", 3600 * (i + 1), i + 1); strcat(datos, l); }
  datos_t = time(0); aviso[0] = 0;
#else
  pthread_t th; pthread_create(&th, 0, hilo_red, 0);
#endif
  pthread_t ta; pthread_create(&ta, 0, hilo_alarma, 0);
#ifdef SIM
  if (getenv("SIM_PERMISO")) strcat(datos, "P|abc123|permiso|tmercator|Bash|Compila el proyecto · $ npm run build && npm run test -- --coverage|8\n");
  if (getenv("SIM_PREGUNTA")) strcat(datos, "P|def456|pregunta|tmercator|AskUserQuestion||5\nQ|def456|0|¿Qué base de datos quieres usar para guardar los pedidos del panel?|Base de datos|0|PostgreSQL~SQLite~MongoDB\n");
  if (getenv("SIM_ALARMA")) { snprintf(alarma_proy, sizeof alarma_proy, "replicador-ninjatrader"); snprintf(alarma_txt, sizeof alarma_txt, "Claude necesita tu permiso"); alarma_on = 1; alarma_fuerte = 1; }
#endif
  static const char *dias[] = {"domingo", "lunes", "martes", "miércoles", "jueves", "viernes", "sábado"};
  static const char *meses[] = {"enero", "febrero", "marzo", "abril", "mayo", "junio", "julio", "agosto", "septiembre", "octubre", "noviembre", "diciembre"};
  int brillos[] = {60, 25, 100}, bi = 0; gfx_backlight(brillos[bi]);
  int autos[] = {60, 120, 300, 900, 0}, ai = 1;           // apagar pantalla tras... (0 = nunca)
  const char *autos_t[] = {"Auto 1 min", "Auto 2 min", "Auto 5 min", "Auto 15 min", "Siempre"};
  int bloqueado = 0; time_t actividad = time(0), alarma_desde = 0, ultimo_dibujo = 0; time_t datos_vistos = 0;
  Caja b_brillo = {6, H - 62, 86, 50}, b_bloq = {98, H - 62, 92, 50}, b_auto = {196, H - 62, 116, 50}, b_radio = {318, H - 62, 74, 50}, b_mas = {398, H - 62, 76, 50};
  int pantalla_radio = 0;
  {   // ajustes guardados en la memoria del TOS (sin esperar al servidor)
    char g[96]; int t = 0, fo = 0, v = volumen, m = 0, b = bi, au = ai, st = 0;
    if (memoria_leer("ajustes.txt", g, sizeof g, 0) > 0 && sscanf(g, "t=%d;f=%d;v=%d;m=%d;b=%d;a=%d;s=%d", &t, &fo, &v, &m, &b, &au, &st) >= 2) {
      ajustes_aplicados = 1; streamer = st ? 1 : 0;
      if (t >= 0 && t < NTEMAS && fo >= 0 && fo < NFONDOS) { tema_sel = t; fondo_sel = fo; tema_aplicar(t, fo); }
      if (v >= 1 && v <= 10) { volumen = v; radio_volumen(v); }
      solo_vibrar = m ? 1 : 0;
      if (b >= 0 && b < 3) { bi = b; gfx_backlight(brillos[bi]); }
      if (au >= 0 && au < 5) ai = au;
    }
  }
  Caja b_buscar = {20, 290, W - 40, 60}, b_probar = {20, H - 150, 104, 60}, b_consumo = {130, H - 150, 104, 60}, b_tema = {240, H - 150, 104, 60}, b_volver = {350, H - 150, 110, 60};
  Caja b_streamer = {300, 12, 164, 44};
  int pantalla_tema = 0, confirmar = 0, pantalla_wifi = 0, pantalla_chat = 0;   // confirmar: 1 apagar, 2 reiniciar
  Caja b_wifi = {20, H - 80, 140, 60}, b_reiniciar = {170, H - 80, 140, 60}, b_apagar = {320, H - 80, 140, 60}, b_si = {40, 430, 190, 70}, b_no = {250, 430, 190, 70};
  int pantalla_consumo = 0;
  Caja b_modo = {20, 496, W - 40, 54}, b_vmenos = {20, 560, 90, 54}, b_vmas = {W - 110, 560, 90, 54};
  int pantalla_mas = 0;
  int pantalla_vercel = 0, vercel_y0 = 0;   // vercel_y0: donde empieza la seccion de Vercel en el inicio (para tocarla)
#ifdef SIM
  if (getenv("SIM_VERCEL")) pantalla_vercel = 1;
  if (getenv("SIM_MAS")) { pantalla_mas = 1; act_fase = ACT_DESCARGANDO; net_total = 830000; net_recibido = 412000; snprintf(act_msg, sizeof act_msg, "Descargando la versión 7..."); }
#endif

  while (!salir) {
    time_t now = time(0);
    // ---------------- entradas: tactil y botones fisicos
    int tx = -1, ty = -1, down, toque = touch_poll(&tx, &ty, &down), tecla = boton_leer();

    // ---------------- solicitud pendiente de Claude (permiso o pregunta)
    { static char dp[8192]; pthread_mutex_lock(&mx); memcpy(dp, datos, sizeof dp); pthread_mutex_unlock(&mx); censurar(dp, sizeof dp); leer_pendiente(dp); }
    if (pend_id[0] && strcmp(pend_id, visto_id)) {          // llego una nueva: despertar y sonar
      snprintf(visto_id, sizeof visto_id, "%s", pend_id); q_actual = 0; memset(q_sel, 0, sizeof q_sel);
      snprintf(alarma_proy, sizeof alarma_proy, "%s", pend_proy);
      snprintf(alarma_txt, sizeof alarma_txt, "%s", strcmp(pend_tipo, "pregunta") ? "Claude necesita tu permiso" : "Claude te hace una pregunta");
      alarma_fuerte = 1; alarma_on = 1; alarma_por_pend = 1; alarma_desde = now; actividad = now;
      if (bloqueado) { bloqueado = 0; ahorro(0); pantalla(1); gfx_backlight(brillos[bi]); }
    }
    if (!pend_id[0] && alarma_por_pend) { alarma_on = 0; alarma_por_pend = 0; }   // se respondio (aqui o en la PC) o vencio
    int con_pend = pend_id[0] != 0;
    if (resp_estado == 3 && !strcmp(respondido_id, pend_id)) { respondido_id[0] = 0; resp_estado = 0; }   // fallo el envio: dejar reintentar

    if (tecla && !bloqueado && !alarma_on && tecla != KEY_POWER && tecla != KEY_VOLUMEUP && tecla != KEY_VOLUMEDOWN) {
      if (tecla == KEY_HOMEPAGE || tecla == KEY_HOME) { captura_config(servidor, getenv("TABLERO_CLAVE")); captura_foto(); }
      else if (tecla == 254 || tecla == KEY_MENU || tecla == KEY_APPSELECT || tecla == KEY_COMPOSE) { captura_config(servidor, getenv("TABLERO_CLAVE")); captura_video(); }
      else if (tecla == KEY_BACK) {
        if (pantalla_wifi && (wteclado || wmenu >= 0)) { wteclado = 0; wmenu = -1; memset(wclave, 0, sizeof wclave); }
        else if (pantalla_chat && (chat_teclado || chat_elegir)) { chat_teclado = 0; chat_elegir = 0; }
        else { pantalla_mas = pantalla_consumo = pantalla_radio = pantalla_tema = pantalla_wifi = pantalla_chat = pantalla_vercel = 0; confirmar = 0; chat_activo = 0; }
      }
      else { snprintf(tecla_aviso, sizeof tecla_aviso, "Tecla %d sin uso", tecla); tecla_aviso_hasta = now + 2; }
      actividad = now; tecla = 0; ultimo_dibujo = 0;
    }
    if ((tecla == KEY_VOLUMEUP || tecla == KEY_VOLUMEDOWN) && !alarma_on) {
      cambiar_volumen(tecla == KEY_VOLUMEUP ? +1 : -1, !bloqueado);   // bloqueado: cambia sin encender la pantalla
      if (!bloqueado) actividad = now;
      tecla = 0; ultimo_dibujo = 0;
    }
    if (toque || tecla) {
      actividad = now; noti_rebloquear = 0;
      if (toque && now < noti_hasta) noti_hasta = 0;   // tocar quita la notificacion
      if (bloqueado) { bloqueado = 0; ahorro(0); pantalla(1); gfx_backlight(brillos[bi]); toque = 0; }  // primero despertar
      else if (alarma_on && !con_pend) { alarma_on = 0; toque = 0; }                                    // luego silenciar
      else if (tecla == KEY_POWER && !con_pend) { bloqueado = 1; }
      else if (tecla && con_pend) alarma_on = 0;
    }
    if (toque && con_pend && strcmp(respondido_id, pend_id)) {   // responder desde el TOS
      alarma_on = 0;
      char j[96];
      if (strcmp(pend_tipo, "pregunta")) {
        if (dentro(b_permitir, tx, ty)) { snprintf(j, sizeof j, "{\"id\":\"%s\",\"d\":\"allow\"}", pend_id); snprintf(respondido_id, sizeof respondido_id, "%s", pend_id); responder(pend_id, j); }
        else if (dentro(b_denegar, tx, ty)) { snprintf(j, sizeof j, "{\"id\":\"%s\",\"d\":\"deny\"}", pend_id); snprintf(respondido_id, sizeof respondido_id, "%s", pend_id); responder(pend_id, j); }
      } else if (nq > 0) {
        int qa = q_actual < nq ? q_actual : nq - 1;
        for (int k = 0; k < q_nopt[qa]; k++) if (dentro(caja_opcion(k), tx, ty)) {
          if (q_multi[qa]) q_sel[qa] ^= 1 << k;
          else { q_sel[qa] = 1 << k; if (qa + 1 < nq) q_actual++; else enviar_pregunta(); }
        }
        if (q_multi[qa] && dentro(b_enviar, tx, ty) && q_sel[qa]) { if (qa + 1 < nq) q_actual++; else enviar_pregunta(); }
      }
      toque = 0;
    }
    if (con_pend) toque = 0;
    if (toque && !bloqueado && confirmar) {
      if (dentro(b_si, tx, ty)) apagar_tos(confirmar == 2);
      confirmar = 0; toque = 0;
    }
    if (!pantalla_mas) confirmar = 0;
    if (toque && !bloqueado && pantalla_chat) {
      int fuera = 0; toque_chat(tx, ty, &fuera); if (fuera) { pantalla_chat = 0; chat_activo = 0; } toque = 0;
    }
    if (toque && !bloqueado && pantalla_wifi) {
      int fuera = 0; toque_wifi(tx, ty, &fuera); if (fuera) pantalla_wifi = 0; toque = 0;
    }
    if (toque && !bloqueado && pantalla_tema) {
      if (dentro(b_tvolver, tx, ty)) pantalla_tema = 0;
      for (int i = 0; i < NTEMAS; i++) if (dentro(caja_tema(i), tx, ty) && i != tema_sel) { tema_sel = i; tema_aplicar(tema_sel, fondo_sel); guardar_en = now + 3; }
      for (int f = 0; f < NFONDOS; f++) if (dentro(caja_fondo(f), tx, ty) && f != fondo_sel) { fondo_sel = f; tema_aplicar(tema_sel, fondo_sel); guardar_en = now + 3; }
      toque = 0;
    }
    if (toque && !bloqueado && pantalla_radio) {
      int paginas = (nrad + 7) / 8;
      if (dentro(b_rvolver, tx, ty)) pantalla_radio = 0;
      else if (dentro(b_rant, tx, ty)) { if (rad_pag > 0) rad_pag--; }
      else if (dentro(b_rsig, tx, ty)) { if (rad_pag + 1 < paginas) rad_pag++; }
      else if (dentro(b_rdetener, tx, ty)) radio_parar();
      else if (dentro(b_rmenos, tx, ty)) cambiar_volumen(-1, 0);
      else if (dentro(b_rmas, tx, ty)) cambiar_volumen(+1, 0);
      else if (radios_estado == 3 && ty > 270 && ty < 700) pedir_radios();   // reintentar
      else for (int i = 0; i < 8; i++) { int k = rad_pag * 8 + i; if (k < nrad && dentro(fila_radio(i), tx, ty)) { radio_volumen(volumen); radio_tocar(rad_nom[k], rad_url[k]); } }
      toque = 0;
    }
    if (toque && !bloqueado && pantalla_vercel) {
      if (dentro(b_vvolver, tx, ty)) pantalla_vercel = 0;
      else if (dentro(b_vant, tx, ty)) { if (ver_pag > 0) ver_pag--; }
      else if (dentro(b_vsig, tx, ty)) ver_pag++;   // dibujar_vercel lo limita a la ultima pagina
      toque = 0;
    }
    if (toque && !bloqueado && pantalla_consumo) {
      if (dentro(b_cons_volver, tx, ty)) pantalla_consumo = 0;
      else if (dentro(b_cons_act, tx, ty)) pedir_consumo(1);
      else if (dentro(b_tab_vercel, tx, ty) || dentro(b_tab_claude, tx, ty)) {
        int p = dentro(b_tab_claude, tx, ty);
        if (p != consumo_pestana && consumo_estado != 1) { consumo_pestana = p; serv_sel = 0; nserv = 0; pthread_mutex_lock(&mxc); consumo_txt[0] = 0; pthread_mutex_unlock(&mxc); pedir_consumo(0); }
      }
      else for (int i = 0; i < nserv; i++) if (dentro(fila_serv(i), tx, ty)) serv_sel = i;
      toque = 0;
    }
    if (toque && !bloqueado && pantalla_mas) {
      if (dentro(b_buscar, tx, ty) && act_fase != ACT_REVISANDO && act_fase != ACT_DESCARGANDO && act_fase != ACT_VERIFICANDO) { act_fase = ACT_REVISANDO; snprintf(act_msg, sizeof act_msg, "Revisando GitHub..."); pthread_t t; pthread_create(&t, 0, hilo_actualizar, 0); pthread_detach(t); }
      else if (dentro(b_streamer, tx, ty)) { streamer = !streamer; guardar_en = now + 3; }
      else if (dentro(b_wifi, tx, ty)) { pantalla_wifi = 1; wmenu = -1; wteclado = 0; wifi_buscar(); }
      else if (dentro(b_reiniciar, tx, ty)) confirmar = 2;
      else if (dentro(b_apagar, tx, ty)) confirmar = 1;
      else if (dentro(b_probar, tx, ty)) { snprintf(alarma_proy, sizeof alarma_proy, "Prueba de alarma"); snprintf(alarma_txt, sizeof alarma_txt, "Toca la pantalla para silenciar"); alarma_fuerte = 1; alarma_on = 1; alarma_desde = now; }
      else if (dentro(b_volver, tx, ty)) pantalla_mas = 0;
      else if (dentro(b_consumo, tx, ty)) { pantalla_consumo = 1; pedir_consumo(0); }
      else if (dentro(b_tema, tx, ty)) pantalla_tema = 1;
      else if (dentro(b_modo, tx, ty)) { solo_vibrar = !solo_vibrar; guardar_en = now + 3; }
      else if (dentro(b_vmenos, tx, ty) && !solo_vibrar) cambiar_volumen(-1, 0);
      else if (dentro(b_vmas, tx, ty) && !solo_vibrar) cambiar_volumen(+1, 0);
      toque = 0;
    }
    if (toque && !bloqueado) {
      if (dentro(b_brillo, tx, ty)) { bi = (bi + 1) % 3; gfx_backlight(brillos[bi]); guardar_en = now + 3; }
      else if (dentro(b_bloq, tx, ty)) bloqueado = 1;
      else if (dentro(b_auto, tx, ty)) { ai = (ai + 1) % 5; guardar_en = now + 3; }
      else if (dentro(b_mas, tx, ty)) pantalla_mas = 1;
      else if (dentro(b_radio, tx, ty)) { pantalla_radio = 1; if (!nrad) pedir_radios(); }
      else if (vercel_y0 && ty >= vercel_y0 - 6 && ty < H - 130) { pantalla_vercel = 1; ver_pag = 0; }   // seccion de Vercel: lista completa
      else if (ty >= 130 && ty < 130 + 26 + 3 * 100) {   // seccion de Claude: abrir el chat
        int i = (ty - 156) / 100; pantalla_chat = 1;
        chat_abrir(ty >= 156 && i < 3 && !streamer && tarjeta_proy[i][0] ? tarjeta_proy[i] : 0);
      }
    }

    // ---------------- revisar si Claude te necesita o fallo un despliegue (cuando llegan datos nuevos)
    char d[8192], av[96]; time_t dt;
    pthread_mutex_lock(&mx); memcpy(d, datos, sizeof d); snprintf(av, sizeof av, "%s", aviso); dt = datos_t; pthread_mutex_unlock(&mx);
    if (streamer && av[0]) snprintf(av, sizeof av, "sin conexión");
    int edad = dt ? (int)(now - dt) : 0;
    if (dt && dt != datos_vistos) {
      datos_vistos = dt; char copia[8192]; memcpy(copia, d, sizeof copia);
      for (char *l = strtok(copia, "\n"); l; l = strtok(0, "\n")) {
        char *f[7]; int nf = campos(l, f, 7);
        if (l[0] == 'A' && nf >= 2 && !ajustes_aplicados) {
          ajustes_aplicados = 1; int t = 0, fo = 0, v = volumen, m = solo_vibrar, b = bi, au = ai, st = streamer;
          sscanf(f[1], "t=%d;f=%d;v=%d;m=%d;b=%d;a=%d;s=%d", &t, &fo, &v, &m, &b, &au, &st); streamer = st ? 1 : 0;
          if (t >= 0 && t < NTEMAS && fo >= 0 && fo < NFONDOS && (t != tema_sel || fo != fondo_sel)) { tema_sel = t; fondo_sel = fo; tema_aplicar(t, fo); }
          if (v >= 1 && v <= 10) { volumen = v; radio_volumen(v); }
          solo_vibrar = m ? 1 : 0;
          if (b >= 0 && b < 3 && b != bi) { bi = b; if (!bloqueado) gfx_backlight(brillos[bi]); }
          if (au >= 0 && au < 5) ai = au;
          continue;
        }
        if (l[0] == 'C' && nf >= 6) {
          // la clave es proyecto + prompt (no solo el proyecto): con dos sesiones del mismo proyecto, una terminada y
          // otra trabajando, la clave por proyecto alternaba de estado en cada consulta y avisaba una y otra vez
          char kc[128]; snprintf(kc, sizeof kc, "c:%s|%s", f[1], f[5]);
          const char *prev = antes(kc, f[2]);
          static char noti_ult[128]; static time_t noti_ult_t;   // seguro: la misma tarea no avisa de nuevo en 10 min
          if (!strcmp(f[2], "termino") && prev && strcmp(prev, "termino") && !datos_de_memoria
              && (strcmp(noti_ult, kc) || now - noti_ult_t > 600)) {   // Claude acabo una tarea
            snprintf(noti_ult, sizeof noti_ult, "%s", kc); noti_ult_t = now;
            snprintf(noti_proy, sizeof noti_proy, "%s", streamer ? alias(f[1]) : f[1]);
            snprintf(noti_txt, sizeof noti_txt, "%s", streamer || !f[5][0] ? "Tarea terminada" : f[5]);
            noti_hasta = now + 8; vibrar(150);
            if (bloqueado && !alarma_on) { bloqueado = 0; ahorro(0); pantalla(1); gfx_backlight(brillos[bi]); noti_rebloquear = 1; }
          }
          int nuevo =strcmp(f[2], "espera") == 0 && (prev ? strcmp(prev, "espera") != 0 : (primera_carga ? atoi(f[3]) < 120 : 1));
          if (nuevo && !datos_de_memoria) {
            int permiso = strcasestr(f[4], "permission") || strcasestr(f[4], "permiso");
            snprintf(alarma_proy, sizeof alarma_proy, "%s", streamer ? alias(f[1]) : f[1]);
            snprintf(alarma_txt, sizeof alarma_txt, "%s", permiso ? "Claude necesita tu permiso" : "Claude espera tu respuesta");
            alarma_fuerte = permiso; alarma_on = 1; alarma_desde = now; actividad = now;
            if (bloqueado) { bloqueado = 0; ahorro(0); pantalla(1); gfx_backlight(brillos[bi]); }
          }
        } else if (l[0] == 'V' && nf >= 7) {
          char k[80]; snprintf(k, sizeof k, "v:%s:%ld", f[1], (long)(now - edad - atoi(f[4])) / 30);
          const char *prev = antes(k, f[2]);
          if (!primera_carga && !prev && !strcmp(f[2], "ERROR") && atoi(f[4]) < 600) {
            snprintf(alarma_proy, sizeof alarma_proy, "%s", streamer ? alias(f[1]) : f[1]); snprintf(alarma_txt, sizeof alarma_txt, "Falló un despliegue en Vercel");
            alarma_fuerte = 0; alarma_on = 1; alarma_desde = now; actividad = now;
            if (bloqueado) { bloqueado = 0; ahorro(0); pantalla(1); gfx_backlight(brillos[bi]); }
          }
        }
      }
      primera_carga = 0;
    }
    censurar(d, sizeof d);   // modo streamer: de aqui en adelante solo se dibujan datos censurados
    if (alarma_on && alarma_fuerte && now - alarma_desde > 180) alarma_on = 0;   // como maximo 3 minutos
    { int s_, n_; radio_callar = alarma_on || voz_estado(&s_, &n_) == 1; }

    if (act_fase == ACT_INSTALAR) {
      gfx_clear(0, 0, 0); text(20, H / 2 - 20, F_BIG, 255, 255, 255, "Instalando..."); flip();
      alarma_on = 0; radio_parar(); usleep(400000); ahorro(0);
      sonido_cerrar();
      extern char **environ; char *argv[] = {act_ruta, 0};
      execve(act_ruta, argv, environ);
      act_fase = ACT_ERROR; snprintf(act_msg, sizeof act_msg, "No pude iniciar la versión nueva");
    }
    // ---------------- bloqueo automatico
    // la notificacion encendio la pantalla y nadie la toco: al quitarse, la pantalla vuelve a apagarse
    if (noti_rebloquear && now >= noti_hasta) { noti_rebloquear = 0; if (!alarma_on && !con_pend) bloqueado = 1; }
    if (!bloqueado && !alarma_on && !con_pend && autos[ai] && now - actividad > autos[ai]) bloqueado = 1;
    static int estaba_bloqueado;
    if (bloqueado && !estaba_bloqueado) {
      gfx_clear(0, 0, 0); flip(); gfx_backlight(0); pantalla(0); ahorro(1);
    }
    estaba_bloqueado = bloqueado;
    if (bloqueado) { esperar_entrada(1000, touch_fd()); continue; }

    // ---------------- dibujar (cada segundo, o al tocar)
    if (now == ultimo_dibujo && !toque && !tecla && !alarma_on) { esperar_entrada(100, touch_fd()); continue; }
    ultimo_dibujo = now;
    struct tm tm; localtime_r(&now, &tm);
    int ox = (tm.tm_min % 5) * 2 - 4, oy = ((tm.tm_min / 5) % 5) * 2 - 4;   // cuida la pantalla AMOLED
    char hora[16], fecha[64], l1[128], l2[128], h[32], copia[8192];
    gfx_clear(0, 0, 0);

    if (con_pend) {   // ---- Claude pide permiso o hace una pregunta: responder desde aqui
      int preg = !strcmp(pend_tipo, "pregunta"), parp = alarma_on && (now % 2);
      gfx_clear(0, 0, 0);
      rect(0, 0, W, 64, parp ? 255 : 217, parp ? 140 : 119, parp ? 60 : 87);
      text(20, 16, F_BIG, 20, 20, 20, preg ? "CLAUDE PREGUNTA" : "CLAUDE PIDE PERMISO");
      snprintf(l1, sizeof l1, "%s", pend_proy); recortar(l1, 26); text(20, 80, F_BIG, 255, 255, 255, l1);
      int restante = 50 - pend_seg - edad; if (restante < 0) restante = 0;
      snprintf(l1, sizeof l1, "Responde en %d s o te preguntará en la PC", restante); text(20, 118, F_SML, 150, 150, 150, l1);
      if (!strcmp(respondido_id, pend_id)) {
        const char *m = resp_estado == 1 ? "Enviando respuesta..." : resp_estado == 2 ? "Respuesta enviada" : "Enviando...";
        text((W - text_w(F_BIG, m)) / 2, H / 2, F_BIG, 102, 187, 106, m);
      } else if (!preg) {
        text(20, 160, F_SML, 255, 200, 80, pend_herr);
        rect(20, 188, W - 40, 220, 18, 18, 24);
        texto_envuelto(32, 200, F_SML, 42, 9, 230, 230, 230, pend_det);
        rect(b_permitir.x, b_permitir.y, b_permitir.w, b_permitir.h, 46, 125, 50);
        text(b_permitir.x + (b_permitir.w - text_w(F_BIG, "Permitir")) / 2, b_permitir.y + 29, F_BIG, 255, 255, 255, "Permitir");
        rect(b_denegar.x, b_denegar.y, b_denegar.w, b_denegar.h, 160, 40, 40);
        text(b_denegar.x + (b_denegar.w - text_w(F_BIG, "Denegar")) / 2, b_denegar.y + 29, F_BIG, 255, 255, 255, "Denegar");
      } else if (nq > 0) {
        int qa = q_actual < nq ? q_actual : nq - 1;
        if (nq > 1) { snprintf(l1, sizeof l1, "Pregunta %d de %d · %s", qa + 1, nq, q_head[qa]); text(20, 160, F_SML, 255, 200, 80, l1); }
        else text(20, 160, F_SML, 255, 200, 80, q_head[qa]);
        texto_envuelto(20, 190, F_SML, 44, 8, 240, 240, 240, q_txt[qa]);
        for (int k = 0; k < q_nopt[qa]; k++) {
          Caja c = caja_opcion(k); int on = q_sel[qa] & (1 << k);
          rect(c.x, c.y, c.w, c.h, on ? 30 : 22, on ? 80 : 22, on ? 140 : 28); frame(c.x, c.y, c.w, c.h, 2, on ? 66 : 70, on ? 165 : 70, on ? 245 : 80);
          snprintf(l1, sizeof l1, "%s%s", q_multi[qa] ? (on ? "[x] " : "[ ] ") : "", q_opt[qa][k]); recortar(l1, 40);
          text(c.x + 16, c.y + 24, F_SML, 255, 255, 255, l1);
        }
        if (q_multi[qa]) { rect(b_enviar.x, b_enviar.y, b_enviar.w, b_enviar.h, q_sel[qa] ? 46 : 40, q_sel[qa] ? 125 : 40, q_sel[qa] ? 50 : 40); text(b_enviar.x + (b_enviar.w - text_w(F_BIG, "Enviar")) / 2, b_enviar.y + 16, F_BIG, 255, 255, 255, "Enviar"); }
      }
      flip(); esperar_entrada(100, touch_fd()); ultimo_dibujo = 0; continue;
    }
    if (alarma_on) {   // ---- pantalla de alarma
      int parp = (int)(now % 2);
      gfx_clear(parp ? 120 : 60, parp ? 60 : 30, 0);
      snprintf(hora, sizeof hora, "%02d:%02d", tm.tm_hour, tm.tm_min);
      text((W - text_w(F_HUGE, hora)) / 2, 60, F_HUGE, 255, 255, 255, hora);
      const char *tit = strstr(alarma_txt, "Vercel") ? "VERCEL" : "CLAUDE CODE";
      text((W - text_w(F_BIG, tit)) / 2, 250, F_BIG, 255, 200, 150, tit);
      snprintf(l1, sizeof l1, "%s", alarma_proy); recortar(l1, 28);
      text((W - text_w(F_BIG, l1)) / 2, 320, F_BIG, 255, 255, 255, l1);
      text((W - text_w(F_SML, alarma_txt)) / 2, 370, F_SML, 255, 230, 200, alarma_txt);
      if (!strcmp(alarma_proy, "Prueba de alarma")) {   // diagnostico del sonido, para ajustarlo si no suena
        int k = 0;
        for (int n = strlen(sonido_diag); k * 44 < n && k < 15; k++) { snprintf(l1, sizeof l1, "%.44s", sonido_diag + k * 44); text(20, 400 + k * 20, F_SML, 255, 220, 190, l1); }
        sonido_estado(l1, sizeof l1); text(20, 400 + k * 20, F_SML, 255, 255, 255, l1);
      }
      Caja b = {60, H - 110, W - 120, 70};
      rect(b.x, b.y, b.w, b.h, 255, 255, 255);
      text(b.x + (b.w - text_w(F_BIG, "Silenciar")) / 2, b.y + 19, F_BIG, 120, 50, 0, "Silenciar");
      flip(); esperar_entrada(100, touch_fd()); continue;
    }


    if (guardar_en && now >= guardar_en) { guardar_en = 0; guardar_ajustes(bi, ai); }
    if (pantalla_chat) { dibujar_chat(); flip(); esperar_entrada(250, touch_fd()); ultimo_dibujo = 0; continue; }
    if (pantalla_wifi) { dibujar_wifi(); flip(); esperar_entrada(250, touch_fd()); ultimo_dibujo = 0; continue; }
    if (pantalla_tema) { dibujar_tema(); flip(); esperar_entrada(250, touch_fd()); ultimo_dibujo = 0; continue; }
    if (pantalla_radio) {   // ---- radio por internet
      dibujar_radio(); flip(); esperar_entrada(250, touch_fd()); ultimo_dibujo = 0; continue;
    }
    if (pantalla_vercel) { dibujar_vercel(d, edad); flip(); esperar_entrada(250, touch_fd()); ultimo_dibujo = 0; continue; }
    if (pantalla_consumo) {   // ---- consumo de Vercel con graficos
      if (consumo_estado == 2 || consumo_estado == 1) leer_consumo();
      dibujar_consumo();
      boton(b_cons_act, consumo_estado == 1 ? "Actualizando..." : "Actualizar", 0); boton(b_cons_volver, "Volver", 0);
      flip(); esperar_entrada(200, touch_fd()); ultimo_dibujo = 0; continue;
    }
    if (pantalla_mas) {   // ---- pantalla de sistema y actualizaciones
      char v[96], w[64], ip[32], updb[96], base[32]; int carg, bat = bateria(&carg);
      leer_estado("wifi", w, sizeof w); leer_estado("ip", ip, sizeof ip); leer_estado("actualizacion", updb, sizeof updb); leer_estado("base", base, sizeof base);
      { char ws[40], wi[20], wm[96]; int wo; wifi_estado(ws, sizeof ws, wi, sizeof wi, wm, sizeof wm, &wo);
        if (ws[0]) { snprintf(w, sizeof w, "%s", ws); if (wi[0]) snprintf(ip, sizeof ip, "%s", wi); } }
      if (streamer) { snprintf(w, sizeof w, "%s", w[0] ? "conectado" : "sin conexión"); snprintf(ip, sizeof ip, "oculta"); if (strchr(updb, '/') || strchr(updb, '.')) snprintf(updb, sizeof updb, "(oculto)"); }
      text(20, 20, F_BIG, 80, 200, 255, "Sistema");
      boton(b_streamer, streamer ? "Streamer: SÍ" : "Streamer: NO", streamer);
      if (streamer) frame(b_streamer.x, b_streamer.y, b_streamer.w, b_streamer.h, 2, 239, 83, 80);
      int yy = 70;
      snprintf(v, sizeof v, "App v%s · Base %s", APP_VERSION, base); text(20, yy, F_SML, 230, 230, 230, v); yy += 26;
      snprintf(v, sizeof v, "WiFi %s · IP %s", w, ip); recortar(v, 44); text(20, yy, F_SML, 230, 230, 230, v); yy += 26;
      { const char *me = memoria_estado(); if (!strncmp(me, "CACHE · ", 9)) me += 9;
        if (bat >= 0) snprintf(v, sizeof v, "Batería %d%%%s · Memoria: %s", bat, carg ? "+" : "", me); else snprintf(v, sizeof v, "Memoria: %s", me);
        recortar(v, 44); text(20, yy, F_SML, 230, 230, 230, v); } yy += 26;
      snprintf(v, sizeof v, "Servidor: %s", av[0] ? av : dt ? "conectado" : "esperando..."); recortar(v, 44); text(20, yy, F_SML, 230, 230, 230, v); yy += 40;
      text(20, yy, F_SML, 255, 200, 80, "ACTUALIZACIÓN AUTOMÁTICA (cada 5 min)"); yy += 24;
      snprintf(v, sizeof v, "Último resultado: %s", updb); recortar(v, 44); text(20, yy, F_SML, 180, 180, 180, v); yy += 40;
      text(20, yy, F_SML, 255, 200, 80, "ACTUALIZAR AHORA"); yy += 24;
      boton(b_buscar, act_fase == ACT_REVISANDO || act_fase == ACT_DESCARGANDO || act_fase == ACT_VERIFICANDO ? "Trabajando..." : "Buscar actualización", 0);
      int py = b_buscar.y + 76;
      if (act_fase != ACT_NADA) {
        int ok = act_fase == ACT_AL_DIA, mal = act_fase == ACT_ERROR;
        snprintf(v, sizeof v, "%s", act_msg); recortar(v, 44);
        text(20, py, F_SML, mal ? 239 : ok ? 102 : 255, mal ? 83 : ok ? 187 : 255, mal ? 80 : ok ? 106 : 255, v);
        // barra de progreso: revisar 10%, descargar 10-90%, verificar 95%
        int pct = act_fase == ACT_REVISANDO ? 5 : act_fase == ACT_DESCARGANDO ? 10 + (net_total ? (int)(80.0 * net_recibido / net_total) : 0)
                : act_fase == ACT_VERIFICANDO ? 95 : act_fase == ACT_INSTALAR || ok ? 100 : 0;
        rect(20, py + 30, W - 40, 16, 30, 30, 36);
        if (!mal) rect(20, py + 30, (W - 40) * pct / 100, 16, 66, 165, 245);
        if (act_fase == ACT_DESCARGANDO && net_total) { snprintf(v, sizeof v, "%d de %d KB", (int)(net_recibido / 1024), (int)(net_total / 1024)); text(20, py + 54, F_SML, 150, 150, 150, v); }
      }
      text(20, 470, F_SML, 255, 200, 80, "ALARMA Y VOLUMEN");
      boton(b_modo, solo_vibrar ? "Modo: solo vibración" : "Modo: sonido + vibración", 0);
      boton(b_vmenos, "-", 0); boton(b_vmas, "+", 0);
      if (solo_vibrar) text((W - text_w(F_SML, "(volumen desactivado)")) / 2, 577, F_SML, 110, 110, 110, "(volumen desactivado)");
      else {
        snprintf(v, sizeof v, "Volumen %d", volumen); text((W - text_w(F_SML, v)) / 2, 566, F_SML, 230, 230, 230, v);
        for (int i = 0; i < 10; i++) rect(W / 2 - 100 + i * 20, 592, 16, 10, i < volumen ? 66 : 40, i < volumen ? 165 : 40, i < volumen ? 245 : 48);
      }
      boton(b_probar, "Probar", 0); boton(b_consumo, "Consumo", 0); boton(b_tema, "Tema", 0); boton(b_volver, "Volver", 0);
      boton(b_wifi, "WiFi", 0); boton(b_reiniciar, "Reiniciar", 0); boton(b_apagar, "Apagar", 0);
      if (confirmar) {   // ventana de confirmacion
        rect(20, 300, W - 40, 230, 30, 30, 38); frame(20, 300, W - 40, 230, 2, 239, 83, 80);
        const char *q = confirmar == 1 ? "¿Apagar el TOS?" : "¿Reiniciar el TOS?";
        text((W - text_w(F_BIG, q)) / 2, 330, F_BIG, 255, 255, 255, q);
        const char *d = confirmar == 1 ? "Para encenderlo usa el botón de encendido" : "Vuelve en menos de un minuto";
        text((W - text_w(F_SML, d)) / 2, 380, F_SML, 180, 180, 180, d);
        boton(b_si, confirmar == 1 ? "Apagar" : "Reiniciar", 0); frame(b_si.x, b_si.y, b_si.w, b_si.h, 2, 239, 83, 80);
        boton(b_no, "Cancelar", 0);
      }
      flip(); esperar_entrada(200, touch_fd()); ultimo_dibujo = 0; continue;
    }
    snprintf(hora, sizeof hora, "%02d:%02d", tm.tm_hour, tm.tm_min);
    text((W - text_w(F_HUGE, hora)) / 2 + ox, 6 + oy, F_HUGE, 255, 255, 255, hora);
    snprintf(fecha, sizeof fecha, "%s %d de %s", dias[tm.tm_wday], tm.tm_mday, meses[tm.tm_mon]);
    text((W - text_w(F_SML, fecha)) / 2 + ox, 102 + oy, F_SML, 160, 160, 160, fecha);

    // ---- Claude
    int y = 134 + oy;
    text(20 + ox, y, F_SML, 217, 119, 87, "CLAUDE CODE"); y += 26;
    int nclaude = 0; memcpy(copia, d, sizeof copia); for (int i = 0; i < 3; i++) tarjeta_proy[i][0] = 0;
    for (char *l = strtok(copia, "\n"); l && nclaude < 3; l = strtok(0, "\n")) {
      if (l[0] != 'C') continue;
      char *f[6]; if (campos(l, f, 6) < 6) continue;
      snprintf(tarjeta_proy[nclaude], sizeof tarjeta_proy[0], "%s", f[1]);
      nclaude++;
      const char *et = "Iniciada"; int r = 120, g = 120, b = 120;
      if (!strcmp(f[2], "trabajando")) { et = "Trabajando"; r = 66; g = 165; b = 245; }
      else if (!strcmp(f[2], "espera")) { et = "Te espera"; r = 255; g = 167; b = 38; }
      else if (!strcmp(f[2], "termino")) { et = "Terminó"; r = 102; g = 187; b = 106; }
      rect(20 + ox, y, W - 40, 92, 16, 16, 20); rect(20 + ox, y, 6, 92, r, g, b);
      if (!strcmp(f[2], "espera")) frame(20 + ox, y, W - 40, 92, 2, r, g, b);
      snprintf(l1, sizeof l1, "%s", f[1]); recortar(l1, 16);
      text(36 + ox, y + 8, F_BIG, 255, 255, 255, l1);
      badge(W - 30 + ox, y + 12, et, r, g, b);
      snprintf(l1, sizeof l1, "%s", f[4][0] ? f[4] : f[5]); recortar(l1, 42);
      text(36 + ox, y + 44, F_SML, 210, 210, 210, l1);
      hace(atoi(f[3]) + edad, h, sizeof h);
      snprintf(l2, sizeof l2, "%s", f[4][0] ? f[5] : ""); recortar(l2, 30);
      snprintf(l1, sizeof l1, "%s%s%s", h, l2[0] ? " · " : "", l2); recortar(l1, 42);
      text(36 + ox, y + 66, F_SML, 130, 130, 130, l1);
      y += 100;
    }
    if (!nclaude) { text(20 + ox, y, F_SML, 110, 110, 110, dt ? "Sin sesiones activas" : "—"); y += 30; }

    // ---- Vercel
    y += 6;
    vercel_y0 = y;
    int ntot = contar_vercel(d);
    text(20 + ox, y, F_SML, 200, 200, 200, "VERCEL");
    if (ntot) { snprintf(l1, sizeof l1, "%d proyecto%s  >", ntot, ntot == 1 ? "" : "s"); text(W - 24 + ox - text_w(F_SML, l1), y, F_SML, 120, 120, 120, l1); }
    y += 26;
    // caben las filas que deje libre la seccion de Claude; el resto se ve tocando aqui (lista completa)
    int nv = 0, libre = H - 120 - y, cabe = libre / 54;
    if (ntot > cabe) cabe = (libre - 22) / 54;   // deja 22 px para "y N mas"
    if (cabe < 1) cabe = 1;
    memcpy(copia, d, sizeof copia);
    for (char *l = strtok(copia, "\n"); l && nv < cabe; l = strtok(0, "\n")) {
      if (l[0] != 'V') continue;
      char *f[7]; if (campos(l, f, 7) < 7) continue;
      nv++;
      fila_vercel(f, 20 + ox, y, W - 40, edad);
      y += 54;
    }
    if (ntot > nv) { snprintf(l1, sizeof l1, "y %d más · toca para ver todos", ntot - nv); text(46 + ox, y, F_SML, 100, 160, 220, l1); y += 22; }
    memcpy(copia, d, sizeof copia);
    for (char *l = strtok(copia, "\n"); l; l = strtok(0, "\n")) if (l[0] == 'E') { snprintf(l1, sizeof l1, "%s", l + 2); recortar(l1, 44); text(20 + ox, y, F_SML, 239, 83, 80, l1); y += 22; }

    // ---- pie y botones
    char wifi[64], base[32]; int carg, bat = bateria(&carg);
    leer_estado("wifi", wifi, sizeof wifi); leer_estado("base", base, sizeof base);
    if (av[0]) { snprintf(l1, sizeof l1, "%s", av); recortar(l1, 44); text(20, H - 118, F_SML, 255, 167, 38, l1); }
    else if (dt && edad > 90) { hace(edad, h, sizeof h); snprintf(l1, sizeof l1, "Datos de %s", h); text(20, H - 118, F_SML, 255, 167, 38, l1); }
    if (bat >= 0) snprintf(l2, sizeof l2, "Batería %d%%%s · ", bat, carg ? " (cargando)" : ""); else l2[0] = 0;
    snprintf(l1, sizeof l1, "%sapp v%s · %s", l2, APP_VERSION, base); recortar(l1, 46);
    text(14, H - 92, F_SML, 100, 100, 100, l1);
    boton(b_brillo, bi == 0 ? "Luz 60" : bi == 1 ? "Luz 25" : "Luz 100", 0);
    boton(b_radio, "Radio", radio_activa());
    if (radio_activa()) frame(b_radio.x, b_radio.y, b_radio.w, b_radio.h, 2, 102, 187, 106);
    boton(b_bloq, "Bloquear", 0);
    boton(b_auto, autos_t[ai], 0);
    boton(b_mas, "Más", 0);
    flip();
    esperar_entrada(100, touch_fd());
  }
  alarma_on = 0; radio_parar(); usleep(400000); sonido_cerrar(); ahorro(0); pantalla(1);
  return 0;
}
