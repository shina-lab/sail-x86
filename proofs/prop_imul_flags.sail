// See docs/review-integer.md for the command to include the model's
// or_reduce and is_nonzero definitions in this SMT check.
//
// IMUL stores all or half of a signed product. In all three forms,
// test whether the low half alone preserves that signed product.
val imul_truncated : forall 'n, 'n in {8, 16, 32, 64}.
  (int('n), bits(2 * 'n)) -> bool
function imul_truncated(n, product) = {
  let truncated = product[n - 1..0];
  let overflow = is_nonzero(product[2 * n - 1..n] ^ sign_extend(product[n - 1]));
  (overflow == bitone) == (product != sign_extend(truncated))
}

$property
function prop_imul_flags8(p : bits(16)) -> bool = imul_truncated(8, p)

$property
function prop_imul_flags16(p : bits(32)) -> bool = imul_truncated(16, p)

$property
function prop_imul_flags32(p : bits(64)) -> bool = imul_truncated(32, p)

$property
function prop_imul_flags64(p : bits(128)) -> bool = imul_truncated(64, p)
