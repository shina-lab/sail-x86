// The in-use scan ORs a register bank and tests it once. The invariant
// holds for each bit slice (including the 128-bit and 256-bit banks).
$include "../model/prelude.sail"

$property
function prop_xinuse_step(acc : bits(512), v : bits(512)) -> bool = {
  let expected = if v != zeros() then true else acc != zeros();
  expected == ((acc | v) != zeros())
}

$property
function prop_xinuse_restore(active : bit, restored : bit) -> bool = {
  let expected = if active == bitone then bitone else restored;
  expected == (restored | active)
}

$property
function prop_xinuse_mxcsr(old : bit, enabled : bit, mxcsr : bits(32)) -> bool = {
  let expected = if enabled == bitone & mxcsr != 0x00001F80 then bitone else old;
  let diff = (0b0 @ (mxcsr ^ 0x00001F80)) - 1;
  expected == (old | (enabled & ~(diff[32])))
}
