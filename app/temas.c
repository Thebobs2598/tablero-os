// Temas y fondos de pantalla del TOS. Todo se dibuja por codigo (no hay imagenes): cada fondo es una funcion
// de la posicion normalizada (u, v), asi la misma funcion sirve para la pantalla completa y para las miniaturas.
#include "temas.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "../common/gfx.h"

const char *tema_nombre[NTEMAS] = {"Clásico", "Océano", "Atardecer", "Bosque", "Neón", "Galaxia", "Claude"};
const char *fondo_nombre[NFONDOS] = {"Liso", "Degradado", "Estrellas", "Ondas", "Aurora", "Retro", "Burbujas"};

// panel, acento, acento2, seccion, reloj, fondo oscuro, fondo medio, brillo
static const int T[NTEMAS][8][3] = {
  {{16, 16, 20}, {66, 165, 245}, {80, 200, 255}, {255, 200, 80}, {255, 255, 255}, {0, 0, 0}, {18, 24, 36}, {66, 165, 245}},
  {{6, 22, 40}, {38, 198, 218}, {128, 222, 234}, {255, 213, 79}, {224, 247, 250}, {2, 10, 24}, {0, 58, 88}, {0, 170, 190}},
  {{38, 12, 36}, {255, 112, 67}, {255, 171, 145}, {255, 213, 79}, {255, 236, 214}, {26, 6, 34}, {118, 28, 72}, {252, 128, 64}},
  {{8, 28, 16}, {124, 179, 66}, {174, 213, 129}, {255, 224, 130}, {232, 245, 233}, {3, 12, 7}, {16, 58, 30}, {110, 160, 70}},
  {{22, 6, 38}, {236, 64, 122}, {0, 229, 255}, {255, 234, 0}, {255, 255, 255}, {8, 0, 22}, {58, 0, 88}, {255, 0, 150}},
  {{14, 12, 34}, {149, 117, 205}, {179, 157, 219}, {255, 202, 40}, {237, 231, 246}, {2, 2, 10}, {32, 20, 72}, {140, 90, 220}},
  {{30, 22, 18}, {217, 119, 87}, {240, 170, 140}, {255, 200, 120}, {250, 240, 230}, {18, 13, 11}, {58, 36, 28}, {217, 119, 87}},
};
void tema_colores(int t, int c[3][3]) { for (int i = 0; i < 3; i++) for (int k = 0; k < 3; k++) c[i][k] = T[t][5 + i][k]; }

static double lerp(double a, double b, double t) { return a + (b - a) * t; }
static double clamp01(double x) { return x < 0 ? 0 : x > 1 ? 1 : x; }
static unsigned hash(unsigned x) { x ^= x >> 16; x *= 0x7feb352d; x ^= x >> 15; x *= 0x846ca68b; x ^= x >> 16; return x; }
static double ruido(double x, double y) {   // ruido suave (valor) para nebulosas
  int xi = (int)floor(x), yi = (int)floor(y); double fx = x - xi, fy = y - yi;
  #define R(a, b) ((hash((unsigned)(a) * 73856093u ^ (unsigned)(b) * 19349663u) & 1023) / 1023.0)
  double sx = fx * fx * (3 - 2 * fx), sy = fy * fy * (3 - 2 * fy);
  double r = lerp(lerp(R(xi, yi), R(xi + 1, yi), sx), lerp(R(xi, yi + 1), R(xi + 1, yi + 1), sx), sy);
  #undef R
  return r;
}
static void mezcla(double *p, const int *c, double a) { for (int k = 0; k < 3; k++) p[k] = lerp(p[k], c[k], clamp01(a)); }

static void pixel(int t, int f, double u, double v, double asp, unsigned semilla_px, double *p) {
  const int *c0 = T[t][5], *c1 = T[t][6], *c2 = T[t][7];
  for (int k = 0; k < 3; k++) p[k] = c0[k];
  if (f == 0) return;                                         // Liso
  mezcla(p, c1, v * 0.9);                                     // base: degradado de arriba (oscuro) a abajo
  if (f == 1) { double d = hypot((u - 0.5) * asp, v - 1.05); mezcla(p, c2, 0.35 * exp(-d * d * 6)); return; }   // Degradado con brillo abajo
  if (f == 2) {                                               // Estrellas + nebulosa
    double n = ruido(u * 4 * asp, v * 4) * 0.6 + ruido(u * 9 * asp, v * 9) * 0.4;
    mezcla(p, c2, pow(clamp01(n - 0.45) * 2.2, 2) * 0.35);
    unsigned h = hash(semilla_px); if ((h & 1023) < 3) { double b = 0.4 + (h >> 10 & 255) / 425.0; int w[3] = {255, 255, 255}; mezcla(p, w, b); }
    return;
  }
  if (f == 3) {                                               // Ondas
    for (int i = 0; i < 4; i++) {
      double y0 = 0.62 + i * 0.09 + 0.035 * sin(u * 6.28 * (1.2 + i * 0.4) + i * 1.7);
      if (v > y0) mezcla(p, i % 2 ? c1 : c2, 0.16 + i * 0.05);
      double borde = fabs(v - y0); if (borde < 0.003) mezcla(p, c2, 0.5 * (1 - borde / 0.003));
    }
    return;
  }
  if (f == 4) {                                               // Aurora
    double cortina = 0;
    for (int i = 0; i < 3; i++) {
      double x0 = 0.5 + 0.32 * sin(v * 3.1 + i * 2.1) + (i - 1) * 0.18;
      double d = (u - x0) * asp; cortina += exp(-d * d * 60) * (0.8 + 0.2 * sin(u * 140 + v * 25 + i));
    }
    double alto = exp(-pow((v - 0.38) / 0.22, 2));
    mezcla(p, c2, clamp01(cortina) * alto * 0.55);
    mezcla(p, c1, clamp01(cortina) * alto * 0.25 * (v > 0.38));
    unsigned h = hash(semilla_px); if (v < 0.5 && (h & 2047) < 3) { int w[3] = {255, 255, 255}; mezcla(p, w, 0.6); }
    return;
  }
  if (f == 5) {                                               // Retro: sol y cuadricula en perspectiva
    double hz = 0.62;
    if (v < hz) {
      double d = hypot((u - 0.5) * asp, v - (hz - 0.13));
      if (d < 0.2) { double franja = v > hz - 0.13 && fmod((hz - v) * 90, 3.0) < 1.0; if (!franja) mezcla(p, c2, 0.6 - (v - (hz - 0.33)) * 0.9); }
      else mezcla(p, c2, 0.12 * exp(-(d - 0.2) * 8));
    } else {
      double z = (v - hz) / (1 - hz); for (int k = 0; k < 3; k++) p[k] = lerp(c0[k], c1[k], 0.6);
      double fila = fmod(1.0 / (z + 0.04) * 1.2, 1.0), col = fmod((u - 0.5) / (z + 0.04) * 0.9 + 100.0, 0.5);
      double ancho = 0.02 + 0.06 * z;
      if (fila < ancho * 3 || col < ancho) mezcla(p, c2, 0.45 * clamp01(z * 1.6));
      if (fabs(v - hz) < 0.002) mezcla(p, c2, 0.9);
    }
    return;
  }
  if (f == 6) {                                               // Burbujas (bokeh)
    for (int i = 0; i < 14; i++) {
      unsigned h = hash(i * 977u + t * 31u);
      double cx = (h & 1023) / 1023.0, cy = (h >> 10 & 1023) / 1023.0, r = 0.04 + (h >> 20 & 255) / 255.0 * 0.11;
      double d = hypot((u - cx) * asp, v - cy) / r;
      if (d < 1) mezcla(p, i % 3 ? c2 : c1, (0.10 + 0.08 * (i % 3)) * (d > 0.9 ? 1.6 : 1) * (1 - d * 0.4));
    }
    return;
  }
}

void fondo_generar(int t, int f, unsigned *buf, int w, int h) {
  double asp = (double)w / h;
  for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
    // la semilla de las estrellas usa la posicion en la pantalla completa, para que la miniatura se parezca
    unsigned s = (unsigned)(y * 800 / h) * 480u + (unsigned)(x * 480 / w);
    double p[3]; pixel(t, f, (x + 0.5) / w, (y + 0.5) / h, asp, w < 480 ? s * 2654435761u : s, p);
    int r = (int)p[0], g = (int)p[1], b = (int)p[2];
    buf[y * w + x] = (unsigned)(r < 0 ? 0 : r > 255 ? 255 : r) << 16 | (unsigned)(g < 0 ? 0 : g > 255 ? 255 : g) << 8 | (unsigned)(b < 0 ? 0 : b > 255 ? 255 : b);
  }
}

void tema_aplicar(int t, int f) {
  if (t < 0 || t >= NTEMAS) t = 0; if (f < 0 || f >= NFONDOS) f = 0;
  memset(&gfx_tema, 0, sizeof gfx_tema);
  if (t != 0) {
    gfx_tema.activo = 1; gfx_tema.alfa = 205;
    memcpy(gfx_tema.panel, T[t][0], sizeof gfx_tema.panel); memcpy(gfx_tema.acento, T[t][1], sizeof gfx_tema.acento);
    memcpy(gfx_tema.acento2, T[t][2], sizeof gfx_tema.acento2); memcpy(gfx_tema.seccion, T[t][3], sizeof gfx_tema.seccion);
    memcpy(gfx_tema.reloj, T[t][4], sizeof gfx_tema.reloj);
  }
  if (t == 0 && f == 0) { gfx_fondo(0); return; }   // Clasico liso: exactamente como siempre
  unsigned *b = malloc(W * H * sizeof *b); if (!b) return;
  fondo_generar(t, f, b, W, H); gfx_fondo(b); free(b);
}
