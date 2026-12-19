// Local identities used by the branchless rotates. See prop_rotate.sail
// for the check of exec_shift_rm through register writeback.
//
// ROL/ROR restore CF and OF when the masked count is zero. For RCL/RCR
// the rotation itself produces CF, including on a full turn. The OF
// blend still uses the masked count before reduction modulo (os + 1).

$include "../model/prelude.sail"

val or_reduce : forall 'n, 0 < 'n & 'n <= 64. bits('n) -> bits(1)
function or_reduce(v) = {
  let x1 : bits(64) = zero_extend(v);
  let x2 = x1 | (x1 >> 1);
  let x3 = x2 | (x2 >> 2);
  let x4 = x3 | (x3 >> 4);
  let x5 = x4 | (x4 >> 8);
  let x6 = x5 | (x5 >> 16);
  let x7 = x6 | (x6 >> 32);
  x7[0]
}

val is_nonzero : forall 'n, 0 < 'n & 'n <= 64. bits('n) -> bit
function is_nonzero(v) = or_reduce(v)[0]

val blend : forall 'n, 0 < 'n. (bits('n), bits('n), bit) -> bits('n)
function blend(a, b, sel) = {
  let m : bits('n) = sign_extend(sel);
  (a & ~(m)) | (b & m)
}

// rotate by 0 is identity
$property
function prop_rotl_zero(a : bits(32)) -> bool =
  ((a << 0) | (a >> (32 - 0))) == a

$property
function prop_rotr_zero(a : bits(32)) -> bool =
  ((a >> 0) | (a << (32 - 0))) == a

// For a masked count of zero the blend restores old OF. The caller
// supplies new_of for a count of one and leaves it undefined above one.
$property
function prop_of_blend(old_of : bit, new_of : bit, count : bits(6)) -> bool = {
  let nz = is_nonzero(count);
  if count == 0b000000 then
    blend(old_of, new_of, nz) == old_of
  else
    blend(old_of, new_of, nz) == new_of
}
