# FP16 division and complex arithmetic

These six entries contain 20 [indexed forms](instruction-forms.tsv).
The references are Intel SDM Vol. 2C revision 093 and AMD APM
Vol. 4, 26568 revision 3.27. The review started at `ff6460a2`.
The isolated tests used the generated header and libraries from
`05eaaf090cf71c7c6dc4ceca3b85154f3b154fa2`.

## VDIVPH and VDIVSH

* 5-157 rows 1–3, SDM pp. 5-157–158 and APM pp. 991–992
  (PDF 3059–3060). EVEX.NP.MAP5.W0 5E /r divides the 8, 16 or
  32 half-precision values of source 1 by the corresponding
  values of source 2. A memory source supplies a full vector
  or broadcasts one word. Each mask bit controls one word.
* 5-159 row 1, SDM p. 5-159 and APM p. 993 (PDF 3061).
  EVEX.LLIG.F3.MAP5.W0 5E /r divides only the low halves.
  Source 2 is an XMM register or a word in memory. Mask bit 0
  controls bits 15:0. Bits 127:16 always come from source 1.

The [FP16 decoder](../model/insn_evex_fp16.sail) passes PB_FDiv
to `evex_fp16_binop`. The [division primitive](../emu-shared/x86-externals-common.cpp)
uses the integer significands of the binary16 inputs, shifts
the dividend left 32 bits and folds a nonzero remainder into
the low quotient bit. Even a significand of 1 divided by 2047
leaves more than 21 significant quotient bits before the final
binary16 rounding. DAZ and FTZ do not flush FP16 operands or
results. A zero divisor with a finite nonzero numerator raises
the divide-by-zero condition. Infinity over zero returns the
signed infinity without that condition. Zero over zero and
infinity over infinity are invalid.

The [regressions](../kvm/kvm-tests-avx-fp16.cpp) include all six
SIMD floating-point exceptions. They check #XM before writeback
and #UD when CR4.OSXMMEXCPT is clear. Tests cover signed zeros,
distinct NaN payloads, exact tiny results, overflow and directed
rounding of 1/3. The SDM exception classes are E2 and E3.

## Complex arithmetic

All sixteen rows use EVEX.MAP6.W0. The first three packed rows
of each entry use F2 at 128, 256 and 512 bits, and the last three
use F3 in the same order. Each scalar entry has one row per
prefix. The low half of a dword is real and the high half is
imaginary.

| SDM pages | Opcode | F2, conjugate source 2 | F3, use source 2 unchanged | APM pages, F2 and F3 |
| --- | --- | --- | --- | --- |
| 5-180–182 | 56 /r | VFCMADDCPH | VFMADDCPH | 1016–1017 and 1033–1034 |
| 5-183–184 | 57 /r | VFCMADDCSH | VFMADDCSH | 1018–1019 and 1035–1036 |
| 5-185–188 | D6 /r | VFCMULCPH | VFMULCPH | 1020–1021 and 1100–1101 |
| 5-189–190 | D7 /r | VFCMULCSH | VFMULCSH | 1022–1023 and 1102–1103 |

The SDM opcode descriptions reverse the two choices
([SDM-443](intel-sdm-issues.md#sdm-443)). The SDM pseudocode,
the APM equations, Sail and the Xeon agree on the table above.
With source 1 = 1 + 2i and source 2 = 3 + 4i, F2 gives 11 + 2i
and F3 gives −5 + 10i. Adding the accumulator 5 − 3.5i gives
16 − 1.5i and 0 + 6.5i respectively.

For inputs (a, b) and (c, d), the [pair helpers](../model/insn_evex_fp16.sail)
first compute (a × c, b × c). Opcodes 56/57 fuse those products
with the corresponding halves of the old destination. D6/D7 round
the products alone. Each result is rounded to binary16 before the
next operation. F2 then adds b × d to the real part and subtracts
a × d from the imaginary part. F3 reverses both signs. Each final
operation is fused. The tests include denormal and overflowing
intermediate results and exact cancellation under all four
rounding directions.

As established in `0ec94edf`, the instructions mask floating-point
exceptions during both steps, accumulate status from active pairs
only and restore the caller's controls. Embedded rounding suppresses
new status flags. Earlier sticky flags remain set. There is no
#XM from the arithmetic even with unmasked invalid or overflow.

Packed sources can broadcast one dword. One mask bit governs
a complete pair. The scalar forms consume an XMM register or m32,
copy bits 127:32 from source 1 and update both low halves under
mask bit 0 ([SDM-444](intel-sdm-issues.md#sdm-444)). Some APM
scalar descriptions discuss YMM and ZMM encodings, including
p. 1035, whose footer also says VFMADDCPH. The encoding table on
p. 1036 and the observed behavior select the scalar XMM result.

The exception classes are E4 and E10. The [form checker](../model/insn_evex_forms.sail)
rejects a destination equal to either source register, even with
all mask bits clear. This check precedes a data-page fault.
Equal source registers are valid. The tests exercise both cases
and an overlap with register 17.

## Shared checks

The [form tables](../model/insn_evex_forms.sail) require
AVX512_FP16 and add AVX512VL for 128- and 256-bit packed forms.
The scalar and 512-bit forms work with VL disabled. The source
register uses EVEX.vvvv with V′ in 64-bit mode
([SDM-445](intel-sdm-issues.md#sdm-445)). See
[SDM-446](intel-sdm-issues.md#sdm-446) on the map notation.
The tests include W = 1, OSXSAVE clear and missing ZMM state.

All forms preserve RFLAGS, clear bits above the result vector
and merge or zero inactive elements. Compressed disp8 scales
by the vector width in bytes for full memory inputs and by 2
or 4 for scalar and broadcast inputs. Tests include unaligned
reads, the final mapped element, page crossings, suppressed
inactive accesses and a broadcast with only the second lane
active. Scalar memory with EVEX.b set raises #UD.

For register inputs with EVEX.b set, L′L selects embedded rounding
with SAE on scalar or 512-bit operations. With EVEX.b clear,
scalar operations accept L′L values 00b, 01b and 10b. The Xeon
rejected 11b for register and memory inputs, as the model does
(SDM Vol. 2A §2.7.10 and APM Vol. 4 §3.2.4).

## Test runs

* The [FP16 divide and FP16 complex categories](../kvm/kvm-tests-avx-fp16.cpp)
  passed 2,804 cases in 64-bit and compatibility modes on the
  Intel Xeon Platinum 8562Y+. An isolated run selecting the same
  mnemonic and mode labels passed 8,164 cases including automatic
  variants. The AMD Ryzen Threadripper 7980X has no AVX512_FP16.
  The ordinary harness excluded these categories on AMD.
* The [16-bit tests](../kvm/test-vm86.cpp) passed all 160 comparisons
  on each host, with register and DS:[DI] sources and both initial
  fills. Protected mode executed the instructions on Intel and
  raised #UD on AMD. Both guests raised #UD in virtual-8086 mode.
  The model-only runs also passed 160 cases on each machine.
* The [system-model test](../system-emu/tests/test-basic.cpp)
  checked explicit results, MXCSR flags, feature absence and VL
  gating on both machines. A separate native Xeon test checked
  the low dword and MXCSR for the twenty forms with register and
  memory inputs and four rounding modes. The first test oracle
  expected +0 for every exact cancellation. Under round-down the
  real part of the ordinary accumulated product is −0, accounting
  for all eight differences. Correcting that expectation yielded
  160 passes. The permanent system test checks the sign.
* A separate native scalar probe varied L′L with EVEX.b clear
  for five instructions, two source kinds and four MXCSR rounding
  modes. All 120 accepted cases produced the expected result.
  The other 40 all raised SIGILL for L′L = 11b.

No Sail change or new undefined-value handling was needed. The
tests leave the comparison masks intact. AMD execution with FP16
enabled, AVX10.1, real-mode hardware, CPL 3 alignment checks and
exhaustive arithmetic proofs remain outside this review.
