// x86-64 — External Function Declarations
//
// All functions provided by the execution environment (C/C++ harness).

// =========================================================================
// Memory primitives
// =========================================================================

// Physical memory reads and writes are events of Sail's concurrency
// interface; see mem_interface.sail, which also declares the __read_mem,
// __write_mem and __mem_barrier primitives the C/C++ emulators implement.

// Software TLB (purely an optimization; removing does not affect correctness).
// The key names the access the cached translation was checked for (see
// tlb_key in paging.sail); a lookup hits only for an already-checked key.
val __tlb_lookup : (qword, bits(4)) -> option(qword)
val __tlb_insert : (qword, qword, bits(4)) -> unit
val __tlb_flush : unit -> unit

// =========================================================================
// System
// =========================================================================

val __rdtsc : unit -> qword
val __rdrand64 : unit -> (qword, bit)
val __rdseed64 : unit -> (qword, bit)

// The MSRs the model has no register for (see msr_read in regs.sail)
val __rdmsr : dword -> qword
val __wrmsr : (dword, qword) -> unit

// SDM Vol.3A 13.8.6.1: CR8 aliases the enabled local APIC's TPR[7:4].
val __read_cr8 : unit -> bits(4)
val __write_cr8 : bits(4) -> unit

val __syscall : (qword, qword) -> unit

val __software_interrupt : byte -> unit

// Check for and acknowledge a pending external interrupt.
// Returns the vector number, or -1 if no interrupt pending.
val __check_pending_irq : unit -> int

// Check if an SMI is pending (set by emulator on port 0xB2 write).
val __check_pending_smi : unit -> bool

val __wait : unit -> unit

// =========================================================================
// I/O ports
// =========================================================================

val __port_in8  : word -> byte
val __port_in16 : word -> word
val __port_in32 : word -> dword

val __port_out8  : (word, byte)  -> unit
val __port_out16 : (word, word) -> unit
val __port_out32 : (word, dword) -> unit

// The externs above are the environment: devices, other agents, the
// operating system of the user-mode emulator.  The C and C++ emulators
// implement them.  For any other target (Lean, Isla, ...) the model gives
// them bodies that assume nothing the hardware does not promise: an input
// is an undefined value, which a proof must consider in full, and an
// output is lost.  A proof about such a target is therefore one for every
// environment.  The user-mode environment calls, __syscall and
// __software_interrupt, are no-ops here: a proof about a user-mode
// program has to model what the operating system does at them itself.
$iftarget c cpp
$define X86_EMULATOR_HOST
$endif

$ifndef X86_EMULATOR_HOST
function __tlb_lookup(_, _) = None()
function __tlb_insert(_, _, _) = ()
function __tlb_flush() = ()
function __rdtsc() = undefined
function __rdrand64() = (undefined, undefined)
function __rdseed64() = (undefined, undefined)
function __rdmsr(_) = undefined
function __wrmsr(_, _) = ()
function __read_cr8() = undefined
function __write_cr8(_) = ()
function __syscall(_, _) = ()
function __software_interrupt(_) = ()
// No interrupt, or any vector the interrupt controllers can deliver.
function __check_pending_irq() = {
  let pending : bool = undefined;
  let vec : byte = undefined;
  if pending then unsigned(vec) else -1
}
function __check_pending_smi() = undefined
function __wait() = ()
function __port_in8(_) = undefined
function __port_in16(_) = undefined
function __port_in32(_) = undefined
function __port_out8(_, _) = ()
function __port_out16(_, _) = ()
function __port_out32(_, _) = ()
$endif

// =========================================================================
// FP enums
// =========================================================================

enum FPCompareResult = { FP_GT, FP_LT, FP_EQ, FP_UNORDERED }

// =========================================================================
// MXCSR and the SSE/AVX floating-point externs
// =========================================================================
//
// The SSE/AVX FP externs (__fpe_*) are pure functions: each takes the MXCSR
// it computes under (RC, FTZ, DAZ, and the masks for the reported flags)
// and returns its result with the exceptions it raises (MXCSR bits 5:0
// layout, as if all were masked).  The model's wrappers (__f32_add, ...)
// pass the MXCSR register and accumulate the exceptions in
// simd_fp_pending, which simd_fp_exceptions.sail takes per lane and
// instruction.  Nothing is hidden from a backend that sees the externs as
// opaque functions of their arguments (Lean).

register MXCSR : dword = 0x00001F80
register simd_fp_pending : bits(6)

struct fpr16 = { r : word, f : bits(6) }
struct fpr32 = { r : dword, f : bits(6) }
struct fpr64 = { r : qword, f : bits(6) }
struct fprcmp = { r : FPCompareResult, f : bits(6) }

val fpr16_take : fpr16 -> word
function fpr16_take(x) = { simd_fp_pending = simd_fp_pending | x.f; x.r }
val fpr32_take : fpr32 -> dword
function fpr32_take(x) = { simd_fp_pending = simd_fp_pending | x.f; x.r }
val fpr64_take : fpr64 -> qword
function fpr64_take(x) = { simd_fp_pending = simd_fp_pending | x.f; x.r }
val fprcmp_take : fprcmp -> FPCompareResult
function fprcmp_take(x) = { simd_fp_pending = simd_fp_pending | x.f; x.r }

// Returns and clears the exceptions raised since the last call.
val __simd_fp_take_flags : unit -> bits(6)
function __simd_fp_take_flags() = {
  let f = simd_fp_pending;
  simd_fp_pending = zeros();
  f
}

// Return and clear the exception flags accumulated by the f32/f64
// arithmetic externs since the previous call. The instruction decides
// which evaluations contribute to the architectural MXCSR.
val __take_fp_flags : unit -> bits(6)
function __take_fp_flags() = __simd_fp_take_flags()

// Accumulate selected lanes before applying instruction-wide SAE.
val __put_fp_flags : bits(6) -> unit
function __put_fp_flags(f) = { simd_fp_pending = simd_fp_pending | f }

val __ldmxcsr : dword -> unit
function __ldmxcsr(x) = { MXCSR = x }

val __stmxcsr : unit -> dword
function __stmxcsr() = MXCSR

// The approximations (RCP*, RSQRT*, VRCP14*, VRSQRT14*, VRCP28*,
// VRSQRT28*, VEXP2*, VRCPPH, VRSQRTPH) are specified only by a bound on
// their relative error, and Intel's and AMD's tables give different
// results.  Only the results the manuals fix exactly are kept: for a NaN,
// infinite or zero source, and for a negative one of a reciprocal square
// root; any other result is unspecified.  The C emulator computes the
// value the extern returns.
val fp_approx : forall 'n, 'n in {16, 32, 64}. (bits('n), bits('n), bool) -> bits('n)
function fp_approx(x, r, rsqrt) = {
  let (exp_max, mag_zero) : (bool, bool) = match 'n {
    16 => (x[14..10] == 0b11111, x[14..0] == zeros()),
    32 => (x[30..23] == 0xFF, x[30..0] == zeros()),
    64 => (x[62..52] == 0b11111111111, x[62..0] == zeros()),
  };
  let fixed = exp_max | mag_zero | (rsqrt & x['n - 1] == bitone);
  let approximate : bool = undefined;
  if fixed | ~(approximate) then r else undefined
}

// =========================================================================
// Single precision (f32)
// =========================================================================

val __fpe_f32_add : (dword, dword, dword) -> fpr32
val __f32_add  : (dword, dword) -> dword
function __f32_add(x0, x1) = fpr32_take(__fpe_f32_add(MXCSR, x0, x1))
val __fpe_f32_sub : (dword, dword, dword) -> fpr32
val __f32_sub  : (dword, dword) -> dword
function __f32_sub(x0, x1) = fpr32_take(__fpe_f32_sub(MXCSR, x0, x1))
val __fpe_f32_mul : (dword, dword, dword) -> fpr32
val __f32_mul  : (dword, dword) -> dword
function __f32_mul(x0, x1) = fpr32_take(__fpe_f32_mul(MXCSR, x0, x1))
val __fpe_f32_div : (dword, dword, dword) -> fpr32
val __f32_div  : (dword, dword) -> dword
function __f32_div(x0, x1) = fpr32_take(__fpe_f32_div(MXCSR, x0, x1))
val __fpe_f32_sqrt : (dword, dword) -> fpr32
val __f32_sqrt : dword -> dword
function __f32_sqrt(x0) = fpr32_take(__fpe_f32_sqrt(MXCSR, x0))
val __fpe_f32_min : (dword, dword, dword) -> fpr32
val __f32_min  : (dword, dword) -> dword
function __f32_min(x0, x1) = fpr32_take(__fpe_f32_min(MXCSR, x0, x1))
val __fpe_f32_max : (dword, dword, dword) -> fpr32
val __f32_max  : (dword, dword) -> dword
function __f32_max(x0, x1) = fpr32_take(__fpe_f32_max(MXCSR, x0, x1))
val __fpe_f32_rsqrt : (dword, dword) -> fpr32
val __f32_rsqrt : dword -> dword
function __f32_rsqrt(x0) = fp_approx(x0, fpr32_take(__fpe_f32_rsqrt(MXCSR, x0)), true)
val __fpe_f32_rcp : (dword, dword) -> fpr32
val __f32_rcp : dword -> dword
function __f32_rcp(x0) = fp_approx(x0, fpr32_take(__fpe_f32_rcp(MXCSR, x0)), false)

// =========================================================================
// Double precision (forced64)
// =========================================================================

val __fpe_f64_add : (dword, qword, qword) -> fpr64
val __f64_add  : (qword, qword) -> qword
function __f64_add(x0, x1) = fpr64_take(__fpe_f64_add(MXCSR, x0, x1))
val __fpe_f64_sub : (dword, qword, qword) -> fpr64
val __f64_sub  : (qword, qword) -> qword
function __f64_sub(x0, x1) = fpr64_take(__fpe_f64_sub(MXCSR, x0, x1))
val __fpe_f64_mul : (dword, qword, qword) -> fpr64
val __f64_mul  : (qword, qword) -> qword
function __f64_mul(x0, x1) = fpr64_take(__fpe_f64_mul(MXCSR, x0, x1))
val __fpe_f64_div : (dword, qword, qword) -> fpr64
val __f64_div  : (qword, qword) -> qword
function __f64_div(x0, x1) = fpr64_take(__fpe_f64_div(MXCSR, x0, x1))
val __fpe_f64_sqrt : (dword, qword) -> fpr64
val __f64_sqrt : qword -> qword
function __f64_sqrt(x0) = fpr64_take(__fpe_f64_sqrt(MXCSR, x0))
val __fpe_f64_min : (dword, qword, qword) -> fpr64
val __f64_min  : (qword, qword) -> qword
function __f64_min(x0, x1) = fpr64_take(__fpe_f64_min(MXCSR, x0, x1))
val __fpe_f64_max : (dword, qword, qword) -> fpr64
val __f64_max  : (qword, qword) -> qword
function __f64_max(x0, x1) = fpr64_take(__fpe_f64_max(MXCSR, x0, x1))

// =========================================================================
// FP comparison
// =========================================================================

// The comparisons report no exceptions: the instructions derive IE and DE
// from the operands themselves (simd_compare), per lane and {sae}.
val __fpe_f32_compare : (dword, dword, dword) -> fprcmp
val __f32_compare : (dword, dword) -> FPCompareResult
function __f32_compare(x0, x1) = __fpe_f32_compare(MXCSR, x0, x1).r
val __fpe_f64_compare : (dword, qword, qword) -> fprcmp
val __f64_compare : (qword, qword) -> FPCompareResult
function __f64_compare(x0, x1) = __fpe_f64_compare(MXCSR, x0, x1).r
val __fpe_f16_compare : (dword, word, word) -> fprcmp
val __f16_compare : (word, word) -> FPCompareResult
function __f16_compare(x0, x1) = __fpe_f16_compare(MXCSR, x0, x1).r

// =========================================================================
// FP conversions: int <-> float
// =========================================================================

val __fpe_int32_to_f64 : (dword, dword) -> fpr64
val __int32_to_f64 : dword -> qword
function __int32_to_f64(x0) = fpr64_take(__fpe_int32_to_f64(MXCSR, x0))
val __fpe_int64_to_f64 : (dword, qword) -> fpr64
val __int64_to_f64 : qword -> qword
function __int64_to_f64(x0) = fpr64_take(__fpe_int64_to_f64(MXCSR, x0))
val __fpe_int32_to_f32 : (dword, dword) -> fpr32
val __int32_to_f32 : dword -> dword
function __int32_to_f32(x0) = fpr32_take(__fpe_int32_to_f32(MXCSR, x0))
val __fpe_int64_to_f32 : (dword, qword) -> fpr32
val __int64_to_f32 : qword -> dword
function __int64_to_f32(x0) = fpr32_take(__fpe_int64_to_f32(MXCSR, x0))
val __fpe_f64_to_int32 : (dword, qword) -> fpr32
val __f64_to_int32 : qword -> dword
function __f64_to_int32(x0) = fpr32_take(__fpe_f64_to_int32(MXCSR, x0))
val __fpe_f64_to_int64 : (dword, qword) -> fpr64
val __f64_to_int64 : qword -> qword
function __f64_to_int64(x0) = fpr64_take(__fpe_f64_to_int64(MXCSR, x0))
val __fpe_f32_to_int32 : (dword, dword) -> fpr32
val __f32_to_int32 : dword -> dword
function __f32_to_int32(x0) = fpr32_take(__fpe_f32_to_int32(MXCSR, x0))
val __fpe_f32_to_int64 : (dword, dword) -> fpr64
val __f32_to_int64 : dword -> qword
function __f32_to_int64(x0) = fpr64_take(__fpe_f32_to_int64(MXCSR, x0))
val __fpe_f64_to_int32_trunc : (dword, qword) -> fpr32
val __f64_to_int32_trunc : qword -> dword
function __f64_to_int32_trunc(x0) = fpr32_take(__fpe_f64_to_int32_trunc(MXCSR, x0))
val __fpe_f64_to_int64_trunc : (dword, qword) -> fpr64
val __f64_to_int64_trunc : qword -> qword
function __f64_to_int64_trunc(x0) = fpr64_take(__fpe_f64_to_int64_trunc(MXCSR, x0))
val __fpe_f32_to_int32_trunc : (dword, dword) -> fpr32
val __f32_to_int32_trunc : dword -> dword
function __f32_to_int32_trunc(x0) = fpr32_take(__fpe_f32_to_int32_trunc(MXCSR, x0))
val __fpe_f32_to_int64_trunc : (dword, dword) -> fpr64
val __f32_to_int64_trunc : dword -> qword
function __f32_to_int64_trunc(x0) = fpr64_take(__fpe_f32_to_int64_trunc(MXCSR, x0))

// =========================================================================
// FP conversions: unsigned int <-> float
// =========================================================================

val __fpe_uint32_to_f32 : (dword, dword) -> fpr32
val __uint32_to_f32 : dword -> dword
function __uint32_to_f32(x0) = fpr32_take(__fpe_uint32_to_f32(MXCSR, x0))
val __fpe_uint64_to_f32 : (dword, qword) -> fpr32
val __uint64_to_f32 : qword -> dword
function __uint64_to_f32(x0) = fpr32_take(__fpe_uint64_to_f32(MXCSR, x0))
val __fpe_uint32_to_f64 : (dword, dword) -> fpr64
val __uint32_to_f64 : dword -> qword
function __uint32_to_f64(x0) = fpr64_take(__fpe_uint32_to_f64(MXCSR, x0))
val __fpe_uint64_to_f64 : (dword, qword) -> fpr64
val __uint64_to_f64 : qword -> qword
function __uint64_to_f64(x0) = fpr64_take(__fpe_uint64_to_f64(MXCSR, x0))
val __fpe_f32_to_uint32 : (dword, dword) -> fpr32
val __f32_to_uint32 : dword -> dword
function __f32_to_uint32(x0) = fpr32_take(__fpe_f32_to_uint32(MXCSR, x0))
val __fpe_f32_to_uint64 : (dword, dword) -> fpr64
val __f32_to_uint64 : dword -> qword
function __f32_to_uint64(x0) = fpr64_take(__fpe_f32_to_uint64(MXCSR, x0))
val __fpe_f64_to_uint32 : (dword, qword) -> fpr32
val __f64_to_uint32 : qword -> dword
function __f64_to_uint32(x0) = fpr32_take(__fpe_f64_to_uint32(MXCSR, x0))
val __fpe_f64_to_uint64 : (dword, qword) -> fpr64
val __f64_to_uint64 : qword -> qword
function __f64_to_uint64(x0) = fpr64_take(__fpe_f64_to_uint64(MXCSR, x0))
val __fpe_f32_to_uint32_trunc : (dword, dword) -> fpr32
val __f32_to_uint32_trunc : dword -> dword
function __f32_to_uint32_trunc(x0) = fpr32_take(__fpe_f32_to_uint32_trunc(MXCSR, x0))
val __fpe_f32_to_uint64_trunc : (dword, dword) -> fpr64
val __f32_to_uint64_trunc : dword -> qword
function __f32_to_uint64_trunc(x0) = fpr64_take(__fpe_f32_to_uint64_trunc(MXCSR, x0))
val __fpe_f64_to_uint32_trunc : (dword, qword) -> fpr32
val __f64_to_uint32_trunc : qword -> dword
function __f64_to_uint32_trunc(x0) = fpr32_take(__fpe_f64_to_uint32_trunc(MXCSR, x0))
val __fpe_f64_to_uint64_trunc : (dword, qword) -> fpr64
val __f64_to_uint64_trunc : qword -> qword
function __f64_to_uint64_trunc(x0) = fpr64_take(__fpe_f64_to_uint64_trunc(MXCSR, x0))

// =========================================================================
// FP conversions: float <-> float
// =========================================================================

val __fpe_f64_to_f32 : (dword, qword) -> fpr32
val __f64_to_f32 : qword -> dword
function __f64_to_f32(x0) = fpr32_take(__fpe_f64_to_f32(MXCSR, x0))
val __fpe_f32_to_f64 : (dword, dword) -> fpr64
val __f32_to_f64 : dword -> qword
function __f32_to_f64(x0) = fpr64_take(__fpe_f32_to_f64(MXCSR, x0))

// =========================================================================
// FP rounding (SSE4.1 ROUNDPS/ROUNDPD/ROUNDSS/ROUNDSD)
// =========================================================================

val __fpe_f32_round : (dword, dword, byte) -> fpr32
val __f32_round : (dword, byte) -> dword
function __f32_round(x0, x1) = fpr32_take(__fpe_f32_round(MXCSR, x0, x1))
val __fpe_f64_round : (dword, qword, byte) -> fpr64
val __f64_round : (qword, byte) -> qword
function __f64_round(x0, x1) = fpr64_take(__fpe_f64_round(MXCSR, x0, x1))

// =========================================================================
// FMA: fused multiply-add
// =========================================================================

val __fpe_f32_fmadd : (dword, dword, dword, dword) -> fpr32
val __f32_fmadd  : (dword, dword, dword) -> dword
function __f32_fmadd(x0, x1, x2) = fpr32_take(__fpe_f32_fmadd(MXCSR, x0, x1, x2))
val __fpe_f32_fmsub : (dword, dword, dword, dword) -> fpr32
val __f32_fmsub  : (dword, dword, dword) -> dword
function __f32_fmsub(x0, x1, x2) = fpr32_take(__fpe_f32_fmsub(MXCSR, x0, x1, x2))
val __fpe_f32_fnmadd : (dword, dword, dword, dword) -> fpr32
val __f32_fnmadd : (dword, dword, dword) -> dword
function __f32_fnmadd(x0, x1, x2) = fpr32_take(__fpe_f32_fnmadd(MXCSR, x0, x1, x2))
val __fpe_f32_fnmsub : (dword, dword, dword, dword) -> fpr32
val __f32_fnmsub : (dword, dword, dword) -> dword
function __f32_fnmsub(x0, x1, x2) = fpr32_take(__fpe_f32_fnmsub(MXCSR, x0, x1, x2))
val __fpe_f64_fmadd : (dword, qword, qword, qword) -> fpr64
val __f64_fmadd  : (qword, qword, qword) -> qword
function __f64_fmadd(x0, x1, x2) = fpr64_take(__fpe_f64_fmadd(MXCSR, x0, x1, x2))
val __fpe_f64_fmsub : (dword, qword, qword, qword) -> fpr64
val __f64_fmsub  : (qword, qword, qword) -> qword
function __f64_fmsub(x0, x1, x2) = fpr64_take(__fpe_f64_fmsub(MXCSR, x0, x1, x2))
val __fpe_f64_fnmadd : (dword, qword, qword, qword) -> fpr64
val __f64_fnmadd : (qword, qword, qword) -> qword
function __f64_fnmadd(x0, x1, x2) = fpr64_take(__fpe_f64_fnmadd(MXCSR, x0, x1, x2))
val __fpe_f64_fnmsub : (dword, qword, qword, qword) -> fpr64
val __f64_fnmsub : (qword, qword, qword) -> qword
function __f64_fnmsub(x0, x1, x2) = fpr64_take(__fpe_f64_fnmsub(MXCSR, x0, x1, x2))

// =========================================================================
// AVX-512 FP special
// =========================================================================

// VSCALEF: result = src1 * 2^(floor(src2))
val __fpe_f32_scalef : (dword, dword, dword) -> fpr32
val __f32_scalef : (dword, dword) -> dword
function __f32_scalef(x0, x1) = fpr32_take(__fpe_f32_scalef(MXCSR, x0, x1))
val __fpe_f64_scalef : (dword, qword, qword) -> fpr64
val __f64_scalef : (qword, qword) -> qword
function __f64_scalef(x0, x1) = fpr64_take(__fpe_f64_scalef(MXCSR, x0, x1))

// VGETEXP: extract unbiased exponent as FP value
val __fpe_f32_getexp : (dword, dword) -> fpr32
val __f32_getexp : dword -> dword
function __f32_getexp(x0) = fpr32_take(__fpe_f32_getexp(MXCSR, x0))
val __fpe_f64_getexp : (dword, qword) -> fpr64
val __f64_getexp : qword -> qword
function __f64_getexp(x0) = fpr64_take(__fpe_f64_getexp(MXCSR, x0))

// VRCP14: approximate reciprocal (14-bit precision)
val __fpe_f32_rcp14 : (dword, dword) -> fpr32
val __f32_rcp14 : dword -> dword
function __f32_rcp14(x0) = fp_approx(x0, fpr32_take(__fpe_f32_rcp14(MXCSR, x0)), false)
val __fpe_f64_rcp14 : (dword, qword) -> fpr64
val __f64_rcp14 : qword -> qword
function __f64_rcp14(x0) = fp_approx(x0, fpr64_take(__fpe_f64_rcp14(MXCSR, x0)), false)

// VRSQRT14: approximate reciprocal square root (14-bit precision)
val __fpe_f32_rsqrt14 : (dword, dword) -> fpr32
val __f32_rsqrt14 : dword -> dword
function __f32_rsqrt14(x0) = fp_approx(x0, fpr32_take(__fpe_f32_rsqrt14(MXCSR, x0)), true)
val __fpe_f64_rsqrt14 : (dword, qword) -> fpr64
val __f64_rsqrt14 : qword -> qword
function __f64_rsqrt14(x0) = fp_approx(x0, fpr64_take(__fpe_f64_rsqrt14(MXCSR, x0)), true)

// VRNDSCALE: round to specified number of fraction bits
val __fpe_f32_rndscale : (dword, dword, byte) -> fpr32
val __f32_rndscale : (dword, byte) -> dword
function __f32_rndscale(x0, x1) = fpr32_take(__fpe_f32_rndscale(MXCSR, x0, x1))
val __fpe_f64_rndscale : (dword, qword, byte) -> fpr64
val __f64_rndscale : (qword, byte) -> qword
function __f64_rndscale(x0, x1) = fpr64_take(__fpe_f64_rndscale(MXCSR, x0, x1))

// VGETMANT: extract mantissa as FP value
val __fpe_f32_getmant : (dword, dword, byte) -> fpr32
val __f32_getmant : (dword, byte) -> dword
function __f32_getmant(x0, x1) = fpr32_take(__fpe_f32_getmant(MXCSR, x0, x1))
val __fpe_f64_getmant : (dword, qword, byte) -> fpr64
val __f64_getmant : (qword, byte) -> qword
function __f64_getmant(x0, x1) = fpr64_take(__fpe_f64_getmant(MXCSR, x0, x1))

// VREDUCE: reduce FP value
val __fpe_f32_reduce : (dword, dword, byte) -> fpr32
val __f32_reduce : (dword, byte) -> dword
function __f32_reduce(x0, x1) = fpr32_take(__fpe_f32_reduce(MXCSR, x0, x1))
val __fpe_f64_reduce : (dword, qword, byte) -> fpr64
val __f64_reduce : (qword, byte) -> qword
function __f64_reduce(x0, x1) = fpr64_take(__fpe_f64_reduce(MXCSR, x0, x1))

// VFIXUPIMM: fix up special FP values
val __fpe_f32_fixupimm : (dword, dword, dword, dword, byte) -> fpr32
val __f32_fixupimm : (dword, dword, dword, byte) -> dword
function __f32_fixupimm(x0, x1, x2, x3) = fpr32_take(__fpe_f32_fixupimm(MXCSR, x0, x1, x2, x3))
val __fpe_f64_fixupimm : (dword, qword, qword, qword, byte) -> fpr64
val __f64_fixupimm : (qword, qword, qword, byte) -> qword
function __f64_fixupimm(x0, x1, x2, x3) = fpr64_take(__fpe_f64_fixupimm(MXCSR, x0, x1, x2, x3))

// VDPBF16PS: BF16 dot product element (dst += bf16_hi*bf16_hi + bf16_lo*bf16_lo)
val __fpe_vdpbf16ps_elem : (dword, dword, dword, dword) -> fpr32
val __vdpbf16ps_elem : (dword, dword, dword) -> dword
function __vdpbf16ps_elem(x0, x1, x2) = fpr32_take(__fpe_vdpbf16ps_elem(MXCSR, x0, x1, x2))

// =========================================================================
// Half precision (f16) — AVX-512 FP16
// =========================================================================

val __fpe_f16_add : (dword, word, word) -> fpr16
val __f16_add  : (word, word) -> word
function __f16_add(x0, x1) = fpr16_take(__fpe_f16_add(MXCSR, x0, x1))
val __fpe_f16_sub : (dword, word, word) -> fpr16
val __f16_sub  : (word, word) -> word
function __f16_sub(x0, x1) = fpr16_take(__fpe_f16_sub(MXCSR, x0, x1))
val __fpe_f16_mul : (dword, word, word) -> fpr16
val __f16_mul  : (word, word) -> word
function __f16_mul(x0, x1) = fpr16_take(__fpe_f16_mul(MXCSR, x0, x1))
val __fpe_f16_div : (dword, word, word) -> fpr16
val __f16_div  : (word, word) -> word
function __f16_div(x0, x1) = fpr16_take(__fpe_f16_div(MXCSR, x0, x1))
val __fpe_f16_sqrt : (dword, word) -> fpr16
val __f16_sqrt : word -> word
function __f16_sqrt(x0) = fpr16_take(__fpe_f16_sqrt(MXCSR, x0))
val __fpe_f16_min : (dword, word, word) -> fpr16
val __f16_min  : (word, word) -> word
function __f16_min(x0, x1) = fpr16_take(__fpe_f16_min(MXCSR, x0, x1))
val __fpe_f16_max : (dword, word, word) -> fpr16
val __f16_max  : (word, word) -> word
function __f16_max(x0, x1) = fpr16_take(__fpe_f16_max(MXCSR, x0, x1))

// FP16 FMA
val __fpe_f16_fmadd : (dword, word, word, word) -> fpr16
val __f16_fmadd  : (word, word, word) -> word
function __f16_fmadd(x0, x1, x2) = fpr16_take(__fpe_f16_fmadd(MXCSR, x0, x1, x2))
val __fpe_f16_fmsub : (dword, word, word, word) -> fpr16
val __f16_fmsub  : (word, word, word) -> word
function __f16_fmsub(x0, x1, x2) = fpr16_take(__fpe_f16_fmsub(MXCSR, x0, x1, x2))
val __fpe_f16_fnmadd : (dword, word, word, word) -> fpr16
val __f16_fnmadd : (word, word, word) -> word
function __f16_fnmadd(x0, x1, x2) = fpr16_take(__fpe_f16_fnmadd(MXCSR, x0, x1, x2))
val __fpe_f16_fnmsub : (dword, word, word, word) -> fpr16
val __f16_fnmsub : (word, word, word) -> word
function __f16_fnmsub(x0, x1, x2) = fpr16_take(__fpe_f16_fnmsub(MXCSR, x0, x1, x2))

// FP16 conversions
val __fpe_f16_to_f32 : (dword, word) -> fpr32
val __f16_to_f32 : word -> dword
function __f16_to_f32(x0) = fpr32_take(__fpe_f16_to_f32(MXCSR, x0))
val __fpe_f32_to_f16 : (dword, dword) -> fpr16
val __f32_to_f16 : dword -> word
function __f32_to_f16(x0) = fpr16_take(__fpe_f32_to_f16(MXCSR, x0))
val __fpe_f16_to_f64 : (dword, word) -> fpr64
val __f16_to_f64 : word -> qword
function __f16_to_f64(x0) = fpr64_take(__fpe_f16_to_f64(MXCSR, x0))
val __fpe_f64_to_f16 : (dword, qword) -> fpr16
val __f64_to_f16 : qword -> word
function __f64_to_f16(x0) = fpr16_take(__fpe_f64_to_f16(MXCSR, x0))
val __fpe_f16_to_int32 : (dword, word) -> fpr32
val __f16_to_int32 : word -> dword
function __f16_to_int32(x0) = fpr32_take(__fpe_f16_to_int32(MXCSR, x0))
val __fpe_f16_to_int64 : (dword, word) -> fpr64
val __f16_to_int64 : word -> qword
function __f16_to_int64(x0) = fpr64_take(__fpe_f16_to_int64(MXCSR, x0))
val __fpe_f16_to_int32_trunc : (dword, word) -> fpr32
val __f16_to_int32_trunc : word -> dword
function __f16_to_int32_trunc(x0) = fpr32_take(__fpe_f16_to_int32_trunc(MXCSR, x0))
val __fpe_f16_to_int64_trunc : (dword, word) -> fpr64
val __f16_to_int64_trunc : word -> qword
function __f16_to_int64_trunc(x0) = fpr64_take(__fpe_f16_to_int64_trunc(MXCSR, x0))
val __fpe_int32_to_f16 : (dword, dword) -> fpr16
val __int32_to_f16 : dword -> word
function __int32_to_f16(x0) = fpr16_take(__fpe_int32_to_f16(MXCSR, x0))
val __fpe_int64_to_f16 : (dword, qword) -> fpr16
val __int64_to_f16 : qword -> word
function __int64_to_f16(x0) = fpr16_take(__fpe_int64_to_f16(MXCSR, x0))
val __fpe_f16_to_uint32 : (dword, word) -> fpr32
val __f16_to_uint32 : word -> dword
function __f16_to_uint32(x0) = fpr32_take(__fpe_f16_to_uint32(MXCSR, x0))
val __fpe_f16_to_uint64 : (dword, word) -> fpr64
val __f16_to_uint64 : word -> qword
function __f16_to_uint64(x0) = fpr64_take(__fpe_f16_to_uint64(MXCSR, x0))
val __fpe_f16_to_uint32_trunc : (dword, word) -> fpr32
val __f16_to_uint32_trunc : word -> dword
function __f16_to_uint32_trunc(x0) = fpr32_take(__fpe_f16_to_uint32_trunc(MXCSR, x0))
val __fpe_f16_to_uint64_trunc : (dword, word) -> fpr64
val __f16_to_uint64_trunc : word -> qword
function __f16_to_uint64_trunc(x0) = fpr64_take(__fpe_f16_to_uint64_trunc(MXCSR, x0))
val __fpe_uint32_to_f16 : (dword, dword) -> fpr16
val __uint32_to_f16 : dword -> word
function __uint32_to_f16(x0) = fpr16_take(__fpe_uint32_to_f16(MXCSR, x0))
val __fpe_uint64_to_f16 : (dword, qword) -> fpr16
val __uint64_to_f16 : qword -> word
function __uint64_to_f16(x0) = fpr16_take(__fpe_uint64_to_f16(MXCSR, x0))
val __fpe_f16_to_int16 : (dword, word) -> fpr16
val __f16_to_int16 : word -> word
function __f16_to_int16(x0) = fpr16_take(__fpe_f16_to_int16(MXCSR, x0))
val __fpe_f16_to_int16_trunc : (dword, word) -> fpr16
val __f16_to_int16_trunc : word -> word
function __f16_to_int16_trunc(x0) = fpr16_take(__fpe_f16_to_int16_trunc(MXCSR, x0))
val __fpe_int16_to_f16 : (dword, word) -> fpr16
val __int16_to_f16 : word -> word
function __int16_to_f16(x0) = fpr16_take(__fpe_int16_to_f16(MXCSR, x0))
val __fpe_f16_to_uint16 : (dword, word) -> fpr16
val __f16_to_uint16 : word -> word
function __f16_to_uint16(x0) = fpr16_take(__fpe_f16_to_uint16(MXCSR, x0))
val __fpe_f16_to_uint16_trunc : (dword, word) -> fpr16
val __f16_to_uint16_trunc : word -> word
function __f16_to_uint16_trunc(x0) = fpr16_take(__fpe_f16_to_uint16_trunc(MXCSR, x0))
val __fpe_uint16_to_f16 : (dword, word) -> fpr16
val __uint16_to_f16 : word -> word
function __uint16_to_f16(x0) = fpr16_take(__fpe_uint16_to_f16(MXCSR, x0))

// FP16 special operations
val __fpe_f16_scalef : (dword, word, word) -> fpr16
val __f16_scalef : (word, word) -> word
function __f16_scalef(x0, x1) = fpr16_take(__fpe_f16_scalef(MXCSR, x0, x1))
val __fpe_f16_getexp : (dword, word) -> fpr16
val __f16_getexp : word -> word
function __f16_getexp(x0) = fpr16_take(__fpe_f16_getexp(MXCSR, x0))
val __fpe_f16_rcp : (dword, word) -> fpr16
val __f16_rcp   : word -> word
function __f16_rcp(x0) = fp_approx(x0, fpr16_take(__fpe_f16_rcp(MXCSR, x0)), false)
val __fpe_f16_rsqrt : (dword, word) -> fpr16
val __f16_rsqrt : word -> word
function __f16_rsqrt(x0) = fp_approx(x0, fpr16_take(__fpe_f16_rsqrt(MXCSR, x0)), true)
val __fpe_f16_rndscale : (dword, word, byte) -> fpr16
val __f16_rndscale : (word, byte) -> word
function __f16_rndscale(x0, x1) = fpr16_take(__fpe_f16_rndscale(MXCSR, x0, x1))
val __fpe_f16_getmant : (dword, word, byte) -> fpr16
val __f16_getmant : (word, byte) -> word
function __f16_getmant(x0, x1) = fpr16_take(__fpe_f16_getmant(MXCSR, x0, x1))
val __fpe_f16_reduce : (dword, word, byte) -> fpr16
val __f16_reduce : (word, byte) -> word
function __f16_reduce(x0, x1) = fpr16_take(__fpe_f16_reduce(MXCSR, x0, x1))

// =========================================================================
// KNL: VRCP28/VRSQRT28/VEXP2
// =========================================================================

val __fpe_f32_rcp28 : (dword, dword) -> fpr32
val __f32_rcp28 : dword -> dword
function __f32_rcp28(x0) = fp_approx(x0, fpr32_take(__fpe_f32_rcp28(MXCSR, x0)), false)
val __fpe_f64_rcp28 : (dword, qword) -> fpr64
val __f64_rcp28 : qword -> qword
function __f64_rcp28(x0) = fp_approx(x0, fpr64_take(__fpe_f64_rcp28(MXCSR, x0)), false)
val __fpe_f32_rsqrt28 : (dword, dword) -> fpr32
val __f32_rsqrt28 : dword -> dword
function __f32_rsqrt28(x0) = fp_approx(x0, fpr32_take(__fpe_f32_rsqrt28(MXCSR, x0)), true)
val __fpe_f64_rsqrt28 : (dword, qword) -> fpr64
val __f64_rsqrt28 : qword -> qword
function __f64_rsqrt28(x0) = fp_approx(x0, fpr64_take(__fpe_f64_rsqrt28(MXCSR, x0)), true)
val __fpe_f32_exp2 : (dword, dword) -> fpr32
val __f32_exp2 : dword -> dword
function __f32_exp2(x0) = fp_approx(x0, fpr32_take(__fpe_f32_exp2(MXCSR, x0)), false)
val __fpe_f64_exp2 : (dword, qword) -> fpr64
val __f64_exp2 : qword -> qword
function __f64_exp2(x0) = fp_approx(x0, fpr64_take(__fpe_f64_exp2(MXCSR, x0)), false)

// =========================================================================
// x87 extended precision (f80)
// =========================================================================

// The x87 externs (__fpx_*) are pure: they take the control word, whose
// PC and RC fields they compute under, and return the result together with
// the status the operation leaves: the exception flags in bits 5..0 (FSW
// layout) and C1 in bit 6 (the result was rounded up).  The register
// arithmetic honors FCW.DM, OM and UM, the stores FCW.OM and UM, as the
// processor does: an unmasked denormal operand stops the calculation
// before rounding, an unmasked overflow or underflow returns the result
// with a biased exponent (SDM Vol.1 §8.5.4, §8.5.5), and an unmasked
// underflow is reported even for an exact tiny result.  The other
// exceptions are computed masked.  The wrappers with the __f80_* names
// (x87_fp_exceptions.sail) pass x87_cw and collect the status for the
// instruction, which inspects it before committing a result.
struct fxr16 = { r : word, f : bits(7) }
struct fxr32 = { r : dword, f : bits(7) }
struct fxr64 = { r : qword, f : bits(7) }
struct fxr80 = { r : fp80, f : bits(7) }
struct fxr84 = { r : bits(84), f : bits(7) }
struct fxr160 = { r : bits(160), f : bits(7) }
struct fxrcmp = { r : FPCompareResult, f : bits(7) }

// Inspect the numerical exception flags (bits 5..0) and C1 (bit 9) the
// externs reported for the current instruction before committing a
// result, or take them (also clearing the pending flags) on completion.
val __peek_x87_flags : unit -> word
val __take_x87_flags : unit -> word

// Arithmetic
val __fpx_f80_add : (word, fp80, fp80) -> fxr80
val __fpx_f80_sub : (word, fp80, fp80) -> fxr80
val __fpx_f80_mul : (word, fp80, fp80) -> fxr80
val __fpx_f80_div : (word, fp80, fp80) -> fxr80
val __fpx_f80_sqrt : (word, fp80) -> fxr80
// Quiet comparison (FUCOM): IE only for an SNaN.  The signaling forms
// add IE for a QNaN themselves (x87_compare_status).
val __fpx_f80_compare : (word, fp80, fp80) -> fxrcmp
val __f80_add : (fp80, fp80) -> fp80
val __f80_sub : (fp80, fp80) -> fp80
val __f80_mul : (fp80, fp80) -> fp80
val __f80_div : (fp80, fp80) -> fp80
val __f80_sqrt : fp80 -> fp80
val __f80_compare : (fp80, fp80) -> FPCompareResult
// FABS and FCHS change only the sign and raise nothing.
val __f80_abs : fp80 -> fp80
val __f80_chs : fp80 -> fp80

// Conversions to/from 80-bit extended precision
val __fpx_f80_from_f32 : (word, dword) -> fxr80
val __fpx_f80_from_f64 : (word, qword) -> fxr80
val __fpx_f80_to_f32 : (word, fp80) -> fxr32
val __fpx_f80_to_f64 : (word, fp80) -> fxr64
val __fpx_f80_from_int16 : (word, word) -> fxr80
val __fpx_f80_from_int32 : (word, dword) -> fxr80
val __fpx_f80_from_int64 : (word, qword) -> fxr80
val __fpx_f80_to_int16 : (word, fp80) -> fxr16
val __fpx_f80_to_int32 : (word, fp80) -> fxr32
val __fpx_f80_to_int64 : (word, fp80) -> fxr64
val __fpx_f80_to_int16_trunc : (word, fp80) -> fxr16
val __fpx_f80_to_int32_trunc : (word, fp80) -> fxr32
val __fpx_f80_to_int64_trunc : (word, fp80) -> fxr64
val __f80_from_f32 : dword -> fp80
val __f80_from_f64 : qword -> fp80
val __f80_to_f32 : fp80 -> dword
val __f80_to_f64 : fp80 -> qword
val __f80_from_int16 : word -> fp80
val __f80_from_int32 : dword -> fp80
val __f80_from_int64 : qword -> fp80
val __f80_to_int16 : fp80 -> word
val __f80_to_int32 : fp80 -> dword
val __f80_to_int64 : fp80 -> qword
val __f80_to_int16_trunc : fp80 -> word
val __f80_to_int32_trunc : fp80 -> dword
val __f80_to_int64_trunc : fp80 -> qword

// Constants, rounded per RC (SDM Vol.1 §8.3.8)
val __fpx_f80_zero : word -> fxr80
val __fpx_f80_one : word -> fxr80
val __fpx_f80_log2_10 : word -> fxr80
val __fpx_f80_log2_e : word -> fxr80
val __fpx_f80_pi : word -> fxr80
val __fpx_f80_log10_2 : word -> fxr80
val __fpx_f80_ln_2 : word -> fxr80
val __f80_zero : unit -> fp80
val __f80_one : unit -> fp80
val __f80_log2_10 : unit -> fp80
val __f80_log2_e : unit -> fp80
val __f80_pi : unit -> fp80
val __f80_log10_2 : unit -> fp80
val __f80_ln_2 : unit -> fp80

// Decomposition (used by FXTRACT)
val __fpx_f80_extract_exponent : (word, fp80) -> fxr80
val __fpx_f80_extract_significand : (word, fp80) -> fxr80
val __f80_extract_exponent : fp80 -> fp80
val __f80_extract_significand : fp80 -> fp80

// Transcendental operations.  Their results are as accurate as the
// implementation makes them (SDM Vol.1 §8.3.10) and differ between
// processors: as opaque functions in extracted Lean they can be any.
val __fpx_f80_yl2x : (word, fp80, fp80) -> fxr80
val __fpx_f80_yl2xp1 : (word, fp80, fp80) -> fxr80
val __fpx_f80_sin : (word, fp80) -> fxr80
val __fpx_f80_cos : (word, fp80) -> fxr80
// FSINCOS: sin in bits 159..80, cos in bits 79..0, with the single C1
// the instruction reports.
val __fpx_f80_sincos : (word, fp80) -> fxr160
val __fpx_f80_tan : (word, fp80) -> fxr80
val __fpx_f80_atan2 : (word, fp80, fp80) -> fxr80
val __fpx_f80_2xm1 : (word, fp80) -> fxr80
val __fpx_f80_scale : (word, fp80, fp80) -> fxr80
val __f80_yl2x : (fp80, fp80) -> fp80
val __f80_yl2xp1 : (fp80, fp80) -> fp80
val __f80_sin : fp80 -> fp80
val __f80_cos : fp80 -> fp80
val __f80_sincos : fp80 -> bits(160)
val __f80_tan : fp80 -> fp80
val __f80_atan2 : (fp80, fp80) -> fp80
val __f80_2xm1 : fp80 -> fp80
val __f80_scale : (fp80, fp80) -> fp80
// FPREM and FPREM1 of (ST(0), ST(1)): the remainder, or the partial
// remainder of their Operation for exponents 64 or more apart, in bits
// 79..0, and Q0, Q1, Q2 of the quotient and C2 (the reduction is
// incomplete) in bits 80..83, all 0 for a NaN result.  The externs
// return IE and DE with the other flags; the wrappers report them in bits
// 84 and 85 instead, which the instruction checks first.
val __fpx_f80_prem : (word, fp80, fp80) -> fxr84
val __fpx_f80_prem1 : (word, fp80, fp80) -> fxr84
val __fpx_f80_round : (word, fp80) -> fxr80
val __f80_prem : (fp80, fp80) -> bits(86)
val __f80_prem1 : (fp80, fp80) -> bits(86)
val __f80_round : fp80 -> fp80

// BCD conversions (for FBLD/FBSTP)
val __fpx_f80_from_bcd : (word, fp80) -> fxr80
val __fpx_f80_to_bcd : (word, fp80) -> fxr80
val __f80_from_bcd : fp80 -> fp80
val __f80_to_bcd : fp80 -> fp80

// =========================================================================
// Polymorphic FP wrappers (dispatch by bitvector width)
// =========================================================================

// Unary
// {8,16,32,64,80} — has f80 extern
val fp_sqrt : forall 'n, 'n in {8, 16, 32, 64, 80}. bits('n) -> bits('n)
function fp_sqrt(x) = match 'n {
  8 => unreachable(), 16 => __f16_sqrt(x), 32 => __f32_sqrt(x), 64 => __f64_sqrt(x), 80 => __f80_sqrt(x)
}

// {8,16,32,64} — no f80 extern
val fp_getexp : forall 'n, 'n in {8, 16, 32, 64}. bits('n) -> bits('n)
function fp_getexp(x) = match 'n {
  8 => unreachable(), 16 => __f16_getexp(x), 32 => __f32_getexp(x), 64 => __f64_getexp(x)
}

val fp_rcp : forall 'n, 'n in {8, 16, 32, 64}. bits('n) -> bits('n)
function fp_rcp(x) = match 'n {
  8 => unreachable(), 64 => unreachable(), 16 => __f16_rcp(x), 32 => __f32_rcp(x)
}

val fp_rsqrt : forall 'n, 'n in {8, 16, 32, 64}. bits('n) -> bits('n)
function fp_rsqrt(x) = match 'n {
  8 => unreachable(), 64 => unreachable(), 16 => __f16_rsqrt(x), 32 => __f32_rsqrt(x)
}

val fp_rcp14 : forall 'n, 'n in {8, 16, 32, 64}. bits('n) -> bits('n)
function fp_rcp14(x) = match 'n {
  8 => unreachable(), 16 => unreachable(), 32 => __f32_rcp14(x), 64 => __f64_rcp14(x)
}

val fp_rsqrt14 : forall 'n, 'n in {8, 16, 32, 64}. bits('n) -> bits('n)
function fp_rsqrt14(x) = match 'n {
  8 => unreachable(), 16 => unreachable(), 32 => __f32_rsqrt14(x), 64 => __f64_rsqrt14(x)
}

val fp_rcp28 : forall 'n, 'n in {8, 16, 32, 64}. bits('n) -> bits('n)
function fp_rcp28(x) = match 'n {
  8 => unreachable(), 16 => unreachable(), 32 => __f32_rcp28(x), 64 => __f64_rcp28(x)
}

val fp_rsqrt28 : forall 'n, 'n in {8, 16, 32, 64}. bits('n) -> bits('n)
function fp_rsqrt28(x) = match 'n {
  8 => unreachable(), 16 => unreachable(), 32 => __f32_rsqrt28(x), 64 => __f64_rsqrt28(x)
}

val fp_exp2 : forall 'n, 'n in {8, 16, 32, 64}. bits('n) -> bits('n)
function fp_exp2(x) = match 'n {
  8 => unreachable(), 16 => unreachable(), 32 => __f32_exp2(x), 64 => __f64_exp2(x)
}

// Binary — {8,16,32,64,80} where f80 extern exists
val fp_add : forall 'n, 'n in {8, 16, 32, 64, 80}. (bits('n), bits('n)) -> bits('n)
function fp_add(a, b) = match 'n {
  8 => unreachable(), 16 => __f16_add(a, b), 32 => __f32_add(a, b), 64 => __f64_add(a, b), 80 => __f80_add(a, b)
}

val fp_sub : forall 'n, 'n in {8, 16, 32, 64, 80}. (bits('n), bits('n)) -> bits('n)
function fp_sub(a, b) = match 'n {
  8 => unreachable(), 16 => __f16_sub(a, b), 32 => __f32_sub(a, b), 64 => __f64_sub(a, b), 80 => __f80_sub(a, b)
}

val fp_mul : forall 'n, 'n in {8, 16, 32, 64, 80}. (bits('n), bits('n)) -> bits('n)
function fp_mul(a, b) = match 'n {
  8 => unreachable(), 16 => __f16_mul(a, b), 32 => __f32_mul(a, b), 64 => __f64_mul(a, b), 80 => __f80_mul(a, b)
}

val fp_div : forall 'n, 'n in {8, 16, 32, 64, 80}. (bits('n), bits('n)) -> bits('n)
function fp_div(a, b) = match 'n {
  8 => unreachable(), 16 => __f16_div(a, b), 32 => __f32_div(a, b), 64 => __f64_div(a, b), 80 => __f80_div(a, b)
}

// Binary — {8,16,32,64} only
val fp_min : forall 'n, 'n in {8, 16, 32, 64}. (bits('n), bits('n)) -> bits('n)
function fp_min(a, b) = match 'n {
  8 => unreachable(), 16 => __f16_min(a, b), 32 => __f32_min(a, b), 64 => __f64_min(a, b)
}

val fp_max : forall 'n, 'n in {8, 16, 32, 64}. (bits('n), bits('n)) -> bits('n)
function fp_max(a, b) = match 'n {
  8 => unreachable(), 16 => __f16_max(a, b), 32 => __f32_max(a, b), 64 => __f64_max(a, b)
}

val fp_scalef : forall 'n, 'n in {8, 16, 32, 64}. (bits('n), bits('n)) -> bits('n)
function fp_scalef(a, b) = match 'n {
  8 => unreachable(), 16 => __f16_scalef(a, b), 32 => __f32_scalef(a, b), 64 => __f64_scalef(a, b)
}

// Binary with byte imm
val fp_round : forall 'n, 'n in {8, 16, 32, 64}. (bits('n), byte) -> bits('n)
function fp_round(x, imm) = match 'n {
  8 => unreachable(), 16 => unreachable(), 32 => __f32_round(x, imm), 64 => __f64_round(x, imm)
}

val fp_rndscale : forall 'n, 'n in {8, 16, 32, 64}. (bits('n), byte) -> bits('n)
function fp_rndscale(x, imm) = match 'n {
  8 => unreachable(), 16 => __f16_rndscale(x, imm), 32 => __f32_rndscale(x, imm), 64 => __f64_rndscale(x, imm)
}

val fp_getmant : forall 'n, 'n in {8, 16, 32, 64}. (bits('n), byte) -> bits('n)
function fp_getmant(x, imm) = match 'n {
  8 => unreachable(), 16 => __f16_getmant(x, imm), 32 => __f32_getmant(x, imm), 64 => __f64_getmant(x, imm)
}

val fp_reduce : forall 'n, 'n in {8, 16, 32, 64}. (bits('n), byte) -> bits('n)
function fp_reduce(x, imm) = match 'n {
  8 => unreachable(), 16 => __f16_reduce(x, imm), 32 => __f32_reduce(x, imm), 64 => __f64_reduce(x, imm)
}

// Ternary FMA
val fp_fmadd : forall 'n, 'n in {8, 16, 32, 64}. (bits('n), bits('n), bits('n)) -> bits('n)
function fp_fmadd(a, b, c) = match 'n {
  8 => unreachable(), 16 => __f16_fmadd(a, b, c), 32 => __f32_fmadd(a, b, c), 64 => __f64_fmadd(a, b, c)
}

val fp_fmsub : forall 'n, 'n in {8, 16, 32, 64}. (bits('n), bits('n), bits('n)) -> bits('n)
function fp_fmsub(a, b, c) = match 'n {
  8 => unreachable(), 16 => __f16_fmsub(a, b, c), 32 => __f32_fmsub(a, b, c), 64 => __f64_fmsub(a, b, c)
}

val fp_fnmadd : forall 'n, 'n in {8, 16, 32, 64}. (bits('n), bits('n), bits('n)) -> bits('n)
function fp_fnmadd(a, b, c) = match 'n {
  8 => unreachable(), 16 => __f16_fnmadd(a, b, c), 32 => __f32_fnmadd(a, b, c), 64 => __f64_fnmadd(a, b, c)
}

val fp_fnmsub : forall 'n, 'n in {8, 16, 32, 64}. (bits('n), bits('n), bits('n)) -> bits('n)
function fp_fnmsub(a, b, c) = match 'n {
  8 => unreachable(), 16 => __f16_fnmsub(a, b, c), 32 => __f32_fnmsub(a, b, c), 64 => __f64_fnmsub(a, b, c)
}

// Ternary with byte imm
val fp_fixupimm : forall 'n, 'n in {8, 16, 32, 64}. (bits('n), bits('n), bits('n), byte) -> bits('n)
function fp_fixupimm(a, b, c, imm) = match 'n {
  8 => unreachable(), 16 => unreachable(), 32 => __f32_fixupimm(a, b, c, imm), 64 => __f64_fixupimm(a, b, c, imm)
}

// Comparison — {8,16,32,64,80} (has f80 extern)
val fp_compare : forall 'n, 'n in {8, 16, 32, 64, 80}. (bits('n), bits('n)) -> FPCompareResult
function fp_compare(a, b) = match 'n {
  8 => unreachable(), 16 => __f16_compare(a, b), 32 => __f32_compare(a, b), 64 => __f64_compare(a, b), 80 => __f80_compare(a, b)
}
