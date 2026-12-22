set -eu
here="$PWD/prueba"
cd cubo/Prime
source ../banco/flags-original
source ../banco/reloj-flags
mx="$here/../base"
op=()
if [ "$1" = "cubo" ];then
    source ../banco/flags
    mx=deps/mundo-X
    op=(-DCUBO)
fi
g++ -O2 -DNDEBUG -I"$mx/pc-android/native" -I"$mx/native/include" "${op[@]}" "${common[@]}" "${boot[@]}" "${clock_flags[@]}" "$here/sonda.cpp" "$here"/obj/*.o -lz -ldl -o "$here/$1"
