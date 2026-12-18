// Dword writes zero-extend in long mode. Elsewhere their upper halves
// are undefined. An arbitrary high half covers both, and a suppressed
// write must preserve the old value in either mode.
$include "../model/prelude.sail"

type dword = bits(32)
type qword = bits(64)
val blend : (qword, qword, bit) -> qword
function blend(a, b, sel) = {
  let m : qword = sign_extend(sel);
  (a & ~(m)) | (b & m)
}

val blend8 : (bits(8), bits(8), bit) -> bits(8)
function blend8(a, b, sel) = {
  let m : bits(8) = sign_extend(sel);
  (a & ~(m)) | (b & m)
}

$property
function prop_cmpxchg_dest(dst : qword, src : dword, high : dword, zf : bit) -> bool = {
  let expected = if zf == bitone then high @ src else dst;
  expected == blend(dst, high @ src, zf)
}

// Applies independently to EAX and EDX in CMPXCHG8B as well.
$property
function prop_cmpxchg_rax(acc : qword, dst : dword, high : dword, zf : bit) -> bool = {
  let expected = if zf == bitone then acc else high @ dst;
  expected == blend(high @ dst, acc, zf)
}

// When the two operands are the same register, ZF is necessarily set.
// The second blend must see the post-write value of the accumulator.
$property
function prop_cmpxchg_alias(acc : qword, src : dword, high : dword) -> bool = {
  let after = blend(acc, high @ src, bitone);
  blend(high @ acc[31..0], after, bitone) == high @ src
}

// AH aliases the word containing AL. Each write preserves the other byte.
$property
function prop_cmpxchg_ah(ax : bits(16), src : bits(8), zf : bit) -> bool = {
  let a = ax[7..0];
  let d = ax[15..8];
  let expected = if zf == bitone then src @ a else d @ d;
  expected == (blend8(d, src, zf) @ blend8(d, a, zf))
}
