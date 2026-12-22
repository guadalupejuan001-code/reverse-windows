#!/bin/bash
set -eu
B=$(cd "$(dirname "$0")" && pwd)
cd "$B"
for i in "$@";do
 if [ "$i" = 2 ]; then
  ./arrancar.sh original "base$i" & a=$!
  ./arrancar.sh cubo "cubo$i" & b=$!
 else
  ./arrancar.sh cubo "cubo$i" & b=$!
  ./arrancar.sh original "base$i" & a=$!
 fi
 wait "$a";wait "$b"
 grep 'encontrado' {"base$i","cubo$i"}/medicion
done
