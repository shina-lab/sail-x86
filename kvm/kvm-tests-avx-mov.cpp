#include "kvm-avx-encoder.h"
#include "vector-moves.h"

static void add_vector_moves(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) {
    vector_move_forms(host_has(feature::AVX), host_has_avx512(),
                      host_has(feature::AVX512VL), host_has(feature::AVX512BW),
                      host_has(feature::SSE3),
        [&](VectorMove m, std::string name, std::vector<u8> prefix, bool store, int ll, bool w) {
      bool vex = prefix[0] == 0xc4;
      bool evex = prefix[0] == 0x62;
      if (compat && m.gpr() && w && !vex && !evex) return; // no REX
      int bytes = m.gpr() ? (w && !compat ? 8 : 4)
                : !m.element || (m.ddup() && !ll) ? 8 : 16 << ll;
      // reg=1, r/m=2 (RDX for the GPR forms) or [RDI].
      auto add = [&](std::string what, u64 addr = 0, int fault = -1,
                     bool masked = false, u64 k = 0, bool z = false, bool alias = false)
          -> std::vector<u8> & {
        auto code = prefix;
        if (masked) code[3] |= 1 | (z << 7);
        code.push_back(addr ? 0x0f : alias ? 0xc9 : 0xca);
        ArchState s;
        // Copies must preserve signaling NaNs even with invalid unmasked.
        s.mxcsr = 0;
        if (addr) s.rdi = addr;
        if (masked) s.kregs[1] = k;
        if (masked && !z && (!store || !addr) && !alias)
          s.xmm[store ? 2 : 1] = xmm_from_u64(0x1020304050607080, 0xfedcba9876543210);
        if (m.gpr() && !store && !addr)
          s.rdx = 0xdeadbeef76543210;
        else if (store || !addr) {
          auto &src = s.xmm[store || alias ? 1 : 2];
          src.lo = 0x7ff000007f800001;
          for (int i = 8; i < 64; ++i) src.set<u8>(i, 0x89 + i);
        }
        std::vector<u8> data;
        if (addr)
          for (int i = 0; i < 80; ++i) data.push_back(i + 0x23);
        tests.push_back({.name = std::format("{} {} {}", compat ? 32 : 64, name, what),
                         .category = "Vector moves", .code = code, .initial = s,
                         .init_data = std::move(data), .expect_fault = fault >= 0,
                         .expected_vector = fault, .compat_mode = compat, .enable_paging = true});
        return tests.back().code;
      };
      add("register");
      if (!m.gpr()) add("same register", 0, -1, false, 0, false, true);
      add("memory", DATA_ADDR + (m.aligned() ? 0 : 1));
      add("end of page", GUEST_MEM_SIZE - bytes);
      add("page fault", GUEST_MEM_SIZE - (m.aligned() ? 0 : bytes - 1), 14);
      if (m.aligned()) add("misaligned", DATA_ADDR + 1, 13);
      if (vex || evex) add("reserved vvvv", GUEST_MEM_SIZE, 6)[2] &= ~8;
      if (!evex) return;
      if (!m.element) {
        add("reserved mask", GUEST_MEM_SIZE, 6)[3] |= 1;
        return;
      }
      constexpr u64 stripes = 0xa596a596a596a596;
      add("register merge", 0, -1, true, stripes);
      add("register zero", 0, -1, true, stripes, true);
      add("memory merge", DATA_ADDR, -1, true, stripes);
      if (store) add("zeroing store", GUEST_MEM_SIZE, 6, true, 1, true);
      else add("memory zero", DATA_ADDR, -1, true, stripes, true);
      // E5NF VMOVDDUP reads the full memory operand even with k1=0.
      add("empty mask", GUEST_MEM_SIZE + 1, m.ddup() ? 14 : -1, true);
      if (m.aligned() || m.ddup()) return;
      // Exactly the last element is off the page. Keep all higher mask
      // bits set so an implementation must also respect the vector length.
      u64 last = 1ULL << (bytes / m.element - 1);
      u64 edge = GUEST_MEM_SIZE - bytes + m.element;
      add("last masked", edge, -1, true, ~last);
      add("only last active", edge, 14, true, last);
    });
  }
}

// SDM Vol. 2A pp. 3-305–306 and APM Vol. 4 pp. 170–171.
static void add_extractps_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true})
  for (bool w : {false, true})
  for (std::string form : {"legacy", "VEX", "EVEX"}) {
    std::vector<u8> prefix;
    if (form == "legacy") {
      if ((w && compat) || !host_has(feature::SSE4_1)) continue;
      prefix = {0x66};
      if (w) prefix.push_back(0x48);
      prefix.insert(prefix.end(), {0x0F, 0x3A});
    } else if (form == "VEX") {
      if (!host_has(feature::AVX)) continue;
      prefix = {0xC4, 0xE3, u8(w ? 0xF9 : 0x79)};
    } else {
      if (!host_has_avx512()) continue;
      prefix = {0x62, 0xF3, u8(w ? 0xFD : 0x7D), 0x08};
    }
    auto add = [&](std::string name, u8 imm, u64 addr = 0, int fault = -1) {
      auto code = prefix;
      code.insert(code.end(), {0x17, u8(addr ? 0x0F : 0xC8), imm});
      ArchState s;
      if (addr) s.rdi = addr;
      // Unmask all exceptions. Even a signaling NaN is copied verbatim.
      s.mxcsr = 0;
      s.xmm[1].lo = 0x800000007F800001;
      s.xmm[1].hi = 0x00000001FFFFFFFF;
      tests.push_back({.name = std::format("{} {} W{} extractps {} imm={:x}",
                                           compat ? 32 : 64, form, int(w), name, imm),
                       .category = "EXTRACTPS", .code = std::move(code), .initial = s,
                       .expect_fault = fault >= 0, .expected_vector = fault,
                       .compat_mode = compat, .enable_paging = true});
    };
    for (u8 imm : {0xFC, 0xFD, 0xFE, 0xFF}) {
      add("register", imm);
      add("m32", imm, DATA_ADDR + 1);
    }
    add("last dword", 0, GUEST_MEM_SIZE - 4);
    add("crosses page", 0, GUEST_MEM_SIZE - 3, 14);
    if (w) continue;
    add("disabled state", 0, GUEST_MEM_SIZE, 6);
    if (form == "legacy") {
      tests.back().cr4_override = guest_cr4() & ~CR4_OSFXSR;
    } else {
      tests.back().xcr0_override = form == "VEX" ? 3 : 7;
      add("reserved vvvv", 0, GUEST_MEM_SIZE, 6);
      tests.back().code[2] &= ~8;
      add("reserved vector length", 0, GUEST_MEM_SIZE, 6);
      if (form == "VEX") tests.back().code[2] |= 4;
      else tests.back().code[3] |= 0x20;
      if (form == "EVEX") {
        add("opmask", 0, GUEST_MEM_SIZE, 6);
        tests.back().code[3] |= 1;
        // Both manuals specify #UD. In compatibility mode Zen 4
        // ignores V' and raises #PF on the unmapped store.
        add("reserved V'", 0, GUEST_MEM_SIZE, compat && amd_host() ? 14 : 6);
        tests.back().code[3] &= ~8;
        add("compressed displacement", 0, DATA_ADDR + 8);
        auto &code = tests.back().code;
        code[5] = 0x4F;
        code.insert(code.end() - 1, 0xFE);
      }
    }
  }
}

// SDM Vol. 2B pp. 4-72–98 and 4-108–119. Use different data in every
// lane, including signaling NaNs, with all SIMD exceptions unmasked.
static void add_lane_move_tests(std::vector<TestCase> &tests) {
  ZmmVal source{};
  for (int i = 0; i < 16; i++) {
    u32 sign = ((0xA65B >> i) & 1) ? 0x80000000 : 0;
    source.set<u32>(i, sign | ((i & 1 ? 0x7FF00001 : 0x7F800001) + i));
  }
  for (bool compat : {false, true}) {
    auto emit = [&](TestCase tc, int fault = -1) {
      tc.name = (compat ? "32 " : "64 ") + tc.name;
      tc.compat_mode = compat;
      tc.initial.mxcsr = 4;
      tc.expect_fault = fault >= 0;
      tc.expected_vector = fault;
      tests.push_back(std::move(tc));
    };
    auto memory = [&](TestCase tc, int bytes, bool aligned, bool suppressed = false) {
      tc.enable_paging = true;
      auto at = [&](u64 addr, int fault = -1) {
        TestCase test = tc;
        test.initial.rdi = addr;
        test.name += std::format(" [{:#x}]", addr);
        emit(std::move(test), fault);
      };
      // Nonzero sentinels beyond VL catch over-wide stores or zeroing.
      tc.init_data.resize(128, 0x9D);
      int offset = aligned ? 0 : 1;
      for (int i = 0; i < bytes; i++) tc.init_data[offset + i] = 0x40 + i;
      at(DATA_ADDR + offset);
      if (aligned) at(DATA_ADDR + 1, 13);
      at(GUEST_MEM_SIZE - bytes);
      u64 faulting = aligned ? GUEST_MEM_SIZE : GUEST_MEM_SIZE - bytes + 1;
      at(faulting, suppressed ? -1 : 14);
    };
    for (bool w : {false, true}) {
      if (w && compat) continue;
      TestCase tc{w ? "movnti qword" : "movnti dword", "Streaming moves", {0x0F, 0xC3, 0x17}};
      if (w) tc.code.insert(tc.code.begin(), 0x48);
      tc.initial.rdx = 0xFEDCBA9876543210;
      memory(tc, w ? 8 : 4, false);
    }
    TestCase mm{"movntq", "Streaming moves", {0x0F, 0x6E, 0xD0, 0x0F, 0xE7, 0x17}};
    mm.initial.rax = 0xDECAFBAD; // movd mm2,eax
    memory(mm, 8, false);

    // Bad encodings take #UD before an access to the unmapped page.
    auto ud = [&](std::string name, std::vector<u8> code) {
      TestCase tc{name, "Lane moves", code};
      tc.initial.rdi = GUEST_MEM_SIZE;
      tc.enable_paging = true;
      emit(tc, 6);
    };
    ud("movnti register", {0x0F, 0xC3, 0xC2});
    ud("movntq register", {0x0F, 0xE7, 0xC2});
    ud("movmskps memory", {0x0F, 0x50, 0x07});
    ud("movlpd register", {0x66, 0x0F, 0x12, 0xC2});
    if (host_has(feature::AVX)) {
      ud("vmovhlps L=1", {0xC5, 0xF4, 0x12, 0xC2});
      ud("vmovhps vvvv store", {0xC5, 0xF0, 0x17, 0x07});
      ud("vmovsd vvvv load", {0xC5, 0xF3, 0x10, 0x07});
      ud("vmovss vvvv store", {0xC5, 0xF2, 0x11, 0x07});
    }
    if (host_has_avx512()) {
      ud("vmovlps mask", {0x62, 0xF1, 0x74, 0x09, 0x12, 0x07});
      ud("vmovntps mask", {0x62, 0xF1, 0x7C, 0x49, 0x2B, 0x07});
      ud("vmovsd zeroing store", {0x62, 0xF1, 0xFF, 0x89, 0x11, 0x07});
      ud("vmovshdup broadcast", {0x62, 0xF1, 0x7E, 0x58, 0x16, 0x07});
    }
    for (std::string form : {"legacy", "VEX", "EVEX"}) {
      bool legacy = form == "legacy", evex = form == "EVEX";
      if (evex && !host_has_avx512()) continue;
      if (!legacy && !host_has(feature::AVX)) continue;
      // Encode XMM0 as destination, XMM2 as data and XMM1 as the
      // passthrough source. Opcode 11h reverses the ModRM fields.
      enum Direction { Reg, ReverseReg, Load, Store };
      auto move = [&](std::string name, int pp, u8 op, Direction dir,
                      bool merge, int ll = 0, bool w = false,
                      int mask = -1, bool zero = false) {
        int map = op == 0x2A ? 2 : 1;
        bool mem = dir == Load || dir == Store;
        bool reverse = dir == Store || dir == ReverseReg;
        int reg = reverse ? 2 : 0, rm = reverse ? 0 : 2, src = merge ? 1 : 0;
        TestCase tc{std::format("{}.{} {}{}", form, 128 << ll, name, mem ? " mem" : " reg"),
                    "Lane moves"};
        if (legacy) {
          constexpr u8 prefix[] = {0, 0x66, 0xF3, 0xF2};
          if (pp) tc.code.push_back(prefix[pp]);
          if (w) tc.code.push_back(0x48);
          tc.code.push_back(0x0F);
          if (map == 2) tc.code.push_back(0x38);
          tc.code.insert(tc.code.end(), {op, u8(reg << 3 | (mem ? 7 : 0xC0 | rm))});
        } else if (evex) {
          Evex e{.mm = map, .pp = pp, .W = w, .LL = ll, .aaa = int(mask >= 0),
                 .z = zero, .reg = reg, .vvvv = src, .rm = rm, .opcode = op};
          tc.code = mem ? e.encode_rm_mem() : e.encode_rr();
        } else {
          Vex v{map, pp, w, bool(ll), reg, src, rm, op};
          tc.code = mem ? v.encode_rm_mem() : v.encode_rr();
        }
        if (merge)
          tc.initial.xmm[legacy ? 0 : 1] = xmm_from_u64(0x2233445566778899, 0xAABBCCDDEEFF0011);
        if (dir != Load) tc.initial.xmm[2] = source;
        if (mask >= 0) {
          tc.name += std::format(" k1={:#x}{}", mask, zero ? " z" : "");
          tc.initial.kregs[1] = mask;
          if (!zero && dir != Store)
            for (u64 &q : tc.initial.xmm[0].q) q = 0x1111222233334444;
        }
        return tc;
      };
      for (bool high : {false, true}) {
        u8 op = high ? 0x16 : 0x12;
        emit(move(high ? "movlhps" : "movhlps", 0, op, Reg, true));
        for (bool pd : {false, true})
        for (bool store : {false, true}) {
          auto name = std::format("mov{}p{} {}", high ? 'h' : 'l', pd ? 'd' : 's',
                                  store ? "store" : "load");
          auto tc = move(name, pd, op + store, store ? Store : Load, !store, 0, evex && pd);
          memory(tc, 8, false);
        }
      }
      for (bool sd : {false, true})
      for (bool reverse : {false, true})
      for (bool mem : {false, true})
      for (int mask : {-1, 1, 2})
      for (bool zero : {false, true}) {
        if ((mask >= 0 && !evex) || (zero && (mask < 0 || (mem && reverse)))) continue;
        auto name = std::format("movs{} op={:x}", sd ? 'd' : 's', 0x10 + reverse);
        auto dir = mem ? (reverse ? Store : Load) : (reverse ? ReverseReg : Reg);
        auto tc = move(name, 2 + sd, 0x10 + reverse, dir, !mem, 0, evex && sd, mask, zero);
        tc.category = "Scalar moves";
        if (mem) memory(tc, sd ? 8 : 4, false, mask == 2);
        else emit(tc);
      }
      for (int ll = 0; ll <= (legacy ? 0 : evex ? 2 : 1); ll++) {
        if (evex && ll < 2 && !host_has(feature::AVX512VL)) continue;
        for (bool pd : {false, true})
        for (bool w : {false, true}) {
          if (evex || (compat && w)) continue;
          auto tc = move(pd ? "movmskpd" : "movmskps", pd, 0x50, Reg, false, ll, w);
          tc.name += w ? " W1" : " W0";
          tc.category = "Move masks";
          emit(tc);
        }
        int bytes = 16 << ll;
        for (auto [name, pp, op] : {std::tuple{"movntdq", 1, 0xE7}, {"movntdqa", 1, 0x2A},
                                    {"movntps", 0, 0x2B}, {"movntpd", 1, 0x2B}}) {
          if (op == 0x2A && ((legacy && !host_has(feature::SSE4_1)) ||
                            (!evex && ll && !host_has(feature::AVX2)))) continue;
          auto tc = move(name, pp, op, op == 0x2A ? Load : Store, false, ll,
                         evex && pp && op == 0x2B);
          tc.category = "Streaming moves";
          memory(tc, bytes, true);
        }
        if (legacy && !host_has(feature::SSE3)) continue;
        for (bool high : {false, true})
        for (bool mem : {false, true})
        for (int mask : {-1, 0, 0xA55A})
        for (bool zero : {false, true}) {
          if ((mask >= 0 && !evex) || (zero && mask <= 0)) continue;
          auto tc = move(high ? "movshdup" : "movsldup", 2, high ? 0x16 : 0x12,
                         mem ? Load : Reg, false, ll, false, mask, zero);
          tc.category = "Duplicate moves";
          // E4NF.nb reads even with every destination lane masked.
          if (mem) memory(tc, bytes, legacy);
          else emit(tc);
        }
      }
    }
  }
}

// SDM Vol. 2B pp. 4-286–291 and 4-305–309. C5 reverses the usual
// fields and requires a register source. 0F 3A 15 can also store m16.
static void add_element_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true})
  for (std::string form : {"MMX", "legacy", "VEX", "EVEX"})
  for (bool w : {false, true})
  for (u8 op : {0xc4, 0xc5, 0x14, 0x15, 0x16, 0x20, 0x22}) {
    bool mmx = form == "MMX", vex = form == "VEX", evex = form == "EVEX";
    bool short_map = op == 0xc4 || op == 0xc5;
    bool insert = op == 0xc4 || op == 0x20 || op == 0x22;
    bool wide = op == 0x16 || op == 0x22;
    if (mmx && !short_map) continue;
    if (compat && w && !vex && !evex) continue;
    if (form == "legacy" && !short_map && !host_has(feature::SSE4_1)) continue;
    if (vex && !host_has(feature::AVX)) continue;
    if (evex && !host_has(wide ? AVX512DQ : AVX512BW)) continue;

    int bytes = wide ? (w && !compat ? 8 : 4) : short_map || op == 0x15 ? 2 : 1;
    // On Zen 4 the two W1 VEX encodings fault in compatibility mode.
    // EVEX there, and both encodings on Intel, operate on a dword.
    bool ud = wide && w && compat && vex && amd_host();
    int map = short_map ? 1 : 3;
    auto add = [&](std::string name, u8 imm, u64 addr = 0, int fault = -1, bool high = false)
        -> std::vector<u8> & {
      int vec = mmx ? 7 : high ? (evex ? 25 : 9) : 1;
      int gpr = high ? 14 : 6; // R14 or ESI, including PINSRB
      int reg = op == 0xc5 ? gpr : vec;
      int rm = op == 0xc5 ? vec : gpr;
      int v = insert ? vec + 1 : 0;
      std::vector<u8> code;
      if (vex) {
        Vex e{.mm = map, .pp = 1, .W = w, .reg = reg, .vvvv = v, .rm = rm, .opcode = op};
        code = addr ? e.encode_rm_mem_imm(imm) : e.encode_rr_imm(imm);
      } else if (evex) {
        Evex e{.mm = map, .pp = 1, .W = w, .reg = reg, .vvvv = v, .rm = rm, .opcode = op};
        code = addr ? e.encode_rm_mem_imm(imm) : e.encode_rr_imm(imm);
      } else {
        if (mmx && imm) code = {0xd9, 0xeb}; // FLDPI puts a nonzero value in MM7
        if (!mmx) code = {0x66};
        if (high || w) code.push_back((high ? 0x45 : 0x40) | (w << 3));
        code.push_back(0x0f);
        if (!short_map) code.push_back(0x3a);
        code.insert(code.end(), {op, u8((reg & 7) << 3 | (addr ? 7 : 0xc0 | (rm & 7))), imm});
      }
      ArchState s{.rdx = 0x123400, .rsi = 0xfedcba987654328f, .rdi = addr};
      if (high) s.r14 = 0x7131643169633361;
      for (int i = 0; i < 8 && !mmx; ++i) {
        s.xmm[vec].q[i] = 0x876543210fedcba9 ^ (0x1010101010101010 * i);
        s.xmm[vec + 1].q[i] = 0xf1e2d3c4b5a69788 ^ (0x0808080808080808 * i);
      }
      std::vector<u8> data(32);
      for (unsigned i = 0; i < data.size(); ++i) data[i] = 0x40 + i;
      if (ud) fault = 6;
      tests.push_back({.name = std::format("{} {} W{} {:02x} {} imm={:02x}",
                                            compat ? 32 : 64, form, int(w), op, name, imm),
                       .category = "Element insert and extract", .code = std::move(code),
                       .initial = s, .init_data = std::move(data), .expect_fault = fault >= 0,
                       .expected_vector = fault, .compat_mode = compat, .enable_paging = true});
      return tests.back().code;
    };

    for (int i = 0; i < (mmx ? 8 : 16) / bytes; ++i) add("register", 0xf0 | i);
    if (mmx) add("empty MMX", 0);
    // A 16-bit address size must not change ESI to DH for an r32/m8
    // source. Compare all three encodings with the same ModR/M byte.
    if (compat && op == 0x20) {
      auto &code = add("addr16 ESI", 0xff);
      code.insert(code.begin(), 0x67);
    }
    if (!mmx && !compat) add("extended registers", 0xff, 0, -1, true);
    if (op == 0xc5) {
      add("invalid memory", 0xff, GUEST_MEM_SIZE, 6);
    } else {
      add("memory", 0xff, DATA_ADDR + 1);
      add("at page end", 0, GUEST_MEM_SIZE - bytes);
      add("across page", 0xff, GUEST_MEM_SIZE - bytes + 1, 14);
      if (evex) {
        auto &code = add("disp8=-2", 0xff, DATA_ADDR + 17);
        code[5] |= 0x40;
        code.insert(code.end() - 1, 0xfe);
      }
    }
    if (w || !(vex || evex)) continue;
    u64 addr = op == 0xc5 ? 0 : GUEST_MEM_SIZE;
    auto &code = add("invalid length", 0, addr, 6);
    if (evex) code[3] |= 0x20;
    else code[code.size() - 4] |= 4;
    if (!insert) {
      auto &bad = add("reserved vvvv", 0, addr, 6);
      bad[evex ? 2 : bad.size() - 4] &= ~8;
    }
    if (evex) add("reserved opmask", 0, addr, 6)[3] |= 1;
  }
}

void add_avx_mov_tests(std::vector<TestCase> &tests) {
  add_lane_move_tests(tests);
  add_element_tests(tests);
  add_extractps_tests(tests);
  add_vector_moves(tests);
  std::string cat = "AVX mov";

  std::vector<u8> adata(64, 0x42);
  auto vex_ld = [](int pp, u8 op, bool L) {
    Vex v; v.mm = 1; v.pp = pp; v.W = false; v.opcode = op;
    v.reg = 0; v.vvvv = 0; v.L = L;
    return v.encode_rm_mem();
  };
  auto add_vfault = [&](const std::string &name, std::vector<u8> code) {
    TestCase tc; tc.name = name; tc.category = cat;
    tc.code = std::move(code);
    tc.initial = {.rdi = DATA_ADDR + 1};
    tc.expect_fault = true; tc.expected_vector = 13;
    tc.init_data = adata;
    tests.push_back(std::move(tc));
  };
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
  auto add_vok_st = [&](const std::string &name, std::vector<u8> code) {
    ArchState init = {.rdi = DATA_ADDR + 1};
    init.xmm[0] = xmm_from_u64(0x1111111111111111, 0x2222222222222222);
    TestCase tc; tc.name = name; tc.category = cat;
    tc.code = std::move(code); tc.initial = init;
    tc.init_data = adata; tc.compare_data_len = 32;
    tests.push_back(std::move(tc));
  };
  auto add_vfault_st = [&](const std::string &name, std::vector<u8> code) {
    ArchState init = {.rdi = DATA_ADDR + 1};
    init.xmm[0] = xmm_from_u64(0x1111111111111111, 0x2222222222222222);
    TestCase tc; tc.name = name; tc.category = cat;
    tc.code = std::move(code); tc.initial = init;
    tc.expect_fault = true; tc.expected_vector = 13;
    tc.init_data = adata;
    tests.push_back(std::move(tc));
  };

  // =====================================================================
  // Packed FP moves
  // VMOVAPS: EVEX.NP.0F.W0 28 /r (load), 29 /r (store reg-reg)
  // VMOVAPD: EVEX.66.0F.W1 28 /r (load), 29 /r (store)
  // VMOVUPS: EVEX.NP.0F.W0 10 /r (load), 11 /r (store)
  // VMOVUPD: EVEX.66.0F.W1 10 /r (load), 11 /r (store)
  // =====================================================================
  {
    ArchState s = {};
    for (int i = 0; i < 8; i++) s.xmm[1].q[i] = 0x1111111111111111ULL * (i + 1);
    for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    struct { const char *name; int pp; bool W; u8 opcode; } moves[] = {
      {"VMOVAPS", 0, false, 0x28},
      {"VMOVAPD", 1, true,  0x28},
      {"VMOVUPS", 0, false, 0x10},
      {"VMOVUPD", 1, true,  0x10},
    };
    for (const auto &m : moves) {
      Evex e; e.mm = 1; e.pp = m.pp; e.W = m.W; e.opcode = m.opcode;
      e.reg = 0; e.vvvv = 0; e.rm = 1;
      add_evex_rr_tests(tests, cat, m.name, e, s, 0x2, m.W ? 0x55 : 0xAAAA);
      // The first unmapped page is aligned for every vector length.
      e.LL = 2;
      add_evex_page_tests(tests, cat, m.name, e, GUEST_MEM_SIZE, 0, 1);
    }

    // VEX misaligned memory tests for packed FP moves
    // VMOVAPS load: VEX.NP.0F 28 — aligned, must fault
    add_vfault("VMOVAPS xmm,[rdi] misaligned", vex_ld(0, 0x28, false));
    add_vfault("VMOVAPS ymm,[rdi] misaligned", vex_ld(0, 0x28, true));
    // VMOVAPD load: VEX.66.0F 28
    add_vfault("VMOVAPD xmm,[rdi] misaligned", vex_ld(1, 0x28, false));
    add_vfault("VMOVAPD ymm,[rdi] misaligned", vex_ld(1, 0x28, true));
    // VMOVAPS store: VEX.NP.0F 29
    add_vfault_st("VMOVAPS [rdi],xmm misaligned", vex_ld(0, 0x29, false));
    add_vfault_st("VMOVAPS [rdi],ymm misaligned", vex_ld(0, 0x29, true));
    // VMOVAPD store: VEX.66.0F 29
    add_vfault_st("VMOVAPD [rdi],xmm misaligned", vex_ld(1, 0x29, false));
    add_vfault_st("VMOVAPD [rdi],ymm misaligned", vex_ld(1, 0x29, true));
    // VMOVUPS load: VEX.NP.0F 10 — unaligned, must NOT fault
    add_vok("VMOVUPS xmm,[rdi] misaligned", vex_ld(0, 0x10, false));
    add_vok("VMOVUPS ymm,[rdi] misaligned", vex_ld(0, 0x10, true));
    // VMOVUPD load: VEX.66.0F 10
    add_vok("VMOVUPD xmm,[rdi] misaligned", vex_ld(1, 0x10, false));
    add_vok("VMOVUPD ymm,[rdi] misaligned", vex_ld(1, 0x10, true));
    // VMOVUPS store: VEX.NP.0F 11
    add_vok_st("VMOVUPS [rdi],xmm misaligned", vex_ld(0, 0x11, false));
    add_vok_st("VMOVUPS [rdi],ymm misaligned", vex_ld(0, 0x11, true));
    // VMOVUPD store: VEX.66.0F 11
    add_vok_st("VMOVUPD [rdi],xmm misaligned", vex_ld(1, 0x11, false));
    add_vok_st("VMOVUPD [rdi],ymm misaligned", vex_ld(1, 0x11, true));
    // VMOVSS load/store: VEX.F3.0F 10/11
    add_vok("VMOVSS xmm,[rdi] misaligned", vex_ld(2, 0x10, false));
    add_vok_st("VMOVSS [rdi],xmm misaligned", vex_ld(2, 0x11, false));
    // VMOVSD load/store: VEX.F2.0F 10/11
    add_vok("VMOVSD xmm,[rdi] misaligned", vex_ld(3, 0x10, false));
    add_vok_st("VMOVSD [rdi],xmm misaligned", vex_ld(3, 0x11, false));
    // VMOVNTPS store: VEX.NP.0F 2B — aligned
    add_vfault_st("VMOVNTPS [rdi],xmm misaligned", vex_ld(0, 0x2B, false));
    add_vfault_st("VMOVNTPS [rdi],ymm misaligned", vex_ld(0, 0x2B, true));
    // VMOVNTPD store: VEX.66.0F 2B
    add_vfault_st("VMOVNTPD [rdi],xmm misaligned", vex_ld(1, 0x2B, false));
    add_vfault_st("VMOVNTPD [rdi],ymm misaligned", vex_ld(1, 0x2B, true));
    // VMOVNTDQ store: VEX.66.0F E7
    add_vfault_st("VMOVNTDQ [rdi],xmm misaligned", vex_ld(1, 0xE7, false));
    add_vfault_st("VMOVNTDQ [rdi],ymm misaligned", vex_ld(1, 0xE7, true));
  }

  // =====================================================================
  // Integer moves
  // VMOVDQA32: EVEX.66.0F.W0 6F /r (load)
  // VMOVDQA64: EVEX.66.0F.W1 6F /r (load)
  // VMOVDQU8:  EVEX.F2.0F.W0 6F /r (load)
  // VMOVDQU16: EVEX.F2.0F.W1 6F /r (load)
  // VMOVDQU32: EVEX.F3.0F.W0 6F /r (load)
  // VMOVDQU64: EVEX.F3.0F.W1 6F /r (load)
  // =====================================================================
  {
    ArchState s = {};
    for (int i = 0; i < 8; i++) s.xmm[1].q[i] = 0xAAAABBBBCCCCDDDDULL + i;
    for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    struct { const char *name; int pp; bool W; u32 kmask; } imoves[] = {
      {"VMOVDQA32", 1, false, 0xAAAA},
      {"VMOVDQA64", 1, true,  0x55},
      {"VMOVDQU8",  3, false, 0xAAAAAAAA},
      {"VMOVDQU16", 3, true,  0x55555555},
      {"VMOVDQU32", 2, false, 0xAAAA},
      {"VMOVDQU64", 2, true,  0x55},
    };
    for (const auto &m : imoves) {
      Evex e; e.mm = 1; e.pp = m.pp; e.W = m.W; e.opcode = 0x6F;
      e.reg = 0; e.vvvv = 0; e.rm = 1;
      add_evex_rr_tests(tests, cat, m.name, e, s, 0x2, m.kmask);
      // 7F reverses the ModR/M fields. Both encodings must mask the same elements.
      e.opcode = 0x7F; e.reg = 1; e.rm = 0;
      add_evex_rr_tests(tests, cat, (std::string(m.name) + " 7F").c_str(), e, s, 0x2, m.kmask);
    }
    // VEX VMOVDQA load: VEX.66.0F 6F — aligned
    add_vfault("VMOVDQA xmm,[rdi] misaligned", vex_ld(1, 0x6F, false));
    add_vfault("VMOVDQA ymm,[rdi] misaligned", vex_ld(1, 0x6F, true));
    // VEX VMOVDQA store: VEX.66.0F 7F
    add_vfault_st("VMOVDQA [rdi],xmm misaligned", vex_ld(1, 0x7F, false));
    add_vfault_st("VMOVDQA [rdi],ymm misaligned", vex_ld(1, 0x7F, true));
    // VEX VMOVDQU load: VEX.F3.0F 6F — unaligned
    add_vok("VMOVDQU xmm,[rdi] misaligned", vex_ld(2, 0x6F, false));
    add_vok("VMOVDQU ymm,[rdi] misaligned", vex_ld(2, 0x6F, true));
    // VEX VMOVDQU store: VEX.F3.0F 7F
    add_vok_st("VMOVDQU [rdi],xmm misaligned", vex_ld(2, 0x7F, false));
    add_vok_st("VMOVDQU [rdi],ymm misaligned", vex_ld(2, 0x7F, true));
  }

  // =====================================================================
  // VMOVD: move dword between GPR and XMM
  // EVEX.66.0F.W0 6E /r (GPR→XMM), 7E /r (XMM→GPR)
  // VMOVQ: move qword
  // EVEX.66.0F.W1 6E /r (GPR→XMM), 7E /r (XMM→GPR)
  // =====================================================================
  {
    ArchState s = {};
    s.rax = 0xDEADBEEFCAFEBABE;
    s.xmm[0].q[0] = 0x1111111111111111;
    s.xmm[0].q[1] = 0x2222222222222222;

    // VMOVD xmm0, eax: reg=0(xmm0), rm=0(eax) — but modrm encodes GPR in rm
    // EVEX.66.0F.W0 6E /r: modrm=C0 (mod=11, reg=0, rm=0)
    Evex e; e.mm = 1; e.pp = 1; e.W = false; e.opcode = 0x6E;
    e.reg = 0; e.vvvv = 0; e.rm = 0;
    e.LL = 0; e.aaa = 0; e.z = false;
    tests.push_back({"VMOVD xmm0,eax", cat, e.encode_rr(), s, FL_ALL, 0x3, false});

    // VMOVQ xmm0, rax: EVEX.66.0F.W1 6E
    e.W = true;
    tests.push_back({"VMOVQ xmm0,rax", cat, e.encode_rr(), s, FL_ALL, 0x3, false});

    // VMOVD eax, xmm1: EVEX.66.0F.W0 7E /r (reg=xmm1, rm=eax)
    s.xmm[1] = xmm_from_u64(0x12345678ABCDEF01, 0);
    e.W = false; e.opcode = 0x7E; e.reg = 1; e.rm = 0;
    tests.push_back({"VMOVD eax,xmm1", cat, e.encode_rr(), with_gpr_inputs(s, {}), FL_ALL, 0, false});

    // VMOVQ rax, xmm1
    e.W = true;
    tests.push_back({"VMOVQ rax,xmm1", cat, e.encode_rr(), with_gpr_inputs(s, {}), FL_ALL, 0, false});
    // VEX VMOVD/VMOVQ memory — no alignment required
    add_vok("VMOVD xmm,[rdi] misaligned", vex_ld(1, 0x6E, false));
    add_vok("VMOVQ xmm,[rdi] (W1) misaligned", vex_ld(1, 0x6E, false)); // W set below
    {
      Vex v; v.mm = 1; v.pp = 1; v.W = true; v.opcode = 0x6E;
      v.reg = 0; v.vvvv = 0; v.L = false;
      add_vok("VMOVQ xmm,[rdi] (66.W1) misaligned", v.encode_rm_mem());
    }
    add_vok("VMOVQ xmm,[rdi] (F3) misaligned", vex_ld(2, 0x7E, false));
    add_vok_st("VMOVD [rdi],xmm misaligned", vex_ld(1, 0x7E, false));
    {
      Vex v; v.mm = 1; v.pp = 1; v.W = true; v.opcode = 0x7E;
      v.reg = 0; v.vvvv = 0; v.L = false;
      add_vok_st("VMOVQ [rdi],xmm (66.W1) misaligned", v.encode_rm_mem());
    }
    add_vok_st("VMOVQ [rdi],xmm (D6) misaligned", vex_ld(1, 0xD6, false));
    // VMOVQ xmm1, xmm2/m64, EVEX.128.F3.0F.W1 7E /r (SDM MOVQ): the low
    // quadword is copied and bits MAXVL-1:64 zeroed (the all-ones
    // background of the second run shows the zeroing).  Without an
    // opmask operand EVEX.aaa must be 0, and EVEX.vvvv 1111b: #UD.
    {
      ArchState q = {};
      q.xmm[1] = xmm_from_u64(0x0F1E2D3C4B5A6978ULL, 0x8796A5B4C3D2E1F0ULL);
      Evex e; e.mm = 1; e.pp = 2; e.W = true; e.opcode = 0x7E;
      e.reg = 0; e.vvvv = 0; e.rm = 1; e.LL = 0; e.aaa = 0; e.z = false;
      tests.push_back({"VMOVQ xmm0,xmm1 (EVEX F3 7E)", cat, e.encode_rr(), q, FL_ALL, 0x3, false});
      ArchState h = {};
      h.xmm[21] = xmm_from_u64(0x1122334455667788ULL, 0x99AABBCCDDEEFF00ULL);
      e.reg = 18; e.rm = 21;
      tests.push_back({"VMOVQ xmm18,xmm21 (EVEX F3 7E)", cat, e.encode_rr(), h, FL_ALL, 0, false});
      e.reg = 3; e.rm = 0;
      add_vok("VMOVQ xmm3,[rdi] (EVEX F3 7E) misaligned", e.encode_rm_mem());
      auto ud = [&](const std::string &name, std::vector<u8> code) {
        TestCase tc; tc.name = name; tc.category = cat; tc.code = std::move(code);
        tc.expect_fault = true; tc.expected_vector = 6;
        tests.push_back(std::move(tc));
      };
      e.reg = 0; e.rm = 1; e.aaa = 1;
      ud("VMOVQ xmm0,xmm1 {k1} (EVEX F3 7E, no opmask operand → #UD)", e.encode_rr());
      e.aaa = 0; e.vvvv = 5;
      ud("VMOVQ xmm0,xmm1 (EVEX F3 7E, vvvv != 1111b → #UD)", e.encode_rr());
    }
    // VEX VMOVLPS/LPD/HPS/HPD — no alignment
    {
      auto vex_vvvv = [](int pp, u8 op) {
        Vex v; v.mm = 1; v.pp = pp; v.W = false; v.opcode = op;
        v.reg = 0; v.vvvv = 1; v.L = false;
        return v.encode_rm_mem();
      };
      add_vok("VMOVLPS xmm,[rdi] misaligned", vex_vvvv(0, 0x12), {1});
      add_vok("VMOVLPD xmm,[rdi] misaligned", vex_vvvv(1, 0x12), {1});
      add_vok_st("VMOVLPS [rdi],xmm misaligned", vex_ld(0, 0x13, false));
      add_vok_st("VMOVLPD [rdi],xmm misaligned", vex_ld(1, 0x13, false));
      add_vok("VMOVHPS xmm,[rdi] misaligned", vex_vvvv(0, 0x16), {1});
      add_vok("VMOVHPD xmm,[rdi] misaligned", vex_vvvv(1, 0x16), {1});
      add_vok_st("VMOVHPS [rdi],xmm misaligned", vex_ld(0, 0x17, false));
      add_vok_st("VMOVHPD [rdi],xmm misaligned", vex_ld(1, 0x17, false));
    }
    // VEX VMOVSLDUP/VMOVDDUP/VMOVSHDUP — no alignment (VEX relaxed)
    add_vok("VMOVSLDUP xmm,[rdi] misaligned", vex_ld(2, 0x12, false));
    add_vok("VMOVSLDUP ymm,[rdi] misaligned", vex_ld(2, 0x12, true));
    add_vok("VMOVDDUP xmm,[rdi] misaligned", vex_ld(3, 0x12, false));
    add_vok("VMOVDDUP ymm,[rdi] misaligned", vex_ld(3, 0x12, true));
    add_vok("VMOVSHDUP xmm,[rdi] misaligned", vex_ld(2, 0x16, false));
    add_vok("VMOVSHDUP ymm,[rdi] misaligned", vex_ld(2, 0x16, true));
    // VEX VLDDQU: VEX.F2.0F F0 — no alignment
    add_vok("VLDDQU xmm,[rdi] misaligned", vex_ld(3, 0xF0, false));
    add_vok("VLDDQU ymm,[rdi] misaligned", vex_ld(3, 0xF0, true));
    // VEX VMOVNTDQA: VEX.66.0F38 2A — aligned
    {
      auto vex38 = [](int pp, u8 op, bool L) {
        Vex v; v.mm = 2; v.pp = pp; v.W = false; v.opcode = op;
        v.reg = 0; v.vvvv = 0; v.L = L;
        return v.encode_rm_mem();
      };
      add_vfault("VMOVNTDQA xmm,[rdi] misaligned", vex38(1, 0x2A, false));
      add_vfault("VMOVNTDQA ymm,[rdi] misaligned", vex38(1, 0x2A, true));
    }
  }

  // =====================================================================
  // VMOVW: move word between GPR/mem and XMM (AVX-512 FP16)
  // EVEX.66.MAP5.W0 6E /r (GPR→XMM)
  // EVEX.66.MAP5.W0 7E /r (XMM→GPR)
  // Note: MAP5 is mm=5, but our encoder only supports mm=1,2,3.
  // Skip for now — requires encoder extension for MAP5/MAP6.
  // =====================================================================

  // =====================================================================
  // VPEXTRB/W/D/Q: extract element to GPR
  // EVEX.66.0F3A.WIG 14 /r ib (VPEXTRB)
  // EVEX.66.0F3A.WIG 15 /r ib (VPEXTRW — 0F C5 is register only)
  // EVEX.66.0F3A.W0 16 /r ib (VPEXTRD)
  // EVEX.66.0F3A.W1 16 /r ib (VPEXTRQ)
  // =====================================================================
  {
    ArchState s = {};
    s.xmm[1] = xmm_from_u64(0x0807060504030201, 0x100F0E0D0C0B0A09);

    // VPEXTRB eax, xmm1, 5: extract byte 5
    Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = 0x14;
    e.reg = 1; e.vvvv = 0; e.rm = 0;  // reg=src(xmm1), rm=dst(eax)
    e.LL = 0; e.aaa = 0; e.z = false;
    tests.push_back({"VPEXTRB eax,xmm1,5", cat, e.encode_rr_imm(5), s, FL_ALL, 0, false});

    // VPEXTRD eax, xmm1, 2
    e.opcode = 0x16; e.W = false;
    tests.push_back({"VPEXTRD eax,xmm1,2", cat, e.encode_rr_imm(2), s, FL_ALL, 0, false});
    // VEX VPEXTRD store to memory — no alignment
    { Vex v; v.mm = 3; v.pp = 1; v.W = false; v.opcode = 0x16;
      v.reg = 0; v.vvvv = 0; v.L = false;
      auto c = v.encode_rm_mem(); c.push_back(0);
      add_vok_st("VPEXTRD [rdi],xmm,0 misaligned", std::move(c)); }

    // VPEXTRQ rax, xmm1, 1
    e.W = true;
    tests.push_back({"VPEXTRQ rax,xmm1,1", cat, e.encode_rr_imm(1), s, FL_ALL, 0, false});
    // VEX VPEXTRQ store to memory — no alignment
    { Vex v; v.mm = 3; v.pp = 1; v.W = true; v.opcode = 0x16;
      v.reg = 0; v.vvvv = 0; v.L = false;
      auto c = v.encode_rm_mem(); c.push_back(0);
      add_vok_st("VPEXTRQ [rdi],xmm,0 misaligned", std::move(c)); }
  }

  // =====================================================================
  // VPINSRB/W/D/Q: insert element from GPR
  // EVEX.66.0F3A.WIG 20 /r ib (VPINSRB)
  // EVEX.66.0F.WIG C4 /r ib (VPINSRW)
  // EVEX.66.0F3A.W0 22 /r ib (VPINSRD)
  // EVEX.66.0F3A.W1 22 /r ib (VPINSRQ)
  // =====================================================================
  {
    ArchState s = {};
    s.xmm[1] = xmm_from_u64(0xAAAAAAAAAAAAAAAA, 0xBBBBBBBBBBBBBBBB);
    s.rax = 0x42;

    // VPINSRD xmm0, xmm1, eax, 2: insert eax into dword position 2
    Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = 0x22;
    e.reg = 0; e.vvvv = 1; e.rm = 0;  // rm=eax(GPR)
    e.LL = 0; e.aaa = 0; e.z = false;
    tests.push_back({"VPINSRD xmm0,xmm1,eax,2", cat, e.encode_rr_imm(2), s, FL_ALL, 0x3, false});
    // VEX VPINSRD from memory — no alignment
    { Vex v; v.mm = 3; v.pp = 1; v.W = false; v.opcode = 0x22;
      v.reg = 0; v.vvvv = 1; v.L = false;
      auto c = v.encode_rm_mem(); c.push_back(0);
      add_vok("VPINSRD xmm,[rdi],0 misaligned", std::move(c), {1}); }

    // VPINSRQ xmm0, xmm1, rax, 1
    e.W = true;
    tests.push_back({"VPINSRQ xmm0,xmm1,rax,1", cat, e.encode_rr_imm(1), s, FL_ALL, 0x3, false});
    // VEX VPINSRQ from memory — no alignment
    { Vex v; v.mm = 3; v.pp = 1; v.W = true; v.opcode = 0x22;
      v.reg = 0; v.vvvv = 1; v.L = false;
      auto c = v.encode_rm_mem(); c.push_back(0);
      add_vok("VPINSRQ xmm,[rdi],0 misaligned", std::move(c), {1}); }

    // VPINSRB xmm0, xmm1, eax, 7
    e.opcode = 0x20; e.W = false;
    tests.push_back({"VPINSRB xmm0,xmm1,eax,7", cat, e.encode_rr_imm(7), s, FL_ALL, 0x3, false});

    // VPINSRW xmm0, xmm1, eax, 3: EVEX.66.0F.WIG C4 /r ib
    Evex ew; ew.mm = 1; ew.pp = 1; ew.W = false; ew.opcode = 0xC4;
    ew.reg = 0; ew.vvvv = 1; ew.rm = 0;
    ew.LL = 0; ew.aaa = 0; ew.z = false;
    tests.push_back({"VPINSRW xmm0,xmm1,eax,3", cat, ew.encode_rr_imm(3), s, FL_ALL, 0x3, false});
  }

  // =====================================================================
  // EVEX stores and extracts:
  //   VMOVLPS/VMOVLPD m64, xmm   EVEX.LLIG.0F.W0 13 / EVEX.LLIG.66.0F.W1 13
  //   VMOVHPS/VMOVHPD m64, xmm   EVEX.LLIG.0F.W0 17 / EVEX.LLIG.66.0F.W1 17
  //   VMOVNTPS/VMOVNTPD m, v     EVEX.0F.W0 2B / EVEX.66.0F.W1 2B (aligned)
  //   VMOVNTDQ m, v              EVEX.66.0F.W0 E7 (aligned)
  //   VMOVQ xmm/m64, xmm         EVEX.128.66.0F.W1 D6
  //   VMOVNTDQA v, m             EVEX.66.0F38.W0 2A (aligned load)
  //   VPEXTRW r32, xmm, imm8     EVEX.128.66.0F.WIG C5
  //   VPEXTRW r32/m16, xmm, imm8 EVEX.128.66.0F3A.WIG 15
  //   VEXTRACTPS r32/m32, xmm, imm8  EVEX.128.66.0F3A.WIG 17
  // A store compares a 128-byte window, so a store of the wrong width shows
  // up whether it is too short or too long.
  // =====================================================================
  {
    ArchState src = {.rdi = DATA_ADDR};
    for (int i = 0; i < 64; i++) ((u8 *)src.xmm[1].q)[i] = 0x40 + i;
    ArchState reg_only = with_vector_inputs(src, 0x2);
    reg_only.rdi = initial_register_fill;
    std::vector<u8> fill(128, 0xCC);

    auto add_store = [&](const std::string &name, std::vector<u8> code) {
      TestCase tc; tc.name = name; tc.category = cat;
      tc.code = std::move(code);
      tc.initial = with_vector_inputs(src, 0x2);
      tc.init_data = fill; tc.compare_data_len = 128;
      tests.push_back(std::move(tc));
    };
    auto add_store_fault = [&](const std::string &name, std::vector<u8> code) {
      TestCase tc; tc.name = name; tc.category = cat;
      tc.code = std::move(code);
      tc.initial = with_vector_inputs(src, 0x2);
      tc.initial.rdi = DATA_ADDR + 1;
      tc.expect_fault = true; tc.expected_vector = 13;
      tc.init_data = fill;
      tests.push_back(std::move(tc));
    };
    const char *vl_name[] = {"xmm", "ymm", "zmm"};

    auto add_ud = [&](const std::string &name, std::vector<u8> code) {
      TestCase tc; tc.name = name; tc.category = cat;
      tc.code = std::move(code);
      tc.initial = with_vector_inputs(src, 0x2);
      tc.expect_fault = true; tc.expected_vector = 6;
      tc.init_data = fill;
      tests.push_back(std::move(tc));
    };

    // VMOVLPS / VMOVLPD / VMOVHPS / VMOVHPD stores are EVEX.128 only; the
    // SDM (MOVLPS, MOVHPS) makes EVEX.L'L = 1 #UD.
    for (int hi = 0; hi <= 1; hi++) {
      Evex e; e.mm = 1; e.opcode = hi ? 0x17 : 0x13; e.reg = 1;
      std::string ps = hi ? "VMOVHPS" : "VMOVLPS", pd = hi ? "VMOVHPD" : "VMOVLPD";
      e.pp = 0; e.W = false;
      e.LL = 0; add_store(ps + " [rdi],xmm1", e.encode_mr_mem());
      e.LL = 1; add_ud(ps + " [rdi],xmm1 with L'L=1 #UD", e.encode_mr_mem());
      e.pp = 1; e.W = true;
      e.LL = 0; add_store(pd + " [rdi],xmm1", e.encode_mr_mem());
      e.LL = 1; add_ud(pd + " [rdi],xmm1 with L'L=1 #UD", e.encode_mr_mem());
    }

    // The EVEX aligned moves share the alignment rule of the non-temporal
    // stores: VMOVAPS/VMOVAPD (28/29) and VMOVDQA32/64 (66 0F 6F/7F).  k1
    // selects every element, so that the moves under it (the EVEX.aaa
    // variants) fault as well; the masked-off ones follow.
    {
      struct { const char *name; int pp; bool W; u8 load, store; } al[] = {
        {"VMOVAPS", 0, false, 0x28, 0x29},
        {"VMOVAPD", 1, true,  0x28, 0x29},
        {"VMOVDQA32", 1, false, 0x6F, 0x7F},
        {"VMOVDQA64", 1, true,  0x6F, 0x7F},
      };
      for (auto &a : al) {
        for (int ll = 0; ll <= 2; ll++) {
          Evex e; e.mm = 1; e.pp = a.pp; e.W = a.W; e.LL = ll;
          e.opcode = a.store; e.reg = 1;
          add_store_fault(std::format("EVEX {} [rdi+1],{}1 misaligned", a.name, vl_name[ll]), e.encode_mr_mem());
          tests.back().initial.kregs[1] = ~u64(0);
          e.opcode = a.load; e.reg = 0;
          TestCase f; f.category = cat;
          f.name = std::format("EVEX {} {}0,[rdi+1] misaligned", a.name, vl_name[ll]);
          f.code = e.encode_rm_mem();
          f.initial = {.rdi = DATA_ADDR + 1};
          f.initial.kregs[1] = ~u64(0);
          f.expect_fault = true; f.expected_vector = 13;
          f.init_data = fill;
          tests.push_back(std::move(f));
        }
      }
      // No active element means no alignment check. Contrast a mask
      // outside VL with one selecting only the last element, which still
      // requires full-vector alignment on both AMD and Intel.
      for (auto &a : al) {
        for (int ll = 0; ll <= 2; ll++) {
          Evex e; e.mm = 1; e.pp = a.pp; e.W = a.W; e.LL = ll; e.aaa = 1;
          for (bool store : {false, true}) {
            e.opcode = store ? a.store : a.load; e.reg = store ? 1 : 0;
            TestCase f; f.category = cat;
            std::string move = store ? std::format("misaligned EVEX {} [rdi+1]{{k1}},{}1", a.name, vl_name[ll])
                                     : std::format("misaligned EVEX {} {}0{{k1}},[rdi+1]", a.name, vl_name[ll]);
            f.code = store ? e.encode_mr_mem() : e.encode_rm_mem();
            f.initial = with_vector_inputs(src, 0x2);
            f.initial.rdi = DATA_ADDR + 1;
            f.init_data = fill;
            f.name = "Masked-off " + move;
            f.initial.kregs[1] = 0xFFFFFFFFFFFF0000ULL;
            tests.push_back(f);

            int lanes = (128 << ll) / (a.W ? 64 : 32);
            f.name = "First unused bit " + move;
            f.initial.kregs[1] = u64(1) << lanes;
            tests.push_back(f);

            f.name = "Last lane enabled " + move;
            f.initial.kregs[1] = u64(1) << (lanes - 1);
            f.expect_fault = true; f.expected_vector = 13;
            tests.push_back(std::move(f));
          }
        }
      }
    }

    // Non-temporal stores at every vector length, plus the alignment #GP.
    struct { const char *name; int mm; int pp; bool W; u8 opcode; } nt[] = {
      {"VMOVNTPS", 1, 0, false, 0x2B},
      {"VMOVNTPD", 1, 1, true,  0x2B},
      {"VMOVNTDQ", 1, 1, false, 0xE7},
    };
    for (auto &n : nt) {
      Evex e; e.mm = n.mm; e.pp = n.pp; e.W = n.W; e.opcode = n.opcode; e.reg = 1;
      for (int ll = 0; ll <= 2; ll++) {
        e.LL = ll;
        add_store(std::string(n.name) + " [rdi]," + vl_name[ll] + "1", e.encode_mr_mem());
        add_store_fault(std::string(n.name) + " [rdi+1]," + vl_name[ll] + "1 misaligned", e.encode_mr_mem());
      }
    }

    // VMOVQ xmm/m64, xmm: register form zero-extends into xmm0.
    {
      Evex e; e.mm = 1; e.pp = 1; e.W = true; e.opcode = 0xD6; e.reg = 1; e.rm = 0; e.LL = 0;
      tests.push_back({"VMOVQ xmm0,xmm1 (D6)", cat, e.encode_rr(), reg_only, FL_ALL, 0, false});
      add_store("VMOVQ [rdi],xmm1 (D6)", e.encode_mr_mem());
    }

    // VMOVNTDQA load from an aligned address; misaligned is #GP(0).
    {
      std::vector<u8> data(64);
      for (int i = 0; i < 64; i++) data[i] = 0x80 + i;
      Evex e; e.mm = 2; e.pp = 1; e.W = false; e.opcode = 0x2A; e.reg = 0;
      for (int ll = 0; ll <= 2; ll++) {
        e.LL = ll;
        TestCase tc; tc.category = cat;
        tc.name = std::string("VMOVNTDQA ") + vl_name[ll] + "0,[rdi]";
        tc.code = e.encode_rm_mem();
        tc.initial = {.rdi = DATA_ADDR};
        tc.init_data = data;
        tests.push_back(std::move(tc));
        TestCase f; f.category = cat;
        f.name = std::string("VMOVNTDQA ") + vl_name[ll] + "0,[rdi+1] misaligned";
        f.code = e.encode_rm_mem();
        f.initial = {.rdi = DATA_ADDR + 1};
        f.expect_fault = true; f.expected_vector = 13;
        f.init_data = data;
        tests.push_back(std::move(f));
      }
    }

    // VPEXTRW r32, xmm1, imm8 (0F C5): only imm8[2:0] selects the word.
    {
      Evex e; e.mm = 1; e.pp = 1; e.W = false; e.opcode = 0xC5; e.rm = 1; e.LL = 0;
      for (int gpr : {0, 9}) {
        e.reg = gpr;
        for (u8 imm : {0, 3, 7, 9}) {
          tests.push_back({std::format("VPEXTRW {},xmm1,{} (C5)", gpr ? "r9d" : "eax", imm),
                           cat, e.encode_rr_imm(imm), reg_only, FL_ALL, 0, false});
        }
      }
      // EVEX.R'̄ = 0 would name a GPR above R15: #UD in 64-bit mode (SDM
      // Vol.2A Table 2-41, "EVEX.R' | ModRM.reg encodes k-reg or GPR | If
      // 0"; APM Vol.4 §3.2.4, "EVEX.R' == 0 | When ModR/M.reg specifies a K
      // register or a General Purpose Register | #UD").
      e.reg = 16;
      TestCase tc; tc.name = "VPEXTRW eax,xmm1,3 (C5) EVEX.R'̄=0 #UD"; tc.category = cat;
      tc.code = e.encode_rr_imm(3); tc.initial = reg_only;
      tc.expect_fault = true; tc.expected_vector = 6;
      tests.push_back(std::move(tc));
    }

    // VPEXTRW r32/m16, xmm1, imm8 (0F3A 15) and VEXTRACTPS r32/m32, xmm1, imm8.
    {
      Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = 0x15; e.reg = 1; e.LL = 0;
      for (int gpr : {0, 9}) {
        e.rm = gpr;
        for (u8 imm : {1, 6, 8}) {
          tests.push_back({std::format("VPEXTRW {},xmm1,{} (3A 15)", gpr ? "r9d" : "eax", imm),
                           cat, e.encode_rr_imm(imm), reg_only, FL_ALL, 0, false});
        }
      }
      for (u8 imm : {0, 5})
        add_store(std::format("VPEXTRW [rdi],xmm1,{}", imm), e.encode_rm_mem_imm(imm));

      e.opcode = 0x17;
      for (int gpr : {0, 9}) {
        e.rm = gpr;
        for (u8 imm : {0, 2, 3, 5}) {
          tests.push_back({std::format("VEXTRACTPS {},xmm1,{}", gpr ? "r9d" : "eax", imm),
                           cat, e.encode_rr_imm(imm), reg_only, FL_ALL, 0, false});
        }
      }
      for (u8 imm : {1, 3})
        add_store(std::format("VEXTRACTPS [rdi],xmm1,{}", imm), e.encode_rm_mem_imm(imm));
    }
  }
}
