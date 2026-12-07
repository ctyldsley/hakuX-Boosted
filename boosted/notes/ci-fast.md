# ci-fast: the translator tests in about a quarter of an hour

Branch `claude/ci-fast`, cut from `claude/xplus-batch1` at `59611cd`. Files:
`.github/workflows/translator-tests.yml` (new), `.github/workflows/boosted.yml`
(the old job removed), this file, and in `cpu/ppc/testing/ci/`:
`run-matrix.sh`, `run-tests.sh`, `summary.py` (new). Nothing the app builds
changes; no test, matrix line, flag or expected result changes.

## Before and after

Wall time from the push to the translator tests' result. Every run below is
of the same translator code (`59611cd`; the new runs' commits change only
CI files) and the same 84-line matrix.

| Run | Commit | How | Wall time | Result |
|---|---|---|---:|---|
| 47422240123 | `8f3e586` | single job, qemu | 4 h 04 min | failed: `jumptable_state_machine`, 3 processes died (exit 139) |
| 47571826880 | `869f2ad` (translator-lean) | single job, qemu | 2 h 44 min | failed: the same test, processes died (exit 139) |
| **47887789788** | **`59611cd`** (this branch's base) | **single job, qemu** | **2 h 16 min 42 s** | failed: a process died (exit 139) in "frame chain (verify)", 1 state differed in "extended pool" |
| 47907339762 | `c0c59da` | 4 native + 6 qemu parts | 22 min 39 s | passed |
| 47912991373 | `db6ad31` | 2 native + 8 qemu parts, balanced | 17 min 40 s | passed |
| **47916773210** | **`2983924`** | **2 + 8, qemu reference sliced** | **16 min 6 s** | **passed** |

In the last run: build 1 min 3 s; the two native parts 5 min 20 s and
5 min 34 s; the eight qemu parts 8 min 36 s to 13 min 17 s; the summary
11 s. One qemu part waited 5 min 38 s for a runner, because the same push
also starts the app build, the difftest and the bench workflows (a free
plan runs 20 jobs at a time); without that wait the run takes about
14 min 30 s. It used about 95 runner minutes, against 137 to 244 for the
single job.

The first run's build took 4 min 16 s (the apt mirror and a cold cache);
the qemu parts' spread in it (10 to 15 minutes of work) came from dealing
suites by every test in their map files, a sixth of which the skip list
leaves out, and from the qemu reference running a 15,600-test suite as one
process on one core. Both are fixed (see "What the workflow does"). What
spread is left is mostly the runners: the same part, with the same suites,
spent 600 s on tests in one run and 776 s in the next.

## What the workflow does

`translator-tests.yml`, on every push to `claude/**` and `boosted/**` that
the paths filter lets through, on pull requests, and by hand (Actions,
"hakuX-Boosted translator tests", Run workflow):

1. **build** (x86): cross-builds `xenia-cpu-ppc-tests` for ARM64 exactly as
   the old job did (clang, `aarch64-cross.cmake`, the same ccache key) and
   assembles the test binaries (`gen-tests.sh`, binutils cached as before).
   Both go into one tar artifact, so every later job runs the same binary on
   the same test binaries.
2. **lines-4k**, 2 jobs on `ubuntu-24.04-arm` (Neoverse N2): the 73 matrix
   lines without `#16k`, natively, no qemu. The suites are dealt to the
   parts by the number of their tests that run (upstream's skip list left
   out; largest first, each to the part with the fewest so far, which comes
   out even to one test), and each job runs every one of those lines on its
   part.
3. **lines-16k**, 8 jobs on `ubuntu-24.04` under qemu: the 11 `#16k` lines.
   They need 16 KiB pages, which only qemu gives (`qemu-aarch64 -p 16384`; an
   ARM64 runner has 4 KiB pages), so they run as they always have, in
   processes of at most 1,500 tests, with the allocator retry.
4. **summary**: downloads every part's results and checks, line by line,
   that every line of `matrix.txt` has a result from every part of its group
   and that each passed. One table, one row a line, with the slowest part's
   time and all parts' time; red if anything failed or is missing.

Each part runs **its own reference first**: the reference (every setting at
its default) and its second run (the stability check over
`^(instr_m|seq_)`) on the suites of its part, in the same place as its lines:
natively for the 4 KiB group, under qemu at 4 KiB pages for the 16 KiB group,
which is what the 16 KiB lines were always compared with. Every line is
compared with that reference test for test, as before. The reference is made
per part rather than once and shared, so that the native lines are compared
with a native reference and the qemu lines with a qemu one. In the 16 KiB
group the reference packs and slices its suites at 4,000 tests
(`REFERENCE_MAX_TESTS`) so that a large suite is spread over the four cores;
each test's state is the same either way (the 16 KiB lines, sliced at 1,500,
have always been compared with a reference that was not sliced).

**Stopping early.** When a part's reference or its second run fails (a
test fails, a process dies, the two runs differ), that part runs no line:
each is recorded as "not run" and the job fails at once, a few minutes in,
instead of comparing every line with a broken reference. `STOP_EARLY=0`
turns this off.

**Timeouts.** The test step of each part may take 35 minutes, the job 45.
One test process is killed after 600 s natively, 1,500 s under qemu
(`PROCESS_TIMEOUT`), and is then counted as a process that did not finish,
with the suite it was in.

**What a failure leaves.** Each part's step summary has a table of every run
it made (tests, failed, states compared, states that differ, processes that
did not finish, seconds) and then every failure: the failed test, the test
whose state differs, or the process that did not finish with its exit
status (139 is signal 11), the suite it was in and its slice. When a part
fails, the outputs and logs of every failing run, the lists of suites each
of its processes had, and the state difference (`state.diff`, "<" this run,
">" the reference) are uploaded as `logs-4k-<part>` or `logs-16k-<part>`.
`results-*` (two small TSV files a part) are uploaded always, and
`translator-tests-combined` holds the summary's table as TSV.

**By hand: qemu everywhere.** Run the workflow by hand with "qemu
everywhere" ticked and the 4 KiB lines run under qemu on x86 too, in 10
parts of about 40 minutes each, for a crash that may be qemu's own (see
"Signal 11"). Their processes are packed and sliced at 4,000 tests and the
test step may take 60 minutes: under qemu every line's processes take
seconds each to start in every part (about 20 minutes a part in all), and
a 15,600-test suite run whole is one process of over four minutes, in each
of the 16 runs over every suite, which took the first such run
(47920168428) past its 35 minutes in 9 parts of 10. A run by hand and a
push's run on the same branch do not cancel each other.

### The scripts

`run-matrix.sh` runs as before when none of these is set (except that it
now stops when the reference fails):

- `PAGES=4k|16k`: only the lines without, or with, `#16k`.
- `PART=k/n`: only part k of the suites, for the reference and every line.
- `REFERENCE_MAX_TESTS`: `MAX_TESTS` for the reference and its second run
  only.
- `RESULTS`, `FAILURES`: TSV files to append each run's counts and failures
  to (`summary.py` reads them); `LOGS`: a folder for each failing run's
  outputs.
- `STOP_EARLY=0`: run the lines even when the reference failed.

`run-tests.sh` gained `PROCESS_TIMEOUT`, `RESULT_OUT` (the counts),
`FAILED_OUT` (one line per failure) and `STATE_DIFF_OUT`; a process that
does not finish now gets one line naming its exit status, the suite it was
in and its slice. `summary.py job` writes one part's table, `summary.py all`
the check over all parts.

To run a part on an ARM64 Linux machine, with the runner and test binaries
from a run's `ppc-tests-build` artifact (`tar -xzf ppc-tests.tar.gz`):

    PAGES=4k PART=0/2 RESULTS=r.tsv FAILURES=f.tsv \
      cpu/ppc/testing/ci/run-matrix.sh ./xenia-cpu-ppc-tests ./bin
    python3 cpu/ppc/testing/ci/summary.py job r.tsv f.tsv

## Coverage, line for line

The same 84 lines, with the same flags on the same suites, plus the
reference and its second run. Against the single job on the same commit
(47887789788), the last run (47916773210) ran **the same number of tests on
every line**, 141,982 on each full-suite line, but one: "frame chain
(verify)", 605 there because one of its processes died, 760 now. The whole
table is at the end of this file.

What is different:

1. **The 73 lines without `#16k` run natively, not under qemu.** They are
   compared with a native reference made by the same binary. The
   translator takes the same paths either way: the host features it checks
   are FEAT_LSE (reserved loads and stores) and FEAT_LRCPC (memory order 2),
   which the Neoverse N2 runners and qemu's default "max" CPU both have.
   What is lost is qemu itself as a second machine for those lines: a
   failure only qemu shows (see "Signal 11") no longer shows on a push.
   "Qemu everywhere" by hand brings it back.
2. **The stability check (the reference's second run) now runs in both
   places**, natively and under qemu, where it ran only under qemu.
3. **The test processes are packed differently.** Each part runs its own
   share of a line's suites, so a process holds fewer suites than it did
   in the single job (four processes for all of a line's suites).
4. **"States compared" counts differ slightly**, though every state is
   compared as before: 141,961 in the single job, 141,964 natively in 2
   parts, 141,978 under qemu in 8. Eighteen test names occur in two suites
   each (for example `test_lwzu_1` in `instr_lwz.s` and `instr_lwzu.s`), and
   the state file names a test by its name alone. One job counts such a
   name once and compares its two states as a pair; parts that hold the two
   suites apart count it once each. (A test's state line could carry its
   suite too; not changed here, since it is the tests' own format.)
5. **New:** the reference stops the matrix when it fails, and a process is
   killed after 600 s (native) or 1,500 s (qemu).

## Signal 11

In the single job under qemu, every run since `3fba0d9` has had test
processes die with exit status 139 (signal 11), in different lines each
time: "simplify skip (verify)", "coalesce (verify), stress" and "fpcr known
entry (verify)" in 47422240123; "frame chain (verify)" in 47887789788, which
also had one test's state differ from the reference's in "extended pool", a
line whose flags are all at their defaults now, the reference's settings.

**Natively, none of it showed.** Three runs (47907339762, 47912991373,
47916773210) ran all 73 lines natively, 219 line runs including all five of
those lines, with no process dying, no state differing and no failure.
Under qemu in the same runs (the reference at 4 KiB pages and the 11
16 KiB lines, 8 or 6 parts each) nothing died either, but those are not the
lines that crashed.

**Under qemu in parts, none of it showed either, so far.** The first run by
hand with "qemu everywhere" (47920168428) ran the 4 KiB lines under qemu in
10 parts with the single job's process shapes (no slicing). Nine parts ran
out of time (see "By hand: qemu everywhere"), but 519 runs of a line on a
part's suites had finished by then (every one of the 73 lines in at least
one part, 48 of them in 9 or 10), with no process dying and no state
differing.

A second run by hand, with the slices and the longer limits (47930015857),
was still going when this was written; its result is not recorded here.

For translator-lean: the crashes have not shown natively, and under qemu
they have shown only in the single job. That points at qemu, or at timing
its slower emulation exposes, more than at the code the translator emits
for these tests; but it is not proof, and the packing of tests into
processes may matter: in the single job a line's suites went to four
processes, a quarter of them each; in parts a process holds fewer.

## Paths filter

A push or pull request whose changed files all match one of these runs no
translator tests (the full list is in the workflow):

- notes and docs: any `*.md`, `boosted/notes/`, `boosted/docs/`,
  `x360/docs/`;
- GPU: xenia's `gpu/`, `boosted/drivers/`;
- UI: xenia's `ui/`, except the headers at its top (`ui/*.h`; four of them,
  `ui_drawer.h`, `ui_event.h`, `virtual_key.h` and `window_listener.h`, are
  compiled into the test runner);
- app code: `android/`, `x360/app/`, the emulator core's Java, resources,
  assets and manifest, xenia's `app/`, and the Android glue directly in
  `x360/emulator-core/src/main/cpp/` (except `aarch64_disasm.*`, which the
  runner is built with).

Anything else runs the tests, and anything under xenia's `cpu/` (the
translator and the tests, `cpu/ppc/testing/`) always does, whatever else
the commit touches, as does a change to the workflow. What the runner is
built from was found by following the includes of every source
`ci/CMakeLists.txt` compiles: xenia's `base/`, `cpu/`, `memory.*`,
`xbox.h`, `guest_pointers.h`, one header each of `apu/` and `kernel/`, the
four `ui/` headers and `aarch64_disasm.*`; nothing of `gpu/`, `app/` or
`hid/`.

Things to know:

- GitHub compares at most 300 changed files. A push of more than that runs
  the tests only if one of the first 300 matches; with this filter, unless
  the first 300 are all notes, docs, GPU, UI or app files. Run the workflow
  by hand to be sure.
- A push the filter leaves out starts no run, so it no longer cancels a run
  that is going (the old job was cancelled by every push, notes included).
  Checked: the push of `b7f68cf`, the first version of this note alone,
  started the app build and the difftest (which have no such filter) but
  no translator-test run, and the run by hand that was going went on.
- Not left out, though they never reach the runner: `native/`, `hw/`,
  `mods/`, `tests/`, `external/fex`, xenia's `hid/` and `vfs/`, and xenia's
  `apu/` and `kernel/` (one header each is in the runner). Each could be
  added if the owner wants fewer runs.

## Caching

- The PowerPC assembler (binutils 2.24 with the VMX128 patch) stays cached
  as before; the runner's compile stays behind the same ccache key.
- The test binaries take 2 seconds to assemble, so they are made once per
  run in the build job and handed to every part with the runner, rather
  than cached between runs: a cache would save nothing measurable, and
  building them each run means a changed test source can never meet a
  stale binary.

## Matrix lines that overlap

No line was removed or changed; these are for the owner to decide. "Today's
defaults" is the key: when the jit-speed and overhaul work turned settings
on by default, lines written to test them came to run the reference's own
settings. If a default is turned off again, they test it again.

**Lines at the reference's settings.** Fifteen 4 KiB lines set only flags
that are now at their defaults: "short backward branches", "compact
stackpoint push", "pinning", "mcrf, exact", "wide pinning", "dead stores,
all", "fuse, short branches", "linked calls", "extended pool", "coalesce",
"elide copies", "tight sequences", "lean calls", "lean calls, long
branches", "narrow rotate". Each re-runs the reference on its suites, a
stability check and nothing more; "tight sequences" does it over every
suite, and the other fourteen's suites are all within that. ("16k, defaults"
is the same at 16 KiB pages, a real check.)

**Lines inside another line** (the same settings that differ from the
defaults, the same page size, and suites within the other's):

| Line | Within |
|---|---|
| pinning (verify) | wide pinning (verify) |
| preempt checks, preempt checks, pinning | dead stores, preempt checks |
| coalesce, 3 pins, old pool | wide stress |
| fuse, flags cache, pins; narrow rotate, copies | elide copies, pins |
| lean calls, emit twice | short forward, emit twice |
| ABI flags, guard, pointer | dead stores, ABI |

**Full-suite lines that contain another full-suite line's settings and
add some**, so the larger finds what the smaller would, unless the added
settings hide it: "wide stress (verify)" = "wide stress" + `a64_pin_verify`;
"coalesce, stress" = "extended pool, from top" + `pin_guest_registers_stress`;
"overhaul, stress, preempt" = "overhaul, everything" + `guest_scheduler`,
`pin_guest_registers_stress`, `register_allocation_from_top`; "overhaul, ABI
flags" = "overhaul, everything" + `eliminate_dead_context_stores=3` (and
"dead stores, ABI" + the overhaul settings); "overhaul 18, shared 4" =
"overhaul, everything" + `a64_frame_chain`, `a64_scratch_gpr_pool`,
`a64_shared_guest_registers=4`, `a64_longjmp_unconfirmed_is_mismatch`,
`pin_guest_registers_max_int=14`.

What narrowing would save is small now: natively a full-suite line costs
about 35 s of runner time over the two parts and a small line about 2 s.
The 37 lines above come to under 5 runner minutes and less than a minute of
wall time. Under qemu they were most of an hour. The 16 KiB lines, which
are the wait now, have no such overlap.

## Tuning

The number of parts is set in the build job's "Plan" step (`n=2` native
parts, `q=8` qemu parts; for "qemu everywhere" `n=10` with `MAX_TESTS` 4,000
and 60 minutes for the tests). More parts cut each
job's time, but each part also runs the reference on its suites and costs a
runner's start-up (about a minute), and every job of a push shares the 20
runners at a time. The summary job reads the numbers from the plan, so
nothing else needs changing.

## The last run, line for line

Against the single job on the same commit (47887789788). "States compared"
differs as point 4 of "Coverage" explains.

| Line | Where now | Tests run, single job | Tests run, parts | States compared, single job / parts | Parts |
|---|---|---:|---:|---:|---|
| reference | native | 141982 | 141982 | 0 / 0 | passed |
| reference-again | native | 425 | 425 | 420 / 422 | passed |
| reference | qemu | 141982 | 141982 | 0 / 0 | passed |
| reference-again | qemu | 425 | 425 | 420 / 423 | passed |
| short backward branches | native | 1108 | 1108 | 1090 / 1093 | passed |
| compact stackpoint push | native | 760 | 760 | 747 / 748 | passed |
| thunk fpcr compare | native | 1505 | 1505 | 1487 / 1488 | passed |
| simplify skip (verify) | native | 2871 | 2871 | 2850 / 2853 | passed |
| simplify skip | native | 1755 | 1755 | 1737 / 1740 | passed |
| pinning (verify) | native | 1108 | 1108 | 1090 / 1093 | passed |
| pinning | native | 1108 | 1108 | 1090 / 1093 | passed |
| pinning, 3 integer | native | 1108 | 1108 | 1090 / 1093 | passed |
| preempt checks | native | 760 | 760 | 747 / 748 | passed |
| preempt checks, pinning | native | 760 | 760 | 747 / 748 | passed |
| mcrf, exact | native | 425 | 425 | 420 / 422 | passed |
| wide pinning (verify) | native | 2871 | 2871 | 2850 / 2853 | passed |
| wide pinning | native | 1835 | 1835 | 1817 / 1820 | passed |
| wide pinning, all | native | 1835 | 1835 | 1817 / 1820 | passed |
| wide stress (verify) | native | 141982 | 141982 | 141961 / 141964 | passed |
| wide stress | native | 141982 | 141982 | 141961 / 141964 | passed |
| wide stress, 1 integer | native | 1888 | 1888 | 1867 / 1870 | passed |
| wide stress, preempt | native | 760 | 760 | 747 / 748 | passed |
| dead stores, flags | native | 1490 | 1490 | 1485 / 1487 | passed |
| dead stores, all | native | 2871 | 2871 | 2850 / 2853 | passed |
| dead stores (verify) | native | 1490 | 1490 | 1485 / 1487 | passed |
| dead stores, ABI | native | 124853 | 124853 | 124832 / 124835 | passed |
| dead stores, ABI (verify) | native | 1309 | 1309 | 1304 / 1306 | passed |
| fuse, short branches | native | 2005 | 2005 | 1987 / 1990 | passed |
| short forward, emit twice | native | 2871 | 2871 | 2850 / 2853 | passed |
| constants across blocks | native | 2091 | 2091 | 2073 / 2076 | passed |
| constants (verify) | native | 1311 | 1311 | 1306 / 1308 | passed |
| linked calls | native | 929 | 929 | 911 / 914 | passed |
| translate ahead | native | 929 | 929 | 911 / 914 | passed |
| everything | native | 141982 | 141982 | 141961 / 141964 | passed |
| extended pool | native | 2871 (1 state differed) | 2871 | 2850 / 2853 | passed |
| extended pool, from top | native | 141982 | 141982 | 141961 / 141964 | passed |
| coalesce | native | 2871 | 2871 | 2850 / 2853 | passed |
| coalesce, stress | native | 141982 | 141982 | 141961 / 141964 | passed |
| coalesce (verify), stress | native | 2871 | 2871 | 2850 / 2853 | passed |
| coalesce, 3 pins, old pool | native | 2871 | 2871 | 2850 / 2853 | passed |
| elide copies | native | 2871 | 2871 | 2850 / 2853 | passed |
| elide copies, pins | native | 2871 | 2871 | 2850 / 2853 | passed |
| fuse, flags cache, pins | native | 2871 | 2871 | 2850 / 2853 | passed |
| tight sequences | native | 141982 | 141982 | 141961 / 141964 | passed |
| lean calls | native | 929 | 929 | 911 / 914 | passed |
| lean calls, long branches | native | 929 | 929 | 911 / 914 | passed |
| lean calls, emit twice | native | 929 | 929 | 911 / 914 | passed |
| narrow rotate | native | 983 | 983 | 978 / 980 | passed |
| narrow rotate, copies | native | 983 | 983 | 978 / 980 | passed |
| dead stores, preempt checks | native | 2871 | 2871 | 2850 / 2853 | passed |
| overhaul, everything | native | 141982 | 141982 | 141961 / 141964 | passed |
| overhaul, stress, preempt | native | 141982 | 141982 | 141961 / 141964 | passed |
| overhaul, ABI flags | native | 124853 | 124853 | 124832 / 124835 | passed |
| frame chain | native | 141982 | 141982 | 141961 / 141964 | passed |
| frame chain (verify) | native | 605 (a process died, exit 139) | 760 | 651 / 748 | passed |
| overhaul, all, frame chain | native | 1888 | 1888 | 1867 / 1870 | passed |
| overhaul, stress, chain (v) | native | 760 | 760 | 747 / 748 | passed |
| ABI flags, guard, pointer | native | 257 | 257 | 256 / 256 | passed |
| overhaul, ABI, guard, chain | native | 1008 | 1008 | 989 / 992 | passed |
| fpcr known entry | native | 1225 | 1225 | 1209 / 1210 | passed |
| fpcr known entry (verify) | native | 897 | 897 | 884 / 885 | passed |
| fpcr verify only | native | 343 | 343 | 343 / 343 | passed |
| overhaul, all, chain, fpcr | native | 1271 | 1271 | 1253 / 1256 | passed |
| shared registers alone | native | 1108 | 1108 | 1090 / 1093 | passed |
| 18 registers, from the top | native | 1194 | 1194 | 1176 / 1179 | passed |
| overhaul 18, shared 4 | native | 141982 | 141982 | 141961 / 141964 | passed |
| overhaul 18, shared 6, stress | native | 1178 | 1178 | 1160 / 1163 | passed |
| overhaul 18, shared 4 (cv) | native | 929 | 929 | 911 / 914 | passed |
| overhaul 18, shared 4 (pv) | native | 929 | 929 | 911 / 914 | passed |
| overhaul 18, shared 2, array | native | 929 | 929 | 911 / 914 | passed |
| overhaul 18, shared 4, ABI | native | 927 | 927 | 909 / 912 | passed |
| memory order 1 | native | 886 | 886 | 868 / 871 | passed |
| memory order 2 | native | 886 | 886 | 868 / 871 | passed |
| memory order 2, 18 regs | native | 1911 | 1911 | 1890 / 1893 | passed |
| before jit-speed defaults | native | 141982 | 141982 | 141961 / 141964 | passed |
| jump tables off | native | 256 | 256 | 256 / 256 | passed |
| jump tables, scanner as before | native | 256 | 256 | 256 / 256 | passed |
| 16k, defaults | qemu, 16 KiB | 2871 | 2871 | 2850 / 2867 | passed |
| 16k, stack accesses | qemu, 16 KiB | 1888 | 1888 | 1867 / 1884 | passed |
| 16k, stack (verify) | qemu, 16 KiB | 1888 | 1888 | 1867 / 1884 | passed |
| 16k, wide stress | qemu, 16 KiB | 1888 | 1888 | 1867 / 1884 | passed |
| everything, 16k | qemu, 16 KiB | 141982 | 141982 | 141961 / 141978 | passed |
| 16k, fix-up bit tests | qemu, 16 KiB | 1888 | 1888 | 1867 / 1884 | passed |
| 16k, fix-up bit tests, pins | qemu, 16 KiB | 1888 | 1888 | 1867 / 1884 | passed |
| overhaul, everything, 16k | qemu, 16 KiB | 141982 | 141982 | 141961 / 141978 | passed |
| overhaul, all, chain, 16k | qemu, 16 KiB | 501 | 501 | 501 / 501 | passed |
| overhaul 18, shared 4, 16k | qemu, 16 KiB | 760 | 760 | 747 / 758 | passed |
| memory order 2, 16k | qemu, 16 KiB | 538 | 538 | 525 / 536 | passed |
