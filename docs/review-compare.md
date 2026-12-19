# Floating-point comparisons

Reviewed 24 indexed forms in SDM 093 Vol. 2A pp. 3-168–180,
3-185–193 and 3-199–202 against APM 4.11 Vol. 4 pp. 81–102
(PDF pp. 2149–2170). The string CMPSD at 3-181 has its own entry.

| Instruction | Opcode and prefix | Legacy, VEX and EVEX forms |
| --- | --- | --- |
| CMPPD, CMPPS | 0F C2 ib, 66h or NP | Six each. XMM, XMM/YMM, then XMM/YMM/ZMM to k with optional memory broadcast. |
| CMPSD, CMPSS | 0F C2 ib, F2h or F3h | Three each. XMM, XMM, then low element of XMM to k. |
| COMISD, COMISS | 0F 2F, 66h or NP | Three each. All write arithmetic flags using the low elements. |

## Sources and results

Each form has a ModR/M register or memory source. The
[legacy path](../model/insn_sse_fp.sail) reads operand one as its
first source. Each C2 result fills the compared element with ones
or zeros, preserving the remaining bits. [VEX](../model/insn_vex_fp.sail)
C2 reads the first source from vvvv, copies its remaining scalar
XMM bits and clears everything above VL. The [EVEX path](../model/insn_evex_fp.sail)
uses W=1 for double precision, W=0 for single precision and writes
one bit per active element. It clears inactive and higher k bits,
including when the destination aliases the mask. EVEX.z is illegal.
See [SDM-42](intel-sdm-issues.md#sdm-42).

All 2F forms read ModR/M.reg as operand one. VEX and EVEX reserve
vvvv. EVEX forbids a writemask. The [flag helper](../model/insn_simd.sail)
sets ZF, PF and CF to 111, 000, 001 or 100 for unordered, greater,
less or equal respectively. OF, SF and AF clear. C2 preserves RFLAGS.
There are no undefined arithmetic flags or result bits on these
defined forms. See [SDM-43](intel-sdm-issues.md#sdm-43).

## Predicates and exceptions

Checked the eight legacy and 32 extended aliases per C2 heading
against SDM Tables 3-8 through 3-16. Legacy takes imm8[2:0], VEX
and EVEX take imm8[4:0]. The model ignores higher reserved bits.
In `eval_fp_predicate` bits 2:0 choose the relation for ordered
operands. Bit 3 flips the unordered result. The signaling choice
in `cmp_pred5` is the XOR of bits 0, 1 and 4, matching the APM table
on p. 82. NLE and GT thus differ for NaNs, as both CPUs confirmed
for predicates 06h and 0Eh. See [SDM-41](intel-sdm-issues.md#sdm-41).

The [external comparison](../emu-shared/x86-externals-common.cpp)
uses signed magnitudes, equates signed zeros and applies MXCSR.DAZ.
`simd_compare` reports invalid for an SNaN, or for a QNaN with a
signaling predicate or COMI. It reports denormals only for ordered
inputs with DAZ clear. Disabled lanes and SAE suppress reporting.
`report_simd_exceptions` accumulates sticky bits and checks the new
exceptions before writing any result. An unmasked exception gives
#XM or #UD with CR4.OSXMMEXCPT clear.

Checked the [legacy](../model/insn_dispatch.sail), [VEX](../model/insn_vex_dispatch.sail)
and [EVEX](../model/insn_evex_forms.sail) decode checks, including
OSFXSR for legacy, OSXSAVE and XCR0 for vector prefixes and TS for
all forms. SSE and SSE2 are baseline features. The short packed EVEX
forms require AVX512VL in addition to AVX512F. Scalar EVEX needs
AVX512F. SDM Tables 2-19, 2-20 and 2-48–50 give the exception
classes. Packed legacy memory sources require 16-byte alignment
with MXCSR.MM clear. The other forms accept unaligned data.
Scalar and broadcast sources read four or eight bytes. EVEX.b selects
broadcast on packed memory or SAE on scalar and ZMM registers.

## Evidence and limits

On a Ryzen Threadripper 7980X and a Xeon Platinum 8562Y+, the
[FP comparison forms and predicates](../kvm/kvm-tests-avx-cmp.cpp)
groups passed 948 and 960 KVM cases per host against `2d77217`.
The iced-x86 check found both register and memory inputs for all
24 keys, plus all six broadcasts, in 32-bit compatibility and 64-bit
mode. Every C2 form ran every defined predicate with a QNaN in
64-bit mode. Both fills checked unmasked SNaNs, DAZ, page ends and
fault preservation. Of 332 expected faults per host, 212 were #XM,
112 were #PF and eight were #GP.

An initial trial expected no exception after masking an SNaN, but
left an active QNaN in another lane of 12 signaling comparisons per
host. The tests now require #XM for active QNaNs with LT_OS and
completion with LT_OQ when the only SNaN is masked. The full
`kvm-tests-avx-cmp.cpp` template including unrelated comparisons and
variants passed 13,353 cases on AMD and 13,351 on Intel.

The [16-bit runner](../kvm/test-vm86.cpp) passed 216 comparison
cases per host with the EVEX address and segment fixes. It checks
register and [DI] sources and broadcasts in protected mode and
VM86. In VM86 all VEX and EVEX cases require #UD. Real mode was
checked in the decoder. The runs do not cover CPL3 alignment checks,
AVX10-only profiles or every combination of floating-point inputs.
No independent formal proof was run.
