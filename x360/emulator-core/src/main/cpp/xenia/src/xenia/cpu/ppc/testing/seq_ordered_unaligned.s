# hakuX-Boosted (translator-lean): loads and stores at addresses that are
# not naturally aligned, and the same at aligned ones. With
# a64_guest_memory_order = 2 a 2, 4 or 8-byte access takes LDAPR or STLR
# when its address is aligned and a plain access with a barrier when it is
# not (those fault on such an address); a64_ordered_access_out_of_line puts
# the second path in the function's out-of-line code. Both paths must read
# and write the same bytes. Outside order 2 these are plain accesses.

# A word at an odd address, then its bytes one by one (big-endian).
test_ordered_word_unaligned:
  #_ REGISTER_IN r4 0x10002001
  #_ REGISTER_IN r5 0x12345678
  stw r5, 0(r4)
  lwz r6, 0(r4)
  lbz r7, 0(r4)
  lbz r8, 3(r4)
  blr
  #_ REGISTER_OUT r6 0x12345678
  #_ REGISTER_OUT r7 0x12
  #_ REGISTER_OUT r8 0x78

# The same at an aligned address.
test_ordered_word_aligned:
  #_ REGISTER_IN r4 0x10002010
  #_ REGISTER_IN r5 0x12345678
  stw r5, 0(r4)
  lwz r6, 0(r4)
  lbz r7, 0(r4)
  lbz r8, 3(r4)
  blr
  #_ REGISTER_OUT r6 0x12345678
  #_ REGISTER_OUT r7 0x12
  #_ REGISTER_OUT r8 0x78

# Halfwords at an odd address; lha sign-extends.
test_ordered_half_unaligned:
  #_ REGISTER_IN r4 0x10002021
  #_ REGISTER_IN r5 0x9ABC
  sth r5, 0(r4)
  lhz r6, 0(r4)
  lha r7, 0(r4)
  lbz r8, 1(r4)
  blr
  #_ REGISTER_OUT r6 0x9ABC
  #_ REGISTER_OUT r7 0xFFFFFFFFFFFF9ABC
  #_ REGISTER_OUT r8 0xBC

# A doubleword at a 4-byte aligned address (the case that faulted in Gears
# of War with LDAPR/STLR), and its two words.
test_ordered_double_word_aligned4:
  #_ REGISTER_IN r4 0x10002034
  #_ REGISTER_IN r5 0x0123456789ABCDEF
  std r5, 0(r4)
  ld r6, 0(r4)
  lwz r7, 0(r4)
  lwz r8, 4(r4)
  blr
  #_ REGISTER_OUT r6 0x0123456789ABCDEF
  #_ REGISTER_OUT r7 0x01234567
  #_ REGISTER_OUT r8 0x89ABCDEF

# A doubleword at an odd address.
test_ordered_double_odd:
  #_ REGISTER_IN r4 0x10002043
  #_ REGISTER_IN r5 0xFEDCBA9876543210
  std r5, 0(r4)
  ld r6, 0(r4)
  lbz r7, 0(r4)
  lbz r8, 7(r4)
  blr
  #_ REGISTER_OUT r6 0xFEDCBA9876543210
  #_ REGISTER_OUT r7 0xFE
  #_ REGISTER_OUT r8 0x10

# Single and double floats at unaligned addresses (they go through w17 and
# x17 on the ordered path).
test_ordered_float_unaligned:
  #_ REGISTER_IN r4 0x10002052
  #_ REGISTER_IN r9 0x10002064
  #_ REGISTER_IN f1 1.5
  stfs f1, 0(r4)
  lfs f2, 0(r4)
  lwz r6, 0(r4)
  stfd f1, 0(r9)
  lfd f3, 0(r9)
  ld r7, 0(r9)
  blr
  #_ REGISTER_OUT f2 0x3FF8000000000000
  #_ REGISTER_OUT r6 0x3FC00000
  #_ REGISTER_OUT f3 0x3FF8000000000000
  #_ REGISTER_OUT r7 0x3FF8000000000000

# The byte-reversed forms at unaligned addresses.
test_ordered_byte_reversed_unaligned:
  #_ REGISTER_IN r4 0x10002073
  #_ REGISTER_IN r5 0x12345678
  #_ REGISTER_IN r9 0x10002085
  #_ REGISTER_IN r10 0x0123456789ABCDEF
  stwbrx r5, 0, r4
  lwz r6, 0(r4)
  lwbrx r7, 0, r4
  sthbrx r5, 0, r9
  lhz r8, 0(r9)
  addi r9, r9, 8
  stdbrx r10, 0, r9
  ld r11, 0(r9)
  ldbrx r12, 0, r9
  blr
  #_ REGISTER_OUT r6 0x78563412
  #_ REGISTER_OUT r7 0x12345678
  #_ REGISTER_OUT r8 0x7856
  #_ REGISTER_OUT r11 0xEFCDAB8967452301
  #_ REGISTER_OUT r12 0x0123456789ABCDEF

# Unaligned and aligned accesses mixed in a loop, so that the out-of-line
# path is entered and left many times from the same function.
test_ordered_unaligned_loop:
  #_ REGISTER_IN r4 0x10002101
  li r6, 8
  mtctr r6
  li r7, 0
fo1_loop:
  stw r6, 0(r4)
  lwz r8, 0(r4)
  add r7, r7, r8
  std r7, 8(r4)
  ld r9, 8(r4)
  addi r6, r6, 1
  addi r4, r4, 1
  bdnz fo1_loop
  blr
  #_ REGISTER_OUT r7 92
  #_ REGISTER_OUT r9 92
  #_ REGISTER_OUT r4 0x10002109

# Constant addresses (built in the same block, so the translator sees
# them): a64_ordered_access_constant_alignment emits only the path each
# takes, ordered when aligned and plain with a barrier when not.
test_ordered_constant_addresses:
  #_ REGISTER_IN r5 0x12345678
  #_ REGISTER_IN r10 0x0123456789ABCDEF
  lis r4, 0x1000
  ori r4, r4, 0x2201
  stw r5, 0(r4)
  lwz r6, 0(r4)
  sth r5, 4(r4)
  lhz r7, 4(r4)
  lis r9, 0x1000
  ori r9, r9, 0x2210
  stw r5, 0(r9)
  lwz r8, 0(r9)
  std r10, 4(r9)
  ld r11, 4(r9)
  std r10, 8(r9)
  ld r12, 8(r9)
  lbz r14, 3(r9)
  blr
  #_ REGISTER_OUT r6 0x12345678
  #_ REGISTER_OUT r7 0x5678
  #_ REGISTER_OUT r8 0x12345678
  #_ REGISTER_OUT r11 0x0123456789ABCDEF
  #_ REGISTER_OUT r12 0x0123456789ABCDEF
  #_ REGISTER_OUT r14 0x78
