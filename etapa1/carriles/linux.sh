#!/usr/bin/env bash
# Linux on ARM64 with 4 CPUs: prepare an Alpine disk once, then boot it and run
# four jobs at once (seq, gzip, md5sum, sha1sum), with the single bus and with
# lanes, alternating, two rounds. The sums must be identical in every run.
# In the probe's input "|" is Enter: the jobs use files, not pipes.
set -uo pipefail
probe="$1"; iso="$2"
ev="$GITHUB_WORKSPACE/evidencia"; mkdir -p "$ev"
disk="$RUNNER_TEMP/linux-disco"
PROBE_CORES=4 MUNDO_X_RAM_LANES=0 timeout 3000 "$probe" "$iso" "$disk" 2900 "root@mundo-x" \
  'sync; echo LISTO-$((6*7))|' "LISTO-42" > "$ev/linux-preparar.out" 2> "$ev/linux-preparar.err" || true
tail -c 2000 "$disk/com1.txt" | tr -d '\000' > "$ev/linux-preparar-com1.txt" || true
cmd='for i in 1 2 3 4; do (seq 1 300000 > /tmp/s$i; gzip -6 -c /tmp/s$i > /tmp/g$i; md5sum /tmp/g$i > /tmp/r$i; sha1sum /tmp/s$i >> /tmp/r$i) & done; wait; cat /tmp/r1 /tmp/r2 /tmp/r3 /tmp/r4; echo FIN-$((6*7))|'
for ronda in 1 2; do
  for carriles in 0 1; do
    tag="linux-$carriles-$ronda"; out="$RUNNER_TEMP/$tag"
    rm -f "$RUNNER_TEMP/$tag.prompt"
    start=$(date +%s.%N)
    ( until grep -qa "root@mundo-x" "$out/com1.txt" 2>/dev/null; do sleep 0.2; done
      date +%s.%N > "$RUNNER_TEMP/$tag.prompt" ) &
    watcher=$!
    MUNDO_X_RAM_LANES=$carriles PROBE_CORES=4 PROBE_DISK="$disk" timeout 3000 "$probe" "$iso" "$out" 2900 \
      "root@mundo-x" "$cmd" "FIN-42" > "$ev/$tag.out" 2> "$ev/$tag.err"
    rc=$?; end=$(date +%s.%N); kill $watcher 2>/dev/null
    p=$(cat "$RUNNER_TEMP/$tag.prompt" 2>/dev/null || echo "$end")
    tr -d '\000' < "$ev/$tag.out" | grep -aoE '^[0-9a-f]{32,40}  /tmp/[gs][1-4]' > "$ev/$tag.sumas" || true
    echo "$tag carriles=$carriles salida=$rc arranque_s=$(echo "$p - $start" | bc) trabajo_s=$(echo "$end - $p" | bc) sumas=$(wc -l < "$ev/$tag.sumas") huella=$(md5sum < "$ev/$tag.sumas" | cut -c1-12)" \
      | tee -a "$ev/linux-resumen.txt"
    cp "$out/com1.txt" "$ev/$tag-com1.txt" 2>/dev/null || true
  done
done
echo "Huellas distintas de las sumas (debe ser 1):" | tee -a "$ev/linux-resumen.txt"
cat "$ev"/linux-*.sumas | sort | uniq -c | wc -l > /dev/null
md5sum "$ev"/linux-[01]-*.sumas | cut -c1-32 | sort -u | wc -l | tee -a "$ev/linux-resumen.txt"
