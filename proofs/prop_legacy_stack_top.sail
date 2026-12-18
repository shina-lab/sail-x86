$include "../model/prelude.sail"

// SP=0 stands for the end of the stack address space. The first
// subtraction is modular, the following addition retains the carry.
$property
function prop_stack_top16(sp : bits(16)) -> bool = {
  let top : bits(17) = if sp == zeros() then 0b1 @ zeros(16) else 0b0 @ sp;
  top == zero_extend(17, sp - 1) + 1
}

$property
function prop_stack_top32(sp : bits(32)) -> bool = {
  let top : bits(33) = if sp == zeros() then 0b1 @ zeros(32) else 0b0 @ sp;
  top == zero_extend(33, sp - 1) + 1
}
