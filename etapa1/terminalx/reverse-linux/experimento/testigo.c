// Testigo: cada segundo mide, durante 30 ms, cuánto tarda el servidor en algo que no es la máquina: una vuelta de sólo
// registros (reloj del chip y robo de tiempo) y un salto al azar por 1, 24 y 128 MiB (cachés y memoria compartidas).
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <stdint.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_REALTIME, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static uint32_t* ring(size_t n) {
  uint32_t* p = malloc(n * 64), *order = malloc(n * 4); uint64_t s = 88172645463325252ULL;
  for (size_t i = 0; i < n; ++i) order[i] = i;
  for (size_t i = n - 1; i; --i) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; size_t j = s % i; uint32_t t = order[i]; order[i] = order[j]; order[j] = t; }
  for (size_t i = 0; i < n; ++i) p[order[i] * 16] = order[(i + 1) % n];
  free(order); return p;
}
int main(void) {
  size_t n[3] = {1u << 14, 3u << 17, 1u << 21}; uint32_t* p[3]; for (int i = 0; i < 3; ++i) p[i] = ring(n[i]);
  volatile uint64_t sink = 0; uint32_t at[3] = {0};
  for (;;) {
    double t0 = now(); uint64_t x = 1; for (int i = 0; i < 6000000; ++i) x = x * 3 + 1; sink += x;
    double t1 = now(); double r[3]; int c[3] = {400000, 100000, 60000};
    for (int k = 0; k < 3; ++k) { double a = now(); uint32_t v = at[k]; for (int i = 0; i < c[k]; ++i) v = p[k][v * 16]; at[k] = v; r[k] = (now() - a) * 1e9 / c[k]; }
    printf("%.2f cuenta %.3f ns 1M %.1f 24M %.1f 128M %.1f\n", t0, (t1 - t0) * 1e9 / 6e6, r[0], r[1], r[2]); fflush(stdout);
    struct timespec z = {1, 0}; nanosleep(&z, 0);
  }
}
