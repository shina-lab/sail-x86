# Scalar shift verification

The long-mode register results and defined arithmetic flags of SHL/SAL,
SHR, SAR, SHLD and SHRD agreed with the one-bit reference at every
operand width. This check uses Intel SDM Vol. 2B, 253667-093US,
September 2026.

## What is defined

Let n be the operand width and m the count after taking the low five
bits (six for n = 64). This applies to both imm8 and CL. At m = 0,
all arithmetic flags survive. The final writeback in this revision of
the SDM also covers zero, so writing EAX clears the upper half of RAX.
This resolves the ambiguity discussed in section 3a of the historical
[KVM report](kvm-test-bug-report.md).

| Instruction | Width | Incoming bit | CF at 0 < m < n | At m = n | At m > n |
| --- | --- | --- | --- | --- | --- |
| [SHL/SAL](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=613) | 8/16/32/64 | zero at low end | old bit n−m | zero result, CF undefined | same |
| [SHR](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=614) | 8/16/32/64 | zero at high end | old bit m−1 | zero result, CF undefined | same |
| [SAR](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=614) | 8/16/32/64 | sign bit | old bit m−1 | sign fill, CF = old sign | same |
| [SHLD](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=649) | 16/32/64 | source MSB first | old bit n−m | result = source, CF = old LSB | result and arithmetic flags undefined |
| [SHRD](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=652) | 16/32/64 | source LSB first | old bit m−1 | result = source, CF = old MSB | result and arithmetic flags undefined |

The last two columns are reachable only for byte and word operands.
Where the result is defined and m is nonzero, SF, ZF and PF describe
the result, and AF is undefined. OF records a sign change for m = 1
and is undefined above one. This gives OF = 0 for one-bit SAR and
the original sign bit for one-bit SHR.

For SHL and SHR the SDM explicitly leaves CF undefined at m ≥ n.
AMD APM Vol. 3, rev. 3.36 describes the last bit shifted out for
[SAL/SHL](https://www.scs.stanford.edu/~zyedidia/docs/x86/amd-manual-v3.pdf#page=357)
and [SHR](https://www.scs.stanford.edu/~zyedidia/docs/x86/amd-manual-v3.pdf#page=376)
without that qualification. Both hosts followed the last-bit rule
for every byte and word value and every such CL. The shared model
keeps CF undefined as in 33fe427 because software relying on the SDM
cannot assume this behavior. SAR's carry is checked even at m ≥ n.

For example, with AX = 8123h and BX = 4567h, both hosts gave AX = 4567h
and CF = 1 for `SHRD AX,BX,16`. At 19 the Threadripper 7980X gave
AX = E8ACh and CF = 0. The Xeon Platinum 8562Y+ gave AX = 68ACh and
CF = 1. A native check of both double shifts covered every initial
AX, BX = AX XOR C444h, and every raw CL with m between 16 and 31.
The upper 48 bits of RAX and all of RBX survived in all 16,777,216
cases on each host. At m = 16 the result and carry also matched the
table. At m > 16 no portable value for AX or the flags is required.

## Evidence and limits

* [The proof](../proofs/prop_shift.sail) uses symbolic inputs and
  repeats one step m times. It computes parity from eight individual
  bits, checks zero by equality, and uses sign change for OF. It calls
  [exec_shift_rm](../model/insn_groups.sail) for Group 2. For
  [SHLD/SHRD](../model/insn_baseline.sail) the proof calls the real
  shift functions with the same register read and write operations as
  the four dispatch arms. It checks RAX, the six arithmetic flags where
  defined, and RBX for the double shifts. All 22 properties passed
  across 896 paths, including the /6 alias of SHL. The documented
  SHL and SAL both use /4.
* Five independent changes to temporary copies of the model IR all
  produced counterexamples. They cleared AF at zero, cleared SHR
  overflow, replaced SAR with a logical shift, treated a full word
  SHLD as undefined, or swapped the SHRD operands.
* [KVM](../kvm/kvm-tests-alu.cpp) checked 17,496 Group 2 shift cases
  and 6,240 double shift cases per host. These include every count
  byte giving a defined register result for both CL and imm8, plus
  implicit one, memory operands, extended registers and operand aliases.
  [Mask tests](../kvm/test-state-compare.cpp) check the individual flag
  rules. For word SHLD/SHRD with m > 16 the KVM generator omits the
  undefined result cases. The proof still checks the unaffected bits.
* The [VM86 operand-width regression](../kvm/test-vm86.cpp) used to
  overwrite every flag with CMP before comparison. It now keeps all
  defined flags and exercises 0, 1, 5, 16, 32 and 33. This covers
  192 hardware comparisons per host with both initial flag fills.
* The [description on p. 4-605](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=613)
  names REX.R for extended Group 2 registers. The opcode extension
  takes ModR/M.reg, so REX.B extends the destination. Both hosts
  shifted AL for `44 D0 E0` and R8B for `41 D0 E0`. SHLD/SHRD use
  ModR/M.reg for the source, so REX.R applies there.
* [Exception tests](../kvm/kvm-tests-exception.cpp) check #UD for
  LOCK on all six Group 2 opcodes and all four double shift opcodes
  with register and memory operands (208 cases per host).
  The proof starts after decoding.
  It does not cover prefixes, memory faults, other modes or arbitrary
  register selections. Alignment checking (#AC) is outside the model.

## Repeating the checks

Use the same [Sail and Isla builds](rotate-verification.md#repeating-the-checks)
as for the rotates. The proof runs separately from CTest.

```sh
python3 proofs/check-shifts.py
cmake --build build
ctest --test-dir build -R 'kvm_(Shift_counts|Double_shift_counts|state_compare|Exception_#UD|vm86)' --output-on-failure
ctest --test-dir build -j128 --output-on-failure
```
