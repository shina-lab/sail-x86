# Fused multiply-add and subtract on binary16

Compared 66 [indexed forms](instruction-forms.tsv) with Intel SDM 093
Vol. 2C and AMD APM 4.11 Vol. 4. The table uses printed pages.
All forms use EVEX.66.MAP6.W0 and require AVX512_FP16. The 128-
and 256-bit packed forms also require AVX512VL.

| SDM | Family | Low opcode nibble | Rows | APM |
|---|---|---|---:|---|
| 5-214–219 | VFMADD / VFNMADD PH | 8 / C | 18 | 1041–1042, 1108–1109 |
| 5-229–231 | VFMADD / VFNMADD SH | 9 / D | 6 | 1043–1044, 1110–1111 |
| 5-243–247 | VFMADDSUB PH | 6 | 9 | 1057–1059 |
| 5-263–268 | VFMSUB / VFNMSUB PH | A / E | 18 | 1083–1084, 1126–1128 |
| 5-279–281 | VFMSUB / VFNMSUB SH | B / F | 6 | 1092–1093, 1129–1130 |
| 5-292–296 | VFMSUBADD PH | 7 | 9 | 1094–1096 |

## Operand order and signs

The [MAP6 dispatcher](../model/insn_evex_fp16.sail) passes the old
destination D, EVEX.vvvvv register V and r/m source R to the
[FMA helpers](../model/insn_evex_fma.sail). The high opcode nibble
selects the arguments A, B, C to a single rounded evaluation of
±A×B ± C. Register 17 checks the V' extension of the second operand
([SDM-475](intel-sdm-issues.md#sdm-475)).

| High nibble | Order | A | B | C |
|---|---|---|---|---|
| 9 | 132 | D | R | V |
| A | 213 | V | D | R |
| B | 231 | V | R | D |

The N forms negate the unrounded product. MSUB subtracts C.
MADDSUB subtracts C in even lanes and adds C in odd lanes.
MSUBADD reverses those signs. See [SDM-474](intel-sdm-issues.md#sdm-474)
for the wrong table reference. The mask selects the result and
exception flags per lane, preserving the original lane parity even
when earlier elements are disabled. Masked lanes merge with D or
clear. SH applies only bit 0 of the mask and always preserves D[127:16].
All forms clear bits above the destination width and preserve RFLAGS.

APM pp. 1043, 1092, 1110 and 1129 describe clearing part of the
scalar XMM destination above the low word. The Xeon preserves it
as in the SDM. Page 1043 also mentions mem32 and broadcast sources.
The opcode rows on p. 1044 and the Xeon agree on a single m16 with
EVEX.b clear. In the packed descriptions, the upper clear ranges
printed as [512:128] and [512:255] should be [511:128] and [511:256].

## Rounding and faults

The [binary16 implementation](../emu-shared/x86-externals-common.cpp)
aligns an exact integer product and the addend at a common exponent,
then rounds once. At the largest exponent gap the addend has at
most eleven significant bits shifted by 53 places. The product
fits in the remaining low bits. Opposite signs with exact cancellation
give negative zero under round-down. NaN propagation preserves the
sign and payload of the first NaN in A, B, C order and quiets it.
Any signaling NaN raises invalid. DAZ and FTZ leave binary16 operands
and results intact.

Register EVEX.b selects embedded rounding with suppressed exceptions
on ZMM and SH. The memory forms use MXCSR.RC even with broadcast
([SDM-476](intel-sdm-issues.md#sdm-476)). A packed E2 read uses the
selected 16-bit elements of the vector, or one m16 if broadcast and
any lane is active. The E3 scalar form reads only the low word.
Compressed displacement scales by the vector length in bytes or
by two for broadcast and scalar. An active page fault precedes
arithmetic exceptions. Tests unmask invalid, denormal, overflow,
underflow and precision separately and check #XM, or #UD with
OSXMMEXCPT clear.

## Verification

The [shared enumeration](../kvm/half-fma.h) feeds the
[FP16 FMA category](../kvm/kvm-tests-avx-fp16.cpp) and
[16-bit tests](../kvm/test-vm86.cpp). Decoding with iced-x86 1.21.0
found all 186 alternatives in each of 16-bit protected, 32-bit
compatibility and 64-bit code. These comprise 66 register, 66
ordinary memory and 54 broadcast sources.

A11 used the generated Sail model from c393a3a8 and the shared
16-bit feature switch from 0a867ac9. Both initial register fills
are included in the counts.

| Cases | Xeon Platinum 8562Y+ | Threadripper 7980X |
|---|---:|---:|
| 32/64-bit FP16 FMA | 9,516 passed | 9,516 #UD checks passed |
| Protected 16-bit and VM86 | 1,224 passed | 1,224 passed |

The AMD host lacks AVX512_FP16. Its normal 32/64-bit suite skips
these cases. A private harness kept the cases with #UD required and
the feature disabled on both sides. The 16-bit tests check that
#UD takes priority over a segment-limit fault there. A model-only
16-bit run with the feature enabled also passed 1,224 cases.

The first Xeon run expected all four LLIG values to complete with
b=0. All 48 cases using L'L=11 failed that expectation. Native
register and memory probes raised SIGILL. The final tests require
#UD for both operands, consistent with APM Vol. 4 §3.2.4. All four
values succeed as rounding controls with register b=1.

A separate Xeon comparison extracted `f16_fma` and its rounding
helpers and compared hardware scalar 231 results and all six
exception flags for 8,388,608 triples. It cycled every binary16 bit
pattern through each operand with random or boundary values in
the other positions, all four sign combinations, all four rounding
modes and DAZ/FTZ both on and off. No differences were observed.
The arithmetic sweep used masked exceptions. AMD FP16 execution,
AVX10.1 hardware and real mode remain untested.
