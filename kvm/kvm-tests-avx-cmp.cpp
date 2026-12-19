#include "kvm-avx-encoder.h"

// 0F C2 returns a vector with SSE or VEX and a k-register with EVEX.
// 0F 2E/2F write only arithmetic flags. Exercise every width in long and
// compatibility mode with the first input in register 1 throughout.
static void add_fp_compare_tests(std::vector<TestCase> &tests) {
  static constexpr const char *names[] = {
    "cmpps", "cmppd", "cmpss", "cmpsd", "comiss", "comisd", "ucomiss", "ucomisd",
  };
  enum Encoding { Legacy, VEX, EVEX };
  for (int op = 0; op < 8; ++op) {
    bool comi = op >= 4, quiet = op >= 6, scalar = op >= 2, dbl = op & 1;
    int pp = comi ? dbl : op;
    u8 opcode = quiet ? 0x2E : comi ? 0x2F : 0xC2;
    int elem = dbl ? 8 : 4;
    u64 inf = dbl ? 0x7FF0000000000000ULL : 0x7F800000;
    u64 sign = dbl ? 1ULL << 63 : 1ULL << 31;
    u64 qnan = inf | (dbl ? 1ULL << 51 : 1ULL << 22);
    u64 snan = inf | 1;
    auto put = [&](ZmmVal &x, int i, u64 value) {
      if (dbl) x.set<u64>(i, value);
      else x.set<u32>(i, value);
    };
    for (bool compat : {false, true}) {
      auto form = [&](Encoding enc, int ll, std::vector<u8> code) {
        const char *kind = enc == Legacy ? "legacy" : enc == VEX ? "VEX" : "EVEX";
        std::string name = std::format("{} {}.{} {} ", compat ? 32 : 64, kind, 128 << ll, names[op]);
        int bytes = scalar ? elem : 16 << ll;
        int lanes = bytes / elem;
        bool masked = enc == EVEX && !comi;
        TestCase base{name, quiet ? "Unordered comparisons" : "FP comparison forms", code};
        base.compat_mode = compat;
        // VEX scalar compares also copy the rest of XMM1. Put a
        // signaling NaN there to catch unintended exception reporting.
        if (enc == VEX && scalar && !comi)
          for (int i = 1; i < 16 / elem; ++i) put(base.initial.xmm[1], i, snan + i);
        // Cycle through less, greater, signed zeros and unordered.
        u64 a[] = {sign | inf, inf, sign, qnan};
        u64 b[] = {inf, 0, 0, 0};
        TestCase reg = base;
        for (int i = 0; i < lanes; ++i) {
          put(base.initial.xmm[1], i, a[i % 4]);
          put(reg.initial.xmm[2], i, b[i % 4]);
        }
        reg.initial.xmm[1] = base.initial.xmm[1];
        if (!comi) reg.code.push_back(1);
        auto check = [&](TestCase tc, std::string label, int fault = -1) {
          tc.name += label;
          tc.expect_fault = fault >= 0;
          tc.expected_vector = fault;
          tests.push_back(std::move(tc));
        };
        check(reg, "register");
        if (!compat && !comi) {
          // Table 3-8. Bit 4 flips signaling without changing the
          // result. Force an unordered lane even for scalar compares.
          TestCase tc = reg;
          tc.category = "FP comparison predicates";
          put(tc.initial.xmm[1], 0, qnan);
          for (int pred = 0; pred < (enc == Legacy ? 8 : 32); ++pred) {
            tc.code.back() = pred;
            check(tc, std::format("QNaN pred={}", pred));
          }
        }
        if (comi) {
          for (int i : {1, 2, 3}) {
            TestCase tc = reg;
            put(tc.initial.xmm[1], 0, a[i]);
            put(tc.initial.xmm[2], 0, b[i]);
            check(tc, i == 1 ? "greater" : i == 2 ? "equal zeros" : "unordered");
          }
        }

        if (quiet) {
          // SDM pp. 4-733–736. Only an SNaN signals invalid.
          // Unordered comparisons also suppress denormal reporting.
          TestCase tc = reg;
          tc.initial.mxcsr = 0x1E00; // unmask invalid and denormal
          for (int src : {1, 2}) {
            put(tc.initial.xmm[src], 0, qnan);
            put(tc.initial.xmm[3 - src], 0, 1);
            check(tc, std::format("QNaN in src{} with subnormal", src));
            put(tc.initial.xmm[3 - src], 0, snan);
            check(tc, std::format("QNaN in src{} with SNaN", src), 19);
          }
          tc.initial.mxcsr = 0x1F80;
          check(tc, "masked SNaN");
          tc.initial.mxcsr = 0x1F00;
          tc.cr4_override = guest_cr4() & ~(1ULL << 10);
          check(tc, "OSXMMEXCPT clear", 6);

          tc = reg;
          tc.initial.mxcsr = 0;
          for (int src : {1, 2}) put(tc.initial.xmm[src], 1, snan);
          check(tc, "upper SNaNs ignored");
          tc.code.back() = 0xc9; // xmm1, xmm1
          check(tc, "same register");
          if (enc != Legacy) {
            tc = reg;
            tc.code[enc == EVEX ? 2 : tc.code.size() - 3] ^= 8;
            check(tc, "reserved vvvv", 6);
          }
          if (enc == EVEX) {
            tc = reg;
            tc.code[3] |= 1;
            check(tc, "reserved mask", 6);
            // Zen 4 ignores z on this unmaskable form and V' in
            // compatibility mode. Both cases still compare flags.
            tc = reg;
            tc.code[3] |= 0x80;
            check(tc, "reserved z", amd_host() ? -1 : 6);
            tc = reg;
            tc.code[3] ^= 8;
            check(tc, "reserved V prime", amd_host() && compat ? -1 : 6);
          }
        }

        TestCase trap = reg;
        trap.initial.mxcsr = 0x1F05; // unmask invalid, with IE and ZE already sticky
        put(trap.initial.xmm[1], 0, snan);
        check(trap, "unmasked invalid", 19);
        if (enc == EVEX && (scalar || ll == 2)) {
          TestCase sae = trap;
          sae.initial.mxcsr &= ~1; // SAE must leave IE clear
          sae.code[3] = 0x18; // register SAE, LL=0 even for packed ZMM
          check(sae, "SAE");
        }
        if (masked) {
          // Destination k1 aliases the writemask. Disabled results
          // must be zero, with no invalid exception for the low SNaN.
          trap.code[3] |= 1;
          trap.initial.kregs[1] = ~u64(1);
          if (lanes > 3) check(trap, "k1{k1} active QNaN", 19);
          // LT_OQ keeps every QNaN quiet. The disabled SNaN
          // would still report invalid with this predicate.
          trap.code.back() = 0x11;
          check(trap, "k1{k1} inactive SNaN");
        }
        TestCase tiny = reg;
        put(tiny.initial.xmm[1], 0, 1);
        put(tiny.initial.xmm[2], 0, 0);
        tiny.initial.mxcsr = 0x1E80; // unmask denormal
        check(tiny, "subnormal", 19);
        tiny.initial.mxcsr |= 0x40;
        check(tiny, "DAZ");

        // R/M = [RDI] or [EDI]. A broadcast reads one element even
        // when only the last comparison is active.
        base.code.back() = (base.code.back() & 0x38) | 7;
        if (!comi) base.code.push_back(1);
        base.enable_paging = true;
        for (bool broadcast : {false, true}) {
          if (broadcast && (!masked || scalar)) continue;
          TestCase mem = base;
          if (broadcast) {
            mem.name += "broadcast ";
            mem.code[3] |= 0x11;
            mem.initial.kregs[1] = 1ULL << (lanes - 1);
          }
          int size = broadcast ? elem : bytes;
          mem.initial.rdi = DATA_ADDR;
          mem.init_data.resize(size);
          memcpy(mem.init_data.data(), reg.initial.xmm[2].q, size);
          check(mem, "memory");
          if (quiet) {
            TestCase tc = mem;
            tc.initial.rdi++;
            tc.initial.mxcsr = 0x1F00;
            tc.init_data.resize(size + 1);
            memcpy(tc.init_data.data() + 1, &qnan, size);
            check(tc, "unaligned QNaN");
            memcpy(tc.init_data.data() + 1, &snan, size);
            check(tc, "unaligned SNaN", 19);
            if (enc == EVEX) {
              tc.code[3] |= 0x10;
              check(tc, "reserved memory SAE", 6);
            }
          }
          mem.init_data.clear();
          mem.initial.rdi = GUEST_MEM_SIZE - size;
          check(mem, "page end");
          ++mem.initial.rdi;
          if (enc == Legacy && !scalar) {
            check(mem, "misaligned", 13);
          } else {
            check(mem, "crosses page", 14);
            if (masked) {
              mem.code[3] |= 1;
              mem.initial.kregs[1] = broadcast ? 1ULL << lanes : (1ULL << (lanes - 1)) - 1;
              check(mem, "masked across page");
            }
          }
        }
      };

      constexpr u8 prefixes[] = {0, 0x66, 0xF3, 0xF2};
      std::vector<u8> legacy = {0x0F, opcode, 0xCA};
      if (pp) legacy.insert(legacy.begin(), prefixes[pp]);
      form(Legacy, 0, legacy);
      if (host_has(feature::AVX)) {
        Vex v{.pp = pp, .W = !dbl, .reg = comi, .vvvv = !comi, .rm = 2, .opcode = opcode};
        form(VEX, 0, v.encode_rr());
        if (!scalar) {
          v.L = true;
          form(VEX, 1, v.encode_rr());
        }
      }
      for (int ll = 0; ll <= (scalar ? 0 : 2); ++ll) {
        Evex e{.pp = pp, .W = dbl, .LL = ll, .reg = 1, .vvvv = !comi, .rm = 2, .opcode = opcode};
        form(EVEX, ll, e.encode_rr());
      }
    }
  }
}

// SDM Vol. 2C pp. 5-456–467. Read k1 as the writemask before
// replacing it. The sign bit distinguishes the two comparison orders.
static void add_vpcmp_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) for (int ll : {0, 1, 2}) {
    for (int bytes : {1, 2, 4, 8}) for (bool uns : {false, true}) {
      const int lanes = (16 << ll) / bytes;
      const u64 last = 1ULL << (lanes - 1);
      const u8 opcode = (bytes < 4 ? 0x3F : 0x1F) - uns;
      Evex e{.mm = 3, .pp = 1, .W = bytes == 2 || bytes == 8, .LL = ll, .aaa = 1,
             .reg = 1, .vvvv = 3, .rm = 2, .opcode = opcode};
      const char suffix = bytes < 4 ? (bytes == 1 ? 'b' : 'w') : (bytes == 4 ? 'd' : 'q');
      auto name = std::format("{} vpcmp{}{} vl={}", compat ? 32 : 64, uns ? "u" : "",
                              suffix, 128 << ll);
      auto add = [&](std::string label, u8 imm, u64 k, u64 addr = 0, int fault = -1) {
        ArchState s{.rdi = addr};
        s.kregs[1] = k;
        for (int i = 0; i < 8; ++i) {
          s.xmm[3].q[i] = 0x80000000FFFF007FULL;
          s.xmm[2].q[i] = i % 2 ? 0x80000000FFFF007FULL : 0x7FFFFFFF00FF80FFULL;
        }
        auto code = addr ? e.encode_rm_mem_imm(imm) : e.encode_rr_imm(imm);
        tests.push_back({.name = name + " " + label, .category = "VPCMP predicates",
                         .code = std::move(code), .initial = s, .expect_fault = fault >= 0,
                         .expected_vector = fault, .compat_mode = compat, .enable_paging = true});
      };
      for (u8 pred = 0; pred < 8; pred++)
        add(std::format("predicate {}", pred), pred, 0xA553555355535553ULL | last);
      // Constant false and true still require every enabled source.
      add("false masked", 3, 0, GUEST_MEM_SIZE);
      add("false fault", 3, last, GUEST_MEM_SIZE, 14);
      add("true first only", 7, 1, GUEST_MEM_SIZE - bytes);
      add("true split", 7, 2, GUEST_MEM_SIZE - bytes, 14);
      if (bytes >= 4) {
        e.b = true;
        add("broadcast last", 1, last, GUEST_MEM_SIZE - bytes);
        add("broadcast masked", 1, 0, GUEST_MEM_SIZE);
        add("broadcast split", 1, last, GUEST_MEM_SIZE - bytes + 1, 14);
      }
    }
  }
}

void add_avx_cmp_tests(std::vector<TestCase> &tests) {
  add_vpcmp_tests(tests);
  add_fp_compare_tests(tests);
  std::string cat = "AVX cmp";

  // The same mask that filters the result in k0 controls the memory
  // source. The last mapped element is followed by an unmapped one.
  {
    Evex e; e.LL = 2; e.vvvv = 1; e.pp = 1;
    auto check = [&](const char *name, int mm, u8 opcode, bool W, int bytes, int imm = -1) {
      e.mm = mm; e.opcode = opcode; e.W = W;
      add_evex_page_tests(tests, cat, name, e, GUEST_MEM_SIZE - bytes, 1, 2, imm);
    };
    check("VPCMPEQB", 1, 0x74, false, 1);
    check("VPCMPGTW", 1, 0x65, false, 2);
    check("VPCMPEQD", 1, 0x76, false, 4);
    check("VPCMPGTQ", 2, 0x37, true,  8);
    check("VPCMPB",   3, 0x3F, false, 1, 1);
    check("VPCMPUW",  3, 0x3E, true,  2, 2);
    check("VPCMPD",   3, 0x1F, false, 4, 4);
    check("VPCMPUQ",  3, 0x1E, true,  8, 6);
    check("VPTESTMB", 2, 0x26, false, 1);
    e.pp = 2;
    check("VPTESTNMQ", 2, 0x27, true, 8);
  }

  // Compare-to-mask instructions write to a k-register.
  // We read back via KMOVQ rax, k0 and compare RAX.
  // KMOVQ rax, k0: C4 E1 F8 93 C0 (VEX.L0.F2.0F.W1 93 /r, reg=rax, rm=k0)

  static const std::vector<u8> kmovq_k0_rax = {0xC4, 0xE1, 0xFB, 0x93, 0xC0};

  auto add_cmp_test = [&](const char *name, Evex e, ArchState s, int ll) {
    e.LL = ll;
    const char *vl_name[] = {"xmm", "ymm", "zmm"};
    const int vl_bits[] = {128, 256, 512};
    std::string suffix = std::string(vl_name[ll]) + " (VL" + std::to_string(vl_bits[ll]) + ")";

    // No writemask on the compare itself (result goes to k0)
    e.aaa = 0; e.z = false;
    auto code = concat(e.encode_rr(), kmovq_k0_rax);
    tests.push_back({std::string(name) + " " + suffix, cat, code, s, FL_ALL, 0, false});
  };

  // =====================================================================
  // VPCMPEQB/W/D/Q and VPCMPGTB/W/D/Q
  // These compare src1 (vvvv) with src2 (rm), result in k-register (reg field)
  // VPCMPEQB: 66 0F 74, WIG   VPCMPEQW: 66 0F 75, WIG
  // VPCMPEQD: 66 0F 76, W0    VPCMPEQQ: 66 0F38 29, W1
  // VPCMPGTB: 66 0F 64, WIG   VPCMPGTW: 66 0F 65, WIG
  // VPCMPGTD: 66 0F 66, W0    VPCMPGTQ: 66 0F38 37, W1
  // =====================================================================

  {
    // Byte comparison: some equal, some not
    ArchState s;
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[1].q)[i] = i;
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[2].q)[i] = (i % 2 == 0) ? i : i + 1;

    struct { const char *name; int mm; u8 opcode; bool W; } byte_cmps[] = {
      {"VPCMPEQB", 1, 0x74, false},
      {"VPCMPGTB", 1, 0x64, false},
    };
    for (auto &c : byte_cmps) {
      Evex e; e.mm = c.mm; e.pp = 1; e.W = c.W; e.opcode = c.opcode;
      e.reg = 0; e.vvvv = 1; e.rm = 2;
      for (int ll = 0; ll <= 2; ll++) add_cmp_test(c.name, e, s, ll);
    }
  }

  {
    // Word comparison
    ArchState s;
    for (int i = 0; i < 32; i++) s.xmm[1].set<u16>(i, i * 100);
    for (int i = 0; i < 32; i++) s.xmm[2].set<u16>(i, (i % 3 == 0) ? i * 100 : i * 100 + 1);

    Evex e; e.mm = 1; e.pp = 1; e.W = false; e.reg = 0; e.vvvv = 1; e.rm = 2;
    e.opcode = 0x75;
    for (int ll = 0; ll <= 2; ll++) add_cmp_test("VPCMPEQW", e, s, ll);
    e.opcode = 0x65;
    for (int ll = 0; ll <= 2; ll++) add_cmp_test("VPCMPGTW", e, s, ll);
  }

  {
    // DWord comparison
    ArchState s;
    for (int i = 0; i < 16; i++) s.xmm[1].set<u32>(i, i * 1000);
    for (int i = 0; i < 16; i++) s.xmm[2].set<u32>(i, (i % 2 == 0) ? i * 1000 : i * 1000 - 1);

    Evex e; e.mm = 1; e.pp = 1; e.W = false; e.reg = 0; e.vvvv = 1; e.rm = 2;
    e.opcode = 0x76;
    for (int ll = 0; ll <= 2; ll++) add_cmp_test("VPCMPEQD", e, s, ll);
    e.opcode = 0x66;
    for (int ll = 0; ll <= 2; ll++) add_cmp_test("VPCMPGTD", e, s, ll);
  }

  {
    // QWord comparison
    ArchState s;
    for (int i = 0; i < 8; i++) s.xmm[1].q[i] = i * 10000;
    for (int i = 0; i < 8; i++) s.xmm[2].q[i] = (i % 2 == 0) ? i * 10000 : i * 10000 + 1;

    // VPCMPEQQ: 66 0F38 29, W1
    Evex e; e.mm = 2; e.pp = 1; e.W = true; e.reg = 0; e.vvvv = 1; e.rm = 2;
    e.opcode = 0x29;
    for (int ll = 0; ll <= 2; ll++) add_cmp_test("VPCMPEQQ", e, s, ll);
    // VPCMPGTQ: 66 0F38 37, W1
    e.opcode = 0x37;
    for (int ll = 0; ll <= 2; ll++) add_cmp_test("VPCMPGTQ", e, s, ll);
  }

  // =====================================================================
  // VPCMPB/W/D/Q with immediate predicate
  // EVEX.66.0F3A.W0 3F /r ib (VPCMPB)
  // EVEX.66.0F3A.W1 3F /r ib (VPCMPW)
  // EVEX.66.0F3A.W0 1F /r ib (VPCMPD)
  // EVEX.66.0F3A.W1 1F /r ib (VPCMPQ)
  // EVEX.66.0F3A.W0 3E /r ib (VPCMPUB)
  // EVEX.66.0F3A.W1 3E /r ib (VPCMPUW)
  // EVEX.66.0F3A.W0 1E /r ib (VPCMPUD)
  // EVEX.66.0F3A.W1 1E /r ib (VPCMPUQ)
  // Predicates: 0=EQ, 1=LT, 2=LE, 4=NEQ, 5=NLT, 6=NLE
  // =====================================================================

  auto add_cmp_imm_test = [&](const char *name, Evex e, ArchState s, u8 imm) {
    for (int ll = 0; ll <= 2; ll++) {
      e.LL = ll;
      const char *vl_name[] = {"xmm", "ymm", "zmm"};
      std::string suffix = std::string(vl_name[ll]) + " imm=" + std::to_string(imm);

      e.aaa = 0; e.z = false;
      auto code = e.encode_rr_imm(imm);
      code.insert(code.end(), kmovq_k0_rax.begin(), kmovq_k0_rax.end());
      tests.push_back({std::string(name) + " " + suffix, cat, code, s, FL_ALL, 0, false});
    }
  };

  {
    // VPCMPD with various predicates
    ArchState s;
    for (int i = 0; i < 16; i++) s.xmm[1].set<int32_t>(i, i * 100 - 500);
    for (int i = 0; i < 16; i++) s.xmm[2].set<int32_t>(i, 300);

    Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = 0x1F;
    e.reg = 0; e.vvvv = 1; e.rm = 2;

    add_cmp_imm_test("VPCMPD EQ",  e, s, 0);
    add_cmp_imm_test("VPCMPD LT",  e, s, 1);
    add_cmp_imm_test("VPCMPD LE",  e, s, 2);
    add_cmp_imm_test("VPCMPD NEQ", e, s, 4);
  }

  {
    // VPCMPQ
    ArchState s;
    for (int i = 0; i < 8; i++) s.xmm[1].q[i] = (u64)((int64_t)(i * 100) - 300);
    for (int i = 0; i < 8; i++) s.xmm[2].q[i] = 100;

    Evex e; e.mm = 3; e.pp = 1; e.W = true; e.opcode = 0x1F;
    e.reg = 0; e.vvvv = 1; e.rm = 2;

    add_cmp_imm_test("VPCMPQ LT", e, s, 1);
    add_cmp_imm_test("VPCMPQ LE", e, s, 2);
  }

  {
    // VPCMPUD (unsigned)
    ArchState s;
    for (int i = 0; i < 16; i++) s.xmm[1].set<u32>(i, i * 100);
    for (int i = 0; i < 16; i++) s.xmm[2].set<u32>(i, 500);

    Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = 0x1E;
    e.reg = 0; e.vvvv = 1; e.rm = 2;

    add_cmp_imm_test("VPCMPUD LT", e, s, 1);
    add_cmp_imm_test("VPCMPUD EQ", e, s, 0);
  }

  {
    // VPCMPB
    ArchState s;
    for (int i = 0; i < 64; i++) ((int8_t *)s.xmm[1].q)[i] = -32 + i;
    for (int i = 0; i < 64; i++) ((int8_t *)s.xmm[2].q)[i] = 0;

    Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = 0x3F;
    e.reg = 0; e.vvvv = 1; e.rm = 2;

    add_cmp_imm_test("VPCMPB LT", e, s, 1);
    add_cmp_imm_test("VPCMPB EQ", e, s, 0);
  }

  {
    // VPCMPW
    ArchState s;
    for (int i = 0; i < 32; i++) s.xmm[1].set<int16_t>(i, -16 + i);
    for (int i = 0; i < 32; i++) s.xmm[2].set<int16_t>(i, 0);

    Evex e; e.mm = 3; e.pp = 1; e.W = true; e.opcode = 0x3F;
    e.reg = 0; e.vvvv = 1; e.rm = 2;

    add_cmp_imm_test("VPCMPW LT", e, s, 1);
  }

  {
    // VPCMPUQ
    ArchState s;
    for (int i = 0; i < 8; i++) s.xmm[1].q[i] = i * 100;
    for (int i = 0; i < 8; i++) s.xmm[2].q[i] = 300;

    Evex e; e.mm = 3; e.pp = 1; e.W = true; e.opcode = 0x1E;
    e.reg = 0; e.vvvv = 1; e.rm = 2;

    add_cmp_imm_test("VPCMPUQ LT", e, s, 1);
  }

  // =====================================================================
  // VPTESTMB/W/D/Q and VPTESTNMB/W/D/Q
  // Test if AND of two operands is (non)zero, per element → k-register
  // VPTESTMB: 66 0F38 26, W0   VPTESTMW: 66 0F38 26, W1
  // VPTESTMD: 66 0F38 27, W0   VPTESTMQ: 66 0F38 27, W1
  // VPTESTNMB: F3 0F38 26, W0  VPTESTNMW: F3 0F38 26, W1
  // VPTESTNMD: F3 0F38 27, W0  VPTESTNMQ: F3 0F38 27, W1
  // =====================================================================
  {
    ArchState s;
    for (int i = 0; i < 16; i++) s.xmm[1].set<u32>(i, (i % 2 == 0) ? 0xFFFFFFFF : 0);
    for (int i = 0; i < 16; i++) s.xmm[2].set<u32>(i, 0xFFFFFFFF);

    Evex e; e.mm = 2; e.pp = 1; e.W = false; e.opcode = 0x27;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    for (int ll = 0; ll <= 2; ll++) add_cmp_test("VPTESTMD", e, s, ll);

    e.pp = 2;  // F3 for VPTESTNM
    for (int ll = 0; ll <= 2; ll++) add_cmp_test("VPTESTNMD", e, s, ll);
  }
  {
    ArchState s;
    for (int i = 0; i < 8; i++) s.xmm[1].q[i] = (i % 2 == 0) ? 0xFFFFFFFFFFFFFFFF : 0;
    for (int i = 0; i < 8; i++) s.xmm[2].q[i] = 0xFFFFFFFFFFFFFFFF;

    Evex e; e.mm = 2; e.pp = 1; e.W = true; e.opcode = 0x27;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    for (int ll = 0; ll <= 2; ll++) add_cmp_test("VPTESTMQ", e, s, ll);

    e.pp = 2;
    for (int ll = 0; ll <= 2; ll++) add_cmp_test("VPTESTNMQ", e, s, ll);
  }
  {
    ArchState s;
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[1].q)[i] = (i % 4 == 0) ? 0xFF : 0;
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[2].q)[i] = 0xFF;

    Evex e; e.mm = 2; e.pp = 1; e.W = false; e.opcode = 0x26;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    for (int ll = 0; ll <= 2; ll++) add_cmp_test("VPTESTMB", e, s, ll);

    e.pp = 2;
    for (int ll = 0; ll <= 2; ll++) add_cmp_test("VPTESTNMB", e, s, ll);
  }
  {
    ArchState s;
    for (int i = 0; i < 32; i++) s.xmm[1].set<u16>(i, (i % 3 == 0) ? 0xFFFF : 0);
    for (int i = 0; i < 32; i++) s.xmm[2].set<u16>(i, 0xFFFF);

    Evex e; e.mm = 2; e.pp = 1; e.W = true; e.opcode = 0x26;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    for (int ll = 0; ll <= 2; ll++) add_cmp_test("VPTESTMW", e, s, ll);

    e.pp = 2;
    for (int ll = 0; ll <= 2; ll++) add_cmp_test("VPTESTNMW", e, s, ll);
  }

  // =====================================================================
  // Blend: VPBLENDMB/W/D/Q and VBLENDMPD/PS
  // These use writemask as the blend control (mask from k-register).
  // VPBLENDMB: 66 0F38 66, W0   VPBLENDMW: 66 0F38 66, W1
  // VPBLENDMD: 66 0F38 64, W0   VPBLENDMQ: 66 0F38 64, W1
  // VBLENDMPS: 66 0F38 65, W0   VBLENDMPD: 66 0F38 65, W1
  // =====================================================================
  {
    ArchState s;
    for (int i = 0; i < 16; i++) s.xmm[1].set<u32>(i, 0xAAAAAAAA);
    for (int i = 0; i < 16; i++) s.xmm[2].set<u32>(i, 0x55555555);
    for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    struct { const char *name; u8 opcode; bool W; u32 kmask; } blends[] = {
      {"VPBLENDMD", 0x64, false, 0xAAAA},
      {"VPBLENDMQ", 0x64, true,  0x55},
      {"VBLENDMPS", 0x65, false, 0xAAAA},
      {"VBLENDMPD", 0x65, true,  0x55},
    };

    for (auto &b : blends) {
      Evex e; e.mm = 2; e.pp = 1; e.W = b.W; e.opcode = b.opcode;
      e.reg = 0; e.vvvv = 1; e.rm = 2;
      add_evex_rr_tests(tests, cat, b.name, e, s, 0x6, b.kmask, -1);
      add_evex_page_tests(tests, cat, b.name, e, GUEST_MEM_SIZE - (b.W ? 8 : 4), 1, 2);
    }
  }
  {
    ArchState s;
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[1].q)[i] = 0xAA;
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[2].q)[i] = 0x55;
    for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    Evex e; e.mm = 2; e.pp = 1; e.W = false; e.opcode = 0x66;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    add_evex_rr_tests(tests, cat, "VPBLENDMB", e, s, 0x6, 0xAAAAAAAA, -1);
    add_evex_page_tests(tests, cat, "VPBLENDMB", e, GUEST_MEM_SIZE - 1, 1, 2);

    e.W = true;
    add_evex_rr_tests(tests, cat, "VPBLENDMW", e, s, 0x6, 0x55555555, -1);
    add_evex_page_tests(tests, cat, "VPBLENDMW", e, GUEST_MEM_SIZE - 2, 1, 2);
  }

  // =====================================================================
  // VPCMPUB/VPCMPUW k1 {k2}, v, v/m, imm8: EVEX.66.0F3A.W0/W1 3E
  // Unsigned compares into a mask.  Predicates 0 EQ, 1 LT, 2 LE, 4 NEQ,
  // 5 NLT, 6 NLE (3 and 7 are FALSE and TRUE).  Values straddle 0x80 so a
  // signed compare would give a different mask.
  // =====================================================================
  {
    ArchState s;
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[1].q)[i] = (u8)(i * 17);
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[2].q)[i] = (u8)(0x80 + i * 13);
    s.kregs[2] = 0xF0F0F0F0A5A5A5A5ULL;
    const char *vl_name[] = {"xmm", "ymm", "zmm"};
    for (int w = 0; w <= 1; w++) {
      Evex e; e.mm = 3; e.pp = 1; e.W = w; e.opcode = 0x3E; e.reg = 1; e.vvvv = 1; e.rm = 2;
      const char *mn = w ? "VPCMPUW" : "VPCMPUB";
      for (int ll = 0; ll <= 2; ll++) {
        e.LL = ll;
        for (u8 pred : {0, 1, 2, 3, 4, 5, 6, 7}) {
          e.aaa = 0;
          tests.push_back({std::format("{} k1,{}1,{}2,{}", mn, vl_name[ll], vl_name[ll], pred), cat,
                           e.encode_rr_imm(pred), with_vector_inputs(s, 0x6), FL_ALL, 0, false});
        }
        e.aaa = 2;
        tests.push_back({std::format("{} k1{{k2}},{}1,{}2,1", mn, vl_name[ll], vl_name[ll]), cat,
                         e.encode_rr_imm(1), with_vector_inputs(s, 0x6), FL_ALL, 0, false});
        e.aaa = 0;
        TestCase tc; tc.category = cat;
        tc.name = std::format("{} k1,{}1,[rdi],2", mn, vl_name[ll]);
        tc.code = e.encode_rm_mem_imm(2);
        tc.initial = with_vector_inputs(s, 0x2); tc.initial.rdi = DATA_ADDR;
        tc.init_data.resize(64);
        for (int i = 0; i < 64; i++) tc.init_data[i] = (u8)(0x70 + i * 11);
        tests.push_back(std::move(tc));
      }
    }
  }
}
