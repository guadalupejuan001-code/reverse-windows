#!/usr/bin/env bash
# Host Java tests of the 132.15 app: PRIME OUT. Each test compiles with the
# sources it names; the four that need Android or org.json classes are listed.
set -uo pipefail
prime=$1; out=$2
src="$prime/android/app/src/main/java/com/reversewindows/android"
mkdir -p "$out"
fails=0; passed=0
run() {
  local t=$1; shift
  local dir="$out/$t" files=("$prime/tests/${t}Test.java") arg=()
  mkdir -p "$dir/classes" "$dir/work"
  for s in "$@"; do files+=("$src/$s.java"); done
  [ "$t" = VmDiagnosticCheckpoint ] && arg=("$dir/work")
  if ! javac -nowarn -d "$dir/classes" "${files[@]}" > "$dir/javac.txt" 2>&1; then
    echo "JAVA_FAIL $t (compile)"; head -5 "$dir/javac.txt"; fails=$((fails+1)); return
  fi
  if java -cp "$dir/classes" "com.reversewindows.android.${t}Test" "${arg[@]}" > "$dir/out.txt" 2>&1; then
    echo "JAVA_PASS $t $(grep -v '^Picked up' "$dir/out.txt" | tail -1 | cut -c1-120)"; passed=$((passed+1))
  else
    echo "JAVA_FAIL $t"; grep -v '^Picked up' "$dir/out.txt" | tail -6; fails=$((fails+1))
  fi
}
run VmBootOptions VmBootOptions
run VmBusPolicy VmBusPolicy
run VmDiagnosticCheckpoint VmDiagnosticCheckpoint
run VmDiagnosticDispatch VmDiagnosticDispatch
run VmHostCores VmHostCores
run VmHostPacing VmHostPacing
run VmLiveProgress VmLiveProgress
run VmLiveTicker VmLiveTicker VmDiagnosticDispatch VmLiveProgress VmStepRate
run VmPerformanceHint VmPerformanceHint
run VmRamMaintenance VmRamMaintenance
run VmSessionSettings VmBootOptions VmSessionClock
run VmStepRate VmStepRate
for t in KernelInspection VmDiagnosticSummary TerminalEmulator TerminalFiles; do echo "JAVA_NEEDS_ANDROID $t"; done
echo "JAVA_132 passed=$passed fails=$fails"
[ "$fails" = 0 ]
