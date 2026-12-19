// =========================================================================
// XSAVE / XRSTOR / XSAVEC / XSAVEOPT / XSAVES / XRSTORS
//
// Save and restore extended processor state (x87, SSE, AVX, AVX-512).
// SDM Chapter 13.
// =========================================================================

// -------------------------------------------------------------------------
// XSAVE area layout (CPUID leaf 0xD), from the implementation's
// parameters xsave_comp_size, xsave_comp_offset and xsave_comp_align
// (regs.sail).
//
// Standard format: "Each state component i (i≥ 2) is located at the byte
// offset from the base address of the XSAVE area enumerated in
// CPUID.0DH.i:EBX" (SDM Vol.1 §13.4.3 p.13-9).  The size for a set of
// components is the end of the last one, at least 576 (the legacy region
// and the header).
//
// Compacted format (same page): the first component of XCOMP_BV is at 576;
// each other one i at "locationJ + sizeJ" after the preceding one j, or
// "ceiling(locationJ + sizeJ, 64)" where CPUID.0DH.i:ECX[1] = 1.
// -------------------------------------------------------------------------

// The #UD of the XSAVE feature set (SDM Vol.2D XSAVE, XSAVEOPT, XSAVEC,
// XSAVES, XRSTOR, XRSTORS, XSETBV; Vol.2B XGETBV): "If
// CPUID.01H:ECX.XSAVE[26] = 0", "If CR4.OSXSAVE[bit 18] = 0", and for an
// extension of CPUID.0DH.01H:EAX (ext; true for the base instructions)
// "If ... CPUID.0DH.01H:EAX.<bit> = 0".  The model raises it ahead of the
// #NM of CR0.TS; the two are in one class of Vol.3A Table 7-2, within
// which "the priority of events ... is implementation-dependent" (p.7-9).
val check_xsave_enabled : bool -> unit
function check_xsave_enabled(ext) =
  if ~(has_xsave) | ~(ext) | CR4[18] == bitzero then raise_UD()

val xsave_std_offset : range(0, 18) -> int
function xsave_std_offset(component) = unsigned(xsave_comp_offset[component])

val xsave_comp_bytes : range(0, 18) -> int
function xsave_comp_bytes(component) = unsigned(xsave_comp_size[component])

// The standard-format size for the components of mask.
val xsave_area_size_standard : qword -> dword
function xsave_area_size_standard(mask) = {
  // The offsets need not be ordered. Keep the carry of the two
  // 32-bit fields until after selecting the largest enabled end.
  var size : qword = to_bits(64, 576);
  foreach (i from 2 to 18) {
    let last = zero_extend(64, xsave_comp_offset[i]) + zero_extend(64, xsave_comp_size[i]);
    size = blend(size, last, mask[i] & is_gt_u(last, size))
  };
  size[31..0]
}

// The offset in the compacted format of the component that follows
// `offset`, the end of the components before it: aligned to 64 bytes
// where CPUID.0DH.i:ECX[1] is set.
val xsave_compacted_place : (qword, range(0, 18)) -> qword
function xsave_compacted_place(offset, i) =
  if xsave_comp_align[i] then (offset + 63) & 0xFFFFFFFFFFFFFFC0 else offset

// Earlier slots consume space even if the transfer skips them.
// Only the last requested slot determines the segment bound.
val xsave_compacted_end : (qword, qword) -> dword
function xsave_compacted_end(layout, requested) = {
  var offset : qword = to_bits(64, 576);
  var limit : qword = offset;
  foreach (i from 2 to 18) {
    let last = xsave_compacted_place(offset, i) + xsave_comp_bytes(i);
    offset = blend(offset, last, layout[i]);
    limit = blend(limit, offset, layout[i] & requested[i])
  };
  limit[31..0]
}

val xsave_area_size_compacted : qword -> dword
function xsave_area_size_compacted(mask) = xsave_compacted_end(mask, mask)

// -------------------------------------------------------------------------
// FTW conversion: full 16-bit tag word <-> abridged 8-bit tag word
//
// Full: 2 bits per register (0=valid, 1=zero, 2=special, 3=empty)
// Abridged: 1 bit per register (0=empty, 1=valid/zero/special)
// -------------------------------------------------------------------------

val ftw_full_to_abridged : word -> byte
function ftw_full_to_abridged(tw) = {
  var result : byte = 0x00;
  foreach (i from 0 to 7) {
    result[i] = ~(tw[2 * i] & tw[2 * i + 1])
  };
  result
}

val ftw_abridged_to_full : byte -> word
function ftw_abridged_to_full(ab) = {
  var tw : word = 0x0000;
  foreach (i from 0 to 7) {
    // A nonempty register is tagged valid (00); FNSTENV and FNSAVE
    // classify its contents (x87_tag_word).
    tw[2 * i + 1 .. 2 * i] = sign_extend(~(ab[i]))
  };
  tw
}

// -------------------------------------------------------------------------
// The legacy region, shared by FXSAVE/FXRSTOR and the x87 and SSE
// components of XSAVE/XRSTOR (SDM Vol.1 §10.5.1, Tables 10-2 and 10-3).
// With REX.W (FXSAVE64, XSAVE64, ...) the x87 instruction and data
// pointers are 64-bit offsets; otherwise each is a 32-bit offset and a
// selector.  Bytes 416-511 are neither written nor read.
// -------------------------------------------------------------------------

// With a 16- or 32-bit address size the image wraps at the effective
// address limit on both Zen 4 and Emerald Rapids. Keep the segment base
// separate until after adding each field, including the XSAVE header.
union LegacyArea = {
  LegacyLinear : qword,
  LegacyOffset : (segreg_idx, qword, qword, SegAccess),
}

val legacy_at : (LegacyArea, int) -> qword
function legacy_at(area, displacement) = match area {
  LegacyLinear(base) => base + displacement,
  LegacyOffset(seg, offset, mask, _) => {
    let linear = get_seg_base(seg) + ((offset + displacement) & mask);
    if cur_mode == LongMode then linear else zero_extend(linear[31..0])
  },
}

val segmented_area : (segreg_idx, qword, qword, int, SegAccess) -> LegacyArea
function segmented_area(seg, offset, mask, bytes, access) = {
  let last = offset + bytes - 1;
  // A wrapping image touches both endpoints. Since valid segment
  // offsets form one interval, check the full range in that case.
  let wraps : qword = sign_extend(is_gt_u(last, mask));
  let first = offset & ~(wraps);
  let high = (last | wraps) & mask;
  let size = unsigned(high) - unsigned(first) + 1;
  check_seg_access(seg, first, size, access);
  if cur_mode == LongMode then check_canonical_range(seg, get_seg_base(seg) + first, size);
  LegacyOffset(seg, offset, mask, access)
}

val image_area : (MemRef, Prefixes, int, SegAccess) -> LegacyArea
function image_area(m, pfx, bytes, access) = {
  let asz = get_address_size(pfx);
  if asz == 64 then LegacyLinear(seg_linear_at(m, 0, bytes, access))
  else {
    let mask : qword = if asz == 16 then 0x000000000000FFFF else 0x00000000FFFFFFFF;
    segmented_area(m.seg, fixup_addr(m.addr) & mask, mask, bytes, access)
  }
}

val fx_area : (MemRef, Prefixes, SegAccess) -> LegacyArea
function fx_area(m, pfx, access) = image_area(m, pfx, 512, access)

// The legacy region and header take 576 bytes for the segment limit.
// In 64-bit mode check only the base here. A fault on an earlier
// component can come before an access to the header.
val xsave_area_base : (MemRef, Prefixes, SegAccess) -> LegacyArea
function xsave_area_base(m, pfx, access) = {
  let area = image_area(m, pfx, if cur_mode == LongMode then 1 else 576, access);
  // All six instructions require 64-byte linear alignment even for RFBM = 0.
  if legacy_at(area, 0)[5..0] != 0b000000 then raise_GP0();
  area
}

// A segment-limit fault on the extended region precedes all transfers,
// including updates to legacy fields. Preserve component-by-component
// paging and canonical-address checks in 64-bit mode.
val check_xsave_segment : (LegacyArea, qword, qword, bool) -> unit
function check_xsave_segment(area, layout, requested, compact) = match area {
  LegacyLinear(_) => (),
  LegacyOffset(seg, offset, mask, access) => {
    if cur_mode != LongMode then {
      let size = if compact then xsave_compacted_end(layout, requested)
                 else xsave_area_size_standard(requested);
      let _ = segmented_area(seg, offset, mask, unsigned(size), access);
      ()
    }
  },
}

val component_area : (LegacyArea, int) -> LegacyArea
function component_area(area, displacement) = match area {
  LegacyLinear(base) => LegacyLinear(base + displacement),
  LegacyOffset(seg, offset, mask, access) => {
    LegacyOffset(seg, (offset + displacement) & mask, mask, access)
  },
}

// The x87 component: FCW, FSW, the abridged FTW, FOP, FIP and FDP, and
// ST(0)-ST(7) in stack order, each in 16 bytes (SDM Vol.2A FXSAVE, Field
// Definitions p.3-413-3-414; APM Vol.2 §11.5.10, Figures 11-9 and 11-10
// p.362-363).  The reserved parts, for which the two manuals give no
// common value, are written undefined: FOP bits 15:11 ("upper 5 bits are
// reserved"), bytes 0Eh-0Fh and 16h-17h of the 32-bit format ("rsrvd, IGN"
// in the APM), the last 6 bytes of each register, and byte 5, "Rsvd" in the
// SDM and "(Byte 05h contains the value 00h.)" in the APM.  Two more rules
// are the SDM's alone, and the fields they reserve are undefined as well:
// after MMX code "the high 16 bits of the field are reserved" for each
// register, which the APM saves like any other, and in 16-bit mode the
// "high 16 bits are reserved" of FIP and FDP.
//
// The SDM saves FOP, FIP, FCS, FDP and FDS always (Vol.1 §8.1.8).  The APM
// saves them only while an x87 exception is pending (FSW.ES = 1): FXSAVE
// "does not save the x87 pointer registers" otherwise (Vol.5 FXSAVE p.26),
// nor does XSAVE "On processors where CPUID Fn8000_0008_EBX[2] is 0", and
// with RstrFpErrPtrs "the error pointer fields in the save area are zeroed
// if there is no pending #MF" (Vol.2 §11.5.10 p.361, Vol.4 XSAVE p.1774).
// With FSW.ES = 0 the fields are therefore undefined, but for those of an
// XSAVE with RstrFpErrPtrs (fx is FXSAVE).
val xsave_pointer : forall 'n, 'n in {11, 16, 64}. (bits('n), bool) -> bits('n)
function xsave_pointer(value, fx) = {
  let absent : bits('n) = if ~(fx) & has_rstr_fp_err_ptrs then zeros() else undefined;
  blend(absent, value, x87_sw[7])
}

val xsave_x87 : (LegacyArea, bool, bool) -> unit
function xsave_x87(base, w, fx) = {
  let fop = xsave_pointer(x87_fop, fx);
  let fip = xsave_pointer(x87_fip, fx);
  let fdp = xsave_pointer(x87_fdp, fx);
  let fcs = xsave_pointer(x87_saved_selector(x87_fcs), fx);
  let fds = xsave_pointer(x87_saved_selector(x87_fds), fx);
  let mode16 = cur_mode != LongMode & get_cs_db() == bitzero;
  let fip32 : dword = if mode16 then (undefined : word) @ fip[15..0] else fip[31..0];
  let fdp32 : dword = if mode16 then (undefined : word) @ fdp[15..0] else fdp[31..0];
  write_mem(legacy_at(base, 0), x87_cw);
  write_mem(legacy_at(base, 2), x87_sw);
  write_mem(legacy_at(base, 4), ftw_full_to_abridged(x87_tw));
  write_mem(legacy_at(base, 5), undefined : byte);
  write_mem(legacy_at(base, 6), (undefined : bits(5)) @ fop);
  if w then {
    write_mem(legacy_at(base, 8), fip);
    write_mem(legacy_at(base, 16), fdp)
  } else {
    write_mem(legacy_at(base, 8), fip32);
    write_mem(legacy_at(base, 12), (undefined : word) @ fcs);
    write_mem(legacy_at(base, 16), fdp32);
    write_mem(legacy_at(base, 20), (undefined : word) @ fds)
  };
  foreach (i from 0 to 7) {
    let st : fp80 = x87_read_st(i);
    let high : word = if x87_mmx_last then undefined else st[79..64];
    write_mem(legacy_at(base, 32 + 16 * i), high @ st[63..0]);
    write_mem(48, legacy_at(base, 32 + 16 * i + 10), undefined)
  }
}

// The x87 component back from an image, for FXRSTOR (fx) or XRSTOR.
// The SDM loads FOP, FIP and FDP always, and FCS and FDS from the 32-bit
// format; the 64-bit format (REX.W) "clears FCS and FDS" (Vol.1 §8.1.8).
// The APM's FXRSTOR loads the pointers only "when FXRSTOR sets FSW.ES=1
// after recomputing it" (Vol.5 FXRSTOR p.24), and its XRSTOR as well "On
// processors where CPUID Fn8000_0008_EBX[2] is 0"; with RstrFpErrPtrs
// XRSTOR loads them always, "and if in 64-bit mode the CS and DS portions
// of the error pointer registers are zeroed" (Vol.2 §11.5.10 p.361).  So
// when the recomputed FSW.ES is 0 they are undefined after the load, but
// for those of an XRSTOR with RstrFpErrPtrs.
val xrstor_x87 : (LegacyArea, bool, bool) -> unit
function xrstor_x87(base, w, fx) = {
  x87_set_cw(read_mem(legacy_at(base, 0)));
  x87_set_sw(read_mem(legacy_at(base, 2)));
  x87_tw = ftw_abridged_to_full(read_mem(legacy_at(base, 4)));
  let rstr : bool = ~(fx) & has_rstr_fp_err_ptrs;
  let pointers : bool = x87_sw[7] == bitone | rstr;
  let no_selectors : bool = w | rstr & cur_mode == LongMode;
  if pointers then {
    let fop : word = read_mem(legacy_at(base, 6));
    x87_fop = fop[10..0];
    if w then {
      x87_fip = read_mem(legacy_at(base, 8));
      x87_fdp = read_mem(legacy_at(base, 16))
    } else {
      x87_fip = zero_extend(read_mem(legacy_at(base, 8)) : dword);
      x87_fdp = zero_extend(read_mem(legacy_at(base, 16)) : dword)
    };
    x87_fcs = if no_selectors then zeros() else read_mem(legacy_at(base, 12));
    x87_fds = if no_selectors then zeros() else read_mem(legacy_at(base, 20))
  } else x87_forget_last();
  // ST(i) relative to the TOP just loaded.
  foreach (i from 0 to 7) {
    x87_ST[x87_physical(i)] = read_mem(legacy_at(base, 32 + 16 * i))
  }
}

// The MXCSR bits the processor accepts: the MXCSR_MASK parameter
// (regs.sail), or 0000FFBFH where that is 0 (SDM Vol.1 §11.6.6 p.11-21).
// FXSAVE and XSAVE store the parameter itself.
val mxcsr_mask : unit -> dword
function mxcsr_mask() = if MXCSR_MASK == zeros() then 0x0000FFBF else MXCSR_MASK

// LDMXCSR and VLDMXCSR: #GP(0) for a value that sets a reserved bit, one
// clear in MXCSR_MASK (SDM LDMXCSR).
val load_mxcsr : dword -> unit
function load_mxcsr(value) = {
  if (value & ~(mxcsr_mask())) != zeros() then raise_GP0();
  __ldmxcsr(value)
}

// Save just MXCSR and MXCSR_MASK (shared between SSE and AVX)
val xsave_mxcsr : LegacyArea -> unit
function xsave_mxcsr(base) = {
  write_mem(legacy_at(base, 24), __stmxcsr());
  write_mem(legacy_at(base, 28), MXCSR_MASK)
}

// The XMM registers in the legacy region: XMM0-XMM15 in 64-bit mode,
// XMM0-XMM7 outside it, where the rest of the area is reserved.
val legacy_xmm_count : unit -> {8, 16}
function legacy_xmm_count() = if cur_mode == LongMode then 16 else 8

// The SSE component: MXCSR, MXCSR_MASK and the XMM registers' low 128 bits.
val xsave_sse : LegacyArea -> unit
function xsave_sse(base) = {
  xsave_mxcsr(base);
  foreach (i from 0 to legacy_xmm_count() - 1) {
    write_mem(128, legacy_at(base, 160 + 16 * i), ZMM[i][127..0])
  }
}

// Restore just MXCSR.  The callers have checked its reserved bits
// (check_image_mxcsr) before loading any state.
val xrstor_mxcsr : LegacyArea -> unit
function xrstor_mxcsr(base) = {
  __ldmxcsr(read_mem(legacy_at(base, 24)))
}

val xrstor_xmm : LegacyArea -> unit
function xrstor_xmm(base) = {
  foreach (i from 0 to legacy_xmm_count() - 1) {
    let xmm_val : xmmword = read_mem(legacy_at(base, 160 + 16 * i));
    ZMM[i][127..0] = xmm_val
  }
}

val xrstor_sse : LegacyArea -> unit
function xrstor_sse(base) = {
  xrstor_mxcsr(base);
  xrstor_xmm(base)
}

// FXRSTOR and XRSTOR are #GP(0) for an image whose MXCSR, when loaded,
// would set a reserved bit (SDM Vol.2B FXRSTOR, XRSTOR).
val check_image_mxcsr : LegacyArea -> unit
function check_image_mxcsr(base) = {
  let mxcsr : dword = read_mem(legacy_at(base, 24));
  if (mxcsr & ~(mxcsr_mask())) != zeros() then raise_GP0()
}

// Both Zen 4 and Emerald Rapids check byte 511 before touching the
// image, even when its first byte is also unmapped. Translate that
// byte without reading or writing the software-owned tail. This also
// prevents partial restoration if a later field is on a missing page.
// FXSAVE and FXRSTOR m512byte (SDM Vol.2A): the x87 and SSE components of
// the legacy region.  As non-VEX instructions on XMM state they do not
// access bits 511:128 of the registers (Vol.1 §14.8).
//
// With CR4.OSFXSR clear, the SDM leaves SSE transfers implementation
// dependent (Vol.1 §10.5.1). The APM describes skipping both MXCSR and
// XMM registers (Vol.5 FXSAVE, FXRSTOR). Zen 4 and Emerald Rapids both
// skip the XMM fields but still save MXCSR and MXCSR_MASK, and both
// restore MXCSR as observed by an immediate FXSAVE.
val exec_fxsave : (LegacyArea, bool) -> unit
function exec_fxsave(base, w) = {
  let _ = translate_addr(legacy_at(base, 511), PT_Write);
  xsave_x87(base, w, true);
  if CR4[9] == bitone then xsave_sse(base)
  else xsave_mxcsr(base)
}

val exec_fxrstor : (LegacyArea, bool) -> unit
function exec_fxrstor(base, w) = {
  let _ = translate_addr(legacy_at(base, 511), PT_Read);
  check_image_mxcsr(base);
  xrstor_x87(base, w, true);
  xrstor_mxcsr(base);
  if CR4[9] == bitone then xrstor_xmm(base)
}

// -------------------------------------------------------------------------
// Save/restore at given address (used by both standard and compacted)
// -------------------------------------------------------------------------

val xsave_avx_at : LegacyArea -> unit
function xsave_avx_at(addr) = {
  foreach (i from 0 to legacy_xmm_count() - 1) {
    write_mem(128, legacy_at(addr, 16 * i), ZMM[i][255..128])
  }
}

val xsave_opmask_at : LegacyArea -> unit
function xsave_opmask_at(addr) = {
  foreach (i from 0 to 7) {
    write_mem(legacy_at(addr, 8 * i), KREG[i])
  }
}

val xsave_zmm_hi256_at : LegacyArea -> unit
function xsave_zmm_hi256_at(addr) = {
  foreach (i from 0 to legacy_xmm_count() - 1) {
    write_mem(256, legacy_at(addr, 32 * i), ZMM[i][511..256])
  }
}

val xsave_hi16_zmm_at : LegacyArea -> unit
function xsave_hi16_zmm_at(addr) = {
  if cur_mode == LongMode then foreach (i from 0 to 15) {
    write_mem(legacy_at(addr, 64 * i), ZMM[16 + i])
  }
}

val xrstor_avx_at : LegacyArea -> unit
function xrstor_avx_at(addr) = {
  foreach (i from 0 to legacy_xmm_count() - 1) {
    let upper : xmmword = read_mem(legacy_at(addr, 16 * i));
    ZMM[i] = ZMM[i][511..256] @ upper @ ZMM[i][127..0]
  }
}

val xrstor_opmask_at : LegacyArea -> unit
function xrstor_opmask_at(addr) = {
  foreach (i from 0 to 7) {
    KREG[i] = read_mem(legacy_at(addr, 8 * i))
  }
}

val xrstor_zmm_hi256_at : LegacyArea -> unit
function xrstor_zmm_hi256_at(addr) = {
  foreach (i from 0 to legacy_xmm_count() - 1) {
    let upper : ymmword = read_mem(legacy_at(addr, 32 * i));
    ZMM[i] = upper @ ZMM[i][255..0]
  }
}

// -------------------------------------------------------------------------
// Extended feature disable (SDM Vol.1 §13.14): XFD is enabled for state
// component i when XCR0[i] = IA32_XFD[i] = 1.  An instruction that would
// access the component then raises #NM after loading IA32_XFD_ERR with the
// component's bit.  XSAVE* save the component as if it were in its initial
// configuration (XSTATE_BV[i] = 0; XSAVE writes the initial state, the
// others nothing); XRSTOR* raise #NM only when XSTATE_BV[i] = 1.
// -------------------------------------------------------------------------

val xfd_enabled : range(0, 63) -> bool
function xfd_enabled(i) = XCR0[i] == bitone & IA32_XFD[i] == bitone

// The components with CPUID.0DH.i:ECX[2], those IA32_XFD can disable.  The
// model implements XFD for TILEDATA (component 18) only.
val xfd_supported : unit -> qword
function xfd_supported() =
  if has_xfd & XCR0_SUPPORTED[18] == bitone then 0x0000000000040000 else zeros()

val raise_xfd_nm : forall ('a : Type). range(0, 63) -> 'a
function raise_xfd_nm(i) = {
  IA32_XFD_ERR = IA32_XFD & (zero_extend(0b1) << i);
  throw Fault(EXN_NM, 0x00000000)
}

// -------------------------------------------------------------------------
// Intel AMX components (SDM Vol.1 §13.5.14): 17 is TILECFG in its LDTILECFG
// image (palette, start_row, colsb[8] at 16, rows[8] at 48; 64 bytes), 18
// is TILEDATA, the eight tiles in order, 16 rows of 64 bytes each, all
// 8 KB whatever TILECFG says.
// -------------------------------------------------------------------------

val xsave_tilecfg_at : LegacyArea -> unit
function xsave_tilecfg_at(addr) = {
  var buf : bits(512) = zeros();
  buf[7..0] = tilecfg_palette;
  buf[15..8] = tilecfg_start_row;
  foreach (n from 0 to 7) {
    buf[(16 * n + 143) .. (16 * n + 128)] = tilecfg_colsb[n];
    buf[(8 * n + 391) .. (8 * n + 384)] = tilecfg_rows[n]
  };
  write_mem(legacy_at(addr, 0), buf)
}

// TILEDATA, or its initial configuration (zeros) under XFD.
val xsave_tiledata_at : LegacyArea -> unit
function xsave_tiledata_at(addr) = {
  foreach (i from 0 to 127) {
    write_mem(legacy_at(addr, 64 * i), if xfd_enabled(18) then (zeros() : zmmword) else TMM[i])
  }
}

// XRSTOR of TILECFG: an image LDTILECFG would reject (#GP) initializes the
// register instead (TILES_CONFIGURED = 0), and TILEDATA is left alone.
val xrstor_tilecfg_at : LegacyArea -> unit
function xrstor_tilecfg_at(addr) = {
  let buf : bits(512) = read_mem(legacy_at(addr, 0));
  let palette : byte = buf[7..0];
  var error : bool = palette >_u 0x01;
  if palette != 0x00 then {
    if buf[127..16] != zeros() | buf[383..256] != zeros() | buf[511..448] != zeros() then error = true;
    foreach (n from 0 to 7) {
      let colsb : word = velem(16, buf, 8 + n);
      let rows : byte = velem(8, buf, 48 + n);
      if colsb >_u 0x0040 | rows >_u 0x10 then error = true;
      if (rows == 0x00) != (colsb == 0x0000) then error = true
    }
  };
  if error | palette == 0x00 then {
    amx_init_tilecfg()
  } else {
    tilecfg_palette = palette;
    tilecfg_start_row = buf[15..8];
    foreach (n from 0 to 7) {
      tilecfg_colsb[n] = velem(16, buf, 8 + n);
      tilecfg_rows[n] = velem(8, buf, 48 + n)
    }
  }
}

val xrstor_tiledata_at : LegacyArea -> unit
function xrstor_tiledata_at(addr) = {
  foreach (i from 0 to 127) {
    TMM[i] = read_mem(legacy_at(addr, 64 * i))
  }
}

val xrstor_hi16_zmm_at : LegacyArea -> unit
function xrstor_hi16_zmm_at(addr) = {
  if cur_mode == LongMode then foreach (i from 0 to 15) {
    ZMM[16 + i] = read_mem(legacy_at(addr, 64 * i))
  }
}

// -------------------------------------------------------------------------
// Standard-format save/restore wrappers (base + CPUID.0DH.i:EBX)
// -------------------------------------------------------------------------

val xsave_avx : LegacyArea -> unit
function xsave_avx(base) = xsave_avx_at(component_area(base, xsave_std_offset(2)))

val xsave_opmask : LegacyArea -> unit
function xsave_opmask(base) = xsave_opmask_at(component_area(base, xsave_std_offset(5)))

val xsave_zmm_hi256 : LegacyArea -> unit
function xsave_zmm_hi256(base) = xsave_zmm_hi256_at(component_area(base, xsave_std_offset(6)))

val xsave_hi16_zmm : LegacyArea -> unit
function xsave_hi16_zmm(base) = xsave_hi16_zmm_at(component_area(base, xsave_std_offset(7)))

val xrstor_avx : LegacyArea -> unit
function xrstor_avx(base) = xrstor_avx_at(component_area(base, xsave_std_offset(2)))

val xrstor_opmask : LegacyArea -> unit
function xrstor_opmask(base) = xrstor_opmask_at(component_area(base, xsave_std_offset(5)))

val xrstor_zmm_hi256 : LegacyArea -> unit
function xrstor_zmm_hi256(base) = xrstor_zmm_hi256_at(component_area(base, xsave_std_offset(6)))

val xrstor_hi16_zmm : LegacyArea -> unit
function xrstor_hi16_zmm(base) = xrstor_hi16_zmm_at(component_area(base, xsave_std_offset(7)))

// -------------------------------------------------------------------------
// Initialize state components to their default values (Section 13.6)
// -------------------------------------------------------------------------

val xinit_x87 : unit -> unit
function xinit_x87() = x87_init()

val xinit_xmm : unit -> unit
function xinit_xmm() = {
  foreach (i from 0 to legacy_xmm_count() - 1) {
    ZMM[i][127..0] = zeros()
  }
}

val xinit_sse : unit -> unit
function xinit_sse() = {
  xinit_xmm();
  __ldmxcsr(0x00001F80)
}

val xinit_avx : unit -> unit
function xinit_avx() = {
  foreach (i from 0 to legacy_xmm_count() - 1) {
    // Zero upper 128 bits (YMM_Hi128), preserve low 128
    ZMM[i] = ZMM[i][511..256] @ (zeros() : xmmword) @ ZMM[i][127..0]
  }
}

val xinit_opmask : unit -> unit
function xinit_opmask() = {
  foreach (i from 0 to 7) {
    KREG[i] = zeros()
  }
}

val xinit_zmm_hi256 : unit -> unit
function xinit_zmm_hi256() = {
  foreach (i from 0 to legacy_xmm_count() - 1) {
    // Zero upper 256 bits, preserve low 256
    ZMM[i] = (zeros() : ymmword) @ ZMM[i][255..0]
  }
}

val xinit_hi16_zmm : unit -> unit
function xinit_hi16_zmm() = {
  if cur_mode == LongMode then foreach (i from 0 to 15) {
    ZMM[16 + i] = zeros()
  }
}

// The extended-region components the model implements, by number: save
// component i at addr, restore it from addr, and initialize it.
val xsave_component_at : (range(0, 18), LegacyArea) -> unit
function xsave_component_at(i, addr) = match i {
  2 => xsave_avx_at(addr),
  5 => xsave_opmask_at(addr),
  6 => xsave_zmm_hi256_at(addr),
  7 => xsave_hi16_zmm_at(addr),
  17 => xsave_tilecfg_at(addr),
  18 => xsave_tiledata_at(addr),
  _ => ()
}

val xrstor_component_at : (range(0, 18), LegacyArea) -> unit
function xrstor_component_at(i, addr) = match i {
  2 => xrstor_avx_at(addr),
  5 => xrstor_opmask_at(addr),
  6 => xrstor_zmm_hi256_at(addr),
  7 => xrstor_hi16_zmm_at(addr),
  17 => xrstor_tilecfg_at(addr),
  18 => xrstor_tiledata_at(addr),
  _ => ()
}

val xinit_component : range(0, 18) -> unit
function xinit_component(i) = match i {
  2 => xinit_avx(),
  5 => xinit_opmask(),
  6 => xinit_zmm_hi256(),
  7 => xinit_hi16_zmm(),
  17 => amx_init_tilecfg(),
  18 => amx_zero_all_tiles(),
  _ => ()
}

// =========================================================================
// XINUSE, the state-component bitmap of the init optimization (SDM Vol.1
// §13.6 p.13-18): "If XINUSE[i] = 0, state component i is known to be in
// its initial configuration; otherwise XINUSE[i] = 1.  It is possible for
// XINUSE[i] to be 1 even when state component i is in its initial
// configuration." The APM leaves the same choice implementation dependent
// (Vol.4 XSAVE p.1774). Emerald Rapids keeps restored components in use
// even if they contain their initial values. Zen 4 detects those values.
// The initial configurations, from §13.6: x87 with FCW 037FH, FSW 0000H, FTW FFFFH,
// FCS, FDS, FIP and FDP 0 and ST0-ST7 0; SSE with the XMM registers 0
// ("XINUSE[1] pertains only to the state of the XMM registers and not to
// MXCSR"); AVX, ZMM_Hi256 and Hi16_ZMM with their parts of the vector
// registers 0, of registers 0-15 in 64-bit mode and 0-7 outside it, where
// Hi16_ZMM "is always in its initial configuration"; opmask with k0-k7 0;
// and AMX with "the TILECFG register is zero and all tile data are zero"
// (both components).
// =========================================================================

val xinuse : unit -> qword
function xinuse() = {
  // In compatibility mode Zen 4 reports nonzero hidden vectors as in
  // use. Emerald Rapids reports Hi16_ZMM as initial even after restore.
  // These choices affect XINUSE only. Neither profile transfers those
  // hidden registers (SDM Vol.1 §§13.6, 13.13).
  let n = if vendor == Vendor_AMD then 16 else legacy_xmm_count();
  // OR each register bank before testing it. A symbolic register
  // value must not fork execution on each iteration of the scan.
  var st : fp80 = zeros();
  var opmask : qword = zeros();
  foreach (i from 0 to 7) {
    st = st | x87_ST[i];
    opmask = opmask | KREG[i]
  };
  var lo : zmmword = zeros();
  foreach (i from 0 to n - 1) {
    lo = lo | ZMM[i]
  };
  var hi : zmmword = zeros();
  if cur_mode == LongMode | vendor == Vendor_AMD then foreach (i from 16 to 31) {
    hi = hi | ZMM[i]
  };
  var cfg : bits(24) = zero_extend(tilecfg_palette @ tilecfg_start_row);
  foreach (j from 0 to 7) {
    cfg = cfg | (tilecfg_colsb[j] @ tilecfg_rows[j])
  };
  var tiles : zmmword = zeros();
  foreach (i from 0 to 127) {
    tiles = tiles | TMM[i]
  };

  var used : qword = zeros();
  used[0] = is_ne(x87_cw @ x87_sw @ x87_tw, 0x037F0000FFFF) |
            is_nonzero(x87_fcs @ x87_fds @ x87_fip @ x87_fdp @ st);
  used[1] = is_nonzero(lo[127..0]);
  used[2] = is_nonzero(lo[255..128]);
  used[5] = is_nonzero(opmask);
  used[6] = is_nonzero(lo[511..256]);
  used[7] = is_nonzero(hi);
  used[18..17] = sign_extend(is_nonzero(cfg) | is_nonzero(tiles));
  if vendor == Vendor_Intel then {
    used = used | XSTATE_RESTORED;
    if cur_mode != LongMode then used[7] = bitzero
  };
  used
}

// What XSAVE* save XSTATE_BV from: a component XFD disables they save "as
// if XINUSE[i] = 0 (and the state component was in its initial state)"
// (§13.14 p.13-27).
val xinuse_saved : unit -> qword
function xinuse_saved() = xinuse() & ~(XCR0 & IA32_XFD)

// =========================================================================
// XSAVE and XSAVEOPT — standard format save (SDM Vol.1 §13.7 p.13-19,
// §13.9 p.13-22)
//
// RFBM = XCR0 & EDX:EAX.  XSTATE_BV[i] is kept for RFBM[i] = 0 and set to
// XINUSE[i] for RFBM[i] = 1; neither instruction "write[s] any part of the
// XSAVE header other than the XSTATE_BV field; in particular, it does not
// write to the XCOMP_BV field."  XSAVE saves every component of RFBM.
// XSAVEOPT uses the init optimization, "If XINUSE[i] = 0, state component
// i is not saved to the XSAVE area (even if RFBM[i] = 1)", except for
// MXCSR and MXCSR_MASK, saved for RFBM[1] or RFBM[2] by both; the model
// does not use its modified optimization, which an implementation may
// lack ("XMODIFIED[i] is always 1", §13.6).
// =========================================================================

val xsave_standard : (LegacyArea, qword, bool, bool) -> unit
function xsave_standard(base, mask, w, opt) = {
  let rfbm : qword = mask & XCR0;
  check_xsave_segment(base, rfbm, rfbm, false);
  let used : qword = xinuse_saved();
  let save : qword = if opt then rfbm & used else rfbm;

  if save[0] == bitone then xsave_x87(base, w, false);
  if save[1] == bitone then xsave_sse(base)
  else if rfbm[1] == bitone | rfbm[2] == bitone then xsave_mxcsr(base);
  if save[2] == bitone then xsave_avx(base);
  if save[5] == bitone then xsave_opmask(base);
  if save[6] == bitone then xsave_zmm_hi256(base);
  if save[7] == bitone then xsave_hi16_zmm(base);
  if save[17] == bitone then xsave_tilecfg_at(component_area(base, xsave_std_offset(17)));
  if save[18] == bitone then xsave_tiledata_at(component_area(base, xsave_std_offset(18)));

  let old_bv : qword = read_mem(legacy_at(base, 512));
  write_mem(legacy_at(base, 512), (old_bv & ~(rfbm)) | (used & rfbm))
}

val exec_xsave : (LegacyArea, qword, bool) -> unit
function exec_xsave(base, mask, w) = xsave_standard(base, mask, w, false)

val exec_xsaveopt : (LegacyArea, qword, bool) -> unit
function exec_xsaveopt(base, mask, w) = xsave_standard(base, mask, w, true)

// =========================================================================
// XSAVEC — Compacted format save (SDM Vol.1 §13.10 p.13-23)
//
// RFBM = XCR0 & EDX:EAX.  XCOMP_BV[63] = 1 and XCOMP_BV[62:0] = RFBM;
// XSTATE_BV = RFBM & XINUSE, written whole.  The SDM adds that "if
// RFBM[1] = 1 and MXCSR does not have the value 1F80H, XSAVEC writes
// XSTATE_BV[1] as 1 even if XINUSE[1] = 0", for "XINUSE[1] pertains only
// to the state of the XMM registers and not to MXCSR"; the APM has
// XSTATE_BV = "the logical AND of the RFBM and XINUSE bitmaps" and no
// such rule (Vol.4 XSAVEC p.1776), so with the XMM registers in their
// initial configuration XSTATE_BV[1] is XINUSE[1], either value, there.
// Both the Zen 4 and Emerald Rapids profiles set it for non-reset MXCSR.
// With the init optimization a component is saved only where XSTATE_BV is 1, the
// SSE one with MXCSR and MXCSR_MASK, whatever RFBM[2] is.  Components are
// packed from offset 576 in the order of XCOMP_BV, each in its place
// whether saved or not (xsave_compacted_place).  A component XFD disables
// keeps its place too (XCOMP_BV is unaffected, §13.14) but is not written
// (xinuse_saved).
// =========================================================================

val exec_xsavec : (LegacyArea, qword, bool) -> unit
function exec_xsavec(base, mask, w) = {
  let rfbm : qword = mask & XCR0;
  check_xsave_segment(base, rfbm, rfbm, true);
  var save : qword = rfbm & xinuse_saved();
  save[1] = save[1] | (rfbm[1] & is_ne(__stmxcsr(), 0x00001F80));

  // Save legacy region (same offsets as standard format)
  if save[0] == bitone then xsave_x87(base, w, false);
  if save[1] == bitone then xsave_sse(base);

  var offset : qword = to_bits(64, 576);
  foreach (i from 2 to 18) {
    if rfbm[i] == bitone then {
      offset = xsave_compacted_place(offset, i);
      if save[i] == bitone then xsave_component_at(i, component_area(base, unsigned(offset)));
      offset = offset + xsave_comp_bytes(i)
    }
  };

  write_mem(legacy_at(base, 512), save);                       // XSTATE_BV
  write_mem(legacy_at(base, 520), rfbm | 0x8000000000000000)   // XCOMP_BV
}

// =========================================================================
// XSAVES — Save with supervisor state support (SDM Section 13.11)
//
// Like XSAVEC but RFBM = (XCR0 | IA32_XSS) & EDX:EAX
// Requires CPL = 0.  We don't model IA32_XSS (= 0).
// =========================================================================

val exec_xsaves : (LegacyArea, qword, bool) -> unit
function exec_xsaves(base, mask, w) = exec_xsavec(base, mask, w)

// Standard form XRSTOR
val xrstor_standard : (LegacyArea, qword, qword, bool) -> unit
function xrstor_standard(base, rfbm, xstate_bv, w) = {
  check_xsave_segment(base, rfbm, rfbm, false);
  let to_restore : qword = rfbm & xstate_bv;
  let to_init : qword = rfbm & ~(xstate_bv);

  if to_restore[0] == bitone then xrstor_x87(base, w, false);
  if to_init[0] == bitone then xinit_x87();

  // The standard form loads MXCSR from the image for RFBM[1] or RFBM[2],
  // whatever XSTATE_BV says, and the SSE component then loads or
  // initializes only the XMM registers (SDM Vol.2B XRSTOR, Operation).
  if rfbm[1] == bitone | rfbm[2] == bitone then xrstor_mxcsr(base);
  if to_restore[1] == bitone then xrstor_xmm(base);
  if to_init[1] == bitone then xinit_xmm();

  if to_restore[2] == bitone then xrstor_avx(base);
  if to_init[2] == bitone then xinit_avx();

  if to_restore[5] == bitone then xrstor_opmask(base);
  if to_init[5] == bitone then xinit_opmask();

  if to_restore[6] == bitone then xrstor_zmm_hi256(base);
  if to_init[6] == bitone then xinit_zmm_hi256();

  if to_restore[7] == bitone then xrstor_hi16_zmm(base);
  if to_init[7] == bitone then xinit_hi16_zmm();

  if to_restore[17] == bitone then xrstor_tilecfg_at(component_area(base, xsave_std_offset(17)));
  if to_init[17] == bitone then amx_init_tilecfg();

  if to_restore[18] == bitone then xrstor_tiledata_at(component_area(base, xsave_std_offset(18)));
  if to_init[18] == bitone then amx_zero_all_tiles();
  XSTATE_RESTORED = (XSTATE_RESTORED & ~(rfbm)) | to_restore
}

// Compacted form XRSTOR
val xrstor_compacted : (LegacyArea, qword, qword, qword, bool) -> unit
function xrstor_compacted(base, rfbm, xstate_bv, xcomp_bv, w) = {
  // For a requested slot in the compacted image, Emerald Rapids
  // checks the segment limit even on initialization. Zen 4 checks
  // the slot only when loading its contents (Vol.1 §13.13).
  let requested = if vendor == Vendor_AMD then rfbm & xstate_bv else rfbm;
  check_xsave_segment(base, xcomp_bv, requested, true);
  if rfbm[0] == bitone then {
    if xstate_bv[0] == bitone then xrstor_x87(base, w, false)
    else xinit_x87()
  };

  if rfbm[1] == bitone then {
    if xstate_bv[1] == bitone then xrstor_sse(base)
    else xinit_sse()
  };

  // The extended region: each component of XCOMP_BV has its place
  // (xsave_compacted_place), and the callers have checked that XSTATE_BV
  // is within XCOMP_BV.
  var offset : qword = to_bits(64, 576);
  foreach (i from 2 to 18) {
    if xcomp_bv[i] == bitone then offset = xsave_compacted_place(offset, i);
    if rfbm[i] == bitone then {
      if xstate_bv[i] == bitone then xrstor_component_at(i, component_area(base, unsigned(offset)))
      else xinit_component(i)
    };
    if xcomp_bv[i] == bitone then offset = offset + xsave_comp_bytes(i)
  };
  XSTATE_RESTORED = (XSTATE_RESTORED & ~(rfbm)) | (xstate_bv & rfbm)
}

// XFD (§13.14): restoring a component the MSR disables is #NM when the
// image has it (XSTATE_BV[i] = 1); an image without it initializes the
// component instead.  Checked before any component is loaded.
val xrstor_check_xfd : (qword, qword) -> unit
function xrstor_check_xfd(rfbm, xstate_bv) =
  if rfbm[18] == bitone & xstate_bv[18] == bitone & xfd_enabled(18) then raise_xfd_nm(18)

// =========================================================================
// XRSTOR — Restore extended state (SDM Section 13.8)
//
// RFBM = XCR0 & EDX:EAX
// Reads XCOMP_BV[63] to decide standard vs compacted format.
// For each component i where RFBM[i]=1:
//   If XSTATE_BV[i]=1: restore from XSAVE area
//   If XSTATE_BV[i]=0: initialize to default
// =========================================================================

val exec_xrstor : (LegacyArea, qword, bool) -> unit
function exec_xrstor(base, mask, w) = {
  let rfbm : qword = mask & XCR0;

  let xstate_bv : qword = read_mem(legacy_at(base, 512));
  let xcomp_bv : qword = read_mem(legacy_at(base, 520));

  if xcomp_bv[63] == bitone then {
    // Compacted form (Section 13.8.2), #GP(0) "If bit 63 of the XCOMP_BV
    // field of the XSAVE header is 1 and CPUID.0DH.01H:EAX.XSAVEC[1] = 0"
    if ~(has_xsavec) then raise_GP0();
    if (xcomp_bv & 0x7FFFFFFFFFFFFFFF & ~(XCR0)) != zeros() then raise_GP0();
    if (xstate_bv & ~(xcomp_bv & 0x7FFFFFFFFFFFFFFF)) != zeros() then raise_GP0();
    foreach (i from 0 to 5) {
      if read_mem(64, legacy_at(base, 528 + 8 * i)) != zeros() then raise_GP0()
    };
    // The compacted form loads MXCSR with the SSE component.
    if rfbm[1] == bitone & xstate_bv[1] == bitone then check_image_mxcsr(base);
    xrstor_check_xfd(rfbm, xstate_bv);
    xrstor_compacted(base, rfbm, xstate_bv, xcomp_bv, w)
  } else {
    // Standard form (Section 13.8.1)
    if (xstate_bv & ~(XCR0)) != zeros() then raise_GP0();
    // SDM Vol.2D XRSTOR p.6-52 checks header bytes 23:8 in standard form.
    if (xcomp_bv | read_mem(64, legacy_at(base, 528))) != zeros() then raise_GP0();
    // The standard form loads MXCSR for RFBM[1] or RFBM[2] (xrstor_standard).
    if rfbm[1] == bitone | rfbm[2] == bitone then check_image_mxcsr(base);
    xrstor_check_xfd(rfbm, xstate_bv);
    xrstor_standard(base, rfbm, xstate_bv, w)
  }
}

// =========================================================================
// XRSTORS — Restore with supervisor state (SDM Section 13.12)
//
// Like compacted XRSTOR but RFBM = (XCR0 | IA32_XSS) & EDX:EAX
// Requires CPL = 0 and XCOMP_BV[63] = 1.
// =========================================================================

val exec_xrstors : (LegacyArea, qword, bool) -> unit
function exec_xrstors(base, mask, w) = {
  let rfbm : qword = mask & XCR0;

  let xstate_bv : qword = read_mem(legacy_at(base, 512));
  let xcomp_bv : qword = read_mem(legacy_at(base, 520));

  // XRSTORS requires compacted format
  if xcomp_bv[63] == bitzero then raise_GP0();
  if (xcomp_bv & 0x7FFFFFFFFFFFFFFF & ~(XCR0)) != zeros() then raise_GP0();
  if (xstate_bv & ~(xcomp_bv & 0x7FFFFFFFFFFFFFFF)) != zeros() then raise_GP0();
  foreach (i from 0 to 5) {
    if read_mem(64, legacy_at(base, 528 + 8 * i)) != zeros() then raise_GP0()
  };
  if rfbm[1] == bitone & xstate_bv[1] == bitone then check_image_mxcsr(base);
  xrstor_check_xfd(rfbm, xstate_bv);
  xrstor_compacted(base, rfbm, xstate_bv, xcomp_bv, w)
}
