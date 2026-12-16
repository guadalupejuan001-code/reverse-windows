#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p builds
bash bench/unit.sh legacy tests/laplace_lanes/board.cpp 4 > builds/test_legacy.log 2>&1
bash bench/unit.sh deduccion ../deduccion/src/placa.cpp 336619 96 > builds/deduccion.log 2>&1
bash bench/unit.sh atomicas "$PWD/bench/atomicas.cpp" > builds/atomicas.log 2>&1
bash bench/unit.sh smp tests/smp_memory_order_test.cpp > builds/smp.log 2>&1
bash bench/otras.sh

bash bench/unit.sh lecturas "$PWD/bench/lecturas.cpp" > builds/lecturas.log 2>&1
bash bench/unit.sh borde "$PWD/bench/borde.cpp" > builds/borde.log 2>&1
