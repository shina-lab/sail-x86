// x86-64 — SSE Integer Operations
//
// SSE/SSE2/SSSE3/SSE4.1/SSE4.2 packed integer arithmetic, logical,
// shift, pack/unpack, compare, AES-NI, and PCLMULQDQ.

// Forward declarations — defined in files compiled after this one
val dispatch_mmx : (range(0, 255), Prefixes) -> unit
val dispatch_mmx_38 : (range(0, 255), Prefixes) -> unit
val mmx_palignr : Prefixes -> unit
val avx_phminposuw_128 : xmmword -> xmmword

// =========================================================================
// SSE dispatch helpers — absorb common decode boilerplate
// =========================================================================

// 2-operand SSE binop with MMX fallback: dst = packed_binop(dst, src)
val sse_exec_binop : (range(0, 255), PackedBinOp, {8, 16, 32, 64, 128}, Prefixes) -> unit
function sse_exec_binop(op, binop_op, eb, pfx) = {
  let mp = get_mandatory_prefix(pfx);
  if mp != MP_66 then dispatch_mmx(op, pfx)
  else {
    let modrm = fetch(1);
    let xreg = modrm_xreg(modrm, pfx);
    let src = modrm_xrm(modrm, pfx);
    let src_xmm : xmmword = decode_xmm_src(src);
    ZMM[xreg][127..0] = packed_binop(binop_op, eb, read_simd(xreg), src_xmm)
  }
}



// 2-operand SSE shift-by-xmm with MMX fallback: dst = shift(dst, count from src[63:0])
val sse_exec_shift : (range(0, 255), PackedShiftOp, {16, 32, 64}, Prefixes) -> unit
function sse_exec_shift(op, shift_op, eb, pfx) = {
  let mp = get_mandatory_prefix(pfx);
  if mp != MP_66 then dispatch_mmx(op, pfx)
  else {
    let modrm = fetch(1);
    let xreg = modrm_xreg(modrm, pfx);
    let src = modrm_xrm(modrm, pfx);
    let src_xmm : xmmword = decode_xmm_src(src);
    let c = unsigned(src_xmm[63..0]);
    ZMM[xreg][127..0] = packed_uniform_shift(shift_op, eb, read_simd(xreg), c)
  }
}

// =========================================================================
// SSE integer helper functions
// =========================================================================

// CRC32 — Accumulate CRC32C (Castagnoli) value
// Polynomial: 0x1EDC6F41 (reflected: 0x82F63B78)
// Processes one byte at a time using the reflected algorithm.
val crc32c : forall 'n, 'n > 0. (implicit('n), bits(32), bits(8 * 'n)) -> bits(32)
function crc32c(n, crc, data) = {
  var c : bits(32) = crc;
  foreach (i from 0 to (n - 1)) {
    let byte_lo = 8 * i;
    c = c ^ zero_extend(data[(byte_lo + 7) .. byte_lo]);
    foreach (j from 0 to 7) {
      c = (c >> 1) ^ (sign_extend(c[0]) & 0x82F63B78)
    }
  };
  c
}

// PINSRB — Insert Byte (SSE4.1)
// PINSRD — Insert Dword (SSE4.1)
// PINSRQ — Insert Qword (SSE4.1)
// No flags affected.
val insert_byte : (xmmword, byte, range(0, 15)) -> xmmword
function insert_byte(v, b, sel) = {
  let shift : nat = sel * 8;
  let mask : xmmword = ~(zero_extend(0xFF) << shift);
  (v & mask) | (zero_extend(b) << shift)
}

val insert_dword : (xmmword, dword, range(0, 3)) -> xmmword
function insert_dword(v, d, sel) = {
  let shift : nat = sel * 32;
  let mask : xmmword = ~(zero_extend(0xFFFFFFFF) << shift);
  (v & mask) | (zero_extend(d) << shift)
}

// PSLLW/PSLLD/PSLLQ — Shift Packed Data Left Logical
// PSRLW/PSRLD/PSRLQ — Shift Packed Data Right Logical
// PSRAW/PSRAD — Shift Packed Data Right Arithmetic
// Shift count from imm8 or XMM. No flags affected.

// PSUBSB/PSUBSW — Subtract Packed Signed Integers with Signed Saturation
// PSUBUSB/PSUBUSW — Subtract Packed Unsigned Integers with Unsigned Saturation
// No flags affected.
// Branchless: detect overflow/underflow via sign bits of wide difference.
// =========================================================================
// PCLMULQDQ — Carry-Less Multiplication (SDM Vol.2B §4-242)
//
// Performs carry-less (XOR-based) polynomial multiplication of two 64-bit
// values, producing a 128-bit result. Equivalent to GF(2) multiplication.
// =========================================================================

val pclmulqdq : (bits(64), bits(64)) -> bits(128)
function pclmulqdq(x, y) = {
  var result : bits(128) = zeros();
  foreach (i from 0 to 63) {
    result = result ^ ((zero_extend(y) << i) & sign_extend(x[i]))
  };
  result
}

// One 128-bit lane of (V)PCLMULQDQ in every encoding: imm8[0] selects the
// quadword of the first source and imm8[4] that of the second (Table 4-13);
// the other immediate bits are ignored.
val pclmulqdq_lane : (xmmword, xmmword, byte) -> xmmword
function pclmulqdq_lane(src1, src2, imm8) =
  pclmulqdq(blend(src1[63..0], src1[127..64], imm8[0]),
            blend(src2[63..0], src2[127..64], imm8[4]))

// =========================================================================
// MASKMOVQ, MASKMOVDQU and VMASKMOVDQU (SDM Vol. 2B pp. 4-1 to 4-4).
// Address size selects DI, EDI or RDI for the start of the store.
// Both Zen 4 and Emerald Rapids check write permission for the whole
// operand, even with an empty mask (implementation dependent, also
// APM Vol. 4 p. 252 and Vol. 5 p. 28). A fault leaves memory intact.
// =========================================================================

val maskmov_store : forall 'n, 'n in {64, 128}. (bits('n), bits('n), Prefixes) -> unit
function maskmov_store(src, mask, pfx) = {
  let off : qword = zero_extend(v(get_address_size(pfx), RDI));
  let m : MemRef = struct { seg = resolve_seg(pfx, DS), addr = off };
  let addr = seg_linear_write(m, 'n / 8);
  // Intel reports CR2 for the high qword first. AMD reports the
  // first inaccessible byte starting at the base of the operand.
  if 'n == 128 & vendor == Vendor_Intel then {
    check_crossing_pages(addr + 8, 8, PT_Write);
    check_crossing_pages(addr, 8, PT_Write)
  } else check_crossing_pages(addr, 'n / 8, PT_Write);
  foreach (i from 0 to ('n / 8 - 1)) {
    if mask[i * 8 + 7] == bitone then
      write_mem(8, addr + i, src[(i * 8 + 7) .. (i * 8)])
  }
}

// =========================================================================
// MPSADBW — Multiple Packed Sums of Absolute Difference (SDM Vol.2B §4-133)
//
// Computes 8 SAD values by sliding a 4-byte window from dst across a fixed
// 4-byte block from src. imm8[1:0]*32 selects src block offset,
// imm8[2]*32 selects dst starting offset.
// =========================================================================

val mpsadbw : (xmmword, xmmword, byte) -> xmmword
function mpsadbw(dst, src, imm8) = {
  let src_off : range(0, 96) = unsigned(imm8[1..0]) * 32;
  let dst_off : range(0, 32) = unsigned(imm8[2..2]) * 32;
  // Extract the fixed 4-byte block from src
  let s0 : byte = src[(src_off + 7) .. src_off];
  let s1 : byte = src[(src_off + 15) .. (src_off + 8)];
  let s2 : byte = src[(src_off + 23) .. (src_off + 16)];
  let s3 : byte = src[(src_off + 31) .. (src_off + 24)];
  var result : xmmword = zeros();
  foreach (j from 0 to 7) {
    let base : range(0, 88) = dst_off + j * 8;
    let d0 : byte = dst[(base + 7) .. base];
    let d1 : byte = dst[(base + 15) .. (base + 8)];
    let d2 : byte = dst[(base + 23) .. (base + 16)];
    let d3 : byte = dst[(base + 31) .. (base + 24)];
    let sad : int = abs_diff(d0, s0) + abs_diff(d1, s1) +
                    abs_diff(d2, s2) + abs_diff(d3, s3);
    let lo : range(0, 112) = j * 16;
    result[(lo + 15) .. lo] = to_bits_truncate(16, sad)
  };
  result
}

// =========================================================================
// PCMPxSTRx — SSE4.2 String/Text Processing (SDM Vol.2B §4.1)
//
// Common core for PCMPESTRI, PCMPESTRM, PCMPISTRI, PCMPISTRM.
// imm8 controls: [1:0] format, [3:2] aggregation, [5:4] polarity, [6] output.
// =========================================================================

// Compute effective valid lengths for implicit-length instructions.
// Returns index of first null element (or ub+1 if no null found).
// Builds a null-element bitmask, then finds first set bit via CTZ.
val pcmp_implicit_len : (xmmword, range(0, 15)) -> range(0, 16)
function pcmp_implicit_len(x, ub) = {
  // Build null mask: bit i = 1 iff element i is zero
  var null_mask : bits(16) = zeros();
  foreach (i from 0 to 15) {
    if i <= ub then {
      let lo = if ub == 7 then i * 16 else i * 8;
      let hi = if ub == 7 then lo + 15 else lo + 7;
      null_mask[i] = is_zero(x[hi .. lo])
    }
  };
  // Place sentinel at ub+1 so CTZ returns ub+1 when no nulls found.
  // For ub=15, the shift overflows bits(16) giving 0 — CTZ returns 16 naturally.
  // Sentinel at ub+1: CTZ returns ub+1 when no nulls found.
  // For ub=15, the shift overflows bits(16) giving 0 — CTZ returns 16 naturally.
  ctz(null_mask | (0x0001 << (ub + 1)))
}

// Core string comparison engine.
// la, lb = valid lengths of a, b respectively.
// Returns (IntRes2, CF, ZF, SF, OF).
val pcmpxstrx_core : (xmmword, range(0, 16), xmmword, range(0, 16), byte) -> (bits(16), bit, bit, bit, bit)
function pcmpxstrx_core(a, la, b, lb, imm8) = {
  let ub : range(0, 15) = if imm8[0] == bitone then 7 else 15;  // upper bound (word vs byte)

  // Stage 2: Compute BoolRes[j][i] — j indexes b, i indexes a
  // BoolRes[j][i] = 1 if element j of b equals element i of a
  var bool_res : bits(256) = zeros();  // 16×16 matrix flattened
  foreach (j from 0 to 15) {
    foreach (i from 0 to 15) {
      if i <= ub & j <= ub then {
        let elem_bits = if ub == 7 then 16 else 8;
        let a_lo = i * elem_bits;
        let b_lo = j * elem_bits;
        let eq : bit = if ub == 7
          then is_eq(a[(a_lo + 15) .. a_lo], b[(b_lo + 15) .. b_lo])
          else is_eq(a[(a_lo + 7) .. a_lo], b[(b_lo + 7) .. b_lo]);
        bool_res[j * 16 + i] = eq
      }
    }
  };

  // Stage 3: Aggregation
  // Also apply validity overrides per SDM Table 4-7
  var int_res1 : bits(16) = zeros();
  match imm8[3..2] {
    // Equal any: IntRes1[j] = OR over i of (BoolRes[j][i] AND both valid)
    0b00 => {
      let va : bits(16) = ~(0xFFFF << la);
      let vb : bits(16) = ~(0xFFFF << lb);
      foreach (j from 0 to 15) {
        if j <= ub then {
          var any_match : bit = bitzero;
          foreach (i from 0 to 15) {
            if i <= ub then {
              let valid : bit = va[i] & vb[j];
              any_match = any_match | (bool_res[j * 16 + i] & valid)
            }
          };
          int_res1[j] = any_match
        }
      }
    },
    // Ranges: IntRes1[j] = OR over pairs (i, i+1) of (a[i] <= b[j] <= a[i+1])
    0b01 => {
      let va : bits(16) = ~(0xFFFF << la);
      let vb : bits(16) = ~(0xFFFF << lb);
      foreach (j from 0 to 15) {
        if j <= ub then {
          var in_range : bit = bitzero;
          foreach (i_half from 0 to 7) {
            let i = i_half * 2;
            if i + 1 <= ub then {
              let elem_bits = if ub == 7 then 16 else 8;
              let a_lo_lo = i * elem_bits;
              let a_hi_lo = (i + 1) * elem_bits;
              let b_lo = j * elem_bits;
              // Compute comparisons unconditionally, gate with validity mask
              let ge_lo : bit = if ub == 7 then {
                let bw : word = b[(b_lo + 15) .. b_lo];
                let aw : word = a[(a_lo_lo + 15) .. a_lo_lo];
                blend(~(is_gt_u(aw, bw)), ~(is_gt(aw, bw)), imm8[1])
              } else {
                let bb : byte = b[(b_lo + 7) .. b_lo];
                let ab : byte = a[(a_lo_lo + 7) .. a_lo_lo];
                blend(~(is_gt_u(ab, bb)), ~(is_gt(ab, bb)), imm8[1])
              };
              let le_hi : bit = if ub == 7 then {
                let bw : word = b[(b_lo + 15) .. b_lo];
                let aw : word = a[(a_hi_lo + 15) .. a_hi_lo];
                blend(~(is_gt_u(bw, aw)), ~(is_gt(bw, aw)), imm8[1])
              } else {
                let bb : byte = b[(b_lo + 7) .. b_lo];
                let ab : byte = a[(a_hi_lo + 7) .. a_hi_lo];
                blend(~(is_gt_u(bb, ab)), ~(is_gt(bb, ab)), imm8[1])
              };
              let valid : bit = va[i] & va[i + 1] & vb[j];
              in_range = in_range | (ge_lo & le_hi & valid)
            }
          };
          int_res1[j] = in_range
        }
      }
    },
    // Equal each: IntRes1[i] = BoolRes[i][i] with validity overrides
    // both valid → use comparison, both invalid → 1, one invalid → 0
    0b10 => {
      let va : bits(16) = ~(0xFFFF << la);
      let vb : bits(16) = ~(0xFFFF << lb);
      foreach (i from 0 to 15) {
        if i <= ub then
          int_res1[i] = (bool_res[i * 16 + i] & va[i] & vb[i]) | (~(va[i]) & ~(vb[i]))
      }
    },
    // Equal ordered: substring search
    // a_valid & b_valid → AND with comparison
    // ~a_valid → needle exhausted, keep match (AND with 1)
    // a_valid & ~b_valid → haystack short, force false (AND with 0)
    0b11 => {
      let va : bits(16) = ~(0xFFFF << la);
      let vb : bits(16) = ~(0xFFFF << lb);
      foreach (j from 0 to 15) {
        if j <= ub then {
          var all_match : bit = bitone;
          foreach (k_off from 0 to 15) {
            let k = j + k_off;
            if k_off <= ub & k <= ub then
              all_match = all_match & (~(va[k_off]) | (bool_res[k * 16 + k_off] & vb[k]))
          };
          int_res1[j] = all_match
        }
      }
    },
  };

  // Zero out bits beyond ub
  if ub == 7 then int_res1 = int_res1 & 0x00FF;

  // Stage 4: Polarity
  let ub_mask : bits(16) = if ub == 7 then 0x00FF else 0xFFFF;
  let int_res2 : bits(16) = match imm8[5..4] {
    0b00 => int_res1,                     // positive
    0b01 => int_res1 ^ ub_mask,           // negative: flip all valid lanes
    0b10 => int_res1,                     // masked positive (same as positive)
    0b11 => {                             // masked negative: flip where i < lb
      let vb : bits(16) = ~(0xFFFF << lb);
      int_res1 ^ (vb & ub_mask)
    },
  };

  // Flags
  let cf : bit = is_nonzero(int_res2);
  let ub1 : bits(5) = to_bits(5, ub + 1);
  let zf : bit = is_gt_u(ub1, to_bits(5, lb));   // any invalid element in b
  let sf : bit = is_gt_u(ub1, to_bits(5, la));   // any invalid element in a
  let of : bit = int_res2[0];

  (int_res2, cf, zf, sf, of)
}

// PCMPESTRI/M use RAX and RDX with REX.W or VEX.W in 64-bit mode,
// EAX and EDX otherwise (SDM Vol.2, Operating Modes). Sign extend
// before taking the magnitude and saturating to 16 bytes or 8 words.
val pcmp_length_reg : (Prefixes, gpr_idx) -> qword
function pcmp_length_reg(pfx, r) =
  if pfx.rex_w & cur_mode == LongMode then v(64, r) else sign_extend(v(32, r))

val pcmp_clamp_len : (qword, range(0, 16)) -> range(0, 16)
function pcmp_clamp_len(raw, max_len) = {
  let clamped : qword = min_u(abs(raw), to_bits(64, max_len));
  let result = unsigned(clamped);
  assert(result <= 16);
  result
}

// Find index of first (LSB) or last (MSB) set bit in IntRes2, bounded by ub.
// Returns ub+1 if no bits set.
// Bits above ub are already zeroed by the caller.
val pcmp_bit_index : (bits(16), range(0, 15), bit) -> range(0, 16)
function pcmp_bit_index(int_res2, ub, msb_mode) = {
  let zf : bit = is_zero(int_res2);
  // MSB mode: BSR (highest set bit). Sentinel bit 0 ensures nonzero input.
  // LSB mode: CTZ (lowest set bit).
  let idx : range(0, 16) = if msb_mode == bitone then {
    let r = bsr(zero_extend(int_res2) | 0x0000000000000001); assert(r <= 15); r
  } else {
    ctz(int_res2)
  };
  // If no bits set or idx > ub (word mode CTZ=16): return ub+1
  let out_of_range : bit = zf | is_gt_u(to_bits(5, idx), to_bits(5, ub));
  let result = unsigned(blend(to_bits(5, idx), to_bits(5, ub + 1), out_of_range));
  assert(result <= 16);
  result
}

// Expand IntRes2 bits into byte/word mask or return as bit mask in XMM.
val pcmp_expand_mask : (bits(16), range(0, 15), bit) -> xmmword
function pcmp_expand_mask(int_res2, ub, expand_mode) = {
  if expand_mode == bitone then {
    var m : xmmword = zeros();
    foreach (i from 0 to 15) {
      if i <= ub then {
        if ub == 7 then
          m[(i * 16 + 15) .. (i * 16)] = sign_extend(int_res2[i])
        else
          m[(i * 8 + 7) .. (i * 8)] = sign_extend(int_res2[i])
      }
    };
    m
  } else {
    zero_extend(int_res2)
  }
}

// PCMPISTRI: implicit-length, return index in ECX
val pcmpistri : (xmmword, xmmword, byte) -> (dword, bit, bit, bit, bit)
function pcmpistri(a, b, imm8) = {
  let ub : range(0, 15) = if imm8[0] == bitone then 7 else 15;
  let la = pcmp_implicit_len(a, ub);
  let lb = pcmp_implicit_len(b, ub);
  let (int_res2, cf, zf, sf, of) = pcmpxstrx_core(a, la, b, lb, imm8);
  let idx = pcmp_bit_index(int_res2, ub, imm8[6]);
  (to_bits(32, idx), cf, zf, sf, of)
}

// PCMPISTRM: implicit-length, return mask in XMM0
val pcmpistrm : (xmmword, xmmword, byte) -> (xmmword, bit, bit, bit, bit)
function pcmpistrm(a, b, imm8) = {
  let ub : range(0, 15) = if imm8[0] == bitone then 7 else 15;
  let la = pcmp_implicit_len(a, ub);
  let lb = pcmp_implicit_len(b, ub);
  let (int_res2, cf, zf, sf, of) = pcmpxstrx_core(a, la, b, lb, imm8);
  (pcmp_expand_mask(int_res2, ub, imm8[6]), cf, zf, sf, of)
}

// PCMPESTRI: explicit-length, return index in ECX
val pcmpestri : (xmmword, qword, xmmword, qword, byte) -> (dword, bit, bit, bit, bit)
function pcmpestri(a, raw_la, b, raw_lb, imm8) = {
  let ub : range(0, 15) = if imm8[0] == bitone then 7 else 15;
  let la = pcmp_clamp_len(raw_la, ub + 1);
  let lb = pcmp_clamp_len(raw_lb, ub + 1);
  let (int_res2, cf, zf, sf, of) = pcmpxstrx_core(a, la, b, lb, imm8);
  let idx = pcmp_bit_index(int_res2, ub, imm8[6]);
  (to_bits(32, idx), cf, zf, sf, of)
}

// PCMPESTRM: explicit-length, return mask in XMM0
val pcmpestrm : (xmmword, qword, xmmword, qword, byte) -> (xmmword, bit, bit, bit, bit)
function pcmpestrm(a, raw_la, b, raw_lb, imm8) = {
  let ub : range(0, 15) = if imm8[0] == bitone then 7 else 15;
  let la = pcmp_clamp_len(raw_la, ub + 1);
  let lb = pcmp_clamp_len(raw_lb, ub + 1);
  let (int_res2, cf, zf, sf, of) = pcmpxstrx_core(a, la, b, lb, imm8);
  (pcmp_expand_mask(int_res2, ub, imm8[6]), cf, zf, sf, of)
}

val dispatch_2byte_sse_int : (range(0, 255), Prefixes) -> unit
function dispatch_2byte_sse_int(op, pfx) = {
  match op {
    // 0F 60-6B: PUNPCK*/PACKSSWB/PCMPGT*/PACKUSWB/PUNPCKH*/PACKSSDW
    op if 96 <= op & op <= 107 => {
      let mp = get_mandatory_prefix(pfx);
      if mp != MP_66 then {
        dispatch_mmx(op, pfx)
      } else {
        let modrm = fetch(1);
        let xreg = modrm_xreg(modrm, pfx);
        let src = modrm_xrm(modrm, pfx);
        let src_xmm : xmmword = decode_xmm_src(src);
        let d : xmmword = read_simd(xreg);
        match (op - 96) {
          // PUNPCKLBW/WD/DQ
          0  => ZMM[xreg][127..0] = packed_unpack( 8, 0, d, src_xmm),
          1  => ZMM[xreg][127..0] = packed_unpack(16, 0, d, src_xmm),
          2  => ZMM[xreg][127..0] = packed_unpack(32, 0, d, src_xmm),
          // PACKSSWB
          3  => ZMM[xreg][127..0] = packed_pack(PN_SatS, 16, 8, d, src_xmm),
          // PCMPGTB/W/D
          4  => ZMM[xreg][127..0] = packed_binop(PB_CmpGt,  8, d, src_xmm),
          5  => ZMM[xreg][127..0] = packed_binop(PB_CmpGt, 16, d, src_xmm),
          6  => ZMM[xreg][127..0] = packed_binop(PB_CmpGt, 32, d, src_xmm),
          // PACKUSWB
          7  => ZMM[xreg][127..0] = packed_pack(PN_SatSU, 16, 8, d, src_xmm),
          // PUNPCKHBW/WD/DQ
          8  => ZMM[xreg][127..0] = packed_unpack( 8, 64, d, src_xmm),
          9  => ZMM[xreg][127..0] = packed_unpack(16, 64, d, src_xmm),
          10 => ZMM[xreg][127..0] = packed_unpack(32, 64, d, src_xmm),
          // PACKSSDW
          11 => ZMM[xreg][127..0] = packed_pack(PN_SatS, 32, 16, d, src_xmm),
          _  => raise_UD(),
        }
      }
    },

    // 0F 6C: PUNPCKLQDQ (SSE2 only, no MMX form)
    108 => {
      let modrm = fetch(1);
      let xreg = modrm_xreg(modrm, pfx);
      let src = modrm_xrm(modrm, pfx);
      let src_xmm : xmmword = decode_xmm_src(src);
      ZMM[xreg][127..0] = packed_unpack(64, 0, read_simd(xreg), src_xmm)
    },

    // 0F 6D: PUNPCKHQDQ (SSE2 only, no MMX form)
    109 => {
      let modrm = fetch(1);
      let xreg = modrm_xreg(modrm, pfx);
      let src = modrm_xrm(modrm, pfx);
      let src_xmm : xmmword = decode_xmm_src(src);
      ZMM[xreg][127..0] = packed_unpack(64, 64, read_simd(xreg), src_xmm)
    },

    // 0F 6E: MOVD/MOVQ xmm, r/m32 (or r/m64 with REX.W)
    //        MOVD/MOVQ mm, r/m32 (or r/m64 with REX.W) when no prefix
    110 => {
      let mp = get_mandatory_prefix(pfx);
      if mp != MP_66 then {
        dispatch_mmx(op, pfx)
      } else {
        let modrm = fetch(1);
        let xreg = modrm_xreg(modrm, pfx);
        let src = modrm_rm(modrm, pfx);
        let os : {32, 64} = if pfx.rex_w then 64 else 32;
        ZMM[xreg][127..0] = zero_extend(v(os, src))
      }
    },

    // 0F 6F: MOVDQA/MOVDQU xmm, xmm/m128 / MOVQ mm, mm/m64 (no prefix)
    111 => {
      let mp = get_mandatory_prefix(pfx);
      if mp == MP_NONE then {
        dispatch_mmx(op, pfx)
      } else {
        let modrm = fetch(1);
        let xreg = modrm_xreg(modrm, pfx);
        let src = modrm_xrm(modrm, pfx);
        // MOVDQA (66) requires 16-byte alignment; MOVDQU (F3) does not
        if mp == MP_66 then {
          ZMM[xreg][127..0] = decode_xmm_src_aligned(src)
        } else {
          ZMM[xreg][127..0] = decode_xmm_src_u(src)
        }
      }
    },

    // 0F 70: PSHUFD/PSHUFHW/PSHUFLW / PSHUFW (no prefix)
    112 => {
      let mp = get_mandatory_prefix(pfx);
      if mp == MP_NONE then {
        dispatch_mmx(op, pfx)
      } else {
        let modrm = fetch(1);
        let xreg = modrm_xreg(modrm, pfx);
        let src = modrm_xrm(modrm, pfx);
        let imm = fetch(1);
        let src_xmm : xmmword = decode_xmm_src(src);
        match mp {
          MP_66 => ZMM[xreg][127..0] = packed_lane_imm_op(PLI_Pshufd, src_xmm, imm),
          MP_F3 => ZMM[xreg][127..0] = packed_lane_imm_op(PLI_Pshufhw, src_xmm, imm),
          MP_F2 => ZMM[xreg][127..0] = packed_lane_imm_op(PLI_Pshuflw, src_xmm, imm),
          _     => raise_UD(),
        }
      }
    },

    // 0F 71-73: Group 12/13/14 — PSxxx imm8 (66 or no prefix)
    op if 113 <= op & op <= 115 => {
      let mp = get_mandatory_prefix(pfx);
      if mp == MP_NONE then {
        dispatch_mmx(op, pfx)
      } else {
        let modrm = fetch(1);
        let xreg = xrm_reg(modrm_xrm(modrm, pfx));
        let c = unsigned(fetch(1));
        let a : xmmword = read_simd(xreg);
        match (op, unsigned(modrm[5..3])) {
          // Group 12: word shifts
          (113, 2) => ZMM[xreg][127..0] = packed_uniform_shift(PS_Srl, 16, a, c),
          (113, 4) => ZMM[xreg][127..0] = packed_uniform_shift(PS_Sra, 16, a, c),
          (113, 6) => ZMM[xreg][127..0] = packed_uniform_shift(PS_Sll, 16, a, c),
          // Group 13: dword shifts
          (114, 2) => ZMM[xreg][127..0] = packed_uniform_shift(PS_Srl, 32, a, c),
          (114, 4) => ZMM[xreg][127..0] = packed_uniform_shift(PS_Sra, 32, a, c),
          (114, 6) => ZMM[xreg][127..0] = packed_uniform_shift(PS_Sll, 32, a, c),
          // Group 14: qword shifts + byte shifts
          (_, 2) => ZMM[xreg][127..0] = packed_uniform_shift(PS_Srl, 64, a, c),
          (_, 6) => ZMM[xreg][127..0] = packed_uniform_shift(PS_Sll, 64, a, c),
          (_, 3) => ZMM[xreg][127..0] = a >> (c * 8),  // PSRLDQ
          (_, 7) => ZMM[xreg][127..0] = a << (c * 8),  // PSLLDQ
          _      => raise_UD(),
        }
      }
    },

    // PCMPEQB xmm1, xmm2/m128
    116 => sse_exec_binop(op, PB_CmpEq,  8, pfx),
    // PCMPEQW xmm1, xmm2/m128
    117 => sse_exec_binop(op, PB_CmpEq, 16, pfx),
    // PCMPEQD xmm1, xmm2/m128
    118 => sse_exec_binop(op, PB_CmpEq, 32, pfx),

    // 0F 7E: MOVD/MOVQ r/m32, xmm (66) / MOVQ xmm,xmm/m64 (F3) / MOVD r/m32, mm (NP)
    126 => {
      let mp = get_mandatory_prefix(pfx);
      if mp == MP_NONE then {
        dispatch_mmx(op, pfx)
      } else {
        let modrm = fetch(1);
        let src = modrm_rm(modrm, pfx);
        match mp {
          // MOVD/MOVQ r/m, xmm
          MP_66 => {
            let src_xmm = modrm_xreg(modrm, pfx);
            let x : xmmword = read_simd(src_xmm);
            let os : {32, 64} = if pfx.rex_w then 64 else 32;
            v(src) = x[os - 1 .. 0]
          },
          // MOVQ xmm1, xmm2/m64
          MP_F3 => {
            let xreg = modrm_xreg(modrm, pfx);
            match src {
              RM_reg(_) => {
                let xi = unsigned(pfx.rex_b @ modrm[2..0]);
                ZMM[xreg][127..0] = zero_extend(read_simd(128, xi)[63..0])
              },
              RM_mem(m) => {
                let x : xmmword = zero_extend(read_mem(64, m));
                ZMM[xreg][127..0] = x
              },
            }
          },
          _ => raise_UD(),
        }
      }
    },

    // 0F 7F: MOVDQA/MOVDQU xmm/m128, xmm / MOVQ mm/m64, mm (NP)
    127 => {
      let mp = get_mandatory_prefix(pfx);
      if mp == MP_NONE then {
        dispatch_mmx(op, pfx)
      } else {
        let modrm = fetch(1);
        let xreg = modrm_xreg(modrm, pfx);
        let dest = modrm_xrm(modrm, pfx);
        match dest {
          XRM_reg(xi) => ZMM[xi][127..0] = read_simd(xreg),
          XRM_mem(m) => {
            // MOVDQA (66) requires 16-byte alignment; MOVDQU (F3) does not
            if mp == MP_66 then check_alignment(m, 16);
            write_mem(m, read_simd(128, xreg))
          },
        }
      }
    },

    // 0F D7: PMOVMSKB r, xmm (66 prefix)
    215 => {
      let mp = get_mandatory_prefix(pfx);
      if mp != MP_66 then {
        dispatch_mmx(op, pfx)
      } else {
        let modrm = fetch(1);
        let reg = modrm_reg(modrm, pfx);
        let xi = xrm_reg(modrm_xrm(modrm, pfx));
        let src_xmm : xmmword = read_simd(xi);
        var mask : word = zeros();
        foreach (i from 0 to 15) { mask[i] = src_xmm[i * 8 + 7] };
        v(reg) = zero_extend(32, mask)
      }
    },

    // 0F DB: PAND xmm, xmm/m128 (66 prefix)
    219 => sse_exec_binop(op, PB_And, 32, pfx),

    // 0F DF: PANDN xmm, xmm/m128 (66 prefix)
    223 => sse_exec_binop(op, PB_Andn, 32, pfx),

    // 0F E5: PMULHW xmm, xmm/m128 (66 prefix)
    229 => sse_exec_binop(op, PB_MulHighS, 16, pfx),

    // 0F EB: POR xmm, xmm/m128 (66 prefix)
    235 => sse_exec_binop(op, PB_Or, 32, pfx),
    // 0F EF: PXOR xmm, xmm/m128 (66 prefix)
    239 => sse_exec_binop(op, PB_Xor, 32, pfx),

    // 0F D4: PADDQ (66 prefix)
    212 => sse_exec_binop(op, PB_Add, 64, pfx),

    // 0F F4: PMULUDQ (66 prefix)
    244 => sse_exec_binop(op, PB_Pmuludq, 64, pfx),

    // 0F F8-FB: PSUBB/W/D/Q (66 prefix)
    248 => sse_exec_binop(op, PB_Sub,  8, pfx),
    249 => sse_exec_binop(op, PB_Sub, 16, pfx),
    250 => sse_exec_binop(op, PB_Sub, 32, pfx),
    251 => sse_exec_binop(op, PB_Sub, 64, pfx),
    // 0F FC-FE: PADDB/W/D (66 prefix)
    252 => sse_exec_binop(op, PB_Add,  8, pfx),
    253 => sse_exec_binop(op, PB_Add, 16, pfx),
    254 => sse_exec_binop(op, PB_Add, 32, pfx),

    // 0F E0: PAVGB (66 prefix)
    224 => sse_exec_binop(op, PB_Avg, 8, pfx),
    // 0F DA: PMINUB (66 prefix)
    218 => sse_exec_binop(op, PB_MinU, 8, pfx),
    // 0F DE: PMAXUB (66 prefix)
    222 => sse_exec_binop(op, PB_MaxU, 8, pfx),
    // 0F F6: PSADBW (66 prefix)
    246 => sse_exec_binop(op, PB_Psadbw, 64, pfx),

    // 0F E7: MOVNTDQ m128, xmm (66 prefix) / MOVNTQ m64, mm (no prefix)
    231 => {
      let mp = get_mandatory_prefix(pfx);
      if mp == MP_NONE then {
        dispatch_mmx(op, pfx)
      } else {
        let modrm = fetch(1);
        let xreg = modrm_xreg(modrm, pfx);
        let dest = modrm_rm(modrm, pfx);
        check_alignment(dest, 16);
        rm_mem(dest) = read_simd(128, xreg)
      }
    },

    // 0F C4: PINSRW xmm, r32/m16, imm8 (66 prefix)
    196 => {
      let mp = get_mandatory_prefix(pfx);
      if mp != MP_66 then {
        dispatch_mmx(op, pfx)
      } else {
        let modrm = fetch(1);
        let xreg = modrm_xreg(modrm, pfx);
        let src = modrm_rm(modrm, pfx);
        let imm = fetch(1);
        let x : word = v(src);
        let sel : nat = unsigned(imm[2..0]);
        let mask : xmmword = ~(zero_extend(0xFFFF) << (sel * 16));
        ZMM[xreg][127..0] = (read_simd(xreg) & mask) | (zero_extend(x) << (sel * 16))
      }
    },

    // 0F C5: PEXTRW r32, xmm, imm8 (66 prefix)
    197 => {
      let mp = get_mandatory_prefix(pfx);
      if mp != MP_66 then {
        dispatch_mmx(op, pfx)
      } else {
        let modrm = fetch(1);
        let reg = modrm_reg(modrm, pfx);
        let xi = xrm_reg(modrm_xrm(modrm, pfx));
        let src_xmm : xmmword = read_simd(xi);
        let imm = fetch(1);
        v(reg) = zero_extend(32, velem(16, src_xmm, imm[2..0]))
      }
    },

    // 0F D1-D3: PSRLW/D/Q xmm, xmm/m128 (66 prefix)
    209 => sse_exec_shift(op, PS_Srl, 16, pfx),
    210 => sse_exec_shift(op, PS_Srl, 32, pfx),
    211 => sse_exec_shift(op, PS_Srl, 64, pfx),

    // 0F D5: PMULLW (66 prefix)
    213 => sse_exec_binop(op, PB_MulLow, 16, pfx),

    // 0F D6 (MOVQ store, MOVQ2DQ, MOVDQ2Q) is routed to dispatch_2byte_sse_fp.

    // 0F D8-D9: PSUBUSB/W (66 prefix)
    216 => sse_exec_binop(op, PB_SatSubU,  8, pfx),
    217 => sse_exec_binop(op, PB_SatSubU, 16, pfx),
    // 0F DC-DD: PADDUSB/W (66 prefix)
    220 => sse_exec_binop(op, PB_SatAddU,  8, pfx),
    221 => sse_exec_binop(op, PB_SatAddU, 16, pfx),

    // 0F E1-E2: PSRAW/D xmm, xmm/m128 (66 prefix)
    225 => sse_exec_shift(op, PS_Sra, 16, pfx),
    226 => sse_exec_shift(op, PS_Sra, 32, pfx),
    // 0F E3: PAVGW (66 prefix)
    227 => sse_exec_binop(op, PB_Avg, 16, pfx),
    // 0F E4: PMULHUW (66 prefix)
    228 => sse_exec_binop(op, PB_MulHighU, 16, pfx),

    // 0F E8-E9: PSUBSB/W (66 prefix)
    232 => sse_exec_binop(op, PB_SatSubS,  8, pfx),
    233 => sse_exec_binop(op, PB_SatSubS, 16, pfx),
    // 0F EC-ED: PADDSB/W (66 prefix)
    236 => sse_exec_binop(op, PB_SatAddS,  8, pfx),
    237 => sse_exec_binop(op, PB_SatAddS, 16, pfx),

    // 0F F0: LDDQU xmm, m128 (F2 prefix, SSE3)
    240 => {
      let modrm = fetch(1);
      let xreg = modrm_xreg(modrm, pfx);
      let src = modrm_rm(modrm, pfx);
      ZMM[xreg][127..0] = rm_mem(src)
    },

    // 0F F1-F3: PSLLW/D/Q xmm, xmm/m128 (66 prefix)
    241 => sse_exec_shift(op, PS_Sll, 16, pfx),
    242 => sse_exec_shift(op, PS_Sll, 32, pfx),
    243 => sse_exec_shift(op, PS_Sll, 64, pfx),
    // 0F F5: PMADDWD (66 prefix)
    245 => sse_exec_binop(op, PB_Pmaddwd, 32, pfx),

    // 0F F7: MASKMOVDQU xmm, xmm (66 prefix)
    247 => {
      let mp = get_mandatory_prefix(pfx);
      if mp != MP_66 then {
        dispatch_mmx(op, pfx)
      } else {
        let modrm = fetch(1);
        let xreg = modrm_xreg(modrm, pfx);
        let xi = xrm_reg(modrm_xrm(modrm, pfx));
        let src_xmm : xmmword = read_simd(xi);
        maskmov_store(read_simd(128, xreg), src_xmm, pfx)
      }
    },

    // 0F EE: PMAXSW (66 prefix)
    238 => sse_exec_binop(op, PB_MaxS, 16, pfx),
    // 0F EA: PMINSW (66 prefix)
    234 => sse_exec_binop(op, PB_MinS, 16, pfx),
    _ => raise_UD(),
  }
}

// =========================================================================
// AMD SSE4A: EXTRQ and INSERTQ (AMD APM Vol.4), on the opcodes Intel
// decodes as VMREAD (0F 78) and VMWRITE (0F 79):
//   66 0F 78 /0 ib ib  EXTRQ xmm1, imm8, imm8   (xmm1 in ModR/M.rm)
//   66 0F 79 /r        EXTRQ xmm1, xmm2
//   F2 0F 78 /r ib ib  INSERTQ xmm1, xmm2, imm8, imm8
//   F2 0F 79 /r        INSERTQ xmm1, xmm2
// Each takes registers only.  The field is LENGTH bits (0 meaning 64) at
// bit INDEX, from the first and second imm8 or, in the register forms,
// from xmm2[5:0] and [13:8] (EXTRQ) or [69:64] and [77:72] (INSERTQ).
// The APM leaves bits 127:64 of the destination undefined ("The upper
// quadword of the destination register is undefined", Vol.4 EXTRQ p.172;
// "The upper 64 bits of the destination are undefined", INSERTQ p.195),
// and bits 63:0 as well when "the sum of the bit index + length field is
// greater than 64" or the length field is 0 with a nonzero index ("For
// any other value of the bit index, the results are undefined").  The
// model writes `undefined` there.
// =========================================================================

val exec_sse4a : (range(0, 255), Prefixes) -> unit
function exec_sse4a(op, pfx) = {
  let is_insertq : bool = get_mandatory_prefix(pfx) == MP_F2;
  let modrm = fetch(1);
  if modrm[7..6] != 0b11 | (op == 120 & ~(is_insertq) & modrm[5..3] != 0b000) then raise_UD();
  check_legacy_sse();
  let xreg = modrm_xreg(modrm, pfx);
  let xrm : simd_idx = unsigned(pfx.rex_b @ modrm[2..0]);
  let (len, idx) : (bits(6), bits(6)) =
    if op == 120 then {
      let l = fetch(1);
      let i = fetch(1);
      (l[5..0], i[5..0])
    } else if is_insertq then {
      let s : xmmword = read_simd(xrm);
      (s[69..64], s[77..72])
    } else {
      let s : xmmword = read_simd(xrm);
      (s[5..0], s[13..8])
    };
  // The last valid index is 64 minus the field width. Six-bit
  // subtraction gives zero for a length of zero, which encodes 64.
  let last_idx : bits(6) = 0b000000 - len;
  let mask : qword = ones(64) >> unsigned(last_idx);
  let sh : range(0, 63) = unsigned(idx);
  let invalid : bit = is_gt_u(idx, last_idx);
  if is_insertq then {
    let d : qword = read_simd(128, xreg)[63..0];
    let s : qword = read_simd(128, xrm)[63..0];
    let lo : qword = blend((d & ~(mask << sh)) | ((s & mask) << sh), undefined, invalid);
    ZMM[xreg][127..0] = (undefined : qword) @ lo
  } else {
    // EXTRQ xmm1, imm8, imm8 names its operand in ModR/M.rm
    let dst : simd_idx = if op == 120 then xrm else xreg;
    let d : qword = read_simd(128, dst)[63..0];
    let lo : qword = blend((d >> sh) & mask, undefined, invalid);
    ZMM[dst][127..0] = (undefined : qword) @ lo
  }
}

// =========================================================================
// 3-Byte Opcode Map: SSE Integer Operations
// =========================================================================

// 0F 38 xx — SSE integer operations (SSSE3, SSE4.1, SSE4.2, AES-NI)
val dispatch_3byte_38_sse_int : (byte, Prefixes) -> unit
function dispatch_3byte_38_sse_int(opcode, pfx) = {
  let op : range(0, 255) = unsigned(opcode);
  let mp = get_mandatory_prefix(pfx);
  // NP 0F 38 00-0B and 1C-1E are the MMX-register forms of the SSSE3
  // instructions ("mm1, mm2/m64" in SDM Vol.2B PSHUFB, PHADDW/PHADDD,
  // PHADDSW, PMADDUBSW, PHSUBW/PHSUBD, PHSUBSW, PSIGNB/W/D, PMULHRSW and
  // PABSB/W/D); the 66 forms below are the xmm ones.
  if mp == MP_NONE & (op <= 11 | (28 <= op & op <= 30)) then {
    dispatch_mmx_38(op, pfx);
    return ()
  };
  // check_legacy_simd has raised the #UD of the other opcodes and
  // prefixes, a decoding fault that comes ahead of the source read.
  let modrm = fetch(1);
  let xreg = modrm_xreg(modrm, pfx);
  let src = modrm_xrm(modrm, pfx);

  // PMOVSX/PMOVZX read less than 128 bits from memory (no alignment check).
  // Decode them before the aligned 128-bit read to avoid spurious #GP.
  let src_xmm : xmmword =
    if op == 32 | op == 35 | op == 37 | op == 48 | op == 51 | op == 53 then
      zero_extend(decode_xmm_partial_src(64, src))
    else if op == 33 | op == 36 | op == 49 | op == 52 then
      zero_extend(decode_xmm_partial_src(32, src))
    else if op == 34 | op == 50 then
      zero_extend(decode_xmm_partial_src(16, src))
    else if op == 42 then
      decode_xmm_src_aligned(src)  // MOVNTDQA
    else
      decode_xmm_src(src);

  match op {
    // SSSE3 — PSHUFB
    0  => ZMM[xreg][127..0] = pshufb(read_simd(xreg), src_xmm),
    // PHADDW xmm1, xmm2/m128
    1  => ZMM[xreg][127..0] = packed_binop(PB_HorizAddW, 128, read_simd(xreg), src_xmm),
    // PHADDD xmm1, xmm2/m128
    2  => ZMM[xreg][127..0] = packed_binop(PB_HorizAddD, 128, read_simd(xreg), src_xmm),
    // PHADDSW xmm1, xmm2/m128
    3  => ZMM[xreg][127..0] = packed_binop(PB_HorizSatAddW, 128, read_simd(xreg), src_xmm),
    // PMADDUBSW xmm1, xmm2/m128
    4  => ZMM[xreg][127..0] = packed_binop(PB_Pmaddubsw, 16, read_simd(xreg), src_xmm),
    // PHSUBW xmm1, xmm2/m128
    5  => ZMM[xreg][127..0] = packed_binop(PB_HorizSubW, 128, read_simd(xreg), src_xmm),
    // PHSUBD xmm1, xmm2/m128
    6  => ZMM[xreg][127..0] = packed_binop(PB_HorizSubD, 128, read_simd(xreg), src_xmm),
    // PHSUBSW xmm1, xmm2/m128
    7  => ZMM[xreg][127..0] = packed_binop(PB_HorizSatSubW, 128, read_simd(xreg), src_xmm),
    // PSIGNB/W/D xmm1, xmm2/m128
    8  => ZMM[xreg][127..0] = packed_binop(PB_PSign,  8, read_simd(xreg), src_xmm),
    9  => ZMM[xreg][127..0] = packed_binop(PB_PSign, 16, read_simd(xreg), src_xmm),
    10 => ZMM[xreg][127..0] = packed_binop(PB_PSign, 32, read_simd(xreg), src_xmm),
    // PMULHRSW xmm1, xmm2/m128
    11 => ZMM[xreg][127..0] = packed_binop(PB_MulHRS, 16, read_simd(xreg), src_xmm),

    // SSE4.1 — PBLENDVB (implicit XMM0 mask)
    16 => {
      let a : xmmword = read_simd(xreg);
      let m : xmmword = read_simd(0);
      // For each byte, select src_xmm if high bit of mask byte is set, else keep a
      var r : xmmword = zeros();
      foreach (i from 0 to 15) {
        let lo = i * 8;
        r[(lo + 7)..lo] = blend(velem(8, a, i), velem(8, src_xmm, i), m[lo + 7])
      };
      ZMM[xreg][127..0] = r
    },

    // SSE4.1 — PTEST
    23 => {
      let a : xmmword = read_simd(xreg);
      let b : xmmword = src_xmm;
      ZF = is_zero(a & b);
      CF = is_zero(~(a) & b);
      OF = 0b0;
      AF = 0b0;
      PF = 0b0;
      SF = 0b0
    },

    // SSSE3 — PABSB/W/D
    28 => ZMM[xreg][127..0] = packed_unop(PU_Abs,  8, src_xmm),
    29 => ZMM[xreg][127..0] = packed_unop(PU_Abs, 16, src_xmm),
    30 => ZMM[xreg][127..0] = packed_unop(PU_Abs, 32, src_xmm),

    // SSE4.1 — PMOVSXBW/BD/BQ/WD/WQ/DQ (read m64/m32/m16, no alignment)
    32 => ZMM[xreg][127..0] = packed_widen_unop(PW_SignExtend,  8, 16, src_xmm[63..0]),
    33 => ZMM[xreg][127..0] = packed_widen_unop(PW_SignExtend,  8, 32, src_xmm[31..0]),
    34 => ZMM[xreg][127..0] = packed_widen_unop(PW_SignExtend,  8, 64, src_xmm[15..0]),
    35 => ZMM[xreg][127..0] = packed_widen_unop(PW_SignExtend, 16, 32, src_xmm[63..0]),
    36 => ZMM[xreg][127..0] = packed_widen_unop(PW_SignExtend, 16, 64, src_xmm[31..0]),
    37 => ZMM[xreg][127..0] = packed_widen_unop(PW_SignExtend, 32, 64, src_xmm[63..0]),

    // SSE4.1 — PMULDQ (signed 32×32→64)
    40 => ZMM[xreg][127..0] = packed_binop(PB_Pmuldq, 64, read_simd(xreg), src_xmm),
    // PCMPEQQ xmm1, xmm2/m128
    41 => ZMM[xreg][127..0] = packed_binop(PB_CmpEq, 64, read_simd(xreg), src_xmm),
    // MOVNTDQA xmm, m128
    42 => match src {
      XRM_reg(_) => raise_UD(),
      XRM_mem(_) => ZMM[xreg][127..0] = src_xmm,
    },
    // PACKUSDW xmm1, xmm2/m128
    43 => ZMM[xreg][127..0] = packed_pack(PN_SatSU, 32, 16, read_simd(xreg), src_xmm),

    // SSE4.1 — PMOVZXBW/BD/BQ/WD/WQ/DQ (read m64/m32/m16, no alignment)
    48 => ZMM[xreg][127..0] = packed_widen_unop(PW_ZeroExtend,  8, 16, src_xmm[63..0]),
    49 => ZMM[xreg][127..0] = packed_widen_unop(PW_ZeroExtend,  8, 32, src_xmm[31..0]),
    50 => ZMM[xreg][127..0] = packed_widen_unop(PW_ZeroExtend,  8, 64, src_xmm[15..0]),
    51 => ZMM[xreg][127..0] = packed_widen_unop(PW_ZeroExtend, 16, 32, src_xmm[63..0]),
    52 => ZMM[xreg][127..0] = packed_widen_unop(PW_ZeroExtend, 16, 64, src_xmm[31..0]),
    53 => ZMM[xreg][127..0] = packed_widen_unop(PW_ZeroExtend, 32, 64, src_xmm[63..0]),

    // SSE4.2 — PCMPGTQ
    55 => ZMM[xreg][127..0] = packed_binop(PB_CmpGt, 64, read_simd(xreg), src_xmm),
    // SSE4.1 — PMINSB/SD, PMINUW/UD
    56 => ZMM[xreg][127..0] = packed_binop(PB_MinS,  8, read_simd(xreg), src_xmm),
    57 => ZMM[xreg][127..0] = packed_binop(PB_MinS, 32, read_simd(xreg), src_xmm),
    58 => ZMM[xreg][127..0] = packed_binop(PB_MinU, 16, read_simd(xreg), src_xmm),
    59 => ZMM[xreg][127..0] = packed_binop(PB_MinU, 32, read_simd(xreg), src_xmm),
    // SSE4.1 — PMAXSB/SD, PMAXUW/UD
    60 => ZMM[xreg][127..0] = packed_binop(PB_MaxS,  8, read_simd(xreg), src_xmm),
    61 => ZMM[xreg][127..0] = packed_binop(PB_MaxS, 32, read_simd(xreg), src_xmm),
    62 => ZMM[xreg][127..0] = packed_binop(PB_MaxU, 16, read_simd(xreg), src_xmm),
    63 => ZMM[xreg][127..0] = packed_binop(PB_MaxU, 32, read_simd(xreg), src_xmm),
    // SSE4.1 — PMULLD
    64 => ZMM[xreg][127..0] = packed_binop(PB_MulLow, 32, read_simd(xreg), src_xmm),
    // PHMINPOSUW xmm1, xmm2/m128
    65 => ZMM[xreg][127..0] = avx_phminposuw_128(src_xmm),

    // AES-NI — AESIMC
    219 => ZMM[xreg][127..0] = aesimc(src_xmm),
    // AES-NI — AESENC
    220 => ZMM[xreg][127..0] = aesenc(read_simd(xreg), src_xmm),
    // AES-NI — AESENCLAST
    221 => ZMM[xreg][127..0] = aesenclast(read_simd(xreg), src_xmm),
    // AES-NI — AESDEC
    222 => ZMM[xreg][127..0] = aesdec(read_simd(xreg), src_xmm),
    // AES-NI — AESDECLAST
    223 => ZMM[xreg][127..0] = aesdeclast(read_simd(xreg), src_xmm),

    // GFNI — GF2P8MULB (66 0F 38 CF)
    207 => {
      ZMM[xreg][127..0] = avx_gf2p8mulb(read_simd(xreg), src_xmm)
    },

    _ => raise_UD(),
  }
}

// 0F 3A xx — SSE integer operations (PBLENDW, PALIGNR, PEXTR*, PINSR*,
//            MPSADBW, PCLMULQDQ, PCMPxSTRx, AESKEYGENASSIST)
val dispatch_3byte_3a_sse_int : (byte, Prefixes) -> unit
function dispatch_3byte_3a_sse_int(opcode, pfx) = {
  let op : range(0, 255) = unsigned(opcode);
  let mp = get_mandatory_prefix(pfx);
  // NP 0F 3A 0F is PALIGNR mm1, mm2/m64, imm8 (SDM Vol.2B PALIGNR).
  if mp == MP_NONE & op == 15 then {
    mmx_palignr(pfx);
    return ()
  };
  if mp != MP_66 then raise_UD();
  let modrm = fetch(1);
  let xreg = modrm_xreg(modrm, pfx);
  let src = modrm_rm(modrm, pfx);
  let xsrc : XRM = match src {
    RM_reg(_) => XRM_reg(unsigned(pfx.rex_b @ modrm[2..0])),
    RM_mem(m) => XRM_mem(m),
  };
  // Every 0F 3A instruction ends with an imm8.  Fetch it before any operand
  // is accessed: a RIP-relative operand is relative to the end of the
  // instruction (see fixup_addr).
  let imm = fetch(1);
  match op {

    // SSE4.1 — PBLENDW
    14 => {
      let src_xmm = decode_xmm_src(xsrc);
      let a : xmmword = read_simd(xreg);
      var r : xmmword = zeros();
      foreach (i from 0 to 7) {
        let lo = i * 16;
        r[(lo + 15)..lo] = blend(velem(16, a, i), velem(16, src_xmm, i), imm[i])
      };
      ZMM[xreg][127..0] = r
    },

    // SSSE3 — PALIGNR
    15 => {
      let src_xmm = decode_xmm_src(xsrc);
      let concat : ymmword = read_simd(xreg) @ src_xmm;
      ZMM[xreg][127..0] = (concat >> (unsigned(imm) * 8))[127..0]
    },

    // SSE4.1 — PEXTRB r/m8, xmm, imm8
    20 => {
      let x = velem(8, ZMM[xreg], imm[3..0]);
      match src {
        RM_reg(_) => {
          let dst_reg = modrm_rm_reg(modrm, pfx);
          v(dst_reg) = zero_extend(32, x);
        },
        RM_mem(m) => write_mem(m, x),
      }
    },

    // SSE4.1 — PEXTRD/PEXTRQ r/m, xmm, imm8
    22 => {
      let xmm_src : xmmword = read_simd(xreg);
      if pfx.rex_w then {
        v(src) = velem(64, xmm_src, imm[0])
      } else {
        v(src) = velem(32, xmm_src, imm[1..0])
      }
    },

    // SSE4.1 — PINSRB xmm1, r32/m8, imm8: a register source is r32, whose
    // low byte is inserted (never AH-BH, which an r/m8 operand without REX
    // would name).
    32 => {
      let b : byte = match src {
        RM_reg(_) => v(32, src)[7..0],
        RM_mem(m) => read_mem(m),
      };
      ZMM[xreg][127..0] = insert_byte(read_simd(xreg), b, unsigned(imm[3..0]))
    },

    // SSE4.1 — PINSRD/PINSRQ xmm, r/m, imm8
    34 => {
      if pfx.rex_w then {
        let x : qword = v(src);
        let v_0 : xmmword = read_simd(xreg);
        let sel : range(0, 1) = unsigned(imm[0]);
        let r : xmmword = match sel {
          0 => v_0[127..64] @ x,
          1 => x @ v_0[63..0]
        };
        ZMM[xreg][127..0] = r
      } else {
        let x : dword = v(src);
        let v_0 : xmmword = read_simd(xreg);
        let sel : range(0, 3) = unsigned(imm[1..0]);
        let r : xmmword = insert_dword(v_0, x, sel);
        ZMM[xreg][127..0] = r
      }
    },

    // SSE4.1 — MPSADBW
    66 => {
      let src_xmm = decode_xmm_src(xsrc);
      ZMM[xreg][127..0] = mpsadbw(read_simd(xreg), src_xmm, imm)
    },

    // PCLMULQDQ xmm1, xmm2/m128, imm8
    68 => {
      let src_xmm = decode_xmm_src(xsrc);
      ZMM[xreg][127..0] = pclmulqdq_lane(read_simd(xreg), src_xmm, imm)
    },

    // SSE4.2 — PCMPESTRM (no alignment requirement — SDM exception class 4)
    96 => {
      let src_xmm = decode_xmm_src_u(xsrc);
      let la = pcmp_length_reg(pfx, RAX);
      let lb = pcmp_length_reg(pfx, RDX);
      let (mask, cf_val, zf_val, sf_val, of_val) = pcmpestrm(read_simd(xreg), la, src_xmm, lb, imm);
      ZMM[0][127..0] = mask;
      CF = cf_val;
      ZF = zf_val;
      SF = sf_val;
      OF = of_val;
      AF = 0b0;
      PF = 0b0
    },
    // SSE4.2 — PCMPESTRI (no alignment requirement — SDM exception class 4)
    97 => {
      let src_xmm = decode_xmm_src_u(xsrc);
      let la = pcmp_length_reg(pfx, RAX);
      let lb = pcmp_length_reg(pfx, RDX);
      let (idx, cf_val, zf_val, sf_val, of_val) = pcmpestri(read_simd(xreg), la, src_xmm, lb, imm);
      v(RCX) = idx;
      CF = cf_val;
      ZF = zf_val;
      SF = sf_val;
      OF = of_val;
      AF = 0b0;
      PF = 0b0
    },
    // SSE4.2 — PCMPISTRM (no alignment requirement — SDM exception class 4)
    98 => {
      let src_xmm = decode_xmm_src_u(xsrc);
      let (mask, cf_val, zf_val, sf_val, of_val) = pcmpistrm(read_simd(xreg), src_xmm, imm);
      ZMM[0][127..0] = mask;
      CF = cf_val;
      ZF = zf_val;
      SF = sf_val;
      OF = of_val;
      AF = 0b0;
      PF = 0b0
    },
    // SSE4.2 — PCMPISTRI (no alignment requirement — SDM exception class 4)
    99 => {
      let src_xmm = decode_xmm_src_u(xsrc);
      let (idx, cf_val, zf_val, sf_val, of_val) = pcmpistri(read_simd(xreg), src_xmm, imm);
      v(RCX) = idx;
      CF = cf_val;
      ZF = zf_val;
      SF = sf_val;
      OF = of_val;
      AF = 0b0;
      PF = 0b0
    },

    // AES-NI — AESKEYGENASSIST
    223 => {
      ZMM[xreg][127..0] = aeskeygenassist(decode_xmm_src(xsrc), imm)
    },

    // GFNI — GF2P8AFFINEQB (66 0F 3A CE)
    206 => {
      let src_xmm = decode_xmm_src(xsrc);
      ZMM[xreg][127..0] = avx_gf2p8affineqb(read_simd(xreg), src_xmm, imm)
    },

    // GFNI — GF2P8AFFINEINVQB (66 0F 3A CF)
    207 => {
      let src_xmm = decode_xmm_src(xsrc);
      ZMM[xreg][127..0] = avx_gf2p8affineinvqb(read_simd(xreg), src_xmm, imm)
    },

    _ => raise_UD(),
  }
}
