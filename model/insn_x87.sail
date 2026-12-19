// x86-64 — x87 FPU (opcodes D8-DF)
//
// Each x87 opcode consumes a ModR/M byte. When mod != 11 (memory),
// the reg field selects the operation. When mod == 11 (register),
// the full ModR/M byte selects from a large table.

// Whether the current instruction has had a stack fault (x87_stack_fault).
register x87_stack_faulted : bool

// =========================================================================
// Status word condition code helpers
// =========================================================================

// In the executable model Sail's undefined bits become zero. Both tested
// CPUs retain C0, C2 and C3 across operations such as FLD and FNSTSW
// that leave those bits architecturally undefined. Preserve them here,
// and let instructions that produce condition codes update their bits.
// Finish only successful operations so that a fault preserves the old
// status and an unmasked stack fault keeps the C1 written by the fault.
val x87_finish_cc : (byte, byte) -> unit
function x87_finish_cc(opcode, modrm) = {
  let reg = unsigned(modrm[5..3]);
  let mem = modrm[7..6] != 0b11;
  // C1 reports a stack fault, as x87_stack_fault set it.  Otherwise it is
  // 0 after the loads, the stores, the arithmetic and the comparisons, FXCH,
  // FCHS, FABS, FINCSTP and FDECSTP, which clear it or set it only for a
  // result rounded up (applied by dispatch_x87 below, SDM Vol.2A,
  // each "FPU Flags Affected"). The control instructions, FCMOVcc and FNOP
  // leave it, FXAM and FPREM/FPREM1 set it to a sign or quotient bit.
  // Despite the SDM's "C1 Set to 0", both tested CPUs preserve C1 for
  // FCOMI and FUCOMI (with or without a pop) unless an operand is empty.
  // FFREE and FFREEP clear C1. Compatibility encodings are normalized
  // before reaching this code.
  let keeps_c1 : bool = match unsigned(opcode) {
    217 => if mem then reg >= 4
           else reg == 2 | modrm == 0xE5 | modrm == 0xF5 | modrm == 0xF8,
    218 => ~(mem) & reg <= 3,
    219 => ~(mem) & reg <= 6,          // FCMOVcc, control, FUCOMI, FCOMI
    221 => mem & reg >= 4,            // FRSTOR, FNSAVE, FNSTSW
    223 => ~(mem) & (modrm == 0xE0 | reg == 5 | reg == 6), // FNSTSW AX, FUCOMIP, FCOMIP
    _ => false,
  };
  if ~(x87_stack_faulted | keeps_c1) then x87_sw[9] = 0b0
}

// FCOM, FCOMI and FTST raise invalid operation for every NaN. FUCOM
// and FUCOMI raise it only for a signaling NaN or unsupported operand,
// as reported by the comparison extern. An unmasked invalid operation
// reports unordered but suppresses the pop.
val x87_compare_status : (bool, bit) -> unit
function x87_compare_status(quiet, unordered) = {
  let invalid = unordered & ~(bool_to_bit(quiet));
  let flags = __take_x87_flags()[1..0] | (0b0 @ invalid);
  if ~(x87_stack_faulted) then {
    x87_sw[1..0] = x87_sw[1..0] | flags;
    if (flags & ~(x87_cw[1..0])) != 0b00 then {
      x87_update_es();
      throw X87Unmasked()
    }
  }
}

// Set x87 status word condition codes C3(14), C2(10), C0(8) from comparison
val x87_set_sw_cc : (FPCompareResult, bool) -> unit
function x87_set_sw_cc(cmp, quiet) = {
  var sw : word = x87_sw;
  sw[9] = 0b0; // C1 clears even when an unmasked exception prevents the pop.
  sw[9] = 0b0; // C1 is cleared by comparisons
  match cmp {
    FP_GT        => { sw[14] = 0b0; sw[10] = 0b0; sw[8] = 0b0; },
    FP_LT        => { sw[14] = 0b0; sw[10] = 0b0; sw[8] = 0b1;  },
    FP_EQ        => { sw[14] = 0b1; sw[10] = 0b0; sw[8] = 0b0; },
    FP_UNORDERED => { sw[14] = 0b1; sw[10] = 0b1; sw[8] = 0b1;  },
  };
  x87_sw = sw;
  x87_compare_status(quiet, sw[10])
}

// =========================================================================
// Stack faults (SDM Vol.1 §8.5.1.1, "Stack Overflow or Underflow Exception
// (#IS)")
// =========================================================================

// An instruction that reads an empty register (stack underflow) or loads
// into a full one (stack overflow) raises the invalid-operation exception
// with SF set and C1 telling overflow (1) from underflow (0).  If the
// exception is masked, the instruction completes with the indefinite in
// place of the missing operand, and so writes the floating-point, integer
// or BCD indefinite to its destination, or reports unordered.  If it is
// unmasked, the instruction changes no register, TOP or memory: it sets
// FSW.ES and B, which the next waiting x87 instruction reports as #MF,
// and stops there.  Masked, "the x87 FPU returns the floating-point,
// integer, or packed decimal integer indefinite value to the destination
// operand"; unmasked, "the top-of-stack pointer (TOP) and source operands
// remain unchanged" (SDM Vol.1 §8.5.1.1, p.8-27), and the destination
// "appears as if the offending instruction has not been executed"
// (§4.9.2, p.4-25); "The destination and the TOP are not changed." (APM
// Vol.1 Table 6-22, p.337).

val x87_stack_fault : bit -> unit
function x87_stack_fault(c1) = {
  x87_sw[0] = 0b1;  // IE
  x87_sw[6] = 0b1;  // SF
  x87_sw[9] = c1;
  x87_stack_faulted = true;
  if x87_cw[0] == 0b0 then {
    x87_update_es();
    throw X87Unmasked()
  }
}

// Like FCOMI below, comparisons report unordered even if the unmasked
// stack fault stops the instruction before it can pop the stack.
val x87_source : (int, bool) -> fp80
function x87_source(i, compare_sw) =
  if x87_is_empty(i) then {
    if compare_sw then x87_sw = x87_sw | 0x4500; // C3, C2, C0
    x87_stack_fault(0b0);
    x87_indefinite
  } else x87_read_st(i)

val x87_operand : int -> fp80
function x87_operand(i) = x87_source(i, false)

val x87_compare_operand : int -> fp80
function x87_compare_operand(i) = x87_source(i, true)

// An unmasked invalid operation, denormal operand or divide by zero
// prevents a register result. FLD still pushes a normalized denormal.
// A store also stops on unmasked overflow or underflow. The masked
// result's rounding flags do not apply when the store is suppressed.
val x87_check_result : bits(5) -> unit
function x87_check_result(inhibit) = {
  let enabled = inhibit & ~(x87_cw[4..0]);
  if ~(x87_stack_faulted) & enabled != 0b00000 then {
    let flags = __peek_x87_flags()[4..0];
    if (flags & enabled) != 0b00000 then {
      x87_sw[4..0] = x87_sw[4..0] | flags;
      x87_sw[9] = 0b0;
      x87_update_es();
      throw X87Unmasked()
    }
  }
}

val x87_store_result : forall 'n, 'n in {16,32,64,80}. bits('n) -> bits('n)
function x87_store_result(result) = {
  x87_check_result(0b11111);
  result
}

// Both hosts form separate offsets for the low qword and the high
// word, for m80fp and m80bcd alike. At DI = FFF8h the word is at
// offset zero. The same wrap occurs at FFFFFFF8h with address size 32.
val x87_read80 : (MemRef, Prefixes) -> bits(80)
function x87_read80(m, pfx) = {
  let lo : qword = read_mem(m);
  let hi : word = read_mem(next_mem_field(m, get_address_size(pfx), 8));
  hi @ lo
}

// On Emerald Rapids the first eight bytes of FSTP m80fp and FBSTP
// m80bcd survive a page or segment fault on the word. Zen 4 checks
// both fields before either store (x87_check_store_address).
val x87_store80 : (MemRef, Prefixes, bits(80)) -> unit
function x87_store80(m, pfx, x) = {
  write_mem(m, x[63..0]);
  write_mem(next_mem_field(m, get_address_size(pfx), 8), x[79..64])
}

// FPTAN, FSINCOS and FXTRACT replace ST(0) and push a second result, for
// which ST(7) must be empty.  After a masked stack fault, of either kind,
// both results are the indefinite.  The manuals give the masked response
// as the indefinite returned "to the destination operand" (SDM Vol.1
// §8.5.1.1) or as one value (APM Vol.1 Table 6-21) and do not say which
// of two results gets it; writing both is the model's choice.
//
// FLD ST(i), FPTAN, FSINCOS and FXTRACT read a register before
// pushing a result. An empty source takes precedence over an occupied
// push slot. Keep C1 clear after a masked underflow in that case.
val x87_check_push : unit -> unit
function x87_check_push() =
  if ~(x87_stack_faulted | x87_is_empty(7)) then x87_stack_fault(0b1)

val x87_load : fp80 -> unit
function x87_load(v) = {
  x87_check_push();
  x87_check_result(0b00001);
  x87_push(if x87_stack_faulted then x87_indefinite else v)
}

// FCOMI and FUCOMI, including the popping forms, report unordered on
// a stack underflow. Both tested processors set the integer flags even
// when the unmasked exception prevents the pop. Set them before raising
// the stack fault so the early exit preserves this result.
val x87_compare_eflags : (int, bool) -> unit
function x87_compare_eflags(sti, quiet) = {
  if x87_is_empty(0) | x87_is_empty(sti) then {
    ZF = 0b1; PF = 0b1; CF = 0b1;
    OF = 0b0; SF = 0b0; AF = 0b0;
    x87_stack_fault(0b0)
  } else {
    set_eflags_fp_compare(x87_read_st(0), x87_read_st(sti));
    x87_compare_status(quiet, PF)
  }
}

// Write a computed result to ST(i): the indefinite after a masked stack
// fault, whatever NaN the operation made of the operands.
val x87_write_result : (int, fp80) -> unit
function x87_write_result(i, r) = {
  x87_check_result(0b00111);
  x87_write_st(i, if x87_stack_faulted then x87_indefinite else r)
}

// FCMOVcc selects either ST(i) or the old ST(0). Both tested CPUs check
// both operand tags even for a false condition. A masked underflow always
// writes the indefinite to ST(0) (SDM Vol.1 §8.5.1.1).
val x87_fcmov : (int, bit) -> unit
function x87_fcmov(sti, cond) = {
  if x87_is_empty(0) | x87_is_empty(sti) then {
    x87_stack_fault(0b0);
    x87_write_st(0, x87_indefinite)
  } else {
    // Keep the destination's original tag on an untaken move.
    let tw = x87_tw;
    x87_write_st(0, blend(x87_read_st(0), x87_read_st(sti), cond));
    x87_tw = blend(tw, x87_tw, cond)
  }
}

// =========================================================================
// C2: trigonometric source out of range, partial remainder
// =========================================================================

// Arithmetic results are canonical. An all-ones exponent and a nonzero
// fraction distinguish a NaN from infinity, excluding the integer bit.
val x87_nan_result : fp80 -> bit
function x87_nan_result(v) =
  is_zero(~(v[78..64])) & is_nonzero(v[62..0])

// The source of FSIN, FCOS, FSINCOS and FPTAN (pushes: the last two, which
// check ST(7) for their second result), or None if it is out of range:
// "If the source operand is outside the acceptable range [-2^63 to
// +2^63], the C2 flag in the FPU status word is set, and the value in
// register ST(0) remains unchanged.  The instruction does not raise an
// exception when the source operand is out of range"; otherwise C2 := 0
// (SDM Vol.2A FSIN, FCOS, FSINCOS and FPTAN, Description and Operation;
// APM Vol.5 FPTAN, FSINCOS: "sets the C2 bit ... to 1 and does not change
// the value in ST(0)").  Out of range is a finite |x| >= 2^63: an exponent
// of 403EH or more with the integer bit set.  An infinity is an invalid
// operand instead: "Return the QNaN floating-point indefinite; clear
// condition code flag C2 to 0" (SDM Vol.1 Table 8-10, p.8-27; APM Vol.1
// Table 6-21, p.335), and so is an unsupported format (#IA), whatever its
// exponent. On both tested CPUs FPTAN and FSINCOS check for a vacant
// stack slot before checking the source range. Even an out-of-range
// source faults if ST(7) is occupied. Clear C2 first so that a stack
// fault leaves it clear.
val x87_trig_source : bool -> option(fp80)
function x87_trig_source(pushes) = {
  x87_sw[10] = 0b0;
  let x = x87_operand(0);
  if pushes then x87_check_push();
  let exp = unsigned(x[78..64]);
  if x87_stack_faulted then {
    Some(x87_indefinite)
  } else if exp >= 16446 & exp < 32767 & x[63] == bitone then {  // 403EH, 7FFFH
    x87_sw[10] = 0b1;
    None()
  } else {
    Some(x)
  }
}

// FPREM (nearest = false) and FPREM1 (nearest = true): ST(0) := the
// remainder of ST(0) / ST(1), or, for exponents 64 or more apart, a
// partial remainder, which the externs compute (__f80_prem).  "C2 := 0;
// C0, C3, C1 := LeastSignificantBits(Q); (* Q2, Q1, Q0 *)" for a complete
// reduction, "C2 := 1" for a partial one (SDM Vol.2A FPREM and FPREM1,
// Operation).  There the SDM leaves C0, C3 and C1 open and the APM clears
// them ("SW.C2 = 1 / {SW.C0, SW.C3, SW.C1} = 0", Vol.5 FPREM and FPREM1,
// Action). The concrete model takes the APM's zeros from the extern.
// For a NaN result, clear C1 and C2 while preserving C0 and C3.
val x87_partial_remainder : bool -> unit
function x87_partial_remainder(nearest) = {
  x87_sw[10] = 0b0;
  let st0 = x87_operand(0);
  let st1 = x87_operand(1);
  let r : bits(86) = if nearest then __f80_prem1(st0, st1) else __f80_prem(st0, st1);
  let flags = r[85..84];
  x87_sw[1..0] = x87_sw[1..0] | flags;
  if (flags & ~(x87_cw[1..0])) != 0b00 then {
    x87_sw[9] = 0b0;
    x87_update_es();
    throw X87Unmasked()
  };
  x87_write_result(0, r[79..0]);
  x87_sw[10] = r[83];  // C2: the reduction is incomplete
  x87_sw[9] = r[80];   // C1 := Q0
  let nan = x87_nan_result(r[79..0]);
  x87_sw[8] = blend(r[82], x87_sw[8], nan);  // C0 := Q2
  x87_sw[14] = blend(r[81], x87_sw[14], nan) // C3 := Q1
}

// D8, DA, DC and DE share the same memory operations. Widening the
// source is part of the instruction, not a separate FLD. For m32fp and
// m64fp undo the quieting of an SNaN so the operation can choose the
// correct NaN payload. Integer sources widen exactly and set no flags.
val x87_mem_op : (range(0, 7), fp80) -> unit
function x87_mem_op(reg, value) = {
  let flags = __take_x87_flags();
  var src : fp80 = value;
  src[62] = value[62] & ~(flags[0]);
  let compare_sw = reg == 2 | reg == 3;
  let st0 = x87_source(0, compare_sw);

  // NaNs, unsupported formats and division by zero take priority over
  // a denormal memory operand. On an unmasked denormal, comparisons
  // still set their condition codes, but FCOMP does not pop.
  let unsupported = is_nonzero(st0[78..64]) & ~(st0[63]);
  let div_zero = bool_to_bit(reg == 7) & is_zero(st0[78..0]);
  let de = flags[1] & ~(x87_nan_result(st0) | unsupported | div_zero);
  x87_sw[1] = x87_sw[1] | de;
  if compare_sw then x87_set_sw_cc(fp_compare(st0, src), false);
  if de == bitone & x87_cw[1] == bitzero then {
    x87_sw[9] = 0b0;
    x87_update_es();
    throw X87Unmasked()
  };
  match reg {
    0 => x87_write_result(0, fp_add(st0, src)),
    1 => x87_write_result(0, fp_mul(st0, src)),
    2 => (),
    3 => { let _ = x87_pop() },
    4 => x87_write_result(0, fp_sub(st0, src)),
    5 => x87_write_result(0, fp_sub(src, st0)),
    6 => x87_write_result(0, fp_div(st0, src)),
    7 => x87_write_result(0, fp_div(src, st0)),
  }
}

// =========================================================================
// D8: FADD/FMUL/FCOM/FCOMP/FSUB/FSUBR/FDIV/FDIVR (f32 mem or ST(i))
// =========================================================================

val dispatch_x87_d8 : (byte, RM, Prefixes) -> unit
function dispatch_x87_d8(modrm, src, _) = {
  let reg : range(0, 7) = unsigned(modrm[5..3]);
  let sti : int = unsigned(modrm[2..0]);
  match src {
    RM_mem(m) => x87_mem_op(reg, __f80_from_f32(v(m))),
    RM_reg(_) => {
      match reg {
        0 => x87_write_result(0, fp_add(x87_operand(0), x87_operand(sti))),
        1 => x87_write_result(0, fp_mul(x87_operand(0), x87_operand(sti))),
        2 => x87_set_sw_cc(fp_compare(x87_compare_operand(0), x87_compare_operand(sti)), false),
        3 => {
          x87_set_sw_cc(fp_compare(x87_compare_operand(0), x87_compare_operand(sti)), false);
          let _ = x87_pop()
        },
        4 => x87_write_result(0, fp_sub(x87_operand(0), x87_operand(sti))),
        5 => x87_write_result(0, fp_sub(x87_operand(sti), x87_operand(0))),
        6 => x87_write_result(0, fp_div(x87_operand(0), x87_operand(sti))),
        7 => x87_write_result(0, fp_div(x87_operand(sti), x87_operand(0))),
      }
    },
  }
}

// Legacy x87 images (SDM Vol.1 §8.1.10, Vol.2A pp.3-358, 3-373,
// 3-375 and FSTENV/FNSTENV). Each field has its own effective
// address, including with 67h in long mode. A 16- or 32-bit offset
// can wrap between two fields. A field straddling the segment limit
// faults, leaving earlier transfers visible.
val x87_field_addr : (MemRef, address_size, int, int, SegAccess) -> qword
function x87_field_addr(m, asz, pos, width, access) =
  seg_linear_at(next_mem_field(m, asz, pos), 0, width, access)

// Zen 4 and Emerald Rapids check the first word or doubleword and
// then the last byte before the transfer. CR2 identifies the first
// missing byte in that first field, otherwise the image's last byte.
// This preflight also prevents a partial save on a missing page.
val x87_check_image : (MemRef, address_size, {2, 4}, bool, bool) -> unit
function x87_check_image(m, asz, stride, regs, store) = {
  let size = stride * 7 + (if regs then 80 else 0);
  let seg = if store then Seg_Write else Seg_Read;
  let pt = if store then PT_Write else PT_Read;
  check_crossing_pages(x87_field_addr(m, asz, 0, stride, seg), stride, pt);
  let _ = translate_addr(x87_field_addr(m, asz, size - 1, 1, seg), pt);
  ()
}

// Each saved register follows the environment in logical ST(i) order.
// The significand and sign/exponent are separate memory fields.
val x87_save_image : (MemRef, Prefixes, bool) -> unit
function x87_save_image(m, pfx, regs) = {
  let asz = get_address_size(pfx);
  let stride : {2, 4} = if opsize(pfx) == 16 then 2 else 4;
  x87_check_image(m, asz, stride, regs, true);
  if stride == 2 then {
    let env = x87_save_env16();
    foreach (i from 0 to 6) {
      write_mem(x87_field_addr(m, asz, 2 * i, 2, Seg_Write), env[16 * i + 15 .. 16 * i])
    }
  } else {
    let env = x87_save_env();
    foreach (i from 0 to 6) {
      write_mem(x87_field_addr(m, asz, 4 * i, 4, Seg_Write), env[32 * i + 31 .. 32 * i])
    }
  };
  if regs then foreach (i from 0 to 7) {
    let pos = stride * 7 + 10 * i;
    let x = x87_read_st(i);
    write_mem(x87_field_addr(m, asz, pos, 8, Seg_Write), x[63..0]);
    write_mem(x87_field_addr(m, asz, pos + 8, 2, Seg_Write), x[79..64])
  }
}

// A segment fault during FLDENV or FRSTOR can leave the loaded FSW
// and FTW visible. Both hosts commit the pointers as a group, then
// each complete register, and the new control word only on success.
val x87_load_image : (MemRef, Prefixes, bool) -> unit
function x87_load_image(m, pfx, regs) = {
  let asz = get_address_size(pfx);
  let stride : {2, 4} = if opsize(pfx) == 16 then 2 else 4;
  x87_check_image(m, asz, stride, regs, false);
  var env : bits(224) = zeros();
  foreach (i from 0 to 6) {
    let addr = x87_field_addr(m, asz, stride * i, stride, Seg_Read);
    let field : dword = if stride == 2 then zero_extend((read_mem(addr) : word))
                        else read_mem(addr);
    if i == 1 then x87_set_sw(field[15..0]);
    if i == 2 then x87_tw = field[15..0];
    if stride == 2 then env[16 * i + 15 .. 16 * i] = field[15..0]
    else env[32 * i + 31 .. 32 * i] = field
  };
  if stride == 2 then x87_load_pointers16(env[111..0])
  else x87_load_pointers(env);
  if regs then foreach (i from 0 to 7) {
    let pos = stride * 7 + 10 * i;
    let lo : qword = read_mem(x87_field_addr(m, asz, pos, 8, Seg_Read));
    let hi : word = read_mem(x87_field_addr(m, asz, pos + 8, 2, Seg_Read));
    x87_ST[x87_physical(i)] = hi @ lo
  };
  x87_set_cw(env[15..0])
}

// =========================================================================
// D9: FLD/FST/FSTP/FLDENV/FLDCW/FNSTENV/FNSTCW (f32 mem) or misc register ops
// =========================================================================

val dispatch_x87_d9 : (byte, RM, Prefixes) -> unit
function dispatch_x87_d9(modrm, operand, pfx) = {
  let reg : range(0, 7) = unsigned(modrm[5..3]);
  let sti : int = unsigned(modrm[2..0]);
  match operand {
    RM_mem(m) => {
      match reg {
        0 => x87_load(__f80_from_f32(v(m))),
        1 => raise_UD(),
        2 => v(m) = x87_store_result(__f80_to_f32(x87_operand(0))),
        3 => { v(m) = x87_store_result(__f80_to_f32(x87_operand(0))); let _ = x87_pop() },
        // FLDENV and FNSTENV use the 14-byte environment for a 16-bit
        // operand size, the 28-byte one otherwise (SDM Vol.1 §8.1.10;
        // in 64-bit mode REX.W selects the latter over 66h).
        4 => x87_load_image(m, pfx, false),
        5 => x87_set_cw(v(m)),
        // FNSTENV stores the environment, "then masks all floating-point
        // exceptions" (SDM FSTENV/FNSTENV), the rest of FCW unchanged
        6 => {
          x87_save_image(m, pfx, false);
          x87_cw = x87_cw | 0x003F;
          x87_update_es()
        },
        7 => v(m) = x87_cw,
      }
    },
    RM_reg(_) => {
      let modrm_val : range(0, 255) = unsigned(modrm);
      match reg {
        0 => x87_load(x87_operand(sti)),
        // FXCH ST(i).  An empty register reads as the indefinite: the
        // masked response is to "Load empty registers with the QNaN
        // floating-point indefinite value, then perform the exchange"
        // (SDM Vol.1 Table 8-10, p.8-27; APM Vol.1 Table 6-21, p.335).
        1 => {
          let v0 : fp80 = x87_operand(0);
          let vi : fp80 = x87_operand(sti);
          x87_write_st(0, vi);
          x87_write_st(sti, v0)
        },
        2 => if sti == 0 then () else raise_UD(),  // FNOP
        // D9 D8+i: FSTP without a stack-underflow exception (SDM Vol.3B,
        // "Obsolete Instructions and Undefined Opcodes"). An empty ST(0)
        // skips the store, preserving the destination's value and tag;
        // the pop still happens. Unlike FSTP, it never substitutes a NaN.
        3 => {
          let tag : bits(2) = (x87_tw >> (2 * x87_physical(0)))[1..0];
          if tag != 0b11 then x87_write_st(sti, x87_read_st(0));
          let _ = x87_pop()
        },
        _ => {
          // D9 E0-FF: misc operations encoded by full ModR/M
          match modrm_val {
            // FCHS
            224 => x87_write_result(0, __f80_chs(x87_operand(0))),
            // FABS
            225 => x87_write_result(0, __f80_abs(x87_operand(0))),
            // FTST
            228 => x87_set_sw_cc(fp_compare(x87_compare_operand(0), __f80_zero()), false),
            // FXAM — examine ST(0), set C3/C2/C0 for class, C1 for sign.
            // Empty is the register's tag, not a property of its contents;
            // C1 is the sign bit whether the register is empty or full.
            229 => {
              let val80 : fp80 = x87_read_st(0);
              // SDM Table 3-44. With nonzero exponent and J clear
              // the format is unsupported, even at exponent 7FFFh.
              // Every nonzero significand at exponent 0 is denormal
              // for FXAM, including a pseudo-denormal (J set).
              let empty = bool_to_bit(x87_is_empty(0));
              let exp_zero = is_zero(val80[78..64]);
              let exp_full = is_zero(~(val80[78..64]));
              let j = val80[63];
              let fraction = is_nonzero(val80[62..0]);
              let denormal = exp_zero & (j | fraction);
              let normal_or_inf = ~(exp_zero) & j & ~(exp_full & fraction);
              x87_sw[14] = empty | exp_zero;
              x87_sw[10] = ~(empty) & (denormal | normal_or_inf);
              x87_sw[9] = val80[79];
              x87_sw[8] = empty | (exp_full & j)
            },
            // FLD1
            232 => x87_load(__f80_one()),
            // FLDL2T
            233 => x87_load(__f80_log2_10()),
            // FLDL2E
            234 => x87_load(__f80_log2_e()),
            // FLDPI
            235 => x87_load(__f80_pi()),
            // FLDLG2
            236 => x87_load(__f80_log10_2()),
            // FLDLN2
            237 => x87_load(__f80_ln_2()),
            // FLDZ
            238 => x87_load(__f80_zero()),
            // F2XM1
            240 => x87_write_result(0, __f80_2xm1(x87_operand(0))),
            // FYL2X — ST(1) * log2(ST(0)), pop
            241 => {
              let result = __f80_yl2x(x87_operand(1), x87_operand(0));
              x87_write_result(1, result);
              let _ = x87_pop()
            },
            // FPTAN normally pushes 1.0. A NaN result, including the
            // indefinite, is placed in both result registers.
            242 => match x87_trig_source(true) {
              Some(x) => {
                let result = __f80_tan(x);
                x87_write_result(0, result);
                x87_push(if x87_stack_faulted then x87_indefinite
                         else blend(__f80_one(), result, x87_nan_result(result)))
              },
              None() => (),
            },
            // FPATAN — atan2(ST(1), ST(0)), pop
            243 => {
              let result = __f80_atan2(x87_operand(1), x87_operand(0));
              x87_write_result(1, result);
              let _ = x87_pop()
            },
            // FXTRACT — split into exponent + significand
            244 => {
              let val80 = x87_operand(0);
              x87_check_push();
              x87_write_result(0, __f80_extract_exponent(val80));
              x87_push(if x87_stack_faulted then x87_indefinite
                       else __f80_extract_significand(val80))
            },
            // FPREM1
            245 => x87_partial_remainder(true),
            // FDECSTP
            246 => x87_dec_top(),
            // FINCSTP
            247 => x87_inc_top(),
            // FPREM
            248 => x87_partial_remainder(false),
            // FYL2XP1 — ST(1) * log2(ST(0) + 1), pop
            249 => {
              let result = __f80_yl2xp1(x87_operand(1), x87_operand(0));
              x87_write_result(1, result);
              let _ = x87_pop()
            },
            // FSQRT
            250 => x87_write_result(0, fp_sqrt(x87_operand(0))),
            // FSINCOS — sin in ST(0), push cos
            251 => match x87_trig_source(true) {
              Some(src) => {
                let result = __f80_sincos(src);
                x87_write_result(0, result[159..80]);
                x87_push(if x87_stack_faulted then x87_indefinite else result[79..0])
              },
              None() => (),
            },
            // FRNDINT
            252 => x87_write_result(0, __f80_round(x87_operand(0))),
            // FSCALE
            253 => x87_write_result(0, __f80_scale(x87_operand(0), x87_operand(1))),
            // FSIN
            254 => match x87_trig_source(false) {
              Some(x) => x87_write_result(0, __f80_sin(x)),
              None() => (),
            },
            // FCOS
            255 => match x87_trig_source(false) {
              Some(x) => x87_write_result(0, __f80_cos(x)),
              None() => (),
            },
            _   => raise_UD(),
          }
        },
      }
    },
  }
}

// =========================================================================
// DA: FIADD/FIMUL/FICOM/FICOMP/FISUB/FISUBR/FIDIV/FIDIVR (i32 mem) or FCMOVcc
// =========================================================================

val dispatch_x87_da : (byte, RM, Prefixes) -> unit
function dispatch_x87_da(modrm, src, _) = {
  let reg : range(0, 7) = unsigned(modrm[5..3]);
  let sti : int = unsigned(modrm[2..0]);
  match src {
    RM_mem(m) => x87_mem_op(reg, __f80_from_int32(v(m))),
    RM_reg(_) => {
      match reg {
        0 => x87_fcmov(sti, CF),        // FCMOVB
        1 => x87_fcmov(sti, ZF),        // FCMOVE
        2 => x87_fcmov(sti, CF | ZF),   // FCMOVBE
        3 => x87_fcmov(sti, PF),        // FCMOVU
        // FUCOMPP
        5 => {
          if sti == 1 then {
            x87_set_sw_cc(fp_compare(x87_compare_operand(0), x87_compare_operand(1)), true);
            let _ = x87_pop();
            let _ = x87_pop()
          } else {
            raise_UD()
          }
        },
        _ => raise_UD(),
      }
    },
  }
}

// =========================================================================
// DB: FILD/FISTTP/FIST/FISTP (i32 mem) / FLD/FSTP (f80) or FCMOVcc/FCOMI/FUCOMI
// =========================================================================

val dispatch_x87_db : (byte, RM, Prefixes) -> unit
function dispatch_x87_db(modrm, operand, pfx) = {
  let reg : range(0, 7) = unsigned(modrm[5..3]);
  let sti : int = unsigned(modrm[2..0]);
  match operand {
    RM_mem(m) => {
      match reg {
        0 => x87_load(__f80_from_int32(v(m))),
        1 => { v(m) = x87_store_result(__f80_to_int32_trunc(x87_operand(0))); let _ = x87_pop() },
        2 => v(m) = x87_store_result(__f80_to_int32(x87_operand(0))),
        3 => { v(m) = x87_store_result(__f80_to_int32(x87_operand(0))); let _ = x87_pop() },
        4 => raise_UD(),
        5 => x87_load(x87_read80(m, pfx)),
        6 => raise_UD(),
        7 => { x87_store80(m, pfx, x87_operand(0)); let _ = x87_pop() },
      }
    },
    RM_reg(_) => {
      let modrm_val : range(0, 255) = unsigned(modrm);
      match reg {
        0 => x87_fcmov(sti, ~(CF)),           // FCMOVNB
        1 => x87_fcmov(sti, ~(ZF)),           // FCMOVNE
        2 => x87_fcmov(sti, ~(CF) & ~(ZF)),   // FCMOVNBE
        3 => x87_fcmov(sti, ~(PF)),           // FCMOVNU
        // Obsolete controls, FNCLEX and FNINIT
        4 => {
          // SDM Vol.3B, "Obsolete Instructions and Undefined Opcodes":
          // FENI, FDISI and FSETPM act as integer NOPs, preserving all
          // x87 state (including the condition codes and exception flags).
          if modrm_val == 224 | modrm_val == 225 | modrm_val == 228 then {
            ()
          } else if modrm_val == 226 then {
            var sw : word = x87_sw;
            sw[7 .. 0] = 0x00;
            sw[15] = 0b0;
            x87_sw = sw
          // FNINIT
          } else if modrm_val == 227 then {
            x87_init_env()
          } else {
            raise_UD()
          }
        },
        5 => x87_compare_eflags(sti, true),
        6 => x87_compare_eflags(sti, false),
        7 => raise_UD(),
      }
    },
  }
}

// =========================================================================
// DC: FADD/FMUL/FCOM/FCOMP/FSUB/FSUBR/FDIV/FDIVR (f64 mem or ST(i),ST(0))
// =========================================================================

val dispatch_x87_dc : (byte, RM, Prefixes) -> unit
function dispatch_x87_dc(modrm, src, _) = {
  let reg : range(0, 7) = unsigned(modrm[5..3]);
  let sti : int = unsigned(modrm[2..0]);
  match src {
    RM_mem(m) => x87_mem_op(reg, __f80_from_f64(v(m))),
    RM_reg(_) => {
      // Note: SUB/SUBR and DIV/DIVR are swapped vs D8
      match reg {
        0 => x87_write_result(sti, fp_add(x87_operand(sti), x87_operand(0))),
        1 => x87_write_result(sti, fp_mul(x87_operand(sti), x87_operand(0))),
        2 => raise_UD(),
        3 => raise_UD(),
        4 => x87_write_result(sti, fp_sub(x87_operand(0), x87_operand(sti))),
        5 => x87_write_result(sti, fp_sub(x87_operand(sti), x87_operand(0))),
        6 => x87_write_result(sti, fp_div(x87_operand(0), x87_operand(sti))),
        7 => x87_write_result(sti, fp_div(x87_operand(sti), x87_operand(0))),
      }
    },
  }
}

// =========================================================================
// DD: FLD/FISTTP/FST/FSTP (f64 mem) / FRSTOR/FNSAVE/FNSTSW or FFREE/FUCOM/FUCOMP
// =========================================================================

val dispatch_x87_dd : (byte, RM, Prefixes) -> unit
function dispatch_x87_dd(modrm, operand, pfx) = {
  let reg : range(0, 7) = unsigned(modrm[5..3]);
  let sti : int = unsigned(modrm[2..0]);
  match operand {
    RM_mem(m) => {
      match reg {
        0 => x87_load(__f80_from_f64(v(m))),
        1 => { v(m) = x87_store_result(__f80_to_int64_trunc(x87_operand(0))); let _ = x87_pop() },
        2 => v(m) = x87_store_result(__f80_to_f64(x87_operand(0))),
        3 => { v(m) = x87_store_result(__f80_to_f64(x87_operand(0))); let _ = x87_pop() },
        // FRSTOR and FNSAVE: the environment (14 bytes for a 16-bit
        // operand size, 28 otherwise), then the registers.
        4 => x87_load_image(m, pfx, true),
        5 => raise_UD(),
        // Reinitialize only after a successful save.
        6 => { x87_save_image(m, pfx, true); x87_init_env() },
        7 => v(m) = x87_sw,
      }
    },
    RM_reg(_) => {
      match reg {
        0 => x87_free(sti),
        1 => raise_UD(),
        2 => x87_write_st(sti, x87_operand(0)),
        3 => { x87_write_st(sti, x87_operand(0)); let _ = x87_pop() },
        4 => x87_set_sw_cc(fp_compare(x87_compare_operand(0), x87_compare_operand(sti)), true),
        5 => {
          x87_set_sw_cc(fp_compare(x87_compare_operand(0), x87_compare_operand(sti)), true);
          let _ = x87_pop()
        },
        6 => raise_UD(),
        7 => raise_UD(),
      }
    },
  }
}

// =========================================================================
// DE: FIADD/FIMUL/FICOM/FICOMP/FISUB/FISUBR/FIDIV/FIDIVR (i16 mem) or FADDP/etc
// =========================================================================

val dispatch_x87_de : (byte, RM, Prefixes) -> unit
function dispatch_x87_de(modrm, src, _) = {
  let reg : range(0, 7) = unsigned(modrm[5..3]);
  let sti : int = unsigned(modrm[2..0]);
  match src {
    RM_mem(m) => x87_mem_op(reg, __f80_from_int16(v(m))),
    RM_reg(_) => {
      let modrm_val : range(0, 255) = unsigned(modrm);
      // Note: SUB/SUBR and DIV/DIVR swapped vs DA
      match reg {
        0 => {
          let result = fp_add(x87_operand(sti), x87_operand(0));
          x87_write_result(sti, result);
          let _ = x87_pop()
        },
        1 => {
          let result = fp_mul(x87_operand(sti), x87_operand(0));
          x87_write_result(sti, result);
          let _ = x87_pop()
        },
        2 => raise_UD(),
        // DE D9: FCOMPP — compare ST(0) with ST(1), pop twice; the other
        // DE D8+i encodings are reserved
        3 => {
          if modrm_val == 217 then {
            x87_set_sw_cc(fp_compare(x87_compare_operand(0), x87_compare_operand(1)), false);
            let _ = x87_pop();
            let _ = x87_pop()
          } else {
            raise_UD()
          }
        },
        // FSUBRP — ST(i) = ST(0) - ST(i), pop
        4 => {
          let result = fp_sub(x87_operand(0), x87_operand(sti));
          x87_write_result(sti, result);
          let _ = x87_pop()
        },
        // FSUBP — ST(i) = ST(i) - ST(0), pop
        5 => {
          let result = fp_sub(x87_operand(sti), x87_operand(0));
          x87_write_result(sti, result);
          let _ = x87_pop()
        },
        // FDIVRP — ST(i) = ST(0) / ST(i), pop
        6 => {
          let result = fp_div(x87_operand(0), x87_operand(sti));
          x87_write_result(sti, result);
          let _ = x87_pop()
        },
        // FDIVP — ST(i) = ST(i) / ST(0), pop
        7 => {
          let result = fp_div(x87_operand(sti), x87_operand(0));
          x87_write_result(sti, result);
          let _ = x87_pop()
        },
      }
    },
  }
}

// =========================================================================
// DF: FILD/FISTTP/FIST/FISTP (i16/i64 mem) / FBLD/FBSTP or FNSTSW AX/FUCOMIP/FCOMIP
// =========================================================================

val dispatch_x87_df : (byte, RM, Prefixes) -> unit
function dispatch_x87_df(modrm, operand, pfx) = {
  let reg : range(0, 7) = unsigned(modrm[5..3]);
  let sti : int = unsigned(modrm[2..0]);
  match operand {
    RM_mem(m) => {
      match reg {
        0 => x87_load(__f80_from_int16(v(m))),
        1 => { v(m) = x87_store_result(__f80_to_int16_trunc(x87_operand(0))); let _ = x87_pop() },
        2 => v(m) = x87_store_result(__f80_to_int16(x87_operand(0))),
        3 => { v(m) = x87_store_result(__f80_to_int16(x87_operand(0))); let _ = x87_pop() },
        4 => x87_load(__f80_from_bcd(x87_read80(m, pfx))),
        5 => x87_load(__f80_from_int64(v(m))),
        // FBSTP: a masked underflow stores the BCD indefinite.
        6 => {
          let src = x87_operand(0);
          let x = if x87_stack_faulted then x87_indefinite else __f80_to_bcd(src);
          x87_store80(m, pfx, x87_store_result(x));
          let _ = x87_pop()
        },
        7 => { v(m) = x87_store_result(__f80_to_int64(x87_operand(0))); let _ = x87_pop() },
      }
    },
    RM_reg(_) => {
      let modrm_val : range(0, 255) = unsigned(modrm);
      match reg {
        // DF C0+i: FFREEP, free the original ST(i), then pop ST(0).
        // Neither step consumes a floating-point operand or checks its tag.
        0 => { x87_free(sti); let _ = x87_pop() },
        // FNSTSW AX
        4 => {
          if modrm_val == 224 then {
            v(RAX) = x87_sw
          } else {
            raise_UD()
          }
        },
        // FUCOMIP — unordered compare, set RFLAGS, pop
        5 => {
          x87_compare_eflags(sti, true);
          let _ = x87_pop()
        },
        // FCOMIP — compare, set RFLAGS, pop
        6 => {
          x87_compare_eflags(sti, false);
          let _ = x87_pop()
        },
        _ => raise_UD(),
      }
    },
  }
}

// All control instructions preserve the last-instruction pointers and
// opcode (SDM Vol.1 §8.1.8, §8.3.11). Only the non-waiting ones may
// execute with #MF pending. The obsolete FENI, FDISI and FSETPM are
// non-waiting NOPs on both Zen 4 and Emerald Rapids. FNOP does wait.
enum X87Class = { X87_Operation, X87_Control, X87_NoWait }
val x87_class : (byte, byte) -> X87Class
function x87_class(opcode, modrm) = {
  let mem = modrm[7..6] != 0b11;
  let reg : range(0, 7) = unsigned(modrm[5..3]);
  match opcode {
    0xD9 if mem & reg >= 6 => X87_NoWait,       // FNSTENV, FNSTCW
    0xDD if mem & reg >= 6 => X87_NoWait,       // FNSAVE, FNSTSW
    0xDB if modrm >=_u 0xE0 & modrm <=_u 0xE4 => X87_NoWait, // FNCLEX, FNINIT, NOPs
    0xDF if modrm == 0xE0 => X87_NoWait,        // FNSTSW AX
    0xD9 if mem & reg >= 4 => X87_Control,      // FLDENV, FLDCW
    0xDD if mem & reg == 4 => X87_Control,      // FRSTOR
    _ => X87_Operation,
  }
}

// FNOP, FDECSTP, FINCSTP, FFREE and FFREEP, which one manual makes control
// instructions and the other not.  The SDM lists FINCSTP, FDECSTP, FFREE
// and FNOP among the "x87 FPU Control Instructions" (Vol.1 §8.3.11
// p.8-23), whose pointers are those of "the last non-control instruction
// executed" (§8.1.8), and DF C0+i "behaves the same as FFREE ... with the
// addition of an x87 stack POP" (Vol.3B §25.18.9 p.25-15).  The APM puts
// them under "Stack Management" and "No Operation" (Vol.1 §6.4.7-6.4.8
// p.322-323), outside the "Control" instructions (§6.4.9) that §6.2.5
// exempts. AMD records their opcode and instruction pointer like those
// of any other non-control instruction. Keep the Intel case separate.
val x87_stack_control : (byte, byte) -> bool
function x87_stack_control(opcode, modrm) =
  if vendor == Vendor_AMD then false
  else match unsigned(opcode) {
    217 => modrm == 0xD0 | modrm == 0xF6 | modrm == 0xF7,  // FNOP, FDECSTP, FINCSTP
    221 => modrm[7..3] == 0b11000,                        // FFREE
    223 => modrm[7..3] == 0b11000,                        // FFREEP
    _ => false,
  }

// Record the last non-control x87 instruction (SDM Vol.1 §8.1.8-8.1.9,
// APM Vol.1 §6.2.5). FIP points to the first prefix. The legacy FNSAVE
// image on AMD includes CS and the operand selector even in 64-bit mode.
// x87_saved_selector zeroes them if FCS_FDS_DEPRECATION is set.
//
// FOP takes the low three bits of the first opcode byte, then the ModR/M
// byte, as encoded. AMD records it for every non-control instruction,
// Intel only on an unmasked exception. FDP_EXCPTN_ONLY similarly limits
// updates of the data pointer. With no memory operand the data pointer
// is implementation dependent (APM Vol.2 §11.4.3 p.349). AMD retains it
// along with the data selector. In VM86 Emerald Rapids retains both
// for register operations. A memory operation always records its
// selector even if FDP_EXCPTN_ONLY preserves the previous offset.
val x87_record_last : (byte, byte, RM, bool) -> unit
function x87_record_last(opcode, modrm, operand, unmasked) = {
  let amd = vendor == Vendor_AMD;
  let selectors = amd | cur_mode != LongMode;
  x87_fip = insn_start;
  x87_fcs = if selectors then SegReg[CS] else undefined;
  if amd | unmasked then x87_fop = opcode[2..0] @ modrm;
  match operand {
    RM_mem(m) => if ~(has_fdp_excptn_only) | unmasked then {
      x87_fdp = fixup_addr(m.addr);
      x87_fds = if selectors then SegReg[m.seg] else undefined
    } else if x87_real_env() then x87_fds = SegReg[m.seg],
    RM_reg(_) => if ~(amd | x87_real_env()) then {
      x87_fdp = undefined;
      x87_fds = undefined
    },
  }
}

// The pointers and opcode after FNOP, FDECSTP, FINCSTP, FFREE or FFREEP
// (x87_stack_control).
val x87_forget_last : unit -> unit
function x87_forget_last() = {
  x87_fip = undefined;
  x87_fcs = undefined;
  x87_fop = undefined;
  x87_fdp = undefined;
  x87_fds = undefined
}

// =========================================================================
// Main x87 dispatcher: takes the opcode byte (D8-DF)
// =========================================================================

// The encodings of D8-DF that are no x87 instruction, on which the
// dispatchers above raise #UD: the ones the APM marks "invalid" (Vol.3
// Table A-15) and the SDM leaves blank (Vol.2D Tables A-7 to A-22: "All
// blanks in opcode maps are reserved and must not be used"), once
// dispatch_x87 has mapped the aliases of FCOM, FCOMP, FXCH and FSTP onto
// their encodings.  With a memory operand D9 /1, DB /4 and /6 and DD /5;
// with a register operand D9 D1-D7, E2, E3, E6, E7 and EF, DA E0-E8 and
// EA-FF, DB E5-E7 and F8-FF, DD F0-FF, DE D8 and DA-DF, DF E1-E7 and
// F8-FF. FISTTP additionally requires SSE3 (SDM Vol.2A pp.3-350–351,
// APM Vol.5 pp.261–262). Only memory forms use /1 for FISTTP.
val x87_undefined : (byte, byte) -> bool
function x87_undefined(opcode, modrm) = {
  let reg : range(0, 7) = unsigned(modrm[5..3]);
  let m : range(0, 255) = unsigned(modrm);
  if modrm[7..6] != 0b11 then
    opcode == 0xD9 & reg == 1 | opcode == 0xDB & (reg == 4 | reg == 6)
    | opcode == 0xDD & reg == 5
    | ~(has_sse3) & reg == 1 & (opcode == 0xDB | opcode == 0xDD | opcode == 0xDF)
  else match opcode {
    0xD9 => (209 <= m & m <= 215) | m == 226 | m == 227 | m == 230 | m == 231 | m == 239,
    0xDA => reg >= 4 & m != 233,
    0xDB => (229 <= m & m <= 231) | reg == 7,
    0xDD => reg >= 6,
    0xDE => reg == 3 & m != 217,
    0xDF => reg == 4 & m != 224 | reg == 7,
    _ => false,
  }
}

// On Zen 4 an address fault precedes even an unmasked x87 exception
// that suppresses a numerical store. Emerald Rapids omits the access
// in that case. Check the entire destination before reading ST(0) on
// AMD, after checking for an exception pending from a prior operation.
val x87_check_store_address : (byte, byte, RM, Prefixes) -> unit
function x87_check_store_address(opcode, modrm, operand, pfx) = match operand {
  RM_reg(_) => (),
  RM_mem(m) => {
    let reg = unsigned(modrm[5..3]);
    let size : int = match opcode {
      0xD9 if reg == 2 | reg == 3 => 4,  // FST(P) m32fp
      0xDD if 1 <= reg & reg <= 3 => 8,  // FISTTP m64int, FST(P) m64fp
      0xDB if 1 <= reg & reg <= 3 => 4,  // FIST, FISTP, FISTTP m32int
      0xDF if 1 <= reg & reg <= 3 => 2,  // FIST, FISTP, FISTTP m16int
      0xDF if reg == 7 => 8,             // FISTP m64int
      0xDB if reg == 7 => 10,            // FSTP m80fp
      0xDF if reg == 6 => 10,            // FBSTP m80bcd
      _ => 0,
    };
    if size == 10 then {
      let hi = next_mem_field(m, get_address_size(pfx), 8);
      check_crossing_pages(seg_linear_write(m, 8), 8, PT_Write);
      check_crossing_pages(seg_linear_write(hi, 2), 2, PT_Write)
    } else if size != 0 then check_crossing_pages(seg_linear_write(m, size), size, PT_Write)
  },
}

val dispatch_x87 : (byte, Prefixes) -> unit
function dispatch_x87(encoded_opcode, pfx) = {
  let encoded_modrm = fetch(1);
  // SDM Vol.3B, "Obsolete Instructions and Undefined Opcodes": these
  // seven register-form groups have the semantics of existing instructions.
  // Normalize both execution and condition-code handling to the canonical
  // encoding. Matching all five high ModR/M bits leaves memory forms and
  // adjacent invalid encodings unchanged. D9 D8+i and DF C0+i have distinct
  // semantics and are handled separately by their dispatchers.
  let (opcode, modrm) : (byte, byte) = match (encoded_opcode, encoded_modrm[7..3]) {
    (0xDC, 0b11010) => (0xD8, encoded_modrm),        // FCOM
    (0xDC, 0b11011) => (0xD8, encoded_modrm),        // FCOMP
    (0xDD, 0b11001) => (0xD9, encoded_modrm),        // FXCH
    (0xDE, 0b11010) => (0xD8, encoded_modrm | 0x08), // FCOMP
    (0xDF, 0b11010) => (0xDD, encoded_modrm | 0x08), // FSTP
    (0xDF, 0b11001) => (0xD9, encoded_modrm),        // FXCH
    (0xDF, 0b11011) => (0xDD, encoded_modrm),        // FSTP
    _ => (encoded_opcode, encoded_modrm),
  };
  // No immediate follows an x87 ModR/M operand. Resolve the displacement
  // once so that the high word of m80 can use a different offset and
  // the saved data pointer still identifies the first byte.
  let operand : RM = match modrm_rm(modrm, pfx) {
    RM_mem(m) => {
      let first = {m with addr = fixup_addr(m.addr)};
      rip_rel_pending = false;
      RM_mem(first)
    },
    reg => reg,
  };
  let op : range(0, 255) = unsigned(opcode);
  // Both Zen 4 and Emerald Rapids check EM and TS on the D8-DF escape
  // before rejecting a reserved subopcode. LOCK is rejected earlier by
  // the main decoder. An invalid form still raises #UD if EM and TS are clear.
  check_cr0_x87();
  if x87_undefined(opcode, modrm) then raise_UD();
  let kind = x87_class(encoded_opcode, encoded_modrm);
  if kind != X87_NoWait then check_pending_x87();
  if vendor == Vendor_AMD then x87_check_store_address(opcode, modrm, operand, pfx);
  // A fault leaves the status word as it was: the stack-fault flags an
  // operand read may have set before a store faults are undone.  An
  // unmasked operand fault ends the instruction with its flags set and no
  // register changed. FLDENV and FRSTOR are exceptions to the rollback
  // rule because a segment fault can leave their loaded FSW visible.
  // An earlier faulting store may have evaluated its conversion.
  let _ = __take_x87_flags();
  let saved_sw = x87_sw;
  x87_stack_faulted = false;
  let completed : bool = try {
    match op {
      216 => dispatch_x87_d8(modrm, operand, pfx),
      217 => dispatch_x87_d9(modrm, operand, pfx),
      218 => dispatch_x87_da(modrm, operand, pfx),
      219 => dispatch_x87_db(modrm, operand, pfx),
      220 => dispatch_x87_dc(modrm, operand, pfx),
      221 => dispatch_x87_dd(modrm, operand, pfx),
      222 => dispatch_x87_de(modrm, operand, pfx),
      223 => dispatch_x87_df(modrm, operand, pfx),
      _   => raise_UD(),
    };
    true
  } catch {
    X87Unmasked() => false,
    e => { if kind == X87_Operation then x87_sw = saved_sw; throw e },
  };
  if completed then x87_finish_cc(opcode, modrm);
  // Numerical exceptions are sticky. A stack fault takes priority and
  // supplies its own C1, even if an extern evaluated an indefinite value.
  let flags = __take_x87_flags();
  let unmasked_flags = is_nonzero(flags[5..0] & ~(x87_cw[5..0]));
  if completed & ~(x87_stack_faulted) then {
    // ES and B are sticky along with the exceptions that set them.
    let summary : word = sign_extend(unmasked_flags) & 0x8080;
    x87_sw = x87_sw | flags | summary
  };
  if x87_stack_control(encoded_opcode, encoded_modrm) then x87_forget_last()
  else if kind == X87_Operation then {
    // Some unmasked exceptions, including precision, commit a result.
    // They still record the opcode and operand address.
    let unmasked = ~(completed) | (~(x87_stack_faulted) & unmasked_flags == bitone);
    x87_record_last(encoded_opcode, encoded_modrm, operand, unmasked)
  };
  x87_mmx_last = false
}
