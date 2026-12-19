// x86-64 — Operand types, decode helpers, and operand accessors

// =========================================================================
// Prefix state accumulated during prefix scanning
// =========================================================================

struct Prefixes = {
  has_lock : bool,
  has_repne : bool,     // F2
  has_rep : bool,       // F3
  seg_override : option(segreg_idx),
  has_opsize : bool,    // 66
  has_adsize : bit,     // 67
  rex_w : bool,
  rex_r : bit,
  rex_x : bit,
  rex_b : bit,
  has_rex : bool,       // any REX present (changes byte reg encoding)
  // VEX prefix fields
  vex_present : bool,   // VEX prefix was decoded
  vex_l : bool,         // vector length: false=128, true=256
  vex_vvvv : simd_idx,  // extra register operand (already complemented)
  vex_w : bool,         // VEX.W (like REX.W for some instructions)
  // EVEX prefix fields
  evex_present : bool,  // EVEX prefix was decoded
  evex_ll : range(0, 3),// vector length: 0=128, 1=256, 2=512
  evex_vvvvv : simd_idx,// 5-bit source register (vvvv + V')
  evex_aaa : kreg_idx,  // opmask register index (k0-k7)
  evex_z : bit,         // zeroing (1) vs merging (0)
  evex_b : bool,        // broadcast / rounding control
  evex_rr : bit,        // R' (extends reg to 5 bits)
}

val default_prefixes : unit -> Prefixes
function default_prefixes() = struct {
  has_lock = false,
  has_repne = false,
  has_rep = false,
  seg_override = None(),
  has_opsize = false,
  has_adsize = 0b0,
  rex_w = false,
  rex_r = 0b0,
  rex_x = 0b0,
  rex_b = 0b0,
  has_rex = false,
  vex_present = false,
  vex_l = false,
  vex_vvvv = 0,
  vex_w = false,
  evex_present = false,
  evex_ll = 0,
  evex_vvvvv = 0,
  evex_aaa = 0,
  evex_z = 0b0,
  evex_b = false,
  evex_rr = 0b0,
}

// =========================================================================
// Resolved ModR/M operand — either a register or memory address
// =========================================================================

// A resolved ModR/M operand: either a register index or a logical memory
// address (segment + effective address/offset).  Per SDM Vol.3A §3.4, the
// processor translates a logical address to a linear address by:
//   1. checking the offset against the segment limit (§6.3)
//   2. adding the segment base to the offset
// Both steps happen at memory-access time, not during decode.
union RM = {
  RM_reg : GPRRef,
  RM_mem : MemRef,
}

// SIMD register-or-memory operand (XMM/YMM/ZMM).
// Unlike RM (which carries a GPRRef), XRM carries a simd_idx directly.
union XRM = {
  XRM_reg : simd_idx,
  XRM_mem : MemRef,
}

// Extract simd_idx from XRM, raising #UD if it's a memory operand.
// Use for register-only SIMD instructions.
val xrm_reg : XRM -> simd_idx
function xrm_reg(xm) = match xm {
  XRM_reg(xi) => xi,
  XRM_mem(_)  => { raise_UD(); 0 },
}

// =========================================================================
// ALU operation codes (for the regular 00-3F pattern + Group 1)
// =========================================================================

enum ALUOp = {
  ALU_ADD,
  ALU_OR,
  ALU_ADC,
  ALU_SBB,
  ALU_AND,
  ALU_SUB,
  ALU_XOR,
  ALU_CMP,
}

// =========================================================================
// Shift/rotate operation codes (for Group 2)
// =========================================================================

// =========================================================================
// Mandatory prefix classification (for 2-byte+ opcodes)
// =========================================================================

enum MandatoryPrefix = {
  MP_NONE,
  MP_66,
  MP_F2,
  MP_F3,
}

// =========================================================================
// Decode state — mutable position tracking during fetch
// (decode_pos is defined in regs.sail so instruction implementations
// can access it for control-flow instructions)
// =========================================================================

// Fetch n bytes from the instruction stream. Returns bits(8*n).
// Uses PT_Execute access type for paging permission checks (NX bit).
// x86 instructions are at most 15 bytes; raises #GP(0) if exceeded.
val fetch : forall 'n, 'n > 0. int('n) -> bits(8 * 'n)
function fetch(n) = {
  if unsigned(decode_pos) - unsigned(insn_start) + n > 15 then {
    throw(Fault(EXN_GP, 0x00000000))
  };
  // The whole instruction must fit within CS.limit, including
  // operands fetched before a possible #UD (SDM Vol. 3A §6.3.1).
  if cur_mode != LongMode then check_seg_limit(CS, decode_pos, n);
  let linear : qword = decode_pos + get_seg_base(CS);
  // "Attempting to execute code ... at a non-canonical RIP" is #GP(0)
  // (APM Vol.2 §8.2.14, Table 8-6), where an AMD SYSRET can leave RIP.
  // The control transfers check their targets themselves.
  if cur_mode == LongMode & ~(is_canonical_linear(linear)) then raise_GP0();
  // SDM Vol.3A sections 3.4 and 5.1.1: outside 64-bit mode the
  // segment-base addition produces a 32-bit linear address. Instruction
  // fetch needs the same truncation as segmented data accesses.
  let addr = if cur_mode == LongMode then linear else zero_extend(linear[31..0]);
  let result : bits(8 * 'n) = read_mem_linear(addr, PT_Execute);
  decode_pos = decode_pos + n;
  result
}

// The next instruction byte, left in the stream: the ModR/M byte of an
// opcode whose validity depends on it, checked before the instruction
// decodes its operands (check_legacy_simd).
val peek_modrm : unit -> byte
function peek_modrm() = {
  let modrm : byte = fetch(1);
  decode_pos = decode_pos - 1;
  modrm
}

// The byte after the ModR/M byte, left in the stream like it: the SIB byte
// of a VSIB operand, whose registers decide whether a gather is valid
// (vex_check_form, evex_check_form).
val peek_sib : unit -> byte
function peek_sib() = {
  let _ : byte = fetch(1);
  let sib : byte = fetch(1);
  decode_pos = decode_pos - 2;
  sib
}

// =========================================================================
// Operand size determination
// =========================================================================

// Standard operand size (SDM Vol.1 §3.6).
// LongMode: default OS32, REX.W → OS64, 66h → OS16.
// Non-LongMode, CS.D=1: default OS32, 66h → OS16.
// Non-LongMode, CS.D=0: default OS16, 66h → OS32.
val opsize : Prefixes -> {16, 32, 64}
function opsize(pfx) =
  if pfx.rex_w then {
    64
  } else if cur_mode == LongMode then {
    if pfx.has_opsize then 16 else 32
  } else if get_cs_db() == 0b1 then {
    if pfx.has_opsize then 16 else 32
  } else {
    if pfx.has_opsize then 32 else 16
  }

// Operand size for instructions that default to 64-bit (PUSH, POP).
// LongMode: default OS64, 66h → OS16 (OS32 not encodable), REX.W → OS64
// with or without 66h ("setting REX.W takes precedence over the operand-
// size prefix (66H) when both are used", SDM Vol.1 §3.6.1 p.3-19; "if a
// 66H prefix is used with prefix (REX.W = 1), 66H is ignored", Vol.2A
// §2.2.1.2 p.2-8).
// Non-LongMode, CS.D=1: default OS32, 66h → OS16.
// Non-LongMode, CS.D=0: default OS16, 66h → OS32.
val opsize_default64 : Prefixes -> {16, 32, 64}
function opsize_default64(pfx) =
  if pfx.rex_w then {
    64
  } else if cur_mode == LongMode then {
    if pfx.has_opsize then 16 else 64
  } else if get_cs_db() == 0b1 then {
    if pfx.has_opsize then 16 else 32
  } else {
    if pfx.has_opsize then 32 else 16
  }

// Operand size of the near branches: CALL, RET, Jcc, JrCXZ, JMP, LOOP and
// LOOPcc.  It sets the truncation of the new instruction pointer, the size
// of CALL's push and RET's pop, and the indirect-branch operand size.
// Outside 64-bit mode it is the operand size (CS.D and 66h).  In 64-bit
// mode the manuals give 66h different meanings, so the model follows the
// vendor register (regs.sail): "all of the above actions are forced to 64
// bits regardless of operand size prefixes (operand size prefixes are
// silently ignored)" (SDM Vol.1 §6.4.7 p.6-12; "f64", Vol.2D Table A-1),
// where on AMD "The operand size for near branches can be overridden to
// 16 bits in 64-bit mode" (APM Vol.2 §2.5.6 p.32; Vol.1 §3.7.9.1 Table
// 3-9 p.90; Vol.3 Table B-1, note 6), and REX.W, which takes precedence
// over 66h (Vol.3 §1.2.2 p.8), keeps it at 64.
val opsize_forced64 : Prefixes -> {16, 32, 64}
function opsize_forced64(pfx) =
  if cur_mode == LongMode then {
    if pfx.has_opsize & ~(pfx.rex_w) & vendor == Vendor_AMD then 16 else 64
  } else if get_cs_db() == 0b1 then {
    if pfx.has_opsize then 16 else 32
  } else {
    if pfx.has_opsize then 32 else 16
  }

// Displacement size of CALL rel, JMP rel and Jcc rel (E8, E9, 0F 80-8F):
// the operand size outside 64-bit mode, and in 64-bit mode 32 bits ("the
// displacement field for relative branches is still limited to 32 bits",
// SDM Vol.1 §6.4.7 p.6-12), but 16 bits where 66h makes the operand size
// 16 on AMD (opsize_forced64): "CALL rel16off E8 iw", "JMP rel16off E9
// cw", "JO rel16off 0F 80 cw" (APM Vol.3 CALL (Near), JMP (Near), Jcc).
val opsize_rel : Prefixes -> {16, 32}
function opsize_rel(pfx) = if opsize_forced64(pfx) == 16 then 16 else 32

// Only taken branches check the target. step() commits next_rip only
// if the instruction succeeds.
val valid_near_target : qword -> bool
function valid_near_target(target) =
  if cur_mode == LongMode then is_canonical_linear(target)
  else unsigned(target) <= unsigned(SegCache[CS].seg_limit)

val branch_near : qword -> unit
function branch_near(target) = {
  if ~(valid_near_target(target)) then raise_GP0();
  next_rip = Some(target)
}

val relative_target : ({16, 32, 64}, qword) -> qword
function relative_target(os, disp) =
  zero_extend((decode_pos + disp)[os - 1 .. 0])

// A stack fault takes priority over an invalid near target (APM Vol.3
// CALL (Near)). On a target fault both CPUs keep the original RSP, but
// only the Xeon left the return address in memory. On Zen 4 check the
// stack write without storing in that case. step() restores RSP.
val call_near : ({16, 32, 64}, qword) -> unit
function call_near(os, target) = {
  if vendor == Vendor_AMD & ~(valid_near_target(target)) then {
    let sas = stack_addr_size();
    let sp : qword = zero_extend(v(sas, RSP) - os / 8);
    check_crossing_pages(stack_linear(sp, os / 8), os / 8, PT_Write);
    raise_GP0()
  };
  let return_addr = decode_pos;
  push(return_addr[os - 1 .. 0]);
  branch_near(target)
}

// =========================================================================
// Register index helpers (extending 3-bit fields with REX bits)
// =========================================================================

// Decode the ModR/M reg field (bits 5:3) with REX.R.
val modrm_reg : (byte, Prefixes) -> GPRRef
function modrm_reg(modrm, pfx) =
  struct { gpr_idx = unsigned(pfx.rex_r @ modrm[5..3]), has_rex = pfx.has_rex }

// Decode the ModR/M r/m field (bits 2:0) with REX.B.
val modrm_rm_reg : (byte, Prefixes) -> gpr_idx
function modrm_rm_reg(modrm, pfx) =
  unsigned(pfx.rex_b @ modrm[2..0])

// =========================================================================
// Generic operand read/write through RM union
// =========================================================================

val read_rm_val : forall 'os, 'os in {8, 16, 32, 64}. (implicit('os), RM) -> bits('os)
function read_rm_val(os, rm) =
  match rm {
    RM_reg(r) => read_gpr_ref(r),
    RM_mem(m) => read_mem(m),
  }

val write_rm_val : forall 'os, 'os in {8, 16, 32, 64}. (implicit('os), RM, bits('os)) -> unit
function write_rm_val(os, rm, v) =
  match rm {
    RM_reg(r) => write_gpr_ref(r) = v,
    RM_mem(m) => write_mem(m,v),
  }

// The memory destination of a read-modify-write instruction (ADD, ADC,
// SUB, SBB, AND, OR, XOR, INC, DEC, NOT, NEG, the shifts and rotates,
// SHLD/SHRD, BTS/BTR/BTC, XCHG, XADD, CMPXCHG, CMPXCHG8B/16B) is read with
// write intent: the read already needs write access to every page of the
// operand.  The W/R bit of a page fault is 1 "if the access causing the
// page-fault exception was a write" (SDM Vol.3A §5.7 p.5-39; APM Vol.2
// §8.4.2 p.264), and neither manual says whether the read of a
// read-modify-write is one.  The model reports it as a write, as the SDM
// does for EPT: "An EPT violation that occurs during as a result of
// execution of a read-modify-write operation sets bit 1 (data write)"
// (Vol.3C §30.2.1 p.30-8).  CMPXCHG writes in any case: "the destination
// operand receives a write cycle without regard to the result of the
// comparison" (SDM Vol.2A CMPXCHG p.3-194), "CMPXCHG always does a
// read-modify-write on the memory operand" (APM Vol.3 CMPXCHG p.167).  Of
// a shift or rotate by 0 the manuals give only the flags ("If the count is
// 0, the flags are not affected", SDM Vol.2B SAL/SAR/SHL/SHR p.4-606; "If
// the shift count is 0, no flags are modified", APM Vol.3 SAL p.325), not
// whether it accesses its memory operand; in the model it is an RMW like
// any other count.
val read_rmw_mem : forall 'n, 'n > 0. (implicit('n), MemRef) -> bits('n)
function read_rmw_mem(n, m) = read_mem_linear(seg_linear_write(m, n / 8), PT_Write)

val read_rmw : forall 'os, 'os in {8, 16, 32, 64}. (implicit('os), RM) -> bits('os)
function read_rmw(os, rm) =
  match rm {
    RM_reg(r) => read_gpr_ref(r),
    RM_mem(m) => read_rmw_mem(m),
  }

// Memory-only RM read/write: raise #UD if register operand.
// Size parameter 'n is in bits.
val read_mem_rm : forall 'n, 'n > 0. (implicit('n), RM) -> bits('n)
function read_mem_rm(n, rm) =
  match rm {
    RM_reg(_) => raise_UD(),
    RM_mem(m) => read_mem(m),
  }

val write_mem_rm : forall 'n, 'n > 0. (implicit('n), RM, bits('n)) -> unit
function write_mem_rm(n, rm, v) =
  match rm {
    RM_reg(_) => raise_UD(),
    RM_mem(m) => write_mem(m,v),
  }

// Register-only RM read/write: raise #UD if memory operand.
val read_reg_rm : forall 'os, 'os in {8, 16, 32, 64}. (implicit('os), RM) -> bits('os)
function read_reg_rm(os, rm) =
  match rm {
    RM_reg(r) => read_gpr_ref(r),
    RM_mem(_) => raise_UD(),
  }

val write_reg_rm : forall 'os, 'os in {8, 16, 32, 64}. (implicit('os), RM, bits('os)) -> unit
function write_reg_rm(os, rm, v) =
  match rm {
    RM_reg(r) => write_gpr_ref(r) = v,
    RM_mem(_) => raise_UD(),
  }

overload rm = {read_rm_val, write_rm_val}
overload rm_mem = {read_mem_rm, write_mem_rm}
overload rm_reg = {read_reg_rm, write_reg_rm}

// Alignment check: raises #GP(0) if linear address is not aligned.
// No-op for register operands.
val check_memref_alignment : forall 'a, 'a in {16, 32, 64}. (MemRef, int('a)) -> unit
function check_memref_alignment(m, align) =
  if unsigned(seg_linear(m, 0)) % align != 0 then raise_GP0()

val check_rm_alignment : forall 'a, 'a in {16, 32, 64}. (RM, int('a)) -> unit
function check_rm_alignment(rm, align) = match rm {
  RM_mem(m) => check_memref_alignment(m, align),
  RM_reg(_) => (),
}

overload check_alignment = {check_memref_alignment, check_rm_alignment}

// =========================================================================
// Universal operand accessor v()
// =========================================================================
//
// Mirrors SDM pseudocode style: v(dest) = v(src) + v(dest)
// Works uniformly on gpr_idx, GPRRef, RM, and MemRef operands.
val read_memref_val : forall 'os, 'os in {8, 16, 32, 64}. (implicit('os), MemRef) -> bits('os)
function read_memref_val(os, m) = read_mem(m)

val write_memref_val : forall 'os, 'os in {8, 16, 32, 64}. (implicit('os), MemRef, bits('os)) -> unit
function write_memref_val(os, m, x) = write_mem(m, x)

overload v = {read_memref_val, write_memref_val, read_rm_val, write_rm_val}

// =========================================================================
// Address size determination (for string ops, LOOP, XLAT, etc.)
// =========================================================================

// Address size (SDM Vol.1 §3.6).
// LongMode: default 64, 67h → 32.
// Non-LongMode, CS.D=1: default 32, 67h → 16.
// Non-LongMode, CS.D=0: default 16, 67h → 32.
val get_address_size : Prefixes -> address_size
function get_address_size(pfx) =
  if cur_mode == LongMode then {
    if pfx.has_adsize == 0b1 then 32 else 64
  } else if get_cs_db() == 0b1 then {
    if pfx.has_adsize == 0b1 then 16 else 32
  } else {
    if pfx.has_adsize == 0b1 then 32 else 16
  }

// =========================================================================
// SIMD element extraction
// =========================================================================

// Extract the i-th element of width 'eb from a bitvector.
// velem(32, src, 2) returns src[95..64] — the third dword.
// Index can be nat or bitvector.
val velem_nat : forall 'vl 'eb, 'vl > 0 & 'eb > 0 & 'vl >= 'eb.
  (int('eb), bits('vl), nat) -> bits('eb)
function velem_nat(eb, v, i) = (v >> (i * eb))[('eb - 1) .. 0]

val velem_bits : forall 'vl 'eb 'ib, 'vl > 0 & 'eb > 0 & 'vl >= 'eb & 'ib > 0.
  (int('eb), bits('vl), bits('ib)) -> bits('eb)
function velem_bits(eb, v, i) = (v >> (unsigned(i) * eb))[('eb - 1) .. 0]

overload velem = {velem_nat, velem_bits}

// =========================================================================
// SIMD register index helpers (extending 3-bit fields with REX bits)
// =========================================================================

val modrm_xreg : (byte, Prefixes) -> simd_idx
function modrm_xreg(modrm, pfx) =
  unsigned(pfx.rex_r @ modrm[5..3])
