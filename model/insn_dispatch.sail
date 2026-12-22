// x86-64 — Opcode Dispatch
//
// Central dispatch for 1-byte, 2-byte (0F xx), and 3-byte (0F 38/3A xx)
// opcode maps. Routes to category-specific handlers.

// XCHG — Exchange Register/Memory with Register
val exec_xchg_reg_reg : (gpr_idx, gpr_idx, operand_size) -> unit
function exec_xchg_reg_reg(a, b, os) = {
  let temp = v(os, a);
  v(a) = v(os, b);
  v(b) = temp
}

// IN — Input from Port
val exec_in : (word, operand_size) -> unit
function exec_in(port, os) = {
  note_io_access(port, if os == 64 then 4 else os / 8);
  match os {
    8  => v(RAX) = __port_in8(port),
    16 => v(RAX) = __port_in16(port),
    32 => v(RAX) = __port_in32(port),
    64 => v(RAX) = __port_in32(port)
  }
}

// OUT — Output to Port
val exec_out : (word, operand_size) -> unit
function exec_out(port, os) = {
  note_io_access(port, if os == 64 then 4 else os / 8);
  match os {
    8  => __port_out8(port, v(RAX)),
    16 => __port_out16(port, v(RAX)),
    32 => __port_out32(port, v(RAX)),
    64 => __port_out32(port, v(RAX))
  }
}

// PUSHA/PUSHAD (SDM Vol. 2B pp. 4-526–527). Walk the stack one
// slot at a time so SP can wrap between stores and completed stores
// survive a later fault. Commit SP only at the end. This also gives
// the fifth store the original SP or ESP regardless of stack width.
val exec_pusha : forall 'os, 'os in {16, 32}. int('os) -> unit
function exec_pusha(os) = {
  let 'sas = stack_addr_size();
  var sp = v(sas, RSP);
  foreach (i from 0 to 7) {
    sp = sp - os / 8;
    write_mem(stack_linear(zero_extend(sp), os / 8), v(os, i))
  };
  v(RSP) = sp
}

// POP — Pop a Value from the Stack
val exec_pop_reg : (gpr_idx, {16, 32, 64}) -> unit
function exec_pop_reg(dst, os) = {
  match os {
    16 => v(dst) = pop(16),
    32 => v(dst) = if cur_mode == LongMode then pop(64)[31..0] else pop(32),
    64 => v(dst) = pop(64),
  }
}

// LOOP/LOOPcc — Loop According to ECX Counter
enum LoopVariant = { LOOP_always, LOOP_e, LOOP_ne }

// os is the operand size of the near branch (opsize_forced64), which
// truncates the target: "IF OperandSize = 16 THEN tempEIP := tempEIP AND
// 0000FFFFH" (SDM Vol.2A LOOP/LOOPcc).
val exec_loop : (byte, LoopVariant, address_size, {16, 32, 64}) -> unit
function exec_loop(rel8, variant, asz, os) = {
  let count = v(asz, RCX) - 1;
  let count_nonzero : bool = count != zeros();
  let take_branch : bool = match variant {
    LOOP_always => count_nonzero,
    LOOP_e      => if count_nonzero then ZF == 0b1 else false,
    LOOP_ne     => if count_nonzero then ZF == 0b0 else false,
  };
  if take_branch then branch_near(relative_target(os, sign_extend(rel8)));
  v(RCX) = count
}

// Map rows 00-3F to ALU operation. Each operation occupies 8 opcodes.
val opcode_to_alu : range(0, 63) -> ALUOp
function opcode_to_alu(op) = {
  let row : range(0, 7) = unsigned(to_bits_truncate(3, op / 8));
  match row {
    0 => ALU_ADD,
    1 => ALU_OR,
    2 => ALU_ADC,
    3 => ALU_SBB,
    4 => ALU_AND,
    5 => ALU_SUB,
    6 => ALU_XOR,
    7 => ALU_CMP,
  }
}

// ALU dispatch for opcodes 00-3F (columns 0-5).
val dispatch_alu_opcode : (range(0, 63), Prefixes) -> unit
function dispatch_alu_opcode(op, pfx) = {
  let alu_op = opcode_to_alu(op);
  let col : range(0, 7) = op % 8;
  // Check LOCK after fetching the complete address or immediate.
  // Only columns 0 and 1 can write a memory operand.
  match col {
    // OP r/m8, r8
    0 => {
      let (reg, dest) = fetch_modrm(pfx);
      check_lock_rm(pfx, dest, alu_op == ALU_CMP);
      exec_alu_rm_reg(alu_op, dest, reg, 8)
    },
    // OP r/m, r (word/dword/qword)
    1 => {
      let os = opsize(pfx);
      let (reg, dest) = fetch_modrm(pfx);
      check_lock_rm(pfx, dest, alu_op == ALU_CMP);
      exec_alu_rm_reg(alu_op, dest, reg, os)
    },
    // OP r8, r/m8
    2 => {
      let (reg, src) = fetch_modrm(pfx);
      if pfx.has_lock then raise_UD();
      exec_alu_reg_rm(alu_op, reg, src, 8)
    },
    // OP r, r/m (word/dword/qword)
    3 => {
      let os = opsize(pfx);
      let (reg, src) = fetch_modrm(pfx);
      if pfx.has_lock then raise_UD();
      exec_alu_reg_rm(alu_op, reg, src, os)
    },
    // OP AL, imm8
    4 => {
      let imm : byte = fetch(1);
      if pfx.has_lock then raise_UD();
      exec_alu_acc_imm(alu_op, imm, 8, pfx)
    },
    // OP rAX, imm (Iz: 16 or 32 bit, sign-extended)
    5 => {
      let os = opsize(pfx);
      let imm : qword = sign_extend(fetch(if os == 16 then 2 else 4));
      if pfx.has_lock then raise_UD();
      exec_alu_acc_imm(alu_op, imm[(os - 1) .. 0], os, pfx)
    },
    _ => raise_UD(),  // unreachable
  }
}

// =========================================================================
// String Operations (MOVS, STOS, LODS, SCAS, CMPS, INS, OUTS, REP)
// =========================================================================

// INS — Input from port DX to ES:[RDI]
val exec_ins : (operand_size, address_size) -> unit
function exec_ins(os_in, asz) = {
  // SDM: INS only supports 8/16/32-bit I/O; REX.W is ignored.
  let os : {8, 16, 32} = if os_in == 64 then 32 else os_in;
  let port : word = v(RDX);
  let off : qword = zero_extend(v(asz, RDI));
  // INS destination is always ES:DI (not overridable).
  let dst : MemRef = struct { seg = ES, addr = off };
  note_io_access(port, os / 8);
  // A port read can precede a fault on the store (SDM Vol. 2A
  // pp. 3-465–466). Check alignment on the linear memory address.
  let data : dword = match os {
    8  => zero_extend(__port_in8(port)),
    16 => zero_extend(__port_in16(port)),
    32 => __port_in32(port),
  };
  let addr = seg_linear_write(dst, os / 8);
  check_operand_ac(addr, to_bits(4, os / 8 - 1));
  write_mem_linear(addr, data[os - 1 .. 0]);
  let step = (1 - 2 * unsigned(DF)) * (os / 8);
  v(RDI) = (off + step)[asz - 1 .. 0]
}

// OUTS — Output from DS:[RSI] to port DX
// SDM Vol.2B §OUTS: Source is DS:(E)SI, DS segment may be overridden.
val exec_outs : (operand_size, address_size, Prefixes) -> unit
function exec_outs(os_in, asz, pfx) = {
  // SDM: OUTS only supports 8/16/32-bit I/O; REX.W is ignored.
  let os : {8, 16, 32} = if os_in == 64 then 32 else os_in;
  let port : word = v(RDX);
  let off : qword = zero_extend(v(asz, RSI));
  let src_seg : segreg_idx = match pfx.seg_override {
    Some(s) => s,
    None()  => DS,
  };
  let src : MemRef = struct { seg = src_seg, addr = off };
  note_io_access(port, os / 8);
  // OUTS checks the source before writing the port (APM Vol. 3 p. 279).
  let addr = seg_linear(src, os / 8);
  check_operand_ac(addr, to_bits(4, os / 8 - 1));
  match os {
    8  => __port_out8(port,  read_mem_data(addr)),
    16 => __port_out16(port, read_mem_data(addr)),
    32 => __port_out32(port, read_mem_data(addr)),
  };
  let step = (1 - 2 * unsigned(DF)) * (os / 8);
  v(RSI) = (off + step)[asz - 1 .. 0]
}

val exec_movs : (operand_size, address_size, Prefixes) -> unit
function exec_movs(os, asz, pfx) = {
  let src_off : qword = zero_extend(v(asz, RSI));
  let dst_off : qword = zero_extend(v(asz, RDI));
  // MOVS source is DS:SI (overridable), destination is always ES:DI.
  let src_seg : segreg_idx = match pfx.seg_override {
    Some(s) => s,
    None()  => DS,
  };
  let src : MemRef = struct { seg = src_seg, addr = src_off };
  let dst : MemRef = struct { seg = ES, addr = dst_off };
  v(dst) = v(os, src);
  let step = (1 - 2 * unsigned(DF)) * (os / 8);
  v(RSI) = (src_off + step)[asz - 1 .. 0];
  v(RDI) = (dst_off + step)[asz - 1 .. 0];
}

val exec_stos : (operand_size, address_size) -> unit
function exec_stos(os, asz) = {
  let off : qword = zero_extend(v(asz, RDI));
  // STOS destination is always ES:DI (not overridable).
  let dst : MemRef = struct { seg = ES, addr = off };
  v(dst) = v(os, RAX);
  let step = (1 - 2 * unsigned(DF)) * (os / 8);
  v(RDI) = (off + step)[asz - 1 .. 0]
}

val exec_lods : (operand_size, address_size, Prefixes) -> unit
function exec_lods(os, asz, pfx) = {
  let off : qword = zero_extend(v(asz, RSI));
  // LODS source is DS:SI (overridable).
  let src_seg : segreg_idx = match pfx.seg_override {
    Some(s) => s,
    None()  => DS,
  };
  let src : MemRef = struct { seg = src_seg, addr = off };
  v(RAX) = v(os, src);
  let step = (1 - 2 * unsigned(DF)) * (os / 8);
  v(RSI) = (off + step)[asz - 1 .. 0]
}

val exec_scas : (operand_size, address_size) -> unit
function exec_scas(os, asz) = {
  let off : qword = zero_extend(v(asz, RDI));
  // SCAS destination is always ES:DI (not overridable).
  let dst : MemRef = struct { seg = ES, addr = off };
  let a = v(os, RAX);
  let b = v(os, dst);
  update_flags_sub(a - b, a, b);
  let step = (1 - 2 * unsigned(DF)) * (os / 8);
  v(RDI) = (off + step)[asz - 1 .. 0]
}

val exec_cmps : (operand_size, address_size, Prefixes) -> unit
function exec_cmps(os, asz, pfx) = {
  let src_off : qword = zero_extend(v(asz, RSI));
  let dst_off : qword = zero_extend(v(asz, RDI));
  // CMPS source is DS:SI (overridable), destination is ES:DI.
  let src_seg : segreg_idx = match pfx.seg_override {
    Some(s) => s,
    None()  => DS,
  };
  let src : MemRef = struct { seg = src_seg, addr = src_off };
  let dst : MemRef = struct { seg = ES, addr = dst_off };
  // When both loads fault, Zen 4 and Emerald Rapids report ES:DI
  // first except for REPE CMPSB on Zen 4 (repe_cmpsb_source_first).
  // The subtraction order is always source minus destination (SDM
  // Vol. 2A p. 3-182).
  let (a, b) = if vendor == Vendor_AMD & pfx.has_rep & os == 8 & repe_cmpsb_source_first then {
    let a = v(os, src);
    (a, v(os, dst))
  } else {
    let b = v(os, dst);
    (v(os, src), b)
  };
  update_flags_sub(a - b, a, b);
  let step = (1 - 2 * unsigned(DF)) * (os / 8);
  v(RSI) = (src_off + step)[asz - 1 .. 0];
  v(RDI) = (dst_off + step)[asz - 1 .. 0]
}

enum RepPrefix = { REP_none, REP_rep, REP_repe, REP_repne }

// SDM Vol.2A 2.1.1: F2 and F3 repeat string and I/O instructions.
// The ZF termination conditions apply only to CMPS/SCAS (Vol.1 7.3.9.2).
// What F2 does to MOVS, STOS, LODS, INS and OUTS neither manual says: "The
// REPE/REPZ and REPNE/REPNZ prefixes are used only with the CMPS and SCAS
// instructions" (SDM Vol.1 §7.3.9.2, p.7-19), and REPNE "can only be used
// with the CMPSx and SCASx instructions" (APM Vol.1 §3.5.1.4, p.79).  The
// model repeats them by the count alone, as for F3, on both vendors.
enum StringOp = { STR_movs, STR_stos, STR_lods, STR_cmps, STR_scas, STR_ins, STR_outs }

val exec_rep : (RepPrefix, StringOp, operand_size, address_size, Prefixes) -> unit
function exec_rep(rep, op, os, asz, pfx) = {
  // On a fault Intel restores the original flags (SDM Vol. 2B
  // pp. 4-566, 4-568). Zen 4 saves the flags of the last completed
  // comparison. A fault in the first iteration leaves them untouched.
  rep_keep_flags = vendor == Vendor_AMD & (op == STR_cmps | op == STR_scas);
  // Emerald Rapids zero-extends these registers even on a zero
  // count or a fault on the first access. Zen 4 leaves them alone.
  let clear_high = vendor == Vendor_Intel & cur_mode == LongMode & asz == 32;
  let port_io = op == STR_ins | op == STR_outs;
  if clear_high & ~(port_io) then {
    v(RCX) = v(32, RCX);
    if op == STR_movs then v(RSI) = v(32, RSI);
    if op == STR_movs | op == STR_stos then v(RDI) = v(32, RDI)
  };
  // check_io_access covers the first transfer. Keep checking the
  // bitmap on subsequent transfers (SDM Vol. 1 §20.5.2).
  var first : bool = true;
  while v(asz, RCX) != zeros() do {
    if port_io & ~(first) then check_io_permission(v(RDX), if os == 64 then 4 else os / 8);
    first = false;
    match op {
      STR_movs => exec_movs(os, asz, pfx),
      STR_stos => exec_stos(os, asz),
      STR_lods => exec_lods(os, asz, pfx),
      STR_cmps => exec_cmps(os, asz, pfx),
      STR_scas => exec_scas(os, asz),
      STR_ins  => exec_ins(os, asz),
      STR_outs => exec_outs(os, asz, pfx),
    };
    v(RCX) = v(asz, RCX) - 1;
    if rep == REP_repe  & ZF == 0b0 then return ();
    if rep == REP_repne & ZF == 0b1 then return ();
    // A data breakpoint hit by this iteration, or single-step, is reported
    // after the iteration: the instruction resumes for the remaining count
    // (RIP back at its first byte; SDM Vol.3B §20.3.1.1, §20.3.1.2).  A
    // data breakpoint may wait for later iterations: with fast-string
    // operation "the processor recognizes interrupts and data breakpoints
    // only on boundaries between these groups", whose size is
    // implementation-specific (SDM Vol.1 §7.3.9.3 p.7-19), and "All
    // breakpoint conditions, except certain string operations preceded by
    // a repeat prefix, are exact" (APM Vol.2 §13.1.1.4 p.397).  So whether
    // the group goes on is undefined.
    let group_continues : bool = undefined;
    // With the "monitor trap flag" control, an MTF VM exit follows the
    // first iteration (SDM Vol.3C §26.5.2).
    let mtf : bool = in_vmx_non_root & vmcs.primary_proc_controls[27] == 0b1;
    if (pending_dbp != 0x0 & ~(group_continues) | TF == 0b1 | mtf) & v(asz, RCX) != zeros() then {
      next_rip = Some(insn_start);
      rep_trap_rf = true;
      return ()
    }
  };
  // INS and OUTS also zero-extend ECX on zero-count completion.
  if clear_high & port_io then v(RCX) = v(32, RCX)
}

// =========================================================================
// 2-Byte Opcode Map (0F xx) Dispatch
// =========================================================================

// Opcodes that check LOCK after the second opcode byte. BSF, BSR
// and the count instructions always reject LOCK, but a fault while
// fetching ModR/M, SIB or displacement takes priority.
val defer_lock_2byte : range(0, 255) -> bool
function defer_lock_2byte(op) = match op {
  0  => true,  // 0F 00: Group 6
  2  => true,  // 0F 02: LAR
  3  => true,  // 0F 03: LSL
  32 => altmovcr8_enabled(), // F0 0F 20: MOV from CR8
  34 => altmovcr8_enabled(), // F0 0F 22: MOV to CR8
  171 => true,  // 0F AB: BTS
  176 => true,  // 0F B0: CMPXCHG
  177 => true,  // 0F B1: CMPXCHG
  179 => true,  // 0F B3: BTR
  184 => true,  // F3 0F B8: POPCNT
  186 => true,  // 0F BA: Group 8 (BTS/BTR/BTC imm, not BT)
  187 => true,  // 0F BB: BTC
  188 => true,  // 0F BC: BSF/TZCNT
  189 => true,  // 0F BD: BSR/LZCNT
  192 => true,  // 0F C0: XADD
  193 => true,  // 0F C1: XADD
  199 => true,  // 0F C7: CMPXCHG8B/16B
  _   => false,
}

// What one mandatory prefix lets a legacy-encoded SIMD opcode take in
// ModR/M.rm: nothing (the opcode is undefined with that prefix), only a
// register, only memory, or either.
enum RMForms = { RMF_None, RMF_Reg, RMF_Mem, RMF_Any }

// rm_forms(mp, NP, 66, F3, F2): the entry of an opcode's row for prefix mp.
val rm_forms : (MandatoryPrefix, RMForms, RMForms, RMForms, RMForms) -> RMForms
function rm_forms(mp, np, p66, f3, f2) = match mp {
  MP_NONE => np,
  MP_66   => p66,
  MP_F3   => f3,
  MP_F2   => f2,
}

// The forms of an instruction of a CPUID feature: none on a processor
// without the feature, whose encodings are undefined there.
val with_feature : (bool, RMForms) -> RMForms
function with_feature(present, forms) = if present then forms else RMF_None

// The SIMD opcodes of the 0F map (those dispatch_2byte_sse_fp,
// dispatch_2byte_sse_int and dispatch_mmx implement) by mandatory prefix,
// F2/F3 taking precedence over 66 (get_mandatory_prefix), as the opcode
// tables of the SDM Vol.2 instruction pages give them.  A prefix that an
// opcode's table does not list leaves it undefined (#UD): the MMX forms
// are "NP", which allows no 66, F2 or F3 (SDM Vol.2 §3.1.1.1).  An r/m
// operand the table writes m64, m128 or mem is memory only, and one it
// writes mm, xmm or reg alone a register only.  reg is ModR/M.reg, the
// opcode extension of the 0F 71-73 groups.  Every form is SSE, SSE2 or
// MMX, which an x86-64 processor has, but for the SSE3 ones.
val simd_0f_forms : (range(0, 255), MandatoryPrefix, range(0, 7)) -> RMForms
function simd_0f_forms(op, mp, reg) = match op {
  // MOVUPS, MOVUPD, MOVSS, MOVSD (load and store)
  op if op == 16 | op == 17 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_Any,  RMF_Any),
  // MOVLPS xmm, m64 or MOVHLPS xmm, xmm; MOVLPD xmm, m64; MOVSLDUP; MOVDDUP
  18 => rm_forms(mp, RMF_Any,  RMF_Mem,  with_feature(has_sse3, RMF_Any),
                 with_feature(has_sse3, RMF_Any)),
  // MOVLPS m64, xmm; MOVLPD m64, xmm
  19 => rm_forms(mp, RMF_Mem,  RMF_Mem,  RMF_None, RMF_None),
  // UNPCKLPS, UNPCKLPD; UNPCKHPS, UNPCKHPD
  op if op == 20 | op == 21 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_None, RMF_None),
  // MOVHPS xmm, m64 or MOVLHPS xmm, xmm; MOVHPD xmm, m64; MOVSHDUP
  22 => rm_forms(mp, RMF_Any,  RMF_Mem,  with_feature(has_sse3, RMF_Any), RMF_None),
  // MOVHPS m64, xmm; MOVHPD m64, xmm
  23 => rm_forms(mp, RMF_Mem,  RMF_Mem,  RMF_None, RMF_None),
  // MOVAPS, MOVAPD (load and store)
  op if op == 40 | op == 41 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_None, RMF_None),
  // CVTPI2PS, CVTPI2PD, CVTSI2SS, CVTSI2SD
  42 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_Any,  RMF_Any),
  // MOVNTPS m128, xmm; MOVNTPD m128, xmm; and the SSE4A MOVNTSS mem32, xmm
  // and MOVNTSD mem64, xmm (AMD APM Vol.4), which the SDM leaves undefined
  43 => rm_forms(mp, RMF_Mem,  RMF_Mem,  with_feature(has_sse4a, RMF_Mem),
                 with_feature(has_sse4a, RMF_Mem)),
  // CVT(T)PS2PI, CVT(T)PD2PI, CVT(T)SS2SI, CVT(T)SD2SI
  op if op == 44 | op == 45 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_Any,  RMF_Any),
  // UCOMISS, UCOMISD; COMISS, COMISD
  op if op == 46 | op == 47 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_None, RMF_None),
  // MOVMSKPS reg, xmm; MOVMSKPD reg, xmm
  80 => rm_forms(mp, RMF_Reg,  RMF_Reg,  RMF_None, RMF_None),
  // SQRTPS, SQRTPD, SQRTSS, SQRTSD
  81 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_Any,  RMF_Any),
  // RSQRTPS, RSQRTSS; RCPPS, RCPSS
  op if op == 82 | op == 83 => rm_forms(mp, RMF_Any,  RMF_None, RMF_Any,  RMF_None),
  // ANDPS/PD, ANDNPS/PD, ORPS/PD, XORPS/PD
  op if 84 <= op & op <= 87 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_None, RMF_None),
  // ADD, MUL, CVTPS2PD/CVTPD2PS/CVTSS2SD/CVTSD2SS (PS, PD, SS, SD)
  op if 88 <= op & op <= 90 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_Any,  RMF_Any),
  // CVTDQ2PS, CVTPS2DQ, CVTTPS2DQ
  91 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_Any,  RMF_None),
  // SUB, MIN, DIV, MAX (PS, PD, SS, SD)
  op if 92 <= op & op <= 95 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_Any,  RMF_Any),
  // PUNPCKL*, PACKSSWB, PCMPGT*, PACKUSWB, PUNPCKH*, PACKSSDW (mm, xmm)
  op if 96 <= op & op <= 107 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_None, RMF_None),
  // PUNPCKLQDQ, PUNPCKHQDQ
  op if op == 108 | op == 109 => rm_forms(mp, RMF_None, RMF_Any,  RMF_None, RMF_None),
  // MOVD/MOVQ mm, r/m; MOVD/MOVQ xmm, r/m
  110 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_None, RMF_None),
  // MOVQ mm, mm/m64; MOVDQA; MOVDQU (load)
  111 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_Any,  RMF_None),
  // PSHUFW, PSHUFD, PSHUFHW, PSHUFLW
  112 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_Any,  RMF_Any),
  // Groups 12 and 13: PSRLW/D /2, PSRAW/D /4, PSLLW/D /6 (mm, xmm)
  op if op == 113 | op == 114 =>
    if reg == 2 | reg == 4 | reg == 6
    then rm_forms(mp, RMF_Reg,  RMF_Reg,  RMF_None, RMF_None)
    else RMF_None,
  // Group 14: PSRLQ /2, PSLLQ /6 (mm, xmm); PSRLDQ /3, PSLLDQ /7 (xmm)
  115 =>
    if reg == 2 | reg == 6
    then rm_forms(mp, RMF_Reg,  RMF_Reg,  RMF_None, RMF_None)
    else if reg == 3 | reg == 7
    then rm_forms(mp, RMF_None, RMF_Reg,  RMF_None, RMF_None)
    else RMF_None,
  // PCMPEQB, PCMPEQW, PCMPEQD (mm, xmm)
  op if 116 <= op & op <= 118 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_None, RMF_None),
  // HADDPD, HADDPS; HSUBPD, HSUBPS
  op if op == 124 | op == 125 =>
    with_feature(has_sse3, rm_forms(mp, RMF_None, RMF_Any,  RMF_None, RMF_Any)),
  // MOVD/MOVQ r/m, mm; MOVD/MOVQ r/m, xmm; MOVQ xmm, xmm/m64
  126 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_Any,  RMF_None),
  // MOVQ mm/m64, mm; MOVDQA; MOVDQU (store)
  127 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_Any,  RMF_None),
  // CMPPS, CMPPD, CMPSS, CMPSD
  194 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_Any,  RMF_Any),
  // PINSRW mm, r32/m16; PINSRW xmm, r32/m16
  196 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_None, RMF_None),
  // PEXTRW reg, mm; PEXTRW reg, xmm
  197 => rm_forms(mp, RMF_Reg,  RMF_Reg,  RMF_None, RMF_None),
  // SHUFPS, SHUFPD
  198 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_None, RMF_None),
  // ADDSUBPD, ADDSUBPS
  208 => with_feature(has_sse3, rm_forms(mp, RMF_None, RMF_Any,  RMF_None, RMF_Any)),
  // PSRLW, PSRLD, PSRLQ, PADDQ, PMULLW (mm, xmm)
  op if 209 <= op & op <= 213 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_None, RMF_None),
  // MOVQ xmm/m64, xmm; MOVQ2DQ xmm, mm; MOVDQ2Q mm, xmm
  214 => rm_forms(mp, RMF_None, RMF_Any,  RMF_Reg,  RMF_Reg),
  // PMOVMSKB reg, mm; PMOVMSKB reg, xmm
  215 => rm_forms(mp, RMF_Reg,  RMF_Reg,  RMF_None, RMF_None),
  // PSUBUS*, PMINUB, PAND, PADDUS*, PMAXUB, PANDN, PAVGB, PSRAW, PSRAD,
  // PAVGW, PMULHUW, PMULHW (mm, xmm)
  op if 216 <= op & op <= 229 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_None, RMF_None),
  // CVTTPD2DQ, CVTDQ2PD, CVTPD2DQ
  230 => rm_forms(mp, RMF_None, RMF_Any,  RMF_Any,  RMF_Any),
  // MOVNTQ m64, mm; MOVNTDQ m128, xmm
  231 => rm_forms(mp, RMF_Mem,  RMF_Mem,  RMF_None, RMF_None),
  // PSUBS*, PMINSW, POR, PADDS*, PMAXSW, PXOR (mm, xmm)
  op if 232 <= op & op <= 239 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_None, RMF_None),
  // LDDQU xmm, mem
  240 => with_feature(has_sse3, rm_forms(mp, RMF_None, RMF_None, RMF_None, RMF_Mem)),
  // PSLLW, PSLLD, PSLLQ, PMULUDQ, PMADDWD, PSADBW (mm, xmm)
  op if 241 <= op & op <= 246 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_None, RMF_None),
  // MASKMOVQ mm, mm; MASKMOVDQU xmm, xmm
  247 => rm_forms(mp, RMF_Reg,  RMF_Reg,  RMF_None, RMF_None),
  // PSUBB/W/D/Q, PADDB/W/D (mm, xmm)
  op if 248 <= op & op <= 254 => rm_forms(mp, RMF_Any,  RMF_Any,  RMF_None, RMF_None),
  _ => RMF_None,
}

// The SIMD opcodes of the 0F 38 map, as simd_0f_forms gives those of the
// 0F map: the SSSE3 forms with no prefix (MMX registers) or 66 (XMM
// registers), the 66 forms of SSE4.1, SSE4.2, GFNI and AES-NI, and the NP
// forms of SHA.  The general-purpose instructions of the map (MOVBE,
// CRC32, ADCX, ADOX, INVEPT, INVPCID, MOVDIRI, MOVDIR64B, ENQCMD and
// ENQCMDS) are decoded ahead of these.
val simd_0f38_forms : (range(0, 255), MandatoryPrefix) -> RMForms
function simd_0f38_forms(op, mp) = {
  let p66 : RMForms = rm_forms(mp, RMF_None, RMF_Any, RMF_None, RMF_None);
  match op {
    // PSHUFB, PHADDW/D, PHADDSW, PMADDUBSW, PHSUBW/D, PHSUBSW, PSIGNB/W/D,
    // PMULHRSW; PABSB/W/D (mm, xmm)
    op if op <= 11 | (28 <= op & op <= 30) =>
      with_feature(has_ssse3, rm_forms(mp, RMF_Any, RMF_Any, RMF_None, RMF_None)),
    // PBLENDVB, BLENDVPS, BLENDVPD, PTEST; PMOVSX*; PMULDQ, PCMPEQQ,
    // PACKUSDW; PMOVZX*; PMINSB ... PMULLD, PHMINPOSUW
    op if op == 16 | op == 20 | op == 21 | op == 23 | (32 <= op & op <= 37)
         | op == 40 | op == 41 | op == 43 | (48 <= op & op <= 53)
         | (56 <= op & op <= 65) => with_feature(has_sse4_1, p66),
    // MOVNTDQA xmm, m128
    42 => with_feature(has_sse4_1, rm_forms(mp, RMF_None, RMF_Mem, RMF_None, RMF_None)),
    // PCMPGTQ
    55 => with_feature(has_sse4_2, p66),
    // SHA1NEXTE, SHA1MSG1, SHA1MSG2, SHA256RNDS2, SHA256MSG1, SHA256MSG2
    op if 200 <= op & op <= 205 =>
      with_feature(has_sha, rm_forms(mp, RMF_Any, RMF_None, RMF_None, RMF_None)),
    // GF2P8MULB
    207 => with_feature(has_gfni, p66),
    // AESIMC, AESENC, AESENCLAST, AESDEC, AESDECLAST
    op if 219 <= op & op <= 223 => with_feature(has_aesni, p66),
    _ => RMF_None,
  }
}

// The opcodes of the 0F 3A map, all SIMD: the 66 forms of SSE4.1, SSE4.2,
// PCLMULQDQ, GFNI and AES-NI, PALIGNR (SSSE3) with no prefix or 66, and
// the NP SHA1RNDS4.
val simd_0f3a_forms : (range(0, 255), MandatoryPrefix) -> RMForms
function simd_0f3a_forms(op, mp) = {
  let p66 : RMForms = rm_forms(mp, RMF_None, RMF_Any, RMF_None, RMF_None);
  match op {
    // ROUNDPS/PD/SS/SD, BLENDPS/PD, PBLENDW
    op if 8 <= op & op <= 14 => with_feature(has_sse4_1, p66),
    // PALIGNR (mm, xmm)
    15 => with_feature(has_ssse3, rm_forms(mp, RMF_Any, RMF_Any, RMF_None, RMF_None)),
    // PEXTRB, PEXTRW, PEXTRD/Q, EXTRACTPS; PINSRB, INSERTPS, PINSRD/Q;
    // DPPS, DPPD, MPSADBW
    op if (20 <= op & op <= 23) | (32 <= op & op <= 34) | (64 <= op & op <= 66) =>
      with_feature(has_sse4_1, p66),
    // PCLMULQDQ
    68 => with_feature(has_pclmulqdq, p66),
    // PCMPESTRM, PCMPESTRI, PCMPISTRM, PCMPISTRI
    op if 96 <= op & op <= 99 => with_feature(has_sse4_2, p66),
    // SHA1RNDS4
    204 => with_feature(has_sha, rm_forms(mp, RMF_Any, RMF_None, RMF_None, RMF_None)),
    // GF2P8AFFINEQB, GF2P8AFFINEINVQB
    op if op == 206 | op == 207 => with_feature(has_gfni, p66),
    // AESKEYGENASSIST
    223 => with_feature(has_aesni, p66),
    _ => RMF_None,
  }
}

// Both hosts fetch the full 0F 38 or 0F 3A encoding even for an
// invalid opcode or prefix. Only 0F 3A has a trailing immediate.
// Do not access a data operand while determining the length.
val reject_legacy_escape : (Prefixes, bool) -> unit
function reject_legacy_escape(pfx, has_imm8) = {
  let _ = fetch_modrm_raw(pfx);
  if has_imm8 then { let _ = fetch(1); () };
  raise_UD()
}

// The checks of a legacy-encoded SIMD instruction (MMX or SSE) of opcode
// op in map 1 (0F), 2 (0F 38) or 3 (0F 3A), made once its opcode is
// fetched and before its handler fetches and reads its operands: #UD for a
// mandatory prefix that leaves the opcode undefined, an r/m form it does
// not take, or a CPUID feature the processor lacks, all of which are
// decided on the opcode and the ModR/M byte. Next check CR4.OSFXSR
// and CR0.EM (#UD), then CR0.TS (#NM). These are faults from decoding
// the instruction (SDM Vol.3A §7.9, Table 7-2), so they come ahead of
// the #GP, #PF or #AC of an operand access. The manuals give no order
// between #UD and #NM. The model raises #UD first (exceptions.sail).
val check_legacy_simd : (range(1, 3), range(0, 255), Prefixes) -> unit
function check_legacy_simd(map, op, pfx) = {
  let modrm = peek_modrm();
  let is_reg : bool = modrm[7..6] == 0b11;
  let mp = get_mandatory_prefix(pfx);
  let forms : RMForms = match map {
    1 => simd_0f_forms(op, mp, unsigned(modrm[5..3])),
    2 => simd_0f38_forms(op, mp),
    3 => simd_0f3a_forms(op, mp),
  };
  match forms {
    RMF_None => if map == 1 then raise_UD() else reject_legacy_escape(pfx, map == 3),
    RMF_Reg  => if ~(is_reg) then raise_UD(),
    RMF_Mem  => if is_reg then raise_UD(),
    RMF_Any  => (),
  };
  // The no-prefix forms of packed integer operations use MMX. The
  // no-prefix floating-point and SHA instructions still access XMM.
  let mmx_only : bool = mp == MP_NONE & (match map {
    1 => (96 <= op & op <= 127) | op == 196 | op == 197 | op >= 209,
    2 => op <= 11 | (28 <= op & op <= 30),
    3 => op == 15,
  });
  if mmx_only then check_cr0_sse() else check_legacy_sse();
  // Mixed MMX/XMM forms also wait for pending x87 exceptions. With
  // a memory source CVTPI2PS/PD has no MMX operand and does not wait.
  if map == 1 then match op {
    42 => if is_reg & (mp == MP_NONE | mp == MP_66) then check_pending_x87(),
    op if op == 44 | op == 45 =>   // CVT(T)PS/PD2PI
      if mp == MP_NONE | mp == MP_66 then check_pending_x87(),
    214 => if mp == MP_F2 | mp == MP_F3 then check_pending_x87(), // MOVDQ2Q, MOVQ2DQ
    _ => (),
  }
}

// Zen 4 accepts unaligned SHA m128 operands even with MXCSR.MM clear.
// Intel checks 16-byte alignment (SDM Vol. 2A, Table 2-21).
val decode_sha_src : XRM -> xmmword
function decode_sha_src(src) =
  if vendor == Vendor_AMD then decode_xmm_src_u(src) else decode_xmm_src(src)

val dispatch_opcode_2byte : (byte, Prefixes) -> unit
function dispatch_opcode_2byte(opcode, pfx) = {
  let op : range(0, 255) = unsigned(opcode);
  // UD0 (0F FF) and UD1 (0F B9). Emerald Rapids fetches ModR/M and
  // any SIB and displacement even with LOCK, but never accesses the
  // operand. Zen 4 stops at the opcode (SDM Vol. 2B p. 4-737 note 1,
  // APM Vol. 3 p. 366). An instruction fetch fault takes precedence.
  if op == 255 | op == 185 then {
    if vendor == Vendor_Intel then {
      let _ = fetch_modrm(pfx);
      ()
    };
    raise_UD()
  };
  if pfx.has_lock & ~(defer_lock_2byte(op)) then {
    // No data access or privilege check precedes this LOCK fault.
    if op == 56 | op == 58 then {
      let _ = fetch(1);
      reject_legacy_escape(pfx, op == 58)
    };
    // Group 7 and the hint and reserved NOP slots also fetch the
    // ModR/M, SIB and displacement before rejecting LOCK.
    if op == 1 | op == 13 | (24 <= op & op <= 31) then {
      let _ = fetch_modrm_raw(pfx);
      ()
    };
    raise_UD()
  };
  match op {
    // 0F 38: 3-byte escape (SSSE3/SSE4/AES-NI)
    56 => {
      let opcode3 = fetch(1);
      let op3 : range(0, 255) = unsigned(opcode3);
      if op3 == 245 then {
        // 66 selects WRUSS with CET disabled. All other prefix
        // combinations also fault after the addressing bytes.
        reject_legacy_escape(pfx, false)
      } else if op3 == 246 then {
        // ADCX (66) / ADOX (F3)
        // The 66/F3 prefix is a mandatory prefix, NOT an operand size override.
        // Operand size is determined by REX.W only: W=1 → 64-bit, else 32-bit.
        let (reg, src) = fetch_modrm(pfx);
        let mp = get_mandatory_prefix(pfx);
        // NP is WRSS. Both hosts fetch its addressing bytes, but
        // with CET disabled #UD precedes any access to the operand.
        if ~(has_adx) | (mp != MP_66 & mp != MP_F3) then raise_UD();
        let os : {32, 64} = if pfx.rex_w then 64 else 32;
        let a = v(os, reg);
        let b = v(os, src);
        let carry = if mp == MP_66 then CF else OF;
        let sum = (0b0 @ a) + (0b0 @ b) + zero_extend(carry);
        if mp == MP_66 then CF = sum[os] else OF = sum[os];
        v(reg) = sum[os - 1 .. 0]
      } else if op3 == 128 & get_mandatory_prefix(pfx) == MP_66 then {
        exec_invept(pfx)
      } else if op3 == 129 & get_mandatory_prefix(pfx) == MP_66 then {
        // 66 0F 38 81: INVVPID r, m128 (SDM Vol.3C §31.3)
        exec_invvpid(pfx)
      } else if op3 == 130 & get_mandatory_prefix(pfx) == MP_66 then {
        // 66 0F 38 82: INVPCID r32/r64, m128 (SDM Vol.2A
        // pp.3-487–489, APM Vol.3 pp.401–402). Both decode checks
        // precede the privilege check.
        if ~(has_invpcid) then raise_UD();
        // Secondary controls are inactive unless primary bit 31 is
        // set. A disabled INVPCID raises #UD even when INVLPG exits
        // are requested (SDM Vol.3C §28.3).
        if in_vmx_non_root & (vmcs.primary_proc_controls[31] == bitzero |
                              vmcs.secondary_proc_controls[12] == bitzero) then raise_UD();
        let modrm = fetch(1);
        if modrm[7..6] == 0b11 then raise_UD();
        if in_vmx_non_root & vmcs.primary_proc_controls[9] == bitone then
          vmx_exit_descriptor(VMEXIT_INVPCID, modrm, pfx);
        let reg = modrm_reg(modrm, pfx);
        let m : MemRef = match modrm_rm(modrm, pfx) {
          RM_mem(m) => m,
          RM_reg(_) => raise_UD(),
        };
        if cur_cpl != 0 then raise_GP0();
        // The type is 32 bits outside 64-bit mode even with CS.D=0.
        // Both hosts reject an invalid type before fetching the descriptor.
        let inv_type : qword = if cur_mode == LongMode then v(64, reg)
                               else zero_extend(v(32, reg));
        if unsigned(inv_type) > 3 then raise_GP0();
        let desc : xmmword = read_mem(m);
        let reserved : bits(52) = desc[63..12];
        let pcid : bits(12) = desc[11..0];
        // The address stored in the descriptor must be CPU canonical
        // for type 0 (SDM Vol.3A §4.5.4). Five-level paging support
        // suffices for 57 bits even while CR4.LA57 is clear. The load
        // of the descriptor itself uses ordinary paging canonicality.
        let top17 : bits(17) =
          if has_la57 then sign_extend(desc[127..120]) else desc[127..111];
        // SDM INVPCID, 64-bit mode #GP(0): bits 63:12 of the descriptor
        // are not all zero (any type); CR4.PCIDE = 0, type 0 or 1, and a
        // nonzero PCID; type 0 and a non-canonical linear address.
        let is_type_01 : bit = ~(inv_type[1]);
        let is_type_0 : bit = ~(inv_type[1] | inv_type[0]);
        let bad_reserved : bit = ~(((0b0 @ reserved) - 1)[52]);
        let bad_pcid : bit = ~(((0b0 @ pcid) - 1)[12]) & ~(CR4[17]);  // CR4.PCIDE
        let diff : bits(17) = top17 ^ sign_extend(top17[16]);
        let non_canonical : bit = ~(((0b0 @ diff) - 1)[17]);
        let fault : bit = bad_reserved | (is_type_01 & bad_pcid) | (is_type_0 & non_canonical);
        if fault == 0b1 then raise_GP0();
        // Types 0, 1 and 3 spare global translations (SDM Vol.2B INVPCID).
        let sel = { ptc_sel_linear() with sel_globals = inv_type != 0x0000000000000002 };
        match inv_type[1..0] {
          0b00 => ptc_invalidate({ sel with sel_pcid = Some(pcid), sel_addr = Some(desc[127..64]) }),
          0b01 => ptc_invalidate({ sel with sel_pcid = Some(pcid) }),
          _ => ptc_invalidate(sel),
        };
        __tlb_flush()
      } else if (op3 == 240 | op3 == 241) then {
        // MOVBE (0F 38 F0/F1) or CRC32 (F2 0F 38 F0/F1)
        let mp = get_mandatory_prefix(pfx);
        let (reg, rm) = fetch_modrm(pfx);
        if mp == MP_F2 then {
          if ~(has_sse4_2) then raise_UD();
          let os = if op3 == 240 then 8 else opsize(pfx);
          let src_val = v(os, rm);
          let result : bits(32) = crc32c(v(32, reg), src_val);
          if pfx.rex_w then {
            v(reg) = zero_extend(64, result)
          } else {
            v(reg) = result
          }
        } else {
          // MOVBE (0F 38 F0/F1) — load/store with byte swap.  The opcode
          // is defined with no prefix, 66 (16-bit operands) and F2 (CRC32)
          // only (SDM Vol.2B MOVBE, CRC32): F3 is #UD.
          if mp == MP_F3 then raise_UD();
          if ~(has_movbe) then raise_UD();
          let os = opsize(pfx);
          match rm {
            RM_reg(_) => raise_UD(),
            RM_mem(m) =>
              if op3 == 240 then v(os, reg) = bswap(read_mov_mem(os, m))
              else write_mov_mem(m, bswap(v(os, reg))),
          }
        }
      } else if op3 == 249 & get_mandatory_prefix(pfx) == MP_NONE then {
        // MOVDIRI m32/m64, r32/r64 (NP 0F 38 F9)
        let (reg, dest) = fetch_modrm(pfx);
        if ~(has_movdiri) then raise_UD();
        let os = if pfx.rex_w then 64 else 32;
        rm_mem(dest) = v(os, reg)
      } else if op3 == 248 & get_mandatory_prefix(pfx) == MP_66 then {
        // MOVDIR64B r, m512 (66 0F 38 F8)
        exec_movdir64b(pfx)
      } else if op3 == 248 & (get_mandatory_prefix(pfx) == MP_F2
                              | get_mandatory_prefix(pfx) == MP_F3) then {
        // ENQCMD r, m512 (F2 0F 38 F8) and ENQCMDS r, m512 (F3 0F 38 F8)
        exec_enqcmd(pfx, get_mandatory_prefix(pfx) == MP_F3)
      } else {
        // The SIMD opcodes (simd_0f38_forms)
        check_legacy_simd(2, op3, pfx);
        match op3 {
          // BLENDVPS or BLENDVPD
          op3 if op3 == 20 | op3 == 21 => dispatch_3byte_38_sse_fp(opcode3, pfx),
          // SHA extensions (NP 0F 38 C8-CD)
          op3 if 200 <= op3 & op3 <= 205 => {
            let modrm = fetch(1);
            let xreg = modrm_xreg(modrm, pfx);
            let src = modrm_xrm(modrm, pfx);
            let src_xmm : xmmword = decode_sha_src(src);
            match op3 {
              // SHA1NEXTE xmm1, xmm2/m128
              200 => ZMM[xreg][127..0] = sha1nexte(read_simd(xreg), src_xmm),
              // SHA1MSG1 xmm1, xmm2/m128
              201 => ZMM[xreg][127..0] = sha1msg1(read_simd(xreg), src_xmm),
              // SHA1MSG2 xmm1, xmm2/m128
              202 => ZMM[xreg][127..0] = sha1msg2(read_simd(xreg), src_xmm),
              // SHA256RNDS2 xmm1, xmm2/m128, <XMM0>
              203 => ZMM[xreg][127..0] = sha256rnds2(read_simd(xreg), src_xmm, read_simd(0)),
              // SHA256MSG1 xmm1, xmm2/m128
              204 => ZMM[xreg][127..0] = sha256msg1(read_simd(xreg), src_xmm),
              // SHA256MSG2 xmm1, xmm2/m128
              205 => ZMM[xreg][127..0] = sha256msg2(read_simd(xreg), src_xmm),
              _ => raise_UD(),
            }
          },
          _ => dispatch_3byte_38_sse_int(opcode3, pfx),
        }
      }
    },
    // 0F 3A: 3-byte escape (SSE4/AES-NI with imm8), all SIMD (simd_0f3a_forms)
    58 => {
      let opcode3 = fetch(1);
      let op3 : range(0, 255) = unsigned(opcode3);
      check_legacy_simd(3, op3, pfx);
      match op3 {
        // SSE4.1 FP: ROUNDPS/PD/SS/SD, BLENDPS/PD, PEXTRW, EXTRACTPS, INSERTPS, DPPS, DPPD
        op3 if (8 <= op3 & op3 <= 13) | op3 == 21 | op3 == 23 | op3 == 33 | op3 == 64 | op3 == 65 =>
          dispatch_3byte_3a_sse_fp(opcode3, pfx),
        204 => {
          // SHA1RNDS4 xmm1, xmm2/m128, imm8 (NP 0F 3A CC /r ib)
          let modrm = fetch(1);
          let xreg = modrm_xreg(modrm, pfx);
          let src = modrm_xrm(modrm, pfx);
          let imm : byte = fetch(1);
          let src_xmm : xmmword = decode_sha_src(src);
          ZMM[xreg][127..0] = sha1rnds4(read_simd(xreg), src_xmm, imm)
        },
        _  => dispatch_3byte_3a_sse_int(opcode3, pfx),
      }
    },

    // SSE floating-point (data movement, arithmetic, conversion, comparison)
    op if (16 <= op & op <= 23) | (40 <= op & op <= 47) | (80 <= op & op <= 95)
        | op == 124 | op == 125 | op == 194 | op == 198
        | op == 208 | op == 214 | op == 230 => {
      check_legacy_simd(1, op, pfx);
      dispatch_2byte_sse_fp(op, pfx)
    },

    // SSE integer (packed integer arithmetic, logical, shift, pack/unpack)
    // and, without a mandatory prefix, MMX (dispatch_mmx)
    op if (96 <= op & op <= 118) | op == 126 | op == 127 | op == 196 | op == 197
        | (209 <= op & op <= 213) | (215 <= op & op <= 229)
        | (231 <= op & op <= 254) => {
      check_legacy_simd(1, op, pfx);
      dispatch_2byte_sse_int(op, pfx)
    },

    // GPR and system operations (everything else)
    _ => dispatch_2byte_gpr(op, pfx),
  }
}

// =========================================================================
// 1-Byte Opcode Map Dispatch
// =========================================================================

// These handlers check LOCK after decoding more instruction bytes.
// In particular, for TEST and ALU instructions even invalid LOCK
// forms can fault fetching an immediate or crossing byte 15.
val defer_lock_1byte : range(0, 255) -> bool
function defer_lock_1byte(op) = {
  match op {
    15 => true,                                             // 0F: two-byte escape
    op if op <= 63 & op % 8 <= 5 => true,                   // 00-3F: ALU
    op if 128 <= op & op <= 135 => true,                    // 80-87: ALU, TEST, XCHG
    143 => true,                                            // 8F: POP
    168 => true,                                            // A8: TEST AL, imm8
    169 => true,                                            // A9: TEST rAX, imm
    196 => true,                                            // C4: need the VEX map before rejecting LOCK
    op if 198 <= op & op <= 199 => true,                    // C6-C7: MOV, XABORT, XBEGIN
    op if 246 <= op & op <= 247 => true,                    // F6-F7: TEST/NOT/NEG/MUL/DIV
    op if 254 <= op & op <= 255 => true,                    // FE-FF: INC/DEC
    _ => false,
  }
}

// IRET uses the privilege before the return to decide which flags can
// change (SDM Vol.2A, RETURN-TO-SAME/OUTER-PRIVILEGE-LEVEL, pp.3-493,
// 3-495). In particular a ring-3 IRET cannot clear or raise IOPL.
val restore_iret_flags : ({16, 32, 64}, qword, cpl_t, bool) -> unit
function restore_iret_flags(os, image, old_cpl, protected_return) = {
  var flags : qword = image;
  if protected_return then {
    if old_cpl > unsigned(IOPL) then flags[9] = IF_flag;
    if old_cpl != 0 then flags[13..12] = IOPL
  };
  if os == 16 then
    write_rflags((read_rflags() & 0xFFFFFFFFFFFF0000) | zero_extend(flags[15..0]))
  else {
    write_rflags(flags);
    RF = flags[16];
    if protected_return & old_cpl == 0 then {
      VIF = flags[19];
      VIP = flags[20]
    }
  }
}

// A protected-mode return to an outer privilege level clears data
// segments and nonconforming code segments inaccessible at the new CPL.
val clear_outer_data_segments : cpl_t -> unit
function clear_outer_data_segments(rpl) = {
  foreach (seg from 0 to 5) {
    if seg != CS & seg != SS then {
      let desc = SegCache[seg];
      if read_segreg(seg)[15..2] == zeros() |
         (desc.seg_dpl < rpl &
          (desc.seg_type[3] == 0b0 | desc.seg_type[2] == 0b0)) then {
        // APM Vol. 2 §4.5.1. The AMD profile implements NullSelectorClearsBase.
        // An implicit null load on outer return preserves the base and limit.
        // IA-32e FS/GS base MSRs survive on Intel as well.
        let keep_cache = bool_to_bit(vendor == Vendor_AMD);
        let keep_base = keep_cache | (EFER[10] & bool_to_bit(seg == FS | seg == GS));
        let limit : dword = desc.seg_limit & sign_extend(keep_cache);
        let base : qword = desc.seg_base & sign_extend(keep_base);
        write_segreg(seg, 0x0000);
        SegCache[seg] = {default_seg_desc_cache() with seg_present = bitzero,
                         seg_limit = limit, seg_base = base}
      }
    }
  }
}

// IRET and RETF both validate the return selectors against
// the requested privilege level before committing the transfer.
val validate_return_cs : word -> SegDescCache
function validate_return_cs(cs) = {
  if cs[15..2] == zeros() then raise_GP0();
  let code = read_descriptor(cs);
  let rpl : cpl_t = unsigned(cs[1..0]);
  let err = selector_error_code(cs);
  if code.seg_s == 0b0 | code.seg_type[3] == 0b0 | rpl < cur_cpl then
    throw Fault(EXN_GP, err);
  if (code.seg_type[2] == 0b1 & code.seg_dpl > rpl) |
     (code.seg_type[2] == 0b0 & code.seg_dpl != rpl) then
    throw Fault(EXN_GP, err);
  if EFER[10] == bitone & code.seg_l == bitone & code.seg_db == bitone then raise_GP(err);
  if code.seg_present == 0b0 then throw Fault(EXN_NP, err);
  code
}

val validate_return_ss : (word, cpl_t) -> SegDescCache
function validate_return_ss(ss, rpl) = {
  if ss[15..2] == zeros() then raise_GP0();
  let stack = read_descriptor(ss);
  let ss_err = selector_error_code(ss);
  if unsigned(ss[1..0]) != rpl | stack.seg_dpl != rpl |
     stack.seg_s == 0b0 | stack.seg_type[3] == 0b1 |
     stack.seg_type[1] == 0b0 then throw Fault(EXN_GP, ss_err);
  if stack.seg_present == 0b0 then throw Fault(EXN_SS, ss_err);
  stack
}

// IRET and RETF check the popped offset against the destination CS.
// In a return to compatibility mode Intel uses the low dword. Zen 4
// checks the entire value, even for canonical addresses above 4 GiB.
val return_code_target : (SegDescCache, qword) -> qword
function return_code_target(code, ip) = {
  let to_long = EFER[10] & code.seg_l;
  let dest : qword = ip & (sign_extend(to_long) | 0x00000000FFFFFFFF);
  let offset = if vendor == Vendor_AMD then ip else dest;
  if ~(is_canonical_linear(dest)) |
     (to_long == bitzero & unsigned(offset) > unsigned(code.seg_limit)) then raise_GP0();
  dest
}

val return_stack_descriptor : (word, cpl_t, bit) -> SegDescCache
function return_stack_descriptor(ss, rpl, to_long) =
  if ss[15..2] == zeros() then {
    // Intel also requires the null selector's RPL to match the new
    // CPL. Zen 4 accepts all four null selectors at CPL 0.
    if to_long == bitzero | rpl == 3 | (vendor == Vendor_Intel & unsigned(ss[1..0]) != rpl) then
      raise_GP0();
    {default_seg_desc_cache() with seg_dpl = rpl}
  } else validate_return_ss(ss, rpl)

// SDM Vol.2A IRET pp.3-491--498, APM Vol.3 IRET pp.403--411.
// The starting code mode decides whether a same-level return also pops
// SS:SP. The operand size decides each slot's width, including in long mode.
val exec_iret : forall 'os, 'os in {16, 32, 64}. int('os) -> unit
function exec_iret(os) = {
  if cur_mode == Virtual8086Mode then {
    assert(os == 16 | os == 32);
    iret_in_vm86(os);
    return ()
  };
  if NT == bitone & cur_mode != RealMode then raise_GP0();
  let old_cpl = cur_cpl;
  let (ip, cs, flags) = pop_iret_frame(os);
  if cur_mode == RealMode then {
    if unsigned(ip) > unsigned(SegCache[CS].seg_limit) then raise_GP0();
    load_segment_register(CS, cs);
    restore_iret_flags(os, flags, old_cpl, false);
    next_rip = Some(ip);
    return ()
  };
  let ia32e = EFER[10] == bitone;
  if ~(ia32e) & os == 32 & old_cpl == 0 & flags[17] == bitone then {
    iret_to_vm86(ip, cs, flags);
    return ()
  };

  let rpl : cpl_t = unsigned(cs[1..0]);
  let outer = rpl > old_cpl;
  let pop_stack = cur_mode == LongMode | outer;
  if rpl < old_cpl then raise_GP(selector_error_code(cs));
  // Intel checks CS before reading SS:SP. Zen 4 reads both stack
  // slots first, as in APM Vol. 3 IRET_PROTECTED.
  let (code, sp, ss) = if pop_stack then {
    if vendor == Vendor_AMD then {
      let (sp, ss) = pop_far_pointer(os);
      (validate_return_cs(cs), sp, ss)
    } else {
      let code = validate_return_cs(cs);
      let (sp, ss) = pop_far_pointer(os);
      (code, sp, ss)
    }
  } else (validate_return_cs(cs), 0x0000000000000000, 0x0000);
  let to_long = EFER[10] & code.seg_l;
  let null_ss = ss[15..2] == zeros();
  var stack = {default_seg_desc_cache() with seg_dpl = rpl};
  if pop_stack then stack = return_stack_descriptor(ss, rpl, to_long);
  let dest = return_code_target(code, ip);

  // Complete both potentially faulting accessed-bit writes before
  // replacing the segment caches, CPL or flags.
  let accessed_code = access_segment_descriptor(cs, code);
  if pop_stack & ~(null_ss) then stack = access_segment_descriptor(ss, stack);
  write_segreg(CS, cs);
  SegCache[CS] = accessed_code;
  if ia32e then set_mode(if to_long == bitone then LongMode else CompatibilityMode);
  cur_cpl = rpl;
  if pop_stack then {
    write_segreg(SS, ss);
    SegCache[SS] = stack;
    if ia32e then {
      v(RSP) = sp
    } else {
      let sas = stack_addr_size();
      v(RSP) = sp[sas - 1 .. 0]
    }
  };
  if outer then clear_outer_data_segments(rpl);
  restore_iret_flags(os, flags, old_cpl, true);
  next_rip = Some(dest)
}

// The imm16 counts bytes on the stack being released. In particular
// the carry from SP must not propagate to ESP[31:16] when SS.B=0.
val release_return_bytes : word -> unit
function release_return_bytes(count) = {
  let sas = stack_addr_size();
  v(RSP) = v(sas, RSP) + zero_extend(count)
}

// RETF, SDM Vol. 2B pp. 4-571--579 and APM Vol. 3 pp. 313--316.
// The caller and callee may have different stack address sizes.
val exec_retf : (Prefixes, word) -> unit
function exec_retf(pfx, adjustment) = {
  let os = opsize(pfx);
  let (ip, cs) = pop_far_pointer(os);
  if cur_mode == RealMode | cur_mode == Virtual8086Mode then {
    if unsigned(ip) > unsigned(SegCache[CS].seg_limit) then raise_GP0();
    load_segment_register(CS, cs);
    release_return_bytes(adjustment);
    next_rip = Some(ip);
    return ()
  };

  let rpl : cpl_t = unsigned(cs[1..0]);
  let (accessed_code, dest) = if rpl == cur_cpl then {
    let code = validate_return_cs(cs);
    let target = return_code_target(code, ip);
    let accessed = access_segment_descriptor(cs, code);
    release_return_bytes(adjustment);
    (accessed, target)
  } else {
    // AMD reads the outer stack whenever RPL differs, even when the
    // selector will fail validation. Intel validates CS first.
    let (code, sp, ss) = if vendor == Vendor_AMD then {
      release_return_bytes(adjustment);
      let (sp, ss) = pop_far_pointer(os);
      (validate_return_cs(cs), sp, ss)
    } else {
      let code = validate_return_cs(cs);
      release_return_bytes(adjustment);
      let (sp, ss) = pop_far_pointer(os);
      (code, sp, ss)
    };
    let to_long = EFER[10] & code.seg_l;
    let stack = return_stack_descriptor(ss, rpl, to_long);
    let target = return_code_target(code, ip);
    // Finish both potentially faulting accessed-bit writes before
    // changing any segment cache or the current privilege level.
    let accessed = access_segment_descriptor(cs, code);
    let accessed_stack = if ss[15..2] == zeros() then stack
                         else access_segment_descriptor(ss, stack);
    write_segreg(SS, ss);
    SegCache[SS] = accessed_stack;
    let sas : {16, 32, 64} = if to_long == bitone then 64
                             else if stack.seg_db == bitone then 32 else 16;
    v(RSP) = sp[sas - 1 .. 0] + zero_extend(adjustment);
    cur_cpl = rpl;
    clear_outer_data_segments(rpl);
    umonitor_armed = false;
    (accessed, target)
  };
  write_segreg(CS, cs);
  SegCache[CS] = accessed_code;
  if EFER[10] == bitone then
    set_mode(if accessed_code.seg_l == bitone then LongMode else CompatibilityMode);
  next_rip = Some(dest)
}

val decode_execute : unit -> unit
function decode_execute() = {
  let (pfx, opcode) = scan_prefixes();
  let op : range(0, 255) = unsigned(opcode);

  if pfx.has_lock & ~(defer_lock_1byte(op)) then {
    // Both hosts fetch the complete MOV, LEA or x87 encoding before
    // rejecting LOCK, including when it accompanies an HLE hint.
    // Fetch the addressing bytes or immediate without touching data.
    match op {
      n if (136 <= n & n <= 142) | (216 <= n & n <= 223) => {
        let _ = fetch_modrm_raw(pfx);
        ()
      },
      n if 160 <= n & n <= 163 => { let _ = fetch(get_address_size(pfx) / 8); () },
      n if 176 <= n & n <= 183 => { let _ = fetch(1); () },
      n if 184 <= n & n <= 191 => { let _ = fetch(opsize(pfx) / 8); () },
      _ => (),
    };
    raise_UD()
  };
  locked_insn = pfx.has_lock;
  if op <= 63 & op % 8 <= 5 then {
    // ALU instructions 00-3F (regular pattern, columns 0-5 only)
    dispatch_alu_opcode(op, pfx)
  } else {
    match op {
      // 06: PUSH ES — Push ES selector onto stack (SDM Vol.2B PUSH)
      // Invalid in 64-bit mode.  The operand size determines the push
      // width (push_segreg).
      6 => {
        if cur_mode == LongMode then raise_UD();
        push_segreg(opsize(pfx), ES)
      },

      // 07: POP ES — Pop stack into ES (SDM Vol.2B POP)
      7 => {
        if cur_mode == LongMode then raise_UD();
        load_data_segment_register(ES, pop_selector(opsize(pfx)))
      },

      // 0E: PUSH CS — Push CS selector onto stack (SDM Vol.2B PUSH)
      // Invalid in 64-bit mode.
      14 => {
        if cur_mode == LongMode then raise_UD();
        push_segreg(opsize(pfx), CS)
      },

      // 0F: Two-byte escape
      15 => {
        let opcode2 = fetch(1);
        dispatch_opcode_2byte(opcode2, pfx)
      },

      // 16: PUSH SS — Push SS selector onto stack (SDM Vol.2B PUSH)
      // Invalid in 64-bit mode.
      22 => {
        if cur_mode == LongMode then raise_UD();
        push_segreg(opsize(pfx), SS)
      },

      // 17: POP SS — Pop stack into SS (SDM Vol.2B POP)
      // Invalid in 64-bit mode. Loading SS inhibits interrupts and the
      // single-step trap until after the next instruction (SDM Vol.3A §7.8.3).
      23 => {
        if cur_mode == LongMode then raise_UD();
        load_data_segment_register(SS, pop_selector(opsize(pfx)));
        ss_shadow = 2
      },

      // 1E: PUSH DS — Push DS selector onto stack (SDM Vol.2B PUSH)
      // Invalid in 64-bit mode.
      30 => {
        if cur_mode == LongMode then raise_UD();
        push_segreg(opsize(pfx), DS)
      },

      // 1F: POP DS — Pop stack into DS (SDM Vol.2B POP)
      // Invalid in 64-bit mode.
      31 => {
        if cur_mode == LongMode then raise_UD();
        load_data_segment_register(DS, pop_selector(opsize(pfx)))
      },

      // 27: DAA — Decimal Adjust AL After Addition (SDM Vol.2A)
      // #UD in 64-bit mode. Adjusts packed BCD result in AL after ADD.
      39 => {
        if cur_mode == LongMode then raise_UD();
        let old_al : byte = v(RAX);
        let old_cf = CF;
        let lo : bits(4) = old_al[3..0];
        let cond1 : bits(1) = (lo[3] & (lo[2] | lo[1])) | AF;
        let al1 : byte = old_al + (0x06 & sign_extend(cond1));
        AF = cond1[0];
        let cond2 : bits(1) = ~(((0b0 @ old_al) - 0b0_1001_1010)[8]) | old_cf;
        let al_final : byte = al1 + (0x60 & sign_extend(cond2));
        CF = cond2[0];
        v(RAX) = al_final;
        update_SF_ZF_PF(al_final);
        OF = undefined
      },

      // 2F: DAS — Decimal Adjust AL After Subtraction (SDM Vol.2A)
      // #UD in 64-bit mode. Adjusts packed BCD result in AL after SUB.
      47 => {
        if cur_mode == LongMode then raise_UD();
        let old_al : byte = v(RAX);
        let old_cf = CF;
        let lo : bits(4) = old_al[3..0];
        let cond1 : bits(1) = (lo[3] & (lo[2] | lo[1])) | AF;
        // The low digit selects the correction, but only a borrow
        // out of the entire byte sets CF (e.g. 0x05 - 6 vs 0x15 - 6).
        let diff : bits(9) = (0b0 @ old_al) - (0b0_0000_0110 & sign_extend(cond1));
        AF = cond1[0];
        let cond2 : bits(1) = ~(((0b0 @ old_al) - 0b0_1001_1010)[8]) | old_cf;
        let al_final : byte = diff[7..0] - (0x60 & sign_extend(cond2));
        CF = cond2[0] | diff[8];
        v(RAX) = al_final;
        update_SF_ZF_PF(al_final);
        OF = undefined
      },

      // 37: AAA — ASCII Adjust After Addition (SDM Vol.2A)
      // #UD in 64-bit mode. Adjusts unpacked BCD result in AL/AH.
      55 => {
        if cur_mode == LongMode then raise_UD();
        let lo : bits(4) = v(8, RAX)[3..0];
        let cond : bits(1) = (lo[3] & (lo[2] | lo[1])) | AF;
        let new_ax : word = v(RAX) + (0x0106 & sign_extend(cond));
        v(RAX) = new_ax;
        AF = cond[0];
        CF = cond[0];
        v(RAX) = new_ax[7..0] & 0x0F;
        OF = undefined;
        SF = undefined;
        ZF = undefined;
        PF = undefined;
      },

      // 3F: AAS — ASCII Adjust AL After Subtraction (SDM Vol.2A)
      // #UD in 64-bit mode. Adjusts unpacked BCD result in AL/AH.
      63 => {
        if cur_mode == LongMode then raise_UD();
        let lo : bits(4) = v(8, RAX)[3..0];
        let cond : bits(1) = (lo[3] & (lo[2] | lo[1])) | AF;
        let new_ax : word = v(RAX) - (0x0106 & sign_extend(cond));
        v(RAX) = new_ax;
        AF = cond[0];
        CF = cond[0];
        v(RAX) = new_ax[7..0] & 0x0F;
        OF = undefined;
        SF = undefined;
        ZF = undefined;
        PF = undefined;
      },

      // 40-47: INC r32/r16 (compat/protected mode only; REX prefix in 64-bit)
      op if 64 <= op & op <= 71 => {
        let reg : range(0, 7) = op - 64;
        let os = opsize(pfx);
        v(reg) = exec_inc(v(os, reg))
      },

      // 48-4F: DEC r32/r16 (compat/protected mode only; REX prefix in 64-bit)
      op if 72 <= op & op <= 79 => {
        let reg : range(0, 7) = op - 72;
        let os = opsize(pfx);
        v(reg) = exec_dec(v(os, reg))
      },

      // 50-57: PUSH reg (default64)
      op if 80 <= op & op <= 87 => {
        let reg_field : range(0, 7) = op - 80;
        let reg = unsigned(pfx.rex_b @ to_bits(3, reg_field));
        let os = opsize_default64(pfx);
        match os {
          16 => push(16, v(reg)),
          32 => if cur_mode == LongMode
                  then push(64, zero_extend(v(32, reg)))
                  else push(32, v(reg)),
          64 => push(64, v(reg)),
        }
      },

      // 58-5F: POP reg (default64)
      op if 88 <= op & op <= 95 => {
        let reg_field : range(0, 7) = op - 88;
        let reg = unsigned(pfx.rex_b @ to_bits(3, reg_field));
        let os = opsize_default64(pfx);
        exec_pop_reg(reg, os)
      },

      // 60: PUSHA/PUSHAD
      96 => {
        if cur_mode == LongMode then raise_UD();
        if opsize(pfx) == 32 then exec_pusha(32) else exec_pusha(16)
      },

      // 61: POPA/POPAD — Pop All General-Purpose Registers
      // #UD in 64-bit mode. Pops DI..AX (16) or EDI..EAX (32).
      // Pop order: EDI, ESI, EBP, skip ESP slot, EBX, EDX, ECX, EAX.
      97 => {
        if cur_mode == LongMode then raise_UD();
        let os = opsize(pfx);
        match os {
          32 => {
            // Pop all 8 dwords; the ESP slot is discarded.
            v(RDI) = pop(32);
            v(RSI) = pop(32);
            v(RBP) = pop(32);
            let _ = pop(32); // skip ESP
            v(RBX) = pop(32);
            v(RDX) = pop(32);
            v(RCX) = pop(32);
            v(RAX) = pop(32)
          },
          _ => {
            // Pop all 8 words; the SP slot is discarded.
            v(RDI) = pop(16);
            v(RSI) = pop(16);
            v(RBP) = pop(16);
            let _ = pop(16); // skip SP
            v(RBX) = pop(16);
            v(RDX) = pop(16);
            v(RCX) = pop(16);
            v(RAX) = pop(16)
          },
        }
      },

      // 62: EVEX prefix, or BOUND (in 16/32-bit mode).
      // SDM Vol.2 §2.7.11.2, opcode-independent: in non-64-bit modes the
      // byte after 62h decodes as EVEX iff its top two bits (EVEX.R̄X̄)
      // are 11b; any other value makes it BOUND's ModR/M, which is then
      // necessarily a memory form (mod=11b would have meant EVEX) —
      // the same peek-and-disambiguate structure as C4/C5 VEX-vs-LES/LDS.
      // In 64-bit mode, 0x62 is always the EVEX prefix.
      98 => {
        if cur_mode == LongMode then {
          if vex_after_legacy_prefix(pfx) then raise_UD();
          dispatch_evex(pfx)
        } else {
          let byte2 = fetch(1);
          if byte2[7..6] == 0b11 then {
            if vex_after_legacy_prefix(pfx) then raise_UD();
            dispatch_evex_with_p0(byte2, pfx)
          } else {
            // BOUND r16/r32, m16&16/m32&32: #BR if index out of bounds.
            let modrm = byte2;
            let src = modrm_rm(modrm, pfx);
            match src {
              RM_reg(_) => raise_UD(),  // unreachable: mod=11 is EVEX
              RM_mem(m) => {
                let os = opsize(pfx);
                assert(os <= 32);
                let reg = modrm_reg(modrm, pfx);
                let index = v(os, reg);
                // Each bound has its own effective address. In 16-bit
                // addressing, SS:FFFE and SS:0000 can form a word pair.
                let upper = next_mem_field(m, get_address_size(pfx), os / 8);
                let lower = v(os, m);
                // The bounds are inclusive (SDM Vol.2A p.3-105 Operation,
                // APM Vol.3 p.121). On Emerald Rapids a failing lower
                // bound takes #BR before an upper bound #PF, so keep
                // the second read on the right of the short-circuit OR.
                // Zen 4 fetches both bounds before comparing.
                let outside : bool = if vendor == Vendor_Intel then {
                  signed(index) < signed(lower) | signed(v(os, upper)) < signed(index)
                } else {
                  let hi = v(os, upper);
                  let below : bit = is_gt(lower, index);
                  let above : bit = is_gt(index, hi);
                  (below | above) == bitone
                };
                if outside then raise_BR()
              },
            }
          }
        }
      },

      // 63: MOVSXD r64, r/m32 in 64-bit mode; ARPL r/m16, r16 in protected
      // and compatibility mode (SDM Vol.2A ARPL: "not encodable in 64-bit
      // mode", #UD in real-address mode)
      99 => {
        if cur_mode == LongMode then {
          let (reg, src) = fetch_modrm(pfx);
          if pfx.rex_w then {
            v(reg) = sign_extend(64, read_mov_rm(32, src))
          } else {
            let os = opsize(pfx);
            // With 66h, Zen 4 reads a dword and writes only a word.
            // Emerald Rapids reads a word (SDM Vol. 2B p. 4-120).
            if os == 16 & vendor == Vendor_AMD then
              v(reg) = read_mov_rm(32, src)[15..0]
            else
              v(reg) = read_mov_rm(os, src)
          }
        } else if cur_mode == RealMode | cur_mode == Virtual8086Mode then {
          raise_UD()
        } else {
          // IF DEST[RPL] < SRC[RPL] THEN ZF := 1; DEST[RPL] := SRC[RPL]
          // ELSE ZF := 0.  Only ZF is affected.
          let (reg, dest) = fetch_modrm(pfx);
          let d : word = v(16, dest);
          let s : word = v(16, reg);
          if unsigned(d[1..0]) < unsigned(s[1..0]) then {
            ZF = 0b1;
            v(dest) = d[15..2] @ s[1..0]
          } else {
            ZF = 0b0
          }
        }
      },

      // 68: PUSH imm16/32 (d64, Iz)
      104 => {
        let os = opsize_default64(pfx);
        let imm : qword = sign_extend(fetch(if os == 16 then 2 else 4));
        exec_push_imm(imm[(os - 1) .. 0])
      },

      // 69: IMUL r, r/m, imm (3-operand, Iz)
      105 => {
        let 'os = opsize(pfx);
        let (reg, src) = fetch_modrm(pfx);
        // Fetch imm BEFORE reading src so decode_pos is final for RIP-relative fixup
        let imm : qword = sign_extend(fetch(if os == 16 then 2 else 4));
        let src_val = v(os, src);
        let product : int = signed(src_val[os - 1 .. 0]) * signed(imm[os - 1 .. 0]);
        let result : qword = to_bits_truncate(product);
        let w : bits('os * 2) = to_bits_truncate(product);
        CF = is_nonzero(w['os * 2 - 1 .. 'os] ^ sign_extend(w['os - 1]));
        OF = CF;
        // SDM: SF, ZF, AF, PF are undefined after IMUL.
        SF = undefined;
        ZF = undefined;
        AF = undefined;
        PF = undefined;
        v(reg) = result[(os - 1) .. 0]
      },

      // 6A: PUSH imm8 (d64, sign-extended)
      106 => {
        let os = opsize_default64(pfx);
        let imm : qword = sign_extend(fetch(1));
        exec_push_imm(imm[(os - 1) .. 0])
      },

      // 6B: IMUL r, r/m, imm8 (3-operand, Ib sign-extended)
      107 => {
        let 'os = opsize(pfx);
        let (reg, src) = fetch_modrm(pfx);
        // Fetch imm BEFORE reading src so decode_pos is final for RIP-relative fixup
        let imm : qword = sign_extend(fetch(1));
        let src_val = v(os, src);
        let product : int = signed(src_val[os - 1 .. 0]) * signed(imm[os - 1 .. 0]);
        let result : qword = to_bits_truncate(product);
        let w : bits('os * 2) = to_bits_truncate(product);
        CF = is_nonzero(w['os * 2 - 1 .. 'os] ^ sign_extend(w['os - 1]));
        OF = CF;
        // SDM: SF, ZF, AF, PF are undefined after IMUL.
        SF = undefined;
        ZF = undefined;
        AF = undefined;
        PF = undefined;
        v(reg) = result[(os - 1) .. 0]
      },

      // 6C: INSB — Input byte from port DX to ES:[RDI]
      108 => {
        let rep = pfx.has_rep | pfx.has_repne;
        check_io_access(v(RDX), 8, true, if rep then IO_rep_string else IO_string);
        let asz = get_address_size(pfx);
        if rep then exec_rep(REP_rep, STR_ins, 8, asz, pfx)
        else exec_ins(8, asz)
      },
      // 6D: INSW/INSD — Input word/dword from port DX to ES:[RDI]
      109 => {
        let os = opsize(pfx);
        let rep = pfx.has_rep | pfx.has_repne;
        check_io_access(v(RDX), os, true, if rep then IO_rep_string else IO_string);
        let asz = get_address_size(pfx);
        if rep then exec_rep(REP_rep, STR_ins, os, asz, pfx)
        else exec_ins(os, asz)
      },
      // 6E: OUTSB — Output byte from DS:[RSI] to port DX
      110 => {
        let rep = pfx.has_rep | pfx.has_repne;
        check_io_access(v(RDX), 8, false, if rep then IO_rep_string else IO_string);
        let asz = get_address_size(pfx);
        if rep then exec_rep(REP_rep, STR_outs, 8, asz, pfx)
        else exec_outs(8, asz, pfx)
      },
      // 6F: OUTSW/OUTSD — Output word/dword from DS:[RSI] to port DX
      111 => {
        let os = opsize(pfx);
        let rep = pfx.has_rep | pfx.has_repne;
        check_io_access(v(RDX), os, false, if rep then IO_rep_string else IO_string);
        let asz = get_address_size(pfx);
        if rep then exec_rep(REP_rep, STR_outs, os, asz, pfx)
        else exec_outs(os, asz, pfx)
      },

      // 70-7F: Jcc rel8 (forced64)
      op if 112 <= op & op <= 127 => {
        let cc : cc_idx = op - 112;
        let offset : qword = sign_extend(fetch(1));
        if eval_cc(cc) == 0b1 then {
          let os = opsize_forced64(pfx);
          branch_near(relative_target(os, offset))
        }
      },

      // 80/82: Group 1 — ALU r/m8, imm8. SDM Vol.3B 25.15
      // defines 82h as the 80h alias outside 64-bit mode only.
      // (A guard rather than an or-pattern: the official Sail parser
      // does not accept `128 | 130 =>`.)
      op if op == 128 | op == 130 => {
        let (reg_field, dest) = fetch_modrm_raw(pfx);
        let imm : byte = fetch(1);
        // Even in 64-bit mode an instruction fetch fault precedes #UD.
        if op == 130 & cur_mode == LongMode then raise_UD();
        let alu_op = group1_op(reg_field);
        check_lock_rm(pfx, dest, alu_op == ALU_CMP);
        exec_alu_rm_imm(alu_op, dest, imm, 8)
      },

      // 81: Group 1 — ALU r/m, imm (Iz)
      129 => {
        let os = opsize(pfx);
        let (reg_field, dest) = fetch_modrm_raw(pfx);
        let imm : qword = sign_extend(fetch(if os == 16 then 2 else 4));
        let alu_op = group1_op(reg_field);
        check_lock_rm(pfx, dest, alu_op == ALU_CMP);
        exec_alu_rm_imm(alu_op, dest, imm[(os - 1) .. 0], os)
      },

      // 83: Group 1 — ALU r/m, imm8 (sign-extended)
      131 => {
        let os = opsize(pfx);
        let (reg_field, dest) = fetch_modrm_raw(pfx);
        let imm : qword = sign_extend(fetch(1));
        let alu_op = group1_op(reg_field);
        check_lock_rm(pfx, dest, alu_op == ALU_CMP);
        exec_alu_rm_imm(alu_op, dest, imm[(os - 1) .. 0], os)
      },

      // 84: TEST r/m8, r8
      132 => {
        let (reg, src) = fetch_modrm(pfx);
        if pfx.has_lock then raise_UD();
        update_flags_logic(v(8, src) & v(8, reg))
      },

      // 85: TEST r/m, r
      133 => {
        let os = opsize(pfx);
        let (reg, src) = fetch_modrm(pfx);
        if pfx.has_lock then raise_UD();
        update_flags_logic(v(os, src) & v(os, reg))
      },

      // 86: XCHG r/m8, r8
      134 => {
        let (reg, dest) = fetch_modrm(pfx);
        check_lock_rm(pfx, dest, false);
        // XCHG with a memory operand is locked with or without LOCK.
        match dest { RM_mem(_) => locked_insn = true, RM_reg(_) => () };
        let tmp : byte = read_rmw(dest);
        v(dest) = v(8, reg);
        v(reg) = tmp
      },

      // 87: XCHG r/m, r
      135 => {
        let os = opsize(pfx);
        let (reg, dest) = fetch_modrm(pfx);
        check_lock_rm(pfx, dest, false);
        // XCHG with a memory operand is locked with or without LOCK.
        match dest { RM_mem(_) => locked_insn = true, RM_reg(_) => () };
        let tmp = read_rmw(os, dest);
        v(dest) = v(os, reg);
        v(reg) = tmp
      },

      // 88: MOV r/m8, r8
      136 => {
        let (reg, dest) = fetch_modrm(pfx);
        v(dest) = v(8, reg)
      },

      // 89: MOV r/m, r
      137 => {
        let os = opsize(pfx);
        let (reg, dest) = fetch_modrm(pfx);
        write_mov_rm(dest, v(os, reg))
      },

      // 8A: MOV r8, r/m8
      138 => {
        let (reg, src) = fetch_modrm(pfx);
        v(reg) = v(8, src)
      },

      // 8B: MOV r, r/m
      139 => {
        let os = opsize(pfx);
        let (reg, src) = fetch_modrm(pfx);
        v(reg) = read_mov_rm(os, src)
      },

      // 8C: MOV r/m16, sreg
      140 => {
        let (reg_field, dest) = fetch_modrm_raw(pfx);
        if reg_field > 5 then raise_UD();
        assert(reg_field <= 5);
        let seg : segreg_idx = reg_field;
        match dest {
          RM_reg(r) => {
            let os = opsize(pfx);
            v(r) = zero_extend(os, read_segreg(seg))
          },
          RM_mem(m) => write_mov_mem(m, read_segreg(seg)),
        }
      },

      // 8D: LEA r, m
      141 => {
        let os = opsize(pfx);
        let (reg, src) = fetch_modrm(pfx);
        match src {
          RM_mem(m) => v(reg) = m.addr[(os - 1) .. 0],
          RM_reg(_) => raise_UD(),
        }
      },

      // 8E: MOV sreg, r/m16
      142 => {
        let (reg_field, src) = fetch_modrm_raw(pfx);
        if reg_field > 5 then raise_UD();
        assert(reg_field <= 5);
        let seg : segreg_idx = reg_field;
        if seg == CS then raise_UD();
        load_data_segment_register(seg, read_mov_rm(16, src));
        // Loading SS starts the one-instruction shadow that holds interrupts
        // and the single-step trap (SDM Vol.3A §7.8.3); LSS does not.
        if seg == SS then ss_shadow = 2
      },

      // 8F /0: POP r/m (default64)
      // SDM: "If the RSP register is used as a base register for addressing
      // a destination operand in memory, the POP instruction computes the
      // effective address of the operand after it increments the RSP register."
      143 => {
        let modrm = fetch(1);
        let reg_field : range(0, 7) = unsigned(modrm[5..3]);
        if reg_field != 0 then raise_UD();
        let os = opsize_default64(pfx);
        let mod_field : range(0, 3) = unsigned(modrm[7..6]);
        if mod_field == 3 then {
          if pfx.has_lock then raise_UD();
          let idx = unsigned(pfx.rex_b @ modrm[2..0]);
          exec_pop_reg(idx, os)
        } else {
          // Finish fetching SIB and displacement before touching the
          // stack. Compute the change at SS.B width so a 16-bit SP
          // wrap also gives the right address for [ESP].
          let sp = v(stack_addr_size(), RSP);
          let delta = zero_extend(64, sp + os / 8) - zero_extend(64, sp);
          let dest = modrm_rm_adjust_sp(modrm, pfx, delta);
          if pfx.has_lock then raise_UD();
          let a : qword = zero_extend(pop(os));
          match dest {
            RM_mem(m) => v(m) = a[(os - 1) .. 0],
            _ => raise_UD(),
          }
        }
      },

      // F3 90 is PAUSE. With REX.B, Zen 4 selects XCHG rAX,r8
      // even with F3 (APM Vol.3 XCHG). Emerald Rapids recognizes
      // PAUSE first. F2 has no such effect on either CPU, and the
      // adjacent 91-97 encodings always select XCHG.
      144 => {
        if pfx.has_rep & (pfx.rex_b == bitzero | vendor == Vendor_Intel) then
          vmx_exit_if_pause()
        else if pfx.rex_b == bitone then
          exec_xchg_reg_reg(RAX, R8, opsize(pfx))
      },

      // 91-97: XCHG rAX, r
      op if 145 <= op & op <= 151 => {
        let reg_field : range(0, 7) = op - 144;
        let reg = unsigned(pfx.rex_b @ to_bits(3, reg_field));
        let os = opsize(pfx);
        exec_xchg_reg_reg(RAX, reg, os)
      },

      // 98: CBW/CWDE/CDQE
      152 => {
        let os = opsize(pfx);
        v(RAX) = sign_extend(os, v(os / 2, RAX))
      },

      // 99: CWD/CDQ/CQO
      153 => {
        let os = opsize(pfx);
        v(RDX) = sign_extend(os, v(os, RAX)[os - 1])
      },

      // 9A: CALL ptr16:16/ptr16:32 — Far call, immediate
      // Invalid in 64-bit mode. Encoding: offset (16/32 bits) then selector (16 bits).
      154 => {
        if cur_mode == LongMode then raise_UD();
        let os = opsize(pfx);
        assert(os <= 32);
        let offset : qword = zero_extend(fetch(if os == 16 then 2 else 4));
        let selector : word = fetch(2);
        exec_far_call(selector, offset, os)
      },

      // 9B: FWAIT/WAIT: #NM if CR0.MP and CR0.TS are both set, whatever
      // CR0.EM (SDM Vol.3A §2.5, Table 2-2)
      155 => {
        if CR0[1] == 0b1 & CR0[3] == 0b1 then raise_NM();
        check_pending_x87();
        __wait()
      },

      // 9C: PUSHF (default64)
      // SDM: push(RFLAGS AND 00FCFFFFH) — RF (bit 16) and VM (bit 17) cleared.
      156 => {
        let os = opsize_default64(pfx);
        var flags = read_rflags() & 0x0000000000FCFFFF;
        if cur_mode == Virtual8086Mode & IOPL != 0b11 then {
          if CR4[0] == bitzero | os != 16 then raise_GP0();
          flags[9] = VIF;
          flags[13..12] = 0b11
        };
        exec_push_imm(flags[(os - 1) .. 0])
      },

      // 9D: POPF (default64)
      // At CPL 0: all flags except RF, VIP, VIF, VM modifiable.
      // RF is always cleared (cleared at start of every instruction).
      // For 16-bit: only lower 16 bits affect flags (IOPL modifiable at CPL 0,
      // but AC/ID are above bit 15 and are NOT modified).
      157 => {
        let os = opsize_default64(pfx);
        let virtualize = cur_mode == Virtual8086Mode & IOPL != 0b11;
        if virtualize & (CR4[0] == bitzero | os != 16) then raise_GP0();
        var v : qword = zero_extend(pop(os));
        if virtualize then {
          if v[8] == bitone | (VIP == bitone & v[9] == bitone) then raise_GP0();
          VIF = v[9]
        };
        let cpl2 = to_bits(2, cur_cpl);
        v[13..12] = blend(IOPL, v[13..12], is_eq(cpl2, 0b00));
        v[9] = blend(IF_flag, v[9], is_le_u(cpl2, v[13..12]));
        match os {
          16 => { v[18] = AC_flag; v[21] = ID; write_rflags(v) },
          32 => write_rflags(v),
          64 => { write_rflags(v); RF = 0b0 },
        }
      },

      // 9E: SAHF
      158 => {
        let ah = GPR[RAX][15..8];
        CF = ah[0];
        PF = ah[2];
        AF = ah[4];
        ZF = ah[6];
        SF = ah[7]
      },

      // 9F: LAHF — AH := RFLAGS[7:0] = SF:ZF:0:AF:0:PF:1:CF
      159 => GPR[RAX][15..8] = SF @ ZF @ 0b0 @ AF @ 0b0 @ PF @ 0b1 @ CF,

      // A0: MOV AL, moffs8
      160 => {
        let moffs : qword = zero_extend(fetch(get_address_size(pfx) / 8));
        let addr : MemRef = struct { seg = resolve_seg(pfx, DS), addr = moffs };
        v(RAX) = read_mem(8, addr);
      },

      // A1: MOV rAX, moffs
      161 => {
        let os = opsize(pfx);
        let moffs : qword = zero_extend(fetch(get_address_size(pfx) / 8));
        let addr : MemRef = struct { seg = resolve_seg(pfx, DS), addr = moffs };
        v(RAX) = read_mov_mem(os, addr)
      },

      // A2: MOV moffs8, AL
      162 => {
        let moffs : qword = zero_extend(fetch(get_address_size(pfx) / 8));
        let addr : MemRef = struct { seg = resolve_seg(pfx, DS), addr = moffs };
        write_mem(addr, v(8, RAX))
      },

      // A3: MOV moffs, rAX
      163 => {
        let os = opsize(pfx);
        let moffs : qword = zero_extend(fetch(get_address_size(pfx) / 8));
        let addr : MemRef = struct { seg = resolve_seg(pfx, DS), addr = moffs };
        write_mov_mem(addr, v(os, RAX))
      },

      // A4: MOVSB
      164 => {
        let asz = get_address_size(pfx);
        if pfx.has_rep | pfx.has_repne then exec_rep(REP_rep, STR_movs, 8, asz, pfx)
        else exec_movs(8, asz, pfx)
      },

      // A5: MOVSW/MOVSD/MOVSQ
      165 => {
        let os = opsize(pfx);
        let asz = get_address_size(pfx);
        if pfx.has_rep | pfx.has_repne then exec_rep(REP_rep, STR_movs, os, asz, pfx)
        else exec_movs(os, asz, pfx)
      },

      // A6: CMPSB
      166 => {
        let asz = get_address_size(pfx);
        if pfx.has_rep then exec_rep(REP_repe, STR_cmps, 8, asz, pfx)
        else if pfx.has_repne then exec_rep(REP_repne, STR_cmps, 8, asz, pfx)
        else exec_cmps(8, asz, pfx)
      },

      // A7: CMPSW/CMPSD/CMPSQ
      167 => {
        let os = opsize(pfx);
        let asz = get_address_size(pfx);
        if pfx.has_rep then exec_rep(REP_repe, STR_cmps, os, asz, pfx)
        else if pfx.has_repne then exec_rep(REP_repne, STR_cmps, os, asz, pfx)
        else exec_cmps(os, asz, pfx)
      },

      // A8: TEST AL, imm8
      168 => {
        let imm : qword = zero_extend(fetch(1));
        if pfx.has_lock then raise_UD();
        let a : qword = zero_extend(v(8, RAX));
        let result = a & imm;
        update_flags_logic(result[7..0])
      },

      // A9: TEST rAX, imm (Iz)
      169 => {
        let os = opsize(pfx);
        let imm = sign_extend(os, fetch(if os == 16 then 2 else 4));
        if pfx.has_lock then raise_UD();
        let a = v(os, RAX);
        let result = a & imm;
        update_flags_logic(result)
      },

      // AA: STOSB
      170 => {
        let asz = get_address_size(pfx);
        if pfx.has_rep | pfx.has_repne then exec_rep(REP_rep, STR_stos, 8, asz, pfx)
        else exec_stos(8, asz)
      },

      // AB: STOSW/STOSD/STOSQ
      171 => {
        let os = opsize(pfx);
        let asz = get_address_size(pfx);
        if pfx.has_rep | pfx.has_repne then exec_rep(REP_rep, STR_stos, os, asz, pfx)
        else exec_stos(os, asz)
      },

      // AC: LODSB
      172 => {
        let asz = get_address_size(pfx);
        if pfx.has_rep | pfx.has_repne then exec_rep(REP_rep, STR_lods, 8, asz, pfx)
        else exec_lods(8, asz, pfx)
      },

      // AD: LODSW/LODSD/LODSQ
      173 => {
        let os = opsize(pfx);
        let asz = get_address_size(pfx);
        if pfx.has_rep | pfx.has_repne then exec_rep(REP_rep, STR_lods, os, asz, pfx)
        else exec_lods(os, asz, pfx)
      },

      // AE: SCASB
      174 => {
        let asz = get_address_size(pfx);
        if pfx.has_rep then exec_rep(REP_repe, STR_scas, 8, asz, pfx)
        else if pfx.has_repne then exec_rep(REP_repne, STR_scas, 8, asz, pfx)
        else exec_scas(8, asz)
      },

      // AF: SCASW/SCASD/SCASQ
      175 => {
        let os = opsize(pfx);
        let asz = get_address_size(pfx);
        if pfx.has_rep then exec_rep(REP_repe, STR_scas, os, asz, pfx)
        else if pfx.has_repne then exec_rep(REP_repne, STR_scas, os, asz, pfx)
        else exec_scas(os, asz)
      },

      // B0-B7: MOV r8, imm8
      op if 176 <= op & op <= 183 => {
        // Without REX, registers 4-7 map to AH/CH/DH/BH (high byte).
        let gpr_idx = unsigned(pfx.rex_b @ to_bits(3, op - 176));
        let reg : GPRRef = struct { gpr_idx = gpr_idx, has_rex = pfx.has_rex };
        v(reg) = fetch(1)
      },

      // B8-BF: MOV r, imm (Iv)
      op if 184 <= op & op <= 191 => {
        let reg = unsigned(pfx.rex_b @ to_bits(3, op - 184));
        let os = opsize(pfx);
        v(reg) = fetch(os / 8)
      },

      // C0: Group 2 — shift r/m8 by imm8
      192 => {
        let (reg_field, dest) = fetch_modrm_raw(pfx);
        let count = fetch(1);
        exec_shift_rm(reg_field, dest, count, 8)
      },

      // C1: Group 2 — shift r/m by imm8
      193 => {
        let os = opsize(pfx);
        let (reg_field, dest) = fetch_modrm_raw(pfx);
        let count = fetch(1);
        exec_shift_rm(reg_field, dest, count, os)
      },

      // C2: RET near imm16, at the operand size of a near branch
      // (opsize_forced64).
      194 => {
        let imm = fetch(2);
        let os = opsize_forced64(pfx);
        // step() restores RSP if the popped target faults.
        branch_near(zero_extend(pop(os)));
        release_return_bytes(imm)
      },

      // C3: RET near, at the operand size of a near branch
      // (opsize_forced64).
      195 => branch_near(zero_extend(pop(opsize_forced64(pfx)))),

      // C4: LES r, m16:16/32 or VEX3. In non-64-bit mode mod=11
      // identifies VEX (SDM Vol.2A §2.3.5). LES requires memory.
      196 => {
        let byte2 : byte = fetch(1);
        if cur_mode == LongMode | byte2[7..6] == 0b11 then
          dispatch_vex_with_byte2(0xC4, byte2, pfx)
        else {
          if pfx.has_lock then raise_UD();
          let os = opsize(pfx);
          let reg = modrm_reg(byte2, pfx);
          let src = modrm_rm(byte2, pfx);
          match src {
            RM_mem(m) => {
              let (far_offset, selector) = read_far_pointer(os, get_address_size(pfx), m);
              load_data_segment_register(ES, selector);
              // SDM LDS/LES/LFS/LGS/LSS: commit only the operand-sized
              // offset after validating the selector (r16 preserves high bits).
              v(reg) = far_offset[os - 1 .. 0]
            },
            RM_reg(_) => raise_UD(),  // unreachable: mod=11 handled above
          }
        }
      },

      // C5: LDS r, m16:16/32 (non-64-bit) or 2-byte VEX prefix
      // Same VEX/LDS distinction as C4/LES above.
      197 => {
        if cur_mode == LongMode then {
          if vex_after_legacy_prefix(pfx) then raise_UD();
          dispatch_vex(0xC5, pfx)
        } else {
          let byte2 = fetch(1);
          if byte2[7..6] == 0b11 then {
            if vex_after_legacy_prefix(pfx) then raise_UD();
            dispatch_vex_with_byte2(0xC5, byte2, pfx)
          } else {
            let os = opsize(pfx);
            let reg = modrm_reg(byte2, pfx);
            let src = modrm_rm(byte2, pfx);
            match src {
              RM_mem(m) => {
                let (far_offset, selector) = read_far_pointer(os, get_address_size(pfx), m);
                load_data_segment_register(DS, selector);
                v(reg) = far_offset[os - 1 .. 0]
              },
              RM_reg(_) => raise_UD(),
            }
          }
        }
      },

      // C6/C7 /0: MOV. C6/C7 F8: XABORT/XBEGIN. Even when RTM
      // is unavailable both CPUs fetch the immediate before #UD.
      op if op == 198 | op == 199 => {
        let modrm = fetch(1);
        let dest = modrm_rm(modrm, pfx);
        let os = opsize(pfx);
        let n : {1, 2, 4} = if op == 198 then 1 else if os == 16 then 2 else 4;
        let imm : qword = sign_extend(fetch(n));
        if pfx.has_lock then raise_UD();
        if modrm == 0xF8 then {
          if op == 198 then {
            // XABORT is a NOP outside transactional execution.
            if ~(rtm_force_abort) then raise_UD()
          } else {
            if ~(rtm_force_abort) then raise_UD();
            // SDM Vol. 2D p. 6-29: even rel16 uses the full EIP or
            // RIP. Check the fallback target before writing EAX.
            branch_near(relative_target(if cur_mode == LongMode then 64 else 32, imm));
            // RTM reports status in EAX (SDM Vol. 1 Table 17-1).
            // Only 64-bit mode defines the upper half of RAX.
            v(RAX) = 0x00000000
          }
        } else {
          if modrm[5..3] != 0b000 then raise_UD();
          if op == 198 then v(dest) = imm[7..0]
          else write_mov_rm(dest, imm[os - 1 .. 0])
        }
      },

      // C8: ENTER imm16, imm8 (SDM Vol.2A ENTER, Operation).  The frame
      // pointers of the outer levels are read through SS at rBP minus
      // multiples of the operand size, rBP being as wide as the stack
      // address size ("RBP := RBP - 2; Push([RBP])" for a 16-bit operand
      // in 64-bit mode).  RBP itself is written once, at the end, so that
      // a fault leaves it unchanged (step() restores RSP).
      200 => {
        let size = fetch(2);
        let level = fetch(1);
        let os = opsize_default64(pfx);
        let 'sas = stack_addr_size();
        let nesting : range(0, 31) = unsigned(level) % 32;
        push(v(os, RBP));
        let frame_temp = v(os, RSP);
        if nesting > 1 then {
          var fp : bits('sas) = v(sas, RBP);
          foreach (i from 1 to (nesting - 1)) {
            fp = fp - os / 8;
            let m : MemRef = struct { seg = SS, addr = zero_extend(fp) };
            push(read_mem(os, m))
          }
        };
        if nesting >= 1 then push(frame_temp);
        // "The ENTER instruction causes a page fault whenever a write
        // using the final value of the stack pointer (within the current
        // stack segment) would do so" (SDM Vol.2A ENTER p.3-295), which
        // gives neither the size of that write nor its place among the
        // pushes.  The APM's Operation gives both: after the pushes,
        // "WRITE_MEM.v [SS:RSP.s] = temp_unused // ENTER finishes with a
        // memory write check on the final stack pointer, but no write
        // actually occurs" (Vol.3 ENTER p.183); the model follows it on
        // both vendors.  Neither manual says whether the pushes stay in
        // memory when the check faults; in the model they do.
        let final_sp : bits('sas) = v(sas, RSP) - zero_extend(size);
        let m : MemRef = struct { seg = SS, addr = zero_extend(final_sp) };
        check_crossing_pages(seg_linear_write(m, os / 8), os / 8, PT_Write);
        v(RBP) = frame_temp;
        v(RSP) = final_sp
      },

      // C9: LEAVE — RSP := RBP, then POP RBP
      // StackAddrSize determines which portion of RBP is used for the
      // stack pointer assignment: 64-bit in long mode, 32/16 otherwise.
      // OperandSize (16/32/64) controls the width of the POP.
      201 => {
        let os = opsize_default64(pfx);
        let sas = stack_addr_size();
        v(RSP) = v(sas, RBP);
        v(RBP) = pop(os)
      },

      // CA: RETF imm16 — Far return with stack adjustment
      // CB: RETF — Far return
      // In 64-bit mode, default operand size for far RET is 32; REX.W makes it 64.
      // Same-privilege: pop RIP, CS only.
      // Outer-privilege (RPL of new CS > CPL): also pop RSP, SS. (SDM Vol.2 RET)
      202 => exec_retf(pfx, fetch(2)),
      203 => exec_retf(pfx, 0x0000),

      // CC: INT 3 — trap (saved RIP points past the INT3 byte)
      // SDM: software interrupt, no error code pushed, gate DPL check applies.
      // Without an IDT (user mode) the fault is reported with RIP already
      // past the instruction, as the pushed return address would be.
      204 => {
        if system_mode then {
          sw_return_rip = Some(decode_pos);
          next_event_type = Some(0b110);
          deliver_exception(3, 0x00000000, EV_SoftwareInt);
          next_rip = Some(RIP)  // deliver_exception set RIP to handler
        } else {
          RIP = decode_pos;
          sw_return_rip = Some(decode_pos);
          __software_interrupt(0x03)
        }
      },

      // CD: INT imm8
      // SDM: software interrupt, no error code pushed, gate DPL check applies.
      205 => {
        let imm = fetch(1);
        if redirect_vm86_interrupt(unsigned(imm), decode_pos) then return ();
        if system_mode then {
          sw_return_rip = Some(decode_pos);
          deliver_exception(unsigned(imm), 0x00000000, EV_SoftwareInt);
          next_rip = Some(RIP)  // deliver_exception set RIP to handler
        } else {
          RIP = decode_pos;
          sw_return_rip = Some(decode_pos);
          __software_interrupt(imm)
        }
      },

      // CE: INTO — Interrupt on Overflow (SDM Vol.2A INT n/INTO/INT3/INT1)
      // #UD in 64-bit mode. If OF=1, generates #OF (vector 4).
      206 => {
        if cur_mode == LongMode then raise_UD();
        if OF == 0b1 then {
          if system_mode then {
            sw_return_rip = Some(decode_pos);
            next_event_type = Some(0b110);
            deliver_exception(EXN_OF, 0x00000000, EV_SoftwareInt);
            next_rip = Some(RIP)
          } else {
            RIP = decode_pos;
            sw_return_rip = Some(decode_pos);
            __software_interrupt(0x04)
          }
        }
      },

      // CF: IRET/IRETD/IRETQ
      207 => {
        // Intel unblocks NMIs when IRET starts, even on a fault (SDM
        // Vol. 3A §7.7.2). AMD waits for completion (APM Vol. 2 §8.1.4).
        nmi_blocked = nmi_blocked & vendor == Vendor_AMD;
        exec_iret(opsize(pfx));
        nmi_blocked = false;
        umonitor_armed = false
      },

      // D0: Group 2 — shift r/m8 by 1
      208 => {
        let (reg_field, dest) = fetch_modrm_raw(pfx);
        exec_shift_rm(reg_field, dest, 0x01, 8)
      },

      // D1: Group 2 — shift r/m by 1
      209 => {
        let os = opsize(pfx);
        let (reg_field, dest) = fetch_modrm_raw(pfx);
        exec_shift_rm(reg_field, dest, 0x01, os)
      },

      // D2: Group 2 — shift r/m8 by CL
      210 => {
        let (reg_field, dest) = fetch_modrm_raw(pfx);
        let count : byte = v(RCX);
        exec_shift_rm(reg_field, dest, count, 8)
      },

      // D3: Group 2 — shift r/m by CL
      211 => {
        let os = opsize(pfx);
        let (reg_field, dest) = fetch_modrm_raw(pfx);
        let count : byte = v(RCX);
        exec_shift_rm(reg_field, dest, count, os)
      },

      // D4: AAM — ASCII Adjust AX After Multiply (SDM Vol.2A)
      // #UD in 64-bit mode. D4 ib: AH := AL / imm8; AL := AL MOD imm8.
      // #DE if imm8 == 0.
      212 => {
        if cur_mode == LongMode then raise_UD();
        let imm = fetch(1);
        if imm == 0x00 then raise_DE();
        let temp_al : byte = v(RAX);
        let divisor = unsigned(imm);
        assert(divisor > 0);
        v(RAX) = to_bits(8, unsigned(temp_al) / divisor) @ to_bits(8, unsigned(temp_al) % divisor);
        update_SF_ZF_PF(v(8, RAX));
        OF = undefined;
        AF = undefined;
        CF = undefined
      },

      // D5: AAD — ASCII Adjust AX Before Division (SDM Vol.2A)
      // #UD in 64-bit mode. D5 ib: AL := (AL + AH * imm8) AND FFH; AH := 0.
      213 => {
        if cur_mode == LongMode then raise_UD();
        let imm = fetch(1);
        let temp_al = v(8, RAX);
        let temp_ah = v(16, RAX)[15..8];
        let result : byte = to_bits(8, (unsigned(temp_al) + unsigned(temp_ah) * unsigned(imm)) % 256);
        v(RAX) = 0x00 @ result;
        update_SF_ZF_PF(result);
        OF = undefined;
        AF = undefined;
        CF = undefined
      },

      // D6: SALC outside 64-bit mode, UDB in 64-bit mode (SDM Vol. 2B p. 4-608)
      // AL := 0 - CF (0xFF if CF=1, 0x00 if CF=0). No flags affected.
      214 => {
        if cur_mode == LongMode then raise_UD();
        v(RAX) = sign_extend(8, CF);
      },

      // D7: XLAT/XLATB
      215 => {
        // SDM Vol.2D, XLAT: DS:(E)BX + unsigned AL, with segment
        // override support. Truncate the effective offset to address size
        // before adding the segment base (Vol.1, address calculations).
        let asz = get_address_size(pfx);
        let al : qword = zero_extend(v(8, RAX));
        let sum : qword = zero_extend(v(asz, RBX)) + al;
        let seg : segreg_idx = match pfx.seg_override {
          Some(s) => s,
          None() => DS,
        };
        let src : MemRef = struct { seg = seg, addr = zero_extend(sum[asz - 1 .. 0]) };
        v(RAX) = read_mem(8, src)
      },

      // D8-DF: x87 FPU
      op if 216 <= op & op <= 223 => dispatch_x87(opcode, pfx),

      // E0: LOOPNE/LOOPNZ rel8
      224 => {
        let rel = fetch(1);
        let asz = get_address_size(pfx);
        exec_loop(rel, LOOP_ne, asz, opsize_forced64(pfx))
      },

      // E1: LOOPE/LOOPZ rel8
      225 => {
        let rel = fetch(1);
        let asz = get_address_size(pfx);
        exec_loop(rel, LOOP_e, asz, opsize_forced64(pfx))
      },

      // E2: LOOP rel8
      226 => {
        let rel = fetch(1);
        let asz = get_address_size(pfx);
        exec_loop(rel, LOOP_always, asz, opsize_forced64(pfx))
      },

      // E3: JCXZ/JECXZ/JRCXZ rel8
      // Address size selects CX (16), ECX (32), or RCX (64).
      227 => {
        let rel : qword = sign_extend(fetch(1));
        // Bound first: the Lean backend cannot infer a size computed inline.
        let asz = get_address_size(pfx);
        let count_reg = v(asz, RCX);
        if count_reg == zeros() then {
          let os = opsize_forced64(pfx);
          branch_near(relative_target(os, rel))
        }
      },

      // E4: IN AL, imm8
      228 => {
        let port : word = zero_extend(fetch(1));
        check_io_access(port, 8, true, IO_imm);
        exec_in(port, 8)
      },

      // E5: IN eAX, imm8
      229 => {
        let port : word = zero_extend(fetch(1));
        let os = opsize(pfx);
        check_io_access(port, os, true, IO_imm);
        exec_in(port, os)
      },

      // E6: OUT imm8, AL
      230 => {
        let port : word = zero_extend(fetch(1));
        check_io_access(port, 8, false, IO_imm);
        exec_out(port, 8)
      },

      // E7: OUT imm8, eAX
      231 => {
        let port : word = zero_extend(fetch(1));
        let os = opsize(pfx);
        check_io_access(port, os, false, IO_imm);
        exec_out(port, os)
      },

      // E8: CALL rel16/rel32 (forced64)
      232 => {
        let rs = opsize_rel(pfx);
        let offset : qword = sign_extend(fetch(rs / 8));
        let os = opsize_forced64(pfx);
        call_near(os, relative_target(os, offset))
      },

      // E9: JMP rel16/rel32 (forced64)
      233 => {
        let os = opsize_forced64(pfx);
        let rs = opsize_rel(pfx);
        let offset : qword = sign_extend(fetch(rs / 8));
        branch_near(relative_target(os, offset))
      },

      // EA: JMP ptr16:16/ptr16:32 — Far jump, immediate
      // Invalid in 64-bit mode. Encoding: offset (16/32 bits) then selector (16 bits).
      234 => {
        if cur_mode == LongMode then raise_UD();
        let os = opsize(pfx);
        let offset : qword = zero_extend(fetch(if os == 16 then 2 else 4));
        let selector : word = fetch(2);
        exec_far_jmp(selector, offset, os)
      },

      // EB: JMP rel8 (forced64)
      235 => {
        let os = opsize_forced64(pfx);
        let rel : qword = sign_extend(fetch(1));
        branch_near(relative_target(os, rel))
      },

      // EC: IN AL, DX
      236 => {
        let port : word = v(RDX);
        check_io_access(port, 8, true, IO_dx);
        exec_in(port, 8)
      },

      // ED: IN eAX, DX
      237 => {
        let port : word = v(RDX);
        let os = opsize(pfx);
        check_io_access(port, os, true, IO_dx);
        exec_in(port, os)
      },

      // EE: OUT DX, AL
      238 => {
        let port : word = v(RDX);
        check_io_access(port, 8, false, IO_dx);
        exec_out(port, 8)
      },

      // EF: OUT DX, eAX
      239 => {
        let port : word = v(RDX);
        let os = opsize(pfx);
        check_io_access(port, os, false, IO_dx);
        exec_out(port, os)
      },

      // F1: INT1 / ICEBP — #DB (vector 1) as a trap: the saved RIP points
      // past the instruction, DR6 is unchanged natively, no error code, and unlike
      // INT n the gate's DPL is not checked (SDM Vol.2A INT n/INTO/INT3/INT1).
      241 => {
        DR6 = dr6_after_db(true);
        if system_mode then {
          sw_return_rip = Some(decode_pos);
          next_event_type = Some(0b101);
          deliver_exception(EXN_DB, 0x00000000, EV_Exception);
          next_rip = Some(RIP)
        } else {
          RIP = decode_pos;
          sw_return_rip = Some(decode_pos);
          __software_interrupt(0x01)
        }
      },

      // F4: HLT — SDM: #GP(0) if CPL > 0
      244 => {
        if cur_cpl != 0 then raise_GP0();
        vmx_exit_if_hlt();
        // HLT completes before the halt state is entered: execution resumes
        // at the following instruction (and SMM saves the post-HLT RIP,
        // SDM Vol.3 §34.10).  step() skips its RIP commit once
        // system_state != SysRunning, so commit the new RIP here.
        RIP = decode_pos;
        system_state = SysHalted
      },

      // F5: CMC
      245 => CF = ~(CF),

      // F6: Group 3 — unary byte operations
      246 => {
        let (reg_field, dest) = fetch_modrm_raw(pfx);
        dispatch_group3_byte(pfx, reg_field, dest)
      },

      // F7: Group 3 — unary word/dword/qword operations
      247 => {
        let os = opsize(pfx);
        let (reg_field, dest) = fetch_modrm_raw(pfx);
        dispatch_group3(pfx, reg_field, dest, os)
      },

      // F8: CLC
      248 => CF = 0b0,

      // F9: STC
      249 => CF = 0b1,

      // FA: CLI
      250 => exec_interrupt_flag(false),

      // FB: STI
      // SDM Vol.2B STI: inhibit only when IF was clear (a second STI with
      // IF already set does not extend the inhibition); exec_interrupt_flag
      // sets the shadow and handles VIF under VME/PVI.
      251 => exec_interrupt_flag(true),

      // FC: CLD
      252 => DF = 0b0,

      // FD: STD
      253 => DF = 0b1,

      // FE: Group 4 — INC/DEC r/m8
      254 => {
        let (reg_field, dest) = fetch_modrm_raw(pfx);
        // LOCK valid only for INC (/0) and DEC (/1) with memory
        if pfx.has_lock & reg_field >= 2 then raise_UD();
        check_lock_rm(pfx, dest, false);
        match reg_field {
          0 => v(dest) = exec_inc(read_rmw(8, dest)),
          1 => v(dest) = exec_dec(read_rmw(8, dest)),
          _ => raise_UD(),
        }
      },

      // FF: Group 5 — INC/DEC/CALL/JMP/PUSH r/m
      255 => {
        let (reg_field, dest) = fetch_modrm_raw(pfx);
        // LOCK valid only for INC (/0) and DEC (/1) with memory
        if pfx.has_lock & reg_field >= 2 then raise_UD();
        check_lock_rm(pfx, dest, false);
        dispatch_group5(reg_field, dest, pfx)
      },

      // Unhandled opcode
      _ => raise_UD(),
    }
  }
}
