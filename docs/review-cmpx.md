# String comparisons and compare-exchange

The [form index](instruction-forms.tsv) assigns ten forms to these
three headings. Page references use Intel SDM 093 and AMD APM 4.11,
Vol. 3 revision 3.39. The [KVM cases](../kvm/kvm-tests-misc.cpp)
run with both arithmetic flag and register backgrounds. They keep
the full state comparison, including saved flags, fault address,
error code, memory and preserved registers.

## CMPS

SDM Vol. 2A pp. 3-181–184 and APM pp. 165–166 (PDF 1492–1493)
specify four encodings. Rows 1/5, 2/6, 3/7 and 4/8 name the same
implicit operands with and without size annotations. The [decoder and
string helpers](../model/insn_dispatch.sail) select byte for A6 and
word, dword or qword for A7 according to operand size. REX.W selects
qword only in 64-bit mode. LOCK raises #UD. Scalar floating-point
CMPSD has a separate heading.

* The first address uses DS with the optional override and SI, ESI
  or RSI. The second always uses ES with DI, EDI or RDI. Both indices
  advance by the element size or its negative for DF = 1, truncated
  to the address size, after both reads succeed.
* `update_flags_sub` subtracts the second value from the first.
  CF and AF report unsigned and low-nibble borrow, OF signed overflow,
  SF the sign, ZF zero and PF even parity of the low byte. The order
  in which the reads fault is independent of this subtraction.
* For SDM Vol. 2B pp. 4-565–568 rows 1–4 under each prefix, F3
  continues while equal and F2 while unequal. The count uses address
  size. Zero skips the comparison. Only completed iterations decrement
  the count and only the new ZF can terminate a comparison early.

The `CMPS operands` cases cover every width in both directions, early
termination with count remaining, FS on the first source, LOCK and
an address-size override selecting CX in compatibility mode. The
`String comparison faults` cases exposed two differences.

* When both addresses fault, both KVM hosts report the ES operand
  first except for REPE CMPSB on Zen 4, which reports the SI operand.
  Reversing DF and changing the count and page offset in separate
  probes retained this distinction. CR2 showed the wrong operand in
  38 AMD and 42 Intel cases before the fix. A Zen 2 EPYC 7V12
  reports the ES operand for REPE CMPSB as well. The model selects
  the order with the `repe_cmpsb_source_first` register, which the
  [harness](../kvm/kvm-harness.cpp) sets on AMD family 19h and
  later. Zen 3 has not been checked.
* When the next source or scan faults after one comparison, Zen 4
  saves the last comparison's flags. The Xeon restores the original
  flags as specified on pp. 4-566 and 4-568. This affects SCAS as well
  as CMPS. There were 77 AMD saved-flag differences before the fix.
  [Exception handling](../model/fetch_execute.sail) selects the rule
  by vendor and instruction and resets it for the next instruction.

`REP addr32 first fault` exposed 20 more mismatches on the Xeon.
The high halves cleared before a first-iteration page fault for
MOVS, STOS, LODS, CMPS and SCAS follow the [zero-count
rule](intel-sdm-issues.md#sdm-04). INS and OUTS preserve RCX on
that fault. See the [restart question](intel-sdm-issues.md#sdm-44).
The new selections depend on CPU profile, instruction and address
or operand size. They add no operand-value branches.

## CMPXCHG

SDM Vol. 2A pp. 3-194–195 rows 1–4 and APM pp. 167–168 (PDF
1494–1495) describe 0F B0 /r for bytes and 0F B1 /r for words,
dwords and 64-bit-mode qwords. The [execution path](../model/insn_baseline.sail)
takes ModR/M.reg as source, r/m as destination and AL, AX, EAX or
RAX as accumulator. High-byte codes 4–7 select AH, CH, DH and BH
without REX and SPL, BPL, SIL and DIL with plain REX. LOCK is legal
only on memory.

The subtraction is accumulator minus old destination and sets the
same six flags as CMPS. Equality replaces the destination. Failure
loads the old destination into the accumulator. For dword registers
the model selects the entire result after extension so a suppressed
write preserves the old high half. Reading the accumulator after
the destination update handles aliases including EAX as destination.
[Baseline cases](../kvm/kvm-tests-baseline.cpp) include AH sharing
AX. [Read-modify-write access](../model/operands.sail) checks write
permission before loading memory and writes the original value on
failure. See the [ZF and writeback question](intel-sdm-issues.md#sdm-45).

## CMPXCHG8B and CMPXCHG16B

SDM Vol. 2A pp. 3-196–198 rows 1 and 2 and APM pp. 169–170
(PDF 1496–1497) describe 0F C7 /1. A register destination raises #UD.
The memory width is eight bytes even with 66h, or sixteen with
REX.W. LOCK is allowed. CX8 is present in the model profiles. The
wide path checks CX16 before requiring 16-byte alignment, with #GP
before paging for misalignment. See the [missing-feature
question](intel-sdm-issues.md#sdm-46).

ZF alone changes. The model compares both halves against EDX:EAX
or RDX:RAX, writes ECX:EBX or RCX:RBX on equality and writes the old
memory value and loads the accumulator pair on failure. The same
dword extension rule applies independently to both accumulators.

`CMPXCHG operands` covers both register and memory outcomes across
the scalar widths and both memory widths, including LOCK, invalid
encodings, mismatch in each half, 66h, write page faults, and aligned
and misaligned operands. The two hosts each passed all 214 cases and
all 92 `CMPS operands` cases in the focused run.

## Evidence limits

The [four scalar](../proofs/prop_cmpxchg.sail) and [two pair](../proofs/prop_cmpxchg8b.sail)
Sail properties returned `unsat` for counterexamples with
`sail --smt --smt-auto --smt-auto-solver z3`. They check isolated
selection expressions. The pair properties include equality, the
store value and both full accumulator registers. These proofs do
not cover decoding, flags from subtraction, access checks or atomicity.

Hardware runs used KVM on a Threadripper 7980X and Xeon Platinum
8562Y+ in 64-bit and 32-bit compatibility mode. Both expose CX16.
[Additional 16-bit tests](../kvm/test-vm86.cpp) in protected and
virtual-8086 modes passed on both machines. Each ran 40 CMPS cases
including a segment-limit fault, 48 CMPXCHG register and locked
memory cases, and eight CMPXCHG8B cases with the default operand
size. Both comparison outcomes and both initial fills are covered.

Other CPU generations, real mode, CPL3 alignment checks,
asynchronous interruptions and atomicity under contention remain
outside these runs. Code inspection covered default 16-bit sizing
and the shared segment, alignment and paging paths.
The high halves of dword writes outside 64-bit mode can be undefined.
None of these forms requires masking an arithmetic flag.
