#!/usr/bin/env bash
# hakuX-Boosted: runs the PowerPC instruction tests in parallel shards and
# prints one total.
#
#   run-tests.sh <runner binary> <directory of .bin/.map files> [runner flags...]
#
# Environment:
#   JOBS     shards to run at once (default: the number of cores)
#   MAX_TESTS  instead of one list of suites per job: pack the suites into
#            as few processes as hold at most this many tests each, and run
#            a suite with more tests than that as several processes that
#            each take every n-th of its tests. For runs where a process
#            must stay short (qemu with 16 KiB pages). A process costs about
#            14 s of start-up under qemu (the guest's memory being set up),
#            so fewer, fuller processes are much the faster.
#   WRAPPER  a command to run the binary under, for example
#            "qemu-aarch64 -L /usr/aarch64-linux-gnu" on a host that is not ARM64
#   SUITES   a regular expression over suite names (instr_add, seq_branch_carry):
#            only those run (default: all)
#   LABEL    printed with the total
#   STATE_OUT  a file to write every test's final state to (one line a test,
#              sorted: registers, flags and memory as hashes)
#   STATE_REF  such a file from another run: this run's states must equal it,
#              test for test (the tests named in nondeterministic.txt apart)
#   STATE_KEEP_CODESIZE  compare the size of each test function's machine
#              code too (for two builds of the translator, same settings)
#   STATE_IGNORE  a field of the state lines to leave out of that comparison
#              ("flags": the run changes condition register bits that the
#              ABI leaves undefined at a return; "abiflags" is still compared)
#   KEEP_LOGS  a directory to copy every process's output and log into (and
#              the state difference, when there is one)
#   PROCESS_TIMEOUT  seconds one test process may take before it is killed
#              (it then counts as a process that did not finish); default none
#   RESULT_OUT  a file to write the counts to, one line: tests run, passed,
#              failed, self-check mismatches, states compared, states that
#              differ, processes that did not finish
#   FAILED_OUT  a file to write what failed to, one line each, tab separated:
#              kind (failed, state, unfinished, selfcheck), test or process,
#              detail
#   STATE_DIFF_OUT  a file to write the whole state difference to
#
# Exit status 0 only if every shard ran to its end and no test failed.
set -uo pipefail
runner=$1
bins=$2
shift 2
here=$(cd "$(dirname "$0")" && pwd)
tests=$(cd "$here/.." && pwd)
jobs=${JOBS:-$(nproc)}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# Suites largest first, dealt round the shards, so that the shards take about
# the same time.
ls -S "$bins"/*.bin | xargs -n1 basename | sed 's/\.bin$//' \
  | grep -E "${SUITES:-.}" > "$work/all"
if [ ! -s "$work/all" ]; then echo "no test suite matches"; exit 1; fi
# Work items: files shard.<name>.s<k>of<n> listing suites; the process for
# one runs slice k of n of each suite's tests (0of1: all of them).
if [ -n "${MAX_TESTS:-}" ]; then
  while read -r suite; do
    echo "$(grep -c ' t test_' "$bins/$suite.map") $suite"
  done < "$work/all" | sort -rn | awk -v max="$MAX_TESTS" -v dir="$work" '
    $1 > max {
      n = int(($1 + max - 1) / max)
      for (k = 0; k < n; k++) print $2 > (dir "/shard.big" big ".s" k "of" n)
      big++; next
    }
    {
      # first fit, largest first
      for (b = 0; b < bins; b++) if (used[b] + $1 <= max) break
      if (b == bins) bins++
      used[b] += $1
      print $2 >> (dir "/shard." b ".s0of1")
    }'
else
  i=0
  while read -r suite; do
    echo "$suite" >> "$work/shard.$((i % jobs)).s0of1"
    i=$((i + 1))
  done < "$work/all"
fi

# Upstream's skip list and this fork's own (known-failures.txt) as one file.
# A line "name unless <flag>" of known-failures.txt applies only to runs
# without that flag, "name if <flag>" only to runs with it.
grep -h -v '^#' "$tests/skip.txt" | grep . > "$work/skip"
grep -v '^#' "$here/known-failures.txt" | grep . | while read -r name when flag; do
  has=0
  if echo " $* " | grep -q -F -- " $flag "; then has=1; fi
  case "$when" in
    '') echo "$name" ;;
    unless) [ "$has" = 0 ] && echo "$name" ;;
    if) [ "$has" = 1 ] && echo "$name" ;;
  esac
done >> "$work/skip"
# eliminate_dead_context_stores=3 takes cr0, cr1 and cr5 to cr7 for
# undefined when a function returns, as the ABI has it. A test that asserts
# the whole condition register after its return ("REGISTER_OUT cr") is then
# a caller reading those fields, and is skipped in such a run. Tests that
# read the condition register themselves (mfcr) are not affected.
if echo " $* " | grep -q -F -- " --eliminate_dead_context_stores=3 "; then
  awk '/^ *test_[A-Za-z0-9_]*:/ { name = $1; sub(/^test_/, "", name); sub(/:.*/, "", name) }
       /#_ REGISTER_OUT cr / { if (name != "") print name }' "$tests"/instr_*.s "$tests"/seq_*.s \
    | sort -u >> "$work/skip"
fi

limit=()
if [ -n "${PROCESS_TIMEOUT:-}" ]; then limit=(timeout -k 10 "$PROCESS_TIMEOUT"); fi

pids=()
for shard in "$work"/shard.*; do
  slice=${shard##*.s}
  slice=${slice/of//}
  (
    # A process that dies of glibc's sysmalloc assertion is run again, up to
    # twice. That abort is qemu's doing at a page size that is not the
    # host's, not the translator's (boosted/notes/translator-overhaul.md,
    # section 0); the runner's own measure against it (ci/stubs.cc) cannot
    # cover what the C library allocates before any of the program's code
    # runs, so a rare one can still get through. Nothing else is retried.
    for attempt in 1 2 3; do
      # shellcheck disable=SC2086
      "${limit[@]}" ${WRAPPER:-} "$runner" --test_path="$tests" --test_bin_path="$bins" \
        --test_skip_file="$work/skip" --log_file="$shard.xe.log" \
        --test_state_dump="$shard.state" --test_slice="$slice" "$@" \
        $(cat "$shard") > "$shard.out" 2>&1
      status=$?
      if [ "$status" = 0 ] || ! grep -q 'sysmalloc.*assertion failed' "$shard.out"; then
        break
      fi
      echo "::warning::a test process hit qemu's allocator abort (attempt $attempt); running it again" >&2
      rm -f "$shard.state"
    done
    echo $status > "$shard.status"
  ) &
  pids+=($!)
  # At most $jobs at a time.
  while [ "$(jobs -rp | wc -l)" -ge "$jobs" ]; do wait -n || true; done
done
wait "${pids[@]}" 2>/dev/null || true

total=0; passed=0; failed=0; bad=0; unfinished=0
: > "$work/failed"
for shard in "$work"/shard.*; do
  case $shard in *.out|*.status|*.log|*.state) continue ;; esac
  status=$(cat "$shard.status" 2>/dev/null || echo 255)
  t=$(sed -n 's/^Total tests: //p' "$shard.out" | tail -1)
  p=$(sed -n 's/^Passed: //p' "$shard.out" | tail -1)
  f=$(sed -n 's/^Failed: //p' "$shard.out" | tail -1)
  # A slice of a few small suites can hold no test at all.
  if [ -z "$t" ] && grep -q '^Running .* 0 test cases' "$shard.out" && [ "$status" = 0 ]; then continue; fi
  if [ -z "$t" ]; then
    echo "::error::a shard did not finish (exit status $status); its last lines:"
    tail -25 "$shard.out"
    bad=1
    unfinished=$((unfinished + 1))
    # the suite it was in: the runner prints "[i/n] <suite> (k tests)" as it
    # starts each one
    last=$(grep -E '^\[[0-9]+/[0-9]+\] ' "$shard.out" | tail -1 | cut -d' ' -f2)
    case $status in 124|137) why="killed after ${PROCESS_TIMEOUT:-?} s" ;; *) why="exit status $status" ;; esac
    printf 'unfinished\t%s\t%s; in suite %s; slice %s; suites %s\n' "$(basename "$shard")" "$why" \
      "${last:-none started}" "${shard##*.s}" "$(paste -sd, "$shard")" >> "$work/failed"
    continue
  fi
  total=$((total + t)); passed=$((passed + p)); failed=$((failed + f))
  if [ "$f" != "0" ] || [ "$status" != "0" ]; then
    grep -E -B4 'FAILED|assert failed|mismatch|PinVerify|Verify:' "$shard.out" | head -120
  fi
  sed -n -E 's/^  \[([^]]+)\] (FAILED SETUP|FAILED|CRASHED.*)$/failed\t\1\t\2/p' "$shard.out" >> "$work/failed"
  # finished and printed its totals, then exited with an error: not counted as
  # a failure here (it never was), only written down
  if [ "$status" != "0" ] && [ "$f" = "0" ]; then
    printf 'exit\t%s\texit status %s after its totals\n' "$(basename "$shard")" "$status" >> "$work/failed"
  fi
done
# Lines the translator's self-check modes print when they find a difference.
# The runner does not show the log, so the count comes from the mismatch
# counters it prints at its end ("Self-check mismatches: N"), which also fail
# the shard; the grep stays for a build whose log is visible.
checks=$(cat "$work"/shard.*.out "$work"/shard.*.xe.log 2>/dev/null \
  | grep -c -E 'PinVerify:|SimplifySkipVerify:|TranslatorVerify:' || true)
for n in $(sed -n 's/^Self-check mismatches: //p' "$work"/shard.*.out); do
  checks=$((checks + n))
done
if [ "$checks" != 0 ]; then printf 'selfcheck\t-\t%s self-check mismatches\n' "$checks" >> "$work/failed"; fi
if [ -n "${KEEP_LOGS:-}" ]; then
  mkdir -p "$KEEP_LOGS"
  # the outputs, the logs, and the lists of suites each process was given
  cp "$work"/shard.*.out "$work"/shard.*.xe.log "$KEEP_LOGS"/ 2>/dev/null
  for list in "$work"/shard.*; do
    case $list in *.out|*.status|*.log|*.state) ;; *) cp "$list" "$KEEP_LOGS/$(basename "$list").suites" ;; esac
  done
fi
# Every test's final state, against the reference run's.
state_diff=0; compared=0
cat "$work"/shard.*.state 2>/dev/null | sort > "$work/state"
if [ -n "${STATE_OUT:-}" ]; then cp "$work/state" "$STATE_OUT"; fi
if [ -n "${STATE_REF:-}" ]; then
  grep -v '^#' "$here/nondeterministic.txt" | grep . > "$work/nondet" || true
  names() { cut -d' ' -f1 "$1" | sort -u; }
  # only the tests both runs have (a run may cover a subset of the suites)
  join <(names "$work/state") <(names "$STATE_REF") | grep -v -x -F -f "$work/nondet" > "$work/common" || true
  # The code size is for comparing two builds with the same settings; with
  # different settings it differs by design.
  strip() {
    if [ -n "${STATE_KEEP_CODESIZE:-}" ]; then cat; else sed -E 's/ codesize=[0-9]+//'; fi \
      | if [ -n "${STATE_IGNORE:-}" ]; then sed -E "s/ ${STATE_IGNORE}=[0-9a-f]+//"; else cat; fi
  }
  join "$work/common" "$work/state" | strip > "$work/a"
  join "$work/common" "$STATE_REF" | strip > "$work/b"
  compared=$(wc -l < "$work/common")
  if ! cmp -s "$work/a" "$work/b"; then
    state_diff=$(diff "$work/a" "$work/b" | grep -c '^<' || true)
    echo "::error::$state_diff tests left a different state than the reference run; the first:"
    diff "$work/a" "$work/b" | head -20
    # "<" this run, ">" the reference
    diff "$work/a" "$work/b" > "$work/state.diff"
    sed -n -E 's/^< ([^ ]+) .*/state\t\1\tleft a different state than the reference/p' "$work/state.diff" >> "$work/failed"
    if [ -n "${STATE_DIFF_OUT:-}" ]; then cp "$work/state.diff" "$STATE_DIFF_OUT"; fi
    if [ -n "${KEEP_LOGS:-}" ]; then cp "$work/state.diff" "$KEEP_LOGS/state.diff"; fi
  fi
  echo "${LABEL:-tests}: $compared states compared with the reference, $state_diff differ"
fi
echo "${LABEL:-tests}: $total run, $passed passed, $failed failed, $checks self-check mismatches [$*]"
if [ -n "${RESULT_OUT:-}" ]; then
  echo "$total $passed $failed $checks $compared $state_diff $unfinished" > "$RESULT_OUT"
fi
if [ -n "${FAILED_OUT:-}" ]; then cp "$work/failed" "$FAILED_OUT"; fi
[ "$bad" = 0 ] && [ "$failed" = 0 ] && [ "$checks" = 0 ] && [ "$total" -gt 0 ] && [ "$state_diff" = 0 ]
