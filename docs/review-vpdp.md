# Packed integer dot products

Intel SDM Vol. 2C rev. 093 lists 44 forms on map 0F38 with W0.
AMD APM Vol. 4 rev. 3.27 lists the byte groups and the signed word
pair. The opcode pairs below give the wrapping and saturating forms
in that order.

| SDM pages | APM pages | Instructions | Prefix and opcodes | Forms | Profile |
| --- | --- | --- | --- | ---: | --- |
| 5-478–480 | 1314–1321, 1326–1329 | VPDPBSSD[S], VPDPBSUD[S], VPDPBUUD[S] | F2, F3, NP with 50/51 | 12 | AVX_VNNI_INT8 absent |
| 5-481–483 | 1322–1323 | VPDPBUSD | 66 50 | 5 | implemented |
| 5-484–486 | 1324–1325 | VPDPBUSDS | 66 51 | 5 | implemented |
| 5-487–488 | 1330–1331 | VPDPWSSD | 66 52 | 5 | implemented |
| 5-489–490 | 1332–1333 | VPDPWSSDS | 66 53 | 5 | implemented |
| 5-491–493 | — | VPDPWSUD[S], VPDPWUSD[S], VPDPWUUD[S] | F3, 66, NP with D2/D3 | 12 | AVX_VNNI_INT16 absent |

## Encoding and feature selection

The [VEX decoder](../model/insn_vex_dispatch.sail) accepts 128 and
256 bits for the four implemented mnemonics with CPUID.7.1:EAX[4].
The [EVEX table](../model/insn_evex_forms.sail) checks AVX512_VNNI
(CPUID.7.0:ECX[11]) and requires AVX512VL below 512 bits. Both
hosts have the three EVEX lengths. Only Xeon has AVX_VNNI. The
model does not advertise AVX10.1 or the INT8 and INT16 extensions
(CPUID.7.1:EDX[4] and [10]). Both hosts lack the latter two bits.
For their 24 forms the evidence is limited to decoding, the manuals
and #UD tests. There is no arithmetic execution coverage for them.

For these extensions the letters following B or W give the signs
of vvvv and r/m in order. UU saturates to unsigned dword range
([SDM-560](intel-sdm-issues.md#sdm-560)). The other combinations
use signed saturation. APM pp. 1314–1321 and 1326–1329 print pp=10
for all six INT8 mnemonics. That would alias all three signedness
choices. SDM and the independent decoder give 11 for SS, 10 for
SU and 00 for UU. In all six APM 256-bit entries the destination
should read YMM1. The SU and UU descriptions also mention ZMM and
EVEX masking despite specifying only VEX.128 and VEX.256 encodings.

## Implemented arithmetic

The [VEX executor](../model/insn_vex_arith.sail) and
[EVEX executor](../model/insn_evex_arith.sail) read ModR/M.reg as
the old accumulator before writing it. The shared
[`packed_ternary_elem`](../model/insn_simd.sail) adds four products
of unsigned vvvv bytes and signed r/m bytes
([SDM-562](intel-sdm-issues.md#sdm-562)), or two signed word
products. Each 32-bit group is independent. Even opcodes keep the
low dword. Odd opcodes saturate the full sum once
([SDM-561](intel-sdm-issues.md#sdm-561),
[SDM-563](intel-sdm-issues.md#sdm-563)). A signed 33-bit temporary
suffices. The extreme word sums are −4,294,901,760 and 4,294,967,295,
and the byte products add at most 129,540 or subtract at most 130,560.
Neither operation changes RFLAGS or MXCSR.

VEX Type 4 loads read a full unaligned vector. EVEX Type E4 uses
a full-vector tuple or one broadcast dword. The
[masked reader](../model/insn_evex.sail) suppresses inactive dword
accesses and an entirely inactive broadcast
([SDM-564](intel-sdm-issues.md#sdm-564)). Merge preserves the old
accumulator, zeroing clears inactive lanes and all forms clear bits
above VL.

## Evidence

The [shared opcode list](../kvm/packed-dot.h) drives the
[KVM tests](../kvm/kvm-tests-avx-special.cpp) and
[16-bit monitor](../kvm/test-vm86.cpp). For each of compatibility
and long mode, the independent decoder found the following coverage.

| Host | Register, memory and broadcast successes | Register and memory #UD for absent features | KVM tests including variants | Protected 16 and VM86 |
| --- | ---: | ---: | ---: | ---: |
| Ryzen Threadripper 7980X | 36/36 | 64/64 | 6,000 passed | 352 passed |
| Xeon Platinum 8562Y+ | 52/52 | 48/48 | 6,368 passed | 352 passed |

The first run expected #UD on register EVEX.b=1 as specified in
APM Vol. 4 §3.2.4. All 48 such tests on Ryzen failed that expectation
with both KVM and Sail completing. The existing decoder ignores b
on Zen 4 for these broadcast-capable operations and uses L'L for
length. The committed tests require completion and full comparison
on AMD and #UD on Intel. No Sail change or exclusion was needed.

A separate hardware probe used a signed 64-bit sum for each active
dword and checked all 16 dwords including the cleared upper bits.
It ran 65,536 vectors per available encoding, enumerating every
low byte pair and varying both signed words, accumulators and other
lanes. Results matched in 12,582,912 dwords on Ryzen and 20,971,520
on Xeon. MXCSR retained its initial sticky flags.
