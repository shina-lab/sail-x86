# Interrupts, returns and jumps

The table accounts for 124 indexed forms in Intel SDM 093 Vol. 2A.
The AMD references use APM 4.11, Vol. 3 unless indicated otherwise.

| SDM | APM PDF | Forms | Encodings |
| --- | --- | ---: | --- |
| 3-467 | 1717, 1521, 1529 | 4 | CC INT3, CD ib INT n, CE INTO, F1 INT1 |
| 3-490 | 1729 | 3 | CF IRET, IRETD, IRETQ |
| 3-499 | 1530, 1534 | 103 | 70–7F cb, 0F 80–8F cw/cd, E3 cb |
| 3-504 | 1535, 1537 | 14 | EB cb, E9 cw/cd, FF /4, EA cd/cp, FF /5 |

## INT n, INTO, INT3 and INT1

[Dispatch](../model/insn_dispatch.sail) saves the address following
the instruction for successful software delivery. CD consumes the
immediate even when it names vector 1 or 3. INT3 is one byte. INTO
takes vector 4 only with OF set, and raises #UD regardless of OF in
64-bit code. INT1 (ICEBP) has no separate indexed APM entry. APM
Vol. 2 p. 250 lists F1 as a #DB source. It bypasses the gate DPL
check that applies to CD 01. LOCK gives #UD for all four opcodes.

[Event delivery](../model/interrupts.sail) previously treated the
real-mode IVT as fixed at zero and in IA-32e mode used the gate
without checking its type, bounds or target descriptor. It also
changed CPL to 0 before checking the gate. The updated paths cover
the following cases.

* Real mode checks the entire four-byte IVT slot against IDTR.limit
  and reads it relative to IDTR.base. The frame has FLAGS, CS and
  IP in push order. Tests relocate the table and place the last
  byte of the selected vector exactly at and just past the limit.
* A protected-mode or VM86 gate uses eight bytes. IA-32e gates use
  sixteen. Bad bounds or type, S = 1 or insufficient gate DPL give
  #GP. A valid gate with P clear gives #NP. The high dword of the
  16-byte IDT gate is ignored (APM Vol. 2 Figure 4-24). The error
  code uses vector times eight plus two for an IDT reference or
  the selector without RPL for a segment reference. EXT is one
  during delivery of INT1 and zero for the three software events.
* The IA-32e handler needs present 64-bit code with L = 1 and D = 0.
  The destination CPL depends on DPL and whether the code conforms.
  The IST entry or the target level's TSS stack pointer has to fit
  in the TSS. The stack and handler addresses must be canonical.
  The handler loads the CS cache and sets the accessed bit.
* A 64-bit frame saves SS, RSP, RFLAGS, CS and RIP in eight-byte
  slots after aligning RSP down to 16 bytes. Software vector numbers
  alone neither request a hardware error code nor classify the first
  event as a contributory exception. An interrupt gate clears IF,
  a trap gate preserves it, and delivery clears TF, NT and RF.
  In VM86 the monitor frame also carries the other segment selectors.
  The [VM86 helper](../model/vm86.sail) handles VME redirection of CD.

See [task descriptor checks](review-call.md#task-descriptor-checks)
for INT through a legacy task gate and its selector error codes.

On an absent gate for INT1 both hosts raised #NP(000Bh). The Xeon
saved the IP following F1 and the Ryzen saved the IP of F1. The
model selects the return address by vendor during this nested delivery.
See [SDM-93](intel-sdm-issues.md#sdm-93) and
[SDM-94](intel-sdm-issues.md#sdm-94).

### Real-mode flags

[SDM Vol. 2A p. 3-470](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=588)
clears AC. [APM Vol. 3 p. 195](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=1522)
also clears RF. The real-mode path used to leave both flags live.
A 16-bit IRET cannot restore AC, and a stale RF could suppress
an execution breakpoint on the handler's first instruction.
[The system tests](../system-emu/tests/test-basic.cpp) now check
AC after INT 21h and IRET, and AC and RF on #GP entry when the
vector exceeds the IVT limit.

In separate real-mode KVM probes, both hosts entered handlers
for CD 21, CC, F1, CE with OF set, and UD2 with AC clear. A
breakpoint at the first instruction of the UD2 handler delivered
#DB there, confirming that RF did not suppress the breakpoint.

### VM86 handler checks

The [monitor tests](../kvm/test-vm86.cpp) distinguish CC, CE and
F1 from CD 03, CD 04 and CD 01 at IOPL 0 with the VME redirection
bits clear. Only CD used the virtual IVT. With its bit set, CD 21
at IOPL 0 raised #GP(0) even when the gate was absent. At IOPL 3
that gate gave #NP(10Ah). A bad gate type or insufficient DPL
precedes the gate presence check. See
[SDM-843](intel-sdm-issues.md#sdm-843) and APM Vol. 2 Table 8-11.

Two checks in the VME path incorrectly treated multiple accesses
as one. [APM Vol. 3 p. 198](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=1525)
reads the byte containing the redirection bit and pushes three
words. For vector 21h, I/O-map base 28 selects byte zero of the
TSS and base 27 gives #GP(0). SP = 2 or 4 wraps between pushes.
SP = 3 or 5 gives #SS(0) after one or two stores. A fault restores
ESP and leaves earlier stores intact. With SS = 0 and SP = 008Ah,
the target came from the IVT before the frame overwrote it. See
[SDM-844](intel-sdm-issues.md#sdm-844).

After a valid gate, both CPUs reject a data target with #GP even
when P = 0. For absent code that conforms or has DPL 1, Xeon
raises #NP as in SDM p. 3-472. Zen 4 raises #GP, the fault listed
for these VM86 targets on APM Vol. 3 p. 201. The exception table
does not order the checks. The model uses the vendor profile for
this priority. On the new stack and target
cases the previous model differed in ten runs on AMD and fourteen
on Intel. After the fixes the focused VME and VM86 INT cases
passed 76/76 on each host, including both register fills, fresh
versus reused VMs, and model-only checks. The interrupt and return
encoding group passed 344/344, basic tests 180/180 and exception
tests 28/28 per host.

One difference remains for **present** but illegal VM86 targets.
The model follows SDM p. 3-472 and raises #GP(30h) for selector
33h before selecting a new stack. Zen 4 agrees. On the Xeon,
a DPL 1 target with null SS1 gave #TS(0) and a DPL 2 target
with absent SS2 gave #SS(38h). The Xeon set the accessed bit for
both targets and for conforming DPL 0 and nonconforming DPL 3
code. The latter two still gave #GP(30h). See
[SDM-845](intel-sdm-issues.md#sdm-845). From the build directory,
`kvm/kvm_vm86 --int-target` reports 0/8 mismatches on AMD and 8/8
on Intel. The CTest `kvm_vm86_int_observations` checks both complete
frames and the descriptor byte independently, passing 8/8 per host.

## IRET, IRETD and IRETQ

[exec_iret](../model/insn_dispatch.sail) separates frame size from
slot width. Previously CF and 66 CF in 64-bit code could leave the
saved stack pointer and SS on the stack. The 64-bit operand path
read GDT entries without checking the selectors. The common path
now validates CS and any return SS before changing the segment
caches, flags or privilege. It shares these descriptor checks with
legacy RETF.

* The three mandatory slots are IP, CS and FLAGS. In 64-bit code
  the default width is 32, 66h selects 16 and REX.W selects 64.
  All three widths also pop SP and SS, including at the same CPL.
  Outside 64-bit code the default follows CS.D and 66h reverses
  it. A protected return to an outer level also pops SP and SS.
  Real-mode IRETD checks EIP against CS.limit.
* A null CS, an out-of-bounds descriptor, invalid type or privilege,
  and IA-32e L = D = 1 give #GP. A non-present CS gives #NP. A
  non-null SS must be writable data at the return privilege. Its
  absence gives #SS with the selector. In 64-bit mode at CPL 0
  the Xeon rejected null SS selectors 1–3 and Zen 4 accepted them.
  Both rejected a null return SS for CPL 3 or compatibility code.
* On IRETQ to compatibility mode Intel used the low 32 bits of the
  target. AMD rejected all three tested high parts with #GP(0),
  including canonical 0000000100010010h and FFFFFFFF00010010h.
  Both rejected a noncanonical 64-bit code target.
* The original CPL controls IF and IOPL restoration. Arithmetic
  flags, TF, DF and NT come from the image. Wider frames also
  restore RF, AC and ID and at protected CPL 0 restore VIF and VIP.
  The VM bit cannot enter VM86 in IA-32e mode. A legacy CPL 0
  IRETD entering VM86 also restores ES, DS, FS and GS. The
  monitor tests distinguish entering VM86 from an IRET within it
  and exercise VME, IOPL, IF, VIF, VIP and TF.

See [SDM-95](intel-sdm-issues.md#sdm-95),
[SDM-96](intel-sdm-issues.md#sdm-96) and
[SDM-97](intel-sdm-issues.md#sdm-97).

### IRET frame fault priority

The [16-bit monitor](../kvm/test-vm86.cpp) unmapped the whole
return frame or just IP and CS. In protected and VM86 code both
hosts reported the FLAGS address in CR2 for the first case and
the CS address for the second. In IA-32e mode the
[interrupt tests](../kvm/kvm-tests-encoding.cpp) confirmed that
the FLAGS slot faults first for each available operand size.
NT set before IRET caused #GP(0) even with no mapped stack.
A set NT bit in the image was restored on return. In VM86
NT did not select a task return.

With both outer stack slots unmapped, a valid CS gave #PF at SS
on both hosts. A data selector for CS gave #GP(10h) on Intel but
the same #PF on AMD, consistent with APM Vol. 3 p. 404. This
also held for a 32-bit monitor returning to protected 16-bit
code. The [stack helpers](../model/mem.sail) now check FLAGS,
CS and IP in that order, then SS before SP where required.
The additional pops on entry to VM86 remain separate. See
[SDM-840](intel-sdm-issues.md#sdm-840).

In VM86 with IOPL = 0 and CR4.VME clear, #GP preceded a stack
fault. With VME set, 16-bit IRET took #SS on a limit violation
and #PF on a missing page. Intel rejected IRETD with #GP before
either check. AMD still read the frame first, as specified by
IRET_VIRTUAL in APM Vol. 3 pp. 407–408.

### NMI blocking across IRET

The [monitor](../kvm/test-vm86.cpp) sets and reads back KVM's
NMI state and compares the frames below the monitor's own ESP.
A pending NMI with IF clear saved the entry IP and blocked
further NMIs. INT 2 saved the next IP without blocking. Both
hosts unblocked on a successful IRETD to protected or VM86
code and kept the block on a LOCK decode fault.

With a null CS, Intel unblocked even on #GP, as specified by
SDM Vol. 3A §7.7.2. A pending NMI then saved the address of the
first instruction of the #GP handler. Clearing P on the #GP gate
gave the same result at the #DF handler. AMD kept the request
pending in both cases, as specified by APM Vol. 2 §8.1.4. On
AMD a pending NMI could survive KVM_SET_VCPU_EVENTS with
pending = 0 between tests. The harness now starts a fresh vCPU
after observing a pending request.

Without vNMI (Zen 2, or `kvm_amd vnmi=0`), KVM tracks NMI masking
in software. Its IRET intercept unmasks once RIP changes, even when
the IRET faults, and the NMI-window single step leaks TF into the
#GP frame. The null-CS cases are therefore checked only against
the model on such hosts.

[System tests](../system-emu/tests/test-smm.cpp) check IRET
inside SMM and restoration of the pre-SMI block by RSM. The
[VMX test](../system-emu/tests/test-vmx.cpp) checks a direct
NMI exit with IF clear. These checks do not cover virtual-NMI
windows, interrupt-controller routing, hardware task switching
or asynchronous timing.

After the fixes, both hosts passed 394/394 interrupt transfer
comparisons and 406/406 IRET, VME and NMI monitor comparisons.
The 92 focused monitor cases also matched a fresh vCPU with
`--check-reuse`. The system suites passed on both hosts
(SMM 9, VMX 49, basic 180, exceptions 28).

### IRET selector accesses

The [boundary tests](../kvm/test-vm86.cpp) in protected and VM86
code vary how many bytes of the CS slot precede a 16-bit SP wrap.
Both CPUs advance SP by four for IRETD. Xeon accepts two or three
bytes, whereas Zen 4 requires four. On an outer protected return
the final SS slot at an unmapped page shows the same distinction.
The [64-bit caller](../kvm/kvm-tests-encoding.cpp) verifies both
IRETD and IRETQ at this page boundary with an unchanged CPL.

Returning **to** VM86 differs from returning **within** VM86.
When GS ends at the page boundary, both hosts require all four
bytes. Treating GS like an outer protected SS gave four false
successes on Intel, with #PF at B000h on hardware. The VM86
extension follows the full dword pops on p. 3-492. Only its last
slot was isolated. See [SDM-809](intel-sdm-issues.md#sdm-809).

The 64-bit tests first revealed a harness error. System mode
left A20 disabled, so writes to the second MiB reached the first.
Enabling A20 and checking INT3 after a store at 1FFFFFh separates
that issue from the 12 remaining Intel SS access differences.

### Data segments on outer returns

[IRET and far RET](../model/insn_dispatch.sail) invalidate data
selectors that are unusable at the new CPL. In IA-32e mode both
hosts preserve the FS and GS bases across this implicit load. An
interrupt that returned to a thread with a null selector used to
destroy its thread pointer. See SDM Vol. 3A §3.4.4 and APM Vol. 2
§4.5.1 p. 80. The AMD profile follows the
[NullSelectorClearsBase](review-mov.md) rule. An explicit null load
clears both fields, while a return that changes CPL preserves both
base and limit for DS, ES, FS and GS. A null selector still marks
the cache unusable. A processor with that AMD feature clear leaves
these fields undefined on a null load and lies outside this profile.

The 64-bit and compatibility probes varied IRETQ and RETFQ, FS
and GS, selectors 0–3, 10h and 5Bh, WRMSR and WRFSBASE or WRGSBASE,
and two initial fills. Each host failed 80/96 tests in each set
before the base fix and passed 96/96 in each set afterwards.
The compatibility probe returned to 64-bit code for readback.
On AMD, KVM_GET_SREGS also showed limit zero after an explicit
null load and FFFFFFFFh after invalidation of selector 10h.
On the Xeon it showed FFFFFFFFh for both. The latter observation
does not determine a portable value for the inaccessible limit.

The [KVM regression](../kvm/kvm-tests-system.cpp) reads the
selector and uses the full 64-bit base for a user load. A
[protected-mode test](../system-emu/tests/test-basic.cpp) checks
all four AMD cached bases and limits on IRETD and RETF, then loads
an explicit null selector. The old cache reset lost the first
base, 12003h, even with the IA-32e fix.

### Legacy gate stack faults

INT and CALL share [stack validation and push order](review-call.md#gate-fault-order).
When the TSS names a null, out-of-range, wrong-RPL or read-only
SS1, both hosts delivered #TS. An absent SS1 gave #SS. In those
five cases Zen 4 saved RF = 0 and Xeon saved RF = 1. Both saved
RF = 1 on a limit violation with a valid SS1. The model follows
the fault-class rule (SDM Vol. 3B §20.3.1.1). We have no evidence
that every AMD processor makes the same distinction.

Run `kvm/kvm_vm86 --gate-rf` from the build directory for the
unmodified comparison of 16- and 32-bit CALL and INT gates with
both fills. Zen 4 differed on 40/48, Xeon on 0/48. The separate
CTest `kvm_gate_rf_observations` checks both frames against bytes
computed from the initial image, including the exact RF values.
It fails if either observed result changes.

## Jcc, JCXZ, JECXZ and JRCXZ

The 16 predicate codes have three indexed short forms and three
indexed near forms each. The even predicates in opcode order are
OF, CF, ZF, CF or ZF, SF, PF, SF unequal to OF, and ZF or SF
unequal to OF. Each adjacent odd code inverts its even partner.
[eval_cc](../model/rflags.sail) supplies the same bit to the
[short](../model/insn_dispatch.sail) and [near](../model/insn_baseline.sail)
decoders. Alternate spellings such as JA and JNBE share that code.

The seven E3 forms select CX at a16, ECX at a32 and RCX at a64.
The a16 and a64 cases each have two target widths and a32 has three.
They test zero without decrementing. Only a taken branch validates
the target. None of these instructions alters flags. The KVM cases
enumerate every assignment to the flags each predicate reads, and
separate address and target widths with counts containing bits 16
and 32. See [SDM-98](intel-sdm-issues.md#sdm-98).

## JMP

Each of EB, E9 and FF /4 has three near widths. The
[near branch helpers](../model/operands.sail) add the signed
displacement to the next IP for EB, E9 and Jcc. FF /4 takes a
register or a memory offset. In 64-bit code Intel ignores 66h
on near transfers. On AMD it requests 16-bit targets and, for E9
and 0F 8x, 16-bit displacement fields. REX.W overrides 66h. The
16-bit result wraps before checking CS.limit. An unmapped valid
target faults on fetch. See [SDM-99](intel-sdm-issues.md#sdm-99).

EA has two immediate far forms, with a 16- or 32-bit offset and a
16-bit selector, and gives #UD in 64-bit code. [FF /5](../model/insn_groups.sail)
requires memory. The default in 64-bit code is m16:32, 66h selects
m16:16 and REX.W selects m16:64 on Intel and m16:32 on AMD. The
[far transfer helpers](../model/mem.sail) read offset then selector,
check code access, presence and the target limit or canonicality,
and load CS and the new IP without pushing a frame or modifying
flags. Like [CALL](review-call.md), a far jump to compatibility code
uses the low dword of the offset. JMP through a [call gate](review-call.md#ia-32e-call-gates)
keeps CPL, leaves the stack untouched and rejects an inward transfer
to a nonconforming segment. This holds for legacy and IA-32e gates.
For legacy task gates and direct TSS selectors, JMP shares the
[descriptor checks](review-call.md#task-descriptor-checks) with CALL.
LOCK gives #UD on the conditional and unconditional branches.

## Evidence and limits

The first KVM run of the inherited 312 interrupt and return cases
had 234 failures on the Ryzen Threadripper 7980X and 242 on the
Xeon Platinum 8562Y+. These counts include wrong test expectations.
The original test treated a reserved high byte of an IDT entry as
a type field and expected high canonical compatibility return
addresses to succeed on both CPUs. The descriptor diagram and
measurements above explain the corrected expectations. The
comparisons of fault vectors, error codes, saved IP, SP and flags
remain in place.

* [KVM encoding tests](../kvm/kvm-tests-encoding.cpp) passed 320/320
  interrupt and return cases on each host. The jump cases passed
  1,246/1,246 on AMD and 1,248/1,248 on Intel. Only Intel has the
  additional m16:64 compatibility target with a high offset.
* [The 16-bit monitor](../kvm/test-vm86.cpp) compares registers,
  flags, memory and saved frames in protected mode and VM86. The
  focused control-transfer and IRET run passed 524/524 per host.
  The complete monitor at this revision passed all 32 KVM slices
  on each host plus the 32 model-only slices on AMD.
* [Basic tests](../system-emu/tests/test-basic.cpp) passed 129/129
  and [exception tests](../system-emu/tests/test-exceptions.cpp)
  passed 28/28 on each host. These include a conforming target,
  an undersized TSS and failure while delivering #DF.

The original real-mode tests use the system model. These tests
do not implement or validate hardware task switches, FRED or CET.
They leave some nested fault priorities and page crossings during
a stack switch untested. No undefined arithmetic flag was masked
for these transfers. The checks do not prove formal equivalence.
