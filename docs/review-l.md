# LAHF through LZCNT and MOV to or from a control register

These checks use SDM revision 093 Vol. 2A for the seven L entries and
Vol. 2B for MOV CR. AMD references use APM 4.11 Vol. 3 unless noted.
The [form index](instruction-forms.tsv) has 36 entries for the seven
L families and four for MOV CR. The [one-byte decoder](../model/insn_dispatch.sail)
handles the L entries except for LZCNT. The
[two-byte decoder](../model/insn_baseline.sail) handles LZCNT and MOV CR.

## LAHF

SDM p. 3-532 and APM p. 215 assign SF, ZF, 0, AF, 0, PF, 1 and CF
to AH from high bit to low bit. Opcode 9F writes only RAX[15:8],
even with REX, preserving the other bits and all flags. The 64-bit
form requires CPUID.80000001H:ECX[0]. All current profiles set that
bit, so the unsupported 64-bit configuration is outside the model.
The tests vary the five input flags independently and check #UD for F0.

## LEA

SDM pp. 3-547–548 and APM pp. 218–219 describe 8D /r with 16-, 32-
and 64-bit destinations. For each address size, the
[ModR/M decoder](../model/insn_modrm.sail) produces a zero-extended
offset. LEA writes its low operand-sized slice. This gives truncation
for a narrower destination and zero extension for a wider one,
including the missing pseudocode case in
[SDM-112](intel-sdm-issues.md#sdm-112). Neither segment base addition
nor a data read occurs. Flags are unchanged. A register source or LOCK
raises #UD.

The tests cover every combination in Tables 3-57 and 3-58. They include
all eight 16-bit base/index fields with a negative displacement, a bare
disp16, scaled indexing with wraparound, RIP/EIP relative addressing,
a noncanonical offset, an FS base set by WRFSBASE and both #UD cases.

## LEAVE

SDM pp. 3-550–551 and APM p. 220 give C9 two independent widths.
[Stack address size](../model/mem.sail) selects SP, ESP or RSP and
the corresponding part of the frame pointer. SS.B controls this
outside 64-bit mode. A 67h prefix has no effect. Operand size selects
the pop into BP, EBP or RBP. The 64-bit default allows a word override
and has no dword form. The pop advances the stack by its byte count.
Flags are preserved.

The [fault path](../model/fetch_execute.sail) restores the original
stack pointer if the read fails. Tests exercise unaligned stacks,
cross-page #PF, noncanonical #SS, LOCK #UD and 16-bit code with both
SS.B values and both pop widths. At SS:FFFEh a word fits and a dword
faults with #SS in both virtual-8086 and protected code. See
[SDM-113](intel-sdm-issues.md#sdm-113).

## LOCK

SDM pp. 3-565–566 and APM §1.2.5 pp. 11–12 agree on the following
memory destinations. The one- and two-byte opcode checks admit
candidate opcodes, then the group and ModR/M checks enforce the
destination and subopcode restrictions. F0 itself changes no flags.

| Operation | Opcodes checked in the decoder |
| --- | --- |
| ADD, OR, ADC, SBB, AND, SUB, XOR | 00–01 through 30–31 in steps of eight, group 1 /0–6 |
| INC, DEC | FE and FF /0–1 |
| NOT, NEG | F6 and F7 /2–3 |
| BTS, BTR, BTC | 0F AB, B3, BB and 0F BA /5–7 |
| CMPXCHG, XADD | 0F B0–B1 and 0F C0–C1 |
| CMPXCHG8B, CMPXCHG16B | 0F C7 /1 with the appropriate operand width |
| XCHG | 86–87, implicitly locked for memory |

For each mnemonic the tests check a memory write, its register
counterpart and a page fault. They also reject ALU memory sources,
BT, TEST, CALL and NOP with #UD. The flag masks account for undefined
AF on logical operations and undefined OF, SF, AF and PF on bit
modification. See [SDM-30](intel-sdm-issues.md#sdm-30) for the
CMPXCHG8B spelling and [SDM-114](intel-sdm-issues.md#sdm-114) for
XCHG. On AMD, F0 can also encode a register number in
[MOV CR](#mov-control-registers).

The single-CPU model and these tests check operand and fault semantics.
Interprocessor atomicity, bus signals, cache locking, split-lock
detection and transactional execution remain outside this evidence.

## LODS

SDM pp. 3-567–569 and APM pp. 225–226 cover four explicit and four
implicit spellings. AC selects AL. AD selects AX, EAX or RAX by
operand size. The explicit spelling supplies a size and has no encoded
address. In `exec_lods`, address size selects the source offset in
SI, ESI or RSI. The segment defaults to DS and can be overridden.
After the read succeeds, the offset changes by the element size,
with sign selected arithmetically from DF. No flags change. See
[SDM-115](intel-sdm-issues.md#sdm-115).

The cases include F3 and unprefixed forms, both directions, all
available sizes, SS and FS overrides, a noncanonical address, LOCK,
a zero count and a #PF on the second iteration. A completed iteration
commits the accumulator and index before `exec_rep` decrements the
counter. Failed iterations leave them unchanged. With 32-bit address
size in 64-bit mode and a zero count, Intel clears the upper half
of RCX while AMD preserves it. Both retain the initial RSI. See
[SDM-04](intel-sdm-issues.md#sdm-04) and
[SDM-44](intel-sdm-issues.md#sdm-44) for zero counts and first faults.

## LOOP

SDM pp. 3-570–572 and APM pp. 227–228 give three opcodes. E2 branches
on a nonzero decremented counter. E1 (LOOPE or LOOPZ) additionally
requires ZF set, and E0 (LOOPNE or LOOPNZ) requires ZF clear. No flags
change. Each opcode has seven indexed pairs of counter and target size.

| Address size | Counter | Target widths across modes |
| --- | --- | --- |
| 16 | CX | 16, 32 |
| 32 | ECX | 16, 32, 64 |
| 64 | RCX | 16 on AMD with 66h, 64 |

In `exec_loop` the signed byte displacement is relative to the end
of the instruction. [opsize_forced64](../model/operands.sail) ignores
66h in 64-bit mode on Intel. On AMD it allows a 16-bit target unless
REX.W overrides the prefix. See SDM Vol. 1 §6.4.7, APM Vol. 2 §2.5.6
and [SDM-116](intel-sdm-issues.md#sdm-116). A target outside CS raises
#GP before the counter write. A valid target on an unmapped page
faults at the next fetch with the decrement committed.

Both ZF values, forward and backward offsets, counts 0, 1, 2, 10001h
and 100000001h, LOCK and independent 66h/67h combinations are covered.
A taken forward branch skips a visible write to AL. The 16-bit tests
distinguish IP wraparound from a CS limit fault.

## LZCNT

SDM pp. 3-578–579 and APM pp. 234–235 assign F3 0F BD /r to LZCNT
when CPUID.80000001H:ECX[5] is set. The source is read at 16, 32 or
64 bits before the destination is written. `clz` gives the operand
width for zero. CF detects zero input and ZF is the source sign bit,
which detects a zero result. OF, SF, AF and PF are undefined.
The absent-feature path executes [BSR](review-scan.md#bsf-and-bsr).

Both hosts have LZCNT. The tests cover every single set bit and zero
at each width in registers and unaligned memory, including source and
destination aliasing, page-crossing #PF and LOCK #UD. The
[system tests](../system-emu/tests/test-basic.cpp) exercise the
BSR fallback by clearing the feature in the model.

## MOV control registers

SDM pp. 4-32–34 and APM pp. 426–427 describe 0F 20 /r and 0F 22 /r.
All six SDM rows map to the two directions at two fixed widths.
ModR/M.mod is ignored. The reg field selects CR0, CR2, CR3, CR4 or
CR8, and r/m selects the GPR. REX.B extends the GPR number. REX.R
selects CR8 only with reg = 0. The other CR numbers raise #UD.
Valid moves require CPL 0. The transfer is 64 bits in 64-bit mode
and 32 elsewhere, independent of 66h and REX.W.

On AMD with CPUID.80000001H:ECX[4] set, F0 can select CR8 in all
modes. The model previously rejected it as LOCK. The initial reads
and writes of zero completed in both AMD KVM modes, giving eight
mismatches across the two register fills. Intel gave #UD in all
eight. The decoder now checks the same vendor and feature as CPUID.
The AMD guest rejects F0 together with REX.R, accepts REX.B and
ignores all four mod values. The [System CR tests](../kvm/kvm-tests-system.cpp)
restore the original zero task priority after a nonzero write.

AMD specifies preservation of flags and zeroing the high dword of
a 32-bit destination. Both rules also apply to MOV DR on APM pp.
428–429. The shared [flag helper](../model/rflags.sail) previously
made the six arithmetic flags undefined on both vendors. A CR2 round
trip starting from flags 8D7h left 8D7h in the AMD guest and 2 in
the executable model. AMD now preserves these flags. Intel leaves
them undefined, so the differential suite checks DF on Intel and
all arithmetic flags plus DF on AMD.

Both KVM guests ignored a write clearing CR0.ET, which Sail accepted.
Both faulted on CR3 bit 63 with PCIDE clear, which Sail stored.
The revised checks use the following rules.

* Force ET to one (APM Vol. 2 p. 44). Keep the PG/PE and NW/CD
  restrictions. With LME set, enabling PG requires PAE and a clear
  CS.L. Intel also disallows a 16-bit TSS. APM Vol. 2 Table 14-5 and
  the SDM specify these checks at activation.
* CR2 accepts the full transfer. CR3 checks the physical width
  reported by CPUID.80000008H:EAX[7:0], currently 39. The low bits
  ignored by translation remain readable. With PCIDE set, source bit
  63 permits retaining translations and is discarded on write. The
  untagged emulator cache always flushes on a CR3 write.
* CR4 protects PAE in IA-32e mode and LA57 while paging. LA57, VMXE,
  FSGSBASE, OSXSAVE and SMAP require their corresponding features.
  PCIDE remains reserved even with IA-32e active and CR3[11:0] = 0.
  Clearing PG with PCIDE injected faults (APM Vol. 2 §5.5.1).
  CR8 checks that the source fits in four bits.
  See [SDM-171](intel-sdm-issues.md#sdm-171).

The [system tests](../system-emu/tests/test-basic.cpp) cover disabled
features, real-mode AltMovCr8, reserved bits at the model's physical
width and valid and invalid long-mode entry. The KVM checks cover
both directions, readback, reserved bits, invalid CR numbers and
privilege faults. KVM can intercept these moves. Guest observations
alone do not establish bare-metal behavior.

A second pass checked SDM Vol. 3A §2.5 and APM Vol. 2 §3.1.3 against
the model's CPUID. CR4 bits above 10 now default to reserved. On
both guests the initial model completed writes of bits 19, 23–25,
27, 28 and 32 (KL, CET, PKS, UINTR, LASS, LAM_SUP and FRED).
KVM gave #GP(0) in all 14 trials per host. Both guests have CR0.WP
clear. A separate direct test enables WP, disables the optional
features and checks each bit from 11 to 63 without changing CR4.

The standard KVM guests expose more features than Sail. They
accepted UMIP, PCIDE and PKE, where the current model gives #GP.
Enabling SMEP in those guests stalled the probe with its user-mapped
code pages. In a separate guest profile with all four CPUID features
cleared, each write raised #GP(0) in both fills on each host (8/8).
The ordinary differential harness keeps its original guest features.

On the Xeon, the prefix variant of the CR3 low-bit readback gave
#UD on LOCK XOR after MOV CR3. RFLAGS was 10006h in KVM and
10002h in Sail with the zero fill. Only PF differed. Intel leaves
PF undefined after MOV CR3. CMP EAX,EDX now defines the flags
between MOV CR3 and the potentially faulting XOR. It preserves
the page table root, the readback and the existing comparison mask.
Running the [system template](../kvm/kvm-tests-system.cpp) with
all its variants passed 8,698/8,698 on AMD and 8,526/8,526 on Intel.

### Legacy PAE control-register writes

[SDM Vol. 3A §5.4.1, pp. 5-14–15](https://cdrdv2-public.intel.com/929359/253668-093-sdm-vol-3a.pdf#page=126)
and APM Vol. 2 §5.5.3 p. 163 (combined PDF p. 625) differ on the
timing of a reserved-bit fault. The old [page walker](../model/paging.sail)
read the selected entry from memory on every access and never
checked its reserved bits.

* Intel loads all four PDPTEs from the 32-byte table at CR3[31:5]
  on every MOV to CR3 in legacy PAE, including a same-value write.
  A change to CR0.PG, CD or NW or CR4.PAE, PGE, PSE or SMEP also
  reloads them if the resulting mode uses legacy PAE. The model does
  not advertise SMEP. A present entry with a reserved bit raises
  #GP(0) before any entry or control register changes.
* Modern AMD checks a PDPE when a translation uses it. A reserved
  bit in a present entry raises #PF with P and RSVD set. CR2 receives
  the linear address of the access. The model permits a fresh walk
  on each access. The APM also describes older native AMD processors
  that preloaded these entries. This profile models modern AMD.

The reserved bits are 2–1, 8–5 and 63 down to MAXPHYADDR, including
bit 63 even with NXE enabled (Table 5-8 and APM Vol. 2 Figure 5-10).
The model follows the main SDM rule for nonpresent entries. Footnote
2 on p. 5-14 notes that some Intel processors also check reserved
bits with P clear.

The four new [paging tests](../system-emu/tests/test-paging.cpp)
exposed failures with the old model. They check every slot, the
39-bit physical-address boundary, same-value reloads, changes to
unrelated control bits, rollback after a bad last entry and the
read and write fault codes. Both vendor profiles run on both hosts.
The same Release binaries passed on the AMD 7980X and Intel 8562Y+.
The paging suite passed 29/29 groups in 0.04 s and 0.07 s respectively.
The basic (180/180), VMX (48/48) and SMM (8/8) suites passed on both
hosts. These are software model checks.

### Legacy PAE in KVM

The [32-bit monitor](../kvm/test-vm86.cpp) enters PAE at CPL 0.
PDPTE 0 maps the monitor. PDPTE 1 aliases the data at 50100h to
40050100h. Two cases start with bit 1 set in a present PDPTE 1.
The others read the alias, rewrite its PDPTE, execute INVLPG and
try the alias again. CMP EAX,EAX defines the arithmetic flags
after each successful MOV CR.

| Change | AMD Sail | AMD KVM | Intel Sail | Intel KVM |
| --- | --- | --- | --- | --- |
| Enable CR0.PG or CR4.PAE with bit 1 set | #PF(9) | #GP(0) | #GP(0) | #GP(0) |
| Set bit 1, change CR4.PSE or PGE | #PF(9) | #GP(0) | #GP(0) | #GP(0) |
| Set bit 1, rewrite the same CR3 | #PF(9) | #PF(9) | #GP(0) | #GP(0) |
| Set bit 1, then no MOV CR, same CR0 or change CR4.OSFXSR | #PF(9) | #PF(9) | Load | Load |
| Set bit 1, change CR0.WP in either direction | #PF(9) | #PF(9) | Load | #GP(0) |
| Clear P, set CR0.WP | #PF(0) | #PF(0) | Load | #PF(0) |
| Clear P, rewrite the same CR3 | #PF(0) | #PF(0) | #PF(0) | #PF(0) |

A #GP saves the MOV CR address. A #PF saves the load address
and sets CR2 to 40050100h. A successful load returns 89ABCDEFh
and reaches INT3.

On AMD (7.2.11-4.fastload.generic), the four early faults match
the checks for intercepted writes in upstream Linux v7.2.
[CR0](https://github.com/torvalds/linux/blob/v7.2/arch/x86/kvm/x86.c#L1158-L1161)
and [CR4](https://github.com/torvalds/linux/blob/v7.2/arch/x86/kvm/x86.c#L1353-L1356)
call [load_pdptrs](https://github.com/torvalds/linux/blob/v7.2/arch/x86/kvm/x86.c#L1053-L1058)
without a vendor check. [SVM with nested paging](https://github.com/torvalds/linux/blob/v7.2/arch/x86/kvm/svm/svm.c#L1222-L1231)
lets the guest write CR3 directly.

On the Xeon (6.8.0-147-generic), changing only WP appears to
reload the table. Upstream Linux v6.8 excludes WP from its
[reload mask](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kvm/kvm_cache_regs.h#L7-L14)
and [VMX with EPT](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kvm/vmx/vmx.h#L634-L649)
allows the guest to change WP directly. These are guest observations.
Neither the exact distribution kernel paths nor bare-metal behavior
were confirmed. Sail follows the SDM and APM.

With both register fills, `kvm_vm86 --pae` returned 1 on both
hosts. AMD had 16 matches and 8 differences. Intel had 18 matches
and 6 differences. The model-only run and `--check-pae --check-reuse`
passed 24/24 each on both hosts. The latter checks each saved
frame, CR2, registers, the PDPT and application memory against
the corresponding column above. Fresh and reused VMs agreed.

### Remaining coverage

**Partial.** These checks cover MOV to CR0, CR3 and CR4. A VMX
transition discards the previous set of internal PDPTEs.
When no snapshot is available, including directly injected CPU state,
the walker consults memory. See [RSM](review-system-s.md#legacy-pae-and-nmis-across-rsm)
for the Intel reload on return from SMM. Task switches, VMX loading
rules and invalid state on RSM remain outside this pass.

The modeled CPUID does not advertise PCID. Injected PCIDE state tests
the CR3 and PG rules without proving PCID-tagged translation behavior.
Unadvertised extensions, TME/SEAM address-width adjustments,
serialization and full VMX control interactions remain unverified.

## Coverage

On the AMD Ryzen Threadripper 7980X and the Intel Xeon Platinum 8562Y+,
each [encoding run](../kvm/kvm-tests-encoding.cpp) passed 1,918 cases
with both register fills. LAHF contributed 134, LEA 78, LEAVE 44,
LOCK 386, LODS 208, LOOP 384 and LZCNT 684. The inventory decoder
recognized all 36 indexed forms in the AMD cases. Intel recognized
33, interpreting the three 66h RCX branches as 64-bit targets.
The [16-bit tests](../kvm/test-vm86.cpp) contributed 176 additional
passes per host, including MOV CR privilege faults. These are
differential tests. There is no new formal proof. Alignment checking
at CPL 3 remains outside the model, and real-mode cases here used
the system emulator only.
