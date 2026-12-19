# Scalar rotate verification

The four rotates agree with a one-bit reference for all counts and
operand values on the long-mode accumulator path. The reference uses
the interpretation below of Intel SDM Vol. 2B, 253667-093US, September
2026. Comparing the two implementations cannot settle an ambiguity in
the manual. The hardware checks below cover those cases separately.

## Counts and flags

Let `m` be the low five bits of the count, or six for a 64-bit operand.
Each row describes one step on an n-bit destination. The reference
executes all `m` steps, including complete turns.

| ModR/M | Operation | Bit shifted in | New CF | OF for m = 1 |
| --- | --- | --- | --- | --- |
| /0 | ROL | old MSB at bit 0 | old MSB | result MSB XOR new CF |
| /1 | ROR | old LSB at bit n−1 | old LSB | XOR of the top two result bits |
| /2 | RCL | old CF at bit 0 | old MSB | result MSB XOR new CF |
| /3 | RCR | old CF at bit n−1 | old LSB | XOR of the top two result bits |

SF, ZF, AF and PF survive every count. For `m = 0`, preserve CF and
OF. This follows [Flags Affected, p. 4-537](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=545).
The OF tests in [Operation, pp. 4-535–536](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=543)
would make OF undefined even at zero. Both machines preserved it.
All four operations write the result back even at zero, so writing
EAX clears the high half of RAX.

For `m > 1`, only OF is undefined. Reducing the count to implement
the rotation can discard information needed for flags. For example,
`ROL AL,8` leaves AL unchanged but copies bit 0 to CF. For `RCL AL,9`,
AL and CF both return to their original values. Using the reduced
count to restore OF here caused the bug fixed in 518a8d4.

A separate native check exercised RCL and RCR for every byte and word,
both input CF and OF bits, and every count byte giving zero steps
modulo 9 or 17. The value and CF always survived. The Xeon Platinum
8562Y+ also preserved OF for every case. The Threadripper 7980X
preserved OF for masked zero and changed it in half the cases for
masked counts 9, 18 and 27 (byte) and 17 (word). The model allows
either OF value for those nonzero counts.

## Reading the encoding and operation tables

* In the [right rotate loops, p. 4-536](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=544),
  read the outgoing bit from the current temporary destination. The
  loops refer to an uninitialized `SRC` and insert the incoming bit at
  position `SIZE`. Its position is `SIZE − 1`. Both hosts produced
  AL = 80h for `RCR AL,1` from AL = 0, CF = 1 and for `ROR AL,1`
  from AL = 1. From AL = 1, CF = 0, rotating twice gave 80h for
  RCR and 40h for ROR, with CF clear in both cases.
* The [opcode table, pp. 4-533–534](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=541)
  mentions a six-bit count for `D1 /3` on r/m32, which has an implicit
  count of one. The description of `C0 /1 ib` says r/m16 for a byte
  operand. The [description on p. 4-535](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=543)
  names REX.R for extended registers. The destination uses REX.B because
  it occupies ModR/M.r/m. ModR/M.reg supplies the opcode extension.
  On both hosts, `44 D0 C0` rotated AL and `41 D0 C0` rotated R8B.

## Evidence and limits

* [The proof](../proofs/prop_rotate.sail) invokes the model's
  [exec_shift_rm](../model/insn_groups.sail) after decoding. RAX, the
  count byte and six arithmetic flags are symbolic. It checks all of
  RAX after writing AL, AX, EAX or RAX, plus every defined arithmetic
  flag. It uses neither the model's rotation helpers nor its flag
  selection logic. All 16 properties passed, with one path per masked
  count (640 paths total). We also checked that the proof fails
  when a temporary copy of the IR drops OF preservation for RCL8 at
  zero, reverses ROR8, or omits ROL32 writeback.
* [KVM cases](../kvm/kvm-tests-alu.cpp) check all 256 count bytes for
  both immediate (C0/C1) and CL (D2/D3) register forms at each width.
  They also check implicit one (D0/D1), selected counts on memory,
  CL as both destination and count, and the AH/SPL/R12B encodings.
  All 17,496 new cases passed on each host.
  A [separate test](../kvm/test-state-compare.cpp)
  checks the comparison mask for all 4,096 operation/width/count
  combinations. No comparison rule changed.
* [Dispatch](../model/insn_dispatch.sail) rejects LOCK with #UD.
  [KVM tests](../kvm/kvm-tests-exception.cpp) check LOCK on all
  six Group 2 opcodes. Source review shows that [memory operands](../model/operands.sail)
  use a read with write intent even at zero. The proof excludes
  instruction decoding, other registers, memory, exceptions and
  other modes. KVM samples these encodings on valid operands. The
  model does not implement alignment checking (#AC).

## Repeating the checks

Run the proof separately from CTest. It needs a compatible Sail build,
the Isla Sail plugin, and `isla-property` with Z3. The runner uses the
same source tree layout as [verify/setup.sh](../verify/setup.sh).
The run used Sail 688c34e6 and Isla 7f6882b with local compatibility
edits in `isla-sail/jib_ir.ml` and `isla-sail/sail_plugin_isla.ml`.

```sh
SAIL_SRC="$HOME/sail-github" ISLA_DIR="$HOME/isla" python3 proofs/check-rotates.py
cmake --build build
ctest --test-dir build -R 'kvm_(Rotate_counts|state_compare)' --output-on-failure
ctest --test-dir build -j128 --output-on-failure
```
