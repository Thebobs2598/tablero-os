#define _GNU_SOURCE
// Hardware del J1 Ace: dispositivos, particiones (solo lectura), firmware WiFi, wpa_supplicant y DHCP.
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/wireless.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <strings.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/time.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <strings.h>
#include <sys/un.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/route.h>
#include <netdb.h>
#include "secrets.h"

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static void klog(const char *fmt, ...) {
  char b[512]; va_list ap; va_start(ap, fmt); int n = vsnprintf(b, sizeof b - 1, fmt, ap); va_end(ap);
  int fd = open("/dev/kmsg", O_WRONLY);
  if (fd >= 0) { char o[560]; int m = snprintf(o, sizeof o, "<3>tablero: %.*s\n", n, b); write(fd, o, m); close(fd); }
}
static int readfile(const char *p, char *buf, int len) {
  int fd = open(p, O_RDONLY); if (fd < 0) return -1;
  int n = read(fd, buf, len - 1); close(fd); if (n < 0) n = 0; buf[n] = 0;
  while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == ' ')) buf[--n] = 0;
  return n;
}
static void writefile(const char *p, const char *s) { int fd = open(p, O_WRONLY); if (fd >= 0) { write(fd, s, strlen(s)); close(fd); } }

// ------------------------------------------------------------------ /dev
static void mknod_from(const char *sysdir, const char *name, int blk) {
  char p[512], v[32]; int ma, mi;
  snprintf(p, sizeof p, "%s/dev", sysdir);
  if (readfile(p, v, sizeof v) <= 0 || sscanf(v, "%d:%d", &ma, &mi) != 2) return;
  snprintf(p, sizeof p, "/dev/%s", name);
  struct stat st; mode_t want = blk ? S_IFBLK : S_IFCHR;
  if (lstat(p, &st) == 0) { if ((st.st_mode & S_IFMT) == want && st.st_rdev == makedev(ma, mi)) return; unlink(p); }
  mknod(p, want | 0666, makedev(ma, mi));
}
static void populate_dev(void) {
  DIR *c = opendir("/sys/class"); struct dirent *e, *f;
  if (c) {
    while ((e = readdir(c))) {
      if (e->d_name[0] == '.' || !strcmp(e->d_name, "block")) continue;  // los bloques se crean abajo como dispositivos de bloque
      char d[256]; snprintf(d, sizeof d, "/sys/class/%s", e->d_name);
      DIR *cd = opendir(d); if (!cd) continue;
      while ((f = readdir(cd))) {
        if (f->d_name[0] == '.') continue;
        char s[512]; snprintf(s, sizeof s, "%s/%s", d, f->d_name);
        if (!strcmp(e->d_name, "input")) { char n[300]; snprintf(n, sizeof n, "input/%s", f->d_name); mknod_from(s, n, 0); }
        else mknod_from(s, f->d_name, 0);
      }
      closedir(cd);
    }
    closedir(c);
  }
  DIR *b = opendir("/sys/block");
  if (b) {
    while ((e = readdir(b))) {
      if (e->d_name[0] == '.') continue;
      char s[300]; snprintf(s, sizeof s, "/sys/block/%s", e->d_name); mknod_from(s, e->d_name, 1);
      DIR *pd = opendir(s); if (!pd) continue;
      while ((f = readdir(pd))) if (!strncmp(f->d_name, e->d_name, strlen(e->d_name))) { char q[600]; snprintf(q, sizeof q, "%s/%s", s, f->d_name); mknod_from(q, f->d_name, 1); }
      closedir(pd);
    }
    closedir(b);
  }
  // nombres al estilo Android
  mknod_from("/sys/class/graphics/fb0", "graphics/fb0", 0);
  mknod_from("/sys/class/misc/log_main", "log/main", 0);
  mknod_from("/sys/class/misc/log_system", "log/system", 0);
  mknod_from("/sys/class/misc/log_radio", "log/radio", 0);
  mknod_from("/sys/class/misc/log_events", "log/events", 0);
}
// respaldo: leer la tabla GPT directamente si el kernel no publica PARTNAME
static int gpt_find(const char *disk, const char *name) {
  char p[64]; snprintf(p, sizeof p, "/dev/%s", disk);
  int fd = open(p, O_RDONLY); if (fd < 0) return -1;
  unsigned char h[512]; int idx = -1;
  if (pread(fd, h, 512, 512) == 512 && !memcmp(h, "EFI PART", 8)) {
    unsigned long long lba = *(unsigned long long *)(h + 72); unsigned n = *(unsigned *)(h + 80), es = *(unsigned *)(h + 84);
    if (es >= 128 && es <= 512 && n <= 256) {
      unsigned char *t = malloc(n * es);
      if (pread(fd, t, n * es, lba * 512) == (ssize_t)(n * es))
        for (unsigned i = 0; i < n && idx < 0; i++) {
          char nm[40]; int k; for (k = 0; k < 36; k++) { nm[k] = t[i * es + 56 + 2 * k]; if (!nm[k]) break; } nm[k] = 0;
          if (!strcasecmp(nm, name)) idx = i + 1;
        }
      free(t);
    }
  }
  close(fd); return idx;
}
// busca la particion por nombre (PARTNAME en uevent) en cualquier mmcblk
static char partinfo[128];
static int find_part(const char *name, char *dev, int len) {
  DIR *b = opendir("/sys/block"); struct dirent *e, *f; int ok = 0; partinfo[0] = 0;
  if (!b) return 0;
  while (!ok && (e = readdir(b))) {
    if (strncmp(e->d_name, "mmcblk", 6)) continue;
    char bd[300]; snprintf(bd, sizeof bd, "/sys/block/%s", e->d_name);
    DIR *d = opendir(bd); if (!d) continue; int np = 0;
    while ((f = readdir(d))) {
      if (strncmp(f->d_name, e->d_name, strlen(e->d_name)) || !strchr(f->d_name + strlen(e->d_name), 'p')) continue;
      np++;
      char p[600], u[1024]; snprintf(p, sizeof p, "%s/%s/uevent", bd, f->d_name);
      if (readfile(p, u, sizeof u) <= 0) continue;
      char *q = strstr(u, "PARTNAME=");
      if (q) { q += 9; char *z = strchr(q, '\n'); if (z) *z = 0;
        if (!strcasecmp(q, name)) { char sd[700]; snprintf(sd, sizeof sd, "%s/%s", bd, f->d_name); mknod_from(sd, f->d_name, 1);
          snprintf(dev, len, "/dev/%s", f->d_name); ok = 1; break; } }
    }
    closedir(d);
    if (!ok && np) { int i = gpt_find(e->d_name, name);
      if (i > 0) { char pn[64], sd[400]; snprintf(pn, sizeof pn, "%sp%d", e->d_name, i); snprintf(sd, sizeof sd, "%s/%s", bd, pn); mknod_from(sd, pn, 1); snprintf(dev, len, "/dev/%s", pn); ok = 1; } }
    char t[64]; snprintf(t, sizeof t, "%s(%dp) ", e->d_name, np); strncat(partinfo, t, sizeof partinfo - strlen(partinfo) - 1);
  }
  closedir(b);
  return ok;
}
static int mount_ro(const char *name, const char *dir, char *err, int elen) {
  char dev[64];
  for (int t = 0; t < 40; t++) {            // la eMMC puede tardar en aparecer: reintenta 20 s
    if (find_part(name, dev, sizeof dev)) {
      if (mount(dev, dir, "ext4", MS_RDONLY, 0) == 0) return 1;
      int e1 = errno;
      if (mount(dev, dir, "ext4", MS_RDONLY, "noload") == 0) return 1;
      snprintf(err, elen, "%s %s: %s/%s", name, dev, strerror(e1), strerror(errno)); return 0;
    }
    usleep(500000);
  }
  snprintf(err, elen, "%s no encontrada: %s", name, partinfo[0] ? partinfo : "sin mmcblk");
  return 0;
}

// ------------------------------------------------------------------ registro en pantalla
#define NLOG 11
static char logl[NLOG][64]; static int nlog;
static void addlog(const char *s) {
  klog("%s", s);
  if (nlog == NLOG) { memmove(logl[0], logl[1], sizeof logl[0] * (NLOG - 1)); nlog--; }
  snprintf(logl[nlog++], 64, "%.47s", s);
}
// lee el log de Android (/dev/log/main) para ver lo que dice "download"
static int logfd = -1;
static int dl_finished;
static void poll_android_log(void) {
  if (logfd < 0) logfd = open("/dev/log/main", O_RDONLY | O_NONBLOCK);
  if (logfd < 0) return;
  unsigned char buf[5 * 1024 + 64];
  for (int k = 0; k < 50; k++) {
    int n = read(logfd, buf, sizeof buf); if (n <= 0) break;
    unsigned short plen = *(unsigned short *)buf, hs = *(unsigned short *)(buf + 2);
    int off = hs ? hs : 20; if (off + plen > n || plen < 3) continue;
    unsigned char *pl = buf + off; const char *tag = (char *)pl + 1; const char *msg = tag + strlen(tag) + 1;
    if (msg >= (char *)pl + plen) continue;
    if (strstr(msg, "download finished")) dl_finished = 1;
    char line[200]; snprintf(line, sizeof line, "%.8s: %s", tag, msg);
    for (char *c = line; *c; c++) if (*c == '\n' || *c == '\r') *c = ' ';
    if (strncmp(tag, "DOWNLOAD", 8) == 0 || strstr(tag, "wcn") || strstr(tag, "WCN") || strcasestr(tag, "wpa") || strcasestr(tag, "linker") || strcasestr(tag, "DEBUG")) addlog(line);
  }
}
static char dlout[2048];
static void read_dlout(void) { readfile("/tmp/download.out", dlout, sizeof dlout); if (strstr(dlout, "download finished")) dl_finished = 1; }

// ------------------------------------------------------------------ WiFi
static pid_t dl_pid;
static void start_download(void) {
  dl_pid = fork();
  if (dl_pid == 0) {
    setsid();
    int o = open("/tmp/download.out", O_WRONLY | O_CREAT | O_TRUNC, 0644); if (o >= 0) { dup2(o, 1); dup2(o, 2); }
    char *argv[] = {"/system/bin/download", 0};
    char *envp[] = {"PATH=/system/bin", "LD_LIBRARY_PATH=/system/lib", "ANDROID_ROOT=/system", "ANDROID_DATA=/data", 0};
    execve(argv[0], argv, envp); _exit(127);
  }
}
static int insmod(const char *path, const char *params) {
  int fd = open(path, O_RDONLY); if (fd < 0) return -errno;
  struct stat st; fstat(fd, &st); void *m = malloc(st.st_size); read(fd, m, st.st_size); close(fd);
  int r = syscall(SYS_init_module, m, (unsigned long)st.st_size, params); free(m);
  return r < 0 ? -errno : 0;
}
static int ifup(const char *name) {
  int s = socket(AF_INET, SOCK_DGRAM, 0); struct ifreq r; memset(&r, 0, sizeof r); strncpy(r.ifr_name, name, IFNAMSIZ - 1);
  int ok = ioctl(s, SIOCGIFFLAGS, &r); if (ok == 0) { r.ifr_flags |= IFF_UP; ok = ioctl(s, SIOCSIFFLAGS, &r); }
  int e = errno; close(s); return ok < 0 ? -e : 0;
}
static char mac[32];
static void read_mac(void) { readfile("/sys/class/net/wlan0/address", mac, sizeof mac); }
// ------------------------------------------------------------------ wpa_supplicant (el de Android)
static int wpa_fd = -1;
static pid_t wpa_pid; static int wpa_debug, wpa_tries_global;
static void start_wpa(void) {
  mkdir("/tmp/wpa", 0770);
  FILE *f = fopen("/tmp/wpa.conf", "w");
  fprintf(f, "ctrl_interface=/tmp/wpa\nap_scan=1\nupdate_config=0\nnetwork={\n ssid=\"%s\"\n psk=\"%s\"\n key_mgmt=WPA-PSK\n scan_ssid=1\n}\n", WIFI_SSID, WIFI_PSK);
  fclose(f);
  if ((wpa_pid = fork()) == 0) {
    setsid();
    int o = open("/tmp/wpa.out", O_WRONLY | O_CREAT | O_TRUNC, 0644); if (o >= 0) { dup2(o, 1); dup2(o, 2); }
    // primero nuestro wpa_supplicant (compilado de hostap 2.9, sin Android); si falla varias veces, el de Samsung
    int own = wpa_tries_global < 4 && access("/bin/wpa_supplicant", X_OK) == 0;
    char *argv_own[] = {"/bin/wpa_supplicant", "-iwlan0", "-Dnl80211,wext", "-c/tmp/wpa.conf", wpa_debug ? "-d" : 0, 0};
    char *argv_sam[] = {"/system/bin/wpa_supplicant", "-iwlan0", "-Dnl80211", "-c/tmp/wpa.conf", 0};
    char **argv = own ? argv_own : argv_sam;
    char *envp[] = {"PATH=/system/bin", "LD_LIBRARY_PATH=/system/lib", "ANDROID_ROOT=/system", "ANDROID_DATA=/data", 0};
    execve(argv[0], argv, envp); _exit(127);
  }
}
static int wpa_cmd(const char *cmd, char *reply, int rlen) {
  if (wpa_fd < 0) {
    wpa_fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    struct sockaddr_un l = {AF_UNIX}, r = {AF_UNIX};
    strcpy(l.sun_path, "/tmp/wpa_cli"); unlink(l.sun_path);
    bind(wpa_fd, (void *)&l, sizeof l);
    strcpy(r.sun_path, "/tmp/wpa/wlan0");
    if (connect(wpa_fd, (void *)&r, sizeof r) < 0) { close(wpa_fd); wpa_fd = -1; return -1; }
    struct timeval tv = {3, 0}; setsockopt(wpa_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  }
  if (send(wpa_fd, cmd, strlen(cmd), 0) < 0) { close(wpa_fd); wpa_fd = -1; return -1; }
  for (;;) {  // ignora mensajes no solicitados "<3>..."
    int n = recv(wpa_fd, reply, rlen - 1, 0); if (n < 0) return -1; reply[n] = 0;
    if (reply[0] != '<') return n;
  }
}
#define NNET 9
static struct { char ssid[33]; int level, freq; } nets[NNET]; static int nnets;
static void parse_scan(char *r) {
  nnets = 0; char *line = strtok(r, "\n");
  line = strtok(0, "\n"); // cabecera
  while (line && nnets < NNET) {
    char bssid[20], flags[128] = "", ssid[64] = ""; int fq, lv;
    if (sscanf(line, "%19s\t%d\t%d\t%127s\t%63[^\n]", bssid, &fq, &lv, flags, ssid) >= 3) {
      snprintf(nets[nnets].ssid, 33, "%s", ssid); nets[nnets].level = lv; nets[nnets].freq = fq; nnets++;
    }
    line = strtok(0, "\n");
  }
}

// ------------------------------------------------------------------ DHCP minimo
static char ipstr[20], gwstr[20], dnsstr[20];
static int dhcp(void) {
  unsigned char macb[6]; unsigned m[6];
  if (sscanf(mac, "%x:%x:%x:%x:%x:%x", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]) != 6) return -1;
  for (int i = 0; i < 6; i++) macb[i] = m[i];
  int s = socket(AF_INET, SOCK_DGRAM, 0), one = 1;
  setsockopt(s, SOL_SOCKET, SO_BROADCAST, &one, sizeof one); setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  setsockopt(s, SOL_SOCKET, SO_BINDTODEVICE, "wlan0", 6);
  struct sockaddr_in a = {AF_INET}; a.sin_port = htons(68);
  if (bind(s, (void *)&a, sizeof a) < 0) { close(s); return -2; }
  struct timeval tv = {3, 0}; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  unsigned xid = (unsigned)time(0) ^ (macb[4] << 8 | macb[5]);
  unsigned char p[548], r[1500]; unsigned yi = 0, srv = 0, mask = 0, gw = 0, dns = 0;
  for (int phase = 0; phase < 2; phase++) {
    int got = 0;
    for (int tries = 0; tries < 5 && !got; tries++) {
      memset(p, 0, sizeof p); p[0] = 1; p[1] = 1; p[2] = 6; memcpy(p + 4, &xid, 4); p[10] = 0x80; memcpy(p + 28, macb, 6);
      unsigned char *o = p + 236; *o++ = 99; *o++ = 130; *o++ = 83; *o++ = 99;
      *o++ = 53; *o++ = 1; *o++ = phase ? 3 : 1;
      if (phase) { *o++ = 50; *o++ = 4; memcpy(o, &yi, 4); o += 4; *o++ = 54; *o++ = 4; memcpy(o, &srv, 4); o += 4; }
      *o++ = 12; *o++ = 7; memcpy(o, "tablero", 7); o += 7;
      *o++ = 55; *o++ = 3; *o++ = 1; *o++ = 3; *o++ = 6; *o++ = 255;
      struct sockaddr_in d = {AF_INET}; d.sin_port = htons(67); d.sin_addr.s_addr = INADDR_BROADCAST;
      sendto(s, p, sizeof p, 0, (void *)&d, sizeof d);
      double t0 = now();
      while (now() - t0 < 3 && !got) {
        int n = recv(s, r, sizeof r, 0); if (n < 240) continue;
        if (r[0] != 2 || memcmp(r + 4, &xid, 4)) continue;
        int type = 0; unsigned char *q = r + 240;
        while (q < r + n && *q != 255) {
          if (*q == 0) { q++; continue; }
          int c = q[0], l = q[1]; unsigned char *v = q + 2;
          if (c == 53) type = v[0]; if (c == 54 && l >= 4) memcpy(&srv, v, 4); if (c == 1 && l >= 4) memcpy(&mask, v, 4);
          if (c == 3 && l >= 4) memcpy(&gw, v, 4); if (c == 6 && l >= 4) memcpy(&dns, v, 4);
          q += 2 + l;
        }
        if (!phase && type == 2) { memcpy(&yi, r + 16, 4); got = 1; }
        if (phase && type == 5) got = 1;
        if (phase && type == 6) { close(s); return -3; }
      }
    }
    if (!got) { close(s); return phase ? -5 : -4; }
  }
  close(s);
  // aplicar IP, mascara y ruta por defecto
  int k = socket(AF_INET, SOCK_DGRAM, 0); struct ifreq ir; memset(&ir, 0, sizeof ir); strcpy(ir.ifr_name, "wlan0");
  struct sockaddr_in *sa = (void *)&ir.ifr_addr; sa->sin_family = AF_INET;
  sa->sin_addr.s_addr = yi; ioctl(k, SIOCSIFADDR, &ir);
  sa->sin_addr.s_addr = mask ? mask : htonl(0xffffff00); ioctl(k, SIOCSIFNETMASK, &ir);
  struct rtentry rt; memset(&rt, 0, sizeof rt);
  ((struct sockaddr_in *)&rt.rt_dst)->sin_family = AF_INET; ((struct sockaddr_in *)&rt.rt_genmask)->sin_family = AF_INET;
  ((struct sockaddr_in *)&rt.rt_gateway)->sin_family = AF_INET; ((struct sockaddr_in *)&rt.rt_gateway)->sin_addr.s_addr = gw;
  rt.rt_flags = RTF_UP | RTF_GATEWAY; rt.rt_dev = "wlan0"; ioctl(k, SIOCADDRT, &rt);
  close(k);
  inet_ntop(AF_INET, &yi, ipstr, sizeof ipstr); inet_ntop(AF_INET, &gw, gwstr, sizeof gwstr); inet_ntop(AF_INET, dns ? &dns : &gw, dnsstr, sizeof dnsstr);
  mkdir("/etc", 0755); FILE *f = fopen("/etc/resolv.conf", "w"); if (f) { fprintf(f, "nameserver %s\nnameserver 1.1.1.1\n", dnsstr); fclose(f); }
  return 0;
}
// prueba de internet: HTTP simple a example.com, devuelve la linea de estado y la fecha