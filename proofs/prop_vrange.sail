// VRANGE operand selection and pending exception bits before SAE.
// Treat the class bits from fpclass_elem as independent inputs.
// The sign/magnitude reference compares numbers directly, reversing
// the magnitude order when both operands are negative.
$include "../model/prelude.sail"

val blend : forall 'n, 0 < 'n. (bits('n), bits('n), bit) -> bits('n)
function blend(a, b, sel) = {
  let m : bits('n) = sign_extend(sel);
  (a & ~(m)) | (b & m)
}

val is_gt_u : forall 'n, 0 < 'n & 'n <= 64. (bits('n), bits('n)) -> bit
function is_gt_u(a, b) = {
  let diff : bits('n + 1) = zero_extend(b) - zero_extend(a);
  diff['n]
}

val range_key_32 : (bits(32), bit) -> bits(32)
function range_key_32(v, by_magnitude) = {
  let sign = v[31];
  let mask : bits(31) = sign_extend(sign);
  blend(v ^ (0b1 @ mask), v[30..0] @ ~(sign), by_magnitude)
}

$property
function prop_vrange_f32(a : bits(32), b : bits(32), imm : bits(4),
                         class_a : bits(3), class_b : bits(3), daz : bit) -> bool = {
  let snan_a = class_a[2];
  let snan_b = class_b[2];
  let qnan_a = class_a[1];
  let qnan_b = class_b[1];
  let den_a = class_a[0];
  let den_b = class_b[0];
  let quiet : bits(32) = 0x00400000;

  let x = if (daz & den_a) == bitone then a[31] @ zeros(31) else a;
  let y = if (daz & den_b) == bitone then b[31] @ zeros(31) else b;
  let sx = x[31];
  let sy = y[31];
  let ax = unsigned(x[30..0]);
  let ay = unsigned(y[30..0]);
  let greater =
    if imm[1] == bitone then ax > ay
    else if sx != sy then sx == bitzero
    else if sx == bitone then ax < ay else ax > ay;
  let selected =
    if qnan_b == bitone then x
    else if qnan_a == bitone then y
    else if ax == ay & sx != sy then (if sx == imm[0] then y else x)
    else if imm[0] == bitzero then (if greater then y else x)
    else (if greater then x else y);
  let expected =
    if snan_a == bitone then a | quiet
    else if snan_b == bitone then b | quiet
    else match unsigned(imm[3..2]) {
      0 => sx @ selected[30..0],
      1 => selected,
      2 => 0b0 @ selected[30..0],
      3 => 0b1 @ selected[30..0],
    };
  let flags =
    if (snan_a | snan_b) == bitone then 0b01
    else if (qnan_a | qnan_b | daz) == bitzero & (den_a | den_b) == bitone then 0b10
    else 0b00;

  let invalid = snan_a | snan_b;
  let denormal = (den_a | den_b) & ~(daz | invalid | qnan_a | qnan_b);
  let src1 = blend(a, a[31] @ zeros(31), daz & den_a);
  let src2 = blend(b, b[31] @ zeros(31), daz & den_b);
  let gt = is_gt_u(range_key_32(src1, imm[1]), range_key_32(src2, imm[1]));
  let select_b = ~(qnan_b) & (qnan_a | (imm[0] ^ gt));
  let tmp = blend(src1, src2, select_b);
  let result : bits(32) = match unsigned(imm[3..2]) {
    0 => src1[31] @ tmp[30..0],
    1 => tmp,
    2 => 0b0 @ tmp[30..0],
    3 => 0b1 @ tmp[30..0],
  };
  let actual = blend(result, blend(b, a, snan_a) | quiet, invalid);
  actual == expected & (denormal @ invalid) == flags
}

val range_key_64 : (bits(64), bit) -> bits(64)
function range_key_64(v, by_magnitude) = {
  let sign = v[63];
  let mask : bits(63) = sign_extend(sign);
  blend(v ^ (0b1 @ mask), v[62..0] @ ~(sign), by_magnitude)
}

$property
function prop_vrange_f64(a : bits(64), b : bits(64), imm : bits(4),
                         class_a : bits(3), class_b : bits(3), daz : bit) -> bool = {
  let snan_a = class_a[2];
  let snan_b = class_b[2];
  let qnan_a = class_a[1];
  let qnan_b = class_b[1];
  let den_a = class_a[0];
  let den_b = class_b[0];
  let quiet : bits(64) = 0x0008000000000000;

  let x = if (daz & den_a) == bitone then a[63] @ zeros(63) else a;
  let y = if (daz & den_b) == bitone then b[63] @ zeros(63) else b;
  let sx = x[63];
  let sy = y[63];
  let ax = unsigned(x[62..0]);
  let ay = unsigned(y[62..0]);
  let greater =
    if imm[1] == bitone then ax > ay
    else if sx != sy then sx == bitzero
    else if sx == bitone then ax < ay else ax > ay;
  let selected =
    if qnan_b == bitone then x
    else if qnan_a == bitone then y
    else if ax == ay & sx != sy then (if sx == imm[0] then y else x)
    else if imm[0] == bitzero then (if greater then y else x)
    else (if greater then x else y);
  let expected =
    if snan_a == bitone then a | quiet
    else if snan_b == bitone then b | quiet
    else match unsigned(imm[3..2]) {
      0 => sx @ selected[62..0],
      1 => selected,
      2 => 0b0 @ selected[62..0],
      3 => 0b1 @ selected[62..0],
    };
  let flags =
    if (snan_a | snan_b) == bitone then 0b01
    else if (qnan_a | qnan_b | daz) == bitzero & (den_a | den_b) == bitone then 0b10
    else 0b00;

  let invalid = snan_a | snan_b;
  let denormal = (den_a | den_b) & ~(daz | invalid | qnan_a | qnan_b);
  let src1 = blend(a, a[63] @ zeros(63), daz & den_a);
  let src2 = blend(b, b[63] @ zeros(63), daz & den_b);
  let gt = is_gt_u(range_key_64(src1, imm[1]), range_key_64(src2, imm[1]));
  let select_b = ~(qnan_b) & (qnan_a | (imm[0] ^ gt));
  let tmp = blend(src1, src2, select_b);
  let result : bits(64) = match unsigned(imm[3..2]) {
    0 => src1[63] @ tmp[62..0],
    1 => tmp,
    2 => 0b0 @ tmp[62..0],
    3 => 0b1 @ tmp[62..0],
  };
  let actual = blend(result, blend(b, a, snan_a) | quiet, invalid);
  actual == expected & (denormal @ invalid) == flags
}
