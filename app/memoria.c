// Memoria permanente del TOS (ver memoria.h). Escribe con archivo temporal + fsync + rename, asi un corte de luz
// nunca deja un archivo a medias.
#define _GNU_SOURCE
#include "memoria.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#define DIR_TOS "/persist/tos"
static int lista = -1; static char estado[96] = "sin revisar";

static int leer_arch(const char *p, char *b, int n) { int fd = open(p, O_RDONLY); if (fd < 0) return -1; int k = read(fd, b, n - 1); close(fd); if (k < 0) k = 0; b[k] = 0; return k; }
static int montada(void) { char m[16384]; return leer_arch("/proc/mounts", m, sizeof m) > 0 && strstr(m, " /persist ") != 0; }

// indice de la particion por nombre en la tabla GPT del disco (por si el kernel no publica PARTNAME)
static int gpt_indice(const char *disco, const char *nombre) {
  char p[64]; snprintf(p, sizeof p, "/dev/%s", disco); int fd = open(p, O_RDONLY); if (fd < 0) return -1;
  unsigned char h[512]; int idx = -1;
  if (pread(fd, h, 512, 512) == 512 && !memcmp(h, "EFI PART", 8)) {
    unsigned long long lba = *(unsigned long long *)(h + 72); unsigned n = *(unsigned *)(h + 80), es = *(unsigned *)(h + 84);
    if (es >= 128 && es <= 512 && n <= 256) {
      unsigned char *t = malloc(n * es);
      if (t && pread(fd, t, n * es, lba * 512) == (ssize_t)(n * es))
        for (unsigned i = 0; i < n && idx < 0; i++) { char nm[40]; int k; for (k = 0; k < 36; k++) { nm[k] = t[i * es + 56 + 2 * k]; if (!nm[k]) break; } nm[k] = 0; if (!strcasecmp(nm, nombre)) idx = i + 1; }
      free(t);
    }
  }
  close(fd); return idx;
}
static int buscar(const char *nombre, char *dev, int n) {
  DIR *b = opendir("/sys/block"); struct dirent *e, *f; if (!b) return 0; int ok = 0;
  while (!ok && (e = readdir(b))) {
    if (strncmp(e->d_name, "mmcblk", 6) || strstr(e->d_name, "boot") || strstr(e->d_name, "rpmb")) continue;
    char bd[300]; snprintf(bd, sizeof bd, "/sys/block/%s", e->d_name); DIR *d = opendir(bd); if (!d) continue;
    while ((f = readdir(d))) {
      if (strncmp(f->d_name, e->d_name, strlen(e->d_name)) || !strchr(f->d_name + strlen(e->d_name), 'p')) continue;
      char p[700], u[1024]; snprintf(p, sizeof p, "%s/%s/uevent", bd, f->d_name);
      if (leer_arch(p, u, sizeof u) <= 0) continue;
      char *q = strstr(u, "PARTNAME="); if (!q) continue; q += 9; char *z = strchr(q, '\n'); if (z) *z = 0;
      if (!strcasecmp(q, nombre)) { snprintf(dev, n, "/dev/%s", f->d_name); ok = 1; break; }
    }
    closedir(d);
    if (!ok) { int i = gpt_indice(e->d_name, nombre); if (i > 0) { snprintf(dev, n, "/dev/%sp%d", e->d_name, i); ok = 1; } }
  }
  closedir(b);
  if (ok) {   // por si la base no creo el nodo del dispositivo
    struct stat st; if (stat(dev, &st) != 0) {
      char p[300], v[32]; snprintf(p, sizeof p, "/sys/class/block/%s/dev", dev + 5);
      int ma, mi; if (leer_arch(p, v, sizeof v) > 0 && sscanf(v, "%d:%d", &ma, &mi) == 2) mknod(dev, S_IFBLK | 0600, makedev(ma, mi));
    }
  }
  return ok;
}

int memoria_iniciar(void) {
  if (lista >= 0) return lista ? 0 : -1;
  lista = 0;
  if (!montada()) {
    char dev[64]; mkdir("/persist", 0755);
    if (!buscar("CACHE", dev, sizeof dev)) { snprintf(estado, sizeof estado, "no encontré la partición CACHE"); return -1; }
    if (mount(dev, "/persist", "ext4", MS_NOATIME | MS_NODEV | MS_NOSUID, 0) != 0) {
      snprintf(estado, sizeof estado, "no pude montar CACHE: %.40s", strerror(errno)); return -1; }
  }
  mkdir(DIR_TOS, 0700);
  struct statfs s; long libres = statfs("/persist", &s) == 0 ? (long)(s.f_bavail * (unsigned long long)s.f_bsize >> 20) : -1;
  if (access(DIR_TOS, W_OK) != 0) { snprintf(estado, sizeof estado, "CACHE es de solo lectura"); return -1; }
  snprintf(estado, sizeof estado, "CACHE · %ld MB libres", libres);
  lista = 1; return 0;
}
const char *memoria_estado(void) { return estado; }

int memoria_guardar(const char *nombre, const void *d, size_t n) {
  if (lista != 1) return -1;
  char p[160], t[170]; snprintf(p, sizeof p, DIR_TOS "/%s", nombre); snprintf(t, sizeof t, "%s.tmp", p);
  int fd = open(t, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600); if (fd < 0) return -1;
  size_t h = 0; while (h < n) { ssize_t w = write(fd, (const char *)d + h, n - h); if (w <= 0) { close(fd); unlink(t); return -1; } h += w; }
  fsync(fd); close(fd);
  return rename(t, p);
}
int memoria_leer(const char *nombre, char *d, size_t max, time_t *cuando) {
  if (lista != 1) return -1;
  char p[160]; snprintf(p, sizeof p, DIR_TOS "/%s", nombre);
  struct stat st; if (stat(p, &st) != 0) return -1; if (cuando) *cuando = st.st_mtime;
  return leer_arch(p, d, (int)max);
}
