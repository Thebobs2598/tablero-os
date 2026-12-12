#pragma once
// "Sabores" del TOS: un tema (paleta) y un fondo de pantalla (dibujado con los colores del tema).
#define NTEMAS 7
#define NFONDOS 7
extern const char *tema_nombre[NTEMAS], *fondo_nombre[NFONDOS];
void tema_colores(int t, int c[3][3]);                   // colores de fondo del tema (oscuro, medio, brillo)
void tema_aplicar(int tema, int fondo);                  // pone gfx_tema y genera el fondo de pantalla
void fondo_generar(int tema, int fondo, unsigned *buf, int w, int h);   // tambien para miniaturas
