# PUSH, PUSHA / PUSHAD and PUSHF / PUSHFD / PUSHFQ

Intel SDM 093 Vol. 2B pp. 4-522–529 covers 20 opcode rows with
[31 indexed forms](instruction-forms.tsv). The AMD references below
use APM 4.11 Vol. 3 pp. 297–301.

## PUSH

- Rows 1–6 (`FF /6`, `50+rd`) select a word, dword or qword from
  memory or a register. The source uses the original SP, ESP or
  RSP. This also applies when [decoding a memory
  source](../model/insn_groups.sail) based on the stack pointer.
  A source #GP, #SS or #PF precedes the implicit stack store.
- Rows 7–9 (`6A ib`, `68 iw/id`) give six immediate forms.
  Sign-extend the byte to the operand size and the dword to a qword
  for 64-bit operands. A 16-bit operand takes two immediate bytes
  with 68h. In 64-bit code PUSH defaults to a qword. 66h selects a
  word and REX.W following 66h selects a qword on both hosts.
  See [SDM-250](intel-sdm-issues.md#sdm-250).
- Rows 10–15 give 14 selector forms. ES, CS, SS and DS use
  06h, 0Eh, 16h and 1Eh and raise #UD in 64-bit code. FS and GS
  use 0F A0h and 0F A8h. A word stores the selector and a qword
  stores it zero-extended. For a dword slot the SDM permits two
  behaviors. [`push_segreg`](../model/mem.sail) writes the low
  word on Emerald Rapids and the complete zero-extended dword on
  Zen 4. The high bytes of a prefilled slot, a page boundary and
  the 16-bit SS limit distinguish these choices.

SDM Vol. 2B p. 4-522 explicitly leaves the upper word unmodified
when the store is 16 bits. In this case the processor preserves
the prefilled A5A5h and requires only two writable bytes. An
undefined word in a four-byte write would model neither property.
APM Vol. 2 §6.3.1 and Vol. 3 pp. 297–298 describe the selector
and push size without specifying the high word or marking it
undefined. The zero-extension rule for MOV on APM Vol. 3 p. 240
applies to its register destination. For PUSH, a four-byte store
with zeros in the upper word is the observed Zen 4 choice. See
the [paired boundary tests](review-pop.md#segment-registers).

The [stack helpers](../model/mem.sail) wrap the decrement at the
stack address size before adding SS.base. SS.B selects SP or ESP
outside 64-bit code. In 64-bit code they use RSP. The 67h prefix
affects explicit memory addressing alone. Both hosts reject LOCK,
including with a faulty address. These instructions preserve flags.

## PUSHA and PUSHAD

Both forms use 60h and reject 64-bit code. The original model used
one 16- or 32-byte store. It faulted on legal SP wrap, discarded
earlier stores on a later fault and could report the wrong CR2.
[`exec_pusha`](../model/insn_dispatch.sail) now writes eight
operand-sized slots in register encoding order and commits SP or
ESP after the final store. The fifth slot gets the original SP or
ESP at operand width. This uses a fixed loop.

For example, a PUSHA with SP = 2 in a 16-bit stack writes AX at
offset 0, CX at FFFEh and finishes at FFF2h. With SP = 3 it writes
AX at offset 1 and faults on CX, leaving SP = 3. With a missing
lower page and SP = 1005h, PUSHAD writes EAX at 1001h then takes
a write #PF on ECX at 0FFDh. In VM86 and protected code a slot
spanning the limit gives #SS(0). See
[SDM-247](intel-sdm-issues.md#sdm-247).

## PUSHF, PUSHFD and PUSHFQ

All three forms use 9Ch. The [decoder](../model/insn_dispatch.sail)
uses the same default widths as PUSH. The dword and qword images
clear RF and VM. In VM86 at IOPL below 3 the CPU checks CR4.VME
and requires the word form before touching the stack. A permitted
word push then saves VIF in the IF position and sets both IOPL bits.
At IOPL = 3 it saves ordinary flags. PVI does not redirect PUSHF
in protected mode. See [SDM-248](intel-sdm-issues.md#sdm-248) and
[SDM-249](intel-sdm-issues.md#sdm-249).

## Evidence and limits

- On both hosts the [16-bit and VM86 cases](../kvm/test-vm86.cpp)
  against `210dbf3` passed all 316 single-push and flag cases.
  PUSHA and PUSHAD failed 360 of 420 cases. These cover both
  operand sizes, all byte offsets near the limit, a missing page
  at each store and slots spanning pages. They compare both fills,
  registers, fault frames, CR2 and memory.
- A real-mode KVM probe ran 72 cases per host. It executed 54h,
  60h and 9Ch with and without 66h, varying SP from zero through
  one byte beyond the total push size. Both hosts completed 32,
  entered the vector-12 handler in 28 and reported shutdown in 12.
  The [system test](../system-emu/tests/test-basic.cpp) checks these
  outcomes including the saved IP. The model uses a terminal #MC
  to represent shutdown. The probe observed different register
  states on the shutdown exits. It supplies no common post-shutdown
  register values.
- With the generated `ecbfcba` model, both hosts passed the 72
  real-mode checks, all 740 VM86 and protected 16-bit comparisons
  (including four selector cases) and all 434 comparisons in
  [Push widths and Pop segment](../kvm/kvm-tests-baseline.cpp)
  in compatibility and 64-bit code. The latter total includes
  the paired POP selector tests. These runs used the new test
  sources and a copy of the integration libraries.

All 31 forms use baseline instructions. The model has no CPL3
alignment check (#AC). The tests sample stack and source limits,
page crossings and noncanonical addresses. They do not exhaust
expand-down stacks, other CPU generations or all privilege levels.
