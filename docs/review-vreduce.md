# VREDUCE

The twelve indexed EVEX forms use map 0F3A, ModR/M and imm8.
The packed forms have 128-, 256- and 512-bit versions. The
scalar forms operate on the low element of an XMM register.

| SDM Vol. 2C | AMD APM Vol. 4 | Forms | Prefix, W, opcode | Required AVX-512 subset |
| --- | --- | ---: | --- | --- |
| 5-685 VREDUCEPD | 1685–1686 | 3 | 66 W1 56 | DQ |
| 5-688 VREDUCEPH | 1687–1688 | 3 | NP W0 56 | FP16 |
| 5-691 VREDUCEPS | 1689–1690 | 3 | 66 W0 56 | DQ |
| 5-693 VREDUCESD | 1691–1692 | 1 | 66 W1 57 | DQ |
| 5-695 VREDUCESH | 1693–1694 | 1 | NP W0 57 | FP16 |
| 5-697 VREDUCESS | 1695–1696 | 1 | 66 W0 57 | DQ |

## Decoding and data flow

The [form table](../model/insn_evex_forms.sail) additionally
requires VL for the short packed forms. It rejects unused encoded
vvvv:V' bits other than all ones in the packed forms, z with
aaa = 0 and scalar memory broadcasts. L'L = 3 requires SAE.
Scalar forms otherwise ignore length. Register EVEX.b requests
SAE, selecting 512 bits for packed operations. The immediate
and MXCSR still control rounding. APM Vol. 4 pp. 1688 and 1694
print pp = 10b for half precision. Intel specifies NP (00b).
A separate encoding probe varied pp = 00b, 01b, 10b, L'L and
register EVEX.b for both opcodes with W = 0. The Xeon accepts
NP and rejects 10b with #UD. Threadripper also rejects 10b
and lacks AVX512_FP16, so the APM discrepancy remains open
for an AMD implementation of FP16.

The [immediate handler](../model/insn_evex_imm.sail) reads
ModRM.r/m. Its compressed disp8 multiplier is the vector width
in bytes for ordinary packed inputs and one element for scalar
or broadcast inputs. Only active elements require memory.
Packed broadcast replicates the low element. Inactive elements
merge or zero according to EVEX.z. In scalar forms mask bit 0
governs the low result and EVEX.vvvv supplies the rest of the
low 128 bits even when bit 0 is clear. All forms clear the
destination above the result vector.

The dispatcher and write paths enforce the E2 packed and E3
scalar exceptions. Faults in encoding or disabled AVX-512
state precede data accesses. Lane flags are accumulated under
the mask and SAE suppresses reporting. Unmasked SIMD exceptions
preserve the destination. RFLAGS are unchanged. The entries
specify no undefined result or flag bits.

## Reduction and exceptions

[reduce_fp and round_scaled](../emu-shared/x86-externals-common.cpp)
round to a multiple of 2^(-M) using the significand directly,
so scaling the largest finite number never overflows. M is
imm8[7:4]. Bit 2 selects MXCSR.RC when set and imm8[1:0]
otherwise. Both rounding and subtraction use that selection.
Grid rounding always suppresses precision. Subtraction can
report precision unless bit 3 is set. Signaling NaNs raise
invalid and become quiet. The result for either infinity is
+0. A zero difference between finite values is negative only
when rounding down. Denormal, overflow and underflow exceptions
are absent from the instruction-specific lists.

[SDM-03](intel-sdm-issues.md#sdm-03) still applies to binary32
and binary64. Repeating VREDUCESS on 80000001h with imm8 = 0
gave 80000001h and unchanged MXCSR = 1780h on both hosts.
At 9780h the Xeon returned 80000000h with MXCSR = 97A0h.
The Threadripper retained input and MXCSR. The existing
vendor choice in `reduce_fp` captures this distinction.
Half precision ignores FTZ and DAZ. The [earlier FP16 findings](intel-sdm-issues.md#reviewed-and-set-aside)
include VRNDSCALEPH at M = 15 (`786ac86`). Its underflow rule
does not apply here. Pages 5-688 and 5-695 explicitly exclude
underflow even with UM clear. The Xeon tests cover this case.

The [SDM notes](intel-sdm-issues.md#sdm-658) through
[SDM-665](intel-sdm-issues.md#sdm-665) address broadcast width,
error bounds, infinity, precision, round select, scalar operands
and intrinsic declarations. The existing execution path agrees
with the special-case tables and the APM's two-stage precision
rule. No model change was required.

## Checks and limits

The [VREDUCE controls and FTZ cases](../kvm/kvm-tests-avx-special.cpp)
cover 64-bit and compatibility mode, all fixed-point lengths,
exception masks, SPE, SAE, special values, masks, compressed
displacements, page splits, invalid encodings and disabled state.
The [16-bit cases](../kvm/test-vm86.cpp) use a register, [DI]
ending at the segment limit and [DI] extending one byte beyond.
VM86 raises #UD. Threadripper lacks FP16, so its protected-mode
half cases check #UD. The Xeon runs all six mnemonics.

| Focused KVM comparison, both register fills | Threadripper 7980X | Xeon 8562Y+ |
| --- | ---: | ---: |
| VREDUCE controls and FTZ | 736 | 1,064 |
| Same cases including generated variants | 2,066 | 3,059 |
| VREDUCE protected16 and VM86 | 144 | 144 |
| VGETMANT through the shared 16-bit test generator | 144 | 144 |
| Additional encoding probe | 64 | 96 |
| Additional register sweep | 23,520 | 35,280 |

All matched. The separate register sweep used one active lane
for scalar and ZMM forms, with 14 immediate bytes, 14 raw inputs
and 15 MXCSR values including unmasked invalid, precision and
underflow. The private variant run selected the two VREDUCE
categories before generating variants.

A separate native comparison checked the arithmetic helpers
directly against packed ZMM instructions. For each imm8 from
0 through 255 it compared every binary16 pattern on the Xeon
and 65,536 pseudorandom patterns per wider type on both hosts
(`std::mt19937_64`, seed 112233 per type). It compared result
bits and the aggregate vector flags, cycling RC, DAZ and FTZ
by vector with all exceptions masked. All 16,777,216 elements
per tested type and host matched. This covers one MXCSR setting
per input and immediate. It does not prove all control-state
combinations, memory behavior or AVX10-only feature profiles.
