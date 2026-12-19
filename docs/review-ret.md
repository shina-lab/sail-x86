# RET and RETF

Intel SDM 093 Vol. 2B pp. 4-569–581 has four opcode rows with
[12 indexed forms](instruction-forms.tsv). Compare AMD APM 4.11
Vol. 3 pp. 311–312 for near returns and pp. 313–317 for far returns.
These are baseline instructions. LOCK raises #UD before the stack
access. A successful RET leaves the flags unchanged.

## Near returns

Rows 1 and 3 (`C3`, `C2 iw`) pop one unsigned 16-, 32- or 64-bit
offset. Word and dword forms follow CS.D and 66h outside 64-bit
code. In 64-bit code Intel ignores 66h, while AMD accepts the
word form. Neither host offers a dword near return in 64-bit code.
[`opsize_forced64` and `branch_near`](../model/operands.sail)
select the width and validate the offset. An out-of-limit or
noncanonical target causes #GP(0) at RET. A valid but unmapped
target instead causes a fetch #PF with the new IP and stack pointer.

The operand size gives the slot width. SS.B selects SP or ESP
outside 64-bit code, which always uses RSP. The 67h prefix does
not select a different stack pointer. The immediate is an
unsigned byte count. The old implementation always added it to
RSP. A carry from a 16-bit SP could change ESP[31:16].
[`release_return_bytes`](../model/insn_dispatch.sail) now adds
at the active stack width on both near and far returns.

## Far returns

Rows 2 and 4 (`CB`, `CA iw`) pop offset and CS in two 16-, 32-
or 64-bit slots. In 64-bit code the default is 32, 66h selects 16
and REX.W selects 64. On both hosts the selector is accessed first.
For instance, with both qword slots unmapped from 200000h, CR2 was
200008h. [`pop_far_pointer`](../model/mem.sail) now wraps each
slot address at stack width. The Xeon reads only the low word of
a selector slot. Zen 4 reads the entire slot. A slot crossing the
SS limit or a noncanonical stack access gives #SS(0).

- Real mode and VM86 validate the offset against CS.limit before
  installing the popped selector and its paragraph base. A dword
  offset above FFFFh faults on a normal 64 KiB code segment.
- In protected and IA-32e modes [`exec_retf`](../model/insn_dispatch.sail)
  shares the [IRET](review-control.md) descriptor checks. A null CS
  gives #GP(0). Validate table bounds, executable type, privileges,
  L/D attributes and presence. A non-present CS gives #NP(selector).
  Check the target against the destination limit or for canonicality.
  On a qword return to compatibility mode Intel uses the low dword
  of RIP. Zen 4 compares the full offset with the limit.
- A return to an outer level skips the callee's arguments before
  reading the outer stack pointer and SS. The two hosts again use
  different selector read widths. For a different RPL, Zen 4 reads
  the outer stack even before rejecting an invalid CS. The Xeon
  validates CS first. The APM action on p. 315 shows the two pops
  without first skipping the arguments. The description on p. 313,
  the SDM and both hosts place the skip before those pops.
- A user return needs a non-null, writable stack with matching RPL
  and DPL. A non-present SS gives #SS(selector). After validating
  both descriptors and completing accessed-bit writes, install the
  new stack, apply the same byte count on it, update CPL and clear
  [unusable data selectors](review-control.md#data-segments-on-outer-returns).
  Loading CS determines whether execution
  continues in 64-bit or compatibility mode. The old IA-32e path
  missed descriptor faults and the second argument release.

See [slot boundaries](intel-sdm-issues.md#sdm-281),
[descriptor faults](intel-sdm-issues.md#sdm-282),
[outer RSP](intel-sdm-issues.md#sdm-283),
[target checks](intel-sdm-issues.md#sdm-284) and
[exception tables](intel-sdm-issues.md#sdm-285).

## Evidence and limits

- With the pre-fix generated model `ecbfcba`, the
  [RET frames](../kvm/kvm-tests-baseline.cpp) comparisons failed
  180 of 396 cases on Zen 4 and 204 of 400 on Emerald Rapids.
  The [VM86 and protected 16-bit tests](../kvm/test-vm86.cpp)
  failed 40 of 260 cases per host. The comparisons include both
  initial fills, the saved stack pointer, fault locations, selector
  error codes and CR2. An outer return reaches a ring-3 HLT so that
  the resulting #GP frame exposes the new stack.
- A real-mode KVM probe ran 33 cases on each host, including
  15- and 16-byte encodings, a wrapped selector slot and an
  invalid offset concurrent with an incomplete selector. With SP
  at FFFAh and an offset of 10080h in a dword far frame, Zen 4
  delivered #SS and the Xeon #GP. The [real-mode regression](../system-emu/tests/test-basic.cpp)
  covers both profiles.
- The fixed `f9a0035` libraries passed 396/396 RET frames on Zen 4,
  400/400 on the Xeon and 260/260 VM86 and 16-bit comparisons per
  host. The Xeon has four extra noncanonical-target comparisons
  because its 66h near returns still consume a qword. Both hosts
  also passed all 14 selected system tests covering real-mode
  stack limits, call gates, RETF and IRET.

These tests sample descriptor and stack faults. They do not cover
every call-gate transition, conforming descriptor, expand-down
stack or simultaneous fault. CET and FRED are disabled. CPL3
alignment checks (#AC), speculative execution and ordering are
outside these comparisons. See the [integration record](review-runs.md)
for subsequent suite results.
