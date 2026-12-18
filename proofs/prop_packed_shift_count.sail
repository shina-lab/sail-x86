$include "../model/prelude.sail"

// Mirror blend and packed_shift_count from branchless.sail and insn_simd.sail.
val blend : forall 'n, 0 < 'n. (bits('n), bits('n), bit) -> bits('n)
function blend(a, b, sel) = {
  let m : bits('n) = sign_extend(sel);
  (a & ~(m)) | (b & m)
}

// Uniform shifts use a 64-bit count, even for 16-bit elements.
// Test the clamp for every possible byte limit, including 128 for
// whole-lane byte shifts. Keep the borrow bit at a fixed width so
// the SMT backend cannot truncate it to the generic bitvector size.
$property
function prop_uniform_shift_count(raw : bits(64), limit : bits(8)) -> bool = {
  let diff : bits(65) = zero_extend(raw) - zero_extend(limit);
  let c = unsigned(blend(limit, raw[7..0], diff[64]));
  let expected = if unsigned(raw) > unsigned(limit)
    then unsigned(limit) else unsigned(raw);
  c == expected
}

// Compare the result of each per-element shift with the original
// zero or sign fill, including counts whose low byte is zero.
$property
function prop_packed_shift_8(a : bits(8), raw : bits(8)) -> bool = {
  let limit = to_bits(8, 8);
  let diff : bits(9) = zero_extend(raw) - zero_extend(limit);
  let c = unsigned(blend(limit, raw[7..0], diff[8]));
  let count = unsigned(raw);
  let sll : bits(8) = if count >= 8 then zeros() else a << count;
  let srl : bits(8) = if count >= 8 then zeros() else a >> count;
  let sra : bits(8) = if count >= 8 then
    (if a[7] == bitone then ones() else zeros())
    else a >>> count;
  (a << c) == sll & (a >> c) == srl & (a >>> c) == sra
}

$property
function prop_packed_shift_16(a : bits(16), raw : bits(16)) -> bool = {
  let limit = to_bits(8, 16);
  let diff : bits(17) = zero_extend(raw) - zero_extend(limit);
  let c = unsigned(blend(limit, raw[7..0], diff[16]));
  let count = unsigned(raw);
  let sll : bits(16) = if count >= 16 then zeros() else a << count;
  let srl : bits(16) = if count >= 16 then zeros() else a >> count;
  let sra : bits(16) = if count >= 16 then
    (if a[15] == bitone then ones() else zeros())
    else a >>> count;
  (a << c) == sll & (a >> c) == srl & (a >>> c) == sra
}

$property
function prop_packed_shift_32(a : bits(32), raw : bits(32)) -> bool = {
  let limit = to_bits(8, 32);
  let diff : bits(33) = zero_extend(raw) - zero_extend(limit);
  let c = unsigned(blend(limit, raw[7..0], diff[32]));
  let count = unsigned(raw);
  let sll : bits(32) = if count >= 32 then zeros() else a << count;
  let srl : bits(32) = if count >= 32 then zeros() else a >> count;
  let sra : bits(32) = if count >= 32 then
    (if a[31] == bitone then ones() else zeros())
    else a >>> count;
  (a << c) == sll & (a >> c) == srl & (a >>> c) == sra
}

$property
function prop_packed_shift_64(a : bits(64), raw : bits(64)) -> bool = {
  let limit = to_bits(8, 64);
  let diff : bits(65) = zero_extend(raw) - zero_extend(limit);
  let c = unsigned(blend(limit, raw[7..0], diff[64]));
  let count = unsigned(raw);
  let sll : bits(64) = if count >= 64 then zeros() else a << count;
  let srl : bits(64) = if count >= 64 then zeros() else a >> count;
  let sra : bits(64) = if count >= 64 then
    (if a[63] == bitone then ones() else zeros())
    else a >>> count;
  (a << c) == sll & (a >> c) == srl & (a >>> c) == sra
}

$property
function prop_packed_shift_128(a : bits(128), raw : bits(128)) -> bool = {
  let limit = to_bits(8, 128);
  let diff : bits(129) = zero_extend(raw) - zero_extend(limit);
  let c = unsigned(blend(limit, raw[7..0], diff[128]));
  // Test raw >= 128 directly on the high bits to avoid converting
  // the full unsigned 128-bit value to the SMT backend's signed int.
  let oversized = raw[127..7] != zeros();
  let count = unsigned(raw[6..0]);
  let sll : bits(128) = if oversized then zeros() else a << count;
  let srl : bits(128) = if oversized then zeros() else a >> count;
  let sra : bits(128) = if oversized then
    (if a[127] == bitone then ones() else zeros())
    else a >>> count;
  (a << c) == sll & (a >> c) == srl & (a >>> c) == sra
}
