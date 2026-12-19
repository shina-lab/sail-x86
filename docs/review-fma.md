# Binary32 and binary64 fused multiply-add

The following 16 headings cover 168 [indexed forms](instruction-forms.tsv)
on map 0F38 with mandatory prefix 66. Pages refer to SDM 093 Vol. 2C
and APM 4.11 Vol. 4, revision 3.27. Add 2,068 to the APM page for
the combined PDF. Each row lists opcodes for 132, 213 and 231 in
that order. The scope is the three-operand instructions. FMA4, half
precision and the alternating operations are outside these headings.

| SDM | APM | Family | W | Opcodes | Forms |
| --- | ---: | --- | --- | --- | ---: |
| 5-207 | 1037 | VFMADD PD | 1 | 98 A8 B8 | 15 |
| 5-220 | 1045 | VFMADD PS | 0 | 98 A8 B8 | 15 |
| 5-226 | 1049 | VFMADD SD | 1 | 99 A9 B9 | 6 |
| 5-232 | 1053 | VFMADD SS | 0 | 99 A9 B9 | 6 |
| 5-256 | 1079 | VFMSUB PD | 1 | 9A AA BA | 15 |
| 5-269 | 1085 | VFMSUB PS | 0 | 9A AA BA | 15 |
| 5-276 | 1089 | VFMSUB SD | 1 | 9B AB BB | 6 |
| 5-282 | 1097 | VFMSUB SS | 0 | 9B AB BB | 6 |
| 5-305 | 1104 | VFNMADD PD | 1 | 9C AC BC | 15 |
| 5-312 | 1112 | VFNMADD PS | 0 | 9C AC BC | 15 |
| 5-319 | 1116 | VFNMADD SD | 1 | 9D AD BD | 6 |
| 5-322 | 1119 | VFNMADD SS | 0 | 9D AD BD | 6 |
| 5-325 | 1122 | VFNMSUB PD | 1 | 9E AE BE | 15 |
| 5-332 | 1131 | VFNMSUB PS | 0 | 9E AE BE | 15 |
| 5-339 | 1135 | VFNMSUB SD | 1 | 9F AF BF | 6 |
| 5-342 | 1138 | VFNMSUB SS | 0 | 9F AF BF | 6 |

## Encoding and operand order

[VEX](../model/insn_vex_dispatch.sail) requires FMA and enabled AVX
state. [EVEX](../model/insn_evex_forms.sail) requires AVX512F and
enabled AVX-512 state. Packed EVEX.128 and EVEX.256 also need
AVX512VL. For the VFNMADD132PS ZMM row, the model follows the
APM feature table on p. 1113 and the adjacent 213 and 231 rows in
the SDM. Both hosts implement AVX512VL. See
[SDM-470](intel-sdm-issues.md#sdm-470).

W0 selects single precision, consistent with the APM encoding
tables and the [VEX.256 corrections](intel-sdm-issues.md#sdm-464).
The APM prose incorrectly specifies W1 on pp. 1045, 1085, 1097,
1112, 1119, 1131 and 1138. At both lengths for VEX and all three
lengths for EVEX, packed forms process every element in VL and
zero bits above VL. This includes all four or eight singles in
VEX VFMSUB, VFNMADD and VFNMSUB. The scalar destination wording
on APM p. 1112 conflicts with that page's packed VFNMADDPS
equations. See [SDM-462](intel-sdm-issues.md#sdm-462) and
[SDM-466](intel-sdm-issues.md#sdm-466).

The first input D is the old ModR/M.reg destination, V is vvvv
and R is ModR/M.r/m. Both [VEX](../model/insn_vex_fma.sail) and
[EVEX](../model/insn_evex_fma.sail) read them before writeback.
The [scalar VEX helper](../model/insn_vex.sail) uses the same
order. RFLAGS are unchanged.

| Order | First factor a | Second factor b | Addend c |
| --- | --- | --- | --- |
| 132 | D | R | V |
| 213 | V | D | R |
| 231 | V | R | D |

[packed_ternary_elem](../model/insn_simd.sail) selects a×b + c,
a×b − c, −(a×b) + c or −(a×b) − c in table order by family.
The [external helper](../emu-shared/x86-externals-common.cpp)
selects the first NaN in arithmetic order a, b, c before
negation, quiets it and reports invalid for any signaling NaN.
For numeric inputs it flips the required signs and calls
`std::fma` for a single rounding. See the
[register numbering](intel-sdm-issues.md#sdm-468) and
[final addition](intel-sdm-issues.md#sdm-469) in VFNMADDPD.

For scalar forms the upper part of the old XMM destination,
bits 127 through 32 or 127 through 64, survives. Bits above
127 clear. This holds even with zero masking. All eight scalar
APM descriptions say the rest of XMM clears and mention memory
broadcast. Both CPUs preserve it and raise #UD on EVEX.b with
memory. VEX VFMADD SD takes m64 despite the m128 rows on APM
p. 1050. Both CPUs accepted a source in the last eight mapped
bytes. SS takes only four bytes, including the three 231
operations identified in [SDM-467](intel-sdm-issues.md#sdm-467).

## Masking, memory and arithmetic exceptions

The exception classes are 2 and E2 for packed and 3 and E3 for
scalar. EVEX k masks select packed elements or the low scalar
only. Disabled elements merge or zero. The [source helpers](../model/insn_evex.sail)
skip disabled memory elements. Packed EVEX.b with a memory
operand broadcasts one value if any relevant lane is enabled.
Compressed disp8 scales by VL in bytes for Full and by the
element size for broadcast or Tuple1 Scalar. Register EVEX.b
selects embedded rounding with SAE on scalar or 512-bit packed
operations. See [SDM-463](intel-sdm-issues.md#sdm-463).

Ordinary forms use MXCSR.RC. DAZ treats subnormal operands as
zero. FTZ applies only with underflow masked. The regressions
include an exact subnormal with underflow unmasked, exact
overflow, zero times infinity with and without a quiet NaN
addend, and a halfway sum with precision already sticky.
The [EVEX loop](../model/insn_evex_fma.sail) accumulates flags
from enabled elements by masking. [report_simd_exceptions](../model/insn_sse_fp.sail)
updates MXCSR before #XM or, with CR4.OSXMMEXCPT clear, #UD.
A fault leaves the original destination intact.

For every indexed form the [operand tests](../kvm/kvm-tests-avx-fma.cpp)
arrange signs and registers so the low element computes
(1 + u) × (1 − u) − 1 with u = 2^−23 or 2^−52. A separately
rounded product would give zero after subtraction. The fused
result is exactly −u² with precision unmasked. This also
exercises the sign bit of the low double in
[SDM-465](intel-sdm-issues.md#sdm-465).

## Differential and independent checks

On a Ryzen Threadripper 7980X and a Xeon Platinum 8562Y+, the
models built at `0a867ac9` passed 12,864 new comparisons per
host with both register fills. The [16-bit tests](../kvm/test-vm86.cpp)
use the same [form enumeration](../kvm/fma3-forms.h). The
following totals are per host.

| Mode | Completed | #XM | #UD | #PF | #GP |
| --- | ---: | ---: | ---: | ---: | ---: |
| Long 64 | 3,648 | 960 | 48 | 480 | 0 |
| Compatibility 32 | 3,648 | 960 | 48 | 480 | 0 |
| Protected 16 | 816 | 0 | 0 | 0 | 480 |
| Virtual 8086 | 0 | 0 | 1,296 | 0 | 0 |

Decoding the generated programs in each vendor mode with
iced-x86 1.21.0 confirmed successful register and memory
operations for all 168 forms plus all 72 broadcasts in each of
protected 16, compatibility 32 and long 64. Tests include
aliases, unaligned compressed displacement, page crossings
and DS limit crossings. The existing AVX FMA categories passed
1,198 cases on AMD and 1,234 on Intel. The extra 36 on Intel
are FP16 cases. A further 2,592 temporary comparisons per CPU
checked wrong mandatory prefixes, zeroing without k, scalar
length fields, reserved L'L = 3 without ER and CR4.OSXMMEXCPT
clear. All agreed.

An independent native run executed each register encoding
on all triples of 16 finite inputs under four MXCSR rounding
modes. Inputs included both zeros, the smallest normal,
neighbors of one and both signs of the largest finite value.
The reference used MPFR fused multiply-add at 24 or 53 bits,
the IEEE exponent bounds and `mpfr_subnormalize`. It checked
the entire destination including scalar preservation and the
MXCSR status with exceptions masked. All 2,752,512 comparisons
per CPU agreed. This finite sample excludes subnormal inputs
and NaNs, which the differential tests cover separately.
No model change was needed. Real mode, CPL3 #AC and an AVX10-only
profile were not tested.
