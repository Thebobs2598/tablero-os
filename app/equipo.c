// Partes fisicas del telefono: vibrador, bateria, botones, pantalla y ahorro de energia.
#include "equipo.h"
#include <dirent.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static int leer(const char *p, char *b, int n) {
  int fd = open(p, O_RDONLY); if (fd < 0) return -1;
  int k = read(fd, b, n - 1); close(fd); if (k < 0) k = 0; b[k] = 0;
  while (k > 0 && (b[k - 1] == '\n' || b[k - 1] == ' ')) b[--k] = 0;
  return k;
}
static int escribir(const char *p, const char *s) { int fd = open(p, O_WRONLY); if (fd < 0) return -1; int r = write(fd, s, strlen(s)); close(fd); return r; }

void vibrar(int ms) {
  char v[16]; snprintf(v, sizeof v, "%d", ms);
  if (escribir("/sys/class/timed_output/vibrator/enable", v) < 0) {
    escribir("/sys/class/leds/vibrator/duration", v); escribir("/sys/class/leds/vibrator/activate", "1");
  }
}

int bateria(int *cargando) {
  char b[32]; int pct = -1; *cargando = 0;
  if (leer("/sys/class/power_supply/battery/capacity", b, sizeof b) > 0) pct = atoi(b);
  if (leer("/sys/class/power_supply/battery/status", b, sizeof b) > 0) *cargando = !strcmp(b, "Charging") || !strcmp(b, "Full");
  return pct;
}

// ---------------------------------------------------------------- botones fisicos (encendido, volumen, home, tactiles)
static int kfd[12], nk;
void botones_abrir(void) {
  for (int i = 0; i < 16 && nk < 12; i++) {
    char p[64], n[64]; snprintf(p, sizeof p, "/sys/class/input/input%d/name", i);
    if (leer(p, n, sizeof n) <= 0) continue;
    if (!strstr(n, "keypad") && !strstr(n, "touchkey") && !strstr(n, "gpio") && !strstr(n, "key")) continue;
    char dp[64]; snprintf(dp, sizeof dp, "/sys/class/input/input%d", i);
    DIR *d = opendir(dp); struct dirent *e;
    while (d && (e = readdir(d))) if (!strncmp(e->d_name, "event", 5)) {
      snprintf(p, sizeof p, "/dev/input/%s", e->d_name);
      int fd = open(p, O_RDONLY | O_NONBLOCK); if (fd >= 0) kfd[nk++] = fd;
    }
    if (d) closedir(d);
  }
}
int boton_leer(void) {
  struct input_event ev; int code = 0;
  for (int i = 0; i < nk; i++) while (read(kfd[i], &ev, sizeof ev) == sizeof ev) if (ev.type == EV_KEY && ev.value == 1) code = ev.code;
  return code;
}
void esperar_entrada(int ms, int extra_fd) {
  struct pollfd p[14]; int n = 0;
  for (int i = 0; i < nk; i++) { p[n].fd = kfd[i]; p[n++].events = POLLIN; }
  if (extra_fd >= 0) { p[n].fd = extra_fd; p[n++].events = POLLIN; }
  poll(p, n, ms);
}

// ---------------------------------------------------------------- pantalla y CPU
static char gov_antes[32];
void pantalla(int encendida) {
  int fd = open("/dev/graphics/fb0", O_RDWR); if (fd < 0) fd = open("/dev/fb0", O_RDWR);
  if (fd >= 0) { ioctl(fd, FBIOBLANK, encendida ? FB_BLANK_UNBLANK : FB_BLANK_POWERDOWN); close(fd); }
}
void ahorro(int activo) {
  char p[96];
  if (activo) {
    if (!gov_antes[0]) leer("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor", gov_antes, sizeof gov_antes);
    escribir("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor", "powersave");
    for (int c = 1; c < 4; c++) { snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/online", c); escribir(p, "0"); }
  } else {
    for (int c = 1; c < 4; c++) { snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/online", c); escribir(p, "1"); }
    if (gov_antes[0]) escribir("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor", gov_antes);
  }
}
