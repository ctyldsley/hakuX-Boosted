# hakuX-Boosted (translator-lean): a64_v128_literal_pool and
# a64_permute_constant_control. A vector constant no single instruction
# makes is loaded from the function's own constants (one entry per value);
# a vperm with a constant control has its indices converted when it is
# translated. lvsl and lvsr with a constant address give such constants, and
# vspltisb a constant control.

# A control from lvsl at a constant address, used by vperm: the classic
# unaligned load's shuffle.
test_v128_lvsl_constant_vperm:
  #_ REGISTER_IN v1 [00010203, 04050607, 08090A0B, 0C0D0E0F]
  #_ REGISTER_IN v2 [10111213, 14151617, 18191A1B, 1C1D1E1F]
  li r4, 3
  lvsl v3, 0, r4
  vperm v4, v1, v2, v3
  blr
  #_ REGISTER_OUT v3 [03040506, 0708090A, 0B0C0D0E, 0F101112]
  #_ REGISTER_OUT v4 [03040506, 0708090A, 0B0C0D0E, 0F101112]

# lvsr, and the two constants twice each in one function (one entry each).
test_v128_lvsr_and_repeats:
  #_ REGISTER_IN v1 [00010203, 04050607, 08090A0B, 0C0D0E0F]
  #_ REGISTER_IN v2 [10111213, 14151617, 18191A1B, 1C1D1E1F]
  li r4, 3
  lvsr v3, 0, r4
  vperm v4, v1, v2, v3
  li r5, 9
  lvsl v5, 0, r5
  vperm v6, v1, v2, v5
  lvsr v7, 0, r4
  vperm v8, v2, v1, v7
  lvsl v9, 0, r5
  vperm v10, v2, v1, v9
  blr
  #_ REGISTER_OUT v3 [0D0E0F10, 11121314, 15161718, 191A1B1C]
  #_ REGISTER_OUT v4 [0D0E0F10, 11121314, 15161718, 191A1B1C]
  #_ REGISTER_OUT v6 [090A0B0C, 0D0E0F10, 11121314, 15161718]
  #_ REGISTER_OUT v8 [1D1E1F00, 01020304, 05060708, 090A0B0C]
  #_ REGISTER_OUT v10 [191A1B1C, 1D1E1F00, 01020304, 05060708]

# Splat controls: every byte the same index, one of them with bits above
# the five vperm uses.
test_v128_splat_control:
  #_ REGISTER_IN v1 [00010203, 04050607, 08090A0B, 0C0D0E0F]
  #_ REGISTER_IN v2 [10111213, 14151617, 18191A1B, 1C1D1E1F]
  vspltisb v3, 5
  vperm v4, v1, v2, v3
  vspltisb v5, -1
  vperm v6, v1, v2, v5
  vspltisb v7, -14
  vperm v8, v1, v2, v7
  blr
  #_ REGISTER_OUT v4 [05050505, 05050505, 05050505, 05050505]
  #_ REGISTER_OUT v6 [1F1F1F1F, 1F1F1F1F, 1F1F1F1F, 1F1F1F1F]
  #_ REGISTER_OUT v8 [12121212, 12121212, 12121212, 12121212]

# A constant control used in a loop, the data changing each pass.
test_v128_constant_control_loop:
  #_ REGISTER_IN v1 [00010203, 04050607, 08090A0B, 0C0D0E0F]
  #_ REGISTER_IN v2 [10111213, 14151617, 18191A1B, 1C1D1E1F]
  li r4, 1
  li r6, 3
  mtctr r6
fv1_loop:
  lvsl v3, 0, r4
  vperm v1, v1, v2, v3
  bdnz fv1_loop
  blr
  #_ REGISTER_OUT v1 [03040506, 0708090A, 0B0C0D0E, 0F101010]
