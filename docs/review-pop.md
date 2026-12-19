# POP, POPA, POPCNT and POPF

| SDM Vol. 2B | Rows | Indexed forms | APM Vol. 3 | Operation |
| --- | --- | ---: | --- | --- |
| 4-398 POP | 1–6 | 6 | 285–286 | 8F /0 r/m and 58h–5Fh register, word through qword |
| 4-398 POP | 7–9 | 6 | 285–286 | 1Fh DS, 07h ES, 17h SS, word or dword |
| 4-398 POP | 10–15 | 6 | 286 | 0F A1 FS and 0F A9 GS, word through qword |
| 4-403 POPA/POPAD | 1–2 | 2 | 287 | 61h, eight word or dword slots |
| 4-405 POPCNT | 1–3 | 3 | 288–289 | F3 0F B8 /r, word through qword |
| 4-407 POPF/POPFD/POPFQ | 1–3 | 3 | 290–292 | 9Dh, word through qword |

## Stack and destination

[Operand size](../model/operands.sail) and
[stack address size](../model/mem.sail) are independent.
CS.D selects word or dword by default outside 64-bit mode.
66h switches between them. In 64-bit mode POP and POPF default
to qword and support word with 66h. REX.W takes precedence
over 66h. The stack pointer is SP or ESP according to SS.B,
always RSP in 64-bit mode. The address-size override affects
only the explicit memory operand. Each slot advances the stack
pointer by the operand size in bytes at the stack address size.
The stack segment supplies the implicit source. POP, POPA and
POPCNT fault before changing flags. POP and POPA preserve all
flags on success.

[Dispatch](../model/insn_dispatch.sail) uses [REX.B](intel-sdm-issues.md#sdm-216)
for both register encodings, including 8F /0 with mod = 3.
The destination write follows the increment even when the
destination itself is SP, ESP or RSP. A word write preserves
higher bits. In compatibility mode the high dword of a GPR
written with a dword is undefined.

The previous memory path popped the value before fetching the
SIB and displacement. With 13 copies of 36h before `8F 04 24`
or `8F 47 24` and an unmapped stack it raised #PF. Both CPUs
raised #GP(0) because the last byte exceeds the 15-byte limit.
The [decoder](../model/insn_modrm.sail) now consumes the address
bytes before the stack read. It adds the change in SP only for
a SIB with an actual stack pointer base. REX.B selects R12 for
the same base field and gets no adjustment. The stack read still
precedes the destination access. [Fault handling](../model/fetch_execute.sail)
restores the original stack pointer on a failed store.

With SS.B clear and a word POP to [ESP] starting at FFFEh,
both hosts use offset zero for the write. Starting at 1FFFEh
gives offset 10000h and #SS(0) with a FFFFh limit. The tests set
ESP explicitly in the 16-bit code, since IRETD into a protected
16-bit stack does not supply the high half used by this test.

## Segment registers

64-bit mode rejects POP DS, ES and SS. POP CS has no encoding.
The [shared loader](review-mov.md#data-transfers) performs
[privilege checks](intel-sdm-issues.md#sdm-218) and tests presence
after reading the selector. #GP covers invalid selectors and
a null SS. A valid non-present selector causes #SS for SS and
#NP for a data register. POP SS also establishes the one-instruction
interrupt and debug shadow.

[Boundary tests](intel-sdm-issues.md#sdm-217) exposed the
difference between the slot size and access width. Intel reads
only the selector, including for qword FS and GS. AMD reads
the whole slot. With two bytes mapped, a valid selector and an
unmapped next page, the wide forms therefore succeed on Intel
and raise #PF on AMD. A zero selector for SS reaches #GP(0)
instead on Intel. With one byte mapped both get #PF. The same
widths apply to the SS limit in protected and virtual-8086 code.

The inverse PUSH Sreg had a related defect. For a dword slot the
model wrote an undefined upper word, which still checked write
permission for all four bytes. SDM p. 4-522 allows a word store.
On Intel the upper two bytes retained A5A5h in a marked slot and
two writable bytes sufficed at a page or SS limit. AMD writes
four bytes with the selector zero-extended. Qword PUSH FS and GS
store eight bytes on both. The common helpers now take separate
access and slot sizes. The wider PUSH family is reviewed separately.

## POPA and POPCNT

POPA rejects 64-bit mode. It reads DI, SI, BP, the discarded
SP image, BX, DX, CX and AX in order, or their dword counterparts.
[A data breakpoint](intel-sdm-issues.md#sdm-219) on any of the
eight slots traps on both CPUs, including the fourth. Each read
checks the stack separately. A fault can leave earlier registers
loaded and restores the starting stack pointer. SP can wrap
between reads on a 16-bit stack. A read spanning FFFFh faults
with #SS even in the discarded slot.

[POPCNT](../model/insn_baseline.sail) requires F3 and
CPUID.1:ECX[23]. It uses the ordinary integer widths, including
a dword default in 64-bit mode. The count replaces the register
destination after the source read. OF, SF, AF, CF and PF clear.
[ZF](intel-sdm-issues.md#sdm-220) reports whether the input was
zero. The other flags are preserved. The [helper](../model/branchless.sail)
sums adjacent fields with masks and shifts, without branching on
the value.

`python3 proofs/check-popcnt.py` extracts the model's count and
zero helpers. [The proof](../proofs/check-popcnt.py) compares the
count on a zero-extended source with an integer sum of individual
bits and compares the zero test with equality to zero. Z3 returned
unsat for each counterexample query at 16, 32 and 64 bits. This
covers the two pure computations for every input. The decoder,
register writes and exceptions are outside this proof.

## POPF

The [flag writer](../model/rflags.sail) updates CF, PF, AF, ZF,
SF, TF, DF, OF and NT. A word pop leaves AC and ID intact. A
dword or qword pop can update them. Only CPL 0 can change IOPL.
[IF follows the stack](intel-sdm-issues.md#sdm-221) at CPL ≤
the old IOPL. The comparison uses the resulting IOPL, which
gives the same result because a change is possible only at
CPL 0. RF clears, VM and VIP stay unchanged and reserved bits
keep their fixed values. TF is sampled before the instruction.

In virtual-8086 mode IOPL 3 permits both widths. With lower
IOPL only a word pop with CR4.VME set may proceed. A stacked
TF or a stacked IF with VIP set then raises #GP(0). Otherwise
the stacked IF goes to VIF and IF is preserved. VIF remains
unchanged on the ordinary path. CR4.PVI does not redirect POPF.

## Exceptions and comparisons

With at most 15 bytes, LOCK raises #UD for all four headings.
Stack and explicit memory accesses check segment limits or
canonicality before paging. An invalid stack address raises #SS(0), a non-stack
address #GP(0). POP to memory checks write permission and #PF
reports the failing access. CPL 3 alignment checking remains
a shared gap. Both hosts advertise POPCNT, so its absent-feature
check was reviewed in source. The comparisons use KVM on Zen 4
and Emerald Rapids and do not cover every older CPU's choice of
selector width or 16-bit wrapping behavior.

The first boundary probes exposed 14 Intel POP differences in
88 cases and 36 Intel PUSH differences in 144 cases. The same
probes on AMD passed. In protected 16-bit and virtual-8086 modes
the first POP and POPA sweep had 40 Intel differences in 360
cases, all on segment pops. The PUSH sweep had 72 Intel differences
in 192. Both sweeps passed on AMD. The overlong memory POP tests
then exposed eight differences on each host.

After the fixes [Pop segment and Pop operands](../kvm/kvm-tests-baseline.cpp)
passed 246 and 332 cases per CPU respectively. All 70 Compat
segment push/pop and 16 Compat PUSHA/POPA tests passed per host.
The [16-bit monitor](../kvm/test-vm86.cpp) reran the 360- and
192-case sweeps successfully, including every starting offset
from one whole POPA frame below the limit through SP = 0. The
combined run with the permanent 16-bit cases, VME tests and
the [MOV checks](review-mov.md#execution-evidence) passed
838 cases on AMD and 842 on Intel. The extra four were enabled
MOVDIR64B alignment tests. The [system tests](../system-emu/tests/test-basic.cpp)
passed 138 cases on each host, including real-mode segment
pushes and pops and the 16- and 32-bit POPA frames.

A later prefix sweep exposed two additional Intel mismatches
when LOCK preceded a POP that needed a sixteenth byte for a SIB
or displacement. Both hosts fetch all destination bytes before
rejecting LOCK. With the stack unmapped, a 15-byte encoding
raised #UD and 16- and 17-byte encodings raised #GP(0). Adding
the register, SIB and disp8 cases in 64-bit and compatibility
code exposed 20 failures in 368 `Pop operands` cases per CPU
before the fix. All 368 then passed on each host.
