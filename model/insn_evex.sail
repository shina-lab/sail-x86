// x86-64 — EVEX Shared Helpers
//
// Register index computation, source operand reading, writemask application,
// broadcast, and other utilities used by multiple EVEX dispatch files.

// Compute 5-bit destination register index from EVEX R' : R : modrm.reg
val evex_reg_idx : (byte, Prefixes) -> simd_idx
function evex_reg_idx(modrm, pfx) = {
  let base : range(0, 7) = unsigned(modrm[5..3]);
  let r_ext : range(0, 1) = unsigned(zero_extend(pfx.rex_r) : bits(1));
  let rr_ext : range(0, 1) = unsigned(zero_extend(pfx.evex_rr) : bits(1));
  // 5-bit index: R' : R : reg[2:0]
  rr_ext * 16 + r_ext * 8 + base
}

// The opmask register ModR/M.reg names as a destination.  EVEX.R and EVEX.R'
// would extend it past k7, and the encoding is #UD (evex_check_form).  An
// opmask in ModR/M.r/m ignores EVEX.B and EVEX.X, and so do the VEX K
// instructions their extension bits.
val evex_kreg_dest : byte -> kreg_idx
function evex_kreg_dest(modrm) = unsigned(modrm[5..3])

// Compute 5-bit r/m register index (for register operands only).
// For memory operands, B extends the base register (4 bits, not 5).
val evex_rm_reg_idx : (byte, Prefixes) -> simd_idx
function evex_rm_reg_idx(modrm, pfx) = {
  let base : range(0, 7) = unsigned(modrm[2..0]);
  let b_ext : range(0, 1) = unsigned(zero_extend(pfx.rex_b) : bits(1));
  let x_ext : range(0, 1) = unsigned(zero_extend(pfx.rex_x) : bits(1));
  // 5-bit index: X : B : rm[2:0]
  x_ext * 16 + b_ext * 8 + base
}

// Decode ModR/M r/m as a SIMD register-or-memory operand with EVEX compressed disp8.
val modrm_xrm_evex : (byte, Prefixes, range(1, 64)) -> XRM
function modrm_xrm_evex(modrm, pfx, disp_n) =
  match modrm_rm_evex(modrm, pfx, disp_n) {
    RM_reg(_) => XRM_reg(evex_rm_reg_idx(modrm, pfx)),
    RM_mem(m) => XRM_mem(m),
  }

// Fetch and decode ModR/M byte with EVEX compressed disp8.
// Returns 5-bit destination register index and XRM operand.
val fetch_modrm_evex : (Prefixes, range(1, 64)) -> (simd_idx, XRM)
function fetch_modrm_evex(pfx, disp_n) = {
  let modrm = fetch(1);
  (evex_reg_idx(modrm, pfx), modrm_xrm_evex(modrm, pfx, disp_n))
}

// Masked memory store: write only bytes where mask bit = 1.
// elem_bytes: element size (1=byte, 2=word, 4=dword, 8=qword).
// One mask bit per element.  nbytes is the size of the memory operand:
// a vector (16/32/64), or the 2 to 32 bytes of a narrowing store
// (VPMOV[S|US]QB/QW/QD/DB/DW/WB: Eighth/Quarter/Half Mem, SDM Vol.2
// Table 2-35; VCVTPS2PH xmm/m64).
val evex_masked_mem_store : (MemRef, zmmword, kreg_idx, int, int) -> unit
function evex_masked_mem_store(m, data, aaa, nbytes, elem_bytes) = {
  if aaa == 0 then {
    // Only an unmasked store checks the whole operand at once.
    match nbytes {
      64 => write_mem(m, data),
      32 => write_mem(256, m, data[255..0]),
      16 => write_mem(128, m, data[127..0]),
      8  => write_mem(64, m, data[63..0]),
      4  => write_mem(32, m, data[31..0]),
      _  => write_mem(16, m, data[15..0]),
    }
  } else simd_masked_store(m, data, read_kreg(aaa), nbytes, elem_bytes)
}

// Convert an LL value (0-3) to vector length in bits.
// Used for both pfx.evex_ll and eff_ll from evex_begin_rc.
val ll_to_vl : range(0, 3) -> {128, 256, 512}
function ll_to_vl(ll) = match ll {
  0 => 128,
  1 => 256,
  2 => 512,
  3 => { raise_UD(); 128 }
}

// Convert EVEX.LL to vector length in bits.
val evex_vl : Prefixes -> {128, 256, 512}
function evex_vl(pfx) = ll_to_vl(pfx.evex_ll)

// The length field of an instruction with {sae}: with a register r/m
// operand, EVEX.b selects suppress-all-exceptions, L'L is ignored, and
// the vector length is implied, 512 bits for a packed instruction ("Reg-
// reg, FP Instructions w/ rounding semantic or SAE | ... | Vector length
// Implied (512 bit or scalar)", SDM Vol.2A §2.7.10, Table 2-38; "Size of
// operation is set to 512 (vector instruction) or 128 (scalar
// instructions)", APM Vol.3 Table 1-28).  evex_begin_rc does the same for
// {er}.
val evex_sae_ll : (Prefixes, XRM) -> range(0, 3)
function evex_sae_ll(pfx, xm) = match xm {
  XRM_reg(_) => if pfx.evex_b then 2 else pfx.evex_ll,
  XRM_mem(_) => pfx.evex_ll,
}

// Element size from EVEX.W: W=1 → 64-bit, W=0 → 32-bit.
val evex_elem : Prefixes -> {32, 64}
function evex_elem(pfx) = if pfx.rex_w then 64 else 32

// Byte/word element size from EVEX.W: W=0 → 8, W=1 → 16.
val evex_elem_bw : Prefixes -> {8, 16}
function evex_elem_bw(pfx) = if pfx.rex_w then 16 else 8

// Polymorphic SIMD source read from r/m field: register or memory.
val evex_src : forall 'vl, 'vl in {128, 256, 512}. (implicit('vl), XRM) -> bits('vl)
function evex_src(vl, xm) = match xm {
  XRM_reg(xi) => read_simd(xi),
  XRM_mem(m)  => read_mem(m),
}

// The source of a scalar instruction as an XMM value: the register, or
// the 'eb-bit element in memory, zero-extended.  A Tuple1 Scalar memory
// operand is the element alone (SDM Vol.2 Table 2-35), so reading 128 bits
// could fault where the instruction does not.
val evex_scalar_xsrc : forall 'eb, 'eb in {16, 32, 64}. (XRM, int('eb)) -> xmmword
function evex_scalar_xsrc(xm, eb) = match xm {
  XRM_reg(xi) => read_simd(xi),
  XRM_mem(m)  => zero_extend(read_mem(eb, m) : bits('eb)),
}

// Get the effective 64-bit opmask: aaa=0 → all-ones (no masking), else kreg(aaa).
// Branchless: OR with all-ones mask when aaa==0, which subsumes any kreg value.
val evex_kmask64 : Prefixes -> qword
function evex_kmask64(pfx) = {
  sign_extend(is_zero(to_bits(3, pfx.evex_aaa))) | read_kreg(pfx.evex_aaa)
}

// For element-wise operations, each enabled destination element needs
// the corresponding source element. A broadcast needs its one source
// element if any mask bit within the source width is set. For widening
// conversions the source is narrower than the destination, down to
// two bytes for VPMOVSXBQ or VPMOVZXBQ into XMM.
val evex_masked_src : forall 'vl 'eb, 'vl in {16, 32, 64, 128, 256, 512} & 'eb in {8, 16, 32, 64} & 'eb <= 'vl.
  (implicit('vl), XRM, Prefixes, int('eb)) -> bits('vl)
function evex_masked_src(vl, src, pfx, eb) = match src {
  XRM_mem(m) if pfx.evex_b => {
    let mask = evex_kmask64(pfx)[('vl / 'eb - 1)..0];
    if unsigned(mask) == 0 then zeros() else broadcast(vl, read_mem(eb, m))
  },
  XRM_mem(m) if pfx.evex_aaa != 0 => simd_masked_load(vl, m, read_kreg(pfx.evex_aaa), eb),
  XRM_mem(m) => read_mem(vl, m),
  XRM_reg(xi) => ZMM[xi][vl - 1 .. 0],
}

struct Writemask('n : Int), 'n > 0 = {
  bits : bits('n),
  zeroing : bit,
}

// Apply writemask to a vector result. Element size = 'vl / 'nm.
// Per element: mask bit=1 → write result, bit=0 → keep or zero (per zeroing flag).
// Branchless: base = old_dst & sign_extend(~zeroing), then blend(base, result, mask[i]).
val apply_writemask : forall 'vl 'nm, 'vl > 0 & 'nm > 0 & 'vl >= 'nm & mod('vl, 'nm) == 0.
  (Writemask('nm), bits('vl), bits('vl)) -> bits('vl)
function apply_writemask(wm, result, old_dst) = {
  let mask = wm.bits;
  let base : bits('vl) = old_dst & sign_extend(~(wm.zeroing));
  var r : bits('vl) = zeros();
  foreach (i from 0 to ('nm - 1)) {
    let lo = i * ('vl / 'nm);
    let hi = lo + 'vl / 'nm - 1;
    r[hi..lo] = blend(base[hi..lo], result[hi..lo], mask[i])
  };
  r
}

// Write a SIMD register with writemask applied, zeroing upper bits.
val evex_write : forall 'vl 'nm, 'vl > 0 & 'nm > 0 & 'vl >= 'nm & mod('vl, 'nm) == 0 & 'vl <= 512.
  (simd_idx, Writemask('nm), bits('vl)) -> unit
function evex_write(dst, wm, result) = {
  let old : bits('vl) = ZMM[dst][('vl - 1)..0];
  ZMM[dst] = zero_extend(apply_writemask(wm, result, old))
}

// Write to register or memory with writemask applied.
// For register: applies writemask (merge/zero), zeroes upper bits.
// For memory: writes only masked elements (unmasked bytes untouched).
val evex_write_rm : forall 'vl 'nm, 'vl > 0 & 'nm > 0 & 'vl >= 'nm & mod('vl, 'nm) == 0 & 'vl <= 512.
  (XRM, Prefixes, Writemask('nm), bits('vl)) -> unit
function evex_write_rm(dst, pfx, wm, result) = match dst {
  XRM_reg(xi) => evex_write(xi, wm, result),
  XRM_mem(m)  => {
    let nbytes = 'vl / 8;
    let num_elems = length(wm.bits);
    evex_masked_mem_store(m, zero_extend(result), pfx.evex_aaa, nbytes, nbytes / num_elems)
  },
}

// Construct a Writemask from prefixes, vector length, and element size.
// Returns Writemask with 'vl/'eb mask bits (one per element).
// Construct Writemask for N elements from EVEX prefixes.
val evex_wmask : forall 'n, 'n in {1, 2, 4, 8, 16, 32, 64}. (Prefixes, int('n)) -> Writemask('n)
function evex_wmask(pfx, n) =
  struct {
    bits = evex_kmask64(pfx)[('n - 1)..0],
    zeroing = pfx.evex_z,
  }

// VMOVAPS/PD and VMOVDQA32/64 require full-vector alignment for any
// memory access. Both Intel and AMD skip that check when no lane is
// selected. Use only the writemask bits that correspond to this VL and
// element width, and still apply merging/zeroing to a masked-off load.
val evex_move_packed : (Prefixes, {8, 16, 32, 64}, bool, bool) -> unit
function evex_move_packed(pfx, eb, aligned, store) = {
  let (r, rm) = fetch_modrm_evex(pfx, evex_full_disp_n(pfx));
  let vl = evex_vl(pfx);
  let wm = evex_wmask(pfx, vl / eb);
  match rm {
    XRM_mem(m) if aligned & wm.bits != zeros() => check_alignment(m, vl / 8),
    _ => (),
  };
  if store then evex_write_rm(rm, pfx, wm, read_simd(vl, r))
  else evex_write(r, wm, evex_masked_src(vl, rm, pfx, eb))
}

// Compress writes a contiguous prefix, not the positions selected in the
// source mask. The remaining destination elements are merged or zeroed.
val evex_compress_wmask : forall 'n, 'n in {1, 2, 4, 8, 16, 32, 64}.
  (Prefixes, int('n)) -> Writemask('n)
function evex_compress_wmask(pfx, n) = {
  let count = popcount_mask(evex_kmask64(pfx), n);
  assert(0 <= count & count <= n);
  struct {
    bits = ones(n) >> (n - count),
    zeroing = pfx.evex_z,
  }
}

// Only a memory operand needs a conditional read. Register operands
// are always available and writeback already applies the writemask.
val evex_scalar_src : forall 'eb, 'eb in {16, 32, 64}.
  (implicit('eb), XRM, Prefixes) -> bits('eb)
function evex_scalar_src(eb, src, pfx) = match src {
  XRM_mem(m) => if evex_kmask64(pfx)[0] == bitone then read_mem(eb, m) else zeros(),
  XRM_reg(xi) => ZMM[xi][('eb - 1)..0],
}

// Scalar writemask write: only the lowest 'eb bits are subject to masking,
// upper XMM bits always come from result (src1).
val evex_write_scalar : forall 'eb, 'eb in {16, 32, 64}.
  (simd_idx, xmmword, Prefixes, int('eb)) -> unit
function evex_write_scalar(dst, result, pfx, eb) = {
  let mask_bit : bit = evex_kmask64(pfx)[0];
  // A masked-off scalar element raises no exceptions.
  if mask_bit == bitzero then simd_fp_discard();
  let merge : bits('eb) = blend(read_simd(128, dst)[('eb - 1)..0], zeros(), pfx.evex_z);
  let lo : bits('eb) = blend(merge, result[('eb - 1)..0], mask_bit);
  write_simd(128, dst, result[127..'eb] @ lo)
}

// VMOVSH/SS/SD clear the upper bits on a memory load even when k[0]
// suppresses the read. The register form takes those bits from src1.
val evex_mov_scalar : forall 'eb, 'eb in {16, 32, 64}.
  (simd_idx, XRM, Prefixes, int('eb)) -> unit
function evex_mov_scalar(dst, src, pfx, eb) = {
  let result : xmmword = match src {
    XRM_mem(m) => if evex_kmask64(pfx)[0] == bitone then zero_extend(read_mem(eb, m)) else zeros(),
    XRM_reg(xi) => read_simd(128, pfx.evex_vvvvv)[127..'eb] @ read_simd(128, xi)[('eb - 1)..0],
  };
  evex_write_scalar(dst, result, pfx, eb)
}

// Polymorphic broadcast: replicate an 'eb-bit element to fill 'vl bits.
// Polymorphic broadcast-aware source: read source from reg/mem,
// applying EVEX.b broadcast when the source is a memory operand.
val evex_bcast_src : forall 'vl 'eb, 'vl in {128, 256, 512} & 'eb in {16, 32, 64}.
  (implicit('vl), XRM, Prefixes, int('eb)) -> bits('vl)
function evex_bcast_src(vl, xm, pfx, eb) = match xm {
  XRM_mem(m)  => if pfx.evex_b then broadcast(read_mem(eb, m)) else read_mem(m),
  XRM_reg(xi) => ZMM[xi][(vl - 1)..0],
}

// Helper for VPMOVSX/VPMOVZX widening load instructions (66 prefix).
// Reads narrow source, sign/zero-extends to wider elements, writes with mask.
val evex_exec_widen_load : forall 'src 'dst,
  'src in {8, 16, 32} & 'dst in {16, 32, 64} & 'dst > 'src.
  (PackedWidenOp, int('src), int('dst), byte, Prefixes) -> unit
function evex_exec_widen_load(op, src_eb, dst_eb, modrm, pfx) = {
  let dst = evex_reg_idx(modrm, pfx);
  let vl = evex_vl(pfx);
  let n = vl / (dst_eb / src_eb);
  let src = evex_masked_src(n, modrm_xrm_evex(modrm, pfx, n / 8), pfx, src_eb);
  evex_write(dst, evex_wmask(pfx, vl / dst_eb), packed_widen_unop(vl, op, src_eb, dst_eb, src))
}

// Helper for VPMOV* narrowing store instructions (F3 prefix).
// Reads full-width source, narrows with truncation/saturation, writes to r/m.
val evex_exec_narrow_store : forall 'src 'dst,
  'src in {16, 32, 64} & 'dst in {8, 16, 32} & 'src > 'dst.
  (PackedNarrowOp, int('src), int('dst), byte, Prefixes) -> unit
function evex_exec_narrow_store(op, src_eb, dst_eb, modrm, pfx) = {
  let src = evex_reg_idx(modrm, pfx);
  let vl = evex_vl(pfx);
  let res = packed_narrow_unop(op, src_eb, dst_eb, read_simd(vl, src));
  let dest = modrm_xrm_evex(modrm, pfx, vl / src_eb * (dst_eb / 8));
  evex_write_rm(dest, pfx, evex_wmask(pfx, vl / src_eb), res)
}


// EVEX Embedded Rounding Control
// When EVEX.b=1 and the operand is register-only (ModRM.mod=11), the
// EVEX.LL field encodes a static rounding mode instead of vector length:
//   00=RN (round nearest), 01=RD (round down),
//   02=RU (round up),      03=RZ (round toward zero)
// The vector length is implicitly 512-bit for packed operations.
// SAE (suppress all exceptions) is also implied.
//
// Some(saved) means SAE: restore the saved MXCSR and discard pending
// exceptions. None means normal exception delivery. A memory operand
// with EVEX.b set uses broadcast and still reports exceptions.
val evex_begin_rc : (Prefixes, bool) -> (range(0, 3), option(dword))
function evex_begin_rc(pfx, is_reg) = {
  let _ = __take_fp_flags();
  if pfx.evex_b & is_reg then {
    let saved = __stmxcsr();
    simd_fp_sae = true;
    // LL overrides RC (bits 14:13). SAE masks all exceptions during
    // computation, so FTZ still applies even if MXCSR.UM was clear.
    __ldmxcsr((saved & 0xFFFF9FFF) | 0x00001F80 | to_bits(32, pfx.evex_ll * 8192));
    (2, Some(saved))  // force 512-bit vector length
  } else {
    (pfx.evex_ll, None())
  }
}

// Convenience: begin rounding control from XRM operand (reg → apply RC, mem → don't)
val evex_begin_rc_xrm : (Prefixes, XRM) -> (range(0, 3), option(dword))
function evex_begin_rc_xrm(pfx, src) = {
  let is_reg : bool = match src { XRM_reg(_) => true, XRM_mem(_) => false };
  evex_begin_rc(pfx, is_reg)
}

// Instructions with SAE but no embedded rounding keep the current RC.
val evex_begin_sae : (Prefixes, XRM) -> option(dword)
function evex_begin_sae(pfx, src) = {
  let _ = __take_fp_flags();
  match src {
    XRM_reg(_) => if pfx.evex_b then {
      let saved = __stmxcsr();
      simd_fp_sae = true;
      __ldmxcsr(saved | 0x00001F80);
      Some(saved)
    } else None(),
    XRM_mem(_) => None(),
  }
}

val evex_fp_result : forall 'n, 'n > 0. (option(dword), bits('n)) -> bits('n)
function evex_fp_result(saved, result) = match saved {
  Some(mxcsr) => {
    let _ = __take_fp_flags();
    __ldmxcsr(mxcsr);
    result
  },
  None() => sse_fp_result(result),
}

val evex_write_fp : forall 'vl 'nm, 'vl > 0 & 'nm > 0 & 'vl >= 'nm & mod('vl, 'nm) == 0 & 'vl <= 512.
  (option(dword), simd_idx, Writemask('nm), bits('vl)) -> unit
function evex_write_fp(saved, dst, wm, result) =
  evex_write(dst, wm, evex_fp_result(saved, result))

// Arithmetic externs accumulate pending exceptions. Drain them once per
// lane, retaining only active lanes. This mirrors the destination blend
// without splitting symbolic execution on each writemask bit. Memory
// accesses are gated separately in the source helpers.
val evex_lane_flags : bit -> bits(6)
function evex_lane_flags(active) = __take_fp_flags() & sign_extend(active)

val evex_write_scalar_fp : forall 'eb, 'eb in {16, 32, 64}.
  (option(dword), simd_idx, xmmword, Prefixes, int('eb)) -> unit
function evex_write_scalar_fp(saved, dst, result, pfx, eb) = {
  __put_fp_flags(evex_lane_flags(evex_kmask64(pfx)[0]));
  evex_write_scalar(dst, evex_fp_result(saved, result), pfx, eb)
}

val evex_packed_binop : forall 'vl 'eb, 'vl in {128, 256, 512} & 'eb in {16, 32, 64}.
  (PackedBinOp, int('eb), bits('vl), bits('vl), Prefixes) -> bits('vl)
function evex_packed_binop(op, eb, a, b, pfx) = {
  let mask = evex_kmask64(pfx);
  var r : bits('vl) = zeros();
  var flags : bits(6) = zeros();
  foreach (i from 0 to ('vl / 'eb - 1)) {
    let lo = i * 'eb;
    r[(lo + 'eb - 1)..lo] = packed_elem_op(op, velem('eb, a, i), velem('eb, b, i));
    flags = flags | evex_lane_flags(mask[i])
  };
  __put_fp_flags(flags);
  r
}

val evex_packed_unop : forall 'vl 'eb, 'vl in {128, 256, 512} & 'eb in {16, 32, 64}.
  (PackedUnaryOp, int('eb), bits('vl), Prefixes) -> bits('vl)
function evex_packed_unop(op, eb, a, pfx) = {
  let mask = evex_kmask64(pfx);
  var r : bits('vl) = zeros();
  var flags : bits(6) = zeros();
  foreach (i from 0 to ('vl / 'eb - 1)) {
    let lo = i * 'eb;
    r[(lo + 'eb - 1)..lo] = packed_unary_elem(op, velem('eb, a, i));
    flags = flags | evex_lane_flags(mask[i])
  };
  __put_fp_flags(flags);
  r
}

// EVEX dispatch helpers — absorb common modrm + mask + write pattern

// 3-operand EVEX binop: dst = op(vvvvv, src) {mask}. The form check
// allows EVEX.b only for instructions that support broadcast.
val evex_exec_binop : (PackedBinOp, {8, 16, 32, 64}, Prefixes) -> unit
function evex_exec_binop(op, eb, pfx) = {
  let (dst, src) = fetch_modrm_evex(pfx, evex_full_disp_n(pfx));
  let 'vl = evex_vl(pfx);
  let a = read_simd(vl, pfx.evex_vvvvv);
  // VPMADDUBSW and VPMADDWD are E4NF.nb (SDM Vol. 2B pp. 4-312
  // and 4-315, APM Vol. 4 pp. 516 and 518). The mask controls the
  // sums written but the entire source must be readable.
  let b : bits('vl) = match op {
    PB_Pmaddubsw => evex_src(vl, src),
    PB_Pmaddwd   => evex_src(vl, src),
    _            => evex_masked_src(vl, src, pfx, eb),
  };
  evex_write(dst, evex_wmask(pfx, vl / eb), packed_binop(op, eb, a, b))
}

// 2-operand EVEX unop: dst = op(src) {mask}
val evex_exec_unop : (PackedUnaryOp, {8, 16, 32, 64}, Prefixes) -> unit
function evex_exec_unop(op, eb, pfx) = {
  let (dst, src) = fetch_modrm_evex(pfx, evex_full_disp_n(pfx));
  let vl = evex_vl(pfx);
  let a = evex_masked_src(vl, src, pfx, eb);
  evex_write(dst, evex_wmask(pfx, vl / eb), packed_unop(op, eb, a))
}

// 3-operand EVEX ternop with broadcast: dst = op(dst, vvvvv, bcast_src) {mask}
val evex_exec_ternop_bcast : (PackedTernaryOp, {32, 64}, Prefixes) -> unit
function evex_exec_ternop_bcast(op, eb, pfx) = {
  let (dst, src) = fetch_modrm_evex(pfx, evex_full_disp_n(pfx));
  let vl = evex_vl(pfx);
  let a = read_simd(vl, dst);
  let b = read_simd(vl, pfx.evex_vvvvv);
  let c = evex_masked_src(vl, src, pfx, eb);
  evex_write(dst, evex_wmask(pfx, vl / eb), packed_ternop(op, eb, a, b, c))
}
