# hakuX-Boosted (translator-lean): ppc_msr_no_barrier. The system
# libraries bracket their lock-free primitives with mfmsr / mtmsrd rS, 1
# (interrupts off, then the saved state back). Those instructions no longer
# make every guest register current in the context first, so registers
# pinned in host registers stay there across them. These tests keep values
# live across the bracket, inside and outside a lwarx / stwcx. loop, and
# check the machine state register's own value (0x9030 at the start of a
# test; mtmsrd writes only its bit 0x8000).

# The bracket as the libraries write it, round an atomic add.
test_msr_bracket_atomic_add:
  #_ REGISTER_IN r3 0x10002100
  #_ REGISTER_IN r5 0x11
  #_ REGISTER_IN r20 0x0123456789ABCDEF
  li r9, 0x40
  stw r9, 0(r3)
  mfmsr r10
  mtmsrd r13, 1
fm1_retry:
  lwarx r6, 0, r3
  add r6, r6, r5
  stwcx. r6, 0, r3
  bne fm1_retry
  mtmsrd r10, 1
  mfmsr r11
  lwz r7, 0(r3)
  add r8, r20, r7
  blr
  #_ REGISTER_OUT r6 0x51
  #_ REGISTER_OUT r7 0x51
  #_ REGISTER_OUT r8 0x0123456789ABCE40
  #_ REGISTER_OUT r10 0x9030
  #_ REGISTER_OUT r11 0x9030

# The bit mtmsrd writes, cleared and set again, and mtmsr writing all of it,
# with a value computed between.
test_msr_ee_round_trip:
  #_ REGISTER_IN r12 0
  #_ REGISTER_IN r14 0x8000
  mfmsr r10
  mtmsrd r12, 1
  mfmsr r11
  addi r15, r10, 1
  mtmsrd r14, 1
  mfmsr r16
  mtmsr r10
  mfmsr r17
  add r18, r15, r11
  blr
  #_ REGISTER_OUT r11 0x1030
  #_ REGISTER_OUT r15 0x9031
  #_ REGISTER_OUT r16 0x9030
  #_ REGISTER_OUT r17 0x9030
  #_ REGISTER_OUT r18 0xA061

# The bracket in a loop, as a spin lock taken and released each pass, with
# integer, float and vector values carried round it.
test_msr_bracket_in_loop:
  #_ REGISTER_IN r3 0x10002110
  #_ REGISTER_IN r20 5
  #_ REGISTER_IN f20 1.5
  #_ REGISTER_IN v20 [00000001, 00000002, 00000003, 00000004]
  li r9, 0
  stw r9, 0(r3)
  li r21, 0
  li r6, 4
  mtctr r6
  fmr f21, f20
  vor v21, v20, v20
fm3_loop:
  mfmsr r10
  mtmsrd r13, 1
fm3_retry:
  lwarx r7, 0, r3
  add r7, r7, r20
  stwcx. r7, 0, r3
  bne fm3_retry
  mtmsrd r10, 1
  add r21, r21, r7
  fadd f21, f21, f20
  vadduwm v21, v21, v20
  bdnz fm3_loop
  lwz r8, 0(r3)
  mfmsr r11
  blr
  #_ REGISTER_OUT r8 20
  #_ REGISTER_OUT r21 50
  #_ REGISTER_OUT r11 0x9030
  #_ REGISTER_OUT f21 0x401E000000000000
  #_ REGISTER_OUT v21 [00000005, 0000000A, 0000000F, 00000014]

# A call inside the bracket: the callee's own registers and the caller's
# live values round it.
test_msr_bracket_call:
  #_ REGISTER_IN r3 0x10002120
  #_ REGISTER_IN r20 7
  mflr r30
  li r9, 3
  stw r9, 0(r3)
  mfmsr r10
  mtmsrd r13, 1
  bl fm4_callee
  mtmsrd r10, 1
  lwz r8, 0(r3)
  add r21, r20, r8
  mtlr r30
  blr
  #_ REGISTER_OUT r8 10
  #_ REGISTER_OUT r21 17
fm4_callee:
  mfmsr r11
  lwz r12, 0(r3)
  add r12, r12, r20
  stw r12, 0(r3)
  blr
