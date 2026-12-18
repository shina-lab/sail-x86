$include "../model/prelude.sail"
// Save a pointer or selector when an exception is pending. In the
// other case preserve the choice of either zero or an unknown value.
$property
function prop_xsave_pointer(v : bits(64), unknown : bits(64), pending : bit,
                            clear : bool) -> bool = {
  let zeroed = pending == bitzero & clear;
  let expected = if pending == bitone then v else if zeroed then zeros() else unknown;
  let absent : bits(64) = if clear then zeros() else unknown;
  let m : bits(64) = sign_extend(pending);
  expected == ((absent & ~(m)) | (v & m))
}
