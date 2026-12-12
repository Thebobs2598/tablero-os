#define _GNU_SOURCE
#include "net.h"
#include <errno.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/ssl.h"

static time_t parse_http_date(const char *d) { // "Fri, 11 Dec 2026 20:00:00 GMT"
  static const char *mon = "JanFebMarAprMayJunJulAugSepOctNovDec";
  char m[4]; struct tm tm = {0};
  if (sscanf(d, "%*3s, %d %3s %d %d:%d:%d", &tm.tm_mday, m, &tm.tm_year, &tm.tm_hour, &tm.tm_min, &tm.tm_sec) != 6) return 0;
  const char *f = strstr(mon, m); if (!f) return 0;
  tm.tm_mon = (f - mon) / 3; tm.tm_year -= 1900;
  return timegm(&tm);
}

int net_sync_time(void) {
  const char *hosts[] = {"example.com", "www.google.com", "neverssl.com"};
  for (int h = 0; h < 3; h++) {
    struct addrinfo hints = {0}, *res; hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(hosts[h], "80", &hints, &res)) continue;
    int s = socket(AF_INET, SOCK_STREAM, 0); struct timeval tv = {6, 0};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv); setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    int ok = connect(s, res->ai_addr, res->ai_addrlen) == 0; freeaddrinfo(res);
    if (ok) {
      char q[160]; snprintf(q, sizeof q, "HEAD / HTTP/1.0\r\nHost: %s\r\n\r\n", hosts[h]); send(s, q, strlen(q), 0);
      char b[2048]; int n = recv(s, b, sizeof b - 1, MSG_WAITALL);
      if (n > 0) {
        b[n] = 0; char *d = strcasestr(b, "\nDate: ");
        if (d) { time_t t = parse_http_date(d + 7); if (t > 1700000000) { struct timeval tv2 = {t, 0}; settimeofday(&tv2, 0); close(s); return 0; } }
      }
    }
    close(s);
  }
  return -1;
}

volatile size_t net_recibido, net_total;   // progreso de la descarga en curso
#include <pthread.h>
static mbedtls_x509_crt cacert; static int ca_estado;   // 0 sin cargar, 1 ok, -1 error
static pthread_once_t ca_una_vez = PTHREAD_ONCE_INIT;
static void cargar_ca(void) { mbedtls_x509_crt_init(&cacert); ca_estado = mbedtls_x509_crt_parse_file(&cacert, "/ssl/cert.pem") < 0 ? -1 : 1; }

static int https_req(const char *method, const char *host, const char *path, const char *auth, const char *extra_hdr, const char *ctype, const unsigned char *data, size_t dlen,
                     unsigned char **body, size_t *len, size_t max, char *err, int errlen) {
  *body = 0; *len = 0; err[0] = 0;
  // cada pedido tiene su propio generador aleatorio: asi dos hilos pueden usar la red a la vez
  mbedtls_entropy_context entropy; mbedtls_ctr_drbg_context drbg;
  mbedtls_entropy_init(&entropy); mbedtls_ctr_drbg_init(&drbg);
  if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, (const unsigned char *)"tablero", 7)) { snprintf(err, errlen, "sin entropia"); mbedtls_entropy_free(&entropy); return -1; }
  pthread_once(&ca_una_vez, cargar_ca);
  if (ca_estado < 0) { snprintf(err, errlen, "sin certificados"); mbedtls_ctr_drbg_free(&drbg); mbedtls_entropy_free(&entropy); return -1; }
  mbedtls_net_context net; mbedtls_ssl_context ssl; mbedtls_ssl_config conf; int ret, code = -1;
  mbedtls_net_init(&net); mbedtls_ssl_init(&ssl); mbedtls_ssl_config_init(&conf);
  if ((ret = mbedtls_net_connect(&net, host, "443", MBEDTLS_NET_PROTO_TCP))) { snprintf(err, errlen, "no conecta a %s", host); goto out; }
  mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
  mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_REQUIRED);
  mbedtls_ssl_conf_ca_chain(&conf, &cacert, 0);
  mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &drbg);
  mbedtls_ssl_conf_read_timeout(&conf, 40000);   // el servidor puede esperar novedades hasta 25 s
  mbedtls_ssl_setup(&ssl, &conf);
  mbedtls_ssl_set_hostname(&ssl, host);
  mbedtls_ssl_set_bio(&ssl, &net, mbedtls_net_send, mbedtls_net_recv, mbedtls_net_recv_timeout);
  while ((ret = mbedtls_ssl_handshake(&ssl))) {
    if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE) {
      char e[80]; mbedtls_strerror(ret, e, sizeof e); snprintf(err, errlen, "TLS: %.60s", e); goto out;
    }
  }
  char req[1024];
  int rl = snprintf(req, sizeof req, "%s %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: tablero-os\r\nAccept-Encoding: identity\r\nConnection: close\r\n", method, path, host);
  if (extra_hdr) rl += snprintf(req + rl, sizeof req - rl, "%s\r\n", extra_hdr);
  if (auth && auth[0]) rl += snprintf(req + rl, sizeof req - rl, "Authorization: Bearer %s\r\n", auth);
  if (data) rl += snprintf(req + rl, sizeof req - rl, "Content-Type: %s\r\nContent-Length: %zu\r\n", ctype ? ctype : "application/json", dlen);
  rl += snprintf(req + rl, sizeof req - rl, "\r\n");
  if (mbedtls_ssl_write(&ssl, (unsigned char *)req, rl) < 0) { snprintf(err, errlen, "error al enviar"); goto out; }
  if (data && dlen && mbedtls_ssl_write(&ssl, data, dlen) < 0) { snprintf(err, errlen, "error al enviar"); goto out; }

  size_t cap = 65536, n = 0; unsigned char *buf = malloc(cap);
  net_recibido = 0; net_total = 0;
  for (;;) {
    if (n + 16384 > cap) { if (cap >= max + 16384) { snprintf(err, errlen, "respuesta muy grande"); free(buf); goto out; } cap *= 2; buf = realloc(buf, cap); }
    ret = mbedtls_ssl_read(&ssl, buf + n, cap - n - 1);
    if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
    if (ret == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || ret == 0) break;
    if (ret < 0) { if (n == 0) { snprintf(err, errlen, "error leyendo"); free(buf); goto out; } break; }
    n += ret;
    if (!net_total) { buf[n] = 0; char *cl = strcasestr((char *)buf, "\r\nContent-Length:"); char *he = strstr((char *)buf, "\r\n\r\n");
      if (cl && he && cl < he) net_total = strtoul(cl + 17, 0, 10) + (he + 4 - (char *)buf); }
    net_recibido = n;
  }
  buf[n] = 0;
  unsigned char *hdr_end = (unsigned char *)strstr((char *)buf, "\r\n\r\n");
  if (!hdr_end || sscanf((char *)buf, "HTTP/%*s %d", &code) != 1) { snprintf(err, errlen, "respuesta invalida"); free(buf); code = -1; goto out; }
  size_t blen = n - (hdr_end + 4 - buf);
  *body = malloc(blen + 1); memcpy(*body, hdr_end + 4, blen); (*body)[blen] = 0; *len = blen;
  free(buf);
out:
  mbedtls_ssl_close_notify(&ssl);
  mbedtls_net_free(&net); mbedtls_ssl_free(&ssl); mbedtls_ssl_config_free(&conf);
  mbedtls_ctr_drbg_free(&drbg); mbedtls_entropy_free(&entropy);
  return code;
}
int https_get(const char *host, const char *path, unsigned char **body, size_t *len, size_t max, char *err, int errlen) {
  return https_req("GET", host, path, 0, 0, 0, 0, 0, body, len, max, err, errlen);
}
int https_post(const char *host, const char *path, const char *ctype, const unsigned char *data, size_t dlen,
               unsigned char **body, size_t *len, size_t max, char *err, int errlen) {
  return https_req("POST", host, path, 0, 0, ctype, data, dlen, body, len, max, err, errlen);
}
int https_get_auth(const char *host, const char *path, const char *auth, unsigned char **body, size_t *len, size_t max, char *err, int errlen) {
  return https_req("GET", host, path, auth, 0, 0, 0, 0, body, len, max, err, errlen);
}
int https_get_hdr(const char *host, const char *path, const char *hdr, unsigned char **body, size_t *len, size_t max, char *err, int errlen) {
  return https_req("GET", host, path, 0, hdr, 0, 0, 0, body, len, max, err, errlen);
}
int https_post_auth(const char *host, const char *path, const char *auth, const char *ctype, const unsigned char *data, size_t dlen,
                    unsigned char **body, size_t *len, size_t max, char *err, int errlen) {
  return https_req("POST", host, path, auth, 0, ctype, data, dlen, body, len, max, err, errlen);
}
