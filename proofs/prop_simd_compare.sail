// One comparison lane, with arbitrary operand classes and prior MXCSR.
// A disabled lane must clear its result bit and preserve MXCSR. SAE
// suppresses status updates while retaining the comparison result.

$include "../model/prelude.sail"

$property
function prop_simd_compare(mxcsr : bits(32), enabled : bit, sae : bit,
                           half : bit, signaling : bit, qnan : bit,
                           snan : bit, denormal : bit, result : bit) -> bool = {
  let old_result = if enabled == bitone then result else bitzero;
  let old_mxcsr =
    if enabled == bitzero | sae == bitone then mxcsr
    else if snan == bitone | qnan == bitone then
      if signaling == bitone | snan == bitone then mxcsr | 0x00000001 else mxcsr
    else if (half == bitone | mxcsr[6] == bitzero) & denormal == bitone then
      mxcsr | 0x00000002
    else mxcsr;

  let report = enabled & ~(sae);
  let unordered = snan | qnan;
  let daz = if half == bitone then bitzero else mxcsr[6];
  let ie = report & unordered & (signaling | snan);
  let de = report & ~(unordered) & ~(daz) & denormal;
  let new_mxcsr : bits(32) = mxcsr | zero_extend(de @ ie);
  old_result == (result & enabled) & old_mxcsr == new_mxcsr
}
