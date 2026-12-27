# fuzz.sh desde hasta vueltas pantalla
export DISPLAY=$4; ig=0; di=0; ca=0; az=0
for k in $(seq $1 $2); do ./prueba $k $3 /tmp/a.raw 2>/dev/null || { ca=$((ca+1)); continue; }; LD_PRELOAD=$PWD/reverse-memoria.so ./prueba $k $3 /tmp/b.raw || { echo "semilla $k: se cae CON la pieza"; ca=$((ca+1)); continue; }
if cmp -s /tmp/a.raw /tmp/b.raw; then ig=$((ig+1)); else ./prueba $k $3 /tmp/c.raw; if cmp -s /tmp/a.raw /tmp/c.raw; then di=$((di+1)); echo "semilla $k distinta"; else az=$((az+1)); fi; fi; done; echo "iguales $ig distintas $di caidas $ca cambian-solas $az"
