#include "kvm-avx-encoder.h"

// MIN and MAX select the second source for equal zeros or a NaN.
// Even a QNaN signals invalid. A selected SNaN keeps its bit pattern.
static void add_minmax_edges(std::vector<TestCase> &tests, const TestCase &reg,
                             int elem, int width, bool legacy, bool scalar) {
  const u64 sign = 1ULL << (8 * elem - 1);
  const u64 one = elem == 8 ? 0x3FF0000000000000ULL : 0x3F800000;
  const u64 snan = elem == 8 ? 0x7FF0000000000123ULL : 0x7F800123;
  const u64 qnan = elem == 8 ? 0xFFF8000000000456ULL : 0xFFC00456;
  auto edge = [&](const char *name, u64 a, u64 b, u32 mxcsr = 0x1F84, bool xm = false) {
    TestCase tc = reg;
    tc.name += std::format(" {}", name);
    memcpy(tc.initial.xmm[legacy ? 0 : 1].q, &a, elem);
    memcpy(tc.initial.xmm[2].q, &b, elem);
    tc.initial.mxcsr = mxcsr;
    tc.expect_fault = xm;
    tc.expected_vector = xm ? 19 : -1;
    tests.push_back(std::move(tc));
  };
  edge("+0,-0", 0, sign);
  edge("-0,+0", sign, 0);
  edge("QNaN,1", qnan, one);
  edge("QNaN,SNaN", qnan, snan);
  edge("1,QNaN #XM", one, qnan, 0x1F04, true);
  edge("subnormal,0 #XM", 1, 0, 0x1E84, true);
  edge("subnormal,0 DAZ", 1, 0, 0x1EC4);

  if (reg.code.front() == 0x62) {
    for (bool zero : {false, true}) {
      edge(zero ? "inactive SNaN zero" : "inactive SNaN merge", one, snan, 0x1F04);
      TestCase &tc = tests.back();
      tc.code[3] |= zero ? 0x81 : 1; // k1
      tc.initial.kregs[1] = 2;
    }
    if (scalar || width == 64) {
      edge("SNaN SAE", one, snan, 0x1F04);
      tests.back().code[3] |= 0x10; // EVEX.b
    }
  }
}

// Check old sticky flags and each active lane's contribution to MXCSR.
// MUL and SUB share the same exception classes, masks and rounding modes.
static void add_binary_status_tests(std::vector<TestCase> &tests, u8 opcode) {
  const bool sub = opcode == 0x5c;
  static constexpr const char *suffix[] = {"ps", "pd", "ss", "sd"};
  static constexpr u8 prefix[] = {0, 0x66, 0xf3, 0xf2};
  for (int pp = 0; pp < 4; pp++) {
    bool dbl = pp & 1, scalar = pp >= 2;
    u64 one = dbl ? 0x3ff0000000000000 : 0x3f800000;
    u64 tiny = dbl ? 0x0010000000000000 : 0x00800000; // smallest normal
    u64 inf = dbl ? 0x7ff0000000000000 : 0x7f800000;
    u64 sign = dbl ? 1ULL << 63 : 1ULL << 31;
    u64 half = one - tiny, two = one + tiny, factor = one + tiny / 2; // 1.5
    u64 invalid_rhs = sub ? inf : 0;
    u64 overflow_rhs = sub ? sign | (inf - 2) : one + 1;
    u64 tie = sub ? one - (dbl ? 54 : 25) * tiny : factor;
    auto put = [&](ZmmVal &v, int lane, u64 bits) {
      if (dbl) v.set<u64>(lane, bits);
      else v.set<u32>(lane, bits);
    };
    for (bool compat : {false, true}) {
      auto add = [&](std::string desc, std::vector<u8> code, ArchState s, int vector = -1)
          -> TestCase & {
        auto name = std::format("{} {}{} {}", compat ? 32 : 64, sub ? "sub" : "mul",
                                suffix[pp], desc);
        TestCase tc{name, sub ? "SIMD sub status" : "SIMD mul status", code, s};
        tc.compat_mode = compat;
        tc.expect_fault = vector != -1;
        tc.expected_vector = vector;
        return tests.emplace_back(std::move(tc));
      };
      Evex e{.pp = pp, .W = dbl, .LL = scalar ? 0 : 2, .aaa = 1,
             .vvvv = 1, .rm = 2, .opcode = opcode};
      ArchState s;
      for (int i = 0; i < (dbl ? 8 : 16); i++) {
        put(s.xmm[1], i, one + i);
        put(s.xmm[2], i, two);
      }
      put(s.xmm[1], 0, inf);
      put(s.xmm[2], 0, invalid_rhs);
      s.kregs[1] = 1;
      s.mxcsr = 0x1f05; // invalid unmasked, IE and ZE already sticky
      auto invalid = [&](const char *encoding, std::vector<u8> code, ArchState state) {
        add(std::string(encoding) + " repeated invalid", code, state, 19);
        auto &tc = add(std::string(encoding) + " OSXMMEXCPT clear", code, state, 6);
        tc.cr4_override = guest_cr4() & ~(1ULL << 10);
      };
      std::vector<u8> legacy = {0x0f,opcode,0xc2};
      if (pp) legacy.insert(legacy.begin(), prefix[pp]);
      ArchState old = s;
      old.xmm[0] = s.xmm[1];
      invalid("legacy", legacy, old);
      if (host_has(feature::AVX)) {
        Vex v{.pp = pp, .W = true, .L = !scalar, .vvvv = 1, .rm = 2, .opcode = opcode};
        invalid("VEX.W1", v.encode_rr(), s);
      }
      invalid("EVEX", e.encode_rr(), s);

      // Check #UD and #NM before the page fault. CMP defines all
      // arithmetic flags after MOV CR0 so none need to be ignored.
      auto access = [&](std::string desc, std::vector<u8> code, int vector, u32 cr0 = 0)
          -> TestCase & {
        ArchState init = {.rdi = GUEST_MEM_SIZE};
        if (cr0) {
          code.insert(code.begin(), {0x0f,0x22,0xc0, 0x39,0xc9});
          init.rax = 0x80000011 | cr0;
        }
        auto &tc = add(desc, std::move(code), init, vector);
        tc.category = sub ? "SIMD sub controls" : "SIMD mul controls";
        tc.enable_paging = true;
        return tc;
      };
      legacy.back() = 7; // [rdi] or [edi]
      access("legacy TS", legacy, 7, 8);
      access("legacy EM", legacy, 6, 4);
      access("legacy OSFXSR clear", legacy, 6).cr4_override = guest_cr4() & ~CR4_OSFXSR;
      if (!scalar && (host_mxcsr_mask() & (1u << 17))) {
        auto &mm = access("legacy unaligned MM", legacy, -1);
        mm.initial.mxcsr |= 1u << 17;
        mm.initial.rdi = DATA_ADDR + 1;
      }
      auto vector_access = [&](std::string kind, std::vector<u8> code, u64 xcr0) {
        access(kind + " TS", code, 7, 8);
        access(kind + " EM", code, 14, 4);
        access(kind + " missing state", code, 6).xcr0_override = xcr0;
        access(kind + " OSXSAVE clear", code, 6).cr4_override = guest_cr4() & ~CR4_OSXSAVE;
      };
      if (host_has(feature::AVX)) {
        Vex v{.pp = pp, .L = !scalar, .vvvv = 1, .opcode = opcode};
        vector_access("VEX", v.encode_rm_mem(), 3);
      }
      Evex mem = e;
      mem.aaa = 0;
      vector_access("EVEX", mem.encode_rm_mem(), guest_xcr0() & 7);
      if (scalar) access("scalar memory EVEX.b", mem.encode_rm_bcast(), 6);
      mem.z = true;
      access("EVEX.z without a mask", mem.encode_rm_mem(), 6);
      mem.z = false;
      mem.W = !dbl;
      access("wrong EVEX.W", mem.encode_rm_mem(), 6);

      // Mask off the invalid operation in lane zero. With only
      // mask bit 1 set a scalar access must also skip unmapped memory.
      for (bool z : {false, true}) {
        e.z = z;
        s.kregs[1] = 2;
        s.mxcsr = 0x1f04;
        add(std::format("disabled invalid z={}", z), e.encode_rr(), s);
        s.rdi = GUEST_MEM_SIZE;
        s.kregs[1] = scalar ? 2 : 0;
        add(std::format("disabled memory z={}", z), e.encode_rm_mem(), s).enable_paging = true;
        s.kregs[1] = 1;
        add(std::format("active memory z={}", z), e.encode_rm_mem(), s, 14).enable_paging = true;
      }
      e.z = false;
      auto pair = [&](const char *desc, u64 a, u64 b, u32 mxcsr, bool trap) {
        put(s.xmm[1], 0, a);
        put(s.xmm[2], 0, b);
        s.mxcsr = mxcsr;
        add(desc, e.encode_rr(), s, trap ? 19 : -1);
      };
      pair("signaling NaN", inf + 1, one, 0x1f04, true);
      pair("two quiet NaNs", inf + tiny / 2 + 1, inf + tiny / 2 + 2, 0x1f04, false);
      pair("denormal", sign | 1, two, 0x1e84, true);
      pair("denormal DAZ", sign | 1, two, 0x1ec4, false);
      pair("overflow exact significand", inf - 1, sub ? sign | (inf - 1) : two, 0x1b84, true);
      pair("overflow inexact significand", inf - 1, overflow_rhs, 0x1b84, true);
      if (sub) {
        // The difference of adjacent normal inputs can be the
        // smallest subnormal. Unmasked underflow traps even if exact.
        pair("tiny exact", tiny + 1, tiny, 0x1784, true);
        pair("tiny exact FTZ", tiny + 1, tiny, 0x9784, true);
        pair("tiny masked FTZ", tiny, tiny + 1, 0x9f84, false);
        pair("precision", one, tie, 0x0f84, true);
        pair("negative zero", sign, 0, 0x1f84, false);
        pair("cancel down", one, one, 0x3f84, false);
        pair("cancel nearest", one, one, 0x1f84, false);
      } else {
        pair("tiny exact", tiny, half, 0x1784, true);
        pair("tiny exact FTZ", tiny, half, 0x9784, true);
        pair("tiny masked FTZ", tiny | sign, half, 0x9f84, false);
        pair("tiny inexact", tiny + 1, half + 1, 0x1784, true);
        pair("precision", one + 1, factor, 0x0f84, true);
      }
      if (!scalar) {
        // With lane 1 enabled invalid suppresses the range flags of
        // lane 0. With just lane 0 enabled report overflow instead.
        put(s.xmm[1], 1, inf);
        put(s.xmm[2], 1, invalid_rhs);
        for (u64 mask : {1, 3}) {
          s.kregs[1] = mask;
          pair(mask == 1 ? "overflow alone" : "overflow and invalid",
               inf - 1, overflow_rhs, 0x1b04, true);
        }
      }

      // (1 + one ulp) * 1.5 and 1 - 2^(-precision-1) are ties.
      // Try both signs with a different MXCSR.RC and unmasked PE.
      s.kregs[1] = 1;
      s.mxcsr = 0x0f84;
      e.b = true;
      for (int rc = 0; rc < 4; rc++) {
        e.LL = rc;
        for (bool neg : {false, true}) {
          put(s.xmm[1], 0, (sub ? one : one + 1) | (neg ? sign : 0));
          put(s.xmm[2], 0, tie | (neg && sub ? sign : 0));
          s.mxcsr = 0x0f84 | ((rc ^ 3) << 13);
          add(std::format("SAE RC={} neg={}", rc, neg), e.encode_rr(), s);
        }
      }
      if (!compat) {
        e.b = false;
        e.LL = scalar ? 0 : 2;
        e.vvvv = 17;
        s.mxcsr = 0x1f84;
        s.xmm[17] = s.xmm[1];
        put(s.xmm[17], 0, two);
        put(s.xmm[17], 1, factor);
        add("source 17", e.encode_rr(), s);
      }
    }
  }
}

// All masked cases have exact results, including merge and passthrough
// elements. Only the unmasked non-power inputs of the 14-bit forms use
// the relative error comparison.
static void add_evex_reciprocals(std::vector<TestCase> &tests) {
  for (int size : {2, 4, 8}) for (bool root : {false, true}) {
    int bits = size * 8;
    u64 sign = 1ULL << (bits - 1);
    u64 tiny = 1ULL << (size == 2 ? 10 : size == 4 ? 23 : 52);
    u64 inf = sign - tiny, one = (inf - tiny) / 2, four = one + 2 * tiny;
    u64 snan = inf + 0x15, qnan = snan | (tiny >> 1);
    auto put = [&](ZmmVal &z, int i, u64 x) { memcpy((u8 *)z.q + size * i, &x, size); };
    for (bool scalar : {false, true}) for (bool compat : {false, true}) {
      for (int ll = 0; ll <= (scalar ? 0 : 2); ++ll) {
        Evex e{.mm=size == 2 ? 6 : 2, .pp=1, .W=size == 8, .LL=ll,
               .vvvv=scalar ? 1 : 0, .rm=2, .opcode=u8(0x4C + 2 * root + scalar)};
        int bytes = scalar ? size : 16 << ll;
        auto label = std::format("{} V{}{}{}{} {} ", compat ? 32 : 64,
                                 root ? "RSQRT" : "RCP", size == 2 ? "" : "14",
                                 scalar ? 'S' : 'P', size == 2 ? 'H' : size == 4 ? 'S' : 'D',
                                 128 << ll);
        ArchState s;
        s.rflags = 0x8D7;
        s.mxcsr = 0x6008;
        for (int i = 0; i < 64 / size; ++i) {
          put(s.xmm[0], i, one + 0x20 + i);
          put(s.xmm[1], i, sign | (one + i));
          put(s.xmm[2], i, i % 2 ? 0 : four);
        }
        auto add = [&](std::string desc, std::vector<u8> code, int fault = -1,
                       u64 addr = DATA_ADDR, u64 mask = ~0ULL) -> TestCase & {
          TestCase t{label + desc, "EVEX reciprocal", std::move(code), s};
          t.compat_mode = compat;
          t.enable_paging = true;
          t.initial.rdi = addr;
          t.initial.kregs[1] = mask;
          t.init_data.resize(65);
          memcpy(t.init_data.data() + (addr == DATA_ADDR + 1), s.xmm[2].q, 64);
          t.expect_fault = fault >= 0;
          t.expected_vector = fault;
          return tests.emplace_back(std::move(t));
        };
        auto load = [&](std::string desc, u64 addr, int fault = -1, u64 mask = ~0ULL) {
          add(desc, e.encode_rm_mem(), fault, addr, mask);
        };
        for (u32 csr : {0x0008, 0x4048, 0xA008, 0xE048}) {
          // The power-of-four subnormal distinguishes DAZ from the
          // default result. An exact tiny reciprocal distinguishes FTZ.
          u64 sub = root ? tiny / 4 : tiny / 2;
          u64 boundary = root ? tiny : 2 * one;
          for (u64 x : {u64(0), sign, inf, sign | inf, snan, sign | qnan,
                        sign | four, sub, sign | sub, boundary, sign | boundary}) {
            auto &t = add(std::format("input {:x} csr={:x}", x, csr), e.encode_rr());
            t.initial.mxcsr = csr;
            put(t.initial.xmm[2], 0, x);
          }
        }
        if (size != 2) {
          auto &t = add("non-power", e.encode_rr());
          put(t.initial.xmm[2], 0, one + tiny + tiny / 2); // 3
          t.approx_elem_bits = bits;
          t.approx_result_bits = bits;
          t.approx_rel_tol = RCP14_TOL;
        }
        load("unaligned", DATA_ADDR + 1);
        load("last", GUEST_MEM_SIZE - bytes);
        load("crossing", GUEST_MEM_SIZE - bytes + 1, 14);
        if (scalar) {
          if (!compat) {
            e.vvvv = 17;
            auto &t = add("V' passthrough", e.encode_rr());
            t.initial.xmm[17] = s.xmm[0];
            e.vvvv = 1;
          }
          e.b = true;
          load("scalar b", GUEST_MEM_SIZE, 6);
          e.b = false;
          for (e.LL = 1; e.LL < 4; ++e.LL)
            add(std::format("scalar LL={}", e.LL), e.encode_rr(), e.LL == 3 ? 6 : -1);
          e.LL = 0;
        } else {
          e.vvvv = 1;
          load("reserved vvvv", GUEST_MEM_SIZE, 6);
          e.vvvv = 0;
          if (ll == 2) {
            e.LL = 3;
            load("reserved length", GUEST_MEM_SIZE, 6);
            e.LL = ll;
          }
          e.b = true;
          add("register b", e.encode_rr(), amd_host() ? -1 : 6);
          load("broadcast", DATA_ADDR);
          load("last broadcast", GUEST_MEM_SIZE - size);
          load("crossing broadcast", GUEST_MEM_SIZE - size + 1, 14);
          e.aaa = 1;
          load("inactive broadcast", GUEST_MEM_SIZE, -1, 0);
        }
        e.b = false;
        e.aaa = 1;
        if (!scalar) {
          load("inactive tail", GUEST_MEM_SIZE - size, -1, 1);
          load("active tail", GUEST_MEM_SIZE - size, 14, 2);
        }
        for (bool z : {false, true}) {
          e.z = z;
          add(z ? "zero" : "merge", e.encode_rr(), -1, DATA_ADDR, 0xAAAAAAAA);
          load(z ? "inactive zero" : "inactive merge", GUEST_MEM_SIZE, -1, 0);
        }
        e.aaa = 0;
        load("zero without mask", GUEST_MEM_SIZE, 6);
      }
    }
  }
}

// RCP, RSQRT and ROUND take a single arithmetic input. Scalar VEX
// forms copy the rest of XMM from vvvv, packed forms reserve vvvv.
static void add_reciprocal_round_tests(std::vector<TestCase> &tests) {
  // VRCP14SS preserves the smallest normal at the RCP flush boundary.
  for (u32 input : {0x7e800000u, 0xfe800000u}) {
    Evex e{.mm = 2, .pp = 1, .vvvv = 1, .rm = 2, .opcode = 0x4d};
    TestCase tc{std::format("vrcp14ss FTZ input {:08x}", input), "SIMD reciprocal", e.encode_rr()};
    tc.initial.mxcsr = 0x9f80;
    tc.initial.xmm[2].set<u32>(0, input);
    tests.push_back(std::move(tc));
  }
  struct Op { const char *name; u8 opcode; bool scalar; };
  for (Op op : {Op{"rcpps", 0x53, false}, {"rcpss", 0x53, true},
                {"roundpd", 9, false}, {"roundps", 8, false},
                {"roundsd", 11, true}, {"roundss", 10, true},
                {"rsqrtps", 0x52, false}, {"rsqrtss", 0x52, true}}) {
    bool round = op.opcode < 0x10, dbl = round && (op.opcode & 1);
    if (round && !host_has(feature::SSE4_1)) continue;
    int elem = dbl ? 8 : 4;
    for (bool compat : {false, true}) {
      using Code = std::vector<u8>;
      auto form = [&](std::string kind, Code code, int vl, bool legacy = false) {
        int bytes = op.scalar ? elem : vl;
        auto add = [&](std::string name, Code insn, u8 imm, int vector = -1) -> TestCase & {
          if (round) insn.push_back(imm);
          TestCase tc{std::format("{} {} {} {}", compat ? 32 : 64, op.name, kind, name),
                      round ? "SIMD round" : "SIMD reciprocal", std::move(insn)};
          tc.compat_mode = compat;
          tc.expect_fault = vector >= 0;
          tc.expected_vector = vector;
          if (op.scalar) {
            auto &base = tc.initial.xmm[legacy ? 0 : 1];
            // A signaling NaN in the passthrough must not raise invalid.
            base.lo = 0x7f80012312345678;
            base.hi = 0xfff0000000000456;
          }
          return tests.emplace_back(std::move(tc));
        };
        auto approx = [&](TestCase &tc) {
          tc.approx_elem_bits = 32;
          tc.approx_result_bits = 8 * bytes;
          tc.approx_rel_tol = SSE_RCP_TOL;
        };
        if (!round) {
          // Compare zero, infinity, quieted NaNs and the indefinite
          // result bit for bit. RCP flushes even at exactly 2^126.
          bool rcp = op.opcode == 0x53;
          for (u32 mag : {0u, 1u, 0x007fffffu, 0x00800000u, 0x3f800000u,
                          0x7e7fffffu, 0x7e800000u, 0x7e800001u, 0x7f7fffffu,
                          0x7f800000u, 0x7f800123u, 0x7fc00456u}) {
            for (u32 sign : {0u, 0x80000000u}) {
              auto &tc = add(std::format("input {:08x}", mag | sign), code, 0);
              tc.initial.mxcsr = 0; // all unmasked, no DAZ or FTZ
              for (int i = 0; i < bytes / 4; ++i)
                tc.initial.xmm[2].set<u32>(i, mag | sign);
              if (mag >= 0x00800000 && (rcp ? mag < 0x7e800000 : !sign && mag < 0x7f800000))
                approx(tc);
            }
          }
          for (int rc = 0; rc < 4; ++rc) {
            auto &tc = add(std::format("normal RC={}", rc), code, 0);
            tc.initial.mxcsr = 0x8044 | (rc << 13);
            constexpr u32 inputs[] = {0x3f98f7ff, 0x3f810fff, 0x401c8fff, 0x40021fff,
                                      0x40000000, 0x40800000, 0x40a00000, 0x40c00000};
            memcpy(&tc.initial.xmm[2], inputs, bytes);
            approx(tc);
          }
        } else {
          u64 sign = 1ULL << (8 * elem - 1);
          u64 half = dbl ? 0x3fe0000000000000 : 0x3f000000;
          u64 tie = dbl ? 0x4004000000000000 : 0x40200000; // 2.5
          u64 snan = dbl ? 0x7ff0000000000123 : 0x7f800123;
          auto reg = [&](std::string name, u8 imm, u64 x, u32 mxcsr, int vector = -1)
              -> TestCase & {
            auto &tc = add(name, code, imm, vector);
            tc.initial.mxcsr = mxcsr;
            for (int i = 0; i < bytes / elem; ++i) {
              u64 v = x ^ ((i & 1) ? sign : 0);
              memcpy((u8 *)&tc.initial.xmm[2] + i * elem, &v, elem);
            }
            return tc;
          };
          // Keep the MXCSR direction different from imm[1:0].
          for (int imm = 0; imm < 16; ++imm) {
            u32 mxcsr = 0x1f84 | (((imm ^ 3) & 3) << 13);
            reg(std::format("tie imm={}", imm), imm, tie, mxcsr);
            reg(std::format("negative half imm={}", imm + 240), imm | 0xf0, sign | half, mxcsr);
          }
          reg("negative denormal", 1, sign | 1, 0x1e84);
          reg("negative denormal DAZ", 1, sign | 1, 0x1ec4);
          reg("precision", 0, half, 0x0f84, 19);
          reg("suppress precision", 8, half, 0x0f84);
          reg("masked invalid", 0, snan, 0x1f84);
          reg("unmasked invalid", 8, snan, 0x1f04, 19);
          reg("OSXMMEXCPT clear", 8, snan, 0x1f04, 6).cr4_override = guest_cr4() & ~(1ULL << 10);
          auto &tc = reg("last lane SNaN", 0, tie, 0x1f04, op.scalar ? -1 : 19);
          memcpy((u8 *)&tc.initial.xmm[2] + vl - elem, &snan, elem);
        }

        code.back() = 7; // [rdi] or [edi]
        auto mem = [&](std::string name, u64 addr, int vector = -1) -> TestCase & {
          auto &tc = add(name, code, 0x02, vector);
          tc.initial.rdi = addr;
          tc.enable_paging = true;
          if (addr == DATA_ADDR || addr == DATA_ADDR + 1) {
            tc.init_data.resize(bytes + addr - DATA_ADDR);
            for (int i = 0; i < bytes / elem; ++i) {
              u64 v = dbl ? 0x3ff4000000000000 : 0x3fa00000; // 1.25
              v += u64(i) << (dbl ? 52 : 23);
              memcpy(tc.init_data.data() + (addr - DATA_ADDR) + i * elem, &v, elem);
            }
          }
          if (!round && vector < 0) approx(tc);
          return tc;
        };
        if (legacy && !op.scalar) {
          mem("aligned", DATA_ADDR);
          mem("misaligned", DATA_ADDR + 1, 13);
          if (host_mxcsr_mask() & (1u << 17))
            mem("misaligned MM", DATA_ADDR + 1).initial.mxcsr |= 1u << 17;
          mem("unmapped", GUEST_MEM_SIZE, 14);
        } else {
          mem("unaligned", DATA_ADDR + 1);
          mem("ends at page", GUEST_MEM_SIZE - bytes);
          mem("crosses page", GUEST_MEM_SIZE - bytes + 1, 14);
        }
        auto &state = mem(legacy ? "OSFXSR clear" : "OSXSAVE clear", GUEST_MEM_SIZE, 6);
        state.cr4_override = guest_cr4() & ~(legacy ? CR4_OSFXSR : CR4_OSXSAVE);
        if (!legacy && !op.scalar) {
          code[2] ^= 8; // encoded vvvv must be 1111
          mem("reserved vvvv", GUEST_MEM_SIZE, 6);
        }
      };
      Code legacy;
      if (round) legacy.push_back(0x66);
      else if (op.scalar) legacy.push_back(0xf3);
      legacy.push_back(0x0f);
      if (round) legacy.push_back(0x3a);
      legacy.insert(legacy.end(), {op.opcode, 0xc2});
      form("legacy", legacy, 16, true);
      if (host_has(feature::AVX)) {
        Vex v{.mm = round ? 3 : 1, .pp = round ? 1 : op.scalar ? 2 : 0, .W = true,
              .vvvv = op.scalar ? 1 : 0, .rm = 2, .opcode = op.opcode};
        form("VEX.128", v.encode_rr(), 16);
        v.L = true;
        form(op.scalar ? "VEX.L1" : "VEX.256", v.encode_rr(), op.scalar ? 16 : 32);
      }
    }
  }
}

// SDM Vol. 2B pp. 4-646–654. SHUFPS repeats the immediate in each
// 128-bit lane. SHUFPD consumes a different pair of bits per lane.
static void add_shuffle_controls(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) for (bool pd : {false, true}) {
    int n = pd ? 8 : 4;
    ArchState s;
    for (int i = 0; i < 16; i++) {
      s.xmm[0].set<u32>(i, 0x11110000 + i);
      s.xmm[1].set<u32>(i, 0x22220000 + i);
      s.xmm[2].set<u32>(i, 0x33330000 + i);
    }
    // Include SNaNs and denormals with all FP exceptions unmasked.
    s.xmm[2].q[0] = 0x7FF000007F800123;
    s.xmm[1].q[1] = 1;
    s.mxcsr = 0;
    auto add = [&](std::string desc, std::vector<u8> code, u64 addr = DATA_ADDR,
                   int fault = -1, u64 mask = 0) {
      auto name = std::format("{} SHUF{} {}", compat ? 32 : 64, pd ? "PD" : "PS", desc);
      TestCase t{name, "SHUF controls", std::move(code), s};
      t.compat_mode = compat;
      t.enable_paging = true;
      t.initial.rdi = addr;
      t.initial.kregs[1] = mask;
      t.expect_fault = fault >= 0;
      t.expected_vector = fault;
      t.init_data.resize(65);
      memcpy(t.init_data.data(), s.xmm[2].q, 64);
      tests.push_back(std::move(t));
    };
    auto legacy = [&](u8 rm, u8 imm) {
      std::vector<u8> code = {0x0F,0xC6,rm,imm};
      if (pd) code.insert(code.begin(), 0x66);
      return code;
    };
    for (u8 imm : {0, 0x1B, 0x96, 0xE4, 0xFF}) {
      add(std::format("legacy imm={:02x}", imm), legacy(0xC2, imm));
      add(std::format("legacy mem imm={:02x}", imm), legacy(7, imm));
    }
    add("legacy unaligned", legacy(7, 0x96), DATA_ADDR + 1, 13);
    add("legacy unmapped", legacy(7, 0x96), GUEST_MEM_SIZE, 14);
    auto lock = legacy(7, 0x96);
    lock.insert(lock.begin(), 0xF0);
    add("legacy LOCK", lock, GUEST_MEM_SIZE, 6);

    // Address generation must include the trailing immediate.
    if (!compat) {
      auto rip = [&](std::string name, std::vector<u8> code) {
        code[code.size() - 2] = 5;
        u32 disp = DATA_ADDR - (CODE_ADDR + code.size() + 4);
        code.insert(code.end() - 1, {u8(disp),u8(disp >> 8),u8(disp >> 16),u8(disp >> 24)});
        add(name + " RIP", code);
      };
      rip("legacy", legacy(7, 0xE4));
      if (host_has(feature::AVX))
        rip("VEX", Vex{.pp=pd, .L=true, .vvvv=1, .opcode=0xC6}.encode_rm_mem_imm(0xE4));
      if (host_has(feature::AVX512F))
        rip("EVEX", Evex{.pp=pd, .W=pd, .LL=2, .vvvv=1, .opcode=0xC6}.encode_rm_mem_imm(0xE4));
    }

    if (host_has(feature::AVX)) for (bool l : {false, true}) {
      Vex v{.pp=pd, .L=l, .vvvv=1, .rm=2, .opcode=0xC6};
      auto form = l ? "VEX256 " : "VEX128 ";
      for (u8 imm : {0, 0x1B, 0x96, 0xE4, 0xFF})
        add(std::format("{}imm={:02x}", form, imm), v.encode_rr_imm(imm));
      add(std::string(form) + "mem", v.encode_rm_mem_imm(0x96), DATA_ADDR + 1);
      add(std::string(form) + "crossing", v.encode_rm_mem_imm(0), GUEST_MEM_SIZE - (l ? 31 : 15), 14);
      v.W = true;
      v.reg = 2;
      add(std::string(form) + "WIG alias", v.encode_rr_imm(0x96));
    }

    if (!host_has(feature::AVX512F)) continue;
    for (int ll : {0, 1, 2}) {
      if (ll < 2 && !host_has(feature::AVX512VL)) continue;
      Evex e{.pp=pd, .W=pd, .LL=ll, .vvvv=1, .rm=2, .opcode=0xC6};
      auto form = std::format("EVEX{} ", 128 << ll);
      for (int imm = 0; imm < 256; imm++)
        add(std::format("{}imm={:02x}", form, imm), e.encode_rr_imm(imm));
      add(form + "mem", e.encode_rm_mem_imm(0x96), DATA_ADDR + 1);
      add(form + "broadcast", e.encode_rm_bcast_imm(0x96));
      e.aaa = 1;
      add(form + "merge", e.encode_rr_imm(0x96), DATA_ADDR, -1, 0x5555);
      e.z = true;
      add(form + "zero", e.encode_rm_mem_imm(0x96), DATA_ADDR, -1, 0xAAAA);
      // E4NF loads the operand even when no result element is active.
      add(form + "zero mask", e.encode_rm_mem_imm(0), GUEST_MEM_SIZE, 14);
      add(form + "first only", e.encode_rm_mem_imm(0), GUEST_MEM_SIZE - n, 14, 1);
      add(form + "broadcast zero mask", e.encode_rm_bcast_imm(0), GUEST_MEM_SIZE, 14);
      add(form + "broadcast last", e.encode_rm_bcast_imm(0x1B), GUEST_MEM_SIZE - n, -1, 0xAAAA);
      e.b = true;
      add(form + "register b", e.encode_rr_imm(0x96), DATA_ADDR, amd_host() ? -1 : 6, 0x5555);
      e.b = false;
      e.W = !pd;
      add(form + "reserved W", e.encode_rm_mem_imm(0), GUEST_MEM_SIZE, 6);
    }
  }
}

// SQRT uses a reserved vvvv for packed operands and a real first
// source (bits above the scalar in XMM) for scalar VEX/EVEX forms.
static void add_sqrt_status(std::vector<TestCase> &tests) {
  constexpr const char *names[] = {"SQRTPS", "SQRTPD", "SQRTSS", "SQRTSD"};
  constexpr u8 prefix[] = {0, 0x66, 0xF3, 0xF2};
  for (bool compat : {false, true}) for (int pp : {0,1,2,3}) {
    bool scalar = pp >= 2, dbl = pp & 1;
    int n = dbl ? 8 : 4;
    u64 sign = 1ULL << (8 * n - 1);
    u64 one = dbl ? 0x3FF0000000000000 : 0x3F800000;
    u64 two = dbl ? 0x4000000000000000 : 0x40000000;
    u64 inf = dbl ? 0x7FF0000000000000 : 0x7F800000;
    u64 snan = inf + 0x345, qnan = snan | (1ULL << (dbl ? 51 : 22));
    auto put = [&](ZmmVal &v, int i, u64 value) {
      if (dbl) v.set<u64>(i, value);
      else v.set<u32>(i, value);
    };
    for (int enc : {0,1,2}) for (int ll : {0,1,2}) {
      bool vex = enc == 1, evex = enc == 2;
      if (ll && (scalar || !enc || (vex && ll == 2))) continue;
      if (vex && !host_has(feature::AVX)) continue;
      if (evex && (!host_has(feature::AVX512F) ||
                   (!scalar && ll < 2 && !host_has(feature::AVX512VL)))) continue;
      int bytes = scalar ? n : 16 << ll;
      auto label = std::format("{} {} {}{} ", compat ? 32 : 64, names[pp],
                               evex ? "EVEX" : vex ? "VEX" : "legacy", 128 << ll);
      Vex v{.pp=pp, .L=bool(ll), .vvvv=scalar, .rm=2, .opcode=0x51};
      Evex e{.pp=pp, .W=dbl, .LL=ll, .vvvv=scalar, .rm=2, .opcode=0x51};
      auto encode = [&](bool mem) {
        if (vex) return mem ? v.encode_rm_mem() : v.encode_rr();
        if (evex) return mem ? e.encode_rm_mem() : e.encode_rr();
        std::vector<u8> op = {0x0F, 0x51, u8(mem ? 7 : 0xC2)};
        if (pp) op.insert(op.begin(), prefix[pp]);
        return op;
      };
      ArchState s;
      for (int i = 0; i < 64 / n; i++) {
        put(s.xmm[0], i, qnan + i);
        put(s.xmm[1], i, snan + i);
        put(s.xmm[2], i, one);
      }
      auto add = [&](std::string desc, std::vector<u8> code, u64 value,
                     u32 mxcsr = 0x1F84, int fault = -1, u64 addr = DATA_ADDR,
                     u64 mask = ~0ULL) -> TestCase & {
        TestCase t{label + desc, "SQRT status", std::move(code), s};
        t.initial.rdi = addr;
        t.initial.mxcsr = mxcsr;
        t.initial.kregs[1] = mask;
        put(t.initial.xmm[2], 0, value);
        t.init_data.resize(65);
        memcpy(t.init_data.data() + (addr == DATA_ADDR+1), t.initial.xmm[2].q, 64);
        t.compat_mode = compat;
        t.enable_paging = true;
        t.expect_fault = fault >= 0;
        t.expected_vector = fault;
        return tests.emplace_back(std::move(t));
      };
      auto rr = encode(false), mem = encode(true);
      for (u64 val : {u64(0), sign, one, one | sign, inf, inf | sign, snan, qnan,
                      qnan | sign, u64(1), sign | 1, inf - 1})
        add(std::format("bits={:x}", val), rr, val);
      for (int rc = 0; rc < 4; rc++)
        add(std::format("MXCSR RC={}", rc), rr, two, 0x1F84 | (rc << 13));
      add("DAZ negative", rr, sign | 1, 0x1FC4);
      add("FTZ", rr, 1, 0x9F84);
      add("invalid sticky", rr, one | sign, 0x1F05, 19);
      add("denormal", rr, 1, 0x1E84, 19);
      add("precision", rr, two, 0x0F84, 19);
      add("QNaN invalid unmasked", rr, qnan, 0x1F04);
      add("SNaN OSXMMEXCPT clear", rr, snan, 0x1F04, 6).cr4_override =
          guest_cr4() & ~(1ULL << 10);
      add("mem", mem, two);
      add("unaligned", mem, two, 0x1F84, !enc && !scalar ? 13 : -1, DATA_ADDR + 1);
      add("last", mem, two, 0x1F84, -1, GUEST_MEM_SIZE - bytes);
      add("unmapped", mem, two, 0x1F84, 14, GUEST_MEM_SIZE);
      if (!enc) {
        mem.insert(mem.begin(), 0xF0);
        add("LOCK", mem, one, 0x1F84, 6, GUEST_MEM_SIZE);
      }
      if (vex) {
        v.W = true;
        v.reg = 2;
        add("WIG alias", v.encode_rr(), two);
        if (!scalar) {
          v.vvvv = 1;
          add("reserved vvvv", v.encode_rm_mem(), one, 0x1F84, 6, GUEST_MEM_SIZE);
        } else {
          v.L = true;
          add("LIG", v.encode_rr(), two);
        }
      }
      if (!evex) continue;
      if (!scalar) {
        Evex bad = e;
        bad.vvvv = 1;
        add("reserved vvvv", bad.encode_rm_mem(), one, 0x1F84, 6, GUEST_MEM_SIZE);
        add("broadcast", e.encode_rm_bcast(), two);
        add("broadcast crossing", e.encode_rm_bcast(), one, 0x1F84, 14, GUEST_MEM_SIZE - n + 1);
      } else {
        add("reserved b", e.encode_rm_bcast(), one, 0x1F84, 6, GUEST_MEM_SIZE);
      }
      e.aaa = 1;
      // A masked scalar must still copy the other XMM elements.
      add("merge suppress invalid", e.encode_rr(), snan, 0x1F04, -1, DATA_ADDR, 0xAAAA);
      add("masked mem", e.encode_rm_mem(), two, 0x1F84, -1, GUEST_MEM_SIZE, 0);
      add("first only", e.encode_rm_mem(), two, 0x1F84, -1, GUEST_MEM_SIZE - n, 1);
      add("first crosses", e.encode_rm_mem(), two, 0x1F84, 14, GUEST_MEM_SIZE - n + 1, 1);
      e.z = true;
      add("zero suppress invalid", e.encode_rr(), one | sign, 0x1F04, -1, DATA_ADDR, 0xAAAA);
      if (!scalar) {
        add("masked broadcast", e.encode_rm_bcast(), snan, 0x1F04, -1, GUEST_MEM_SIZE, 0);
        add("second faults", e.encode_rm_mem(), one, 0x1F84, 14, GUEST_MEM_SIZE - n, 2);
        put(s.xmm[2], 1, snan);
        add("precision and invalid", e.encode_rr(), two, 0x0F04, 19, DATA_ADDR, 3);
        add("precision only", e.encode_rr(), two, 0x0F04, 19, DATA_ADDR, 1);
        put(s.xmm[2], 1, one);
      }
      if (scalar || ll == 2) {
        // ER on a register selects rounding here and implies SAE.
        e.b = true;
        for (int rc = 0; rc < 4; rc++) {
          e.LL = rc;
          add(std::format("ER={}", rc), e.encode_rr(), two, 0x0F84 | ((rc ^ 3) << 13));
          add(std::format("SAE={}", rc), e.encode_rr(), snan, 0x1F04);
        }
      }
    }
  }
}

// Force a page fault if execution reaches the load. CR0.EM disables
// legacy SSE. VEX and EVEX instead require OSXSAVE and XCR0 state.
static void add_shuf_sqrt_state(std::vector<TestCase> &tests) {
  constexpr u8 prefix[] = {0, 0x66, 0xF3, 0xF2};
  constexpr const char *suffix[] = {"PS", "PD", "SS", "SD"};
  for (bool compat : {false, true}) for (bool shuf : {false, true}) {
    for (int pp : {0, 1, 2, 3}) {
      bool scalar = pp >= 2;
      if (scalar && shuf) continue;
      u8 op = shuf ? 0xC6 : 0x51;
      auto check = [&](std::string enc, std::vector<u8> code) {
        if (shuf) code.push_back(0x96);
        bool legacy = enc == "legacy";
        auto add = [&](std::string control, int vector, u32 cr0 = 0) -> TestCase & {
          std::string name = std::format("{} {}{} {} {}", compat ? 32 : 64,
                                         shuf ? "SHUF" : "SQRT", suffix[pp], enc, control);
          TestCase t{name, "SHUF SQRT state", code, {.rdi = GUEST_MEM_SIZE}};
          t.compat_mode = compat;
          t.enable_paging = true;
          t.expected_vector = vector;
          t.expect_fault = vector >= 0;
          if (cr0) {
            // Define flags with CMP ECX,ECX after MOV CR0,RAX.
            t.code.insert(t.code.begin(), {0x0F,0x22,0xC0, 0x39,0xC9});
            t.initial.rax = 0x80000011 | cr0;
          }
          return tests.emplace_back(std::move(t));
        };
        add("unmapped control", 14);
        add("TS", 7, 8);
        add("EM", legacy ? 6 : 14, 4);
        if (legacy) {
          add("OSFXSR clear", 6).cr4_override = guest_cr4() & ~CR4_OSFXSR;
          if (!scalar && (host_mxcsr_mask() & (1u << 17))) {
            auto &mm = add("unaligned MM", -1);
            mm.initial.mxcsr |= 1u << 17;
            mm.initial.rdi = DATA_ADDR + 1;
          }
        } else {
          add("OSXSAVE clear", 6).cr4_override = guest_cr4() & ~CR4_OSXSAVE;
          add("missing state", 6).xcr0_override = enc == "VEX" ? 3 : 7;
        }
      };
      std::vector<u8> legacy = {0x0F, op, 7};
      if (pp) legacy.insert(legacy.begin(), prefix[pp]);
      check("legacy", legacy);
      if (host_has(feature::AVX)) {
        Vex v{.pp=pp, .L=!scalar, .vvvv=shuf || scalar, .opcode=op};
        check("VEX", v.encode_rm_mem());
      }
      if (host_has(feature::AVX512F)) {
        Evex e{.pp=pp, .W=bool(pp & 1), .LL=scalar ? 0 : 2, .vvvv=shuf || scalar, .opcode=op};
        check("EVEX", e.encode_rm_mem());
      }
    }
  }
}

void add_avx_fp_tests(std::vector<TestCase> &tests) {
  add_shuf_sqrt_state(tests);
  add_sqrt_status(tests);
  add_shuffle_controls(tests);
  add_reciprocal_round_tests(tests);
  add_evex_reciprocals(tests);
  add_binary_status_tests(tests, 0x59); // MUL
  add_binary_status_tests(tests, 0x5c); // SUB
  // =====================================================================
  // Packed FP arithmetic — EVEX.0F map
  //
  // Binary: dst = src1 (vvvv) op src2 (rm)
  //   VADDPS:  NP 0F 58, W0     VADDPD:  66 0F 58, W1
  //   VSUBPS:  NP 0F 5C, W0     VSUBPD:  66 0F 5C, W1
  //   VMULPS:  NP 0F 59, W0     VMULPD:  66 0F 59, W1
  //   VDIVPS:  NP 0F 5E, W0     VDIVPD:  66 0F 5E, W1
  //   VMINPS:  NP 0F 5D, W0     VMINPD:  66 0F 5D, W1
  //   VMAXPS:  NP 0F 5F, W0     VMAXPD:  66 0F 5F, W1
  //   VANDPS:  NP 0F 54, W0     VANDPD:  66 0F 54, W1
  //   VANDNPS: NP 0F 55, W0     VANDNPD: 66 0F 55, W1
  //   VORPS:   NP 0F 56, W0     VORPD:   66 0F 56, W1
  //   VXORPS:  NP 0F 57, W0     VXORPD:  66 0F 57, W1
  //   VUNPCKLPS: NP 0F 14, W0   VUNPCKLPD: 66 0F 14, W1
  //   VUNPCKHPS: NP 0F 15, W0   VUNPCKHPD: 66 0F 15, W1
  //
  // Unary: dst = op(src)
  //   VSQRTPS: NP 0F 51, W0     VSQRTPD:  66 0F 51, W1
  // =====================================================================

  std::string cat;

  // --- Helper: common initial state for packed f64 binary ops ---
  auto make_pd_state = []() {
    ArchState s;
    double v1[] = {1.5, 2.5, 3.5, 4.5, 5.5, 6.5, 7.5, 8.5};
    double v2[] = {10.0, 20.0, 30.0, 40.0, 50.0, 60.0, 70.0, 80.0};
    memcpy(s.xmm[1].q, v1, 64);
    memcpy(s.xmm[2].q, v2, 64);
    // dst (xmm0) with sentinel for merging mask tests
    for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;
    return s;
  };

  // --- Helper: common initial state for packed f32 binary ops ---
  auto make_ps_state = []() {
    ArchState s;
    float v1[] = {1.5f, 2.5f, 3.5f, 4.5f, 5.5f, 6.5f, 7.5f, 8.5f,
                  9.5f, 10.5f, 11.5f, 12.5f, 13.5f, 14.5f, 15.5f, 16.5f};
    float v2[] = {10.0f, 20.0f, 30.0f, 40.0f, 50.0f, 60.0f, 70.0f, 80.0f,
                  90.0f, 100.0f, 110.0f, 120.0f, 130.0f, 140.0f, 150.0f, 160.0f};
    memcpy(s.xmm[1].q, v1, 64);
    memcpy(s.xmm[2].q, v2, 64);
    for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;
    return s;
  };

  // --- Helper: make memory-source init_data from ZmmVal ---
  auto zmm_to_data = [](const ZmmVal &v) {
    std::vector<u8> d(64);
    memcpy(d.data(), v.q, 64);
    return d;
  };

  // Macro-like helper: generate reg-reg, reg-mem, and broadcast tests for a
  // packed binary FP instruction (PD variant).
  auto add_pd_binary = [&](const char *name, u8 opcode) {
    Evex e;
    e.mm = 1; e.pp = 1; e.W = true; e.opcode = opcode;
    e.reg = 0; e.vvvv = 1; e.rm = 2;

    ArchState s = make_pd_state();
    // reg-reg + writemask
    add_evex_rr_tests(tests, cat, name, e, s, 0x6, 0x55);

    // reg <- [rdi] memory source
    ArchState sm = s;
    sm.rdi = DATA_ADDR;
    add_evex_rm_tests(tests, cat, name, e, sm, 0x2, zmm_to_data(s.xmm[2]), 0x55);
    // Only the element-wise cases, excluding VUNPCKL/H.
    if (opcode != 0x14 && opcode != 0x15)
      add_evex_page_tests(tests, cat, name, e, GUEST_MEM_SIZE - 8, 1, 2);

    // broadcast f64 from [rdi]
    double bcast_val = 42.0;
    std::vector<u8> bdata(8);
    memcpy(bdata.data(), &bcast_val, 8);
    ArchState sb = s;
    sb.rdi = DATA_ADDR;
    add_evex_bcast_tests(tests, cat, name, e, sb, 0x2, bdata);
  };

  // Same for PS variant.
  auto add_ps_binary = [&](const char *name, u8 opcode) {
    Evex e;
    e.mm = 1; e.pp = 0; e.W = false; e.opcode = opcode;
    e.reg = 0; e.vvvv = 1; e.rm = 2;

    ArchState s = make_ps_state();
    add_evex_rr_tests(tests, cat, name, e, s, 0x6, 0x5555);

    ArchState sm = s;
    sm.rdi = DATA_ADDR;
    add_evex_rm_tests(tests, cat, name, e, sm, 0x2, zmm_to_data(s.xmm[2]), 0x5555);
    if (opcode != 0x14 && opcode != 0x15)
      add_evex_page_tests(tests, cat, name, e, GUEST_MEM_SIZE - 4, 1, 2);

    float bcast_val = 42.0f;
    std::vector<u8> bdata(4);
    memcpy(bdata.data(), &bcast_val, 4);
    ArchState sb = s;
    sb.rdi = DATA_ADDR;
    add_evex_bcast_tests(tests, cat, name, e, sb, 0x2, bdata);
  };

  // VEX misaligned memory helpers (all VEX computational → align=no)
  std::vector<u8> adata(64, 0x42);
  auto add_vok = [&](const std::string &name, std::vector<u8> code,
                         std::initializer_list<unsigned> vector_inputs = {}) {
    TestCase tc; tc.name = name; tc.category = cat;
    tc.code = std::move(code);
    tc.initial = {.rdi = DATA_ADDR + 1};
    for (unsigned reg : vector_inputs)
      tc.initial.xmm[reg] = {};
    tc.xmm_mask = 0x1; tc.init_data = adata;
    tests.push_back(std::move(tc));
  };
  // VEX binary: reg=0, vvvv=1, [rdi]
  auto vex_bin = [](int pp, u8 op, bool L) {
    Vex v; v.mm = 1; v.pp = pp; v.W = false; v.opcode = op;
    v.reg = 0; v.vvvv = 1; v.L = L;
    return v.encode_rm_mem();
  };
  // VEX unary: reg=0, vvvv=0, [rdi]
  auto vex_un = [](int pp, u8 op, bool L) {
    Vex v; v.mm = 1; v.pp = pp; v.W = false; v.opcode = op;
    v.reg = 0; v.vvvv = 0; v.L = L;
    return v.encode_rm_mem();
  };

  // ---- Packed FP arithmetic ----
  cat = "AVX FP packed";

  add_pd_binary("VADDPD",  0x58);
  add_ps_binary("VADDPS",  0x58);
  add_vok("VADDPS xmm,[rdi] misaligned", vex_bin(0, 0x58, false), {1});
  add_vok("VADDPS ymm,[rdi] misaligned", vex_bin(0, 0x58, true), {1});
  add_vok("VADDPD xmm,[rdi] misaligned", vex_bin(1, 0x58, false), {1});
  add_vok("VADDPD ymm,[rdi] misaligned", vex_bin(1, 0x58, true), {1});
  add_pd_binary("VSUBPD",  0x5C);
  add_ps_binary("VSUBPS",  0x5C);
  add_vok("VSUBPS xmm,[rdi] misaligned", vex_bin(0, 0x5C, false), {1});
  add_vok("VSUBPD xmm,[rdi] misaligned", vex_bin(1, 0x5C, false), {1});
  add_pd_binary("VMULPD",  0x59);
  add_ps_binary("VMULPS",  0x59);
  add_vok("VMULPS xmm,[rdi] misaligned", vex_bin(0, 0x59, false), {1});
  add_vok("VMULPD xmm,[rdi] misaligned", vex_bin(1, 0x59, false), {1});
  add_pd_binary("VDIVPD",  0x5E);
  add_ps_binary("VDIVPS",  0x5E);
  add_vok("VDIVPS xmm,[rdi] misaligned", vex_bin(0, 0x5E, false), {1});
  add_vok("VDIVPD xmm,[rdi] misaligned", vex_bin(1, 0x5E, false), {1});
  add_pd_binary("VMINPD",  0x5D);
  add_ps_binary("VMINPS",  0x5D);
  add_vok("VMINPS xmm,[rdi] misaligned", vex_bin(0, 0x5D, false), {1});
  add_vok("VMINPD xmm,[rdi] misaligned", vex_bin(1, 0x5D, false), {1});
  add_pd_binary("VMAXPD",  0x5F);
  add_ps_binary("VMAXPS",  0x5F);
  add_vok("VMAXPS xmm,[rdi] misaligned", vex_bin(0, 0x5F, false), {1});
  add_vok("VMAXPD xmm,[rdi] misaligned", vex_bin(1, 0x5F, false), {1});

  // ---- Packed FP logical ----
  add_pd_binary("VANDPD",  0x54);
  add_ps_binary("VANDPS",  0x54);
  add_vok("VANDPS xmm,[rdi] misaligned", vex_bin(0, 0x54, false), {1});
  add_vok("VANDPD xmm,[rdi] misaligned", vex_bin(1, 0x54, false), {1});
  add_pd_binary("VANDNPD", 0x55);
  add_ps_binary("VANDNPS", 0x55);
  add_vok("VANDNPS xmm,[rdi] misaligned", vex_bin(0, 0x55, false), {1});
  add_vok("VANDNPD xmm,[rdi] misaligned", vex_bin(1, 0x55, false), {1});
  add_pd_binary("VORPD",   0x56);
  add_ps_binary("VORPS",   0x56);
  add_vok("VORPS xmm,[rdi] misaligned", vex_bin(0, 0x56, false), {1});
  add_vok("VORPD xmm,[rdi] misaligned", vex_bin(1, 0x56, false), {1});
  add_pd_binary("VXORPD",  0x57);
  add_ps_binary("VXORPS",  0x57);
  add_vok("VXORPS xmm,[rdi] misaligned", vex_bin(0, 0x57, false), {1});
  add_vok("VXORPD xmm,[rdi] misaligned", vex_bin(1, 0x57, false), {1});

  // No FP exception even on SNaNs and denormals with MXCSR masks
  // clear. VEX.W is ignored. The EVEX broadcast reads one element
  // if any live lane is selected, including the last one.
  for (bool compat : {false, true})
    for (bool pd : {false, true}) {
      std::string name = pd ? "XORPD" : "XORPS";
      auto add = [&](std::string tag, std::vector<u8> code, ArchState s,
                     std::vector<u8> data = {}, int fault = -1) {
        tests.push_back({.name = std::move(tag),
                         .category = compat ? "Packed XOR compatibility" : "Packed XOR long mode",
                         .code = std::move(code), .initial = s, .init_data = std::move(data),
                         .expect_fault = fault >= 0, .expected_vector = fault,
                         .compat_mode = compat, .enable_paging = true});
      };
      ArchState s{.rdi = DATA_ADDR, .mxcsr = 0};
      s.xmm[1].q[0] = 0x7FF000017F800001;
      s.xmm[1].q[1] = 1;
      s.xmm[2] = make_ps_state().xmm[2];
      auto src = zmm_to_data(s.xmm[2]);
      auto legacy = s;
      legacy.xmm[0] = s.xmm[1];
      std::vector<u8> code{0x0F,0x57,0x07};
      if (pd) code.insert(code.begin(), 0x66);
      add(name + " legacy memory", code, legacy, src);
      if (compat) {
        code.back() = 0xC2;
        add(name + " legacy register", code, legacy);
      }
      for (bool l : {false, true}) {
        Vex v{.pp = int(pd), .W = !pd, .L = l, .vvvv = 1, .rm = 2, .opcode = 0x57};
        auto tag = std::format("V{} VEX.{}", name, l ? 256 : 128);
        add(tag + " register", v.encode_rr(), s);
        if (compat || l) add(tag + " memory", v.encode_rm_mem(), s, src);
      }
      for (int ll : {0, 1, 2}) {
        Evex e{.pp = int(pd), .W = pd, .LL = ll, .aaa = 1, .vvvv = 1, .rm = 2, .opcode = 0x57};
        auto tag = std::format("V{} EVEX.{}", name, 128 << ll);
        ArchState merge = s;
        merge.kregs[1] = 0x5555;
        if (compat) {
          add(tag + " register", e.encode_rr(), merge);
          add(tag + " memory", e.encode_rm_mem(), merge, src);
        }
        add(tag + " broadcast merge", e.encode_rm_bcast(), merge, src);
        e.z = true;
        unsigned lanes = (128 << ll) / (pd ? 64 : 32);
        auto mask = s;
        mask.rdi = GUEST_MEM_SIZE;
        mask.kregs[1] = 1ULL << lanes;
        add(tag + " broadcast suppressed", e.encode_rm_bcast(), mask);
        mask.kregs[1] >>= 1;
        add(tag + " broadcast fault", e.encode_rm_bcast(), mask, {}, 14);
      }
    }

  // ---- Packed FP unpack/interleave ----
  add_pd_binary("VUNPCKLPD", 0x14);
  add_ps_binary("VUNPCKLPS", 0x14);
  add_vok("VUNPCKLPS xmm,[rdi] misaligned", vex_bin(0, 0x14, false), {1});
  add_vok("VUNPCKLPD xmm,[rdi] misaligned", vex_bin(1, 0x14, false), {1});
  add_pd_binary("VUNPCKHPD", 0x15);
  add_ps_binary("VUNPCKHPS", 0x15);
  add_vok("VUNPCKHPS xmm,[rdi] misaligned", vex_bin(0, 0x15, false), {1});
  add_vok("VUNPCKHPD xmm,[rdi] misaligned", vex_bin(1, 0x15, false), {1});

  // ---- Packed FP unary: VSQRT ----
  {
    Evex e;
    e.mm = 1; e.pp = 1; e.W = true; e.opcode = 0x51;
    e.reg = 0; e.vvvv = 0; e.rm = 1;

    ArchState s;
    double vals[] = {4.0, 9.0, 16.0, 25.0, 36.0, 49.0, 64.0, 81.0};
    memcpy(s.xmm[1].q, vals, 64);
    for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;
    add_evex_rr_tests(tests, cat, "VSQRTPD", e, s, 0x2, 0x55);
    add_evex_page_tests(tests, cat, "VSQRTPD", e, GUEST_MEM_SIZE - 8, 1, 2);
    add_vok("VSQRTPD xmm,[rdi] misaligned", vex_un(1, 0x51, false));
    add_vok("VSQRTPD ymm,[rdi] misaligned", vex_un(1, 0x51, true));
  }
  {
    Evex e;
    e.mm = 1; e.pp = 0; e.W = false; e.opcode = 0x51;
    e.reg = 0; e.vvvv = 0; e.rm = 1;

    ArchState s;
    float vals[] = {4.0f, 9.0f, 16.0f, 25.0f, 36.0f, 49.0f, 64.0f, 81.0f,
                    100.0f, 121.0f, 144.0f, 169.0f, 196.0f, 225.0f, 256.0f, 289.0f};
    memcpy(s.xmm[1].q, vals, 64);
    for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;
    add_evex_rr_tests(tests, cat, "VSQRTPS", e, s, 0x2, 0x5555);
    add_evex_page_tests(tests, cat, "VSQRTPS", e, GUEST_MEM_SIZE - 4, 1, 2);
    add_vok("VSQRTPS xmm,[rdi] misaligned", vex_un(0, 0x51, false));
    add_vok("VSQRTPS ymm,[rdi] misaligned", vex_un(0, 0x51, true));
    // VEX scalar sqrt — no alignment
    add_vok("VSQRTSS xmm,[rdi] misaligned", vex_un(2, 0x51, false), {0});
    add_vok("VSQRTSD xmm,[rdi] misaligned", vex_un(3, 0x51, false), {0});
    // VEX scalar add/sub/mul/div — no alignment
    add_vok("VADDSS xmm,[rdi] misaligned", vex_bin(2, 0x58, false), {1});
    add_vok("VADDSD xmm,[rdi] misaligned", vex_bin(3, 0x58, false), {1});
    add_vok("VSUBSS xmm,[rdi] misaligned", vex_bin(2, 0x5C, false), {1});
    add_vok("VSUBSD xmm,[rdi] misaligned", vex_bin(3, 0x5C, false), {1});
    add_vok("VMULSS xmm,[rdi] misaligned", vex_bin(2, 0x59, false), {1});
    add_vok("VMULSD xmm,[rdi] misaligned", vex_bin(3, 0x59, false), {1});
    add_vok("VDIVSS xmm,[rdi] misaligned", vex_bin(2, 0x5E, false), {1});
    add_vok("VDIVSD xmm,[rdi] misaligned", vex_bin(3, 0x5E, false), {1});
    add_vok("VMINSS xmm,[rdi] misaligned", vex_bin(2, 0x5D, false), {1});
    add_vok("VMINSD xmm,[rdi] misaligned", vex_bin(3, 0x5D, false), {1});
    add_vok("VMAXSS xmm,[rdi] misaligned", vex_bin(2, 0x5F, false), {1});
    add_vok("VMAXSD xmm,[rdi] misaligned", vex_bin(3, 0x5F, false), {1});
    // VEX VRSQRTPS/VRCPPS — no alignment, approximate (~1.5*2^-12 relative error)
    auto add_vok_approx = [&](const std::string &name, std::vector<u8> code, int result_bits) {
      TestCase tc; tc.name = name; tc.category = cat;
      tc.code = std::move(code);
      tc.initial = {.rdi = DATA_ADDR + 1};
      if (result_bits == 32) tc.initial.xmm[1] = xmm_from_u64(0, 0);
      tc.xmm_mask = 0x1; tc.init_data = adata;
      tc.approx_rel_tol = SSE_RCP_TOL; tc.approx_elem_bits = 32;
      tc.approx_result_bits = result_bits;
      tests.push_back(std::move(tc));
    };
    add_vok_approx("VRSQRTPS xmm,[rdi] misaligned", vex_un(0, 0x52, false), 128);
    add_vok_approx("VRSQRTSS xmm,[rdi] misaligned", vex_bin(2, 0x52, false), 32);
    add_vok_approx("VRCPPS xmm,[rdi] misaligned", vex_un(0, 0x53, false), 128);
    add_vok_approx("VRCPSS xmm,[rdi] misaligned", vex_bin(2, 0x53, false), 32);
    // VEX VCMPPS/VCMPPD/VCMPSS/VCMPSD — no alignment
    { auto c = vex_bin(0, 0xC2, false); c.push_back(0); add_vok("VCMPPS xmm,[rdi] misaligned", c, {1}); }
    { auto c = vex_bin(1, 0xC2, false); c.push_back(0); add_vok("VCMPPD xmm,[rdi] misaligned", c, {1}); }
    { auto c = vex_bin(2, 0xC2, false); c.push_back(0); add_vok("VCMPSS xmm,[rdi] misaligned", c, {1}); }
    { auto c = vex_bin(3, 0xC2, false); c.push_back(0); add_vok("VCMPSD xmm,[rdi] misaligned", c, {1}); }
    // VEX VSHUFPS/VSHUFPD — no alignment
    { auto c = vex_bin(0, 0xC6, false); c.push_back(0); add_vok("VSHUFPS xmm,[rdi] misaligned", c, {1}); }
    { auto c = vex_bin(1, 0xC6, false); c.push_back(0); add_vok("VSHUFPD xmm,[rdi] misaligned", c, {1}); }
    // VEX VUCOMISS/VUCOMISD/VCOMISS/VCOMISD — no alignment
    add_vok("VUCOMISS xmm,[rdi] misaligned", vex_un(0, 0x2E, false), {0});
    add_vok("VUCOMISD xmm,[rdi] misaligned", vex_un(1, 0x2E, false), {0});
    add_vok("VCOMISS xmm,[rdi] misaligned", vex_un(0, 0x2F, false), {0});
    add_vok("VCOMISD xmm,[rdi] misaligned", vex_un(1, 0x2F, false), {0});
    // VEX conversions — no alignment
    add_vok("VCVTPS2PD xmm,[rdi] misaligned", vex_un(0, 0x5A, false));
    add_vok("VCVTPD2PS xmm,[rdi] misaligned", vex_un(1, 0x5A, false));
    add_vok("VCVTSS2SD xmm,[rdi] misaligned", vex_bin(2, 0x5A, false), {1});
    add_vok("VCVTSD2SS xmm,[rdi] misaligned", vex_bin(3, 0x5A, false), {1});
    add_vok("VCVTDQ2PS xmm,[rdi] misaligned", vex_un(0, 0x5B, false));
    add_vok("VCVTPS2DQ xmm,[rdi] misaligned", vex_un(1, 0x5B, false));
    add_vok("VCVTTPS2DQ xmm,[rdi] misaligned", vex_un(2, 0x5B, false));
    add_vok("VCVTSI2SS xmm,[rdi] misaligned", vex_bin(2, 0x2A, false), {1});
    add_vok("VCVTSI2SD xmm,[rdi] misaligned", vex_bin(3, 0x2A, false), {1});
    add_vok("VCVTDQ2PD xmm,[rdi] misaligned", vex_un(2, 0xE6, false));
    add_vok("VCVTPD2DQ xmm,[rdi] misaligned", vex_un(3, 0xE6, false));
    add_vok("VCVTTPD2DQ xmm,[rdi] misaligned", vex_un(1, 0xE6, false));
  }

  // Check the same forms in 64-bit and compatibility mode. Keep the
  // inputs distinct so a reversed ADDSUB subtraction, a broadcast in
  // place of a vector load or a wrong scalar passthrough is visible.
  struct Binary {
    const char *name;
    int pp;
    u8 opcode;
    int element_bytes;
    bool scalar;
  };
  static constexpr Binary ops[] = {
    {"addpd", 1, 0x58, 8, false}, {"addps", 0, 0x58, 4, false},
    {"addsd", 3, 0x58, 8, true},  {"addss", 2, 0x58, 4, true},
    {"addsubpd", 1, 0xD0, 8, false}, {"addsubps", 3, 0xD0, 4, false},
    {"divpd", 1, 0x5E, 8, false}, {"divps", 0, 0x5E, 4, false},
    {"divsd", 3, 0x5E, 8, true},  {"divss", 2, 0x5E, 4, true},
    {"maxpd", 1, 0x5F, 8, false}, {"maxps", 0, 0x5F, 4, false},
    {"maxsd", 3, 0x5F, 8, true},  {"maxss", 2, 0x5F, 4, true},
    {"minpd", 1, 0x5D, 8, false}, {"minps", 0, 0x5D, 4, false},
    {"minsd", 3, 0x5D, 8, true},  {"minss", 2, 0x5D, 4, true},
    {"mulpd", 1, 0x59, 8, false}, {"mulps", 0, 0x59, 4, false},
    {"mulsd", 3, 0x59, 8, true},  {"mulss", 2, 0x59, 4, true},
    {"subpd", 1, 0x5C, 8, false}, {"subps", 0, 0x5C, 4, false},
    {"subsd", 3, 0x5C, 8, true},  {"subss", 2, 0x5C, 4, true},
  };
  for (const Binary &op : ops) {
    bool minmax = op.opcode == 0x5D || op.opcode == 0x5F;
    if (minmax) cat = "SIMD minmax forms";
    else if (op.opcode == 0x59) cat = "SIMD mul forms";
    else if (op.opcode == 0x5E) cat = "SIMD div forms";
    else if (op.opcode == 0x5C) cat = "SIMD sub forms";
    else cat = "SIMD add forms";
    ArchState pool = op.element_bytes == 8 ? make_pd_state() : make_ps_state();
    for (bool compat : {false, true}) {
      auto form = [&](std::string encoding, std::vector<u8> code, int width,
                      bool legacy = false, bool broadcast = false) {
        auto name = std::format("{} {} {}{}", compat ? 32 : 64, encoding,
                                op.name, broadcast ? " broadcast" : "");
        TestCase tc = {name + " reg", cat, code};
        tc.compat_mode = compat;
        // The legacy destination reads just the elements it updates.
        int bytes = op.scalar || broadcast ? op.element_bytes : width;
        int src1_bytes = legacy ? bytes : width;
        memcpy(tc.initial.xmm[legacy ? 0 : 1].q, pool.xmm[1].q, src1_bytes);
        if (broadcast) {
          // Even the last lane alone must cause the scalar read.
          tc.initial.kregs[1] = 1u << (width / bytes - 1);
        } else {
          TestCase reg = tc;
          memcpy(reg.initial.xmm[2].q, pool.xmm[2].q, bytes);
          if (minmax)
            add_minmax_edges(tests, reg, op.element_bytes, width, legacy, op.scalar);
          tests.push_back(std::move(reg));
        }

        // ModR/M selects register 0 and [rdi] or [edi]. Only legacy
        // packed forms require alignment (SDM Vol. 2A, Table 2-19).
        tc.code.back() = 0x07;
        bool needs_alignment = legacy && !op.scalar;
        int offset = needs_alignment ? 0 : 1;
        tc.name = name + (needs_alignment ? " aligned" : " misaligned");
        tc.initial.rdi = DATA_ADDR + offset;
        tc.init_data.resize(bytes + offset);
        memcpy(tc.init_data.data() + offset, pool.xmm[2].q, bytes);
        tests.push_back(tc);
        if (op.opcode == 0x5C && tc.code.front() == 0x62 && !op.scalar && !broadcast) {
          // Keep lane 0 active while merging or zeroing higher lanes.
          // Check both loops on SDM Vol. 2B pp. 4-688 and 4-691.
          for (bool zero : {false, true}) {
            TestCase masked = tc;
            masked.code[3] |= zero ? 0x81 : 1;
            masked.initial.kregs[1] = 1;
            masked.name += zero ? " zero" : " merge";
            tests.push_back(masked);
            masked.name = name + (zero ? " reg zero" : " reg merge");
            masked.code.back() = 0xc2;
            masked.init_data.clear();
            memcpy(masked.initial.xmm[2].q, pool.xmm[2].q, bytes);
            tests.push_back(std::move(masked));
          }
        }
        if (needs_alignment) {
          tc.name = name + " misaligned";
          tc.initial.rdi++;
          tc.expect_fault = true;
          tc.expected_vector = 13;
          tests.push_back(tc);
          return;
        }

        // The last mapped bytes hold exactly one operand. Moving
        // forward by a byte must fault, even for a broadcast.
        tc.init_data.clear();
        tc.enable_paging = true;
        tc.name = name + " ends at page";
        tc.initial.rdi = GUEST_MEM_SIZE - bytes;
        tests.push_back(tc);
        tc.name = name + " crosses page";
        tc.initial.rdi++;
        tc.expect_fault = true;
        tc.expected_vector = 14;
        tests.push_back(tc);
        if (broadcast) {
          // An out-of-range bit leaves every lane masked off.
          tc.name = name + " masked across page";
          tc.initial.kregs[1] <<= 1;
          tc.expect_fault = false;
          tc.expected_vector = -1;
          tests.push_back(tc);
        }
      };

      if (op.opcode != 0xD0 || host_has(feature::SSE3)) {
        static constexpr u8 prefix[] = {0, 0x66, 0xF3, 0xF2};
        std::vector<u8> code = {0x0F, op.opcode, 0xC2};
        if (op.pp) code.insert(code.begin(), prefix[op.pp]);
        form("legacy", code, 16, true);
      }
      if (host_has(feature::AVX)) {
        Vex v{.pp = op.pp, .vvvv = 1, .rm = 2, .opcode = op.opcode};
        form("VEX.128", v.encode_rr(), 16);
        if (!op.scalar) {
          v.L = true;
          form("VEX.256", v.encode_rr(), 32);
        }
      }
      if (op.opcode != 0xD0) {
        Evex e{.pp = op.pp, .W = op.element_bytes == 8, .vvvv = 1, .rm = 2, .opcode = op.opcode};
        for (int ll = 0; ll <= (op.scalar ? 0 : 2); ll++) {
          e.LL = ll;
          auto encoding = std::format("EVEX.{}", 128 << ll);
          form(encoding, e.encode_rr(), 16 << ll);
          if (!op.scalar) {
            Evex bcast = e;
            bcast.aaa = 1;
            bcast.z = true;
            form(encoding, bcast.encode_rm_bcast(), 16 << ll, false, true);
          }
        }
      }
    }
  }
}
