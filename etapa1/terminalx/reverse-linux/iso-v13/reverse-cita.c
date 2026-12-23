// reverse-cita ORIGEN DESTINO [sha256]
// Copia un archivo de la ISO al QSSD sin mover sus bytes. Las páginas del archivo que Linux leyó
// de la ISO siguen siendo, en la RAM de la máquina, citas de la ISO; al escribirlas tal cual en el
// disco (O_DIRECT desde el mapa del archivo) el QSSD guarda la cita de cada bloque (64 bytes) y no
// el bloque. En otra máquina, o si algo falla, es una copia normal con el mismo resultado.
// Con "sha256" de tercer argumento, Laplace calcula de paso el SHA-256 del archivo sobre esas mismas
// páginas (CPUID LPX1, op 4) y lo escribe en la salida: se verifica la ISO sin leerla otra vez.
// Sale con 3 si pidieron la suma y esta máquina no tiene Laplace (la copia queda hecha).
//
// reverse-cita --suma ARCHIVO
// Solo la suma SHA-256, sin copiar y sin que el procesador del invitado toque un byte: el archivo
// se lee directo (O_DIRECT) a un búfer, cuyas páginas quedan como citas de la ISO, y Laplace las
// suma leyendo de la ISO. Así se verifica la ISO una vez por versión.
//
// reverse-cita --lazo /dev/loopN ARCHIVO
// Presenta ARCHIVO como disco de solo lectura con lectura directa: cada página que Linux lee del
// sistema llega del medio a su sitio final sin pasar por una segunda copia en la RAM del invitado,
// y en la RAM de la máquina queda como cita de la ISO. Así arranca el sistema desde la ISO, sin
// instalarlo. Escribe "directo" o "normal" según lo que aceptó el kernel.
#define _GNU_SOURCE
#include <cpuid.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <linux/loop.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define LPX1 0x4c505831u
#define BLOQUE 65536u
static unsigned char salida[4096] __attribute__((aligned(4096)));
static unsigned laplace_tiene(void) {
  unsigned a, b, c, d;
  __cpuid_count(LPX1, 0, a, b, c, d);
  return a == LPX1 && b == 1 && c == BLOQUE ? d : 0;
}
// Una llamada de la suma: hasta 64 KiB ya presentes en RAM. Devuelve 0 si Laplace la aceptó.
static int laplace_suma(unsigned op, unsigned* mango, const unsigned char* datos, unsigned n, unsigned* d) {
  unsigned a, b, c;
  for (int intento = 0;; ++intento) {
    *(volatile unsigned char*)salida = 0;
    if (intento) {  // solo si Laplace no encontró una página: leerla la trae (y deja de ser cita)
      for (unsigned i = 0; i < n; i += 4096) (void)*(volatile const unsigned char*)(datos + i);
      if (n) (void)*(volatile const unsigned char*)(datos + n - 1);
    }
    a = LPX1; b = *mango; c = op; *d = n;
    __asm__ volatile("cpuid" : "+a"(a), "+b"(b), "+c"(c), "+d"(*d) : "S"(datos), "D"(salida) : "memory");
    if (a != 2 || intento >= 2) break;
  }
  *mango = b;
  return a == LPX1 ? 0 : 1;
}

static int fallo(const char* que) { fprintf(stderr, "reverse-cita: %s: %s\n", que, strerror(errno)); return 1; }

static int solo_suma(const char* archivo) {
  if (!(laplace_tiene() & (1u << 4))) return 3;
  int directo = 1, fd = open(archivo, O_RDONLY | O_DIRECT);
  if (fd < 0) { directo = 0; fd = open(archivo, O_RDONLY); }
  if (fd < 0) return fallo(archivo);
  const size_t tramo = 4u << 20;
  unsigned char* bufer;
  if (posix_memalign((void**)&bufer, 4096, tramo)) return fallo("memoria");
  memset(bufer, 0, tramo);  // las páginas del búfer existen antes de la primera lectura
  unsigned mango = 0, d = 0;
  for (;;) {
    ssize_t r = read(fd, bufer, tramo);
    if (r < 0 && errno == EINTR) continue;
    if (r < 0 && directo && errno == EINVAL) {  // este medio no admite O_DIRECT
      const off_t aqui = lseek(fd, 0, SEEK_CUR);
      close(fd);
      if ((fd = open(archivo, O_RDONLY)) < 0 || lseek(fd, aqui, SEEK_SET) < 0) return fallo(archivo);
      directo = 0;
      continue;
    }
    if (r < 0) return fallo("leer");
    if (r == 0) break;
    for (ssize_t i = 0; i < r; i += BLOQUE) {
      const unsigned parte = r - i < (ssize_t)BLOQUE ? (unsigned)(r - i) : BLOQUE;
      if (laplace_suma(4, &mango, bufer + i, parte, &d) || !mango || d) return 3;
    }
  }
  if (laplace_suma(4 | 0x100, &mango, salida, 0, &d) || mango || d != 32) return 3;
  for (unsigned i = 0; i < 32; ++i) printf("%02x", salida[i]);
  printf("\n");
  return 0;
}

static int lazo(const char* dispositivo, const char* archivo) {
  const int fd = open(archivo, O_RDONLY), lo = open(dispositivo, O_RDONLY);
  if (fd < 0) return fallo(archivo);
  if (lo < 0) return fallo(dispositivo);
  if (ioctl(lo, LOOP_SET_FD, fd)) return fallo("LOOP_SET_FD");
  struct loop_info64 info;
  memset(&info, 0, sizeof info);
  info.lo_flags = LO_FLAGS_READ_ONLY;
  strncpy((char*)info.lo_file_name, archivo, LO_NAME_SIZE - 1);
  ioctl(lo, LOOP_SET_STATUS64, &info);
  puts(ioctl(lo, LOOP_SET_DIRECT_IO, 1UL) ? "normal" : "directo");
  return 0;
}

int main(int argc, char** argv) {
  if (argc == 4 && !strcmp(argv[1], "--lazo")) return lazo(argv[2], argv[3]);
  if (argc == 3 && !strcmp(argv[1], "--suma")) return solo_suma(argv[2]);
  if (argc != 3 && !(argc == 4 && !strcmp(argv[3], "sha256"))) {
    fprintf(stderr, "uso: reverse-cita ORIGEN DESTINO [sha256]\n");
    return 2;
  }
  int sumar = argc == 4, sin_laplace = 0;
  unsigned mango = 0, d = 0;
  if (sumar && !(laplace_tiene() & (1u << 4))) { sumar = 0; sin_laplace = 1; }
  const int origen = open(argv[1], O_RDONLY);
  if (origen < 0) return fallo(argv[1]);
  struct stat st;
  if (fstat(origen, &st)) return fallo("fstat");
  const off_t total = st.st_size, pagina = 4096, tramo = 4 << 20;
  const off_t enteras = total / pagina * pagina;
  int destino = open(argv[2], O_WRONLY | O_CREAT | O_TRUNC | O_DIRECT, 0644);
  int directo = destino >= 0;
  if (!directo && (destino = open(argv[2], O_WRONLY | O_CREAT | O_TRUNC, 0644)) < 0) return fallo(argv[2]);
  off_t hecho = 0;
  while (hecho < enteras) {
    const off_t n = enteras - hecho < tramo ? enteras - hecho : tramo;
    void* mapa = mmap(NULL, (size_t)n, PROT_READ, MAP_PRIVATE, origen, hecho);
    if (mapa == MAP_FAILED) return fallo("mmap");
    madvise(mapa, (size_t)n, MADV_SEQUENTIAL);
    madvise(mapa, (size_t)n, MADV_WILLNEED);
    off_t escrito = 0;
    while (escrito < n) {
      const ssize_t w = pwrite(destino, (const char*)mapa + escrito, (size_t)(n - escrito), hecho + escrito);
      if (w < 0 && errno == EINTR) continue;
      if (w < 0 && directo && errno == EINVAL) {  // este disco no admite O_DIRECT: copia normal
        close(destino);
        if ((destino = open(argv[2], O_WRONLY)) < 0) return fallo(argv[2]);
        directo = 0;
        continue;
      }
      if (w <= 0) return fallo("escribir");
      escrito += w;
    }
    // La suma va DESPUÉS de escribir: en cuanto el procesador lee una página citada, la máquina la
    // convierte en página corriente (trae sus bytes) y deja de ser cita. El disco ya guardó la cita.
    for (off_t i = 0; sumar && i < n; i += BLOQUE) {
      const unsigned parte = n - i < (off_t)BLOQUE ? (unsigned)(n - i) : BLOQUE;
      if (laplace_suma(4, &mango, (const unsigned char*)mapa + i, parte, &d) || !mango || d) { sumar = 0; sin_laplace = 1; }
    }
    munmap(mapa, (size_t)n);
    posix_fadvise(origen, hecho, n, POSIX_FADV_DONTNEED);  // la RAM del invitado no retiene el archivo
    hecho += n;
  }
  if (total > enteras) {  // la cola que no llena una página
    char cola[4096];
    const ssize_t r = pread(origen, cola, (size_t)(total - enteras), enteras);
    if (r != total - enteras) return fallo("leer la cola");
    if (sumar && (laplace_suma(4, &mango, (const unsigned char*)cola, (unsigned)r, &d) || !mango || d)) { sumar = 0; sin_laplace = 1; }
    if (directo) { close(destino); if ((destino = open(argv[2], O_WRONLY)) < 0) return fallo(argv[2]); }
    if (pwrite(destino, cola, (size_t)r, enteras) != r) return fallo("escribir la cola");
  }
  if (fsync(destino)) return fallo("fsync");
  close(destino);
  close(origen);
  if (sumar) {
    if (laplace_suma(4 | 0x100, &mango, salida, 0, &d) || mango || d != 32) return 3;
    for (unsigned i = 0; i < 32; ++i) printf("%02x", salida[i]);
    printf("\n");
  }
  return sin_laplace ? 3 : 0;
}
