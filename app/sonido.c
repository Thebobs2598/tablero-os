#include <pthread.h>
#define _GNU_SOURCE
// Sonido sin Android: ALSA directo por ioctl (como tinyalsa, en pequeño).
// 1) enciende la ruta al altavoz con los controles del mezclador (tiny_hw.xml de Samsung si existe,
//    si no, una lista de controles conocidos del codec sprd)
// 2) reproduce un pitido por /dev/pcmC0D0p
#include "sonido.h"
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>

#include <unistd.h>
#include <errno.h>
#include <poll.h>
#include <sound/asound.h>

char sonido_diag[700] = "sin probar";

static int abrir(const char *a, const char *b, int fl) { fl |= O_CLOEXEC; int fd = open(a, fl); if (fd < 0) fd = open(b, fl); return fd; }

// ---------------------------------------------------------------- mezclador
static int ctl_fd = -1, ctl_n;
static struct snd_ctl_elem_id *ctl_ids;

static int tarjeta = -1;
static char tarjetas[96];
static int ctl_open(void) {
  if (ctl_fd >= 0) return 0;
  int mejor = -1, mejor_n = -1; tarjetas[0] = 0;
  for (int c = 0; c < 8; c++) {
    char a[48], b[48]; snprintf(a, sizeof a, "/dev/snd/controlC%d", c); snprintf(b, sizeof b, "/dev/controlC%d", c);
    int fd = abrir(a, b, O_RDWR); if (fd < 0) continue;
    struct snd_ctl_elem_list l; memset(&l, 0, sizeof l);
    struct snd_ctl_card_info ci; memset(&ci, 0, sizeof ci);
    ioctl(fd, SNDRV_CTL_IOCTL_CARD_INFO, &ci);
    int n = ioctl(fd, SNDRV_CTL_IOCTL_ELEM_LIST, &l) == 0 ? (int)l.count : -1;
    char t[40]; snprintf(t, sizeof t, "%d:%.10s(%d) ", c, ci.id, n); strncat(tarjetas, t, sizeof tarjetas - strlen(tarjetas) - 1);
    if (n > mejor_n) { mejor_n = n; mejor = c; }
    close(fd);
  }
  if (mejor < 0) return -1;
  tarjeta = mejor;
  char a[48], b[48]; snprintf(a, sizeof a, "/dev/snd/controlC%d", mejor); snprintf(b, sizeof b, "/dev/controlC%d", mejor);
  ctl_fd = abrir(a, b, O_RDWR);
  struct snd_ctl_elem_list l; memset(&l, 0, sizeof l);
  if (ioctl(ctl_fd, SNDRV_CTL_IOCTL_ELEM_LIST, &l) < 0) return -1;
  ctl_n = l.count; ctl_ids = calloc(ctl_n ? ctl_n : 1, sizeof *ctl_ids);
  l.space = ctl_n; l.pids = ctl_ids;
  if (ctl_n && ioctl(ctl_fd, SNDRV_CTL_IOCTL_ELEM_LIST, &l) < 0) return -1;
  return 0;
}

// pone un control por nombre; val puede ser numero, "max", "on/off" o el texto de un enum
static int ctl_set(const char *name, const char *val) {
  for (int i = 0; i < ctl_n; i++) {
    if (strcmp((char *)ctl_ids[i].name, name)) continue;
    struct snd_ctl_elem_info info; memset(&info, 0, sizeof info); info.id = ctl_ids[i];
    if (ioctl(ctl_fd, SNDRV_CTL_IOCTL_ELEM_INFO, &info) < 0) return -1;
    struct snd_ctl_elem_value v; memset(&v, 0, sizeof v); v.id = ctl_ids[i];
    long n = 0;
    if (info.type == SNDRV_CTL_ELEM_TYPE_ENUMERATED) {
      char *end; n = strtol(val, &end, 10);
      if (*end) { // buscar por texto
        n = -1;
        for (unsigned k = 0; k < info.value.enumerated.items; k++) {
          struct snd_ctl_elem_info e = info; e.value.enumerated.item = k;
          if (ioctl(ctl_fd, SNDRV_CTL_IOCTL_ELEM_INFO, &e) == 0 && !strcasecmp(e.value.enumerated.name, val)) { n = k; break; }
        }
        if (n < 0) return -1;
      }
      for (unsigned c = 0; c < info.count && c < 128; c++) v.value.enumerated.item[c] = n;
    } else {
      if (!strcasecmp(val, "max")) n = info.type == SNDRV_CTL_ELEM_TYPE_INTEGER ? info.value.integer.max : 1;
      else if (!strcasecmp(val, "on") || !strcasecmp(val, "true")) n = 1;
      else if (!strcasecmp(val, "off") || !strcasecmp(val, "false")) n = 0;
      else n = atol(val);
      for (unsigned c = 0; c < info.count && c < 128; c++) v.value.integer.value[c] = n;
    }
    return ioctl(ctl_fd, SNDRV_CTL_IOCTL_ELEM_WRITE, &v);
  }
  return -2; // no existe
}

// aplica tiny_hw.xml de Samsung (formato TinyHAL de Spreadtrum):
//   1) el primer <path> global (volumenes)
//   2) los <private><func .../></private> (ej. "VBC Switch" = "arm": el audio lo maneja el procesador, no el modem)
//   3) el dispositivo "speaker", ruta "on"
static int aplicar_bloque(char *ini, char *fin, const char *etiqueta) {
  int ok = 0; char pat[16]; snprintf(pat, sizeof pat, "<%s ", etiqueta);
  for (char *p = ini; (p = strstr(p, pat)) && p < fin; p++) {
    char nombre[96] = "", valor[48] = "";
    char *z = strchr(p, '>'), *na = strstr(p, "name=\""), *va = strstr(p, "val=\"");
    if (na && na < z) sscanf(na + 6, "%95[^\"]", nombre);
    if (va && va < z) sscanf(va + 5, "%47[^\"]", valor);
    if (nombre[0] && valor[0] && ctl_set(nombre, valor) == 0) ok++;
  }
  return ok;
}
static int ruta_samsung(void) {
  FILE *f = fopen("/system/etc/tiny_hw.xml", "r"); if (!f) return -1;
  static char x[65536]; int n = fread(x, 1, sizeof x - 1, f); fclose(f); x[n > 0 ? n : 0] = 0;
  int ok = 0;
  char *primer_dev = strstr(x, "<device"); if (!primer_dev) primer_dev = x + n;
  char *p0 = strstr(x, "<path>"), *p1 = p0 ? strstr(p0, "</path>") : 0;
  if (p0 && p1 && p0 < primer_dev) ok += aplicar_bloque(p0, p1, "ctl");
  ok += aplicar_bloque(x, primer_dev, "func");
  char *dev = strstr(x, "<device name=\"speaker\"");
  if (dev) { char *on = strstr(dev, "name=\"on\""), *fin = on ? strstr(on, "</path>") : 0; if (on && fin) ok += aplicar_bloque(on, fin, "ctl"); }
  return ok;
}

static int ruta_conocida(void) {
  static const char *c[][2] = {
    // respaldo si no hay tiny_hw.xml (mismos valores que usa Android en este telefono)
    {"VBC Switch", "arm"}, {"Inter PA Config", "304"}, {"Speaker Mute", "0"},
    {"SPKL Mixer DACLSPKL Switch", "1"}, {"SPKL Mixer DACRSPKL Switch", "1"}, {"Speaker Function", "1"},
    {"SPKL Playback Volume", "12"}, {"DACL Playback Volume", "6"}, {"DACR Playback Volume", "6"},
  };
  int ok = 0;
  for (unsigned i = 0; i < sizeof c / sizeof c[0]; i++) if (ctl_set(c[i][0], c[i][1]) == 0) ok++;
  return ok;
}

// ---------------------------------------------------------------- PCM
static void mascara(struct snd_pcm_hw_params *p, int param, unsigned bit) {
  struct snd_mask *m = &p->masks[param - SNDRV_PCM_HW_PARAM_FIRST_MASK];
  memset(m, 0, sizeof *m); m->bits[bit >> 5] |= 1u << (bit & 31);
}
static void intervalo(struct snd_pcm_hw_params *p, int param, unsigned v) {
  struct snd_interval *i = &p->intervals[param - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
  i->min = i->max = v; i->integer = 1;
}
static void intervalo_libre(struct snd_pcm_hw_params *p) {
  memset(p, 0, sizeof *p);
  for (int n = SNDRV_PCM_HW_PARAM_FIRST_MASK; n <= SNDRV_PCM_HW_PARAM_LAST_MASK; n++) memset(&p->masks[n - SNDRV_PCM_HW_PARAM_FIRST_MASK], 0xff, sizeof(struct snd_mask));
  for (int n = SNDRV_PCM_HW_PARAM_FIRST_INTERVAL; n <= SNDRV_PCM_HW_PARAM_LAST_INTERVAL; n++) { p->intervals[n - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL].min = 0; p->intervals[n - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL].max = ~0u; }
  p->rmask = ~0u; p->cmask = 0; p->info = ~0u;
}

static int pcm_fd = -1, tasa = 44100, canales = 2;
static char pcm_nombre[48], pcm_periodo[24]; static int sw_ok, arranques;
static int pcm_probar(const char *a, const char *b, int rate, int ch) {
  int fd = abrir(a, b, O_RDWR | O_NONBLOCK); if (fd < 0) return errno == ENOENT ? -1 : -(1000 + errno);
  struct snd_pcm_hw_params hw; intervalo_libre(&hw);
  mascara(&hw, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
  mascara(&hw, SNDRV_PCM_HW_PARAM_FORMAT, SNDRV_PCM_FORMAT_S16_LE);
  mascara(&hw, SNDRV_PCM_HW_PARAM_SUBFORMAT, SNDRV_PCM_SUBFORMAT_STD);
  intervalo(&hw, SNDRV_PCM_HW_PARAM_CHANNELS, ch);
  intervalo(&hw, SNDRV_PCM_HW_PARAM_SAMPLE_BITS, 16);
  intervalo(&hw, SNDRV_PCM_HW_PARAM_FRAME_BITS, 16 * ch);
  intervalo(&hw, SNDRV_PCM_HW_PARAM_RATE, rate);
  // primero la configuracion exacta del Android de Samsung (pcm_config_mm: 960 cuadros x 4, en multiplos de 160);
  // si no la acepta, dejar que el kernel elija
  struct snd_pcm_hw_params copia = hw;
  intervalo(&hw, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, 960); intervalo(&hw, SNDRV_PCM_HW_PARAM_PERIODS, 4);
  if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hw) < 0) {
    int e1 = errno; hw = copia;
    if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hw) < 0) { close(fd); return -(3000 + e1); }
  }
  unsigned want = hw.intervals[SNDRV_PCM_HW_PARAM_PERIOD_SIZE - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL].min;
  unsigned np = hw.intervals[SNDRV_PCM_HW_PARAM_PERIODS - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL].min;
  if (!want) want = 1024; if (!np) np = 4;
  snprintf(pcm_periodo, sizeof pcm_periodo, " %ux%u", want, np);
  struct snd_pcm_sw_params sw; memset(&sw, 0, sizeof sw);
  sw.tstamp_mode = SNDRV_PCM_TSTAMP_NONE; sw.period_step = 1; sw.avail_min = want / 2;
  sw.start_threshold = want; sw.stop_threshold = want * np; sw.boundary = want * np;
  while (sw.boundary * 2 <= 0x7fffffffu - want * np) sw.boundary *= 2;
  sw.start_threshold = want / 2;   // como Android: arrancar con medio periodo
  sw_ok = ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sw) == 0 ? 1 : -errno;
  if (ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) < 0) { int e = errno; close(fd); return -(4000 + e); }
  pcm_fd = fd; tasa = rate; canales = ch;
  arranques = 0;   // cada apertura arranca como la primera vez (START explicito)
  return 0;
}
static char pcm_intentos[96];
static int pcm_open(void) {
  if (pcm_fd >= 0) return 0;
  int ultimo = -1; pcm_intentos[0] = 0;
  static const int rates[] = {44100, 48000}, chs[] = {2, 1};
  int card = tarjeta >= 0 ? tarjeta : 0;   // solo la tarjeta del codec: las otras son del modem y no suenan
  for (int dev = 0; dev < 4; dev++) {
    int primero = 0;
    for (int r = 0; r < 2; r++) for (int k = 0; k < 2; k++) {
      char a[48], b[48]; snprintf(a, sizeof a, "/dev/snd/pcmC%dD%dp", card, dev); snprintf(b, sizeof b, "/dev/pcmC%dD%dp", card, dev);
      int e = pcm_probar(a, b, rates[r], chs[k]);
      if (e == 0) { snprintf(pcm_nombre, sizeof pcm_nombre, "C%dD%d %dHz %dch%s", card, dev, rates[r], chs[k], pcm_periodo); return 0; }
      if (e == -1) break;            // ese dispositivo no existe
      if (!primero) { primero = e; char t[20]; snprintf(t, sizeof t, "D%d:%d ", dev, -e); strncat(pcm_intentos, t, sizeof pcm_intentos - strlen(pcm_intentos) - 1); }
      ultimo = e;
    }
  }
  return ultimo;
}

// lee los mensajes nuevos del kernel sobre sonido (explican por que el chip rechaza algo)
static int kmsg_fd = -1;
static void kmsg_marcar(void) { kmsg_fd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK); if (kmsg_fd >= 0) lseek(kmsg_fd, 0, SEEK_END); }
static void kmsg_resumen(char *out, int n) {
  out[0] = 0; if (kmsg_fd < 0) return;
  char rec[1024], ultimo[160] = "", penultimo[160] = "";
  int k;
  while ((k = read(kmsg_fd, rec, sizeof rec - 1)) > 0) {
    rec[k] = 0; char *m = strchr(rec, ';'); m = m ? m + 1 : rec;
    char *z = strchr(m, '\n'); if (z) *z = 0;
    if (strcasestr(m, "vbc") || strcasestr(m, "pcm") || strcasestr(m, "asoc") || strcasestr(m, "codec") || strcasestr(m, "audio") || strcasestr(m, "dai") || strcasestr(m, "dma"))
      { snprintf(penultimo, sizeof penultimo, "%s", ultimo); snprintf(ultimo, sizeof ultimo, "%s", m); }
  }
  close(kmsg_fd); kmsg_fd = -1;
  if (penultimo[0]) snprintf(out, n, " | kernel: %.120s / %.120s", penultimo, ultimo);
  else if (ultimo[0]) snprintf(out, n, " | kernel: %.150s", ultimo);
  else snprintf(out, n, " | kernel: (sin mensajes)");
}

static int preparado = -1, sesiones;
static pthread_mutex_t mx_snd = PTHREAD_MUTEX_INITIALIZER;
static int preparar_(void);
int sonido_preparar(void) { pthread_mutex_lock(&mx_snd); int r = preparar_(); pthread_mutex_unlock(&mx_snd); return r; }
static int preparar_(void) {
  if (preparado >= 0 && pcm_fd >= 0) return preparado;
  sesiones++;
  int c = ctl_open();
  int rs = c == 0 ? ruta_samsung() : -1, rc = c == 0 && rs <= 0 ? ruta_conocida() : 0;
  kmsg_marcar();
  int p = pcm_open();
  char kern[200]; kmsg_resumen(kern, sizeof kern);
  snprintf(sonido_diag, sizeof sonido_diag, "tarjetas %s| usa %d: %d controles, xml %d, lista %d | pcm %s%s",
           tarjetas, tarjeta, ctl_n, rs, rc, p == 0 ? "ok " : p == -1 ? "no existe" : "fallo ", p == 0 ? pcm_nombre : pcm_intentos);
  if (p != 0) strncat(sonido_diag, kern, sizeof sonido_diag - strlen(sonido_diag) - 1);
  else kmsg_marcar();   // seguir escuchando al kernel mientras suena el primer pitido
  preparado = p == 0 ? 0 : -1;
  return preparado;
}

// escribe n cuadros; si el dispositivo no avanza en 1 s, se rinde (no bloquea la alarma)
static int escribir_pcm(short *d, int n) {
  int hechos = 0, intentos = 0;
  while (hechos < n) {
    struct snd_xferi x = {0, d + hechos * canales, n - hechos};
    if (ioctl(pcm_fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x) == 0) { hechos += x.result; intentos = 0;
      if (!arranques && ioctl(pcm_fd, SNDRV_PCM_IOCTL_START) == 0) arranques++;
      continue; }
    if (errno == EAGAIN) { if (ioctl(pcm_fd, SNDRV_PCM_IOCTL_START) == 0) arranques++;   // si no arranco solo, arrancarlo
      struct pollfd p = {pcm_fd, POLLOUT, 0}; if (poll(&p, 1, 100) == 0 && ++intentos > 10) return -1; continue; }
    if (errno == EPIPE || errno == EBADFD) { if (++intentos > 20) return -1; ioctl(pcm_fd, SNDRV_PCM_IOCTL_PREPARE); continue; }   // vacio o detenido: reanudar
    return -1;
  }
  return 0;
}

static int escrito_ok, escrito_err;
// pitido de ms milisegundos a hz
int sonido_pitido(int hz, int ms) {
  if (pcm_fd < 0) return -1;
  static short buf[1024 * 2]; static double fase;
  int total = tasa * ms / 1000;
  while (total > 0) {
    int n = total > 1024 ? 1024 : total;
    for (int i = 0; i < n; i++) { short s = (short)(sin(fase) * 22000); if (canales == 2) { buf[2 * i] = buf[2 * i + 1] = s; } else buf[i] = s; fase += 2 * M_PI * hz / tasa; if (fase > 2 * M_PI) fase -= 2 * M_PI; }
    if (escribir_pcm(buf, n) < 0) { escrito_err++; return -1; }
    escrito_ok += n;
    total -= n;
  }
  return 0;
}
void sonido_silencio(int ms) { // rellena con silencio para que la alarma suene "bip ... bip"
  if (pcm_fd < 0) { usleep(ms * 1000); return; }
  static short z[1024 * 2]; int total = tasa * ms / 1000;
  while (total > 0) { int n = total > 1024 ? 1024 : total; if (escribir_pcm(z, n) < 0) { usleep(ms * 1000); return; } total -= n; }
}
void sonido_estado(char *out, int n) {
  int st = -1; struct snd_pcm_status ps; memset(&ps, 0, sizeof ps);
  if (pcm_fd >= 0 && ioctl(pcm_fd, SNDRV_PCM_IOCTL_STATUS, &ps) == 0) st = ps.state;
  snprintf(out, n, "sesion %d, escritos %d, err %d, start %d, estado %d", sesiones, escrito_ok, escrito_err, arranques, st);
}
// se llama despues del primer pitido: agrega lo que dijo el kernel al diagnostico
void sonido_kernel(void) {
  static int hecho; if (hecho || kmsg_fd < 0) return; hecho = 1;
  char k[320]; kmsg_resumen(k, sizeof k); strncat(sonido_diag, k, sizeof sonido_diag - strlen(sonido_diag) - 1);
}
// volumen del altavoz 1..10 sobre el rango real del control del codec
int sonido_volumen(int nivel) {
  if (ctl_open() < 0) return -1;
  int ok = 0;
  const char *nombres[] = {"SPKL Playback Volume", "SPKR Playback Volume"};
  for (int k = 0; k < 2; k++) for (int i = 0; i < ctl_n; i++) {
    if (strcmp((char *)ctl_ids[i].name, nombres[k])) continue;
    struct snd_ctl_elem_info info; memset(&info, 0, sizeof info); info.id = ctl_ids[i];
    if (ioctl(ctl_fd, SNDRV_CTL_IOCTL_ELEM_INFO, &info) < 0 || info.type != SNDRV_CTL_ELEM_TYPE_INTEGER) break;
    long mn = info.value.integer.min, mx = info.value.integer.max, v = mn + (mx - mn) * nivel / 10;
    char t[24]; snprintf(t, sizeof t, "%ld", v); if (ctl_set(nombres[k], t) == 0) ok++;
    break;
  }
  return ok;
}
// detiene el audio limpiamente (el driver queda listo para la siguiente vez)
void sonido_parar(void) { if (pcm_fd >= 0) ioctl(pcm_fd, SNDRV_PCM_IOCTL_DROP); }
// cerrar del todo antes de salir o de reemplazar la app (si se cierra sonando, el chip puede quedar trabado)
// Se usa al final de CADA alarma o pitido de prueba: la siguiente vez se vuelve a aplicar la ruta del altavoz y a
// abrir el PCM desde cero, igual que en el primer uso despues de arrancar (que es el que siempre sonaba).
void sonido_cerrar(void) {
  pthread_mutex_lock(&mx_snd);
  if (pcm_fd >= 0) { sonido_silencio(60); usleep(120000); ioctl(pcm_fd, SNDRV_PCM_IOCTL_DROP); usleep(50000); close(pcm_fd); pcm_fd = -1; }
  preparado = -1;
  pthread_mutex_unlock(&mx_snd);
}
void sonido_formato(int *t, int *c, int *s) { *t = tasa; *c = canales; *s = sesiones; }
int sonido_musica(const short *d, int n) {
  for (int intento = 0; intento < 2; intento++) {
    if (pcm_fd < 0 && sonido_preparar() != 0) return -1;
    if (escribir_pcm((short *)d, n) == 0) return 0;
    sonido_cerrar();   // algo lo dejo mal (o lo cerro la alarma): reabrir una vez
  }
  return -1;
}

// ---------------------------------------------------------------- microfono (captura)
// Ruta "builtin-mic" de tiny_hw.xml (microfono principal -> ADC) y el PCM de captura de la misma tarjeta.
static int cap_fd = -1, cap_tasa = 16000, cap_can = 1; static double cap_pos; static short cap_ant;
static void ruta_mic(int on) {
  FILE *f = fopen("/system/etc/tiny_hw.xml", "r"); int ok = 0;
  if (f) {
    static char x[65536]; int n = fread(x, 1, sizeof x - 1, f); fclose(f); x[n > 0 ? n : 0] = 0;
    char *dev = strstr(x, "<device name=\"builtin-mic\"");
    if (dev) { char *p = strstr(dev, on ? "name=\"on\"" : "name=\"off\""), *fin = p ? strstr(p, "</path>") : 0; if (p && fin) ok = aplicar_bloque(p, fin, "ctl"); }
  }
  if (!ok) {   // mismos valores que trae el archivo de Samsung
    ctl_set("ADCL Mixer MainMICADCL Switch", on ? "1" : "0"); ctl_set("ADCR Mixer MainMICADCR Switch", on ? "1" : "0"); ctl_set("Mic Function", on ? "1" : "0");
  }
}
static int cap_probar(const char *a, const char *b, int rate, int ch) {
  int fd = abrir(a, b, O_RDONLY | O_NONBLOCK); if (fd < 0) return errno == ENOENT ? -1 : -(1000 + errno);
  struct snd_pcm_hw_params hw; intervalo_libre(&hw);
  mascara(&hw, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
  mascara(&hw, SNDRV_PCM_HW_PARAM_FORMAT, SNDRV_PCM_FORMAT_S16_LE);
  mascara(&hw, SNDRV_PCM_HW_PARAM_SUBFORMAT, SNDRV_PCM_SUBFORMAT_STD);
  intervalo(&hw, SNDRV_PCM_HW_PARAM_CHANNELS, ch); intervalo(&hw, SNDRV_PCM_HW_PARAM_SAMPLE_BITS, 16);
  intervalo(&hw, SNDRV_PCM_HW_PARAM_FRAME_BITS, 16 * ch); intervalo(&hw, SNDRV_PCM_HW_PARAM_RATE, rate);
  struct snd_pcm_hw_params copia = hw;
  intervalo(&hw, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, rate / 50 / 160 * 160 ? rate / 50 / 160 * 160 : 160); intervalo(&hw, SNDRV_PCM_HW_PARAM_PERIODS, 8);
  if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hw) < 0) { int e1 = errno; hw = copia; if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hw) < 0) { close(fd); return -(3000 + e1); } }
  if (ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) < 0 || ioctl(fd, SNDRV_PCM_IOCTL_START) < 0) { int e = errno; close(fd); return -(4000 + e); }
  cap_fd = fd; cap_tasa = rate; cap_can = ch; cap_pos = 0; cap_ant = 0;
  return 0;
}
int sonido_grabar_iniciar(void) {
  pthread_mutex_lock(&mx_snd);
  if (cap_fd >= 0) { pthread_mutex_unlock(&mx_snd); return 0; }
  int c = ctl_open(); if (c == 0) { ruta_samsung(); ruta_mic(1); }
  static const int rates[] = {16000, 8000, 48000, 44100}, chs[] = {1, 2};
  int card = tarjeta >= 0 ? tarjeta : 0, e = -1; char intentos[96] = "";
  for (int dev = 0; dev < 4 && cap_fd < 0; dev++)
    for (int r = 0; r < 4 && cap_fd < 0; r++) for (int k = 0; k < 2 && cap_fd < 0; k++) {
      char a[48], b[48]; snprintf(a, sizeof a, "/dev/snd/pcmC%dD%dc", card, dev); snprintf(b, sizeof b, "/dev/pcmC%dD%dc", card, dev);
      e = cap_probar(a, b, rates[r], chs[k]);
      if (e == -1) { r = 4; break; }
      if (e && r == 0 && k == 0) { char t[20]; snprintf(t, sizeof t, "D%d:%d ", dev, -e); strncat(intentos, t, sizeof intentos - strlen(intentos) - 1); }
    }
  if (cap_fd >= 0) snprintf(sonido_diag, sizeof sonido_diag, "micrófono ok: %d Hz %d canal(es)", cap_tasa, cap_can);
  else snprintf(sonido_diag, sizeof sonido_diag, "micrófono: no abre (%s, controles %d)", intentos[0] ? intentos : "sin dispositivo de captura", ctl_n);
  pthread_mutex_unlock(&mx_snd);
  return cap_fd >= 0 ? 0 : -1;
}
int sonido_grabar_leer(short *d, int max, int *nivel) {
  if (cap_fd < 0) return -1;
  struct pollfd p = {cap_fd, POLLIN, 0}; poll(&p, 1, 100);
  static short b[4096 * 2]; struct snd_xferi x = {0, b, 4096};
  int r = ioctl(cap_fd, SNDRV_PCM_IOCTL_READI_FRAMES, &x);
  if (r < 0) {
    if (errno == EPIPE) { ioctl(cap_fd, SNDRV_PCM_IOCTL_PREPARE); ioctl(cap_fd, SNDRV_PCM_IOCTL_START); }   // se lleno: seguir
    if (errno == EAGAIN || errno == EPIPE) { *nivel = 0; return 0; }
    return -1;
  }
  // a 16 kHz mono (interpolacion lineal) y nivel de la voz
  int n = 0, pico = 0; double paso = (double)cap_tasa / 16000;
  while (cap_pos < x.result && n < max) {
    int i = (int)cap_pos; double fr = cap_pos - i;
    short s1 = cap_can == 2 ? (short)((b[2 * i] + b[2 * i + 1]) / 2) : b[i];
    short s0 = i == 0 ? cap_ant : cap_can == 2 ? (short)((b[2 * i - 2] + b[2 * i - 1]) / 2) : b[i - 1];
    short s = (short)(s0 + (s1 - s0) * fr); d[n++] = s; if (abs(s) > pico) pico = abs(s);
    cap_pos += paso;
  }
  cap_pos -= x.result; if (x.result) cap_ant = cap_can == 2 ? (short)((b[2 * x.result - 2] + b[2 * x.result - 1]) / 2) : b[x.result - 1];
  *nivel = pico * 100 / 32768 * 3; if (*nivel > 100) *nivel = 100;
  return n;
}
void sonido_grabar_parar(void) {
  pthread_mutex_lock(&mx_snd);
  if (cap_fd >= 0) { ioctl(cap_fd, SNDRV_PCM_IOCTL_DROP); close(cap_fd); cap_fd = -1; }
  if (ctl_open() == 0) ruta_mic(0);
  pthread_mutex_unlock(&mx_snd);
}
