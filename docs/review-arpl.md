# ARPL, MPX and BOUND

## ARPL

SDM 093 Vol. 2A pp. 3-75–76 and APM 4.11 Vol. 3 pp. 379–380
(PDF 1705–1706) have one row for `63 /r`. The form index distinguishes
`ARPL_RM16_R16` and `ARPL_R32M16_R32` by operand size. In both cases
[decode_execute](../model/insn_dispatch.sail) compares bits 1:0 of the
two words as unsigned RPLs. If the destination RPL is smaller, ARPL sets
ZF and replaces just those two bits. Otherwise it clears ZF and leaves
the destination alone. The other flags are preserved. Neither encoding
changes EAX[31:16] or writes past the second byte in memory.

The same handler runs in protected and compatibility modes. Real and
virtual-8086 modes raise #UD. In 64-bit mode 63h selects MOVSXD. LOCK
raises #UD before operand access. The memory destination requires a
read, then a write only if adjusted. Using the [RMW helper](../model/operands.sail)
for the initial read would give the wrong page fault error code. A
read-only DS permits the read and faults only on adjustment. The
[step function](../model/fetch_execute.sail) restores the entry flags
on a fault. See [SDM-32](intel-sdm-issues.md#sdm-32).

The [Compat ARPL tests](../kvm/kvm-tests-compat.cpp) cover all 16 RPL
pairs in both encodings with register and memory destinations, aliasing,
LOCK and a page boundary. With the model at `2d77217`, both hosts
passed 184 of 186 cases. The two failures per host were the same
adjustment through read-only DS, one per initial fill. The shared
[segment permission check](../model/mem.sail) covers this write. The
[16-bit tests](../kvm/test-vm86.cpp) also use an SS memory destination
with and without 66h in protected and virtual-8086 modes.

## MPX

The [ISA checklist §1.22](x86-64-completeness-checklist.md#122-mpx-memory-protection-extensions--deprecated)
excludes enabled MPX. There is no corresponding APM instruction group.
The model leaves CPUID.07H.00H:EBX[14] clear and has no bound register
file, BNDSTATUS or bound table walks. Neither test host provides MPX.
The following accounts for all 14 rows of SDM Vol. 2A pp. 3-90–104.
See [SDM-33](intel-sdm-issues.md#sdm-33).

| Opcode | 0F 1A | 0F 1B |
| --- | --- | --- |
| F3 | BNDCL compares the address against the lower bound | BNDMK forms bounds from the base and complemented effective address |
| F2 | BNDCU compares against the complemented upper field | BNDCN compares directly against the upper field |
| NP | BNDLDX loads a bound table entry conditional on a pointer match | BNDSTX stores bounds and pointer in a bound table entry |
| 66 | BNDMOV to a bound register | BNDMOV from a bound register |

With MPX disabled, [dispatch_2byte_gpr](../model/insn_baseline.sail)
consumes ModR/M, SIB and displacement without accessing data or changing
flags. LOCK gives #UD. The [MPX disabled tests](../kvm/kvm-tests-hints.cpp)
passed 104 cases per host, covering both 32-bit compatibility and 64-bit
modes, both fills, register and unmapped memory forms where applicable,
and LOCK. With both vendor options iced-x86 1.21.0 indexes these inputs
under `RESERVEDNOP` at 0F 1A and 0F 1B. They supply no evidence about
enabled MPX.

## BOUND

SDM Vol. 2A pp. 3-105–106 and APM Vol. 3 pp. 121–122 (PDF 1448–1449)
give two memory-only forms, `BOUND_R16_M1616` and `BOUND_R32_M3232`.
Outside 64-bit mode [the decoder](../model/insn_dispatch.sail) takes
62h followed by mod = 11b as EVEX and the other ModR/M bytes as BOUND.
In 64-bit mode it always selects EVEX. CS.D and 66h choose the index
width. The signed index and both limits have that width. BOUND changes
no flags. A value below the lower or above the upper limit raises #BR
at the original instruction address. Both endpoints are included. LOCK
raises #UD. See [SDM-34](intel-sdm-issues.md#sdm-34).

The old handler read both limits as one wide operand. This caused two
problems.

* With 16-bit addressing, both CPUs wrap the second offset independently
  of the first. Reading words at SS:FFFEh and SS:0000h works, as does
  reading dwords at SS:FFFCh and SS:0000h. The wide read raised #SS(0).
  Each individual read must still fit within the segment. The fix applies
  the address size to the second offset before checking the segment.
* On Emerald Rapids, if the index is below the lower limit, #BR precedes
  a #PF or #SS that reading the upper limit would have caused. On Zen 4,
  both reads must succeed before comparing. The Intel path now uses
  the existing short-circuit OR to defer the second read. The AMD path
  combines the signed comparisons with bitwise OR after both reads.

Against `2d77217`, [Compat BOUND](../kvm/kvm-tests-compat.cpp) passed
72 of 72 cases on the Threadripper and 60 of 72 on the Xeon. All 12
differences were #BR on the Xeon versus #PF in Sail with only the upper
limit touching the unmapped page. Index −4 and lower limit −3 exposed
this at every split. At index −3 both CPUs gave #PF. A separate 192-case
probe per host with 16-bit protected and virtual-8086 code reproduced 32
wrap failures per CPU and 24 additional #BR versus #SS differences on
the Xeon. [The regression](../kvm/test-vm86.cpp) tests wrapping, 67h
and a lower limit that straddles the segment boundary.

## Related far pointer loads

The compact far pointers consumed by LES, LDS, LSS, LFS, LGS, indirect
far CALL and indirect far JMP had the same wide-read problem as BOUND.
The [16-bit tests](../kvm/test-vm86.cpp) place offset 0400h at SS:FFFEh
or SS:FFFCh and the selector at SS:0000h. With 16-bit addressing both
hosts load the selector from SS:0000h. CALL and JMP reach an INT3 at
CS:0400h. With 67h both hosts raise #SS(0) on the selector instead.

Each host disagreed with `2d77217` in all 56 cases with 16-bit addressing
and agreed in all 56 cases with 32-bit addressing. These counts cover
both offset sizes, 16-bit protected and virtual-8086 modes, and both
initial fills. [read_far_pointer](../model/mem.sail) now uses the same
offset calculation as BOUND outside 64-bit mode.

## Real mode and limits

A separate KVM probe in real mode used SS = 2000h, a 64 KiB limit and
HLT handlers to identify exceptions. With and without each of 66h and
67h it tested ARPL, BOUND with indices −4, −3, 2 and 3 against [−3, 2],
and all seven far pointer loads above. Both hosts gave #UD for ARPL.
The BOUND and pointer outcomes matched those in virtual-8086 mode,
including the vendor difference for #BR versus #SS. These 48 real-mode
cases per host were hardware observations only.

The observations above use a Ryzen Threadripper 7980X and a Xeon
Platinum 8562Y+ under KVM. CPL3 #AC is outside the model. No formal
proof or coverage of every addressing expression is claimed.
