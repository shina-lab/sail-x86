# CALL · 3-121 · Partial

Compared the ten opcode rows and the operation, flags and exceptions in
[SDM 093, Vol. 2A, pp. 3-121–137](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=239)
with [APM 4.11, Vol. 3, pp. 136–145](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=1463)
and the paths below. The [index](instruction-forms.tsv) splits row 2 by
the width of the return address.

| Rows | Code | Decode and execution |
| --- | --- | --- |
| 1–2 | `CALL_REL16`, `CALL_REL32_32`, `CALL_REL32_64` | E8 adds the signed displacement to the address after the instruction. `relative_target` truncates the sum to the operand width. The 64-bit form has a 32-bit displacement. |
| 3–5 | `CALL_RM16`, `CALL_RM32`, `CALL_RM64` | FF /2 reads a register or memory at operand width and zero-extends it. This includes computing an SP-based address before the push. |
| 6–7 | `CALL_PTR1616`, `CALL_PTR1632` | 9A fetches a 16- or 32-bit offset and then a 16-bit selector. It raises #UD in 64-bit mode. |
| 8–10 | `CALL_M1616`, `CALL_M1632`, `CALL_M1664` | FF /3 takes a memory pointer in offset-then-selector order. A register raises #UD. REX.W selects a 64-bit offset on Intel and a 32-bit offset on AMD. Both use 64-bit return slots. |

[E8 and 9A](../model/insn_dispatch.sail) and [FF](../model/insn_groups.sail)
reject LOCK. Outside 64-bit mode CS.D and 66h select the operand width.
For [near calls](../model/operands.sail) in 64-bit mode Intel ignores
66h. AMD allows 66h to select the 16-bit form unless REX.W overrides
it. Neither CPU has a 32-bit near return slot in 64-bit mode. Far
indirect calls there default to 32-bit slots and 66h selects 16 bits.
CALL preserves flags unless a task switch occurs. No flag is undefined
on the ordinary paths. No test here masks an arithmetic flag.

## Direct code targets and fault order

The `CALL transfers` [KVM cases](../kvm/kvm-tests-encoding.cpp) include
both register and memory near operands, a call through the top of the
stack, unmapped sources and targets, invalid encodings and transfers
between 64-bit and compatibility code. The 16-bit CS sequence installs
a nonzero base before executing E8, FF /2 and 9A with and without 66h.
The harness now restores the entire cached CS between trials. Restoring
only the mode bits and selector leaked the base and limit into the next
trial. A static listing decoded at the starting bitness cannot identify
all the instructions after a mode change.

With the corrected CS setup and the old model, the 138 trials including
both initial fills had 30 mismatches on the AMD Threadripper 7980X and
36 on the Intel Xeon Platinum 8562Y+. The 52 additional
[protected 16-bit and virtual-8086 trials](../kvm/test-vm86.cpp)
had 36 mismatches on each CPU. These measurements preceded the Sail
fixes. The monitor compares the saved exception frame, registers and
application memory, including bytes written before a later fault.

* Near CALL saves the low operand-width bits of the next IP. A target
  beyond CS.limit raises #GP(0) before transferring. A noncanonical
  target in 64-bit mode does likewise. A valid unmapped target faults
  on the next fetch, after the push. Both CPUs give a stack #PF priority
  over a CS limit fault. On the latter fault only Intel left the saved
  IP in memory. The AMD path checks the stack write without storing.
  The target check also covers near JMP, taken conditional and loop
  branches, and near RET.
* [Stack accesses](../model/mem.sail) use SS.B outside 64-bit mode.
  Each push and pop checks the whole interval against SS, including
  expand-down limits. An out-of-bounds access raises #SS(0). Both
  machines wrap SS.base + offset at 32 bits outside 64-bit mode. The
  64-bit path checks the canonicality of the stack access.
* Protected far calls to code validate the selector before pushing.
  Null selectors give #GP(0). Bounds, type, privilege and invalid
  IA-32e L=D=1 descriptors give #GP(selector). Non-present code gives
  #NP(selector). Nonconforming code requires DPL = CPL and RPL ≤ CPL.
  Conforming code requires DPL ≤ CPL. The new CS retains the caller's
  CPL. [Compatibility tests](../kvm/kvm-tests-compat.cpp) also exercise
  null, data and privilege-invalid selectors and a return with RETF.
* A single combined write hid which slot faulted. The model now pushes
  the padded old CS and next IP separately. With both slots unmapped,
  CR2 names the CS slot. If the second push faults, the first store
  survives and the faulting instruction retains its old SP. With a
  16-bit stack and two dword pushes, SP = 4 succeeds. CS goes to
  SS:0000h and EIP to SS:FFFCh. SP = 1–3 faults on CS and SP = 5–7
  faults on EIP. Both CPUs also left both slots written for a target
  offset beyond the new CS limit.
  See [SDM-40](intel-sdm-issues.md#sdm-40) for the six-byte stack check
  and near CALL fault order.
* Far CALL and JMP now check the destination code limit for a non-64-bit
  target. For an Intel m16:64 pointer into compatibility code, even a
  noncanonical offset is truncated to 32 bits before this check. A
  64-bit destination still requires a canonical target.

## Legacy call gates

The legacy gate path checks gate and target privilege and presence,
uses the gate width for the slots, and obtains an inner-level stack
from the TSS on a privilege change. The APM summary on p. 139 reverses
the push order shown by its operation on p. 143. The model follows the
operation and the SDM. It saves SS and SP first, copies parameters,
then saves CS and the next IP. Existing [system tests](../system-emu/tests/test-basic.cpp)
cover real-mode 9A, same-privilege gate faults and legacy privilege
stacks. The monitor also varies the legacy gate and stack widths.

## IA-32e call gates

[CALL](../model/mem.sail) and [JMP](review-control.md#jmp) use the
same descriptor checks (SDM pp. 3-130–134 and 3-509, APM Vol. 3
pp. 142–143). A 16-byte gate is required even from compatibility
code. Both halves must fit in the descriptor table. Type Ch, gate
DPL, presence, target privilege, L = 1 and D = 0 are checked. The
gate supplies all 64 offset bits. The pointer's offset, parameter
count, target selector RPL and operand size do not select a new
target or slot width.

At the same privilege CALL saves CS then the return IP. An inward
transfer reads RSPn at TSS + 4 + 8n and also saves SS and RSP before
those two slots. Each slot is eight bytes. SS becomes null with the
new RPL. There is no stack realignment. See
[SDM-808](intel-sdm-issues.md#sdm-808). The [system cases](../system-emu/tests/test-basic.cpp)
use an LDT gate and GDT target, ring 0–2 stacks, a high target,
an inaccessible old stack and short TSS and LDT limits.
The [KVM programs](../kvm/kvm-tests-encoding.cpp) also enter from
CPL 3 via IRETQ. A return to compatibility code clears the prior
ring-0 DS. The valid pointer uses SS, with a separate null-DS case.

## Copying parameters

For a legacy gate with count n, the [frame writer](../model/mem.sail)
pushes old SS and SP, then reads and pushes each slot in turn from
n−1 down to zero before saving CS and IP. APM Vol. 3 p. 143 shows
indices n through 1. Distinct source bytes and a sentinel beyond
the last argument rule out that indexing on both hosts. The gate
selects the slot size. SS.B on the old stack determines whether
each slot address wraps at 16 or 32 bits. A slot crossing the
segment limit raises #SS.

SDM Vol. 2A pp. 3-131–132 assigns the new CPL after copying.
On the Xeon a missing source page faults with error 4 and a
supervisor-only page with error 5. APM Vol. 3 p. 143 changes CPL
first. On Zen 4 a missing source page gives error 0 and a
supervisor-only page succeeds. Both CPUs use supervisor writes on
the destination. If the first push faults, it takes precedence
over the source fault. If SS and SP fit, the first argument read
precedes its push. The caller's CPL survives a failed transfer.

The [monitor](../kvm/test-vm86.cpp) crosses 16- and 32-bit gates
and old stacks with counts 3 and 31, nine page or limit layouts
and two initial fills. Reading all arguments before the first
push caused 128 of 144 trials to differ per host. With interleaved
accesses all 144 agree on each host, including the page fault
address and the part of the frame already written.

## Gate fault order

[SDM-807](intel-sdm-issues.md#sdm-807) describes a discrepancy with
both manuals. We follow the observed push order for these defined
effects. An out-of-limit legacy target with an unmapped stack page
gives #PF on the first failing push, including its address in CR2.
If the pushes succeed, #GP(0) leaves the frame in memory and the
caller's registers intact. Both processors showed the same ordering.

* The [legacy monitor](../kvm/test-vm86.cpp) uses ring 3 as caller,
  ring 1 for the gate destination and ring 0 for exception handling.
  Page faults at every split of the 16- and 32-bit CALL and INT
  frames exposed 108 differences per host before the push-order fix.
  Four complete frames with two initial fills provide eight controls.
* A separate calculation from the input image checked 40 invalid
  target cases per host. Both hosts matched the predicted frame
  bytes, vector, error code and CR2 in every case. This includes
  same-level, inward and conforming transfers. The final comparison
  uses the ordinary full-state KVM tests.
* For a noncanonical 64-bit gate target, the early check disagreed
  on four CALL cases per host. The saved return address was 1001Eh
  and the CS slot held 08h or 48h. JMP left both slots untouched.
  The handler ran on IST1. Both zeroed and prewritten stack tests
  use a guest IDT. The remaining difference for a rejected SS1
  is recorded [with INT](review-control.md#legacy-gate-stack-faults).

## Task descriptor checks

For legacy CALL and JMP, [the far transfer helpers](../model/mem.sail)
compare CPL and RPL with the DPL of the descriptor named by the
instruction. A task gate supplies a second selector. Its RPL and
the destination TSS DPL do not restrict entry. For INT 80h,
[the IDT path](../model/interrupts.sail) checks the gate DPL against
CPL, including from VM86. SDM Vol. 3A §10.3 explicitly covers INT n.
[APM Vol. 2 p. 383](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=845)
exempts software interrupts here, but both guests raised #GP(402h)
for the low-DPL gate even with an absent TSS behind it.

An inaccessible gate or a missing gate reports the gate index.
Once through it, the error code names the TSS selector. The target
must name an available 16- or 32-bit TSS in the GDT. A wrong type
or a busy TSS gives #GP, an absent TSS gives #NP, and a short TSS
gives #TS before saving the old task. See
[SDM-849](intel-sdm-issues.md#sdm-849) and
[SDM-850](intel-sdm-issues.md#sdm-850).

The [legacy monitor](../kvm/test-vm86.cpp) tests both immediate
offset widths of CALL and JMP, protected-mode and VM86 INT, and
two initial fills. Of 184 gate and descriptor checks, 136 differed
on each host when Sail rejected every task transfer with #GP.
A separate direct CALL sweep with a valid ring 0 destination and
CR4.CET clear covered limits 29h–30h and 65h–6Ch. The first limits
to reach the target HLT were 2Bh and 67h on both guests.

For the 40 short-TSS cases, the Xeon guest takes #TS at IP 100h.
On AMD under KVM the next INT3 runs without entering the target
task. This is consistent with Linux v7.2
(`arch/x86/kvm`). In `svm/svm.c`, `task_switch_interception` advances
RIP before emulation. In `emulate.c`, the limit check requests #TS
but `emulator_task_switch` returns EMULATION_OK for the propagated
fault. In `x86.c`, `kvm_task_switch` writes RIP and RFLAGS without
injecting that fault. This guest result does not establish an AMD
processor difference. Sail follows the documented #TS on both profiles.
`kvm_vm86 --task-limit` retains the direct comparison.
`--check-task-limit` independently checks each saved frame,
including the old IP, RF and the presence or absence of an error code.

## Outstanding work

After the descriptor checks, Sail still raises #GP for a valid task
switch. Saving and loading task state remain unimplemented. This
pass does not cover CET shadow stacks or IBT, FRED,
CPL 3 alignment checking, or every #TS, #SS and #PF combination on
a stack switch. The [far-pointer tests](review-arpl.md#related-far-pointer-loads)
exercise address-size wrap between the offset and selector reads of
FF /3 in virtual-8086 and 16-bit protected mode. The samples do not cover
every real-mode or legacy protected-mode addressing form. There is
no independent equivalence proof.
