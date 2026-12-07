#!/usr/bin/env bash
# TEMPORARY (translator-lean session): hunts the shard crashes (signal 11
# under qemu) that every run of the translator tests has had since 3fba0d9.
# Runs the matrix lines that crashed in those runs again and again until the
# time budget is spent, with extra flags appended, keeps the guest core qemu
# writes for each crash and prints where it stopped.
#
#   diag-crash.sh <runner> <bins> "<extra flags>" <budget minutes> <out dir>
#
# WRAPPER as for run-tests.sh (empty: natively, where the lines needing 16 KiB
# pages are left out); GDB and GDB_SYSROOT for reading the cores.
set -uo pipefail
runner=$(realpath "$1")
bins=$(realpath "$2")
extra=$3
budget=$4
out=$(mkdir -p "$5" && realpath "$5")
here=$(cd "$(dirname "$0")" && pwd)
matrix=$here/matrix.txt
labels_re='^(simplify skip \(verify\)|coalesce \(verify\), stress|fpcr known entry \(verify\)|wide pinning \(verify\)|dead stores \(verify\)|16k, stack \(verify\)|pinning \(verify\)|memory order 2|coalesce, 3 pins, old pool|coalesce|fuse, flags cache, pins)$'
mkdir -p "$out/cores" "$out/logs"
cd "$out/cores" || exit 1  # qemu writes the guest's core into the cwd
ulimit -c unlimited
end=$(($(date +%s) + budget * 60))
iter=0
runs=0
crashes=0
while [ "$(date +%s)" -lt "$end" ]; do
  iter=$((iter + 1))
  while IFS=';' read -r label suites flags; do
    case $label in '' | '#'*) continue ;; esac
    label=$(echo "$label" | xargs)
    suites=$(echo "$suites" | xargs)
    echo "$label" | grep -qE "$labels_re" || continue
    [ "$(date +%s)" -lt "$end" ] || break
    wrapper=${WRAPPER:-}
    maxt=""
    flags=${flags%%#ignore=*}
    case "$flags" in *'#16k'*)
      # 16 KiB pages need qemu: not run natively.
      case "$wrapper" in qemu-aarch64*) ;; *) continue ;; esac
      flags=${flags%%#16k*}
      wrapper="qemu-aarch64 -p 16384 ${wrapper#qemu-aarch64}"
      maxt=1500 ;;
    esac
    name="$iter-$(echo "$label" | tr -c 'A-Za-z0-9' _)"
    logdir="$out/logs/$name"
    before=$(ls | wc -l)
    # shellcheck disable=SC2086
    MAX_TESTS="$maxt" WRAPPER="$wrapper" LABEL="$label" SUITES="$suites" KEEP_LOGS="$logdir" \
      "$here/run-tests.sh" "$runner" "$bins" $flags $extra > "$logdir.txt" 2>&1
    st=$?
    runs=$((runs + 1))
    crashed=$(grep -c 'shard did not finish' "$logdir.txt")
    crashes=$((crashes + crashed))
    echo "iter $iter | $label | status $st | crashed shards $crashed | new cores $(($(ls | wc -l) - before))"
    if [ "$crashed" != 0 ]; then
      grep -A27 'shard did not finish' "$logdir.txt"
      for o in "$logdir"/shard.*.out; do
        grep -q '^Total tests:' "$o" && continue
        echo "--- tail of the log of $(basename "$o" .out)"
        tail -15 "${o%.out}.xe.log" 2>/dev/null
      done
    else
      rm -rf "$logdir" "$logdir.txt"
    fi
  done < "$matrix"
done
echo "SUMMARY extra=[$extra]: $runs line runs, $crashes crashed shards, $iter passes"
for c in "$out"/cores/*; do
  [ -f "$c" ] || continue
  echo "=================== core $c ($(du -h "$c" | cut -f1))"
  ${GDB:-gdb-multiarch} -batch -q -nx \
    -ex "set sysroot ${GDB_SYSROOT:-/usr/aarch64-linux-gnu}" \
    -ex "info registers pc sp lr x0 x1 x2 x3 x16 x17 x19 x20 x21 x29 x30" \
    -ex "x/32i \$pc-64" \
    -ex "thread apply all bt 25" \
    "$runner" "$c" 2>&1 | head -220
done
exit 0
