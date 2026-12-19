# Shadow-stack writes and transactional instructions

These nine entries cover 13 [forms](instruction-forms.tsv) in
Intel SDM Vol. 2D revision 093. AMD page numbers refer to APM
Vol. 3 revision 3.39. The review covers disabled CET and execution
outside transactions. All entries remain partial. No test entered
an active transaction or wrote an enabled shadow stack.

## WRSS

SDM pp. 6-17–18, APM p. 518 (PDF 1844). Rows 1–2 use 0F 38 F6 /r
with a memory destination. REX.W selects the qword store in
64-bit mode. APM p. 518 lists a 66h prefix on both rows, but its
own Table A-9 (p. 541) agrees with the SDM on unprefixed WRSS
and 66h WRUSS. Both hosts execute 66 0F 38 F6 as ADCX. The
[decoder](../model/insn_dispatch.sail) separates unprefixed WRSS
from 66h ADCX and F3h ADOX.

An enabled write requires CR4.CET and both the shadow-stack and
write-enable bits in the CET MSR selected by CPL. The store uses
the current privilege level and leaves flags unchanged. With
CET disabled, #UD precedes access to the destination. The
[KVM tests](../kvm/kvm-tests-exception.cpp) cover aligned,
misaligned, unmapped and noncanonical destinations, as well as
invalid register encodings. These tests exercise both widths in
64-bit mode and WRSSD in compatibility mode.

## WRUSS

SDM pp. 6-19–20, APM p. 521 (PDF 1847). Rows 1–2 use 66 0F 38 F5
/r with the same width selection. WRUSS requires CR4.CET and
CPL 0 and performs a user-mode shadow-stack store without changing
flags. The same disabled-CET tests give #UD. Native CPL 3 probes
on both hosts gave #UD for WRSSD and #GP for WRUSSD. The native
probes ran under the host OS's CET configuration. With CR4.CET
explicitly clear in KVM, both hosts gave #UD for both instructions
at CPL 0 and CPL 3, including after SYSRETD and SYSRETQ with
alignment checking enabled. Both manuals check CR4.CET before CPL
for WRUSS.

Both instructions require natural alignment (#GP) and an
appropriate shadow-stack page (#PF). Those enabled paths remain
open. See [SDM-720](intel-sdm-issues.md#sdm-720) for qword
alignment, [SDM-721](intel-sdm-issues.md#sdm-721) for compatibility
mode and [SDM-725](intel-sdm-issues.md#sdm-725) for a typo.

### Instruction fetch with CET disabled

For 0F 38 F5 without 66h or with a conflicting F2h or F3h,
Sail used to raise #UD before fetching a SIB or displacement.
Both hosts fetch the entire encoding before rejecting it. This
agrees with the priority of instruction fetch over decode in
SDM Vol. 3A §7.9, Table 7-2. A missing instruction page gives
#PF. Crossing the CS limit or exceeding 15 bytes gives #GP.
With all bytes available, the invalid encodings give #UD even
when a data access through SS would fault.

The following counts are per host for AMD and xeon3. The first
two probes varied prefixes, ModR/M and the position of the last
accessible byte. All their mismatches involved 0F 38 F5. The
last two swept all 256 opcodes without a mandatory prefix and
with 66h, F2h or F3h in 64-bit mode.

| KVM probe | Comparisons | Mismatches at `0db7b6e6` | After fix |
| --- | ---: | ---: | ---: |
| WRSS and WRUSS, compatibility and 64-bit modes | 9,828 | 870 | 0 |
| WRSS and WRUSS, protected 16-bit mode and VM86 | 2,032 | 392 | 0 |
| 0F 38 and 0F 3A, missing disp32 after SIB | 8,192 | 7,716 | 0 |
| 0F 3A, missing imm8 with and without LOCK | 8,192 | 8,080 | 0 |

A separate real-mode check matched Sail on both hosts in 184
cases, including SS overrides and 32-bit addressing. The retained
UD fetch and [16-bit](../kvm/test-vm86.cpp) regressions cover
the malformed WRUSS encodings, reserved opcodes, F3h MOVBE and
LOCK PALIGNR. Of the 72 added comparisons, 52 failed before
the fix and 20 complete encodings passed as controls. All 72
now pass on both hosts. The Move operands, MOVBE, CRC32,
CRC32 operands and ADCX/ADOX groups also passed all 570
comparisons on each host.

## RTM and XTEST

Both hosts reported CPUID.7.0:EBX[11] (RTM) and EBX[4] (HLE)
clear. On AMD the four instructions below raised #UD, as in the
default Sail profiles. On the Xeon, native CPL 3 and KVM agreed
on a different result even with EDX[11] (RTM_ALWAYS_ABORT)
clear. See [SDM-724](intel-sdm-issues.md#sdm-724).
The [test profile](../kvm/tsx-profile.h) selects
`rtm_force_abort` only for family 6, model CFh with both feature
bits clear. This models the observed Xeon behavior without
advertising transactional execution. It does not establish how
other processors behave with masked CPUID bits.

A second pass covered the seven indexed forms across the six RTM
and load-tracking headings. AMD APM 4.11 has no entries for them.
A focused KVM run passed 1,084/1,084 comparisons per host. Of these,
1,020 used 17 prefix strings in compatibility mode and 34 in 64-bit
mode, each with both initial fills. They included segment and address
overrides, both orders of F2h and F3h, REX extensions and 66h before
and after REX.W. Each string was followed by C6 F8 with five immediate
values, C7 F8 and each of the four Group 7 encodings D5h, D6h, E8h
and E9h. The 64 other comparisons used signed XBEGIN displacements,
including backward branches to mapped code and out-of-page targets.

A separate real-mode KVM guest compared 36 cases per host against
those profiles. It ran XABORT, XTEST, XEND, XSUSLDTRK, XRESLDTRK
and both XBEGIN widths with two target offsets. Every case ran
with and without LOCK and from two arithmetic and direction flag
patterns. The handler IP, EAX and those flags agreed in every case.

### XABORT

SDM pp. 6-21–22. C6 F8 consumes an imm8. On the forced-abort
profile it does nothing outside a transaction and preserves RAX.
The explicit abort code and rollback require an active transaction.

### XBEGIN

SDM pp. 6-29–31. C7 F8 takes rel16 or rel32. On the Xeon both
jumped over UD2 to the fallback with EAX = 0. Sail adds the signed
displacement to the full next EIP or RIP even for rel16, checks
the target, then writes the abort status. The
[direct test](../system-emu/tests/test-basic.cpp) branches from
100000h to FFFF5h with displacement −16. The
[16-bit tests](../kvm/test-vm86.cpp) also target an address
beyond the CS limit. No path enters a transaction, so nesting,
checkpointing and other abort causes remain open.

The abort status occupies EAX ([Vol. 1 §17.3.5](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=407)).
The original implementation set all of RAX to zero. Outside 64-bit
mode that fixed an undefined high dword. [XBEGIN](../model/insn_dispatch.sail)
now writes a dword through [gpr32_result](../model/regs.sail).
SDM Vol. 1 §3.4.1.1 defines zero extension in 64-bit mode. Other
instructions with an explicit upper-half rule, including
[CPUID](review-cpuid.md#cpuid) and [RDMSR](review-rd.md#rdmsr),
keep their full-width writes.

The [boundary test](../system-emu/tests/test-basic.cpp) ends XBEGIN
at offset FFFFh with either immediate width. Displacement −16 leads
to FFF0h. Displacement zero gives #GP(0) on a legacy or compatibility
segment with a FFFFh limit, preserving the original registers. It
branches to 10000h in 64-bit mode. Both arms preserve the arithmetic
flags and DF. The [KVM monitor](../kvm/test-vm86.cpp) exercises the
rel16 boundary in protected 16-bit and VM86 code. Additional probes
passed 128/128 per host, split equally between fallback limits and
instruction fetches ending at or beyond FFFFh, including LOCK.

The normal C++ backend chooses zero for the undefined high
dword. To check that the width change affects the Sail semantics,
a local diagnostic changed just that choice in the generated
`gpr32_result` to A5C35A3Ch. In the old model all six successful
non-64-bit combinations still had a zero high dword. With the fix
all six used the diagnostic value. All four 64-bit combinations
retained a zero high dword. This choice is absent from the committed
model and tests.

### XEND

SDM pp. 6-34–35. NP 0F 01 D5 raises #GP(0) outside a transaction
on the forced-abort profile. The commit path remains untested.

### XTEST

SDM p. 6-73. NP 0F 01 D6 sets ZF outside a transaction on the
forced-abort profile. The operation explicitly clears CF, OF,
SF, PF and AF. The in-transaction result remains untested.

## XACQUIRE and XRELEASE

SDM pp. 6-23–26 and Vol. 1 §§17.2.1 and 17.3.1.1 specify the
fallback with HLE absent. The [prefix scanner](../model/insn_prefixes.sail)
records F0 separately and keeps the last F2 or F3. Thus F2 F3 F0
leaves F3 and LOCK, and F3 F2 C6 selects F2. Neither processor
advertised HLE. The ordinary ADD or MOV executes in both orders.
The tests cannot establish elision or which hint an HLE engine
would take. APM Vol. 3 Table 1-1 note 1 recommends only one lock
or repeat modifier. Its §1.2.5 covers the underlying LOCK forms.
See [SDM-722](intel-sdm-issues.md#sdm-722).

The [HLE hints tests](../kvm/kvm-tests-exception.cpp) cover both
prefixes on the 18 listed LOCK operations, implicit locking with
memory XCHG and XRELEASE on MOV stores 88, 89, C6 and C7. Both
32- and 64-bit callers use valid and unmapped destinations. A
register XCHG with LOCK raises #UD. The
[90h–97h aliases](../kvm/kvm-tests-hints.cpp) also exercise
the [PAUSE and REX.B distinction](review-palign.md#pause).
Fault comparisons retain all flags. Successful logical operations exclude undefined AF. BTC,
BTR and BTS compare CF, ZF and DF.

A complete F3 F0 89 store raises #UD even when its destination
would fault. At a page end both CPUs instead gave #PF for a
missing displacement byte. At byte 16 or beyond CS.limit they
gave #GP(0). The [decoder](../model/insn_dispatch.sail) used to
reject LOCK at the opcode. This affected 88h–8Eh (including LEA),
A0h–A3h and B0h–BFh. The fix fetches the required encoding bytes
without reading or writing the operand. The existing C6 and C7
immediate checks already followed this order.

The second pass compared both initial fills on each machine.
The two host totals matched for each selection. The added probes
varied the position of F0, both orders and repetitions of F2/F3,
address and operand sizes, register aliases and memory faults.
They included CMPXCHG16B as a [LOCK control](review-l.md#lock).
Its behavior here does not establish eligibility for elision.

| Selection per host | Before | After |
| --- | ---: | ---: |
| HLE hints, including the new boundary tests | 388/436 | 436/436 |
| [16-bit and VM86 TSX group](../kvm/test-vm86.cpp) | 56/60 | 60/60 |
| Separate ModR/M, SIB and displacement probes | 832/1,560 | 1,560/1,560 |
| Separate moffs, immediate and prefix probes | 5,040/7,432 | 7,432/7,432 |
| Separate 16-bit and VM86 boundary and operand probes | 752/1,328 | 1,328/1,328 |

The 3,120 failures across the two long-mode probe sets were 1,460
page faults and 1,660 length faults. All 576 additional 16-bit
differences involved #GP. In each case the old model gave #UD.

The isolated exception template including generated variants
passed 6,502/6,502 on AMD and 5,970/5,970 on Intel. No active
transaction, nesting, conflict or commit was tested.

## XRESLDTRK and XSUSLDTRK

SDM pp. 6-48 and 6-72. F2 0F 01 E9 resumes and F2 0F 01 E8
suspends load tracking. Both are NOPs outside a transaction if
CPUID.7.0:EDX[16] is set (Xeon) and give #UD otherwise (AMD).
The [baseline decoder](../model/insn_baseline.sail) keeps bare
0F 01 E8 for SERIALIZE. Tests include a preceding 66h and
invalid LOCK. The direct test varies TSXLDTRK independently of
forced abort and checks CPUID. Changes to tracking state inside
transactions remain open. See [SDM-723](intel-sdm-issues.md#sdm-723).

On the Xeon, a final F2h among the repeat prefixes selected load
tracking even with an additional 66h in either order. A final F3h
gave #UD. With no mandatory prefix E8h selected SERIALIZE and E9h
gave #UD. On the AMD host all these cases gave #UD. The results
with repeated prefixes are observations only.

## Fetch order and verification

Sail could raise #UD before fetching the whole instruction. The
TSX fetch tests put a required byte on an unmapped page (#PF)
or beyond byte 15 (#GP). These cover WRSS and WRUSS addressing
bytes, Group 7, and C6/C7 immediates, including invalid LOCK,
reserved extensions and neighboring MOV cases. The decoder now
fetches those bytes before rejecting the instruction, without
accessing the data operand.

Against 3a9d2486 the CET and TSX, TSX fetch and HLE hints groups
had 92 mismatches in 560 comparisons on AMD and 136 in 560 on
Intel. All 336 HLE comparisons already matched on each host.
Protected 16-bit and virtual-8086 tests had 0 mismatches in 52
comparisons on AMD and 32 in 52 on Intel.

At `921ed118` both hosts passed all 128 CET and TSX, 96 TSX fetch
and 336 HLE hints comparisons. The full protected 16-bit and VM86
suites also passed. See the [integration record](review-runs.md).
