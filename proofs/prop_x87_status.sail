// Check the status-word expressions in model/insn_x87.sail.
// Run with sail --smt --smt-auto --smt-auto-solver z3.
$include "../model/prelude.sail"

type word = bits(16)

$property
function prop_x87_compare_status(flags : bits(2), quiet : bool, unordered : bit) -> bool = {
  let orig = flags | (if unordered == 0b1 & ~(quiet) then 0b01 else 0b00);
  let invalid = unordered & ~(bool_to_bit(quiet));
  let result = flags | (0b0 @ invalid);
  orig == result
}

// model/regs.sail recomputes ES and B from SW and CW on loading either
// register. Begin with that invariant and let the extern supply C1 and
// the six exception flags.
function x87_summary(sw : word, cw : word) -> word = {
  let pending = if (sw[5..0] & ~(cw[5..0])) != 0b000000 then 0x8080 else 0x0000;
  (sw & 0x7F7F) | pending
}

// model/branchless.sail is_nonzero specialized to the six flags.
function is_nonzero(flags : bits(6)) -> bit = {
  let x = flags | (flags >> 1);
  let x = x | (x >> 2);
  let x = x | (x >> 4);
  x[0]
}

$property
function prop_x87_numeric_status(sw : word, cw : word, raw : word) -> bool = {
  let initial = x87_summary(sw, cw);
  let flags = raw & 0x023F;
  let orig = if flags != 0x0000 then x87_summary(initial | flags, cw) else initial;
  let unmasked_flags = is_nonzero(flags[5..0] & ~(cw[5..0]));
  let summary : word = sign_extend(unmasked_flags) & 0x8080;
  let result = initial | flags | summary;
  orig == result
}
