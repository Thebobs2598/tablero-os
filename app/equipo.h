#pragma once
void vibrar(int ms);
int bateria(int *cargando);          // porcentaje, o -1
void botones_abrir(void);
int boton_leer(void);                // codigo de la ultima tecla presionada, o 0
void esperar_entrada(int ms, int extra_fd);  // duerme hasta ms o hasta que se toque algo
void pantalla(int encendida);
void ahorro(int activo);             // CPU al minimo y nucleos extra apagados
