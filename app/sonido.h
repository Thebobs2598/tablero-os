#pragma once
extern char sonido_diag[160];
int sonido_preparar(void);          // 0 si hay sonido
int sonido_pitido(int hz, int ms);
void sonido_silencio(int ms);
