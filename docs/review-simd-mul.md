# MULPD, MULPS, MULSD and MULSS

Intel SDM 093 Vol. 2B pp. 4-142–151 and AMD APM 4.11 Vol. 4
pp. 356–367 (combined PDF pp. 2424–2435) agree on all 18 indexed
forms. For exception priority see SDM Vol. 1 §§11.5.2–3 and Vol. 2A
Tables 2-19, 2-20, 2-48 and 2-49.

## Encodings and operands

* Opcode 0F 59 /r selects PD with 66, PS without a mandatory prefix,
  SD with F2 and SS with F3. Each packed operation has six rows
  (legacy XMM, VEX XMM/YMM and EVEX XMM/YMM/ZMM). Each scalar
  operation has three XMM rows. Multiplication retains the input
  precision. See [SDM-161](intel-sdm-issues.md#sdm-161) for MULPS.
* [Legacy SSE and SSE2](../model/insn_sse_fp.sail) multiply the old
  destination by the second operand and preserve all bits above the
  result. [VEX](../model/insn_vex_fp.sail) ignores W. The SDM
  recommends L=0 for scalars. The [EVEX table](../model/insn_evex_forms.sail)
  requires W=1 for doubles and W=0 for singles. The first source
  comes from vvvv, extended by V′ for EVEX. Both extended encodings
  zero above VL. Scalar forms copy the rest of XMM from the first
  source even when bit zero of the writemask is clear. See
  [SDM-163](intel-sdm-issues.md#sdm-163) and
  [SDM-164](intel-sdm-issues.md#sdm-164).
* [EVEX](../model/insn_evex_fp.sail) uses b with a register source
  for embedded rounding with SAE. L'L then gives the rounding mode
  for a ZMM or scalar result. With memory, b selects a packed m64
  or m32 broadcast and is reserved for scalars. The [mask helpers](../model/insn_evex.sail)
  merge or zero inactive elements, discard their arithmetic flags
  and suppress their memory accesses. One active lane suffices for
  a broadcast read. See [SDM-162](intel-sdm-issues.md#sdm-162).
* APM pp. 362 and 365 describe scalar memory inputs as 128 bits.
  The encoding tables on pp. 363 and 366 specify m64 and m32. With
  just eight or four mapped bytes left, all three encodings complete.
  Moving the operand forward by one byte raises #PF.

## Status and exceptions

[PB_FMul](../model/insn_simd.sail) uses [scalar host instructions](../emu-shared/x86-externals-common.cpp)
with guest rounding, DAZ and masked underflow FTZ controls. The
helpers save and restore host MXCSR. For unmasked overflow or
underflow, PE depends on the first rounding with unbounded exponent.
The integer product of both significands fits in 106 bits. Removing
trailing zeros determines whether it fits the target precision of
24 or 53 bits. Even an exact subnormal product signals unmasked
underflow with FTZ set.

RFLAGS are unchanged. Multiplication can raise invalid, denormal,
overflow, underflow and precision exceptions. APM pp. 358, 361, 364
and 367 list just the first two under SIMD floating-point exceptions.
The MXCSR tables on the preceding pages include all five, consistent
with the SDM and the two hosts. An unmasked invalid or denormal
exception suppresses the range and precision flags from the same
operation. Existing sticky flags survive. An unmasked exception
leaves the destination intact and raises #XM (#UD with
CR4.OSXMMEXCPT clear). SAE preserves MXCSR.

Legacy forms require CR4.OSFXSR=1 and CR0.EM=0.
VEX and EVEX require CR4.OSXSAVE and XCR0 bits 2:1, plus bits 7:5
for EVEX. Packed EVEX XMM and YMM require AVX512VL in addition to
AVX512F. On both hosts CR0.EM allows the extended forms to reach
a missing page. CR0.TS causes #NM before that read in all three
encodings. Only legacy packed operands require 16-byte alignment
with MXCSR.MM clear. Setting MM on the AMD host permits unaligned
accesses. The Intel host does not advertise this MXCSR bit.

## Evidence and limits

The [KVM tests](../kvm/kvm-tests-avx-fp.cpp) passed 1,120 cases
on Threadripper 7980X and 1,112 on Xeon Platinum 8562Y+ in 64-bit
and 32-bit compatibility modes with both register fills.

| Category | AMD | Intel | Checks |
| --- | ---: | ---: | --- |
| SIMD mul forms | 376 | 376 | iced-x86 confirmed all 18 register, 18 memory and six broadcast forms in each mode among successful cases. |
| SIMD mul status | 520 | 520 | Repeated invalid with IE already set, NaN payloads, DAZ, FTZ, exact and inexact range faults, competing invalid and overflow lanes, masked faults and both signs of a tie under all four embedded rounding modes. |
| SIMD mul controls | 224 | 216 | State checks, reserved fields and #NM before a page fault. AMD adds eight MM cases. |

The [16-bit tests](../kvm/test-vm86.cpp) passed another 168 cases
per host, covering registers and [DI] in protected mode and VM86,
including VM86 rejection of VEX and EVEX. Native tests on both hosts
also checked six maskz intrinsics and VMULSS with XMM17 as the first
source. No model discrepancy surfaced. Real mode and CPL3 #AC remain
untested. The model lacks #AC and separate SSE, SSE2 and AVX feature
switches. The comparisons rely on the same host arithmetic as the
model and provide no independent proof of numerical accuracy.
