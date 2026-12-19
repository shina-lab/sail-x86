// CMPXCHG8B and CMPXCHG16B always write the memory operand
// (SDM Vol. 2A pp. 3-196–197). Check the value written, ZF, and both
// full accumulator registers. KVM checks the faulting access itself.
// Run with sail --smt --smt-auto --smt-auto-solver z3.

$include "../model/prelude.sail"

// Mirror is_eq's XOR and or_reduce from model/branchless.sail.
val is_eq : (bits(64), bits(64)) -> bit
function is_eq(a, b) = {
  let diff : bits(64) = a ^ b;
  let x : bits(512) = zero_extend(diff);
  let x = x | (x >> 1);
  let x = x | (x >> 2);
  let x = x | (x >> 4);
  let x = x | (x >> 8);
  let x = x | (x >> 16);
  let x = x | (x >> 32);
  let x = x | (x >> 64);
  let x = x | (x >> 128);
  let x = x | (x >> 256);
  ~(x[0])
}

val blend : (bits(64), bits(64), bit) -> bits(64)
function blend(a, b, sel) = {
  let m : bits(64) = sign_extend(sel);
  (a & ~(m)) | (b & m)
}

val blend128 : (bits(128), bits(128), bit) -> bits(128)
function blend128(a, b, sel) = {
  let m : bits(128) = sign_extend(sel);
  (a & ~(m)) | (b & m)
}

// An arbitrary high dword covers zero-extension in 64-bit mode
// and the undefined upper half in other modes.
$property
function prop_cmpxchg8b(mem : bits(64), rax : bits(64), rdx : bits(64),
                        ebx : bits(32), ecx : bits(32),
                        rax_hi : bits(32), rdx_hi : bits(32)) -> bool = {
  let lo = mem[31..0];
  let hi = mem[63..32];
  let eq = is_eq(zero_extend(rax[31..0]), zero_extend(lo)) &
           is_eq(zero_extend(rdx[31..0]), zero_extend(hi));
  let store = blend(mem, ecx @ ebx, eq);
  let after_ax = blend(rax_hi @ lo, rax, eq);
  let after_dx = blend(rdx_hi @ hi, rdx, eq);
  let expected = if (rdx[31..0] @ rax[31..0]) == mem then
    0b1 @ ecx @ ebx @ rdx @ rax
  else
    0b0 @ mem @ rdx_hi @ hi @ rax_hi @ lo;
  (eq @ store @ after_dx @ after_ax) == expected
}

$property
function prop_cmpxchg16b(mem : bits(128), rax : bits(64), rdx : bits(64),
                         rbx : bits(64), rcx : bits(64)) -> bool = {
  let lo = mem[63..0];
  let hi = mem[127..64];
  let eq = is_eq(rax, lo) & is_eq(rdx, hi);
  let store = blend128(mem, rcx @ rbx, eq);
  let after_ax = blend(lo, rax, eq);
  let after_dx = blend(hi, rdx, eq);
  let expected = if (rdx @ rax) == mem then
    0b1 @ rcx @ rbx @ rdx @ rax
  else
    0b0 @ mem @ mem;
  (eq @ store @ after_dx @ after_ax) == expected
}
