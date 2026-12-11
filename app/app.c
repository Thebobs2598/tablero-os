// Tablero OS - APP del tablero. La base la descarga de release/ y la ejecuta.
// Version 1: reloj, estado del WiFi y de las actualizaciones. Vercel y Claude llegan en la siguiente.
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "../common/gfx.h"

#define APP_VERSION "1"

static volatile int salir;
static void on_term(int s) { (void)s; salir = 1; }

static void leer_estado(const char *clave, char *out, int n) {
  out[0] = 0; FILE *f = fopen("/tmp/estado.txt", "r"); if (!f) return;
  char l[256]; int k = strlen(clave);
  while (fgets(l, sizeof l, f)) if (!strncmp(l, clave, k) && l[k] == '=') {
    snprintf(out, n, "%s", l + k + 1); char *z = strchr(out, '\n'); if (z) *z = 0; break;
  }
  fclose(f);
}

static void tarjeta(int x, int y, int w, int h, const char *titulo, const char *l1, const char *l2, int r, int g, int b) {
  rect(x, y, w, h, 18, 18, 22);
  rect(x, y, 6, h, r, g, b);
  text(x + 18, y + 10, F_BIG, 255, 255, 255, titulo);
  if (l1) text(x + 18, y + 50, F_SML, 200, 200, 200, l1);
  if (l2) text(x + 18, y + 74, F_SML, 140, 140, 140, l2);
}

int main(void) {
  signal(SIGTERM, on_term);
  setenv("TZ", "UTC+5", 1); tzset(); // Ecuador continental, sin horario de verano
  if (gfx_open() < 0) return 1;
  touch_open();
  static const char *dias[] = {"domingo", "lunes", "martes", "miércoles", "jueves", "viernes", "sábado"};
  static const char *meses[] = {"enero", "febrero", "marzo", "abril", "mayo", "junio", "julio", "agosto", "septiembre", "octubre", "noviembre", "diciembre"};
  int brillos[] = {60, 25, 100}, bi = 0;
  gfx_backlight(brillos[bi]);
  while (!salir) {
    int tx, ty, down;
    if (touch_poll(&tx, &ty, &down)) { bi = (bi + 1) % 3; gfx_backlight(brillos[bi]); }

    time_t now = time(0); struct tm tm; localtime_r(&now, &tm);
    // mover todo unos pixeles cada minuto para cuidar la pantalla AMOLED
    int ox = (tm.tm_min % 5) * 2 - 4, oy = ((tm.tm_min / 5) % 5) * 2 - 4;

    char wifi[64], ip[32], upd[96], base[32], hora[16], fecha[64], l1[96], l2[96];
    leer_estado("wifi", wifi, sizeof wifi); leer_estado("ip", ip, sizeof ip);
    leer_estado("actualizacion", upd, sizeof upd); leer_estado("base", base, sizeof base);

    gfx_clear(0, 0, 0);
    snprintf(hora, sizeof hora, "%02d:%02d", tm.tm_hour, tm.tm_min);
    text((W - text_w(F_HUGE, hora)) / 2 + ox, 40 + oy, F_HUGE, 255, 255, 255, hora);
    snprintf(fecha, sizeof fecha, "%s %d de %s", dias[tm.tm_wday], tm.tm_mday, meses[tm.tm_mon]);
    text((W - text_w(F_SML, fecha)) / 2 + ox, 146 + oy, F_SML, 170, 170, 170, fecha);

    int y = 200 + oy, cw = W - 40 + 0;
    snprintf(l1, sizeof l1, "%s", !strcmp(wifi, "conectado") ? "Conectado a internet" : wifi);
    snprintf(l2, sizeof l2, "IP %s", ip);
    int ok = !strcmp(wifi, "conectado");
    tarjeta(20 + ox, y, cw, 104, "WiFi", l1, l2, ok ? 46 : 249, ok ? 160 : 168, ok ? 67 : 37); y += 120;
    tarjeta(20 + ox, y, cw, 104, "Vercel", "Próximamente: tus despliegues", "esperando servidor de estado", 90, 90, 90); y += 120;
    tarjeta(20 + ox, y, cw, 104, "Claude", "Próximamente: tus tareas", "esperando servidor de estado", 90, 90, 90); y += 120;

    snprintf(l1, sizeof l1, "app v%s · %s · %s", APP_VERSION, base, upd);
    text(20 + ox, H - 40 + oy, F_SML, 110, 110, 110, l1);
    gfx_flip();
    for (int i = 0; i < 10 && !salir; i++) { usleep(100000); if (touch_poll(&tx, &ty, &down)) { bi = (bi + 1) % 3; gfx_backlight(brillos[bi]); } }
  }
  return 0;
}
