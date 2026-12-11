// Tablero OS - APP del tablero. La base la descarga de release/ y la ejecuta.
// v2: reloj + tareas de Claude Code + despliegues de Vercel, leidos del servidor de estado.
// El servidor se configura en release/config.txt (servidor=...) y la clave viene de la base (TABLERO_CLAVE).
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "../common/gfx.h"
#include "../common/net.h"

#define APP_VERSION "2"
#define REPO_HOST "raw.githubusercontent.com"
#define CONFIG_PATH "/Thebobs2598/tablero-os/main/release/config.txt"

static volatile int salir;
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

static void *hilo_red(void *arg) {
  (void)arg;
  char servidor[128] = "", err[96]; time_t cfg_t = 0;
  const char *clave = getenv("TABLERO_CLAVE");
  while (!salir) {
    unsigned char *b; size_t n;
    if (!servidor[0] || time(0) - cfg_t > 600) {   // la direccion del servidor vive en el repo
      if (https_get(REPO_HOST, CONFIG_PATH, &b, &n, 4096, err, sizeof err) == 200) {
        cfg_t = time(0);
        for (char *l = strtok((char *)b, "\n"); l; l = strtok(0, "\n")) sscanf(l, "servidor=%127s", servidor);
      }
      free(b);
    }
    char msg[96] = "";
    if (!clave || !clave[0]) snprintf(msg, sizeof msg, "Falta la clave del telefono (base)");
    else if (!servidor[0] || !strcmp(servidor, "pendiente")) snprintf(msg, sizeof msg, "Falta configurar el servidor de estado");
    else {
      int code = https_get_auth(servidor, "/api/estado", clave, &b, &n, 7000, err, sizeof err);
      if (code == 200) {
        pthread_mutex_lock(&mx); snprintf(datos, sizeof datos, "%s", (char *)b); datos_t = time(0); aviso[0] = 0; pthread_mutex_unlock(&mx);
      } else if (code == 401) snprintf(msg, sizeof msg, "El servidor rechazo la clave");
      else if (code < 0) snprintf(msg, sizeof msg, "Red: %.60s", err);
      else snprintf(msg, sizeof msg, "Servidor respondio %d", code);
      free(b);
    }
    if (msg[0]) { pthread_mutex_lock(&mx); snprintf(aviso, sizeof aviso, "%s", msg); pthread_mutex_unlock(&mx); }
    for (int i = 0; i < 20 && !salir; i++) sleep(1);   // cada 20 s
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

int main(void) {
  signal(SIGTERM, on_term);
  setenv("TZ", "UTC+5", 1); tzset();      // Ecuador continental, sin horario de verano
  if (gfx_open() < 0) return 1;
  touch_open();
#ifdef SIM
  snprintf(datos, sizeof datos, "C|tmercator|trabajando|12|Edit: page.tsx|arregla el panel administrativo de pedidos\nC|replicador-ninjatrader|espera|95|Claude needs your permission to use Bash|sube la version 2.1\nV|tmercator|READY|prod|420|arregla panel admin|main\nV|tablero-estado|BUILDING|preview|30|servidor de estado|main\nV|replicador-web|ERROR|prod|7200|actualiza membresias|main\n");
  datos_t = time(0); aviso[0] = 0;
#else
  pthread_t th; pthread_create(&th, 0, hilo_red, 0);
#endif
  static const char *dias[] = {"domingo", "lunes", "martes", "miércoles", "jueves", "viernes", "sábado"};
  static const char *meses[] = {"enero", "febrero", "marzo", "abril", "mayo", "junio", "julio", "agosto", "septiembre", "octubre", "noviembre", "diciembre"};
  int brillos[] = {60, 25, 100}, bi = 0; gfx_backlight(brillos[bi]);

  while (!salir) {
    int tx, ty, down;
    time_t now = time(0); struct tm tm; localtime_r(&now, &tm);
    int ox = (tm.tm_min % 5) * 2 - 4, oy = ((tm.tm_min / 5) % 5) * 2 - 4;   // cuida la pantalla AMOLED

    char d[8192], av[96]; time_t dt;
    pthread_mutex_lock(&mx); memcpy(d, datos, sizeof d); snprintf(av, sizeof av, "%s", aviso); dt = datos_t; pthread_mutex_unlock(&mx);
    int edad = dt ? (int)(now - dt) : 0;   // se suma a los "hace X" del servidor

    gfx_clear(0, 0, 0);
    char hora[16], fecha[64], l1[128], l2[128], h[32];
    snprintf(hora, sizeof hora, "%02d:%02d", tm.tm_hour, tm.tm_min);
    text((W - text_w(F_HUGE, hora)) / 2 + ox, 14 + oy, F_HUGE, 255, 255, 255, hora);
    snprintf(fecha, sizeof fecha, "%s %d de %s", dias[tm.tm_wday], tm.tm_mday, meses[tm.tm_mon]);
    text((W - text_w(F_SML, fecha)) / 2 + ox, 112 + oy, F_SML, 160, 160, 160, fecha);

    // ---- Claude
    int y = 146 + oy;
    text(20 + ox, y, F_SML, 217, 119, 87, "CLAUDE CODE"); y += 26;
    int nclaude = 0; char copia[8192]; memcpy(copia, d, sizeof copia);
    for (char *l = strtok(copia, "\n"); l && nclaude < 3; l = strtok(0, "\n")) {
      if (l[0] != 'C') continue;
      char *f[6]; if (campos(l, f, 6) < 6) continue;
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
    y += 8;
    text(20 + ox, y, F_SML, 200, 200, 200, "VERCEL"); y += 26;
    int nv = 0; memcpy(copia, d, sizeof copia);
    for (char *l = strtok(copia, "\n"); l && nv < 4 && y < H - 110; l = strtok(0, "\n")) {
      if (l[0] != 'V') continue;
      char *f[7]; if (campos(l, f, 7) < 7) continue;
      nv++;
      const char *et = f[2]; int r = 130, g = 130, b = 130;
      if (!strcmp(f[2], "READY")) { et = "Listo"; r = 102; g = 187; b = 106; }
      else if (!strcmp(f[2], "BUILDING") || !strcmp(f[2], "INITIALIZING") || !strcmp(f[2], "QUEUED")) { et = "Construyendo"; r = 253; g = 216; b = 53; }
      else if (!strcmp(f[2], "ERROR")) { et = "Error"; r = 239; g = 83; b = 80; }
      else if (!strcmp(f[2], "CANCELED")) et = "Cancelado";
      for (int j = -6; j <= 6; j++) for (int i = -6; i <= 6; i++) if (i * i + j * j <= 36) px(30 + ox + i, y + 12 + j, r, g, b);
      snprintf(l1, sizeof l1, "%s%s", f[1], strcmp(f[3], "prod") ? "" : " · prod"); recortar(l1, 26);
      text(46 + ox, y + 2, F_SML, 255, 255, 255, l1);
      hace(atoi(f[4]) + edad, h, sizeof h);
      snprintf(l2, sizeof l2, "%s", et); int xr = W - 24 + ox; text(xr - text_w(F_SML, l2), y + 2, F_SML, r, g, b, l2);
      snprintf(l1, sizeof l1, "%s · %s", h, f[5][0] ? f[5] : f[6]); recortar(l1, 42);
      text(46 + ox, y + 24, F_SML, 130, 130, 130, l1);
      y += 54;
    }
    memcpy(copia, d, sizeof copia);
    for (char *l = strtok(copia, "\n"); l; l = strtok(0, "\n")) if (l[0] == 'E') { snprintf(l1, sizeof l1, "%s", l + 2); recortar(l1, 44); text(20 + ox, y, F_SML, 239, 83, 80, l1); y += 22; }

    // ---- pie
    char wifi[64], upd[96], base[32];
    leer_estado("wifi", wifi, sizeof wifi); leer_estado("actualizacion", upd, sizeof upd); leer_estado("base", base, sizeof base);
    if (av[0]) { snprintf(l1, sizeof l1, "%s", av); recortar(l1, 44); text(20 + ox, H - 62 + oy, F_SML, 255, 167, 38, l1); }
    else if (dt && edad > 90) { snprintf(l1, sizeof l1, "Datos de %s", (hace(edad, h, sizeof h), h)); text(20 + ox, H - 62 + oy, F_SML, 255, 167, 38, l1); }
    snprintf(l1, sizeof l1, "app v%s · %s · WiFi %s", APP_VERSION, base, wifi); recortar(l1, 44);
    text(20 + ox, H - 36 + oy, F_SML, 100, 100, 100, l1);
    gfx_flip();

    for (int i = 0; i < 10 && !salir; i++) {
      usleep(100000);
      if (touch_poll(&tx, &ty, &down)) { bi = (bi + 1) % 3; gfx_backlight(brillos[bi]); }
    }
  }
  return 0;
}
