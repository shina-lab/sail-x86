// x86-64 — 2-Byte Opcode Map: Baseline Operations
//
// CMOVcc, Jcc, SETcc, BT/BTS/BTR/BTC, SHLD/SHRD, IMUL, MOVZX/MOVSX,
// BSF/BSR, POPCNT, CMPXCHG, XADD, BSWAP, CPUID, RDTSC, and more.

// SDM Vol.3B §20.2.3 sets RTM on debug exceptions outside a
// transaction and preserves BLD unless a bus lock caused the trap.
// INT1 normally leaves DR6 unchanged. KVM on Emerald Rapids sets
// both bits for all three paths (single-step, GD, INT1) even after
// software clears them. INT n with n=1 does not take this path.
val dr6_after_db : bool -> qword
function dr6_after_db(icebp) = {
  let mask : qword = if kvm_guest then 0x0000000000010800
                     else if icebp then zeros() else 0x0000000000010000;
  DR6 | (dr6_writable_extra & mask)
}

// DR7.GD (SDM Vol.3B §20.2.4, §20.3.1.3): any MOV DR while GD is set raises
// #DB before the access, with DR6.BD set and GD cleared. A native
// general-detect fault saves RF=1. For an intercepted MOV DR, KVM
// injects #DB with the guest's already cleared RF on both vendors.
val general_detect_check : unit -> unit
function general_detect_check() = {
  if DR7[13] == bitone then {
    db_prev_dr6 = DR6;
    db_prev_dr7 = DR7;
    db_exit_qual = 0x0000000000002000;
    DR7[13] = bitzero;
    DR6 = (dr6_after_db(false) & 0xFFFFFFFFFFFFFFF0) | 0x0000000000002000;
    RF = bool_to_bit(~(kvm_guest));
    throw Fault(EXN_DB, 0x00000000)
  }
}

// APM Vol. 3 MOV CRn p. 426. With AltMovCr8, F0 extends the control
// register number in every mode. It does not lock a memory access.
val altmovcr8_enabled : unit -> bool
function altmovcr8_enabled() = vendor == Vendor_AMD & has_altmovcr8

// LOCK is valid only on the lockable instructions and only where the
// destination is in memory (SDM Vol.2A LOCK): with a register operand,
// or on a read-only operation such as CMP, it raises #UD.
val check_lock_rm : (Prefixes, RM, bool) -> unit
function check_lock_rm(pfx, dest, read_only) = {
  if pfx.has_lock then {
    match dest {
      RM_reg(_) => raise_UD(),
      RM_mem(_) => if read_only then raise_UD(),
    }
  }
}

// XADD — Exchange and Add
val exec_xadd : (GPRRef, GPRRef, operand_size) -> unit
function exec_xadd(dst, src, os) = {
  let a = v(os, dst);
  let b = v(os, src);
  update_flags_add(a + b, a, b);
  v(src) = a;
  v(dst) = a + b
}

// LAR, LSL, VERR and VERW check only the explicit word for #AC.
// Both CPUs check alignment before paging and selector validation
// (SDM Vol. 2C p. 5-163, APM Vol. 3 pp. 412, 421, 501–502).
val read_query_selector : RM -> word
function read_query_selector(src) = match src {
  RM_reg(reg) => read_gpr_ref(reg),
  RM_mem(m) => {
    let addr = seg_linear(m, 2);
    check_operand_ac(addr, 0x1);
    read_mem_data(16, addr)
  },
}

// SDM Vol.2A Tables 3-55 and 3-59, APM Vol.3 pp.411, 420.
// The mask bit for each system type determines whether the query
// accepts it. Code and data descriptors always have a valid type.
val desc_privilege_ok : (dword, word) -> bool
val query_descriptor_valid : (word, dword, bool) -> bool
function query_descriptor_valid(sel, hi, lar) = {
  let typ = hi[11..8];
  // Legacy LSL permits 1,2,3,9,B. LAR also permits 4,5,C.
  // In IA-32e mode only 2,9,B and (for LAR) C remain.
  let mask : word = if cur_mode == ProtectedMode then {
    if lar then 0x1A3E else 0x0A0E
  } else {
    if lar then 0x1A04 else 0x0A04
  };
  let valid = (hi[12] | mask[unsigned(typ)]) & bool_to_bit(desc_privilege_ok(hi, sel));

  // Long mode checks bits 12:8 of dword +12 on system descriptors.
  // In compatibility mode only the call gate needs this check. Zen 4
  // also reads the second half of an LDT or TSS without checking
  // its type. A data breakpoint at +8 distinguishes those two cases.
  let compat = bool_to_bit(cur_mode == CompatibilityMode);
  let check_hi = bool_to_bit(cur_mode == LongMode) | (compat & bool_to_bit(typ == 0xC));
  let pair = check_hi | (compat & bool_to_bit(vendor == Vendor_AMD));
  let fits = hi[12] | ~(pair) | bool_to_bit(descriptor_bytes_in_bounds(sel, 16));
  if (valid & fits & ~(hi[12]) & pair) == bitone then {
    let ext = read_descriptor_entry(descriptor_address(sel) + 8);
    check_hi == bitzero | ext[44..40] == 0b00000
  } else {
    (valid & fits) == bitone
  }
}

// Descriptor bases and addresses written to MSRs use the CPU's
// supported linear width. Both 57-bit hosts accept bases beyond
// 48 bits with CR4.LA57 clear (SDM Vol. 3A §4.5.3, APM Vol. 3 LGDT).
val canonical_cpu_address : qword -> bool
function canonical_cpu_address(base) =
  if has_la57 then base[63..56] == zeros() | base[63..56] == ones()
  else base[63..47] == zeros() | base[63..47] == ones()

// LLDT and LTR load an eight-byte GDT entry in compatibility and
// legacy modes (APM Vol. 3 pp. 417, 422). In 64-bit mode the upper
// half supplies the rest of the base and must have a zero type.
val load_system_descriptor : (word, bool) -> unit
function load_system_descriptor(sel, task) = {
  if sel[15..2] == zeros() then {
    if task then raise_GP0();
    LDTR = sel;
    LDTR_valid = false;
    return ()
  };
  let err = selector_error_code(sel);
  // For a truncated, non-present entry, Emerald Rapids checks the
  // entire TSS before P. Zen 4 checks P first, as does LLDT on both.
  let early_size : {8, 16} =
    if task & cur_mode == LongMode & vendor == Vendor_Intel then 16 else 8;
  if sel[2] == bitone | ~(descriptor_bytes_in_bounds(sel, early_size)) then raise_GP(err);
  let addr = descriptor_address(sel);
  let raw = read_descriptor_entry(addr);
  // On Intel, 64-bit LTR reads both halves before checking even
  // the low type and P bit. A missing upper page takes priority.
  let early_upper : qword =
    if early_size == 16 then read_descriptor_entry(addr + 8) else zeros();
  let desc = parse_seg_descriptor(raw[31..0], raw[63..32]);
  let valid_type : bool = if task then
    desc.seg_type == 0x9 | (cur_mode == ProtectedMode & desc.seg_type == 0x1)
  else desc.seg_type == 0x2;
  if desc.seg_s == bitone | ~(valid_type) then raise_GP(err);
  if desc.seg_present == bitzero then throw Fault(EXN_NP, err);
  let base : qword = if cur_mode == LongMode then {
    if ~(descriptor_bytes_in_bounds(sel, 16)) then raise_GP(err);
    let upper =
      if early_size == 16 then early_upper else read_descriptor_entry(addr + 8);
    let base = upper[31..0] @ desc.seg_base[31..0];
    if upper[44..40] != 0b00000 | ~(canonical_cpu_address(base)) then raise_GP(err);
    base
  } else desc.seg_base;
  if task then {
    // Complete the busy-bit write before committing the task register.
    write_descriptor_access(addr, 0x02);
    TR = sel;
    TR_base = base;
    TR_limit = desc.seg_limit;
    TR_type = desc.seg_type | 0x2
  } else {
    LDTR = sel;
    LDTR_base = base;
    LDTR_limit = desc.seg_limit;
    LDTR_valid = true
  }
}

// Privilege check for non-conforming segments: CPL ≤ DPL and RPL ≤ DPL.
// Conforming code segments (S=1, type[3]=1, type[2]=1) bypass this check.
function desc_privilege_ok(desc_hi, selector) = {
  let s_bit : bit = desc_hi[12];
  let is_conforming : bool = s_bit == 0b1 & desc_hi[11] == 0b1 & desc_hi[10] == 0b1;
  let dpl : range(0, 3) = unsigned(desc_hi[14..13]);
  let rpl : range(0, 3) = unsigned(selector[1..0]);
  is_conforming | (cur_cpl <= dpl & rpl <= dpl)
}

// APM Vol. 3 pp. 652–653. Fn8000_0001_EDX repeats bits 24:23,
// 17:12 and 9:0 from Fn0000_0001_EDX on AMD, including MSR and
// the current APIC global enable. Bit 11 has a different meaning.
val cpuid_basic_edx : unit -> dword
function cpuid_basic_edx() = {
  // FPU, VME, DE, PSE, TSC, MSR, PAE, MCE, CX8, APIC, SEP, MTRR,
  // PGE, MCA, CMOV, PAT, PSE36, CLFLUSH, MMX, FXSR, SSE, SSE2.
  // SDM Vol. 1 Table 21-2, APM Vol. 3 Fn0000_0001_EDX.
  var edx : dword = 0x078BF9FF;
  edx[9] = __rdmsr(0x0000001B)[11];
  edx
}

// CPUID — returns (EAX, EBX, ECX, EDX) for a given leaf/subleaf.
// Feature-dependent leaves are built from has_* registers and XCR0.
val cpuid : (dword, dword) -> (dword, dword, dword, dword)
function cpuid(leaf, subleaf) = {
  // SDM Vol. 1 §21.1.3: above either maximum, Intel returns the
  // highest basic leaf with the original ECX. Keep the 4xxxxxxxH
  // software range separate. Zen 4 returns zero above both maxima.
  let max_basic : dword = if has_amx_tile then 0x0000001E else 0x00000016;
  // IA32_MISC_ENABLE.LimitCPUIDMaxval exposes only the three
  // legacy basic leaves. CPUID.7.1:EBX[3] is clear in this profile.
  let limited = bool_to_bit(vendor == Vendor_Intel) & __rdmsr(0x000001A0)[22];
  let max_basic = blend(max_basic, 0x00000002, limited);
  let max_extended : dword = 0x80000008;
  let limit = blend(max_basic, max_extended, leaf[31]);
  let fallback = bool_to_bit(vendor == Vendor_Intel)
               & is_ne(leaf[31..28], 0x4) & is_gt_u(leaf, limit);
  let leaf_val : range(0, 4294967295) = unsigned(blend(leaf, max_basic, fallback));
  let sub_val : range(0, 4294967295) = unsigned(subleaf);

  match leaf_val {
    // Leaf 0: Vendor string + max basic leaf (1EH with AMX, whose leaves
    // 1DH and 1EH are valid only when MAX_LEAF reaches them).
    // We report "GenuineIntel" because system libraries (e.g. glibc)
    // select code paths based on the vendor string. Presenting as a
    // genuine Intel CPU ensures the same feature negotiation that would
    // happen on real hardware.
    0 => (max_basic, 0x756E6547, 0x6C65746E, 0x49656E69),

    // Leaf 1: Family/Model/Stepping, feature bits
    1 => {
      let eax : dword = 0x000506E3;  // Family 6, Model 5E, Stepping 3
      let ebx : dword = 0x00010800;  // CLFLUSH=8, max logical=1

      // AVX and AVX2 are CPU capabilities. All profiles with YMM
      // hardware support both. Only OSXSAVE tracks CR4.OSXSAVE
      // (APM Vol. 3 Appendix E, Fn0000_0001 and Fn0000_0007).
      var ecx : dword = 0x00000000;
      if has_sse3       then ecx = ecx | 0x00000001;  // bit 0 (SSE3)
      if has_pclmulqdq  then ecx = ecx | 0x00000002;  // bit 1
      if has_vmx        then ecx = ecx | 0x00000020;  // bit 5 (VMX)
      if has_ssse3      then ecx = ecx | 0x00000200;  // bit 9 (SSSE3)
      if has_fma        then ecx = ecx | 0x00001000;  // bit 12
      if has_cx16       then ecx = ecx | 0x00002000;  // bit 13 (CX16)
      if has_pcid       then ecx = ecx | 0x00020000;  // bit 17 (PCID)
      if has_sse4_1     then ecx = ecx | 0x00080000;  // bit 19 (SSE4.1)
      if has_sse4_2     then ecx = ecx | 0x00100000;  // bit 20 (SSE4.2)
      if has_movbe      then ecx = ecx | 0x00400000;  // bit 22
      if has_popcnt     then ecx = ecx | 0x00800000;  // bit 23
      if has_aesni      then ecx = ecx | 0x02000000;  // bit 25
      if has_xsave      then ecx = ecx | 0x04000000;  // bit 26 (XSAVE)
      if CR4[18] == 0b1 then ecx = ecx | 0x08000000;  // bit 27 (OSXSAVE)
      ecx[28] = XCR0_SUPPORTED[2];                  // AVX
      if has_f16c       then ecx = ecx | 0x20000000;  // bit 29
      if has_rdrand     then ecx = ecx | 0x40000000;  // bit 30

      (eax, ebx, ecx, cpuid_basic_edx())
    },

    // Leaf 2: Cache/TLB descriptors
    2 => (0x76036301, 0x00F0B5FF, 0x00000000, 0x00C30000),

    // Leaf 4: Deterministic cache parameters — no more caches
    4 => (0x00000000, 0x00000000, 0x00000000, 0x00000000),

    // Leaf 5: one 64-byte monitor line and the interrupt-break
    // extension. EDX reports one C0 and one C1 substate as on Zen 4.
    5 => if has_monitorx then (0x00000040, 0x00000040, 0x00000003, 0x00000011)
         else (0x00000000, 0x00000000, 0x00000000, 0x00000000),

    // Leaf 7: Structured extended feature flags
    7 => {
      if sub_val == 0 then {
        var ebx : dword = 0x00000000;
        ebx = ebx | 0x00000200;  // ERMS (bit 9)
        if has_bmi1       then ebx = ebx | 0x00000008;  // bit 3
        ebx[5] = XCR0_SUPPORTED[2];                    // AVX2
        if has_bmi2       then ebx = ebx | 0x00000100;  // bit 8
        if has_invpcid    then ebx = ebx | 0x00000400;  // bit 10
        // AVX-512 (SDM Vol.1 Tables 21-19 to 21-22): each extension its
        // own bit, from its own feature register (regs.sail).
        if has_avx512f    then ebx = ebx | 0x00010000;  // bit 16 (AVX512F)
        if has_avx512dq   then ebx = ebx | 0x00020000;  // bit 17 (AVX512DQ)
        if has_avx512_ifma then ebx = ebx | 0x00200000; // bit 21 (AVX512_IFMA)
        if has_avx512pf   then ebx = ebx | 0x04000000;  // bit 26 (AVX512PF)
        if has_avx512er   then ebx = ebx | 0x08000000;  // bit 27 (AVX512ER)
        if has_avx512cd   then ebx = ebx | 0x10000000;  // bit 28 (AVX512CD)
        if has_avx512bw   then ebx = ebx | 0x40000000;  // bit 30 (AVX512BW)
        if has_avx512vl   then ebx = ebx | 0x80000000;  // bit 31 (AVX512VL)
        if has_rdseed     then ebx = ebx | 0x00040000;  // bit 18
        if has_adx        then ebx = ebx | 0x00080000;  // bit 19
        if has_smap       then ebx = ebx | 0x00100000;  // bit 20 (SMAP)
        if has_clflushopt then ebx = ebx | 0x00800000;  // bit 23 (CLFLUSHOPT)
        if has_clwb       then ebx = ebx | 0x01000000;  // bit 24 (CLWB)
        if has_ptwrite    then ebx = ebx | 0x02000000;  // bit 25 (Intel PT: leaf 14H)
        if has_sha        then ebx = ebx | 0x20000000;  // bit 29
        ebx[0] = bool_to_bit(has_fsgsbase);
        // The x87 pointer rules (regs.sail): FDP_EXCPTN_ONLY (bit 6) and
        // FCS_FDS_DEPRECATION (bit 13), reserved in the APM.
        if has_fdp_excptn_only     then ebx = ebx | 0x00000040;
        if has_fcs_fds_deprecation then ebx = ebx | 0x00002000;
        var ecx : dword = 0x00000000;
        if has_avx512_vbmi then ecx = ecx | 0x00000002;   // bit 1 (AVX512_VBMI)
        if has_avx512_vbmi2 then ecx = ecx | 0x00000040;  // bit 6 (AVX512_VBMI2)
        if has_avx512_vnni then ecx = ecx | 0x00000800;   // bit 11 (AVX512_VNNI)
        if has_avx512_bitalg then ecx = ecx | 0x00001000; // bit 12 (AVX512_BITALG)
        if has_avx512_vpopcntdq then ecx = ecx | 0x00004000; // bit 14 (AVX512_VPOPCNTDQ)
        if has_waitpkg    then ecx = ecx | 0x00000020;  // bit 5 (WAITPKG)
        if has_gfni       then ecx = ecx | 0x00000100;  // bit 8 (GFNI)
        if has_vaes       then ecx = ecx | 0x00000200;  // bit 9 (VAES)
        if has_vpclmulqdq then ecx = ecx | 0x00000400;  // bit 10 (VPCLMULQDQ)
        if has_la57       then ecx = ecx | 0x00010000;  // bit 16 (LA57)
        if has_rdpid      then ecx = ecx | 0x00400000;  // bit 22 (RDPID)
        if has_cldemote   then ecx = ecx | 0x02000000;  // bit 25 (CLDEMOTE)
        if has_movdiri    then ecx = ecx | 0x08000000;  // bit 27
        if has_movdir64b  then ecx = ecx | 0x10000000;  // bit 28
        if has_enqcmd     then ecx = ecx | 0x20000000;  // bit 29 (ENQCMD)
        var edx : dword = 0x00000000;
        if has_avx512_vp2intersect then edx = edx | 0x00000100; // bit 8 (AVX512_VP2INTERSECT)
        if has_tsxldtrk   then edx = edx | 0x00010000; // bit 16 (TSXLDTRK)
        if has_serialize  then edx = edx | 0x00004000;  // bit 14 (SERIALIZE)
        if has_avx512_fp16 then edx = edx | 0x00800000; // bit 23 (AVX512_FP16)
        if has_amx_bf16   then edx = edx | 0x00400000;  // bit 22 (AMX-BF16)
        if has_amx_tile   then edx = edx | 0x01000000;  // bit 24 (AMX-TILE)
        if has_amx_int8   then edx = edx | 0x02000000;  // bit 25 (AMX-INT8)
        // EAX: maximum sub-leaf; sub-leaf 1 exists once something is in it
        let max_sub : dword = if has_avx_vnni | has_avx512_bf16 | has_cmpccxadd then 0x00000001 else 0x00000000;
        (max_sub, ebx, ecx, edx)
      } else if sub_val == 1 then {
        var eax : dword = 0x00000000;
        if has_avx_vnni   then eax = eax | 0x00000010;  // bit 4 (AVX-VNNI)
        if has_avx512_bf16 then eax = eax | 0x00000020; // bit 5 (AVX512_BF16)
        if has_cmpccxadd  then eax = eax | 0x00000080;  // bit 7 (CMPCCXADD)
        (eax, 0x00000000, 0x00000000, 0x00000000)
      } else {
        (0x00000000, 0x00000000, 0x00000000, 0x00000000)
      }
    },

    // Leaf 0xD: XSAVE state component info (SDM Tables 21-34 to 21-36)
    13 => match (has_xsave, sub_val) {
      // EAX/EDX = XCR0_SUPPORTED
      // EBX = standard size for currently enabled components (dynamic)
      // ECX = max standard size for all supported components
      (true, 0) => (XCR0_SUPPORTED[31..0],
                    xsave_area_size_standard(XCR0),
                    xsave_area_size_standard(XCR0_SUPPORTED),
                    XCR0_SUPPORTED[63..32]),
      // EAX: XSAVEOPT(0), XSAVEC(1), XGETBV w/ ECX=1(2), XSAVES/XRSTORS(3),
      //      XFD(4)
      // EBX = compacted size for XCR0 | IA32_XSS (dynamic), "If EAX[1]
      //       and EAX[3] are both enumerated as 0, EBX enumerates zero"
      // ECX = supported IA32_XSS bits [31:0] (none)
      // EDX = supported IA32_XSS bits [63:32] (none)
      (true, 1) => {
        var eax : dword = 0x00000000;
        if has_xsaveopt then eax = eax | 0x00000001;
        if has_xsavec   then eax = eax | 0x00000002;
        if has_xgetbv1  then eax = eax | 0x00000004;
        if has_xsaves   then eax = eax | 0x00000008;
        if has_xfd      then eax = eax | 0x00000010;
        let ebx : dword = if has_xsavec | has_xsaves then xsave_area_size_compacted(XCR0) else 0x00000000;
        (eax, ebx, 0x00000000, 0x00000000)
      },
      // A user state component i of XCR0_SUPPORTED: EAX its size, EBX its
      // standard-format offset, ECX[1] its 64-byte alignment in the
      // compacted format and ECX[2] whether IA32_XFD can disable it (the
      // model implements XFD for TILEDATA only).
      (true, i) => if 2 <= i & i <= 18 then {
                     if XCR0_SUPPORTED[i] == bitone then {
                       let ecx : dword = (if xsave_comp_align[i] then 0x00000002 else 0x00000000)
                                       | (if xfd_supported()[i] == bitone then 0x00000004 else 0x00000000);
                       (xsave_comp_size[i], xsave_comp_offset[i], ecx, 0x00000000)
                     } else (0x00000000, 0x00000000, 0x00000000, 0x00000000)
                   } else (0x00000000, 0x00000000, 0x00000000, 0x00000000),
      _ => (0x00000000, 0x00000000, 0x00000000, 0x00000000)
    },

    // Leaf 0x1D: AMX tile information (SDM Tables 21-67, 21-68).  Sub-leaf 0
    // gives the highest palette, 1; sub-leaf 1 describes palette 1: 8192
    // bytes of tiles, 1024 per tile, 64 per row, 8 tile names, 16 rows.
    29 => match (has_amx_tile, sub_val) {
      (true, 0) => (0x00000001, 0x00000000, 0x00000000, 0x00000000),
      (true, 1) => (0x04002000, 0x00080040, 0x00000010, 0x00000000),
      _ => (0x00000000, 0x00000000, 0x00000000, 0x00000000)
    },

    // Leaf 0x1E: TMUL information (SDM Table 21-69): tmul_maxk = 16 rows,
    // tmul_maxn = 64 column bytes.
    30 => if has_amx_tile & sub_val == 0 then (0x00000000, 0x00004010, 0x00000000, 0x00000000)
          else (0x00000000, 0x00000000, 0x00000000, 0x00000000),

    // Leaf 0x14: Intel PT (SDM Table 21-51), valid with CPUID.07H:EBX[25].
    // Sub-leaf 0: EAX the highest sub-leaf, EBX[4] PTWRITE; no trace
    // output scheme (ECX = 0).
    20 => if has_ptwrite & sub_val == 0 then (0x00000000, 0x00000010, 0x00000000, 0x00000000)
          else (0x00000000, 0x00000000, 0x00000000, 0x00000000),

    // Leaf 0x15: Time Stamp Counter / Core Crystal Clock
    // EAX = denominator, EBX = numerator, ECX = crystal frequency (Hz)
    // TSC freq = crystal_freq * numerator / denominator = 25MHz * 40 / 1 = 1GHz
    21 => (0x00000001, 0x00000028, 0x017D7840, 0x00000000),

    // Leaf 0x16: Processor Frequency Information (MHz)
    // EAX = base freq, EBX = max freq, ECX = bus freq
    22 => (0x000003E8, 0x000003E8, 0x00000064, 0x00000000),

    // Leaf 0x80000000: Max extended leaf
    2147483648 => (max_extended, 0x00000000, 0x00000000, 0x00000000),

    // Leaf 0x80000001: Extended feature bits
    2147483649 => {
      // ECX: LAHF(0), conditionally AltMovCr8(4), LZCNT(5),
      // SSE4A(6), MisAlignSse(7), PREFETCHW(8) and MONITORX(29)
      var ecx : dword = 0x00000001;  // LAHF
      ecx[4] = bool_to_bit(altmovcr8_enabled());
      if has_lzcnt     then ecx = ecx | 0x00000020;  // bit 5
      if has_sse4a     then ecx = ecx | 0x00000040;  // bit 6 (AMD APM Vol.3 Appendix E)
      if has_misalignsse then ecx = ecx | 0x00000080;  // bit 7 (APM Vol.3 Appendix E)
      if has_prefetchw then ecx = ecx | 0x00000100;  // bit 8
      ecx[29] = bool_to_bit(has_monitorx);
      // SDM Vol. 1 Table 21-90 enumerates SYSCALL only in 64-bit
      // code. AMD also supports SYSCALL in compatibility mode.
      // KVM supplies one CPUID entry across modes on both hosts.
      // SYSCALL still uses check_syscall_mode.
      let shared = cpuid_basic_edx() & 0x0183F3FF & sign_extend(bool_to_bit(vendor == Vendor_AMD));
      var edx : dword = shared | 0x20100000;  // NX(20), LM(29)
      edx[26] = bool_to_bit(has_page1gb);
      edx[27] = bool_to_bit(has_rdtscp);
      edx[11] = bool_to_bit(cur_mode == LongMode) | bool_to_bit(vendor == Vendor_AMD)
              | bool_to_bit(kvm_guest);
      (0x00000000, 0x00000000, ecx, edx)
    },

    // Leaves 0x80000002-0x80000004: Processor brand string "Sail x86-64 Emulator"
    2147483650 => (0x6C696153, 0x36387820, 0x2034362D, 0x6C756D45),
    2147483651 => (0x726F7461, 0x00000000, 0x00000000, 0x00000000),
    2147483652 => (0x00000000, 0x00000000, 0x00000000, 0x00000000),

    // Leaf 0x80000007: Advanced power management — invariant TSC (bit 8)
    2147483655 => (0x00000000, 0x00000000, 0x00000000, 0x00000100),

    // Leaf 0x80000008: Address sizes
    // EAX[7:0] = physical address bits (MAXPHYADDR), EAX[15:8] = virtual address bits
    // Virtual: 57 with LA57, 48 without
    // EBX[2] = RstrFpErrPtrs (has_rstr_fp_err_ptrs in regs.sail; reserved
    // in the SDM)
    2147483656 => {
      let virt_bits : dword = if has_la57 then 0x00003900 else 0x00003000;
      var ebx : dword = zeros();
      ebx[0] = bool_to_bit(has_clzero);
      ebx[2] = bool_to_bit(has_rstr_fp_err_ptrs);
      (virt_bits | to_bits_truncate(32, sizeof(MAXPHYADDR)), ebx, 0x00000000, 0x00000000)
    },

    // Unknown leaf: return zeros
    _ => (0x00000000, 0x00000000, 0x00000000, 0x00000000),
  }
}

// SHLD — Double Precision Shift Left
//
// Shifts dst left by count, filling vacated bits from src (high bits).
// Equivalent to: result = upper_half(dst:src << count)
// If count=0, no operation. If count > operand_size, undefined.
// CF = last bit shifted out. SF, ZF, PF set from result.
// OF defined for count=1 (sign change). AF undefined.
val exec_shld : forall 'os, 'os in {16, 32, 64}. (implicit('os), bits('os), bits('os), byte) -> bits('os)
function exec_shld(os, d, s, count_raw) = {
  let count : range(0, 63) = match os {
    64 => unsigned(count_raw) % 64,
    _  => unsigned(count_raw) % 32,
  };

  let count_bv : bits(6) = to_bits(6, count);
  let old_CF = CF;
  let old_OF = OF;
  let old_SF = SF;
  let old_ZF = ZF;
  let old_PF = PF;
  let old_AF = AF;

  // Clamp count to [0, os] for valid computation; garbage for count > os is blended away
  let clamped_bv : bits(7) = min_u(to_bits(7, count), to_bits(7, os));
  let clamped : range(0, 127) = unsigned(clamped_bv);
  let cf_count = clamped + unsigned(is_zero(count_bv));
  assert(cf_count >= 1 & cf_count <= os);
  let wide = d @ s;
  let shifted = wide << clamped;
  let r = shifted[(os * 2 - 1)..os];
  CF = wide[os * 2 - cf_count];
  update_SF_ZF_PF(r);
  OF = r[os - 1] ^ d[os - 1];
  AF = undefined;
  // OF defined only for count==1; undefined otherwise
  OF = blend(undefined, OF, is_eq(count_bv, 0b000001));

  // count==0: restore old flags
  let count_nz : bit = is_nonzero(count_bv);
  CF = blend(old_CF, CF, count_nz);
  OF = blend(old_OF, OF, count_nz);
  SF = blend(old_SF, SF, count_nz);
  ZF = blend(old_ZF, ZF, count_nz);
  PF = blend(old_PF, PF, count_nz);
  AF = blend(old_AF, AF, count_nz);
  let result : bits('os) = blend(d, r, count_nz);

  // count > os: SDM says result and flags undefined
  let count_gt_os : bit = is_gt_u(to_bits(7, count), to_bits(7, os));
  CF = blend(CF, undefined, count_gt_os);
  OF = blend(OF, undefined, count_gt_os);
  SF = blend(SF, undefined, count_gt_os);
  ZF = blend(ZF, undefined, count_gt_os);
  PF = blend(PF, undefined, count_gt_os);
  AF = blend(AF, undefined, count_gt_os);
  blend(result, undefined, count_gt_os)
}

// SHRD — Double Precision Shift Right
//
// Shifts dst right by count, filling vacated bits from src (low bits).
// Equivalent to: result = lower_half(src:dst >> count)
// If count=0, no operation. If count > operand_size, undefined.
// CF = last bit shifted out. SF, ZF, PF set from result.
// OF defined for count=1 (sign change). AF undefined.
val exec_shrd : forall 'os, 'os in {16, 32, 64}. (implicit('os), bits('os), bits('os), byte) -> bits('os)
function exec_shrd(os, d, s, count_raw) = {
  let count : range(0, 63) = match os {
    64 => unsigned(count_raw) % 64,
    _  => unsigned(count_raw) % 32,
  };

  let count_bv : bits(6) = to_bits(6, count);
  let old_CF = CF;
  let old_OF = OF;
  let old_SF = SF;
  let old_ZF = ZF;
  let old_PF = PF;
  let old_AF = AF;

  // Clamp count to [0, os] for valid computation
  let clamped_bv : bits(7) = min_u(to_bits(7, count), to_bits(7, os));
  let clamped : range(0, 127) = unsigned(clamped_bv);
  let cf_count = clamped + unsigned(is_zero(count_bv));
  assert(cf_count >= 1 & cf_count <= 64);
  let wide = s @ d;
  let shifted = wide >> clamped;
  let r = shifted[(os - 1)..0];
  let d_ext : bits(64) = zero_extend(d);
  CF = d_ext[cf_count - 1];
  update_SF_ZF_PF(r);
  OF = r[os - 1] ^ d[os - 1];
  AF = undefined;
  // OF defined only for count==1; undefined otherwise
  OF = blend(undefined, OF, is_eq(count_bv, 0b000001));

  // count==0: restore old flags
  let count_nz : bit = is_nonzero(count_bv);
  CF = blend(old_CF, CF, count_nz);
  OF = blend(old_OF, OF, count_nz);
  SF = blend(old_SF, SF, count_nz);
  ZF = blend(old_ZF, ZF, count_nz);
  PF = blend(old_PF, PF, count_nz);
  AF = blend(old_AF, AF, count_nz);
  let result : bits('os) = blend(d, r, count_nz);

  // count > os: SDM says result and flags undefined
  let count_gt_os : bit = is_gt_u(to_bits(7, count), to_bits(7, os));
  CF = blend(CF, undefined, count_gt_os);
  OF = blend(OF, undefined, count_gt_os);
  SF = blend(SF, undefined, count_gt_os);
  ZF = blend(ZF, undefined, count_gt_os);
  PF = blend(PF, undefined, count_gt_os);
  AF = blend(AF, undefined, count_gt_os);
  blend(result, undefined, count_gt_os)
}

// Adjust BT/BTS/BTR/BTC operands for memory bit string addressing.
// For register rm: bit index is masked to operand size (e.g., mod 64 for 64).
// For memory rm: the full signed bit offset indexes into an arbitrarily long
// bit string, so the effective address is displaced by (offset / op_bits) words.
// Returns (possibly-adjusted RM, bit number within the accessed word).
val bt_adjust : forall 'os, 'os in {16, 32, 64}.
  (implicit('os), Prefixes, RM, bits('os)) -> (RM, range(0, 'os - 1))
function bt_adjust(os, pfx, rm, bit_idx) = {
  match rm {
    RM_reg(_) => {
      let bit_num : range(0, 'os - 1) = unsigned(bit_idx) % os;
      (rm, bit_num)
    },
    RM_mem(m) => {
      // Apply RIP-relative fixup first, before adding the bit string
      // displacement. Otherwise fixup_addr would discard our adjustment.
      let base_addr : qword = fixup_addr(m.addr);
      rip_rel_pending = false;

      // For memory operands, the full signed bit offset indexes into a bit
      // string starting at the effective address. Compute the word displacement
      // (Euclidean: bit_num is always in [0, op_bits)).
      let off = signed(bit_idx);
      let r = rem_round_zero(off, os);
      let q = quot_round_zero(off, os);
      // Branchless Euclidean adjustment: sign = 0 when r >= 0, -1 when r < 0
      let r_bv : bits(7) = get_slice_int(7, r, 0);
      let sign : int = negate(unsigned(r_bv[6]));
      let byte_disp : int = (q + sign) * (os / 8);
      let bit_num_int : int = r - sign * os;
      // The bit-string displacement is part of the effective address.
      // Wrap the sum at the address size before adding a segment base
      // or checking its limit, including after an EIP-relative fixup.
      let sum : qword = base_addr + get_slice_int(64, byte_disp, 0);
      let new_addr : qword = match get_address_size(pfx) {
        16 => zero_extend(sum[15..0]),
        32 => zero_extend(sum[31..0]),
        64 => sum,
      };
      let bit_num : range(0, 63) = unsigned(get_slice_int(6, bit_num_int, 0));
      assert(bit_num < os);
      (RM_mem(struct { seg = m.seg, addr = new_addr }), bit_num)
    },
  }
}

// SDM Vol. 3C pp. 28-12–13. This VMX profile cannot set the
// secondary WAITPKG enable bit. In non-root operation #UD takes
// priority over the control, privilege and monitor address checks.
val check_waitpkg : unit -> unit
function check_waitpkg() =
  if ~(has_waitpkg) | in_vmx_non_root then raise_UD()

// TPAUSE r32, <edx>, <eax> (66 0F AE /6, mod = 11) and UMWAIT r32, <edx>,
// <eax> (F2 0F AE /6, mod = 11) — SDM Vol.2B; CPUID.07H.00H:ECX.WAITPKG[5].
// The processor rests in the C0.1 or C0.2 state that bit 0 of the register
// selects until the TSC reaches EDX:EAX or, first, the limit the OS set in
// IA32_UMWAIT_CONTROL[31:2] (TSC quanta; 0 for no limit), and sets CF when
// the OS limit ended the wait; UMWAIT also wakes on a store to the UMONITOR
// range and does not rest at all when no monitor is armed.  The model does
// not idle: a wait ends at once.  "Other implementation-dependent events
// may also cause the processor to exit" (SDM Vol.2B UMWAIT p.4-743; TPAUSE
// lists NMI, SMI and the like, p.4-729) before the OS limit, so when the
// instruction would rest and the OS limit is the earlier deadline, CF is
// undefined; otherwise it is 0.  AF, PF, SF, ZF and OF are cleared.
val exec_tpause_umwait : (GPRRef, bool) -> unit
function exec_tpause_umwait(r, is_umwait) = {
  check_waitpkg();
  let ctl : dword = v(32, r);
  if ctl[31..1] != zeros() then raise_GP0();
  if CR4[2] == 0b1 & cur_cpl != 0 then raise_GP0();
  let limit : qword = zero_extend(IA32_UMWAIT_CONTROL[31..2] @ 0b00);
  let tsc : qword = __rdtsc() + vmx_tsc_offset();
  let instr_deadline : qword = v(32, RDX) @ v(32, RAX);
  let rests : bool = ~(is_umwait) | umonitor_armed;
  let using_os_deadline : bool = limit != zeros() & (tsc + limit) <_u instr_deadline;
  CF = blend(bitzero, undefined, bool_to_bit(rests & using_os_deadline));
  OF = 0b0;
  SF = 0b0;
  ZF = 0b0;
  AF = 0b0;
  PF = 0b0;
  if is_umwait then umonitor_armed = false
}

// UMONITOR r16/r32/r64 (F3 0F AE /6, mod = 11): arm the monitor on the
// linear address of the effective address in the register, whose width is
// the address size; DS unless overridden.  The SDM gives the instruction
// "the permission checking and faults associated with a byte load"
// (#GP(0) or #SS(0) for a non-canonical address, #PF), so the model reads
// a byte there; the monitored range itself is not tracked.
val exec_umonitor : (GPRRef, Prefixes) -> unit
function exec_umonitor(r, pfx) = {
  check_waitpkg();
  // On the Intel KVM host UMONITOR completes even for an unmapped
  // or noncanonical address. Keep the SDM byte access in the native
  // profile and check WAITPKG availability in both environments.
  if ~(kvm_guest & vendor == Vendor_Intel) then {
    let ea : qword = match get_address_size(pfx) {
      16 => zero_extend(v(16, r)),
      32 => zero_extend(v(32, r)),
      64 => v(64, r),
    };
    let _ : byte = read_mem(struct { seg = resolve_seg(pfx, DS), addr = ea });
    ()
  };
  umonitor_armed = true
}

// The destination of MOVDIR64B, ENQCMD and ENQCMDS (66/F2/F3 0F 38 F8),
// translated for their 64-byte store.  The register operand, at the
// address size, is an offset into ES, which no prefix overrides (SDM
// Vol.2B MOVDIR64B, Vol.2A ENQCMD).  Segmentation checks the 64 bytes as
// any access (#GP(0) for a non-canonical address in 64-bit mode, beyond
// the ES limit outside it), the destination must be 64-byte aligned
// (#GP(0)), and the translation is a write's (#PF with W = 1), after a
// data breakpoint on writes has seen the access. Check alignment
// after adding ES.base for all three opcodes. In virtual-8086 mode
// on Emerald Rapids, MOVDIR64B to 3001h:0200h faults, while a store
// to 3001h:0230h succeeds (SDM Vol.2B pp.4-50–51). The destination
// is not the ModR/M operand: a RIP-relative source's fixup in seg_linear
// must not move it.
val es_dest64_paddr : (Prefixes, GPRRef) -> qword
function es_dest64_paddr(pfx, reg) = {
  rip_rel_pending = false;
  let asz = get_address_size(pfx);
  let offset : qword = zero_extend(v(asz, reg));
  let dst : MemRef = struct { seg = ES, addr = offset };
  let lin : qword = seg_linear_write(dst, 64);
  if lin[5..0] != 0b000000 then raise_GP0();
  note_data_access(lin, 64, true);
  translate_addr(lin, PT_Write)
}

// MOVDIR64B r16/r32/r64, m512 (66 0F 38 F8 /r), mod != 11 — SDM Vol.2B;
// CPUID.07H.00H:ECX.MOVDIR64B[28].  It reads 64 bytes from the source, an
// ordinary load that need not be aligned, and writes them to the
// destination with one 64-byte direct store: "MOVDIR64B first reads
// 64-bytes from the source memory address.  It then performs a 64-byte
// direct-store operation to the destination address" (SDM Vol.2B 4-50),
// so a fault on the source comes before one of the store (a non-canonical
// or unmapped destination).  The exception lists give no order between a
// source fault and a misaligned destination, nor between that and the
// destination's translation; the model checks the alignment with the
// store, after the source is read and before the translation.
val exec_movdir64b : Prefixes -> unit
function exec_movdir64b(pfx) = {
  // Like ENQCMD and MOVDIRI, Zen 4 fetches the entire addressing
  // form before #UD for the missing feature, without reading data.
  let (reg, src) = fetch_modrm(pfx);
  if ~(has_movdir64b) then raise_UD();
  let data : zmmword = rm_mem(src);
  phys_write_acc(acc_data(), es_dest64_paddr(pfx, reg), data)
}

// ENQCMD r, m512 (F2 0F 38 F8 /r) and ENQCMDS r, m512 (F3 0F 38 F8 /r),
// mod != 11 — SDM Vol.2A; CPUID.07H.00H:ECX.ENQCMD[29].  Each reads 64
// bytes of command data from the source (an ordinary load, no alignment)
// and sends a command built from them with an enqueue store to the
// destination, whose offset in ES (no override) is the register operand
// at the address size and whose linear address must be 64-byte aligned.
// ENQCMD requires a valid IA32_PASID and bits 31:0 of the source to be
// zero, in whose place the command gets the PASID and a privilege bit of
// 0 (user); ENQCMDS, CPL 0 only, requires bits 30:20 to be zero and sends
// the source as it is.  The enqueue store returns a status in ZF: 0 when a
// device's enqueue register accepted the command, 1 (retry) otherwise,
// and "if the destination address was not an enqueue register (including
// the case of a memory address) ... the store is dropped and is written
// neither to MMIO nor to memory".  The model has no device with an
// enqueue register, so a store that address translation lets through is
// dropped with ZF = 1; the other arithmetic flags are cleared.
//
// The order of the checks: ENQCMD reads the source only once IA32_PASID
// is valid ("IF IA32_PASID[31] = 0 THEN #GP; ELSE COMMAND := (SRC & ...",
// SDM Vol.2A 3-290, Operation), and in VMX non-root operation both
// instructions translate the PASID "only after checking for conditions
// that may result in general-protection exception (the check of
// IA32_PASID.Valid for ENQCMD; the privilege-level check for ENQCMDS),
// after loading the instruction's source operand from memory, and thus
// after any faults ... that the loading may cause", and "before the
// actual enqueue store and thus before any faults ... that it may cause"
// (SDM Vol.3C §28.3): the source's faults come before the store's.  The
// rest the exception lists leave open, and the model chooses: ENQCMDS's
// CPL check before the source is read, the whole source read before its
// bits are checked, and the destination's alignment (with the store, as
// for MOVDIR64B) after the bits and before the translation, which is a
// write's (#PF with W = 1) and hits a data breakpoint on writes although
// the store is dropped.  (The mod = 11 forms are URDMSR and UWRMSR with
// USER_MSR, CPUID.07H.01H:EDX[15], which the model does not implement:
// #UD.)
val enqcmd_payload : (bool, zmmword, qword) -> zmmword
function enqcmd_payload(supervisor, data, pasid) =
  if supervisor then data
  else data[511..32] @ 0b000000000000 @ pasid[19..0]

val exec_enqcmd : (Prefixes, bool) -> unit
function exec_enqcmd(pfx, supervisor) = {
  // Fetch faults and the 15-byte limit precede the feature check.
  let (reg, src) = fetch_modrm(pfx);
  if ~(has_enqcmd) then raise_UD();
  let m : MemRef = match src { RM_mem(m) => m, RM_reg(_) => raise_UD() };
  if supervisor then {
    if cur_cpl != 0 then raise_GP0()
  } else {
    if IA32_PASID[31] == bitzero then raise_GP0()
  };
  let data : zmmword = read_mem(m);
  if supervisor then {
    if data[30..20] != zeros() then raise_GP0()
  } else {
    if data[31..0] != zeros() then raise_GP0()
  };
  // COMMAND := (SRC & ~FFFFFFFFH) | (IA32_PASID & FFFFFH) for ENQCMD,
  // DEST := SRC for ENQCMDS: the data a device's enqueue register would get.
  let _command = enqcmd_payload(supervisor, data, IA32_PASID);
  let _ = es_dest64_paddr(pfx, reg);
  CF = 0b0;
  PF = 0b0;
  AF = 0b0;
  ZF = 0b1;
  SF = 0b0;
  OF = 0b0
}

// CLFLUSH, CLFLUSHOPT and CLWB m8 change no architectural state, but each
// "is subject to all permission checking and faults associated with a byte
// load" and "like a load, ... sets the A bit but not the D bit" (SDM
// Vol.2A CLFLUSH, CLFLUSHOPT, CLWB): the segment and canonical checks of a
// byte at m, and the translation of a read.
val cache_line_access : MemRef -> unit
function cache_line_access(m) = {
  let _ = translate_addr(seg_linear_at(m, 0, 1, Seg_Address), PT_Read);
  ()
}

// =========================================================================
// Fast system calls: SYSCALL, SYSRET, SYSENTER and SYSEXIT
//
// SDM Vol. 2B pp. 4-699–711 and APM Vol. 3 pp. 487–498. Intel restricts
// SYSCALL and SYSRET to 64-bit mode. AMD restricts SYSENTER and
// SYSEXIT to legacy mode. The guest profile also accounts for KVM
// emulation of SYSEXIT on AMD.
// =========================================================================

// The flat segments the fast system calls load into the CS and SS
// descriptor caches in place of the descriptors their selectors name: base
// 0, a 4-GByte limit, execute/read or read/write data, accessed, S = 1,
// P = 1, G = 1, and CS.L and CS.D for 64-bit or 32-bit code.
val fast_call_code : (range(0, 3), bool) -> SegDescCache
function fast_call_code(dpl, long) = struct {
  seg_base    = 0x0000000000000000,
  seg_limit   = 0xFFFFFFFF,
  seg_type    = 0xB,
  seg_s       = 0b1,
  seg_dpl     = dpl,
  seg_present = 0b1,
  seg_db      = if long then 0b0 else 0b1,
  seg_l       = if long then 0b1 else 0b0,
  seg_g       = 0b1,
}

val fast_call_stack : range(0, 3) -> SegDescCache
function fast_call_stack(dpl) = struct {
  seg_base    = 0x0000000000000000,
  seg_limit   = 0xFFFFFFFF,
  seg_type    = 0x3,
  seg_s       = 0b1,
  seg_dpl     = dpl,
  seg_present = 0b1,
  seg_db      = 0b1,
  seg_l       = 0b0,
  seg_g       = 0b1,
}

// SYSCALL and SYSRET share the EFER.SCE and execution mode checks.
// Native CPUID.80000001H:EDX[11] follows the Intel mode check.
val check_syscall_mode : unit -> unit
function check_syscall_mode() =
  if EFER[0] != bitone | (vendor == Vendor_Intel & cur_mode != LongMode) then raise_UD()

// APM Vol. 3 pp. 489–490. Both long mode entries switch to 64-bit
// code. Compatibility mode takes CSTAR. Legacy mode uses STAR.EIP,
// saves only ECX and clears VM and IF. The SS selector is computed
// from STAR before the CS selector's RPL bits are cleared.
val exec_syscall : unit -> unit
function exec_syscall() = {
  let star : qword = IA32_STAR;
  let flags = read_rflags();
  if EFER[10] == 0b1 then {
    // A CPU-canonical MSR may still exceed the current paging
    // width (SDM Vol. 3A §4.5.2). Check before changing state.
    let target : qword = if cur_mode == LongMode then IA32_LSTAR else IA32_CSTAR;
    check_canonical_range(CS, target, 1);
    v(RCX) = decode_pos;
    // Fetch clears RF before the save on both processors.
    v(R11) = flags;
    let fmask : qword = IA32_FMASK;
    write_rflags(flags & ~(fmask));
    VIF = VIF & ~(fmask[19]);
    VIP = VIP & ~(fmask[20]);
    SegCache[CS] = fast_call_code(0, true);
    cur_mode = LongMode;
    next_rip = Some(target)
  } else {
    v(32, RCX) = decode_pos[31..0];
    IF_flag = bitzero;
    SegCache[CS] = fast_call_code(0, false);
    if cur_mode == Virtual8086Mode then cur_mode = ProtectedMode;
    next_rip = Some(zero_extend(star[31..0]))
  };
  write_segreg(CS, star[47..32] & 0xFFFC);
  write_segreg(SS, star[47..32] + 0x0008);
  SegCache[SS] = fast_call_stack(0);
  cur_cpl = 0
}

// SYSRET in compatibility mode at CPL 3 gives #UD on Intel and
// #GP(0) on AMD. The mode check precedes the privilege check.
val exec_sysret : Prefixes -> unit
function exec_sysret(pfx) = {
  check_syscall_mode();
  if cur_mode == RealMode | cur_mode == Virtual8086Mode | cur_cpl != 0 then raise_GP0();
  let star : qword = IA32_STAR;
  let sysret_cs : word = star[63..48];
  if cur_mode == LongMode then {
    // SDM Vol. 2B p. 4-710 checks RCX at CPL 0 for SYSRETQ. AMD
    // commits the return first and faults on the CPL 3 instruction
    // fetch (APM Vol. 3 p. 497). ECX alone supplies a 32-bit target.
    // AMD keeps one bit above the linear-address width of RCX and
    // sign-extends it: Zen 2 runs a target with only bit 56 set, and
    // saves FFFF0000_00010008h for 00010000_00010008h at the #GP.
    let rcx : qword = if pfx.rex_w then v(RCX) else zero_extend(v(32, RCX));
    let new_rip : qword = if vendor == Vendor_Intel then rcx
                          else if has_la57 then sign_extend(rcx[57..0])
                          else sign_extend(rcx[48..0]);
    if vendor == Vendor_Intel then check_canonical_range(CS, new_rip, 1);
    // "RFLAGS := (R11 & 3C7FD7H) | 2" (SDM), "RFLAGS.q = R11 // RF=0,VM=0"
    // (APM): R11 but for RF, VM and the reserved bits, VIF and VIP included.
    let r11 : qword = v(R11);
    write_rflags((r11 & 0x00000000003C7FD7) | 0x0000000000000002);
    VIF = r11[19];
    VIP = r11[20];
    // "CS.Selector := CS.Selector OR 3; (* RPL forced to 3 *)" (SDM),
    // "CS.sel = (MSR_STAR.SYSRET_CS + 16) OR 3" or "MSR_STAR.SYSRET_CS OR
    // 3" (APM), with fixed 64-bit or 32-bit code at DPL 3.
    write_segreg(CS, (if pfx.rex_w then sysret_cs + 0x0010 else sysret_cs) | 0x0003);
    SegCache[CS] = fast_call_code(3, pfx.rex_w);
    // APM Vol. 3 pp. 495–497 retains the hidden SS state and
    // STAR[49:48]. Intel sets RPL 3 and loads a flat stack segment.
    let force_rpl : word = if vendor == Vendor_Intel then 0x0003 else 0x0000;
    write_segreg(SS, (sysret_cs + 0x0008) | force_rpl);
    if vendor == Vendor_Intel then SegCache[SS] = fast_call_stack(3);
    cur_cpl = 3;
    set_mode(if pfx.rex_w then LongMode else CompatibilityMode);
    next_rip = Some(new_rip)
  } else {
    // AMD legacy and compatibility returns set IF and preserve
    // the other flags. They do not use R11 (APM Vol. 3 p. 497).
    write_segreg(CS, sysret_cs | 0x0003);
    SegCache[CS] = fast_call_code(3, false);
    write_segreg(SS, sysret_cs + 0x0008);
    IF_flag = bitone;
    cur_cpl = 3;
    next_rip = Some(zero_extend(v(32, RCX)))
  }
}

// SYSENTER (SDM Vol. 2B pp. 4-702–705, APM Vol. 3 pp. 491–492).
// A long-mode entry always targets 64-bit code on Intel and is
// invalid on AMD. Both processors clear the RPL bits on entry.
val exec_sysenter : unit -> unit
function exec_sysenter() = {
  let ia32e : bool = EFER[10] == bitone;
  if vendor == Vendor_AMD & ia32e then raise_UD();
  let sysenter_cs : qword = IA32_SYSENTER_CS;
  if CR0[0] == 0b0 | sysenter_cs[15..2] == zeros() then raise_GP0();
  // Only the target RIP must be paging canonical on entry.
  let sysenter_eip : qword = IA32_SYSENTER_EIP;
  if ia32e then check_canonical_range(CS, sysenter_eip, 1);
  let cs_sel : word = sysenter_cs[15..0] & 0xFFFC;
  write_segreg(CS, cs_sel);
  SegCache[CS] = fast_call_code(0, ia32e);
  write_segreg(SS, cs_sel + 0x0008);
  SegCache[SS] = fast_call_stack(0);
  cur_cpl = 0;
  // Leaving virtual-8086 mode clears VM.
  cur_mode = if ia32e then LongMode else ProtectedMode;
  IF_flag = 0b0;
  let sysenter_esp : qword = IA32_SYSENTER_ESP;
  v(RSP) = if ia32e then sysenter_esp else zero_extend(sysenter_esp[31..0]);
  next_rip = Some(if ia32e then sysenter_eip else zero_extend(sysenter_eip[31..0]))
}

// SYSEXIT (SDM Vol. 2B pp. 4-706–708, APM Vol. 3 pp. 493–494).
// The AMD instruction is invalid in long mode. KVM intercepts the
// #UD and emulates SYSEXIT, testing the full SYSENTER_CS value for
// zero with REX.W. Native Intel tests bits 15:2 for both forms.
val exec_sysexit : Prefixes -> unit
function exec_sysexit(pfx) = {
  let amd_long = vendor == Vendor_AMD & EFER[10] == bitone;
  if amd_long & ~(kvm_guest) then raise_UD();
  let sysenter_cs : qword = IA32_SYSENTER_CS;
  let null_cs = if amd_long & pfx.rex_w then sysenter_cs == zeros()
                else sysenter_cs[15..2] == zeros();
  if null_cs | CR0[0] == 0b0 | cur_cpl != 0 then raise_GP0();
  if pfx.rex_w & ~(is_canonical_linear(v(64, RCX)) & is_canonical_linear(v(64, RDX))) then raise_GP0();
  let base : word = sysenter_cs[15..0] + (if pfx.rex_w then 0x0020 else 0x0010);
  let cs_sel : word = base | 0x0003;
  write_segreg(CS, cs_sel);
  SegCache[CS] = fast_call_code(3, pfx.rex_w);
  write_segreg(SS, cs_sel + 0x0008);
  SegCache[SS] = fast_call_stack(3);
  cur_cpl = 3;
  if pfx.rex_w then {
    cur_mode = LongMode;
    v(RSP) = v(64, RCX);
    next_rip = Some(v(64, RDX))
  } else {
    set_mode(if EFER[10] == 0b1 then CompatibilityMode else ProtectedMode);
    v(32, RSP) = v(32, RCX);
    next_rip = Some(zero_extend(v(32, RDX)))
  }
}

// IA32_MTRRCAP = 508h advertises eight variable ranges, the fixed
// ranges and write combining. SDM Vol. 3A §14.11, APM Vol. 2 §7.7.
val variable_mtrr : dword -> bool
function variable_mtrr(idx) = idx >=_u 0x00000200 & idx <=_u 0x0000020F

val fixed_mtrr : dword -> bool
function fixed_mtrr(idx) =
  idx == 0x00000250 | idx == 0x00000258 | idx == 0x00000259 |
  (idx >=_u 0x00000268 & idx <=_u 0x0000026F)

val is_mtrr : dword -> bool
function is_mtrr(idx) = variable_mtrr(idx) | fixed_mtrr(idx) | idx == 0x000002FF

// SDM Vol. 3A Fig. 14-7, Table 14-10 and APM Vol. 2 Tables 7-6,
// 7-9. Check all eight type bytes in parallel. Codes 2 and 3 have
// bit 1 set and bit 2 clear. Code 7 (UC-) is legal only in the PAT.
// For a variable base or the default type only byte zero is a type.
val invalid_memory_type_write : (dword, qword) -> bool
function invalid_memory_type_write(idx, raw) = {
  let bad_pat = (raw & 0xF8F8F8F8F8F8F8F8) |
                (raw & ~(raw >> 1) & 0x0202020202020202);
  let bad_mtrr = bad_pat | (raw & (raw >> 1) & (raw >> 2) & 0x0101010101010101);
  let bad_type = bad_mtrr[7..0] != 0x00;
  let address : qword = zero_extend(ones(sizeof(MAXPHYADDR))) & 0xFFFFFFFFFFFFF000;
  let bad_base = (raw & ~(address | 0x00000000000000FF)) != zeros() | bad_type;
  let bad_mask = (raw & ~(address | 0x0000000000000800)) != zeros();
  (idx == 0x00000277 & bad_pat != zeros()) |
  (fixed_mtrr(idx) & bad_mtrr != zeros()) |
  (idx == 0x000002FF & ((raw & 0xFFFFFFFFFFFFF300) != zeros() | bad_type)) |
  (variable_mtrr(idx) & ((idx[0] == bitzero & bad_base) | (idx[0] == bitone & bad_mask)))
}

// RDMSR/WRMSR check the address after VMX interception (SDM Vol. 3C
// §28.1.1). The bitmap's coverage is independent of which addresses
// the platform implements. SDM Vol. 2B p. 4-545, Vol. 2D p. 6-9:
// an unimplemented address raises #GP(0), even inside the low range.
val msr_unavailable : (dword, bool) -> bool
function msr_unavailable(idx, writing) = {
  // No MCG_CTL or machine-check banks are advertised in IA32_MCG_CAP.
  // Vol.3D §§A.3.4, A.11. Tertiary controls and VM functions
  // have capability MSRs only when their enabling bits exist.
  let vmx_msr = (idx >=_u 0x00000480 & idx <=_u 0x00000490) |
                (idx == 0x00000491 & VMX_SECONDARY_ALLOWED1[13] == bitone) |
                (idx == 0x00000492 & VMX_PRIMARY_ALLOWED1[17] == bitone);
  let read_only = idx == 0x000000FE | idx == 0x00000179 |
                  (has_vmx & vmx_msr);
  let platform = idx == 0x00000010 | idx == 0x00000017 | idx == 0x0000001B |
                 idx == 0x00000034 | idx == 0x00000048 | idx == 0x0000008B |
                 idx == 0x000000CE | idx == 0x00000140 | idx == 0x0000017A |
                 idx == 0x000001A0 | idx == 0x000001D9 | idx == 0x00000277 |
                 (vendor == Vendor_Intel & (idx == 0x00000122 | idx == 0x00000600));
  let features = (has_vmx & idx == 0x0000003A) |
                 (has_waitpkg & idx == 0x000000E1) |
                 (has_xfd & (idx == 0x000001C4 | idx == 0x000001C5)) |
                 (has_enqcmd & idx == 0x00000D93) |
                 (has_xsaves & idx == 0x00000DA0) |
                 ((has_rdtscp | has_rdpid) & idx == 0xC0000103);
  let sysenter_msrs = idx >=_u 0x00000174 & idx <=_u 0x00000176;
  let syscall_msrs = idx >=_u 0xC0000080 & idx <=_u 0xC0000084;
  let base_msrs = idx >=_u 0xC0000100 & idx <=_u 0xC0000102;
  ~(is_mtrr(idx) | (read_only & ~(writing)) | platform | features |
    sysenter_msrs | syscall_msrs | base_msrs)
}

// SDM Vol. 3A §5.1.1, APM Vol. 2 pp. 57–58 and Table 14-5.
// Modifying LME with paging enabled faults. Intel ignores the input
// LMA and AMD requires its old value. KVM ignores it on both hosts.
// AMD marks bits 7:1 read-as-zero. KVM rejects them on both hosts.
val invalid_efer_write : qword -> bool
function invalid_efer_write(raw) = {
  let native_amd = vendor == Vendor_AMD & ~(kvm_guest);
  let raz : qword = 0x00000000000000FE & sign_extend(bool_to_bit(native_amd));
  let extra : qword = efer_guest_controls & sign_extend(bool_to_bit(kvm_guest));
  let allowed : qword = 0x0000000000000D01 | raz | extra;
  (raw & ~(allowed)) != zeros() |
  (CR0[31] == bitone & raw[8] != EFER[8]) |
  (native_amd & raw[10] != EFER[10])
}

// MOV CR and MOV DR use 32-bit operands outside 64-bit mode, even
// with a 16-bit default or a 66h prefix (SDM Vol.2B). The high half
// of a GPR is unspecified there and must not reach the CR/DR checks.
val read_system_gpr : gpr_idx -> qword
function read_system_gpr(idx) =
  if cur_mode == LongMode then v(idx) else zero_extend(v(32, idx))

val write_system_gpr : (gpr_idx, qword) -> unit
function write_system_gpr(idx, value) =
  if cur_mode == LongMode then v(idx) = value
  // APM Vol. 3 MOV CRn and MOV DRn expressly clear the high dword.
  else if vendor == Vendor_AMD then v(idx) = zero_extend(64, value[31..0])
  else v(32, idx) = value[31..0]

// MOV CR and MOV DR ignore ModRM.mod. Decode the register number
// before checking CPL: a reserved number raises #UD even at CPL 3.
val decode_mov_cr : Prefixes -> (range(0, 15), gpr_idx)
function decode_mov_cr(pfx) = {
  let modrm = fetch(1);
  // AltMovCr8 uses F0 instead of REX.R. Zen 4 rejects both together.
  if pfx.has_lock & pfx.rex_r == bitone then raise_UD();
  let high = pfx.rex_r | bool_to_bit(pfx.has_lock);
  let cr = unsigned(high @ modrm[5..3]);
  if cr == 1 | (cr >= 5 & cr != 8) then raise_UD();
  if cur_cpl != 0 then raise_GP0();
  (cr, unsigned(pfx.rex_b @ modrm[2..0]))
}

// SDM Vol. 2B pp. 4-32–34. Validate reserved bits with one test for
// all control registers. CR3 bit 63 is an input hint only with PCIDE.
val cr_reserved_mask : range(0, 15) -> qword
function cr_reserved_mask(cr) = match cr {
  0 => 0xFFFFFFFF00000000,
  3 => ~(CR4[17] @ zero_extend(63, ones(sizeof(MAXPHYADDR)))),
  4 => ~(cr4_supported_mask()),
  8 => 0xFFFFFFFFFFFFFFF0,
  _ => zeros(),
}

val decode_mov_dr : Prefixes -> (range(0, 7), gpr_idx)
function decode_mov_dr(pfx) = {
  let modrm = fetch(1);
  let dr = unsigned(modrm[5..3]);
  if pfx.rex_r == bitone then raise_UD();
  if (dr == 4 | dr == 5) & CR4[3] == bitone then raise_UD();
  if cur_cpl != 0 then raise_GP0();
  general_detect_check();
  vmx_exit_if_dr_access();
  (dr, unsigned(pfx.rex_b @ modrm[2..0]))
}

// BSF and BSR preserve the destination for a zero source (APM Vol.3
// pp.123-124, SDM Vol.2A pp.3-107 and 3-109). Footnote 1 allows older
// Intel processors to clear bits 63:32 for a 32-bit operand. Choose
// between those two results with a single unspecified bit. The C++
// backend chooses zero, preserving all 64 bits as on both test CPUs.
val finish_bit_scan : forall 'os, 'os in {16, 32, 64}.
  (implicit('os), GPRRef, bits('os), bit) -> unit
function finish_bit_scan(os, reg, result, zf) = {
  let old = GPR[reg.gpr_idx];
  let kept = if os == 32 & vendor == Vendor_Intel then {
    blend(old, zero_extend(old[31..0]), undefined)
  } else {
    old
  };
  v(reg) = result;
  GPR[reg.gpr_idx] = blend(GPR[reg.gpr_idx], kept, zf);
  ZF = zf;
  // The APM leaves the other arithmetic flags undefined. The SDM
  // specifies source parity for PF and clears the rest, with an
  // exception for older CPUs (footnote 2). See SDM-28.
  CF = undefined;
  OF = undefined;
  SF = undefined;
  AF = undefined;
  PF = undefined
}

val dispatch_2byte_gpr : (range(0, 255), Prefixes) -> unit
function dispatch_2byte_gpr(op, pfx) = {
  match op {
    // 0F 00: Group 6 (SLDT, STR, LLDT, LTR, VERR, VERW).
    // Both CPUs fetch the address bytes before rejecting LOCK, the
    // mode or the selector instruction. Only the operand access waits.
    0 => {
      let (reg_field, rm) = fetch_modrm_raw(pfx);
      if pfx.has_lock | cur_mode == RealMode | cur_mode == Virtual8086Mode then raise_UD();
      match reg_field {
        // 0F 00 /0 and /1: SLDT and STR. Only memory is always
        // 16 bits (SDM Vol. 2B pp. 4-657, 4-680, APM Vol. 3
        // pp. 477, 484). UMIP precedes a destination fault.
        r if r <= 1 => {
          if CR4[11] == bitone & cur_cpl != 0 then raise_GP0();
          let sel = if r == 0 then LDTR else TR;
          match rm {
            RM_reg(reg) => {
              let os = opsize(pfx);
              v(reg) = zero_extend(os, sel)
            },
            RM_mem(m) => v(m) = sel,
          }
        },

        // 0F 00 /2, /3: LLDT, LTR. The selector is always a word.
        r if r == 2 | r == 3 => {
          if cur_cpl != 0 then raise_GP0();
          load_system_descriptor(v(rm), reg_field == 3)
        },

        // 0F 00 /4 and /5: VERR and VERW check type and privilege.
        // Presence only matters when loading the segment (APM Vol. 3
        // pp. 500, 502, SDM Vol. 2C VERR/VERW).
        r if r == 4 | r == 5 => {
          let sel = read_query_selector(rm);
          ZF = bitzero;
          if sel[15..2] != zeros() & descriptor_in_bounds(sel) then {
            let hi = read_descriptor_entry(descriptor_address(sel))[63..32];
            let data = ~(hi[11]);
            let allowed = if reg_field == 4 then data | hi[9] else data & hi[9];
            ZF = hi[12] & allowed & bool_to_bit(desc_privilege_ok(hi, sel))
          }
        },
        _ => raise_UD(),
      }
    },

    // 0F 01: Group 7 (privileged/system instructions)
    1 => {
      let modrm = fetch(1);
      let modrm_val : range(0, 255) = unsigned(modrm);
      let reg_field : range(0, 7) = unsigned(modrm[5..3]);

      match modrm_val {
        // 0F 01 D1: XSETBV — Write XCR (ECX selects register, EDX:EAX = value)
        // SDM: #GP(0) if CPL > 0; #GP(0) if ECX != 0 (only XCR0 exists);
        // #GP(0) if attempting to set unsupported bits or violating constraints.
        // Unconditional VM exit in non-root (SDM §26.1.2), after the #UD of
        // the XSAVE feature set ("invalid-opcode exceptions" "have priority
        // over VM exits", Vol.3C §28.1.1 p.28-1).
        209 => {
          if get_mandatory_prefix(pfx) != MP_NONE then raise_UD();
          check_xsave_enabled(true);
          vmx_exit_xsetbv();
          if cur_cpl != 0 then raise_GP0();
          let ecx_val : dword = v(RCX);
          if ecx_val != 0x00000000 then raise_GP0();
          let new_xcr0 : qword = v(32, RDX) @ v(32, RAX);
          // Any bit set that is not in XCR0_SUPPORTED → #GP
          if (new_xcr0 & ~(XCR0_SUPPORTED)) != zeros() then raise_GP0();
          // Bit 0 (x87) must always be 1
          if new_xcr0[0] == 0b0 then raise_GP0();
          // Can't set AVX (bit 2) without SSE (bit 1)
          if new_xcr0[2..1] == 0b10 then raise_GP0();
          // Bits 7:5 (AVX-512) must be all-or-nothing, and require bits 2:1
          let avx512_bits : bits(3) = new_xcr0[7..5];
          if avx512_bits != 0b000 & avx512_bits != 0b111 then raise_GP0();
          if avx512_bits == 0b111 & (new_xcr0[2] == 0b0 | new_xcr0[1] == 0b0) then raise_GP0();
          // Bits 18:17 (AMX) must be both-or-neither
          if new_xcr0[17] != new_xcr0[18] then raise_GP0();
          XCR0 = new_xcr0
        },

        // 0F 01 D0: XGETBV — Read XCR0.  ECX = 1 (CPUID.(0DH,1):EAX[2])
        // returns "the logical-AND of XCR0 and the current value of the
        // XINUSE state-component bitmap" (SDM XGETBV; APM Vol.4 XGETBV
        // p.1763).  The SDM's "always sets EAX[1] to 1 if XCR0[1] = 1 and
        // MXCSR does not have its RESET value of 1F80H" (Vol.1 §13.6
        // p.13-18) also matches Zen 4. Any other
        // ECX is #GP(0), which "includes ECX = 1 if
        // CPUID.0DH.01H:EAX.XGETBV1[2] = 0".
        208 => {
          if get_mandatory_prefix(pfx) != MP_NONE then raise_UD();
          check_xsave_enabled(true);
          let ecx_val : dword = v(RCX);
          if ecx_val == 0x00000000 | (ecx_val == 0x00000001 & has_xgetbv1) then {
            var xcr : qword = XCR0;
            if ecx_val == 0x00000001 then {
              xcr = XCR0 & xinuse();
              xcr[1] = xcr[1] | (XCR0[1] & is_ne(MXCSR, 0x00001F80))
            };
            v(RAX) = xcr[31..0];
            v(RDX) = xcr[63..32]
          } else {
            raise_GP0()
          }
        },

        // NP 0F 01 CA/CB: CLAC/STAC (SDM Vol.2A p.3-139 and Vol.2B
        // p.4-671, APM Vol.3 pp.381 and 480). Intel rejects 66, F2
        // and F3 here. F2/F3 on CA select ERETS/ERETU, both #UD
        // without FRED. Zen 4 ignores all three prefixes on CA/CB.
        op if op == 202 | op == 203 => {
          if vendor == Vendor_Intel & get_mandatory_prefix(pfx) != MP_NONE then raise_UD();
          if ~(has_smap) | cur_mode == Virtual8086Mode | cur_cpl != 0 then raise_UD();
          AC_flag = modrm[0]
        },

        // XEND and XTEST outside a transaction. On Emerald Rapids,
        // CPUID.RTM is clear but XBEGIN always aborts.
        213 => {
          if ~(rtm_force_abort) | get_mandatory_prefix(pfx) != MP_NONE then raise_UD();
          raise_GP0()
        },
        214 => {
          if ~(rtm_force_abort) | get_mandatory_prefix(pfx) != MP_NONE then raise_UD();
          ZF = bitone;
          CF = bitzero;
          OF = bitzero;
          SF = bitzero;
          PF = bitzero;
          AF = bitzero
        },

        // SERIALIZE has no further effect in a sequential interpreter.
        // F2 selects XSUSLDTRK or XRESLDTRK. Outside a transaction
        // both are NOPs (SDM Vol. 2D pp. 6-48, 6-72).
        op if op == 232 | op == 233 => {
          if get_mandatory_prefix(pfx) == MP_F2 then {
            if ~(has_tsxldtrk) then raise_UD()
          } else if op != 232 | ~(has_serialize) | get_mandatory_prefix(pfx) != MP_NONE then raise_UD()
        },

        // No profile enumerates PKU. CR4.PKE stays clear, so RDPKRU
        // and WRPKRU fault before checking ECX or EDX. The F3 forms
        // are CLUI and STUI, also unavailable (no UINTR).
        238 => raise_UD(),
        239 => raise_UD(),

        // MONITORX (APM Vol. 3 pp. 238–239). F3 selects MCOMMIT,
        // unavailable in this model. ECX must be zero even when KVM
        // omits the byte access on Zen 4, as with Intel UMONITOR.
        250 => {
          if ~(has_monitorx) | get_mandatory_prefix(pfx) != MP_NONE then raise_UD();
          if v(32, RCX) != 0x00000000 then raise_GP0();
          if ~(kvm_guest & vendor == Vendor_AMD) then {
            let ea : qword = zero_extend(v(get_address_size(pfx), RAX));
            let _ : byte = read_mem(struct { seg = resolve_seg(pfx, DS), addr = ea });
            ()
          }
        },

        // MWAITX (APM Vol. 3 pp. 268–269). The interrupt-break bit
        // and the optional EBX timer are supported. A wait may end
        // immediately and leaves no architectural indication of why.
        251 => {
          if ~(has_monitorx) | get_mandatory_prefix(pfx) != MP_NONE then raise_UD();
          if v(32, RCX)[31..2] != zeros() then raise_GP0()
        },

        // CLZERO (APM Vol. 3 p. 156). Round the linear address down,
        // then check the whole line as a store through the segment.
        252 => {
          if ~(has_clzero) then raise_UD();
          let seg = resolve_seg(pfx, DS);
          let ea : qword = zero_extend(v(get_address_size(pfx), RAX));
          let lin = get_seg_base(seg) + ea;
          let offset = ea - zero_extend(64, lin[5..0]);
          write_mem(512, struct { seg = seg, addr = offset }, zeros())
        },

        // 0F 01 F9: RDTSCP — Read TSC and IA32_TSC_AUX
        // SDM: #GP(0) if CR4.TSD (bit 2) = 1 and CPL > 0
        249 => {
          if ~(has_rdtscp & vmx_rdtscp_enabled()) then raise_UD();
          if CR4[2] == 0b1 & cur_cpl != 0 then raise_GP0();
          vmx_exit_if_rdtscp();
          let tsc = __rdtsc() + vmx_tsc_offset();
          // Clear all high halves, including in compatibility mode
          // (SDM Vol. 2B p. 4-561).
          v(RAX) = zero_extend(64, tsc[31..0]);
          v(RDX) = zero_extend(64, tsc[63..32]);
          v(RCX) = zero_extend(64, IA32_TSC_AUX[31..0])
        },

        // SDM Vol.3C Ch.33. VM functions are unavailable (MSR 48BH).
        193 => exec_vmcall(),
        194 => exec_vmlaunch(),
        195 => exec_vmresume(),

        // 0F 01 C4: VMXOFF (SDM Vol.3C §31.2.2)
        196 => exec_vmxoff(),

        // NP 0F 01 D4: VMFUNC (SDM Vol.3C §31.3)
        212 => {
          if get_mandatory_prefix(pfx) != MP_NONE then raise_UD();
          exec_vmfunc()
        },

        // 0F 01 F8: SWAPGS, in 64-bit mode at CPL 0: "IF CS.L ≠ 1 (* Not
        // in 64-Bit Mode *) ... THEN #UD; FI; IF CPL ≠ 0 THEN #GP(0)" (SDM
        // Vol.2B SWAPGS 4-697); "Executing SWAPGS in any other mode
        // generates an undefined opcode exception" (APM Vol.3 SWAPGS p.485).
        248 => {
          if cur_mode != LongMode then raise_UD();
          if cur_cpl != 0 then raise_GP0();
          let tmp = SegCache[GS].seg_base;
          SegCache[GS].seg_base = KERNEL_GS_BASE;
          KERNEL_GS_BASE = tmp
        },

        _ => {
          // Group 7: dispatch by reg_field, then check memory vs register
          let dest = modrm_rm(modrm, pfx);
          match reg_field {
            // SGDT/SIDT and LGDT/LIDT have two fields. The effective
            // address of the base wraps at the address size. Resolve
            // IP-relative addressing once, before adding two bytes.
            r if r <= 3 => match dest {
              RM_reg(_) => raise_UD(),
              RM_mem(m) => {
                // SDM Vol. 2B pp. 4-630, 4-656. UMIP makes both
                // stores privileged before even the limit is written.
                if cur_cpl != 0 & (r >= 2 | CR4[11] == bitone) then raise_GP0();
                let first = {m with addr = fixup_addr(m.addr)};
                rip_rel_pending = false;
                let second = next_mem_field(first, get_address_size(pfx), 2);
                if r < 2 then {
                  // A fault on the second store leaves the limit in
                  // memory on Zen 4 and Emerald Rapids.
                  let limit = if r == 0 then GDTR_limit else IDTR_limit;
                  let base = if r == 0 then GDTR_base else IDTR_base;
                  write_mem(16, first, limit);
                  if cur_mode == LongMode then write_mem(64, second, base)
                  else write_mem(32, second, base[31..0])
                } else {
                  // SDM Vol. 2A pp. 3-553–555. Long mode forces a
                  // qword base. A legacy o16 load reads all six bytes
                  // but retains only the low 24 bits of the base.
                  let limit : word = read_mem(first);
                  let base : qword = if cur_mode == LongMode then {
                    let b : qword = read_mem(second);
                    if ~(canonical_cpu_address(b)) then raise_GP0();
                    b
                  } else {
                    let b : dword = read_mem(second);
                    if opsize(pfx) == 16 then zero_extend(b[23..0]) else zero_extend(b)
                  };
                  if r == 2 then {
                    GDTR_limit = limit;
                    GDTR_base = base
                  } else {
                    IDTR_limit = limit;
                    IDTR_base = base
                  }
                }
              },
            },

            // 0F 01 /4: SMSW. Outside 64-bit mode the SDM leaves
            // bits 31:16 of an r32 result undefined (Vol. 2B p. 4-659).
            // APM Vol. 3 p. 479 defines all 32 bits on AMD.
            4 => {
              if CR4[11] == bitone & cur_cpl != 0 then raise_GP0();
              // A VMX guest sees host-owned bits through the read
              // shadow, with the same width rules (SDM Vol. 3C §28.3).
              let visible : qword = match vmx_cr_read_shadow(0) {
                Some(shadow_val) => shadow_val,
                None() => CR0,
              };
              match dest {
                RM_reg(r) => {
                  let os = opsize(pfx);
                  if os == 32 & cur_mode != LongMode & vendor == Vendor_Intel then
                    v(r) = (undefined : word) @ visible[15..0]
                  else v(r) = visible[(os - 1) .. 0]
                },
                RM_mem(m) => v(m) = visible[15..0],
              }
            },

            // 0F 01 /6: LMSW r/m16 — Load Machine Status Word (requires CPL=0)
            6 => {
              if cur_cpl != 0 then raise_GP0();
              let msw : word = v(dest);
              // SDM Vol. 3C §§28.1.1, 28.1.3 and 28.3. Operand faults
              // precede a VM exit. PE participates only if being set.
              let owned : bits(4) = if in_vmx_non_root then vmcs.cr0_guest_host_mask[3..0]
                                    else zeros();
              let requested : bits(4) = 0b111 @ msw[0];
              let changed = msw[3..0] ^ vmcs.cr0_read_shadow[3..0];
              if (changed & owned & requested) != 0x0 then {
                // Table 30-3 records all 16 source bits, even for m16.
                var qual : qword = 0x0000000000000030;
                qual[31..16] = msw;
                match dest {
                  RM_reg(_) => (),
                  RM_mem(m) => {
                    qual[6] = bitone;
                    vmcs.guest_linear_address = seg_linear(m, 2)
                  }
                };
                vmcs.exit_instr_length = (decode_pos - insn_start)[31..0];
                throw VMExit(VMEXIT_CR_ACCESS, qual)
              };
              // Host-owned bits are unchanged. PE cannot be cleared.
              let keep = owned | ~(requested);
              var new_cr0 = CR0;
              new_cr0[3..0] = (CR0[3..0] & keep) | (msw[3..0] & ~(keep));
              CR0 = new_cr0;
              // SDM Vol.2A LMSW: setting PE enters protected mode. Retain
              // segment caches until reloaded (Vol.3A 12.9.1, step 9).
              if cur_mode == RealMode & new_cr0[0] == 0b1 then
                cur_mode = ProtectedMode
            },

            // 0F 01 /7: INVLPG m — Invalidate TLB Entry (memory only, requires CPL=0)
            7 => {
              match dest {
                RM_mem(m) => {
                  if cur_cpl != 0 then raise_GP0();
                  // INVLPG computes an address without a segment or
                  // page access. Even an unusable segment may supply
                  // a VM-exit qualification (SDM Vol.3C pp.30-5–6).
                  // A non-paging-canonical address is a NOP, not a
                  // #GP or #SS (Vol.2A p.3-485, Vol.3A §4.5.4).
                  let raw = get_seg_base(m.seg) + fixup_addr(m.addr);
                  let linear = if cur_mode == LongMode then raw else zero_extend(64, raw[31..0]);
                  vmx_exit_if_invlpg(linear);
                  if is_canonical_linear(linear) then {
                    // The TLB entries for the page, global ones included,
                    // and all paging-structure-cache entries of the current
                    // PCID (SDM Vol.3A §4.10.4.1).
                    let pcid = ptc_cur_pcid();
                    ptc_invalidate({ ptc_sel_linear() with
                                     sel_pcid = Some(pcid), sel_addr = Some(linear),
                                     sel_leaf = Some(true) });
                    ptc_invalidate({ ptc_sel_linear() with
                                     sel_pcid = Some(pcid), sel_globals = false,
                                     sel_leaf = Some(false) });
                    __tlb_flush()
                  }
                },
                RM_reg(_) => raise_UD(),
              }
            },
            _ => raise_UD(),
          }
        },
      }
    },

    // LAR and LSL validate the same selector and preserve the
    // destination on failure. Only the low word of the source is read.
    op if op == 2 | op == 3 => {
      let os = opsize(pfx);
      let (reg, src) = fetch_modrm(pfx);
      if pfx.has_lock | cur_mode == RealMode | cur_mode == Virtual8086Mode then raise_UD();
      let sel = read_query_selector(src);
      ZF = bitzero;
      if (sel & 0xFFFC) != zeros() & descriptor_in_bounds(sel) then {
        let desc = read_descriptor_entry(descriptor_address(sel));
        let hi = desc[63..32];
        if query_descriptor_valid(sel, hi, op == 2) then {
          let result : dword = if op == 2 then {
            // SDM Vol. 2A p. 3-533 leaves LAR[19:16] undefined.
            // APM Vol. 3 p. 411 includes them in the 00FF_FF00h mask.
            let limit_hi : bits(4) = if vendor == Vendor_AMD then hi[19..16] else undefined;
            0x00 @ hi[23..20] @ limit_hi @ hi[15..8] @ 0x00
          } else {
            (parse_seg_descriptor(desc[31..0], hi)).seg_limit
          };
          let ext : qword = zero_extend(result);
          v(reg) = ext[os - 1 .. 0];
          ZF = bitone
        }
      }
    },

    // 0F 05: SYSCALL
    5 => {
      check_syscall_mode();
      if system_mode then exec_syscall()
      else __syscall(RIP, read_rflags())
    },

    // 0F 06: CLTS — Clear TS flag in CR0 (requires CPL=0)
    6 => {
      if cur_cpl != 0 then raise_GP0();
      // With host-owned TS, CLTS either exits or leaves CR0
      // unchanged (SDM Vol. 3C §28.3 and Table 30-3).
      let owned = bool_to_bit(in_vmx_non_root) & vmcs.cr0_guest_host_mask[3];
      if (owned & vmcs.cr0_read_shadow[3]) == bitone then {
        vmcs.exit_instr_length = (decode_pos - insn_start)[31..0];
        throw VMExit(VMEXIT_CR_ACCESS, 0x0000000000000020)
      };
      CR0[3] = CR0[3] & owned
    },

    // 0F 07: SYSRET (exec_sysret)
    7 => { exec_sysret(pfx); umonitor_armed = false },

    // 0F 09: WBINVD — Write Back and Invalidate Cache (NOP, requires CPL=0)
    // 0F 08: INVD — Invalidate Internal Caches (requires CPL=0)
    // SDM: Flush(InternalCaches); SignalFlush(ExternalCaches); Continue
    // Destructive: dirty cache lines discarded (not written back).
    8 => {
      if cur_cpl != 0 then raise_GP0();
      vmx_exit_invd()
    },

    // 0F 09: WBINVD — Write Back and Invalidate Cache (requires CPL=0)
    9 => {
      if cur_cpl != 0 then raise_GP0();
      vmx_exit_if_wbinvd()
    },

    // 0F 0B: UD2
    11 => raise_UD(),

    // 0F 1F: Multi-byte NOP r/m (prefetch hint)
    31 => {
      let modrm = fetch(1);
      let _ = modrm_rm(modrm, pfx)  // consume ModR/M + SIB + disp
    },

    // 0F 20: MOV reg, CRn — Read control register (requires CPL=0)
    // REX.R extends reg field to access CR8
    32 => {
      let (cr_idx, rm_idx) = decode_mov_cr(pfx);
      // CR3-store and CR8-store exiting intercept a read before the
      // destination changes (SDM Vol. 3C §28.1.3 and Table 30-3).
      let store_exit = (cr_idx == 3 & vmcs.primary_proc_controls[16] == bitone) |
                       (cr_idx == 8 & vmcs.primary_proc_controls[20] == bitone);
      if in_vmx_non_root & store_exit then {
        let qual : qword = zero_extend(to_bits(4, rm_idx) @ 0x1 @ to_bits(4, cr_idx));
        vmcs.exit_instr_length = (decode_pos - insn_start)[31..0];
        throw VMExit(VMEXIT_CR_ACCESS, qual)
      };
      let cr_val : qword = match vmx_cr_read_shadow(cr_idx) {
        Some(shadow_val) => shadow_val,
        None() => match cr_idx {
          0 => CR0,
          2 => CR2,
          3 => CR3,
          4 => CR4,
          8 => zero_extend(__read_cr8()),
          _ => raise_UD(),
        },
      };
      write_system_gpr(rm_idx, cr_val);
      finish_system_register_move()
    },

    // 0F 22: MOV CRn, reg — Write control register (requires CPL=0)
    // REX.R extends reg field to access CR8
    34 => {
      let (cr_idx, rm_idx) = decode_mov_cr(pfx);
      // CR8-load exiting (SDM Vol. 3C §28.1.3 and Table 30-3).
      if in_vmx_non_root & cr_idx == 8 & vmcs.primary_proc_controls[19] == bitone then {
        let qual : qword = zero_extend(to_bits(4, rm_idx) @ 0x08);
        vmcs.exit_instr_length = (decode_pos - insn_start)[31..0];
        throw VMExit(VMEXIT_CR_ACCESS, qual)
      };
      let cr_val = vmx_prepare_cr_write(cr_idx, rm_idx, read_system_gpr(rm_idx));
      if (cr_val & cr_reserved_mask(cr_idx)) != zeros() then raise_GP0();
      match cr_idx {
        0 => {
          // SDM Vol.2B MOV to CR: setting a reserved bit in CR0[63:32] is
          // #GP(0), setting one in CR0[31:0] is ignored.  Reserved: all but
          // PE MP EM TS ET NE (5:0), WP (16), AM (18), NW CD PG (31:29).
          // ET is read-only and always set (APM Vol. 2 p. 44).
          let cr_val : qword = (cr_val & 0x00000000E005003F) | 0x0000000000000010;
          // Before enabling paging with LME, check PAE and CS.L
          // (APM Vol. 2 Table 14-5). Intel also rejects a 16-bit TSS
          // (SDM Vol. 2B p. 4-33). A write with PG already set may
          // keep CS.L set, as in a normal 64-bit write to CR0.
          let pg = cr_val[31];
          let entering = EFER[8] & pg & ~(CR0[31]);
          let tss16 = bool_to_bit(vendor == Vendor_Intel) & ~(TR_type[3]);
          let bad_entry = entering & (~(CR4[5]) | SegCache[CS].seg_l | tss16);
          let pg_required = bool_to_bit(cur_mode == LongMode) | CR4[17];
          let bad_pg = (pg & ~(cr_val[0])) | (pg_required & ~(pg));
          let bad_cache = cr_val[29] & ~(cr_val[30]);
          if (bad_pg | bad_entry | bad_cache) == bitone then raise_GP0();
          vmx_cr_fixed_check(0, cr_val);
          // SDM Vol.3A §5.4.1. A change to PG, CD or NW reloads the
          // PDPTEs only if the resulting mode uses legacy PAE.
          if vendor == Vendor_Intel & pg == bitone & CR4[5] == bitone &
             EFER[8] == bitzero & CR0[31..29] != cr_val[31..29] then
            load_pae_pdptes(CR3);
          // Clearing PG invalidates all cached entries (SDM Vol.3A §4.10.4.1).
          if CR0[31] == bitone & pg == bitzero then ptc_invalidate(ptc_sel_linear());
          CR0 = cr_val;
          __tlb_flush();
          // EFER.LMA = EFER.LME & CR0.PG (SDM Vol.3 §4.1.1)
          let lme = EFER[8];
          EFER[10] = lme & pg;  // Update LMA
          if lme == 0b1 & pg == 0b1 then {
            // IA-32e mode: 64-bit if CS.L=1, compatibility if CS.L=0
            if SegCache[CS].seg_l == 0b1 then
              cur_mode = LongMode
            else
              cur_mode = CompatibilityMode
          } else if cr_val[0] == 0b1 then {
            cur_mode = ProtectedMode
          } else {
            cur_mode = RealMode
          }
        },
        2 => CR2 = cr_val,
        3 => {
          // The emulator cache has no PCID tags. Flush it even when
          // bit 63 permits retention (APM Vol. 2 §5.5.1).
          // Reload even if the new CR3 equals the old one.
          if vendor == Vendor_Intel & CR0[31] == bitone & CR4[5] == bitone &
             EFER[10] == bitzero then load_pae_pdptes(cr_val);
          CR3 = 0b0 @ cr_val[62..0];
          // With CR4.PCIDE, bit 63 = 1 keeps the cached entries of the new
          // PCID; otherwise the non-global entries of the PCID are
          // invalidated (SDM Vol.3A §4.10.4.1).
          if CR4[17] == bitone then {
            if cr_val[63] == bitzero then ptc_invalidate_pcid(cr_val[11..0])
          } else ptc_invalidate_pcid(zeros());
          __tlb_flush()
        },
        4 => {
          // Keep PAE in IA-32e mode. LA57 cannot change while paging.
          // Enabling PCIDE requires IA-32e mode and an aligned CR3.
          let bad_pae = EFER[10] & ~(cr_val[5]);
          let bad_la57 = CR0[31] & (cr_val[12] ^ CR4[12]);
          let bad_pcid = cr_val[17] & ~(CR4[17]) & (~(EFER[10]) | is_nonzero(CR3[11..0]));
          if (bad_pae | bad_la57 | bad_pcid) == bitone then raise_GP0();
          vmx_cr_fixed_check(4, cr_val);
          // PSE, PAE, PGE and SMEP participate in PDPTE reloads.
          if vendor == Vendor_Intel & CR0[31] == bitone & cr_val[5] == bitone &
             EFER[10] == bitzero &
             ((CR4 ^ cr_val) & 0x00000000001000B0) != zeros() then
            load_pae_pdptes(CR3);
          // Changing PGE, or clearing PCIDE, invalidates all cached entries;
          // changing PAE, or setting SMEP, those of the current PCID (SDM
          // Vol.3A §4.10.4.1).
          if cr_val[7] != CR4[7] | (CR4[17] == bitone & cr_val[17] == bitzero) then
            ptc_invalidate(ptc_sel_linear())
          else if cr_val[5] != CR4[5] | (CR4[20] == bitzero & cr_val[20] == bitone) then
            ptc_invalidate_pcid(ptc_cur_pcid());
          CR4 = cr_val;
          __tlb_flush()
        },
        8 => {
          // With the TPR shadow, MOV to CR8 writes VTPR (SDM Vol.3C §30.3).
          if vmx_tpr_shadow() then write_vtpr(cr_val[3..0])
          else {
            CR8 = cr_val[3..0];
            __write_cr8(CR8)
          }
        },
        _ => raise_UD(),
      };
      finish_system_register_move()
    },

    // 0F 21: MOV reg, DRn — Read debug register (requires CPL=0)
    // SDM MOV DR: CR4.DE=1 and DR4/DR5 → #UD; otherwise DR4/5 alias DR6/7;
    // CPL > 0 → #GP(0); DR7.GD → #DB before the access (§20.3.1.3).
    // Outside 64-bit mode the read returns the low 32 bits (§20.2.6).
    33 => {
      let (dr_idx, rm_idx) = decode_mov_dr(pfx);
      let dr_val : qword = match dr_idx {
        0 => DR0,
        1 => DR1,
        2 => DR2,
        3 => DR3,
        4 => DR6,  // alias when CR4.DE=0
        5 => DR7,  // alias when CR4.DE=0
        6 => DR6,
        7 => DR7,
      };
      write_system_gpr(rm_idx, dr_val);
      finish_system_register_move()
    },

    // 0F 23: MOV DRn, reg — Write debug register (requires CPL=0)
    // Same checks as the read.  In 64-bit mode a 1 in bits 63:32 of the
    // value for DR6 or DR7 is #GP(0) (§20.2.6); outside it the upper 32
    // bits are filled with zeros. DR6 keeps B0–B3, BD, BS and BT, plus
    // BLD and RTM where writable. DR7 keeps its enable and
    // condition fields, bit 10 reads as 1 and the other reserved bits as 0.
    35 => {
      let (dr_idx, rm_idx) = decode_mov_dr(pfx);
      let dr_val = read_system_gpr(rm_idx);
      let status_reg : bool = dr_idx >= 4;
      if status_reg & dr_val[63..32] != zeros() then raise_GP0();
      let status = dr6_with_reserved_bits(dr_val);
      // DR7.RTM (11) shares the DR6.RTM (16) capability. APM Vol.2
      // p.399 reserves bit 11, while SDM Vol.3B §20.2.4 defines it.
      let rtm_control = (dr6_writable_extra & 0x0000000000010000) >> 5;
      let control = (dr_val & (0x00000000FFFF23FF | rtm_control)) | 0x0000000000000400;
      match dr_idx {
        0 => DR0 = dr_val,
        1 => DR1 = dr_val,
        2 => DR2 = dr_val,
        3 => DR3 = dr_val,
        4 => DR6 = status,  // alias when CR4.DE=0
        5 => DR7 = control,  // alias when CR4.DE=0
        6 => DR6 = status,
        7 => DR7 = control,
      };
      finish_system_register_move()
    },

    // 0F 30: WRMSR — Write MSR (requires CPL=0)
    48 => {
      if cur_cpl != 0 then raise_GP0();
      vmx_exit_if_wrmsr();
      let ecx : dword = v(RCX);
      // SDM Vol. 2D p. 6-9, APM Vol. 2 pp. 177–178. A noncanonical
      // address faults before the MSR or segment cache changes. KVM
      // also implements the AMD CSTAR register on Intel hosts.
      let raw : qword = v(32, RDX) @ v(32, RAX);
      let sysenter_addr = ecx == 0x00000175 | ecx == 0x00000176;
      let addr_msr = (ecx >=_u 0xC0000100 & ecx <=_u 0xC0000102) |
                     ecx == 0xC0000082 | ecx == 0x00000600 |
                     (ecx == 0xC0000083 & (vendor == Vendor_AMD | kvm_guest)) |
                     (sysenter_addr & vendor == Vendor_Intel);
      // Intel reserves the high half of IA32_TSC_AUX. AMD accepts a
      // qword write but reads back only the low dword.
      let aux = ecx == 0xC0000103;
      // IA32_UMWAIT_CONTROL (SDM Vol. 2B TPAUSE/UMWAIT) reserves
      // bits 63:32 and 1. All validation precedes the write.
      let bad_wait = ecx == 0x000000E1 & (raw[63..32] != zeros() | raw[1] == bitone);
      if msr_unavailable(ecx, true) | (addr_msr & ~(canonical_cpu_address(raw))) |
         invalid_memory_type_write(ecx, raw) | bad_wait |
         (ecx == 0xC0000080 & invalid_efer_write(raw)) |
         (aux & vendor == Vendor_Intel & raw[63..32] != zeros()) then raise_GP0();
      // AMD keeps only 32 bits of SYSENTER_ESP/EIP and SFMASK.
      // Both guests read back only the low dword of SYSENTER_CS.
      let narrow = ecx == 0x00000174 | aux |
                   (vendor == Vendor_AMD & (sysenter_addr | ecx == 0xC0000084));
      let mask : qword = 0x00000000FFFFFFFF | sign_extend(bool_to_bit(~(narrow)));
      let msr_val : qword = raw & mask;

      // Handle EFER specially since it has a Sail register
      if ecx == 0xC0000080 then {
        EFER = msr_val[63..11] @ EFER[10] @ msr_val[9..8] @ 0b0000000 @ msr_val[0];
        // NXE changes the access rights of cached translations.
        __tlb_flush()
      } else if ecx == 0x0000003A then {
        // IA32_FEATURE_CONTROL: #GP(0) if lock bit (bit 0) is already set
        if ia32_feature_control[0] == 0b1 then raise_GP0();
        ia32_feature_control = msr_val
      } else if ecx == 0xC0000100 then {
        SegCache[FS].seg_base = msr_val
      } else if ecx == 0xC0000101 then {
        SegCache[GS].seg_base = msr_val
      } else if ecx == 0xC0000102 then {
        KERNEL_GS_BASE = msr_val
      } else if ecx == 0x00000DA0 then {
        // IA32_XSS (0xDA0): supervisor state components for XSAVES/XRSTORS.
        // It exists with XSAVES (SDM Vol.1 §13.2 p.13-4), and "A bit can
        // be set in the IA32_XSS MSR if and only if the corresponding bit
        // is set in" CPUID.0DH.01H:EDX:ECX, which has none.
        if msr_val != zeros() then raise_GP0()
      } else if is_mtrr(ecx) then {
        // SDM Vol. 2D p. 6-8 includes global TLB entries.
        __wrmsr(ecx, msr_val);
        __tlb_flush()
      } else if ecx == 0x000001C4 | ecx == 0x000001C5 then {
        // IA32_XFD (1C4H) and IA32_XFD_ERR (1C5H), SDM Vol.1 §13.14
        // p.13-27: exist with XFD (CPUID.0DH.01H:EAX[4]); "Bit i of either
        // MSR can be set to 1 only if CPUID.0DH.i:ECX[2] is enumerated as
        // 1", and WRMSR of another bit is #GP.
        if (msr_val & ~(xfd_supported())) != zeros() then raise_GP0();
        if ecx == 0x000001C4 then IA32_XFD = msr_val else IA32_XFD_ERR = msr_val
      } else if ecx == 0x00000D93 then {
        // IA32_PASID (D93H): exists with ENQCMD; bits 19:0 (PASID) and
        // 31 (valid) are writable, and a value that sets a reserved bit,
        // 30:20 or 63:32, is #GP(0) (SDM WRMSR).
        if (msr_val & ~(0x00000000800FFFFF : qword)) != zeros() then raise_GP0();
        IA32_PASID = msr_val
      } else {
        msr_write(ecx, msr_val)
      }
    },

    // 0F 0D: PREFETCH and PREFETCHW. APM Vol. 3 pp. 293–294
    // rejects mod=11 for every hint field. Intel treats these as
    // reserved NOPs (SDM Vol. 3B §25.15). Neither takes a data fault.
    13 => {
      let modrm = fetch(1);
      if vendor == Vendor_AMD & modrm[7..6] == 0b11 then raise_UD();
      let _ = modrm_rm(modrm, pfx)
    },

    // 0F 18-1E: PREFETCHh, CLDEMOTE (0F 1C /0) and the reserved NOPs.
    // These all consume ModR/M and do nothing.
    op if 24 <= op & op <= 30 => {
      let modrm = fetch(1);
      let _ = modrm_rm(modrm, pfx)
    },

    // 0F 31: RDTSC
    // SDM: #GP(0) if CR4.TSD (bit 2) = 1 and CPL > 0
    49 => {
      if CR4[2] == 0b1 & cur_cpl != 0 then raise_GP0();
      vmx_exit_if_rdtsc();
      let tsc = __rdtsc() + vmx_tsc_offset();
      // Like RDMSR and RDTSCP, clear both high halves in every mode.
      v(RAX) = zero_extend(64, tsc[31..0]);
      v(RDX) = zero_extend(64, tsc[63..32])
    },

    // 0F 33: RDPMC — Read Performance-Monitoring Counter
    // SDM pseudocode:
    //   IF (((CR4.PCE = 1) or (CPL = 0)) and (ECX indicates a supported counter))
    //     THEN EAX := counter[31:0]; EDX := ZeroExtend(counter[MSCB:32]);
    //     ELSE #GP(0);
    //   FI;
    // No performance counters are modeled. Without interception
    // every ECX selects an unsupported counter.
    51 => { vmx_exit_if_rdpmc(); raise_GP0() },

    // 0F 34: SYSENTER (exec_sysenter)
    52 => exec_sysenter(),

    // 0F 35: SYSEXIT (exec_sysexit)
    53 => { exec_sysexit(pfx); umonitor_armed = false },

    // 0F 32: RDMSR — Read MSR (requires CPL=0)
    50 => {
      if cur_cpl != 0 then raise_GP0();
      vmx_exit_if_rdmsr();
      let ecx : dword = v(RCX);
      if msr_unavailable(ecx, false) then raise_GP0();
      // Handle registers with Sail state specially
      let msr : qword = match ecx {
        0xC0000080 => EFER,
        0x0000003A => ia32_feature_control,
        // IA32_XSS exists with XSAVES and is always 0 (no supervisor state
        // components supported)
        0x00000DA0 => zeros(),
        // IA32_UMWAIT_CONTROL exists with WAITPKG; the value written, 0 at reset
        0x000000E1 => msr_read(ecx),
        // IA32_XFD and IA32_XFD_ERR exist with XFD
        0x000001C4 => IA32_XFD,
        0x000001C5 => IA32_XFD_ERR,
        // IA32_PASID exists with ENQCMD
        0x00000D93 => IA32_PASID,
        0xC0000100 => SegCache[FS].seg_base,
        0xC0000101 => SegCache[GS].seg_base,
        0xC0000102 => KERNEL_GS_BASE,
        // VMX Capability MSRs (SDM Appendix A) — read-only
        0x00000480 => VMX_BASIC,              // rev=1, size=1024, WB, TRUE controls
        0x00000481 => VMX_PINBASED_CTLS,
        0x00000482 => VMX_PROCBASED_CTLS,
        0x00000483 => VMX_EXIT_CTLS,
        0x00000484 => VMX_ENTRY_CTLS,
        0x00000485 => 0x0000000000040160,     // VMX_MISC: LMA store, HLT and wait-for-SIPI activity states, four CR3 targets
        0x00000486 => VMX_CR0_FIXED0,
        0x00000487 => VMX_CR0_FIXED1,
        0x00000488 => VMX_CR4_FIXED0,
        0x00000489 => cr4_supported_mask(),
        0x0000048A => 0x000000000000002C,     // VMX_VMCS_ENUM: XSS-exiting bitmap (202CH)
        0x0000048B => VMX_PROCBASED_CTLS2,
        0x0000048C => 0x00000F0106134141,     // VMX_EPT_VPID_CAP: exec-only, 4-level walk, UC, WB, 2MB, 1GB, INVEPT, INVVPID types 0-3
        0x0000048D => VMX_TRUE_PINBASED_CTLS,
        0x0000048E => VMX_TRUE_PROCBASED_CTLS,
        0x0000048F => VMX_TRUE_EXIT_CTLS,
        0x00000490 => VMX_TRUE_ENTRY_CTLS,
        0x00000491 => 0x0000000000000001, // VMX_VMFUNC: EPTP switching
        0x00000492 => 0x0000000000000000, // VMX_PROCBASED_CTLS3: no tertiary controls
        _ => msr_read(ecx),
      };
      let mask : qword = sign_extend(bool_to_bit(ecx == 0x00000010));
      let value = msr + (vmx_tsc_offset() & mask);
      v(RAX) = zero_extend(64, value[31..0]);
      v(RDX) = zero_extend(64, value[63..32])
    },

    // 0F 40-4F: CMOVcc r, r/m
    op if 64 <= op & op <= 79 => {
      let cc : cc_idx = op - 64;
      let os = opsize(pfx);
      let (reg, src) = fetch_modrm(pfx);
      // SDM Vol. 2A p. 3-159 clears the high dword on a false
      // 32-bit move whenever IA-32e is active. In compatibility mode
      // a taken move still has the usual undefined high dword.
      if cur_mode == CompatibilityMode & os == 32 then {
        let kept : qword = zero_extend(v(32, reg));
        v(reg) = blend(kept, gpr32_result(v(32, src)), eval_cc(cc))
      } else {
        v(reg) = blend(v(os, reg), v(os, src), eval_cc(cc))
      }
    },

    // 0F 77: EMMS — set x87 tag word to all empty.  NP 0F 77 (SDM Vol.2A
    // EMMS): 66, F2 or F3 leaves it undefined; then #UD if CR0.EM = 1,
    // #NM if CR0.TS = 1 and #MF for a pending x87 exception, as for MMX.
    119 => {
      if get_mandatory_prefix(pfx) != MP_NONE then raise_UD();
      check_cr0_sse();
      check_pending_x87();
      // Zen 4 and Emerald Rapids also clear TOP when EMMS is the
      // first MMX instruction after using the x87 stack.
      x87_set_top(0);
      x87_tw = 0xFFFF;
      x87_mmx_last = true
    },

    // 0F 80-8F: Jcc rel16/rel32 (forced64)
    op if 128 <= op & op <= 143 => {
      let cc : cc_idx = op - 128;
      let rs = opsize_rel(pfx);
      let offset : qword = sign_extend(fetch(rs / 8));
      if eval_cc(cc) == 0b1 then {
        let os = opsize_forced64(pfx);
        branch_near(relative_target(os, offset))
      }
    },

    // 0F 90-9F: SETcc r/m8
    op if 144 <= op & op <= 159 => {
      let cc : cc_idx = op - 144;
      let modrm = fetch(1);
      let dest = modrm_rm(modrm, pfx);
      v(dest) = zero_extend(8, eval_cc(cc))
    },

    // 0F AE: Group 15 — FXSAVE/FXRSTOR/LDMXCSR/STMXCSR/XSAVE/XRSTOR/
    //                    LFENCE/MFENCE/SFENCE/RDFSBASE/RDGSBASE/WRFSBASE/WRGSBASE
    174 => {
      let (reg_field, dest) = fetch_modrm_raw(pfx);
      // The forms the SDM Vol.2 opcode tables define, by mandatory prefix
      // (FXSAVE, FXRSTOR, LDMXCSR, STMXCSR, XSAVE, XRSTOR, XSAVEOPT and
      // CLFLUSH are NP, as are LFENCE, MFENCE and SFENCE); any other is #UD.
      // PTWRITE (F3 /4) is #UD with 66h or without CPUID.(14H,0):EBX[4]
      // (SDM Vol.2B PTWRITE).  Not implemented: F3 /5 reg INCSSP (CET
      // shadow stacks, #UD while CR4.CET = 0).
      let is_reg : bool = match dest { RM_reg(_) => true, RM_mem(_) => false };
      // With EM or TS set, Emerald Rapids recognizes the FXSAVE and
      // FXRSTOR opcodes by their memory form, before checking mandatory
      // prefixes. Zen 4 recognizes even a register operand, except with
      // F3 (the prefix that selects FSGSBASE). LOCK was rejected earlier.
      if reg_field <= 1 & (if vendor == Vendor_AMD then ~(pfx.has_rep) else ~(is_reg)) then
        check_cr0_x87();
      let ptwrite : bool = reg_field == 4 & has_ptwrite & ~(pfx.has_opsize);
      let defined : bool = match (get_mandatory_prefix(pfx), is_reg) {
        // FXSAVE ... CLFLUSH m8
        (MP_NONE, false) => true,
        // LFENCE, MFENCE, SFENCE
        (MP_NONE, true)  => reg_field >= 5,
        // CLWB m8, CLFLUSHOPT m8. Each needs its own CPUID bit
        // before the byte access (SDM Vol.2A pp.3-147 and 3-155).
        (MP_66, false)   => (reg_field == 6 & has_clwb) | (reg_field == 7 & has_clflushopt),
        // TPAUSE r32
        (MP_66, true)    => reg_field == 6,
        // RDFSBASE, RDGSBASE, WRFSBASE, WRGSBASE; UMONITOR; PTWRITE r32/r64
        (MP_F3, true)    => reg_field <= 3 | reg_field == 6 | ptwrite,
        // PTWRITE m32/m64
        (MP_F3, false)   => ptwrite,
        // UMWAIT r32
        (MP_F2, true)    => reg_field == 6,
        _                => false,
      };
      if ~(defined) then raise_UD();
      if ptwrite & pfx.has_rep then {
        // PTWRITE r/m32, r/m64 (REX.W): the operand goes to a PTW packet
        // when Intel PT traces it (SDM Vol.2B PTWRITE).  The model has no
        // processor trace, so only the read, and its faults, remain.
        match dest {
          RM_reg(_) => (),
          RM_mem(m) => {
            // SDM Vol.2B pp.4-500–501. Emerald Rapids checks the
            // linear address for #AC before translating either page.
            let addr = seg_linear(m, if pfx.rex_w then 8 else 4);
            check_operand_ac(addr, 0b0 @ bool_to_bit(pfx.rex_w) @ 0b11);
            let _ = if pfx.rex_w then read_mem(64, addr) else zero_extend(64, read_mem(32, addr));
            ()
          },
        };
        return ()
      };
      // F3 0F AE /0-/3: RDFSBASE, RDGSBASE, WRFSBASE, WRGSBASE.
      // Only 64-bit mode permits these instructions, including the
      // dword forms (SDM Vol. 2B p. 4-543 and Vol. 2D p. 6-7).
      if pfx.has_rep & reg_field <= 3 then {
        if ~(has_fsgsbase) | cur_mode != LongMode | CR4[16] != 0b1 then raise_UD();
        let seg : segreg_idx = if reg_field == 0 | reg_field == 2 then FS else GS;
        match dest {
          RM_reg(r) => {
            if reg_field <= 1 then {
              if pfx.rex_w then v(r) = SegCache[seg].seg_base
              else v(r) = SegCache[seg].seg_base[31..0]
            } else {
              let base : qword = if pfx.rex_w then v(64, r) else zero_extend(v(32, r));
              // The current paging width applies, even on an LA57
              // processor using 4-level paging (SDM Vol. 3A §4.5.3).
              check_canonical_range(seg, base, 1);
              SegCache[seg].seg_base = base
            }
          },
          RM_mem(_) => raise_UD(),
        }
      } else match reg_field {
        // FXSAVE m512byte (SDM Vol.2A FXSAVE): #NM if CR0.EM or CR0.TS is
        // set (check_cr0_x87), then #GP(0) unless the operand is aligned on
        // a 16-byte boundary.
        0 => match dest {
          RM_mem(m) => {
            check_alignment(m, 16);
            exec_fxsave(fx_area(m, pfx, Seg_Write), pfx.rex_w)
          },
          _ => raise_UD(),
        },

        // FXRSTOR m512byte (SDM Vol.2A FXRSTOR): #NM as FXSAVE, then
        // #GP(0) unless the operand is 16-byte aligned, and for an image
        // whose MXCSR sets a reserved bit (exec_fxrstor).
        1 => match dest {
          RM_mem(m) => {
            check_alignment(m, 16);
            exec_fxrstor(fx_area(m, pfx, Seg_Read), pfx.rex_w)
          },
          _ => raise_UD(),
        },

        // LDMXCSR m32 and STMXCSR m32 (SDM Vol.2A LDMXCSR and Vol.2B
        // STMXCSR: exception class 5)
        2 => { check_legacy_sse(); load_mxcsr(rm_mem(dest)) },
        3 => { check_legacy_sse(); rm_mem(dest) = MXCSR },

        // XSAVE m (#NM if CR0.TS = 1, whatever CR0.EM, as for the whole
        // XSAVE family: SDM Vol.2D XSAVE)
        4 => match dest {
          RM_mem(m) => {
            check_xsave_enabled(true);
            check_cr0_ts();
            let mask : qword = v(32, RDX) @ v(32, RAX);
            exec_xsave(xsave_area_base(m, pfx, Seg_Write), mask, pfx.rex_w)
          },
          RM_reg(_) => raise_UD(),
        },

        5 => match dest {
          RM_mem(m) => {
            // /5 mem: XRSTOR m
            check_xsave_enabled(true);
            check_cr0_ts();
            let mask : qword = v(32, RDX) @ v(32, RAX);
            exec_xrstor(xsave_area_base(m, pfx, Seg_Read), mask, pfx.rex_w)
          },
          RM_reg(_) => {
            // /5 mod=11: LFENCE
            mem_barrier(Barrier_LFENCE)
          },
        },

        // /6: XSAVEOPT (NP, mem) / CLWB (66, mem) / MFENCE (NP, reg), and
        // with mod=11 the WAITPKG instructions TPAUSE (66), UMONITOR (F3)
        // and UMWAIT (F2) (SDM Vol.2B; CPUID.07H.00H:ECX.WAITPKG[5]).
        6 => match dest {
          RM_mem(m) => {
            if pfx.has_opsize then {
              cache_line_access(m)  // CLWB
            } else {
              // XSAVEOPT: architecturally equivalent to XSAVE
              check_xsave_enabled(has_xsaveopt);
              check_cr0_ts();
              let mask : qword = v(32, RDX) @ v(32, RAX);
              exec_xsaveopt(xsave_area_base(m, pfx, Seg_Write), mask, pfx.rex_w)
            }
          },
          RM_reg(r) => match get_mandatory_prefix(pfx) {
            // MFENCE
            MP_NONE => mem_barrier(Barrier_MFENCE),
            // TPAUSE r32, <edx>, <eax>
            MP_66   => exec_tpause_umwait(r, false),
            // UMWAIT r32, <edx>, <eax>
            MP_F2   => exec_tpause_umwait(r, true),
            // UMONITOR r16/r32/r64
            MP_F3   => exec_umonitor(r, pfx),
          },
        },

        // /7: CLFLUSH (NP, mem) / CLFLUSHOPT (66, mem) / SFENCE (reg)
        7 => match dest {
          RM_mem(m) => cache_line_access(m),
          RM_reg(_) => mem_barrier(Barrier_SFENCE),
        },
      }
    },

    // 0F A2: CPUID — unconditional VM exit in non-root (SDM §26.1.2)
    162 => {
      vmx_exit_cpuid();
      let leaf : dword = v(RAX);
      let subleaf : dword = v(RCX);
      let (eax, ebx, ecx, edx) = cpuid(leaf, subleaf);
      // CPUID explicitly clears the upper halves even in compatibility
      // mode (SDM Vol. 2A p. 3-203 note 1). Both KVM hosts agree.
      v(RAX) = zero_extend(64, eax);
      v(RBX) = zero_extend(64, ebx);
      v(RCX) = zero_extend(64, ecx);
      v(RDX) = zero_extend(64, edx)
    },

    // 0F A0: PUSH FS (d64)
    // SDM: pushes FS selector. d64 = default 64 in long mode.
    // Non-64-bit mode: operand size from CS.D and 66h prefix.
    160 => push_segreg(opsize_default64(pfx), FS),

    // 0F A1: POP FS (d64)
    161 => load_data_segment_register(FS, pop_selector(opsize_default64(pfx))),

    // 0F A3: BT r/m, r
    163 => {
      let os = opsize(pfx);
      let (reg, src) = fetch_modrm(pfx);
      let bit_idx = v(os, reg);
      let (adj_rm, bit_num) = bt_adjust(pfx, src, bit_idx);
      CF = v(os, adj_rm)[bit_num];
      OF = undefined;
      SF = undefined;
      AF = undefined;
      PF = undefined
    },

    // 0F A4: SHLD r/m, r, imm8
    164 => {
      let os = opsize(pfx);
      let (reg, dest) = fetch_modrm(pfx);
      let count = fetch(1);
      // SDM SHLD/SHRD: every operand access uses the decoded width.
      // An inferred qword write would overwrite adjacent memory on r/m16/32.
      v(os, dest) = exec_shld(os, read_rmw(os, dest), v(os, reg), count)
    },

    // 0F A5: SHLD r/m, r, CL
    165 => {
      let os = opsize(pfx);
      let (reg, dest) = fetch_modrm(pfx);
      let count : byte = v(RCX);
      v(os, dest) = exec_shld(os, read_rmw(os, dest), v(os, reg), count)
    },

    // 0F A8: PUSH GS (d64)
    168 => push_segreg(opsize_default64(pfx), GS),

    // 0F A9: POP GS (d64)
    169 => load_data_segment_register(GS, pop_selector(opsize_default64(pfx))),

    // 0F AA: RSM — Resume from System Management Mode
    // SDM Vol.2B §RSM: #UD if not in SMM. Restores processor state from
    // SMRAM and returns to the mode active before the SMI.
    170 => exec_rsm(),

    // 0F AB: BTS r/m, r
    171 => {
      let os = opsize(pfx);
      let (reg, dest) = fetch_modrm(pfx);
      check_lock_rm(pfx, dest, false);
      let bit_idx = v(os, reg);
      let (adj_rm, bit_num) = bt_adjust(pfx, dest, bit_idx);
      var x = read_rmw(os, adj_rm);
      CF = x[bit_num];
      x[bit_num] = 0b1;
      v(adj_rm) = x;
      OF = undefined;
      SF = undefined;
      AF = undefined;
      PF = undefined
    },

    // 0F AC: SHRD r/m, r, imm8
    172 => {
      let os = opsize(pfx);
      let (reg, dest) = fetch_modrm(pfx);
      let count = fetch(1);
      v(os, dest) = exec_shrd(os, read_rmw(os, dest), v(os, reg), count)
    },

    // 0F AD: SHRD r/m, r, CL
    173 => {
      let os = opsize(pfx);
      let (reg, dest) = fetch_modrm(pfx);
      let count : byte = v(RCX);
      v(os, dest) = exec_shrd(os, read_rmw(os, dest), v(os, reg), count)
    },

    // 0F AF: IMUL r, r/m (2-operand)
    // SDM: SF, ZF, AF, PF are undefined after IMUL.
    175 => {
      let os = opsize(pfx);
      let (reg, src) = fetch_modrm(pfx);
      let a = v(os, reg);
      let b = v(os, src);
      let product : int = signed(sign_extend(a) : qword) * signed(sign_extend(b) : qword);
      let result : qword = to_bits_truncate(product);
      let w = to_bits_truncate(os * 2, product);
      CF = is_nonzero(w[os * 2 - 1 .. os] ^ sign_extend(w[os - 1]));
      OF = CF;
      SF = undefined;
      ZF = undefined;
      AF = undefined;
      PF = undefined;
      v(reg) = to_bits_truncate(os, product)
    },

    // 0F B3: BTR r/m, r
    179 => {
      let os = opsize(pfx);
      let (reg, dest) = fetch_modrm(pfx);
      check_lock_rm(pfx, dest, false);
      let bit_idx = v(os, reg);
      let (adj_rm, bit_num) = bt_adjust(pfx, dest, bit_idx);
      var x = read_rmw(os, adj_rm);
      CF = x[bit_num];
      x[bit_num] = 0b0;
      v(os, adj_rm) = x;
      OF = undefined;
      SF = undefined;
      AF = undefined;
      PF = undefined
    },

    // 0F B2: LSS r, m16:16/32/64 — Load far pointer into SS
    // 0F B4: LFS r, m16:16/32/64 — Load far pointer into FS
    // 0F B5: LGS r, m16:16/32/64 — Load far pointer into GS
    // Memory format: [offset (16/32/64-bit)][selector (16-bit)]
    // Register operand only (memory source); #UD for register source.
    // The REX.W form has a 32-bit offset on AMD and 64-bit on Intel.
    op if op == 178 | op == 180 | op == 181 => {
      let os = far_pointer_offset_size(opsize(pfx));
      let (reg, src) = fetch_modrm(pfx);
      match src {
        RM_mem(m) => {
          let (far_offset, selector) = read_far_pointer(os, get_address_size(pfx), m);
          let seg : segreg_idx = match op {
            178 => SS,
            180 => FS,
            181 => GS,
          };
          load_data_segment_register(seg, selector);
          // The destination width follows the operand size, not the qword
          // used by read_far_pointer to represent the offset.
          v(reg) = far_offset[os - 1 .. 0]
        },
        RM_reg(_) => raise_UD(),
      }
    },

    // 0F B0/B1: CMPXCHG r/m, r. Memory is written even on failure.
    // For dword registers select *after* extension: the unmodified
    // register keeps its upper half (APM Vol.3 CMPXCHG p.167).
    op if op == 176 | op == 177 => {
      let os : {8, 16, 32, 64} = if op == 176 then 8 else opsize(pfx);
      let (reg, dest) = fetch_modrm(pfx);
      check_lock_rm(pfx, dest, false);
      let dest_val = read_rmw(os, dest);
      let acc = v(os, RAX);
      let src = v(os, reg);
      update_flags_sub(acc - dest_val, acc, dest_val);
      // Read the accumulator again after updating the destination:
      // CMPXCHG EAX,ECX must keep the value just written to EAX.
      if os == 32 then {
        match dest {
          RM_mem(m) => v(m) = blend(dest_val, src, ZF),
          RM_reg(r) => GPR[r.gpr_idx] = blend(GPR[r.gpr_idx], gpr32_result(src), ZF),
        };
        GPR[RAX] = blend(gpr32_result(dest_val), GPR[RAX], ZF)
      } else {
        v(os, dest) = blend(dest_val, src, ZF);
        v(RAX) = blend(dest_val, v(os, RAX), ZF)
      }
    },

    // 0F B6: MOVZX r, r/m8
    182 => {
      let os = opsize(pfx);
      let (reg, src) = fetch_modrm(pfx);
      v(reg) = zero_extend(os, v(8, src))
    },

    // 0F B7: MOVZX r, r/m16
    183 => {
      let os = opsize(pfx);
      let (reg, src) = fetch_modrm(pfx);
      v(reg) = zero_extend(os, read_mov_rm(16, src))
    },

    // 0F BA: Group 8 — BT/BTS/BTR/BTC r/m, imm8
    186 => {
      let os = opsize(pfx);
      let (reg_field, dest) = fetch_modrm_raw(pfx);
      // LOCK valid only for BTS (/5), BTR (/6), BTC (/7) with memory
      if pfx.has_lock & reg_field == 4 then raise_UD();
      check_lock_rm(pfx, dest, false);
      // /0-/3 are reserved: #UD before the operand is accessed.
      if reg_field < 4 then raise_UD();
      let imm = fetch(1);
      var x = if reg_field == 4 then v(os, dest) else read_rmw(os, dest);
      let bit_num : range(0, 63) = unsigned(imm) % os;
      assert(bit_num < os);
      CF = x[bit_num];
      match reg_field {
        // BT — just test, no modification
        4 => (),
        // BTS — set bit
        5 => {
          x[bit_num] = 0b1;
          v(dest) = x
        },
        // BTR — reset bit
        6 => {
          x[bit_num] = 0b0;
          v(dest) = x
        },
        // BTC — complement bit
        7 => {
          x[bit_num] = ~(x[bit_num]);
          v(dest) = x
        },
        _ => raise_UD(),
      };
      OF = undefined;
      SF = undefined;
      AF = undefined;
      PF = undefined
    },

    // 0F BB: BTC r/m, r
    187 => {
      let os = opsize(pfx);
      let (reg, dest) = fetch_modrm(pfx);
      check_lock_rm(pfx, dest, false);
      let bit_idx = v(os, reg);
      let (adj_rm, bit_num) = bt_adjust(pfx, dest, bit_idx);
      var x = read_rmw(os, adj_rm);
      CF = x[bit_num];
      x[bit_num] = ~(x[bit_num]);
      v(os, adj_rm) = x;
      OF = undefined;
      SF = undefined;
      AF = undefined;
      PF = undefined
    },

    // 0F BC: BSF r, r/m (or TZCNT with F3 prefix)
    188 => {
      let os = opsize(pfx);
      let (reg, src) = fetch_modrm(pfx);
      if pfx.has_lock then raise_UD();
      if pfx.has_rep & has_bmi1 then {
        // TZCNT r16/r32/r64, r/m16/r/m32/r/m64.  "On processors that do
        // not support TZCNT, the instruction byte encoding is executed as
        // BSF" (SDM Vol.2B TZCNT p.4-731; APM Vol.3 TZCNT p.362: "treated
        // as the BSF instruction").
        let src_val = v(os, src);
        let count = ctz(src_val);
        let result : qword = to_bits_truncate(count);
        v(reg) = result[(os - 1) .. 0];
        CF = is_zero(src_val);
        ZF = src_val[0];
        OF = undefined;
        SF = undefined;
        AF = undefined;
        PF = undefined
      } else {
        // BSF r16/r32/r64, r/m16/r/m32/r/m64
        let src_val = v(os, src);
        let zf : bit = is_zero(src_val);
        let idx = ctz(src_val);
        let result : qword = to_bits_truncate(idx);
        finish_bit_scan(reg, result[(os - 1) .. 0], zf)
      }
    },

    // 0F BD: BSR r, r/m (or LZCNT with F3 prefix)
    189 => {
      let os = opsize(pfx);
      let (reg, src) = fetch_modrm(pfx);
      if pfx.has_lock then raise_UD();
      if pfx.has_rep & has_lzcnt then {
        // LZCNT r16/r32/r64, r/m16/r/m32/r/m64.  "On processors that do
        // not support LZCNT, the instruction byte encoding is executed as
        // BSR" (SDM Vol.2A LZCNT p.3-578; APM Vol.3 LZCNT p.234:
        // "interpreted as the BSR instruction").
        let src_val = v(os, src);
        let count = clz(src_val);
        let result : qword = to_bits_truncate(count);
        v(reg) = result[(os - 1) .. 0];
        CF = is_zero(src_val);
        ZF = src_val[os - 1];
        OF = undefined;
        SF = undefined;
        AF = undefined;
        PF = undefined
      } else {
        // BSR r16/r32/r64, r/m16/r/m32/r/m64
        let src_val = v(os, src);
        let zf : bit = is_zero(src_val);
        // Sentinel bit 0 ensures bsr gets nonzero input; result ignored when zf=1
        let idx : range(0, 63) = bsr(zero_extend(src_val) | 0x0000000000000001);
        let result : qword = to_bits_truncate(idx);
        finish_bit_scan(reg, result[(os - 1) .. 0], zf)
      }
    },

    // 0F BE: MOVSX r, r/m8
    190 => {
      let os = opsize(pfx);
      let (reg, src) = fetch_modrm(pfx);
      let sx : qword = sign_extend(v(8, src));
      v(reg) = sx[(os - 1) .. 0]
    },

    // 0F BF: MOVSX r, r/m16
    191 => {
      let os = opsize(pfx);
      let (reg, src) = fetch_modrm(pfx);
      let sx : qword = sign_extend(read_mov_rm(16, src));
      v(reg) = sx[(os - 1) .. 0]
    },

    // 0F C0: XADD r/m8, r8
    192 => {
      let (reg, dest) = fetch_modrm(pfx);
      check_lock_rm(pfx, dest, false);
      match dest {
        RM_reg(dst) => exec_xadd(dst, reg, 8),
        RM_mem(m) => {
          // Memory operand: read, exchange, add, write back
          let mem_val : byte = read_rmw_mem(m);
          let reg_val : byte = v(reg);
          let sum : byte = mem_val + reg_val;
          // A write fault must leave SRC unchanged for restart (SDM
          // Vol.3A 7.5; Vol.2D XADD). Commit memory before register state.
          v(m) = sum;
          v(reg) = mem_val;
          update_flags_add(sum, mem_val, reg_val)
        },
      }
    },

    // 0F C1: XADD r/m, r
    193 => {
      let os = opsize(pfx);
      let (reg, dest) = fetch_modrm(pfx);
      check_lock_rm(pfx, dest, false);
      match dest {
        RM_reg(dst) => exec_xadd(dst, reg, os),
        RM_mem(_) => {
          let mem_val = read_rmw(os, dest);
          let reg_val = v(os, reg);
          let sum = mem_val + reg_val;
          v(os, dest) = sum;
          v(reg) = mem_val;
          update_flags_add(sum, mem_val, reg_val)
        },
      }
    },

    // 0F B8: POPCNT r, r/m (F3 prefix)
    184 => {
      let mp = get_mandatory_prefix(pfx);
      if mp != MP_F3 then raise_UD();
      if ~(has_popcnt) then raise_UD();
      let os = opsize(pfx);
      let (reg, src) = fetch_modrm(pfx);
      if pfx.has_lock then raise_UD();
      let src_val = v(os, src);
      let count : range(0, 64) = popcount(zero_extend(src_val) : qword);
      OF = 0b0;
      SF = 0b0;
      AF = 0b0;
      CF = 0b0;
      PF = 0b0;
      ZF = is_zero(src_val);
      let result : qword = to_bits_truncate(count);
      v(reg) = result[(os - 1) .. 0]
    },

    // 0F C3: MOVNTI m32/64, r — NP 0F C3 (SDM Vol.2B MOVNTI): 66, F2 or F3
    // leaves it undefined.
    195 => {
      if get_mandatory_prefix(pfx) != MP_NONE then raise_UD();
      // MOVNTI has no word form, even when CS.D is clear.
      let os : {32, 64} = if pfx.rex_w then 64 else 32;
      let (reg, dest) = fetch_modrm(pfx);
      rm_mem(dest) = v(os, reg)
    },

    // 0F C7: Group 9
    199 => {
      let modrm = fetch(1);
      let reg_field = unsigned(modrm[5..3]);
      // The forms the SDM Vol.2 opcode tables define, by mandatory prefix;
      // any other is #UD.  NFx (RDRAND, RDSEED) excludes F2 and F3 (SDM
      // Vol.2A §3.1.1.1); F3 /6 reg is SENDUIPI (UINTR, not implemented).
      // Of Group 9 only CMPXCHG8B/16B takes LOCK (SDM Vol.2B LOCK).
      let mp = get_mandatory_prefix(pfx);
      let is_reg = modrm[7..6] == 0b11;
      if in_vmx_non_root & ~(is_reg) & ~(pfx.has_lock) then {
        if reg_field == 6 & mp != MP_F2 then {
          let reason = if mp == MP_F3 then VMEXIT_VMXON
                       else if mp == MP_66 then VMEXIT_VMCLEAR
                       else VMEXIT_VMPTRLD;
          vmx_intercept_operand(reason, modrm, pfx)
        } else if reg_field == 7 & mp == MP_NONE then
          vmx_intercept_operand(VMEXIT_VMPTRST, modrm, pfx)
      };
      let dest = modrm_rm(modrm, pfx);
      let defined : bool = match (reg_field, is_reg) {
        // CMPXCHG8B m64, CMPXCHG16B m128
        (1, false) => true,
        // XRSTORS, XSAVEC, XSAVES (NP)
        (r, false) if 3 <= r & r <= 5 => mp == MP_NONE,
        // VMPTRLD (NP), VMCLEAR (66), VMXON (F3)
        (6, false) => mp != MP_F2,
        // RDRAND (NFx)
        (6, true)  => mp == MP_NONE | mp == MP_66,
        // VMPTRST (NP)
        (7, false) => mp == MP_NONE,
        // RDSEED (NFx), RDPID (F3)
        (7, true)  => mp != MP_F2,
        _          => false,
      };
      if ~(defined) | (pfx.has_lock & reg_field != 1) then raise_UD();
      match reg_field {
        // CMPXCHG8B/CMPXCHG16B m64/m128.  SDM Vol.2A CMPXCHG8B/CMPXCHG16B,
        // Operation: the destination is written either way, with
        // RCX:RBX when equal and with its own value when not; #GP(0) if
        // the CMPXCHG16B operand is not aligned on a 16-byte boundary.
        1 => match dest {
          RM_mem(m) => {
            if pfx.rex_w then {
              if ~(has_cx16) then raise_UD();
              check_alignment(m, 16);
              let mem_val : bits(128) = read_rmw_mem(m);
              let mem_lo : qword = mem_val[63..0];
              let mem_hi : qword = mem_val[127..64];
              let eq : bit = is_eq(v(64, RAX), mem_lo) & is_eq(v(64, RDX), mem_hi);
              write_mem(128, m, blend(mem_val, v(64, RCX) @ v(64, RBX), eq));
              ZF = eq;
              v(RAX) = blend(mem_lo, v(64, RAX), eq);
              v(RDX) = blend(mem_hi, v(64, RDX), eq)
            } else {
              let mem_val : qword = read_rmw_mem(m);
              let mem_lo : dword = mem_val[31..0];
              let mem_hi : dword = mem_val[63..32];
              let eq : bit = is_eq(v(32, RAX), mem_lo) & is_eq(v(32, RDX), mem_hi);
              v(m) = blend(mem_val, v(32, RCX) @ v(32, RBX), eq);
              ZF = eq;
              // EDX:EAX is loaded only on a failed comparison.
              GPR[RAX] = blend(gpr32_result(mem_lo), GPR[RAX], eq);
              GPR[RDX] = blend(gpr32_result(mem_hi), GPR[RDX], eq)
            }
          },
          RM_reg(_) => raise_UD(),
        },
        // /3 mem: XRSTORS — restore extended state (supervisor, requires
        // CPL=0).  The #NM of CR0.TS, a fault from decoding the instruction,
        // comes ahead of the #GP of CPL (SDM Vol.3A §7.9), here and in
        // XSAVES.
        3 => match dest {
          RM_mem(m) => {
            check_xsave_enabled(has_xsaves & vmx_xsaves_enabled());
            check_cr0_ts();
            if cur_cpl != 0 then raise_GP0();
            let mask : qword = v(32, RDX) @ v(32, RAX);
            exec_xrstors(xsave_area_base(m, pfx, Seg_Read), mask, pfx.rex_w)
          },
          _ => raise_UD(),
        },
        // /4 mem: XSAVEC — save extended state with compaction
        4 => match dest {
          RM_mem(m) => {
            check_xsave_enabled(has_xsavec);
            check_cr0_ts();
            let mask : qword = v(32, RDX) @ v(32, RAX);
            exec_xsavec(xsave_area_base(m, pfx, Seg_Write), mask, pfx.rex_w)
          },
          _ => raise_UD(),
        },
        // /5 mem: XSAVES — save extended state (supervisor, requires CPL=0)
        5 => match dest {
          RM_mem(m) => {
            check_xsave_enabled(has_xsaves & vmx_xsaves_enabled());
            check_cr0_ts();
            if cur_cpl != 0 then raise_GP0();
            let mask : qword = v(32, RDX) @ v(32, RAX);
            exec_xsaves(xsave_area_base(m, pfx, Seg_Write), mask, pfx.rex_w)
          },
          _ => raise_UD(),
        },
        // /6: RDRAND (mod=11) or VMX (mod!=11)
        6 => match dest {
          RM_reg(r) => {
            // /6 mod=11: NFx RDRAND r16/r32/r64
            if ~(has_rdrand) then raise_UD();
            let os = opsize(pfx);
            let (rnd, cf_val) = __rdrand64();
            v(r) = rnd[(os - 1) .. 0] & sign_extend(cf_val);
            CF = cf_val;
            OF = 0b0;
            SF = 0b0;
            ZF = 0b0;
            AF = 0b0;
            PF = 0b0
          },
          RM_mem(m) => {
            // /6 mem: VMX instructions discriminated by prefix
            // NP 0F C7 /6 mem → VMPTRLD
            // 66 0F C7 /6 mem → VMCLEAR
            // F3 0F C7 /6 mem → VMXON
            if mp == MP_F3 then exec_vmxon(m)
            else if mp == MP_66 then exec_vmclear(m)
            else exec_vmptrld(m)
          },
        },
        // /7: RDSEED or RDPID (mod=11) or VMPTRST (mod!=11)
        7 => match dest {
          RM_reg(r) => {
            if pfx.has_rep then {
              // F3 0F C7 /7: RDPID r32/r64 (SDM Vol.2B RDPID): DEST :=
              // IA32_TSC_AUX.  "The value of CS.D and operand-size prefixes
              // (66H and REX.W) do not affect the behavior", so the
              // destination is r64 in 64-bit mode and r32 otherwise.
              if ~(has_rdpid & vmx_rdtscp_enabled()) then raise_UD();
              let aux : dword = IA32_TSC_AUX[31..0];
              if cur_mode == LongMode then v(r) = zero_extend(64, aux) else v(r) = aux
            } else {
              // /7 mod=11: NFx RDSEED r16/r32/r64
              if ~(has_rdseed) then raise_UD();
              let os = opsize(pfx);
              let (rnd, cf_val) = __rdseed64();
              v(r) = rnd[(os - 1) .. 0] & sign_extend(cf_val);
              CF = cf_val;
              OF = 0b0;
              SF = 0b0;
              ZF = 0b0;
              AF = 0b0;
              PF = 0b0
            }
          },
          RM_mem(m) => {
            // /7 mem: VMPTRST — store current VMCS pointer
            exec_vmptrst(m)
          },
        },
        _ => raise_UD(),
      }
    },

    // 0F C8-CF: BSWAP r32/r64 (register in opcode)
    op if 200 <= op & op <= 207 => {
      let reg_field : range(0, 7) = op - 200;
      let reg = unsigned(pfx.rex_b @ to_bits(3, reg_field));
      let os = opsize(pfx);
      if os == 16 then {
        // SDM: the result is undefined for a 16-bit operand.
        v(reg) = undefined : word
      } else {
        v(os, reg) = bswap(v(os, reg))
      }
    },

    // 66/F2 0F 78 and 0F 79 with SSE4A: EXTRQ and INSERTQ (exec_sse4a)
    op if (op == 120 | op == 121) & has_sse4a
          & (get_mandatory_prefix(pfx) == MP_66 | get_mandatory_prefix(pfx) == MP_F2) =>
      exec_sse4a(op, pfx),

    // VMREAD and VMWRITE (Vol.3C pp.33-21, 33-24) are NP.
    op if op == 120 | op == 121 => {
      let modrm = fetch(1);
      if get_mandatory_prefix(pfx) != MP_NONE then raise_UD();
      let reason = if op == 120 then VMEXIT_VMREAD else VMEXIT_VMWRITE;
      vmx_intercept_operand(reason, modrm, pfx);
      let reg = modrm_reg(modrm, pfx);
      let operand = modrm_rm(modrm, pfx);
      if op == 120 then exec_vmread(operand, reg.gpr_idx)
      else exec_vmwrite(operand, reg.gpr_idx)
    },

    _ => raise_UD(),
  }
}
