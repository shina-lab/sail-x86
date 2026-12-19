# RCP, ROUND and RSQRT

Reviewed 20 indexed forms against Intel SDM 093 Vol. 2B pp. 4-538–541,
4-583–591 and 4-594–597 and AMD APM 4.11 Vol. 4 pp. 726–745 (combined
PDF pp. 2794–2813).

| Instruction | Opcode | Input | Forms |
| --- | --- | --- | --- |
| RCPPS, RSQRTPS | 0F 53, 0F 52 | Four or eight singles | Legacy XMM, VEX.128/256 |
| RCPSS, RSQRTSS | F3 0F 53, F3 0F 52 | One single | Legacy XMM, VEX.LIG |
| ROUNDPD, ROUNDPS | 66 0F 3A 09, 08 plus imm8 | Packed doubles or singles | Legacy XMM, VEX.128/256 |
| ROUNDSD, ROUNDSS | 66 0F 3A 0B, 0A plus imm8 | One double or single | Legacy XMM, VEX.LIG |

[Legacy](../model/insn_sse_fp.sail) RCP and RSQRT require SSE,
ROUND requires SSE4.1. [VEX](../model/insn_vex_dispatch.sail) requires
AVX, ignores W and reserves encoded vvvv=1111 for the packed forms.
The arithmetic source is ModRM.r/m. Legacy writes preserve the bits
above the result. Scalar VEX copies the rest of XMM from vvvv for
both tested L values. VEX clears all bits above VL. All preserve
RFLAGS. See [SDM-259](intel-sdm-issues.md#sdm-259) and
[SDM-263](intel-sdm-issues.md#sdm-263).

## Reciprocal approximations

The [VEX operations](../model/insn_vex_fp.sail) use the same
[helpers](../emu-shared/x86-externals-common.cpp) as legacy SSE.
They compute one divided by the input or its square root with
round-to-nearest, DAZ and FTZ, discarding new FP flags and restoring
MXCSR. Signed zeros and subnormals give signed infinities. RSQRT
of negative normals and negative infinity gives FFC00000h. NaNs
retain sign and payload with the quiet bit set. See
[SDM-264](intel-sdm-issues.md#sdm-264).

The exact reciprocal of ±2^126 is the smallest normal with the
corresponding sign. FTZ left it intact in the model. Both CPUs
already return signed zero here for RCPPS and RCPSS. This case lies
in the implementation-dependent interval of the SDM after correcting
the reversed bounds in [SDM-258](intel-sdm-issues.md#sdm-258).
The [KVM tests](../kvm/kvm-tests-avx-fp.cpp) caught 48 mismatches
per host, all at input 7E800000h or FE800000h. The fix clears just
the result magnitude at that boundary in the SSE/VEX reciprocal
helper. VRCP14SS preserves the smallest normal even with FTZ set,
so its helper and the shared division keep their original behavior.

A separate native scan exercised RCPSS and RSQRTSS on every binary32
bit pattern on both hosts, starting with MXCSR=1F80h. For each
positive normal input x, the scan measured |1 − x·RCP(x)| outside
the flush range and |1 − sqrt(x)·RSQRT(x)| in binary64. It checked
the reciprocal sign symmetry, signed zero from magnitude 7E800000h
through infinity, negative RSQRT results and all special cases by
bits. Neither CPU exceeded 1.5 × 2^−12 for normal results.

| Host | Max RCP error (rounded) | Input | Max RSQRT error (rounded) | Input |
| --- | ---: | --- | ---: | --- |
| Threadripper 7980X | 0.000315298195 | 0098F7FFh | 0.000258660805 | 011C8FFFh |
| Xeon Platinum 8562Y+ | 0.000300229542 | 00810FFFh | 0.000326127553 | 01021FFFh |

The [KVM comparator](../kvm/kvm-harness.h) allows for hardware error
and up to two binary32 roundings only on computed finite nonzero
results. The boundary, NaNs, zeros, infinities, passthrough and upper
bits are compared exactly. The native scan measures hardware. The
differential tests sample the model.

## Rounding and exceptions

[ROUND](../model/insn_vex_imm.sail) uses only imm8 bits 3:0.
`round_scaled` drops fractional significand bits, preserves the sign
of zero and breaks nearest ties toward an even result. Bit 2 selects
MXCSR.RC instead of bits 1:0. Bit 3 suppresses precision reporting
including PE updates, leaving invalid enabled. Signaling NaNs quiet
and signal invalid. DAZ maps subnormals to signed zeros. No denormal
exception occurs even with DAZ clear. See
[SDM-260](intel-sdm-issues.md#sdm-260),
[SDM-261](intel-sdm-issues.md#sdm-261) and
[SDM-262](intel-sdm-issues.md#sdm-262).

The tests cover all 16 control combinations with a differing
MXCSR.RC, high immediate bits clear or set, both signs of ties,
and masked and unmasked exceptions. Unmasked invalid in the last packed
lane suppresses the precision flags of earlier lanes.
Unmasked exceptions prevent writeback and raise #XM or #UD with
CR4.OSXMMEXCPT clear. Scalar forms ignore signaling NaNs in the
copied upper bits.

## Memory and verification

SDM Vol. 2A Tables 2-19–22 cover the four exception classes. Legacy
packed reads require 16-byte alignment with MXCSR.MM clear. VEX and
scalar reads accept unaligned addresses. APM pp. 728 and 744 list
m128 for VRCPSS and VRSQRTSS and p. 740 lists m64 for both ROUNDSS
encodings. Their prose and the SDM specify m32. All three operations
succeeded with just four mapped bytes and faulted with three.

The focused runs used the generated Sail libraries and KVM harness
from `210dbf3` with the updated C++ helper and tests based on `07281f9`.
The two categories passed 3,700 cases on AMD and 3,684 on Intel,
including four VRCP14SS controls per host and 16 additional MXCSR.MM
cases on AMD. iced-x86 confirmed successful register and memory cases
for every indexed form with both fills in 64-bit and 32-bit
compatibility mode. The [16-bit tests](../kvm/test-vm86.cpp) passed
160 cases per host including VM86 rejection of VEX. Real mode and
CPL3 #AC were outside these runs. The model lacks #AC and separate
SSE and AVX feature switches.
