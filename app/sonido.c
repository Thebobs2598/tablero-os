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
#include <sound/asound.h>

char sonido_diag[160] = "sin probar";

static int abrir(const char *a, const char *b, int fl) { int fd = open(a, fl); if (fd < 0) fd = open(b, fl); return fd; }

// ---------------------------------------------------------------- mezclador
static int ctl_fd = -1, ctl_n;
static struct snd_ctl_elem_id *ctl_ids;

static int ctl_open(void) {
  if (ctl_fd >= 0) return 0;
  ctl_fd = abrir("/dev/snd/controlC0", "/dev/controlC0", O_RDWR);
  if (ctl_fd < 0) return -1;
  struct snd_ctl_elem_list l; memset(&l, 0, sizeof l);
  if (ioctl(ctl_fd, SNDRV_CTL_IOCTL_ELEM_LIST, &l) < 0) return -1;
  ctl_n = l.count; ctl_ids = calloc(ctl_n, sizeof *ctl_ids);
  l.space = ctl_n; l.pids = ctl_ids;
  if (ioctl(ctl_fd, SNDRV_CTL_IOCTL_ELEM_LIST, &l) < 0) return -1;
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

// aplica los <ctl name=".." val=".."/> del bloque del altavoz en /system/etc/tiny_hw.xml
static int ruta_samsung(void) {
  FILE *f = fopen("/system/etc/tiny_hw.xml", "r"); if (!f) return -1;
  static char x[65536]; int n = fread(x, 1, sizeof x - 1, f); fclose(f); x[n > 0 ? n : 0] = 0;
  int ok = 0;
  // controles de inicio (fuera de <device>) y los del dispositivo "speaker", ruta "on"
  char *dev = strstr(x, "name=\"speaker\""); if (!dev) dev = strstr(x, "name=\"Speaker\"");
  char *ini = x, *fin = dev ? dev : x + n;
  for (int pasada = 0; pasada < 2; pasada++) {
    if (pasada == 1) {
      if (!dev) break;
      ini = strstr(dev, "name=\"on\""); if (!ini) break;
      fin = strstr(ini, "</path>"); if (!fin) break;
    }
    for (char *p = ini; (p = strstr(p, "<ctl ")) && p < fin; p++) {
      char nombre[96] = "", valor[48] = "";
      char *a = strstr(p, "name=\""), *b = strstr(p, "val=\""), *z = strchr(p, '>');
      if (a && a < z) sscanf(a + 6, "%95[^\"]", nombre);
      if (b && b < z) sscanf(b + 5, "%47[^\"]", valor);
      if (nombre[0] && valor[0] && ctl_set(nombre, valor) == 0) ok++;
    }
  }
  return ok;
}

static int ruta_conocida(void) {
  static const char *c[][2] = {
    {"Speaker Function", "1"}, {"Speaker Mute", "0"}, {"SPKL Mute", "0"}, {"SPKR Mute", "0"},
    {"DACLSPKL Switch", "1"}, {"DACRSPKL Switch", "1"}, {"Spk PA Switch", "1"}, {"VBC Switch", "1"},
    {"DACL Playback Volume", "max"}, {"DACR Playback Volume", "max"}, {"SPKL Playback Volume", "max"}, {"SPKR Playback Volume", "max"},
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

static int pcm_fd = -1;
#define TASA 44100
static int pcm_open(void) {
  if (pcm_fd >= 0) return 0;
  pcm_fd = abrir("/dev/snd/pcmC0D0p", "/dev/pcmC0D0p", O_RDWR);
  if (pcm_fd < 0) return -1;
  struct snd_pcm_hw_params hw; intervalo_libre(&hw);
  mascara(&hw, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
  mascara(&hw, SNDRV_PCM_HW_PARAM_FORMAT, SNDRV_PCM_FORMAT_S16_LE);
  mascara(&hw, SNDRV_PCM_HW_PARAM_SUBFORMAT, SNDRV_PCM_SUBFORMAT_STD);
  intervalo(&hw, SNDRV_PCM_HW_PARAM_CHANNELS, 2);
  intervalo(&hw, SNDRV_PCM_HW_PARAM_SAMPLE_BITS, 16);
  intervalo(&hw, SNDRV_PCM_HW_PARAM_FRAME_BITS, 32);
  intervalo(&hw, SNDRV_PCM_HW_PARAM_RATE, TASA);
  intervalo(&hw, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, 1024);
  intervalo(&hw, SNDRV_PCM_HW_PARAM_PERIODS, 4);
  if (ioctl(pcm_fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hw) < 0) { close(pcm_fd); pcm_fd = -1; return -2; }
  struct snd_pcm_sw_params sw; memset(&sw, 0, sizeof sw);
  sw.tstamp_mode = SNDRV_PCM_TSTAMP_NONE; sw.period_step = 1; sw.avail_min = 1024;
  sw.start_threshold = 1024; sw.stop_threshold = 4096; sw.boundary = 4096;
  while (sw.boundary * 2 <= 0x7fffffffu - 4096) sw.boundary *= 2;
  ioctl(pcm_fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sw);
  if (ioctl(pcm_fd, SNDRV_PCM_IOCTL_PREPARE) < 0) { close(pcm_fd); pcm_fd = -1; return -3; }
  return 0;
}

static int preparado = -1;
int sonido_preparar(void) {
  if (preparado >= 0) return preparado;
  int c = ctl_open();
  int rs = c == 0 ? ruta_samsung() : -1, rc = c == 0 ? ruta_conocida() : -1;
  int p = pcm_open();
  snprintf(sonido_diag, sizeof sonido_diag, "mezclador %s (%d controles, xml %d, lista %d) pcm %s",
           c == 0 ? "ok" : "no", ctl_n, rs, rc, p == 0 ? "ok" : p == -1 ? "no existe" : p == -2 ? "params" : "prepare");
  preparado = p == 0 ? 0 : -1;
  return preparado;
}

// pitido de ms milisegundos a hz
int sonido_pitido(int hz, int ms) {
  if (pcm_fd < 0) return -1;
  static short buf[1024 * 2]; static double fase;
  int total = TASA * ms / 1000;
  while (total > 0) {
    int n = total > 1024 ? 1024 : total;
    for (int i = 0; i < n; i++) { short s = (short)(sin(fase) * 22000); buf[2 * i] = buf[2 * i + 1] = s; fase += 2 * M_PI * hz / TASA; if (fase > 2 * M_PI) fase -= 2 * M_PI; }
    struct snd_xferi x = {0, buf, n};
    if (ioctl(pcm_fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x) < 0) { ioctl(pcm_fd, SNDRV_PCM_IOCTL_PREPARE); return -1; }
    total -= n;
  }
  return 0;
}
void sonido_silencio(int ms) { // rellena con silencio para que la alarma suene "bip ... bip"
  if (pcm_fd < 0) { usleep(ms * 1000); return; }
  static short z[1024 * 2]; int total = TASA * ms / 1000;
  while (total > 0) { int n = total > 1024 ? 1024 : total; struct snd_xferi x = {0, z, n}; if (ioctl(pcm_fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x) < 0) { ioctl(pcm_fd, SNDRV_PCM_IOCTL_PREPARE); usleep(ms * 1000); return; } total -= n; }
}
