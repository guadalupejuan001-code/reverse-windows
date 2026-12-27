// Dibuja al azar iconos, sombras y bordes repetidos; vuelca los puntos. Con y sin la memoria debe salir lo mismo.
#include <cairo-xlib.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
static unsigned s; static unsigned az(unsigned n) { s = s * 1664525u + 1013904223u; return (s >> 8) % n; }
static void llena(cairo_surface_t* i) { unsigned char* p = cairo_image_surface_get_data(i); int st = cairo_image_surface_get_stride(i), h = cairo_image_surface_get_height(i), w = cairo_image_surface_get_width(i), f = cairo_image_surface_get_format(i);
  for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) if (f == CAIRO_FORMAT_A8) p[y * st + x] = az(256); else { unsigned a = az(3) ? az(256) : 255; ((unsigned*)(p + y * st))[x] = a << 24 | az(a + 1) << 16 | az(a + 1) << 8 | az(a + 1); } cairo_surface_mark_dirty(i); }
int main(int c, char** v) { s = atoi(v[1]); int vueltas = atoi(v[2]); for (int otra = 0; otra < 1; ++otra) { Display* d = XOpenDisplay(0); int W = 700, H = 500; Pixmap p = XCreatePixmap(d, DefaultRootWindow(d), W, H, DefaultDepth(d, 0));
  cairo_surface_t* t = cairo_xlib_surface_create(d, p, DefaultVisual(d, 0), W, H); cairo_t* q = cairo_create(t); cairo_set_source_rgb(q, 1, 1, 1); cairo_paint(q); cairo_surface_t* im[12];
  for (int i = 0; i < 12; ++i) { im[i] = cairo_image_surface_create(i % 3 == 0 ? CAIRO_FORMAT_A8 : i % 3 == 1 ? CAIRO_FORMAT_ARGB32 : CAIRO_FORMAT_RGB24, 1 + az(i == 5 ? 1100 : 60), 1 + az(i == 5 ? 20 : i == 7 ? 300 : 60)); if (i > 8) cairo_surface_set_device_offset(im[i], (int)az(30) - 15, (int)az(30) - 15); llena(im[i]); }
  static const cairo_operator_t ops[] = {CAIRO_OPERATOR_OVER, CAIRO_OPERATOR_OVER, CAIRO_OPERATOR_OVER, CAIRO_OPERATOR_SOURCE, CAIRO_OPERATOR_ADD, CAIRO_OPERATOR_IN, CAIRO_OPERATOR_DEST_OUT, CAIRO_OPERATOR_CLEAR};
  for (int i = 0; i < vueltas; ++i) { cairo_save(q); int n = az(12); double x = az(W), y = az(H); if (!az(4)) { cairo_rectangle(q, az(W), az(H), az(300), az(300)); cairo_clip(q); } if (!az(3)) cairo_set_operator(q, ops[az(8)]);
    if (cairo_get_operator(q) == CAIRO_OPERATOR_IN) { cairo_rectangle(q, x, y, 80, 80); cairo_clip(q); }
    switch (az(8)) { case 0: llena(im[n]); /* cambia: no debe salir la vieja */ break;
      case 1: case 2: cairo_set_source_surface(q, im[n], x, y); if (!az(3)) cairo_pattern_set_extend(cairo_get_source(q), CAIRO_EXTEND_REPEAT), cairo_rectangle(q, x, y, 90, 70), cairo_fill(q); else cairo_paint(q); break;
      case 6: { cairo_pattern_t* m = cairo_pattern_create_for_surface(im[n]); cairo_matrix_t z; cairo_matrix_init_translate(&z, -x, -y); cairo_pattern_set_matrix(m, &z); cairo_pattern_set_extend(m, az(2) ? CAIRO_EXTEND_REPEAT : CAIRO_EXTEND_REFLECT); cairo_set_source(q, m); cairo_pattern_destroy(m); cairo_rectangle(q, x, y, 130, 95); cairo_fill(q); break; }
      case 3: cairo_set_source_rgba(q, az(9) / 8., az(9) / 8., az(9) / 8., az(9) / 8.); cairo_mask_surface(q, im[n], x, y); break;
      case 4: { cairo_pattern_t* m = cairo_pattern_create_for_surface(im[n]); cairo_matrix_t z; cairo_matrix_init(&z, az(2) ? 1 : -1, 0, 0, az(2) ? 1 : -1, az(2) ? -x : x + 20, az(2) ? -y : y + 20); cairo_pattern_set_matrix(m, &z); cairo_pattern_set_filter(m, CAIRO_FILTER_NEAREST); cairo_set_source_rgb(q, .2, .3, .9); cairo_mask(q, m); cairo_pattern_destroy(m); break; }
      default: { int k = az(4); double w = 20 + 13 * k, h = 14 + 9 * k, r = 4 + k + (az(5) ? 0 : .37); if (az(2)) cairo_set_source_rgba(q, .1, .5 , az(5) / 4., .6); else cairo_set_source_surface(q, im[n], x - 3, y - 2); double a = x + (az(6) ? 0 : .25);
        cairo_new_path(q); cairo_arc(q, a + w - r, y + r, r, -M_PI / 2, 0); cairo_arc(q, a + w - r, y + h - r, r, 0, M_PI / 2); cairo_arc(q, a + r, y + h - r, r, M_PI / 2, M_PI); cairo_arc(q, a + r, y + r, r, M_PI, 1.5 * M_PI); cairo_close_path(q); if (az(3)) cairo_fill(q); else cairo_set_line_width(q, 1 + az(3)), cairo_stroke(q); } }
    cairo_restore(q); if (cairo_status(q)) { printf("estado %s\n", cairo_status_to_string(cairo_status(q))); return 3; } }
  cairo_surface_flush(t); XImage* i = XGetImage(d, p, 0, 0, W, H, AllPlanes, ZPixmap); for (int z = 3; z < i->bytes_per_line * H; z += 4) i->data[z] = 0; /* relleno, no se ve */ FILE* o = fopen(v[3], otra ? "ab" : "wb"); fwrite(i->data, 1, (size_t)i->bytes_per_line * H, o); fclose(o); XDestroyImage(i);
  for (int k = 0; k < 12; ++k) cairo_surface_destroy(im[k]); cairo_destroy(q); cairo_surface_destroy(t); XFreePixmap(d, p); XCloseDisplay(d); } return 0; }
