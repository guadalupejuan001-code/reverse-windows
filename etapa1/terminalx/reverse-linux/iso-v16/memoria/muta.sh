Xvfb :6 -screen 0 1600x900x24 -ac >/dev/null 2>&1 & X=$!; sleep 1; export DISPLAY=:6
prueba(){ sed "$2" reverse-memoria.c > /tmp/mut.c; cmp -s /tmp/mut.c reverse-memoria.c && echo "SIN CAMBIO"; gcc -O2 -w -shared -fPIC -Wl,-z,lazy $(pkg-config --cflags cairo xrender) /tmp/mut.c -o /tmp/mut.so -ldl; v=0; for k in 1 2 3 4 6 7 8 9; do ./prueba $k 2500 /tmp/a.raw 2>/dev/null || continue; LD_PRELOAD=/tmp/mut.so ./prueba $k 2500 /tmp/b.raw 2>/dev/null; cmp -s /tmp/a.raw /tmp/b.raw || v=$((v+1)); done; echo "$1: detectado en $v semillas"; }
prueba "sin mutar" "s/^$//"
prueba "olvida el desplazamiento" "s/mezcla(&k, &ox, sizeof ox); mezcla(&k, &oy, sizeof oy);//;s/r_cairo_surface_set_device_offset(n, ox, oy);//"
prueba "no mira los puntos" 's/for (int y = 0; y < h; ++y) mezcla(&k, px/for (int y = 0; y < 0; ++y) mezcla(\&k, px/'
prueba "origen del borde corrido" 's/xs + (int)X - (t/xs + 1 + (int)X - (t/'
prueba "olvida la matriz" 's/r_cairo_pattern_set_matrix(n, &m);//'
prueba "borde: ignora la fraccion" 's/X \* 65536)/x1)/'
prueba "olvida el modo repetir" 's/r_cairo_pattern_set_extend(n, r_cairo_pattern_get_extend(p));//'
prueba "borde: suma en vez de limpiar" 's/r_XRenderFillRectangle(dpy, PictOpSrc/if(0)r_XRenderFillRectangle(dpy, PictOpSrc/'
kill $X
