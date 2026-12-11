/* tamano: mantiene el tamaño de /dev/ttyS0 igual al de la terminal de Android.
   Pregunta por UDP a la puerta (10.0.2.2:5), que contesta "columnas filas" ahora
   y cada vez que el teléfono gira o cambia la letra. Lo aplica con TIOCSWINSZ:
   el kernel avisa con SIGWINCH a lo que corre en la terminal (vi, top, less).
   uso: tamano [tty]     (por defecto /dev/ttyS0; se queda en segundo plano) */
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

int main(int argc, char **argv) {
  const char *tty = argc > 1 ? argv[1] : "/dev/ttyS0";
  if (fork() > 0) return 0;  /* se queda en segundo plano */
  setsid();
  int fd = socket(AF_INET, SOCK_DGRAM, 0);
  if (fd < 0) return 1;
  struct sockaddr_in gw = {0};
  gw.sin_family = AF_INET;
  gw.sin_port = htons(5);
  gw.sin_addr.s_addr = htonl(0x0a000202);
  if (connect(fd, (struct sockaddr *)&gw, sizeof gw) < 0) return 1;
  for (;;) {
    send(fd, "?", 1, 0);  /* (re)suscribirse; la puerta avisa sola cuando cambia */
    struct pollfd p = {fd, POLLIN, 0};
    while (poll(&p, 1, 30000) > 0) {
      char text[64];
      ssize_t n = recv(fd, text, sizeof text - 1, 0);
      if (n <= 0) break;
      text[n] = 0;
      unsigned cols = 0, rows = 0;
      if (sscanf(text, "%u %u", &cols, &rows) != 2 || !cols || !rows) continue;
      int t = open(tty, O_RDWR | O_NOCTTY | O_NONBLOCK);
      if (t < 0) continue;
      struct winsize now, want = {0};
      want.ws_col = (unsigned short)cols;
      want.ws_row = (unsigned short)rows;
      if (ioctl(t, TIOCGWINSZ, &now) < 0 || now.ws_col != want.ws_col || now.ws_row != want.ws_row)
        ioctl(t, TIOCSWINSZ, &want);
      close(t);
    }
  }
}
