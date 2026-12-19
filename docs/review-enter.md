# ENTER, ERETS, ERETU and EXTRACTPS

Checked Intel SDM 093 Vol. 2A pp. 3-295–306 and AMD APM 4.11. The
11 forms in the [index](instruction-forms.tsv) use the encodings below.
Counts are focused KVM comparisons per host, including both register
fills, on a Ryzen Threadripper 7980X and a Xeon Platinum 8562Y+.

| SDM | Opcode | Forms | APM section | 32/64-bit | Protected 16-bit and VM86 |
| --- | --- | --- | --- | ---: | ---: |
| 3-295 | C8 iw ib | ENTERW, ENTERD, ENTERQ | Vol. 3 pp. 182–183 | 112 | 60 |
| 3-298 | F2 0F 01 CA | ERETS | CLAC, Vol. 3 p. 381 and Table A-8 | 8 | 4 |
| 3-301 | F3 0F 01 CA | ERETU | CLAC, Vol. 3 p. 381 and Table A-8 | 8 | 4 |
| 3-305 | 66 0F 3A 17 /r ib | legacy, VEX.128, EVEX.128, each W0/W1 | Vol. 4 pp. 170–171 | 260 | 36 |

## ENTER

All three SDM rows describe the same [C8 handler](../model/insn_dispatch.sail).
The first two specialize the nesting byte to 0 and 1. The general case
uses its low five bits. The local storage size is an unsigned imm16.
[Operand size](../model/operands.sail) selects the width of the pushed
and copied frame pointers. CS.D and 66h choose word or dword outside
64-bit mode. In 64-bit mode the default is qword, 66h selects word,
and REX.W selects qword. There is no dword form in 64-bit mode.

[Stack addressing](../model/mem.sail) separately uses SS.B outside
64-bit mode and RSP in 64-bit mode, independent of 67h. The first push
saves the old frame pointer. Its post-push stack pointer supplies the
new frame pointer. For a nonzero level n, the remaining n pushes copy
n−1 outer pointers in descending order through SS and then save the
new frame pointer. With a word operand only BP changes, including bit 0.
Allocation subtracts from the stack-address-sized pointer. See
[SDM-65](intel-sdm-issues.md#sdm-65) for the inconsistent widths in
the SDM pseudocode. Flags are preserved.

The new [ENTER cases](../kvm/kvm-tests-baseline.cpp) cover levels
0, 1, 2, 31, 32, 33, 34 and FFh, distinct and overlapping frames,
odd frame pointers, 67h, LOCK #UD and faults during display reads
and allocation. The final stack pointer receives a write check of
one operand width without a store (APM p. 183). A failing check
preserves the original registers and leaves earlier pushes in memory
on both hosts. The model commits the frame pointer last and restores
the stack pointer on a fault. A noncanonical display address gives #SS.
The [16-bit cases](../kvm/test-vm86.cpp) also exercise a nonzero SS
base and a 16-bit stack with nonzero ESP[31:16]. They cross the
segment limit on the first push, an outer-frame read and the final
write check, and distinguish wrapping SP from subtracting into ESP.

## ERETS and ERETU

The SDM has one operandless 64-bit form each, for returns to CPL0
and CPL3 respectively. Both require CR4.FRED and CPL0. With FRED
disabled Intel raises #UD before reading the stack. See
[SDM-66](intel-sdm-issues.md#sdm-66) for the mode table and stack
checks. FRED-enabled transitions are outside the model. The frame,
descriptor, shadow-stack and event-state restoration paths were
neither implemented nor exercised.

The APM has no FRED forms. Its 0F 01 /1 table assigns CA to CLAC.
On this AMD host both prefixes still clear AC at CPL0 with SMAP.
The [vendor check](../model/insn_baseline.sail) rejects the prefixes
on Intel and applies CLAC's privilege and feature checks on AMD.
[Tests](../kvm/kvm-tests-exception.cpp) set AC, compare the other
flags and cover both prefixes with and without LOCK in 64-bit and
compatibility modes. LOCK raises #UD. Both hosts also give #UD at
CPL3 in 16-bit protected mode and in VM86. The 32-bit AMD aliases
execute even though iced-x86 1.21.0 rejects those byte strings.

## EXTRACTPS

[Legacy](../model/insn_sse_fp.sail), [VEX](../model/insn_vex_imm.sail)
and [EVEX](../model/insn_evex_imm.sail) select dword imm8[1:0] in
the ModR/M.reg XMM source and write it to ModR/M.r/m. The register
destination receives a dword, zeroing bits 63:32 in 64-bit mode.
A memory destination always takes four bytes, including the EVEX
disp8 scale. W does not affect the result. The index separates the
64-bit W1 spellings. Both hosts also accept VEX.W1 and EVEX.W1 in
compatibility mode. No flags or MXCSR bits change.

The prefixes require SSE4.1, AVX or AVX512F respectively. The EVEX
form has no 512-bit sibling and requires no AVX512VL. The
[form table](../model/insn_evex_forms.sail) requires 128 bits and
forbids masking and broadcast. See [SDM-67](intel-sdm-issues.md#sdm-67)
for VEX.L. The [tests](../kvm/kvm-tests-avx-mov.cpp) check all lanes
using FCh–FFh, including a signaling NaN and subnormal with exceptions
unmasked, register zero extension, unaligned stores, page crossings,
compressed displacement, disabled OSFXSR or XCR0 state, wrong vector
length, vvvv, V' and opmask bits. The 16-bit runner checks both sides
of the SS limit for all three prefixes. Only legacy SSE runs in VM86.

One reserved encoding distinguishes the hosts. With EDI unmapped,
`62 F3 7D 00 17 0F 00` in compatibility mode raises #UD on Intel.
Zen 4 ignores the zero V' and raises #PF on the store despite APM
Vol. 4 §3.2.4 p. 1880 specifying #UD. The [EVEX decoder](../model/insn_evex_dispatch.sail)
already models this difference. The tests require each exact vector.

## Limits

Each host passed all 388 focused 32/64-bit comparisons and all 104
16-bit comparisons. The 32-bit runner uses compatibility mode. Real
mode was checked by inspection of the shared paths. The tests do not
cover every prefix combination, alignment-check exceptions at CPL3,
every paging permission, or all feature profiles. No formal proof
was attempted.
