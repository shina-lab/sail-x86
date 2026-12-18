// One step of the packed FP fold. The lane value and the exceptions
// are unconstrained, so this applies to any arithmetic operation. A
// scalar is a one-step fold and complex FP16 uses one step per pair.
$include "../model/prelude.sail"

$property
function prop_evex_lane_flags(previous : bits(6), raised : bits(6),
                              active : bit) -> bool = {
  let gated = if active == bitone then previous | raised else previous;
  gated == (previous | (raised & sign_extend(active)))
}

// Inactive F16C results are also cleared before packing or storing.
$property
function prop_f16c_lane(value : bits(32), active : bit) -> bool = {
  let gated : bits(32) = if active == bitone then value else zeros();
  gated == (value & sign_extend(active))
}

// With multiple lanes, discarding an inactive exception must not clear
// a flag set by an earlier lane or one that was sticky on entry.
$property
function prop_evex_sticky(mxcsr : bits(32), mask : bits(2), sae : bit,
                          a : bits(6), b : bits(6)) -> bool = {
  let x = if mask[0] == bitone then mxcsr | zero_extend(32, a) else mxcsr;
  let y = if mask[1] == bitone then x | zero_extend(32, b) else x;
  let expected = if sae == bitone then mxcsr else y;
  let flags = (a & sign_extend(mask[0])) | (b & sign_extend(mask[1]));
  expected == (mxcsr | zero_extend(32, flags & sign_extend(~(sae))))
}
