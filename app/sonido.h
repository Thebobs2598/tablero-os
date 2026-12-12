#pragma once
extern char sonido_diag[700];
int sonido_preparar(void);          // 0 si hay sonido
int sonido_pitido(int hz, int ms);
void sonido_silencio(int ms);
void sonido_estado(char *out, int n);
void sonido_kernel(void);
int sonido_volumen(int nivel);   // 1..10
void sonido_parar(void);
void sonido_cerrar(void);
