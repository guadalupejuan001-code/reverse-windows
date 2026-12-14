#!/usr/bin/env bash
# Same ARM64 process host, pinned ISO, independent disks. Time a prefix of
# the boot, not a complete installation. No release or branch writes.
set -euo pipefail
base="$RUNNER_TEMP"
build_one() (
  version=$1
  expected=$2
  export RUNNER_TEMP="$base/bench-$version"
  mkdir -p "$RUNNER_TEMP"
  TX_HEADERS_ONLY=1 bash "$TX/restaurar.sh"
  dir="$GITHUB_WORKSPACE/rev-$version/etapa1/carriles"
  bash "$dir/aplicar.sh" "$dir" ubuntu
  prime="$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
  test "$(git -C "$prime/deps/mundo-X" rev-parse HEAD)" = "$expected"

  # Only the temporary probe gets checkpoints. Keep its normal error path
  # for early stops, timeouts, TX_ERROR and kernel panics.
  python3 - "$prime/tests/linux_boot_probe.cpp" <<'PY'
from pathlib import Path
import sys
p = Path(sys.argv[1])
s = p.read_text()
mark = '  auto last_report = start;'
step = '    const auto now = std::chrono::steady_clock::now();\n    if (now - last_report'
assert s.count(mark) == s.count(step) == 1
s = s.replace(mark, mark+'\n  unsigned long long milestone = 500000000ULL;')
s = s.replace(step, r'''    if (status == Session::Step::Running && session.session_steps() >= milestone) {
      const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - start).count();
      std::cerr << "BOOT_PREFIX " << milestone << " " << session.session_steps() << " " << ns << "\n";
      if (milestone == 3000000000ULL) {
        std::ofstream(folder / "prefix.json") << session.diagnostic(false, true) << '\n';
        return 0;
      }
      milestone += 500000000ULL;
    }
''' + step)
p.write_text(s)
PY
  # Same definitions as the full Terminal-X validation. Stop after building.
  sed '/^export PROBE_CORES=/,$d' "$TX/prueba.sh" | bash
)

build_one 125 08eea0c64942be3f6145504e26155a5a8dc77998
build_one 126 c958b31d089fb90d034d44118621dbaaa6079eeb
export PROBE_CORES=8 PROBE_THREADS=on PROBE_LAPLACE=act PROBE_BRANCHES=prepare PROBE_IDENTITY=4 PROBE_OPTICAL=ether
export PROBE_CMDLINE='initrd=\initrd quiet console=ttyS0,115200 video=efifb:1280x720 txfresh'
export EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1
for item in 125-a 126-a 126-b 125-b; do
  version=${item%-*}
  folder="$base/run-$item"
  echo "Arranque $item"
  timeout 620 "$base/bench-$version/host/reverse_windows_linux_boot_probe_ubuntu" \
    iso/ubuntu.iso "$folder" 600 2> >(tee "$base/$item.log" >&2) > "$base/$item.serial"
  test -s "$folder/prefix.json"
done
python3 - "$base" <<'PY'
import json, re, statistics, sys
from pathlib import Path
base = Path(sys.argv[1])
series = {125: [], 126: []}
for key in ('125-a','126-a','126-b','125-b'):
    d = json.loads((base / ('run-' + key) / 'prefix.json').read_text())
    t = d['cpu_topology']
    assert t['logical_processors'] == 16 and d['laplace']['mode'] == 'act'
    assert t['ram_lanes']['enabled'] and d['laplace']['steps']['translated'] > 0
    points = [[int(i) for i in m] for m in re.findall(r'BOOT_PREFIX (\d+) (\d+) (\d+)', (base / (key + '.log')).read_text())]
    assert [p[0] for p in points] == list(range(500000000, 3000000001, 500000000))
    assert points[-1][1] == d['laplace']['steps']['phase']
    steps, ns = points[-1][1:]
    series[int(key[:3])].append(ns / steps)
    print('LAPLACE_PREFIX', json.dumps(dict(run=key, points=points, ns_per_step=ns / steps,
          workers=t['host_workers'], lane_steps=t['ram_lanes']['steps'], interpreted=d['interpreted_opcodes']['steps'],
          translated=d['laplace']['steps']['translated'], wait_ns_sampled=t['sampled_bus_wait_ns'],
          dual=t['laplace_dispatch'].get('dual_limit_steps'), lane_bytes=t['laplace_dispatch'].get('lane_fill_bytes'))))
print('LAPLACE_PREFIX_MEDIAN_NS', {k: statistics.median(v) for k,v in series.items()})
PY
