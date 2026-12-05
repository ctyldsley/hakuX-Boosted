# hakuX-Boosted (translator-lean): a64_fpcr_planned_loop_entry. A loop's
# first block starts in the FPCR mode its own float code is predicted to
# need, and every way into it sets that mode first: the block that falls
# into it, each branch to it (the back edge included), and the function's
# entry when the loop is the function's first block.
#
# Every test sets the guest to round up. Scalar float code must then round
# up and VMX float code must round to nearest:
#  - fdiv 1.0 / 3.0 is 0x3FD5555555555556 rounded up and ...5555 rounded to
#    nearest (what it gives if it runs in the VMX mode);
#  - vaddfp 1.0 + 2^-24 is a tie: 1.0 (0x3F800000) to nearest, 0x3F800001
#    rounded up (what it gives if it runs in the scalar mode). Added again
#    and again it stays 1.0 to nearest and grows rounded up.
# So a way in that leaves the wrong mode shows in r7 or in v1.

.macro ROUND_UP
  lis r4, 0x1000
  ori r4, r4, 0x1100
  li r0, 2
  std r0, 8(r4)
  lfd f7, 8(r4)
  mtfsf 0xFF, f7
.endm
.macro QUOTIENT_OUT
  stfd f4, 0(r4)
  ld r7, 0(r4)
  li r0, 0
  std r0, 8(r4)
  lfd f7, 8(r4)
  mtfsf 0xFF, f7
.endm

# A loop whose first block is VMX and whose body ends in scalar code,
# fallen into from scalar code: the mode is set before the block, and on
# the back edge.
test_fpcr_plan_vector_loop:
  #_ REGISTER_IN f2 1.5
  #_ REGISTER_IN f3 2.5
  #_ REGISTER_IN f5 1.0
  #_ REGISTER_IN f6 3.0
  #_ REGISTER_IN v1 [3F800000, 3F800000, 3F800000, 3F800000]
  #_ REGISTER_IN v3 [33800000, 33800000, 33800000, 33800000]
  ROUND_UP
  fadd f1, f2, f3
  li r6, 3
  mtctr r6
fl1_loop:
  vaddfp v1, v1, v3
  fdiv f4, f5, f6
  bdnz fl1_loop
  QUOTIENT_OUT
  blr
  #_ REGISTER_OUT r7 0x3FD5555555555556
  #_ REGISTER_OUT v1 [3F800000, 3F800000, 3F800000, 3F800000]

# The other way round: a scalar first block, a VMX end, entered from VMX
# code.
test_fpcr_plan_scalar_loop:
  #_ REGISTER_IN f5 1.0
  #_ REGISTER_IN f6 3.0
  #_ REGISTER_IN v1 [3F800000, 3F800000, 3F800000, 3F800000]
  #_ REGISTER_IN v3 [33800000, 33800000, 33800000, 33800000]
  ROUND_UP
  vaddfp v4, v1, v3
  li r6, 3
  mtctr r6
fl2_loop:
  fdiv f4, f5, f6
  vaddfp v1, v1, v3
  bdnz fl2_loop
  QUOTIENT_OUT
  blr
  #_ REGISTER_OUT r7 0x3FD5555555555556
  #_ REGISTER_OUT v1 [3F800000, 3F800000, 3F800000, 3F800000]
  #_ REGISTER_OUT v4 [3F800000, 3F800000, 3F800000, 3F800000]

# A loop entered only by branches: the code above jumps to the test at its
# bottom, so nothing falls into the first block. The branch back sets the
# mode on both its paths, so the scalar code after the loop sets it back.
test_fpcr_plan_entered_by_branch:
  #_ REGISTER_IN f2 1.5
  #_ REGISTER_IN f3 2.5
  #_ REGISTER_IN f5 1.0
  #_ REGISTER_IN f6 3.0
  #_ REGISTER_IN v1 [3F800000, 3F800000, 3F800000, 3F800000]
  #_ REGISTER_IN v3 [33800000, 33800000, 33800000, 33800000]
  ROUND_UP
  fadd f1, f2, f3
  li r6, 3
  b fl3_check
fl3_loop:
  vaddfp v1, v1, v3
  fadd f1, f1, f2
fl3_check:
  addi r6, r6, -1
  cmpwi r6, 0
  bge fl3_loop
  fdiv f4, f5, f6
  QUOTIENT_OUT
  blr
  #_ REGISTER_OUT r7 0x3FD5555555555556
  #_ REGISTER_OUT r6 0xFFFFFFFFFFFFFFFF
  #_ REGISTER_OUT v1 [3F800000, 3F800000, 3F800000, 3F800000]

# Nested loops: a scalar outer loop round a VMX inner one. The inner loop's
# first block is fallen into in scalar mode; the outer back edge leaves the
# inner loop in VMX mode.
test_fpcr_plan_nested:
  #_ REGISTER_IN f5 1.0
  #_ REGISTER_IN f6 3.0
  #_ REGISTER_IN v1 [3F800000, 3F800000, 3F800000, 3F800000]
  #_ REGISTER_IN v3 [33800000, 33800000, 33800000, 33800000]
  ROUND_UP
  li r8, 2
fl4_outer:
  fdiv f4, f5, f6
  li r6, 2
  mtctr r6
fl4_inner:
  vaddfp v1, v1, v3
  bdnz fl4_inner
  addi r8, r8, -1
  cmpwi r8, 0
  bne fl4_outer
  QUOTIENT_OUT
  blr
  #_ REGISTER_OUT r7 0x3FD5555555555556
  #_ REGISTER_OUT r8 0
  #_ REGISTER_OUT v1 [3F800000, 3F800000, 3F800000, 3F800000]

# A call in the loop: the callee ends in scalar code and the mode is not
# known after it, so the back edge sets the VMX mode again.
test_fpcr_plan_call_in_loop:
  #_ REGISTER_IN f5 1.0
  #_ REGISTER_IN f6 3.0
  #_ REGISTER_IN v1 [3F800000, 3F800000, 3F800000, 3F800000]
  #_ REGISTER_IN v3 [33800000, 33800000, 33800000, 33800000]
  mflr r30
  ROUND_UP
  li r6, 3
  mtctr r6
fl5_loop:
  vaddfp v1, v1, v3
  bl fl5_callee
  bdnz fl5_loop
  QUOTIENT_OUT
  mtlr r30
  blr
  #_ REGISTER_OUT r7 0x3FD5555555555556
  #_ REGISTER_OUT v1 [3F800000, 3F800000, 3F800000, 3F800000]
fl5_callee:
  fdiv f4, f5, f6
  blr

# A function whose first block is the loop's: the mode is set at its entry.
test_fpcr_plan_first_block:
  #_ REGISTER_IN f2 1.5
  #_ REGISTER_IN f3 2.5
  #_ REGISTER_IN f5 1.0
  #_ REGISTER_IN f6 3.0
  #_ REGISTER_IN v1 [3F800000, 3F800000, 3F800000, 3F800000]
  #_ REGISTER_IN v3 [33800000, 33800000, 33800000, 33800000]
  mflr r30
  ROUND_UP
  fadd f1, f2, f3
  li r6, 3
  mtctr r6
  bl fl6_callee
  fdiv f4, f5, f6
  QUOTIENT_OUT
  mtlr r30
  blr
  #_ REGISTER_OUT r7 0x3FD5555555555556
  #_ REGISTER_OUT v1 [3F800000, 3F800000, 3F800000, 3F800000]
fl6_callee:
  vaddfp v1, v1, v3
  bdnz fl6_callee
  blr

# A loop that a branch may skip: its first block is fallen into from the
# block of that branch, and the block after it is reached in two modes.
test_fpcr_plan_skippable_taken:
  #_ REGISTER_IN r3 1
  #_ REGISTER_IN f2 1.5
  #_ REGISTER_IN f3 2.5
  #_ REGISTER_IN f5 1.0
  #_ REGISTER_IN f6 3.0
  #_ REGISTER_IN v1 [3F800000, 3F800000, 3F800000, 3F800000]
  #_ REGISTER_IN v3 [33800000, 33800000, 33800000, 33800000]
  ROUND_UP
  fadd f1, f2, f3
  li r6, 3
  mtctr r6
  cmpwi r3, 0
  beq fl7_skip
fl7_loop:
  vaddfp v1, v1, v3
  fadd f1, f1, f2
  bdnz fl7_loop
fl7_skip:
  fdiv f4, f5, f6
  QUOTIENT_OUT
  blr
  #_ REGISTER_OUT r7 0x3FD5555555555556
  #_ REGISTER_OUT v1 [3F800000, 3F800000, 3F800000, 3F800000]

test_fpcr_plan_skippable_skipped:
  #_ REGISTER_IN r3 0
  #_ REGISTER_IN f2 1.5
  #_ REGISTER_IN f3 2.5
  #_ REGISTER_IN f5 1.0
  #_ REGISTER_IN f6 3.0
  #_ REGISTER_IN v1 [3F800000, 3F800000, 3F800000, 3F800000]
  #_ REGISTER_IN v3 [33800000, 33800000, 33800000, 33800000]
  ROUND_UP
  fadd f1, f2, f3
  li r6, 3
  mtctr r6
  cmpwi r3, 0
  beq fl8_skip
fl8_loop:
  vaddfp v1, v1, v3
  fadd f1, f1, f2
  bdnz fl8_loop
fl8_skip:
  fdiv f4, f5, f6
  QUOTIENT_OUT
  blr
  #_ REGISTER_OUT r7 0x3FD5555555555556
  #_ REGISTER_OUT v1 [3F800000, 3F800000, 3F800000, 3F800000]

# A VMX loop whose body branches back from two places (a continue and the
# bottom), one of them from scalar code.
test_fpcr_plan_two_back_edges:
  #_ REGISTER_IN f2 1.5
  #_ REGISTER_IN f3 2.5
  #_ REGISTER_IN f5 1.0
  #_ REGISTER_IN f6 3.0
  #_ REGISTER_IN v1 [3F800000, 3F800000, 3F800000, 3F800000]
  #_ REGISTER_IN v3 [33800000, 33800000, 33800000, 33800000]
  ROUND_UP
  li r6, 4
fl9_loop:
  vaddfp v1, v1, v3
  addi r6, r6, -1
  andi. r9, r6, 1
  fadd f1, f2, f3
  bne fl9_loop
  vaddfp v4, v1, v3
  cmpwi r6, 0
  bne fl9_loop
  fdiv f4, f5, f6
  QUOTIENT_OUT
  blr
  #_ REGISTER_OUT r7 0x3FD5555555555556
  #_ REGISTER_OUT r6 0
  #_ REGISTER_OUT v1 [3F800000, 3F800000, 3F800000, 3F800000]
  #_ REGISTER_OUT v4 [3F800000, 3F800000, 3F800000, 3F800000]
