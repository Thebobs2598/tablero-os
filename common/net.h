#pragma once
#include <stddef.h>
// Pone la hora del sistema usando la cabecera Date de un servidor HTTP (sin TLS).
// Hace falta antes de validar certificados HTTPS. Devuelve 0 si lo logro.
int net_sync_time(void);
// GET por HTTPS (TLS verificado con /etc/ssl/cert.pem). Reserva *body con malloc.
// Devuelve el codigo HTTP (200...) o un numero negativo si fallo. err recibe un texto corto.
int https_get(const char *host, const char *path, unsigned char **body, size_t *len, size_t max, char *err, int errlen);
int https_post(const char *host, const char *path, const char *ctype, const unsigned char *data, size_t dlen,
               unsigned char **body, size_t *len, size_t max, char *err, int errlen);
int https_get_auth(const char *host, const char *path, const char *auth, unsigned char **body, size_t *len, size_t max, char *err, int errlen);
extern volatile size_t net_recibido, net_total;
int https_get_hdr(const char *host, const char *path, const char *hdr, unsigned char **body, size_t *len, size_t max, char *err, int errlen);
int https_post_auth(const char *host, const char *path, const char *auth, const char *ctype, const unsigned char *data, size_t dlen,
                    unsigned char **body, size_t *len, size_t max, char *err, int errlen);
