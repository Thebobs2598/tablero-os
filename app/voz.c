// Dictado del TOS (ver voz.h). El audio nunca se guarda en la memoria del telefono.
#include "voz.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "../common/net.h"
#include "sonido.h"

#define TASA 16000
#define MAX_SEG 60
static char srv[128], clv[80], texto[2048];
static volatile int estado, grabar, nivel; static time_t inicio;
static short *muestras; static int nm;
static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;

void voz_config(const char *s, const char *c) { snprintf(srv, sizeof srv, "%s", s ? s : ""); snprintf(clv, sizeof clv, "%s", c ? c : ""); }
static void fin(int e, const char *t) { pthread_mutex_lock(&mx); snprintf(texto, sizeof texto, "%s", t); estado = e; pthread_mutex_unlock(&mx); }
static void pon16(unsigned char *p, int v) { p[0] = v; p[1] = v >> 8; }
static void pon32(unsigned char *p, unsigned v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

static void *hilo(void *arg) {
  (void)arg;
  muestras = malloc(TASA * MAX_SEG * sizeof(short)); nm = 0;
  if (!muestras || sonido_grabar_iniciar() != 0) { sonido_grabar_parar(); free(muestras); muestras = 0; fin(4, sonido_diag); return 0; }
  while (grabar && nm < TASA * MAX_SEG) {
    int nv = 0, k = sonido_grabar_leer(muestras + nm, TASA * MAX_SEG - nm, &nv);
    if (k < 0) break;
    nm += k; nivel = nv;
  }
  sonido_grabar_parar(); nivel = 0;
  if (estado != 1) { free(muestras); muestras = 0; return 0; }   // cancelado
  if (nm < TASA / 2) { free(muestras); muestras = 0; fin(4, "Grabación demasiado corta"); return 0; }
  estado = 2;
  // WAV PCM 16 bits mono 16 kHz
  size_t datos = nm * 2, total = 44 + datos; unsigned char *w = malloc(total);
  memcpy(w, "RIFF", 4); pon32(w + 4, total - 8); memcpy(w + 8, "WAVEfmt ", 8); pon32(w + 16, 16); pon16(w + 20, 1); pon16(w + 22, 1);
  pon32(w + 24, TASA); pon32(w + 28, TASA * 2); pon16(w + 32, 2); pon16(w + 34, 16); memcpy(w + 36, "data", 4); pon32(w + 40, datos);
  memcpy(w + 44, muestras, datos); free(muestras); muestras = 0;
  unsigned char *r = 0; size_t rn = 0; char err[96];
  int code = srv[0] ? https_post_auth(srv, "/api/voz", clv, "audio/wav", w, total, &r, &rn, 8192, err, sizeof err) : -1;
  free(w);
  if (code == 200 && r && rn) {
    char *t = (char *)r; while (*t == ' ' || *t == '\n') t++;
    int L = strlen(t); while (L && (t[L - 1] == '\n' || t[L - 1] == ' ')) t[--L] = 0;
    if (L) fin(3, t); else fin(4, "No se entendió nada, intenta de nuevo");
  } else if (code > 0) { char m[160]; snprintf(m, sizeof m, "El servidor respondió %d: %.100s", code, r ? (char *)r : ""); fin(4, m); }
  else fin(4, "Sin conexión con el servidor");
  free(r);
  return 0;
}
int voz_empezar(void) {
  if (estado == 1 || estado == 2) return -1;
  estado = 1; grabar = 1; inicio = time(0); nivel = 0;
  pthread_t t; pthread_create(&t, 0, hilo, 0); pthread_detach(t);
  return 0;
}
void voz_terminar(void) { grabar = 0; }
void voz_cancelar(void) { if (estado == 1) { estado = 0; grabar = 0; } else if (estado >= 3) estado = 0; }
int voz_estado(int *seg, int *niv) {
  if (estado == 1 && time(0) - inicio >= MAX_SEG) grabar = 0;
  *seg = estado == 1 ? (int)(time(0) - inicio) : 0; *niv = nivel; return estado;
}
int voz_tomar_texto(char *t, int n) {
  pthread_mutex_lock(&mx); snprintf(t, n, "%s", texto); int L = strlen(t); estado = 0; pthread_mutex_unlock(&mx); return L;
}
