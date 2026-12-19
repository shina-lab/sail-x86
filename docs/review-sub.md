# Integer and floating-point subtraction

Compared all 37 [indexed forms](instruction-forms.tsv) with Intel SDM
093 Vol. 2B and AMD APM 4.11. Page numbers refer to printed pages.

| SDM | Family | Rows | APM | Opcodes |
|---|---|---:|---|---|
| 4-685–686 | SUB | 19 | Vol. 3, 356–357 | 28–2D, 80/81/83 /5 |
| 4-687–689 | SUBPD | 6 | Vol. 4, 781–783 | 66 0F 5C |
| 4-690–692 | SUBPS | 6 | Vol. 4, 784–786 | NP 0F 5C |
| 4-693–694 | SUBSD | 3 | Vol. 4, 787–788 | F2 0F 5C |
| 4-695–696 | SUBSS | 3 | Vol. 4, 789–790 | F3 0F 5C |

## SUB

The [decoder](../model/insn_dispatch.sail) takes 2C/2D for the
accumulator, Group 1 /5 for an immediate and 28/29 or 2A/2B for
the two operand directions. The first pair writes r/m and the second
writes ModR/M.reg. Byte opcode 82 aliases 80 outside 64-bit mode.
83 sign-extends imm8 and the 64-bit 2D and 81 forms sign-extend
imm32. REX changes the high-byte register encodings to low bytes.
Only memory destinations permit LOCK. The [operand helpers](../model/operands.sail)
request write permission on the initial read. Address, segment and
page faults must precede changes to flags and destination.

[ALU_SUB](../model/insn_alu.sail) computes the low operand-width bits
of destination minus source independently of incoming CF. The
[flags](../model/rflags.sail) use wide subtraction for unsigned
borrow and low-nibble borrow. OF requires opposite input signs and
a change of destination sign. SF follows the result sign bit, ZF
tests all result bits and PF checks even low-byte parity. All six
are defined. Register writes preserve unaffected bits for byte and
word forms and clear the high half for a dword in 64-bit mode.

## Carry input in the Sail SMT backend

The [arithmetic check](../proofs/check-alu-arithmetic.py) extracts the
five arithmetic arms of `alu_compute` and their live flag helpers.
It compares the result, writeback decision and six flags with a
bit-at-a-time carry or borrow computation for all operands and initial
flags. It starts after operand fetch. The SMT size bound is 128 to
allow 65-bit temporaries in the 64-bit checks. The default 64-bit
bound produced spurious 64-bit SUB and CMP counterexamples. Increasing
the bound resolved those without changing either implementation.

With Sail 0.20.1 and Z3 4.8.12, SUB, CMP and ADD passed at all four
widths. ADC and SBB each had counterexamples at every width. In the
generated SMT the input to OF and AF was the **new** CF. For example,
with CF initially set, ADC of 00h and 7Fh gives 80h, and SBB of 80h
and 00h gives 7Fh. Both set AF and OF and clear CF. The old SMT
translation cleared AF and OF. The C++ backend passes CF by value
and agreed with both machines.

This small `capture.sail` isolates the translation issue.

```sail
register C : bit
register A : bit

function save(old : bit, new : bit) -> unit = {
  C = new;
  A = old
}

$property
function prop_capture(x : bit, y : bit) -> bool = {
  C = x;
  save(C, y);
  C == y & A == x
}
```

With `sail -i model/prelude.sail capture.sail`, evaluate
`prop_capture(bitone, bitzero)` and `:run`. The interpreter returns
true for that input and for the reversed pair. With
`sail --smt model/prelude.sail capture.sail`, the query compares
the value written to C against both y and x. Consequently
`z3 prop_capture.smt2` returns `sat`.

The only callers of `update_flags_adc` and `update_flags_sbb` pass CF
directly from `alu_compute`. Each helper now writes CF after its last
use of that argument. This introduces no new branches. Sail 0.20.1
passed `--just-check --all-modules x86.sail_project` and
`python3 proofs/check-alu-arithmetic.py` proved all 20 properties.
The two concrete counterexamples also became unsatisfiable when
constrained separately.

## SUBPD, SUBPS, SUBSD and SUBSS

* The legacy [SSE path](../model/insn_sse_fp.sail) reads the old
  destination as source 1 and writes only the low element for SD/SS
  or the low 128 bits for PD/PS. PS and SS require SSE, PD and SD
  require SSE2. [VEX](../model/insn_vex_fp.sail) uses AVX with WIG,
  [EVEX](../model/insn_evex_fp.sail) uses AVX512F with W1 for
  doubles and W0 for singles. Short packed EVEX forms require
  AVX512VL on these hosts. Both encodings read source 1 from vvvv,
  copy the rest of XMM from that source for scalar operations and
  clear register bits above the destination width.
* The [form table](../model/insn_evex_forms.sail) allows broadcast
  from m64 for PD and m32 for PS at every width. Each active
  element subtracts source 2 from source 1. Inactive elements merge
  or clear independently. Only k[0] governs scalar subtraction and
  the scalar memory read. With a register source, EVEX.b selects
  embedded rounding with SAE for scalar and packed 512-bit operations.
  See [SDM-333](intel-sdm-issues.md#sdm-333),
  [SDM-334](intel-sdm-issues.md#sdm-334),
  [SDM-335](intel-sdm-issues.md#sdm-335) and
  [SDM-336](intel-sdm-issues.md#sdm-336).
* The APM summaries on pp. 781 and 784 mention the first source
  twice. Page 781 also doubles the element counts. The detailed
  descriptions and opcode tables give 2/4/8 pairs for PD and
  4/8/16 for PS. Page 787 reverses the SUBSD inputs and describes
  a 128-bit memory operand. Its encoding table, the SDM and both
  hosts agree on source 1 minus source 2 with an m64 read. The
  SUBSS low word on p. 789 is a 32-bit element.
* The [lane helpers](../emu-shared/x86-externals-common.cpp) use host
  scalar subtraction with guest rounding, DAZ and FTZ controls.
  Active lanes can signal invalid, denormal operand, overflow,
  underflow or precision. Tests include infinity minus infinity,
  NaNs, signed zeros, cancellation, exact subnormal differences,
  range exceptions with and without loss of precision, mixed lane
  priorities and positive and negative ties under all four embedded
  rounding modes. A trap preserves the destination, including upper
  bits. Clearing CR4.OSXMMEXCPT changes an unmasked #XM to #UD.
  RFLAGS stay unchanged.

## Differential runs

The focused harness used the A7 generated libraries from `6a8f104`
with current test sources. This run predates the CF write reordering.
The local Threadripper 7980X and xeon3 Xeon Platinum 8562Y+ agreed
with the model in every case. Counts include both register fills.

| Test | AMD | Intel |
|---|---:|---:|
| [SUB forms and edges](../kvm/kvm-tests-alu.cpp) | 194 | 194 |
| [SIMD sub forms](../kvm/kvm-tests-avx-fp.cpp) | 472 | 472 |
| SIMD sub status | 552 | 552 |
| SIMD sub controls | 224 | 216 |
| [Protected 16-bit and VM86](../kvm/test-vm86.cpp) | 284 | 284 |
| SUB, CMP, ADC and SBB register matrices | 43,200 | 43,200 |
| SBB forms and edges | 194 | 194 |
| SIMD mul status and controls | 744 | 736 |

Decoding successful test bytes with iced-x86 1.21.0 covered 76
register, memory and broadcast combinations in 64-bit mode and
67 each in compatibility and protected 16-bit mode. VM86 accepted
legacy SSE and rejected VEX and EVEX. Checks include the SS limit,
noncanonical addresses, LOCK legality, page-end reads, masked
fault suppression and state checks before a page fault. Only the
AMD host advertises MXCSR.MM, accounting for the extra unaligned
legacy packed tests. With default MXCSR both hosts fault on unaligned
legacy packed reads. The status and controls tests share code with
MUL. The register matrices exercise both carry inputs for ADC and
SBB, including the two examples above.

These checks do not establish multiprocessor LOCK atomicity, AVX10.1
feature discovery, CPL3 alignment checks or real-mode execution.
The host scalar arithmetic is shared with the implementation, so the
differential tests chiefly check the surrounding vector behavior,
state changes and faults.
