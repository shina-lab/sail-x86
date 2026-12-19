// x86-64 — 2-Byte Opcode Map: Baseline Operations
//
// CMOVcc, Jcc, SETcc, BT/BTS/BTR/BTC, SHLD/SHRD, IMUL, MOVZX/MOVSX,
// BSF/BSR, POPCNT, CMPXCHG, XADD, BSWAP, CPUID, RDTSC, and more.

// DR7.GD (SDM Vol.3B §20.2.4, §20.3.1.3): any MOV DR while GD is set raises
// #DB before the access, with DR6.BD set and GD cleared. A native
// general-detect fault saves RF=1. For an intercepted MOV DR, KVM
// injects #DB with the guest's already cleared RF on both vendors.
val general_detect_check : unit -> unit
function general_detect_check() = {
  if DR7[13] == bitone then {
    DR7[13] = bitzero;
    DR6 = (DR6 & 0xFFFFFFFFFFFFFFF0) | 0x0000000000002000;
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
// or on CMP (which does not write), it raises #UD.
val check_lock_rm : (Prefixes, RM, bool) -> unit
function check_lock_rm(pfx, dest, is_cmp) = {
  if pfx.has_lock then {
    match dest {
      RM_reg(_) => raise_UD(),
      RM_mem(_) => if is_cmp then raise_UD(),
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

// Descriptor type validation for LAR in IA-32e mode (SDM Table 1-49).
// System segment types (S=0): valid = 2 (LDT), 9 (avail TSS), B (busy TSS), C (call gate).
// Code/data segments (S=1): all valid.
val lar_type_valid_64 : dword -> bool
function lar_type_valid_64(desc_hi) = {
  let s_bit : bit = desc_hi[12];
  if s_bit == 0b1 then {
    true
  } else {
    let typ : bits(4) = desc_hi[11..8];
    typ == 0x2 | typ == 0x9 | typ == 0xB | typ == 0xC
  }
}

// Descriptor type validation for LSL in IA-32e mode (SDM Table 1-53).
// System segment types (S=0): valid = 2 (LDT), 9 (avail TSS), B (busy TSS).
// Code/data segments (S=1): all valid.
val lsl_type_valid_64 : dword -> bool
function lsl_type_valid_64(desc_hi) = {
  let s_bit : bit = desc_hi[12];
  if s_bit == 0b1 then {
    true
  } else {
    let typ : bits(4) = desc_hi[11..8];
    typ == 0x2 | typ == 0x9 | typ == 0xB
  }
}

// Privilege check for non-conforming segments: CPL ≤ DPL and RPL ≤ DPL.
// Conforming code segments (S=1, type[3]=1, type[2]=1) bypass this check.
val desc_privilege_ok : (dword, word) -> bool
function desc_privilege_ok(desc_hi, selector) = {
  let s_bit : bit = desc_hi[12];
  let is_conforming : bool = s_bit == 0b1 & desc_hi[11] == 0b1 & desc_hi[10] == 0b1;
  if is_conforming then {
    true
  } else {
    let dpl : range(0, 3) = unsigned(desc_hi[14..13]);
    let rpl : range(0, 3) = unsigned(selector[1..0]);
    cur_cpl <= dpl & rpl <= dpl
  }
}

// CPUID — returns (EAX, EBX, ECX, EDX) for a given leaf/subleaf.
// Feature-dependent leaves are built from has_* registers and XCR0.
val cpuid : (dword, dword) -> (dword, dword, dword, dword)
function cpuid(leaf, subleaf) = {
  let leaf_val : range(0, 4294967295) = unsigned(leaf);
  let sub_val : range(0, 4294967295) = unsigned(subleaf);

  match leaf_val {
    // Leaf 0: Vendor string + max basic leaf (1EH with AMX, whose leaves
    // 1DH and 1EH are valid only when MAX_LEAF reaches them).
    // We report "GenuineIntel" because system libraries (e.g. glibc)
    // select code paths based on the vendor string. Presenting as a
    // genuine Intel CPU ensures the same feature negotiation that would
    // happen on real hardware.
    0 => (if has_amx_tile then 0x0000001E else 0x00000016, 0x756E6547, 0x6C65746E, 0x49656E69),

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

      // EDX: baseline features (FPU, VME, DE, PSE, TSC, MSR, PAE, MCE, CX8,
      //       APIC, SEP, MTRR, PGE, MCA, CMOV, PAT, PSE36, CLFLUSH,
      //       MMX, FXSR, SSE, SSE2)
      let edx : dword = 0x078BFBFF;
      (eax, ebx, ecx, edx)
    },

    // Leaf 2: Cache/TLB descriptors
    2 => (0x76036301, 0x00F0B5FF, 0x00000000, 0x00C30000),

    // Leaf 4: Deterministic cache parameters — no more caches
    4 => (0x00000000, 0x00000000, 0x00000000, 0x00000000),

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
        if has_serialize  then edx = edx | 0x00004000;  // bit 14 (SERIALIZE)
        if has_avx512_fp16 then edx = edx | 0x00800000; // bit 23 (AVX512_FP16)
        if has_amx_bf16   then edx = edx | 0x00400000;  // bit 22 (AMX-BF16)
        if has_amx_tile   then edx = edx | 0x01000000;  // bit 24 (AMX-TILE)
        if has_amx_int8   then edx = edx | 0x02000000;  // bit 25 (AMX-INT8)
        // EAX: maximum sub-leaf; sub-leaf 1 exists once something is in it
        let max_sub : dword = if has_avx_vnni | has_avx512_bf16 then 0x00000001 else 0x00000000;
        (max_sub, ebx, ecx, edx)
      } else if sub_val == 1 then {
        var eax : dword = 0x00000000;
        if has_avx_vnni   then eax = eax | 0x00000010;  // bit 4 (AVX-VNNI)
        if has_avx512_bf16 then eax = eax | 0x00000020; // bit 5 (AVX512_BF16)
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
    2147483648 => (0x80000008, 0x00000000, 0x00000000, 0x00000000),

    // Leaf 0x80000001: Extended feature bits
    2147483649 => {
      // ECX: LAHF(0), conditionally AltMovCr8(4), LZCNT(5),
      // SSE4A(6), MisAlignSse(7) and PREFETCHW(8)
      var ecx : dword = 0x00000001;  // LAHF
      ecx[4] = bool_to_bit(altmovcr8_enabled());
      if has_lzcnt     then ecx = ecx | 0x00000020;  // bit 5
      if has_sse4a     then ecx = ecx | 0x00000040;  // bit 6 (AMD APM Vol.3 Appendix E)
      if has_misalignsse then ecx = ecx | 0x00000080;  // bit 7 (APM Vol.3 Appendix E)
      if has_prefetchw then ecx = ecx | 0x00000100;  // bit 8
      // SDM Vol. 1 Table 21-90 enumerates SYSCALL only in 64-bit
      // code. AMD also supports SYSCALL in compatibility mode.
      var edx : dword = 0x20100000;  // NX(20), LM(29)
      edx[27] = bool_to_bit(has_rdtscp);
      edx[11] = bool_to_bit(cur_mode == LongMode) | bool_to_bit(vendor == Vendor_AMD);
      (0x00000000, 0x00000000, ecx, edx)
    },

    // Leaves 0x80000002-0x80000004: Processor brand string "Sail x86-64 Emulator"
    2147483650 => (0x6C696153, 0x36387820, 0x2034362D, 0x6C756D45),
    2147483651 => (0x726F7461, 0x00000000, 0x00000000, 0x00000000),
    2147483652 => (0x00000000, 0x00000000, 0x00000000, 0x00000000),

    // Leaf 0x80000007: Advanced power management — invariant TSC (bit 8)
    2147483655 => (0x00000000, 0x00000000, 0x00000000, 0x00000100),

    // Leaf 0x80000008: Address sizes
    // EAX[7:0] = physical address bits (39), EAX[15:8] = virtual address bits
    // Virtual: 57 with LA57, 48 without
    // EBX[2] = RstrFpErrPtrs (has_rstr_fp_err_ptrs in regs.sail; reserved
    // in the SDM)
    2147483656 => {
      let virt_bits : dword = if has_la57 then 0x00003900 else 0x00003000;
      let ebx : dword = if has_rstr_fp_err_ptrs then 0x00000004 else 0x00000000;
      (virt_bits | 0x00000027, ebx, 0x00000000, 0x00000000)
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

// TPAUSE r32, <edx>, <eax> (66 0F AE /6, mod = 11) and UMWAIT r32, <edx>,
// <eax> (F2 0F AE /6, mod = 11) — SDM Vol.2B; CPUID.07H.00H:ECX.WAITPKG[5].
// The processor rests in the C0.1 or C0.2 state that bit 0 of the register
// selects until the TSC reaches EDX:EAX or, first, the limit the OS set in
// IA32_UMWAIT_CONTROL[31:2] (TSC quanta; 0 for no limit), and sets CF when
// the OS limit ended the wait; UMWAIT also wakes on a store to the UMONITOR
// range and does not rest at all when no monitor is armed.  The model does
// not idle: a wait ends at once.  "Other implementation-dependent events
// may also cause the processor to exit" (SDM Vol.2B UMWAIT p.4-739; TPAUSE
// lists NMI, SMI and the like, p.4-725) before the OS limit, so when the
// instruction would rest and the OS limit is the earlier deadline, CF is
// undefined; otherwise it is 0.  AF, PF, SF, ZF and OF are cleared.
val exec_tpause_umwait : (GPRRef, bool) -> unit
function exec_tpause_umwait(r, is_umwait) = {
  if ~(has_waitpkg) then raise_UD();
  let ctl : dword = v(32, r);
  if ctl[31..1] != zeros() then raise_GP0();
  if CR4[2] == 0b1 & cur_cpl != 0 then raise_GP0();
  let limit : qword = zero_extend(__rdmsr(0x000000E1)[31..2] @ 0b00);
  let tsc : qword = __rdtsc();
  let instr_deadline : qword = v(32, RDX) @ v(32, RAX);
  let rests : bool = ~(is_umwait) | umonitor_armed;
  let using_os_deadline : bool = limit != zeros() & (tsc + limit) <_u instr_deadline;
  CF = if rests & using_os_deadline then undefined else 0b0;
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
  if ~(has_waitpkg) then raise_UD();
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
// data breakpoint on writes has seen the access.  MOVDIR64B is #GP(0) "If
// address in destination (register) operand is not aligned to a 64-byte
// boundary" (SDM Vol.2B 4-52; APM Vol.3 MOVDIR64B: "The destination
// operand was not 64-byte aligned"), the offset; ENQCMD and ENQCMDS "If
// destination linear address is not aligned" (SDM Vol.2A 3-290, 3-293),
// the ES base added: `linear_aligned` selects the second.  The destination
// is not the ModR/M operand: a RIP-relative source's fixup in seg_linear
// must not move it.
val es_dest64_paddr : (Prefixes, GPRRef, bool) -> qword
function es_dest64_paddr(pfx, reg, linear_aligned) = {
  rip_rel_pending = false;
  let asz = get_address_size(pfx);
  let offset : qword = zero_extend(v(asz, reg));
  let dst : MemRef = struct { seg = ES, addr = offset };
  let lin : qword = seg_linear_write(dst, 64);
  let aligned : bits(6) = if linear_aligned then lin[5..0] else offset[5..0];
  if aligned != 0b000000 then raise_GP0();
  note_data_access(lin, 64, true);
  translate_addr(lin, PT_Write)
}

// MOVDIR64B r16/r32/r64, m512 (66 0F 38 F8 /r), mod != 11 — SDM Vol.2B;
// CPUID.07H.00H:ECX.MOVDIR64B[28].  It reads 64 bytes from the source, an
// ordinary load that need not be aligned, and writes them to the
// destination with one 64-byte direct store: "MOVDIR64B first reads
// 64-bytes from the source memory address.  It then performs a 64-byte
// direct-store operation to the destination address" (SDM Vol.2B 4-51),
// so a fault on the source comes before one of the store (a non-canonical
// or unmapped destination).  The exception lists give no order between a
// source fault and a misaligned destination, nor between that and the
// destination's translation; the model checks the alignment with the
// store, after the source is read and before the translation.
val exec_movdir64b : Prefixes -> unit
function exec_movdir64b(pfx) = {
  if ~(has_movdir64b) then raise_UD();
  let (reg, src) = fetch_modrm(pfx);
  let data : zmmword = rm_mem(src);
  phys_write(es_dest64_paddr(pfx, reg, false), data)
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
val exec_enqcmd : (Prefixes, bool) -> unit
function exec_enqcmd(pfx, supervisor) = {
  if ~(has_enqcmd) then raise_UD();
  let (reg, src) = fetch_modrm(pfx);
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
  let _command : zmmword =
    if supervisor then data
    else data[511..32] @ 0b000000000000 @ IA32_PASID[19..0];
  let _ = es_dest64_paddr(pfx, reg, true);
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
// The manuals define them in different modes.  The SDM defines SYSCALL and
// SYSRET in 64-bit mode only ("not recognized" elsewhere, #UD) and SYSENTER
// and SYSEXIT in every protected mode; the APM defines SYSCALL and SYSRET
// in every mode and SYSENTER and SYSEXIT outside long mode only (#UD in
// it). SYSRET recognition follows the vendor. The other instructions
// execute wherever a manual defines them. Where both define an instruction
// but give different values, the emulator takes the SDM value by default.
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

// SYSCALL in system mode, after the IA32_EFER.SCE check both manuals make
// first.  In IA-32e mode, the APM's SYSCALL_LONG_MODE (Vol.3 SYSCALL
// p.486): RCX := the next RIP, R11 := RFLAGS, RFLAGS &= ~SFMASK, CS and SS
// from STAR[47:32] with fixed 64-bit code and stack at CPL 0, and RIP :=
// LSTAR from 64-bit mode and CSTAR from compatibility mode ("temp_RIP.q =
// MSR_CSTAR", "Always switch to 64-bit mode in long mode").  The SDM's
// SYSCALL is the 64-bit-mode part of it (Vol.2B SYSCALL 4-698: "IF
// IA32_EFER.LMA = 0 OR CS.L = 0 ... THEN #UD").  Outside IA-32e mode, the
// APM's SYSCALL_LEGACY_MODE (p.487), in real, virtual-8086 and protected
// mode alike ("There are no permission checks based on the CPL, real
// mode, or virtual-8086 mode", p.484): "RCX.d = next_RIP; temp_RIP.d =
// MSR_STAR.EIP; CS.sel = MSR_STAR.SYSCALL_CS AND 0xFFFC; CS.attr = 32-bit
// code,dpl0 ... SS.sel = MSR_STAR.SYSCALL_CS + 8; SS.attr = 32-bit
// stack,dpl0 ... RFLAGS.VM,IF,RF=0; CPL = 0", with no R11 or SFMASK.
// RF is clear here already (the fetch clears it), as both leave it.
val exec_syscall : unit -> unit
function exec_syscall() = {
  let star : qword = __rdmsr(0xC0000081);
  let flags = read_rflags();
  write_segreg(CS, star[47..32] & 0xFFFC);
  write_segreg(SS, star[47..32] + 0x0008);
  SegCache[SS] = fast_call_stack(0);
  cur_cpl = 0;
  if EFER[10] == 0b1 then {
    v(RCX) = decode_pos;
    // RF in the saved RFLAGS, where the manuals differ: "R11 := RFLAGS"
    // (SDM, 4-699), "R11.q = RFLAGS // with rf cleared" (APM, p.486).  (The
    // model's fetch clears RF before the instruction executes, so it is 0
    // in `flags`.)
    v(R11) = if (undefined : bool) then flags & ~(0x0000000000010000) else flags;
    let fmask : qword = __rdmsr(0xC0000084);
    write_rflags(flags & ~(fmask));
    if fmask[19] == bitone then VIF = bitzero;
    if fmask[20] == bitone then VIP = bitzero;
    let target : qword = __rdmsr(if cur_mode == LongMode then 0xC0000082 else 0xC0000083);
    SegCache[CS] = fast_call_code(0, true);
    cur_mode = LongMode;
    next_rip = Some(target)
  } else {
    v(32, RCX) = decode_pos[31..0];
    IF_flag = bitzero;
    SegCache[CS] = fast_call_code(0, false);
    if cur_mode == Virtual8086Mode then cur_mode = ProtectedMode;
    next_rip = Some(zero_extend(star[31..0]))
  }
}

// SYSRET.  The SDM (Vol.2B SYSRET 4-709) has #UD unless in 64-bit mode
// with IA32_EFER.SCE = 1, then "IF (CPL ≠ 0) THEN #GP(0)".  The APM (Vol.3
// SYSRET pp.493-495) has #UD for SCE = 0, then "IF ((!PROTECTED_MODE) ||
// (CPL != 0)) EXCEPTION [#GP(0)]", and executes SYSRET_64BIT_MODE in
// 64-bit mode and SYSRET_NON_64BIT_MODE in legacy protected and
// compatibility mode. Intel checks the mode before the privilege level,
// so SYSRET in compatibility mode at CPL 3 gives #UD on Intel and
// #GP(0) on AMD.
val exec_sysret : Prefixes -> unit
function exec_sysret(pfx) = {
  if EFER[0] != 0b1 | (vendor == Vendor_Intel & cur_mode != LongMode) then raise_UD();
  if cur_mode == RealMode | cur_mode == Virtual8086Mode | cur_cpl != 0 then raise_GP0();
  let star : qword = __rdmsr(0xC0000081);
  let sysret_cs : word = star[63..48];
  if cur_mode == LongMode then {
    // With a 64-bit operand size RIP := RCX, else RIP := ECX.  The SDM
    // checks RCX first, "IF (RCX is not canonical) THEN #GP(0)"; the APM
    // does not ("temp_RIP.q = RCX", p.494), and its processor returns to
    // CPL 3 and faults on the fetch there: "Attempting to execute code
    // ... at a non-canonical RIP" is #GP(0) (Vol.2 §8.2.14, Table 8-6,
    // p.256).  The model follows the APM, the fetch raising the #GP.
    let new_rip : qword = if pfx.rex_w then v(RCX) else zero_extend(v(32, RCX));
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
    // SS, where the manuals differ.  The SDM forces the RPL to 3 and loads
    // fixed values: "SS.Selector := (IA32_STAR[63:48]+8) OR 3; ... SS.Base
    // := 0; SS.Limit := FFFFFH; SS.Type := 3; SS.S := 1; SS.DPL := 3; SS.P
    // := 1; SS.B := 1; SS.G := 1".  The APM loads the selector alone,
    // "SS.sel = MSR_STAR.SYSRET_CS + 8 // SS selector is changed, // SS
    // base, limit, attributes unchanged" (p.494), "and its RPL is not
    // forced to 3" (p.492).
    let apm_ss : bool = undefined;
    write_segreg(SS, if apm_ss then sysret_cs + 0x0008 else (sysret_cs + 0x0008) | 0x0003);
    if ~(apm_ss) then SegCache[SS] = fast_call_stack(3);
    cur_cpl = 3;
    set_mode(if pfx.rex_w then LongMode else CompatibilityMode);
    next_rip = Some(new_rip)
  } else {
    // SYSRET_NON_64BIT_MODE (APM p.494): "CS.sel = MSR_STAR.SYSRET_CS OR 3
    // ... CS.attr = 32-bit code,dpl3; temp_RIP.d = RCX; SS.sel =
    // MSR_STAR.SYSRET_CS + 8 // SS selector is changed. // SS base, limit,
    // attributes unchanged.  RFLAGS.IF = 1; CPL = 3".
    write_segreg(CS, sysret_cs | 0x0003);
    SegCache[CS] = fast_call_code(3, false);
    write_segreg(SS, sysret_cs + 0x0008);
    IF_flag = bitone;
    cur_cpl = 3;
    next_rip = Some(zero_extend(v(32, RCX)))
  }
}

// SYSENTER.  SDM Vol.2B SYSENTER (4-702): "IF CR0.PE = 0 OR (...
// IA32_SYSENTER_CS[15:2] = 0) THEN #GP(0)", then "RFLAGS.VM := 0;
// RFLAGS.IF := 0", RSP := IA32_SYSENTER_ESP and RIP := IA32_SYSENTER_EIP
// (bits 31:0 outside IA-32e mode), CS := IA32_SYSENTER_CS[15:0] AND FFFCH
// and SS := CS + 8 with fixed code and stack at CPL 0, and 64-bit mode in
// IA-32e mode ("When executed in IA-32e mode, the SYSENTER instruction
// transitions the logical processor to 64-bit mode; otherwise, the logical
// processor remains in protected mode", 4-701).  The APM gives the same
// outside long mode (Vol.3 SYSENTER pp.488-489: "If SYSENTER is used in
// real mode, a #GP is raised", #GP if "MSR_SYSENTER_CS was a null
// selector", VM and IF cleared) and makes SYSENTER #UD in long mode ("An
// invalid-opcode exception occurs if this instruction is used in long
// mode"), where the model executes the SDM's.
val exec_sysenter : unit -> unit
function exec_sysenter() = {
  let sysenter_cs : qword = __rdmsr(0x00000174);
  if CR0[0] == 0b0 | sysenter_cs[15..2] == zeros() then raise_GP0();
  let ia32e : bool = EFER[10] == 0b1;
  // The selectors outside long mode, where the manuals differ: the SDM
  // forces the RPL to 0, "CS.Selector := IA32_SYSENTER_CS[15:0] AND FFFCH"
  // and "SS.Selector := CS.Selector + 8"; the APM takes "MSR_SYSENTER_CS:
  // Contains the CS selector of the called procedure.  The SS selector is
  // set to MSR_SYSENTER_CS + 8" (p.488).
  let cs_sel : word = if ~(ia32e) & (undefined : bool) then sysenter_cs[15..0]
                      else sysenter_cs[15..0] & 0xFFFC;
  write_segreg(CS, cs_sel);
  SegCache[CS] = fast_call_code(0, ia32e);
  write_segreg(SS, cs_sel + 0x0008);
  SegCache[SS] = fast_call_stack(0);
  cur_cpl = 0;
  // Leaving virtual-8086 mode clears VM.
  cur_mode = if ia32e then LongMode else ProtectedMode;
  IF_flag = 0b0;
  let sysenter_esp : qword = __rdmsr(0x00000175);
  let sysenter_eip : qword = __rdmsr(0x00000176);
  v(RSP) = if ia32e then sysenter_esp else zero_extend(sysenter_esp[31..0]);
  next_rip = Some(if ia32e then sysenter_eip else zero_extend(sysenter_eip[31..0]))
}

// SYSEXIT.  SDM Vol.2B SYSEXIT (4-706): "IF IA32_SYSENTER_CS[15:2] = 0 OR
// CR0.PE = 0 OR CPL ≠ 0 THEN #GP(0)", which in virtual-8086 mode, at CPL
// 3, is "#GP(0) The SYSEXIT instruction is not recognized in virtual-8086
// mode" (4-707); with a 64-bit operand size also "If RCX or RDX contains a
// non-canonical address" (64-Bit Mode Exceptions).  Then RSP := RCX and
// RIP := RDX (ECX and EDX without REX.W), CS := IA32_SYSENTER_CS + 32 (64-
// bit operand size) or + 16, RPL forced to 3, and SS := CS + 8, with fixed
// code and stack at CPL 3; 64-bit mode with REX.W, else compatibility mode
// in IA-32e mode and protected mode outside it.  The APM's exception table
// (Vol.3 SYSEXIT p.491) has the same #GP cases outside long mode ("This
// instruction is only recognized in protected mode" for real and
// virtual-8086 mode, "CPL was not 0", "MSR_SYSENTER_CS was a null
// selector") and #UD in long mode, where the model executes the SDM's.
//
// The SDM's 64-bit-mode list has "#GP(0) If IA32_SYSENTER_CS = 0" where
// its Operation section has bits 15:2: for IA32_SYSENTER_CS from 1 to 3 in
// 64-bit mode the SDM gives both a #GP(0) and the return.  The model
// follows the Operation section, the instruction's definition.
val exec_sysexit : Prefixes -> unit
function exec_sysexit(pfx) = {
  let sysenter_cs : qword = __rdmsr(0x00000174);
  if sysenter_cs[15..2] == zeros() | CR0[0] == 0b0 | cur_cpl != 0 then raise_GP0();
  if pfx.rex_w & ~(is_canonical_linear(v(64, RCX)) & is_canonical_linear(v(64, RDX))) then raise_GP0();
  // The selectors outside long mode, where the manuals differ: the SDM
  // forces the RPL to 3, "CS.Selector := CS.Selector OR 3" and
  // "SS.Selector := CS.Selector + 8"; the APM gives them as "MSR
  // SYSENTER_CS+16" and "MSR SYSENTER_CS+24" (p.490).
  let base : word = sysenter_cs[15..0] + (if pfx.rex_w then 0x0020 else 0x0010);
  let cs_sel : word = if EFER[10] == 0b0 & (undefined : bool) then base else base | 0x0003;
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
  // Group 6, LAR and LSL all require protected or IA-32e mode.
  // Reject these encodings before accessing a selector or descriptor.
  if (cur_mode == RealMode | cur_mode == Virtual8086Mode)
      & (op == 0 | op == 2 | op == 3) then raise_UD();
  match op {
    // 0F 00: Group 6 (SLDT, STR, LLDT, LTR, VERR, VERW)
    0 => {
      let modrm = fetch(1);
      let reg_field : range(0, 7) = unsigned(modrm[5..3]);
      match reg_field {
        // 0F 00 /0: SLDT r/m16 — Store LDTR
        0 => {
          let dest = modrm_rm(modrm, pfx);
          match dest {
            RM_reg(r) => v(r) = LDTR,
            RM_mem(m) => v(m) = LDTR,
          }
        },

        // 0F 00 /1: STR r/m16 — Store Task Register
        1 => {
          let dest = modrm_rm(modrm, pfx);
          match dest {
            RM_reg(r) => v(r) = TR,
            RM_mem(m) => v(m) = TR,
          }
        },

        // 0F 00 /2: LLDT r/m16 — Load LDT Register (requires CPL=0)
        2 => {
          if cur_cpl != 0 then raise_GP0();
          let src = modrm_rm(modrm, pfx);
          let sel : word = v(src);
          if sel[15..2] == zeros() then {
            LDTR = sel;
            LDTR_valid = false
          } else {
            let err = selector_error_code(sel);
            let off : qword = zero_extend(sel & 0xFFF8);
            let size : int = if EFER[10] == 0b1 then 16 else 8;
            if sel[2] == 0b1 | unsigned(off) + size - 1 > unsigned(GDTR_limit) then raise_GP(err);
            let lo : dword = read_mem_implicit(GDTR_base + off);
            let hi : dword = read_mem_implicit(GDTR_base + off + 4);
            let desc = parse_seg_descriptor(lo, hi);
            if desc.seg_s == 0b1 | desc.seg_type != 0x2 then raise_GP(err);
            if desc.seg_present == 0b0 then throw Fault(EXN_NP, err);
            var base = desc.seg_base;
            if EFER[10] == 0b1 then {
              let upper : dword = read_mem_implicit(GDTR_base + off + 8);
              base = upper @ base[31..0]
            };
            LDTR = sel;
            LDTR_base = base;
            LDTR_limit = desc.seg_limit;
            LDTR_valid = true
          }
        },

        // 0F 00 /3: LTR r/m16 — Load Task Register (SDM Vol.2A LTR)
        3 => {
          if cur_cpl != 0 then raise_GP0();
          let src = modrm_rm(modrm, pfx);
          let sel : word = v(src);
          // Operation: a null selector is #GP(0); an LDT selector or an
          // index beyond the GDT limit is #GP(selector), before the
          // descriptor is read.  In 64-bit mode the TSS descriptor is
          // 16 bytes.
          if (sel & 0xFFFC) == zeros() then raise_GP0();
          let err : dword = selector_error_code(sel);
          if sel[2] == 0b1 then raise_GP(err);
          let desc_off : qword = zero_extend(sel & 0xFFF8);
          let desc_size : int = if cur_mode == LongMode then 16 else 8;
          if unsigned(desc_off) + desc_size - 1 > unsigned(GDTR_limit) then raise_GP(err);
          // Implicit supervisor reads of the descriptor.
          let desc_addr : qword = GDTR_base + desc_off;
          let desc_lo : dword = read_mem_implicit(desc_addr);
          let desc_hi : dword = read_mem_implicit(desc_addr + 4);
          // An available TSS is a system descriptor (S = 0) of type 1001B
          // (32/64-bit) or, in protected mode only, 0001B (16-bit); a
          // busy TSS or any other descriptor is #GP(selector), and a
          // descriptor that is not present is #NP(selector).
          let typ : bits(4) = desc_hi[11..8];
          let available_tss : bool =
            desc_hi[12] == 0b0 & (typ == 0x9 | (typ == 0x1 & cur_mode == ProtectedMode));
          if ~(available_tss) then raise_GP(err);
          if desc_hi[15] == 0b0 then throw Fault(EXN_NP, err);
          // Base = desc[63:56] @ desc[39:32] @ desc[31:16], extended by the
          // upper 8 bytes in 64-bit mode, whose type field must be zero.
          var base : qword = zero_extend(desc_hi[31..24] @ desc_hi[7..0] @ desc_lo[31..16]);
          if cur_mode == LongMode then {
            let ext_lo : dword = read_mem_implicit(desc_addr + 8);
            let ext_hi : dword = read_mem_implicit(desc_addr + 12);
            if ext_hi[12..8] != 0b00000 then raise_GP(err);
            base = ext_lo @ base[31..0]
          };
          // Limit = desc[51:48] @ desc[15:0] (with granularity)
          let raw_limit : bits(20) = desc_hi[19..16] @ desc_lo[15..0];
          let limit : dword = if desc_hi[23] == 0b1 then zero_extend(raw_limit) @ 0xFFF
                              else zero_extend(raw_limit);
          // TSSsegmentDescriptor(busy) := 1: type bit 1 of the descriptor in
          // memory, then the task register itself.
          write_mem_linear(desc_addr + 4, desc_hi | 0x00000200);
          TR = sel;
          TR_base = base;
          TR_limit = limit;
          TR_type = typ | 0x2
        },

        // 0F 00 /4: VERR r/m16 — Verify segment readable, set ZF
        4 => {
          let src = modrm_rm(modrm, pfx);
          let selector : word = v(src);
          if (selector & 0xFFFC) == zeros() then {
            ZF = 0b0
          } else {
            let desc_addr = descriptor_address(selector);
            if ~(descriptor_in_bounds(selector)) then {
              ZF = 0b0
            } else {
              let desc_hi : dword = read_mem_implicit(desc_addr + 4);
              let present : bit = desc_hi[15];
              let s_bit : bit = desc_hi[12];
              // Readable: data segments always readable; code readable if R bit set
              let is_code : bit = desc_hi[11];
              let readable : bit = desc_hi[9] | ~(is_code);
              if present == 0b0 | s_bit == 0b0 | readable == 0b0
                | ~(desc_privilege_ok(desc_hi, selector)) then {
                ZF = 0b0
              } else {
                ZF = 0b1
              }
            }
          }
        },

        // 0F 00 /5: VERW r/m16 — Verify segment writable, set ZF
        5 => {
          let src = modrm_rm(modrm, pfx);
          let selector : word = v(src);
          if (selector & 0xFFFC) == zeros() then {
            ZF = 0b0
          } else {
            let desc_addr = descriptor_address(selector);
            if ~(descriptor_in_bounds(selector)) then {
              ZF = 0b0
            } else {
              let desc_hi : dword = read_mem_implicit(desc_addr + 4);
              let present : bit = desc_hi[15];
              let s_bit : bit = desc_hi[12];
              let is_code : bit = desc_hi[11];
              // Writable: only data segments with W bit set
              let writable : bit = desc_hi[9] & ~(is_code);
              if present == 0b0 | s_bit == 0b0 | writable == 0b0
                | ~(desc_privilege_ok(desc_hi, selector)) then {
                ZF = 0b0
              } else {
                ZF = 0b1
              }
            }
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
          check_xsave_enabled(true);
          let ecx_val : dword = v(RCX);
          if ecx_val == 0x00000000 | (ecx_val == 0x00000001 & has_xgetbv1) then {
            var xcr : qword = XCR0;
            if ecx_val == 0x00000001 then {
              xcr = XCR0 & xinuse();
              xcr[1] = xcr[1] | (XCR0[1] & is_ne(__stmxcsr(), 0x00001F80))
            };
            v(RAX) = xcr[31..0];
            v(RDX) = xcr[63..32]
          } else {
            raise_GP0()
          }
        },

        // 0F 01 CA: CLAC — Clear AC flag (SMAP). Intel reserves F2 and F3
        // for ERETS and ERETU, both #UD with FRED disabled. AMD ignores
        // these prefixes on CLAC (APM Vol.3 Table A-8, 0F 01 /1).
        // CLAC and STAC are #UD "If the CPL > 0", "If
        // CPUID.07H.00H:EBX.SMAP[20] = 0", and in virtual-8086 mode, "not
        // recognized" there (SDM Vol.2A CLAC 3-139, Vol.2B STAC 4-670); the
        // APM has the same three (Vol.3 CLAC p.381, STAC p.477: "Instruction
        // not supported by CPUID", "Instruction is not supported in virtual
        // mode", "CPL was not 0").
        202 => {
          if vendor == Vendor_Intel & (pfx.has_rep | pfx.has_repne) then raise_UD();
          if ~(has_smap) | cur_mode == Virtual8086Mode | cur_cpl != 0 then raise_UD();
          AC_flag = 0b0
        },

        // 0F 01 CB: STAC — Set AC flag (SMAP)
        203 => {
          if ~(has_smap) | cur_mode == Virtual8086Mode | cur_cpl != 0 then raise_UD();
          AC_flag = 0b1
        },

        // NP 0F 01 E8: SERIALIZE has no further effect in a sequential
        // interpreter. F2 and F3 select XSUSLDTRK and SETSSBSY, neither
        // of which the model implements.
        232 => {
          if ~(has_serialize) | pfx.has_opsize | pfx.has_repne | pfx.has_rep then raise_UD()
        },

        // 0F 01 EE: RDPKRU — Read Protection Key Rights (ECX must be 0)
        // Returns PKRU in EAX, 0 in EDX.  We don't implement PKU, so
        // return 0 (all access allowed).  F3 0F 01 EE is CLUI (SDM
        // Vol.2A: "#UD if CPUID.07H.00H:EDX.UINTR[5] = 0"), not implemented.
        238 => {
          if pfx.has_rep then raise_UD();
          v(RAX) = 0x00000000;
          v(RDX) = 0x00000000
        },

        // 0F 01 EF: WRPKRU — Write Protection Key Rights (NOP, no PKU).
        // F3 0F 01 EF is STUI (UINTR), not implemented: #UD.
        239 => {
          if pfx.has_rep then raise_UD()
        },

        // 0F 01 F9: RDTSCP — Read TSC and IA32_TSC_AUX
        // SDM: #GP(0) if CR4.TSD (bit 2) = 1 and CPL > 0
        249 => {
          if ~(has_rdtscp & vmx_rdtscp_enabled()) then raise_UD();
          if CR4[2] == 0b1 & cur_cpl != 0 then raise_GP0();
          vmx_exit_if_rdtscp();
          let tsc = __rdtsc();
          // Clear all high halves, including in compatibility mode
          // (SDM Vol. 2B p. 4-561).
          v(RAX) = zero_extend(64, tsc[31..0]);
          v(RDX) = zero_extend(64, tsc[63..32]);
          v(RCX) = zero_extend(64, __rdmsr(0xC0000103)[31..0])
        },

        // 0F 01 C1: VMCALL (SDM Vol.3C §31.2.6)
        193 => exec_vmcall(),

        // 0F 01 C2: VMLAUNCH (SDM Vol.3C §31.2.7)
        194 => exec_vmlaunch(),

        // 0F 01 C3: VMRESUME (SDM Vol.3C §31.2.7)
        195 => exec_vmresume(),

        // 0F 01 C4: VMXOFF (SDM Vol.3C §31.2.2)
        196 => {
          vmx_exit_vmx_insn(VMEXIT_VMXOFF);
          exec_vmxoff()
        },

        // 0F 01 F8: SWAPGS, in 64-bit mode at CPL 0: "IF CS.L ≠ 1 (* Not
        // in 64-Bit Mode *) ... THEN #UD; FI; IF CPL ≠ 0 THEN #GP(0)" (SDM
        // Vol.2B SWAPGS 4-696); "Executing SWAPGS in any other mode
        // generates an undefined opcode exception" (APM Vol.3 SWAPGS p.482).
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
            // 0F 01 /0: SGDT m — Store GDTR (memory only)
            // Non-64-bit: 6 bytes (2 limit + 4 base).
            // 64-bit: 10 bytes (2 limit + 8 base). SDM Vol.2A LGDT/LIDT.
            0 => match dest {
              RM_mem(m) => {
                if cur_mode == LongMode then
                  write_mem(80, m, GDTR_base @ GDTR_limit)
                else
                  write_mem(48, m, GDTR_base[31..0] @ GDTR_limit)
              },
              RM_reg(_) => raise_UD(),
            },

            // 0F 01 /1: SIDT m — Store IDTR (memory only)
            1 => match dest {
              RM_mem(m) => {
                if cur_mode == LongMode then
                  write_mem(80, m, IDTR_base @ IDTR_limit)
                else
                  write_mem(48, m, IDTR_base[31..0] @ IDTR_limit)
              },
              RM_reg(_) => raise_UD(),
            },

            // 0F 01 /2: LGDT m — Load GDTR (memory only, requires CPL=0)
            // SDM Vol.2A §LGDT Operation:
            //   16: Limit := SRC[0:15]; Base := SRC[16:47] AND 00FFFFFFH;
            //   32: Limit := SRC[0:15]; Base := SRC[16:47];
            //   64: Limit := SRC[0:15]; Base := SRC[16:79];
            // 16 and 32 both read 6 bytes (2 limit + 4 base); 16
            // masks the base to 24 bits. 64 reads 10 bytes (2 + 8).
            // In 64-bit mode, the operand size is forced to 64-bit
            // regardless of REX.W (SDM: "In 64-bit mode, the instruction's
            // operand size is fixed at 8+2 bytes").
            2 => {
              match dest {
                RM_mem(m) => {
                  if cur_cpl != 0 then raise_GP0();
                  if cur_mode == LongMode then {
                    let d : bits(80) = read_mem(m);
                    GDTR_base = d[79..16];
                    GDTR_limit = d[15..0]
                  } else {
                    let d : bits(48) = read_mem(m);
                    GDTR_base = if opsize(pfx) == 16
                      then zero_extend(d[39..16])
                      else zero_extend(d[47..16]);
                    GDTR_limit = d[15..0]
                  }
                },
                RM_reg(_) => raise_UD(),
              }
            },

            // 0F 01 /3: LIDT m — Load IDTR (memory only, requires CPL=0)
            // Same operand-size semantics as LGDT.
            3 => {
              match dest {
                RM_mem(m) => {
                  if cur_cpl != 0 then raise_GP0();
                  if cur_mode == LongMode then {
                    let d : bits(80) = read_mem(m);
                    IDTR_base = d[79..16];
                    IDTR_limit = d[15..0]
                  } else {
                    let d : bits(48) = read_mem(m);
                    IDTR_base = if opsize(pfx) == 16
                      then zero_extend(d[39..16])
                      else zero_extend(d[47..16]);
                    IDTR_limit = d[15..0]
                  }
                },
                RM_reg(_) => raise_UD(),
              }
            },

            // 0F 01 /4: SMSW r/m16 — Store Machine Status Word
            // No privilege check required (accessible from any CPL).
            // SDM: stores low 16 bits of CR0 to r/m16. With 32-bit
            // register operand, stores low 32 bits; with 64-bit, all 64.
            // Outside 64-bit mode "when the destination operand is a
            // 32-bit register, the low-order 16 bits of register CR0 are
            // copied into the low-order 16 bits of the register and the
            // high-order 16 bits are undefined" (SDM Vol.2B SMSW p.4-658),
            // where the APM stores "the low 32 bits of CR0" (Vol.3 SMSW
            // p.476).
            4 => match dest {
              RM_reg(r) => {
                let os = opsize(pfx);
                if os == 32 & cur_mode != LongMode then
                  v(r) = (undefined : word) @ CR0[15..0]
                else
                  v(r) = CR0[(os - 1) .. 0]
              },
              RM_mem(m) => v(m) = CR0[15..0],
            },

            // 0F 01 /6: LMSW r/m16 — Load Machine Status Word (requires CPL=0)
            6 => {
              if cur_cpl != 0 then raise_GP0();
              let msw : word = v(dest);
              // LMSW sets low 4 bits of CR0; only PE (bit 0) is sticky
              // (cannot clear PE once set). MP/EM/TS are freely assignable.
              var new_cr0 = CR0;
              new_cr0[3..1] = msw[3..1];
              new_cr0[0] = msw[0] | CR0[0];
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
                  if is_canonical_linear(linear) then __tlb_flush()
                },
                RM_reg(_) => raise_UD(),
              }
            },
            _ => raise_UD(),
          }
        },
      }
    },

    // 0F 02: LAR r, r/m16 — Load Access Rights Byte
    // Reads descriptor from GDT, validates type and privilege, loads access rights.
    2 => {
      let os = opsize(pfx);
      let (reg, src) = fetch_modrm(pfx);
      let selector : word = v(src);
      if (selector & 0xFFFC) == zeros() then {
        ZF = 0b0
      } else {
        let desc_addr = descriptor_address(selector);
        if ~(descriptor_in_bounds(selector)) then {
          ZF = 0b0
        } else {
          let desc_hi : dword = read_mem_implicit(desc_addr + 4);
          if ~(lar_type_valid_64(desc_hi)) | ~(desc_privilege_ok(desc_hi, selector)) then {
            ZF = 0b0
          } else {
            let ar : qword = zero_extend(zero_extend(desc_hi[23..0]) & 0x00FFFF00 : dword);
            v(reg) = ar[(os - 1) .. 0];
            ZF = 0b1
          }
        }
      }
    },

    // 0F 03: LSL r, r/m16 — Load Segment Limit
    // Reads descriptor from GDT, validates type and privilege, loads segment limit.
    3 => {
      let os = opsize(pfx);
      let (reg, src) = fetch_modrm(pfx);
      let selector : word = v(src);
      if (selector & 0xFFFC) == zeros() then {
        ZF = 0b0
      } else {
        let desc_addr = descriptor_address(selector);
        if ~(descriptor_in_bounds(selector)) then {
          ZF = 0b0
        } else {
          let desc_lo : dword = read_mem_implicit(desc_addr);
          let desc_hi : dword = read_mem_implicit(desc_addr + 4);
          if ~(lsl_type_valid_64(desc_hi)) | ~(desc_privilege_ok(desc_hi, selector)) then {
            ZF = 0b0
          } else {
            let limit_lo : word = desc_lo[15..0];
            let limit_hi : bits(4) = desc_hi[19..16];
            let granularity : bit = desc_hi[23];
            let limit : dword = zero_extend(limit_hi @ limit_lo);
            let fl_ext : qword = zero_extend(if granularity == 0b1
              then (limit << 12) | 0x00000FFF
              else limit);
            v(reg) = fl_ext[(os - 1) .. 0];
            ZF = 0b1
          }
        }
      }
    },

    // 0F 05: SYSCALL.  #UD if IA32_EFER.SCE = 0, in either manual and
    // whatever the mode (SDM Vol.2B SYSCALL 4-699; APM Vol.3 SYSCALL
    // p.486); then exec_syscall.
    5 => {
      if EFER[0] != 0b1 then raise_UD();
      if system_mode then exec_syscall()
      else __syscall(RIP, read_rflags())
    },

    // 0F 06: CLTS — Clear TS flag in CR0 (requires CPL=0)
    6 => {
      if cur_cpl != 0 then raise_GP0();
      CR0[3] = 0b0  // TS = bit 3
    },

    // 0F 07: SYSRET (exec_sysret)
    7 => exec_sysret(pfx),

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
      let cr_val = read_system_gpr(rm_idx);
      vmx_exit_if_cr_write(cr_idx, cr_val);
      match cr_idx {
        0 => {
          // SDM Vol.2B MOV to CR: setting a reserved bit in CR0[63:32] is
          // #GP(0), setting one in CR0[31:0] is ignored.  Reserved: all but
          // PE MP EM TS ET NE (5:0), WP (16), AM (18), NW CD PG (31:29).
          if cr_val[63..32] != zeros() then raise_GP0();
          let cr_val : qword = cr_val & 0x00000000E005003F;
          // #GP(0) on invalid combinations: PG = 1 with PE = 0, or CD = 0
          // with NW = 1; and in 64-bit mode on clearing PG.
          if cr_val[31] == 0b1 & cr_val[0] == 0b0 then raise_GP0();
          if cr_val[29] == 0b1 & cr_val[30] == 0b0 then raise_GP0();
          if cur_mode == LongMode & cr_val[31] == 0b0 then raise_GP0();
          CR0 = cr_val;
          // EFER.LMA = EFER.LME & CR0.PG (SDM Vol.3 §4.1.1)
          let lme = EFER[8];
          let pg  = cr_val[31];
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
        3 => { CR3 = cr_val; __tlb_flush() },
        4 => {
          // SDM Vol.2B MOV to CR: #GP(0) on setting a reserved bit in CR4.
          // Vol.3A §2.5 defines bits 14:0, 25:16, 27, 28 and 32; the rest
          // (15, 26, 31:29, 63:33) are reserved.
          if (cr_val & 0xFFFFFFFEE4008000) != zeros() then raise_GP0();
          // #GP(0) on leaving IA-32e mode by clearing CR4.PAE
          if EFER[10] == 0b1 & cr_val[5] == 0b0 then raise_GP0();
          // SDM: #GP(0) if changing CR4.LA57 (bit 12) while paging is enabled
          if CR0[31] == 0b1 & cr_val[12] != CR4[12] then raise_GP0();
          CR4 = cr_val
        },
        8 => {
          // SDM Vol.2B MOV to CR: #GP(0) on setting a reserved bit in CR8;
          // only the TPR field, bits 3:0, is defined (Vol.3A §2.5).
          if cr_val[63..4] != zeros() then raise_GP0();
          CR8 = cr_val[3..0];
          __write_cr8(CR8)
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
      let writable = 0x000000000000E00F | (dr6_writable_extra & 0x0000000000010800);
      let status = (dr_val & writable) | (0x00000000FFFF0FF0 & ~(writable));
      match dr_idx {
        0 => DR0 = dr_val,
        1 => DR1 = dr_val,
        2 => DR2 = dr_val,
        3 => DR3 = dr_val,
        4 => DR6 = status,  // alias when CR4.DE=0
        5 => DR7 = (dr_val & 0x00000000FFFF2BFF) | 0x0000000000000400,  // alias when CR4.DE=0
        6 => DR6 = status,
        7 => DR7 = (dr_val & 0x00000000FFFF2BFF) | 0x0000000000000400,
      };
      finish_system_register_move()
    },

    // 0F 30: WRMSR — Write MSR (requires CPL=0)
    48 => {
      if cur_cpl != 0 then raise_GP0();
      vmx_exit_if_wrmsr();
      let ecx : dword = v(RCX);
      let msr_val : qword = v(32, RDX) @ v(32, RAX);

      // Handle EFER specially since it has a Sail register
      if ecx == 0xC0000080 then {
        EFER = msr_val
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
        if ~(has_xsaves) then raise_GP0();
        if msr_val != zeros() then raise_GP0()
      } else if ecx == 0x000000E1 then {
        // IA32_UMWAIT_CONTROL (0xE1, SDM Vol.2B TPAUSE/UMWAIT): the OS
        // limit on a wait in bits 31:2 and the C0.2 disable in bit 0; bit
        // 1 and bits 63:32 are reserved.  Exists with WAITPKG.
        if ~(has_waitpkg) then raise_GP0();
        if msr_val[63..32] != zeros() | msr_val[1] == bitone then raise_GP0();
        __wrmsr(ecx, msr_val)
      } else if ecx == 0x000001C4 | ecx == 0x000001C5 then {
        // IA32_XFD (1C4H) and IA32_XFD_ERR (1C5H), SDM Vol.1 §13.14
        // p.13-27: exist with XFD (CPUID.0DH.01H:EAX[4]); "Bit i of either
        // MSR can be set to 1 only if CPUID.0DH.i:ECX[2] is enumerated as
        // 1", and WRMSR of another bit is #GP.
        if ~(has_xfd) then raise_GP0();
        if (msr_val & ~(xfd_supported())) != zeros() then raise_GP0();
        if ecx == 0x000001C4 then IA32_XFD = msr_val else IA32_XFD_ERR = msr_val
      } else if ecx == 0x00000D93 then {
        // IA32_PASID (D93H): exists with ENQCMD; bits 19:0 (PASID) and
        // 31 (valid) are writable, and a value that sets a reserved bit,
        // 30:20 or 63:32, is #GP(0) (SDM WRMSR).
        if ~(has_enqcmd) then raise_GP0();
        if (msr_val & ~(0x00000000800FFFFF : qword)) != zeros() then raise_GP0();
        IA32_PASID = msr_val
      } else if ecx >=_u 0x00000480 & ecx <=_u 0x00000491 then {
        // VMX capability MSRs are read-only — #GP(0) on write
        raise_GP0()
      } else {
        __wrmsr(ecx, msr_val)
      }
    },

    // 0F 0D: PREFETCHW m8 (/1; SDM Vol.2B) and the reserved NOPs of the
    // opcode's other forms.  Every 0F 0D encoding is decoded with a ModR/M
    // byte and behaves as NOP (SDM Vol.3B §25.15, "Reserved NOP"): the
    // hint moves no architectural state and takes no memory fault.  The
    // APM defines the opcode as PREFETCH/PREFETCHW, where "only the memory
    // form of ModRM is valid.  The register form of ModRM causes an
    // invalid-opcode exception" (Vol.3 PREFETCH, p.293-294), a #UD of one
    // manual only, which the model does not raise.
    13 => {
      let modrm = fetch(1);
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
      let tsc = __rdtsc();
      v(RAX) = tsc[31..0];
      v(RDX) = tsc[63..32]
    },

    // 0F 33: RDPMC — Read Performance-Monitoring Counter
    // SDM pseudocode:
    //   IF (((CR4.PCE = 1) or (CPL = 0)) and (ECX indicates a supported counter))
    //     THEN EAX := counter[31:0]; EDX := ZeroExtend(counter[MSCB:32]);
    //     ELSE #GP(0);
    //   FI;
    // No performance counters are modeled, so ECX always indicates an
    // unsupported counter → unconditional #GP(0).
    51 => raise_GP0(),

    // 0F 34: SYSENTER (exec_sysenter)
    52 => exec_sysenter(),

    // 0F 35: SYSEXIT (exec_sysexit)
    53 => exec_sysexit(pfx),

    // 0F 32: RDMSR — Read MSR (requires CPL=0)
    50 => {
      if cur_cpl != 0 then raise_GP0();
      vmx_exit_if_rdmsr();
      let ecx : dword = v(RCX);
      // Handle registers with Sail state specially
      let msr : qword = match ecx {
        0xC0000080 => EFER,
        0x0000003A => ia32_feature_control,
        // IA32_XSS exists with XSAVES and is always 0 (no supervisor state
        // components supported)
        0x00000DA0 => { if ~(has_xsaves) then raise_GP0(); zeros() },
        // IA32_UMWAIT_CONTROL exists with WAITPKG; the value written, 0 at reset
        0x000000E1 => { if ~(has_waitpkg) then raise_GP0(); __rdmsr(ecx) },
        // IA32_XFD and IA32_XFD_ERR exist with XFD
        0x000001C4 => { if ~(has_xfd) then raise_GP0(); IA32_XFD },
        0x000001C5 => { if ~(has_xfd) then raise_GP0(); IA32_XFD_ERR },
        // IA32_PASID exists with ENQCMD
        0x00000D93 => { if ~(has_enqcmd) then raise_GP0(); IA32_PASID },
        0xC0000100 => SegCache[FS].seg_base,
        0xC0000101 => SegCache[GS].seg_base,
        0xC0000102 => KERNEL_GS_BASE,
        // VMX Capability MSRs (SDM Appendix A) — read-only
        0x00000480 => 0x0098040000000001, // VMX_BASIC: rev=1, size=1024, WB, TRUE controls
        0x00000481 => 0x0000003F00000016, // VMX_PINBASED_CTLS
        0x00000482 => 0xFFF9FFFE0401E172, // VMX_PROCBASED_CTLS
        0x00000483 => 0x003FFFFF00036DFF, // VMX_EXIT_CTLS
        0x00000484 => 0x0000F3FF000011FF, // VMX_ENTRY_CTLS
        0x00000485 => 0x0000000000000020, // VMX_MISC
        0x00000486 => 0x0000000080000021, // VMX_CR0_FIXED0: PE+NE+PG must be 1
        0x00000487 => 0x00000000FFFFFFFF, // VMX_CR0_FIXED1: all allowed
        0x00000488 => 0x0000000000002000, // VMX_CR4_FIXED0: VMXE must be 1
        0x00000489 => 0x00000000FFFFFFFF, // VMX_CR4_FIXED1: all bits allowed
        0x0000048A => 0x000000000000002E, // VMX_VMCS_ENUM
        0x0000048B => 0x001010EA00000000, // VMX_PROCBASED_CTLS2: EPT, unrestricted guest, RDTSCP, WBINVD, INVPCID, XSAVES
        0x0000048C => 0x0000000006134141, // VMX_EPT_VPID_CAP: exec-only, 4-level walk, UC, WB, 2MB, 1GB, INVEPT
        0x0000048D => 0x0000003F00000000, // VMX_TRUE_PINBASED_CTLS
        0x0000048E => 0xFFF9FFFE04006172, // VMX_TRUE_PROCBASED_CTLS
        0x0000048F => 0x003FFFFF00036DFB, // VMX_TRUE_EXIT_CTLS
        0x00000490 => 0x0000F3FF000011FB, // VMX_TRUE_ENTRY_CTLS
        0x00000491 => 0x0000000000000000, // VMX_VMFUNC: no VM functions
        0x00000492 => 0x0000000000000000, // VMX_PROCBASED_CTLS3: no tertiary controls
        _ => __rdmsr(ecx),
      };
      v(RAX) = msr[31..0];
      v(RDX) = msr[63..32]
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
    // EMMS): 66, F2 or F3 leaves it undefined; then #UD if CR0.EM = 1 and
    // #NM if CR0.TS = 1, as for MMX.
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
        let _ = if pfx.rex_w then zero_extend(64, v(64, dest)) else zero_extend(64, v(32, dest));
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
            exec_fxsave(seg_linear_write(m, 512), pfx.rex_w)
          },
          _ => raise_UD(),
        },

        // FXRSTOR m512byte (SDM Vol.2A FXRSTOR): #NM as FXSAVE, then
        // #GP(0) unless the operand is 16-byte aligned, and for an image
        // whose MXCSR sets a reserved bit (exec_fxrstor).
        1 => match dest {
          RM_mem(m) => {
            check_alignment(m, 16);
            exec_fxrstor(seg_linear(m, 512), pfx.rex_w)
          },
          _ => raise_UD(),
        },

        // LDMXCSR m32 and STMXCSR m32 (SDM Vol.2A LDMXCSR and Vol.2B
        // STMXCSR: exception class 5)
        2 => { check_legacy_sse(); load_mxcsr(rm_mem(dest)) },
        3 => { check_legacy_sse(); rm_mem(dest) = __stmxcsr() },

        // XSAVE m (#NM if CR0.TS = 1, whatever CR0.EM, as for the whole
        // XSAVE family: SDM Vol.2D XSAVE)
        4 => match dest {
          RM_mem(m) => {
            check_xsave_enabled(true);
            check_cr0_ts();
            let mask : qword = v(32, RDX) @ v(32, RAX);
            exec_xsave(xsave_area_base(m, Seg_Write), mask, pfx.rex_w)
          },
          RM_reg(_) => raise_UD(),
        },

        5 => match dest {
          RM_mem(m) => {
            // /5 mem: XRSTOR m
            check_xsave_enabled(true);
            check_cr0_ts();
            let mask : qword = v(32, RDX) @ v(32, RAX);
            exec_xrstor(xsave_area_base(m, Seg_Read), mask, pfx.rex_w)
          },
          RM_reg(_) => {
            // /5 mod=11: LFENCE
            ()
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
              exec_xsaveopt(xsave_area_base(m, Seg_Write), mask, pfx.rex_w)
            }
          },
          RM_reg(r) => match get_mandatory_prefix(pfx) {
            // MFENCE
            MP_NONE => (),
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
          RM_reg(_) => (),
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
    161 => {
      let os = opsize_default64(pfx);
      load_data_segment_register(FS, match os {
        16 => pop(16),
        32 => pop(32)[15..0],
        64 => pop(64)[15..0],
      })
    },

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
    169 => {
      let os = opsize_default64(pfx);
      load_data_segment_register(GS, match os {
        16 => pop(16),
        32 => pop(32)[15..0],
        64 => pop(64)[15..0],
      })
    },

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
      v(reg) = zero_extend(os, v(16, src))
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
      let sx : qword = sign_extend(v(16, src));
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
      let os = opsize(pfx);
      let (reg, dest) = fetch_modrm(pfx);
      rm_mem(dest) = v(os, reg)
    },

    // 0F C7: Group 9
    199 => {
      let (reg_field, dest) = fetch_modrm_raw(pfx);
      // The forms the SDM Vol.2 opcode tables define, by mandatory prefix;
      // any other is #UD.  NFx (RDRAND, RDSEED) excludes F2 and F3 (SDM
      // Vol.2A §3.1.1.1); F3 /6 reg is SENDUIPI (UINTR, not implemented).
      // Of Group 9 only CMPXCHG8B/16B takes LOCK (SDM Vol.2B LOCK).
      let mp = get_mandatory_prefix(pfx);
      let is_reg : bool = match dest { RM_reg(_) => true, RM_mem(_) => false };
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
            check_xsave_enabled(has_xsaves);
            check_cr0_ts();
            if cur_cpl != 0 then raise_GP0();
            let mask : qword = v(32, RDX) @ v(32, RAX);
            exec_xrstors(xsave_area_base(m, Seg_Read), mask, pfx.rex_w)
          },
          _ => raise_UD(),
        },
        // /4 mem: XSAVEC — save extended state with compaction
        4 => match dest {
          RM_mem(m) => {
            check_xsave_enabled(has_xsavec);
            check_cr0_ts();
            let mask : qword = v(32, RDX) @ v(32, RAX);
            exec_xsavec(xsave_area_base(m, Seg_Write), mask, pfx.rex_w)
          },
          _ => raise_UD(),
        },
        // /5 mem: XSAVES — save extended state (supervisor, requires CPL=0)
        5 => match dest {
          RM_mem(m) => {
            check_xsave_enabled(has_xsaves);
            check_cr0_ts();
            if cur_cpl != 0 then raise_GP0();
            let mask : qword = v(32, RDX) @ v(32, RAX);
            exec_xsaves(xsave_area_base(m, Seg_Write), mask, pfx.rex_w)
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
            if pfx.has_rep then
              vmx_exit_vmx_insn(VMEXIT_VMXON)
            else if pfx.has_opsize then
              vmx_exit_vmx_insn(VMEXIT_VMCLEAR)
            else
              vmx_exit_vmx_insn(VMEXIT_VMPTRLD);
            let addr = seg_linear(m, 8);
            if pfx.has_rep then
              exec_vmxon(addr)
            else if pfx.has_opsize then
              exec_vmclear(addr)
            else
              exec_vmptrld(addr)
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
              let aux : dword = __rdmsr(0xC0000103)[31..0];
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
            vmx_exit_vmx_insn(VMEXIT_VMPTRST);
            exec_vmptrst(seg_linear_write(m, 8))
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

    // 0F 78: VMREAD r/m64, r64 (SDM Vol.3C §31.2.4)
    // In 64-bit mode, operand size is always 64 bits.
    120 => {
      vmx_exit_vmx_insn(VMEXIT_VMREAD);
      let (reg, dest) = fetch_modrm(pfx);
      exec_vmread(pfx, dest, reg.gpr_idx)
    },

    // 0F 79: VMWRITE r64, r/m64 (SDM Vol.3C §31.2.5)
    121 => {
      vmx_exit_vmx_insn(VMEXIT_VMWRITE);
      let (reg, src) = fetch_modrm(pfx);
      exec_vmwrite(pfx, src, reg.gpr_idx)
    },

    _ => raise_UD(),
  }
}
