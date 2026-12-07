# hakuX-Boosted: switch statements (ppc_jump_tables and
# ppc_jump_tables_extend_functions). A switch is a bounds check, a table
# read and mtctr; bctr. With the settings on, the bctr branches to the cases
# as labels inside the function, for the targets read from the table, and
# the function scanner keeps the cases in the function and steps over a
# table that follows the bctr. Off, every bctr is an indirect jump out of the
# function. The results must be the same either way: the CI matrix runs
# these with the settings off and compares.
#
# The shapes: a table of addresses; a table of byte offsets scaled by four
# and added to a base (its five bytes end mid-word); a table of signed
# halfword offsets; a computed jump into a run of branches (no table
# load); and a state machine whose cases branch back to the dispatch, with
# a case that lies before the bctr and an instruction that is not part of
# the dispatch between the bounds check and the bctr. Expected values are
# worked out by hand.

# r3 = index; returns r4. Absolute addresses, two indices sharing a case.
jt_abs:
  cmplwi cr6, r3, 5
  bgt cr6, .jt_abs_default
  lis r11, .jt_abs_table@ha
  addi r11, r11, .jt_abs_table@l
  rlwinm r0, r3, 2, 0, 29
  lwzx r0, r11, r0
  mtctr r0
  bctr
.jt_abs_table:
  .long .jt_abs_c0
  .long .jt_abs_c1
  .long .jt_abs_c2
  .long .jt_abs_c1
  .long .jt_abs_c3
  .long .jt_abs_c0
.jt_abs_c0:
  li r4, 100
  b .jt_abs_out
.jt_abs_c1:
  li r4, 200
  b .jt_abs_out
.jt_abs_c2:
  li r4, 300
  b .jt_abs_out
.jt_abs_c3:
  li r4, 400
  b .jt_abs_out
.jt_abs_default:
  li r4, 7
.jt_abs_out:
  blr

# r3 = index; returns r4. Byte offsets, in instructions from the base; each
# case is two instructions.
jt_byte:
  cmplwi cr7, r3, 4
  bgt cr7, .jt_byte_default
  lis r12, .jt_byte_table@ha
  addi r12, r12, .jt_byte_table@l
  lbzx r0, r12, r3
  lis r12, .jt_byte_base@ha
  addi r12, r12, .jt_byte_base@l
  rlwinm r0, r0, 2, 0, 29
  add r12, r12, r0
  mtctr r12
  bctr
.jt_byte_table:
  .byte 0, 2, 4, 0, 6
  .align 2
.jt_byte_base:
  li r4, 11
  blr
  li r4, 22
  blr
  li r4, 33
  blr
  li r4, 44
  blr
.jt_byte_default:
  li r4, 5
  blr

# r3 = index; returns r4. Signed halfword offsets from the dispatch, one of
# them backwards to a case before it.
jt_half:
  mflr r0
  b .jt_half_check
.jt_half_back:
  li r4, 1000
  blr
.jt_half_check:
  cmplwi cr1, r3, 2
  bgt cr1, .jt_half_default
.jt_half_dispatch:
  lis r11, .jt_half_table@ha
  addi r11, r11, .jt_half_table@l
  rlwinm r10, r3, 1, 0, 30
  lhax r10, r11, r10
  lis r9, .jt_half_dispatch@ha
  addi r9, r9, .jt_half_dispatch@l
  add r9, r9, r10
  mtctr r9
  bctr
.jt_half_table:
  .short .jt_half_back - .jt_half_dispatch
  .short .jt_half_c1 - .jt_half_dispatch
  .short .jt_half_c2 - .jt_half_dispatch
  .align 2
.jt_half_c1:
  li r4, 2000
  blr
.jt_half_c2:
  li r4, 3000
  blr
.jt_half_default:
  li r4, 9
  blr

# r3 = index; returns r4. A computed jump into a run of branches. Case 2
# goes back before the bctr with index 0, which is not bounds-checked again.
jt_branches:
  li r4, 0
  cmplwi cr6, r3, 3
  bgt cr6, .jt_br_out
.jt_br_again:
  lis r12, .jt_br_run@ha
  addi r12, r12, .jt_br_run@l
  rlwinm r0, r3, 2, 0, 29
  add r12, r12, r0
  mtctr r12
  bctr
.jt_br_run:
  b .jt_br_c0
  b .jt_br_c1
  b .jt_br_c2
  b .jt_br_c3
.jt_br_c0:
  addi r4, r4, 1
  b .jt_br_out
.jt_br_c1:
  addi r4, r4, 2
  b .jt_br_out
.jt_br_c2:
  addi r4, r4, 4
  li r3, 0
  b .jt_br_again
.jt_br_c3:
  addi r4, r4, 8
.jt_br_out:
  blr

# r3 = first state. r4 counts dispatches, r5 sums what the states add.
# State 4's case lies before the dispatch; state 3 leaves.
jt_loop:
  mflr r0
  li r4, 0
  li r5, 0
  b .jt_loop_top
.jt_loop_s4:
  addi r5, r5, 1000
  li r3, 0
.jt_loop_top:
  cmplwi cr6, r3, 4
  bgt cr6, .jt_loop_out
  addi r4, r4, 1
  lis r11, .jt_loop_table@ha
  addi r11, r11, .jt_loop_table@l
  rlwinm r0, r3, 2, 0, 29
  lwzx r0, r11, r0
  mtctr r0
  bctr
.jt_loop_table:
  .long .jt_loop_s0
  .long .jt_loop_s1
  .long .jt_loop_s2
  .long .jt_loop_out
  .long .jt_loop_s4
.jt_loop_s0:
  addi r5, r5, 1
  li r3, 2
  b .jt_loop_top
.jt_loop_s1:
  addi r5, r5, 10
  li r3, 3
  b .jt_loop_top
.jt_loop_s2:
  addi r5, r5, 100
  li r3, 1
  b .jt_loop_top
.jt_loop_out:
  blr

test_jumptable_absolute:
  mflr r31
  li r3, 0
  bl jt_abs
  mr r5, r4
  li r3, 2
  bl jt_abs
  mr r6, r4
  li r3, 3
  bl jt_abs
  mr r7, r4
  li r3, 4
  bl jt_abs
  mr r8, r4
  li r3, 5
  bl jt_abs
  mr r9, r4
  li r3, 6
  bl jt_abs
  mr r10, r4
  li r3, -1
  bl jt_abs
  mr r14, r4
  mtlr r31
  blr
  #_ REGISTER_OUT r5 100
  #_ REGISTER_OUT r6 300
  #_ REGISTER_OUT r7 200
  #_ REGISTER_OUT r8 400
  #_ REGISTER_OUT r9 100
  #_ REGISTER_OUT r10 7
  #_ REGISTER_OUT r14 7

test_jumptable_byte_offsets:
  mflr r31
  li r3, 0
  bl jt_byte
  mr r5, r4
  li r3, 1
  bl jt_byte
  mr r6, r4
  li r3, 2
  bl jt_byte
  mr r7, r4
  li r3, 3
  bl jt_byte
  mr r8, r4
  li r3, 4
  bl jt_byte
  mr r9, r4
  li r3, 9
  bl jt_byte
  mr r10, r4
  mtlr r31
  blr
  #_ REGISTER_OUT r5 11
  #_ REGISTER_OUT r6 22
  #_ REGISTER_OUT r7 33
  #_ REGISTER_OUT r8 11
  #_ REGISTER_OUT r9 44
  #_ REGISTER_OUT r10 5

test_jumptable_halfword_offsets:
  mflr r31
  li r3, 0
  bl jt_half
  mr r5, r4
  li r3, 1
  bl jt_half
  mr r6, r4
  li r3, 2
  bl jt_half
  mr r7, r4
  li r3, 3
  bl jt_half
  mr r8, r4
  mtlr r31
  blr
  #_ REGISTER_OUT r5 1000
  #_ REGISTER_OUT r6 2000
  #_ REGISTER_OUT r7 3000
  #_ REGISTER_OUT r8 9

test_jumptable_branch_run:
  mflr r31
  li r3, 0
  bl jt_branches
  mr r5, r4
  li r3, 1
  bl jt_branches
  mr r6, r4
  li r3, 2
  bl jt_branches
  mr r7, r4
  li r3, 3
  bl jt_branches
  mr r8, r4
  li r3, 7
  bl jt_branches
  mr r9, r4
  mtlr r31
  blr
  #_ REGISTER_OUT r5 1
  #_ REGISTER_OUT r6 2
  #_ REGISTER_OUT r7 5
  #_ REGISTER_OUT r8 8
  #_ REGISTER_OUT r9 0

test_jumptable_state_machine:
  mflr r31
  li r3, 0
  bl jt_loop
  mr r6, r4
  mr r7, r5
  li r3, 4
  bl jt_loop
  mr r8, r4
  mr r9, r5
  li r3, 9
  bl jt_loop
  mr r10, r4
  mr r14, r5
  mtlr r31
  blr
  #_ REGISTER_OUT r6 4
  #_ REGISTER_OUT r7 111
  #_ REGISTER_OUT r8 5
  #_ REGISTER_OUT r9 1111
  #_ REGISTER_OUT r10 0
  #_ REGISTER_OUT r14 0
