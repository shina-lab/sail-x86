# GETSEC and Xeon Phi instructions

This pass covers eight GETSEC leaves and the first 17 Xeon Phi
headings in [the form index](instruction-forms.tsv). The latter
have 25 encodings. See [scatter prefetch](review-scatter.md) for
the remaining two headings. Page references use SDM revision 093
and APM revision 4.11. Neither test machine implements the Xeon
Phi extensions. Enabling them in Sail exercises the model only.

## SMX disabled

[Vol. 2D, chapter 7](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=77)
uses NP 0F 37 with EAX selecting the leaf. Table 7-2 reserves 1
and the indices above 8. The operations on pp. 7-8, 7-14, 7-19,
7-26, 7-32, 7-36, 7-39 and 7-42 all check CR4.SMXE first.

| Page | EAX | Leaf | Enabled behavior outside the model |
|---|---|---|---|
| 7-7 | 0 | CAPABILITIES | Report supported leaves |
| 7-10 | 2 | ENTERACCS | Enter authenticated code execution |
| 7-18 | 3 | EXITAC | Leave authenticated code execution |
| 7-22 | 4 | SENTER | Launch a measured environment |
| 7-31 | 5 | SEXIT | Leave the measured environment |
| 7-34 | 6 | PARAMETERS | Report SMX parameters |
| 7-38 | 7 | SMCTRL | Select a mode control with EBX |
| 7-41 | 8 | WAKEUP | Wake the other logical processors |

[SMX is outside the target ISA](x86-64-completeness-checklist.md).
The APM defines no GETSEC instruction. Sail's
[CPUID and two-byte dispatcher](../model/insn_baseline.sail) leave
CPUID.1:ECX[6] clear and raise #UD on 0F 37 without executing a
leaf. The [KVM cases](../kvm/kvm-tests-system.cpp) check #UD on
all eight selectors in 64-bit and compatibility modes, including
the saved RIP, registers and status flags. No leaf output or
undefined bit from successful execution is produced.

Previously MOV to CR4 accepted SMXE despite the missing CPUID
bit. Both KVM guests raised #GP(0) in all four cases per CPU
(two modes and two initial fills) while Sail completed the write.
The reserved-bit check now rejects bit 14 before writing CR4,
as required by SDM p. 7-1 and APM Vol. 2 Fig. 3-7. The latter
reserves CR4[15:13]. The GETSEC and MOV regressions share the
existing system test categories.

## PREFETCHWT1

Vol. 2D pp. 8-2–3 assign 0F 0D /2 m8 a T1 hint with intent
to write. APM Vol. 3 pp. 293–294 treat /2 as an alias for
PREFETCH. The [common decoder](../model/insn_baseline.sail)
consumes the address without reading the target or changing
registers or flags. LOCK gives #UD. For the register encoding,
see [the vendor distinction](review-shuffle.md#prefetchh-and-prefetchw).
The [flags statement](intel-sdm-issues.md#sdm-752) conflicts
with the hint description. Cache behavior and timing are
outside the model.

## Knights Mill instructions

The [encoding table](../model/insn_evex_forms.sail) recognizes
the following EVEX.F2.0F38.W0 forms but assigns all six to
`EXT_NONE`. The model advertises neither AVX512_4FMAPS nor
AVX512_4VNNIW. The APM has no corresponding forms.

| Vol. 2D | Opcodes | Operation if the feature were enabled |
|---|---|---|
| 8-4–5 | 9A, AA | V4FMADDPS, V4FNMADDPS on 16 lanes |
| 8-6–7 | 9B, AB | V4FMADDSS, V4FNMADDSS on the low lane |
| 8-16–17 | 53 | VP4DPWSSDS with signed saturation at each step |
| 8-18–19 | 52 | VP4DPWSSD with dword accumulation |

These instructions would use four consecutive registers
starting at the encoded index rounded down to a multiple of
four. The m128 operand is required in full if any relevant
lane is active. Broadcast and register sources are invalid.
The FMA variants round and check exceptions after each step.
See [the accumulator typo](intel-sdm-issues.md#sdm-753).
Execution of these enabled instructions is outside the
[model scope](x86-64-completeness-checklist.md). Both KVM
guests agreed with Sail on #UD for all six memory forms in a
focused 32/64-bit run, 24 checks per CPU with both fills.

## Gather prefetch

Vol. 2D pp. 8-12–15 specify eight EVEX.512.66.0F38 encodings.
C6 uses dword indices, C7 qword indices, /1 the T0 hint and
/2 T1. W selects single or double precision and a compressed
displacement multiplier of 4 or 8. DPS uses 16 dword indices,
DPD eight dword indices, and both Q forms eight qword indices.
See [the VSIB wording](intel-sdm-issues.md#sdm-755).

The [form checks](../model/insn_evex_forms.sail) require
AVX512PF, a nonzero mask selector, merging, and VSIB memory.
The [handler](../model/insn_evex_fma.sail) consumes the VSIB
address and can omit every prefetch. There is no data read,
flag update or mask write. Vol. 2A Table 2-64 gives class
E12NP. The APM has no AVX512PF entries.

The [16-bit tests](../kvm/test-vm86.cpp) share the scatter
prefetch setup. With AVX512PF enabled, protected mode accepts
a 32-bit address beyond the DS limit. The KVM profiles lack
AVX512PF and raise #UD. VM86 always rejects EVEX. The
[system test](../system-emu/tests/test-basic.cpp) exercises
all eight gather hints with the feature off and on. It checks
an unmapped target, the unchanged mask and CR2, and #UD for
k0, a missing SIB or VL=256.

## AVX512ER

Vol. 2D pp. 8-8–11 and 8-20–35 cover ten EVEX.66.0F38
forms. Each opcode has W=0 for single and W=1 for double
precision. The APM has no corresponding forms.

| Pages | Opcode | Forms | Allowed SIMD exceptions |
|---|---|---|---|
| 8-8, 8-10 | C8 | VEXP2PD/PS | Invalid, overflow |
| 8-20, 8-24 | CA | VRCP28PD/PS | Invalid, divide-by-zero |
| 8-22, 8-26 | CB | VRCP28SD/SS | Invalid, divide-by-zero |
| 8-28, 8-32 | CC | VRSQRT28PD/PS | Invalid, divide-by-zero |
| 8-30, 8-34 | CD | VRSQRT28SD/SS | Invalid, divide-by-zero |

The [decoder](../model/insn_evex_forms.sail) requires AVX512ER.
The packed forms use ZMM, m512 or a broadcast of one element,
reserve vvvv and require 512 bits. Scalar forms take the low
element of XMM or m32/m64 and copy the remaining XMM bits
from the first source, clearing bits above XMM. Neither
requires AVX512VL. Register sources accept SAE. See the
[scalar operations](intel-sdm-issues.md#sdm-756) and
[VRCP28PS signature](intel-sdm-issues.md#sdm-757).

The [Sail handlers](../model/insn_evex_fma.sail) previously
read inactive memory operands. The first regression case,
VEXP2PS with k1 empty and an unmapped source, faulted on the
old model. All ten forms now use the shared masked reads
and per-lane exception accounting for classes E2 and E3
(Vol. 2A Tables 2-48 and 2-49). Inactive lanes contribute no
exceptions. The destination blends or zeroes as selected.
Unmasked exceptions can trap before writeback. SAE leaves
MXCSR unchanged.

The [arithmetic helpers](../emu-shared/x86-externals-common.cpp)
previously relied on the host environment and passed no
exceptions to Sail. They now force DAZ and FTZ independently
of guest controls and restore the host environment. Reciprocal
and reciprocal square root of signed zero or a subnormal give
signed infinity and divide-by-zero. A negative normal or
negative infinity gives an indefinite NaN and invalid for
[reciprocal square root](intel-sdm-issues.md#sdm-758).
Signaling NaNs are quieted and signal invalid. VEXP2 can
[overflow or flush](intel-sdm-issues.md#sdm-754). No precision,
denormal or underflow flag is reported.

The model uses double-precision arithmetic for the approximation
and rounds to the destination format. Low bits can differ from
the hardware approximation. The [system regression](../system-emu/tests/test-basic.cpp)
checks exceptional inputs, fixed DAZ and FTZ, missing features,
masked and active unmapped operands, upper bits, SAE and #XM.
It also reads the last mapped float with one active lane and
as a broadcast. The test checks exact bit patterns only where
the special cases or exact powers of two justify them.

## Measurements

On the AMD Threadripper 7980X and Intel Xeon Platinum 8562Y+
the following focused runs gave identical pass counts. They
include both initial fills where the harness supplies them.
The KVM run used only the system and hints templates.

| Group | Passed on each machine |
|---|---:|
| System CR | 120/120 |
| System halt and disabled extensions | 68/68 |
| PREFETCHW | 36/36 |
| system_test_basic | 165/165 |

Additional probes kept separate from the normal suite included
the following checks on each machine.

* In 32- and 64-bit KVM, PREFETCHWT1 with mapped and inaccessible
  targets, with and without LOCK, passed 16/16.
* The 16-bit and VM86 KVM probe passed 120/120. These cover
  PREFETCHWT1, the gather and scatter hints and all ten AVX512ER
  register encodings. The latter raised #UD. In model-only mode,
  184/184 passed with AVX512ER enabled, including the ten register
  forms, ten memory forms and six broadcasts in both modes.
  A compatibility-mode rerun of the AVX512ER system regression
  also passed.
* A direct arithmetic probe sampled 8,192 normal inputs per
  operation and precision. Reciprocals used positive significands
  in [1, 2) and exponents from −96 to 96. VEXP2 used inputs in
  [−96, 96]. All 49,152 comparisons to long double were within
  the required relative error after rounding, below 2⁻²³ for
  VEXP2 and single precision and 2⁻²⁸ otherwise. It varied guest
  rounding, DAZ and FTZ and checked that the host MXCSR was
  restored and that no spurious guest flags appeared.

These samples do not prove a worst-case error bound. There was no
enabled-hardware comparison for AVX512ER or AVX512PF, and no test
of successful execution in real mode.
