#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p sdk
cd sdk
get() {
 local package=$1 sum=$2 file
 file=${package##*/}
 if [ ! -f "$file" ]; then curl -fLsS "https://deb.debian.org/debian/pool/main/$package" -o "$file";fi
 echo "$sum  $file" | sha256sum -c -
 dpkg-deb -x "$file" .
}
get libg/libglvnd/libgl-dev_1.7.0-1+b2_amd64.deb 2c5044a44bc7cd7a196d554ca6ff78ae0358fbb98b7d2cce49176bdc6a816fe4
get libg/libglvnd/libegl-dev_1.7.0-1+b2_amd64.deb 97fcfff08a5de0a510066d55260a30fbd3ccbd87da6c2f317e6efe17566b9f5a
get libg/libglvnd/libgles-dev_1.7.0-1+b2_amd64.deb 87af52464cb40d54e78ecf2046db019bf1ab19a8bed7511ab282be623d1216de
get libg/libglvnd/libglvnd-core-dev_1.7.0-1+b2_amd64.deb 260d9dad9d9f17b0ca355dc18699893c8d9ea8600e31d048e86f7323dcb57939
get libt/libtpms/libtpms-dev_0.10.2-5_amd64.deb de53d091e099403c207793cbcd52f9da58d8c8eff874649096013936d67835a0
