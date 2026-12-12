#include "gfx.h"
#include <dirent.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include "font.h"

int W, H;
static struct fb_var_screeninfo vi;
static struct fb_fix_screeninfo fi;
static unsigned char *fbm, *back;
static int fbfd = -1, BPP, STRIDE;

static int rd(const char *p, char *b, int n) {
  int fd = open(p, O_RDONLY); if (fd < 0) return -1;
  int k = read(fd, b, n - 1); close(fd); if (k < 0) k = 0; b[k] = 0;
  while (k > 0 && (b[k - 1] == '\n' || b[k - 1] == ' ')) b[--k] = 0;
  return k;
}

int gfx_open(void) {
#ifdef SIM
  W = 480; H = 800; BPP = 32; STRIDE = W * 4; vi.red.offset = 16; vi.green.offset = 8; vi.blue.offset = 0; back = calloc(1, STRIDE * H); return 0;
#endif
  for (int t = 0; t < 100 && fbfd < 0; t++) {
    fbfd = open("/dev/graphics/fb0", O_RDWR);
    if (fbfd < 0) fbfd = open("/dev/fb0", O_RDWR);
    if (fbfd < 0) usleep(100000);
  }
  if (fbfd < 0) return -1;
  ioctl(fbfd, FBIOBLANK, FB_BLANK_UNBLANK);
  ioctl(fbfd, FBIOGET_VSCREENINFO, &vi);
  ioctl(fbfd, FBIOGET_FSCREENINFO, &fi);
  W = vi.xres; H = vi.yres; BPP = vi.bits_per_pixel;
  STRIDE = fi.line_length ? fi.line_length : W * BPP / 8;
  fbm = mmap(0, fi.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fbfd, 0);
  if (fbm == MAP_FAILED) return -1;
  back = calloc(1, STRIDE * H);
  return 0;
}

void gfx_backlight(int pct) {
  DIR *d = opendir("/sys/class/backlight"); struct dirent *e; if (!d) return;
  while ((e = readdir(d))) {
    if (e->d_name[0] == '.') continue;
    char p[300], v[32]; int mx = 255;
    snprintf(p, sizeof p, "/sys/class/backlight/%s/max_brightness", e->d_name);
    if (rd(p, v, sizeof v) > 0) mx = atoi(v);
    snprintf(v, sizeof v, "%d", mx * pct / 100);
    snprintf(p, sizeof p, "/sys/class/backlight/%s/brightness", e->d_name);
    int fd = open(p, O_WRONLY); if (fd >= 0) { write(fd, v, strlen(v)); close(fd); }
  }
  closedir(d);
}

void px(int x, int y, int r, int g, int b) {
  if ((unsigned)x >= (unsigned)W || (unsigned)y >= (unsigned)H) return;
  unsigned char *p = back + y * STRIDE + x * (BPP / 8);
  if (BPP == 16) { *(unsigned short *)p = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3); return; }
  // en este panel el driver reporta rojo/azul al reves: se intercambian aqui
  unsigned v = (b << vi.red.offset) | (g << vi.green.offset) | (r << vi.blue.offset);
  if (vi.transp.length) v |= 0xffu << vi.transp.offset;
  *(unsigned *)p = v;
}
// ---- temas y fondo de pantalla
GfxTema gfx_tema;
static unsigned char *fondo_nat;   // fondo ya convertido al formato del framebuffer
static void leer_px(int x, int y, int *r, int *g, int *b) {
  unsigned char *p = back + y * STRIDE + x * (BPP / 8);
  if (BPP == 16) { unsigned short v = *(unsigned short *)p; *r = (v >> 11) << 3; *g = ((v >> 5) & 63) << 2; *b = (v & 31) << 3; return; }
  unsigned v = *(unsigned *)p; *b = (v >> vi.red.offset) & 255; *g = (v >> vi.green.offset) & 255; *r = (v >> vi.blue.offset) & 255;
}
void gfx_fondo(const unsigned *rgb) {
  if (!rgb) { free(fondo_nat); fondo_nat = 0; return; }
  unsigned char *guardado = back, *nuevo = malloc(STRIDE * H); if (!nuevo) return;
  back = nuevo;   // pintar con px() sobre el buffer nuevo y luego quedarselo como fondo
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { unsigned v = rgb[y * W + x]; px(x, y, v >> 16, (v >> 8) & 255, v & 255); }
  back = guardado; free(fondo_nat); fondo_nat = nuevo;
}
static int igual(int r, int g, int b, int R, int G, int B) { return r == R && g == G && b == B; }
static void mapear(int *r, int *g, int *b, int font) {
  if (!gfx_tema.activo) return;
  const int *c = 0;
  if (font == F_HUGE && igual(*r, *g, *b, 255, 255, 255)) c = gfx_tema.reloj;
  else if (igual(*r, *g, *b, 66, 165, 245)) c = gfx_tema.acento;
  else if (igual(*r, *g, *b, 80, 200, 255)) c = gfx_tema.acento2;
  else if (igual(*r, *g, *b, 255, 200, 80)) c = gfx_tema.seccion;
  if (c) { *r = c[0]; *g = c[1]; *b = c[2]; }
}
void gfx_clear(int r, int g, int b) {
  if (fondo_nat && !r && !g && !b) { memcpy(back, fondo_nat, STRIDE * H); return; }
  for (int j = 0; j < H; j++) for (int i = 0; i < W; i++) px(i, j, r, g, b);
}
void rect(int x, int y, int w, int h, int r, int g, int b) {
  mapear(&r, &g, &b, -1);
  int oscuro = r <= 60 && g <= 60 && b <= 60;
  if (fondo_nat && oscuro) {   // panel oscuro sobre el fondo: vidrio semitransparente con el tinte del tema
    int a = gfx_tema.activo ? gfx_tema.alfa : 200;
    int pr = gfx_tema.activo ? (r + gfx_tema.panel[0]) / 2 : r, pg = gfx_tema.activo ? (g + gfx_tema.panel[1]) / 2 : g, pb = gfx_tema.activo ? (b + gfx_tema.panel[2]) / 2 : b;
    for (int j = y < 0 ? 0 : y; j < y + h && j < H; j++) for (int i = x < 0 ? 0 : x; i < x + w && i < W; i++) {
      int R, G, B; leer_px(i, j, &R, &G, &B);
      px(i, j, R + (pr - R) * a / 255, G + (pg - G) * a / 255, B + (pb - B) * a / 255);
    }
    return;
  }
  for (int j = y; j < y + h; j++) for (int i = x; i < x + w; i++) px(i, j, r, g, b);
}
void frame(int x, int y, int w, int h, int t, int r, int g, int b) {
  rect(x, y, w, t, r, g, b); rect(x, y + h - t, w, t, r, g, b); rect(x, y, t, h, r, g, b); rect(x + w - t, y, t, h, r, g, b);
}

// UTF-8 -> Latin-1 (suficiente para español)
static int next_cp(const unsigned char **s) {
  const unsigned char *p = *s; int c = *p++;
  if (c >= 0xC0 && c < 0xE0 && (*p & 0xC0) == 0x80) { c = ((c & 0x1F) << 6) | (*p++ & 0x3F); }
  else if (c >= 0xE0) { while ((*p & 0xC0) == 0x80) p++; c = '?'; }
  *s = p; return c;
}
static void glyph_info(int font, int c, const unsigned char **gl, int *gw, int *gh) {
  if (font == F_HUGE) { *gw = FHUGE_W; *gh = FHUGE_H; if (c < FHUGE_LO || c > FHUGE_HI) c = ' '; *gl = FHUGE[c - FHUGE_LO]; return; }
  if (c < 32 || c > 255) c = '?';
  if (font == F_BIG) { *gw = FBIG_W; *gh = FBIG_H; *gl = FBIG[c - FBIG_LO]; }
  else { *gw = FSML_W; *gh = FSML_H; *gl = FSML[c - FSML_LO]; }
}
int text_w(int font, const char *s) {
  int n = 0; const unsigned char *p = (const unsigned char *)s; while (*p) { next_cp(&p); n++; }
  return n * (font == F_HUGE ? FHUGE_W : font == F_BIG ? FBIG_W : FSML_W);
}
int text(int x, int y, int font, int r, int g, int b, const char *s) {
  const unsigned char *p = (const unsigned char *)s;
  mapear(&r, &g, &b, font);
  while (*p) {
    int c = next_cp(&p), gw, gh; const unsigned char *gl; glyph_info(font, c, &gl, &gw, &gh);
    for (int j = 0; j < gh; j++) for (int i = 0; i < gw; i++) {
      int a = gl[j * gw + i]; if (a <= 30) continue;
      if (fondo_nat && (unsigned)(x + i) < (unsigned)W && (unsigned)(y + j) < (unsigned)H) {   // mezclar el borde con lo que hay debajo
        int R, G, B; leer_px(x + i, y + j, &R, &G, &B);
        px(x + i, y + j, R + (r - R) * a / 255, G + (g - G) * a / 255, B + (b - B) * a / 255);
      } else px(x + i, y + j, r * a / 255, g * a / 255, b * a / 255);
    }
    x += gw;
  }
  return x;
}
void gfx_flip(void) {
#ifdef SIM
  { FILE *f = fopen("/tmp/sim.ppm", "wb"); fprintf(f, "P6 %d %d 255\n", W, H);
    for (int i = 0; i < W * H; i++) { unsigned v = ((unsigned *)back)[i]; fputc(v & 255, f); fputc((v >> 8) & 255, f); fputc((v >> 16) & 255, f); } fclose(f); exit(0); }
#endif
  memcpy(fbm, back, STRIDE * H);
  vi.yoffset = 0; vi.activate = FB_ACTIVATE_VBL;
  ioctl(fbfd, FBIOPAN_DISPLAY, &vi); // sprdfb solo refresca al hacer pan
}

static int tfd = -1, txmax = 480, tymax = 800;
int touch_open(void) {
  for (int i = 0; i < 16 && tfd < 0; i++) {
    char p[64], n[64]; snprintf(p, sizeof p, "/sys/class/input/input%d/name", i);
    if (rd(p, n, sizeof n) <= 0 || strcmp(n, "sec_touchscreen")) continue;
    char dp[64]; snprintf(dp, sizeof dp, "/sys/class/input/input%d", i);
    DIR *d = opendir(dp); struct dirent *e;
    while (d && (e = readdir(d))) if (!strncmp(e->d_name, "event", 5)) { snprintf(p, sizeof p, "/dev/input/%s", e->d_name); tfd = open(p, O_RDONLY | O_NONBLOCK); }
    if (d) closedir(d);
  }
  if (tfd >= 0) {
    struct input_absinfo a;
    if (!ioctl(tfd, EVIOCGABS(ABS_MT_POSITION_X), &a) && a.maximum) txmax = a.maximum;
    if (!ioctl(tfd, EVIOCGABS(ABS_MT_POSITION_Y), &a) && a.maximum) tymax = a.maximum;
  }
  return tfd;
}
int touch_poll(int *x, int *y, int *down) {
  static int cx = -1, cy = -1, isdown = 0; int newtap = 0; struct input_event ev;
  if (tfd < 0) return 0;
  while (read(tfd, &ev, sizeof ev) == sizeof ev) {
    if (ev.type == EV_ABS && ev.code == ABS_MT_POSITION_X) cx = ev.value * W / (txmax + 1);
    if (ev.type == EV_ABS && ev.code == ABS_MT_POSITION_Y) cy = ev.value * H / (tymax + 1);
    if (ev.type == EV_ABS && ev.code == ABS_MT_TRACKING_ID) { if (ev.value >= 0) { if (!isdown) newtap = 1; isdown = 1; } else isdown = 0; }
    if (ev.type == EV_KEY && ev.code == BTN_TOUCH) { if (ev.value && !isdown) newtap = 1; isdown = ev.value; }
  }
  *x = cx; *y = cy; if (down) *down = isdown;
  return newtap;
}

int touch_fd(void) { return tfd; }

void gfx_captura(unsigned char *rgb) {
#ifdef SIM
  unsigned char *src = back;
#else
  unsigned char *src = fbm ? fbm : back;
#endif
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
    unsigned char *p = src + y * STRIDE + x * (BPP / 8), *o = rgb + (y * W + x) * 3;
    if (BPP == 16) { unsigned short v = *(unsigned short *)p; o[0] = (v >> 11) << 3; o[1] = ((v >> 5) & 63) << 2; o[2] = (v & 31) << 3; continue; }
    unsigned v = *(unsigned *)p; o[0] = (v >> vi.blue.offset) & 255; o[1] = (v >> vi.green.offset) & 255; o[2] = (v >> vi.red.offset) & 255;
  }
}
