#pragma once
// Capturas de pantalla y video directo a la nube (Vercel Blob a traves del servidor del TOS).
// No se escribe nada en la memoria del telefono: todo pasa por RAM y se sube.
void captura_config(const char *servidor, const char *clave);
void captura_foto(void);                 // PNG de lo que se ve ahora
void captura_video(void);                // empezar o terminar un video
int captura_grabando(void);              // segundos grabados (>0) o 0
void captura_aviso(char *t, int n, int *color);   // ultimo aviso para mostrar ("Captura subida"...), vacio si no hay
