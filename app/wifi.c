// WiFi del TOS desde la app (ver wifi.h).
#define _GNU_SOURCE
#include "wifi.h"
#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <net/route.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include "mbedtls/md.h"
#include "mbedtls/pkcs5.h"
#include "memoria.h"

static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
static char principal[33], cur_ssid[33], cur_ip[20], mensaje[96];
static volatile int ocupado, pedir_scan;
// redes guardadas: ssid + clave WPA en hex (64) o "" si es abierta
#define NG 16
static struct { char ssid[33], psk[65]; } guardadas[NG]; static int ng;
static WifiRed cerca[WIFI_MAX]; static int ncerca;
// pedido de conexion (lo atiende el hilo)
static char pedido_ssid[33], pedido_clave[64]; static volatile int hay_pedido, hay_olvido; static char olvido_ssid[33];

static time_t msg_t;
static void msg(const char *s) { pthread_mutex_lock(&mx); snprintf(mensaje, sizeof mensaje, "%s", s); msg_t = time(0); pthread_mutex_unlock(&mx); }

// ------------------------------------------------------------ control de wpa_supplicant
static int wfd = -1;
static int wpa(const char *cmd, char *r, int rl) {
  if (wfd < 0) {
    wfd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un l = {AF_UNIX}, d = {AF_UNIX};
    snprintf(l.sun_path, sizeof l.sun_path, "/tmp/wpa_app_%d", getpid()); unlink(l.sun_path);
    bind(wfd, (void *)&l, sizeof l);
    strcpy(d.sun_path, "/tmp/wpa/wlan0");
    if (connect(wfd, (void *)&d, sizeof d) < 0) { close(wfd); wfd = -1; return -1; }
    struct timeval tv = {4, 0}; setsockopt(wfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  }
  if (send(wfd, cmd, strlen(cmd), 0) < 0) { close(wfd); wfd = -1; return -1; }
  for (;;) { int n = recv(wfd, r, rl - 1, 0); if (n < 0) { close(wfd); wfd = -1; return -1; } r[n] = 0; if (r[0] != '<') return n; }
}
static int wpa_ok(const char *cmd) { char r[64]; return wpa(cmd, r, sizeof r) > 0 && !strncmp(r, "OK", 2) ? 0 : -1; }
static void hex(const unsigned char *s, int n, char *o) { for (int i = 0; i < n; i++) sprintf(o + 2 * i, "%02x", s[i]); o[2 * n] = 0; }
static void campo(const char *st, const char *k, char *o, int n) {   // "clave=valor" al inicio de una linea
  o[0] = 0; const char *p = st;
  while ((p = strstr(p, k)) && p != st && p[-1] != '\n') p++;
  if (!p) return; p += strlen(k);
  int i = 0; while (p[i] && p[i] != '\n' && i < n - 1) { o[i] = p[i]; i++; } o[i] = 0;
}
// LIST_NETWORKS: id de la red con ese ssid, o -1
static int id_de(const char *ssid) {
  char r[4096]; if (wpa("LIST_NETWORKS", r, sizeof r) <= 0) return -1;
  char *l = strchr(r, '\n');
  while (l && *++l) { int id; char s[64] = ""; if (sscanf(l, "%d\t%63[^\t]", &id, s) >= 1 && !strcmp(s, ssid)) return id; l = strchr(l, '\n'); }
  return -1;
}
static int agregar_a_wpa(const char *ssid, const char *psk) {
  int id = id_de(ssid); char r[64], c[200], h[70];
  if (id < 0) { if (wpa("ADD_NETWORK", r, sizeof r) <= 0) return -1; id = atoi(r); }
  hex((const unsigned char *)ssid, strlen(ssid), h); snprintf(c, sizeof c, "SET_NETWORK %d ssid %s", id, h); wpa_ok(c);
  if (psk[0]) { snprintf(c, sizeof c, "SET_NETWORK %d psk %s", id, psk); wpa_ok(c); snprintf(c, sizeof c, "SET_NETWORK %d key_mgmt WPA-PSK", id); wpa_ok(c); }
  else { snprintf(c, sizeof c, "SET_NETWORK %d key_mgmt NONE", id); wpa_ok(c); }
  snprintf(c, sizeof c, "SET_NETWORK %d scan_ssid 1", id); wpa_ok(c);
  return id;
}

// ------------------------------------------------------------ redes guardadas
static void cargar(void) {
  char b[4096]; ng = 0; if (memoria_leer("redes.txt", b, sizeof b, 0) <= 0) return;
  for (char *l = strtok(b, "\n"); l && ng < NG; l = strtok(0, "\n")) {
    char *t = strchr(l, '\t'); if (!t) continue; *t = 0;
    snprintf(guardadas[ng].ssid, 33, "%s", l); snprintf(guardadas[ng].psk, 65, "%s", t + 1); ng++;
  }
}
static void guardar(void) {
  char b[4096]; int k = 0; for (int i = 0; i < ng; i++) k += snprintf(b + k, sizeof b - k, "%s\t%s\n", guardadas[i].ssid, guardadas[i].psk);
  memoria_guardar("redes.txt", b, k);
}
static int buscar_g(const char *s) { for (int i = 0; i < ng; i++) if (!strcmp(guardadas[i].ssid, s)) return i; return -1; }

// ------------------------------------------------------------ IP (DHCP) al cambiar de red
static void leer_ip(char *o, int n) {
  int s = socket(AF_INET, SOCK_DGRAM, 0); struct ifreq r; memset(&r, 0, sizeof r); strcpy(r.ifr_name, "wlan0"); o[0] = 0;
  if (ioctl(s, SIOCGIFADDR, &r) == 0) inet_ntop(AF_INET, &((struct sockaddr_in *)&r.ifr_addr)->sin_addr, o, n);
  close(s);
}
static double ahora(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static int dhcp(void) {
  char ms[32] = ""; FILE *f = fopen("/sys/class/net/wlan0/address", "r"); if (f) { if (!fgets(ms, sizeof ms, f)) ms[0] = 0; fclose(f); }
  unsigned m[6]; unsigned char macb[6]; if (sscanf(ms, "%x:%x:%x:%x:%x:%x", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]) != 6) return -1;
  for (int i = 0; i < 6; i++) macb[i] = m[i];
  int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0), one = 1;
  setsockopt(s, SOL_SOCKET, SO_BROADCAST, &one, sizeof one); setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  setsockopt(s, SOL_SOCKET, SO_BINDTODEVICE, "wlan0", 6);
  struct sockaddr_in a = {AF_INET}; a.sin_port = htons(68);
  if (bind(s, (void *)&a, sizeof a) < 0) { close(s); return -2; }
  struct timeval tv = {1, 0}; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  unsigned xid = (unsigned)time(0) ^ 0x7a05u ^ (macb[4] << 8 | macb[5]);
  unsigned char p[548], r[1500]; unsigned yi = 0, srv = 0, mask = 0, gw = 0, dns = 0;
  for (int fase = 0; fase < 2; fase++) {
    int got = 0;
    for (int intento = 0; intento < 4 && !got; intento++) {
      memset(p, 0, sizeof p); p[0] = 1; p[1] = 1; p[2] = 6; memcpy(p + 4, &xid, 4); p[10] = 0x80; memcpy(p + 28, macb, 6);
      unsigned char *o = p + 236; *o++ = 99; *o++ = 130; *o++ = 83; *o++ = 99; *o++ = 53; *o++ = 1; *o++ = fase ? 3 : 1;
      if (fase) { *o++ = 50; *o++ = 4; memcpy(o, &yi, 4); o += 4; *o++ = 54; *o++ = 4; memcpy(o, &srv, 4); o += 4; }
      *o++ = 12; *o++ = 3; memcpy(o, "tos", 3); o += 3; *o++ = 55; *o++ = 3; *o++ = 1; *o++ = 3; *o++ = 6; *o++ = 255;
      struct sockaddr_in d = {AF_INET}; d.sin_port = htons(67); d.sin_addr.s_addr = INADDR_BROADCAST;
      sendto(s, p, sizeof p, 0, (void *)&d, sizeof d);
      double t0 = ahora();
      while (ahora() - t0 < 3 && !got) {
        int n = recv(s, r, sizeof r, 0); if (n < 240 || r[0] != 2 || memcmp(r + 4, &xid, 4)) continue;
        int tipo = 0; unsigned char *q = r + 240;
        while (q < r + n && *q != 255) { if (!*q) { q++; continue; } int c = q[0], l = q[1]; unsigned char *v = q + 2;
          if (c == 53) tipo = v[0]; if (c == 54 && l >= 4) memcpy(&srv, v, 4); if (c == 1 && l >= 4) memcpy(&mask, v, 4);
          if (c == 3 && l >= 4) memcpy(&gw, v, 4); if (c == 6 && l >= 4) memcpy(&dns, v, 4); q += 2 + l; }
        if (!fase && tipo == 2) { memcpy(&yi, r + 16, 4); got = 1; }
        if (fase && tipo == 5) got = 1;
        if (fase && tipo == 6) { close(s); return -3; }
      }
    }
    if (!got) { close(s); return -4; }
  }
  close(s);
  int k = socket(AF_INET, SOCK_DGRAM, 0); struct ifreq ir; memset(&ir, 0, sizeof ir); strcpy(ir.ifr_name, "wlan0");
  struct sockaddr_in *sa = (void *)&ir.ifr_addr; sa->sin_family = AF_INET;
  sa->sin_addr.s_addr = yi; ioctl(k, SIOCSIFADDR, &ir);
  sa->sin_addr.s_addr = mask ? mask : htonl(0xffffff00); ioctl(k, SIOCSIFNETMASK, &ir);
  struct rtentry rt; memset(&rt, 0, sizeof rt);   // quitar la ruta de la red anterior y poner la nueva
  ((struct sockaddr_in *)&rt.rt_dst)->sin_family = AF_INET; ((struct sockaddr_in *)&rt.rt_genmask)->sin_family = AF_INET;
  ((struct sockaddr_in *)&rt.rt_gateway)->sin_family = AF_INET; rt.rt_dev = "wlan0";
  while (ioctl(k, SIOCDELRT, &rt) == 0) {}
  ((struct sockaddr_in *)&rt.rt_gateway)->sin_addr.s_addr = gw; rt.rt_flags = RTF_UP | RTF_GATEWAY; ioctl(k, SIOCADDRT, &rt);
  close(k);
  char d1[20]; inet_ntop(AF_INET, dns ? &dns : &gw, d1, sizeof d1);
  mkdir("/etc", 0755); FILE *rf = fopen("/etc/resolv.conf", "w"); if (rf) { fprintf(rf, "nameserver %s\nnameserver 1.1.1.1\n", d1); fclose(rf); }
  return 0;
}
static int ip_base_lista(void) {   // la base ya pidio IP la primera vez (si no, ella se encarga)
  char b[512] = ""; FILE *f = fopen("/tmp/estado.txt", "r"); if (f) { size_t n = fread(b, 1, sizeof b - 1, f); b[n] = 0; fclose(f); }
  char ip[32]; campo(b, "ip=", ip, sizeof ip); return ip[0] != 0;
}

// ------------------------------------------------------------ escaneo
static void leer_scan(void) {
  char r[8192]; if (wpa("SCAN_RESULTS", r, sizeof r) <= 0) return;
  WifiRed t[WIFI_MAX]; int n = 0; char *l = strchr(r, '\n');
  while (l && *++l && n < WIFI_MAX) {
    char bssid[20], flags[160] = "", ssid[64] = ""; int fq, lv;
    if (sscanf(l, "%19s\t%d\t%d\t%159s\t%63[^\n]", bssid, &fq, &lv, flags, ssid) >= 4 && ssid[0] && !strstr(ssid, "\\x00")) {
      int ya = -1; for (int i = 0; i < n; i++) if (!strcmp(t[i].ssid, ssid)) ya = i;   // misma red en varios puntos: el mas fuerte
      if (ya >= 0) { if (lv > t[ya].senal) t[ya].senal = lv; }
      else { memset(&t[n], 0, sizeof t[n]); snprintf(t[n].ssid, 33, "%s", ssid); t[n].senal = lv; t[n].segura = strstr(flags, "WPA") || strstr(flags, "WEP") || strstr(flags, "RSN"); t[n].cerca = 1; n++; }
    }
    l = strchr(l, '\n');
  }
  pthread_mutex_lock(&mx); memcpy(cerca, t, sizeof t[0] * n); ncerca = n; pthread_mutex_unlock(&mx);
}

// ------------------------------------------------------------ hilo
static void conectar_ahora(const char *ssid, const char *clave) {
  char psk[65] = "", c[96];
  int g = buscar_g(ssid);
  if (clave[0]) {   // clave WPA = PBKDF2-SHA1(contrasena, ssid, 4096, 32)
    if (strlen(clave) < 8) { msg("La contraseña debe tener al menos 8 caracteres"); return; }
    unsigned char k[32]; mbedtls_md_context_t md; mbedtls_md_init(&md); mbedtls_md_setup(&md, mbedtls_md_info_from_type(MBEDTLS_MD_SHA1), 1);
    mbedtls_pkcs5_pbkdf2_hmac(&md, (const unsigned char *)clave, strlen(clave), (const unsigned char *)ssid, strlen(ssid), 4096, 32, k);
    mbedtls_md_free(&md); hex(k, 32, psk);
  } else if (g >= 0) snprintf(psk, sizeof psk, "%s", guardadas[g].psk);
  int id = strcmp(ssid, principal) || clave[0] ? agregar_a_wpa(ssid, psk) : id_de(ssid);
  if (id < 0) { msg("No pude hablar con el WiFi"); return; }
  char m[96]; snprintf(m, sizeof m, "Conectando a %.30s...", ssid); msg(m);
  snprintf(c, sizeof c, "SELECT_NETWORK %d", id); wpa_ok(c);
  double t0 = ahora(); int ok = 0; char st[2048], s[64], e[32];
  while (ahora() - t0 < 25) {
    sleep(1); if (wpa("STATUS", st, sizeof st) <= 0) continue;
    campo(st, "wpa_state=", e, sizeof e); campo(st, "ssid=", s, sizeof s);
    if (!strcmp(e, "COMPLETED") && !strcmp(s, ssid)) { ok = 1; break; }
  }
  if (!ok) {
    char r[2048]; int mala = wpa("LIST_NETWORKS", r, sizeof r) > 0 && strstr(r, "TEMP-DISABLED");
    msg(mala && clave[0] ? "No conectó: ¿contraseña incorrecta?" : "No conectó: la red no respondió");
    if (clave[0] && g < 0) { snprintf(c, sizeof c, "REMOVE_NETWORK %d", id); wpa_ok(c); }   // no guardar una clave que no funciono
    wpa_ok("ENABLE_NETWORK all");   // volver a la red que hubiera
    return;
  }
  snprintf(m, sizeof m, "Conectado a %.30s, pidiendo IP...", ssid); msg(m);
  int r = dhcp();
  if (strcmp(ssid, principal)) {   // recordar la red (la principal ya viene en la base)
    if (g < 0 && ng < NG) g = ng++;
    if (g >= 0) { snprintf(guardadas[g].ssid, 33, "%s", ssid); snprintf(guardadas[g].psk, 65, "%s", psk); guardar(); }
  }
  pthread_mutex_lock(&mx); snprintf(cur_ssid, sizeof cur_ssid, "%s", ssid); pthread_mutex_unlock(&mx);
  wpa_ok("ENABLE_NETWORK all");
  snprintf(m, sizeof m, r == 0 ? "Conectado a %.30s" : "Conectado a %.30s, pero sin IP", ssid); msg(m);
}
static void *hilo(void *arg) {
  (void)arg; cargar();
  char ssid_con_ip[33] = ""; double completo_desde = 0, ultimo_scan = 0; char ult_ssid[33] = "";
  for (;;) {
    if (!principal[0]) {   // nombre de la red principal (la de la base), cuando la base ya lo escribio
      char b[512] = ""; FILE *f = fopen("/tmp/estado.txt", "r"); if (f) { size_t n = fread(b, 1, sizeof b - 1, f); b[n] = 0; fclose(f); }
      char s[64]; campo(b, "ssid=", s, sizeof s); if (s[0]) { pthread_mutex_lock(&mx); snprintf(principal, sizeof principal, "%s", s); pthread_mutex_unlock(&mx); }
    }
    if (hay_pedido) { ocupado = 1; char s[33], k[64]; pthread_mutex_lock(&mx); snprintf(s, 33, "%s", pedido_ssid); snprintf(k, 64, "%s", pedido_clave);
      memset(pedido_clave, 0, sizeof pedido_clave); hay_pedido = 0; pthread_mutex_unlock(&mx);
      conectar_ahora(s, k); memset(k, 0, sizeof k); snprintf(ssid_con_ip, 33, "%s", cur_ssid); ocupado = 0; }
    if (hay_olvido) {
      int g = buscar_g(olvido_ssid); if (g >= 0) { guardadas[g] = guardadas[--ng]; guardar(); }
      int id = id_de(olvido_ssid); if (id >= 0 && strcmp(olvido_ssid, principal)) { char c[48]; snprintf(c, sizeof c, "REMOVE_NETWORK %d", id); wpa_ok(c); wpa_ok("ENABLE_NETWORK all"); }
      char m[96]; snprintf(m, sizeof m, "Olvidé %.30s", olvido_ssid); msg(m); hay_olvido = 0;
    }
    // si la base reinicio wpa_supplicant, volver a cargar las redes guardadas
    for (int i = 0; i < ng; i++) if (id_de(guardadas[i].ssid) < 0) { int id = agregar_a_wpa(guardadas[i].ssid, guardadas[i].psk); if (id >= 0) { char c[48]; snprintf(c, sizeof c, "ENABLE_NETWORK %d", id); wpa_ok(c); } }
    // estado actual; si cambio de red sola (p. ej. salio del alcance de casa), pedir IP de nuevo
    char st[2048], e[32] = "", s[64] = ""; if (wpa("STATUS", st, sizeof st) > 0) { campo(st, "wpa_state=", e, sizeof e); campo(st, "ssid=", s, sizeof s); }
    int completo = !strcmp(e, "COMPLETED");
    if (completo && strcmp(s, ult_ssid)) completo_desde = ahora();
    snprintf(ult_ssid, 33, "%s", completo ? s : "");
    if (completo && !ssid_con_ip[0] && ip_base_lista()) snprintf(ssid_con_ip, 33, "%s", s);   // la IP inicial la puso la base
    if (completo && ssid_con_ip[0] && strcmp(s, ssid_con_ip) && ahora() - completo_desde > 3) {
      char m[96]; snprintf(m, sizeof m, "Cambió a %.30s, pidiendo IP...", s); msg(m);
      if (dhcp() == 0) { snprintf(ssid_con_ip, 33, "%s", s); snprintf(m, sizeof m, "Conectado a %.30s", s); msg(m); }
    }
    char ip[20]; leer_ip(ip, sizeof ip);
    pthread_mutex_lock(&mx); snprintf(cur_ssid, 33, "%s", completo ? s : ""); snprintf(cur_ip, sizeof cur_ip, "%s", completo ? ip : ""); pthread_mutex_unlock(&mx);
    if (pedir_scan) { pedir_scan = 0; wpa_ok("SCAN"); ultimo_scan = ahora(); }
    if (ultimo_scan && ahora() - ultimo_scan > 3) { leer_scan(); if (ahora() - ultimo_scan > 9) { ultimo_scan = 0; if (!strcmp(mensaje, "Buscando redes...")) msg(""); } }
    for (int i = 0; i < 10 && !hay_pedido && !hay_olvido && !pedir_scan; i++) usleep(200000);
  }
  return 0;
}

// ------------------------------------------------------------ interfaz
void wifi_iniciar(const char *p) {
  snprintf(principal, sizeof principal, "%s", p ? p : "");
  pthread_t t; pthread_create(&t, 0, hilo, 0); pthread_detach(t);
}
void wifi_buscar(void) { pedir_scan = 1; msg("Buscando redes..."); }
void wifi_conectar(const char *ssid, const char *clave) {
  pthread_mutex_lock(&mx); snprintf(pedido_ssid, 33, "%s", ssid); snprintf(pedido_clave, 64, "%s", clave ? clave : ""); hay_pedido = 1; pthread_mutex_unlock(&mx);
}
void wifi_olvidar(const char *ssid) { snprintf(olvido_ssid, 33, "%s", ssid); hay_olvido = 1; }
void wifi_estado(char *s, int sn, char *ip, int in, char *m, int mn, int *oc) {
  *oc = ocupado || hay_pedido;
  pthread_mutex_lock(&mx); snprintf(s, sn, "%s", cur_ssid); snprintf(ip, in, "%s", cur_ip);
  snprintf(m, mn, "%s", *oc || time(0) - msg_t < 12 ? mensaje : ""); pthread_mutex_unlock(&mx);
}
int wifi_lista(WifiRed *out, int max) {
  int n = 0;
  pthread_mutex_lock(&mx);
  for (int i = 0; i < ncerca && n < max; i++) out[n++] = cerca[i];
  pthread_mutex_unlock(&mx);
  // marcar guardadas y agregar las que no estan cerca
  for (int g = -1; g < ng; g++) {
    const char *s = g < 0 ? principal : guardadas[g].ssid; if (!s[0]) continue;
    int k = -1; for (int i = 0; i < n; i++) if (!strcmp(out[i].ssid, s)) k = i;
    if (k < 0 && n < max) { k = n++; memset(&out[k], 0, sizeof out[k]); snprintf(out[k].ssid, 33, "%s", s); out[k].senal = -100; out[k].segura = 1; }
    if (k >= 0) { out[k].guardada = 1; out[k].principal = g < 0; }
  }
  for (int i = 0; i < n; i++) out[i].conectada = cur_ssid[0] && !strcmp(out[i].ssid, cur_ssid);
  // orden: conectada, cercanas por senal, luego guardadas lejos
  for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) {
    int pi = out[i].conectada * 1000 + (out[i].cerca ? out[i].senal + 200 : 0), pj = out[j].conectada * 1000 + (out[j].cerca ? out[j].senal + 200 : 0);
    if (pj > pi) { WifiRed t = out[i]; out[i] = out[j]; out[j] = t; }
  }
  return n;
}
