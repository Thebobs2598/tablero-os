#pragma once
#include <stddef.h>
#include <time.h>
// Memoria permanente del TOS: la particion CACHE del telefono (ext4), montada en /persist.
// La monta la base (base-6) o, si no lo hizo, la propia app. Los archivos van en /persist/tos/.
int memoria_iniciar(void);                                   // 0 si hay memoria
const char *memoria_estado(void);                            // texto para la pantalla Mas
int memoria_guardar(const char *nombre, const void *d, size_t n);   // escritura atomica
int memoria_leer(const char *nombre, char *d, size_t max, time_t *cuando);   // bytes leidos o -1
