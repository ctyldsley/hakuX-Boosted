# Leaner A64 code for ordinary guest code (branch `claude/translator-lean`)

Built and tested by CI only (GitHub Actions). Not run on the phone: nothing
here is a speed-up of a game until the device test at the end has been run.
The branch was cut from `claude/xplus-batch1` at `8f3e586`.

## Why

The hottest Black Ops functions of build 218 (12 functions dumped with
`dump_functions_at`, `device-logs/run148/bo218-dump/dumps`, game-derived and
not committed) emit 5.15 host instructions per PowerPC instruction in their
hot code, not counting the block counters `log_translation_stats` adds
(about 0.4 more per guest instruction in that run); the per-instruction
profiles put the total, counters and tail code included, near 9.8, and up
to 24 in vector code. The aim was fewer instructions for the same guest
results, across every title, not a per-game tweak.

## What the dumps showed

Counted per PowerPC instruction over the 12 functions (5,526 guest
instructions); the script was a scratch one, not committed.

| Item in the brief | What the dumps show | Done here |
|---|---|---|
| 1. CR written as 3 bytes after compares | 0.073 `strb` to the context per guest instruction; most compares feed a fused branch and store nothing | No (see "Not done") |
| 2. Registers stored to the context after almost every instruction | 0.276 `str` and 0.225 `ldr` per guest instruction. In the job-queue functions every register stayed in memory because each lock-free primitive is bracketed by `mfmsr`/`mtmsrd`, whose context barriers are sync points for pinning (112 of those instructions in the 12 functions) | Barrier removed at those three instructions (A) |
| 3. FPCR reloaded at each block and loop pass | `ldr`+`msr FPCR` at the head of every vector loop, every pass (fndump_824650B8's loop) | Mode tracked into loop heads (F) |
| 4. vperm/lvsl masks rebuilt at each use | 128-bit constants built 16 bits at a time in x0: 0.16 `movk x0` per guest instruction, 457 in one vector function; a constant vperm control converted at run time | Per-function constant pool (E), constant controls converted when translated (G) |
| 5. Stackpoint push and return check | Present (`a64_compact_stackpoint_push` is already the default) | No |
| 6. `mov w0, wN` before accesses, alignment masks | 0.136 `mov w0, wN` per guest instruction; at memory order 2 each ordered access was `tst`, an inverted branch over a `b`, `add`, `ldapr`, `b`, then the unaligned path inline | Folded into the addressing mode (D); ordered accesses rearranged (C, C2) |
| 7. NaN check, `dmb` round 128-bit accesses | `fcmeq`/`uminv`/`fmov`/`cbnz`/`b` per VMX result (0.038 per guest instruction); its branch is now one instruction (B) | Only through B |
| (found) Inverted branch over an unconditional one | 0.193 such pairs per guest instruction: every branch to out-of-line code and to sequences' local labels took the long form | Short local branches (B) |

## The transformations

Each has its own setting, on by default; turning one off in the config needs
no rebuild (it takes effect for functions translated after it is set, so
set it before the title starts). The reference run of the translator tests
has them all on; each matrix line named here takes one away and is compared
with it test for test.

| | Setting (default true) | What it does | Tests | Matrix lines |
|---|---|---|---|---|
| A | `ppc_msr_no_barrier` (CPU) | `mfmsr`, `mtmsr`, `mtmsrd` get no context barrier. They load or store the context's `msr` field and nothing else (`ppc_emit_control.cc`; this fork's `mtmsrd` calls no global lock); `sc` and the branches keep theirs | `seq_msr_reservation.s` | `lean: msr barrier back` |
| B | `a64_short_local_branches` (a64) | With `a64_short_forward_branches`, every conditional branch of a function may be the one-instruction form, not only those to blocks: out-of-line code, local labels. The size rule is the blocks': a function of 32 KiB to 1 MiB is emitted again with only its bit tests long (a new middle attempt), one over 1 MiB with everything long. `a64_short_branches_test_bit_test_retry` (default false) forces the middle attempt for the tests | every suite | `lean: local branches long`, `lean: bit tests long`, the emit-twice lines |
| C | `a64_ordered_access_out_of_line` (a64) | At `a64_guest_memory_order = 2` the unaligned path of an ordered access is in the function's tail code, reached from x16: the usual path is `add x16`, `tst`, `b.ne`, `ldapr`/`stlr`, four instructions and no branch taken, where it was six or seven with two taken | `seq_ordered_unaligned.s` | `lean: ordered inline`, `lean: ordered, emit twice`, `lean: ordered, bit tests`, `lean: order 2, 16k`, `lean: all, order 2, 18 regs` |
| C2 | `a64_ordered_access_constant_alignment` (a64) | At order 2 an ordered access at a constant address (a global's) has its alignment known when translated: only the path it takes, no test | `seq_ordered_unaligned.s` (constant addresses) | `lean: ordered, alignment at run time` |
| D | `a64_fold_address_extend` (a64) | A load or store through a register whose address needs no fix-up (every one on a 4 KiB host; stack accesses with `a64_stack_access_no_fixup` on a 16 KiB one) uses `[membase, wN, uxtw]` instead of `mov w0, wN` first; a 128-bit store no longer copies its address to x17 | `seq_address_extend.s` | `lean: extend copied`, the 16k lines |
| E | `a64_v128_literal_pool` (a64) | A 128-bit constant no single instruction makes (and a 32 or 64-bit splat that needs a general register) is one `ldr q` from the function's own constants, one entry per value, 16-byte aligned after its call literals; same rules as the call literals (only in a guest function, emitted again without in a function too large to be sure of the reach) | `seq_v128_constants.s` and every vector test | `lean: no v128 literals`, `lean: v128 literals, twice` |
| F | `a64_fpcr_planned_loop_entry` (a64) | A loop's first block (a block a later one branches back to) starts in the FPCR mode its first float instruction needs. Every way in sets it: the block falling in, each branch to it (`PrepareFpcrForBranch`, in the branch shadows of `A64Emitter`), the function's entry. A wrong prediction costs a write, never a wrong mode. With it `a64_fpcr_known_block_entry` is now on by default, and the scheduler's yield puts back the VMX mode a block was known to be in (the thunk restores only the scalar one: a latent fault of `a64_fpcr_known_block_entry`) | `seq_fpcr_loops.s`, `seq_fpcr_blocks.s` | `lean: fpcr, no loop plan`, `lean: fpcr as before`, `lean: fpcr (verify)`, `lean: fpcr, preempt (verify)`; `fpcr verify only` now names `a64_fpcr_known_block_entry=false` |
| G | `a64_permute_constant_control` (a64) | A vperm with a constant control (lvsl/lvsr at a known address, a splat) gets its TBL indices worked out when translated, four instructions less | `seq_v128_constants.s` | `lean: permute at run time` |
| H | `a64_short_branches_stop_early` (a64) | Translation time, not code: an attempt at a function stops as soon as its code passes what a short branch or literal load it has used is certain to reach (32 KiB for a bit test, 1 MiB otherwise), instead of emitting the rest only to throw it away. The retry it was bound for follows unchanged, so the code kept is the same. `a64_short_branches_test_stop_early` (default false) stops at 64 bytes for the tests | every suite | `lean: stop early, test`, `lean: stop early, order 2` |

`before translator-lean` runs the whole suite with all of them off, the
translator as it was, against the new defaults.

How each test catches a fault:

- `seq_fpcr_loops.s`: the guest rounds up; a VMX add of 1.0 and 2^-24 is a
  tie, 1.0 to nearest and 0x3F800001 rounded up, and a scalar 1/3 ends in
  ...5556 rounded up and ...5555 to nearest. A way into a loop left in the
  wrong mode shows in v1 or r7. Loops fallen into, entered only by a branch,
  with two back edges, nested, with a call, skippable, and at a function's
  entry.
- `seq_ordered_unaligned.s`: 2, 4 and 8-byte accesses, floats, the
  byte-reversed forms, unaligned and aligned, in a loop that walks the
  alignment, and constant addresses of both kinds; read back byte by byte.
- `seq_address_extend.s`: address registers whose upper 32 bits are set
  (words, indexed, floats, vectors with a constant store, a loop that
  changes the upper half), read back through a clean address.
- `seq_msr_reservation.s`: values live across `mfmsr`/`mtmsrd` round
  `lwarx`/`stwcx.` loops and a call, in a loop, with the msr's own bits.
- `seq_v128_constants.s`: lvsl/lvsr controls, the same constants twice in a
  function, splat controls with bits above the five vperm reads.

## Static counts on the dumped functions

From the build 218 dumps, by counting the patterns each transformation
removes from the hot code (everything up to the last instruction of guest
code; tail code and data not counted, block counters left out). This is an
estimate of the new code, not a dump of it: the device run below gives the
real counts at the same addresses. A (fewer context stores and loads round
`mfmsr`/`mtmsrd`) and F (fewer FPCR writes per loop pass, a run-time count)
are not in it.

| Function | PowerPC | Host before | per guest | B | C | C2 | D | E | G | Host after | per guest |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 824650B8 | 20 | 108 | 5.40 | 4 | 0 | 0 | 2 | 9 | 0 | 93 | 4.65 |
| 82465388 | 22 | 98 | 4.45 | 2 | 0 | 0 | 3 | 0 | 0 | 93 | 4.23 |
| 824CF050 | 189 | 716 | 3.79 | 6 | 9 | 2 | 28 | 0 | 0 | 671 | 3.55 |
| 82544EE8 | 111 | 962 | 8.67 | 30 | 45 | 2 | 15 | 0 | 0 | 870 | 7.84 |
| 825450A8 | 347 | 2,309 | 6.65 | 62 | 93 | 2 | 31 | 0 | 0 | 2,121 | 6.11 |
| 82545308 | 195 | 1,351 | 6.93 | 36 | 54 | 2 | 15 | 0 | 0 | 1,244 | 6.38 |
| 82546470 | 397 | 1,446 | 3.64 | 35 | 42 | 0 | 16 | 0 | 0 | 1,353 | 3.41 |
| 82546628 | 106 | 629 | 5.93 | 15 | 18 | 0 | 7 | 0 | 0 | 589 | 5.56 |
| 825E7DD0 | 709 | 4,155 | 5.86 | 167 | 72 | 0 | 73 | 846 | 0 | 2,997 | 4.23 |
| 825E80C8 | 519 | 3,067 | 5.91 | 127 | 54 | 0 | 58 | 584 | 0 | 2,244 | 4.32 |
| 82619D78 | 2,245 | 11,370 | 5.06 | 510 | 1,527 | 0 | 72 | 9 | 0 | 9,252 | 4.12 |
| 82620D40 | 666 | 2,239 | 3.36 | 75 | 228 | 0 | 28 | 0 | 0 | 1,908 | 2.86 |
| **All** | **5,526** | **28,450** | **5.15** | **1,069** | **2,142** | **8** | **348** | **1,448** | **0** | **23,435** | **4.24** |

So about 18% fewer host instructions in this hot code (28%
in the two vector functions), from B, C, D and E almost entirely. C counts
the inline unaligned path and the branch over it, three instructions per
ordered access (2,142 / 3 = 714 ordered accesses with an address test);
the unaligned path still exists, out of line. G finds nothing in these
functions: their vperm controls come in registers (a loop-invariant control
in a pinned register), which this does not fold.

## The CI benchmark (jit-bench)

`gh workflow run jit-bench.yml --ref claude/translator-lean -f base=8f3e586
-f settings="a64_guest_memory_order=2"` (the `settings` input is new on this
branch: both sides run with it, as the device does). GitHub's ARM64 runner,
not the phone. Every workload's result checked against the host compiler's.

| Run | Settings | Code size, bytes per guest instruction (geometric mean over the images, 4 KiB / 16 KiB pages) | Workload host instructions retired (geometric mean) | Workload time | Translation time |
|---|---|---|---|---|---|
| 47569535148, `36bab9b` (A to D, F) | order 2 | -4.1% / -2.7% | -5.0% | -3.3% | +2.2% |
| 47570601438, `12129b8` (all eight) | order 2 | -4.6% / -3.1% | -5.1% | -2.7% | +2.5% |
| 47571070555, `12129b8` (all eight) | order 0 | -2.1% / -0.9% | -3.1% | -2.6% | +3.6% (xsdk_test +11.5%, xsdk_m55_check +12.0%) |
| 47571788276, `7bcd5e0` (all nine) | order 0 | -2.1% / -1.0% | -3.1% | -0.8% | +2.6% (xsdk_test +5.5%, xsdk_m55_check +6.0%) |

Translation time rose most on the largest images: with short local branches more functions over 32 KiB use a short bit test, and each was emitted whole, thrown away and emitted again. `7bcd5e0` adds `a64_short_branches_stop_early` (on; test setting `a64_short_branches_test_stop_early`, matrix lines "lean: stop early, test" and "lean: stop early, order 2"): an attempt stops as soon as its code passes what a short branch or literal load it used is certain to reach. The code kept is the same. Run 47571788276 is that commit, also at order 0: code size and host instructions are the same as at `12129b8` (the same code kept), and translation time on the two largest images falls from +11.5% and +12.0% to +5.5% and +6.0%. What remains is the part of a large function emitted before the attempt stops (up to 32 KiB) and the planning passes. The workload time differs between the two order-0 runs (-2.6% and -0.8%) with the same code: that is the runner, which is why the host instruction counts are the measure to trust here.

Per workload at order 2, all eight: host instructions particles -11.1%,
vector -10.6%, float -7.9%, single -7.6%, virtual -6.6%, branchy -6.2%,
memory -4.0%, interp -3.8%; time particles -12.9%, memory -5.4%, branchy
-4.4%, vector -4.3%. The xsdk titles are translated whole, not run: their
code is 3.7% to 5.1% smaller. The functions refused (5 in xsdk_m55_check,
1 in xsdk_test, data the function list takes for code) are refused by the
base too. The workloads have few 128-bit constants in their hot loops, so
E adds little there; the dumps say it is the largest single saving in
Black Ops' vector code.

## Not done, for a later round

- Item 1, the CR bytes: one 32-bit store of lt/gt/eq/so would need SO
  merged in; the dead store pass already drops most. A wider look at what
  the remaining 0.073 per guest instruction feed (calls, returns) would
  say whether it is worth it.
- Item 2 beyond A: the context stores and loads (0.5 per guest
  instruction) are what pinning leaves; the cost model declines registers
  busy round calls. That is the translator-wide work, not this.
- Item 4 for loop-invariant controls: a vperm control in a pinned register
  is converted (`eor`, `and` with two `movi`) every pass. Converting it once
  where it is loaded would need the pin to hold the host form.
- Item 5, the stackpoint push and return check, and item 7, the NaN check
  and the `dmb` round 128-bit accesses: small in these profiles, last as
  the brief said.
- The two `movi` of a vperm with a register control could come from the
  constant pool as one pair, or be kept in two reserved vector registers.

## Device test plan

For the session that runs the tablet, with the APK of this branch from CI.
The configs are in `device-logs/y700/cfg` (outside the repository); all
three have memory order 2 and the scheduler off, as for build 218.

1. Dumps and counts: `bash tools/bo-menu.sh bo-lean-dump
   device-logs/y700/cfg/bo-dump.toml`. Its `[CPU]` has

   ```toml
   dump_functions_at = '82465388,824650B8,82545308,825450A8,82620D40,82544EE8,82546470,82546628,825E7DD0,82619D78,825E80C8,824CF050'
   log_translation_stats = true
   ```

   The 12 dumps' host instruction counts against the table above are the
   real before and after (the same script counts both).

2. Speed: `bash tools/bo-menu.sh bo-lean device-logs/y700/cfg/bo-nostats.toml`,
   Black Ops to its menu at 2.88 GHz: fps against build 218's 51.3.

3. FPCR check: `bash tools/bo-menu.sh bo-lean-verify
   device-logs/y700/cfg/translator-lean-verify.toml` (bo-nostats with
   `log_translation_stats = true` and `a64_fpcr_known_block_entry_verify =
   true`). The TranslationStats line's FPCR mismatch count must stay 0: a
   block, loop heads included, taken to start in a mode FPCR is not in.

4. Gears of War to its first fight at memory order 2 (`tools/gears-bench.sh`
   with `bench-lean-nosched.toml`): the ordered paths, and the unaligned
   `std` that crashed it before level 2 handled it.

5. If anything breaks, set these false in `[a64]` (`ppc_msr_no_barrier` in
   `[CPU]`), one at a time, in this order: `a64_fpcr_planned_loop_entry`
   with `a64_fpcr_known_block_entry`, `ppc_msr_no_barrier`,
   `a64_v128_literal_pool`, `a64_ordered_access_out_of_line`,
   `a64_ordered_access_constant_alignment`, `a64_fold_address_extend`,
   `a64_short_local_branches`, `a64_permute_constant_control`. A saved config
   that holds `a64_fpcr_known_block_entry = false` keeps it off (the
   build 218 configs do not hold it).
