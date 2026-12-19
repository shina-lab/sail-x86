# Scalar MOV, debug registers, MOVBE and direct stores

| SDM Vol. 2B | Rows | APM Vol. 3 | Operation |
| --- | --- | --- | --- |
| 4-28 MOV | 1–8 | 240–241 | 88h/89h store, 8Ah/8Bh load, byte through qword |
| 4-28 MOV | 9–13 | 240–242 | 8Ch read selector, 8Eh load selector |
| 4-28 MOV | 14–23 | 240–241 | A0h/A1h load and A2h/A3h store at an absolute offset |
| 4-28 MOV | 24–31 | 241 | B0h–BFh register immediate, C6h/C7h /0 r/m immediate |
| 4-35 MOV DR | 1–4 | 428–429 | 0F 21 read, 0F 23 write, dword or qword |
| 4-45 MOVBE | 1–6 | 243–244 | 0F 38 F0 load and F1 store, word through qword |
| 4-50 MOVDIR64B | 1 | 251–252 | 66 0F 38 F8, 16-, 32- or 64-bit destination offset |
| 4-52 MOVDIRI | 1–2 | 249–250 | NP 0F 38 F9, dword or qword |

## Data transfers

[Dispatch](../model/insn_dispatch.sail) distinguishes byte operations
from those using [operand size](../model/operands.sail). CS.D sets
the word or dword default outside 64-bit mode, which defaults to
dword. 66h selects the other size. REX.W selects qword. The
[register helpers](../model/regs.sail) switch high bytes to the
low bytes of SP, BP, SI and DI under any REX prefix. Byte and word
writes preserve other bits. Dword writes clear the high half in
64-bit mode and leave it undefined in compatibility mode.

The [ModR/M decoder](../model/insn_modrm.sail) uses REX.R and
REX.B to extend the reg and r/m register numbers. REX.B also
extends the B0h–BFh opcode register. Those immediates are full
width. C6h and C7h use an unextended /0 digit, and C7h takes a
word or dword. The qword form sign-extends its dword immediate.
The IP-relative base includes that immediate. A0h–A3h use DS by
default and fetch an offset at the address size, independently of
the transferred data. The two REX.W byte aliases still move AL.

8Ch and 8Eh use the unextended segment register field (0–5).
8Ch zero-extends register results to the operand size. 8Eh
uses the low word, rejects CS and starts the one-instruction
interrupt and debug shadow on a successful SS load. The
[memory operand is always two bytes](intel-sdm-issues.md#sdm-136).
The [descriptor checks](../model/mem.sail) distinguish real and
virtual-8086 segment bases from protected-mode descriptor loads.
They validate table bounds, type and privilege before presence.
A [privilege failure](intel-sdm-issues.md#sdm-137) raises #GP.
A valid non-present descriptor causes #NP for data registers or
#SS for SS. Null data selectors load without a lookup, so FS and
GS do not inherit GDT entry zero. In protected and compatibility
modes a memory access using a null data selector raises #GP(0).

A null SS is invalid outside 64-bit mode under protection and at
CPL 3. At CPL 0 a register or memory MOV of selectors 1, 2 and 3
succeeded on Zen 4 but raised #GP(0) on Emerald Rapids. The
shared loader previously applied the APM rule to both vendors.
It now also requires RPL = CPL on Intel, as in SDM p. 4-31.
The same helper serves LSS. Legacy POP SS has no 64-bit form.

Two selector rules depend on the processor profile.

* For 8Ch, SDM Vol. 2B p. 4-29 specifies zero extension on all
  Intel 64 processors. It leaves bits 31:16 undefined on Quark
  X1000, Pentium and earlier processors, outside this model.
  APM Vol. 3 p. 240 explicitly extends to 32 or 64 bits. With
  a dword destination in compatibility mode, bits 63:32 remain
  undefined under the general register-write rule.
* For a null load by 8Eh, APM Vol. 2 §4.5.1 p. 80 specifies a
  zero base and limit if CPUID.80000021H:EAX[6] is set. It calls
  both fields undefined when the bit is clear. The Threadripper
  returned 00062FCFh natively and KVM_GET_SUPPORTED_CPUID
  returned 18020367h. The guest setup leaves bit 6 set.
  The [exception for outer returns](review-control.md#data-segments-on-outer-returns)
  applies only to the implicit load during a CPL change.
  The [FS and GS readbacks](review-descriptors.md#lds-les-lfs-lgs-and-lss)
  also found a zero base on the Xeon. The model implements the
  clearing behavior, but its own extended CPUID range ends at
  80000008h. The AMD case with bit 6 clear remains unmodeled.

MOVBE requires CPUID.1:ECX[22] and a memory operand. The
[byte swap](../model/branchless.sail) concatenates bytes in
reverse order at the selected width, including the
[correct dword range](intel-sdm-issues.md#sdm-138). F2 selects
CRC32 and F3 is invalid. Data MOV, MOVBE and both direct stores
preserve flags. All instructions in this review reject LOCK.
A valid memory transfer checks segment rights and limits or
canonicality (#SS for SS, #GP otherwise) before paging. The
access type determines the #PF write bit. The alignment checks
below apply to scalar MOV and MOVBE. They leave the separate
direct-store paths unchanged.

## Scalar alignment checks

The [INS and OUTS controls](review-io.md#separating-interception-from-alignment)
exposed 56 missing #AC faults in 144 MOV comparisons per host.
The ordinary memory helpers perform segmentation and paging
without a natural-alignment check. SDM Vol. 2B pp. 4-30–31,
4-45–46, 4-120–121 and 4-130–131 and APM Vol. 3 pp. 242,
243–244 and 261–263 specify #AC for these scalar transfers.
The [MOV helpers](../model/insn_modrm.sail) check the linear
address against the memory width at CPL 3 with CR0.AM and
RFLAGS.AC set. Register operands, byte transfers and implicit
descriptor reads need no such check.

Segmentation and canonicality precede #AC. Both CPUs raised
#AC(0) before a data #PF for an unaligned word, dword or qword,
even when the first byte was inaccessible. For a segment load,
the two-byte selector read can raise #AC before the selector
itself would raise #GP. The alignment unit stays two bytes on
8Ch and 8Eh even with REX.W. A qword store with C7h checks
eight bytes despite its four-byte immediate.

A separate [monitor](../kvm/test-vm86.cpp) sweep used 16-bit
protected and virtual-8086 code, both register fills and both
AC settings with AM set. The segment base was 30000h with
limit FFFFh and the page at 31000h missing. Offsets were 1,
2, 4, FFFh, 1001h and FFFFh. Data transfers used byte, word
and dword operands. The selector tests used both operand sizes
and loaded 2Bh or FFFFh. MOVBE used words and dwords. MOVSX
and MOVZX extended a word to a dword.

| Group | Before, per host | After, per host |
|---|---:|---:|
| 88h–8Bh, A0h–A3h, C6h and C7h | 580/720 | 720/720 |
| 8Ch and 8Eh | 216/288 | 288/288 |
| MOVBE | 136/192 | 192/192 |
| MOVSX and MOVZX | 72/96 | 96/96 |

All 292 differences were #AC on KVM. Sail had completed 112
transfers and raised 176 page faults and four selector faults.

Native 64-bit probes used 21 encodings, two AC settings,
offsets 0, 1, 2, 4, 8, 4092, 4094, 4095, 4096, 4097 and 4098
with the second page protected, and 0100000000000001h.
They exercised 89h, 8Bh, C7h and both MOVBE directions at all
three widths, REX.W selector loads and stores, word MOVSX and
MOVZX, and MOVSXD with REX.W or 66h. All 504 outcomes on each
host matched the access widths. In particular, the [66 63
difference](review-extend.md#movsx-movsxd-and-movzx) applies
to #AC too. A word-aligned address ending in 2 gave #AC on
Zen 4 and completed on Emerald Rapids.

The [system regression](../system-emu/tests/test-basic.cpp)
`mov_alignment` failed on the old model. After the fix both
hosts passed 182/182 system basic tests and 990 focused KVM
comparisons. These covered Move operands (394), Extend moves
(320), baseline data movement (82), MOVBE (12), MOVSX/MOVSXD
(18), moffs (34), segment register stores (76) and compatibility
segment access (54). The [I/O control](review-io.md#separating-interception-from-alignment)
passed all 144 MOV comparisons.

## Direct stores

MOVDIRI requires CPUID.(7,0):ECX[27], a memory destination and
no mandatory prefix. It [stores four bytes](intel-sdm-issues.md#sdm-140)
even with CS.D clear, or eight with REX.W. MOVDIR64B requires
bit 28 and 66h. F2 and F3 on F8 select ENQCMD and ENQCMDS.
[The 64-byte copy](../model/insn_baseline.sail) reads the source
before checking the destination. Its register supplies an offset
at the address size. Only the source accepts a segment override.
The destination always uses ES. The APM p. 251 opcode row says
the register supplies 64 bits of data, contradicting the 64-byte
memory copy described above it.

The model initially checked the destination offset for alignment.
An [unaligned ES base](intel-sdm-issues.md#sdm-139) distinguished
this from the linear address in virtual-8086 mode. Both successful
and faulting cases were reversed on Intel. The fix uses the same
linear check as ENQCMD and ENQCMDS before translating the write.
This also prevents a misaligned physical store spanning two pages.
The model represents the architectural memory contents. These
comparisons do not check cache policy, write combining, weak
ordering, split transactions or interprocessor write atomicity.

## Debug registers

[0F 21h and 0F 23h](../model/insn_baseline.sail) ignore ModR/M.mod.
The r/m field selects a GPR with REX.B, without any SIB or
displacement. The reg field selects DR0–DR7. REX.R raises #UD,
as does DR4 or DR5 with CR4.DE set. Otherwise DR4 and DR5 alias
DR6 and DR7. A valid access needs CPL 0 (#GP otherwise). DR7.GD
faults before the transfer, setting DR6.BD and clearing GD.
Injected general-detect faults preserve the cleared RF seen
under KVM. Native faults save RF set.

66h and REX.W do not affect the width. It is 64 in 64-bit mode,
32 elsewhere. A dword write to a debug register clears the high
dword. AMD also clears the high dword of a GPR destination. Set
bits above bit 31 in a qword write to DR6 or DR7 cause #GP(0).
DR7 normally keeps FFFF23FFh and forces bit 10 high.
DR6 normally keeps E00Fh and forces FFFF0FF0h high. On success
[the arithmetic flags](../model/rflags.sail) are undefined on
Intel and preserved on AMD. Faults preserve them on both.

The same rule applies to MOV CR. SDM Vol. 2B pp. 4-33 and 4-35
leave OF, SF, ZF, AF, PF and CF undefined. All six remain Sail
`undefined` for Intel even though the Xeon preserved them in the
DR6 probe below. APM Vol. 3 pp. 426–428 lists no affected flags
and explicitly clears the high dword of a 32-bit destination.
[The GPR write](../model/insn_baseline.sail) takes that path on
AMD. Intel uses the ordinary dword write outside 64-bit code and
leaves bits 63:32 undefined.

SDM Vol. 3B §20.2.3 specifies DR6.BLD (11) and DR6.RTM (16) as
active low, fixed at one on processors lacking the corresponding
feature. APM Vol. 2 §13.1.1.3 describes BLD separately but also
lists bits 11–4 as reserved. The MOV DR implementation originally
forced both bits high on every CPU. Writing DR6 and then reading
it into a GPR gave the following values in KVM.

| Write | Threadripper 7980X | Xeon 8562Y+ |
| --- | --- | --- |
| 00000000h | FFFF0FF0h | FFFE07F0h |
| 00000800h | FFFF0FF0h | FFFE0FF0h |
| 00010000h | FFFF0FF0h | FFFF07F0h |
| 00010800h | FFFF0FF0h | FFFF0FF0h |
| FFFFFFFFh | FFFFEFFFh | FFFFEFFFh |

An independent real-mode KVM probe varied guest CPUID.(7,0)
EBX[11] and ECX[24] by clearing neither, either or both bits
of KVM's supported set. Both hosts and both guests already
lacked RTM enumeration. Only the Intel host advertised BLD.
Even with BLD hidden from that guest the writes still changed
both bits. All 40 runs per host agreed between the guest read
and KVM_GET_DEBUGREGS, with arithmetic flags preserved for
initial FLAGS 0002h and 08D7h.

The [KVM profile](../kvm/kvm-harness.cpp) now enables writable
bits from host BLD and RTM. It also enables bit 16 on Intel family
6 model CFh (Emerald Rapids, tested stepping 2). This identifies register
behavior. It does not imply RTM instructions are enabled.
Other unadvertised implementations have not been measured. The
[default](../model/regs.sail) keeps fixed ones.

The same probe on DR7 exposed the opposite problem. The old
mask allowed both CPUs to set DR7.RTM (bit 11, SDM Vol. 3B
§20.2.4). APM Vol. 2 p. 399 reserves that bit. After writing
800h, Zen 4 read 400h and Emerald Rapids read C00h. The revised
mask enables DR7.RTM together with DR6.RTM. It is independent of
DR6.BLD despite having the same bit number.
[System tests](../system-emu/tests/test-basic.cpp) exercise all
four possible writability combinations.

After a write of zero, a handler on Intel observed FFFF4FF0h on
single-step, FFFF2FF0h on general detect and FFFF0FF0h on INT1
(F1h). Software INT 1 (CD 01h) preserved FFFE07F0h. The KVM
profile restores both active-low bits for those #DB deliveries.
The native path retains BLD on ordinary #DB, sets RTM outside
transactions and leaves DR6 unchanged on INT1. The profile
selection and exception kind are independent of the operand.
These tests do not cover actual RTM regions, bus-lock detection,
nested VM exits or serialization against other processors.

## Execution evidence

This review covers 45 [indexed forms](instruction-forms.tsv).
A first 136-case probe passed on AMD and had 20 differences on
Intel, 12 null SS loads and eight DR4/DR6 readbacks. A second
probe exposed six Intel differences on #DB delivery. Extending
the control-register tests then exposed 16 AMD differences on
DR5/DR7. These counts include both initial fills.

The permanent KVM cases compare the exposed register state,
faults and memory, including the final mapped page. The
[comparison](../kvm/kvm-harness.h) now covers DR6 in full,
subject to individual annotations for undefined breakpoint
status after #DB. Reading the debug register back into a GPR
also tests the instruction result independently.

| Category | Per host | Coverage |
| --- | ---: | --- |
| [Move operands](../kvm/kvm-tests-baseline.cpp) | 394 | Registers, memory, immediate and offset widths, selectors, MOVBE and faults |
| Move direct stores | 62 | Data and address widths, overlap, segment bases, alignment and page faults |
| Move debug registers | 262 | Every mod, aliases, CR4.DE, REX and reserved upper bits |
| [Move debug status](../kvm/kvm-tests-exception.cpp) | 40 | DR4 and DR6 readbacks |
| Move debug control | 24 | DR5 and DR7 readbacks |
| Move debug delivery | 8 | Handler and pre-event DR6 readbacks |

After the fixes all 790 cases passed on each CPU. The same
runs passed all 100 Exception #DB cases on both hosts, all
Exception #GP cases (244 AMD, 236 Intel, including the null SS
tests) and 138 system tests per host.

The 16-bit [monitor](../kvm/test-vm86.cpp) also ran a focused
152-case comparison on each CPU with protected and virtual-8086
code. It covered privilege failures, selectors, byte through
dword moves, 16- and 32-bit offsets, MOVBE at the SS limit and
both direct stores. Four Intel cases disagreed before the ES
alignment fix. Both hosts passed all 152 after it. The two
unaligned-ES cases remain in the monitor. Intel executed both
direct stores. AMD lacks both features and tested #UD. Both
hosts support MOVBE, so the missing-feature check for MOVBE
was reviewed in source. These comparisons are finite tests.
