$include "../model/prelude.sail"

// Mirror is_eq's XOR and or_reduce from model/branchless.sail.
val is_eq : forall 'n, 'n in {32, 64}. (bits('n), bits('n)) -> bit
function is_eq(a, b) = {
  let x : bits(512) = zero_extend(a ^ b);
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

// One iteration changes only the two indexed mask bits. Arbitrary old
// bits cover matches from earlier pairs, for any vector length.
val intersect_step : forall 'n, 'n in {32, 64}.
  (bits('n), bits('n), bit, bit) -> bool
function intersect_step(a, b, x, y) = {
  let expected : bits(2) = if a == b then 0b11 else x @ y;
  let hit = is_eq(a, b);
  ((x | hit) @ (y | hit)) == expected
}

$property
function prop_vp2intersectd(a : bits(32), b : bits(32), x : bit, y : bit) -> bool =
  intersect_step(a, b, x, y)

$property
function prop_vp2intersectq(a : bits(64), b : bits(64), x : bit, y : bit) -> bool =
  intersect_step(a, b, x, y)
