// desparsear: convierte un system.img "sparse" de Android en una imagen ext4 normal
// que 7-Zip puede abrir. Uso: arrastra system.img encima de desparsear.exe,
// o en consola: desparsear system.img system_ext4.img
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#ifndef _WIN32
#define _fseeki64 fseeko
#endif

#pragma pack(push, 1)
typedef struct { uint32_t magic; uint16_t major, minor, file_hdr_sz, chunk_hdr_sz; uint32_t blk_sz, total_blks, total_chunks, crc; } shdr;
typedef struct { uint16_t type, reserved; uint32_t chunk_sz, total_sz; } chdr;
#pragma pack(pop)

static void pausa(void) { printf("\nPresiona Enter para cerrar..."); getchar(); }

int main(int argc, char **argv) {
  if (argc < 2) { printf("Arrastra system.img encima de este programa.\n"); pausa(); return 1; }
  char out[4096];
  if (argc >= 3) snprintf(out, sizeof out, "%s", argv[2]);
  else snprintf(out, sizeof out, "%s_ext4.img", argv[1]);
  FILE *in = fopen(argv[1], "rb");
  if (!in) { printf("No pude abrir %s\n", argv[1]); pausa(); return 1; }
  shdr h;
  if (fread(&h, sizeof h, 1, in) != 1 || h.magic != 0xED26FF3A) {
    printf("Este archivo no es una imagen sparse de Android (quizas ya es ext4 normal).\n"); pausa(); return 1;
  }
  _fseeki64(in, h.file_hdr_sz, SEEK_SET);
  FILE *o = fopen(out, "wb");
  if (!o) { printf("No pude crear %s\n", out); pausa(); return 1; }
  size_t bs = h.blk_sz; char *buf = malloc(bs * 256); char *zero = calloc(1, bs);
  printf("Bloques: %u de %zu bytes (%u MB). Convirtiendo...\n", h.total_blks, bs, (unsigned)((uint64_t)h.total_blks * bs >> 20));
  for (uint32_t c = 0; c < h.total_chunks; c++) {
    chdr ch;
    if (fread(&ch, sizeof ch, 1, in) != 1) { printf("Archivo incompleto en el bloque %u\n", c); pausa(); return 1; }
    if (h.chunk_hdr_sz > sizeof ch) _fseeki64(in, h.chunk_hdr_sz - sizeof ch, SEEK_CUR);
    uint64_t n = ch.chunk_sz;
    if (ch.type == 0xCAC1) {            // datos
      while (n) { size_t k = n > 256 ? 256 : (size_t)n;
        if (fread(buf, bs, k, in) != k) { printf("Archivo incompleto\n"); pausa(); return 1; }
        fwrite(buf, bs, k, o); n -= k; }
    } else if (ch.type == 0xCAC2) {     // relleno con un valor
      uint32_t v; fread(&v, 4, 1, in);
      for (size_t i = 0; i < bs / 4; i++) ((uint32_t *)buf)[i] = v;
      while (n--) fwrite(buf, bs, 1, o);
    } else if (ch.type == 0xCAC3) {     // vacio
      while (n--) fwrite(zero, bs, 1, o);
    } else if (ch.type == 0xCAC4) {     // crc
      _fseeki64(in, 4, SEEK_CUR);
    } else { printf("Tipo de bloque desconocido %x\n", ch.type); pausa(); return 1; }
    if (c % 50 == 0) { printf("\r%u%%", (unsigned)((uint64_t)c * 100 / h.total_chunks)); fflush(stdout); }
  }
  fclose(o); fclose(in);
  printf("\r100%%\nListo: %s\nAhora abrelo con 7-Zip.\n", out);
  pausa();
  return 0;
}
