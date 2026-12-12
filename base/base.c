// Tablero OS - BASE (PID 1). Se flashea una sola vez con Odin dentro del boot.img.
// 1) prepara el hardware y conecta el WiFi
// 2) pone la hora por internet
// 3) descarga la app del tablero desde GitHub (release/manifest.txt) y la ejecuta
// 4) cada 5 minutos revisa si hay una version nueva; si la nueva falla, vuelve a la anterior
// base-6: memoria permanente en la particion CACHE (/persist). Guarda la ultima app que funciono 60 s y la arranca
//         al encender aunque no haya internet. La hora se guarda en el reloj del telefono (RTC).
#include "hw.c"
#include "../common/gfx.h"
#include "../common/net.h"
#include "mbedtls/sha256.h"

#define REPO_HOST "raw.githubusercontent.com"
#define REPO_PATH "/Thebobs2598/tablero-os/main/release/"
#define BASE_VERSION "base-6"
#include <linux/rtc.h>

static char upd_state[96] = "sin revisar", app_ver[32] = "", bad_ver[32] = "", prev_ver[32] = "";
static pid_t app_pid; static double app_start; static int app_exited, wpa_exited, wpa_status;

static void write_estado(const char *wifi_state) {
  FILE *f = fopen("/tmp/estado.txt.new", "w"); if (!f) return;
  fprintf(f, "base=%s\napp=%s\nwifi=%s\nssid=%s\nip=%s\nrouter=%s\nactualizacion=%s\n", BASE_VERSION, app_ver, wifi_state, WIFI_SSID, ipstr, gwstr, upd_state);
  fclose(f); rename("/tmp/estado.txt.new", "/tmp/estado.txt");
}

static int sha_hex(const unsigned char *d, size_t n, char *out) {
  unsigned char h[32]; mbedtls_sha256_ret(d, n, h, 0);
  for (int i = 0; i < 32; i++) sprintf(out + 2 * i, "%02x", h[i]);
  return 0;
}

static void start_app(const char *ver) {
  char path[64]; snprintf(path, sizeof path, "/tmp/app-%s", ver);
  pid_t p = fork();
  if (p == 0) {
    setsid();
    int o = open("/tmp/app.out", O_WRONLY | O_CREAT | O_TRUNC, 0644); if (o >= 0) { dup2(o, 1); dup2(o, 2); }
    char *argv[] = {path, 0};
#ifndef TABLERO_CLAVE
#define TABLERO_CLAVE ""
#endif
    char *envp[] = {"PATH=/bin", "TZ=UTC+5", "SSL_CERT_FILE=/ssl/cert.pem", "TABLERO_CLAVE=" TABLERO_CLAVE, 0};
    execve(path, argv, envp); _exit(127);
  }
  app_pid = p; app_exited = 0; app_start = now(); snprintf(app_ver, sizeof app_ver, "%s", ver);
  klog("app %s iniciada pid %d", ver, p);
}
static void stop_app(void) {
  if (app_pid <= 0) return;
  kill(app_pid, SIGTERM);
  for (int i = 0; i < 20; i++) { if (waitpid(app_pid, 0, WNOHANG) == app_pid) { app_pid = 0; return; } usleep(100000); }
  kill(app_pid, SIGKILL); waitpid(app_pid, 0, 0); app_pid = 0;
}

// revisa manifest.txt: version=N / sha256=... / archivo=tablero-app
static void check_update(void) {
  unsigned char *b; size_t n; char err[96];
  int code = https_get(REPO_HOST, REPO_PATH "manifest.txt", &b, &n, 4096, err, sizeof err);
  if (code != 200) { if (code < 0) snprintf(upd_state, sizeof upd_state, "error: %.60s", err); else snprintf(upd_state, sizeof upd_state, "manifest HTTP %d", code); free(b); return; }
  char ver[32] = "", sha[80] = "", file[64] = "tablero-app";
  for (char *l = strtok((char *)b, "\n"); l; l = strtok(0, "\n")) {
    sscanf(l, "version=%31s", ver); sscanf(l, "sha256=%79s", sha); sscanf(l, "archivo=%63s", file);
  }
  free(b);
  if (!ver[0] || strlen(sha) != 64) { snprintf(upd_state, sizeof upd_state, "manifest invalido"); return; }
  if (!strcmp(ver, app_ver)) { snprintf(upd_state, sizeof upd_state, "al dia (v%s)", ver); return; }
  if (!strcmp(ver, bad_ver)) { snprintf(upd_state, sizeof upd_state, "v%s fallo, sigo con v%s", ver, app_ver); return; }
  char p[160]; snprintf(p, sizeof p, REPO_PATH "%s", file);
  code = https_get(REPO_HOST, p, &b, &n, 8 << 20, err, sizeof err);
  if (code != 200) { if (code < 0) snprintf(upd_state, sizeof upd_state, "descarga: %.60s", err); else snprintf(upd_state, sizeof upd_state, "descarga HTTP %d", code); free(b); return; }
  char got[65]; sha_hex(b, n, got);
  if (strcmp(got, sha)) { snprintf(upd_state, sizeof upd_state, "v%s descarga corrupta", ver); free(b); return; }
  char path[64]; snprintf(path, sizeof path, "/tmp/app-%s", ver);
  int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0755); write(fd, b, n); close(fd); free(b);
  // conservar solo la version actual como respaldo
  if (prev_ver[0] && strcmp(prev_ver, app_ver)) { char old[64]; snprintf(old, sizeof old, "/tmp/app-%s", prev_ver); unlink(old); }
  snprintf(prev_ver, sizeof prev_ver, "%s", app_ver);
  stop_app(); start_app(ver);
  snprintf(upd_state, sizeof upd_state, "actualizada a v%s", ver);
}

// ---- memoria permanente y reloj del telefono
static int persist_ok; static char persist_ver[32];
static int copiar(const char *de, const char *a, int modo) {
  int i = open(de, O_RDONLY); if (i < 0) return -1;
  char t[200]; snprintf(t, sizeof t, "%s.tmp", a);
  int o = open(t, O_WRONLY | O_CREAT | O_TRUNC, modo); if (o < 0) { close(i); return -1; }
  static char b[65536]; int n, ok = 0;
  while ((n = read(i, b, sizeof b)) > 0) if (write(o, b, n) != n) { ok = -1; break; }
  fsync(o); close(o); close(i);
  if (ok) { unlink(t); return -1; }
  return rename(t, a);
}
static int sha_archivo(const char *p, char *out) {
  int fd = open(p, O_RDONLY); if (fd < 0) return -1;
  mbedtls_sha256_context c; mbedtls_sha256_init(&c); mbedtls_sha256_starts_ret(&c, 0);
  static unsigned char b[65536]; int n; while ((n = read(fd, b, sizeof b)) > 0) mbedtls_sha256_update_ret(&c, b, n);
  close(fd); unsigned char h[32]; mbedtls_sha256_finish_ret(&c, h); mbedtls_sha256_free(&c);
  for (int i = 0; i < 32; i++) sprintf(out + 2 * i, "%02x", h[i]);
  return 0;
}
static void montar_persist(void) {
  char dev[64]; mkdir("/persist", 0755);
  for (int t = 0; t < 10 && !persist_ok; t++) {
    if (find_part("CACHE", dev, sizeof dev) && mount(dev, "/persist", "ext4", MS_NOATIME | MS_NODEV | MS_NOSUID, 0) == 0) persist_ok = 1;
    else usleep(300000);
  }
  if (!persist_ok) { addlog("memoria CACHE no disponible"); return; }
  mkdir("/persist/tos", 0700); mkdir("/persist/tos/app", 0700);
  addlog("memoria permanente lista");
}
// guarda la app que esta corriendo (ya funciono 60 s) para poder arrancar sin internet
static void guardar_app(void) {
  if (!persist_ok || !app_ver[0] || !strcmp(persist_ver, app_ver)) return;
  char de[64], sha[65]; snprintf(de, sizeof de, "/tmp/app-%s", app_ver);
  if (sha_archivo(de, sha) || copiar(de, "/persist/tos/app/tablero-app", 0700)) { addlog("no pude guardar la app"); snprintf(persist_ver, sizeof persist_ver, "%s", app_ver); return; }
  FILE *f = fopen("/persist/tos/app/version.txt.tmp", "w");
  if (f) { fprintf(f, "version=%s\nsha256=%s\n", app_ver, sha); fflush(f); fsync(fileno(f)); fclose(f); rename("/persist/tos/app/version.txt.tmp", "/persist/tos/app/version.txt"); }
  snprintf(persist_ver, sizeof persist_ver, "%s", app_ver);
  char m[64]; snprintf(m, sizeof m, "app v%s guardada en memoria", app_ver); addlog(m);
}
// arranca la app guardada (verificando su sha256) sin esperar al WiFi
static int arrancar_guardada(void) {
  if (!persist_ok) return 0;
  char ver[32] = "", sha[80] = "", l[128], got[65];
  FILE *f = fopen("/persist/tos/app/version.txt", "r"); if (!f) return 0;
  while (fgets(l, sizeof l, f)) { sscanf(l, "version=%31s", ver); sscanf(l, "sha256=%79s", sha); }
  fclose(f);
  if (!ver[0] || sha_archivo("/persist/tos/app/tablero-app", got) || strcmp(got, sha)) { addlog("app guardada dañada"); return 0; }
  char a[64]; snprintf(a, sizeof a, "/tmp/app-%s", ver);
  if (copiar("/persist/tos/app/tablero-app", a, 0755)) return 0;
  snprintf(persist_ver, sizeof persist_ver, "%s", ver);
  start_app(ver); snprintf(l, sizeof l, "app v%s desde la memoria", ver); addlog(l);
  return 1;
}
static void rtc_a_sistema(void) {   // al encender, si la hora del sistema es vieja, usar la del reloj del telefono
  if (time(0) > 1700000000) return;
  int fd = open("/dev/rtc0", O_RDONLY); if (fd < 0) return;
  struct rtc_time r; if (ioctl(fd, RTC_RD_TIME, &r) == 0) {
    struct tm tm = {0}; tm.tm_sec = r.tm_sec; tm.tm_min = r.tm_min; tm.tm_hour = r.tm_hour; tm.tm_mday = r.tm_mday; tm.tm_mon = r.tm_mon; tm.tm_year = r.tm_year;
    time_t t = timegm(&tm); if (t > 1700000000) { struct timeval tv = {t, 0}; settimeofday(&tv, 0); addlog("hora tomada del reloj interno"); }
  }
  close(fd);
}
static void sistema_a_rtc(void) {   // despues de poner la hora por internet, guardarla en el reloj del telefono
  int fd = open("/dev/rtc0", O_RDWR); if (fd < 0) return;
  time_t t = time(0); struct tm tm; gmtime_r(&t, &tm);
  struct rtc_time r = {0}; r.tm_sec = tm.tm_sec; r.tm_min = tm.tm_min; r.tm_hour = tm.tm_hour; r.tm_mday = tm.tm_mday; r.tm_mon = tm.tm_mon; r.tm_year = tm.tm_year;
  ioctl(fd, RTC_SET_TIME, &r); close(fd);
}

// pantalla propia de la base (cuando no hay app corriendo)
static void draw_base(const char *st, double t0) {
  gfx_clear(0, 0, 0);
  text(20, 16, F_BIG, 80, 200, 255, "TABLERO OS");
  text(20, 54, F_SML, 140, 140, 140, BASE_VERSION);
  text(20, 84, F_SML, 255, 200, 60, st);
  char line[128]; int y = 120;
  if (ipstr[0]) { snprintf(line, sizeof line, "IP %s", ipstr); text(20, y, F_SML, 220, 220, 220, line); }
  y += 24; snprintf(line, sizeof line, "Actualizacion: %.36s", upd_state); text(20, y, F_SML, 220, 220, 220, line);
  y = H - 22 * NLOG - 50; text(20, y - 22, F_SML, 255, 200, 80, "Registro:");
  for (int i = 0; i < nlog; i++) text(20, y + i * 22, F_SML, 170, 170, 170, logl[i]);
  snprintf(line, sizeof line, "%lus", (unsigned long)(now() - t0)); text(20, H - 30, F_SML, 255, 255, 255, line);
  gfx_flip();
}

int main(void) {
  mkdir("/proc", 0755); mkdir("/sys", 0755); mkdir("/dev", 0755); mkdir("/tmp", 0755);
  mount("proc", "/proc", "proc", 0, 0); mount("sysfs", "/sys", "sysfs", 0, 0);
  mount("tmpfs", "/dev", "tmpfs", 0, "mode=0755"); mount("tmpfs", "/tmp", "tmpfs", 0, 0);
  mkdir("/dev/input", 0755); mkdir("/dev/graphics", 0755); mkdir("/dev/log", 0755); mkdir("/dev/socket", 0755);
  mknod("/dev/kmsg", S_IFCHR | 0600, makedev(1, 11)); mknod("/dev/null", S_IFCHR | 0666, makedev(1, 3));
  mknod("/dev/urandom", S_IFCHR | 0666, makedev(1, 9)); mknod("/dev/random", S_IFCHR | 0666, makedev(1, 8));
  { int n = open("/dev/null", O_RDWR); while (n >= 0 && n < 2) n = dup(n); }  // fds 0,1,2 validos
  populate_dev();
  signal(SIGPIPE, SIG_IGN);
  if (gfx_open() < 0) for (;;) sleep(60);
  gfx_backlight(60);
  double t0 = now();
  draw_base("Buscando la memoria interna...", t0);

  char err[128];
  mkdir("/system", 0755); mkdir("/efs", 0755); mkdir("/productinfo", 0755); mkdir("/data", 0755);
  int sys_ok = mount_ro("SYSTEM", "/system", err, sizeof err);
  addlog(sys_ok ? "system montado (solo lectura)" : err);
  if (!mount_ro("efs", "/efs", err, sizeof err)) addlog(err);
  mount("tmpfs", "/data", "tmpfs", 0, 0); mkdir("/data/misc", 0755); mkdir("/data/misc/wifi", 0755);
  populate_dev();
  mknod_from("/sys/class/rtc/rtc0", "rtc0", 0);
  rtc_a_sistema();
  montar_persist();
  arrancar_guardada();   // sin internet tambien hay tablero; si hay una version nueva, llega en la primera revision

  int stage = 0, calib_done = 0, wpa_tries = 0; double ts = t0, tupd = 0, tstat = 0; char st[96] = "Iniciando", tmp[4096];
  if (sys_ok) { start_download(); stage = 1; strcpy(st, "Cargando firmware WiFi"); }
  for (;;) {
    poll_android_log(); read_dlout();
    for (int i = 0; i < nlog; i++) if (strstr(logl[i], "end download calibration")) calib_done = 1;
    double t = now();
    if (stage == 1 && ((dl_finished && calib_done) || t - ts > 40)) {
      int r = insmod("/lib/modules/sprdwl.ko", ""); snprintf(tmp, 64, "insmod sprdwl: %s", r ? strerror(-r) : "OK"); addlog(tmp);
      stage = 2; ts = t; strcpy(st, "Esperando wlan0");
    }
    if (stage == 2) {
      if (access("/sys/class/net/wlan0", F_OK) == 0) { sleep(1); read_mac(); ifup("wlan0"); start_wpa(); addlog("wpa_supplicant iniciado"); stage = 3; ts = t; strcpy(st, "Conectando al WiFi"); }
      else if (t - ts > 15) { addlog("wlan0 no aparecio"); stage = 99; strcpy(st, "WiFi no disponible"); }
    }
    if (stage == 3 && t - ts > 2) {
      if (!wpa_exited && wpa_cmd("STATUS", tmp, sizeof tmp) > 0) {
        if (strstr(tmp, "wpa_state=COMPLETED")) { addlog("conectado al WiFi"); stage = 4; strcpy(st, "Pidiendo IP"); wpa_tries = 0; }
        else { char *w = strstr(tmp, "wpa_state="); if (w) { char *z = strchr(w, '\n'); if (z) *z = 0; snprintf(st, sizeof st, "WiFi: %.40s", w + 10); } }
        if (stage == 3 && t - ts > 60) { addlog("sin conexion en 60 s, reintento"); wpa_exited = 1; }
      } else if (wpa_exited || t - ts > 20) {
        // wpa_supplicant se cerro o no responde: mostrar por que y reiniciarlo
        // buscar en la salida de wpa_supplicant la ultima linea con un error
        char o[600]; o[0] = 0; {
          int fd = open("/tmp/wpa.out", O_RDONLY); static char big[16384]; int nb = 0;
          if (fd >= 0) { nb = read(fd, big, sizeof big - 1); close(fd); } if (nb < 0) nb = 0; big[nb] = 0;
          char *best = 0, *p = big;
          while (p && *p) { char *e = strchr(p, '\n'); if (e) *e = 0;
            if (strcasestr(p, "fail") || strcasestr(p, "could not") || strcasestr(p, "error") || strcasestr(p, "invalid") || strcasestr(p, "unknown")) best = p;
            if (!e) break; p = e + 1; }
          if (best) { snprintf(tmp, 64, "%.46s", best); addlog(tmp); if (strlen(best) > 46) { snprintf(tmp, 64, "%.46s", best + 46); addlog(tmp); } }
        }
        if (wpa_exited) snprintf(tmp, 64, "wpa se cerro: %s %d (intento %d)", WIFSIGNALED(wpa_status) ? "senal" : "codigo",
                                 WIFSIGNALED(wpa_status) ? WTERMSIG(wpa_status) : WEXITSTATUS(wpa_status), wpa_tries + 1);
        else snprintf(tmp, 64, "wpa_supplicant no responde (intento %d)", wpa_tries + 1);
        addlog(tmp);
        char *l = o + strlen(o); int k = 0; while (l > o && k < 2) { l--; if (*l == '\n') { k++; if (k < 2) *l = 0; } }
        if (*l == '\n') l++;
        if (l[0]) { char a[48]; snprintf(a, sizeof a, "%.46s", l); addlog(a); }
        if (wpa_pid > 0) { kill(wpa_pid, SIGKILL); }
        if (wpa_fd >= 0) { close(wpa_fd); wpa_fd = -1; }
        unlink("/tmp/wpa/wlan0");
        sleep(wpa_tries < 3 ? 3 : 10); ifup("wlan0"); wpa_exited = 0; wpa_tries++; wpa_tries_global = wpa_tries; wpa_debug = 0;
        start_wpa(); ts = now(); strcpy(st, "Conectando al WiFi");
      }
    }
    if (stage == 4) {
      int r = dhcp();
      if (r == 0) { snprintf(tmp, 64, "IP %s", ipstr); addlog(tmp); stage = 5; strcpy(st, "Poniendo la hora"); }
      else { snprintf(tmp, 64, "DHCP fallo (%d)", r); addlog(tmp); stage = 3; ts = t; }
    }
    if (stage == 5) {
      if (net_sync_time() == 0) { addlog("hora sincronizada"); sistema_a_rtc(); stage = 6; strcpy(st, "Buscando la app"); tupd = 0; }
      else { static int fallos; if (++fallos <= 3 || fallos % 12 == 0) addlog("no pude obtener la hora"); sleep(5); }
    }
    // supervisar la app
    if (app_pid > 0) {
      if (app_exited) { app_exited = 0;
        app_pid = 0; double ran = t - app_start;
        snprintf(tmp, 96, "app v%s termino tras %.0f s", app_ver, ran); addlog(tmp);
        if (ran < 60 && prev_ver[0] && strcmp(prev_ver, app_ver)) {
          snprintf(bad_ver, sizeof bad_ver, "%s", app_ver); addlog("vuelvo a la version anterior");
          char v[32]; snprintf(v, sizeof v, "%s", prev_ver); start_app(v);
        } else { sleep(3); char v[32]; snprintf(v, sizeof v, "%s", app_ver); if (v[0]) start_app(v); }
      }
    }
    if (app_pid > 0 && t - app_start > 60) guardar_app();
    if (stage >= 6 && (tupd == 0 || t - tupd > 300)) { tupd = t; check_update(); addlog(upd_state); }
    if (stage >= 6 && wpa_exited) { addlog("wpa_supplicant se cerro"); stage = 3; ts = t; }
    if (stage >= 6 && wpa_fd >= 0 && t - tstat > 30) { // si se cae el WiFi, volver a pedir IP al reconectar
      tstat = t;
      if (wpa_cmd("STATUS", tmp, sizeof tmp) > 0 && !strstr(tmp, "wpa_state=COMPLETED")) { addlog("WiFi desconectado"); stage = 3; ts = t; }
    }
    write_estado(stage >= 6 ? "conectado" : st);
    if (app_pid <= 0) draw_base(st, t0);
    usleep(app_pid > 0 ? 500000 : 200000);
    pid_t w; int wst; while ((w = waitpid(-1, &wst, WNOHANG)) > 0) { if (w == app_pid) app_exited = 1; if (w == wpa_pid) { wpa_exited = 1; wpa_pid = 0; wpa_status = wst; } }
  }
}
