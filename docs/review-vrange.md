# VRANGE

Reviewed all eight indexed forms against SDM 093 Vol. 2C
pp. 5-661–673 and APM 4.11 Vol. 4 pp. 1667–1674.

| SDM | APM | Instruction | EVEX.66.0F3A | Elements | Memory bytes | Broadcast bytes |
| --- | --- | --- | --- | --- | --- | --- |
| 5-661 | 1667–1668 | VRANGEPD | W1 50 /r ib | 2, 4, 8 | 16, 32, 64 | 8 |
| 5-665 | 1669–1670 | VRANGEPS | W0 50 /r ib | 4, 8, 16 | 16, 32, 64 | 4 |
| 5-668 | 1671–1672 | VRANGESD | W1 51 /r ib | 1 | 8 | None |
| 5-671 | 1673–1674 | VRANGESS | W0 51 /r ib | 1 | 4 | None |

## Decode and operands

The [EVEX decoder](../model/insn_evex_forms.sail) requires AVX512DQ
and the usual AVX-512 state. Short packed forms also need AVX512VL.
The model does not advertise AVX10.1. ModRM.reg selects the
destination, vvvvv the first source and r/m the second source.
Every form has a [trailing byte](intel-sdm-issues.md#sdm-640).
Scalar LLIG accepts L'L=0, 1 and 2. Without SAE, L'L=3 is reserved
(APM Vol. 4 §3.2.4). Register EVEX.b requests SAE, implying VL=512
for packed operations. Memory EVEX.b broadcasts the scalar on
packed forms and raises #UD on scalar forms. The actual memory
size above scales disp8. Packed forms use exception type E2,
scalar forms E3.

[Execution](../model/insn_evex_imm.sail) merges or zeros inactive
elements. They contribute no memory access or arithmetic flags.
Only k[0] controls a scalar operation. Bits above that element
through bit 127 come from source one even when the low element
is masked. Bits above VL clear on success. The W1 scalar operation
writes a double, despite the APM p. 1671 reference to a single
precision result. See also [intrinsic types](intel-sdm-issues.md#sdm-641)
and [the scalar examples](intel-sdm-issues.md#sdm-642).

## Selection and exceptions

The [raw classifier](../model/insn_sse_fp.sail) passes zero for
its DAZ input. VRANGE needs the original classification because
`avx_range_elem` applies DAZ itself. A signaling NaN in either
input raises IE and supplies the quieted result, with source one
taking priority. This bypasses sign control. With no signaling
NaN, DAZ converts subnormals to signed zero. With DAZ clear,
a subnormal raises DE unless the other input is a quiet NaN.
A quiet NaN loses to a number and two quiet NaNs select the
first. Sign control still applies. FTZ has no separate effect
on the selection.

For two numbers, imm8[1:0] selects minimum, maximum, minimum
magnitude or maximum magnitude. Equal magnitudes with opposite
signs, including ±0, select the negative value for either
minimum and the positive value for either maximum. Sail orders
equal magnitudes using an inverted sign bit. The selected
magnitude gets the sign of source one, the selected sign, a
positive sign or a negative sign according to imm8[3:2].
The SDM [requires a zero upper nibble](intel-sdm-issues.md#sdm-643).
The tested processors and Sail ignored it for F6h versus 06h.
No result bits are designated undefined for the specified forms.

Without SAE, active exceptions accumulate in MXCSR. An unmasked
IE or DE raises #XM with the destination preserved when
CR4.OSXMMEXCPT is set. SAE suppresses both the status update
and the exception. RFLAGS are unchanged.

## Evidence and limits

`python3 proofs/check-vrange.py` extracts the live classifier,
ordering, blend and range functions and specializes their widths
for Sail's SMT backend. The [reference](../proofs/check-vrange.py)
uses unsigned magnitude thresholds and direct sign comparisons
from SDM Tables 5-21–23. For each precision, Z3 returned unsat
for any difference in output bits or requested exception flags
over both symbolic operands, imm8 and MXCSR. Separately disabling
DAZ for source one and suppressing IE in temporary copies each
gave a counterexample at both widths. The shared classifier's
[three VFPCLASS checks](../proofs/check-fpclass.py) still passed.
The lane proof stops before instruction masking, SAE, memory
access and fault delivery.

On both Threadripper 7980X and Xeon Platinum 8562Y+,
[the VRANGE tests](../kvm/kvm-tests-avx-special.cpp)
passed 2,080 direct comparisons and 2,320 variants per host.
Per register fill in 32- and 64-bit modes, decoding the
successful cases covered all eight register and memory forms,
six broadcasts and four SAE forms. Tests include all sixteen
control combinations, both DAZ states, signed ties, NaN
payloads, unmasked IE and DE in separate lanes, operand overlap,
disp8 addressing, suppression of masked page crossings and #PF
before an unmasked floating-point exception. The
[16-bit suite](../kvm/test-vm86.cpp) passed 216 VRANGE cases
per host across protected mode and VM86, testing segment
limits and VM86 #UD. These runs used the earlier VRANGE path
with the original raw classifier. The SMT checks used the
refactored classifier shared with VFPCLASS. No Sail change
or comparison exception was needed.
