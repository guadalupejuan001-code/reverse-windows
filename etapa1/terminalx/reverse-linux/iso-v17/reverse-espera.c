/* reverse-espera CARPETA... · duerme sin gastar procesador y escribe una línea cada vez que algo cambia en una de las
   carpetas. Vigila todo el tiempo: lo que cambie mientras quien lo usa atiende otra cosa queda en espera, no se pierde.
   Es para los programas del escritorio que antes miraban cada pocos segundos. Sale con 1 si no pudo vigilar ninguna. */
#include <stdio.h>
#include <sys/inotify.h>
#include <unistd.h>
int main(int n, char **v) {
  int f = inotify_init1(IN_CLOEXEC), ok = 0;
  for (int i = 1; i < n; ++i)
    if (inotify_add_watch(f, v[i], IN_CREATE | IN_DELETE | IN_MOVED_TO | IN_MOVED_FROM | IN_CLOSE_WRITE) >= 0) ok = 1;
    else perror(v[i]);
  if (!ok) return 1;
  char b[4096];
  for (;;) {
    if (read(f, b, sizeof b) <= 0) return 1;
    if (write(1, "\n", 1) != 1) return 0;
  }
}
