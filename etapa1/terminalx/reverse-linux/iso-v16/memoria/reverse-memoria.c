// Reverse D Linux: memoria de imagenes y bordes en la grafica.
//
// La libreria con la que pintan los programas GTK (cairo) sube otra vez cada icono y vuelve a calcular con la CPU
// cada borde curvo en CADA pintada, aunque sean identicos a los de antes. Esta pieza se pone delante:
//   - imagen chica repetida: se queda en la grafica y las siguientes veces solo se nombra;
//   - borde repetido (mismos trapecios, corridos puntos enteros): su recorte se queda en la grafica y se reusa.
// Lo que se ve una sola vez no se guarda. Se reconoce por el contenido, no por la direccion: si el programa cambia
// la imagen, cambia su huella y se sube de nuevo. Si algo no encaja, se llama a la funcion original tal cual.
#define _GNU_SOURCE
#include <X11/Xlibint.h>
#include <X11/extensions/Xrender.h>
#include <cairo-xlib.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#undef min
#undef max

typedef struct { uint64_t a, b; } Huella;
static uint64_t giro(uint64_t x, int r) { return x << r | x >> (64 - r); }
static void mezcla(Huella* h, const void* p, size_t n) {
  const uint8_t* c = p; uint64_t a = h->a, b = h->b;
  while (n) { uint64_t v = 0; const size_t k = n < 8 ? n : 8; memcpy(&v, c, k); c += k; n -= k;
    a = giro(a ^ v, 27) * 0x9E3779B97F4A7C15ull + 0x52DCE729; b = giro(b + v, 31) * 0xC2B2AE3D27D4EB4Full ^ a; }
  h->a = a; h->b = b;
}
static Huella cierra(Huella h) { h.a ^= h.a >> 29; h.a *= 0xBF58476D1CE4E5B9ull; h.a ^= h.a >> 32; h.b ^= h.b >> 31; h.b *= 0x94D049BB133111EBull; h.b ^= h.b >> 29; return h; }

// Tabla fija: 1024 grupos de 4. En cada grupo sale lo que lleva mas tiempo sin usarse.
enum { GRUPOS = 1024, VIAS = 4, LADO = 4096, AREA = 256 * 256 };   // "chica" se mide por area: Writer usa tiras de 1024 x 6
typedef struct { Huella h; uint64_t uso; void* duenio; cairo_surface_t* imagen; Pixmap borde_p; Picture borde; } Casilla;
static Casilla imagenes[GRUPOS][VIAS], bordes[GRUPOS][VIAS];
static uint64_t reloj_, vistas, imagen_guardada, imagen_reusada, borde_guardado, borde_reusado; static pthread_mutex_t llave = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
static size_t guardado; enum { TOPE = 48u << 20 };   // bytes que esta memoria puede ocupar en la grafica por programa

// Las funciones de verdad se piden a la libreria que el programa YA tiene cargada (aunque la cargara a escondidas,
// como hacen los navegadores). Asi esta pieza no arrastra ninguna libreria a los programas que no pintan.
static __typeof__(XAddExtension)* r_XAddExtension;
static __typeof__(XAddToExtensionList)* r_XAddToExtensionList;
static __typeof__(XCreatePixmap)* r_XCreatePixmap;
static __typeof__(XESetCloseDisplay)* r_XESetCloseDisplay;
static __typeof__(XFreePixmap)* r_XFreePixmap;
static __typeof__(XRenderComposite)* r_XRenderComposite;
static __typeof__(XRenderCompositeTrapezoids)* r_XRenderCompositeTrapezoids;
static __typeof__(XRenderCreatePicture)* r_XRenderCreatePicture;
static __typeof__(XRenderCreateSolidFill)* r_XRenderCreateSolidFill;
static __typeof__(XRenderFillRectangle)* r_XRenderFillRectangle;
static __typeof__(XRenderFreePicture)* r_XRenderFreePicture;
static __typeof__(cairo_create)* r_cairo_create;
static __typeof__(cairo_destroy)* r_cairo_destroy;
static __typeof__(cairo_device_status)* r_cairo_device_status;
static __typeof__(cairo_get_group_target)* r_cairo_get_group_target;
static __typeof__(cairo_image_surface_get_data)* r_cairo_image_surface_get_data;
static __typeof__(cairo_image_surface_get_format)* r_cairo_image_surface_get_format;
static __typeof__(cairo_image_surface_get_height)* r_cairo_image_surface_get_height;
static __typeof__(cairo_image_surface_get_stride)* r_cairo_image_surface_get_stride;
static __typeof__(cairo_image_surface_get_width)* r_cairo_image_surface_get_width;
static __typeof__(cairo_mask)* r_cairo_mask;
static __typeof__(cairo_mask_surface)* r_cairo_mask_surface;
static __typeof__(cairo_paint)* r_cairo_paint;
static __typeof__(cairo_pattern_create_for_surface)* r_cairo_pattern_create_for_surface;
static __typeof__(cairo_pattern_destroy)* r_cairo_pattern_destroy;
static __typeof__(cairo_pattern_get_extend)* r_cairo_pattern_get_extend;
static __typeof__(cairo_pattern_get_filter)* r_cairo_pattern_get_filter;
static __typeof__(cairo_pattern_get_matrix)* r_cairo_pattern_get_matrix;
static __typeof__(cairo_pattern_get_surface)* r_cairo_pattern_get_surface;
static __typeof__(cairo_pattern_get_type)* r_cairo_pattern_get_type;
static __typeof__(cairo_pattern_set_extend)* r_cairo_pattern_set_extend;
static __typeof__(cairo_pattern_set_filter)* r_cairo_pattern_set_filter;
static __typeof__(cairo_pattern_set_matrix)* r_cairo_pattern_set_matrix;
static __typeof__(cairo_pattern_status)* r_cairo_pattern_status;
static __typeof__(cairo_set_operator)* r_cairo_set_operator;
static __typeof__(cairo_set_source)* r_cairo_set_source;
static __typeof__(cairo_set_source_surface)* r_cairo_set_source_surface;
static __typeof__(cairo_status)* r_cairo_status;
static __typeof__(cairo_surface_create_similar)* r_cairo_surface_create_similar;
static __typeof__(cairo_surface_destroy)* r_cairo_surface_destroy;
static __typeof__(cairo_surface_flush)* r_cairo_surface_flush;
static __typeof__(cairo_surface_get_device)* r_cairo_surface_get_device;
static __typeof__(cairo_surface_get_device_offset)* r_cairo_surface_get_device_offset;
static __typeof__(cairo_surface_get_device_scale)* r_cairo_surface_get_device_scale;
static __typeof__(cairo_surface_get_type)* r_cairo_surface_get_type;
static __typeof__(cairo_surface_reference)* r_cairo_surface_reference;
static __typeof__(cairo_surface_set_device_offset)* r_cairo_surface_set_device_offset;
static __typeof__(cairo_surface_status)* r_cairo_surface_status;
static __typeof__(cairo_xlib_surface_get_height)* r_cairo_xlib_surface_get_height;
static __typeof__(cairo_xlib_surface_get_width)* r_cairo_xlib_surface_get_width;
static __typeof__(XEHeadOfExtensionList)* r_XEHeadOfExtensionList;
static int lista_;
static void busca_todo(void) {
  void *C = dlopen("libcairo.so.2", RTLD_LAZY | RTLD_NOLOAD), *X = dlopen("libX11.so.6", RTLD_LAZY | RTLD_NOLOAD), *R = dlopen("libXrender.so.1", RTLD_LAZY | RTLD_NOLOAD); int n = 0;
#define PIDE(L, nombre) if (!L || !(r_##nombre = (__typeof__(nombre)*)dlsym(L, #nombre))) ++n;
  PIDE(X, XAddExtension)
  PIDE(X, XAddToExtensionList)
  PIDE(X, XCreatePixmap)
  PIDE(X, XESetCloseDisplay)
  PIDE(X, XFreePixmap)
  PIDE(R, XRenderComposite)
  PIDE(R, XRenderCompositeTrapezoids)
  PIDE(R, XRenderCreatePicture)
  PIDE(R, XRenderCreateSolidFill)
  PIDE(R, XRenderFillRectangle)
  PIDE(R, XRenderFreePicture)
  PIDE(C, cairo_create)
  PIDE(C, cairo_destroy)
  PIDE(C, cairo_device_status)
  PIDE(C, cairo_get_group_target)
  PIDE(C, cairo_image_surface_get_data)
  PIDE(C, cairo_image_surface_get_format)
  PIDE(C, cairo_image_surface_get_height)
  PIDE(C, cairo_image_surface_get_stride)
  PIDE(C, cairo_image_surface_get_width)
  PIDE(C, cairo_mask)
  PIDE(C, cairo_mask_surface)
  PIDE(C, cairo_paint)
  PIDE(C, cairo_pattern_create_for_surface)
  PIDE(C, cairo_pattern_destroy)
  PIDE(C, cairo_pattern_get_extend)
  PIDE(C, cairo_pattern_get_filter)
  PIDE(C, cairo_pattern_get_matrix)
  PIDE(C, cairo_pattern_get_surface)
  PIDE(C, cairo_pattern_get_type)
  PIDE(C, cairo_pattern_set_extend)
  PIDE(C, cairo_pattern_set_filter)
  PIDE(C, cairo_pattern_set_matrix)
  PIDE(C, cairo_pattern_status)
  PIDE(C, cairo_set_operator)
  PIDE(C, cairo_set_source)
  PIDE(C, cairo_set_source_surface)
  PIDE(C, cairo_status)
  PIDE(C, cairo_surface_create_similar)
  PIDE(C, cairo_surface_destroy)
  PIDE(C, cairo_surface_flush)
  PIDE(C, cairo_surface_get_device)
  PIDE(C, cairo_surface_get_device_offset)
  PIDE(C, cairo_surface_get_device_scale)
  PIDE(C, cairo_surface_get_type)
  PIDE(C, cairo_surface_reference)
  PIDE(C, cairo_surface_set_device_offset)
  PIDE(C, cairo_surface_status)
  PIDE(C, cairo_xlib_surface_get_height)
  PIDE(C, cairo_xlib_surface_get_width)
  PIDE(X, XEHeadOfExtensionList)
  lista_ = n ? -1 : 1;
}
static pthread_once_t una = PTHREAD_ONCE_INIT;
static int lista(void) { pthread_once(&una, busca_todo); return lista_ == 1; }   // falta algo: se pinta como siempre, sin memoria

static Casilla* busca(Casilla t[GRUPOS][VIAS], Huella h, int* estaba) {
  Casilla *g = t[h.a % GRUPOS], *peor = g;
  for (int i = 0; i < VIAS; ++i) { if (g[i].uso && g[i].h.a == h.a && g[i].h.b == h.b) { g[i].uso = ++reloj_; *estaba = 1; return &g[i]; } if (g[i].uso < peor->uso) peor = &g[i]; }
  *estaba = 0; return peor;
}
static size_t peso(cairo_surface_t* s) { return (size_t)r_cairo_xlib_surface_get_width(s) * r_cairo_xlib_surface_get_height(s) * 4; }

// La gemela de una imagen: la misma, pero ya dentro de la grafica. Devuelve una referencia nueva o NULL si no toca.
static cairo_surface_t* gemela(cairo_t* cr, cairo_surface_t* s) {
  if (!s || r_cairo_surface_get_type(s) != CAIRO_SURFACE_TYPE_IMAGE || r_cairo_surface_status(s)) return NULL;
  cairo_surface_t* d = r_cairo_get_group_target(cr); if (r_cairo_surface_get_type(d) != CAIRO_SURFACE_TYPE_XLIB || r_cairo_surface_status(d)) return NULL;
  const int w = r_cairo_image_surface_get_width(s), h = r_cairo_image_surface_get_height(s), paso = r_cairo_image_surface_get_stride(s); const cairo_format_t fmt = r_cairo_image_surface_get_format(s);
  if (w < 1 || h < 1 || w > LADO || h > LADO || (int64_t)w * h > AREA || (fmt != CAIRO_FORMAT_ARGB32 && fmt != CAIRO_FORMAT_A8 && fmt != CAIRO_FORMAT_RGB24)) return NULL;
  double ex, ey, ox, oy; r_cairo_surface_get_device_scale(s, &ex, &ey); r_cairo_surface_get_device_offset(s, &ox, &oy); if (ex != 1 || ey != 1) return NULL;
  r_cairo_surface_get_device_scale(d, &ex, &ey); if (ex != 1 || ey != 1) return NULL;
  r_cairo_surface_flush(s); const uint8_t* px = r_cairo_image_surface_get_data(s); if (!px) return NULL;
  void* const duenio = r_cairo_surface_get_device(d); const int cab[4] = {w, h, fmt, 1}; Huella k = {0x243F6A8885A308D3ull, 0x13198A2E03707344ull}; mezcla(&k, cab, sizeof cab); mezcla(&k, &duenio, sizeof duenio); mezcla(&k, &ox, sizeof ox); mezcla(&k, &oy, sizeof oy);
  const size_t fila = (size_t)w * (fmt == CAIRO_FORMAT_A8 ? 1 : 4); for (int y = 0; y < h; ++y) mezcla(&k, px + (size_t)y * paso, fila);
  k = cierra(k); cairo_surface_t* r = NULL; int estaba;
  pthread_mutex_lock(&llave); ++vistas; Casilla* c = busca(imagenes, k, &estaba);
  if (!estaba) {   // primera vez: solo se apunta la huella
    if (c->imagen) { guardado -= peso(c->imagen); r_cairo_surface_destroy(c->imagen); }
    memset(c, 0, sizeof *c); c->h = k; c->uso = ++reloj_; c->duenio = duenio;
  } else if (c->imagen && !r_cairo_surface_status(c->imagen) && !r_cairo_device_status(r_cairo_surface_get_device(c->imagen))) { r = r_cairo_surface_reference(c->imagen); ++imagen_reusada; }
  else if (!c->imagen && guardado + (size_t)w * h * 4 <= TOPE) {   // segunda vez: se queda en la grafica
    cairo_surface_t* n = r_cairo_surface_create_similar(d, fmt == CAIRO_FORMAT_A8 ? CAIRO_CONTENT_ALPHA : fmt == CAIRO_FORMAT_RGB24 ? CAIRO_CONTENT_COLOR : CAIRO_CONTENT_COLOR_ALPHA, w, h);
    if (!r_cairo_surface_status(n) && r_cairo_surface_get_type(n) == CAIRO_SURFACE_TYPE_XLIB) {
      lista(); __typeof__(cairo_set_source_surface)* const f = r_cairo_set_source_surface; cairo_t* q = r_cairo_create(n); r_cairo_set_operator(q, CAIRO_OPERATOR_SOURCE); f(q, s, ox, oy); r_cairo_paint(q);
      const int bien = !r_cairo_status(q); r_cairo_destroy(q); if (bien) { r_cairo_surface_set_device_offset(n, ox, oy); c->imagen = n; guardado += peso(n); r = r_cairo_surface_reference(n); n = NULL; ++imagen_guardada; }
    }
    if (n) r_cairo_surface_destroy(n);
  }
  pthread_mutex_unlock(&llave); return r;
}
static cairo_pattern_t* patron_gemelo(cairo_t* cr, cairo_pattern_t* p) {
  cairo_surface_t *s, *g; if (r_cairo_pattern_status(p) || r_cairo_pattern_get_type(p) != CAIRO_PATTERN_TYPE_SURFACE || r_cairo_pattern_get_surface(p, &s) || !(g = gemela(cr, s))) return NULL;
  cairo_pattern_t* n = r_cairo_pattern_create_for_surface(g); r_cairo_surface_destroy(g); cairo_matrix_t m; r_cairo_pattern_get_matrix(p, &m); r_cairo_pattern_set_matrix(n, &m);
  r_cairo_pattern_set_extend(n, r_cairo_pattern_get_extend(p)); r_cairo_pattern_set_filter(n, r_cairo_pattern_get_filter(p)); return n;
}
void cairo_set_source_surface(cairo_t* cr, cairo_surface_t* s, double x, double y) { lista(); __typeof__(cairo_set_source_surface)* const f = r_cairo_set_source_surface; cairo_surface_t* g = !lista() || r_cairo_status(cr) ? NULL : gemela(cr, s); f(cr, g ? g : s, x, y); if (g) r_cairo_surface_destroy(g); }
void cairo_mask_surface(cairo_t* cr, cairo_surface_t* s, double x, double y) { lista(); __typeof__(cairo_mask_surface)* const f = r_cairo_mask_surface; cairo_surface_t* g = !lista() || r_cairo_status(cr) ? NULL : gemela(cr, s); f(cr, g ? g : s, x, y); if (g) r_cairo_surface_destroy(g); }
void cairo_mask(cairo_t* cr, cairo_pattern_t* p) { lista(); __typeof__(cairo_mask)* const f = r_cairo_mask; cairo_pattern_t* g = !lista() || r_cairo_status(cr) ? NULL : patron_gemelo(cr, p); f(cr, g ? g : p); if (g) r_cairo_pattern_destroy(g); }
void cairo_set_source(cairo_t* cr, cairo_pattern_t* p) { lista(); __typeof__(cairo_set_source)* const f = r_cairo_set_source; cairo_pattern_t* g = !lista() || r_cairo_status(cr) ? NULL : patron_gemelo(cr, p); f(cr, g ? g : p); if (g) r_cairo_pattern_destroy(g); }

// Bordes: el servidor calcula el recorte de estos trapecios con la CPU y lo sube. Repetido, se reusa.
static int64_t en_y(const XLineFixed* l, XFixed y, int arriba) {   // x (punto fijo) de la linea a la altura y
  const int64_t dx = (int64_t)l->p2.x - l->p1.x, dy = (int64_t)l->p2.y - l->p1.y; if (!dy) return l->p1.x;
  int64_t n = (int64_t)(y - l->p1.y) * dx, q = n / dy, r = n % dy; if (r && ((r < 0) != (dy < 0))) --q, r += dy; return l->p1.x + q + (arriba && r ? 1 : 0);
}
// Al cerrarse una conexion sus nombres dejan de valer: se olvidan, porque otra conexion puede nacer en la misma direccion.
static int olvida(Display* dpy, XExtCodes* x) {
  (void)x; pthread_mutex_lock(&llave); for (int i = 0; i < GRUPOS; ++i) for (int k = 0; k < VIAS; ++k) if (bordes[i][k].duenio == dpy) memset(&bordes[i][k], 0, sizeof(Casilla)); pthread_mutex_unlock(&llave); return 0;
}
static int nada_que_soltar(XExtData* e) { (void)e; return 0; }
static int atendida(Display* dpy) {   // engancha el aviso de cierre una vez por conexion
  static int num; for (XExtData* e = *r_XEHeadOfExtensionList((XEDataObject){.display = dpy}); e; e = e->next) if (e->private_data == (XPointer)&num) return 1;
  XExtCodes* c = r_XAddExtension(dpy); XExtData* e = c ? calloc(1, sizeof *e) : NULL; if (!e) return 0;
  e->number = c->extension; e->private_data = (XPointer)&num; e->free_private = nada_que_soltar; r_XAddToExtensionList(r_XEHeadOfExtensionList((XEDataObject){.display = dpy}), e); r_XESetCloseDisplay(dpy, c->extension, olvida); return 1;
}
void XRenderCompositeTrapezoids(Display* dpy, int op, Picture src, Picture dst, _Xconst XRenderPictFormat* mf, int xs, int ys, _Xconst XTrapezoid* t, int n) {
  lista(); __typeof__(XRenderCompositeTrapezoids)* const f = r_XRenderCompositeTrapezoids;
  if (!lista() || !mf || mf->depth != 8 || mf->type != PictTypeDirect || n < 1 || n > 512) { f(dpy, op, src, dst, mf, xs, ys, t, n); return; }
  int64_t x1 = INT64_MAX, y1 = INT64_MAX, x2 = INT64_MIN, y2 = INT64_MIN;
  for (int i = 0; i < n; ++i) { const XTrapezoid* q = &t[i]; if (q->bottom <= q->top || !(q->left.p1.y - q->left.p2.y) || !(q->right.p1.y - q->right.p2.y)) continue;
    const int64_t a = en_y(&q->left, q->top, 0), b = en_y(&q->left, q->bottom, 0), c = en_y(&q->right, q->top, 1), d = en_y(&q->right, q->bottom, 1);
    if (a < x1) x1 = a; if (b < x1) x1 = b; if (c > x2) x2 = c; if (d > x2) x2 = d; if (q->top < y1) y1 = q->top; if (q->bottom > y2) y2 = q->bottom; }
  const int64_t X = x1 >> 16, Y = y1 >> 16, W = ((x2 + 65535) >> 16) - X, H = ((y2 + 65535) >> 16) - Y;
  if (x1 == INT64_MAX || W < 1 || H < 1 || W > LADO || H > LADO || W * H > AREA || !atendida(dpy)) { f(dpy, op, src, dst, mf, xs, ys, t, n); return; }
  XTrapezoid m[512]; memcpy(m, t, sizeof *m * (size_t)n); const XFixed cx = (XFixed)(X * 65536), cy = (XFixed)(Y * 65536);
  for (int i = 0; i < n; ++i) { m[i].top -= cy; m[i].bottom -= cy; XPointFixed* p[4] = {&m[i].left.p1, &m[i].left.p2, &m[i].right.p1, &m[i].right.p2}; for (int k = 0; k < 4; ++k) { p[k]->x -= cx; p[k]->y -= cy; } }
  Huella k = {0xA4093822299F31D0ull, 0x082EFA98EC4E6C89ull}; mezcla(&k, &dpy, sizeof dpy); mezcla(&k, m, sizeof *m * (size_t)n); k = cierra(k);
  Picture listo = 0; int estaba; pthread_mutex_lock(&llave); ++vistas; Casilla* c = busca(bordes, k, &estaba);
  if (!estaba) { if (c->borde && c->duenio == dpy) { r_XRenderFreePicture(dpy, c->borde); r_XFreePixmap(dpy, c->borde_p); } memset(c, 0, sizeof *c); c->h = k; c->uso = ++reloj_; c->duenio = dpy; }
  else if (c->borde) { listo = c->borde; ++borde_reusado; }
  else {
    c->borde_p = r_XCreatePixmap(dpy, DefaultRootWindow(dpy), (unsigned)W, (unsigned)H, 8); c->borde = r_XRenderCreatePicture(dpy, c->borde_p, mf, 0, NULL);
    const XRenderColor nada = {0, 0, 0, 0}, todo = {0xffff, 0xffff, 0xffff, 0xffff}; r_XRenderFillRectangle(dpy, PictOpSrc, c->borde, &nada, 0, 0, (unsigned)W, (unsigned)H);
    const Picture lleno = r_XRenderCreateSolidFill(dpy, &todo); f(dpy, PictOpAdd, lleno, c->borde, mf, 0, 0, m, n); r_XRenderFreePicture(dpy, lleno); listo = c->borde; ++borde_guardado;
  }
  // la imagen de origen se alinea con el primer punto del primer trapecio, como manda el idioma de X
  if (listo) r_XRenderComposite(dpy, op, src, listo, dst, xs + (int)X - (t[0].left.p1.x >> 16), ys + (int)Y - (t[0].left.p1.y >> 16), 0, 0, (int)X, (int)Y, (unsigned)W, (unsigned)H);
  pthread_mutex_unlock(&llave); if (!listo) f(dpy, op, src, dst, mf, xs, ys, t, n);
}
__attribute__((destructor)) static void cuentas(void) {
  const char* r = getenv("REVERSE_MEMORIA_CUENTAS"); FILE* o = r && vistas ? fopen(r, "a") : NULL; if (!o) return;
  fprintf(o, "vistas %llu | imagenes guardadas %llu reusadas %llu | bordes guardados %llu reusados %llu | %zu KB\n", (unsigned long long)vistas, (unsigned long long)imagen_guardada, (unsigned long long)imagen_reusada, (unsigned long long)borde_guardado, (unsigned long long)borde_reusado, guardado >> 10); fclose(o);
}
