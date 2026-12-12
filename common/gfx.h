// Dibujo directo en el framebuffer del J1 Ace (480x800, 32 bpp, rojo/azul intercambiados).
#pragma once
enum { F_SML, F_BIG, F_HUGE };
extern int W, H;
int gfx_open(void);                 // abre /dev/graphics/fb0 (reintenta 10 s)
void gfx_backlight(int percent);    // 0..100
void gfx_clear(int r, int g, int b);
void px(int x, int y, int r, int g, int b);
void rect(int x, int y, int w, int h, int r, int g, int b);
void frame(int x, int y, int w, int h, int t, int r, int g, int b);   // borde
int text(int x, int y, int font, int r, int g, int b, const char *utf8); // devuelve x final
int text_w(int font, const char *utf8);
void gfx_flip(void);
// tactil: devuelve 1 si hubo toque nuevo y llena x,y en pixeles
int touch_open(void);
int touch_poll(int *x, int *y, int *down);
int touch_fd(void);
// ---- temas: colores que reemplazan a los de siempre y fondo de pantalla
typedef struct {
  int activo;                       // 0 = colores de siempre
  int panel[3];                     // tinte de los paneles oscuros sobre el fondo
  int acento[3], acento2[3];        // reemplazan al azul (66,165,245) y al celeste de los titulos (80,200,255)
  int seccion[3], reloj[3];         // titulos de seccion (255,200,80) y reloj grande
  int alfa;                         // opacidad de los paneles sobre el fondo (0..255)
} GfxTema;
extern GfxTema gfx_tema;
// fondo de pantalla: W*H pixeles 0xRRGGBB (se copia). NULL = negro liso.
void gfx_fondo(const unsigned *rgb);
// copia de lo que se ve en pantalla, en RGB (3 bytes por pixel, W*H*3)
void gfx_captura(unsigned char *rgb);
