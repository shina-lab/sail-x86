# Variable shifts, bit selection, ternary logic and mask tests

The seven entries cover 70 [indexed encodings](instruction-forms.tsv).
References are Intel SDM Vol. 2C revision 093 and AMD APM Vol. 4
revision 3.27. The isolated tests used the model, generated header
and libraries from `7a429ad2`. APM PDF pages in this range equal
the printed page plus 2068.

## VPSHUFBITQMB

SDM pp. 5-634–635 rows 1–3, APM pp. 1621–1622. EVEX.66.0F38.W0
8F /r uses AVX512_BITALG and selects 16, 32 or 64 bits. In
[avx_vpshufbitqmb](../model/insn_evex_perm.sail), each index byte
in ModRM.r/m selects a bit in the corresponding qword of the
EVEX.vvvv source. Only bits 5:0 of the byte participate. The
tests alternate bit 0 and bit 63 across neighboring qwords and
vary the unused high bits. A mask bit suppresses one index byte,
including at a page boundary. The [earlier review](review-horizontal.md)
also covers that access width.

## Variable shifts

These 37 rows use prefix 66 and map 0F38. VEX forms require AVX2
and encode 128 or 256 bits. W0 selects dwords and W1 qwords.
VEX.46 with W1 raises #UD. Each EVEX group of three rows gives
128, 256 and 512 bits in order. Word operations use W1 and
AVX512BW. Dword and qword forms use W0 and W1 with AVX512F.

| SDM pages | VEX rows | EVEX W, D, Q rows | Opcodes W, D, Q | APM pp. for W, D, Q |
| --- | --- | --- | --- | --- |
| 5-636–640 VPSLLV | 1–4 D/Q twice | 5–7, 8–10, 11–13 | 12, 47, 47 | 1627–28, 1623–24, 1625–26 |
| 5-641–645 VPSRAV | 1–2 D | 3–5, 6–8, 9–11 | 11, 46, 46 | 1635–36, 1631–32, 1633–34 |
| 5-646–650 VPSRLV | 1–4 D/Q twice | 5–7, 8–10, 11–13 | 10, 45, 45 | 1641–42, 1637–38, 1639–40 |

Both [VEX](../model/insn_vex_arith.sail) and
[EVEX](../model/insn_evex_arith.sail) dispatch to PB_Sll,
PB_Sra or PB_Srl. [packed_shift_count](../model/insn_simd.sail)
compares the full unsigned element with the width by subtracting
in one extra bit. It clamps oversized counts before narrowing.
Logical shifts then give zero, arithmetic right shifts sign-fill.
Tests include the element width, width minus one, 100h, the top
bit alone and all ones. APM pp. 1633 and 1635 refer to a dword
when describing sign-fill for qword and word operations.
Measurements confirm the actual element size.

Both hosts agreed with the full high qword clearing for VPSLLVQ
([SDM-630](intel-sdm-issues.md#sdm-630)), full-width VPSRAV counts
([SDM-631](intel-sdm-issues.md#sdm-631)) and per-element masking
([SDM-632](intel-sdm-issues.md#sdm-632)). Dword and qword forms
allow broadcasts at each EVEX length. Word forms reject them
([SDM-633](intel-sdm-issues.md#sdm-633),
[SDM-634](intel-sdm-issues.md#sdm-634)). Several intrinsic labels
use the wrong element width ([SDM-635](intel-sdm-issues.md#sdm-635)).

## VPTERNLOGD and VPTERNLOGQ

SDM pp. 5-651–653, APM pp. 1643–1646. EVEX.66.0F3A 25 /r ib
requires AVX512F. Rows 1–3 use W0 with dword masking, rows 4–6
use W1 with qword masking. All six read the old destination.
[vpternlog](../model/insn_evex_imm.sail) forms an immediate index
from the old destination bit, EVEX.vvvv bit and ModRM.r/m bit,
in decreasing significance. The mask and broadcast unit is
independent of the bit operation.

[The system test](../system-emu/tests/test-basic.cpp) used bytes
F0h, CCh and AAh to exercise indices 0–7 within every byte.
All 1,536 immediate and encoding combinations produced the
immediate in every active byte and zero above VL. The SDM prose
describes a fixed 512-bit operation ([SDM-636](intel-sdm-issues.md#sdm-636)).
An independent evaluation of Tables 5-1 and 5-2 found two
missing conditional separators ([SDM-639](intel-sdm-issues.md#sdm-639)).
All 256 expressions agreed after inserting them.

## VPTESTM and VPTESTNM

SDM pp. 5-654–656 use 66 and pp. 5-657–660 use F3, both in
EVEX map 0F38. Each entry has four groups of three lengths.
The [mask helper](../model/insn_evex_arith.sail) tests the AND
of each pair of elements for nonzero, inverts that one-bit
result for F3 and applies the old input mask.

| Rows | Size | Opcode | W | Feature | APM pp. M and NM |
| --- | --- | --- | --- | --- | --- |
| 1–3 | byte | 26 | 0 | AVX512BW | 1647–48 and 1655–56 |
| 4–6 | word | 26 | 1 | AVX512BW | 1653–54 and 1661–62 |
| 7–9 | dword | 27 | 0 | AVX512F | 1649–50 and 1657–58 |
| 10–12 | qword | 27 | 1 | AVX512F | 1651–52 and 1659–60 |

VPTESTNMD writes one mask bit per broadcast comparison
([SDM-637](intel-sdm-issues.md#sdm-637)). An active element with
both inputs equal to 1 gives zero for VPTESTNM even though a
bitwise NAND is nonzero ([SDM-638](intel-sdm-issues.md#sdm-638)).
With K1 serving as both source mask and destination, hardware
and model agreed on the new value including cleared upper bits.

## Common checks and results

The [EVEX form table](../model/insn_evex_forms.sail) requires
AVX512VL at short lengths. AVX512BW implies AVX512F in the
tested profiles, including the 512-bit VPTESTNMB/W rows which
name both in the SDM. The model's profiles advertise AVX and
AVX2 together. VEX uses exception type 4, EVEX type E4 with
broadcast restricted to dwords and qwords. All preserve RFLAGS
and MXCSR. Mask destinations zero inactive and excess bits
and reserve EVEX.z. Vector destinations clear above VL and
support EVEX merge and zero masking below VL.

* [Packed bit masks, Variable shifts and Ternary logic](../kvm/kvm-tests-avx-shift.cpp)
  passed 5,088 KVM comparisons on each of the AMD Ryzen Threadripper
  7980X and Intel Xeon Platinum 8562Y+. The tests exercise 32-bit
  compatibility and 64-bit code, unaligned and split-page memory,
  disp8 scaling, mask aliases, reserved encodings and disabled
  OSXSAVE or incomplete XCR0. Isolated runs selecting the same
  mnemonics and modes, including existing page tests and automatic
  variants, passed 20,212 cases on each host.
* [The 16-bit suite](../kvm/test-vm86.cpp) uses the same
  [70 encodings](../kvm/packed-bit-ops.h). Register, [DI] and legal
  broadcast operands passed 704 comparisons per host with both
  initial fills. Protected mode executed each operation and VM86
  raised #UD. Model-only runs passed all 704 cases per host.
* The direct system-model test also checked feature absence and
  broadcast mask results. Nine additional native probes per host
  confirmed high-qword clearing, sign extension, dword and
  qword broadcasts and aliased mask writes.

No Sail correction or change to undefined-value handling was
needed. No comparisons were relaxed. AVX10.1, real-mode hardware,
CPL 3 alignment exceptions and artificial feature combinations
outside the modeled profiles remain outside this review.
