#include "kvm-avx-encoder.h"

// The selection mask does not suppress memory accesses. Check the full
// source width even with every element taken from the first input.
static void add_blend_forms(std::vector<TestCase> &tests) {
  struct Op { const char *name; u8 sse, vex; bool variable; };
  constexpr Op ops[] = {
    {"BLENDPD", 0x0D, 0x0D, false}, {"BLENDPS", 0x0C, 0x0C, false},
    {"BLENDVPD", 0x15, 0x4B, true}, {"BLENDVPS", 0x14, 0x4A, true},
  };
  for (Op op : ops) {
    for (int vl : {0, 128, 256}) {
      bool legacy = vl == 0;
      if (!host_has(legacy ? feature::SSE4_1 : feature::AVX)) continue;
      int bytes = vl == 256 ? 32 : 16;
      auto encode = [&](bool mem, u8 imm, bool w = false) {
        if (legacy) {
          // XMM1 is the first input and destination, XMM0 the implicit mask.
          std::vector<u8> code = {0x66, 0x0F, u8(op.variable ? 0x38 : 0x3A),
                                  op.sse, u8(mem ? 0x0F : 0xCA)};
          if (!op.variable) code.push_back(imm);
          return code;
        }
        Vex v{.mm = 3, .pp = 1, .W = w, .L = vl == 256, .vvvv = 1, .rm = 2, .opcode = op.vex};
        if (op.variable) imm = 0x35; // XMM3 or YMM3, low nibble ignored
        return mem ? v.encode_rm_mem_imm(imm) : v.encode_rr_imm(imm);
      };
      for (bool compat : {false, true}) {
        auto label = std::format("{}{} {} mode{} ", legacy ? "" : "V", op.name,
                                 bytes * 8, compat ? 32 : 64);
        // Distinct payloads include signaling NaNs and subnormals.
        // Unmask all FP exceptions and leave a sticky ZE set.
        ArchState s{.mxcsr = 4};
        ZmmVal right{};
        int mask = legacy ? 0 : 3;
        for (int i = 0; i < bytes / 8; i++) {
          s.xmm[1].q[i] = 0x7FF000017F800001ULL + i;
          right.q[i] = 0x0000000100000001ULL + i;
          if (op.variable)
            s.xmm[mask].q[i] = i == 1 || i == 2 ? 0x800000007FFFFFFFULL : 0x7FFFFFFF80000000ULL;
        }
        // 95h uses different bits in the upper and lower 128-bit lanes.
        // VEX.W is ignored for the immediate forms.
        TestCase reg{label + "register", "Blend forms", encode(false, 0x95, !op.variable), s};
        reg.compat_mode = compat;
        memcpy(reg.initial.xmm[2].q, right.q, bytes);
        tests.push_back(std::move(reg));

        auto mem = [&](const char *name, u64 addr, int vector = -1, bool w = false) {
          TestCase tc{label + name, "Blend forms", encode(true, 0x95, w), s};
          tc.compat_mode = compat;
          tc.enable_paging = true;
          tc.initial.rdi = addr;
          tc.expect_fault = vector >= 0;
          tc.expected_vector = vector;
          if (addr == DATA_ADDR || addr == DATA_ADDR + 1) {
            tc.init_data.resize(bytes + 1);
            memcpy(tc.init_data.data() + (addr - DATA_ADDR), right.q, bytes);
          }
          tests.push_back(std::move(tc));
        };
        mem("memory", DATA_ADDR + !legacy);
        if (legacy) {
          mem("misaligned", DATA_ADDR + 1, 13);
          if (host_mxcsr_mask() & (1u << 17)) {
            mem("misaligned MM=1", DATA_ADDR + 1);
            tests.back().initial.mxcsr |= 1u << 17;
          }
        } else if (op.variable) {
          mem("W=1 before #PF", GUEST_MEM_SIZE, 6, true);
        }
        mem("end of page", GUEST_MEM_SIZE - bytes);
        mem("unused memory input", legacy ? GUEST_MEM_SIZE : GUEST_MEM_SIZE - bytes + 1, 14);
        if (op.variable) tests.back().initial.xmm[mask] = {};
        else tests.back().code.back() = 0;

        mem("disabled before #PF", GUEST_MEM_SIZE, 6);
        if (legacy) tests.back().cr4_override = guest_cr4() & ~CR4_OSFXSR;
        else tests.back().xcr0_override = 3;
      }
    }
  }
}

// Only each element's sign bit matters. Inactive elements have all
// their other bits set, active elements have just the sign bit set.
static void add_vpmaskmov_tests(std::vector<TestCase> &tests) {
  if (!host_has(feature::AVX2)) return;
  for (int elem : {4, 8}) {
    for (int bytes : {16, 32}) {
      int lanes = bytes / elem;
      int all = (1 << lanes) - 1;
      for (bool store : {false, true}) {
        Vex v{.mm = 2, .pp = 1, .W = elem == 8, .L = bytes == 32,
              .reg = 2, .vvvv = 1, .rm = 3, .opcode = u8(store ? 0x8e : 0x8c)};
        auto add = [&](std::string label, int mask, u64 addr, int fault = -1) -> TestCase & {
          TestCase t;
          t.category = "Integer mask move";
          t.name = std::format("vpmaskmov{} {} {} {} mask={:#x}", elem == 4 ? 'd' : 'q',
                               bytes * 8, store ? "store" : "load", label, mask);
          t.code = v.encode_rm_mem();
          t.enable_paging = true;
          t.expected_vector = fault;
          t.expect_fault = fault >= 0;
          t.initial.rdi = addr;
          t.init_data.resize(bytes + 1);
          for (int i = 0; i <= bytes; i++) t.init_data[i] = 0x31 + 2 * i;
          for (int i = 0; i < lanes; i++) {
            bool active = (mask >> i) & 1;
            if (elem == 4) t.initial.xmm[1].set<u32>(i, active ? 0x80000000 : 0x7fffffff);
            else t.initial.xmm[1].set<u64>(i, active ? 1ULL << 63 : ~(1ULL << 63));
          }
          if (store)
            for (int i = 0; i < bytes / 8; i++)
              t.initial.xmm[2].q[i] = 0xfedcba9876543210ULL + i;
          return tests.emplace_back(std::move(t));
        };
        for (int mask = 0; mask <= all; mask++)
          add("unaligned", mask, DATA_ADDR + 1);
        auto alias = v;
        alias.reg = 1;
        auto &a = add("alias", 0x55 & all, DATA_ADDR);
        a.code = alias.encode_rm_mem();
        a.compat_mode = true;
        add("register", 0, DATA_ADDR, 6).code = v.encode_rr();
        add("off", 0, GUEST_MEM_SIZE);
        add("noncanonical off", 0, 0x0100000000000000);
        add("noncanonical", 1, 0x0100000000000000, 13);
        add("last", 1, GUEST_MEM_SIZE - elem).compat_mode = true;
        add("split element", 1, GUEST_MEM_SIZE - elem + 1, 14);
        add("cross", all, GUEST_MEM_SIZE - elem, 14);
        int top = 1 << (lanes - 1);
        add("sparse", top | 1, GUEST_MEM_SIZE - elem, 14);
        add("first enabled", top, GUEST_MEM_SIZE, 14);
        add("no YMM", 0, GUEST_MEM_SIZE, 6).xcr0_override = 3;
      }
    }
  }
}

// VZEROALL and VZEROUPPER affect 16 registers in 64-bit code,
// eight in compatibility mode, and leave ZMM16-31 untouched.
static void add_vzero_modes(std::vector<TestCase> &tests) {
  if (!host_has(feature::AVX)) return;
  for (bool compat : {false, true}) for (bool all : {false, true}) {
    auto label = std::format("{} {} ", compat ? 32 : 64, all ? "vzeroall" : "vzeroupper");
    auto emit = [&](const char *suffix, std::vector<u8> code, int fault = -1) -> TestCase & {
      TestCase t{label + suffix, "VZERO modes", std::move(code)};
      t.compat_mode = compat;
      t.expect_fault = fault >= 0;
      t.expected_vector = fault;
      t.initial.mxcsr = 0x9fc5;
      t.initial.rflags = 0x8d7;
      for (int i = 0; i < 32; ++i)
        for (int j = 0; j < 8; ++j)
          t.initial.xmm[i].q[j] = 0x1234000000000000ULL | (i << 8) | j;
      return tests.emplace_back(std::move(t));
    };
    u8 p = all ? 0xfc : 0xf8;
    emit("VEX2", {0xc5, p, 0x77});
    emit("W0", {0xc4, 0xe1, u8(p & 0x7f), 0x77});
    emit("W1", {0xc4, 0xe1, p, 0x77});
    emit("reserved vvvv", {0xc5, u8(p ^ 8), 0x77}, 6);
    emit("YMM disabled", {0xc5, p, 0x77}, 6).xcr0_override = 3;
  }
}

// VTESTPS and VTESTPD reduce just the sign bits into ZF and CF.
// The VTESTPS pseudocode on SDM p. 5-772 names bits 160 and 224.
// Check the adjacent signs and the two printed bit positions.
static void add_vtest_signs(std::vector<TestCase> &tests) {
  if (!host_has(feature::AVX)) return;
  for (bool compat : {false, true}) for (bool wide : {false, true}) {
    for (bool dbl : {false, true}) {
      Vex v{.mm=2, .pp=1, .L=wide, .reg=1, .rm=2, .opcode=u8(dbl ? 0x0f : 0x0e)};
      int bytes = wide ? 32 : 16, elem = dbl ? 64 : 32;
      auto name = std::format("{} vtest{}.{} ", compat ? 32 : 64, dbl ? "pd" : "ps", 8 * bytes);
      auto add = [&](std::string suffix, bool mem, int fault = -1,
                     u64 addr = DATA_ADDR + 1) -> TestCase & {
        TestCase t{name + suffix, "VTEST signs", mem ? v.encode_rm_mem() : v.encode_rr()};
        t.initial.rflags = 0x8d7;
        t.initial.mxcsr = 0x1f04;
        t.initial.rdi = addr;
        t.compat_mode = compat;
        t.enable_paging = true;
        t.expect_fault = fault >= 0;
        t.expected_vector = fault;
        t.initial.xmm[1].q[0] = 0x8000000080000000ULL;
        t.initial.xmm[2].q[0] = 0x8000000080000000ULL;
        if (mem && addr == DATA_ADDR + 1) {
          t.init_data.resize(bytes + 1, 0xff);
          t.init_data[0] = 0;
        }
        return tests.emplace_back(std::move(t));
      };
      for (int pos = elem - 1; pos < bytes * 8; pos += elem) {
        for (int bit : {pos, pos + 1}) for (bool common : {false, true}) {
          auto &t = add(std::format("bit {} common={}", bit, common), false);
          for (int reg : {1, 2}) {
            // Keep the upper halves nonzero to detect an unintended write.
            for (int i = 0; i < 8; ++i) t.initial.xmm[reg].q[i] = i < bytes / 8 ? 0 : ~0ULL;
            if (common || reg == 2) t.initial.xmm[reg].q[bit / 64] |= 1ULL << (bit % 64);
          }
        }
      }
      add("unaligned", true);
      add("last", true, -1, GUEST_MEM_SIZE - bytes);
      add("split", true, 14, GUEST_MEM_SIZE - bytes + 1);
      add("YMM disabled", true, 6, GUEST_MEM_SIZE).xcr0_override = 3;
      v.W = true;
      add("reserved W", true, 6, GUEST_MEM_SIZE);
      v.W = false;
      v.vvvv = 1;
      add("reserved vvvv", true, 6, GUEST_MEM_SIZE);
    }
  }
}

void add_avx_vex_only_tests(std::vector<TestCase> &tests) {
  add_vtest_signs(tests);
  add_vzero_modes(tests);
  add_vpmaskmov_tests(tests);
  add_blend_forms(tests);
  std::string cat = "AVX VEX-only";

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
  auto add_vok_flags = [&](const std::string &name, std::vector<u8> code,
                         std::initializer_list<unsigned> vector_inputs = {}) {
    TestCase tc; tc.name = name; tc.category = cat;
    tc.code = std::move(code);
    tc.initial = {.rdi = DATA_ADDR + 1};
    for (unsigned reg : vector_inputs)
      tc.initial.xmm[reg] = {};
    tc.flags_mask = FL_ALL; tc.init_data = adata;
    tests.push_back(std::move(tc));
  };

  // =====================================================================
  // VEX-only instructions (no EVEX form)
  // =====================================================================

  // VADDSUBPS: VEX.F2.0F.WIG D0 /r
  // VADDSUBPD: VEX.66.0F.WIG D0 /r
  if (host_has(feature::AVX)) {
    ArchState s = {};
    float ps1[] = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f};
    float ps2[] = {10.0f, 20.0f, 30.0f, 40.0f, 50.0f, 60.0f, 70.0f, 80.0f};
    memcpy(s.xmm[1].q, ps1, 32);
    memcpy(s.xmm[2].q, ps2, 32);

    Vex v; v.mm = 1; v.pp = 3; v.W = false; v.opcode = 0xD0;
    v.reg = 0; v.vvvv = 1; v.rm = 2;
    v.L = false;
    tests.push_back({"VADDSUBPS xmm", cat, v.encode_rr(), s, FL_ALL, 0x7, false});
    add_vok("VADDSUBPS xmm,[rdi] misaligned", v.encode_rm_mem(), {1});
    v.L = true;
    tests.push_back({"VADDSUBPS ymm", cat, v.encode_rr(), s, FL_ALL, 0x7, false});
    add_vok("VADDSUBPS ymm,[rdi] misaligned", v.encode_rm_mem(), {1});

    v.pp = 1; // 66 for PD
    double pd1[] = {1.0, 2.0, 3.0, 4.0};
    double pd2[] = {10.0, 20.0, 30.0, 40.0};
    memcpy(s.xmm[1].q, pd1, 32);
    memcpy(s.xmm[2].q, pd2, 32);
    v.L = false;
    tests.push_back({"VADDSUBPD xmm", cat, v.encode_rr(), s, FL_ALL, 0x7, false});
    add_vok("VADDSUBPD xmm,[rdi] misaligned", v.encode_rm_mem(), {1});
    v.L = true;
    tests.push_back({"VADDSUBPD ymm", cat, v.encode_rr(), s, FL_ALL, 0x7, false});
    add_vok("VADDSUBPD ymm,[rdi] misaligned", v.encode_rm_mem(), {1});
  }

  // VHADDPS: VEX.F2.0F.WIG 7C /r   VHADDPD: VEX.66.0F.WIG 7C /r
  // VHSUBPS: VEX.F2.0F.WIG 7D /r   VHSUBPD: VEX.66.0F.WIG 7D /r
  if (host_has(feature::AVX)) {
    ArchState s = {};
    float ps1[] = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f};
    float ps2[] = {10.0f, 20.0f, 30.0f, 40.0f, 50.0f, 60.0f, 70.0f, 80.0f};
    memcpy(s.xmm[1].q, ps1, 32);
    memcpy(s.xmm[2].q, ps2, 32);

    Vex v; v.mm = 1; v.pp = 3; v.W = false; v.reg = 0; v.vvvv = 1; v.rm = 2;

    v.opcode = 0x7C; v.L = false;
    tests.push_back({"VHADDPS xmm", cat, v.encode_rr(), s, FL_ALL, 0x7, false});
    add_vok("VHADDPS xmm,[rdi] misaligned", v.encode_rm_mem(), {1});
    v.L = true;
    tests.push_back({"VHADDPS ymm", cat, v.encode_rr(), s, FL_ALL, 0x7, false});
    add_vok("VHADDPS ymm,[rdi] misaligned", v.encode_rm_mem(), {1});
    v.opcode = 0x7D; v.L = false;
    tests.push_back({"VHSUBPS xmm", cat, v.encode_rr(), s, FL_ALL, 0x7, false});
    add_vok("VHSUBPS xmm,[rdi] misaligned", v.encode_rm_mem(), {1});
    v.L = true;
    tests.push_back({"VHSUBPS ymm", cat, v.encode_rr(), s, FL_ALL, 0x7, false});
    add_vok("VHSUBPS ymm,[rdi] misaligned", v.encode_rm_mem(), {1});

    double pd1[] = {1.0, 2.0, 3.0, 4.0};
    double pd2[] = {10.0, 20.0, 30.0, 40.0};
    memcpy(s.xmm[1].q, pd1, 32);
    memcpy(s.xmm[2].q, pd2, 32);
    v.pp = 1;
    v.opcode = 0x7C; v.L = false;
    tests.push_back({"VHADDPD xmm", cat, v.encode_rr(), s, FL_ALL, 0x7, false});
    add_vok("VHADDPD xmm,[rdi] misaligned", v.encode_rm_mem(), {1});
    v.L = true;
    tests.push_back({"VHADDPD ymm", cat, v.encode_rr(), s, FL_ALL, 0x7, false});
    add_vok("VHADDPD ymm,[rdi] misaligned", v.encode_rm_mem(), {1});
    v.opcode = 0x7D; v.L = false;
    tests.push_back({"VHSUBPD xmm", cat, v.encode_rr(), s, FL_ALL, 0x7, false});
    add_vok("VHSUBPD xmm,[rdi] misaligned", v.encode_rm_mem(), {1});
    v.L = true;
    tests.push_back({"VHSUBPD ymm", cat, v.encode_rr(), s, FL_ALL, 0x7, false});
    add_vok("VHSUBPD ymm,[rdi] misaligned", v.encode_rm_mem(), {1});
  }

  // VBLENDPS: VEX.66.0F3A.WIG 0C /r ib
  // VBLENDPD: VEX.66.0F3A.WIG 0D /r ib
  if (host_has(feature::AVX)) {
    ArchState s = {};
    for (int i = 0; i < 8; i++) s.xmm[1].set<u32>(i, 0xAAAAAAAA);
    for (int i = 0; i < 8; i++) s.xmm[2].set<u32>(i, 0x55555555);

    Vex v; v.mm = 3; v.pp = 1; v.W = false; v.reg = 0; v.vvvv = 1; v.rm = 2;
    v.opcode = 0x0C; v.L = false;
    tests.push_back({"VBLENDPS xmm imm=0x5", cat, v.encode_rr_imm(0x5), s, FL_ALL, 0x7, false});
    { auto c = v.encode_rm_mem(); c.push_back(0x5); add_vok("VBLENDPS xmm,[rdi] misaligned", c, {1}); }
    v.L = true;
    tests.push_back({"VBLENDPS ymm imm=0x55", cat, v.encode_rr_imm(0x55), s, FL_ALL, 0x7, false});
    { auto c = v.encode_rm_mem(); c.push_back(0x55); add_vok("VBLENDPS ymm,[rdi] misaligned", c, {1}); }
    v.opcode = 0x0D; v.L = false;
    tests.push_back({"VBLENDPD xmm imm=0x1", cat, v.encode_rr_imm(0x1), s, FL_ALL, 0x7, false});
    { auto c = v.encode_rm_mem(); c.push_back(0x1); add_vok("VBLENDPD xmm,[rdi] misaligned", c, {1}); }
    v.L = true;
    tests.push_back({"VBLENDPD ymm imm=0x5", cat, v.encode_rr_imm(0x5), s, FL_ALL, 0x7, false});
    { auto c = v.encode_rm_mem(); c.push_back(0x5); add_vok("VBLENDPD ymm,[rdi] misaligned", c, {1}); }
  }

  // VROUNDPS: VEX.66.0F3A.WIG 08 /r ib
  // VROUNDPD: VEX.66.0F3A.WIG 09 /r ib
  // VROUNDSS: VEX.66.0F3A.WIG 0A /r ib
  // VROUNDSD: VEX.66.0F3A.WIG 0B /r ib
  if (host_has(feature::AVX)) {
    ArchState s = {};
    float ps[] = {1.3f, 2.7f, -1.5f, 3.9f, -0.1f, 4.5f, -2.2f, 8.8f};
    memcpy(s.xmm[1].q, ps, 32);

    Vex v; v.mm = 3; v.pp = 1; v.W = false; v.reg = 0; v.vvvv = 0; v.rm = 1;
    // imm8=0: round to nearest even
    v.opcode = 0x08; v.L = false;
    tests.push_back({"VROUNDPS xmm RNE", cat, v.encode_rr_imm(0), s, FL_ALL, 0x3, false});
    { auto c = v.encode_rm_mem(); c.push_back(0); add_vok("VROUNDPS xmm,[rdi] misaligned", c); }
    v.L = true;
    tests.push_back({"VROUNDPS ymm RNE", cat, v.encode_rr_imm(0), s, FL_ALL, 0x3, false});
    { auto c = v.encode_rm_mem(); c.push_back(0); add_vok("VROUNDPS ymm,[rdi] misaligned", c); }
    // imm8=3: round toward zero (truncate)
    v.L = false;
    tests.push_back({"VROUNDPS xmm trunc", cat, v.encode_rr_imm(3), s, FL_ALL, 0x3, false});

    double pd[] = {1.3, 2.7, -1.5, 3.9};
    memcpy(s.xmm[1].q, pd, 32);
    v.opcode = 0x09; v.L = false;
    tests.push_back({"VROUNDPD xmm RNE", cat, v.encode_rr_imm(0), s, FL_ALL, 0x3, false});
    { auto c = v.encode_rm_mem(); c.push_back(0); add_vok("VROUNDPD xmm,[rdi] misaligned", c); }
    v.L = true;
    tests.push_back({"VROUNDPD ymm RNE", cat, v.encode_rr_imm(0), s, FL_ALL, 0x3, false});
    { auto c = v.encode_rm_mem(); c.push_back(0); add_vok("VROUNDPD ymm,[rdi] misaligned", c); }
  }

  // VDPPS: VEX.66.0F3A.WIG 40 /r ib
  if (host_has(feature::AVX)) {
    ArchState s = {};
    float ps1[] = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f};
    float ps2[] = {2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f, 9.0f};
    memcpy(s.xmm[1].q, ps1, 32);
    memcpy(s.xmm[2].q, ps2, 32);

    Vex v; v.mm = 3; v.pp = 1; v.W = false; v.opcode = 0x40;
    v.reg = 0; v.vvvv = 1; v.rm = 2;
    // imm8=0xFF: multiply all 4 elements, write result to all 4 positions
    v.L = false;
    tests.push_back({"VDPPS xmm imm=0xFF", cat, v.encode_rr_imm(0xFF), s, FL_ALL, 0x7, false});
    { auto c = v.encode_rm_mem(); c.push_back(0xFF); add_vok("VDPPS xmm,[rdi] misaligned", c, {1}); }
    v.L = true;
    tests.push_back({"VDPPS ymm imm=0xFF", cat, v.encode_rr_imm(0xFF), s, FL_ALL, 0x7, false});
    { auto c = v.encode_rm_mem(); c.push_back(0xFF); add_vok("VDPPS ymm,[rdi] misaligned", c, {1}); }
  }

  // VLDDQU: VEX.F2.0F.WIG F0 /r (load unaligned from memory)
  // Needs memory operand — test with [rdi]
  if (host_has(feature::AVX)) {
    ArchState s = {};
    s.rdi = DATA_ADDR;
    std::vector<u8> data(32);
    for (int i = 0; i < 32; i++) data[i] = 0x10 + i;

    Vex v; v.mm = 1; v.pp = 3; v.W = false; v.opcode = 0xF0;
    v.reg = 0; v.vvvv = 0; v.rm = 0;

    v.L = false;
    {
      TestCase tc = {"VLDDQU xmm", cat, v.encode_rm_mem(), s, FL_ALL, 0x3, false};
      tc.init_data = data;
      tests.push_back(std::move(tc));
    }
    v.L = true;
    {
      TestCase tc = {"VLDDQU ymm", cat, v.encode_rm_mem(), s, FL_ALL, 0x3, false};
      tc.init_data = data;
      tests.push_back(std::move(tc));
    }
  }

  // VPERM2F128: VEX.256.66.0F3A.W0 06 /r ib
  if (host_has(feature::AVX)) {
    ArchState s = {};
    for (int i = 0; i < 4; i++) s.xmm[1].q[i] = 0x1111111111111111ULL * (i + 1);
    for (int i = 0; i < 4; i++) s.xmm[2].q[i] = 0xAAAAAAAAAAAAAAAAULL + i;

    Vex v; v.mm = 3; v.pp = 1; v.W = false; v.opcode = 0x06;
    v.reg = 0; v.vvvv = 1; v.rm = 2; v.L = true;
    // imm8=0x31: low lane from src2[lane 1], high lane from src1[lane 1]
    tests.push_back({"VPERM2F128 ymm imm=0x31", cat, v.encode_rr_imm(0x31), s, FL_ALL, 0x3, false});
    // imm8=0x20: low lane from src1[lane 0], high lane from src2[lane 0]
    tests.push_back({"VPERM2F128 ymm imm=0x20", cat, v.encode_rr_imm(0x20), s, FL_ALL, 0x3, false});
    { auto c = v.encode_rm_mem(); c.push_back(0x31); add_vok("VPERM2F128 ymm,[rdi] misaligned", c, {1}); }
  }

  // VINSERTF128: VEX.256.66.0F3A.W0 18 /r ib
  // VEXTRACTF128: VEX.256.66.0F3A.W0 19 /r ib
  if (host_has(feature::AVX)) {
    ArchState s = {};
    for (int i = 0; i < 4; i++) s.xmm[1].q[i] = 0x1111111111111111ULL * (i + 1);
    s.xmm[2] = xmm_from_u64(0xAAAAAAAAAAAAAAAA, 0xBBBBBBBBBBBBBBBB);

    Vex v; v.mm = 3; v.pp = 1; v.W = false; v.L = true;
    v.reg = 0; v.vvvv = 1; v.rm = 2;
    // VINSERTF128 ymm0, ymm1, xmm2, 1 (insert xmm2 into upper lane)
    v.opcode = 0x18;
    tests.push_back({"VINSERTF128 ymm,ymm,xmm,1", cat, v.encode_rr_imm(1), s, FL_ALL, 0x3, false});
    tests.push_back({"VINSERTF128 ymm,ymm,xmm,0", cat, v.encode_rr_imm(0), s, FL_ALL, 0x3, false});
    { auto c = v.encode_rm_mem(); c.push_back(1); add_vok("VINSERTF128 ymm,[rdi] misaligned", c, {1}); }

    // VEXTRACTF128 xmm0, ymm1, 1 (extract upper lane)
    v.opcode = 0x19; v.reg = 1; v.vvvv = 0; v.rm = 0;
    tests.push_back({"VEXTRACTF128 xmm,ymm,1", cat, v.encode_rr_imm(1),
        with_vector_inputs(s, 0x2), FL_ALL, 0x3, false});
    tests.push_back({"VEXTRACTF128 xmm,ymm,0", cat, v.encode_rr_imm(0),
        with_vector_inputs(s, 0x2), FL_ALL, 0x3, false});
    // VEXTRACTF128 store to memory — no alignment
    { Vex vs; vs.mm = 3; vs.pp = 1; vs.W = false; vs.opcode = 0x19;
      vs.reg = 1; vs.vvvv = 0; vs.L = true;
      auto c = vs.encode_rm_mem(); c.push_back(1);
      add_vok("VEXTRACTF128 [rdi],ymm,1 misaligned", std::move(c), {1}); }
  }

  // VZEROALL: VEX.256.0F.WIG 77
  // VZEROUPPER: VEX.128.0F.WIG 77
  if (host_has(feature::AVX)) {
    ArchState s = {};
    for (int i = 0; i < 16; i++) {
      s.xmm[i] = xmm_from_u64(0xDEADDEADDEADDEAD, 0xCAFECAFECAFECAFE);
      s.xmm[i].q[2] = 0xAAAAAAAAAAAAAAAA;
      s.xmm[i].q[3] = 0xBBBBBBBBBBBBBBBB;
    }

    // VZEROALL: C5 FC 77
    tests.push_back({"VZEROALL", cat,
                     {0xC5, 0xFC, 0x77}, with_vector_inputs(s, 0x0), FL_ALL, 0xFFFF, false});
    // VZEROUPPER: C5 F8 77
    tests.push_back({"VZEROUPPER", cat,
                     {0xC5, 0xF8, 0x77}, s, FL_ALL, 0xFFFF, false});
  }

  // VMOVMSKPS: VEX.NP.0F.WIG 50 /r (extract sign bits → GPR)
  // VMOVMSKPD: VEX.66.0F.WIG 50 /r
  if (host_has(feature::AVX)) {
    ArchState s = {};
    float ps[] = {-1.0f, 2.0f, -3.0f, 4.0f, -5.0f, 6.0f, -7.0f, 8.0f};
    memcpy(s.xmm[1].q, ps, 32);

    Vex v; v.mm = 1; v.pp = 0; v.W = false; v.opcode = 0x50;
    v.reg = 0; v.vvvv = 0; v.rm = 1;
    v.L = false;
    tests.push_back({"VMOVMSKPS xmm", cat, v.encode_rr(), s, FL_ALL, 0, false});
    v.L = true;
    tests.push_back({"VMOVMSKPS ymm", cat, v.encode_rr(), s, FL_ALL, 0, false});

    double pd[] = {-1.0, 2.0, -3.0, 4.0};
    memcpy(s.xmm[1].q, pd, 32);
    v.pp = 1;
    v.L = false;
    tests.push_back({"VMOVMSKPD xmm", cat, v.encode_rr(), s, FL_ALL, 0, false});
    v.L = true;
    tests.push_back({"VMOVMSKPD ymm", cat, v.encode_rr(), s, FL_ALL, 0, false});
  }

  // VPMOVMSKB: VEX.66.0F.WIG D7 /r (byte sign bits → GPR)
  if (host_has(feature::AVX)) {
    ArchState s = {};
    for (int i = 0; i < 32; i++) ((u8 *)s.xmm[1].q)[i] = (i % 3 == 0) ? 0x80 : 0x01;

    Vex v; v.mm = 1; v.pp = 1; v.W = false; v.opcode = 0xD7;
    v.reg = 0; v.vvvv = 0; v.rm = 1;
    v.L = false;
    tests.push_back({"VPMOVMSKB xmm", cat, v.encode_rr(), s, FL_ALL, 0, false});
    v.L = true;
    if (host_has(feature::AVX2))
      tests.push_back({"VPMOVMSKB ymm", cat, v.encode_rr(), s, FL_ALL, 0, false});
  }

  // VTESTPS: VEX.66.0F38.W0 0E /r    VTESTPD: VEX.66.0F38.W0 0F /r
  if (host_has(feature::AVX)) {
    ArchState s = {};
    for (int i = 0; i < 8; i++) s.xmm[0].set<u32>(i, 0x80000000);  // all negative
    for (int i = 0; i < 8; i++) s.xmm[2].set<u32>(i, 0x80000000);

    Vex v; v.mm = 2; v.pp = 1; v.W = false; v.reg = 0; v.vvvv = 0; v.rm = 2;
    v.opcode = 0x0E; v.L = false;
    tests.push_back({"VTESTPS xmm", cat, v.encode_rr(), s, FL_ALL, 0, false});
    add_vok_flags("VTESTPS xmm,[rdi] misaligned", v.encode_rm_mem(), {0});
    v.L = true;
    tests.push_back({"VTESTPS ymm", cat, v.encode_rr(), s, FL_ALL, 0, false});
    add_vok_flags("VTESTPS ymm,[rdi] misaligned", v.encode_rm_mem(), {0});
    v.opcode = 0x0F; v.L = false;
    tests.push_back({"VTESTPD xmm", cat, v.encode_rr(), s, FL_ALL, 0, false});
    add_vok_flags("VTESTPD xmm,[rdi] misaligned", v.encode_rm_mem(), {0});
    v.L = true;
    tests.push_back({"VTESTPD ymm", cat, v.encode_rr(), s, FL_ALL, 0, false});
    add_vok_flags("VTESTPD ymm,[rdi] misaligned", v.encode_rm_mem(), {0});
  }

  // VDPPD: VEX.66.0F3A.WIG 41 /r ib (double dot product)
  if (host_has(feature::AVX)) {
    ArchState s = {};
    double pd1[] = {2.0, 3.0};
    double pd2[] = {4.0, 5.0};
    memcpy(s.xmm[1].q, pd1, 16);
    memcpy(s.xmm[2].q, pd2, 16);

    Vex v; v.mm = 3; v.pp = 1; v.W = false; v.opcode = 0x41;
    v.reg = 0; v.vvvv = 1; v.rm = 2; v.L = false;
    tests.push_back({"VDPPD xmm imm=0x31", cat, v.encode_rr_imm(0x31), s, FL_ALL, 0x3, false});
    { auto c = v.encode_rm_mem(); c.push_back(0x31); add_vok("VDPPD xmm,[rdi] misaligned", c, {1}); }
  }

  // VPBLENDD: VEX.66.0F3A.W0 02 /r ib
  if (host_has(feature::AVX2)) {
    ArchState s = {};
    for (int i = 0; i < 8; i++) s.xmm[1].set<u32>(i, 0xAAAAAAAA);
    for (int i = 0; i < 8; i++) s.xmm[2].set<u32>(i, 0x55555555);

    Vex v; v.mm = 3; v.pp = 1; v.W = false; v.opcode = 0x02;
    v.reg = 0; v.vvvv = 1; v.rm = 2;
    v.L = false;
    tests.push_back({"VPBLENDD xmm imm=0x5", cat, v.encode_rr_imm(0x5), s, FL_ALL, 0x3, false});
    { auto c = v.encode_rm_mem(); c.push_back(0x5); add_vok("VPBLENDD xmm,[rdi] misaligned", c, {1}); }
    v.L = true;
    tests.push_back({"VPBLENDD ymm imm=0x55", cat, v.encode_rr_imm(0x55), s, FL_ALL, 0x3, false});
    { auto c = v.encode_rm_mem(); c.push_back(0x55); add_vok("VPBLENDD ymm,[rdi] misaligned", c, {1}); }
  }

  // VPBLENDW: VEX.66.0F3A.WIG 0E /r ib
  if (host_has(feature::AVX)) {
    ArchState s = {};
    for (int i = 0; i < 16; i++) s.xmm[1].set<u16>(i, 0xAAAA);
    for (int i = 0; i < 16; i++) s.xmm[2].set<u16>(i, 0x5555);

    Vex v; v.mm = 3; v.pp = 1; v.W = false; v.opcode = 0x0E;
    v.reg = 0; v.vvvv = 1; v.rm = 2;
    v.L = false;
    tests.push_back({"VPBLENDW xmm imm=0x55", cat, v.encode_rr_imm(0x55), s, FL_ALL, 0x3, false});
    { auto c = v.encode_rm_mem(); c.push_back(0x55); add_vok("VPBLENDW xmm,[rdi] misaligned", c, {1}); }
    v.L = true;
    if (host_has(feature::AVX2)) {
      tests.push_back({"VPBLENDW ymm imm=0x55", cat, v.encode_rr_imm(0x55), s, FL_ALL, 0x3, false});
      auto c = v.encode_rm_mem(); c.push_back(0x55); add_vok("VPBLENDW ymm,[rdi] misaligned", c, {1});
    }
  }

  // VMOVHLPS: VEX.NP.0F.WIG 12 /r (move high to low)
  // VMOVLHPS: VEX.NP.0F.WIG 16 /r (move low to high)
  if (host_has(feature::AVX)) {
    ArchState s = {};
    s.xmm[1] = xmm_from_u64(0xAAAAAAAAAAAAAAAA, 0xBBBBBBBBBBBBBBBB);
    s.xmm[2] = xmm_from_u64(0xCCCCCCCCCCCCCCCC, 0xDDDDDDDDDDDDDDDD);

    Vex v; v.mm = 1; v.pp = 0; v.W = false; v.reg = 0; v.vvvv = 1; v.rm = 2; v.L = false;
    v.opcode = 0x12;
    tests.push_back({"VMOVHLPS xmm", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
    v.opcode = 0x16;
    tests.push_back({"VMOVLHPS xmm", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
  }

  // VPERM2I128: VEX.256.66.0F3A.W0 46 /r ib
  if (host_has(feature::AVX2)) {
    ArchState s = {};
    for (int i = 0; i < 4; i++) s.xmm[1].q[i] = 0x1111111111111111ULL * (i + 1);
    for (int i = 0; i < 4; i++) s.xmm[2].q[i] = 0xAAAAAAAAAAAAAAAAULL + i;

    Vex v; v.mm = 3; v.pp = 1; v.W = false; v.opcode = 0x46;
    v.reg = 0; v.vvvv = 1; v.rm = 2; v.L = true;
    tests.push_back({"VPERM2I128 ymm imm=0x31", cat, v.encode_rr_imm(0x31), s, FL_ALL, 0x3, false});
    tests.push_back({"VPERM2I128 ymm imm=0x20", cat, v.encode_rr_imm(0x20), s, FL_ALL, 0x3, false});
    { auto c = v.encode_rm_mem(); c.push_back(0x31); add_vok("VPERM2I128 ymm,[rdi] misaligned", c, {1}); }
  }

  // VINSERTPS: VEX.66.0F3A.WIG 21 /r ib
  if (host_has(feature::AVX)) {
    ArchState s = {};
    s.xmm[1] = xmm_from_u64(0xAAAAAAAABBBBBBBB, 0xCCCCCCCCDDDDDDDD);
    s.xmm[2] = xmm_from_u64(0x1111111122222222, 0x3333333344444444);

    Vex v; v.mm = 3; v.pp = 1; v.W = false; v.opcode = 0x21;
    v.reg = 0; v.vvvv = 1; v.rm = 2; v.L = false;
    // imm8=0x10: take src2[0], insert at dst[1], no zero
    tests.push_back({"VINSERTPS xmm imm=0x10", cat, v.encode_rr_imm(0x10), s, FL_ALL, 0x3, false});
  }

  // VEXTRACTPS: VEX.66.0F3A.WIG 17 /r ib (extract f32 to GPR)
  if (host_has(feature::AVX)) {
    ArchState s = {};
    s.xmm[1] = xmm_from_u32(0x11111111, 0x22222222, 0x33333333, 0x44444444);

    Vex v; v.mm = 3; v.pp = 1; v.W = false; v.opcode = 0x17;
    v.reg = 1; v.vvvv = 0; v.rm = 0; v.L = false;
    tests.push_back({"VEXTRACTPS eax,xmm1,2", cat, v.encode_rr_imm(2), s, FL_ALL, 0, false});
  }

  // VEXTRACTI128: VEX.256.66.0F3A.W0 39 /r ib
  // VINSERTI128: VEX.256.66.0F3A.W0 38 /r ib
  if (host_has(feature::AVX2)) {
    ArchState s = {};
    for (int i = 0; i < 4; i++) s.xmm[1].q[i] = 0x1111111111111111ULL * (i + 1);
    s.xmm[2] = xmm_from_u64(0xAAAAAAAAAAAAAAAA, 0xBBBBBBBBBBBBBBBB);

    Vex v; v.mm = 3; v.pp = 1; v.W = false; v.L = true;
    v.reg = 0; v.vvvv = 1; v.rm = 2;
    v.opcode = 0x38;
    tests.push_back({"VINSERTI128 ymm,ymm,xmm,1", cat, v.encode_rr_imm(1), s, FL_ALL, 0x3, false});
    { auto c = v.encode_rm_mem(); c.push_back(1); add_vok("VINSERTI128 ymm,[rdi] misaligned", c, {1}); }
    v.opcode = 0x39; v.reg = 1; v.vvvv = 0; v.rm = 0;
    tests.push_back({"VEXTRACTI128 xmm,ymm,1", cat, v.encode_rr_imm(1),
        with_vector_inputs(s, 0x2), FL_ALL, 0x3, false});
    // VEXTRACTI128 store to memory — no alignment
    { Vex vs; vs.mm = 3; vs.pp = 1; vs.W = false; vs.opcode = 0x39;
      vs.reg = 1; vs.vvvv = 0; vs.L = true;
      auto c = vs.encode_rm_mem(); c.push_back(1);
      add_vok("VEXTRACTI128 [rdi],ymm,1 misaligned", std::move(c), {1}); }
  }

  // VMPSADBW: VEX.66.0F3A.WIG 42 /r ib
  if (host_has(feature::AVX)) {
    ArchState s = {};
    for (int i = 0; i < 32; i++) ((u8 *)s.xmm[1].q)[i] = i;
    for (int i = 0; i < 32; i++) ((u8 *)s.xmm[2].q)[i] = 32 + i;

    Vex v; v.mm = 3; v.pp = 1; v.W = false; v.opcode = 0x42;
    v.reg = 0; v.vvvv = 1; v.rm = 2;
    v.L = false;
    tests.push_back({"VMPSADBW xmm imm=0", cat, v.encode_rr_imm(0), s, FL_ALL, 0x3, false});
    { auto c = v.encode_rm_mem(); c.push_back(0); add_vok("VMPSADBW xmm,[rdi] misaligned", c, {1}); }
    v.L = true;
    if (host_has(feature::AVX2)) {
      tests.push_back({"VMPSADBW ymm imm=0", cat, v.encode_rr_imm(0), s, FL_ALL, 0x3, false});
      auto c = v.encode_rm_mem(); c.push_back(0); add_vok("VMPSADBW ymm,[rdi] misaligned", c, {1});
    }
  }

  // VPTEST: VEX.66.0F38.WIG 17 /r (already tested, but let's confirm VEX encoding)
  // VEX AES-NI (VEX encoding, not EVEX)
  // VAESENC: VEX.66.0F38.WIG DC /r
  // VAESENCLAST: VEX.66.0F38.WIG DD /r
  // VAESDEC: VEX.66.0F38.WIG DE /r
  // VAESDECLAST: VEX.66.0F38.WIG DF /r
  if (host_has(feature::AVX) && host_has(feature::AESNI)) {
    ArchState s = {};
    s.xmm[1] = xmm_from_u64(0x0123456789ABCDEF, 0xFEDCBA9876543210);
    s.xmm[2] = xmm_from_u64(0x0F0E0D0C0B0A0908, 0x0706050403020100);

    Vex v; v.mm = 2; v.pp = 1; v.W = false; v.reg = 0; v.vvvv = 1; v.rm = 2; v.L = false;

    v.opcode = 0xDC;
    tests.push_back({"VAESENC xmm (VEX)", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
    add_vok("VAESENC xmm,[rdi] misaligned", v.encode_rm_mem(), {1});
    v.opcode = 0xDD;
    tests.push_back({"VAESENCLAST xmm (VEX)", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
    add_vok("VAESENCLAST xmm,[rdi] misaligned", v.encode_rm_mem(), {1});
    v.opcode = 0xDE;
    tests.push_back({"VAESDEC xmm (VEX)", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
    add_vok("VAESDEC xmm,[rdi] misaligned", v.encode_rm_mem(), {1});
    v.opcode = 0xDF;
    tests.push_back({"VAESDECLAST xmm (VEX)", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
    add_vok("VAESDECLAST xmm,[rdi] misaligned", v.encode_rm_mem(), {1});

    // VEX.256 needs the VAES extension (CPUID.7.0:ECX[9]); each 128-bit
    // lane is one round on its own state and round key.
    if (host_has(feature::VAES)) {
      s.xmm[1].q[2] = 0x8000000000000001; s.xmm[1].q[3] = 0x00FF00FF00FF00FF;
      s.xmm[2].q[2] = 0x1F1E1D1C1B1A1918; s.xmm[2].q[3] = 0x1716151413121110;
      v.L = true;
      v.opcode = 0xDC;
      tests.push_back({"VAESENC ymm (VEX)", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
      add_vok("VAESENC ymm,[rdi] misaligned", v.encode_rm_mem(), {1});
      v.opcode = 0xDD;
      tests.push_back({"VAESENCLAST ymm (VEX)", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
      v.opcode = 0xDE;
      tests.push_back({"VAESDEC ymm (VEX)", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
      v.opcode = 0xDF;
      tests.push_back({"VAESDECLAST ymm (VEX)", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
      add_vok("VAESDECLAST ymm,[rdi] misaligned", v.encode_rm_mem(), {1});
    }
  }

  // VAESIMC: VEX.66.0F38.WIG DB /r
  if (host_has(feature::AVX) && host_has(feature::AESNI)) {
    ArchState s = {};
    s.xmm[1] = xmm_from_u64(0x0123456789ABCDEF, 0xFEDCBA9876543210);

    Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = 0xDB;
    v.reg = 0; v.vvvv = 0; v.rm = 1; v.L = false;
    tests.push_back({"VAESIMC xmm (VEX)", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
    add_vok("VAESIMC xmm,[rdi] misaligned", v.encode_rm_mem());
  }

  // VAESKEYGENASSIST: VEX.66.0F3A.WIG DF /r ib
  if (host_has(feature::AVX) && host_has(feature::AESNI)) {
    ArchState s = {};
    s.xmm[1] = xmm_from_u64(0x0123456789ABCDEF, 0xFEDCBA9876543210);

    Vex v; v.mm = 3; v.pp = 1; v.W = false; v.opcode = 0xDF;
    v.reg = 0; v.vvvv = 0; v.rm = 1; v.L = false;
    tests.push_back({"VAESKEYGENASSIST xmm imm=1", cat, v.encode_rr_imm(1), s, FL_ALL, 0x3, false});
    { auto c = v.encode_rm_mem(); c.push_back(1); add_vok("VAESKEYGENASSIST xmm,[rdi] misaligned", c); }
  }

  // VEX SSSE3: VPHADDD/W/SW, VPHSUBD/W/SW, VPSIGNB/D/W
  if (host_has(feature::AVX)) {
    ArchState s = {};
    for (int i = 0; i < 8; i++) s.xmm[1].set<int32_t>(i, i * 100 - 300);
    for (int i = 0; i < 8; i++) s.xmm[2].set<int32_t>(i, i * 50 + 100);

    Vex v; v.mm = 2; v.pp = 1; v.W = false; v.reg = 0; v.vvvv = 1; v.rm = 2;

    // VPHADDD: VEX.66.0F38.WIG 02 /r
    v.opcode = 0x02; v.L = false;
    tests.push_back({"VPHADDD xmm", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
    add_vok("VPHADDD xmm,[rdi] misaligned", v.encode_rm_mem(), {1});
    v.L = true;
    if (host_has(feature::AVX2)) {
      tests.push_back({"VPHADDD ymm", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
      add_vok("VPHADDD ymm,[rdi] misaligned", v.encode_rm_mem(), {1});
    }

    // VPHSUBD: VEX.66.0F38.WIG 06 /r
    v.opcode = 0x06; v.L = false;
    tests.push_back({"VPHSUBD xmm", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
    add_vok("VPHSUBD xmm,[rdi] misaligned", v.encode_rm_mem(), {1});
    v.L = true;
    if (host_has(feature::AVX2)) {
      tests.push_back({"VPHSUBD ymm", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
      add_vok("VPHSUBD ymm,[rdi] misaligned", v.encode_rm_mem(), {1});
    }
  }
  if (host_has(feature::AVX)) {
    ArchState s = {};
    for (int i = 0; i < 16; i++) s.xmm[1].set<int16_t>(i, i * 100 - 700);
    for (int i = 0; i < 16; i++) s.xmm[2].set<int16_t>(i, i * 50 + 100);

    Vex v; v.mm = 2; v.pp = 1; v.W = false; v.reg = 0; v.vvvv = 1; v.rm = 2;

    // VPHADDW: VEX.66.0F38.WIG 01 /r
    v.opcode = 0x01; v.L = false;
    tests.push_back({"VPHADDW xmm", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
    add_vok("VPHADDW xmm,[rdi] misaligned", v.encode_rm_mem(), {1});
    v.L = true;
    if (host_has(feature::AVX2)) {
      tests.push_back({"VPHADDW ymm", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
      add_vok("VPHADDW ymm,[rdi] misaligned", v.encode_rm_mem(), {1});
    }

    // VPHADDSW: VEX.66.0F38.WIG 03 /r
    v.opcode = 0x03; v.L = false;
    tests.push_back({"VPHADDSW xmm", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
    add_vok("VPHADDSW xmm,[rdi] misaligned", v.encode_rm_mem(), {1});

    // VPHSUBW: VEX.66.0F38.WIG 05 /r
    v.opcode = 0x05; v.L = false;
    tests.push_back({"VPHSUBW xmm", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
    add_vok("VPHSUBW xmm,[rdi] misaligned", v.encode_rm_mem(), {1});
    v.L = true;
    if (host_has(feature::AVX2)) {
      tests.push_back({"VPHSUBW ymm", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
      add_vok("VPHSUBW ymm,[rdi] misaligned", v.encode_rm_mem(), {1});
    }

    // VPHSUBSW: VEX.66.0F38.WIG 07 /r
    v.opcode = 0x07; v.L = false;
    tests.push_back({"VPHSUBSW xmm", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
    add_vok("VPHSUBSW xmm,[rdi] misaligned", v.encode_rm_mem(), {1});
  }
  if (host_has(feature::AVX)) {
    // VPSIGNB/D/W
    ArchState s = {};
    for (int i = 0; i < 32; i++) ((int8_t *)s.xmm[1].q)[i] = i - 16;
    for (int i = 0; i < 32; i++) ((int8_t *)s.xmm[2].q)[i] = (i % 3) - 1;  // -1, 0, 1 pattern

    Vex v; v.mm = 2; v.pp = 1; v.W = false; v.reg = 0; v.vvvv = 1; v.rm = 2;
    // VPSIGNB: VEX.66.0F38.WIG 08 /r
    v.opcode = 0x08; v.L = false;
    tests.push_back({"VPSIGNB xmm", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
    add_vok("VPSIGNB xmm,[rdi] misaligned", v.encode_rm_mem(), {1});
    v.L = true;
    if (host_has(feature::AVX2)) {
      tests.push_back({"VPSIGNB ymm", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
      add_vok("VPSIGNB ymm,[rdi] misaligned", v.encode_rm_mem(), {1});
    }
    // VPSIGNW: VEX.66.0F38.WIG 09 /r
    v.opcode = 0x09; v.L = false;
    tests.push_back({"VPSIGNW xmm", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
    add_vok("VPSIGNW xmm,[rdi] misaligned", v.encode_rm_mem(), {1});
    // VPSIGND: VEX.66.0F38.WIG 0A /r
    v.opcode = 0x0A; v.L = false;
    tests.push_back({"VPSIGND xmm", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
    add_vok("VPSIGND xmm,[rdi] misaligned", v.encode_rm_mem(), {1});
  }

  // VPTEST: VEX.66.0F38.WIG 17 /r
  if (host_has(feature::AVX)) {
    ArchState s = {};
    s.xmm[1] = xmm_from_u64(0xFFFFFFFF00000000, 0x00000000FFFFFFFF);
    s.xmm[2] = xmm_from_u64(0xFFFFFFFF00000000, 0x00000000FFFFFFFF);

    Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = 0x17;
    v.reg = 0; v.vvvv = 0; v.rm = 2; // src1=xmm1 in reg field? No, VPTEST uses reg as src1, rm as src2
    // Actually VPTEST modrm: reg=src1, rm=src2. But vvvv must be 1111.
    v.reg = 1; v.rm = 2;
    v.L = false;
    tests.push_back({"VPTEST xmm", cat, v.encode_rr(), s, FL_ALL, 0, false});
    add_vok_flags("VPTEST xmm,[rdi] misaligned", v.encode_rm_mem(), {1});
    v.L = true;
    tests.push_back({"VPTEST ymm", cat, v.encode_rr(), s, FL_ALL, 0, false});
    add_vok_flags("VPTEST ymm,[rdi] misaligned", v.encode_rm_mem(), {1});
  }

  // VPHMINPOSUW: VEX.66.0F38.WIG 41 /r
  if (host_has(feature::AVX)) {
    ArchState s = {};
    u16 vals[] = {5, 3, 7, 1, 9, 2, 4, 6};
    memcpy(s.xmm[1].q, vals, 16);

    Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = 0x41;
    v.reg = 0; v.vvvv = 0; v.rm = 1; v.L = false;
    tests.push_back({"VPHMINPOSUW xmm", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
    add_vok("VPHMINPOSUW xmm,[rdi] misaligned", v.encode_rm_mem());
  }

  // VEX VRCPPS: VEX.NP.0F.WIG 53 /r
  // VEX VRSQRTPS: VEX.NP.0F.WIG 52 /r
  // VEX VRCPSS: VEX.F3.0F.WIG 53 /r
  // VEX VRSQRTSS: VEX.F3.0F.WIG 52 /r
  if (host_has(feature::AVX)) {
    ArchState s = {};
    float vals[] = {1.0f, 4.0f, 9.0f, 16.0f, 25.0f, 36.0f, 49.0f, 64.0f};
    memcpy(s.xmm[1].q, vals, 32);

    Vex v; v.mm = 1; v.pp = 0; v.W = false; v.reg = 0; v.vvvv = 0; v.rm = 1;

    // These are approximate — use approx comparison
    v.opcode = 0x53; v.L = false;
    {
      TestCase tc = {"VRCPPS xmm", cat, v.encode_rr(), s, FL_ALL, 0x3, false};
      tc.approx_rel_tol = SSE_RCP_TOL;
      tc.approx_elem_bits = 32;
      tc.approx_result_bits = 128;
      tests.push_back(std::move(tc));
    }
    v.opcode = 0x52; v.L = false;
    {
      TestCase tc = {"VRSQRTPS xmm", cat, v.encode_rr(), s, FL_ALL, 0x3, false};
      tc.approx_rel_tol = SSE_RCP_TOL;
      tc.approx_elem_bits = 32;
      tc.approx_result_bits = 128;
      tests.push_back(std::move(tc));
    }

    // Scalar versions
    v.pp = 2; v.vvvv = 1;  // F3, merge upper from vvvv
    v.opcode = 0x53;
    {
      TestCase tc = {"VRCPSS xmm", cat, v.encode_rr(), s, FL_ALL, 0x3, false};
      tc.approx_rel_tol = SSE_RCP_TOL;
      tc.approx_elem_bits = 32;
      tc.approx_result_bits = 32;
      tests.push_back(std::move(tc));
    }
    v.opcode = 0x52;
    {
      TestCase tc = {"VRSQRTSS xmm", cat, v.encode_rr(), s, FL_ALL, 0x3, false};
      tc.approx_rel_tol = SSE_RCP_TOL;
      tc.approx_elem_bits = 32;
      tc.approx_result_bits = 32;
      tests.push_back(std::move(tc));
    }
  }

  // VPSHUFB VEX: VEX.66.0F38.WIG 00 /r
  if (host_has(feature::AVX)) {
    ArchState s = {};
    for (int i = 0; i < 32; i++) ((u8 *)s.xmm[1].q)[i] = i + 1;
    for (int i = 0; i < 32; i++) ((u8 *)s.xmm[2].q)[i] = 15 - (i % 16);

    Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = 0x00;
    v.reg = 0; v.vvvv = 1; v.rm = 2;
    v.L = false;
    tests.push_back({"VPSHUFB xmm (VEX)", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
    add_vok("VPSHUFB xmm,[rdi] misaligned", v.encode_rm_mem(), {1});
    v.L = true;
    if (host_has(feature::AVX2)) {
      tests.push_back({"VPSHUFB ymm (VEX)", cat, v.encode_rr(), s, FL_ALL, 0x3, false});
      add_vok("VPSHUFB ymm,[rdi] misaligned", v.encode_rm_mem(), {1});
    }
  }

  // VPSHUFHW VEX: VEX.F3.0F.WIG 70 /r ib
  // VPSHUFLW VEX: VEX.F2.0F.WIG 70 /r ib
  if (host_has(feature::AVX)) {
    ArchState s = {};
    for (int i = 0; i < 32; i++) s.xmm[1].set<u16>(i, 0x100 * (i + 1));

    Vex v; v.mm = 1; v.W = false; v.opcode = 0x70;
    v.reg = 0; v.vvvv = 0; v.rm = 1;
    const bool avx2 = host_has(feature::AVX2);  // the ymm forms

    // VPSHUFHW (F3)
    v.pp = 2;
    v.L = false;
    tests.push_back({"VPSHUFHW xmm (VEX)", cat, v.encode_rr_imm(0x1B), s, FL_ALL, 0x3, false});
    v.L = true;
    if (avx2)
      tests.push_back({"VPSHUFHW ymm (VEX)", cat, v.encode_rr_imm(0x1B), s, FL_ALL, 0x3, false});

    // VPSHUFLW (F2)
    v.pp = 3;
    v.L = false;
    tests.push_back({"VPSHUFLW xmm (VEX)", cat, v.encode_rr_imm(0x1B), s, FL_ALL, 0x3, false});
    v.L = true;
    if (avx2)
      tests.push_back({"VPSHUFLW ymm (VEX)", cat, v.encode_rr_imm(0x1B), s, FL_ALL, 0x3, false});

    // Memory forms
    s.rdi = DATA_ADDR;
    std::vector<u8> data(32);
    for (int i = 0; i < 32; i++) data[i] = ((u8 *)s.xmm[1].q)[i];
    v.pp = 2; v.reg = 0;
    v.L = false;
    { TestCase tc = {"VPSHUFHW xmm [rdi] (VEX)", cat, v.encode_rm_mem_imm(0x1B), with_vector_inputs(s, 0), FL_ALL, 0x3, false};
      tc.init_data = data; tests.push_back(std::move(tc)); }
    v.L = true;
    if (avx2) {
      TestCase tc = {"VPSHUFHW ymm [rdi] (VEX)", cat, v.encode_rm_mem_imm(0x1B), with_vector_inputs(s, 0), FL_ALL, 0x3, false};
      tc.init_data = data; tests.push_back(std::move(tc)); }
    v.pp = 3;
    v.L = false;
    { TestCase tc = {"VPSHUFLW xmm [rdi] (VEX)", cat, v.encode_rm_mem_imm(0x1B), with_vector_inputs(s, 0), FL_ALL, 0x3, false};
      tc.init_data = data; tests.push_back(std::move(tc)); }
    v.L = true;
    if (avx2) {
      TestCase tc = {"VPSHUFLW ymm [rdi] (VEX)", cat, v.encode_rm_mem_imm(0x1B), with_vector_inputs(s, 0), FL_ALL, 0x3, false};
      tc.init_data = data; tests.push_back(std::move(tc)); }
  }

  // AVX-VNNI: VEX.66.0F38.W0 50-53 /r (VPDPBUSD/VPDPBUSDS/VPDPWSSD/VPDPWSSDS)
  // Only run where the guest has it (CPUID.(7,1):EAX[4]).  Odd accumulator
  // dwords start near saturation so the "s" forms differ from the wrapping
  // ones; byte and word lanes mix signs.
  if (host_has(feature::AVX)) {
    if (host_has(feature::AVX_VNNI)) {
      ArchState s = {};
      for (int i = 0; i < 8; i++) {
        s.xmm[0].set<u32>(i, (i & 1) ? 0x7FFFFF00u : 1000u * i);
        s.xmm[1].set<u32>(i, 0xFF7F0102u + 0x01010101u * i);
        s.xmm[2].set<u32>(i, 0x7F80FE01u - 0x01010101u * i);
      }
      struct { const char *name; u8 opcode; } vnni[] = {
        {"VPDPBUSD", 0x50}, {"VPDPBUSDS", 0x51}, {"VPDPWSSD", 0x52}, {"VPDPWSSDS", 0x53},
      };
      for (const auto &t : vnni) {
        Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = t.opcode;
        v.reg = 0; v.vvvv = 1; v.rm = 2;
        v.L = false;
        tests.push_back({std::string(t.name) + " xmm (VEX)", cat, v.encode_rr(), s, FL_ALL, 0x7, false});
        v.L = true;
        tests.push_back({std::string(t.name) + " ymm (VEX)", cat, v.encode_rr(), s, FL_ALL, 0x7, false});
        add_vok(std::string(t.name) + " ymm,[rdi] misaligned", v.encode_rm_mem(), {0, 1});
      }
    }
  }

  // VPCLMULQDQ VEX: VEX.66.0F3A.WIG 44 /r ib
  if (host_has(feature::AVX) && host_has(feature::PCLMULQDQ)) {
    ArchState s = {};
    s.xmm[1] = xmm_from_u64(0x0123456789ABCDEF, 0xFEDCBA9876543210);
    s.xmm[2] = xmm_from_u64(0x5A5A5A5A5A5A5A5A, 0xA5A5A5A5A5A5A5A5);

    Vex v; v.mm = 3; v.pp = 1; v.W = false; v.opcode = 0x44;
    v.reg = 0; v.vvvv = 1; v.rm = 2; v.L = false;
    tests.push_back({"VPCLMULQDQ xmm imm=0x00", cat, v.encode_rr_imm(0x00), s, FL_ALL, 0x3, false});
    tests.push_back({"VPCLMULQDQ xmm imm=0x11", cat, v.encode_rr_imm(0x11), s, FL_ALL, 0x3, false});
    { auto c = v.encode_rm_mem(); c.push_back(0x00); add_vok("VPCLMULQDQ xmm,[rdi] misaligned", c, {1}); }

    // VEX.256 needs the VPCLMULQDQ extension (CPUID.7.0:ECX[10]); both
    // 128-bit lanes use the same quadword selectors.
    if (host_has(feature::VPCLMULQDQ)) {
      s.xmm[1].q[2] = 0x8000000000000001; s.xmm[1].q[3] = 0x0000000000000003;
      s.xmm[2].q[2] = 0x0123456789ABCDEF; s.xmm[2].q[3] = 0xFFFFFFFFFFFFFFFF;
      v.L = true;
      tests.push_back({"VPCLMULQDQ ymm imm=0x00", cat, v.encode_rr_imm(0x00), s, FL_ALL, 0x3, false});
      tests.push_back({"VPCLMULQDQ ymm imm=0x01", cat, v.encode_rr_imm(0x01), s, FL_ALL, 0x3, false});
      tests.push_back({"VPCLMULQDQ ymm imm=0x10", cat, v.encode_rr_imm(0x10), s, FL_ALL, 0x3, false});
      tests.push_back({"VPCLMULQDQ ymm imm=0x11", cat, v.encode_rr_imm(0x11), s, FL_ALL, 0x3, false});
      { auto c = v.encode_rm_mem(); c.push_back(0x00); add_vok("VPCLMULQDQ ymm,[rdi] misaligned", c, {1}); }
    }
  }

  // VMASKMOVPS load: VEX.66.0F38 2C /r
  if (host_has(feature::AVX)) {
    ArchState s = {};
    s.rdi = DATA_ADDR;
    // mask in xmm1: high bit of each dword selects
    for (int i = 0; i < 4; i++) s.xmm[1].set<u32>(i, (i % 2) ? 0x80000000 : 0);
    std::vector<u8> data(16); for (int i = 0; i < 16; i++) data[i] = 0x10 + i;
    Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = 0x2C;
    v.reg = 0; v.vvvv = 1; v.L = false;
    tests.push_back({"VMASKMOVPS xmm (ld)", cat, v.encode_rm_mem(), s, FL_ALL, 0x1, false, data, 0});
    add_vok("VMASKMOVPS xmm,[rdi] (ld) misaligned", v.encode_rm_mem(), {1});
  }

  // VMASKMOVPD load: VEX.66.0F38 2D /r
  if (host_has(feature::AVX)) {
    ArchState s = {};
    s.rdi = DATA_ADDR;
    s.xmm[1].q[0] = 0x8000000000000000ULL; s.xmm[1].q[1] = 0;
    std::vector<u8> data(16); for (int i = 0; i < 16; i++) data[i] = 0x20 + i;
    Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = 0x2D;
    v.reg = 0; v.vvvv = 1; v.L = false;
    tests.push_back({"VMASKMOVPD xmm (ld)", cat, v.encode_rm_mem(), s, FL_ALL, 0x1, false, data, 0});
    add_vok("VMASKMOVPD xmm,[rdi] (ld) misaligned", v.encode_rm_mem(), {1});
  }

  // VMASKMOVPS store: VEX.66.0F38 2E /r
  if (host_has(feature::AVX)) {
    ArchState s = {};
    s.rdi = DATA_ADDR;
    s.xmm[0] = xmm_from_u64(0x1111111122222222, 0x3333333344444444);
    for (int i = 0; i < 4; i++) s.xmm[1].set<u32>(i, (i % 2) ? 0x80000000 : 0);
    Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = 0x2E;
    v.reg = 0; v.vvvv = 1; v.L = false;
    tests.push_back({"VMASKMOVPS xmm (st)", cat, v.encode_rm_mem(), s, FL_ALL, 0, false, std::vector<u8>(16, 0xCC), 16});
    add_vok("VMASKMOVPS [rdi],xmm (st) misaligned", v.encode_rm_mem(), {0, 1});
  }

  // VMASKMOVPD store: VEX.66.0F38 2F /r
  if (host_has(feature::AVX)) {
    ArchState s = {};
    s.rdi = DATA_ADDR;
    s.xmm[0] = xmm_from_u64(0xAAAAAAAAAAAAAAAA, 0xBBBBBBBBBBBBBBBB);
    s.xmm[1].q[0] = 0x8000000000000000ULL; s.xmm[1].q[1] = 0;
    Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = 0x2F;
    v.reg = 0; v.vvvv = 1; v.L = false;
    tests.push_back({"VMASKMOVPD xmm (st)", cat, v.encode_rm_mem(), s, FL_ALL, 0, false, std::vector<u8>(16, 0xCC), 16});
    add_vok("VMASKMOVPD [rdi],xmm (st) misaligned", v.encode_rm_mem(), {0, 1});
  }

  // VPMASKMOVD load: VEX.66.0F38 8C /r
  if (host_has(feature::AVX2)) {
    ArchState s = {};
    s.rdi = DATA_ADDR;
    for (int i = 0; i < 4; i++) s.xmm[1].set<u32>(i, (i % 2) ? 0x80000000 : 0);
    std::vector<u8> data(16); for (int i = 0; i < 16; i++) data[i] = 0x30 + i;
    Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = 0x8C;
    v.reg = 0; v.vvvv = 1; v.L = false;
    tests.push_back({"VPMASKMOVD xmm (ld)", cat, v.encode_rm_mem(), s, FL_ALL, 0x1, false, data, 0});
    add_vok("VPMASKMOVD xmm,[rdi] (ld) misaligned", v.encode_rm_mem(), {1});
  }

  // VPMASKMOVD store: VEX.66.0F38 8E /r
  if (host_has(feature::AVX2)) {
    ArchState s = {};
    s.rdi = DATA_ADDR;
    s.xmm[0] = xmm_from_u64(0x1111111122222222, 0x3333333344444444);
    for (int i = 0; i < 4; i++) s.xmm[1].set<u32>(i, (i % 2) ? 0x80000000 : 0);
    Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = 0x8E;
    v.reg = 0; v.vvvv = 1; v.L = false;
    tests.push_back({"VPMASKMOVD xmm (st)", cat, v.encode_rm_mem(), s, FL_ALL, 0, false, std::vector<u8>(16, 0xCC), 16});
    add_vok("VPMASKMOVD [rdi],xmm (st) misaligned", v.encode_rm_mem(), {0, 1});
  }

  // VPMASKMOVQ load: VEX.66.0F38.W1 8C /r
  if (host_has(feature::AVX2)) {
    ArchState s = {};
    s.rdi = DATA_ADDR;
    s.xmm[1].q[0] = 0x8000000000000000ULL; s.xmm[1].q[1] = 0;
    std::vector<u8> data(16); for (int i = 0; i < 16; i++) data[i] = 0x40 + i;
    Vex v; v.mm = 2; v.pp = 1; v.W = true; v.opcode = 0x8C;
    v.reg = 0; v.vvvv = 1; v.L = false;
    tests.push_back({"VPMASKMOVQ xmm (ld)", cat, v.encode_rm_mem(), s, FL_ALL, 0x1, false, data, 0});
    add_vok("VPMASKMOVQ xmm,[rdi] (ld) misaligned", v.encode_rm_mem(), {1});
  }

  // VPMASKMOVQ store: VEX.66.0F38.W1 8E /r
  if (host_has(feature::AVX2)) {
    ArchState s = {};
    s.rdi = DATA_ADDR;
    s.xmm[0] = xmm_from_u64(0xAAAAAAAAAAAAAAAA, 0xBBBBBBBBBBBBBBBB);
    s.xmm[1].q[0] = 0x8000000000000000ULL; s.xmm[1].q[1] = 0;
    Vex v; v.mm = 2; v.pp = 1; v.W = true; v.opcode = 0x8E;
    v.reg = 0; v.vvvv = 1; v.L = false;
    tests.push_back({"VPMASKMOVQ xmm (st)", cat, v.encode_rm_mem(), s, FL_ALL, 0, false, std::vector<u8>(16, 0xCC), 16});
    add_vok("VPMASKMOVQ [rdi],xmm (st) misaligned", v.encode_rm_mem(), {0, 1});
  }

  // The third input of VBLENDVPS/PD and VPBLENDVB uses /is4.
  // With BFh the mask is register 3 in compatibility mode and 11
  // in 64-bit mode. Low immediate bits are ignored in both modes.
  if (host_has(feature::AVX)) {
    for (u8 opcode : {0x4A, 0x4B, 0x4C}) {
      for (bool wide : {false, true}) {
        if (opcode == 0x4C && wide && !host_has(feature::AVX2)) continue;
        Vex v{.mm = 3, .pp = 1, .L = wide, .vvvv = 1, .rm = 2, .opcode = opcode};
        for (bool compat : {false, true}) {
          ArchState s;
          for (int i = 0; i < (wide ? 4 : 2); ++i) {
            s.xmm[1].q[i] = 0x7FF000017F800001ULL + i;
            s.xmm[2].q[i] = 0xDEADBEEF0BADF00DULL + i;
            s.xmm[compat ? 3 : 11].q[i] = i % 2 ? 0x80007FFF7F80FF01ULL : 0x7FFF8000807F01FFULL;
          }
          auto name = std::format("0F3A {:02X} VL={} mode={} /is4=BF", opcode,
                                  wide ? 256 : 128, compat ? 32 : 64);
          TestCase tc{name, "Blend mask register", v.encode_rr_imm(0xBF), s};
          tc.compat_mode = compat;
          tests.push_back(std::move(tc));
        }
      }
    }
  }

  // VBLENDVPS: VEX.66.0F3A.W0 4A /r is4
  // VBLENDVPD: VEX.66.0F3A.W0 4B /r is4
  // VPBLENDVB: VEX.66.0F3A.W0 4C /r is4
  // 4-operand variable blend: imm8[7:4] = mask register index
  if (host_has(feature::AVX)) {
    ArchState s = {};
    for (int i = 0; i < 8; i++) s.xmm[1].set<u32>(i, 0xAAAAAAAA);
    for (int i = 0; i < 8; i++) s.xmm[2].set<u32>(i, 0x55555555);
    // xmm3 mask: sign bit set for even dwords
    for (int i = 0; i < 8; i++) s.xmm[3].set<u32>(i, (i % 2 == 0) ? 0x80000000 : 0);

    Vex v; v.mm = 3; v.pp = 1; v.W = false; v.opcode = 0x4A;
    v.reg = 0; v.vvvv = 1; v.rm = 2;
    // imm8 = 0x30: mask from xmm3 (index 3 << 4)
    v.L = false;
    tests.push_back({"VBLENDVPS xmm", cat, v.encode_rr_imm(0x30), s, FL_ALL, 0x7, false});
    { auto c = v.encode_rm_mem(); c.push_back(0x30); add_vok("VBLENDVPS xmm,[rdi] misaligned", c, {1, 3}); }
    v.L = true;
    tests.push_back({"VBLENDVPS ymm", cat, v.encode_rr_imm(0x30), s, FL_ALL, 0x7, false});
    { auto c = v.encode_rm_mem(); c.push_back(0x30); add_vok("VBLENDVPS ymm,[rdi] misaligned", c, {1, 3}); }

    // All mask bits set
    for (int i = 0; i < 8; i++) s.xmm[3].set<u32>(i, 0x80000000);
    v.L = false;
    tests.push_back({"VBLENDVPS xmm all-b", cat, v.encode_rr_imm(0x30), s, FL_ALL, 0x7, false});
    v.L = true;
    tests.push_back({"VBLENDVPS ymm all-b", cat, v.encode_rr_imm(0x30), s, FL_ALL, 0x7, false});

    // VBLENDVPD
    s.xmm[1].q[0] = 0x1111111111111111; s.xmm[1].q[1] = 0x2222222222222222;
    s.xmm[1].q[2] = 0x3333333333333333; s.xmm[1].q[3] = 0x4444444444444444;
    s.xmm[2].q[0] = 0xAAAAAAAAAAAAAAAA; s.xmm[2].q[1] = 0xBBBBBBBBBBBBBBBB;
    s.xmm[2].q[2] = 0xCCCCCCCCCCCCCCCC; s.xmm[2].q[3] = 0xDDDDDDDDDDDDDDDD;
    s.xmm[3].q[0] = 0x8000000000000000ULL; s.xmm[3].q[1] = 0;
    s.xmm[3].q[2] = 0x8000000000000000ULL; s.xmm[3].q[3] = 0;
    v.opcode = 0x4B;
    v.L = false;
    tests.push_back({"VBLENDVPD xmm", cat, v.encode_rr_imm(0x30), s, FL_ALL, 0x7, false});
    { auto c = v.encode_rm_mem(); c.push_back(0x30); add_vok("VBLENDVPD xmm,[rdi] misaligned", c, {1, 3}); }
    v.L = true;
    tests.push_back({"VBLENDVPD ymm", cat, v.encode_rr_imm(0x30), s, FL_ALL, 0x7, false});
    { auto c = v.encode_rm_mem(); c.push_back(0x30); add_vok("VBLENDVPD ymm,[rdi] misaligned", c, {1, 3}); }

    // VPBLENDVB
    for (int i = 0; i < 32; i++) ((u8 *)s.xmm[1].q)[i] = i + 1;
    for (int i = 0; i < 32; i++) ((u8 *)s.xmm[2].q)[i] = 0x80 + i;
    for (int i = 0; i < 32; i++) ((u8 *)s.xmm[3].q)[i] = (i % 2 == 0) ? 0x80 : 0x00;
    v.opcode = 0x4C;
    v.L = false;
    tests.push_back({"VPBLENDVB xmm", cat, v.encode_rr_imm(0x30), s, FL_ALL, 0x7, false});
    { auto c = v.encode_rm_mem(); c.push_back(0x30); add_vok("VPBLENDVB xmm,[rdi] misaligned", c, {1, 3}); }
    v.L = true;
    if (host_has(feature::AVX2)) {
      tests.push_back({"VPBLENDVB ymm", cat, v.encode_rr_imm(0x30), s, FL_ALL, 0x7, false});
      auto c = v.encode_rm_mem(); c.push_back(0x30); add_vok("VPBLENDVB ymm,[rdi] misaligned", c, {1, 3});
    }
  }

  // VPCMPESTRM: VEX.66.0F3A.WIG 60 /r ib  VPCMPESTRI: 61
  // VPCMPISTRM: VEX.66.0F3A.WIG 62 /r ib  VPCMPISTRI: 63
  if (host_has(feature::AVX) && host_has(feature::SSE4_2)) {
    ArchState s = {};
    s.rax = 4; s.rdx = 4;
    s.xmm[1] = xmm_from_u64(0x0000000061616161, 0);  // "aaaa\0..."
    s.xmm[2] = xmm_from_u64(0x0000000062616261, 0);  // "abab\0..."

    Vex v; v.mm = 3; v.pp = 1; v.W = false; v.L = false;
    v.reg = 1; v.vvvv = 0; v.rm = 2;

    v.opcode = 0x60;
    tests.push_back({"VPCMPESTRM eq_any", cat, v.encode_rr_imm(0x00), s, FL_ALL, 0x1, false});
    tests.push_back({"VPCMPESTRM eq_each", cat, v.encode_rr_imm(0x08), s, FL_ALL, 0x1, false});

    v.opcode = 0x61;
    s.xmm[1] = xmm_from_u64(0x0000000064636261, 0);  // "abcd\0..."
    s.xmm[2] = xmm_from_u64(0x000000007A796278, 0);  // "xbyz\0..."
    tests.push_back({"VPCMPESTRI eq_any", cat, v.encode_rr_imm(0x00), s, FL_ALL, 0, false});
    tests.push_back({"VPCMPESTRI eq_each", cat, v.encode_rr_imm(0x08), s, FL_ALL, 0, false});

    // Implicit-length forms (RAX/RDX not used)
    s.xmm[1] = xmm_from_u64(0x0000000061616161, 0);
    s.xmm[2] = xmm_from_u64(0x0000000062616261, 0);
    v.opcode = 0x62;
    tests.push_back({"VPCMPISTRM eq_any", cat, v.encode_rr_imm(0x00),
        with_gpr_inputs(s, {}), FL_ALL, 0x1, false});
    tests.push_back({"VPCMPISTRM eq_each", cat, v.encode_rr_imm(0x08),
        with_gpr_inputs(s, {}), FL_ALL, 0x1, false});

    v.opcode = 0x63;
    s.xmm[1] = xmm_from_u64(0x0000000064636261, 0);
    s.xmm[2] = xmm_from_u64(0x000000007A796278, 0);
    tests.push_back({"VPCMPISTRI eq_any", cat, v.encode_rr_imm(0x00),
        with_gpr_inputs(s, {}), FL_ALL, 0, false});
    tests.push_back({"VPCMPISTRI eq_ordered", cat, v.encode_rr_imm(0x0C),
        with_gpr_inputs(s, {}), FL_ALL, 0, false});
  }

  // =====================================================================
  // VEX forms of instructions whose EVEX forms are tested elsewhere.  The
  // VEX decoder arms are separate code, so exercise them at both vector
  // lengths, from a register and from memory; the comparison of the whole
  // register also checks that VEX zeroes the destination above VL.
  // =====================================================================
  cat = "AVX VEX forms";
  if (host_has(feature::AVX)) {
    // Sources: xmm1 (vvvv) and xmm2 (r/m) hold byte patterns that give
    // signed and unsigned values of every size; every other dword of xmm2
    // equals xmm1 so the compares see both outcomes.
    ArchState s = {};
    for (int i = 0; i < 32; i++) s.xmm[1].set<u8>(i, u8(i * 8 + 1));
    for (int i = 0; i < 32; i++) s.xmm[2].set<u8>(i, u8(0x90 + i * 5));
    for (int d = 0; d < 8; d += 2) s.xmm[2].set<u32>(d, u32(s.xmm[1].q[d / 2] >> (32 * (d % 2))));
    // xmm3/xmm4: small words for the saturating packs (VPACKUSDW: dwords).
    static const int16_t words1[] = {1, -1, 200, -200, 127, -128, 128, -129,
                                     255, 256, 0, 32767, -32768, 1000, -1000, 7};
    for (int i = 0; i < 16; i++) s.xmm[3].set<int16_t>(i, words1[i]);
    for (int i = 0; i < 16; i++) s.xmm[4].set<int16_t>(i, int16_t(words1[15 - i] * 3));
    std::vector<u8> mem2(32), mem4(32);
    memcpy(mem2.data(), s.xmm[2].q, 32);
    memcpy(mem4.data(), s.xmm[4].q, 32);

    // reg-reg and reg-mem at VL128 and VL256; the VL256 forms of the
    // integer instructions are AVX2's.
    auto add_forms = [&](const std::string &name, Vex v, u32 inputs,
                         const std::vector<u8> &mem, CpuidBit ymm_needs = feature::AVX2) {
      for (int l = 0; l <= 1; l++) {
        if (l && !host_has(ymm_needs)) continue;
        v.L = l;
        std::string suffix = l ? " ymm" : " xmm";
        tests.push_back({name + suffix, cat, v.encode_rr(),
                         with_vector_inputs(s, inputs), FL_ALL, 0, false});
        ArchState m = with_vector_inputs(s, inputs & ~(1u << v.rm));
        m.rdi = DATA_ADDR;
        tests.push_back({name + suffix + ",[rdi]", cat, v.encode_rm_mem(), m,
                         FL_ALL, 0, false, mem});
      }
    };

    // Three-operand integer ops: dst xmm0, src1 vvvv, src2 r/m.
    struct Op3 { const char *name; int mm; u8 opcode; int src1; int src2; };
    static const Op3 ops3[] = {
      {"VPUNPCKLBW", 1, 0x60, 1, 2}, {"VPUNPCKLWD", 1, 0x61, 1, 2},
      {"VPUNPCKLDQ", 1, 0x62, 1, 2}, {"VPACKSSWB", 1, 0x63, 3, 4},
      {"VPCMPGTB", 1, 0x64, 1, 2},   {"VPCMPGTW", 1, 0x65, 1, 2},
      {"VPCMPGTD", 1, 0x66, 1, 2},   {"VPACKUSWB", 1, 0x67, 3, 4},
      {"VPUNPCKHBW", 1, 0x68, 1, 2}, {"VPUNPCKHWD", 1, 0x69, 1, 2},
      {"VPUNPCKHDQ", 1, 0x6A, 1, 2}, {"VPACKSSDW", 1, 0x6B, 1, 2},
      {"VPUNPCKLQDQ", 1, 0x6C, 1, 2}, {"VPUNPCKHQDQ", 1, 0x6D, 1, 2},
      {"VPCMPEQB", 1, 0x74, 1, 2},   {"VPCMPEQW", 1, 0x75, 1, 2},
      {"VPCMPEQD", 1, 0x76, 1, 2},
      {"VPCMPEQQ", 2, 0x29, 1, 2},   {"VPACKUSDW", 2, 0x2B, 1, 2},
      {"VPCMPGTQ", 2, 0x37, 1, 2},
    };
    for (const Op3 &op : ops3) {
      Vex v; v.mm = op.mm; v.pp = 1; v.W = false; v.opcode = op.opcode;
      v.reg = 0; v.vvvv = op.src1; v.rm = op.src2;
      add_forms(op.name, v, (1u << op.src1) | (1u << op.src2), op.src2 == 4 ? mem4 : mem2);
    }
    // VGF2P8MULB: GFNI with AVX at either length (SDM Vol.2A GF2P8MULB).
    if (host_has(feature::GFNI)) {
      Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = 0xCF;
      v.reg = 0; v.vvvv = 1; v.rm = 2;
      add_forms("VGF2P8MULB", v, (1u << 1) | (1u << 2), mem2, feature::AVX);
    }

    // Widening moves: dst xmm0 from r/m xmm2 (or the low bytes of [rdi]);
    // vvvv must be 1111b.
    struct Op2 { const char *name; u8 opcode; };
    static const Op2 widen[] = {
      {"VPMOVSXBW", 0x20}, {"VPMOVSXBD", 0x21}, {"VPMOVSXBQ", 0x22},
      {"VPMOVSXWD", 0x23}, {"VPMOVSXWQ", 0x24}, {"VPMOVSXDQ", 0x25},
      {"VPMOVZXBW", 0x30}, {"VPMOVZXBD", 0x31}, {"VPMOVZXBQ", 0x32},
      {"VPMOVZXWD", 0x33}, {"VPMOVZXWQ", 0x34}, {"VPMOVZXDQ", 0x35},
    };
    for (const Op2 &op : widen) {
      Vex v; v.mm = 2; v.pp = 1; v.W = false; v.opcode = op.opcode;
      v.reg = 0; v.vvvv = 0; v.rm = 2;
      add_forms(op.name, v, 1u << 2, mem2);
    }

    // VPERMILPS/VPERMILPD imm8 (0F3A 04/05): dst xmm0 from r/m xmm2, in-lane.
    {
      Vex v; v.mm = 3; v.pp = 1; v.W = false; v.reg = 0; v.vvvv = 0; v.rm = 2;
      for (u8 imm : {u8(0x1B), u8(0xE4), u8(0x39)}) {
        v.opcode = 0x04;
        for (int l = 0; l <= 1; l++) {
          v.L = l;
          std::string name = std::format("VPERMILPS {} imm={:#x}", l ? "ymm" : "xmm", imm);
          tests.push_back({name, cat, v.encode_rr_imm(imm), with_vector_inputs(s, 1u << 2), FL_ALL, 0, false});
          ArchState m = with_vector_inputs(s, 0); m.rdi = DATA_ADDR;
          tests.push_back({name + ",[rdi]", cat, v.encode_rm_mem_imm(imm), m, FL_ALL, 0, false, mem2});
        }
      }
      for (u8 imm : {u8(0x0), u8(0xF), u8(0x5), u8(0xA)}) {
        v.opcode = 0x05;
        for (int l = 0; l <= 1; l++) {
          v.L = l;
          std::string name = std::format("VPERMILPD {} imm={:#x}", l ? "ymm" : "xmm", imm);
          tests.push_back({name, cat, v.encode_rr_imm(imm), with_vector_inputs(s, 1u << 2), FL_ALL, 0, false});
          ArchState m = with_vector_inputs(s, 0); m.rdi = DATA_ADDR;
          tests.push_back({name + ",[rdi]", cat, v.encode_rm_mem_imm(imm), m, FL_ALL, 0, false, mem2});
        }
      }
    }

    // VMASKMOVDQU xmm, xmm (VEX.128.66.0F F7): byte store to [RDI] under
    // the mask's sign bits.  VEX.L=1 and VEX.vvvv != 1111b are #UD.
    {
      ArchState ms = {};
      ms.rdi = DATA_ADDR;
      for (int i = 0; i < 16; i++) ms.xmm[5].set<u8>(i, u8(0x40 + i));
      Vex v; v.mm = 1; v.pp = 1; v.W = false; v.L = false; v.opcode = 0xF7;
      v.reg = 5; v.vvvv = 0; v.rm = 6;
      struct Mask { const char *name; u64 lo, hi; };
      static const Mask masks[] = {
        {"partial", 0x8000800080008000ULL, 0x0080008000800080ULL},
        {"full", 0x8080808080808080ULL, 0x8080808080808080ULL},
        {"none", 0x7F7F7F7F7F7F7F7FULL, 0x0000000000000000ULL},
      };
      for (const Mask &mk : masks) {
        ms.xmm[6] = xmm_from_u64(mk.lo, mk.hi);
        tests.push_back({std::string("VMASKMOVDQU xmm5,xmm6 ") + mk.name, cat, v.encode_rr(), ms,
                         FL_ALL, 0, false, std::vector<u8>(16, 0xCC), 16});
      }
      auto add_ud = [&](const std::string &name, std::vector<u8> code) {
        TestCase tc; tc.name = name; tc.category = cat; tc.code = std::move(code);
        tc.initial = with_vector_inputs(ms, 0); tc.initial.rdi = DATA_ADDR;
        tc.expect_fault = true; tc.expected_vector = 6;
        tests.push_back(std::move(tc));
      };
      v.L = true;
      add_ud("VMASKMOVDQU VEX.L=1 #UD", v.encode_rr());
      v.L = false; v.vvvv = 3;
      add_ud("VMASKMOVDQU vvvv!=1111b #UD", v.encode_rr());
    }

    // VEX gathers (0F38 90-93): dst xmm0 merges under the mask in xmm1
    // (sign bits), indices in xmm2, table at [rdi + index*scale].  The
    // instruction zeroes the mask register.  rdi points into the middle
    // of a 2 KB table so that negative indices stay inside the data page.
    if (host_has(feature::AVX2)) {
      std::vector<u8> table(2048);
      for (int i = 0; i < 512; i++) {
        u32 val = 0x01000000u * u32(i & 0xFF) + 0x1234u + u32(i);
        memcpy(&table[i * 4], &val, 4);
      }
      ArchState g = {};
      g.rdi = DATA_ADDR + 1024;
      for (int i = 0; i < 8; i++) g.xmm[0].q[i] = 0xDEADDEADDEADDEADULL;  // old destination
      static const u32 dmask[8] = {0x80000000u, 0, 0xFFFFFFFFu, 0x7FFFFFFFu, 0x80000001u, 0, 0x80000000u, 0x80000000u};
      static const u64 qmask[4] = {0x8000000000000000ULL, 0, 0xFFFFFFFFFFFFFFFFULL, 0x8000000000000000ULL};
      static const int32_t didx[8] = {1, -3, 7, 0, 20, -40, 100, 5};
      static const int64_t qidx[4] = {2, -5, 9, 33};
      struct Gather { const char *name; u8 opcode; bool W; bool qword_index; };
      static const Gather gathers[] = {
        {"VPGATHERDD", 0x90, false, false}, {"VPGATHERDQ", 0x90, true, false},
        {"VPGATHERQD", 0x91, false, true},  {"VPGATHERQQ", 0x91, true, true},
        {"VGATHERDPS", 0x92, false, false}, {"VGATHERDPD", 0x92, true, false},
        {"VGATHERQPS", 0x93, false, true},  {"VGATHERQPD", 0x93, true, true},
      };
      // The bits the manuals leave open after a fault on element f of n
      // (iw-bit indices, ew-bit elements): the elements above f, which "may
      // or may not be completed" (SDM VPGATHERDD etc., Vol.2C p.5-552; APM
      // Vol.4 §1.3.3, p.11); with qword indices and dword elements, the
      // parts above the elements, which "do not correspond to any
      // elements" and may be zeroed "even if the instruction triggers an
      // exception" (p.5-551; with dword indices and qword elements every
      // part below VL holds an element); and of the mask the bits outside
      // the signs of its elements, where the Operation's first step and
      // the description with the general fault rule disagree (vex_gather
      // in insn_sse4_helpers.sail).  Compared: destination elements 0 to
      // f, loaded where selected below f and as they were otherwise, the
      // destination above VL, and the signs of mask elements 0 to f,
      // clear below f ("have their mask bits set to zero", p.5-551) and
      // still set at f. After a partial VEX gather, Xeon clears the
      // destination above VL while Zen 4 preserves it.
      auto gather_fault_undefined = [](TestCase &tc, int n, int f, int iw, int ew) {
        for (int b = (f + 1) * ew; b < (iw > ew ? 512 : n * ew); b++)
          tc.undefined.zmm[0][b / 64] |= 1ULL << (b % 64);
        for (int b = 0; b < 512; b++)
          if (b >= (f + 1) * ew || b % ew != ew - 1) tc.undefined.zmm[1][b / 64] |= 1ULL << (b % 64);
      };
      for (const Gather &ga : gathers) {
        for (int l = 0; l <= 1; l++) {
          for (int scale : {1, 4, 8}) {
            ArchState st = g;
            // Element (mask) width follows W; index width follows the opcode.
            if (ga.W) for (int i = 0; i < 4; i++) st.xmm[1].set<u64>(i, qmask[i]);
            else for (int i = 0; i < 8; i++) st.xmm[1].set<u32>(i, dmask[i]);
            if (ga.qword_index) for (int i = 0; i < 4; i++) st.xmm[2].set<int64_t>(i, qidx[i]);
            else for (int i = 0; i < 8; i++) st.xmm[2].set<int32_t>(i, didx[i]);
            Vex v; v.mm = 2; v.pp = 1; v.W = ga.W; v.L = l; v.opcode = ga.opcode;
            v.reg = 0; v.vvvv = 1; v.rm = 2;
            std::string name = std::format("{} {} scale={}", ga.name, l ? "ymm" : "xmm", scale);
            tests.push_back({name, cat, v.encode_vsib(2, scale), st, FL_ALL, 0, false, table});
          }
        }
      }

      // The address of an element is BASE_ADDR + SignExtend(index)*SCALE +
      // DISP (SDM Vol.2 VPGATHERDD etc., Operation) in the effective address
      // size, in the segment of the base register (Vol.1 Table 3-5): with 67h
      // the base is EDI, whose upper half is ignored, and the sum wraps at
      // 4 GB; FS and GS overrides add their bases (written by WRFSBASE and
      // WRGSBASE first); RBP as the base makes it an SS access, so that a
      // non-canonical address is #SS(0) rather than #GP(0).  Each case lets
      // the hardware decide whether it faults.
      for (const Gather &ga : {gathers[0], gathers[3]}) {
        ArchState st = g;
        if (ga.W) for (int i = 0; i < 4; i++) st.xmm[1].set<u64>(i, qmask[i]);
        else for (int i = 0; i < 8; i++) st.xmm[1].set<u32>(i, dmask[i]);
        if (ga.qword_index) for (int i = 0; i < 4; i++) st.xmm[2].set<int64_t>(i, qidx[i]);
        else for (int i = 0; i < 8; i++) st.xmm[2].set<int32_t>(i, didx[i]);
        Vex v; v.mm = 2; v.pp = 1; v.W = ga.W; v.L = ga.W; v.opcode = ga.opcode;
        v.reg = 0; v.vvvv = 1; v.rm = 2;
        // A case that faults does so on element 0 (of 4).
        auto add_vsib = [&](const std::string &name, std::vector<u8> code, const ArchState &init,
                            bool faults = false) {
          TestCase tc; tc.name = std::format("{} {}", ga.name, name); tc.category = cat;
          tc.code = std::move(code); tc.initial = init; tc.init_data = table;
          tc.may_fault = true;
          tc.enable_paging = true;  // an unwrapped sum reaches unmapped memory
          if (faults) gather_fault_undefined(tc, 4, 0, ga.qword_index ? 64 : 32, ga.W ? 64 : 32);
          tests.push_back(std::move(tc));
        };
        auto with_prefix = [](std::vector<u8> pre, const std::vector<u8> &code) {
          return concat(std::move(pre), code);
        };
        std::vector<u8> code = v.encode_vsib(2, 4);
        ArchState a = st;
        a.rdi = 0x1234567800000000ULL | (DATA_ADDR + 1024);
        add_vsib("[edi+idx*4] (67h, RDI[63:32] ignored)", with_prefix({0x67}, code), a);
        add_vsib("[rdi+idx*4] (RDI non-canonical)", code, a, true);
        // EDI = FFFFF000h, index*1 = 12400h + 4i: 32-bit sums wrap to the table.
        ArchState w = st;
        w.rdi = 0xFFFFF000;
        if (ga.qword_index) for (int i = 0; i < 4; i++) w.xmm[2].set<int64_t>(i, 0x12400 + 8 * qidx[i]);
        else for (int i = 0; i < 8; i++) w.xmm[2].set<int32_t>(i, 0x12400 + 4 * didx[i]);
        add_vsib("[edi+idx*1] (67h, wraps at 4 GB)", with_prefix({0x67}, v.encode_vsib(2, 1)), w);
        add_vsib("[rdi+idx*1] (no wrap)", v.encode_vsib(2, 1), w, true);
        // FS/GS bases of 100h with RDI 100h below the table, so that the
        // flat address is in the data page too and the variant with another
        // segment override completes rather than faulting on element 0,
        // which would leave bits open (gather_fault_undefined) that a
        // variant of a completing case compares.
        ArchState f = st;
        f.rsi = 0x100;
        f.rdi = DATA_ADDR + 1024 - 0x100;
        std::vector<u8> wrfsbase = {0xF3, 0x48, 0x0F, 0xAE, 0xD6, 0x64};  // wrfsbase rsi; fs:
        std::vector<u8> wrgsbase = {0xF3, 0x48, 0x0F, 0xAE, 0xDE, 0x65};  // wrgsbase rsi; gs:
        if (host_has(feature::FSGSBASE)) {
          add_vsib("fs:[rdi+idx*4]", with_prefix(wrfsbase, code), f);
          add_vsib("gs:[rdi+idx*4]", with_prefix(wrgsbase, code), f);
        }
        // [rbp+idx*4+0]: mod = 01, SIB.base = 101b, disp8 = 0.
        std::vector<u8> bp = code;
        bp[4] = (bp[4] & 0x3F) | 0x40;
        bp[5] = (bp[5] & 0xF8) | 5;
        bp.push_back(0);
        ArchState b = st;
        b.rbp = DATA_ADDR + 1024;
        add_vsib("[rbp+idx*4+0]", bp, b);
        b.rbp = 0x8000000000000000ULL | (DATA_ADDR + 1024);
        add_vsib("[rbp+idx*4+0] (RBP non-canonical)", bp, b, true);
        add_vsib("ds:[rbp+idx*4+0] (RBP non-canonical)", with_prefix({0x3E}, bp), b, true);
        // R13 (SIB.base = 101b with VEX.B) as the base.
        std::vector<u8> r13 = bp;
        r13[1] &= ~0x20;
        ArchState r = st;
        r.r13 = 0x8000000000000000ULL | (DATA_ADDR + 1024);
        add_vsib("[r13+idx*4+0] (R13 non-canonical)", r13, r, true);
      }

      // A fault on element f = n/2 of n, whose index reaches the unmapped
      // page at 8000h: "if a fault is triggered by an element and
      // delivered, all elements closer to the LSB of the destination will
      // be completed (and non-faulting)" (p.5-552).  So before the #PF,
      // elements 0 to f-1 are loaded where selected, and the signs of
      // their mask elements are clear, that of element 1 (unselected, the
      // other bits set) included; destination element f is as it was and
      // mask element f, 80..01h, keeps its sign.  Scale 4 throughout.
      auto set_index = [](ArchState &st, bool qword_index, int i, int64_t idx) {
        if (qword_index) st.xmm[2].set<int64_t>(i, idx);
        else st.xmm[2].set<int32_t>(i, int32_t(idx));
      };
      auto gather_state = [&](const Gather &ga, int l, int f) {
        int iw = ga.qword_index ? 64 : 32, ew = ga.W ? 64 : 32;
        int n = (l ? 256 : 128) / std::max(iw, ew);
        u64 sign = 1ULL << (ew - 1);
        ArchState st = g;
        for (int i = 0; i < n; i++) {
          u64 m = i == 1 && i < f ? sign - 1 : i == f ? sign | 1 : sign;
          if (ga.W) st.xmm[1].set<u64>(i, m);
          else st.xmm[1].set<u32>(i, u32(m));
          set_index(st, ga.qword_index, i, ga.qword_index ? qidx[i] : didx[i]);
        }
        return st;
      };
      for (const Gather &ga : gathers) {
        for (int l = 0; l <= 1; l++) {
          int iw = ga.qword_index ? 64 : 32, ew = ga.W ? 64 : 32;
          int n = (l ? 256 : 128) / std::max(iw, ew), f = n / 2;
          ArchState st = gather_state(ga, l, f);
          set_index(st, ga.qword_index, f, -0x2500);  // DATA_ADDR + 1024 - 9400h
          Vex v; v.mm = 2; v.pp = 1; v.W = ga.W; v.L = l; v.opcode = ga.opcode;
          v.reg = 0; v.vvvv = 1; v.rm = 2;
          TestCase tc; tc.category = cat;
          tc.name = std::format("{} {} element {} unmapped (#PF)", ga.name, l ? "ymm" : "xmm", f);
          tc.code = v.encode_vsib(2, 4); tc.initial = st; tc.init_data = table;
          tc.expect_fault = true; tc.expected_vector = 14;
          tc.enable_paging = true;
          gather_fault_undefined(tc, n, f, iw, ew);
          tests.push_back(std::move(tc));
        }
      }
      // A fault on the only selected element leaves the whole destination
      // untouched, including bits above VL. Use an already-expanded mask.
      for (int l : {0, 1}) {
        for (int first : {0, 1}) {
          ArchState st = g;
          st.xmm[1] = {};
          st.xmm[1].set<u32>(first, 0xFFFFFFFF);
          set_index(st, false, first, -0x2500);
          Vex v; v.mm = 2; v.pp = 1; v.L = l; v.opcode = 0x90;
          v.reg = 0; v.vvvv = 1; v.rm = 2;
          TestCase tc; tc.category = cat;
          tc.name = std::format("VPGATHERDD {} element {} first selected, unmapped (#PF)", l ? "ymm" : "xmm", first);
          tc.code = v.encode_vsib(2, 4); tc.initial = st; tc.init_data = table;
          tc.expect_fault = true; tc.expected_vector = 14;
          tc.enable_paging = true;
          tests.push_back(std::move(tc));
        }
      }
      // VPGATHERQQ ymm with a non-canonical address for element 2: #GP(0)
      // after elements 0 and 1.  With a data breakpoint on element 0 as
      // well (DR0, LEN = 8, R/W = 11b), the trap of that completed element
      // takes the fault's place: "If any traps or interrupts are pending
      // from already gathered elements, they will be delivered in lieu of
      // the exception; in this case, EFLAG.RF is set to one so an
      // instruction breakpoint is not re-triggered when the instruction is
      // continued" (p.5-555; APM VPGATHERDD p.1397), a #DB with B0, the
      // gather's RIP and RF set on Intel, clear on AMD (APM Vol.2 §8.2.2).
      // Without the fault the #DB follows the instruction (Vol.3B §20.3.1.2).
      {
        Vex v; v.mm = 2; v.pp = 1; v.W = true; v.L = true; v.opcode = gathers[3].opcode;
        v.reg = 0; v.vvvv = 1; v.rm = 2;
        auto add_qq = [&](const std::string &name, const ArchState &st, int vec, bool faults) {
          TestCase tc; tc.category = cat;
          tc.name = std::format("VPGATHERQQ ymm {}", name);
          tc.code = v.encode_vsib(2, 4); tc.initial = st; tc.init_data = table;
          tc.expect_fault = true; tc.expected_vector = vec;
          tc.enable_paging = true;
          if (faults) gather_fault_undefined(tc, 4, 2, 64, 64);
          tests.push_back(std::move(tc));
        };
        auto data_bp = [](ArchState s, u64 addr) {
          s.dr[0] = addr;
          s.dr7 = 0x1 | (3ULL << 16) | (2ULL << 18);
          return s;
        };
        ArchState st = gather_state(gathers[3], 1, 2);
        ArchState nc = st;
        set_index(nc, true, 2, 0x2000000000000000LL);  // RDI + 8000000000000000h
        add_qq("element 2 non-canonical (#GP)", nc, 13, true);
        add_qq("element 2 non-canonical, data bp on element 0 (#DB in lieu)",
               data_bp(nc, DATA_ADDR + 1024 + 4 * qidx[0]), 1, true);
        add_qq("data bp on element 2 (#DB after)", data_bp(st, DATA_ADDR + 1024 + 4 * qidx[2]), 1, false);
      }

      // The same 67h and FS/GS prefixes before a VEX instruction without
      // VSIB: VMOVDQU xmm0,[rdi] (C5 FA 6F 07), and VMASKMOVDQU xmm5,xmm6
      // (C5 F9 F7 EE), whose destination is DS:rDI.  FS and GS are based at
      // 100h, so that the flat address is in the table too and a prefix
      // variant does not fault (as for MASKMOVDQU in kvm-tests-sse.cpp).
      {
        ArchState st = g;
        st.xmm[5] = xmm_from_u64(0x1122334455667788ULL, 0x99AABBCCDDEEFF00ULL);
        st.xmm[6] = xmm_from_u64(0x8000800080008000ULL, 0x0080008000800080ULL);
        ArchState a = st;
        a.rdi = 0x1234567800000000ULL | (DATA_ADDR + 1024);
        ArchState f = st;
        f.rsi = 0x100;
        f.rdi = DATA_ADDR + 1024 - 0x100;
        struct Mem { const char *name; std::vector<u8> code; };
        const Mem mems[] = {
          {"VMOVDQU xmm0,", {0xC5, 0xFA, 0x6F, 0x07}},
          {"VMASKMOVDQU xmm5,xmm6,", {0xC5, 0xF9, 0xF7, 0xEE}},
        };
        for (const Mem &m : mems) {
          auto add_mem = [&](const std::string &form, std::vector<u8> code, const ArchState &init) {
            TestCase tc; tc.name = std::format("{}{}", m.name, form); tc.category = cat;
            tc.code = std::move(code); tc.initial = init; tc.init_data = table;
            tc.may_fault = true;
            tc.enable_paging = true;
            tests.push_back(std::move(tc));
          };
          add_mem("[edi] (67h, RDI[63:32] ignored)", concat({0x67}, m.code), a);
          if (!host_has(feature::FSGSBASE)) continue;
          add_mem("fs:[rdi]", concat({0xF3, 0x48, 0x0F, 0xAE, 0xD6, 0x64}, m.code), f);
          add_mem("gs:[rdi]", concat({0xF3, 0x48, 0x0F, 0xAE, 0xDE, 0x65}, m.code), f);
        }
      }
    }

    // Place the last source byte at the page boundary, then move it
    // one byte beyond. Widening forms read half the vector length.
    for (bool ymm : {false, true}) {
      auto boundary = [&](const char *name, u8 opcode, int pp, int bytes) {
        Vex v{.pp = pp, .L = ymm, .opcode = opcode};
        for (int over : {0, 1}) {
          TestCase tc;
          tc.name = std::format("{} VEX.{} m{} {}", name, ymm ? 256 : 128, bytes * 8,
                                over ? "crosses page" : "ends at page boundary");
          tc.category = "VEX FP source width";
          tc.code = v.encode_rm_mem();
          tc.initial.rdi = GUEST_MEM_SIZE - bytes + over;
          tc.enable_paging = true;
          tc.expect_fault = over != 0;
          if (tc.expect_fault) tc.expected_vector = 14;
          tests.push_back(std::move(tc));
        }
      };
      boundary("VCVTDQ2PD", 0xE6, 2, ymm ? 16 : 8);
      boundary("VCVTPD2DQ", 0xE6, 3, ymm ? 32 : 16);
      boundary("VCVTTPD2DQ", 0xE6, 1, ymm ? 32 : 16);
      boundary("VCVTPS2PD", 0x5A, 0, ymm ? 16 : 8);
      boundary("VCVTPD2PS", 0x5A, 1, ymm ? 32 : 16);
      boundary("VCVTDQ2PS", 0x5B, 0, ymm ? 32 : 16);
      boundary("VCVTPS2DQ", 0x5B, 1, ymm ? 32 : 16);
      boundary("VCVTTPS2DQ", 0x5B, 2, ymm ? 32 : 16);
      boundary("VADDPS", 0x58, 0, ymm ? 32 : 16);
      if (!ymm) {
        boundary("VCVTSS2SD", 0x5A, 2, 4);
        boundary("VCVTSD2SS", 0x5A, 3, 8);
        boundary("VSQRTSS", 0x51, 2, 4);
        boundary("VADDSD", 0x58, 3, 8);
      }
    }

    // VCVTTSS2SI/VCVTTSD2SI (0F 2C) and VCVTSS2SI/VCVTSD2SI (0F 2D) into a
    // 32- or 64-bit GPR (VEX.W), from xmm1 or [rdi].  vvvv must be 1111b.
    {
      struct Cvt { const char *name; int pp; u8 opcode; bool W; };
      static const Cvt cvts[] = {
        {"VCVTTSS2SI eax", 2, 0x2C, false}, {"VCVTTSS2SI rax", 2, 0x2C, true},
        {"VCVTSS2SI eax", 2, 0x2D, false},  {"VCVTSS2SI rax", 2, 0x2D, true},
        {"VCVTTSD2SI eax", 3, 0x2C, false}, {"VCVTTSD2SI rax", 3, 0x2C, true},
        {"VCVTSD2SI eax", 3, 0x2D, false},  {"VCVTSD2SI rax", 3, 0x2D, true},
      };
      static const double vals[] = {3.7, -2.5, 2.5, -0.5, 2147483647.0, 3e9, -1e19, 1e-40};
      for (const Cvt &c : cvts) {
        for (double d : vals) {
          ArchState st = {};
          std::vector<u8> mem(16, 0);
          if (c.pp == 2) {
            float f = float(d);
            st.xmm[1].set<float>(0, f);
            memcpy(mem.data(), &f, 4);
          } else {
            st.xmm[1].set<double>(0, d);
            memcpy(mem.data(), &d, 8);
          }
          st.xmm[1].q[1] = 0xAAAAAAAAAAAAAAAAULL;  // ignored upper bits
          Vex v; v.mm = 1; v.pp = c.pp; v.W = c.W; v.L = false; v.opcode = c.opcode;
          v.reg = 0; v.vvvv = 0; v.rm = 1;
          std::string name = std::format("{},xmm1 {}", c.name, d);
          tests.push_back({name, cat, v.encode_rr(), st, FL_ALL, 0, false});
          ArchState m = with_vector_inputs(st, 0);
          m.rdi = DATA_ADDR;
          tests.push_back({std::format("{},[rdi] {}", c.name, d), cat, v.encode_rm_mem(), m,
                           FL_ALL, 0, false, mem});
          // High destination register (REX.R through VEX.R)
          v.reg = 9;
          tests.push_back({std::format("{},xmm1 {} (r9)", c.name, d), cat, v.encode_rr(), st,
                           FL_ALL, 0, false});
        }
      }
    }
  }
}
