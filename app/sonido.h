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
// musica (radio): escribe cuadros ya convertidos al formato del PCM; abre el audio si hace falta.
// Devuelve 0, o -1 si no hay sonido. *sesion cambia cada vez que el PCM se abrio de nuevo.
int sonido_musica(const short *d, int cuadros);
void sonido_formato(int *tasa_hz, int *canales_n, int *sesion);
// microfono (dictado): graba en 16 kHz mono. iniciar devuelve 0 o un error (sonido_diag explica cual).
int sonido_grabar_iniciar(void);
int sonido_grabar_leer(short *d, int max, int *nivel);   // muestras leidas (16 kHz mono), -1 error; nivel 0..100
void sonido_grabar_parar(void);
