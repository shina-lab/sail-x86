# DIVPD, DIVPS, DIVSD, DIVSS, DPPD and DPPS

Read SDM 093 Vol. 2A pp. 3-267–281 and AMD APM 4.11 Vol. 4
pp. 152–169 (combined PDF pp. 2220–2237). The 23 indexed forms
agree with the encoding tables. All preserve RFLAGS.

## Division

* Opcode 0F 5E uses 66, no prefix, F2 and F3 for PD, PS, SD and SS.
  PD and PS each have a legacy XMM row, VEX.WIG XMM and YMM rows
  and EVEX XMM, YMM and ZMM rows. PD has 2, 4 or 8 elements, despite
  the opening sentence on APM p. 152 giving the PS counts. See
  [SDM-58](intel-sdm-issues.md#sdm-58) for VDIVPS intrinsics.
* SD and SS each have three XMM rows. The [legacy path](../model/insn_sse_fp.sail)
  uses the destination as dividend and leaves bits above the result
  unchanged. [VEX](../model/insn_vex_fp.sail) and [EVEX](../model/insn_evex_fp.sail)
  take the dividend from vvvv and zero above VL. Scalar forms copy
  the rest of XMM from that dividend even when mask bit zero is clear.
  The SDM recommends VEX.L=0 for scalar divides.
* The [EVEX table](../model/insn_evex_forms.sail) requires W=1 for
  doubles and W=0 for singles. With a register divisor, b selects
  rounding via L'L and implies SAE for ZMM or scalar operations.
  With memory, b selects a packed broadcast from m64 or m32.
  [Writemasks](../model/insn_evex.sail) control merging or zeroing,
  filter arithmetic flags per element and gate memory reads.
* [Packed and scalar division](../model/insn_simd.sail) use the same
  [host scalar operation](../emu-shared/x86-externals-common.cpp)
  under guest RC, DAZ and FTZ. On unmasked range exceptions, the
  precision test uses divisibility of the dividend significand by
  the odd part of the divisor significand. The DIVSD and DIVSS cases
  divide the smallest normal and 1.5 times that value by three.
  Both are tiny, only the latter quotient is exact.

## Dot products

DPPD uses 66 0F 3A 41 with legacy and VEX.128 rows. DPPS uses 40
and adds VEX.256. Both have an imm8. [VEX](../model/insn_vex_imm.sail)
takes the first source from vvvv, ignores W and rejects VDPPD with
L=1. See [SDM-59](intel-sdm-issues.md#sdm-59). APM p. 164 mentions
a 256-bit DPPD, but p. 165 lists only XMM forms.

The [shared operations](../model/insn_sse_fp.sail) mask both product
inputs to positive zero where bits 5:4 (PD) or 7:4 (PS) are clear.
PS adds adjacent pairs first, separately in each 128-bit half. Bits
1:0 or 3:0 select outputs and clear the other elements to positive
zero. The PS sum is 32 bits despite the 64-bit write on APM p. 167.
Both manuals leave the destination intact on an unmasked exception.
See [SDM-60](intel-sdm-issues.md#sdm-60) for observed exception order
and [SDM-61](intel-sdm-issues.md#sdm-61) for NaNs and disabled lanes.

Both SDM entries leave horizontal NaN selection and placement to
the implementation. APM pp. 164 and 167 favor the low addend. The
distinct NaN payload tests from `cb00262` confirm the AMD broadcast
and the output-specific Intel addend order for all five forms on
the tested hosts. Other processors may choose different payloads.

## Faults and verification

The legacy forms require SSE or SSE2 for division and SSE4.1 for dot
products. The decoders check vector state and CR0.TS before reading
operands. VEX requires AVX state and EVEX requires AVX512F state
plus AVX512VL support for packed XMM and YMM. Legacy packed reads
raise #GP on misalignment with MXCSR.MM clear. Scalar, VEX and EVEX
reads allow unaligned addresses. See SDM Tables 2-19, 2-20, 2-48 and
2-49. An empty dot product still reads the entire memory operand.
An enabled invalid, denormal or divide-by-zero exception suppresses
overflow, underflow and precision within the same stage. Dot products
cannot raise divide-by-zero. Unmasked exceptions raise #XM or #UD
with CR4.OSXMMEXCPT clear.

The [SIMD div forms](../kvm/kvm-tests-avx-fp.cpp) and [Dot product](../kvm/kvm-tests-fp-edge.cpp)
inputs cover all 23 register and 23 memory forms plus six broadcasts
in both 64-bit and 32-bit compatibility mode for each fill. Decoding
the nonfaulting cases with iced-x86 confirmed all 52 combinations.
The two categories passed 376 and 228 cases per host. Together with
SIMD div rounding (128), SIMD arithmetic flags, SIMD exceptions and
both related ADD categories, 1,876 cases passed on Threadripper
7980X and 1,892 on Xeon Platinum 8562Y+ using the model at `2d77217`.

The [16-bit tests](../kvm/test-vm86.cpp) use registers and [DI] in
protected mode and VM86, including VM86 rejection of VEX and EVEX.
All 208 division and dot product cases passed per host. The initial
system library also showed 16 unrelated VBLENDVPD/PS mismatches on
each host. After rebuilding with the [mask fix](review-blend.md),
the same 1,732 cases passed on each host, including all 16 reruns.

Real mode and CPL3 alignment faults remain untested. The model lacks
#AC and separate SSE, SSE2 and AVX feature switches. These comparisons
sample exception priority and rounding, with no independent proof of
the host arithmetic helpers.
