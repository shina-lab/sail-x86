# Conditional moves and integer comparisons

The row numbers below refer to Intel SDM revision 093, Vol. 2A. AMD
references use APM 4.11, Vol. 3. The [form index](instruction-forms.tsv)
distinguishes operand widths and the two CMP operand orders. The
[comparison tests](../kvm/kvm-tests-misc.cpp) check all arithmetic flags
on success and on faults. Neither CMOVcc nor CMP has undefined arithmetic
flags.

## CMOVcc

SDM pp. 3-157–160 and APM pp. 158–161 (PDF 1485–1488) agree on all
30 names. The 90 SDM rows reduce to 16 conditions at three widths.
The low nibble of 0F 40–4F indexes the condition vector in
[eval_cc](../model/rflags.sail). Each odd opcode inverts the preceding
even condition. The same helper serves Jcc and SETcc.

| Nibble | Even suffixes | Odd suffixes | Even condition |
| --- | --- | --- | --- |
| 0/1 | O | NO | OF |
| 2/3 | B, C, NAE | AE, NB, NC | CF |
| 4/5 | E, Z | NE, NZ | ZF |
| 6/7 | BE, NA | A, NBE | CF or ZF |
| 8/9 | S | NS | SF |
| A/B | P, PE | NP, PO | PF |
| C/D | L, NGE | GE, NL | SF differs from OF |
| E/F | LE, NG | G, NLE | ZF or SF differs from OF |

The baseline profile advertises CPUID.01H:EDX[15].
[dispatch_2byte_gpr](../model/insn_baseline.sail) reads ModR/M.r/m
unconditionally. [blend](../model/branchless.sail) selects that source
or the original ModR/M.reg value using a replicated bit. The write
preserves the upper bits of a word destination and clears bits 63:32
of a dword destination in 64-bit mode, even on a false condition. REX.W
selects a qword. The source read can fault before any destination change.
RFLAGS are preserved. See [SDM-29](intel-sdm-issues.md#sdm-29) for CMOVG.

On a false dword CMOV, the SDM operation on p. 3-159 explicitly clears
the high dword whenever IA-32e mode is active. That includes compatibility
mode. The APM mentions the clearing in 64-bit mode. Ordinary dword writes
leave the high dword undefined outside 64-bit mode (SDM Vol. 1 §3.4.1.1
and APM Vol. 1 §3.4.5). Previously, even a false compatibility-mode CMOV
used that ordinary [write](../model/regs.sail). Now the model selects
between the zero-extended old low dword and the usual result of a taken
move, using a mask. The condition still introduces no branch. CMPXCHG
and CMPXCHG8B already select after extension, preserving each untouched
register. Neither has the false CMOV rule.

## CMP

SDM pp. 3-161–162 and APM pp. 162–164 (PDF 1489–1491) give 19 forms.
[dispatch_alu_opcode](../model/insn_dispatch.sail) decodes rows 1–4
(3C/3D, accumulator first), 12–15 (38/39, r/m first) and 16–19
(3A/3B, register first). Rows 5–11 use group 1 digit 7. Opcode 80 takes
a byte, 81 a word or dword, and 83 a sign-extended byte. At 64 bits
3D and 81 sign-extend the dword. Also checked the non-64-bit Group 1
alias `CMP_RM8_IMM8_82`, and the change from DH/BH to SIL/DIL with REX.

[alu_compute](../model/insn_alu.sail) computes operand one minus operand
two and disables writeback. As for SUB, [update_flags_sub](../model/rflags.sail)
uses the wide and low-nibble borrows for CF and AF. OF requires opposite
input signs and a result sign different from operand one. The result
supplies SF, ZF and even parity of the low byte. All memory forms use
read access, including the apparent destination. The #PF tests check
the error code for read intent. See [SDM-30](intel-sdm-issues.md#sdm-30)
for LOCK.

## CMPccXADD

The 32 forms in [SDM Vol. 2A pp. 3-163–167](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=281)
use VEX.128.66.0F38 E0–EF. W selects 32 or 64 bits. The APM
has no corresponding entry. [CPUID.7.1:EAX[7]](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=469)
selects this instruction independently of AVX. The [profiles](../model/regs.sail)
clear the feature through v4 and set it in `enable_features_all`.
The [CPUID implementation](../model/insn_baseline.sail) also reports
subleaf 1 when this is its only feature. The [KVM harness](../kvm/kvm-harness.cpp)
requires the bit in both the host and the configured guest.

The [decoder](../model/insn_vex_dispatch.sail) requires 64-bit mode
and memory. The [Type 14 table](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=66)
gives #UD for a missing feature, an unsupported mode, and LOCK,
REX, F2, F3 or 66 preceding VEX. Only the instruction bytes are
needed for these checks. These GPR operations need no SIMD state
and incur no #NM for TS. See [SDM-31](intel-sdm-issues.md#sdm-31).

The low nibble selects the same condition as CMOVcc. The operation
compares old memory minus ModR/M.reg, updating CF, PF, AF, ZF, SF
and OF. [eval_cc](../model/rflags.sail) and [blend](../model/branchless.sail)
select the sum with VEX.vvvv or the original value without a
data-dependent branch. Both cases write memory. ModR/M.reg receives
the old memory value, zero-extended for a dword. The effective
address and both inputs are read before writeback, even when all
three use the same register. See [SDM-791](intel-sdm-issues.md#sdm-791).
The model checks write permission before modifying flags. It does
not model bus locking or interprocessor atomicity.

Noncanonical SS and other addresses cause #SS and #GP respectively.
A dword or qword requires natural alignment when CPL=3, CR0.AM=1
and RFLAGS.AC=1 (SDM Vol. 3A Table 7-7). The model checks this
after forming the linear address and before paging. Table 7-2
does not specify priority between execution-time #AC and #PF.
For this choice we tested the related locked XADD on each host
at CPL3 with unaligned addresses in a mapped page, in an inaccessible
page and straddling the two. With AC enabled all three cases took
#AC. Clearing AC gave success, #PF and #PF respectively. This is
indirect evidence for the choice. Neither host can run an enabled
CMPccXADD. Split-lock detection is outside this test.

The [system tests](../system-emu/tests/test-basic.cpp) exercise all
32 forms against six operand pairs each, checking both outcomes
of each condition, every arithmetic flag and the high dword next to
a 32-bit memory operand. No arithmetic flag is undefined.
They also check extended and aliased registers, 67h addressing,
CPUID, operation with TS and EM set and OSXSAVE disabled, rejected
encodings and modes, noncanonical addresses, alignment and page
faults. A false CMPZXADD against a read-only page must still report
a write fault with the original comparison register, memory and ZF.

In the repeat runs, CPUID.7.1:EAX was 00000020H on Threadripper and
00001C30H on Xeon, with identical host and guest values. Both leave
bit 7 clear. All 138 [CMPccXADD cases](../kvm/kvm-tests-misc.cpp)
passed on each CPU. The 128 width and mode cases check #UD ahead of
a data page fault. Ten more cases cover ModR/M.mod=3, L=1, explicit
LOCK and noncanonical addresses via DS and SS. The isolated template
variants passed 12,213/12,213 on AMD and 11,910/11,910 on Intel,
including other instructions from the same file.

Both machines passed 169/169 system tests in `system_test_basic`,
including the synthetic CMPccXADD configuration and VINSERT
alignment controls. The [16-bit comparison](../kvm/test-vm86.cpp)
also passed on each, with four CMPOXADD #UD cases in VM86 and
protected mode and 168 VINSERT cases exercising the shared alignment
check. Executing the enabled forms on a supporting processor remains
a hardware coverage gap.

## Evidence and limits

On both the AMD Ryzen Threadripper 7980X and Intel Xeon Platinum 8562Y+
the original focused KVM runs passed all 1,858 cases. They comprise
1,032 in 64-bit mode, 694 in compatibility mode, four mode transitions and
128 feature-absence checks for CMPccXADD. With either vendor setting,
iced-x86 identified all 221 applicable CMOVcc and CMP combinations of
form, mode and operand kind plus 32 rejected CMPccXADD forms in each
fill. This count includes the 82 /7 alias.

The KVM categories `Compare long mode` and `Compare compatibility`
cover register and memory sources for every applicable form, both
initial fills and every assignment to the flags each CMOV condition
reads. Moving the last source byte onto an unmapped page checks the
unconditional read. Additional cases check LOCK before an operand
fault and #SS versus #GP on noncanonical addresses. The 64-bit-mode
tests include 16-, 32- and 64-bit CMOV and 8- through 64-bit CMP.
Compatibility uses CS.D = 1 and omits qwords. The harness normally
excludes bits 63:32 of RAX–RDI in this mode. The `Compare transition`
cases start in 64-bit mode and enter compatibility mode with RETFQ to
compare all 64 bits of RAX. Both CPUs preserved the upper bits after a
false word CMOVE and cleared the upper dword after a false dword CMOVE.
The old generated C++ code chose zero for an undefined high dword, so
the difference surfaced only in symbolic execution.

The [16-bit tests](../kvm/test-vm86.cpp) passed 380 cases per CPU in
protected and virtual-8086 modes with CS.D = 0. In both modes, the
91 applicable register and memory forms use either the default operand
size or 66h. The memory forms read at SS:FFFCh. Additional tests
check #SS on an overrun, including on a false CMOVE, and #UD on
LOCK CMP and CMPOXADD.

[compare_and_move_16](../system-emu/tests/test-basic.cpp) checks CS.D = 0
in real mode. Comparing 8000h with 1 sets OF, AF and PF. Both CMOVL
and CMOVA take their sources from the end of DS. False CMOVB must
fault across the DS or SS limit. LOCK CMP faults before a DS limit
violation. Real mode was checked on the model only.
CPL3 alignment checking (#AC) remains unmodeled.

A separate one-off Isla check extracted the CMOVcc assignment and
`eval_cc`, `blend` and GPR accessors. It supplied symbolic values for two
fixed registers and the six arithmetic flags. The previous assignment
failed the false CMOVE check. With the correction, all 176 condition,
width and processor mode combinations agreed with the table above,
including the preserved source, flags and defined destination bits.
A second check of `alu_compute(ALU_CMP, ...)` at all four widths verified
the disabled writeback and all six flags using widened signed
subtraction, unsigned comparisons and a parity loop. These local checks
bypassed decode, memory and exceptions.
