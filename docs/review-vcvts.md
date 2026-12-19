# Scalar EVEX conversions to or from FP16 and unsigned integers

Reviewed the 28 [indexed forms](instruction-forms.tsv) in 16 entries
against Intel SDM 093 Vol. 2C, Vol. 2A Tables 2-49, 2-50 and 2-61,
and AMD APM 4.11 Vol. 4 §3.2.4 and the instruction pages below.
The APM includes these EVEX instructions even where the index
has no APM link. The header and body on APM p. 926 describe
VCVTSH2SS despite the VCVTSH2SI footer.

| Instruction | SDM | APM | Map, prefix, opcode | Input → output | Register b=1 |
| --- | --- | --- | --- | --- | --- |
| VCVTSD2SH | 5-87 | 919–920 | 5 F2 5A W1 | f64 → f16 | ER |
| VCVTSD2USI | 5-88 | 921–922 | 0F F2 79 | f64 → u32/64 | ER |
| VCVTSH2SD | 5-90 | 923 | 5 F3 5A W0 | f16 → f64 | SAE |
| VCVTSH2SI | 5-91 | 924–925 | 5 F3 2D | f16 → i32/64 | ER |
| VCVTSH2SS | 5-93 | 926 | 6 NP 13 W0 | f16 → f32 | SAE |
| VCVTSH2USI | 5-94 | 927–928 | 5 F3 79 | f16 → u32/64 | ER |
| VCVTSI2SH | 5-96 | 929–930 | 5 F3 2A | i32/64 → f16 | ER |
| VCVTSS2SH | 5-98 | 931–932 | 5 NP 1D W0 | f32 → f16 | ER |
| VCVTSS2USI | 5-99 | 933–934 | 0F F3 79 | f32 → u32/64 | ER |
| VCVTTSD2USI | 5-125 | 959–960 | 0F F2 78 | f64 → u32/64 | SAE |
| VCVTTSH2SI | 5-127 | 961–962 | 5 F3 2C | f16 → i32/64 | SAE |
| VCVTTSH2USI | 5-128 | 963–964 | 5 F3 78 | f16 → u32/64 | SAE |
| VCVTTSS2USI | 5-129 | 965–966 | 0F F3 78 | f32 → u32/64 | SAE |
| VCVTUSI2SD | 5-144 | 979–980 | 0F F2 7B | u32/64 → f64 | Exact for u32, ER for u64 |
| VCVTUSI2SH | 5-146 | 981–982 | 5 F3 7B | u32/64 → f16 | ER |
| VCVTUSI2SS | 5-148 | 983–984 | 0F F3 7B | u32/64 → f32 | ER |

## Decode and state

[EVEX form checks](../model/insn_evex_forms.sail) require
AVX512F on map 0F and AVX512_FP16 for maps 5 and 6. These
scalar encodings have no AVX512VL requirement. GPR forms use W1
for a qword in 64-bit mode. W0 and both W settings outside 64-bit
mode select a dword. Dword results clear the high half of the GPR.
The memory width and disp8 scale equal the input byte count. The
GPR destination forms reserve vvvv and V', and every GPR form
reserves the mask. All forms preserve integer flags.

On register operands embedded rounding (ER) selects the rounding
mode with L'L and suppresses exception reporting. SAE alone also
suppresses reporting while preserving the conversion's rounding
rule. All four L'L values work with b=1. With b=0, L'L=11 raises
#UD and the other values give scalar results. Memory b=1 raises
#UD ahead of #PF. Tests include missing ZMM state, CR0.TS (#NM)
and unmasked invalid with CR4.OSXMMEXCPT clear (#UD).

Only the four conversions between floating-point formats accept
a writemask (E3). [Scalar helpers](../model/insn_evex.sail) use
k[0] for merge or zero at the result width, suppress the inactive
memory access and discard inactive exception flags. All XMM
destinations take the remaining bits through bit 127 from the
vvvv source and clear higher bits. The GPR forms use E3NF, except
for exact VCVTUSI2SD with a dword input (E10NF).

## Rounding and exceptions

[Map 0F](../model/insn_evex_fp.sail) and
[maps 5 and 6](../model/insn_evex_fp16.sail) select the
[conversion helpers](../emu-shared/x86-externals-common.cpp).
The tests compare MXCSR, including preexisting sticky flags, and
the complete destination on an unmasked #XM.

* Float to integer rounds before the range check. The TT forms
  always truncate. NaNs, infinities and out-of-range results set
  IE. Masked invalid returns all ones for unsigned results or
  the most negative signed integer. A representable inexact
  conversion sets PE. Both CPUs converted FP64 powers 2^31 and
  2^63 exactly to the respective unsigned widths. With MXCSR
  initially 1F80h, FP32 −0.75 gave FFFFFFFFh and MXCSR 1F81h
  under nearest, or zero and 1FA0h under truncation. Xeon
  repeated these results for FP16.
* Widening FP16 is exact for finite inputs. It reports a
  denormal input even with DAZ set and quiets signaling NaNs
  with IE. Narrowing FP32/64 also checks invalid, denormal,
  overflow, underflow and precision. Tests include the exact
  FP16 subnormal 2^-24 with FTZ set, its halfway value 2^-25,
  and unmasked denormal, underflow and overflow.
* Integer to float reports PE for loss of precision. FP16 can
  overflow as well. On Xeon both signed and unsigned 65536 with
  OM clear raised #XM with OE and PE set, consistent with the
  [earlier finding](intel-sdm-issues.md#reviewed-and-set-aside).
  For 2^63 + 1 and embedded upward rounding, native checks on
  both CPUs returned 43E0000000000001h in FP64 and 5F000001h
  in FP32 with unchanged MXCSR 1F80h. On Xeon the FP64 and FP32
  successors of 2.75 both gave FP16 bits 4181h in that mode.

SDM questions cover [unsigned limits](intel-sdm-issues.md#sdm-414),
[VCVTSD2USI width](intel-sdm-issues.md#sdm-415),
[VCVTSH2SS masking](intel-sdm-issues.md#sdm-416),
[embedded rounding](intel-sdm-issues.md#sdm-417),
[VCVTSS2USI encoding](intel-sdm-issues.md#sdm-418) and
[VCVTUSI2SS operands](intel-sdm-issues.md#sdm-419).

## Differential evidence

The [conversion matrix](../kvm/kvm-tests-avx-conv.cpp) used
`KVM_FILTERS='Scalar EVEX conversions'` and model f9a0035. Both
register fills ran. iced-x86 decoded successful cases for both
source kinds at each supported width. The numbers below include
the W1 aliases in compatibility mode. Threadripper lacks
AVX512_FP16 and therefore ran only the six map 0F entries.

| CPU | Mode | Keys per source kind | Success | #UD | #NM | #PF | #XM |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Threadripper 7980X | 64 | 12 | 480 | 154 | 24 | 24 | 38 |
| Threadripper 7980X | 32 | 6 | 480 | 152 | 0 | 24 | 36 |
| Xeon Platinum 8562Y+ | 64 | 28 | 1112 | 346 | 56 | 72 | 102 |
| Xeon Platinum 8562Y+ | 32 | 16 | 1112 | 344 | 0 | 72 | 100 |

All 1,412 AMD and 3,316 Intel cases passed. The
[16-bit tests](../kvm/test-vm86.cpp) use the
[same opcodes](../kvm/scalar-conversions.h) on registers, at
the last complete [DI] operand and a byte beyond the segment
limit. Protected mode gives #GP on the overrun. VM86 gives #UD
first, including all FP16 forms on AMD. The subsets passed
240/240 on AMD and 336/336 on Intel. Real mode was inspected
in the decoder only. These runs sample rounding boundaries and
exceptions without claiming exhaustive floating-point coverage.

A separate native Xeon sweep compared the ten FP16 input helpers
against register instructions. For each of the 65,536 input bit
patterns it checked f32 and f64 widening, plus rounded and truncated
conversion to each of i32, i64, u32 and u64. Each combination ran
at all four MXCSR rounding settings with DAZ and FTZ both clear
and both set, traps masked and initial sticky bits clear. All
5,242,880 result and exception flag comparisons matched. This
exhausts the input bits for those helper settings only. Decoding,
memory accesses, masking and trap delivery use the KVM tests above.
