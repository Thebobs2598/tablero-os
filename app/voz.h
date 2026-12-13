#pragma once
// Dictado: graba con el microfono (hasta 60 s, solo en RAM), lo manda al servidor (/api/voz, Whisper) y devuelve el texto.
void voz_config(const char *servidor, const char *clave);
int voz_empezar(void);            // 0 si empezo a grabar
void voz_terminar(void);          // deja de grabar y transcribe
void voz_cancelar(void);
// estado: 0 nada, 1 grabando, 2 transcribiendo, 3 listo (texto disponible), 4 error (texto = motivo)
int voz_estado(int *segundos, int *nivel);
int voz_tomar_texto(char *t, int n);   // copia el texto y vuelve al estado 0; devuelve la longitud
