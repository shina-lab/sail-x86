# VGETMANT review

The six SDM 093 Vol. 2C headings cover twelve [indexed forms](instruction-forms.tsv).
APM references give PDF pages of revision 4.11 Vol. 4. All six use
EVEX map 0F3A, ModR/M and imm8.

| SDM | APM | Instruction | Prefix | Opcode | Forms | Memory |
| --- | ---: | --- | --- | --- | ---: | --- |
| 5-389 | 3250 | VGETMANTPD | 66 W1 | 26 | 3 | Full vector or m64 broadcast |
| 5-393 | 3253 | VGETMANTPH | NP W0 | 26 | 3 | Full vector or m16 broadcast |
| 5-397 | 3256 | VGETMANTPS | 66 W0 | 26 | 3 | Full vector or m32 broadcast |
| 5-400 | 3259 | VGETMANTSD | 66 W1 | 27 | 1 | m64 |
| 5-402 | 3262 | VGETMANTSH | NP W0 | 27 | 1 | m16 |
| 5-404 | 3265 | VGETMANTSS | 66 W0 | 27 | 1 | m32 |

## Immediate and special values

The [earlier review](x86-64-completeness-checklist.md) records a fix
for reversed immediate fields. I checked the current
[helper](../emu-shared/x86-externals-common.cpp) against SDM Figure 5-15,
Tables 5-16 through 5-18 and the APM per-instruction tables. Bits 1:0
select the interval. For a normalized magnitude in [1, 2), mode 0 keeps
it, mode 1 halves it for odd unbiased exponents, mode 2 always halves
it and mode 3 halves values at least 1.5. Bits 3:2 select the sign
behavior. The helper ignores bits 7:4.

For ordinary finite inputs, control 00 keeps the sign, 01 clears it
and 1x returns indefinite with IE for a negative input. Zeros go to
unit magnitude, with the low sign-control bit deciding the sign for
negative zero. Positive infinity returns +1. Negative infinity returns
signed one or indefinite according to sign control. NaNs retain their
payload and sign and are quieted, with IE for a signaling input.
A subnormal reaching normalization raises DE. DAZ treats single and
double subnormals as signed zero. The FP16 forms ignore DAZ.
The [EVEX implementation](../model/insn_evex_imm.sail) reports only
active-lane exceptions and supports SAE on the packed 512-bit and
scalar register forms. It leaves RFLAGS unchanged.

## Forms and masks

The [form table](../model/insn_evex_forms.sail) requires AVX-512F
for PS/PD/SS/SD and AVX-512 FP16 for PH/SH. The shorter packed
lengths also require AVX-512VL. Packed forms reserve EVEX.vvvv.
Scalar forms use that field for the XMM source copied above the
low element through bit 127. Only mask bit 0 controls the low
result. The copy still occurs for merging and zeroing, and higher
bits clear. APM PDF pp. 3260, 3263 and 3266 also describe YMM and
ZMM scalar destinations. Their encoding tables and the SDM give
only XMM. L'L = 01b and 10b still produce the XMM result.

The first scalar probe assumed every length was ignored. Sail raised
#UD for L'L = 11b with EVEX.b clear (four cases on AMD and six on
Intel). APM Vol. 4 §3.2.4 p. 1879 gives that restriction. Repeating
the cases with #UD expected confirmed the same vector on both CPUs.
The SAE register form accepts all four encodings. See
[SDM-516](intel-sdm-issues.md#sdm-516),
[SDM-517](intel-sdm-issues.md#sdm-517),
[SDM-518](intel-sdm-issues.md#sdm-518),
[SDM-519](intel-sdm-issues.md#sdm-519) and
[SDM-520](intel-sdm-issues.md#sdm-520).

## Evidence

The new [mantissa tests](../kvm/kvm-tests-avx-special.cpp) ran with
the A11 model (`0a867ac9`) and both initial fills. The cases include
all sixteen controls with the high nibble set, signaling and quiet
NaNs, isolated IE and DE, masked-off inputs, scalar copies, disp8,
broadcasts, page ends and disabled opmask state. Counts include
32-bit compatibility mode and 64-bit code. The
[16-bit tests](../kvm/test-vm86.cpp) use register operands and
memory ending exactly at the segment limit or one byte beyond it.

| Test | Ryzen Threadripper 7980X | Xeon Platinum 8562Y+ |
| --- | ---: | ---: |
| Mantissa controls | 876/876 | 1,314/1,314 |
| Protected 16-bit and VM86 | 144/144 | 144/144 |
| Existing VGETMANT cases in AVX special | 300/300 | 428/428 |

The 16-bit model-only run also passed 144/144. The Ryzen lacks
AVX-512 FP16. Its long-mode counts exclude PH and SH. The 16-bit
runner checks #UD for those forms on that CPU and for every EVEX
form in VM86. Native runs confirmed the PD/PS mask behavior on both
hosts and the PH/SH interval boundary on the Xeon. With imm8 = 03h,
+1.25 stayed +1.25 and +1.5 became +0.75. The corresponding negative
values retained their signs. No model changes were needed.
