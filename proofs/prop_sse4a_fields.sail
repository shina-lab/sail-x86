// EXTRQ and INSERTQ low qwords in exec_sse4a (insn_sse_int.sail).
// An unconstrained qword stands for the same arbitrary result on both
// sides when the field extends beyond bit 63. The high qword is always
// undefined and the rewrite does not touch it.

$include "../model/prelude.sail"
type qword = bits(64)

// From model/branchless.sail.
val is_gt_u : forall 'n, 0 < 'n & 'n <= 64. (bits('n), bits('n)) -> bit
function is_gt_u(a, b) = {
  let diff : bits('n + 1) = zero_extend(b) - zero_extend(a);
  diff['n]
}

val blend : forall 'n, 0 < 'n. (bits('n), bits('n), bit) -> bits('n)
function blend(a, b, sel) = {
  let m : bits('n) = sign_extend(sel);
  (a & ~(m)) | (b & m)
}

$property
function prop_sse4a_fields(d : qword, s : qword, len : bits(6), idx : bits(6),
                            undef : qword) -> bool = {
  let sh : range(0, 63) = unsigned(idx);
  let n : range(0, 63) = unsigned(len);
  let old_mask : qword = if n == 0 then ones() else ones(64) >> (64 - n);
  let in_range : bool = if len == 0b000000 then sh == 0 else sh + unsigned(len) <= 64;
  let extrq : qword = if in_range then (d >> sh) & old_mask else undef;
  let insertq : qword =
    if in_range then (d & ~(old_mask << sh)) | ((s & old_mask) << sh) else undef;

  let last_idx : bits(6) = 0b000000 - len;
  let mask : qword = ones(64) >> unsigned(last_idx);
  let invalid : bit = is_gt_u(idx, last_idx);
  let new_extrq : qword = blend((d >> sh) & mask, undef, invalid);
  let new_insertq : qword = blend((d & ~(mask << sh)) | ((s & mask) << sh), undef, invalid);
  extrq == new_extrq & insertq == new_insertq
}
