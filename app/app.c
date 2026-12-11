// Tablero OS - APP del tablero. La base la descarga de release/ y la ejecuta.
// v4: reloj, Claude Code y Vercel + botones tactiles, alarma cuando Claude te necesita y modo bloqueado.
// El servidor se configura en release/config.txt (servidor=...) y la clave viene de la base (TABLERO_CLAVE).
#define _GNU_SOURCE
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <linux/input.h>
#include "../common/gfx.h"
#include "../common/net.h"
#include "equipo.h"
#include "sonido.h"

#define APP_VERSION "4"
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


// ------------------------------------------------------------ alarma (hilo aparte: vibra y pita)
static volatile int alarma_on, alarma_fuerte;
static char alarma_txt[96], alarma_proy[48];
static void *hilo_alarma(void *arg) {
  (void)arg;
  int hay_sonido = -1;
  while (!salir) {
    if (!alarma_on) { usleep(200000); continue; }
    if (hay_sonido < 0) hay_sonido = sonido_preparar() == 0;
    for (int i = 0; i < 3 && alarma_on; i++) {   // bip-bip-bip con vibracion
      vibrar(350);
      if (hay_sonido) { sonido_pitido(1760, 180); sonido_silencio(120); } else usleep(300000);
    }
    if (!alarma_fuerte) alarma_on = 0;          // aviso suave: una sola rafaga
    for (int i = 0; i < 9 && alarma_on; i++) usleep(100000);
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

// recuerda el ultimo estado de cada proyecto para detectar cuando pasa a "Te espera"
#define NMEM 16
static struct { char clave[80]; char estado[16]; } mem[NMEM]; static int nmem, primera_carga = 1;
static const char *antes(const char *clave, const char *nuevo) {
  static char prev[16];
  for (int i = 0; i < nmem; i++) if (!strcmp(mem[i].clave, clave)) {
    snprintf(prev, sizeof prev, "%s", mem[i].estado); snprintf(mem[i].estado, sizeof mem[i].estado, "%s", nuevo); return prev;
  }
  int i = nmem < NMEM ? nmem++ : 0;
  snprintf(mem[i].clave, sizeof mem[i].clave, "%s", clave); snprintf(mem[i].estado, sizeof mem[i].estado, "%s", nuevo);
  return 0;
}

int main(void) {
  signal(SIGTERM, on_term);
  setenv("TZ", "UTC+5", 1); tzset();      // Ecuador continental, sin horario de verano
  if (gfx_open() < 0) return 1;
  touch_open(); botones_abrir();
#ifdef SIM
  snprintf(datos, sizeof datos, "C|tmercator|trabajando|12|Edit: page.tsx|arregla el panel administrativo de pedidos\nC|replicador-ninjatrader|espera|95|Claude needs your permission to use Bash|sube la version 2.1\nV|tmercator|READY|prod|420|arregla panel admin|main\nV|tablero-os-servidor|BUILDING|preview|30|servidor de estado|main\n");
  datos_t = time(0); aviso[0] = 0;
#else
  pthread_t th; pthread_create(&th, 0, hilo_red, 0);
#endif
  pthread_t ta; pthread_create(&ta, 0, hilo_alarma, 0);
#ifdef SIM
  if (getenv("SIM_ALARMA")) { snprintf(alarma_proy, sizeof alarma_proy, "replicador-ninjatrader"); snprintf(alarma_txt, sizeof alarma_txt, "Claude necesita tu permiso"); alarma_on = 1; alarma_fuerte = 1; }
#endif
  static const char *dias[] = {"domingo", "lunes", "martes", "miércoles", "jueves", "viernes", "sábado"};
  static const char *meses[] = {"enero", "febrero", "marzo", "abril", "mayo", "junio", "julio", "agosto", "septiembre", "octubre", "noviembre", "diciembre"};
  int brillos[] = {60, 25, 100}, bi = 0; gfx_backlight(brillos[bi]);
  int autos[] = {60, 120, 300, 900, 0}, ai = 1;           // apagar pantalla tras... (0 = nunca)
  const char *autos_t[] = {"Auto 1 min", "Auto 2 min", "Auto 5 min", "Auto 15 min", "Siempre"};
  int bloqueado = 0; time_t actividad = time(0), alarma_desde = 0, ultimo_dibujo = 0; time_t datos_vistos = 0;
  Caja b_brillo = {12, H - 62, 108, 50}, b_bloq = {128, H - 62, 108, 50}, b_auto = {244, H - 62, 120, 50}, b_prueba = {372, H - 62, 96, 50};

  while (!salir) {
    time_t now = time(0);
    // ---------------- entradas: tactil y botones fisicos
    int tx = -1, ty = -1, down, toque = touch_poll(&tx, &ty, &down), tecla = boton_leer();
    if (toque || tecla) {
      actividad = now;
      if (bloqueado) { bloqueado = 0; ahorro(0); pantalla(1); gfx_backlight(brillos[bi]); toque = 0; }  // primero despertar
      else if (alarma_on) { alarma_on = 0; toque = 0; }                                                  // luego silenciar
      else if (tecla == KEY_POWER) { bloqueado = 1; }
    }
    if (toque && !bloqueado) {
      if (dentro(b_brillo, tx, ty)) { bi = (bi + 1) % 3; gfx_backlight(brillos[bi]); }
      else if (dentro(b_bloq, tx, ty)) bloqueado = 1;
      else if (dentro(b_auto, tx, ty)) ai = (ai + 1) % 5;
      else if (dentro(b_prueba, tx, ty)) { snprintf(alarma_proy, sizeof alarma_proy, "Prueba de alarma"); snprintf(alarma_txt, sizeof alarma_txt, "Toca la pantalla para silenciar"); alarma_fuerte = 1; alarma_on = 1; alarma_desde = now; }
    }

    // ---------------- revisar si Claude te necesita o fallo un despliegue (cuando llegan datos nuevos)
    char d[8192], av[96]; time_t dt;
    pthread_mutex_lock(&mx); memcpy(d, datos, sizeof d); snprintf(av, sizeof av, "%s", aviso); dt = datos_t; pthread_mutex_unlock(&mx);
    int edad = dt ? (int)(now - dt) : 0;
    if (dt && dt != datos_vistos) {
      datos_vistos = dt; char copia[8192]; memcpy(copia, d, sizeof copia);
      for (char *l = strtok(copia, "\n"); l; l = strtok(0, "\n")) {
        char *f[7]; int nf = campos(l, f, 7);
        if (l[0] == 'C' && nf >= 6) {
          const char *prev = antes(f[1], f[2]);
          int nuevo = strcmp(f[2], "espera") == 0 && (prev ? strcmp(prev, "espera") != 0 : (primera_carga ? atoi(f[3]) < 120 : 1));
          if (nuevo) {
            int permiso = strcasestr(f[4], "permission") || strcasestr(f[4], "permiso");
            snprintf(alarma_proy, sizeof alarma_proy, "%s", f[1]);
            snprintf(alarma_txt, sizeof alarma_txt, "%s", permiso ? "Claude necesita tu permiso" : "Claude espera tu respuesta");
            alarma_fuerte = permiso; alarma_on = 1; alarma_desde = now; actividad = now;
            if (bloqueado) { bloqueado = 0; ahorro(0); pantalla(1); gfx_backlight(brillos[bi]); }
          }
        } else if (l[0] == 'V' && nf >= 7) {
          char k[80]; snprintf(k, sizeof k, "v:%s:%ld", f[1], (long)(now - edad - atoi(f[4])) / 30);
          const char *prev = antes(k, f[2]);
          if (!primera_carga && !prev && !strcmp(f[2], "ERROR") && atoi(f[4]) < 600) {
            snprintf(alarma_proy, sizeof alarma_proy, "%s", f[1]); snprintf(alarma_txt, sizeof alarma_txt, "Falló un despliegue en Vercel");
            alarma_fuerte = 0; alarma_on = 1; alarma_desde = now; actividad = now;
            if (bloqueado) { bloqueado = 0; ahorro(0); pantalla(1); gfx_backlight(brillos[bi]); }
          }
        }
      }
      primera_carga = 0;
    }
    if (alarma_on && alarma_fuerte && now - alarma_desde > 180) alarma_on = 0;   // como maximo 3 minutos

    // ---------------- bloqueo automatico
    if (!bloqueado && !alarma_on && autos[ai] && now - actividad > autos[ai]) bloqueado = 1;
    static int estaba_bloqueado;
    if (bloqueado && !estaba_bloqueado) {
      gfx_clear(0, 0, 0); gfx_flip(); gfx_backlight(0); pantalla(0); ahorro(1);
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
        snprintf(l1, sizeof l1, "%.44s", sonido_diag); text(20, 420, F_SML, 255, 220, 190, l1);
        if (strlen(sonido_diag) > 44) { snprintf(l1, sizeof l1, "%.44s", sonido_diag + 44); text(20, 442, F_SML, 255, 220, 190, l1); }
        if (strlen(sonido_diag) > 88) { snprintf(l1, sizeof l1, "%.44s", sonido_diag + 88); text(20, 464, F_SML, 255, 220, 190, l1); }
      }
      Caja b = {60, H - 200, W - 120, 90};
      rect(b.x, b.y, b.w, b.h, 255, 255, 255);
      text(b.x + (b.w - text_w(F_BIG, "Silenciar")) / 2, b.y + 29, F_BIG, 120, 50, 0, "Silenciar");
      text((W - text_w(F_SML, "o presiona cualquier botón")) / 2, H - 90, F_SML, 255, 220, 190, "o presiona cualquier botón");
      gfx_flip(); esperar_entrada(100, touch_fd()); continue;
    }

    snprintf(hora, sizeof hora, "%02d:%02d", tm.tm_hour, tm.tm_min);
    text((W - text_w(F_HUGE, hora)) / 2 + ox, 6 + oy, F_HUGE, 255, 255, 255, hora);
    snprintf(fecha, sizeof fecha, "%s %d de %s", dias[tm.tm_wday], tm.tm_mday, meses[tm.tm_mon]);
    text((W - text_w(F_SML, fecha)) / 2 + ox, 102 + oy, F_SML, 160, 160, 160, fecha);

    // ---- Claude
    int y = 134 + oy;
    text(20 + ox, y, F_SML, 217, 119, 87, "CLAUDE CODE"); y += 26;
    int nclaude = 0; memcpy(copia, d, sizeof copia);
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
    y += 6;
    text(20 + ox, y, F_SML, 200, 200, 200, "VERCEL"); y += 26;
    int nv = 0; memcpy(copia, d, sizeof copia);
    for (char *l = strtok(copia, "\n"); l && nv < 4 && y < H - 150; l = strtok(0, "\n")) {
      if (l[0] != 'V') continue;
      char *f[7]; if (campos(l, f, 7) < 7) continue;
      nv++;
      const char *et = f[2]; int r = 130, g = 130, b = 130;
      if (!strcmp(f[2], "READY")) { et = "Listo"; r = 102; g = 187; b = 106; }
      else if (!strcmp(f[2], "BUILDING") || !strcmp(f[2], "INITIALIZING") || !strcmp(f[2], "QUEUED")) { et = "Construyendo"; r = 253; g = 216; b = 53; }
      else if (!strcmp(f[2], "ERROR")) { et = "Error"; r = 239; g = 83; b = 80; }
      else if (!strcmp(f[2], "CANCELED")) et = "Cancelado";
      for (int j = -6; j <= 6; j++) for (int i = -6; i <= 6; i++) if (i * i + j * j <= 36) px(30 + ox + i, y + 12 + j, r, g, b);
      snprintf(l1, sizeof l1, "%s", f[1]); recortar(l1, 28);
      text(46 + ox, y + 2, F_SML, 255, 255, 255, l1);
      hace(atoi(f[4]) + edad, h, sizeof h);
      snprintf(l2, sizeof l2, "%s%s", strcmp(f[3], "prod") ? "" : "prod · ", et); int xr = W - 24 + ox; text(xr - text_w(F_SML, l2), y + 2, F_SML, r, g, b, l2);
      snprintf(l1, sizeof l1, "%s · %s", h, f[5][0] ? f[5] : f[6]); recortar(l1, 42);
      text(46 + ox, y + 24, F_SML, 130, 130, 130, l1);
      y += 54;
    }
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
    boton(b_brillo, bi == 0 ? "Brillo 60" : bi == 1 ? "Brillo 25" : "Brillo 100", 0);
    boton(b_bloq, "Bloquear", 0);
    boton(b_auto, autos_t[ai], 0);
    boton(b_prueba, "Probar", 0);
    gfx_flip();
    esperar_entrada(100, touch_fd());
  }
  alarma_on = 0; ahorro(0); pantalla(1);
  return 0;
}
