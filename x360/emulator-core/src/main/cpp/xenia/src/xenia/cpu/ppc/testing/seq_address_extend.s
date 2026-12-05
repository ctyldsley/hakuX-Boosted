# hakuX-Boosted (translator-lean): a64_fold_address_extend. A load or store
# through a register takes the low 32 bits of the guest's register in its
# addressing mode ([membase, wN, uxtw]) instead of a zero-extending copy
# into w0. A guest address is 32 bits whatever the register's upper half
# holds, so every test here gives the address register upper bits that must
# be ignored, and reads back through a clean copy of the address.

# Words and doublewords.
test_address_high_bits_word:
  #_ REGISTER_IN r4 0xFFFFFFFF10002000
  #_ REGISTER_IN r5 0x12345678
  #_ REGISTER_IN r10 0x0123456789ABCDEF
  stw r5, 0(r4)
  std r10, 8(r4)
  lis r9, 0x1000
  ori r9, r9, 0x2000
  lwz r6, 0(r9)
  ld r7, 8(r9)
  lwz r8, 0(r4)
  ld r11, 8(r4)
  blr
  #_ REGISTER_OUT r6 0x12345678
  #_ REGISTER_OUT r7 0x0123456789ABCDEF
  #_ REGISTER_OUT r8 0x12345678
  #_ REGISTER_OUT r11 0x0123456789ABCDEF

# The indexed forms, with the upper bits in the index register.
test_address_high_bits_indexed:
  #_ REGISTER_IN r4 0x10002020
  #_ REGISTER_IN r12 0x8000000000000004
  #_ REGISTER_IN r5 0x9ABCDEF0
  stwx r5, r4, r12
  lis r9, 0x1000
  ori r9, r9, 0x2024
  lwz r6, 0(r9)
  lwzx r7, r4, r12
  lbzx r8, r4, r12
  blr
  #_ REGISTER_OUT r6 0x9ABCDEF0
  #_ REGISTER_OUT r7 0x9ABCDEF0
  #_ REGISTER_OUT r8 0x9A

# Floats.
test_address_high_bits_float:
  #_ REGISTER_IN r4 0x7FFFFFFF10002040
  #_ REGISTER_IN f1 2.5
  stfs f1, 0(r4)
  stfd f1, 8(r4)
  lis r9, 0x1000
  ori r9, r9, 0x2040
  lwz r6, 0(r9)
  ld r7, 8(r9)
  lfs f2, 0(r4)
  lfd f3, 8(r4)
  blr
  #_ REGISTER_OUT r6 0x40200000
  #_ REGISTER_OUT r7 0x4004000000000000
  #_ REGISTER_OUT f2 0x4004000000000000
  #_ REGISTER_OUT f3 0x4004000000000000

# Vectors: lvx and stvx (which clear the address's low four bits), a
# constant stored (its value built in a scratch register), and the address
# in a register the store's byte swap does not touch.
test_address_high_bits_vector:
  #_ REGISTER_IN r4 0xFFFFFFFF1000206C
  #_ REGISTER_IN v1 [01234567, 89ABCDEF, 02468ACE, 13579BDF]
  stvx v1, 0, r4
  lis r9, 0x1000
  ori r9, r9, 0x2060
  lwz r6, 4(r9)
  lvx v2, 0, r9
  lvx v3, 0, r4
  vspltisw v4, 5
  addi r10, r4, 16
  stvx v4, 0, r10
  lwz r7, 28(r9)
  lvx v5, 0, r10
  blr
  #_ REGISTER_OUT r6 0x89ABCDEF
  #_ REGISTER_OUT v2 [01234567, 89ABCDEF, 02468ACE, 13579BDF]
  #_ REGISTER_OUT v3 [01234567, 89ABCDEF, 02468ACE, 13579BDF]
  #_ REGISTER_OUT r7 5
  #_ REGISTER_OUT v5 [00000005, 00000005, 00000005, 00000005]

# The address register written in a loop, its upper half changing with it.
test_address_high_bits_loop:
  #_ REGISTER_IN r4 0x1000208000000000
  li r6, 4
  mtctr r6
  lis r9, 0x1000
  ori r9, r9, 0x2080
  rldimi r4, r9, 0, 32
  li r12, 1
  sldi r12, r12, 32
  li r7, 0
fa1_loop:
  stw r6, 0(r4)
  lwz r8, 0(r4)
  add r7, r7, r8
  addi r6, r6, 1
  addi r4, r4, 4
  add r4, r4, r12
  bdnz fa1_loop
  lwz r10, 12(r9)
  blr
  #_ REGISTER_OUT r7 22
  #_ REGISTER_OUT r10 7
