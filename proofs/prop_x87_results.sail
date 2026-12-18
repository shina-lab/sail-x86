// Branchless x87 result and tag selection after checking operand tags.
$include "../model/prelude.sail"

type fp80 = bits(80)
type word = bits(16)

val blend : forall 'n, 0 < 'n. (bits('n), bits('n), bit) -> bits('n)
function blend(a, b, sel) = {
  let m : bits('n) = sign_extend(sel);
  (a & ~(m)) | (b & m)
}

$property
function prop_x87_fcmov(dst : fp80, src : fp80, tw : word, cond : bit, top : bits(3)) -> bool = {
  let valid = tw & ~(0x0003 << (2 * unsigned(top)));
  let orig = if cond == 0b1 then src @ valid else dst @ tw;
  orig == blend(dst, src, cond) @ blend(tw, valid, cond)
}

// Specialize the reduction in model/branchless.sail to 63 bits.
val is_nonzero : forall 'n, 0 < 'n & 'n <= 63. bits('n) -> bit
function is_nonzero(v) = {
  let x : bits(63) = zero_extend(v);
  let x = x | (x >> 1);
  let x = x | (x >> 2);
  let x = x | (x >> 4);
  let x = x | (x >> 8);
  let x = x | (x >> 16);
  let x = x | (x >> 32);
  x[0]
}

function x87_nan_result(v : fp80) -> bit =
  ~(is_nonzero(~(v[78..64]))) & is_nonzero(v[62..0])

$property
function prop_x87_fptan(result : fp80) -> bool = {
  let one : fp80 = 0x3FFF8000000000000000;
  let nan = result[78..64] == ones() & result[62..0] != zeros();
  let orig = if nan then result else one;
  orig == blend(one, result, x87_nan_result(result))
}

$property
function prop_x87_fprem(r : bits(86), c0 : bit, c3 : bit) -> bool = {
  let orig = if r[78..64] == ones() & r[62..0] != zeros() then c0 @ c3
             else r[82] @ r[81];
  let nan = x87_nan_result(r[79..0]);
  orig == blend(r[82], c0, nan) @ blend(r[81], c3, nan)
}
