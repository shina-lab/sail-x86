# String moves, extensions, packed differences and unsigned products

The 28 [form keys](instruction-forms.tsv) cover six headings in Intel
SDM 093 Vol. 2B. AMD pages below refer to APM 4.11. The MOVSD here
is the string copy, separate from the scalar SIMD instruction on 4-108.

| SDM pages | APM volume and pages | Combined PDF | Forms |
| --- | --- | --- | --- |
| 4-104–107 | 3 pp. 259–260 | 1586–1587 | MOVS, 4 |
| 4-120–121 | 3 pp. 261–262 | 1588–1589 | MOVSX and MOVSXD, 9 |
| 4-130–131 | 3 p. 263 | 1590 | MOVZX, 6 |
| 4-132–139 | 4 pp. 351–355 | 2419–2423 | MPSADBW and VMPSADBW, 3 |
| 4-140–141 | 3 pp. 264–265 | 1591–1592 | MUL, 4 |
| 4-152–153 | 3 pp. 266–267 | 1593–1594 | MULX, 2 |

## MOVS

Rows 1–4 and 5–8 are aliases. A4 copies a byte and A5 copies a
word, dword or, with REX.W, qword. Both spellings encode the same
implicit addresses. [exec_movs](../model/insn_dispatch.sail) reads
DS:(E/R)SI with a possible segment override and writes ES:(E/R)DI.
The source read precedes the write. DF selects a positive or negative
step of the element size by arithmetic. The address size determines
which bits of both indices are updated. No flags change.

The `MOVS index` cases include both directions, 67h, FS on the
source only, overlapping REP copies and a fault on the second
iteration. The count and indices reflect completed copies only.
Existing [REP tests](../kvm/kvm-tests-baseline.cpp) include count
zero. For REP with 32-bit addresses in 64-bit code, `exec_rep` clears
the high halves of RCX, RSI and RDI up front on Intel. AMD retains
them until an iteration succeeds. A single MOVS leaves both indices
unchanged on fault. An unmapped source takes #PF before a noncanonical
destination. For a noncanonical source with 36h in 64-bit code both
CPUs take #GP before a destination #PF. In 16-bit code, exceeding an
SS source limit raises #SS and exceeding ES raises #GP. An element
ending exactly at FFFFh succeeds and the 16-bit index wraps.
See [SDM pointer updates](intel-sdm-issues.md#sdm-155).

## MOVSX, MOVSXD and MOVZX

[0F BE/BF and B6/B7](../model/insn_baseline.sail) read a byte or
word before sign or zero extension. A 16-bit write preserves the high
bits and a 32-bit write in 64-bit code clears them even after sign
extension. The byte register field selects AH through BH without REX
and SPL through DIL with REX. Both manuals list byte sources for
16/32/64-bit results and word sources for 32/64-bit results. Each
family has a further [word-copy key](intel-sdm-issues.md#sdm-156).
Both CPUs execute it and read only two bytes.

In 64-bit code [63 /r](../model/insn_dispatch.sail) copies a dword
by default and sign extends a dword with REX.W. Outside that mode
see [ARPL](review-arpl.md). For 66 63 /r Sail originally used the
destination width for the read. On Zen 4, KVM took #PF with two or
three mapped bytes left. Sail completed. A native check on the same
two hosts placed the operand one through six bytes before a protected
page. The AMD CPU required four bytes and the Intel CPU required two.
Both wrote only the low word, preserving the upper 48 bits. 66 0F BF
and 66 0F B7 needed two bytes on both hosts. The fix uses the CPU
vendor and operand size to choose the read width. No operand value
controls that choice.

The `Extend moves` cases pair page ends with crossings and cover
register overlap, a memory base overwritten by the result, AH, SPL,
R9B, signed limits and LOCK before a bad read. All flags are preserved.

## MPSADBW

The legacy 66 0F 3A 42 form needs SSE4.1. The VEX forms require
AVX for 128 bits and AVX2 for 256. Sail profiles exposing YMM support
advertise both. [mpsadbw](../model/insn_sse_int.sail) compares eight
sliding windows of four unsigned bytes in the first operand against
one fixed block in the second. Bit 2 chooses byte 0 or 4 as the
first start. Bits 1–0 select one of four dwords. Four absolute
differences sum to at most 1020 and fit in each result word.
[VMPSADBW](../model/insn_vex_imm.sail) repeats the calculation in the
upper lane using bits 5–3. Legacy reads the old destination and
preserves bits above 127. VEX takes source one from vvvv and clears
the destination above the vector length. Flags and MXCSR are unchanged.

`MPSADBW windows` exercises all selector combinations in each width,
ignored immediate bits and W, both VEX source aliases, and distinct
lane data. An unaligned legacy source with default MXCSR raises #GP.
VEX permits the same misalignment. A VEX load missing the last byte
raises #PF even when the selected dwords fit. See the
[SDM VEX.L discrepancy](intel-sdm-issues.md#sdm-157).

## MUL and MULX

[Group 3](../model/insn_groups.sail) reads the F6/F7 /4 operand
without requesting write access. AL times a byte yields AX. Wider
forms multiply AX, EAX or RAX and split the result between the
matching DX and AX registers. CF and OF both indicate a nonzero
upper half. Only SF, ZF, AF and PF are undefined after successful
MUL. On faults every flag is compared. Tests straddle the first
carry, square the maximum unsigned value and check AH, SPL and
[REX.B versus REX.R](intel-sdm-issues.md#sdm-158).

[BMI2 MULX](../model/insn_vex_arith.sail) reads EDX or RDX and the
r/m operand before writing the low half to VEX.vvvv and the high half
to ModRM.reg. A shared destination keeps the high half. W selects
64 bits only in 64-bit code. Other protected and compatibility
modes use 32 bits even with W set. L=1 raises #UD before a bad
memory read. All flags are preserved. `MUL and MULX` includes
overwriting both inputs in either order, using RDX for all operands,
overwriting a memory base and crossing a page for each source size.

## Evidence and limits

The [32- and 64-bit cases](../kvm/kvm-tests-encoding.cpp) use both
register backgrounds. The four categories above passed 1,128/1,128
on each CPU with the updated Sail source. Both iced-x86 decoder modes
identify normal inputs for all 46 applicable pairs of indexed form
and 32- or 64-bit code size. The [16-bit tests](../kvm/test-vm86.cpp)
cover protected and virtual-8086 code, both address sizes for MOVS,
memory extensions, all three MUL sizes, MULX with both W values and
the three packed-difference encodings. Virtual-8086 mode rejects
VEX with #UD. These 144 executions passed on each of the Threadripper
7980X and Xeon Platinum 8562Y+. See [integration results](review-runs.md)
for the complete suites. The MOVSXD change passed the all-module Sail
type check.

A separate real-mode KVM probe on each host passed 35 cases. These
included MOVS, MOVSX, MOVZX and MUL with both address sizes, the
maximum legacy MPSADBW sum of 1020, and #UD for 63h, LOCK MOVSB,
MULX and VMPSADBW. These were hardware checks against expected
outcomes. The real-mode Sail paths were inspected separately.

Native probes checked the MOVSXD access size and MUL register selection.
For each of the three MPSADBW encodings a further native test compared
all 256 immediates to scalar sums on 260 input pairs, including both
maximum-contrast directions, the KVM patterns and 257 pseudorandom
pairs. All 2,129,920 result words agreed on each CPU. These checks
sample two CPU models. Unavailable feature profiles were inspected
in Sail only. [CPL 3 alignment checks](review-mov.md#scalar-alignment-checks)
now cover MOVSX, MOVSXD and MOVZX at the source width. The other
instructions here were outside those checks. No exhaustive proof
of all products, byte patterns or competing faults is claimed.
