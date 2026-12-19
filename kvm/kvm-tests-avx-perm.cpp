#include "kvm-avx-encoder.h"
#include "two-table.h"
#include "permute-forms.h"

// Helper: add reg-reg tests starting from a specific VL
static void add_evex_rr_tests_vl(
    std::vector<TestCase> &tests, const std::string &cat, const char *mnemonic,
    Evex base, ArchState init, u32 xmm_inputs, u32 kmask_val, int min_ll) {
  init = with_vector_inputs(init, xmm_inputs);
  const char *vl_name[] = {"xmm", "ymm", "zmm"};
  const int vl_bits[] = {128, 256, 512};
  for (int ll = min_ll; ll <= 2; ll++) {
    std::string suffix = std::string(vl_name[ll]) + " (VL" + std::to_string(vl_bits[ll]) + ")";
    base.LL = ll;
    base.aaa = 0; base.z = false;
    tests.push_back({std::string(mnemonic) + " " + suffix,
                     cat, base.encode_rr(), init, FL_ALL, ~0U, false});
    if (kmask_val) {
      base.aaa = 1; base.z = true;
      tests.push_back({std::string(mnemonic) + " " + suffix + " {k1}{z}",
                       cat, concat(set_kmask(kmask_val), base.encode_rr()), init, FL_ALL, ~0U, false});
      base.aaa = 1; base.z = false;
      tests.push_back({std::string(mnemonic) + " " + suffix + " {k1}",
                       cat, concat(set_kmask(kmask_val), base.encode_rr()),
                       with_merge_input(init, xmm_inputs, base.reg), FL_ALL, ~0U, false});
    }
  }
}

static void add_permutation_forms(std::vector<TestCase> &tests) {
  permute_forms(host_has(feature::AVX), host_has(feature::AVX2), host_has_avx512(),
                host_has(feature::AVX512VL), host_has(feature::AVX512BW),
                host_has(feature::AVX512_VBMI), [&](PermuteForm f) {
    int map = f.imm ? 3 : 2;
    Vex v{.mm = map, .pp = 1, .W = f.w, .L = bool(f.ll), .vvvv = f.has_v(), .rm = 2, .opcode = f.opcode};
    Evex e{.mm = map, .pp = 1, .W = f.w, .LL = f.ll, .vvvv = f.has_v(), .rm = 2, .opcode = f.opcode};
    int bytes = 16 << f.ll;
    ArchState input;
    input.mxcsr = 4; // sticky ZE, unmasked exceptions including invalid
    // Distinct bytes across all lanes. In variable VPERMIL, r/m is
    // the control operand. Other variable forms get indices from vvvv.
    int data = f.in_lane() && !f.imm ? 1 : 2;
    for (int i = 0; i < 64; ++i) {
      input.xmm[data].set<u8>(i, 0x31 + i);
      input.xmm[3 - data].set<u8>(i, 0xdf - i);
    }
    if (f.elem == 4) input.xmm[data].set<u32>(0, 0xff800001);
    if (f.elem == 8) input.xmm[data].set<u64>(0, 0x7ff0000000000042ULL);
    if (!f.imm) {
      int n = bytes / f.elem;
      for (int i = 0; i < n; ++i) {
        // Repeat indices, cross the midpoint, set ignored high bits
        // and distinguish control bit 1 from bit 0 in VPERMILPD.
        int idx = f.in_lane() ? (i ^ 2) & 3 : i < 2 ? n - 1 : (i * 5) % n;
        input.xmm[3 - data].set<u8>(i * f.elem, 0xc0 | idx);
      }
    }
    for (bool compat : {false, true}) {
      auto add = [&](std::string label, std::vector<u8> code, int fault = -1, u8 imm = 0x39) -> TestCase & {
        if (f.imm) code.push_back(imm);
        TestCase t{std::format("{} {} {}", compat ? 32 : 64, f.name, label),
                   "Permutation", std::move(code), input};
        t.compat_mode = compat;
        t.enable_paging = true;
        t.expect_fault = fault >= 0;
        t.expected_vector = fault;
        return tests.emplace_back(std::move(t));
      };
      auto reg = f.evex ? e.encode_rr() : v.encode_rr();
      add("reg", reg);
      for (int r = f.has_v() ? 1 : 2; r <= 2; ++r) {
        auto alias = reg;
        alias.back() |= r << 3;
        add(std::format("alias {}", r), alias);
      }
      if (f.imm) {
        for (int imm : {0, 0x1b, 0x44, 0x88, 0xff})
          add(std::format("imm {:02x}", imm), reg, -1, imm);
        if (!f.pair()) {
          auto bad = reg;
          bad[2] ^= 8;
          add("reserved vvvv", bad, 6);
        }
      }
      if (f.evex) {
        auto k = e;
        k.aaa = 1;
        add("merge", k.encode_rr()).initial.kregs[1] = 0x5555555555555555ULL;
        k.z = true;
        add("zero", k.encode_rr()).initial.kregs[1] = 0xaaaaaaaaaaaaaaaaULL;
        if (f.elem < 4) {
          k.b = true;
          add("reserved broadcast", k.encode_rm_mem(), 6).initial.rdi = GUEST_MEM_SIZE;
        }
      }
      if (f.ll == 1 && !f.in_lane() && f.elem >= 4) {
        auto bad = reg;
        if (f.evex) bad[3] &= ~0x20;
        else bad[2] &= ~4;
        add("reserved 128", bad, 6);
      }
      for (bool b : {false, true}) {
        if (b && !f.broadcast()) continue;
        int size = b ? f.elem : bytes;
        auto m = e;
        m.b = b;
        auto mem = [&](std::string label, u64 addr, int fault = -1) -> TestCase & {
          auto code = f.evex ? m.encode_rm_mem() : v.encode_rm_mem();
          auto &t = add((b ? "broadcast " : "memory ") + label, std::move(code), fault);
          t.initial.rdi = addr;
          return t;
        };
        auto &t = mem("disp8", DATA_ADDR + 1 - (f.evex ? size : 1));
        t.code[t.code.size() - 1 - f.imm] |= 0x40;
        t.code.insert(t.code.end() - f.imm, 1);
        t.init_data.resize(size + 1);
        memcpy(t.init_data.data() + 1, input.xmm[2].q, size);
        if (!f.evex && f.in_lane()) continue; // covered by VPERMIL width
        mem("at page end", GUEST_MEM_SIZE - size);
        if (f.evex) m.aaa = 1;
        auto &cross = mem("crossing", GUEST_MEM_SIZE - size + 1, 14);
        // E4NF still reads the whole operand, even for an empty
        // writemask. VPERM2 still reads both halves when zeroing both.
        if (f.pair()) cross.code.back() = 0x88;
        if (f.evex) {
          cross.initial.kregs[1] = 1;
          m.z = true;
          mem("empty mask", GUEST_MEM_SIZE, 14).initial.kregs[1] = 0;
        }
      }
    }
  });
}

// SDM Vol. 2A pp. 3-461 to 3-463. ZMask acts after insertion.
// A memory source always reads one dword, even when ZMask clears it.
static void add_insertps_forms(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) {
    auto forms = [&](const char *kind, std::vector<u8> bytes, bool legacy = false) {
      auto add = [&](std::string label, u8 imm, u64 addr = 0, int fault = -1) {
        TestCase tc{std::format("{} {} INSERTPS {} {:#04x}", compat ? 32 : 64,
                                kind, label, imm), "Insertion forms", bytes};
        tc.compat_mode = compat;
        tc.initial.xmm[legacy ? 0 : 1] = xmm_from_u64(0x2222222211111111, 0x4444444433333333);
        // Include a signaling NaN with invalid unmasked. This is a bit copy.
        tc.initial.mxcsr = 0x1F04;
        if (addr) {
          tc.code.back() = 7;
          tc.initial.rdi = addr;
          tc.enable_paging = true;
          tc.init_data = {1, 0, 0x80, 0x7F};
        } else {
          tc.initial.xmm[2] = xmm_from_u64(0xAAAAAAAA7F800001, 0xCCCCCCCCBBBBBBBB);
        }
        tc.code.push_back(imm);
        tc.expect_fault = fault >= 0;
        tc.expected_vector = fault;
        tests.push_back(std::move(tc));
      };
      for (int i = 0; i < 16; i++) {
        // All combinations of source and destination, then each ZMask.
        add("register", i << 4);
        add("zero mask", (i << 4) | i);
        add("memory", i << 4, DATA_ADDR);
      }
      add("page end", 0xE0, GUEST_MEM_SIZE - 4);
      add("all zero across page", 0xFF, GUEST_MEM_SIZE - 3, 14);
    };
    if (host_has(feature::SSE4_1))
      forms("legacy", {0x66, 0x0F, 0x3A, 0x21, 0xC2}, true);
    Vex v{.mm = 3, .pp = 1, .vvvv = 1, .rm = 2, .opcode = 0x21};
    if (host_has(feature::AVX)) {
      forms("VEX", v.encode_rr());
      // The last page of the SDM entry reverses the VEX.L check.
      v.L = true;
      TestCase bad{std::format("{} VINSERTPS VEX.L=1", compat ? 32 : 64),
                   "Insertion forms", v.encode_rm_mem_imm(0)};
      bad.compat_mode = compat;
      bad.initial.rdi = GUEST_MEM_SIZE;
      bad.enable_paging = true;
      bad.expect_fault = true;
      bad.expected_vector = 6;
      tests.push_back(std::move(bad));
    }
    Evex e{.mm = 3, .pp = 1, .vvvv = 1, .rm = 2, .opcode = 0x21};
    forms("EVEX", e.encode_rr());
  }
}

// Use distinct lanes and both immediate boundaries. A zero result or
// a selection entirely from the first source still reads the memory
// operand. EVEX VPALIGNR is E4NF.nb, so even an empty mask reads it.
static void add_packed_immediates(std::vector<TestCase> &tests) {
  const std::string cat = "Packed immediate boundaries";
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, u64 addr = 0,
                   int fault = -1, u64 mask = 0) {
      TestCase tc{std::format("{} {}", compat ? 32 : 64, name), cat, std::move(code)};
      tc.compat_mode = compat;
      tc.initial.rdi = addr;
      if (tc.code.front() == 0x62) tc.initial.kregs[1] = mask;
      for (int i = 0; i < 8; i++) {
        tc.initial.xmm[0].q[i] = 0xdefaced0fedcba98ULL + i;
        tc.initial.xmm[1].q[i] = 0x0123456789abcdefULL + i;
        tc.initial.xmm[2].q[i] = 0xffeeddccbbaa9988ULL - i;
      }
      tc.init_data.resize(80);
      for (int i = 0; i < 80; i++) tc.init_data[i] = i * 7 + 1;
      tc.enable_paging = addr != 0;
      tc.expect_fault = fault >= 0;
      tc.expected_vector = fault;
      tests.push_back(std::move(tc));
    };
    // In every data width include unsigned maxima and an odd sum.
    // A 16-bit average of FFFFh and FFFFh needs a 17-bit temporary.
    for (u8 op : {0xdb,0xdf,0xe0,0xe3,0x0f}) {
      bool align = op == 0x0f;
      if (align && !host_has(feature::SSSE3)) continue;
      std::string name = op == 0xdb ? "pand" : op == 0xdf ? "pandn" :
                         op == 0xe0 ? "pavgb" : op == 0xe3 ? "pavgw" : "palignr";
      const u64 a = 0xfffe8000ffffffffULL, b = 0xffff00010000ffffULL;
      // MMX via MOVQ and MOVQ2DQ to observe the full result in XMM3.
      std::vector<u8> mm{0x0f,0x6f,0x07,0x0f};
      if (align) mm.push_back(0x3a);
      mm.insert(mm.end(), {op,0x47,8});
      if (align) mm.push_back(15);
      mm.insert(mm.end(), {0xf3,0x0f,0xd6,0xd8,0x0f,0x77});
      add("MMX " + name, mm, DATA_ADDR);
      memcpy(tests.back().init_data.data(), &a, 8);
      memcpy(tests.back().init_data.data() + 8, &b, 8);
      if (align) continue;
      auto pattern = [&](std::string kind, std::vector<u8> code) {
        add(kind + name, code);
        auto &init = tests.back().initial;
        for (int i = 0; i < 8; i++) {
          init.xmm[0].q[i] = init.xmm[1].q[i] = a - (u64(i) << 32);
          init.xmm[2].q[i] = b;
        }
      };
      pattern("legacy ", {0x66,0x0f,op,0xc2});
      for (bool wide : {false,true}) {
        if (!host_has(wide ? feature::AVX2 : feature::AVX)) continue;
        Vex v{.pp = 1, .W = true, .L = wide, .vvvv = 1, .rm = 2, .opcode = op};
        pattern(wide ? "VEX.256 v" : "VEX.128 v", v.encode_rr());
      }
      for (int ll = 0; ll < 3; ll++) {
        for (bool w : {false,true}) {
          if (w && op >= 0xe0) continue;
          Evex e{.pp = 1, .W = w, .LL = ll, .vvvv = 1, .rm = 2, .opcode = op};
          pattern(std::format("EVEX.{}.W{} v", 128 << ll, int(w)), e.encode_rr());
        }
      }
    }
    auto immediates = [&](std::string name, u8 op, std::vector<u8> bytes) {
      auto check = [&](u8 imm, u64 addr = 0, int fault = -1) {
        auto code = bytes;
        if (addr) code.back() = 7;
        code.push_back(imm);
        add(std::format("{} imm={:#x} addr={:#x}", name, imm, addr), code, addr, fault);
      };
      if (op == 0x0f) {
        for (int i : {0, 1, 15, 16, 17, 31, 32, 33, 255}) check(i);
      } else if (op == 0x44) {
        // Only bits 4 and 0 select the two source qwords.
        for (int i : {0xee, 0xef, 0xfe, 0xff}) check(i);
      } else {
        for (int i : {0, 1, 0x80, 0xa5, 0xff}) check(i);
      }
      check(0x10, DATA_ADDR + 1, bytes[0] == 0x66 ? 13 : -1);
      check(op == 0x0f ? 32 : 0, GUEST_MEM_SIZE, 14);
    };
    for (u8 op : {0x0e, 0x0f, 0x44}) {
      std::string name = op == 0x0e ? "pblendw" : op == 0x0f ? "palignr" : "pclmulqdq";
      if (host_has(op == 0x0e ? feature::SSE4_1 :
                   op == 0x0f ? feature::SSSE3 : feature::PCLMULQDQ))
        immediates("legacy " + name, op, {0x66,0x0f,0x3a,op,0xc2});
      if (host_has(feature::AVX)) {
        for (bool wide : {false, true}) {
          if (op == 0x44) {
            if (!host_has(wide ? feature::VPCLMULQDQ : feature::PCLMULQDQ)) continue;
          } else if (wide && !host_has(feature::AVX2)) continue;
          Vex v{.mm = 3, .pp = 1, .W = true, .L = wide, .vvvv = 1, .rm = 2, .opcode = op};
          immediates((wide ? "VEX.256 " : "VEX.128 ") + name, op, v.encode_rr());
        }
      }
      if (op == 0x0e) continue;
      for (int ll = 0; ll <= 2; ll++) {
        auto label = std::format("EVEX.{} v{}", 128 << ll, name);
        Evex e{.mm = 3, .pp = 1, .W = true, .LL = ll, .vvvv = 1, .rm = 2, .opcode = op};
        immediates(label, op, e.encode_rr());
        e.b = true;
        add(label + " reserved b", e.encode_rm_mem_imm(1), GUEST_MEM_SIZE, 6);
        e.b = false;
        e.aaa = 1;
        if (op == 0x44) {
          add(label + " reserved mask", e.encode_rm_mem_imm(1), GUEST_MEM_SIZE, 6);
        } else {
          for (bool zero : {false, true}) {
            e.z = zero;
            auto suffix = zero ? " {k1}{z}" : " {k1}";
            add(label + suffix, e.encode_rr_imm(15), 0, -1, 0x9001800180018001ULL);
            add(label + suffix + " empty mask", e.encode_rm_mem_imm(32),
                GUEST_MEM_SIZE - 8, 14);
          }
        }
      }
    }
    // SSE4.1 PBLENDVB may use XMM0 as both old destination and mask.
    if (host_has(feature::SSE4_1)) {
      add("pblendvb xmm0,xmm2,xmm0", {0x66,0x0f,0x38,0x10,0xc2});
      add("pblendvb with VEX prefix", {0xc4,0xe2,0x71,0x10,0xc2}, 0, 6);
    }
    for (bool wide : {false, true}) {
      Vex v{.mm = 3, .pp = 1, .W = true, .L = wide, .vvvv = 1, .rm = 2, .opcode = 0x4c};
      add(wide ? "vpblendvb ymm W1" : "vpblendvb xmm W1", v.encode_rm_mem_imm(0x30),
          GUEST_MEM_SIZE, 6);
    }
  }

  // VPAND(D/Q), VPANDN(D/Q) and VPAVG(B/W) support fault
  // suppression per element. A broadcast needs only one element.
  for (u8 op : {0xdb, 0xdf, 0xe0, 0xe3}) {
    for (bool w : {false, true}) {
      bool logic = op == 0xdb || op == 0xdf;
      int size = logic ? (w ? 8 : 4) : (op == 0xe0 ? 1 : 2);
      for (int ll = 0; ll <= 2; ll++) {
        Evex e{.pp = 1, .W = w, .LL = ll, .vvvv = 1, .opcode = op};
        auto name = std::format("EVEX.{} op={:02x} W{}", 128 << ll, op, int(w));
        add_evex_page_tests(tests, cat, name, e, GUEST_MEM_SIZE - size, 1, 3);
        if (logic) {
          e.b = true;
          add_evex_page_tests(tests, cat, name + " broadcast", e, GUEST_MEM_SIZE, 0, 1);
        }
      }
    }
  }
}

// A destination mask selects the corresponding input element in each
// repetition of a broadcast tuple. Check that a later copy alone can
// request its input, even when other tuple elements are unmapped.
static void add_broadcast_forms(std::vector<TestCase> &tests) {
  struct Op {
    const char *name;
    u8 opcode;
    bool w;
    int elem, bytes, min_ll;
  };
  static constexpr Op ops[] = {
    {"vbroadcastss",    0x18, false, 4,  4, 0},
    {"vbroadcastsd",    0x19, true,  8,  8, 1},
    {"vbroadcastf32x2", 0x19, false, 4,  8, 1},
    {"vbroadcastf32x4", 0x1a, false, 4, 16, 1},
    {"vbroadcastf64x2", 0x1a, true,  8, 16, 1},
    {"vbroadcastf32x8", 0x1b, false, 4, 32, 2},
    {"vbroadcastf64x4", 0x1b, true,  8, 32, 2},
    {"vpbroadcastb",    0x78, false, 1,  1, 0},
    {"vpbroadcastw",    0x79, false, 2,  2, 0},
    {"vpbroadcastd",    0x58, false, 4,  4, 0},
    {"vpbroadcastq",    0x59, true,  8,  8, 0},
    {"vbroadcasti32x2", 0x59, false, 4,  8, 0},
    {"vbroadcasti32x4", 0x5a, false, 4, 16, 1},
    {"vbroadcasti64x2", 0x5a, true,  8, 16, 1},
    {"vbroadcasti32x8", 0x5b, false, 4, 32, 2},
    {"vbroadcasti64x4", 0x5b, true,  8, 32, 2},
  };
  for (bool compat : {false, true}) {
    int mode = compat ? 32 : 64;
    auto emit = [&](std::string name, std::vector<u8> code, int bytes, int fault = -1)
        -> TestCase & {
      TestCase tc{std::move(name), "Broadcast forms", std::move(code)};
      tc.compat_mode = compat;
      tc.expect_fault = fault >= 0;
      tc.expected_vector = fault;
      tc.enable_paging = true;
      tc.initial.rdi = DATA_ADDR + 1;
      tc.init_data.resize(1 + bytes);
      for (int i = 0; i < bytes; i++) {
        u8 value = 0x91 + i * 7;
        tc.init_data[1 + i] = value;
        if (i < 8) tc.initial.xmm[2].set<u8>(i, value);
      }
      return tests.emplace_back(std::move(tc));
    };

    for (auto [name, opcode, w, elem, bytes, min_ll] : ops) {
      for (int ll = min_ll; ll <= 2; ll++) {
        Evex e{.mm = 2, .pp = 1, .W = w, .LL = ll, .aaa = 1, .rm = 2, .opcode = opcode};
        int lanes = (16 << ll) / elem, inputs = bytes / elem;
        auto label = std::format("{} {} {}", mode, name, 128 << ll);
        size_t first = tests.size();
        // Set only an out-of-range bit, then only the final in-range bit.
        u64 inactive = lanes == 64 ? 0 : 1ULL << lanes;
        add_evex_page_tests(tests, "Broadcast masks", label, e, GUEST_MEM_SIZE,
                            inactive, 1ULL << (lanes - 1));
        for (int i = 1; i < inputs; i++) {
          int last = lanes - inputs;
          e.z = true;
          add_evex_page_tests(tests, "Broadcast masks", label, e,
                              GUEST_MEM_SIZE - i * elem, 1ULL << (last + i - 1),
                              1ULL << (last + i));
        }
        for (size_t i = first; i < tests.size(); i++) tests[i].compat_mode = compat;

        for (bool zero : {false, true}) {
          e.z = zero;
          auto tag = label + (zero ? " zero" : " merge");
          auto code = e.encode_rm_mem();
          code.back() |= 0x40;
          code.push_back(0xff); // disp8 = -1, scaled by the whole tuple
          auto &tc = emit(tag + " memory", code, bytes);
          tc.initial.rdi += bytes;
          tc.initial.kregs[1] = 0x9696969696969696ULL;
          if (bytes <= 8)
            emit(tag + " register", e.encode_rr(), bytes).initial.kregs[1] = 0x6996699669966996ULL;
        }
        e.z = false;
        e.aaa = 0;
        if (bytes > 8) emit(label + " reserved register", e.encode_rr(), bytes, 6);
        emit(label + " reserved b", e.encode_rm_bcast(), bytes, 6).initial.rdi = GUEST_MEM_SIZE;
        e.vvvv = 1;
        emit(label + " reserved vvvv", e.encode_rm_mem(), bytes, 6).initial.rdi = GUEST_MEM_SIZE;
        if (ll == min_ll && min_ll) {
          e.vvvv = 0;
          e.LL--;
          emit(label + " short VL", e.encode_rm_mem(), bytes, 6).initial.rdi = GUEST_MEM_SIZE;
        }
      }
    }

    // SDM Vol. 2C pp. 5-451–455. These opcodes require a register
    // regardless of the mask and never access the memory operand.
    for (int ll : {0, 1, 2}) {
      for (u8 op : {0x7a,0x7b,0x7c}) for (bool w : {false, true}) {
        if (w && op != 0x7c) continue;
        Evex e{.mm = 2, .pp = 1, .W = w, .LL = ll, .rm = 2, .opcode = op};
        auto label = std::format("{} vpbroadcast {:02x} W{} {}", mode, op, int(w), 128 << ll);
        for (int kind : {0, 1, 2}) {
          e.aaa = kind ? 1 : 0;
          e.z = kind == 2;
          auto &tc = emit(label + (kind == 0 ? " reg" : kind == 1 ? " merge" : " zero"),
                          e.encode_rr(), 0);
          // W1 on 7C is a dword broadcast in compatibility mode.
          tc.initial.rdx = 0x936aef345b80c1fdULL;
          tc.initial.kregs[1] = 0xb496a55a8181a55aULL;
        }
        emit(label + " reserved memory", e.encode_rm_mem(), 0, 6).initial.rdi = GUEST_MEM_SIZE;
        e.vvvv = 1;
        emit(label + " reserved vvvv", e.encode_rr(), 0, 6);
      }
      for (bool w : {false, true}) {
        Evex e{.mm = 2, .pp = 2, .W = w, .LL = ll, .opcode = u8(w ? 0x2a : 0x3a)};
        auto label = std::format("{} vpbroadcast{} {}", mode, w ? "mb2q" : "mw2d", 128 << ll);
        for (int k : {0, 7}) {
          e.rm = k;
          auto &tc = emit(std::format("{} k{}", label, k), e.encode_rr(), 0);
          tc.initial.kregs[k] = 0x8291fe321345ca97ULL;
        }
        emit(label + " reserved memory", e.encode_rm_mem(), 0, 6).initial.rdi = GUEST_MEM_SIZE;
        e.aaa = 1;
        emit(label + " reserved aaa", e.encode_rr(), 0, 6);
        e.aaa = 0;
        e.z = true;
        emit(label + " reserved z", e.encode_rr(), 0, 6);
        e.z = false;
        e.vvvv = 1;
        emit(label + " reserved vvvv", e.encode_rr(), 0, 6);
      }
    }

    if (host_has(feature::AVX2)) for (bool l : {false, true}) {
      for (u8 op : {0x78,0x79,0x58,0x59,0x5a}) {
        int bytes = op >= 0x78 ? 1 << (op - 0x78) : 4 << (op - 0x58);
        Vex v{.mm = 2, .pp = 1, .L = l, .rm = 2, .opcode = op};
        auto name = std::format("{} VEX.{} integer broadcast m{}", mode, l ? 256 : 128, bytes * 8);
        if (!l && op == 0x5a) {
          emit(name + " short VL", v.encode_rm_mem(), bytes, 6);
          continue;
        }
        emit(name, v.encode_rm_mem(), bytes);
        emit(name + " reg", v.encode_rr(), bytes, op == 0x5a ? 6 : -1);
        for (int d : {0, 1})
          emit(name + (d ? " crosses page" : " ends at page"), v.encode_rm_mem(),
               bytes, d ? 14 : -1).initial.rdi = GUEST_MEM_SIZE - bytes + d;
        v.vvvv = 1;
        emit(name + " reserved vvvv", v.encode_rm_mem(), bytes, 6).initial.rdi = GUEST_MEM_SIZE;
      }

      Vex v{.mm = 3, .pp = 1, .L = l, .vvvv = 1, .rm = 2, .opcode = 2};
      int bytes = l ? 32 : 16;
      auto name = std::format("{} vpblendd {}", mode, bytes * 8);
      for (int i = 0; i < 8; i++) {
        auto &tc = emit(std::format("{} bit {}", name, i), v.encode_rr_imm(1 << i), bytes);
        for (int j = 0; j < bytes / 4; j++) {
          tc.initial.xmm[1].set<u32>(j, 0x80000001 + j);
          tc.initial.xmm[2].set<u32>(j, 0x7ffffff0 + j);
        }
      }
      emit(name + " mixed", v.encode_rm_mem_imm(0xa5), bytes);
      // Even an all-zero immediate reads the entire memory operand.
      emit(name + " no lanes", v.encode_rm_mem_imm(0), bytes, 14)
          .initial.rdi = GUEST_MEM_SIZE - bytes + 1;
      v.reg = 2;
      emit(name + " alias", v.encode_rr_imm(0x96), bytes);
      v.W = true;
      emit(name + " reserved W", v.encode_rr_imm(0), bytes, 6);
    }

    if (!host_has(feature::AVX)) continue;
    for (u8 op : {0x18, 0x19, 0x1a}) {
      int bytes = 4 << (op - 0x18);
      for (bool l : {false, true}) {
        Vex v{.mm = 2, .pp = 1, .L = l, .rm = 2, .opcode = op};
        auto name = std::format("{} VEX.{} broadcast m{}", mode, l ? 256 : 128, bytes * 8);
        if (!l && op != 0x18) {
          emit(name + " short VL", v.encode_rm_mem(), bytes, 6);
          continue;
        }
        emit(name, v.encode_rm_mem(), bytes);
        for (int d : {0, 1})
          emit(name + (d ? " crosses page" : " ends at page"),
               v.encode_rm_mem(), bytes, d ? 14 : -1).initial.rdi = GUEST_MEM_SIZE - bytes + d;
        if (host_has(feature::AVX2))
          emit(name + " register", v.encode_rr(), bytes, op == 0x1a ? 6 : -1);
      }
    }
  }
}

// SDM Vol. 2C pp. 5-4–11, 5-26–29 and 5-437–441. VALIGN reads a whole
// operand. VBLENDM and VPBLENDM read selected elements. VCOMPRESS writes a
// contiguous prefix whose size depends on the number selected.
static void add_align_blend_compress(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) for (bool w : {false, true}) for (int ll = 0; ll <= 2; ll++) {
    for (u8 op : {3, 0x64, 0x65, 0x66, 0x8a}) {
      int elem = (op == 0x66 ? 1 : 4) << w, bytes = 16 << ll, lanes = bytes / elem;
      u64 high = 1ULL << (lanes - 1);
      bool align = op == 3, store = op == 0x8a;
      auto op_name = align ? (w ? "valignq" : "valignd") :
                    store ? (w ? "vcompresspd" : "vcompressps") :
               op == 0x64 ? (w ? "vpblendmq" : "vpblendmd") :
               op == 0x66 ? (w ? "vpblendmw" : "vpblendmb") :
                            (w ? "vblendmpd" : "vblendmps");
      auto name = std::format("{} {} {}", compat ? 32 : 64, op_name, 128 << ll);
      Evex e{.mm = align ? 3 : 2, .pp = 1, .W = w, .LL = ll,
             .reg = store ? 2 : 0, .vvvv = store ? 0 : 1, .rm = store ? 0 : 2, .opcode = op};
      auto add = [&](std::string desc, bool mem, u64 mask, u64 addr = DATA_ADDR + 1,
                     int vector = -1, u8 imm = 0xff) -> TestCase & {
        auto code = mem ? e.encode_rm_mem() : e.encode_rr();
        if (align) code.push_back(imm);
        TestCase tc{name + " " + desc, "Align blend compress", code};
        tc.compat_mode = compat;
        tc.expect_fault = vector >= 0;
        tc.expected_vector = vector;
        tc.enable_paging = true;
        tc.initial.rdi = addr;
        tc.initial.kregs[1] = mask;
        tc.initial.mxcsr = 0x1f04; // moving an SNaN must not raise invalid
        for (int i = 0; i < 8; i++) {
          tc.initial.xmm[1].q[i] = 0x7ff0000100000030ULL + i * 0x100000001;
          tc.initial.xmm[2].q[i] = 0x7f80000180000040ULL + i * 0x100000001;
        }
        if (mem && addr == DATA_ADDR + 1) {
          tc.init_data.resize(1 + bytes);
          for (int i = 0; i < bytes; i++) tc.init_data[i + 1] = 0xa5 ^ i;
          tc.code[5] |= 0x40;
          tc.code.insert(tc.code.begin() + 6, 1);
          tc.initial.rdi -= (e.b || store) ? elem : bytes;
        }
        return tests.emplace_back(std::move(tc));
      };
      add("unmasked reg", false, 0);
      add("unmasked mem", true, 0);
      if (align) {
        for (int count = 0; count <= lanes; count++)
          add("count " + std::to_string(count), false, 0, 0, -1, count);
      }
      e.aaa = 1;
      for (bool z : {false, true}) {
        e.z = z;
        std::string tag = z ? "zero " : "merge ";
        add(tag + "reg", false, high | 1);
        add(tag + "no active elements", false, high << 1);
        if (!store || !z) add(tag + "mem", true, 0x9696);
        if (!store && op != 0x66) {
          e.b = true;
          add(tag + "broadcast", true, high | 1);
          e.b = false;
        }
        Evex regular = e;
        if (store) e.rm = e.reg;
        else e.reg = e.vvvv;
        add(tag + "alias", false, 0xaaaa);
        e = regular;
      }
      e.z = false;
      if (store) {
        add("empty store", true, high << 1, GUEST_MEM_SIZE);
        add("one element", true, high, GUEST_MEM_SIZE - elem);
        add("two elements", true, high | 1, GUEST_MEM_SIZE - 2 * elem);
        add("second store faults", true, high | 1, GUEST_MEM_SIZE - elem, 14);
        add("first store split", true, high | 1, GUEST_MEM_SIZE - 1, 14);
        add("unmapped first byte", true, high | 1, GUEST_MEM_SIZE, 14);
        e.z = true;
        add("reserved memory z", true, 0, GUEST_MEM_SIZE, 6);
        e.z = false;
        e.vvvv = 1;
        add("reserved vvvv", true, 0, GUEST_MEM_SIZE, 6);
        e.vvvv = 0;
        e.b = true;
        add("reserved b", true, 0, GUEST_MEM_SIZE, 6);
      } else {
        for (bool b : {false, true}) {
          if (b && op == 0x66) {
            e.b = true;
            add("reserved b", true, 0, GUEST_MEM_SIZE, 6);
            break;
          }
          e.b = b;
          int span = b ? elem : bytes;
          std::string tag = b ? "broadcast " : "vector ";
          add(tag + "page end", true, high, GUEST_MEM_SIZE - span);
          add(tag + "partial", true, 1, GUEST_MEM_SIZE - span + 1, align || b ? 14 : -1);
          add(tag + "empty", true, high << 1, GUEST_MEM_SIZE, align ? 14 : -1);
          add(tag + "last", true, high, GUEST_MEM_SIZE - span + 1, 14);
        }
        // Zen 4 ignores b on register forms with a broadcast alternative.
        add("register b", false, high, 0, op != 0x66 && amd_host() ? -1 : 6);
      }
      e.b = false;
      add("missing state", true, 1, GUEST_MEM_SIZE, 6).xcr0_override = guest_xcr0() & 7;
      e.aaa = 0;
      e.z = true;
      add("reserved z", false, 0, 0, 6);
    }
  }
}

// A sparse store may have a hole spanning the page boundary. Compare
// CR2 on both sides of that hole and check for any partial store.
static void add_masked_store_faults(std::vector<TestCase> &tests) {
  for (u64 k : {0x0005, 0x000a, 0x0084, 0x8420}) {
    auto fault = [&](const char *name, std::vector<u8> code, int left) {
      TestCase tc{std::format("{} k={:#x} left={}", name, k, left), "Masked store CR2", code};
      tc.initial.rdi = GUEST_MEM_SIZE - left;
      tc.initial.kregs[1] = k;
      for (int i = 0; i < 8; i++)
        tc.initial.xmm[1].set<u32>(i, ((k >> i) & 1) << 31);
      tc.enable_paging = true;
      tc.expect_fault = true;
      tc.expected_vector = 14;
      tests.push_back(std::move(tc));
    };
    for (int left : {0, 1}) {
      for (bool w : {false, true}) {
        Evex e{.mm = 2, .pp = 1, .W = w, .LL = 2, .aaa = 1, .opcode = 0x8b};
        fault(w ? "vpcompressq" : "vpcompressd", e.encode_mr_mem(), left);
        if (host_has(feature::AVX512_VBMI2)) {
          e.opcode = 0x63;
          fault(w ? "vpcompressw" : "vpcompressb", e.encode_mr_mem(), left);
        }
      }
      Evex d{.pp = 2, .LL = 2, .aaa = 1, .opcode = 0x7f};
      fault("vmovdqu32", d.encode_mr_mem(), left);
      Evex b{.mm = 2, .pp = 2, .LL = 2, .aaa = 1, .opcode = 0x31};
      fault("vpmovdb", b.encode_mr_mem(), left);
      Vex v{.mm = 2, .pp = 1, .L = true, .vvvv = 1, .opcode = 0x2e};
      fault("vmaskmovps", v.encode_rm_mem(), left);
      if (k == 5 && left == 1) {
        // The page starts in a disabled element, before lane 2.
        fault("vmovdqu32", d.encode_mr_mem(), 4);
        fault("vmaskmovps", v.encode_rm_mem(), 4);
      }
    }
  }
}

// SDM Vol. 2C pp. 5-406–415. E6NF checks the entire source, even
// when the only enabled element comes from the first register.
static void add_vector_insert_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) for (bool integer : {false, true}) {
    std::string family = integer ? "vinserti" : "vinsertf";
    auto run = [&](std::string name, std::vector<u8> code, u64 addr = 0,
                   u64 k = 0, int vector = -1) {
      TestCase t{std::format("{} {}{}", compat ? 32 : 64, family, name), "Vector insert", code};
      t.compat_mode = compat;
      t.initial.mxcsr = 0x4004; // traps enabled, sticky ZE
      t.initial.kregs[1] = k;
      for (int i = 0; i < 16; ++i) {
        t.initial.xmm[1].set<u32>(i, 0x80000000 + i);
        t.initial.xmm[2].set<u32>(i, 0x7f800001 + i);
      }
      if (addr) {
        t.enable_paging = true;
        t.initial.rdi = addr;
        t.init_data.resize(64);
        memcpy(t.init_data.data(), t.initial.xmm[2].q, 64);
      }
      t.expect_fault = vector >= 0;
      t.expected_vector = vector;
      tests.push_back(std::move(t));
    };
    u8 op = integer ? 0x38 : 0x18;
    Vex v{.mm = 3, .pp = 1, .L = true, .vvvv = 1, .rm = 2, .opcode = op};
    run("128 reg", v.encode_rr_imm(0xfe));
    run("128 memory", v.encode_rm_mem_imm(0xff), DATA_ADDR);
    run("128 last", v.encode_rm_mem_imm(0xff), GUEST_MEM_SIZE - 16);
    run("128 split", v.encode_rm_mem_imm(0xfe), GUEST_MEM_SIZE - 15, 0, 14);
    run("128 missing state", v.encode_rm_mem_imm(0), GUEST_MEM_SIZE, 0, 6);
    tests.back().xcr0_override = 3;
    v.W = true;
    run("128 W=1", v.encode_rm_mem_imm(0), GUEST_MEM_SIZE, 0, 6);
    v.W = false;
    v.L = false;
    run("128 L=0", v.encode_rm_mem_imm(0), GUEST_MEM_SIZE, 0, 6);

    for (int ll : {1, 2}) for (int n : {16, 32}) for (bool w : {false, true}) {
      if (ll == 1 && n == 32) continue;
      int elem = w ? 8 : 4;
      int count = (16 << ll) / elem;
      auto name = std::format("{}x{} VL={} ", elem * 8, n / elem, 128 << ll);
      Evex e{.mm = 3, .pp = 1, .W = w, .LL = ll, .vvvv = 1, .rm = 2,
             .opcode = u8(op + (n == 32 ? 2 : 0))};
      run(name + "last", e.encode_rm_mem_imm(0xfc), GUEST_MEM_SIZE - n);
      auto code = e.encode_rm_mem_imm(0xff);
      code[5] |= 0x40;
      code.insert(code.end() - 1, 1);
      run(name + "disp8", code, DATA_ADDR - n);
      e.aaa = 1;
      run(name + "merge", e.encode_rr_imm(0xfe), 0, 0xa55a);
      run(name + "sparse", e.encode_rm_mem_imm(0xfd), DATA_ADDR + 1, 0xa55a);
      run(name + "inactive", e.encode_rm_mem_imm(0xff), GUEST_MEM_SIZE, 1ULL << count, 14);
      run(name + "src1 only", e.encode_rm_mem_imm(0xff), GUEST_MEM_SIZE - n + 1, 1, 14);
      e.z = true;
      run(name + "masked tail", e.encode_rm_mem_imm(0xfc), GUEST_MEM_SIZE - elem, 1, 14);
      run(name + "empty", e.encode_rm_mem_imm(0xff), DATA_ADDR, 0);
      e.reg = 2;
      run(name + "zero alias", e.encode_rr_imm(0xff), 0, 0x5aa5);
      run(name + "missing state", e.encode_rm_mem_imm(1), GUEST_MEM_SIZE, 1, 6);
      tests.back().xcr0_override = 7;
      e.aaa = 0;
      run(name + "reserved z", e.encode_rm_mem_imm(0), GUEST_MEM_SIZE, 0, 6);
      e.aaa = 1;
      e.b = true;
      run(name + "reserved b", e.encode_rm_mem_imm(1), GUEST_MEM_SIZE, 1, 6);
      e.b = false;
      e.LL = n == 16 ? 0 : 1;
      run(name + "short VL", e.encode_rm_mem_imm(1), GUEST_MEM_SIZE, 1, 6);
    }
  }
}

// VMASKMOV uses the sign bit of each mask element. The load clears
// disabled elements, while the store preserves the corresponding bytes.
static void add_vmaskmov_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) for (bool wide : {false, true}) {
    for (u8 op : {0x2c, 0x2d, 0x2e, 0x2f}) {
      int elem = op & 1 ? 8 : 4;
      int bytes = wide ? 32 : 16;
      int last = 1 << (bytes / elem - 1);
      std::string name = std::format("{} vmaskmovp{} {} VL={}", compat ? 32 : 64,
                                     elem == 8 ? "d" : "s", op < 0x2e ? "load" : "store", bytes * 8);
      Vex v{.mm = 2, .pp = 1, .L = wide, .reg = 2, .vvvv = 1, .rm = 1, .opcode = op};
      auto run = [&](std::string label, u64 addr, int mask, int vector = -1) {
        TestCase t{name + " " + label, "VMASKMOV", addr ? v.encode_rm_mem() : v.encode_rr()};
        t.compat_mode = compat;
        t.enable_paging = true;
        t.initial.rdi = addr;
        t.initial.mxcsr = 0x4004;
        for (int i = 0; i < 64; ++i) {
          t.initial.xmm[2].set<u8>(i, u8(i * 23 + 0x9a));
          t.init_data.push_back(u8(i * 71 + 0x47));
        }
        for (int i = 0; i < 32 / elem; ++i) {
          bool sign = mask & (1 << i);
          if (elem == 4) t.initial.xmm[1].set<u32>(i, sign ? 0x80000000 : 0x7fffffff);
          else t.initial.xmm[1].set<u64>(i, sign ? 0x8000000000000000 : 0x7fffffffffffffff);
        }
        t.expect_fault = vector >= 0;
        t.expected_vector = vector;
        tests.push_back(std::move(t));
      };
      run("alternating", DATA_ADDR, 0xaa);
      run("unaligned", DATA_ADDR + 1, 0xff);
      run("empty", GUEST_MEM_SIZE, last << 1);
      run("inactive tail", GUEST_MEM_SIZE - elem, 1);
      run("high only", GUEST_MEM_SIZE - bytes, last);
      run("high split", GUEST_MEM_SIZE - bytes + 1, last, 14);
      run("both ends", GUEST_MEM_SIZE - elem, last | 1, 14);
      run("unmapped", GUEST_MEM_SIZE, last, 14);
      if (!compat) {
        run("empty noncanonical", 1ULL << 56, 0);
        run("active noncanonical", 1ULL << 56, 1, 13);
        run("mixed", (1ULL << 47) - elem, last | 1, amd_host() ? 14 : 13);
      }
      run("missing state", GUEST_MEM_SIZE, 1, 6);
      tests.back().xcr0_override = 3;
      v.reg = 1;
      run("alias", DATA_ADDR, 0xaa);
      run("register", 0, 0, 6);
      v.W = true;
      run("W=1", GUEST_MEM_SIZE, 1, 6);
    }
  }
}

// Permute reads a whole second table (or a broadcast element) even
// when no lane selects it. Expand reads a dense prefix instead.
static void add_permute_expand(std::vector<TestCase> &tests) {
  for (auto op : permute_expand_ops) for (bool compat : {false, true}) {
    for (int ll = 0; ll <= 2; ++ll) {
      int bytes = 16 << ll, n = bytes / op.elem;
      u64 high = 1ULL << (n - 1);
      bool expand = op.expand();
      Evex e{.mm=2, .pp=1, .W=op.w(), .LL=ll, .vvvv=expand ? 0 : 1, .rm=2, .opcode=op.opcode};
      auto label = std::format("{} {}.{} ", compat ? 32 : 64, op.name, 128 << ll);
      // I2 overwrites the indices. T2 overwrites table 1.
      int index = op.opcode < 0x7d ? 0 : 1;
      ArchState s;
      s.rflags = 0x8d7;
      s.mxcsr = 0x1f04;
      for (int i = 0; i < 64; ++i) {
        s.xmm[0].set<u8>(i, i + 0x21);
        s.xmm[1].set<u8>(i, i + 0x41);
        s.xmm[2].set<u8>(i, i + 0x81);
      }
      if (!expand) {
        // Select the last element of each table first. All unused
        // index bits are set. Pairs then walk the two tables backwards.
        for (int i = 0; i < n; ++i) {
          u64 sel = ~(2ULL * n - 1) | ((i & 1) * n + n - 1 - i / 2);
          memcpy(reinterpret_cast<u8 *>(s.xmm[index].q) + i * op.elem, &sel, op.elem);
        }
      }
      auto add = [&](std::string desc, bool mem, u64 mask, u64 addr = DATA_ADDR + 1,
                     int fault = -1) -> TestCase & {
        TestCase t{label + desc, "Permute and expand", mem ? e.encode_rm_mem() : e.encode_rr(), s};
        t.compat_mode = compat;
        t.enable_paging = true;
        t.initial.rdi = addr;
        t.initial.kregs[1] = mask;
        t.expect_fault = fault >= 0;
        t.expected_vector = fault;
        if (mem && addr == DATA_ADDR + 1) {
          t.init_data.resize(65);
          memcpy(t.init_data.data() + 1, s.xmm[2].q, 64);
          t.code.back() |= 0x40;
          t.code.push_back(0xff);
          t.initial.rdi += expand || e.b ? op.elem : bytes;
        }
        return tests.emplace_back(std::move(t));
      };
      add("register", false, 0);
      add("memory", true, 0);
      add("end", true, 0, GUEST_MEM_SIZE - bytes);
      add("over", true, 0, GUEST_MEM_SIZE - bytes + 1, 14);
      if (!expand) {
        for (int table : {0, 1}) {
          auto &t = add(std::format("all offsets table {}", table + 1), false, 0);
          for (int i = 0; i < n; ++i) {
            u64 sel = table * n + (i ^ 1);
            memcpy(reinterpret_cast<u8 *>(t.initial.xmm[index].q) + i * op.elem, &sel, op.elem);
          }
        }
        if (!compat) {
          e.vvvv = 17;
          add("extended source", false, 0).initial.xmm[17] = s.xmm[2];
          e.vvvv = 1;
        }
      }
      e.aaa = 1;
      for (bool z : {false, true}) {
        e.z = z;
        std::string tag = z ? "zero " : "merge ";
        add(tag + "register", false, 0x9696969696969696ULL);
        add(tag + "memory", true, high | 1);
        e.rm = 0;
        add(tag + "alias", false, high | 1);
        e.rm = 2;
        if (op.broadcast()) {
          e.b = true;
          add(tag + "broadcast", true, 3);
          e.b = false;
        }
      }
      e.z = false;
      add("empty", true, high << 1, GUEST_MEM_SIZE, expand ? -1 : 14);
      if (expand) {
        for (int count = 1; count <= n; ++count) {
          // Keep only the final count lanes. Include a bit above VL.
          u64 mask = (high << 1) | ((high << 1) - (1ULL << (n - count)));
          u64 base = GUEST_MEM_SIZE - count * op.elem;
          add(std::format("dense {}", count), true, mask, base);
          add(std::format("split {}", count), true, mask, base + 1, 14);
        }
        e.vvvv = 1;
        add("reserved vvvv", true, 0, GUEST_MEM_SIZE, 6);
        e.vvvv = 0;
      } else {
        add("all table 1", true, ~0ULL, GUEST_MEM_SIZE, 14).initial.xmm[index] = {};
        add("table 2 split", true, 1, GUEST_MEM_SIZE - bytes + 1, 14);
      }
      e.b = true;
      if (op.broadcast()) {
        add("broadcast last", true, 3, GUEST_MEM_SIZE - op.elem);
        add("broadcast split", true, 3, GUEST_MEM_SIZE - op.elem + 1, 14);
        add("broadcast empty", true, 0, GUEST_MEM_SIZE, 14);
        add("broadcast unused", true, ~0ULL, GUEST_MEM_SIZE, 14).initial.xmm[index] = {};
      } else {
        add("reserved memory b", true, 1, GUEST_MEM_SIZE, 6);
      }
      add("register b", false, 3, 0, op.broadcast() && amd_host() ? -1 : 6);
      e.b = false;
      add("missing state", true, 1, GUEST_MEM_SIZE, 6).xcr0_override = guest_xcr0() & 7;
      e.aaa = 0;
      e.z = true;
      add("reserved z", true, 0, GUEST_MEM_SIZE, 6);
    }
  }
}

// VSHUF chooses 128-bit blocks, then masks individual dwords or
// qwords. All four instructions have type E4NF even at VL = 256.
static void add_shuffle_blocks(std::vector<TestCase> &tests) {
  if (!host_has_avx512()) return;
  for (u8 op : {0x23, 0x43}) for (bool w : {false, true})
    for (int ll = host_has(feature::AVX512VL) ? 1 : 2; ll <= 2; ++ll) {
      auto name = std::format("VSHUF{}{}.{}", op == 0x23 ? 'F' : 'I',
                              w ? "64X2" : "32X4", 128 << ll);
      Evex e{.mm = 3, .pp = 1, .W = w, .LL = ll, .vvvv = 1, .rm = 2, .opcode = op};
      ArchState s;
      s.mxcsr = 4; // sticky ZE and no masked exceptions
      for (int r = 1; r <= 2; ++r) for (int i = 0; i < (w ? 8 : 16); ++i) {
        // Distinct signaling NaN payloads must survive unchanged.
        if (w) s.xmm[r].set<u64>(i, 0xfff0000000000000ULL + 256 * r + i);
        else s.xmm[r].set<u32>(i, 0x7f800000 + 256 * r + i);
      }
      for (bool compat : {false, true}) {
        auto add = [&](std::string label, Evex enc, u8 imm, bool mem = false, int fault = -1) -> TestCase & {
          auto code = mem ? enc.encode_rm_mem_imm(imm) : enc.encode_rr_imm(imm);
          TestCase t{std::format("{} {} {}", compat ? 32 : 64, name, label),
                     "Shuffle blocks", std::move(code), s};
          t.compat_mode = compat;
          t.enable_paging = true;
          t.expect_fault = fault >= 0;
          t.expected_vector = fault;
          t.initial.rdi = GUEST_MEM_SIZE;
          return tests.emplace_back(std::move(t));
        };
        for (u8 imm : {0, 1, 2, 3, 0x1b, 0x4e, 0xfc, 0xff})
          add(std::format("imm {:02x}", imm), e, imm);
        for (int dst : {1, 2}) {
          auto m = e;
          m.aaa = 1;
          m.reg = dst;
          add(std::format("alias {} merge", dst), m, 0x1b).initial.kregs[1] = 0xaaaa;
          m.z = true;
          add(std::format("alias {} zero", dst), m, 0x4e).initial.kregs[1] = 0x5555;
        }
        auto bad = e;
        bad.LL = 0;
        add("reserved 128", bad, 0, true, 6);
        for (bool b : {false, true}) {
          auto m = e;
          m.b = b;
          int size = b ? (w ? 8 : 4) : 16 << ll;
          auto mem = [&](std::string label, u64 addr, int fault = -1) -> TestCase & {
            auto &t = add((b ? "broadcast " : "memory ") + label, m, 0x02, true, fault);
            t.initial.rdi = addr;
            return t;
          };
          // imm8[1] selects the upper half of the expanded YMM input.
          auto &t = mem("disp8", DATA_ADDR + 1 - size);
          t.code[t.code.size() - 2] |= 0x40;
          t.code.insert(t.code.end() - 1, 1);
          t.init_data.resize(size + 1);
          memcpy(t.init_data.data() + 1, s.xmm[2].q, size);
          mem("at page end", GUEST_MEM_SIZE - size);
          m.aaa = 1;
          mem("only first source enabled", GUEST_MEM_SIZE - size + 1, 14).initial.kregs[1] = 1;
          m.z = true;
          mem("empty mask", GUEST_MEM_SIZE, 14).initial.kregs[1] = 0;
        }
      }
    }
}

void add_avx_perm_tests(std::vector<TestCase> &tests) {
  add_shuffle_blocks(tests);
  add_vector_insert_tests(tests);
  add_vmaskmov_tests(tests);
  add_permute_expand(tests);
  add_broadcast_forms(tests);
  add_align_blend_compress(tests);
  add_masked_store_faults(tests);
  std::string cat = "AVX perm";
  // VPERMIL reads one vector whether r/m supplies controls or data.
  // A fixed YMM read for the XMM forms used to cross this page.
  for (bool compat : {false, true}) for (bool pd : {false, true})
    for (bool imm : {false, true}) for (bool ymm : {false, true}) {
      Vex v{.mm = imm ? 3 : 2, .pp = 1, .L = ymm, .vvvv = imm ? 0 : 1,
            .opcode = u8((imm ? 4 : 12) + pd)};
      auto code = v.encode_rm_mem();
      if (imm) code.push_back(0x39);
      for (bool over : {false, true}) {
        TestCase t{std::format("{} VPERMILP{} VEX.{} {} page end{}", compat ? 32 : 64,
                               pd ? 'D' : 'S', ymm ? 256 : 128, imm ? "data" : "controls",
                               over ? " + 1" : ""), "VPERMIL width", code};
        t.compat_mode = compat;
        t.enable_paging = true;
        t.initial.rdi = GUEST_MEM_SIZE - (ymm ? 32 : 16) + over;
        t.initial.xmm[1] = xmm_from_u64(1, 2);
        t.expect_fault = over;
        if (over) t.expected_vector = 14;
        tests.push_back(std::move(t));
      }
    }

  add_permutation_forms(tests);
  add_insertps_forms(tests);
  add_packed_immediates(tests);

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

  // VPSHUFD: EVEX.66.0F.W0 70 /r ib (all VLs)
  {
    ArchState s = {};
    for (int i = 0; i < 16; i++) s.xmm[1].set<u32>(i, 0x10 * (i + 1));
    Evex e; e.mm = 1; e.pp = 1; e.W = false; e.opcode = 0x70;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VPSHUFD ") + vl[ll],
                       cat, e.encode_rr_imm(0x1B), s, FL_ALL, 0x3, false});
    }
    // VEX VPSHUFD misaligned — no alignment
    { Vex v; v.mm = 1; v.pp = 1; v.W = false; v.opcode = 0x70;
      v.reg = 0; v.vvvv = 0; v.L = false;
      auto c = v.encode_rm_mem(); c.push_back(0x1B);
      add_vok("VPSHUFD xmm,[rdi] misaligned", c); }
  }

  // VPSHUFHW/VPSHUFLW (all VLs)
  {
    ArchState s = {};
    for (int i = 0; i < 32; i++) s.xmm[1].set<u16>(i, 0x100 * (i + 1));
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      Evex e; e.mm = 1; e.W = false; e.opcode = 0x70;
      e.reg = 0; e.vvvv = 0; e.rm = 1; e.LL = ll; e.aaa = 0; e.z = false;
      e.pp = 2;
      tests.push_back({std::string("VPSHUFHW ") + vl[ll],
                       cat, e.encode_rr_imm(0x1B), s, FL_ALL, 0x3, false});
      e.pp = 3;
      tests.push_back({std::string("VPSHUFLW ") + vl[ll],
                       cat, e.encode_rr_imm(0x1B), s, FL_ALL, 0x3, false});
    }
    // VEX VPSHUFHW/VPSHUFLW misaligned
    { Vex v; v.mm = 1; v.pp = 2; v.W = false; v.opcode = 0x70;
      v.reg = 0; v.vvvv = 0; v.L = false;
      auto c = v.encode_rm_mem(); c.push_back(0x1B);
      add_vok("VPSHUFHW xmm,[rdi] misaligned", c); }
    { Vex v; v.mm = 1; v.pp = 3; v.W = false; v.opcode = 0x70;
      v.reg = 0; v.vvvv = 0; v.L = false;
      auto c = v.encode_rm_mem(); c.push_back(0x1B);
      add_vok("VPSHUFLW xmm,[rdi] misaligned", c); }
  }

  // VPERMD: VL256/512 only
  {
    ArchState s = {};
    for (int i = 0; i < 16; i++) s.xmm[2].set<u32>(i, 0xA0 + i);
    for (int i = 0; i < 16; i++) s.xmm[1].set<u32>(i, (15 - i) % 16);
    Evex e; e.mm = 2; e.pp = 1; e.W = false; e.opcode = 0x36;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    add_evex_rr_tests_vl(tests, cat, "VPERMD", e, s, 0x6, 0xAAAA, 1);
    { Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = 0x36;
      v.reg = 0; v.vvvv = 1; v.L = true;
      add_vok("VPERMD ymm,[rdi] misaligned", v.encode_rm_mem(), {1}); }
  }

  // VEX.256.66.0F3A.W0 00/01. Distinct qwords make the actual
  // permutation observable on hosts that accept W0.
  for (u8 op : {0x00, 0x01}) {
    ArchState s = {};
    for (int i = 0; i < 4; i++) s.xmm[1].q[i] = 0x100000003ULL * (i + 1);
    tests.push_back({op ? "VPERMPD ymm0,ymm1,1Bh VEX.W0" : "VPERMQ ymm0,ymm1,1Bh VEX.W0",
                     cat, {0xC4, 0xE3, 0x7D, op, 0xC1, 0x1B}, s, FL_ALL});
    if (!amd_host()) {
      tests.back().expect_fault = true;
      tests.back().expected_vector = 6;
    }
  }

  // VPERMQ: VL256/512 only
  {
    ArchState s = {};
    for (int i = 0; i < 8; i++) s.xmm[2].q[i] = 0xA0 + i;
    for (int i = 0; i < 8; i++) s.xmm[1].q[i] = (7 - i) % 8;
    Evex e; e.mm = 2; e.pp = 1; e.W = true; e.opcode = 0x36;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    add_evex_rr_tests_vl(tests, cat, "VPERMQ", e, s, 0x6, 0x55, 1);
    // VEX VPERMQ imm: VEX.256.66.0F3A.W1 00 /r ib
    { Vex v; v.mm = 3; v.pp = 1; v.W = true; v.opcode = 0x00;
      v.reg = 0; v.vvvv = 0; v.L = true;
      auto c = v.encode_rm_mem(); c.push_back(0x1B);
      add_vok("VPERMQ ymm,[rdi] misaligned", c); }
  }

  // VPERMILPS/PD (all VLs)
  {
    ArchState s = {};
    for (int i = 0; i < 16; i++) s.xmm[1].set<u32>(i, 0x10 * (i + 1));
    for (int i = 0; i < 16; i++) s.xmm[2].set<u32>(i, (3 - (i % 4)));
    Evex e; e.mm = 2; e.pp = 1; e.W = false; e.opcode = 0x0C;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    add_evex_rr_tests(tests, cat, "VPERMILPS", e, s, 0x6, 0xAAAA);
    { Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = 0x0C;
      v.reg = 0; v.vvvv = 1; v.L = false;
      add_vok("VPERMILPS xmm,[rdi] (reg) misaligned", v.encode_rm_mem(), {1}); }
  }
  {
    ArchState s = {};
    for (int i = 0; i < 8; i++) s.xmm[1].q[i] = 0x100 * (i + 1);
    for (int i = 0; i < 8; i++) s.xmm[2].q[i] = (1 - (i % 2));
    Evex e; e.mm = 2; e.pp = 1; e.W = true; e.opcode = 0x0D;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    add_evex_rr_tests(tests, cat, "VPERMILPD", e, s, 0x6, 0x55);
    { Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = 0x0D;
      v.reg = 0; v.vvvv = 1; v.L = false;
      add_vok("VPERMILPD xmm,[rdi] (reg) misaligned", v.encode_rm_mem(), {1}); }
  }

  // VPALIGNR (all VLs)
  {
    ArchState s = {};
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[1].q)[i] = 0xA0 + (i % 16);
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[2].q)[i] = 0x10 + (i % 16);
    Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = 0x0F;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VPALIGNR ") + vl[ll],
                       cat, e.encode_rr_imm(4), s, FL_ALL, 0x7, false});
    }
    { Vex v; v.mm = 3; v.pp = 1; v.W = false; v.opcode = 0x0F;
      v.reg = 0; v.vvvv = 1; v.L = false;
      auto c = v.encode_rm_mem(); c.push_back(4);
      add_vok("VPALIGNR xmm,[rdi] misaligned", c, {1}); }
  }

  // VALIGND/Q (all VLs)
  {
    ArchState s = {};
    for (int i = 0; i < 16; i++) s.xmm[1].set<u32>(i, 0xA0 + i);
    for (int i = 0; i < 16; i++) s.xmm[2].set<u32>(i, 0x10 + i);
    Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = 0x03;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VALIGND ") + vl[ll],
                       cat, e.encode_rr_imm(2), s, FL_ALL, 0x7, false});
    }
  }
  {
    ArchState s = {};
    for (int i = 0; i < 8; i++) s.xmm[1].q[i] = 0xA0 + i;
    for (int i = 0; i < 8; i++) s.xmm[2].q[i] = 0x10 + i;
    Evex e; e.mm = 3; e.pp = 1; e.W = true; e.opcode = 0x03;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VALIGNQ ") + vl[ll],
                       cat, e.encode_rr_imm(1), s, FL_ALL, 0x7, false});
    }
  }

  // VPBROADCASTD/Q/B/W (all VLs)
  {
    ArchState s = {};
    s.xmm[1] = xmm_from_u64(0xDEADBEEFCAFEBABE, 0x1234567890ABCDEF);
    struct { const char *name; u8 opcode; bool W; u32 kmask; } bcasts[] = {
      {"VPBROADCASTD", 0x58, false, 0xAAAA},
      {"VPBROADCASTQ", 0x59, true,  0x55},
      {"VPBROADCASTB", 0x78, false, 0xAAAAAAAA},
      {"VPBROADCASTW", 0x79, false, 0x55555555},
    };
    for (const auto &b : bcasts) {
      Evex e; e.mm = 2; e.pp = 1; e.W = b.W; e.opcode = b.opcode;
      e.reg = 0; e.vvvv = 0; e.rm = 1;
      add_evex_rr_tests(tests, cat, b.name, e, s, 0x2, b.kmask);
    }
    // VEX broadcast from memory — no alignment
    { Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = 0x58;
      v.reg = 0; v.vvvv = 0; v.L = false;
      add_vok("VPBROADCASTD xmm,[rdi] misaligned", v.encode_rm_mem()); }
    { Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = 0x59;
      v.reg = 0; v.vvvv = 0; v.L = false;
      add_vok("VPBROADCASTQ xmm,[rdi] misaligned", v.encode_rm_mem()); }
    { Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = 0x78;
      v.reg = 0; v.vvvv = 0; v.L = false;
      add_vok("VPBROADCASTB xmm,[rdi] misaligned", v.encode_rm_mem()); }
    { Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = 0x79;
      v.reg = 0; v.vvvv = 0; v.L = false;
      add_vok("VPBROADCASTW xmm,[rdi] misaligned", v.encode_rm_mem()); }
  }

  // VBROADCASTSS (all VLs)
  {
    ArchState s = {};
    float f = 3.14f; memcpy(&s.xmm[1].q[0], &f, 4);
    Evex e; e.mm = 2; e.pp = 1; e.W = false; e.opcode = 0x18;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    add_evex_rr_tests(tests, cat, "VBROADCASTSS", e, s, 0x2, 0xAAAA);
    { Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = 0x18;
      v.reg = 0; v.vvvv = 0; v.L = false;
      add_vok("VBROADCASTSS xmm,[rdi] misaligned", v.encode_rm_mem()); }
  }

  // VBROADCASTSD: VL256/512 only
  {
    ArchState s = {};
    double d = 2.718; memcpy(&s.xmm[1].q[0], &d, 8);
    Evex e; e.mm = 2; e.pp = 1; e.W = true; e.opcode = 0x19;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    add_evex_rr_tests_vl(tests, cat, "VBROADCASTSD", e, s, 0x2, 0x55, 1);
    { Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = 0x19;
      v.reg = 0; v.vvvv = 0; v.L = true;
      add_vok("VBROADCASTSD ymm,[rdi] misaligned", v.encode_rm_mem()); }
    // VBROADCASTF128: VEX.256.66.0F38 1A
    { Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = 0x1A;
      v.reg = 0; v.vvvv = 0; v.L = true;
      add_vok("VBROADCASTF128 ymm,[rdi] misaligned", v.encode_rm_mem()); }
    // VBROADCASTI128: VEX.256.66.0F38 5A
    { Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = 0x5A;
      v.reg = 0; v.vvvv = 0; v.L = true;
      add_vok("VBROADCASTI128 ymm,[rdi] misaligned", v.encode_rm_mem()); }
  }

  // VMOVDDUP/VMOVSHDUP/VMOVSLDUP (all VLs)
  {
    ArchState s = {};
    for (int i = 0; i < 8; i++) s.xmm[1].q[i] = 0x1000 * (i + 1) + i;
    Evex e; e.mm = 1; e.reg = 0; e.vvvv = 0; e.rm = 1;
    e.pp = 3; e.W = true; e.opcode = 0x12;
    add_evex_rr_tests(tests, cat, "VMOVDDUP", e, s, 0x2, 0x55);
    e.pp = 2; e.W = false; e.opcode = 0x16;
    add_evex_rr_tests(tests, cat, "VMOVSHDUP", e, s, 0x2, 0xAAAA);
    e.pp = 2; e.W = false; e.opcode = 0x12;
    add_evex_rr_tests(tests, cat, "VMOVSLDUP", e, s, 0x2, 0xAAAA);
  }

  // VSHUFPS/PD (all VLs)
  {
    ArchState s = {};
    for (int i = 0; i < 16; i++) s.xmm[1].set<u32>(i, 0x10 * (i + 1));
    for (int i = 0; i < 16; i++) s.xmm[2].set<u32>(i, 0xA0 + i);
    Evex e; e.mm = 1; e.pp = 0; e.W = false; e.opcode = 0xC6;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VSHUFPS ") + vl[ll],
                       cat, e.encode_rr_imm(0x1B), s, FL_ALL, 0x7, false});
    }
  }
  {
    ArchState s = {};
    for (int i = 0; i < 8; i++) s.xmm[1].q[i] = 0x100 * (i + 1);
    for (int i = 0; i < 8; i++) s.xmm[2].q[i] = 0xA00 + i;
    Evex e; e.mm = 1; e.pp = 1; e.W = true; e.opcode = 0xC6;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VSHUFPD ") + vl[ll],
                       cat, e.encode_rr_imm(0x05), s, FL_ALL, 0x7, false});
    }
  }

  // VPERMW/VPERMB (all VLs)
  {
    ArchState s = {};
    for (int i = 0; i < 32; i++) s.xmm[2].set<u16>(i, 0x100 * (i + 1));
    for (int i = 0; i < 32; i++) s.xmm[1].set<u16>(i, (31 - i));
    Evex e; e.mm = 2; e.pp = 1; e.W = true; e.opcode = 0x8D;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    add_evex_rr_tests(tests, cat, "VPERMW", e, s, 0x6, 0x55555555);
  }
  {
    ArchState s = {};
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[2].q)[i] = i + 1;
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[1].q)[i] = (63 - i);
    Evex e; e.mm = 2; e.pp = 1; e.W = false; e.opcode = 0x8D;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    add_evex_rr_tests(tests, cat, "VPERMB", e, s, 0x6, 0xAAAAAAAA);
  }

  // VPERMPS: EVEX.66.0F38.W0 16 /r (VL256/512 only)
  {
    ArchState s = {};
    for (int i = 0; i < 16; i++) s.xmm[2].set<u32>(i, 0xA0 + i);
    for (int i = 0; i < 16; i++) s.xmm[1].set<u32>(i, (15 - i) % 16);
    Evex e; e.mm = 2; e.pp = 1; e.W = false; e.opcode = 0x16;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    add_evex_rr_tests_vl(tests, cat, "VPERMPS", e, s, 0x6, 0xAAAA, 1);
    { Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = 0x16;
      v.reg = 0; v.vvvv = 1; v.L = true;
      add_vok("VPERMPS ymm,[rdi] misaligned", v.encode_rm_mem(), {1}); }
  }

  // VPERMPD: EVEX.66.0F38.W1 16 /r (VL256/512 only)
  {
    ArchState s = {};
    for (int i = 0; i < 8; i++) s.xmm[2].q[i] = 0xA0 + i;
    for (int i = 0; i < 8; i++) s.xmm[1].q[i] = (7 - i) % 8;
    Evex e; e.mm = 2; e.pp = 1; e.W = true; e.opcode = 0x16;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    add_evex_rr_tests_vl(tests, cat, "VPERMPD", e, s, 0x6, 0x55, 1);
    // VEX VPERMPD imm: VEX.256.66.0F3A.W1 01 /r ib
    { Vex v; v.mm = 3; v.pp = 1; v.W = true; v.opcode = 0x01;
      v.reg = 0; v.vvvv = 0; v.L = true;
      auto c = v.encode_rm_mem(); c.push_back(0x1B);
      add_vok("VPERMPD ymm,[rdi] misaligned", c); }
  }

  // VPERMI2D: EVEX.66.0F38.W0 76 /r
  // VPERMI2Q: EVEX.66.0F38.W1 76 /r
  // VPERMI2PS: EVEX.66.0F38.W0 77 /r
  // VPERMI2PD: EVEX.66.0F38.W1 77 /r
  // VPERMI2B: EVEX.66.0F38.W0 75 /r
  // VPERMI2W: EVEX.66.0F38.W1 75 /r
  {
    ArchState s = {};
    // dst = indices, src1(vvvv) = table0, src2(rm) = table1
    for (int i = 0; i < 16; i++) s.xmm[0].set<u32>(i, i);  // indices
    for (int i = 0; i < 16; i++) s.xmm[1].set<u32>(i, 0xA0 + i);
    for (int i = 0; i < 16; i++) s.xmm[2].set<u32>(i, 0xB0 + i);

    Evex e; e.mm = 2; e.pp = 1; e.reg = 0; e.vvvv = 1; e.rm = 2;
    e.W = false; e.opcode = 0x76;
    add_evex_rr_tests(tests, cat, "VPERMI2D", e, s, 0x7, 0xAAAA);
    e.W = true;
    add_evex_rr_tests(tests, cat, "VPERMI2Q", e, s, 0x7, 0x55);
    e.W = false; e.opcode = 0x77;
    add_evex_rr_tests(tests, cat, "VPERMI2PS", e, s, 0x7, 0xAAAA);
    e.W = true;
    add_evex_rr_tests(tests, cat, "VPERMI2PD", e, s, 0x7, 0x55);
  }
  {
    ArchState s = {};
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[0].q)[i] = i;
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[1].q)[i] = 0xA0 + i;
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[2].q)[i] = 0xB0 + i;

    Evex e; e.mm = 2; e.pp = 1; e.reg = 0; e.vvvv = 1; e.rm = 2;
    e.W = false; e.opcode = 0x75;
    add_evex_rr_tests(tests, cat, "VPERMI2B", e, s, 0x7, 0xAAAAAAAA);
    e.W = true;
    add_evex_rr_tests(tests, cat, "VPERMI2W", e, s, 0x7, 0x55555555);
  }

  // VPERMT2D: EVEX.66.0F38.W0 7E /r
  // VPERMT2Q: EVEX.66.0F38.W1 7E /r
  // VPERMT2PS: EVEX.66.0F38.W0 7F /r
  // VPERMT2PD: EVEX.66.0F38.W1 7F /r
  // VPERMT2B: EVEX.66.0F38.W0 7D /r
  // VPERMT2W: EVEX.66.0F38.W1 7D /r
  {
    ArchState s = {};
    for (int i = 0; i < 16; i++) s.xmm[0].set<u32>(i, 0xA0 + i);  // table0
    for (int i = 0; i < 16; i++) s.xmm[1].set<u32>(i, i);  // indices (vvvv)
    for (int i = 0; i < 16; i++) s.xmm[2].set<u32>(i, 0xB0 + i);  // table1

    Evex e; e.mm = 2; e.pp = 1; e.reg = 0; e.vvvv = 1; e.rm = 2;
    e.W = false; e.opcode = 0x7E;
    add_evex_rr_tests(tests, cat, "VPERMT2D", e, s, 0x7, 0xAAAA);
    e.W = true;
    add_evex_rr_tests(tests, cat, "VPERMT2Q", e, s, 0x7, 0x55);
    e.W = false; e.opcode = 0x7F;
    add_evex_rr_tests(tests, cat, "VPERMT2PS", e, s, 0x7, 0xAAAA);
    e.W = true;
    add_evex_rr_tests(tests, cat, "VPERMT2PD", e, s, 0x7, 0x55);
  }
  {
    ArchState s = {};
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[0].q)[i] = 0xA0 + i;
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[1].q)[i] = i;
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[2].q)[i] = 0xB0 + i;

    Evex e; e.mm = 2; e.pp = 1; e.reg = 0; e.vvvv = 1; e.rm = 2;
    e.W = false; e.opcode = 0x7D;
    add_evex_rr_tests(tests, cat, "VPERMT2B", e, s, 0x7, 0xAAAAAAAA);
    e.W = true;
    add_evex_rr_tests(tests, cat, "VPERMT2W", e, s, 0x7, 0x55555555);
  }

  // =====================================================================
  // Broadcasts from general-purpose and mask registers, the bit shuffle
  // into a mask, the immediate in-lane qword permute, the 128-bit lane
  // shuffles, and the insert/extract family:
  //   VPBROADCASTW v {k}{z}, r32        EVEX.66.0F38.W0 7B
  //   VPBROADCASTD/Q v {k}{z}, r32/r64  EVEX.66.0F38.W0/W1 7C
  //   VPBROADCASTMB2Q v, k              EVEX.F3.0F38.W1 2A
  //   VPSHUFBITQMB k {k}, v, v/m        EVEX.66.0F38.W0 8F
  //   VPERMILPD v {k}{z}, v/m/bcst, imm8            EVEX.66.0F3A.W1 05
  //   VSHUFF32X4/F64X2, VSHUFI32X4/I64X2, imm8      EVEX.66.0F3A.W0/W1 23, 43
  //   VINSERTF32X4/F64X2 18, VEXTRACTF32X4/F64X2 19, VINSERTF32X8/F64X4 1A,
  //   VEXTRACTF32X8/F64X4 1B, and the integer twins 38, 39, 3A, 3B
  //   VINSERTPS xmm, xmm, xmm/m32, imm8             EVEX.66.0F3A.W0 21
  // =====================================================================
  {
    const char *vl_name[] = {"xmm", "ymm", "zmm"};
    std::vector<u8> mem(64);
    for (int i = 0; i < 64; i++) mem[i] = 0xC0 + i;

    // reg-reg with imm8 at the given VLs: no mask, zeroing, merging; the
    // merging destination gets a sentinel.  The mask is loaded through the
    // initial k1 so 32- and 64-bit masks work too.
    auto add_imm_vls = [&](const std::string &name, Evex e, ArchState init,
                           u32 inputs, u8 imm, u64 kmask, int min_ll, int max_ll) {
      init = with_vector_inputs(init, inputs);
      for (int ll = min_ll; ll <= max_ll; ll++) {
        e.LL = ll;
        std::string sfx = std::format(" {} imm={:#x}", vl_name[ll], imm);
        e.aaa = 0; e.z = false;
        tests.push_back({name + sfx, cat, e.encode_rr_imm(imm), init, FL_ALL, 0, false});
        if (!kmask) continue;
        ArchState km = init; km.kregs[1] = kmask;
        e.aaa = 1; e.z = true;
        tests.push_back({name + sfx + " {k1}{z}", cat, e.encode_rr_imm(imm), km, FL_ALL, 0, false});
        e.aaa = 1; e.z = false;
        tests.push_back({name + sfx + " {k1}", cat, e.encode_rr_imm(imm),
                         with_merge_input(km, inputs, e.reg), FL_ALL, 0, false});
      }
    };
    // memory source [rdi] (and the broadcast form when bcast is set)
    auto add_imm_mem = [&](const std::string &name, Evex e, ArchState init, u32 inputs,
                           u8 imm, int min_ll, int max_ll, bool bcast) {
      init = with_vector_inputs(init, inputs);
      init.rdi = DATA_ADDR;
      for (int ll = min_ll; ll <= max_ll; ll++) {
        e.LL = ll; e.aaa = 0; e.z = false;
        TestCase tc; tc.category = cat; tc.initial = init; tc.init_data = mem;
        tc.name = std::format("{} {} [rdi] imm={:#x}", name, vl_name[ll], imm);
        tc.code = e.encode_rm_mem_imm(imm);
        tests.push_back(std::move(tc));
        if (bcast) {
          TestCase tb; tb.category = cat; tb.initial = init; tb.init_data = mem;
          tb.name = std::format("{} {} [rdi]{{1toN}} imm={:#x}", name, vl_name[ll], imm);
          tb.code = e.encode_rm_bcast_imm(imm);
          tests.push_back(std::move(tb));
        }
      }
    };

    // VPBROADCASTW/D/Q from a GPR, from rax and from r9.
    {
      ArchState s; s.rax = 0x0123456789ABCDEF; s.r9 = 0xFEDCBA9876543210;
      for (int gpr : {0, 9}) {
        ArchState in = with_gpr_inputs(s, {gpr ? &ArchState::r9 : &ArchState::rax});
        std::string src = gpr ? "r9" : "rax";
        Evex e; e.mm = 2; e.pp = 1; e.reg = 0; e.vvvv = 0; e.rm = gpr;
        e.W = false; e.opcode = 0x7B;
        add_evex_rr_tests(tests, cat, ("VPBROADCASTW " + src).c_str(), e, in, 0, 0xA5A5);
        e.opcode = 0x7C;
        add_evex_rr_tests(tests, cat, ("VPBROADCASTD " + src).c_str(), e, in, 0, 0xAAAA);
        e.W = true;
        add_evex_rr_tests(tests, cat, ("VPBROADCASTQ " + src).c_str(), e, in, 0, 0x55);
      }
    }

    // VPBROADCASTMB2Q: the low byte of the mask register named by ModRM.r/m.
    {
      ArchState s; s.kregs[1] = 0xFFFF00A5C3; s.kregs[7] = 0x3C;
      Evex e; e.mm = 2; e.pp = 2; e.W = true; e.opcode = 0x2A; e.reg = 0; e.vvvv = 0;
      for (int k : {1, 7}) {
        e.rm = k;
        for (int ll = 0; ll <= 2; ll++) {
          e.LL = ll;
          tests.push_back({std::format("VPBROADCASTMB2Q {}0,k{}", vl_name[ll], k),
                           cat, e.encode_rr(), s, FL_ALL, 0, false});
        }
      }
    }

    // VPSHUFBITQMB k1{k2}, v(vvvv), v/m(rm): bit m of SRC1.qword[i] where
    // m is byte j of SRC2.qword[i] & 63.  Distinct operands so a swap shows.
    {
      ArchState s;
      for (int i = 0; i < 8; i++) s.xmm[1].q[i] = 0x8000000000000001ULL << (i * 3) | (0x00FF00FF00FF00FFULL >> i);
      for (int i = 0; i < 64; i++) ((u8 *)s.xmm[2].q)[i] = (u8)((i * 37 + 5) & 0xFF);  // indices, some >= 64
      s.kregs[2] = 0x5A5A5A5AF0F0F0F0ULL;
      Evex e; e.mm = 2; e.pp = 1; e.W = false; e.opcode = 0x8F; e.reg = 1; e.vvvv = 1; e.rm = 2;
      for (int ll = 0; ll <= 2; ll++) {
        e.LL = ll;
        e.aaa = 0;
        tests.push_back({std::format("VPSHUFBITQMB k1,{}1,{}2", vl_name[ll], vl_name[ll]),
                         cat, e.encode_rr(), with_vector_inputs(s, 0x6), FL_ALL, 0, false});
        e.aaa = 2;
        tests.push_back({std::format("VPSHUFBITQMB k1{{k2}},{}1,{}2", vl_name[ll], vl_name[ll]),
                         cat, e.encode_rr(), with_vector_inputs(s, 0x6), FL_ALL, 0, false});
        e.aaa = 0;
        TestCase tc; tc.category = cat;
        tc.name = std::format("VPSHUFBITQMB k1,{}1,[rdi]", vl_name[ll]);
        tc.code = e.encode_rm_mem();
        tc.initial = with_vector_inputs(s, 0x2); tc.initial.rdi = DATA_ADDR;
        tc.init_data = mem;
        tests.push_back(std::move(tc));

        // k1 aliases the writemask. Select adjacent index bytes on
        // opposite sides of the page boundary, including the top bit.
        e.aaa = 1;
        for (bool compat : {false, true}) {
          auto check_page = [&](int mapped, u64 mask, bool fault) {
            TestCase page{std::format("{} VPSHUFBITQMB {} k1{{k1}} mapped={} mask={:#x}",
                                      compat ? 32 : 64, vl_name[ll], mapped, mask),
                          "VPSHUFBITQMB pages", e.encode_rm_mem()};
            page.compat_mode = compat;
            page.enable_paging = true;
            page.initial.xmm[1] = s.xmm[1];
            page.initial.kregs[1] = mask;
            page.initial.rdi = GUEST_MEM_SIZE - mapped;
            page.expect_fault = fault;
            if (fault) page.expected_vector = 14;
            tests.push_back(std::move(page));
          };
          check_page(0, 0, false);
          check_page(1, 1, false);
          check_page(1, 2, true);
          int bytes = 16 << ll;
          check_page(bytes - 1, 1ULL << (bytes - 2), false);
          check_page(bytes - 1, 1ULL << (bytes - 1), true);
        }
      }
    }

    // VPERMILPD with imm8: bit i selects the low or high qword of the
    // 128-bit lane for element i.
    {
      ArchState s;
      for (int i = 0; i < 8; i++) s.xmm[1].q[i] = 0x1010101010101010ULL * (i + 1);
      Evex e; e.mm = 3; e.pp = 1; e.W = true; e.opcode = 0x05; e.reg = 0; e.vvvv = 0; e.rm = 1;
      for (u8 imm : {0x00, 0x5A, 0xFF})
        add_imm_vls("VPERMILPD", e, s, 0x2, imm, 0x55, 0, 2);
      add_imm_mem("VPERMILPD", e, s, 0, 0x5A, 0, 2, true);
    }

    // VSHUFF32X4/F64X2 and VSHUFI32X4/I64X2: 128-bit lanes from src1 (low
    // half) and src2 (high half) selected by imm8; 256- and 512-bit only.
    {
      ArchState s;
      for (int i = 0; i < 16; i++) { s.xmm[1].set<u32>(i, 0xA0000000 + i); s.xmm[2].set<u32>(i, 0xB0000000 + i); }
      for (u8 op : {0x23, 0x43}) {
        std::string f = op == 0x23 ? "VSHUFF" : "VSHUFI";
        Evex e; e.mm = 3; e.pp = 1; e.opcode = op; e.reg = 0; e.vvvv = 1; e.rm = 2;
        e.W = false;
        for (u8 imm : {0x4E, 0x1B, 0xFF})
          add_imm_vls(f + "32X4", e, s, 0x6, imm, 0xAAAA, 1, 2);
        add_imm_mem(f + "32X4", e, s, 0x2, 0x4E, 1, 2, true);
        e.W = true;
        for (u8 imm : {0x4E, 0x03})
          add_imm_vls(f + "64X2", e, s, 0x6, imm, 0x55, 1, 2);
        add_imm_mem(f + "64X2", e, s, 0x2, 0x4E, 1, 2, true);
      }
    }

    // Insert/extract of 128- and 256-bit pieces.
    {
      ArchState s;
      for (int i = 0; i < 16; i++) { s.xmm[1].set<u32>(i, 0xA0000000 + i); s.xmm[2].set<u32>(i, 0xB0000000 + i); }
      struct { const char *name; u8 op; bool W; int min_ll; } ins[] = {
        {"VINSERTF32X4", 0x18, false, 1}, {"VINSERTF64X2", 0x18, true, 1},
        {"VINSERTI32X4", 0x38, false, 1}, {"VINSERTI64X2", 0x38, true, 1},
        {"VINSERTF32X8", 0x1A, false, 2}, {"VINSERTF64X4", 0x1A, true, 2},
        {"VINSERTI32X8", 0x3A, false, 2}, {"VINSERTI64X4", 0x3A, true, 2},
      };
      for (auto &in : ins) {
        Evex e; e.mm = 3; e.pp = 1; e.W = in.W; e.opcode = in.op; e.reg = 0; e.vvvv = 1; e.rm = 2;
        for (u8 imm : {0, 1, 2, 3})
          add_imm_vls(in.name, e, s, 0x6, imm, in.W ? 0x55 : 0xAAAA, in.min_ll, 2);
        add_imm_mem(in.name, e, s, 0x2, 1, in.min_ll, 2, false);
      }

      // Extract: ModRM.reg is the source vector, r/m the xmm/ymm or memory
      // destination.  Memory destinations honour the writemask per element.
      struct { const char *name; u8 op; bool W; int min_ll; } ext[] = {
        {"VEXTRACTF32X4", 0x19, false, 1}, {"VEXTRACTF64X2", 0x19, true, 1},
        {"VEXTRACTI32X4", 0x39, false, 1}, {"VEXTRACTI64X2", 0x39, true, 1},
        {"VEXTRACTF32X8", 0x1B, false, 2}, {"VEXTRACTF64X4", 0x1B, true, 2},
        {"VEXTRACTI32X8", 0x3B, false, 2}, {"VEXTRACTI64X4", 0x3B, true, 2},
      };
      for (auto &ex : ext) {
        Evex e; e.mm = 3; e.pp = 1; e.W = ex.W; e.opcode = ex.op; e.reg = 1; e.vvvv = 0; e.rm = 0;
        ArchState in = with_vector_inputs(s, 0x2);
        for (int ll = ex.min_ll; ll <= 2; ll++) {
          e.LL = ll;
          for (u8 imm : {0, 1, 3}) {
            std::string sfx = std::format(" xmm0,{}1 imm={}", vl_name[ll], imm);
            e.aaa = 0; e.z = false;
            tests.push_back({ex.name + sfx, cat, e.encode_rr_imm(imm), in, FL_ALL, 0, false});
            ArchState km = in; km.kregs[1] = ex.W ? 0x5 : 0x55;
            e.aaa = 1; e.z = true;
            tests.push_back({ex.name + sfx + " {k1}{z}", cat, e.encode_rr_imm(imm), km, FL_ALL, 0, false});
            e.aaa = 1; e.z = false;
            tests.push_back({ex.name + sfx + " {k1}", cat, e.encode_rr_imm(imm),
                             with_merge_input(km, 0x2, 0), FL_ALL, 0, false});
          }
          // to memory, unmasked and masked
          for (int masked = 0; masked <= 1; masked++) {
            e.aaa = masked; e.z = false;
            TestCase tc; tc.category = cat;
            tc.name = std::format("{} [rdi]{},{}1 imm=1", ex.name, masked ? "{k1}" : "", vl_name[ll]);
            tc.code = e.encode_rm_mem_imm(1);
            tc.initial = in; tc.initial.rdi = DATA_ADDR;
            if (masked) tc.initial.kregs[1] = ex.W ? 0x9 : 0x69;
            tc.init_data = std::vector<u8>(64, 0xCC); tc.compare_data_len = 64;
            tests.push_back(std::move(tc));
          }
        }
      }

      // EVEX.128 is not a defined vector length for these: #UD.
      for (u8 op : {0x18, 0x19, 0x1A, 0x1B}) {
        Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = op; e.reg = 0; e.vvvv = 1; e.rm = 2; e.LL = 0;
        TestCase tc; tc.category = cat;
        tc.name = std::format("VINSERT/VEXTRACT opcode {:#x} with L'L=0 #UD", op);
        tc.code = e.encode_rr_imm(0);
        tc.initial = with_vector_inputs(s, 0x6);
        tc.expect_fault = true; tc.expected_vector = 6;
        tests.push_back(std::move(tc));
      }
      for (u8 op : {0x1A, 0x1B}) {
        Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = op; e.reg = 0; e.vvvv = 1; e.rm = 2; e.LL = 1;
        TestCase tc; tc.category = cat;
        tc.name = std::format("VINSERT/VEXTRACT opcode {:#x} with L'L=1 #UD", op);
        tc.code = e.encode_rr_imm(0);
        tc.initial = with_vector_inputs(s, 0x6);
        tc.expect_fault = true; tc.expected_vector = 6;
        tests.push_back(std::move(tc));
      }
    }

    // VINSERTPS: imm8[7:6] selects the source element (register form),
    // [5:4] the destination position, [3:0] zeroes elements.
    {
      ArchState s;
      for (int i = 0; i < 4; i++) { s.xmm[1].set<u32>(i, 0xA0 + i); s.xmm[2].set<u32>(i, 0xB0 + i); }
      Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = 0x21; e.reg = 0; e.vvvv = 1; e.rm = 2; e.LL = 0;
      for (u8 imm : {0x00, 0x10, 0xC8, 0x0F, 0xE9, 0x36})
        tests.push_back({std::format("VINSERTPS xmm0,xmm1,xmm2,{:#x}", imm), cat,
                         e.encode_rr_imm(imm), with_vector_inputs(s, 0x6), FL_ALL, 0, false});
      for (u8 imm : {0x00, 0x30, 0xC5}) {
        TestCase tc; tc.category = cat;
        tc.name = std::format("VINSERTPS xmm0,xmm1,[rdi],{:#x}", imm);
        tc.code = e.encode_rm_mem_imm(imm);
        tc.initial = with_vector_inputs(s, 0x2); tc.initial.rdi = DATA_ADDR;
        tc.init_data = mem;
        tests.push_back(std::move(tc));
      }
    }
  }
}
