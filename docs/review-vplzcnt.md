# VPLZCNT, VPMADD52 and VPMASKMOV review

The four SDM 093 Vol. 2C entries cover 24 [indexed forms](instruction-forms.tsv).
The APM references give PDF pages in revision 4.11 Vol. 4.
All opcodes use map 0F38 and prefix 66.

| SDM | APM | Instruction | Opcode | Forms | CPU feature |
| --- | --- | --- | --- | ---: | --- |
| 5-562 | 3507, 3509 | VPLZCNTD/Q | EVEX W0/W1 44 | 6 | AVX512CD |
| 5-565 | 3535 | VPMADD52HUQ | W1 B5 | 5 | AVX512IFMA (EVEX), AVX_IFMA (VEX) |
| 5-568 | 3537 | VPMADD52LUQ | W1 B4 | 5 | AVX512IFMA (EVEX), AVX_IFMA (VEX) |
| 5-571 | 3539, 3541 | VPMASKMOVD/Q | VEX W0/W1 8C, 8E | 8 | AVX2 |

The EVEX XMM and YMM forms also require AVX512VL. Both test hosts
advertise the EVEX features and AVX2. The four VEX multiply-add forms
require CPUID.7.1:EAX[23]. Both CPUs and the [model profile](../model/insn_baseline.sail)
clear it. Both register and memory encodings raised #UD, including
unmapped memory. This checks rejection only. Arithmetic for those four
forms remains outside this profile.

## Semantics

* [VPLZCNT](../model/insn_evex_arith.sail) uses the unary
  [PU_Lzcnt](../model/insn_simd.sail) operation on each dword or
  qword. An all-zero element returns its width. The source is ModR/M
  r/m and the encoded vvvv field is reserved.
* [VPMADD52](../model/insn_evex_fma.sail) multiplies bits 51:0 of each
  unsigned input from vvvv and r/m. B5 selects bits 103:52 of the
  product and B4 selects 51:0. The full old qword is the addend and
  addition wraps modulo 2^64. The EVEX operations support merge and
  zero masks. A memory broadcast reads one element. Compressed
  displacement scales by that element width or the full vector size.
* [VPMASKMOV](../model/insn_vex_arith.sail) takes mask signs from
  vvvv. Opcode 8C loads enabled elements and zeros the others. Opcode
  8E stores enabled elements and preserves the remaining memory. Both
  require memory. The [shared memory helpers](../model/insn_simd.sail)
  check accesses before stores, using the first and last enabled byte
  on Intel and enabled elements on AMD. See the
  [masked transfer review](review-valign.md). Both CPUs suppressed
  faults for disabled elements in these RAM tests. The APM allows
  implementation variation. This review does not address MMIO ordering
  or paging A/D updates for masked-off addresses.

The vector destinations clear bits above VL. The operations preserve
RFLAGS and do not raise SIMD floating-point exceptions. The source and
bit ranges follow the operand tables and element sizes. SDM observations
[594](intel-sdm-issues.md#sdm-594) through [599](intel-sdm-issues.md#sdm-599)
record the broadcast, encoding, bit range and intrinsic questions.

## Differential tests

I ran the added generators against the model built at `7a429ad2` on
the local Ryzen Threadripper 7980X and the Xeon Platinum 8562Y+ on
xeon3. Each count below is per CPU, including both harness fills for
the first two rows.

| Test | Passed | Coverage |
| --- | ---: | --- |
| [Leading zeros and IFMA](../kvm/kvm-tests-avx-special.cpp) | 516/516 | Every leading bit, zero, product bit 52, ignored upper inputs, accumulator carry, aliases, masks, broadcast, disp8, page boundaries, invalid controls and XCR0 |
| [Integer mask move](../kvm/kvm-tests-avx-vex.cpp) | 1,344/1,344 | Every sign pattern at an unaligned address, both directions, aliases, noncanonical addresses, split elements, sparse page crossings, register encoding and XCR0 |
| [VM86 and protected 16-bit](../kvm/test-vm86.cpp) | 288/288 | Register and memory forms, segment limits including the last enabled byte, empty masks, #UD in VM86 |

The 16-bit model-only run also passed 288/288. Native tests on both
hosts independently checked the boundary bits in XMM dword 3 and
YMM qwords 2 and 3 and the eight dword results of a YMM broadcast.
No differential mismatch or model change was needed for these entries.
