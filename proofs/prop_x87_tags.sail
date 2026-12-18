// A saved entry is empty iff both old tag bits are set. Every other
// entry is reclassified from its 80-bit value, ignoring the sign.
$include "../model/prelude.sail"

$property
function prop_x87_tag(v : bits(80), tag : bits(2)) -> bool = {
  let exp = v[78..64];
  let mant = v[63..0];
  let expected =
    if tag == 0b11 then 0b11
    else if exp == zeros() then (if mant == zeros() then 0b01 else 0b10)
    else if exp == ones() then 0b10
    else if mant[63] == bitzero then 0b10
    else 0b00;
  let exp_zero = ((0b0 @ exp) - 1)[15];
  let exp_full = ((0b0 @ exp) + 1)[15];
  let zero = exp_zero & ((0b0 @ mant) - 1)[64];
  let valid = ~(exp_zero | exp_full) & mant[63];
  let cls = ~(valid | zero) @ zero;
  expected == (cls | sign_extend(tag[0] & tag[1]))
}

$property
function prop_x87_abridged(tag : bits(2), present : bit) -> bool = {
  let compressed = if tag == 0b11 then bitzero else bitone;
  let expanded = if present == bitzero then 0b11 else 0b00;
  compressed == ~(tag[0] & tag[1]) & expanded == sign_extend(2, ~(present))
}
