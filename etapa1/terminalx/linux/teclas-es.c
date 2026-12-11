/* Terminal-X: letras del español en la consola de la pantalla (tty1).
 * El teclado PS/2 es US; AltGr + tecla da la letra acentuada y Shift+AltGr
 * su mayúscula. La app manda esas combinaciones cuando se teclea á, ñ, ¿...
 * Uso: teclas-es [/dev/ttyN] */
#include <fcntl.h>
#include <linux/kd.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <unistd.h>

static const struct { unsigned char key; unsigned short lower, upper; } map[] = {
  {30, 0x00e1, 0x00c1}, /* a: á Á */
  {18, 0x00e9, 0x00c9}, /* e: é É */
  {23, 0x00ed, 0x00cd}, /* i: í Í */
  {24, 0x00f3, 0x00d3}, /* o: ó Ó */
  {22, 0x00fa, 0x00da}, /* u: ú Ú */
  {49, 0x00f1, 0x00d1}, /* n: ñ Ñ */
  {21, 0x00fc, 0x00dc}, /* y: ü Ü */
  {46, 0x00e7, 0x00c7}, /* c: ç Ç */
  {53, 0x00bf, 0x00bf}, /* /: ¿ */
  {2,  0x00a1, 0x00a1}, /* 1: ¡ */
  {6,  0x20ac, 0x20ac}, /* 5: € */
  {11, 0x00b0, 0x00b0}, /* 0: ° */
};

int main(int argc, char **argv) {
  const char *device = argc > 1 ? argv[1] : "/dev/tty1";
  int fd = open(device, O_RDWR | O_NOCTTY);
  if (fd < 0) { perror(device); return 1; }
  ioctl(fd, KDSKBMODE, K_UNICODE);  /* Unicode keysyms only work in this mode */
  int failed = 0;
  for (unsigned i = 0; i < sizeof map / sizeof map[0]; ++i) {
    for (int table = 2; table <= 3; ++table) {  /* 2: AltGr, 3: Shift+AltGr */
      struct kbentry entry;
      entry.kb_table = (unsigned char)table;
      entry.kb_index = map[i].key;
      entry.kb_value = (unsigned short)((table == 2 ? map[i].lower : map[i].upper) ^ 0xf000);
      if (ioctl(fd, KDSKBENT, &entry) < 0) ++failed;
    }
  }
  close(fd);
  if (failed) fprintf(stderr, "teclas-es: %d entradas no aceptadas\n", failed);
  return failed ? 1 : 0;
}
