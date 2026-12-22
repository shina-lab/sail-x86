// x86-64 — SIMD floating-point exceptions (SDM Vol.1 §11.5, Vol.3A §6.15
// "Interrupt 19 — SIMD Floating-Point Exception (#XM)")
//
// The FP externs (__fpe_*, extern.sail) compute under the MXCSR register
// and return the exceptions each operation raises as if all were masked;
// their wrappers collect them in simd_fp_pending, which
// __simd_fp_take_flags takes.  An instruction's flags are
// accumulated in simd_fp_flags while it executes and committed at its end
// (simd_fp_end):
//   * if a pre-computation exception (IE, DE, ZE) is unmasked, only the
//     pre-computation flags are set: the post-computation ones are not
//     reported (§11.5.1);
//   * otherwise all flags are set;
//   * if a reported exception is unmasked, the instruction's destinations
//     are left unaltered and #XM is raised, or #UD when CR4.OSXMMEXCPT is
//     clear (§11.5.2).
// Most instructions report their exceptions themselves as they finish
// (report_simd_exceptions, insn_sse_fp.sail; writemasked EVEX lanes are
// dropped by evex_lane_flags), which leaves nothing for simd_fp_end; it
// commits the flags of any computation that does not.  An EVEX instruction
// with {sae}/{er} (EVEX.b on a register operand) raises nothing.

// Flags accumulated by the current instruction (MXCSR bits 5:0 layout).
register simd_fp_flags : bits(6)
// EVEX.b on a register operand: suppress all exceptions.
register simd_fp_sae : bool

// The destinations an instruction can write before its exceptions are
// known, saved when an exception is unmasked so #XM can leave them
// unaltered.
register simd_fp_snapshot : bool
register simd_fp_saved_zmm : vector(32, zmmword)
register simd_fp_saved_gpr : vector(16, qword)
register simd_fp_saved_kreg : vector(8, qword)
register simd_fp_saved_x87_st : vector(8, fp80)
register simd_fp_saved_x87_sw : word
register simd_fp_saved_x87_tw : word

let SIMD_FP_PRE : bits(6) = 0b000111  // IE, DE, ZE

// Adds flags detected by the model itself (e.g. a signalling compare of a
// QNaN).
val simd_fp_raise : bits(6) -> unit
function simd_fp_raise(f) =
  if ~(simd_fp_sae) then simd_fp_flags = simd_fp_flags | f

// Takes the externs' pending flags.
val simd_fp_collect : unit -> unit
function simd_fp_collect() = simd_fp_raise(__simd_fp_take_flags())

// Discards the externs' flags so far, for computations whose exceptions
// are not architectural (a masked-off scalar element, AMX).
val simd_fp_discard : unit -> unit
function simd_fp_discard() = {
  let _ = __simd_fp_take_flags();
  simd_fp_flags = zeros()
}

val simd_fp_reset : unit -> unit
function simd_fp_reset() = {
  simd_fp_flags = zeros();
  simd_fp_sae = false;
  simd_fp_snapshot = false
}

// Before an instruction: snapshot the destinations when some exception is
// unmasked.
val simd_fp_begin : unit -> unit
function simd_fp_begin() = {
  let _ = __simd_fp_take_flags();
  simd_fp_reset();
  if MXCSR[12..7] != 0b111111 then {
    simd_fp_snapshot = true;
    simd_fp_saved_zmm = ZMM;
    simd_fp_saved_gpr = GPR;
    simd_fp_saved_kreg = KREG;
    simd_fp_saved_x87_st = x87_ST;
    simd_fp_saved_x87_sw = x87_sw;
    simd_fp_saved_x87_tw = x87_tw
  }
}

// After an instruction: commit its flags to MXCSR, and raise #XM (or #UD)
// for an unmasked one.
val simd_fp_end : unit -> unit
function simd_fp_end() = {
  simd_fp_collect();
  let f = simd_fp_flags;
  let snapshot = simd_fp_snapshot;
  simd_fp_reset();
  if f != zeros() then {
    let mxcsr = MXCSR;
    let unmasked = f & ~(mxcsr[12..7]);
    let report = if (f & SIMD_FP_PRE & unmasked) != zeros() then f & SIMD_FP_PRE else f;
    MXCSR = mxcsr | zero_extend(report);
    if (report & unmasked) != zeros() then {
      if snapshot then {
        ZMM = simd_fp_saved_zmm;
        GPR = simd_fp_saved_gpr;
        KREG = simd_fp_saved_kreg;
        x87_ST = simd_fp_saved_x87_st;
        x87_sw = simd_fp_saved_x87_sw;
        x87_tw = simd_fp_saved_x87_tw
      };
      if CR4[10] == bitone then throw Fault(EXN_XM, 0x00000000) else raise_UD()
    }
  }
}

// An instruction that faulted: its flags are not reported.
val simd_fp_abort : unit -> unit
function simd_fp_abort() = {
  let _ = __simd_fp_take_flags();
  simd_fp_reset()
}
