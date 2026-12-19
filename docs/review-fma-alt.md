# Alternating packed FMA in binary32 and binary64

The table covers the three-operand instructions in Intel SDM Vol. 2C
rev. 093 and AMD APM Vol. 4 rev. 3.27. Opcode columns give the
132, 213 and 231 orders on map 0F38 with mandatory prefix 66.

| Family | SDM pages | APM pages | W | Opcodes | Forms |
| --- | --- | --- | ---: | --- | ---: |
| VFMADDSUBPD | 5-235–242 | 1060–1064 | 1 | 96 A6 B6 | 15 |
| VFMADDSUBPS | 5-248–255 | 1065–1069 | 0 | 96 A6 B6 | 15 |
| VFMSUBADDPD | 5-285–291 | 1070–1074 | 1 | 97 A7 B7 | 15 |
| VFMSUBADDPS | 5-297–304 | 1075–1078 | 0 | 97 A7 B7 | 15 |

Each opcode has VEX.128/256 forms requiring FMA and EVEX.128/256/512
forms requiring AVX512F plus AVX512VL below 512 bits. The profile
does not advertise the alternate AVX10.1 feature path or AMD's
separate four-operand FMA4 encodings. Complementary mnemonics in
source code do not change the encoded NaN priority.

## Arithmetic and operand order

Let D be the old ModR/M.reg destination, V the vvvv register and R
the ModR/M.r/m source. The [VEX reader](../model/insn_vex_fma.sail)
takes all three inputs before writing the result. Its
[lane operations](../model/insn_fma.sail) and the
[EVEX implementation](../model/insn_evex_fma.sail) agree on the
order of both multipliers and the addend.

| Order | Product | Addend or subtrahend |
| --- | --- | --- |
| 132 | D × R | V |
| 213 | V × D | R |
| 231 | V × R | D |

VFMADDSUB subtracts on even lanes and adds on odd lanes. VFMSUBADD
reverses those signs. The [runtime](../emu-shared/x86-externals-common.cpp)
selects the first NaN in arithmetic order, preserves its sign even
for a subtrahend and raises invalid for a signaling NaN. Finite
products and sums round once ([SDM-489](intel-sdm-issues.md#sdm-489)).
The five possible SIMD exceptions are invalid, denormal operand,
overflow, underflow and precision. RFLAGS and the existing divide by
zero sticky bit are preserved.

## Access and writeback

The VEX Type 2 and EVEX Type E2 forms allow unaligned vector
loads. EVEX.b selects a 4- or 8-byte memory broadcast on both
parities ([SDM-486](intel-sdm-issues.md#sdm-486)). With a register
source it selects 512-bit embedded rounding and suppresses exceptions.
The [form table](../model/insn_evex_forms.sail) supplies the element
size and full-vector tuple. The masked reader skips inactive
elements, and the arithmetic loop combines exception flags only
from active lanes. Inactive results merge or zero. Upper bits clear
above the vector length ([SDM-487](intel-sdm-issues.md#sdm-487)).
The four APM descriptions specify ranges 512:128 and 512:255 for
this clearing. The actual ranges are 511:128 and 511:256. In
particular, the sign of element 3 survives a YMM double operation.
A ZMM double operation updates up to eight elements
([SDM-488](intel-sdm-issues.md#sdm-488)).

## Evidence

* The [alternating FMA cases](../kvm/kvm-tests-avx-fma.cpp) passed
  19,164 comparisons per host on Ryzen Threadripper 7980X and Xeon
  Platinum 8562Y+. The new cases alone cover 60 register, 60 vector
  memory and 36 broadcast choices under both vendor decoders in each
  of 32-bit compatibility and 64-bit mode. They exercise aliases,
  V', rounding controls, DAZ and FTZ, NaN priority, masks, page
  crossings, disabled state, reserved fields and unmasked exceptions.
  An active fault in the last lane must preserve the whole destination.
* The [16-bit cases](../kvm/test-vm86.cpp) passed 480 additional
  comparisons on each host. All 60 forms ran with a register or
  [DI] source under both register fills in protected mode and took
  #UD in virtual-8086 mode.
* A direct hardware check compared 1,440 elements per host across
  all 60 register encodings. It used distinct exact integers and
  then (1+u)(1-u) minus 1, negating the addend on addition lanes.
  Here u is 2^-23 for PS and 2^-52 for PD. All active lanes yielded
  −u² on the second pass, with zeroed upper bits and no precision
  flag. A separate VFMSUBADD213PS probe confirmed the odd-element
  broadcast selection at each width.

No Sail change or comparison exclusion was needed.
