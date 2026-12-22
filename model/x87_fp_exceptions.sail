// x86-64 — x87 floating-point exception status (SDM Vol.1 §8.4 and §8.5;
// APM Vol.1 §6.4.2)
//
// The x87 externs (__fpx_*, extern.sail) are pure: they compute under the
// control word and return the status the operation leaves.  The wrappers
// here pass them x87_cw and collect the status in x87_fp_pending, which
// the instructions (insn_x87.sail) inspect with __peek_x87_flags before
// committing a result and take with __take_x87_flags when they complete.

// The status (exception flags in bits 5..0, C1 in bit 6) the current
// instruction's externs have returned.
register x87_fp_pending : bits(7)

// The pending status in the status word's layout: the flags in bits 5..0,
// C1 in bit 9.
function __peek_x87_flags() = {
  let p = x87_fp_pending;
  0b000000 @ p[6..6] @ 0b000 @ p[5..0]
}

function __take_x87_flags() = {
  let f = __peek_x87_flags();
  x87_fp_pending = zeros();
  f
}

// Collect the status of an extern's result.
val x87_fp16 : fxr16 -> word
function x87_fp16(x) = { x87_fp_pending = x87_fp_pending | x.f; x.r }
val x87_fp32 : fxr32 -> dword
function x87_fp32(x) = { x87_fp_pending = x87_fp_pending | x.f; x.r }
val x87_fp64 : fxr64 -> qword
function x87_fp64(x) = { x87_fp_pending = x87_fp_pending | x.f; x.r }
val x87_fp80 : fxr80 -> fp80
function x87_fp80(x) = { x87_fp_pending = x87_fp_pending | x.f; x.r }

function __f80_add(a, b) = x87_fp80(__fpx_f80_add(x87_cw, a, b))
function __f80_sub(a, b) = x87_fp80(__fpx_f80_sub(x87_cw, a, b))
function __f80_mul(a, b) = x87_fp80(__fpx_f80_mul(x87_cw, a, b))
function __f80_div(a, b) = x87_fp80(__fpx_f80_div(x87_cw, a, b))
function __f80_sqrt(a) = x87_fp80(__fpx_f80_sqrt(x87_cw, a))

function __f80_compare(a, b) = {
  let x = __fpx_f80_compare(x87_cw, a, b);
  x87_fp_pending = x87_fp_pending | x.f;
  x.r
}

function __f80_from_f32(a) = x87_fp80(__fpx_f80_from_f32(x87_cw, a))
function __f80_from_f64(a) = x87_fp80(__fpx_f80_from_f64(x87_cw, a))
function __f80_from_int16(a) = x87_fp80(__fpx_f80_from_int16(x87_cw, a))
function __f80_from_int32(a) = x87_fp80(__fpx_f80_from_int32(x87_cw, a))
function __f80_from_int64(a) = x87_fp80(__fpx_f80_from_int64(x87_cw, a))
function __f80_from_bcd(a) = x87_fp80(__fpx_f80_from_bcd(x87_cw, a))

function __f80_to_f32(a) = x87_fp32(__fpx_f80_to_f32(x87_cw, a))
function __f80_to_f64(a) = x87_fp64(__fpx_f80_to_f64(x87_cw, a))
function __f80_to_int16(a) = x87_fp16(__fpx_f80_to_int16(x87_cw, a))
function __f80_to_int32(a) = x87_fp32(__fpx_f80_to_int32(x87_cw, a))
function __f80_to_int64(a) = x87_fp64(__fpx_f80_to_int64(x87_cw, a))
function __f80_to_int16_trunc(a) = x87_fp16(__fpx_f80_to_int16_trunc(x87_cw, a))
function __f80_to_int32_trunc(a) = x87_fp32(__fpx_f80_to_int32_trunc(x87_cw, a))
function __f80_to_int64_trunc(a) = x87_fp64(__fpx_f80_to_int64_trunc(x87_cw, a))
function __f80_to_bcd(a) = x87_fp80(__fpx_f80_to_bcd(x87_cw, a))

function __f80_zero() = x87_fp80(__fpx_f80_zero(x87_cw))
function __f80_one() = x87_fp80(__fpx_f80_one(x87_cw))
function __f80_log2_10() = x87_fp80(__fpx_f80_log2_10(x87_cw))
function __f80_log2_e() = x87_fp80(__fpx_f80_log2_e(x87_cw))
function __f80_pi() = x87_fp80(__fpx_f80_pi(x87_cw))
function __f80_log10_2() = x87_fp80(__fpx_f80_log10_2(x87_cw))
function __f80_ln_2() = x87_fp80(__fpx_f80_ln_2(x87_cw))

function __f80_extract_exponent(a) = x87_fp80(__fpx_f80_extract_exponent(x87_cw, a))
function __f80_extract_significand(a) = x87_fp80(__fpx_f80_extract_significand(x87_cw, a))

function __f80_yl2x(a, b) = x87_fp80(__fpx_f80_yl2x(x87_cw, a, b))
function __f80_yl2xp1(a, b) = x87_fp80(__fpx_f80_yl2xp1(x87_cw, a, b))
function __f80_sin(a) = x87_fp80(__fpx_f80_sin(x87_cw, a))
function __f80_cos(a) = x87_fp80(__fpx_f80_cos(x87_cw, a))
function __f80_sincos(a) = {
  let x = __fpx_f80_sincos(x87_cw, a);
  x87_fp_pending = x87_fp_pending | x.f;
  x.r
}
function __f80_tan(a) = x87_fp80(__fpx_f80_tan(x87_cw, a))
function __f80_atan2(a, b) = x87_fp80(__fpx_f80_atan2(x87_cw, a, b))
function __f80_2xm1(a) = x87_fp80(__fpx_f80_2xm1(x87_cw, a))
function __f80_scale(a, b) = x87_fp80(__fpx_f80_scale(x87_cw, a, b))
function __f80_round(a) = x87_fp80(__fpx_f80_round(x87_cw, a))

// The externs report IE and DE with the other flags; the instruction
// checks them in bits 84 and 85 of the result before anything else, and
// only the unmasked underflow of the remainder is left pending.
function __f80_prem(a, b) = {
  let x = __fpx_f80_prem(x87_cw, a, b);
  x87_fp_pending = x87_fp_pending | (x.f & 0b0010000);
  x.f[1..0] @ x.r
}

function __f80_prem1(a, b) = {
  let x = __fpx_f80_prem1(x87_cw, a, b);
  x87_fp_pending = x87_fp_pending | (x.f & 0b0010000);
  x.f[1..0] @ x.r
}
