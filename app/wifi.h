#pragma once
// WiFi desde la app: buscar redes, conectarse con contrasena, recordar redes y olvidarlas.
// Habla con el wpa_supplicant que arranco la base (/tmp/wpa/wlan0). Al cambiar de red pide IP por DHCP.
// Las redes se guardan SOLO en la memoria del telefono (/persist/tos/redes.txt), con la clave WPA derivada
// (PBKDF2, como hace wpa_passphrase), nunca la contrasena escrita ni en el servidor.
#define WIFI_MAX 24
typedef struct { char ssid[33]; int senal, segura, guardada, conectada, cerca, principal; } WifiRed;
void wifi_iniciar(const char *ssid_principal);   // arranca el hilo que vigila la conexion
void wifi_buscar(void);                          // pide un escaneo (los resultados llegan en unos segundos)
int wifi_lista(WifiRed *out, int max);           // redes cercanas + guardadas, la conectada primero
void wifi_conectar(const char *ssid, const char *clave);   // clave vacia = red abierta o ya guardada
void wifi_olvidar(const char *ssid);
void wifi_estado(char *ssid, int sn, char *ip, int in, char *msg, int mn, int *ocupado);
