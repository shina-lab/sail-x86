// Shared external function implementations used by both user-mode and system-mode emulators.
// Mode-specific functions (memory access, TLB, CPUID, MSR, I/O ports, etc.)
// are in the per-mode x86-externals.cpp.

#include "sail_x86_model.h"
#include "x86-cpuid.h"
#include "x86-helpers.h"
#include <algorithm>
#include <bit>
#include <initializer_list>
#include <limits>
#include <type_traits>
#include <cstring>
#include <cmath>
#include <cfenv>
#include <immintrin.h>
#include <wmmintrin.h>
#include <x86intrin.h>
#include <cstdlib>
#include <climits>
#include <bit>
#include <limits>
#include <utility>

// Debug trace to stderr (unbuffered, visible even when stdout is piped)
int trace_stderr(const char *s) {
  fprintf(stderr, "%s\n", s);
  return 0; // unit
}

namespace x86 {
struct DeterministicRandState {
  bool enabled;
  uint64_t state;
};

static DeterministicRandState &deterministic_rand_state() {
  static DeterministicRandState s = []{
    const char *env = getenv("SAIL_X86_DETERMINISTIC_RDRAND");
    if (!env || !*env) return DeterministicRandState{false, 0};
    char *end = nullptr;
    unsigned long long seed = strtoull(env, &end, 0);
    if (!end || *end != '\0') {
      fprintf(stderr,
              "sail-x86: ignoring invalid SAIL_X86_DETERMINISTIC_RDRAND=%s, "
              "using seed 0\n",
              env);
      seed = 0;
    }
    return DeterministicRandState{true, (uint64_t)seed};
  }();
  return s;
}

static inline bool deterministic_rand_enabled() {
  return deterministic_rand_state().enabled;
}

static inline uint64_t deterministic_rand64() {
  uint64_t &state = deterministic_rand_state().state;
  uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
  return z ^ (z >> 31);
}

// Set the host FPU rounding mode based on 2-bit RC field.
static void set_rounding(int rc) {
  switch (rc) {
  case 0: fesetround(FE_TONEAREST); break;
  case 1: fesetround(FE_DOWNWARD); break;
  case 2: fesetround(FE_UPWARD); break;
  case 3: fesetround(FE_TOWARDZERO); break;
  }
}

// Sync host FPU rounding from MXCSR (bits 14:13).
#define SYNC_MXCSR_RC() set_rounding((mxcsr_state.mxcsr >> 13) & 3)

// ROUND and VRNDSCALE round to a multiple of 2^-imm[7:4]. Work on the
// significand directly, without an intermediate multiply that could
// overflow or quiet an SNaN before its exception has been recorded.
template <int ExpBits, int FracBits>
static u64 round_scaled(u64 a, u64 imm, MXCSRState &state) {
  constexpr u64 hidden = 1ULL << FracBits;
  constexpr int max_exp = (1 << ExpBits) - 1;
  constexpr int bias = max_exp / 2;
  constexpr u64 quiet = hidden >> 1;
  constexpr u64 sign_bit = hidden << ExpBits;
  const u64 sign = a & sign_bit;
  const u64 mag = a & (sign_bit - 1);
  const u64 frac = mag & (hidden - 1);
  const int exp = mag >> FracBits;
  if (exp == max_exp) {
    if (frac && !(frac & quiet)) state.pending_flags |= 1; // invalid
    return frac ? a | quiet : a;
  }
  if (exp == 0 && (!frac || (ExpBits != 5 && (state.mxcsr & 0x40)))) return sign;

  const int scale = (imm >> 4) & 15;
  const int drop = FracBits + bias - (exp ? exp : 1) - scale;
  if (drop <= 0) return a;
  // For |x| < 2^-scale the two neighbors are zero and one rounding unit.
  // Otherwise clearing the low 'drop' fraction bits rounds toward zero.
  u64 lower, upper;
  bool nearest_up;
  if (drop > FracBits) {
    lower = 0;
    upper = u64(bias - scale) << FracBits;
    nearest_up = drop == FracBits + 1 && exp && frac;
  } else {
    const u64 step = 1ULL << drop;
    const u64 lost = frac & (step - 1);
    if (!lost) return a;
    lower = mag - lost;
    upper = lower + step;
    const bool odd = ((exp ? hidden : 0) | frac) & step;
    nearest_up = lost > step / 2 || (lost == step / 2 && odd);
  }
  if (!(imm & 8)) state.pending_flags |= 0x20; // precision
  const int rc = ((imm & 4) ? (state.mxcsr >> 13) : imm) & 3;
  const bool up = rc == 0 ? nearest_up : rc == (sign ? 1 : 2);
  return sign | (up ? upper : lower);
}

// DAZ: Denormals-Are-Zeros (MXCSR bit 6) — flush denormal inputs to ±0
static inline float f32_daz(float f, u32 mxcsr) {
  if (!(mxcsr & 0x0040))
    return f;
  u32 bits;
  memcpy(&bits, &f, 4);
  if ((bits & 0x7F800000) == 0 && (bits & 0x007FFFFF) != 0) {
    bits &= 0x80000000;  // preserve sign, zero out mantissa
    memcpy(&f, &bits, 4);
  }
  return f;
}

static inline double f64_daz(double f, u32 mxcsr) {
  if (!(mxcsr & 0x0040))
    return f;
  u64 bits;
  memcpy(&bits, &f, 8);
  if ((bits & 0x7FF0000000000000ULL) == 0 && (bits & 0x000FFFFFFFFFFFFFULL) != 0) {
    bits &= 0x8000000000000000ULL;
    memcpy(&f, &bits, 8);
  }
  return f;
}

// FTZ: Flush-To-Zero (MXCSR bit 15) — flush denormal results to ±0
static inline float f32_ftz(float f, u32 mxcsr) {
  if (!(mxcsr & 0x8000))
    return f;
  u32 bits;
  memcpy(&bits, &f, 4);
  if ((bits & 0x7F800000) == 0 && (bits & 0x007FFFFF) != 0) {
    bits &= 0x80000000;
    memcpy(&f, &bits, 4);
  }
  return f;
}

static inline double f64_ftz(double f, u32 mxcsr) {
  if (!(mxcsr & 0x8000))
    return f;
  u64 bits;
  memcpy(&bits, &f, 8);
  if ((bits & 0x7FF0000000000000ULL) == 0 && (bits & 0x000FFFFFFFFFFFFFULL) != 0) {
    bits &= 0x8000000000000000ULL;
    memcpy(&f, &bits, 8);
  }
  return f;
}

// DAZ for raw u64 bit patterns
static inline u64 f32_daz_bits(u64 a, u32 mxcsr) {
  if (!(mxcsr & 0x0040))
    return a;
  u32 bits = (u32)a;
  if ((bits & 0x7F800000) == 0 && (bits & 0x007FFFFF) != 0)
    return bits & 0x80000000;
  return a;
}

static inline u64 f64_daz_bits(u64 a, u32 mxcsr) {
  if (!(mxcsr & 0x0040))
    return a;
  if ((a & 0x7FF0000000000000ULL) == 0 && (a & 0x000FFFFFFFFFFFFFULL) != 0)
    return a & 0x8000000000000000ULL;
  return a;
}

// =========================================================================
// Helper: convert between lbits (Sail arbitrary-width bitvector) and bytes
// =========================================================================

// bits_to_bytes and bytes_to_bits are defined in x86-helpers.h

// Helper: long double <-> lbits(80) conversion
static long double lbits_to_f80(lbits val) {
  u8 bytes[10];
  bits_to_bytes(val, bytes, 10);
  long double result;
  memcpy(&result, bytes, 10);
  return result;
}

static void f80_to_lbits(lbits *out, long double val) {
  u8 bytes[10] = {};
  memcpy(bytes, &val, 10);
  bytes_to_bits(out, bytes, 10, 80);
}

// =========================================================================
// Memory: __read_mem, __write_mem
// =========================================================================

// =========================================================================
// IEEE 754 single-precision (f32) operations
// =========================================================================

// Keep host exceptions masked. FTZ only applies to masked underflow.
static u32 simd_control(u32 mxcsr) {
  return (mxcsr & ((mxcsr & 0x800) ? 0xE040 : 0x6040)) | 0x1F80;
}

// A masked range exception rounds again to a subnormal, infinity or
// the largest finite value. With the exception unmasked, PE describes
// only the first rounding, to destination precision with an unbounded
// exponent (SDM Vol.1 §11.5.2). Test exactness on integer significands
// only on this exceptional path. A binary64 product needs 106 bits.
struct BinaryTerm {
  __int128 sig;
  int exp;

  __uint128_t magnitude() const { return sig < 0 ? -sig : sig; }
  int width() const { return std::bit_width(magnitude()); }
};

template <typename U>
static BinaryTerm binary_term(U bits, u32 mxcsr) {
  constexpr int frac = sizeof(U) == 4 ? 23 : 52;
  constexpr int bias = sizeof(U) == 4 ? 127 : 1023;
  constexpr U hidden = U(1) << frac;
  int e = (bits >> frac) & (2 * bias + 1);
  i64 m = bits & (hidden - 1);
  if (e) m |= hidden;
  else if (mxcsr & 0x40) m = 0;  // DAZ
  return {bits >> (sizeof(U) * 8 - 1) ? -m : m, std::max(e, 1) - bias - frac};
}

// Count the significant bits of a + b after cancellation. Strip the
// low term's trailing zeros before aligning. If the high term still
// exceeds 126 bits, the low term (at most 106 bits) cannot cancel it
// or its own low bit. The sum must then lose precision.
static bool sum_inexact(int precision, BinaryTerm a, BinaryTerm b) {
  if (!a.sig) std::swap(a, b);
  if (!a.sig) return false;
  if (b.sig) {
    if (a.exp < b.exp) std::swap(a, b);
    int trim = std::min(a.exp - b.exp, std::countr_zero(b.magnitude()));
    int shift = a.exp - b.exp - trim;
    if (a.width() + shift > 126) return true;
    a.sig = (a.sig << shift) + (b.sig >> trim);
  }
  return a.width() > precision + std::countr_zero(a.magnitude());
}

template <typename U, typename Inexact>
static u32 arithmetic_status(u32 mxcsr, u32 flags, U result, Inexact inexact) {
  if ((mxcsr & 0xC00) == 0xC00) return flags;
  constexpr int precision = sizeof(U) == 4 ? 24 : 53;
  U magnitude = result & (std::numeric_limits<U>::max() >> 1);
  // An exact subnormal also signals when underflow is unmasked.
  if (!(mxcsr & 0x800) && magnitude && magnitude < (U(1) << (precision - 1)))
    flags |= 0x10;
  if (flags & ~(mxcsr >> 7) & 0x18)
    flags = (flags & ~0x20U) | (inexact(precision) ? 0x20 : 0);
  return flags;
}

enum class RangeOp { None, Add, Sub, Mul, Div, Narrow };

template <RangeOp op, typename U>
static u32 lane_status(u32 mxcsr, u32 flags, U result, U a, u64 b) {
  if constexpr (op == RangeOp::None) return flags;
  return arithmetic_status(mxcsr, flags, result, [&](int precision) {
    if constexpr (op == RangeOp::Narrow)
      return sum_inexact(precision, binary_term(b, mxcsr), {});
    auto x = binary_term(a, mxcsr);
    auto y = binary_term(U(b), mxcsr);
    if constexpr (op == RangeOp::Div) {
      // A quotient terminates in binary iff the odd part of the
      // divisor divides the dividend. Both inputs already fit.
      u64 d = y.magnitude();
      return d && u64(x.magnitude()) % (d >> std::countr_zero(d)) != 0;
    }
    if constexpr (op == RangeOp::Mul)
      return sum_inexact(precision, {x.sig * y.sig, 0}, {});
    if constexpr (op == RangeOp::Sub) y.sig = -y.sig;
    return sum_inexact(precision, x, y);
  });
}

// Evaluate a lane under the guest's rounding, DAZ and FTZ controls.
// Mask every host exception, clear the six status bits and collect the
// flags before restoring the caller's MXCSR. Keep these steps in one
// asm block so the compiler cannot reorder the operation or fold it.
// Using the original bit patterns also preserves SNaN and denormal
// inputs until the operation that reports them.
#define SSE_LANE(insn, type, op)                                           \
  const type lhs = type(a);                                                \
  const u32 control = simd_control(mxcsr_state.mxcsr);                     \
  u32 saved, result;                                                       \
  asm volatile("stmxcsr %[saved]\n\t"                                      \
               "ldmxcsr %[control]\n\t"                                    \
               insn " %[b], %[a]\n\t"                                     \
               "stmxcsr %[result]\n\t"                                     \
               "ldmxcsr %[saved]"                                         \
               : [saved] "=&m"(saved), [result] "=m"(result), [a] "+x"(a) \
               : [control] "m"(control), [b] "x"(b));                      \
  mxcsr_state.pending_flags |= lane_status<RangeOp::op>(                   \
      mxcsr_state.mxcsr, result & 0x3F, type(a), lhs, b);                  \
  return type(a)

u64 Model::z__f32_add(u64 a, u64 b) { SSE_LANE("addss", u32, Add); }
u64 Model::z__f32_sub(u64 a, u64 b) { SSE_LANE("subss", u32, Sub); }
u64 Model::z__f32_mul(u64 a, u64 b) { SSE_LANE("mulss", u32, Mul); }
u64 Model::z__f32_div(u64 a, u64 b) { SSE_LANE("divss", u32, Div); }
u64 Model::z__f32_min(u64 a, u64 b) { SSE_LANE("minss", u32, None); }
u64 Model::z__f32_max(u64 a, u64 b) { SSE_LANE("maxss", u32, None); }
u64 Model::z__f32_sqrt(u64 b) {
  u64 a = b;
  SSE_LANE("sqrtss", u32, None);
}

u64 Model::z__f64_add(u64 a, u64 b) { SSE_LANE("addsd", u64, Add); }
u64 Model::z__f64_sub(u64 a, u64 b) { SSE_LANE("subsd", u64, Sub); }
u64 Model::z__f64_mul(u64 a, u64 b) { SSE_LANE("mulsd", u64, Mul); }
u64 Model::z__f64_div(u64 a, u64 b) { SSE_LANE("divsd", u64, Div); }
u64 Model::z__f64_min(u64 a, u64 b) { SSE_LANE("minsd", u64, None); }
u64 Model::z__f64_max(u64 a, u64 b) { SSE_LANE("maxsd", u64, None); }
u64 Model::z__f64_sqrt(u64 b) {
  u64 a = b;
  SSE_LANE("sqrtsd", u64, None);
}

u64 Model::z__f64_to_f32(u64 b) {
  u64 a = 0;
  SSE_LANE("cvtsd2ss", u32, Narrow);
}

u64 Model::z__f32_to_f64(u64 b) {
  u64 a = 0;
  SSE_LANE("cvtss2sd", u64, None);
}

#undef SSE_LANE

unit Model::z__put_fp_flags(u64 flags) {
  mxcsr_state.pending_flags |= flags;
  return UNIT;
}

u64 Model::z__take_fp_flags(unit) {
  u32 flags = mxcsr_state.pending_flags;
  mxcsr_state.pending_flags = 0;
  return flags;
}

// Use full-precision arithmetic for approximations, with fixed rounding
// and no exception reporting. The lane helpers preserve the host MXCSR.
// Discard their flags without disturbing any pending guest flags.
static u64 approximate(MXCSRState &state, u32 modes, auto operation) {
  const MXCSRState saved = state;
  state = {.mxcsr = 0x1F80 | (modes & 0x8040)};
  const u64 result = operation();
  state = saved;
  return result;
}

// SSE and VEX RCP/RSQRT always use DAZ and FTZ.
u64 Model::z__f32_rcp(u64 a) {
  const u32 result = approximate(mxcsr_state, 0x8040, [&] {
    return z__f32_div(0x3F800000, a);
  });
  // At |x| = 2^126 the exact reciprocal is the smallest normal, so
  // FTZ leaves it alone. Zen 4 and Emerald Rapids both flush the
  // RCP approximation here (SDM Vol. 2B pp. 4-538, 4-540). Preserve
  // its sign. VRCP14 uses the ordinary FTZ rule even at this input.
  const u32 keep_magnitude = -u32((a & 0x7FFFFFFF) != 0x7E800000);
  return result & (0x80000000 | keep_magnitude);
}

u64 Model::z__f32_rsqrt(u64 a) {
  return approximate(mxcsr_state, 0x8040, [&] {
    return z__f32_div(0x3F800000, z__f32_sqrt(a));
  });
}

u64 Model::z__f32_round(u64 a, u64 imm) {
  return round_scaled<8, 23>(a, imm & 15, mxcsr_state);
}

// =========================================================================
// IEEE 754 double-precision (f64) operations
// =========================================================================

u64 Model::z__f64_round(u64 a, u64 imm) {
  return round_scaled<11, 52>(a, imm & 15, mxcsr_state);
}

// =========================================================================
// FP comparison
// =========================================================================

// The host may have DAZ set even when the guest wants subnormals.
// Compare the signed magnitudes of the encodings as integers. This
// makes both zeros equal and leaves the host exception flags alone.
// Sail checks the original operands for signaling NaNs and denormals.
template <int ExpBits, int FracBits>
static zFPCompareResult compare_fp(u64 a, u64 b) {
  constexpr u64 sign = 1ULL << (ExpBits + FracBits);
  constexpr u64 inf = sign - (1ULL << FracBits);
  const i64 x = a & (sign - 1), y = b & (sign - 1);
  if (x > inf || y > inf) return zFP_UNORDERED;
  const i64 lhs = (a & sign) ? -x : x;
  const i64 rhs = (b & sign) ? -y : y;
  return lhs < rhs ? zFP_LT : lhs > rhs ? zFP_GT : zFP_EQ;
}

enum zFPCompareResult Model::z__f32_compare(u64 a, u64 b) {
  return compare_fp<8, 23>(f32_daz_bits(a, mxcsr_state.mxcsr),
                           f32_daz_bits(b, mxcsr_state.mxcsr));
}

enum zFPCompareResult Model::z__f64_compare(u64 a, u64 b) {
  return compare_fp<11, 52>(f64_daz_bits(a, mxcsr_state.mxcsr),
                            f64_daz_bits(b, mxcsr_state.mxcsr));
}

enum zFPCompareResult Model::z__f16_compare(u64 a, u64 b) {
  return compare_fp<5, 10>(a, b);
}

// =========================================================================
// Int <-> Float conversions
// =========================================================================

// Round a positive magnitude after shifting out fractional bits. Use
// integer arithmetic in both directions so a host without AVX-512 also
// supports unsigned conversions and no host rounding mode is changed.
static u64 round_conversion(u64 value, int shift, bool negative, unsigned rc, bool &inexact) {
  inexact = false;
  if (shift <= 0) return value << -shift;

  u64 whole = shift < 64 ? value >> shift : 0;
  u64 lost = shift < 64 ? value - (whole << shift) : value;
  inexact = lost != 0;
  if (!inexact) return whole;
  if (rc == 0 && shift <= 64) {
    u64 half = 1ULL << (shift - 1);
    if (lost > half || (lost == half && (whole & 1))) ++whole;
  } else if ((negative && rc == 1) || (!negative && rc == 2)) {
    ++whole;
  }
  return whole;
}

// CVT(T)SS2SI and its packed, double and unsigned counterparts test
// representability *after* rounding. A negative fraction rounded to zero
// fits an unsigned destination. An invalid result raises IE instead of PE
// for that lane and returns the signed or unsigned indefinite value.
template<class F, class I>
static u64 fp_to_integer(MXCSRState &state, u64 a, bool trunc) {
  constexpr int fraction = std::numeric_limits<F>::digits - 1;
  constexpr int bias = std::numeric_limits<F>::max_exponent - 1;
  constexpr u64 max = std::numeric_limits<I>::max();
  constexpr u64 min_magnitude = std::is_signed_v<I> ? max + 1 : 0;
  auto invalid = [&]() {
    state.pending_flags |= 0x01;
    return std::is_signed_v<I> ? min_magnitude : max;
  };

  bool negative = (a >> (sizeof(F) * 8 - 1)) & 1;
  int exponent = (a >> fraction) & (2 * bias + 1);
  u64 significand = a & ((1ULL << fraction) - 1);
  if (exponent == 0) {
    if (state.mxcsr & 0x40) return 0;  // DAZ
    exponent = 1;  // subnormal, no hidden bit
  } else {
    significand |= 1ULL << fraction;
  }
  exponent -= bias;
  if (exponent >= int(sizeof(I) * 8)) return invalid();  // includes infinity and NaN
  bool inexact;
  unsigned rc = trunc ? 3 : (state.mxcsr >> 13) & 3;
  u64 magnitude = round_conversion(significand, fraction - exponent, negative, rc, inexact);
  if (magnitude > (negative ? min_magnitude : max)) return invalid();
  if (inexact) state.pending_flags |= 0x20;
  return std::make_unsigned_t<I>(negative ? -magnitude : magnitude);
}

template<class I, class F>
static u64 integer_to_fp(MXCSRState &state, u64 a) {
  constexpr int fraction = std::numeric_limits<F>::digits - 1;
  constexpr int bias = std::numeric_limits<F>::max_exponent - 1;
  I value = I(a);
  if (value == 0) return 0;
  bool negative = value < 0;
  u64 magnitude = negative ? -u64(value) : u64(value);
  int exponent = std::bit_width(magnitude) - 1;
  bool inexact;
  u64 significand = round_conversion(magnitude, exponent - fraction, negative,
                                     (state.mxcsr >> 13) & 3, inexact);
  if (inexact) state.pending_flags |= 0x20;

  // Add the hidden bit into the exponent. A carry from rounding can
  // normalize the result to the next power of two.
  u64 sign = u64(negative) << (sizeof(F) * 8 - 1);
  return sign | ((u64(exponent + bias - 1) << fraction) + significand);
}

u64 Model::z__int32_to_f32(u64 a) { return integer_to_fp<i32, float>(mxcsr_state, a); }
u64 Model::z__int64_to_f32(u64 a) { return integer_to_fp<i64, float>(mxcsr_state, a); }
u64 Model::z__uint32_to_f32(u64 a) { return integer_to_fp<u32, float>(mxcsr_state, a); }
u64 Model::z__uint64_to_f32(u64 a) { return integer_to_fp<u64, float>(mxcsr_state, a); }

u64 Model::z__int32_to_f64(u64 a) { return integer_to_fp<i32, double>(mxcsr_state, a); }
u64 Model::z__int64_to_f64(u64 a) { return integer_to_fp<i64, double>(mxcsr_state, a); }
u64 Model::z__uint32_to_f64(u64 a) { return integer_to_fp<u32, double>(mxcsr_state, a); }
u64 Model::z__uint64_to_f64(u64 a) { return integer_to_fp<u64, double>(mxcsr_state, a); }

u64 Model::z__f32_to_int32(u64 a) { return fp_to_integer<float, i32>(mxcsr_state, a, false); }
u64 Model::z__f32_to_int64(u64 a) { return fp_to_integer<float, i64>(mxcsr_state, a, false); }
u64 Model::z__f32_to_int32_trunc(u64 a) { return fp_to_integer<float, i32>(mxcsr_state, a, true); }
u64 Model::z__f32_to_int64_trunc(u64 a) { return fp_to_integer<float, i64>(mxcsr_state, a, true); }

u64 Model::z__f32_to_uint32(u64 a) { return fp_to_integer<float, u32>(mxcsr_state, a, false); }
u64 Model::z__f32_to_uint64(u64 a) { return fp_to_integer<float, u64>(mxcsr_state, a, false); }
u64 Model::z__f32_to_uint32_trunc(u64 a) { return fp_to_integer<float, u32>(mxcsr_state, a, true); }
u64 Model::z__f32_to_uint64_trunc(u64 a) { return fp_to_integer<float, u64>(mxcsr_state, a, true); }

u64 Model::z__f64_to_int32(u64 a) { return fp_to_integer<double, i32>(mxcsr_state, a, false); }
u64 Model::z__f64_to_int64(u64 a) { return fp_to_integer<double, i64>(mxcsr_state, a, false); }
u64 Model::z__f64_to_int32_trunc(u64 a) { return fp_to_integer<double, i32>(mxcsr_state, a, true); }
u64 Model::z__f64_to_int64_trunc(u64 a) { return fp_to_integer<double, i64>(mxcsr_state, a, true); }

u64 Model::z__f64_to_uint32(u64 a) { return fp_to_integer<double, u32>(mxcsr_state, a, false); }
u64 Model::z__f64_to_uint64(u64 a) { return fp_to_integer<double, u64>(mxcsr_state, a, false); }
u64 Model::z__f64_to_uint32_trunc(u64 a) { return fp_to_integer<double, u32>(mxcsr_state, a, true); }
u64 Model::z__f64_to_uint64_trunc(u64 a) { return fp_to_integer<double, u64>(mxcsr_state, a, true); }

// x87 FPU state is now managed in Sail (core/x87_regs.sail).
// The Sail registers zx87_ST, zx87_cw, zx87_sw, zx87_tw are accessed
// directly by the generated C++ code.

// =========================================================================
// x87 80-bit FP arithmetic (using host long double)
// =========================================================================

// Execute on a clean x87 stack with the guest's precision and rounding
// controls. Register arithmetic also needs the guest's DM, OM and UM.
// An unmasked denormal operand stops the calculation before rounding.
// Unmasked overflow and underflow return a rounded significand with an
// adjusted exponent (SDM Vol.1, sections 8.5.4 and 8.5.5). Memory stores
// instead leave the destination unchanged.
//
// Keep the entire sequence in one asm block. The non-waiting FNSTSW
// and FNCLEX must follow the operation immediately, before any waiting
// instruction can deliver a pending exception or overwrite C1.
#define X87_EVAL(masks, out, op, finish, dst, ...)                             \
  do {                                                                         \
    u8 saved[108];                                                             \
    u16 control = (0x007F & ~(masks)) | (zx87_cw & (0x0F00 | (masks)));        \
    u16 status;                                                                \
    asm volatile("fnsave %[saved]\n\t"                                         \
                 "fldcw %[cw]\n\t"                                             \
                 op "\n\t"                                                     \
                 "fnstsw %[sw]\n\t"                                            \
                 "fnclex\n\t"                                                  \
                 finish                                                        \
                 "frstor %[saved]"                                             \
                 : [saved] "=&m"(saved), [result] out(dst), [sw] "=m"(status)  \
                 : [cw] "m"(control) __VA_OPT__(,) __VA_ARGS__);               \
    pending_x87_status |= status & 0x023F;                                     \
  } while (0)

#define X87_OP(...) X87_EVAL(0, "=m", __VA_ARGS__)
#define X87_ARITH(...) X87_EVAL(0x001A, "=m", __VA_ARGS__)

u64 Model::z__peek_x87_flags(unit) {
  return pending_x87_status;
}

u64 Model::z__take_x87_flags(unit) {
  u16 flags = pending_x87_status;
  pending_x87_status = 0;
  return flags;
}

// Pass the original bits to FLD. In particular, no intermediate C++
// floating-point expression may quiet a signaling NaN.
#define X87_UNARY(op)                                                         \
  u8 x[10], r[10];                                                            \
  bits_to_bytes(a, x, 10);                                                    \
  X87_ARITH("fldt %[x]\n\t" op, "fstpt %[result]\n\t", r, [x] "m"(x));         \
  bytes_to_bits(rop, r, 10, 80)

// ST(0) = a, ST(1) = b.
#define X87_BINARY(op)                                                        \
  u8 x[10], y[10], r[10];                                                     \
  bits_to_bytes(a, x, 10);                                                    \
  bits_to_bytes(b, y, 10);                                                    \
  X87_ARITH("fldt %[y]\n\tfldt %[x]\n\t" op, "fstpt %[result]\n\t", r,         \
         [x] "m"(x), [y] "m"(y));                                             \
  bytes_to_bits(rop, r, 10, 80)

void Model::z__f80_add(lbits *rop, lbits a, lbits b) { X87_BINARY("fadd %%st(1), %%st"); }
void Model::z__f80_sub(lbits *rop, lbits a, lbits b) { X87_BINARY("fsub %%st(1), %%st"); }
void Model::z__f80_mul(lbits *rop, lbits a, lbits b) { X87_BINARY("fmul %%st(1), %%st"); }
void Model::z__f80_div(lbits *rop, lbits a, lbits b) { X87_BINARY("fdiv %%st(1), %%st"); }
void Model::z__f80_sqrt(lbits *rop, lbits a) { X87_UNARY("fsqrt"); }

void Model::z__f80_abs(lbits *rop, lbits a) {
  f80_to_lbits(rop, fabsl(lbits_to_f80(a)));
}

void Model::z__f80_chs(lbits *rop, lbits a) {
  f80_to_lbits(rop, -lbits_to_f80(a));
}

// FUCOM distinguishes signaling NaNs and unsupported formats from
// quiet NaNs. Sail adds IE for a quiet NaN on the ordered forms.
enum zFPCompareResult Model::z__f80_compare(lbits a, lbits b) {
  u8 x[10], y[10];
  bits_to_bytes(a, x, 10);
  bits_to_bytes(b, y, 10);
  u16 sw;
  X87_OP("fldt %[y]\n\tfldt %[x]\n\tfucom %%st(1)\n\tfnstsw %[result]",
         "", sw, [x] "m"(x), [y] "m"(y));
  if (sw & 0x0400) return zFP_UNORDERED;
  if (sw & 0x4000) return zFP_EQ;
  if (sw & 0x0100) return zFP_LT;
  return zFP_GT;
}

// FLD m32fp/m64fp, FST(P) and FIST(P)/FISTTP report exceptions at
// the source or destination precision. A masked invalid conversion to
// integer stores that destination's indefinite value.
#define X87_LOAD(op)                                                           \
  u8 r[10];                                                                    \
  X87_OP(op " %[x]", "fstpt %[result]\n\t", r, [x] "m"(a));                    \
  bytes_to_bits(rop, r, 10, 80)

// FST(P) signals unmasked underflow even for an exact subnormal.
// Use the guest's range masks and a read/write temporary since the
// operation can leave it untouched. Sail suppresses the store and pop.
#define X87_STORE(op, type)                                                    \
  u8 x[10];                                                                    \
  type r = 0;                                                                  \
  bits_to_bytes(a, x, 10);                                                     \
  X87_EVAL(0x18, "+m", "fldt %[x]\n\t" op " %[result]", "", r, [x] "m"(x));    \
  return r

void Model::z__f80_from_f32(lbits *rop, u64 a) { X87_LOAD("flds"); }
void Model::z__f80_from_f64(lbits *rop, u64 a) { X87_LOAD("fldl"); }
u64 Model::z__f80_to_f32(lbits a) { X87_STORE("fstps", u32); }
u64 Model::z__f80_to_f64(lbits a) { X87_STORE("fstpl", u64); }
u64 Model::z__f80_to_int16(lbits a) { X87_STORE("fistps", u16); }
u64 Model::z__f80_to_int32(lbits a) { X87_STORE("fistpl", u32); }
u64 Model::z__f80_to_int64(lbits a) { X87_STORE("fistpll", u64); }
u64 Model::z__f80_to_int16_trunc(lbits a) { X87_STORE("fisttps", u16); }
u64 Model::z__f80_to_int32_trunc(lbits a) { X87_STORE("fisttpl", u32); }
u64 Model::z__f80_to_int64_trunc(lbits a) { X87_STORE("fisttpll", u64); }

#undef X87_LOAD
#undef X87_STORE

void Model::z__f80_from_int32(lbits *rop, u64 a) {
  f80_to_lbits(rop, (long double)(i32)a);
}

void Model::z__f80_from_int64(lbits *rop, u64 a) {
  f80_to_lbits(rop, (long double)(i64)a);
}

void Model::z__f80_from_int16(lbits *rop, u64 a) {
  f80_to_lbits(rop, (long double)(i16)a);
}

// x87 constants
void Model::z__f80_zzero(lbits *rop, unit) {
  f80_to_lbits(rop, 0.0L);
}

void Model::z__f80_one(lbits *rop, unit) {
  f80_to_lbits(rop, 1.0L);
}

// The x87 constants are rounded using FCW.RC, independently of PC.
#define X87_CONST(op)                                                         \
  u8 r[10];                                                                   \
  X87_OP(op, "fstpt %[result]\n\t", r);                                       \
  bytes_to_bits(rop, r, 10, 80)

void Model::z__f80_log2_10(lbits *rop, unit) { X87_CONST("fldl2t"); }
void Model::z__f80_log2_e(lbits *rop, unit) { X87_CONST("fldl2e"); }
void Model::z__f80_pi(lbits *rop, unit) { X87_CONST("fldpi"); }
void Model::z__f80_log10_2(lbits *rop, unit) { X87_CONST("fldlg2"); }
void Model::z__f80_ln_2(lbits *rop, unit) { X87_CONST("fldln2"); }

#undef X87_CONST

// libm and x87 differ in range reduction near 2^63. Use x87 to obtain
// both the actual result and its exception flags. Sail handles inputs
// outside the trigonometric instructions' range before calling us.
void Model::z__f80_sin(lbits *rop, lbits a) { X87_UNARY("fsin"); }
void Model::z__f80_cos(lbits *rop, lbits a) { X87_UNARY("fcos"); }

// FSINCOS produces a single C1 which can differ from the combined
// rounding indicators of FSIN and FCOS. Save both results together.
void Model::z__f80_sincos(lbits *rop, lbits a) {
  u8 x[10], r[20];
  bits_to_bytes(a, x, 10);
  X87_ARITH("fldt %[x]\n\tfsincos", "fstpt (%[r])\n\tfstpt 10(%[r])\n\t", r,
         [x] "m"(x), [r] "r"(r));
  bytes_to_bits(rop, r, 20, 160);
}

void Model::z__f80_2xm1(lbits *rop, lbits a) { X87_UNARY("f2xm1"); }
void Model::z__f80_scale(lbits *rop, lbits a, lbits b) { X87_BINARY("fscale"); }

// FPATAN, FYL2X and FYL2XP1 take y in ST(1) and x in ST(0).
void Model::z__f80_atan2(lbits *rop, lbits b, lbits a) { X87_BINARY("fpatan"); }
void Model::z__f80_yl2x(lbits *rop, lbits b, lbits a) { X87_BINARY("fyl2x"); }
void Model::z__f80_yl2xp1(lbits *rop, lbits b, lbits a) { X87_BINARY("fyl2xp1"); }

// FPTAN and FXTRACT push a second result above the old ST(0). Sample
// the status before popping that result to get at the first one.
#define X87_LOWER(op)                                                         \
  u8 x[10], r[10];                                                            \
  bits_to_bytes(a, x, 10);                                                    \
  X87_ARITH("fldt %[x]\n\t" op, "fstp %%st(0)\n\tfstpt %[result]\n\t", r,      \
         [x] "m"(x));                                                         \
  bytes_to_bits(rop, r, 10, 80)

void Model::z__f80_tan(lbits *rop, lbits a) { X87_LOWER("fptan"); }
void Model::z__f80_extract_exponent(lbits *rop, lbits a) { X87_LOWER("fxtract"); }
void Model::z__f80_extract_significand(lbits *rop, lbits a) { X87_UNARY("fxtract"); }

#undef X87_LOWER

// FPREM and FPREM1, exactly as their Operation (SDM Vol.2A):
//
//   D := exponent(ST(0)) – exponent(ST(1));
//   IF D < 64
//     Q := ST(0) / ST(1) truncated toward zero (FPREM), or rounded to the
//          nearest integer, ties to even (FPREM1);
//     ST(0) := ST(0) – (ST(1) ∗ Q); C2 := 0; C0, C3, C1 := Q2, Q1, Q0;
//   ELSE
//     C2 := 1;
//     N := An implementation-dependent number between 32 and 63;
//     QQ := (ST(0) / ST(1)) / 2^(D − N) truncated toward zero (both);
//     ST(0) := ST(0) – (ST(1) ∗ QQ ∗ 2^(D − N));
//
// N = 32 + D mod 32 on both vendors: the APM's rule ("N = 32 + (ExpDiff
// mod 32)", Vol.5 FPREM and FPREM1, Action) and, for Intel, the model's
// choice of the implementation-dependent N.  The computation is on the
// 64-bit significands, so it is exact, whatever the rounding control (the
// "exact result" of the Description); a host fmodl or remainderl would
// loop to the complete remainder instead.  The exponent of a denormal
// operand is that of its normalized significand, and the result is
// normalized, or denormal where its exponent requires; a pseudo-denormal
// dividend that is the result (|ST(0)| < |ST(1)|) comes back with
// exponent 1: pseudo-denormals "are handled correctly, considering the
// biased exponent as 1" (SDM Vol.1 §8.2.2), "the processor accepts
// pseudo-denormal source operands but it does not produce pseudo-denormal
// results" (APM Vol.1 §6.3.3.3).
//
// The special operands follow Table 3-33 (FPREM) and 3-34 (FPREM1): an
// unsupported format, an infinite dividend or a zero divisor give the
// indefinite (#IA); a NaN, the QNaN that Vol.1 Table 4-8 selects (as in
// Bochs, with a tie of significands, which the SDM does not decide and the
// APM leaves undefined (Vol.1 Table 6-7, note 4), going to the positive
// NaN); a zero dividend or an infinite divisor give ST(0).
//
// Returns the result in bits 79..0 and Q0, Q1, Q2 and C2 in bits 80..83,
// all zero for a NaN result, which has no quotient. Bits 84 and 85
// report IE and DE. Invalid operations and NaN propagation take priority
// over the denormal-operand exception.
static void f80_prem(lbits *rop, lbits a, lbits b, bool nearest,
                     u16 cw, zVendor vendor, u16 &status) {
  u8 bytes[11] = {};
  u64 ma, mb;
  u16 sea, seb;
  bits_to_bytes(a, bytes, 10);
  memcpy(&ma, bytes, 8);
  memcpy(&sea, bytes + 8, 2);
  bits_to_bytes(b, bytes, 10);
  memcpy(&mb, bytes, 8);
  memcpy(&seb, bytes + 8, 2);
  int ea = sea & 0x7FFF, eb = seb & 0x7FFF;
  bool sign = sea >> 15;

  u64 m = 0;
  u16 se = 0;
  unsigned cc = 0;  // Q0, Q1, Q2, C2
  unsigned flags = 0;  // IE, DE
  auto unsupported = [](int e, u64 s) { return e != 0 && !(s >> 63); };
  auto is_nan = [](int e, u64 s) { return e == 0x7FFF && (s << 1) != 0; };
  auto finish = [&] {
    memcpy(bytes, &m, 8);
    memcpy(bytes + 8, &se, 2);
    bytes[10] = u8(cc | (flags << 4));
    bytes_to_bits(rop, bytes, 11, 86);
  };
  if (unsupported(ea, ma) || unsupported(eb, mb) ||
      (!is_nan(ea, ma) && !is_nan(eb, mb) &&
       (ea == 0x7FFF || (eb == 0 && mb == 0)))) {
    flags = 1;
    m = 0xC000000000000000ull;  // the real indefinite
    se = 0xFFFF;
    return finish();
  }
  if (is_nan(ea, ma) || is_nan(eb, mb)) {
    bool a_snan = is_nan(ea, ma) && !(ma >> 62 & 1);
    bool b_snan = is_nan(eb, mb) && !(mb >> 62 & 1);
    if (a_snan || b_snan) flags = 1;
    bool take_a;
    if (is_nan(ea, ma) && is_nan(eb, mb) && a_snan == b_snan) {
      u64 qa = ma | 0xC000000000000000ull, qb = mb | 0xC000000000000000ull;
      take_a = qa != qb ? qa > qb : sea < seb;
    } else {
      // One NaN, or an SNaN and a QNaN: the QNaN.
      take_a = is_nan(ea, ma) && !(a_snan && is_nan(eb, mb));
    }
    m = (take_a ? ma : mb) | 0xC000000000000000ull;
    se = take_a ? sea : seb;
    return finish();
  }

  // Test before normalization so that pseudo-denormals also set DE.
  if ((ea == 0 && ma != 0) || (eb == 0 && mb != 0)) flags = 2;

  // Finite operands, ST(1) nonzero: sig * 2^(exp - 16383 - 63) with the
  // significand normalized, the exponent of a denormal below 1.
  auto normalize = [](int &e, u64 &s) {
    if (e == 0 && s != 0) {
      int shift = __builtin_clzll(s);
      s <<= shift;
      e = 1 - shift;
    }
  };
  unsigned __int128 rem;
  int ebase;  // the exponent of rem's units, as of a significand
  bool negate = false;
  if (ea == 0 && ma == 0) {
    rem = 0;
    ebase = 1;
  } else if (eb == 0x7FFF) {
    normalize(ea, ma);
    rem = ma;
    ebase = ea;
  } else {
    normalize(ea, ma);
    normalize(eb, mb);
    int d = ea - eb;
    if (d >= 64) {
      int n = 32 + d % 32;
      rem = ((unsigned __int128)ma << n) % mb;
      ebase = ea - n;
      cc = 8;
    } else if (d < 0) {
      // |ST(0)| < |ST(1)|: Q = 0, but FPREM1 rounds a quotient above 1/2
      // (D = -1 and ma > mb) to 1.
      rem = ma;
      ebase = ea;
      if (nearest && d == -1 && ma > mb) {
        rem = ((unsigned __int128)mb << 1) - ma;
        negate = true;
        cc = 1;
      }
    } else {
      unsigned __int128 num = (unsigned __int128)ma << d;
      u64 q = u64(num / mb);
      rem = num % mb;
      ebase = eb;
      if (nearest && (2 * rem > mb || (2 * rem == mb && (q & 1)))) {
        q++;
        rem = mb - rem;
        negate = true;
      }
      cc = unsigned(q & 7);
    }
  }
  // "When the result is 0, its sign is the same as that of the dividend."
  bool rsign = rem != 0 && negate ? !sign : sign;
  u64 r = u64(rem);
  if (r == 0) {
    m = 0;
    se = u16(rsign << 15);
  } else {
    int shift = __builtin_clzll(r);
    int e = ebase - shift;
    // Even an exact tiny remainder signals unmasked underflow. Keep
    // the normalized significand and adjust its exponent (SDM Vol.1
    // section 8.5.5). Sail handles operand exceptions before using it.
    // With an infinite divisor Intel returns a subnormal dividend
    // unchanged. AMD still signals underflow and adjusts the exponent.
    if (e < 1 && !(cw & 0x10) && (eb != 0x7FFF || vendor == zVendor_AMD)) {
      status |= 0x10;
      e += 24576;
    }
    if (e >= 1) {
      m = r << shift;
      se = u16(rsign << 15 | e);
    } else {
      // A denormal: the result is a multiple of the smallest one.
      m = ebase >= 1 ? r << (ebase - 1) : r >> (1 - ebase);
      se = u16(rsign << 15);
    }
  }
  finish();
}

void Model::z__f80_prem(lbits *rop, lbits a, lbits b) {
  f80_prem(rop, a, b, false, zx87_cw, zvendor, pending_x87_status);
}

void Model::z__f80_prem1(lbits *rop, lbits a, lbits b) {
  f80_prem(rop, a, b, true, zx87_cw, zvendor, pending_x87_status);
}

void Model::z__f80_round(lbits *rop, lbits a) { X87_UNARY("frndint"); }

void Model::z__f80_from_bcd(lbits *rop, lbits a) {
  u8 x[10], r[10];
  bits_to_bytes(a, x, 10);
  X87_OP("fbld %[x]", "fstpt %[result]\n\t", r, [x] "m"(x));
  bytes_to_bits(rop, r, 10, 80);
}

void Model::z__f80_to_bcd(lbits *rop, lbits a) {
  u8 x[10], r[10];
  bits_to_bytes(a, x, 10);
  X87_OP("fldt %[x]\n\tfbstp %[result]", "", r, [x] "m"(x));
  bytes_to_bits(rop, r, 10, 80);
}

#undef X87_BINARY
#undef X87_UNARY
#undef X87_OP
#undef X87_ARITH
#undef X87_EVAL

// =========================================================================
// MXCSR
// =========================================================================

unit Model::z__ldmxcsr(u64 val) {
  mxcsr_state.mxcsr = (u32)val;
  return UNIT;
}

u64 Model::z__stmxcsr(unit) {
  return mxcsr_state.mxcsr;
}

// =========================================================================
// RDTSC
// =========================================================================

u64 Model::z__rdtsc(unit) {
  // In system mode, return a simulated TSC. The tsc counter is
  // incremented by the main loop (once per step), so it tracks
  // instruction count. This ensures timer calibration (comparing TSC
  // deltas against PIT intervals) produces consistent results.
  return (zsystem_mode ? tsc : __rdtsc()) + tsc_bias;
}

// =========================================================================
// RDRAND / RDSEED
// =========================================================================

struct ztuple_z8z5bv64zCz0z5bv1z9 Model::z__rdrand64(unit) {
  unsigned long long val;
  int ok;
  if (deterministic_rand_enabled()) {
    val = deterministic_rand64();
    ok = 1;
  } else {
    ok = _rdrand64_step(&val);
  }
  struct ztuple_z8z5bv64zCz0z5bv1z9 result;
  result.ztup0 = val;
  result.ztup1 = ok ? 1 : 0;
  return result;
}

struct ztuple_z8z5bv64zCz0z5bv1z9 Model::z__rdseed64(unit) {
  unsigned long long val;
  int ok;
  if (deterministic_rand_enabled()) {
    val = deterministic_rand64();
    ok = 1;
  } else {
    ok = _rdseed64_step(&val);
  }
  struct ztuple_z8z5bv64zCz0z5bv1z9 result;
  result.ztup0 = val;
  result.ztup1 = ok ? 1 : 0;
  return result;
}

// =========================================================================
// Software interrupt (INT n) — stub for user mode
// =========================================================================

unit Model::z__software_interrupt(u64 vec) {
  // In user mode, INT 0x80 was the old Linux syscall interface.
  // For now, just raise a fault exception.
  current_exception->kind = Kind_zFault;
  current_exception->variants.zFault.ztup0 = (i64)vec;
  current_exception->variants.zFault.ztup1 = 0;
  have_exception = true;
  return UNIT;
}

// =========================================================================
// WAIT/FWAIT — no-op in user mode
// =========================================================================

unit Model::z__wait(unit) {
  return UNIT;
}

// =========================================================================
// SYSCALL — handled externally by the emulator run loop
// =========================================================================

unit Model::z__syscall(u64 rip, u64 rflags) {
  // SYSCALL ABI: RCX = return address (next instruction), R11 = saved RFLAGS
  // rip is the address of the SYSCALL instruction itself;
  // zdecode_pos points past it (next instruction address).
  (void)rip;
  zGPR.data[1] = zdecode_pos;  // RCX = next instruction
  zGPR.data[11] = rflags;    // R11 = RFLAGS

  // Advance RIP past the SYSCALL instruction.
  zRIP = zdecode_pos;

  // Signal to the run loop that a syscall happened.
  zsystem_state = zSysSyscall;
  return UNIT;
}

// =========================================================================
// FMA (fused multiply-add) primitives
// =========================================================================

enum class FmaOp { Add, Sub, NegAdd, NegSub };

template <typename T>
static T fma_with_signs(FmaOp op, T a, T b, T c) {
  if (op == FmaOp::NegAdd || op == FmaOp::NegSub)
    a = -a;
  if (op == FmaOp::Sub || op == FmaOp::NegSub)
    c = -c;
  return std::fma(a, b, c);
}

// Evaluate an FMA with masked exceptions and a clean status word. Use
// std::fma so a host without FMA3 can still run the model. Keep the
// arithmetic inside the temporary floating-point environment even if
// the compiler inlines it.
template <typename F, typename U>
static u64 fma_lane(FmaOp op, U a, U b, U c, MXCSRState &state) {
  // Propagate NaNs in arithmetic operand order, before negating either
  // term. Any signaling NaN raises invalid, even one later in the order.
  constexpr U sign = U(1) << (sizeof(U) * 8 - 1);
  constexpr U inf = std::bit_cast<U>(std::numeric_limits<F>::infinity());
  constexpr U quiet = U(1) << (std::numeric_limits<F>::digits - 2);
  U nan = 0;
  for (U bits : {a, b, c}) {
    if ((bits & ~sign) > inf) {
      if (!(bits & quiet)) state.pending_flags |= 1;
      if (!nan) nan = bits | quiet;
    }
  }
  if (nan) return nan;

  F fa = std::bit_cast<F>(a), fb = std::bit_cast<F>(b), fc = std::bit_cast<F>(c);
  fenv_t saved;
  feholdexcept(&saved);
  set_rounding((state.mxcsr >> 13) & 3);
  _mm_setcsr(simd_control(state.mxcsr));
  asm volatile("" : "+x"(fa), "+x"(fb), "+x"(fc) : : "memory");
  F result = fma_with_signs(op, fa, fb, fc);
  asm volatile("" : "+x"(result) : : "memory");
  u32 flags = (_mm_getcsr() | fetestexcept(FE_ALL_EXCEPT)) & 0x3F;
  fesetenv(&saved);
  U bits = std::bit_cast<U>(result);
  state.pending_flags |= arithmetic_status(state.mxcsr, flags, bits, [&](int precision) {
    auto x = binary_term(a, state.mxcsr);
    auto y = binary_term(b, state.mxcsr);
    auto z = binary_term(c, state.mxcsr);
    if (op == FmaOp::NegAdd || op == FmaOp::NegSub) x.sig = -x.sig;
    if (op == FmaOp::Sub || op == FmaOp::NegSub) z.sig = -z.sig;
    return sum_inexact(precision, {x.sig * y.sig, x.exp + y.exp}, z);
  });
  return bits;
}

u64 Model::z__f32_fmadd(u64 a, u64 b, u64 c) {
  return fma_lane<float, u32>(FmaOp::Add, a, b, c, mxcsr_state);
}

u64 Model::z__f32_fmsub(u64 a, u64 b, u64 c) {
  return fma_lane<float, u32>(FmaOp::Sub, a, b, c, mxcsr_state);
}

u64 Model::z__f32_fnmadd(u64 a, u64 b, u64 c) {
  return fma_lane<float, u32>(FmaOp::NegAdd, a, b, c, mxcsr_state);
}

u64 Model::z__f32_fnmsub(u64 a, u64 b, u64 c) {
  return fma_lane<float, u32>(FmaOp::NegSub, a, b, c, mxcsr_state);
}

u64 Model::z__f64_fmadd(u64 a, u64 b, u64 c) {
  return fma_lane<double, u64>(FmaOp::Add, a, b, c, mxcsr_state);
}

u64 Model::z__f64_fmsub(u64 a, u64 b, u64 c) {
  return fma_lane<double, u64>(FmaOp::Sub, a, b, c, mxcsr_state);
}

u64 Model::z__f64_fnmadd(u64 a, u64 b, u64 c) {
  return fma_lane<double, u64>(FmaOp::NegAdd, a, b, c, mxcsr_state);
}

u64 Model::z__f64_fnmsub(u64 a, u64 b, u64 c) {
  return fma_lane<double, u64>(FmaOp::NegSub, a, b, c, mxcsr_state);
}

// =========================================================================
// VDPBF16PS accumulates the high pair first, then the low pair.
// Each FMA rounds independently and flushes tiny results. The operand
// order also gives NaNs in the low pair priority over the high pair,
// and both pairs priority over the accumulator (SDM Vol.2, Table 5-1).
// =========================================================================

u64 Model::z__vdpbf16ps_elem(u64 dst, u64 src1, u64 src2) {
  MXCSRState local{.mxcsr = 0x9FC0};  // RNE, DAZ, FTZ, no guest exceptions
  const u32 high = fma_lane<float, u32>(FmaOp::Add, src1 & 0xFFFF0000,
                                        src2 & 0xFFFF0000, dst, local);
  return fma_lane<float, u32>(FmaOp::Add, src1 << 16, src2 << 16, high, local);
}

// =========================================================================
// AVX-512 FP math: VSCALEF, VGETEXP, VRCP14, VRSQRT14
// =========================================================================

// Normalize a nonzero subnormal and return its biased exponent.
template <int FracBits>
static int normalize_subnormal(u64 &frac) {
  constexpr u64 leading = 1ULL << FracBits;
  int exp = 1;
  while (!(frac & leading)) {
    frac <<= 1;
    --exp;
  }
  frac &= leading - 1;
  return exp;
}

// VSCALEF scales the significand directly. Computing 2^floor(b) first
// can overflow or underflow even when the final result is exact.
template <int ExpBits, int FracBits, typename Multiply>
static u64 scale_fp(u64 a, u64 b, MXCSRState &state, Multiply mul) {
  constexpr int max_exp = (1 << ExpBits) - 1, bias = max_exp / 2;
  constexpr u64 leading = 1ULL << FracBits, quiet = leading >> 1;
  constexpr u64 inf = max_exp * leading, sign_bit = leading << ExpBits;
  u64 sign = a & sign_bit;
  bool negative = b & sign_bit;
  u64 x = a & (sign_bit - 1), y = b & (sign_bit - 1);
  if (x > inf || y > inf) {
    if ((x > inf && !(x & quiet)) || (y > inf && !(y & quiet)))
      state.pending_flags |= 1;
    else if (y == inf)
      return negative ? 0 : inf;
    return (x > inf ? a : b) | quiet;
  }
  if (x && x < leading)
    state.pending_flags |= 2;
  if (y == inf) {
    if ((!negative && !x) || (negative && x == inf)) {
      state.pending_flags |= 1;
      return sign_bit | inf | quiet;
    }
    return sign | (negative ? 0 : inf);
  }
  if (!x || x == inf)
    return a;

  // Only the first operand can raise DE. Tiny negative exponents
  // still round down to -1. Saturate beyond either format's range.
  int e = int(y >> FracBits) - bias;
  int scale;
  if (e < 0) {
    scale = (negative && y) ? -1 : 0;
  } else if (e >= 12) {
    scale = negative ? -4096 : 4096;
  } else {
    int shift = FracBits - e;
    u64 significand = leading | (y & (leading - 1));
    int magnitude = significand >> shift;
    bool discarded = (significand & ((1ULL << shift) - 1)) != 0;
    scale = negative ? -magnitude - int(discarded) : magnitude;
  }

  int exp = x >> FracBits;
  u64 frac = x & (leading - 1);
  if (!exp)
    exp = normalize_subnormal<FracBits>(frac);
  exp += scale;
  if (exp > 0 && exp < max_exp)
    return sign | (u64(exp) << FracBits) | frac;

  // At the limits, use a single multiply of two normal operands for
  // guest rounding, FTZ and exception status. Clamping only affects
  // products far beyond overflow or below half the smallest subnormal.
  int left = exp <= 0 ? 1 : max_exp - 1;
  int right = std::clamp(bias + exp - left, 1, max_exp - 1);
  return mul(sign | (u64(left) << FracBits) | frac, u64(right) << FracBits);
}

u64 Model::z__f32_scalef(u64 a, u64 b) {
  a = f32_daz_bits(a, mxcsr_state.mxcsr);
  b = f32_daz_bits(b, mxcsr_state.mxcsr);
  return scale_fp<8, 23>(a, b, mxcsr_state, [this](u64 x, u64 y) { return z__f32_mul(x, y); });
}

u64 Model::z__f64_scalef(u64 a, u64 b) {
  a = f64_daz_bits(a, mxcsr_state.mxcsr);
  b = f64_daz_bits(b, mxcsr_state.mxcsr);
  return scale_fp<11, 52>(a, b, mxcsr_state, [this](u64 x, u64 y) { return z__f64_mul(x, y); });
}

// VGETEXP returns the unbiased exponent, including for subnormals.
template <int ExpBits, int FracBits, typename Float, typename Bits>
static u64 getexp_fp(u64 a, MXCSRState &state) {
  constexpr int max_exp = (1 << ExpBits) - 1;
  constexpr u64 leading = 1ULL << FracBits, quiet = leading >> 1;
  constexpr u64 inf = max_exp * leading, sign_bit = leading << ExpBits;
  u64 frac = a & (leading - 1);
  int exp = (a >> FracBits) & max_exp;
  if (exp == max_exp) {
    if (!frac) return inf;
    if (!(frac & quiet)) state.pending_flags |= 1;
    return a | quiet;
  }
  if (!exp) {
    if (!frac || (state.mxcsr & 0x40)) return sign_bit | inf;
    state.pending_flags |= 2;
    exp = normalize_subnormal<FracBits>(frac);
  }
  return std::bit_cast<Bits>(Float(exp - max_exp / 2));
}

u64 Model::z__f32_getexp(u64 a) {
  return getexp_fp<8, 23, float, u32>(a, mxcsr_state);
}

u64 Model::z__f64_getexp(u64 a) {
  return getexp_fp<11, 52, double, u64>(a, mxcsr_state);
}

// VRCP14 and VRSQRT14 use guest DAZ and FTZ even when underflow
// exceptions are unmasked. Rounding control and exception masks do
// not otherwise affect these approximations.
u64 Model::z__f32_rcp14(u64 a) {
  return approximate(mxcsr_state, mxcsr_state.mxcsr, [&] {
    return z__f32_div(0x3F800000, a);
  });
}

u64 Model::z__f64_rcp14(u64 a) {
  return approximate(mxcsr_state, mxcsr_state.mxcsr, [&] {
    return z__f64_div(0x3FF0000000000000, a);
  });
}

u64 Model::z__f32_rsqrt14(u64 a) {
  return approximate(mxcsr_state, mxcsr_state.mxcsr, [&] {
    return z__f32_div(0x3F800000, z__f32_sqrt(a));
  });
}

u64 Model::z__f64_rsqrt14(u64 a) {
  return approximate(mxcsr_state, mxcsr_state.mxcsr, [&] {
    return z__f64_div(0x3FF0000000000000, z__f64_sqrt(a));
  });
}

// AVX512ER uses fixed rounding, DAZ and FTZ irrespective of MXCSR.
// Use double precision before rounding to the destination format.
// Approximation bits can differ from a specific hardware polynomial.
// Only the exceptions listed for each operation reach the guest.
template <typename F, typename U>
static u64 er_approx(MXCSRState &state, U input, u32 exceptions, auto operation) {
  F x = std::bit_cast<F>(input);
  fenv_t saved;
  feholdexcept(&saved);
  set_rounding(0);
  _mm_setcsr(0x9FC0);
  asm volatile("" : "+x"(x) : : "memory");
  F result = F(operation(x));
  asm volatile("" : "+x"(result) : : "memory");
  state.pending_flags |= (_mm_getcsr() | fetestexcept(FE_ALL_EXCEPT)) & exceptions;
  fesetenv(&saved);
  return std::bit_cast<U>(result);
}

u64 Model::z__f32_rcp28(u64 a) {
  return er_approx<float>(mxcsr_state, u32(a), 0x05, [](double x) { return 1.0 / x; });
}

u64 Model::z__f64_rcp28(u64 a) {
  return er_approx<double>(mxcsr_state, a, 0x05, [](double x) { return 1.0 / x; });
}

u64 Model::z__f32_rsqrt28(u64 a) {
  return er_approx<float>(mxcsr_state, u32(a), 0x05, [](double x) { return 1.0 / std::sqrt(x); });
}

u64 Model::z__f64_rsqrt28(u64 a) {
  return er_approx<double>(mxcsr_state, a, 0x05, [](double x) { return 1.0 / std::sqrt(x); });
}

u64 Model::z__f32_exp2(u64 a) {
  return er_approx<float>(mxcsr_state, u32(a), 0x09, [](double x) { return std::exp2(x); });
}

u64 Model::z__f64_exp2(u64 a) {
  return er_approx<double>(mxcsr_state, a, 0x09, [](double x) { return std::exp2(x); });
}

// VRNDSCALE: round to 2^-imm8[7:4] (see round_scaled for the imm8 layout)
u64 Model::z__f32_rndscale(u64 a, u64 imm) {
  return round_scaled<8, 23>(a, imm, mxcsr_state);
}

u64 Model::z__f64_rndscale(u64 a, u64 imm) {
  return round_scaled<11, 52>(a, imm, mxcsr_state);
}

// VGETMANT (SDM Vol. 2C). Work on the encoded fields so that quieting
// a NaN leaves its sign and payload intact and no host rounding applies.
template <int ExpBits, int FracBits>
static u64 getmant(u64 a, u64 imm, MXCSRState &state) {
  constexpr int max_exp = (1 << ExpBits) - 1;
  constexpr int bias = max_exp / 2;
  constexpr u64 leading = 1ULL << FracBits;
  constexpr u64 sign = leading << ExpBits;
  constexpr u64 quiet = leading >> 1;

  u64 frac = a & (leading - 1);
  int exp = (a >> FracBits) & max_exp;
  u64 dst_sign = (imm & 4) ? 0 : a & sign;
  if (exp == max_exp && frac) {
    if (!(frac & quiet)) state.pending_flags |= 1;
    return a | quiet;
  }
  // FP16 always normalizes subnormals, even with DAZ set.
  if (exp == 0 && (!frac || (ExpBits != 5 && (state.mxcsr & 0x40))))
    return dst_sign | (bias * leading);
  if ((a & sign) && (imm & 8)) {
    state.pending_flags |= 1;
    return sign | (max_exp * leading) | quiet;
  }
  if (exp == max_exp)
    return dst_sign | (bias * leading);
  if (exp == 0) {
    state.pending_flags |= 2;
    exp = normalize_subnormal<FracBits>(frac);
  }

  // Start in [1,2). Halve the result for odd exponents in mode 1,
  // always in mode 2, and at significands >= 1.5 in mode 3.
  int dst_exp = bias;
  switch (imm & 3) {
  case 1: dst_exp -= (exp - bias) & 1; break;
  case 2: dst_exp--; break;
  case 3: dst_exp -= (frac & quiet) != 0; break;
  }
  return dst_sign | (dst_exp * leading) | frac;
}

u64 Model::z__f32_getmant(u64 a, u64 imm) {
  return getmant<8, 23>(a, imm, mxcsr_state);
}

u64 Model::z__f64_getmant(u64 a, u64 imm) {
  return getmant<11, 52>(a, imm, mxcsr_state);
}

// VREDUCE rounds using the immediate or MXCSR.RC and subtracts under
// the same rounding mode. Only the subtraction can report inexact.
// The reduction of either infinity is +0, without an invalid operation.
template <int ExpBits, int FracBits, typename Subtract>
static u64 reduce_fp(u64 a, u64 imm, MXCSRState &state, zVendor vendor,
                     Subtract sub) {
  constexpr u64 inf = ((1ULL << ExpBits) - 1) << FracBits;
  constexpr u64 sign = 1ULL << (FracBits + ExpBits);
  if ((a & (sign - 1)) == inf) return 0;
  const u64 rounded = round_scaled<ExpBits, FracBits>(a, imm | 8, state);
  if ((a & (sign - 1)) > inf) return rounded; // NaN, already quieted
  const MXCSRState saved = state;
  if (!(imm & 4)) state.mxcsr = (state.mxcsr & ~0x6000) | ((imm & 3) << 13);
  // VREDUCE cannot report underflow. Intel applies FTZ to the
  // subtraction even when UM is clear. AMD follows the usual UM rule.
  // FP16 ignores FTZ on both the input and the result.
  if (ExpBits != 5 && vendor == zVendor_Intel) state.mxcsr |= 0x800;
  state.pending_flags = 0;
  const u64 result = sub(a, rounded);
  const u32 precision = state.pending_flags & 0x20;
  state = saved;
  if (!(imm & 8)) state.pending_flags |= precision;
  return result;
}

u64 Model::z__f32_reduce(u64 a, u64 imm) {
  return reduce_fp<8, 23>(a, imm, mxcsr_state, zvendor,
                          [this](u64 x, u64 y) { return z__f32_sub(x, y); });
}

u64 Model::z__f64_reduce(u64 a, u64 imm) {
  return reduce_fp<11, 52>(a, imm, mxcsr_state, zvendor,
                           [this](u64 x, u64 y) { return z__f64_sub(x, y); });
}

// VFIXUPIMM (SDM Vol. 2C): imm8 selects exception reports independently
// of the response table. Zero and +1 can report both invalid and divide
// by zero. Token order: qNaN, sNaN, zero, +1, -inf, +inf, negative, positive.
static u32 fixupimm_flags(int token, u8 imm) {
  constexpr u8 invalid[] = {0, 0x10, 2, 8, 0x20, 0x80, 0x40, 0};
  constexpr u8 divzero[] = {0, 0, 1, 4, 0, 0, 0, 0};
  return (imm & invalid[token] ? 1 : 0) | (imm & divzero[token] ? 4 : 0);
}

static u32 fixupimm_sp_response(u32 dst, u32 src1, u32 tbl, u8 imm, MXCSRState &state) {
  // Classify src1 into token type (0-7)
  int exp = (src1 >> 23) & 0xFF;
  u32 frac = src1 & 0x7FFFFF;
  bool sign = (src1 >> 31) != 0;
  int j;
  if (exp == 0xFF && frac != 0 && (frac & 0x400000))
    j = 0;  // QNAN
  else if (exp == 0xFF && frac != 0)
    j = 1;  // SNAN
  else if (exp == 0 && frac == 0)
    j = 2;  // ZERO (includes +0 and -0)
  else if (src1 == 0x3F800000)
    j = 3;  // POS_ONE (+1.0)
  else if (src1 == 0xFF800000)
    j = 4;  // NEG_INF
  else if (src1 == 0x7F800000)
    j = 5;  // POS_INF
  else if (sign)
    j = 6;  // NEG_VALUE
  else
    j = 7;  // POS_VALUE
  state.pending_flags |= fixupimm_flags(j, imm);
  int resp = (tbl >> (j * 4)) & 0xF;
  switch (resp) {
  case 0x0: return dst;
  case 0x1: return src1;
  case 0x2: return src1 | 0x7FC00000;  // QNaN(src1)
  case 0x3: return 0xFFC00000;         // QNaN indefinite
  case 0x4: return 0xFF800000;         // -INF
  case 0x5: return 0x7F800000;         // +INF
  case 0x6: return sign ? 0xFF800000 : 0x7F800000;  // sign-dependent INF
  case 0x7: return 0x80000000;         // -0
  case 0x8: return 0x00000000;         // +0
  case 0x9: return 0xBF800000;         // -1.0
  case 0xA: return 0x3F800000;         // +1.0
  case 0xB: return 0x3F000000;         // 0.5
  case 0xC: return 0x42B40000;         // 90.0
  case 0xD: return 0x3FC90FDB;         // pi/2
  case 0xE: return 0x7F7FFFFF;         // MAX_FLOAT
  case 0xF: return 0xFF7FFFFF;         // -MAX_FLOAT
  default: return dst;
  }
}

u64 Model::z__f32_fixupimm(u64 dst, u64 src1, u64 src2, u64 imm) {
  src1 = f32_daz_bits(src1, mxcsr_state.mxcsr);
  return fixupimm_sp_response((u32)dst, (u32)src1, (u32)src2, (u8)imm, mxcsr_state);
}

static u64 fixupimm_dp_response(u64 dst, u64 src1, u64 tbl, u8 imm, MXCSRState &state) {
  int exp = (src1 >> 52) & 0x7FF;
  u64 frac = src1 & 0xFFFFFFFFFFFFFULL;
  bool sign = (src1 >> 63) != 0;
  int j;
  if (exp == 0x7FF && frac != 0 && (frac & 0x8000000000000ULL))
    j = 0;  // QNAN
  else if (exp == 0x7FF && frac != 0)
    j = 1;  // SNAN
  else if (exp == 0 && frac == 0)
    j = 2;  // ZERO
  else if (src1 == 0x3FF0000000000000ULL)
    j = 3;  // POS_ONE
  else if (src1 == 0xFFF0000000000000ULL)
    j = 4;  // NEG_INF
  else if (src1 == 0x7FF0000000000000ULL)
    j = 5;  // POS_INF
  else if (sign)
    j = 6;  // NEG_VALUE
  else
    j = 7;  // POS_VALUE
  state.pending_flags |= fixupimm_flags(j, imm);
  int resp = (tbl >> (j * 4)) & 0xF;
  switch (resp) {
  case 0x0: return dst;
  case 0x1: return src1;
  case 0x2: return src1 | 0x7FF8000000000000ULL;  // QNaN(src1)
  case 0x3: return 0xFFF8000000000000ULL;          // QNaN indefinite
  case 0x4: return 0xFFF0000000000000ULL;          // -INF
  case 0x5: return 0x7FF0000000000000ULL;          // +INF
  case 0x6: return sign ? 0xFFF0000000000000ULL : 0x7FF0000000000000ULL;
  case 0x7: return 0x8000000000000000ULL;          // -0
  case 0x8: return 0x0000000000000000ULL;          // +0
  case 0x9: return 0xBFF0000000000000ULL;          // -1.0
  case 0xA: return 0x3FF0000000000000ULL;          // +1.0
  case 0xB: return 0x3FE0000000000000ULL;          // 0.5
  case 0xC: return 0x4056800000000000ULL;          // 90.0
  case 0xD: return 0x3FF921FB54442D18ULL;          // pi/2
  case 0xE: return 0x7FEFFFFFFFFFFFFFULL;          // MAX_DOUBLE
  case 0xF: return 0xFFEFFFFFFFFFFFFFULL;          // -MAX_DOUBLE
  default: return dst;
  }
}

u64 Model::z__f64_fixupimm(u64 dst, u64 src1, u64 src2, u64 imm) {
  src1 = f64_daz_bits(src1, mxcsr_state.mxcsr);
  return fixupimm_dp_response(dst, src1, src2, (u8)imm, mxcsr_state);
}

// =========================================================================
// IEEE 754 half-precision (f16) operations — AVX-512 FP16
// =========================================================================

// Round sig * 2^-shift to an integral magnitude. A conversion to a
// smaller format rounds exactly once, even for 64-bit integer operands.
static u64 f16_round(u64 sig, int shift, bool negative, int rc, bool &inexact) {
  if (shift <= 0) return sig << -shift;
  u64 q = shift < 64 ? sig >> shift : 0;
  u64 rem = shift < 64 ? sig & ((1ULL << shift) - 1) : sig;
  if (!rem) return q;
  inexact = true;
  if (rc == 0 && shift <= 64) {
    u64 half = 1ULL << (shift - 1);
    return q + (rem > half || (rem == half && (q & 1)));
  }
  return q + (negative ? rc == 1 : rc == 2);
}

// Convert a finite value sign * sig * 2^exp to binary16. The FP16
// destination keeps gradual underflow regardless of MXCSR.FTZ.
static u16 f16_pack(MXCSRState &env, bool negative, u64 sig, int exp,
                    bool from_integer = false) {
  u16 sign = negative ? 0x8000 : 0;
  if (!sig) return sign;
  int rc = (env.mxcsr >> 13) & 3;
  int msb = std::bit_width(sig) - 1;
  int biased = exp + msb + 15;
  int shift = msb - 10 + std::max(1 - biased, 0);
  bool inexact = false;
  u64 rounded = f16_round(sig, shift, negative, rc, inexact);
  // Carry out of the 11-bit significand increments the exponent.
  int magnitude = (std::max(biased, 1) - 1) * 1024 + rounded;
  if (magnitude >= 0x7C00) {
    env.pending_flags |= 0x08;
    // Integer conversions always set PE on overflow, even when OM is
    // clear and the significand fits exactly (SDM Vol.2, VCVTSI2SH).
    if (from_integer || inexact || (env.mxcsr & 0x400)) env.pending_flags |= 0x20;
    bool to_inf = rc == 0 || (negative ? rc == 1 : rc == 2);
    return sign | (to_inf ? 0x7C00 : 0x7BFF);
  }
  if (biased <= 0 && (inexact || !(env.mxcsr & 0x800))) {
    // Rounding to eleven bits determines whether a carry makes the
    // result normal. PE still reflects the final binary16 rounding,
    // including bits lost to gradual underflow, even with UM clear.
    bool unused = false;
    u64 normal = f16_round(sig, msb - 10, negative, rc, unused);
    if (biased < 0 || normal < 2048) env.pending_flags |= 0x10;
  }
  if (inexact) env.pending_flags |= 0x20;
  return sign | magnitude;
}

template <typename T>
static u16 integer_to_f16(MXCSRState &env, T value) {
  bool negative = value < 0;
  u64 magnitude = negative ? -u64(value) : u64(value);
  return f16_pack(env, negative, magnitude, 0, true);
}

// Only invalid and precision apply when converting to integers. Range
// checking follows rounding, so a negative fraction that rounds to zero
// is representable in an unsigned destination. Invalid takes priority.
template <typename T>
static u64 f16_to_integer(MXCSRState &env, u16 bits, bool trunc) {
  using U = std::make_unsigned_t<T>;
  bool negative = bits & 0x8000;
  int exponent = bits >> 10 & 31;
  int sig = (bits & 1023) | (exponent ? 1024 : 0);
  int rc = trunc ? 3 : (env.mxcsr >> 13) & 3;
  bool inexact = false;
  i64 magnitude = f16_round(sig, 25 - std::max(1, exponent), negative, rc, inexact);
  i64 value = negative ? -magnitude : magnitude;
  if (exponent == 31 || !std::in_range<T>(value)) {
    env.pending_flags |= 0x01;
    return std::is_signed_v<T> ? U(std::numeric_limits<T>::min()) : std::numeric_limits<U>::max();
  }
  if (inexact) env.pending_flags |= 0x20;
  return U(value);
}

u64 Model::z__int16_to_f16(u64 a) { return integer_to_f16(mxcsr_state, int16_t(a)); }
u64 Model::z__f16_to_int16(u64 a) {
  return f16_to_integer<int16_t>(mxcsr_state, a, false);
}
u64 Model::z__f16_to_int16_trunc(u64 a) {
  return f16_to_integer<int16_t>(mxcsr_state, a, true);
}

u64 Model::z__int32_to_f16(u64 a) { return integer_to_f16(mxcsr_state, int32_t(a)); }
u64 Model::z__f16_to_int32(u64 a) {
  return f16_to_integer<int32_t>(mxcsr_state, a, false);
}
u64 Model::z__f16_to_int32_trunc(u64 a) {
  return f16_to_integer<int32_t>(mxcsr_state, a, true);
}

u64 Model::z__int64_to_f16(u64 a) { return integer_to_f16(mxcsr_state, int64_t(a)); }
u64 Model::z__f16_to_int64(u64 a) {
  return f16_to_integer<int64_t>(mxcsr_state, a, false);
}
u64 Model::z__f16_to_int64_trunc(u64 a) {
  return f16_to_integer<int64_t>(mxcsr_state, a, true);
}

u64 Model::z__uint16_to_f16(u64 a) { return integer_to_f16(mxcsr_state, uint16_t(a)); }
u64 Model::z__f16_to_uint16(u64 a) {
  return f16_to_integer<uint16_t>(mxcsr_state, a, false);
}
u64 Model::z__f16_to_uint16_trunc(u64 a) {
  return f16_to_integer<uint16_t>(mxcsr_state, a, true);
}

u64 Model::z__uint32_to_f16(u64 a) { return integer_to_f16(mxcsr_state, uint32_t(a)); }
u64 Model::z__f16_to_uint32(u64 a) {
  return f16_to_integer<uint32_t>(mxcsr_state, a, false);
}
u64 Model::z__f16_to_uint32_trunc(u64 a) {
  return f16_to_integer<uint32_t>(mxcsr_state, a, true);
}

u64 Model::z__uint64_to_f16(u64 a) { return integer_to_f16(mxcsr_state, uint64_t(a)); }
u64 Model::z__f16_to_uint64(u64 a) {
  return f16_to_integer<uint64_t>(mxcsr_state, a, false);
}
u64 Model::z__f16_to_uint64_trunc(u64 a) {
  return f16_to_integer<uint64_t>(mxcsr_state, a, true);
}

// Convert directly from the input bit pattern, without rounding via
// binary32. DAZ applies to single/double sources, but never to FP16.
template <int E, int F>
static u16 narrow_to_f16(MXCSRState &env, u64 bits) {
  constexpr int exp_mask = (1 << E) - 1;
  constexpr u64 leading = 1ULL << F;
  bool negative = bits >> (E + F) & 1;
  int exponent = bits >> F & exp_mask;
  u64 sig = bits & (leading - 1);
  if (exponent == exp_mask) {
    if (sig && !(sig & (leading >> 1))) env.pending_flags |= 1;
    return (negative ? 0xFC00 : 0x7C00) | (sig ? 0x200 : 0) | (sig >> (F - 10));
  }
  if (exponent) {
    sig |= leading;
  } else if (sig) {
    if (env.mxcsr & 0x40) return negative ? 0x8000 : 0;
    env.pending_flags |= 0x02;
  }
  return f16_pack(env, negative, sig, std::max(exponent, 1) - (exp_mask >> 1) - F);
}

template <int E, int F>
static u64 widen_f16(MXCSRState &env, u16 bits) {
  u64 sign = u64(bits >> 15) << (E + F);
  int exponent = bits >> 10 & 31;
  u64 frac = bits & 1023;
  if (exponent == 31) {
    if (frac && !(frac & 0x200)) env.pending_flags |= 1;
    exponent = (1 << E) - 1;
    if (frac) frac |= 0x200;
  } else {
    if (!exponent) {
      if (!frac) return sign;
      env.pending_flags |= 0x02;
      int shift = 11 - std::bit_width(frac);
      exponent = 1 - shift;
      frac = (frac << shift) & 1023;
    }
    exponent += (1 << (E - 1)) - 16;
  }
  return sign | (u64(exponent) << F) | (frac << (F - 10));
}

u64 Model::z__f16_to_f32(u64 a) { return widen_f16<8, 23>(mxcsr_state, a); }
u64 Model::z__f16_to_f64(u64 a) { return widen_f16<11, 52>(mxcsr_state, a); }
u64 Model::z__f32_to_f16(u64 a) { return narrow_to_f16<8, 23>(mxcsr_state, a); }
u64 Model::z__f64_to_f16(u64 a) { return narrow_to_f16<11, 52>(mxcsr_state, a); }

// FP16 operands and results are independent of MXCSR.DAZ and FTZ.
// A finite operand is (-1)^negative * sig * 2^exp. Keeping this exact
// avoids the double rounding of a half result via binary32.
struct Half {
  u16 bits;
  explicit Half(u64 x) : bits(x) {}
  bool negative() const { return bits >> 15; }
  u16 abs() const { return bits & 0x7FFF; }
  bool zero() const { return abs() == 0; }
  bool denormal() const { return abs() > 0 && abs() < 0x400; }
  bool inf() const { return abs() == 0x7C00; }
  bool nan() const { return abs() > 0x7C00; }
  bool snan() const { return nan() && !(bits & 0x200); }
  u64 sig() const { return (bits & 1023) | (abs() >= 1024 ? 1024 : 0); }
  int exp() const { return std::max(1, abs() >> 10) - 25; }
};

static u16 f16_invalid(MXCSRState &env) {
  env.pending_flags |= 1;
  return 0xFE00;
}

// Quiet the first NaN, but detect signaling NaNs in any position.
static u16 f16_nan(MXCSRState &env, Half a, Half b = Half(0), Half c = Half(0)) {
  if (a.snan() || b.snan() || c.snan()) env.pending_flags |= 1;
  return (a.nan() ? a : b.nan() ? b : c).bits | 0x200;
}

static u16 f16_fma(MXCSRState &env, FmaOp op, Half a, Half b, Half c) {
  if (a.nan() || b.nan() || c.nan()) return f16_nan(env, a, b, c);
  bool negative = a.negative() != b.negative();
  negative ^= op == FmaOp::NegAdd || op == FmaOp::NegSub;
  bool sub = c.negative() ^ (op == FmaOp::Sub || op == FmaOp::NegSub);
  if ((a.inf() && b.zero()) || (b.inf() && a.zero()) ||
      ((a.inf() || b.inf()) && c.inf() && negative != sub))
    return f16_invalid(env);
  if (a.denormal() || b.denormal() || c.denormal()) env.pending_flags |= 2;
  if (a.inf() || b.inf()) return negative ? 0xFC00 : 0x7C00;
  if (c.inf()) return sub ? 0xFC00 : 0x7C00;

  // Product and addend together fit 64 bits. At the widest separation
  // c is at most 2047 * 2^5 and the product has 22 bits at exponent -48.
  int prod_exp = a.exp() + b.exp();
  int exp = std::min(prod_exp, c.exp());
  u64 product = (a.sig() * b.sig()) << (prod_exp - exp);
  u64 addend = c.sig() << (c.exp() - exp);
  if (negative == sub) return f16_pack(env, negative, product + addend, exp);
  if (product == addend) return (env.mxcsr & 0x6000) == 0x2000 ? 0x8000 : 0;
  if (product > addend) return f16_pack(env, negative, product - addend, exp);
  return f16_pack(env, sub, addend - product, exp);
}

u64 Model::z__f16_fmadd(u64 a, u64 b, u64 c) {
  return f16_fma(mxcsr_state, FmaOp::Add, Half(a), Half(b), Half(c));
}

u64 Model::z__f16_fmsub(u64 a, u64 b, u64 c) {
  return f16_fma(mxcsr_state, FmaOp::Sub, Half(a), Half(b), Half(c));
}

u64 Model::z__f16_fnmadd(u64 a, u64 b, u64 c) {
  return f16_fma(mxcsr_state, FmaOp::NegAdd, Half(a), Half(b), Half(c));
}

u64 Model::z__f16_fnmsub(u64 a, u64 b, u64 c) {
  return f16_fma(mxcsr_state, FmaOp::NegSub, Half(a), Half(b), Half(c));
}

u64 Model::z__f16_add(u64 a, u64 b) {
  return z__f16_fmadd(a, 0x3C00, b);
}

u64 Model::z__f16_sub(u64 a, u64 b) {
  return z__f16_fmsub(a, 0x3C00, b);
}

u64 Model::z__f16_mul(u64 a, u64 b) {
  // A zero addend with the product's sign preserves signed zero.
  return z__f16_fmadd(a, b, (a ^ b) & 0x8000);
}

u64 Model::z__f16_div(u64 x, u64 y) {
  Half a(x), b(y);
  if (a.nan() || b.nan()) return f16_nan(mxcsr_state, a, b);
  if ((a.zero() && b.zero()) || (a.inf() && b.inf())) return f16_invalid(mxcsr_state);
  u16 sign = (x ^ y) & 0x8000;
  if (b.zero()) {
    if (!a.inf()) mxcsr_state.pending_flags |= 4;
    return sign | 0x7C00;
  }
  if (a.denormal() || b.denormal()) mxcsr_state.pending_flags |= 2;
  if (a.inf()) return sign | 0x7C00;
  if (b.inf() || a.zero()) return sign;
  // Keep at least 21 quotient bits. Fold any further nonzero bits into
  // the low bit so that even an exact halfway case rounds correctly.
  u64 num = a.sig() << 32;
  u64 q = num / b.sig() | (num % b.sig() != 0);
  return f16_pack(mxcsr_state, sign != 0, q, a.exp() - b.exp() - 32);
}

u64 Model::z__f16_sqrt(u64 x) {
  Half a(x);
  if (a.nan()) return f16_nan(mxcsr_state, a);
  if (a.zero()) return a.bits;
  if (a.negative()) return f16_invalid(mxcsr_state);
  if (a.inf()) return a.bits;
  if (a.denormal()) mxcsr_state.pending_flags |= 2;
  // Use an even exponent and a 44-bit radicand. The exact integer
  // square root and a remainder bit suffice for all rounding modes.
  int shift = 32 + (a.exp() & 1);
  u64 n = a.sig() << shift;
  u64 root = 0;
  for (u64 bit = 1ULL << 21; bit; bit >>= 1) {
    u64 next = root | bit;
    if (next * next <= n) root = next;
  }
  root |= root * root != n;
  return f16_pack(mxcsr_state, false, root, (a.exp() - shift) / 2);
}

static u16 f16_minmax(MXCSRState &env, Half a, Half b, bool maximum) {
  if (a.nan() || b.nan()) {
    env.pending_flags |= 1;
    return b.bits;  // Preserve even a signaling NaN in operand two.
  }
  if (a.denormal() || b.denormal()) env.pending_flags |= 2;
  int x = a.negative() ? -a.abs() : a.abs();
  int y = b.negative() ? -b.abs() : b.abs();
  return (maximum ? x > y : x < y) ? a.bits : b.bits;
}

u64 Model::z__f16_min(u64 a, u64 b) {
  return f16_minmax(mxcsr_state, Half(a), Half(b), false);
}

u64 Model::z__f16_max(u64 a, u64 b) {
  return f16_minmax(mxcsr_state, Half(a), Half(b), true);
}

u64 Model::z__f16_scalef(u64 x, u64 y) {
  Half a(x), b(y);
  if (b.inf() && a.nan() && !a.snan()) return b.negative() ? 0 : 0x7C00;
  if (a.nan() || b.nan()) return f16_nan(mxcsr_state, a, b);
  if (b.inf() && (b.negative() ? a.inf() : a.zero())) return f16_invalid(mxcsr_state);
  // VSCALEFPH/SH check only the first operand for a denormal exception.
  // The exponent still participates in floor, even if subnormal.
  if (a.denormal()) mxcsr_state.pending_flags |= 2;
  if (b.inf()) return (x & 0x8000) | (b.negative() ? 0 : 0x7C00);
  if (a.zero() || a.inf()) return a.bits;
  bool inexact = false;
  int scale = f16_round(b.sig(), -b.exp(), b.negative(), 1, inexact);  // floor
  if (b.negative()) scale = -scale;
  return f16_pack(mxcsr_state, a.negative(), a.sig(), a.exp() + scale);
}

u64 Model::z__f16_getexp(u64 x) {
  Half a(x);
  if (a.nan()) return f16_nan(mxcsr_state, a);
  if (a.zero()) return 0xFC00;
  if (a.inf()) return 0x7C00;
  if (a.denormal()) mxcsr_state.pending_flags |= 2;
  return integer_to_f16(mxcsr_state, a.exp() + int(std::bit_width(a.sig())) - 1);
}

u64 Model::z__f16_rcp(u64 a) {
  return approximate(mxcsr_state, 0, [&] {
    return z__f16_div(0x3C00, a);
  });
}

u64 Model::z__f16_rsqrt(u64 a) {
  // Keep the intermediate square root at full single precision.
  return approximate(mxcsr_state, 0, [&] {
    const u64 root = z__f32_sqrt(z__f16_to_f32(a));
    return z__f32_to_f16(z__f32_div(0x3F800000, root));
  });
}

u64 Model::z__f16_rndscale(u64 a, u64 imm) {
  u16 result = round_scaled<5, 10>(a, imm, mxcsr_state);
  // Scale 15 can round to 2^-15, a subnormal in binary16. Suppression
  // of PE by imm8[3] does not suppress UE. With UM clear even an exact
  // subnormal result signals underflow.
  if (Half(result).denormal() && (result != a || !(mxcsr_state.mxcsr & 0x800)))
    mxcsr_state.pending_flags |= 0x10;
  return result;
}

u64 Model::z__f16_getmant(u64 a, u64 imm) {
  return getmant<5, 10>(a, imm, mxcsr_state);
}

u64 Model::z__f16_reduce(u64 a, u64 imm) {
  return reduce_fp<5, 10>(a, imm, mxcsr_state, zvendor,
                          [this](u64 x, u64 y) { return z__f16_sub(x, y); });
}

} // namespace x86
