# VRNDSCALE scaled rounding

All twelve [indexed forms](instruction-forms.tsv) use EVEX.0F3A,
ModR/M and one immediate byte. References are
[Intel SDM 093, Vol. 2C](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=705)
and [AMD APM 4.11, Vol. 4](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=3765).

| SDM | APM | Instruction | pp | W | Opcode | Rows |
| --- | --- | --- | --- | --- | --- | ---: |
| 5-699–701 | 1697–1698 | VRNDSCALEPD | 01 | 1 | 09 | 3 |
| 5-702–704 | 1699–1700 | VRNDSCALEPH | 00 | 0 | 08 | 3 |
| 5-705–707 | 1701–1702 | VRNDSCALEPS | 01 | 0 | 08 | 3 |
| 5-708–709 | 1703–1704 | VRNDSCALESD | 01 | 1 | 0B | 1 |
| 5-710–711 | 1705–1706 | VRNDSCALESH | 00 | 0 | 0A | 1 |
| 5-712–713 | 1707–1708 | VRNDSCALESS | 01 | 0 | 0A | 1 |

## Encoding and operands

The [form table](../model/insn_evex_forms.sail) requires
AVX512_FP16 for half precision and AVX512F for single and double.
Short packed forms also require AVX512VL. APM pp. 1700 and 1706
give pp=10b for both FP16 operations. Both hosts raise #UD for
that encoding. Xeon executes pp=00b. Threadripper lacks FP16.

[EVEX dispatch](../model/insn_evex_imm.sail) reads the value to
round from ModR/M.r/m. Packed forms reserve vvvv. In protected
16-bit mode Zen 4 ignores a cleared V' on the supported packed
forms, while Xeon faults. A full memory read uses 16, 32 or 64
bytes. EVEX.b on memory broadcasts one element in the packed
case and raises #UD in the scalar case. The disp8 multiplier
follows the unmasked read size. Each inactive lane suppresses
its memory faults, including suppression of the broadcast read
when the mask is empty.

In scalar forms, the low element merges or zeros on an inactive
mask bit 0. Bits up to 127 above it come unchanged from the
vvvv source, including raw SNaNs. APM p. 1705 describes a 32-bit
memory source for SH. The m16 encoding on p. 1706 and the SDM
agree with the Xeon segment and page boundary tests. All forms
clear the vector bits above the destination width.

## Rounding and exception priority

The [round_scaled helper](../emu-shared/x86-externals-common.cpp)
works directly on the significand to avoid overflow from temporary
scaling. The quantum is 2 to the negative power of imm8[7:4].
Bit 2 selects MXCSR.RC when set and bits 1:0 otherwise. Modes
0 through 3 select nearest even, down, up and toward zero.
Register SAE preserves that selection independent of L'L and
implies 512 bits for packed operations. L'L=11b without SAE
raised #UD even on the scalar encodings.

Zeros retain their signs and infinities pass through. SNaNs
raise invalid and quiet. Both NaN kinds preserve sign and payload.
DAZ applies to FP32/64. No form raises a denormal operand
exception. Inexact finite rounding sets PE unless bit 3 (SPE)
suppresses it. [Active lanes](../model/insn_evex.sail) contribute
pending exceptions even when a sticky bit is already set. SAE
discards all pending flags. An unmasked invalid exception
[precedes](../model/insn_sse_fp.sail) precision. Unmasked exceptions
prevent writeback and cause #XM, or #UD with CR4.OSXMMEXCPT clear.
RFLAGS stay unchanged. No undefined outputs were replaced by
observed constants.

The [earlier FP16 finding](intel-sdm-issues.md#reviewed-and-set-aside)
remains resolved by `786ac867`. Only scale 15 can give a nonzero
subnormal result, ±2⁻¹⁵. For input 0101h and imm8=F8h, Xeon
returned 0200h and set UE alone. For 0200h and F0h the result
was exact and no flags were set with UM=1. Clearing UM causes
even that exact result to fault. DAZ and FTZ do not change FP16
rounding. This matches pp. 5-702 and 5-710, including the explicit
UE-without-PE case, and the three affected flags in APM pp. 1700
and 1706.

Separate SDM questions concern [precision for NaNs](intel-sdm-issues.md#sdm-666),
[broadcast](intel-sdm-issues.md#sdm-667), [the scaled FP16 variable](intel-sdm-issues.md#sdm-668),
[short PS widths](intel-sdm-issues.md#sdm-669), [the PS intrinsic](intel-sdm-issues.md#sdm-670),
[the scalar scale field](intel-sdm-issues.md#sdm-671), [the SS immediate](intel-sdm-issues.md#sdm-672)
and [the SH source](intel-sdm-issues.md#sdm-673).

## Evidence

Against model `3a9d2486`, the [VRNDSCALE tests](../kvm/kvm-tests-avx-special.cpp)
passed 1,856 comparisons on Threadripper 7980X and 2,684 on Xeon
8562Y+. Each count includes 16 checks of the APM pp=10b encoding.
The existing [AVX-512 FP16 category](../kvm/kvm-tests-avx-fp16.cpp)
passed all 2,908 checks on Xeon. The [protected 16-bit and VM86
tests](../kvm/test-vm86.cpp) passed 324 VRNDSCALE and 324 VGETEXP
checks per host. A separate real-mode probe confirmed #UD on both
hosts for 45 encodings. Model-only probes checked 432 CPUID and
execution combinations per host varying AVX512F, AVX512_FP16
and AVX512VL, including disabled forms with unmapped memory.
The model has no AVX10-only profile.

An independent scalar probe expanded the finite input to x87
extended precision, applied exact power-of-two scaling and
rounded to an integer in the selected mode. It reconstructed the
result bits, handled special values separately and compared the
model and native bits and flags. Each input used all 256 immediates
and MXCSR 1F80h, BF80h, 5FC0h and FFC0h with exceptions masked.

| Format | Inputs | Cases | Native hosts |
| --- | --- | ---: | --- |
| FP16 | All 65,536 patterns | 67,108,864 | Xeon |
| FP32 | Both signs, every exponent, seven fractions | 3,670,016 | Both |
| FP64 | Both signs, every exponent, seven fractions | 29,360,128 | Both |

The seven fractions were zero, one, 13h, the top fraction bit
minus one, that bit alone, that bit OR 17h, and all ones. Every
case matched on the listed hosts and in the model on both hosts.
