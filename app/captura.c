// Capturas del TOS. La foto se codifica en PNG y se sube; el video toma 4 cuadros por segundo de lo que se ve en
// pantalla, los codifica en JPEG y los manda al servidor en trozos de ~3 MB mientras graba (el servidor arma un AVI).
#define _GNU_SOURCE
#include "captura.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "../common/gfx.h"
#include "../common/net.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "../third_party/stb_image_write.h"

#define FPS 4
#define MAX_SEG 120          // como mucho 2 minutos
#define TROZO (3 * 1024 * 1024)
static char srv[128], clv[80];
static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
static char aviso[80]; static int aviso_color; static time_t aviso_hasta;
static volatile int grabando, foto_ocupada; static time_t inicio;

void captura_config(const char *s, const char *c) { snprintf(srv, sizeof srv, "%s", s ? s : ""); snprintf(clv, sizeof clv, "%s", c ? c : ""); }
static void avisar(const char *t, int color, int seg) { pthread_mutex_lock(&mx); snprintf(aviso, sizeof aviso, "%s", t); aviso_color = color; aviso_hasta = time(0) + seg; pthread_mutex_unlock(&mx); }
void captura_aviso(char *t, int n, int *color) {
  pthread_mutex_lock(&mx); if (time(0) <= aviso_hasta) { snprintf(t, n, "%s", aviso); *color = aviso_color; } else t[0] = 0; pthread_mutex_unlock(&mx);
}
int captura_grabando(void) { return grabando ? (int)(time(0) - inicio) + 1 : 0; }

typedef struct { unsigned char *d; size_t n, cap; } Buf;
static void agregar(void *ctx, void *data, int size) {
  Buf *b = ctx; if (b->n + size > b->cap) { b->cap = (b->n + size) * 2; b->d = realloc(b->d, b->cap); }
  memcpy(b->d + b->n, data, size); b->n += size;
}
static int subir(const char *ruta, const unsigned char *d, size_t n, char *err, int el) {
  if (!srv[0] || !clv[0]) { snprintf(err, el, "sin servidor"); return -1; }
  unsigned char *r; size_t rn; int code = https_post_auth(srv, ruta, clv, "application/octet-stream", d, n, &r, &rn, 4096, err, el);
  if (code != 200 && code > 0) snprintf(err, el, "%d %.60s", code, r ? (char *)r : "");
  free(r); return code == 200 ? 0 : -1;
}

// ---------------------------------------------------------------- foto
static void *hilo_foto(void *arg) {
  unsigned char *rgb = arg; Buf b = {0};
  stbi_write_png_compression_level = 6;
  stbi_write_png_to_func(agregar, &b, W, H, 3, rgb, W * 3); free(rgb);
  avisar("Subiendo captura...", 0, 30);
  char err[96];
  if (b.n && subir("/api/captura?tipo=foto", b.d, b.n, err, sizeof err) == 0) avisar("Captura guardada en la nube", 1, 3);
  else { char t[96]; snprintf(t, sizeof t, "No se subió: %.60s", err); avisar(t, 2, 5); }
  free(b.d); foto_ocupada = 0; return 0;
}
void captura_foto(void) {
  if (foto_ocupada) return;
  unsigned char *rgb = malloc(W * H * 3); if (!rgb) return;
  gfx_captura(rgb);   // en el instante del boton, antes de mostrar cualquier aviso
  foto_ocupada = 1; pthread_t t; pthread_create(&t, 0, hilo_foto, rgb); pthread_detach(t);
}

// ---------------------------------------------------------------- video
typedef struct Trozo { Buf b; int n; struct Trozo *sig; } Trozo;
static Trozo *cola; static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static volatile int partes_subidas, partes_mal, fin_pedido, video_ocupado; static char vid_id[24];

static void *hilo_subida(void *arg) {   // sube los trozos en orden mientras se sigue grabando
  (void)arg; char ruta[160], err[96];
  for (;;) {
    pthread_mutex_lock(&mx);
    while (!cola && !fin_pedido) pthread_cond_wait(&cv, &mx);
    Trozo *t = cola; if (t) cola = t->sig;
    int terminar = !t && fin_pedido; pthread_mutex_unlock(&mx);
    if (terminar) break;
    snprintf(ruta, sizeof ruta, "/api/captura?tipo=parte&id=%s&n=%d", vid_id, t->n);
    int ok = -1; for (int i = 0; i < 3 && ok; i++) ok = subir(ruta, t->b.d, t->b.n, err, sizeof err);
    if (ok) partes_mal++; else partes_subidas++;
    free(t->b.d); free(t);
  }
  // todo subido: pedir al servidor que arme el video
  avisar("Armando el video...", 0, 60);
  snprintf(ruta, sizeof ruta, "/api/captura?tipo=fin&id=%s&partes=%d&fps=%d&w=%d&h=%d", vid_id, partes_subidas + partes_mal, FPS, W, H);
  if (partes_subidas && subir(ruta, (unsigned char *)"", 0, err, sizeof err) == 0)
    avisar(partes_mal ? "Video guardado (faltan partes)" : "Video guardado en la nube", partes_mal ? 2 : 1, 4);
  else { char t[96]; snprintf(t, sizeof t, "El video no se guardó: %.50s", err); avisar(t, 2, 6); }
  video_ocupado = 0;
  return 0;
}
static void *hilo_video(void *arg) {
  (void)arg;
  unsigned char *rgb = malloc(W * H * 3); Trozo *t = calloc(1, sizeof *t); int n = 0;
  pthread_t su; partes_subidas = partes_mal = 0; fin_pedido = 0; pthread_create(&su, 0, hilo_subida, 0);
  struct timespec sig; clock_gettime(CLOCK_MONOTONIC, &sig);
  while (grabando && time(0) - inicio < MAX_SEG) {
    gfx_captura(rgb);
    Buf j = {0}; stbi_write_jpg_to_func(agregar, &j, W, H, 3, rgb, 70);
    unsigned int L = (unsigned int)j.n; agregar(&t->b, &L, 4); agregar(&t->b, j.d, j.n); free(j.d);
    if (t->b.n >= TROZO) {   // trozo listo: a la cola de subida
      t->n = n++; pthread_mutex_lock(&mx); Trozo **f = &cola; while (*f) f = &(*f)->sig; *f = t; pthread_cond_signal(&cv); pthread_mutex_unlock(&mx);
      t = calloc(1, sizeof *t);
    }
    sig.tv_nsec += 1000000000L / FPS; if (sig.tv_nsec >= 1000000000L) { sig.tv_sec++; sig.tv_nsec -= 1000000000L; }
    clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &sig, 0);
  }
  grabando = 0;
  pthread_mutex_lock(&mx);
  if (t->b.n) { t->n = n++; Trozo **f = &cola; while (*f) f = &(*f)->sig; *f = t; } else free(t);
  fin_pedido = 1; pthread_cond_signal(&cv); pthread_mutex_unlock(&mx);
  free(rgb); pthread_join(su, 0); return 0;
}
void captura_video(void) {
  if (grabando) { grabando = 0; avisar("Subiendo el video...", 0, 60); return; }
  if (video_ocupado) { avisar("Espera: se está subiendo el video anterior", 0, 3); return; }
  srand((unsigned)time(0) ^ (unsigned)getpid());
  snprintf(vid_id, sizeof vid_id, "%lx%04x", (unsigned long)time(0), (unsigned)(rand() & 0xffff));
  inicio = time(0); grabando = 1; video_ocupado = 1; avisar("Grabando video: toca Recientes para terminar", 0, 3);
  pthread_t t; pthread_create(&t, 0, hilo_video, 0); pthread_detach(t);
}
