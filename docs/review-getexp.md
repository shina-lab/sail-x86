# Exponent extraction with VGETEXP

All twelve [indexed EVEX forms](instruction-forms.tsv) use pp=01b.
The two MVEX rows belong to Knights Corner and are outside this review.
References are [Intel SDM 093, Vol. 2C](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=378)
and [AMD APM 4.11, Vol. 4](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=3238).

| SDM | APM | Instruction | Map | W | Opcode | Rows |
| --- | --- | --- | --- | --- | --- | ---: |
| 5-372–375 | 1170–1171 | VGETEXPPD | 0F38 | 1 | 42 | 3 |
| 5-376–378 | 1172–1173 | VGETEXPPH | 6 | 0 | 42 | 3 |
| 5-379–382 | 1174–1175 | VGETEXPPS | 0F38 | 0 | 42 | 3 |
| 5-383–384 | 1176–1177 | VGETEXPSD | 0F38 | 1 | 43 | 1 |
| 5-385–386 | 1178–1179 | VGETEXPSH | 6 | 0 | 43 | 1 |
| 5-387–388 | 1180–1181 | VGETEXPSS | 0F38 | 0 | 43 | 1 |

## Decode, masking and faults

The [form table](../model/insn_evex_forms.sail) requires AVX512F
for FP32/64 and AVX512_FP16 for FP16. Packed XMM and YMM forms
also require AVX512VL. The model has no AVX10-only profile.
The packed forms reserve vvvv and V'. Despite APM Vol. 4 §3.2.4,
Zen 4 ignores V'=0 in protected 16-bit and compatibility mode.
Our first expectation of #UD failed in twelve AMD compatibility
tests. Both KVM and [Sail](../model/insn_evex_dispatch.sail)
completed. Xeon raised #UD there, as did both hosts in 64-bit mode.

[FP32/64](../model/insn_evex_fma.sail) and
[FP16](../model/insn_evex_fp16.sail) take the exponent input from
ModR/M.r/m. Packed forms take 128, 256 or 512 bits. EVEX.b selects
one element broadcast from memory or register SAE at 512 bits.
The disp8 multiplier is the number of bytes read before masking,
including just one element for a broadcast or scalar. Scalar
register SAE also ignores L'L. Without SAE, L'L=11b raised #UD.
A scalar mask controls only the low element. The remaining XMM bits
come from vvvv, even on a masked-off write. All forms clear the bits
above their destination width.

The APM scalar descriptions include YMM and ZMM paragraphs, and
p. 1178 gives a 32-bit XMM memory input. The encoding tables specify
XMM and m64, m16 and m32 respectively. The tests confirm the
scalar widths with L'L=00b, 01b and 10b and fault on a one-byte
overrun. On supported forms, an inactive element suppresses its
memory access. An inactive broadcast suppresses the entire read.

## Results and exceptions

The [arithmetic helpers](../emu-shared/x86-externals-common.cpp)
return the floor of the binary logarithm of the input magnitude.
For a nonzero subnormal, shift the fraction left to the hidden bit
and subtract the shift count from one minus the bias. Results from
−24 to 15, −149 to 127 and −1074 to 1023 are exact in their
respective formats. Even though the FP32/64 SAE path transiently
sets RC, it cannot change an integral result here. Both signs of
zero give negative infinity and both infinities give positive
infinity. A NaN retains its sign and payload, with the quiet bit
set. Signaling NaNs raise invalid. Subnormals raise denormal unless
DAZ makes FP32/64 inputs zero. FP16 ignores DAZ.

[EVEX helpers](../model/insn_evex.sail) retain pending flags only
for active lanes, restore MXCSR under SAE and report unmasked
exceptions before writeback. An unmasked exception caused #XM,
or #UD with CR4.OSXMMEXCPT clear. RFLAGS stay unchanged. No output
bits are specified as undefined. No previously undefined values
were fixed to observed constants. The SDM issues concern
[normalization](intel-sdm-issues.md#sdm-508),
[NaNs](intel-sdm-issues.md#sdm-509),
[the FP16 table](intel-sdm-issues.md#sdm-510),
[the scalar FP16 operand](intel-sdm-issues.md#sdm-511),
[the scalar FP32 helper](intel-sdm-issues.md#sdm-512) and
[exception handling](intel-sdm-issues.md#sdm-513).

## Evidence

With model revision `0a867ac9`, the new [VGETEXP tests](../kvm/kvm-tests-avx-special.cpp)
passed 1,152 comparisons on Threadripper 7980X and 1,696 on Xeon
8562Y+. The [protected 16-bit and VM86 tests](../kvm/test-vm86.cpp)
passed 324 comparisons on each host. VM86 rejected EVEX and AMD
rejected FP16 also in protected mode. A separate real-mode probe
confirmed #UD on each host for 45 register, memory and broadcast
encodings. Another 432 model-only combinations varied the three
feature bits and checked CPUID and register execution or #UD before
an unmapped memory operand.

An independent probe encoded the signed exponent as IEEE bits
using integer arithmetic. With MXCSR 1F80h, 9F80h, 5FC0h and FFC0h
it checked the model and native scalar result bits and MXCSR.
All 262,144 FP16 checks (every input under all four settings)
passed in the model and on Xeon. AMD lacks AVX512_FP16.
For FP32 and FP64 the probe selected both signs, every exponent,
seven fractions per exponent and every possible leading position
in a subnormal fraction. All 14,704 FP32 and 115,520 FP64 checks
passed in the model and on both hosts. Those two fraction spaces
were sampled.
