/* tono: toca un pitido por /dev/dsp (OSS sobre ALSA, virtio-snd).
   uso: tono [hercios] [segundos]      por defecto 440 Hz, 1 s */
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/soundcard.h>
#include <unistd.h>

int main(int argc, char **argv) {
  double hz = argc > 1 ? atof(argv[1]) : 440.0, seconds = argc > 2 ? atof(argv[2]) : 1.0;
  int fd = open("/dev/dsp", O_WRONLY);
  if (fd < 0) { perror("tono: /dev/dsp"); return 1; }
  int format = AFMT_S16_LE, channels = 2, rate = 48000;
  if (ioctl(fd, SNDCTL_DSP_SETFMT, &format) < 0 || ioctl(fd, SNDCTL_DSP_CHANNELS, &channels) < 0 ||
      ioctl(fd, SNDCTL_DSP_SPEED, &rate) < 0) { perror("tono: formato"); return 1; }
  printf("tono: %.0f Hz, %.1f s, %d Hz %d canales\n", hz, seconds, rate, channels);
  fflush(stdout);
  long frames = (long)(seconds * rate), done = 0;
  short block[2 * 1024];
  while (done < frames) {
    int n = frames - done < 1024 ? (int)(frames - done) : 1024;
    for (int i = 0; i < n; ++i) {
      short v = (short)(12000 * sin(2 * M_PI * hz * (double)(done + i) / rate));
      block[2 * i] = block[2 * i + 1] = v;
    }
    if (write(fd, block, (size_t)n * 4) != (ssize_t)n * 4) { perror("tono: write"); return 1; }
    done += n;
  }
  ioctl(fd, SNDCTL_DSP_SYNC, 0);
  close(fd);
  printf("tono listo: %ld muestras\n", done);
  return 0;
}
