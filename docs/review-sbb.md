# SAHF, SALC, SBB and SETcc

Checked all 37 [form keys](instruction-forms.tsv) against Intel SDM
093 Vol. 2B and AMD APM 4.11. The references use printed page numbers.

## SAHF

SDM pp. 4-601–602 and APM Vol. 3 p. 324 select AH bits 7, 6, 4, 2 and 0
for SF, ZF, AF, PF and CF. The [9E handler](../model/insn_dispatch.sail)
ignores AH bits 5, 3 and 1 and preserves OF and all other state. REX
does not redirect this implicit AH operand. As for [LAHF](review-l.md#lahf),
the model always advertises CPUID.80000001H:ECX[0]. This excludes the
unsupported 64-bit profile. See [SDM-303](intel-sdm-issues.md#sdm-303)
for LOCK and [SDM-304](intel-sdm-issues.md#sdm-304) for the mode name.

## SALC

SDM p. 4-608 describes D6. The [decoder](../model/insn_dispatch.sail)
replicates CF into AL and preserves all flags. Both CPUs executed it
in protected 16-bit code, VM86 and compatibility mode. D6 in 64-bit
mode is UDB and raises #UD. LOCK also raises #UD. AMD has no separate
SALC entry. APM Vol. 2 p. 35 and Vol. 3 p. 613 list D6 among the
instructions invalid in 64-bit mode. See [SDM-11](intel-sdm-issues.md#sdm-11)
for the printed footer.

## SBB

SDM pp. 4-613–615 and APM Vol. 3 pp. 332–334 agree on all 19 rows.

* Rows 1–4 use 1C/1D with the accumulator. Rows 5–11 use Group 1 /3
  with 80/81/83. Opcode 82 aliases 80 outside 64-bit mode. Opcode 83
  sign-extends imm8. The 64-bit 1D and 81 forms sign-extend imm32.
* Rows 12–19 use 18/19 to write r/m and 1A/1B to write the register.
  The [ALU](../model/insn_alu.sail) reads both operands and incoming
  CF before writeback. Only a memory destination admits LOCK. The
  [read with write intent](../model/operands.sail) checks permissions
  before any flag update.
* [Flag computation](../model/rflags.sail) subtracts both the source
  and the old CF at one extra bit of precision. With unsigned inputs
  the extra bit records borrow. With signed inputs the top two bits
  differ on overflow. A separate five-bit subtraction gives the
  nibble borrow AF. Subtracting FFh with CF set from AL = 0 therefore
  produces 0 with CF and AF set and OF clear. SF and ZF use the
  truncated result. PF uses its low byte. See
  [SDM-305](intel-sdm-issues.md#sdm-305) for the intrinsic.

## SETcc

SDM pp. 4-623–625 and APM Vol. 3 pp. 336–337 give 30 spellings of
16 conditions. [The decoder](../model/insn_baseline.sail) ignores
ModR/M.reg. AMD's /0 rows use the canonical encoding. The text calls
the field unused. All eight values work on both hosts. The low nibble
of the opcode selects a bit in [eval_cc](../model/rflags.sail).
The odd opcode complements the even one in each pair.

| Opcodes | Even suffixes | Predicate for even opcode | Odd suffixes |
| --- | --- | --- | --- |
| 90–91 | O | OF | NO |
| 92–93 | B, C, NAE | CF | AE, NB, NC |
| 94–95 | E, Z | ZF | NE, NZ |
| 96–97 | BE, NA | CF or ZF | A, NBE |
| 98–99 | S | SF | NS |
| 9A–9B | P, PE | PF | NP, PO |
| 9C–9D | L, NGE | SF differs from OF | GE, NL |
| 9E–9F | LE, NG | ZF or (SF differs from OF) | G, NLE |

Each opcode writes a single byte equal to 0 or 1 and leaves all flags
unchanged. REX redirects indices 4–7 from AH–BH to SPL–DIL. A memory
destination is written even with a false condition. A read-only code
segment faults with #GP(0), covered by [SDM-306](intel-sdm-issues.md#sdm-306).

## Evidence and limits

On the Ryzen Threadripper 7980X and Xeon Platinum 8562Y+ the new
[flag tests](../kvm/kvm-tests-encoding.cpp) passed 1,038 SAHF/SALC
and 4,294 SETcc cases per host. These cover all 256 AH bytes, all
32 assignments to the five condition inputs on both register and
memory destinations, LOCK, unmapped memory and noncanonical addresses.
The [ALU tests](../kvm/kvm-tests-alu.cpp) passed 162 SBB form cases,
28 edge cases and 14,400 register pairs from 30 boundary values at
four widths with both borrow inputs and both fills. All 372 addition
and 190 OR cases sharing the form generator passed too.

Decoding the successful input sequences with iced-x86 1.21.0 matched
126 combinations of form, mode and register or memory per fill, plus
the register and memory 82h aliases. The [16-bit runner](../kvm/test-vm86.cpp)
passed 162 additional cases per host in VM86 and protected mode,
including locked SBB at and across the SS limit, and SETcc through CS.
These runs used the model generated for `6a8f104`. They do not cover
real-address mode, alignment checks or multiprocessor atomicity.
