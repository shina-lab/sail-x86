# EVEX reciprocal and reciprocal square root

All 24 indexed forms use EVEX.66. The page references are Intel SDM
Vol. 2C rev. 093 and AMD APM Vol. 4 rev. 3.27. Each packed mnemonic
has three widths. Each scalar mnemonic has one width.

| Mnemonics | SDM pages | APM pages | Map | W | Opcodes |
| --- | --- | --- | --- | ---: | --- |
| VRCP14PD, VRCP14SD | 5-674–675, 678–679 | 1675–1676, 1679 | 0F38 | 1 | 4C, 4D |
| VRCP14PS, VRCP14SS | 5-676–677, 680–681 | 1677–1678, 1680 | 0F38 | 0 | 4C, 4D |
| VRCPPH, VRCPSH | 5-682–684 | 1681–1684 | MAP6 | 0 | 4C, 4D |
| VRSQRT14PD, VRSQRT14SD | 5-714–715, 718–719 | 1709–1710, 1713 | 0F38 | 1 | 4E, 4F |
| VRSQRT14PS, VRSQRT14SS | 5-716–717, 720–721 | 1711–1712, 1714 | 0F38 | 0 | 4E, 4F |
| VRSQRTPH, VRSQRTSH | 5-722–724 | 1715–1718 | MAP6 | 0 | 4E, 4F |

## Encoding and operands

The [EVEX forms](../model/insn_evex_forms.sail) require AVX512F on
0F38 and AVX512_FP16 on MAP6, plus AVX512VL for packed XMM and YMM.
The model does not advertise the alternate AVX10.1 path. The packed
forms use Type E4, reserve vvvv and V', and read a register, a full
unaligned vector or one 8-, 4- or 2-byte broadcast element
([SDM-646](intel-sdm-issues.md#sdm-646),
[SDM-647](intel-sdm-issues.md#sdm-647),
[SDM-652](intel-sdm-issues.md#sdm-652)). The scalar forms use Type
E10. ModR/M.r/m supplies one element and vvvv plus V' supplies
the rest of XMM, including when k1[0] is clear
([SDM-650](intel-sdm-issues.md#sdm-650),
[SDM-653](intel-sdm-issues.md#sdm-653),
[SDM-654](intel-sdm-issues.md#sdm-654)). Higher bits clear above
the selected width. Both the [14-bit](../model/insn_evex_fma.sail)
and [half](../model/insn_evex_fp16.sail) implementations suppress
access to inactive memory elements, including a broadcast when all
mask bits are clear. Merge and zero masking use the element width.

## Numerical behavior

The [runtime](../emu-shared/x86-externals-common.cpp) saves the FP
state, computes a reciprocal or a division by the square root and
restores the state. MXCSR.RC and the exception masks have no effect.
RFLAGS, MXCSR sticky bits and pending exceptions are unchanged.
The 14-bit forms use DAZ and FTZ. DAZ converts subnormal inputs to
signed zeros before the negative-input rule. FTZ flushes a subnormal
reciprocal to signed zero. FP16 ignores both controls. Zero inputs
give signed infinities. Reciprocals of infinities are signed zeros
([SDM-648](intel-sdm-issues.md#sdm-648)). Reciprocal square root
gives positive zero for positive infinity and an indefinite quiet
NaN for negative nonzero inputs
([SDM-651](intel-sdm-issues.md#sdm-651)). NaN inputs retain the
payload and sign with the quiet bit set.

The [model test](../system-emu/tests/test-basic.cpp) covers every
binary16 input to both helpers with MXCSR 1F80H and E048H. For a
positive reciprocal square root result y and input x it checks
(1−b)² < xy² < (1+b)², where b = 9/16384. Finite reciprocals with
normal results must satisfy |1−xy| < b. These products are exact in
binary64. For subnormal reciprocals the model rounds within half a
subnormal step, 2^−25, of the mathematical result.

On Xeon an independent scan compared all binary16 inputs in packed
and scalar forms. Scalar results also matched across both MXCSR
settings. Maximum relative errors for normal outputs were about
0.000503540 for reciprocal and 0.000490216 for reciprocal square
root. Among the subnormal reciprocals 1,648 exceeded b and 24
equaled b. For exactly those inputs even the nearest representable
result misses the SDM's strict bound
([SDM-649](intel-sdm-issues.md#sdm-649)). At 7BD5H the model rounds
to 0105H and Xeon returns 0106H. Even with normal outputs two
permitted approximations can differ. At 0166H the nearest reciprocal
is 79B8H and Xeon returns 79B9H. Both errors are below 0.00035.

APM pp. 1681, 1683, 1715 and 1717 describe subnormal inputs as
signed zero, with reciprocal underflow flushed. The scalar reciprocal
and both reciprocal square root descriptions also use 1.5 × 2^−12.
These statements differ from the SDM and Xeon FP16 behavior. The
Ryzen host lacks this extension, so AMD FP16 execution is unverified.

## Differential and native coverage

The [KVM cases](../kvm/kvm-tests-avx-fp.cpp) use exact inputs for
all masked results, special values and memory operands. Only the
low unmasked reciprocal or reciprocal square root of three receives
the existing 14-bit comparison tolerance. No comparison for the
FP16 scans was relaxed. A separate hardware sample across exponents,
subnormals, overflow and flush boundaries measured maximum relative
errors below 0.000047 for reciprocal and 0.000060 for reciprocal
square root on both machines, below 2^−14.

The independent decoder found all 44 supported register, memory
and broadcast choices on Ryzen and all 66 on Xeon in each of
compatibility and 64-bit mode. The [16-bit tests](../kvm/test-vm86.cpp)
passed 264 additional checks on each host, including virtual-8086
#UD and the disabled FP16 cases on Ryzen.

Initially the scalar test accepted every L'L value. The model raised
unexpected #UD in 16 Ryzen cases and 24 Xeon cases, all at 11b.
APM Vol. 4 §3.2.4 reserves 11b with EVEX.b clear even on scalar
forms ([SDM-655](intel-sdm-issues.md#sdm-655)). Requiring #UD at
11b and completion at the three other values confirmed agreement
with KVM. For a packed register source with EVEX.b set, Ryzen
ignored b and Xeon raised #UD, as in the existing vendor decoder.
The final runs passed all 4,544 Ryzen and 6,784 Xeon comparisons.
