# Halt, history reset, signed arithmetic and increment

| SDM Vol. 2A | Rows | APM Vol. 3 | Encoding |
| --- | --- | --- | --- |
| 3-439 HLT | 1 | 388 | F4h |
| 3-440 HRESET | 1 | — | F3 0F 3A F0 C0 ib |
| 3-448 IDIV | 1–4 | 184–185 | F6 /7 byte, F7 /7 word through qword |
| 3-451 IMUL | 1–4 | 186–187 | F6 /5 byte, F7 /5 word through qword |
| 3-451 IMUL | 5–7 | 186–187 | 0F AF /r word through qword |
| 3-451 IMUL | 8–13 | 186–187 | 6B /r ib, 69 /r iw or id |
| 3-457 INC | 1–6 | 190–191 | FE /0 byte, FF /0 word through qword, 40h–47h short |
| 3-459 INCSSPD/Q | 1–2 | 389–390 | F3 0F AE /5 register, REX.W for qword |

## HLT and disabled extensions

[HLT dispatch](../model/insn_dispatch.sail) rejects LOCK with #UD
[even in real mode](intel-sdm-issues.md#sdm-88). HLT raises #GP(0)
outside CPL 0. At CPL 0 the [VMX check](../model/vmx.sail) can
cause exit reason 12 with the decoded length. Otherwise HLT commits
the following IP and sets `SysHalted`, preserving flags. This matters
because [step](../model/fetch_execute.sail) skips the usual IP
advance on halt. The [system simulator](../system-emu/x86-system-sim.cpp)
waits for an interrupt with IF set and treats HLT with IF clear as
a terminal halt. Hardware can still wake for events such as NMI or
SMI. The differential tests cover entry, privilege and saved IP.
They do not exercise all wake sources or physical power states.

The [ISA checklist](x86-64-completeness-checklist.md) excludes
history reset and enabled shadow stacks. The model's
[CPUID](../model/insn_baseline.sail) leaves HRESET and CET_SS clear.
The checks below cover the disabled state.

* HRESET has [fixed ModR/M C0h](intel-sdm-issues.md#sdm-89) and
  ignores the immediate. With support it requires CPL 0 and EAX
  contained in IA32_HRESET_ENABLE, else #GP(0). EAX = 0 requests
  no action. Other enabled bits request the corresponding resets,
  preserving flags. A transactional execution aborts. Neither test
  CPU reports CPUID.(7,1):EAX[22]. Sail rejects F0h in the 0F 3A
  map with #UD. The APM has no corresponding instruction.
* Both hosts report CET_SS, but the guest runs with CR4.CET clear.
  [Group 15](../model/insn_baseline.sail) rejects F3 /5 with #UD,
  as required with CET disabled, in real and virtual-8086 modes
  or with LOCK. Enabled execution requires user shadow stacks at
  CPL 3 or supervisor shadow stacks otherwise. The count is the
  low byte. The first and last shadow stack elements are checked
  before advancing SSP by count × 4 or count × 8 without changing
  flags. For zero, the SDM still reads the top, and the APM names
  that address twice. Enabled execution and its #PF paths remain
  outside the model.

## IDIV, IMUL and INC

[Operand sizing](../model/operands.sail) uses CS.D outside 64-bit
mode and a dword default in 64-bit mode. 66h switches word and
dword, while REX.W selects qword. The short INC forms are word or
dword outside 64-bit mode and REX prefixes in 64-bit mode.
[ModR/M decoding](../model/insn_modrm.sail) uses unextended opcode
digits and [REX.B for r/m](intel-sdm-issues.md#sdm-92). REX
replaces the four high-byte register encodings with low bytes.
[Register writes](../model/regs.sail) preserve unselected bits for
bytes and words. A dword write clears the high half in 64-bit mode.
That half is undefined in compatibility mode.

[Group 3](../model/insn_groups.sail) reads the operand before
modifying any implicit register. IDIV divides signed AX or the
double-width DX:AX, EDX:EAX or RDX:RAX. The [division helpers](../model/prelude.sail)
truncate toward zero and give a nonzero remainder the dividend's
sign. AL receives the quotient and AH the remainder for byte
division. Wider divisions use the low and high registers respectively.
A zero divisor or [out-of-range quotient](intel-sdm-issues.md#sdm-90)
raises #DE before writeback. The six arithmetic flags are undefined
on success.

IMUL /5 multiplies the accumulator by the [read-only r/m source](intel-sdm-issues.md#sdm-91)
and writes the full product to AX or the corresponding pair.
[0F AF](../model/insn_baseline.sail) multiplies the old destination
by r/m. [6Bh and 69h](../model/insn_dispatch.sail) multiply r/m
by an immediate fetched before resolving any IP-relative address.
6Bh sign-extends a byte. 69h uses a word for word operands and a
dword otherwise, sign-extended for qwords. The latter three opcodes
write the low half to ModR/M.reg. All forms set CF and OF when
the full product differs from its sign-extended low half and clear
both otherwise. SF, ZF, AF and PF are undefined.

INC adds one modulo the selected width. The [flag helper](../model/rflags.sail)
preserves CF, sets OF on the largest signed input, sets AF for a
low nibble of Fh and computes SF, ZF and low-byte parity. Only a
memory INC accepts LOCK. It checks write access before updating
flags. IDIV and IMUL require a read. [Segment and address checks](../model/mem.sail)
can raise #SS or #GP before paging, including #GP for INC through
a read-only data segment. CPL3 alignment checking remains a shared
gap. The tests do not establish interprocessor atomicity.

## Evidence

Focused runs used the model at `9ae5efa` on the Threadripper 7980X
and Xeon Platinum 8562Y+. Each host passed all of the following.

* [Signed arithmetic and increment](../kvm/kvm-tests-alu.cpp) ran
  1,000 cases with both register fills. All 23 arithmetic forms
  ran successfully, including register and memory sources wherever
  encodable in 64-bit and 32-bit compatibility mode. The 428 and
  312 normal cases respectively check signs, quotient and product
  limits, high bytes, aliases and carry preservation. The 116 #DE,
  72 #UD and 72 #PF cases retain the faulting flags and distinguish
  an INC write from IDIV and IMUL reads.
* [System halt and disabled extensions](../kvm/kvm-tests-system.cpp)
  ran 36 cases at CPL 0. The 106 System fast call cases include ten
  new CPL3 HLT, LOCK HLT and INCSSP cases reached through SYSRET.
* A separate [16-bit monitor](../kvm/test-vm86.cpp) run covered
  192 cases in protected and virtual-8086 mode with both fills.
  These include all six headings, 66h, SS:[0100h] and short INC.
  A hardware-only real-mode KVM probe checked F4h, 66h F4h,
  LOCK HLT, HRESET and INCSSPD.
* An independent native byte check compared all 4,210,433 successful
  IDIV dividend/divisor pairs with signed C++ division and remainder.
  It also checked all 65,536 single-operand IMUL products with CF and
  OF and all 512 INC input and CF pairs with defined arithmetic flags.

The [IMUL property](../proofs/prop_imul_flags.sail) compares the
overflow expression using the model's reduction helper against a
full sign-extension test for an arbitrary double-width product.
Z3 returned `unsat` for all four widths. This checks the flag
expression only, leaving multiplication, decode and register writes
to the comparisons above. Reproduce from the repository root with

```sh
mkdir -p build
sed -n '/^val or_reduce /,/^function is_nonzero/p' model/branchless.sail >build/imul-ops.sail
sail --smt -o build/imul model/prelude.sail model/core_types.sail \
  build/imul-ops.sail proofs/prop_imul_flags.sail
for f in build/imul_prop_*.smt2; do z3 "$f"; done
```
