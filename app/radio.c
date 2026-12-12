// Radio por internet para el TOS: transmisiones MP3 por HTTP/HTTPS (Icecast/SHOUTcast).
//  - hilo de red: baja la transmision, separa el titulo de la cancion (metadatos ICY) y llena un buffer de ~10 s
//  - hilo de audio: espera 2 s de colchon, decodifica con minimp3, convierte a la tasa del PCM y escribe
#define _GNU_SOURCE
#include "radio.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include "../common/net.h"
#include "sonido.h"
#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3
#include "../third_party/minimp3.h"

volatile int radio_callar;
static volatile int gen, activa, vol = 6;
static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static char r_nombre[64], r_url[512], r_estado[80], r_titulo[128];

#define ANILLO (256 * 1024)
static unsigned char anillo[ANILLO]; static int a_ini, a_n, a_kbps = 128;

static void estado_(const char *s) { pthread_mutex_lock(&mx); snprintf(r_estado, sizeof r_estado, "%s", s); pthread_mutex_unlock(&mx); }
#define estado(s) do { if (gen == mio) estado_(s); } while (0)
void radio_info(char *n, int nn, char *e, int en, char *t, int tn) {
  pthread_mutex_lock(&mx); snprintf(n, nn, "%s", r_nombre); snprintf(e, en, "%s", r_estado); snprintf(t, tn, "%s", r_titulo); pthread_mutex_unlock(&mx);
}
int radio_activa(void) { return activa; }
void radio_volumen(int n) { vol = n < 1 ? 1 : n > 10 ? 10 : n; }

static void meter(const unsigned char *b, int n, int mio) {
  pthread_mutex_lock(&mx);
  while (n > 0 && gen == mio) {
    while (a_n == ANILLO && gen == mio) { struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_sec += 1; pthread_cond_timedwait(&cv, &mx, &ts); }
    int fin = (a_ini + a_n) % ANILLO, k = ANILLO - a_n; if (k > ANILLO - fin) k = ANILLO - fin; if (k > n) k = n;
    memcpy(anillo + fin, b, k); a_n += k; b += k; n -= k; pthread_cond_broadcast(&cv);
  }
  pthread_mutex_unlock(&mx);
}
static void titulo_icy(const char *m) {   // StreamTitle='Artista - Cancion';
  const char *p = strstr(m, "StreamTitle='"); if (!p) return; p += 13;
  const char *q = strstr(p, "';"); int k = q ? (int)(q - p) : (int)strlen(p); if (k > 120) k = 120;
  pthread_mutex_lock(&mx); snprintf(r_titulo, sizeof r_titulo, "%.*s", k, p);
  for (char *c = r_titulo; *c; c++) if (*c == '|' || *c == '\n' || *c == '\r') *c = ' ';
  pthread_mutex_unlock(&mx);
}

static void *hilo_red(void *arg) {
  int mio = (int)(long)arg; char url[512]; snprintf(url, sizeof url, "%s", r_url);
  unsigned char *b = malloc(16384);   // propio de cada hilo: uno viejo puede seguir vivo unos segundos
  while (gen == mio) {
    estado("Conectando..."); char hdrs[2048], err[96];
    Flujo *f = flujo_abrir(url, "Icy-MetaData: 1", hdrs, sizeof hdrs, err, sizeof err);
    if (!f) { char e[96]; snprintf(e, sizeof e, "Error: %.80s", err); estado(e); for (int i = 0; i < 50 && gen == mio; i++) usleep(100000); continue; }
    char *ct = strcasestr(hdrs, "\nContent-Type:");
    if (ct && (strcasestr(ct, "aac") || strcasestr(ct, "ogg") || strcasestr(ct, "mpegurl"))) {
      estado("Formato no soportado (solo MP3)"); flujo_cerrar(f); if (gen == mio) { gen++; activa = 0; } free(b); return 0; }
    char *mi = strcasestr(hdrs, "\nicy-metaint:"); int metaint = mi ? atoi(mi + 13) : 0, hasta_meta = metaint;
    char *br = strcasestr(hdrs, "\nicy-br:"); if (br && atoi(br + 8) > 0) a_kbps = atoi(br + 8);
    estado("Llenando buffer...");
    int n;
    while (gen == mio && (n = flujo_leer(f, b, 16384)) > 0) {
      int i = 0;
      while (i < n) {
        if (!metaint) { meter(b + i, n - i, mio); break; }
        if (hasta_meta > 0) { int k = n - i < hasta_meta ? n - i : hasta_meta; meter(b + i, k, mio); i += k; hasta_meta -= k; continue; }
        // byte de longitud y metadatos (pueden venir partidos entre lecturas)
        int largo = b[i++] * 16; char meta[4096]; int m = 0;
        while (m < largo) {
          if (i >= n) { n = flujo_leer(f, b, 16384); i = 0; if (n <= 0) break; }
          int k = largo - m < n - i ? largo - m : n - i; if (m + k < (int)sizeof meta) memcpy(meta + m, b + i, k); m += k; i += k;
        }
        if (largo && m == largo && m < (int)sizeof meta) { meta[m] = 0; titulo_icy(meta); }
        hasta_meta = metaint; if (n <= 0) break;
      }
    }
    flujo_cerrar(f);
    if (gen == mio) { estado("Reconectando..."); for (int i = 0; i < 20 && gen == mio; i++) usleep(100000); }
  }
  free(b);
  return 0;
}

static void *hilo_audio(void *arg) {
  int mio = (int)(long)arg;
  struct { mp3dec_t dec; unsigned char mp3[16384]; short pcm[MINIMP3_MAX_SAMPLES_PER_FRAME], salida[8192]; } *m = malloc(sizeof *m);
  mp3dec_t *dec = &m->dec; unsigned char *mp3 = m->mp3; short *pcm = m->pcm, *salida = m->salida; int mp3_n = 0;
  mp3dec_init(dec);
  double pos = 0; int ses_vol = -1, colchon = 1, vol_puesto = -1;
  short ant_l = 0, ant_r = 0;
  while (gen == mio) {
    // tomar datos del anillo (con colchon de ~2 s al empezar o tras quedarse sin datos)
    pthread_mutex_lock(&mx);
    int minimo = colchon ? a_kbps * 1000 / 8 * 2 : 1;
    while (gen == mio && a_n < minimo) { struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_sec += 1; pthread_cond_timedwait(&cv, &mx, &ts);
      if (colchon && a_n > 0) { char e[64]; snprintf(e, sizeof e, "Llenando buffer... %d%%", a_n * 100 / (minimo ? minimo : 1)); snprintf(r_estado, sizeof r_estado, "%s", e); } }
    if (gen != mio) { pthread_mutex_unlock(&mx); break; }
    if (colchon) { colchon = 0; snprintf(r_estado, sizeof r_estado, "Sonando · %d kbps", a_kbps); }
    int k = 16384 - mp3_n; if (k > a_n) k = a_n;
    for (int i = 0; i < k; i++) mp3[mp3_n + i] = anillo[(a_ini + i) % ANILLO];
    a_ini = (a_ini + k) % ANILLO; a_n -= k; mp3_n += k; pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&mx);
    // decodificar todos los cuadros completos
    int usado = 0;
    while (gen == mio) {
      mp3dec_frame_info_t info; int muestras = mp3dec_decode_frame(dec, mp3 + usado, mp3_n - usado, pcm, &info);
      if (!info.frame_bytes) break;          // falta mas
      usado += info.frame_bytes;
      if (!muestras) continue;               // ID3 u otra cosa: saltar
      if (radio_callar) { usleep(muestras * 1000000LL / (info.hz ? info.hz : 44100) * 9 / 10); continue; }   // alarma: tirar el audio
      int t, c, ses; sonido_formato(&t, &c, &ses);
      if (ses != ses_vol || vol_puesto != vol) { sonido_volumen(vol); ses_vol = ses; vol_puesto = vol; }
      // convertir a la tasa y canales del PCM (interpolacion lineal)
      double paso = (double)info.hz / t; int out = 0;
      while (pos < muestras && out < 4000) {
        int i0 = (int)pos; double fr = pos - i0;
        short l0 = i0 == 0 ? ant_l : pcm[(i0 - 1) * info.channels], r0 = i0 == 0 ? ant_r : pcm[(i0 - 1) * info.channels + info.channels - 1];
        short l1 = pcm[i0 * info.channels], r1 = pcm[i0 * info.channels + info.channels - 1];
        short l = (short)(l0 + (l1 - l0) * fr), r = (short)(r0 + (r1 - r0) * fr);
        if (c == 2) { salida[2 * out] = l; salida[2 * out + 1] = r; } else salida[out] = (short)((l + r) / 2);
        out++; pos += paso;
      }
      pos -= muestras; ant_l = pcm[(muestras - 1) * info.channels]; ant_r = pcm[(muestras - 1) * info.channels + info.channels - 1];
      if (sonido_musica(salida, out) < 0) { estado("No hay sonido"); usleep(200000); }
    }
    memmove(mp3, mp3 + usado, mp3_n - usado); mp3_n -= usado;
    if (mp3_n == 16384) mp3_n = 0;   // basura sin cuadros validos: descartar
    pthread_mutex_lock(&mx); if (a_n == 0 && gen == mio) { colchon = 1; snprintf(r_estado, sizeof r_estado, "Llenando buffer..."); } pthread_mutex_unlock(&mx);
  }
  if (gen == mio || !activa) sonido_cerrar();   // soltar el altavoz si nadie mas lo usa
  free(m);
  return 0;
}

void radio_parar(void) {
  pthread_mutex_lock(&mx); gen++; activa = 0; a_ini = a_n = 0; r_titulo[0] = 0; snprintf(r_estado, sizeof r_estado, "Detenida");
  pthread_cond_broadcast(&cv); pthread_mutex_unlock(&mx);
}
void radio_tocar(const char *nombre, const char *url) {
  radio_parar(); usleep(150000);   // que el hilo de audio anterior suelte el altavoz
  pthread_mutex_lock(&mx);
  int mio = ++gen; activa = 1; a_ini = a_n = 0; a_kbps = 128; r_titulo[0] = 0;
  snprintf(r_nombre, sizeof r_nombre, "%s", nombre); snprintf(r_url, sizeof r_url, "%s", url); snprintf(r_estado, sizeof r_estado, "Conectando...");
  pthread_mutex_unlock(&mx);
  pthread_t a, b;
  pthread_create(&a, 0, hilo_red, (void *)(long)mio); pthread_detach(a);
  pthread_create(&b, 0, hilo_audio, (void *)(long)mio); pthread_detach(b);
}
