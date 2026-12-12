#pragma once
// Radio por internet (MP3): un hilo baja la transmision a un buffer y otro la decodifica y la manda al altavoz.
void radio_tocar(const char *nombre, const char *url);
void radio_parar(void);
int radio_activa(void);
void radio_info(char *nombre, int nn, char *estado, int en, char *titulo, int tn);
void radio_volumen(int nivel);        // 1..10
extern volatile int radio_callar;     // 1 mientras suena una alarma: la radio se calla y le deja el altavoz
