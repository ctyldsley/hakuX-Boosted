#!/usr/bin/env bash
# hakuX-Boosted: runs the instruction tests once with every translator
# setting at its default (the reference), then again for each line of
# matrix.txt, with that line's settings. Each later run must pass the tests'
# own assertions, must print no self-check line, and must leave every test in
# the state the reference run left it in.
#
#   run-matrix.sh <runner binary> <directory of .bin/.map files>
#
# Environment: JOBS, WRAPPER and PROCESS_TIMEOUT as for run-tests.sh; MATRIX
# to name another matrix file; ONLY, a regular expression over the labels in
# it. For running the matrix in several jobs at once (CI does,
# .github/workflows/translator-tests.yml):
#   PAGES     4k: only the lines without "#16k"; 16k: only the lines with it
#             (default: every line, the 16 KiB ones skipped unless WRAPPER
#             is qemu)
#   PART      k/n: only part k (0 to n-1) of the test suites, for the
#             reference and for every line. The suites are dealt to n parts
#             largest first, each to the part with the fewest tests so far,
#             so n jobs with parts 0 to n-1 run every line on every suite it
#             names between them, each test compared with a reference run of
#             the same suites in the same job.
#   RESULTS   a file to append one line per run to, tab separated: label,
#             native or qemu, 4k or 16k, part, suites, result (pass, fail,
#             skipped, no-suites), seconds, tests run, passed, failed,
#             self-check mismatches, states compared, states that differ,
#             processes that did not finish, and which lines the job runs
#             (PAGES, or "all"); summary.py reads it
#   FAILURES  a file to append what failed to: label, native or qemu, part,
#             then run-tests.sh's FAILED_OUT columns
#   LOGS      a directory: the outputs, logs and state difference of every
#             run that fails are kept in a folder of their own under it
#   STOP_EARLY  1 (the default): when the reference or its second run fails,
#             the lines are not run, since a comparison with a broken
#             reference says nothing; 0 runs them anyway
#   REFERENCE_MAX_TESTS  MAX_TESTS (see run-tests.sh) for the reference and
#             its second run only, the lines keeping MAX_TESTS. Under qemu
#             a suite of 15,000 tests run whole is one process on one core
#             for minutes while the others idle; sliced, it is spread over
#             them. Each test's state is the same either way (the 16 KiB
#             lines, sliced, have always been compared with a reference
#             that was not).
set -uo pipefail
export LC_ALL=C
runner=$1
bins=$2
here=$(cd "$(dirname "$0")" && pwd)
matrix=${MATRIX:-$here/matrix.txt}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
failed=()
not_run=0

case ${WRAPPER:-} in '') env_name=native ;; qemu*) env_name=qemu ;; *) env_name=${WRAPPER%% *} ;; esac
case ${PAGES:-} in ''|4k|16k) ;; *) echo "PAGES must be 4k or 16k, not ${PAGES}" >&2; exit 2 ;; esac

part_k=0; part_n=1
if [ -n "${PART:-}" ]; then
  part_k=${PART%%/*}; part_n=${PART##*/}
  if ! [[ "$PART" =~ ^[0-9]+/[0-9]+$ ]] || [ "$part_n" -lt 1 ] || [ "$part_k" -ge "$part_n" ]; then
    echo "PART must be k/n with 0 <= k < n, not $PART" >&2; exit 2
  fi
fi
ls "$bins"/*.bin | xargs -n1 basename | sed 's/\.bin$//' | sort > "$work/suites"
if [ "$part_n" -gt 1 ]; then
  # Each suite's weight: its tests that run, upstream's skip list left out
  # (a sixth of the tests; counting them left one part half as busy again
  # as another). Every suite is dealt, with no test to run or none at all.
  grep -h -v '^#' "$here/../skip.txt" | grep . > "$work/skipnames"
  sed "s|.*|$bins/&.map|" "$work/suites" | xargs awk '
    FNR == NR { skip[$1] = 1; next }
    $2 == "t" && $3 ~ /^test_/ {
      f = FILENAME; sub(/.*\//, "", f); sub(/\.map$/, "", f)
      if (!(substr($3, 6) in skip)) c[f]++
    }
    END { for (f in c) print f, c[f] }' "$work/skipnames" > "$work/weights"
  awk 'FNR == NR { w[$1] = $2; next } { print (($1 in w) ? w[$1] : 0), $1 }' \
    "$work/weights" "$work/suites" | sort -k1,1rn -k2,2 | awk -v n="$part_n" -v k="$part_k" '
    { b = 0; for (i = 1; i < n; i++) if (load[i] < load[b]) b = i
      load[b] += $1; if (b == k) { print $2; tests += $1 } }
    END { print tests > "/dev/stderr" }' > "$work/part" 2> "$work/part.tests"
  echo "part $PART: $(wc -l < "$work/part") of $(wc -l < "$work/suites") suites, $(cat "$work/part.tests") tests"
else
  cp "$work/suites" "$work/part"
fi

# The suites of this part that a line's expression names, as an expression
# of their own (nothing when there are none). Without PART, the expression
# itself, as before.
suites_for() {
  if [ "$part_n" = 1 ]; then echo "$1"; return; fi
  local list
  list=$(grep -E -- "$1" "$work/part" | paste -sd'|' -)
  if [ -n "$list" ]; then echo "^($list)\$"; fi
}

record() { # <label> <pages> <suites> <result> <seconds> [counts]
  local counts=${6:-0 0 0 0 0 0 0}
  [ -n "${RESULTS:-}" ] || return 0
  printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$1" "$env_name" "$2" "$part_k/$part_n" "$3" "$4" "$5" \
    "$(echo "$counts" | tr ' ' '\t')" "${PAGES:-all}" >> "$RESULTS"
}

# run <label> <pages> <suites expression> [run-tests.sh flags...], with
# r_max, r_wrapper, r_ref, r_out and r_ignore set by the caller.
run() {
  local label=$1 pages=$2 suites=$3 slug n start secs status keep=""
  shift 3
  n=$(grep -c -E -- "$suites" "$work/part" || true)
  slug=$(echo "$label" | tr -c 'A-Za-z0-9\n' '_' | sed 's/__*/_/g; s/^_//; s/_$//')-$env_name-$pages-part$part_k
  if [ -n "${LOGS:-}" ]; then keep=$LOGS/$slug; fi
  rm -f "$work/result" "$work/failed"
  start=$(date +%s.%N)
  # shellcheck disable=SC2086
  MAX_TESTS="$r_max" WRAPPER="$r_wrapper" STATE_REF="$r_ref" STATE_OUT="$r_out" \
    STATE_IGNORE="$r_ignore" SUITES="$suites" LABEL="$label" KEEP_LOGS="$keep" \
    RESULT_OUT="$work/result" FAILED_OUT="$work/failed" \
    "$here/run-tests.sh" "$runner" "$bins" "$@"
  status=$?
  secs=$(awk -v a="$start" -v b="$(date +%s.%N)" 'BEGIN { printf "%.1f", b - a }')
  echo "$label: ${secs} s"
  if [ -n "${FAILURES:-}" ] && [ -s "$work/failed" ]; then
    awk -v l="$label" -v e="$env_name" -v p="$part_k/$part_n" '{ print l "\t" e "\t" p "\t" $0 }' \
      "$work/failed" >> "$FAILURES"
  fi
  if [ "$status" = 0 ]; then
    record "$label" "$pages" "$n" pass "$secs" "$(cat "$work/result" 2>/dev/null)"
    if [ -n "$keep" ]; then rm -rf "$keep"; fi
  else
    record "$label" "$pages" "$n" fail "$secs" "$(cat "$work/result" 2>/dev/null)"
    failed+=("$label")
    if [ -n "$keep" ]; then mkdir -p "$keep"; cp "$work/failed" "$keep/failed.tsv" 2>/dev/null; fi
  fi
  return "$status"
}

r_max=${REFERENCE_MAX_TESTS:-${MAX_TESTS:-}}; r_wrapper=${WRAPPER:-}; r_ref=""; r_ignore=""
ref_ok=1

echo "::group::reference: every setting at its default"
r_out="$work/reference.state"
run reference 4k "$(suites_for .)" || ref_ok=0
r_out=""
echo "::endgroup::"

# The reference a second time: what differs between two runs with the same
# settings is not the translator's doing, and must be listed in
# nondeterministic.txt for the comparisons below to mean anything.
echo "::group::reference again (the comparison must be stable)"
r_ref="$work/reference.state"
again=$(suites_for "${STABLE_SUITES:-^(instr_m|seq_)}")
if [ -n "$again" ]; then
  run reference-again 4k "$again" || ref_ok=0
else
  echo "no suite of this part to run again"
  record reference-again 4k 0 no-suites 0
fi
echo "::endgroup::"

stop=0
if [ "$ref_ok" = 0 ] && [ "${STOP_EARLY:-1}" != 0 ]; then
  stop=1
  echo "::error::the reference failed, so the matrix lines are not run: a comparison with it would say nothing (STOP_EARLY=0 runs them anyway)"
fi

while IFS=';' read -r label suites flags; do
  case $label in ''|'#'*) continue ;; esac
  label=$(echo "$label" | xargs)
  suites=$(echo "$suites" | xargs)
  if [ -n "${ONLY:-}" ] && ! echo "$label" | grep -qE "$ONLY"; then continue; fi
  pages=4k
  case "$flags" in *'#16k'*) pages=16k ;; esac
  if [ -n "${PAGES:-}" ] && [ "$pages" != "$PAGES" ]; then continue; fi
  if [ "$stop" = 1 ]; then
    echo "not run (the reference failed): $label"
    record "$label" "$pages" 0 skipped 0
    not_run=$((not_run + 1))
    continue
  fi
  echo "::group::$label"
  # A line whose flags end in "#ignore=<field>" leaves that field of the
  # state out of the comparison (see STATE_IGNORE in run-tests.sh).
  ignore=""
  case "$flags" in *'#ignore='*) ignore=${flags##*#ignore=}; flags=${flags%%#ignore=*} ;; esac
  # A line whose flags end in "#16k" runs under qemu with 16 KiB pages, the
  # phone's page size, which makes the translator emit the address fix-up
  # for guest addresses from 0xE0000000 that a 4 KiB host does not need.
  # Only possible when the tests run under qemu (WRAPPER names it).
  wrapper=${WRAPPER:-}
  line_max=${MAX_TESTS:-}
  case "$flags" in *'#16k'*)
    # Short processes: under qemu with a page size that is not the host's, a
    # long-lived process aborts in glibc's allocator (with every translator
    # setting off too, so it is not the translator's doing; see the notes).
    # The abort follows how much one process has been through: it was seen
    # after 4,000 tests at the earliest. So the suites are packed into
    # processes of at most 1,500 tests, and the twelve files with more than
    # that are run in slices (run-tests.sh, MAX_TESTS).
    line_max=1500
    extra=""
    case "$flags" in *'#16k-mmap'*) extra="-E GLIBC_TUNABLES=glibc.malloc.mmap_threshold=8192" ;; esac
    flags=${flags%%#16k*}
    case "$wrapper" in
      qemu-aarch64*) wrapper="qemu-aarch64 -p 16384 $extra ${wrapper#qemu-aarch64}" ;;
      *) echo "skipped (16 KiB pages need qemu): $label"; record "$label" "$pages" 0 skipped 0; echo "::endgroup::"; continue ;;
    esac ;;
  esac
  sel=$(suites_for "$suites")
  if [ -z "$sel" ]; then
    echo "no suite of this part: $label"
    record "$label" "$pages" 0 no-suites 0
    echo "::endgroup::"
    continue
  fi
  r_max=$line_max; r_wrapper=$wrapper; r_ref="$work/reference.state"; r_ignore=$ignore
  # shellcheck disable=SC2086
  run "$label" "$pages" "$sel" $flags
  echo "::endgroup::"
done < "$matrix"

if [ "${#failed[@]}" -gt 0 ] || [ "$not_run" -gt 0 ]; then
  if [ "${#failed[@]}" -gt 0 ]; then echo "::error::failed: ${failed[*]}"; fi
  if [ "$not_run" -gt 0 ]; then echo "::error::$not_run lines not run, the reference having failed"; fi
  exit 1
fi
echo "every configuration passed"
