#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/../lab"
mkdir -p carriles
name=$1;path=$2;shift 2
bash build.sh Prime "$path" "carriles/$name" -O1
./carriles/"$name" "$@"
