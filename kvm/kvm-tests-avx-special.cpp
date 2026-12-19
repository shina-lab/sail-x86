#include "kvm-avx-encoder.h"
#include "ne-convert.h"
#include "vex-sha-sm.h"
#include "packed-dot.h"
#include <cpuid.h>

// Register forms reuse the r/m input as the destination. Memory forms
// have distinct bytes throughout the operand, including across lanes.
static void add_aes_operand_tests(std::vector<TestCase> &tests) {
  struct Op { const char *name; u8 map, opcode; bool round; };
  constexpr Op ops[] = {
    {"AESENC", 2, 0xDC, true}, {"AESENCLAST", 2, 0xDD, true},
    {"AESDEC", 2, 0xDE, true}, {"AESDECLAST", 2, 0xDF, true},
    {"AESIMC", 2, 0xDB, false}, {"AESKEYGENASSIST", 3, 0xDF, false},
  };
  enum Encoding { Legacy, VEX, EVEX };
  for (auto op : ops) {
    auto check = [&](Encoding enc, int bytes, std::vector<u8> rr, std::vector<u8> mem) {
      if (op.map == 3) {
        rr.push_back(0xA5);
        mem.push_back(0xA5);
      }
      const char *kind = enc == Legacy ? "legacy" : enc == VEX ? "VEX" : "EVEX";
      for (bool compat : {false, true}) {
        auto name = std::format("{}{} {}.{} mode{} ", enc == Legacy ? "" : "V",
                                op.name, kind, 8 * bytes, compat ? 32 : 64);
        ArchState init;
        if (op.round)
          for (int i = 0; i < bytes; i++)
            init.xmm[enc == Legacy ? 0 : 1].set<u8>(i, 0xC3 - 3 * i);

        TestCase reg = {name + "dst = r/m", "AES operands", rr, init};
        reg.compat_mode = compat;
        if (enc != Legacy || !op.round)
          for (int i = 0; i < bytes; i++)
            reg.initial.xmm[0].set<u8>(i, 0x43 + i);
        tests.push_back(std::move(reg));

        auto memory = [&](const char *label, u64 addr, int fault = -1) {
          TestCase tc = {name + label, "AES operands", mem, init};
          tc.compat_mode = compat;
          tc.initial.rdi = addr;
          tc.enable_paging = true;
          tc.expect_fault = fault >= 0;
          tc.expected_vector = fault;
          for (int i = 0; i <= bytes; i++) tc.init_data.push_back(0x43 + i);
          tests.push_back(std::move(tc));
        };
        memory("data", DATA_ADDR + (enc != Legacy));
        if (enc == Legacy) {
          memory("misaligned", DATA_ADDR + 1, 13);
          if (host_mxcsr_mask() & (1u << 17)) {
            memory("misaligned with MXCSR.MM", DATA_ADDR + 1);
            tests.back().initial.mxcsr |= 1u << 17;
          }
        }
        // No fault suppression. Leave just the last byte unmapped for
        // VEX and EVEX, and use an aligned unmapped address for legacy.
        memory("ends at page boundary", GUEST_MEM_SIZE - bytes);
        memory("unmapped", enc == Legacy ? GUEST_MEM_SIZE : GUEST_MEM_SIZE - bytes + 1, 14);
      }
      if (enc != Legacy) {
        TestCase tc = {std::format("V{} {}.{} disabled", op.name, kind, 8 * bytes),
                       "AES operands", mem, {.rdi = GUEST_MEM_SIZE}};
        tc.xcr0_override = enc == VEX ? 3 : 7;
        tc.enable_paging = true;
        tc.expect_fault = true;
        tc.expected_vector = 6;
        tests.push_back(std::move(tc));
      }
    };

    if (host_has(feature::AESNI)) {
      u8 escape = op.map == 2 ? 0x38 : 0x3A;
      check(Legacy, 16, {0x66, 0x0F, escape, op.opcode, 0xC0},
                        {0x66, 0x0F, escape, op.opcode, 0x07});
    }
    if (host_has(feature::AVX)) {
      Vex v;
      v.mm = op.map; v.pp = 1; v.opcode = op.opcode; v.vvvv = op.round;
      if (host_has(feature::AESNI))
        check(VEX, 16, v.encode_rr(), v.encode_rm_mem());
      if (op.round && host_has(feature::VAES)) {
        v.L = true;
        check(VEX, 32, v.encode_rr(), v.encode_rm_mem());
      }
    }
    if (op.round) {
      Evex e;
      e.mm = op.map; e.pp = 1; e.opcode = op.opcode; e.vvvv = 1;
      for (e.LL = 0; e.LL <= 2; e.LL++)
        check(EVEX, 16 << e.LL, e.encode_rr(), e.encode_rm_mem());
    }
  }
}

// The affine instructions are E4NF and still access the full operand
// with an empty writemask. Only the multiply suppresses faults by byte.
static void add_gfni_page_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) for (int ll = 0; ll < 3; ++ll) {
    int bytes = 16 << ll;
    auto check = [&](Evex e, const char *name, int mapped, u64 mask, bool fault) {
      TestCase tc;
      tc.category = "GFNI pages";
      tc.name = std::format("{} EVEX.{} {}{} mapped={} k1={:#x}", compat ? 32 : 64,
                            bytes * 8, name, e.b ? " broadcast" : "", mapped, mask);
      tc.compat_mode = compat;
      tc.code = e.mm == 2 ? e.encode_rm_mem() : e.encode_rm_mem_imm(0xE7);
      tc.initial.rdi = GUEST_MEM_SIZE - mapped;
      tc.initial.kregs[1] = mask;
      for (int i = 0; i < bytes; ++i) tc.initial.xmm[1].set<u8>(i, 0xF1 - i);
      tc.enable_paging = true;
      tc.expect_fault = fault;
      if (fault) tc.expected_vector = 14;
      tests.push_back(std::move(tc));
    };

    Evex mul{.mm = 2, .pp = 1, .LL = ll, .aaa = 1, .z = true, .vvvv = 1, .opcode = 0xCF};
    check(mul, "vgf2p8mulb", 0, 0, false);
    check(mul, "vgf2p8mulb", 1, 1, false);
    check(mul, "vgf2p8mulb", 1, 3, true);
    u64 top = 1ULL << (bytes - 1);
    check(mul, "vgf2p8mulb", bytes - 1, top - 1, false);
    check(mul, "vgf2p8mulb", bytes - 1, top, true);

    for (u8 op : {0xCE, 0xCF}) for (bool b : {false, true}) {
      Evex e{.mm = 3, .pp = 1, .W = true, .LL = ll, .aaa = 1, .z = true,
             .b = b, .vvvv = 1, .opcode = op};
      const char *name = op == 0xCE ? "vgf2p8affineqb" : "vgf2p8affineinvqb";
      check(e, name, b ? 8 : bytes, top, false);
      check(e, name, (b ? 8 : bytes) - 1, 0, true);
    }
  }
}

static void add_gfni_operand_tests(std::vector<TestCase> &tests) {
  // SDM Table 3-52. With the identity matrix and imm8 = 0 each
  // output byte is just the table entry, including F1h -> 23h.
  if (host_has(feature::GFNI)) {
    for (int first = 0; first < 256; first += 16) {
      TestCase tc{std::format("gf2p8affineinvqb identity {:#x}", first),
                  "GFNI operands", {0x66, 0x0F, 0x3A, 0xCF, 0xC2, 0}};
      for (int i = 0; i < 16; ++i) tc.initial.xmm[0].set<u8>(i, first + i);
      tc.initial.xmm[2].lo = tc.initial.xmm[2].hi = 0x0102040810204080;
      tests.push_back(std::move(tc));
    }
  }

  struct Op { const char *name; u8 map, opcode; };
  constexpr Op ops[] = {{"gf2p8mulb", 2, 0xCF}, {"gf2p8affineqb", 3, 0xCE},
                        {"gf2p8affineinvqb", 3, 0xCF}};
  enum Encoding { Legacy, VEX, EVEX };
  for (Op op : ops) for (bool compat : {false, true}) {
    bool affine = op.map == 3;
    auto form = [&](Encoding enc, int bytes, std::vector<u8> code) {
      const char *kind = enc == Legacy ? "legacy" : enc == VEX ? "VEX" : "EVEX";
      auto name = std::format("{} {}.{} {} ", compat ? 32 : 64, kind, bytes * 8, op.name);
      TestCase base{name, "GFNI operands", code};
      base.compat_mode = compat;
      base.initial.mxcsr = 0x1F95;
      for (int i = 0; i < bytes; ++i)
        base.initial.xmm[enc == Legacy ? 0 : 1].set<u8>(i, 0xF1 - 7 * i);
      auto emit = [&](TestCase tc, const char *label, int fault = -1) {
        tc.name += label;
        if (affine) tc.code.push_back(0xA9);
        tc.expected_vector = fault;
        tc.expect_fault = fault >= 0;
        tests.push_back(std::move(tc));
      };
      TestCase reg = base;
      for (int i = 0; i < bytes; ++i) reg.initial.xmm[2].set<u8>(i, 0x69 + 13 * i);
      emit(reg, "register");
      if (enc == Legacy) {
        TestCase alias = base;
        alias.code.back() = 0xC0;
        emit(alias, "same register");
      } else {
        reg.code.back() = 0xD2; // write register 2 after reading it
        if (enc == EVEX) {
          reg.code[3] |= 1;
          reg.initial.kregs[1] = 0x8201A4C253619875;
          emit(reg, "merge into second source");
          reg.code[3] |= 0x80;
        }
        emit(reg, "overwrite second source");
      }
      TestCase mem = base;
      mem.code.back() = 7;
      mem.initial.rdi = DATA_ADDR;
      for (int i = 0; i <= bytes; ++i) mem.init_data.push_back(0x97 - 3 * i);
      emit(mem, "memory");
      if (enc == EVEX && affine) {
        TestCase bc = mem;
        bc.code[3] |= 0x10;
        emit(bc, "qword broadcast");
      }
      ++mem.initial.rdi;
      emit(mem, "misaligned", enc == Legacy ? 13 : -1);
      if (enc == Legacy && (host_mxcsr_mask() & (1u << 17))) {
        mem.initial.mxcsr |= 1u << 17;
        emit(mem, "misaligned with MXCSR.MM");
      }
      mem.init_data.clear();
      mem.enable_paging = true;
      mem.initial.rdi = GUEST_MEM_SIZE - bytes;
      emit(mem, "page end");
      mem.initial.rdi += enc == Legacy ? bytes : 1;
      emit(mem, "page fault", 14);
    };
    if (host_has(feature::GFNI)) {
      form(Legacy, 16, {0x66, 0x0F, u8(affine ? 0x3A : 0x38), op.opcode, 0xC2});
      if (host_has(feature::AVX)) for (bool wide : {false, true}) {
        Vex v{.mm = op.map, .pp = 1, .W = affine, .L = wide, .vvvv = 1, .rm = 2, .opcode = op.opcode};
        form(VEX, wide ? 32 : 16, v.encode_rr());
      }
    }
    for (int ll = 0; ll < 3; ++ll) {
      Evex e{.mm = op.map, .pp = 1, .W = affine, .LL = ll, .vvvv = 1, .rm = 2, .opcode = op.opcode};
      form(EVEX, 16 << ll, e.encode_rr());
    }
  }
}

// SDM Vol. 2C pp. 5-32–33 and 5-38–39. The two-source conversion
// concatenates two whole vectors and has no memory fault suppression.
static void add_bf16_conversion_tests(std::vector<TestCase> &tests) {
  constexpr u32 values[] = {
      0x3F807FFF, 0x3F808000, 0x3F818000, 0xBF808001, // ties and neighbors
      0x007FFFFF, 0x80000001, 0x00800000, 0x80000000, // flush, normal and -0
      0x7F7FFFFF, 0xFF7F8000, 0x7F800000, 0xFF800000, // overflow and infinities
      0x7F800001, 0xFFA12345, 0x7FCABCDE, 0xFFFFFFFF, // signaling and quiet NaNs
  };
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, ArchState s, int fault = -1) {
      tests.push_back({.name = std::format("{} {}", compat ? 32 : 64, name),
                       .category = "BF16 conversions", .code = std::move(code), .initial = s,
                       .expect_fault = fault >= 0, .expected_vector = fault,
                       .compat_mode = compat, .enable_paging = true});
    };
    // The model does not enumerate AVX_NE_CONVERT. Check #UD before
    // the memory access on hosts without CPUID.7.1:EDX[5].
    if (!host_has(7, 1, CPUID_EDX, 5)) {
      for (auto op : ne_convert_forms) for (bool wide : {false, true}) {
        Vex v{.mm = 2, .pp = op.pp, .L = wide, .rm = 2, .opcode = op.opcode};
        auto name = std::format("{} VEX.{}", op.name, wide ? 256 : 128);
        add(name + " mem", v.encode_rm_mem(), {.rdi = GUEST_MEM_SIZE}, 6);
        if (op.opcode == 0x72) add(name + " reg", v.encode_rr(), {}, 6);
      }
    }

    for (int ll : {0, 1, 2}) for (bool pair : {false, true}) {
      int bytes = 16 << ll;
      int n = bytes / 4;
      Evex e{.mm = 2, .pp = pair ? 3 : 2, .LL = ll, .vvvv = pair ? 1 : 0, .rm = 2, .opcode = 0x72};
      auto name = std::format("vcvtne{}ps2bf16 EVEX.{} ", pair ? "2" : "", bytes * 8);
      ArchState s;
      // Unmask all exceptions. Keep sticky bits set and vary RC while
      // presenting each special value at every supported vector length.
      for (int rc = 0; rc < 4; ++rc) {
        s.mxcsr = (rc << 13) | 0x12;
        for (int i = 0; i < 16; ++i) {
          s.xmm[1].set<u32>(i, values[(rc * 4 + i + 5) % 16]);
          s.xmm[2].set<u32>(i, values[(rc * 4 + i) % 16]);
        }
        add(name + "RC=" + std::to_string(rc), e.encode_rr(), s);
      }
      e.aaa = 1;
      s.kregs[1] = 0x9A65A59A;
      for (int alias : {1, 2}) {
        auto reg = e;
        reg.reg = alias;
        reg.z = alias == 1;
        add(name + "dst=" + std::to_string(alias), reg.encode_rr(), s);
      }
      for (bool b : {false, true}) {
        e.b = b;
        auto tag = name + (b ? "broadcast " : "memory ");
        int size = b ? 4 : bytes;
        // A compressed disp8 of one scales by the complete source
        // size (four bytes for broadcast), even for narrowing.
        auto code = e.encode_rm_mem();
        code.back() |= 0x40;
        code.push_back(1);
        s.rdi = DATA_ADDR + 1 - size;
        add(tag + "disp8", code, s);
        tests.back().init_data.resize(1 + size);
        memcpy(tests.back().init_data.data() + 1, values, size);

        auto page = [&](u64 mask, int mapped, bool fault) {
          s.kregs[1] = mask;
          s.rdi = GUEST_MEM_SIZE - mapped;
          add(std::format("{}k1={:#x} mapped={}", tag, mask, mapped),
              e.encode_rm_mem(), s, fault ? 14 : -1);
        };
        page(0, 0, pair);
        page(1ULL << n, 0, pair); // only the register half or no active bit
        page(1, 4, pair && !b);
        page(1, 3, true);
        page(1ULL << (n - 1), size, false);
        page(1ULL << (n - 1), size - 1, true);
        s.kregs[1] = 0x9A65A59A;
      }
      e.b = false;
      s.rdi = GUEST_MEM_SIZE;
      auto invalid = e;
      invalid.W = true;
      add(name + "W1", invalid.encode_rm_mem(), s, 6);
      invalid = e;
      invalid.b = true;
      // Zen 4 ignores b on these register forms. Intel rejects it.
      add(name + "register b=1", invalid.encode_rr(), s, amd_host() ? -1 : 6);
      if (!pair) {
        invalid = e;
        invalid.vvvv = 1;
        add(name + "reserved vvvv", invalid.encode_rm_mem(), s, 6);
      }
      add(name + "opmask state disabled", e.encode_rm_mem(), s, 6);
      tests.back().xcr0_override = 7;
    }
  }
}

// SDM pp. 5-154, 5-160, 5-164–179. Exercise each memory footprint
// with the same operands in compatibility mode and in 64-bit code.
static void add_vector_operand_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) {
    auto run = [&](std::string label, std::vector<u8> code, u64 addr = 0,
                   u64 mask = 0, int fault = -1, bool store = false) {
      TestCase t{std::format("{} {}", compat ? 32 : 64, label), "Vector operands", code};
      t.compat_mode = compat;
      t.initial.mxcsr = 0x4004; // upward, traps enabled, sticky ZE
      t.initial.kregs[1] = mask;
      for (int i = 0; i < 64; ++i) {
        t.initial.xmm[1].set<u8>(i, i * 71 + 0xf8);
        t.initial.xmm[2].set<u8>(i, i * 29 + 0x17);
      }
      if (code[0] == 0x62 && code[4] == 0x52) { // VDPBF16PS
        // Each NaN priority level competes with a lower-priority NaN.
        const u32 a[] = {0x7fc17f83, 0x7fc13f80, 0x7fc13f80, 0x3f803f80,
                         0x3f803f80, 0x3f80cb80, 0x00010001, 0x00800080};
        const u32 b[] = {0xffc2ff85, 0xffc2ff85, 0xffc23f80, 0xffc23f80,
                         0x3f803f80, 0x3f803f80, 0x7f7f7f7f, 0x3f003f00};
        for (int i = 0; i < 16; ++i) {
          t.initial.xmm[0].set<u32>(i, i % 8 < 5 ? 0x7fc12345 : i % 8 == 5 ? 0x4b800000 : 0);
          t.initial.xmm[1].set<u32>(i, a[i % 8]);
          t.initial.xmm[2].set<u32>(i, b[i % 8]);
        }
      }
      if (addr) {
        t.initial.rdi = addr;
        t.enable_paging = true;
        t.init_data.assign(64, 0xa5);
        if (!store) memcpy(t.init_data.data(), t.initial.xmm[2].q, 64);
      }
      t.expect_fault = fault >= 0;
      t.expected_vector = fault;
      tests.push_back(std::move(t));
    };
    auto disp8 = [&](int n, bool immediate) {
      auto &t = tests.back();
      t.name += " disp8";
      t.initial.rdi -= n;
      auto it = t.code.end() - int(immediate);
      it[-1] |= 0x40;
      t.code.insert(it, 1);
    };

    for (int ll : {0, 1, 2}) {
      int bytes = 16 << ll;
      auto vl = std::format(" VL={}", 8 * bytes);
      std::string sad = "vdbpsadbw" + vl;
      Evex d{.mm = 3, .pp = 1, .LL = ll, .vvvv = 1, .rm = 2, .opcode = 0x42};
      auto select = [&](int imm) { run(sad + std::format(" imm={}", imm), d.encode_rr_imm(imm)); };
      if (ll == 2 && !compat) {
        for (int imm = 0; imm < 256; ++imm) select(imm);
      } else {
        for (int imm : {0x00, 0x1b, 0xe4, 0xff}) select(imm);
      }
      run(sad, d.encode_rm_mem_imm(0x1b), DATA_ADDR);
      disp8(bytes, true);
      d.aaa = 1;
      run(sad + " merge", d.encode_rm_mem_imm(0xe4), DATA_ADDR, 0x55555555);
      d.z = true;
      run(sad + " zero", d.encode_rr_imm(0x9c), 0, 0xaaaaaaaa);
      run(sad + " page end", d.encode_rm_mem_imm(0), GUEST_MEM_SIZE - bytes, 1);
      // E4NF.nb reads the full source even for an empty mask.
      run(sad + " split", d.encode_rm_mem_imm(0), GUEST_MEM_SIZE - bytes + 1, 1, 14);
      run(sad + " inactive split", d.encode_rm_mem_imm(0), GUEST_MEM_SIZE - bytes + 1, 0, 14);
      d.b = true;
      run(sad + " reserved b", d.encode_rm_mem_imm(0), GUEST_MEM_SIZE, 0, 6);

      std::string dot = "vdpbf16ps" + vl;
      Evex b{.mm = 2, .pp = 2, .LL = ll, .vvvv = 1, .rm = 2, .opcode = 0x52};
      run(dot + " reg", b.encode_rr());
      run(dot, b.encode_rm_mem(), DATA_ADDR);
      disp8(bytes, false);
      b.aaa = 1;
      u64 high = 1ULL << (bytes / 4 - 1);
      run(dot + " merge", b.encode_rm_mem(), DATA_ADDR, 0x5555);
      run(dot + " inactive", b.encode_rm_mem(), GUEST_MEM_SIZE, high << 1);
      run(dot + " first", b.encode_rm_mem(), GUEST_MEM_SIZE - 4, 1);
      run(dot + " last", b.encode_rm_mem(), GUEST_MEM_SIZE - 4, high, 14);
      b.z = b.b = true;
      run(dot + " broadcast", b.encode_rm_mem(), DATA_ADDR, 0xaaaa);
      disp8(4, false);
      run(dot + " broadcast page end", b.encode_rm_mem(), GUEST_MEM_SIZE - 4, high);
      run(dot + " broadcast split", b.encode_rm_mem(), GUEST_MEM_SIZE - 3, high, 14);
      run(dot + " broadcast inactive", b.encode_rm_mem(), GUEST_MEM_SIZE, 0);
      run(dot + " register b", b.encode_rr(), 0, 0x5555, amd_host() ? -1 : 6);

      for (bool w : {false, true}) {
        int elem = w ? 8 : 4;
        u64 last = 1ULL << (bytes / elem - 1);
        auto expand = (w ? "vexpandpd" : "vexpandps") + vl;
        Evex e{.mm = 2, .pp = 1, .W = w, .LL = ll, .rm = 2, .opcode = 0x88};
        run(expand + " reg", e.encode_rr());
        run(expand + " mem", e.encode_rm_mem(), DATA_ADDR);
        e.aaa = 1;
        run(expand + " merge", e.encode_rm_mem(), DATA_ADDR, last | 1);
        disp8(elem, false);
        e.z = true;
        e.reg = 2;
        run(expand + " alias", e.encode_rr(), 0, last | 1);
        run(expand + " inactive", e.encode_rm_mem(), GUEST_MEM_SIZE, last << 1);
        run(expand + " dense end", e.encode_rm_mem(), GUEST_MEM_SIZE - elem, last);
        run(expand + " dense split", e.encode_rm_mem(), GUEST_MEM_SIZE - elem, last | 1, 14);
        e.b = true;
        run(expand + " reserved b", e.encode_rm_mem(), GUEST_MEM_SIZE, 0, 6);
        e.b = false;
        e.vvvv = 1;
        run(expand + " reserved vvvv", e.encode_rm_mem(), GUEST_MEM_SIZE, 0, 6);
      }
    }

    for (bool integer : {false, true}) {
      std::string family = integer ? "vextracti" : "vextractf";
      u8 op = integer ? 0x39 : 0x19;
      Vex v{.mm = 3, .pp = 1, .L = true, .reg = 1, .rm = 2, .opcode = op};
      run(family + "128 reg", v.encode_rr_imm(0xfe));
      run(family + "128 store", v.encode_rm_mem_imm(0xff), DATA_ADDR, 0, -1, true);
      run(family + "128 split", v.encode_rm_mem_imm(1), GUEST_MEM_SIZE - 15, 0, 14, true);
      v.L = false;
      run(family + "128 L=0", v.encode_rm_mem_imm(1), GUEST_MEM_SIZE, 0, 6, true);
      for (int ll : {1, 2}) for (int bytes : {16, 32}) for (bool w : {false, true}) {
        if (bytes == 32 && ll == 1) continue;
        int elem = w ? 8 : 4;
        u64 last = 1ULL << (bytes / elem - 1);
        auto name = family + std::format("{}x{} VL={}", 8 * elem, bytes / elem, 128 << ll);
        Evex e{.mm = 3, .pp = 1, .W = w, .LL = ll, .reg = 1, .rm = 2,
               .opcode = u8(op + (bytes == 32 ? 2 : 0))};
        run(name + " reg", e.encode_rr_imm(0xff));
        run(name + " store", e.encode_rm_mem_imm(0xfe), DATA_ADDR, 0, -1, true);
        disp8(bytes, true);
        e.aaa = 1;
        run(name + " merge", e.encode_rr_imm(0xfe), 0, last);
        run(name + " sparse store", e.encode_rm_mem_imm(0xff), DATA_ADDR, last, -1, true);
        // E6NF checks all bytes before applying the store mask.
        run(name + " inactive", e.encode_rm_mem_imm(0xff), GUEST_MEM_SIZE, last << 1, 14, true);
        run(name + " first", e.encode_rm_mem_imm(0xff), GUEST_MEM_SIZE - elem, 1, 14, true);
        run(name + " split", e.encode_rm_mem_imm(0xff), GUEST_MEM_SIZE - elem, last | 1, 14, true);
        e.z = true;
        e.rm = 1;
        run(name + " zero alias", e.encode_rr_imm(0xff), 0, last);
        run(name + " reserved z", e.encode_rm_mem_imm(0xff), GUEST_MEM_SIZE, 1, 6, true);
      }
    }
  }
}

// VPCOMPRESS stores a packed prefix. VPCONFLICT must read its
// entire input even when no destination lane is enabled (E4NF).
static void add_compress_conflict_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) for (int ll : {0, 1, 2}) {
    for (int bytes : {1, 2, 4, 8}) for (bool conflict : {false, true}) {
      if (conflict && bytes < 4) continue;
      const int width = 16 << ll;
      const u64 last = 1ULL << (width / bytes - 1);
      Evex e{.mm = 2, .pp = 1, .W = bytes == 2 || bytes == 8, .LL = ll, .aaa = 1,
             .reg = 2, .rm = 2, .opcode = u8(conflict ? 0xC4 : bytes < 4 ? 0x63 : 0x8B)};
      const char suffix = bytes < 4 ? (bytes == 1 ? 'b' : 'w') : (bytes == 4 ? 'd' : 'q');
      auto name = std::format("{} {}{} vl={}", compat ? 32 : 64,
                              conflict ? "vpconflict" : "vpcompress", suffix, width * 8);
      auto add = [&](std::string label, u64 k, u64 addr = 0, int fault = -1, bool disp = false) {
        ArchState s{.rdi = addr};
        s.kregs[1] = k;
        for (int i = 0; i < 8; i++)
          s.xmm[2].q[i] = 0x1020304050607080ULL + (conflict ? 0 : i);
        auto code = addr ? e.encode_rm_mem() : e.encode_rr();
        if (disp) {
          code.back() |= 0x40;
          code.push_back(1);
        }
        tests.push_back({.name = name + " " + label, .category = "VPCOMPRESS and VPCONFLICT",
                         .code = std::move(code), .initial = s, .init_data = std::vector<u8>(128, 0xA5),
                         .expect_fault = fault >= 0, .expected_vector = fault,
                         .compat_mode = compat, .enable_paging = true});
      };
      // With only the last lane active, the earlier, masked-off
      // inputs still participate in conflict detection.
      add("in-place merge", last);
      e.z = true;
      add("in-place zero", last);
      e.z = false;
      if (conflict) {
        add("empty mask", 0, GUEST_MEM_SIZE, 14);
        add("missing last byte", 1, GUEST_MEM_SIZE - width + 1, 14);
        e.b = true;
        add("broadcast", last, GUEST_MEM_SIZE - bytes);
        add("broadcast masked", 0, GUEST_MEM_SIZE, 14);
      } else {
        add("empty mask", 0, GUEST_MEM_SIZE);
        add("packed last", last, GUEST_MEM_SIZE - bytes);
        add("packed split", last | 1, GUEST_MEM_SIZE - bytes, 14);
        add("disp8 one element", last | 1, DATA_ADDR, -1, true);
        e.z = true;
        add("reserved store z", 0, GUEST_MEM_SIZE, 6);
      }
    }
  }
}

// Exercise each immediate predicate on raw IEEE encodings. Invalid and
// denormal exceptions are unmasked, and a pre-existing flag must survive.
static void add_fpclass_tests(std::vector<TestCase> &tests) {
  for (int bytes : {2, 4, 8}) {
    const u64 sign = 1ULL << (8 * bytes - 1);
    const u64 unit = 1ULL << (bytes == 2 ? 10 : bytes == 4 ? 23 : 52);
    const u64 inf = sign - unit;
    const u64 values[] = {1, sign | (unit - 1), 0, sign, inf, sign | inf,
                          inf | (unit / 2), sign | inf | 1, unit, sign | unit};
    for (bool scalar : {false, true}) for (int ll : {0, 1, 2}) {
      if (scalar && ll) continue;
      int n = scalar ? 1 : (16 << ll) / bytes;
      Evex e{.mm=3, .pp=bytes != 2, .W=bytes == 8, .LL=ll,
             .reg=1, .rm=2, .opcode=u8(scalar ? 0x67 : 0x66)};
      auto label = std::format("VFPCLASS{}{} {} ", scalar ? 'S' : 'P',
                               bytes == 2 ? 'H' : bytes == 4 ? 'S' : 'D', n);
      for (bool daz : {false, true}) for (int base = 0; base < 10; base += n) {
        ArchState s;
        s.mxcsr = 0x1e04 | (daz << 6);
        s.kregs[1] = ~0ULL;
        for (int i = 0; i < n; ++i)
          memcpy(reinterpret_cast<u8 *>(s.xmm[2].q) + i * bytes, &values[(base + i) % 10], bytes);
        auto name = std::format("{}DAZ={} group={} ", label, daz, base);
        for (u8 imm : {1, 2, 4, 8, 16, 32, 64, 128, 0, 255})
          tests.push_back({name + std::format("imm={:#x}", imm), "VFPCLASS", e.encode_rr_imm(imm), s});
        s.kregs[1] = 0x5555555555555554ULL;
        e.aaa = 1;
        tests.push_back({name + "k1{k1}", "VFPCLASS", e.encode_rr_imm(0xff), s});
        e.aaa = 0;
      }
      for (bool compat : {false, true}) {
        auto check = [&](std::string desc, std::vector<u8> code, int fault = -1,
                         u64 addr = GUEST_MEM_SIZE, u64 mask = ~0ULL) -> TestCase & {
          TestCase t{label + (compat ? "32 " : "64 ") + desc, "VFPCLASS encodings", std::move(code)};
          t.compat_mode = compat;
          t.initial.rdi = addr;
          t.initial.kregs[1] = ~0ULL;
          t.initial.kregs[2] = mask;
          t.enable_paging = true;
          t.expect_fault = fault >= 0;
          t.expected_vector = fault;
          return tests.emplace_back(std::move(t));
        };
        Evex m = e;
        m.aaa = 2;
        auto mem = m.encode_rm_mem_imm(0x06);
        check("no active lane", mem, -1, GUEST_MEM_SIZE, 1ULL << n);
        check("last valid element", mem, -1, GUEST_MEM_SIZE - bytes, 1);
        check("partial element", mem, 14, GUEST_MEM_SIZE - bytes + 1);
        check("unaligned", mem, -1, DATA_ADDR + 1).init_data.assign(65, 0xff);
        check("disabled", mem, 6).xcr0_override = 7;
        if (!compat) {
          check("noncanonical", mem, 13, 1ULL << 60);
          check("masked noncanonical", mem, -1, 1ULL << 60, 0);
        }
        // A compressed displacement of one must advance a whole tuple.
        for (bool broadcast : {false, true}) {
          m.b = broadcast;
          auto disp = m.encode_rm_mem_imm(0x06);
          if (scalar && broadcast) {
            check("scalar EVEX.b", disp, 6);
            continue;
          }
          int scale = broadcast ? bytes : n * bytes;
          disp[5] |= 0x40;
          disp.insert(disp.end() - 1, 1);
          auto &t = check(broadcast ? "broadcast disp8" : "disp8", disp, -1, DATA_ADDR);
          t.init_data.assign(scale * 2, 0xff);
          memset(t.init_data.data() + scale, 0, scale);
          if (broadcast) {
            check("broadcast", m.encode_rm_mem_imm(2), -1, GUEST_MEM_SIZE - bytes);
            check("masked broadcast", m.encode_rm_mem_imm(2), -1, GUEST_MEM_SIZE, 0);
            check("broadcast fault", m.encode_rm_mem_imm(2), 14, GUEST_MEM_SIZE - bytes + 1);
          }
        }
        // Zen 4 accepts EVEX.b on register forms with a broadcast memory form.
        check("register EVEX.b", m.encode_rr_imm(2), amd_host() && !scalar ? -1 : 6);
        m.b = false;
        m.z = true;
        check("EVEX.z", m.encode_rm_mem_imm(2), 6);
        m.z = false;
        m.vvvv = 1;
        check("reserved vvvv", m.encode_rm_mem_imm(2), 6);
        if (!compat) {
          m.vvvv = 16;
          check("reserved V'", m.encode_rm_mem_imm(2), 6);
          m.vvvv = 0;
          for (int r : {9, 17}) {
            m.reg = r;
            check(r == 9 ? "reserved R" : "reserved R'", m.encode_rm_mem_imm(2), 6);
          }
        }
        m = e;
        m.LL = 3;
        check("reserved LL", m.encode_rm_mem_imm(2), 6);
        if (scalar) for (int len : {1, 2}) {
          m.LL = len;
          check(std::format("LLIG {}", len), m.encode_rr_imm(0xff));
        }
      }
    }
  }
}

// SDM Vol.2C pp.5-372–388. Preserve the raw sign and payload on NaNs.
// The leading fraction bit alone exercises a subnormal whose exponent
// after normalization is exactly zero before subtracting the bias.
template <typename T>
static void add_getexp_tests(std::vector<TestCase> &tests, const char *suffix,
                             T sign, T inf, T one, T quiet) {
  constexpr int bytes = sizeof(T);
  T snan = sign | inf | 0x13;
  const T values[] = {quiet, T(sign | (quiet - 1)), 1, T(sign | (2 * quiet - 1)),
                      T(sign | inf | quiet | 0x15), snan, T(inf | 7), T(inf | sign),
                      inf, sign, 0, T(one | sign), T(quiet * 2), T(inf - 1)};
  for (bool compat : {false, true}) for (bool scalar : {false, true}) {
    for (int ll = 0; ll <= (scalar ? 0 : 2); ll++) {
      int n = scalar ? 1 : (16 << ll) / bytes;
      Evex e;
      e.mm = bytes == 2 ? 6 : 2;
      e.W = bytes == 8;
      e.pp = 1;
      e.LL = ll;
      e.opcode = scalar ? 0x43 : 0x42;
      e.rm = 2;
      e.vvvv = scalar;
      auto label = std::format("VGETEXP{}{} {} mode{} ", scalar ? "S" : "P", suffix,
                               128 << ll, compat ? 32 : 64);
      ArchState s;
      for (int i = 0; i < 64 / bytes; i++) {
        s.xmm[1].set<T>(i, one + i + 1);
        s.xmm[2].set<T>(i, one);
      }
      s.xmm[1].set<T>(0, snan); // unused low element of the scalar merge source
      auto add = [&](std::string what, std::vector<u8> code, u32 mxcsr = 0x1F84,
                     int vector = -1, u64 k = ~0ULL) -> TestCase & {
        TestCase tc{label + what, "VGETEXP", std::move(code), s};
        tc.compat_mode = compat;
        tc.initial.mxcsr = mxcsr;
        tc.initial.kregs[1] = k;
        tc.enable_paging = true;
        tc.expect_fault = vector >= 0;
        tc.expected_vector = vector;
        return tests.emplace_back(std::move(tc));
      };
      // On each width, exercise every special case in an active lane.
      for (int start = 0; start < int(std::size(values)); start += n) {
        for (int i = 0; i < n; i++)
          s.xmm[2].set<T>(i, values[(start + i) % std::size(values)]);
        for (u32 mxcsr : {0x1F84, 0xFFC4})
          add(std::format("elements {} mxcsr={:04x}", start, mxcsr), e.encode_rr(), mxcsr);
      }

      e.aaa = 1;
      s.xmm[2].set<T>(0, snan);
      add("invalid unmasked", e.encode_rr(), 0x1F04, 19, 1);
      add("invalid without OSXMMEXCPT", e.encode_rr(), 0x1F04, 6, 1).cr4_override =
          guest_cr4() & ~(1ULL << 10);
      s.xmm[2].set<T>(1, 1);
      if (!scalar) add("SNaN and denormal unmasked", e.encode_rr(), 0x1E04, 19, 3);
      add("inactive SNaN merge", e.encode_rr(), 0x1F04, -1, 2);
      auto alias = e;
      alias.reg = alias.rm;
      add("dst = r/m", alias.encode_rr(), 0x1F84, -1, 1);
      if (scalar) {
        alias.reg = alias.vvvv;
        add("dst = upper source", alias.encode_rr());
      }
      e.z = true;
      add("inactive SNaN zero", e.encode_rr(), 0x1F04, -1, 0);
      s.xmm[2].set<T>(0, 1);
      add("denormal unmasked", e.encode_rr(), 0x1E84, 19, 1);
      // DAZ applies to single and double precision, never to FP16.
      add("denormal DAZ", e.encode_rr(), 0x1EC4, bytes == 2 ? 19 : -1, 1);
      if (scalar || ll == 2) {
        auto sae = e;
        sae.b = true;
        for (int l = 0; l < 4; l++) {
          sae.LL = l;
          add(std::format("SAE LL={}", l), sae.encode_rr(), 0x1E04);
        }
        TestCase &special = add("SAE SNaN", sae.encode_rr(), 0x1F04);
        special.initial.xmm[2].set<T>(0, snan);
      }

      // Exercise disp8*N on an unaligned operand and suppression at
      // both ends of the page, including a mask bit outside the VL.
      for (bool broadcast : {false, true}) {
        if (scalar && broadcast) continue;
        auto src = e;
        src.b = broadcast;
        int size = broadcast ? bytes : n * bytes;
        auto code = src.encode_rm_mem();
        code.back() |= 0x40;
        code.push_back(1);
        auto &disp = add(broadcast ? "broadcast disp8" : "memory disp8", code);
        disp.initial.rdi = DATA_ADDR + 1 - size;
        disp.init_data.resize(1 + size);
        memcpy(disp.init_data.data() + 1, s.xmm[2].q, size);
        auto page = [&](int mapped, u64 mask, int vec) {
          auto name = std::format("bcst={} mapped={} k={:x}", broadcast, mapped, mask);
          add(name, src.encode_rm_mem(), 0x1F84, vec, mask).initial.rdi = GUEST_MEM_SIZE - mapped;
        };
        page(0, 1ULL << n, -1);
        page(bytes, 1, -1);
        page(size - 1, 1ULL << (n - 1), 14);
        page(size, 1ULL << (n - 1), -1);
      }
      auto bad = e;
      if (scalar) bad.b = true;
      else bad.vvvv = 1;
      add(scalar ? "memory b" : "reserved vvvv", bad.encode_rm_mem(), 0x1F84, 6)
          .initial.rdi = GUEST_MEM_SIZE;
      bad = e;
      bad.LL = 3;
      add("reserved LL", bad.encode_rr(), 0x1F84, 6);
      bad = e;
      bad.aaa = 0;
      add("zeroing without mask", bad.encode_rr(), 0x1F84, 6);
      if (!scalar) {
        bad = e;
        bad.vvvv = 16;
        // Despite APM Vol.4 §3.2.4, Zen 4 ignores V' outside 64-bit mode.
        add("reserved V'", bad.encode_rr(), 0x1F84, compat && amd_host() ? -1 : 6);
      }
      if (bytes == 2) {
        bad = e;
        bad.W = true;
        add("FP16 W1", bad.encode_rr(), 0x1F84, 6);
      }
      add("disabled opmask state", e.encode_rr(), 0x1F84, 6).xcr0_override = 7;
    }
  }
}

// SDM Vol. 2C pp. 5-699–713. At scale 2 the midpoint between 1 and
// 1.25 is 1.125. At scale 15 FP16 can produce a subnormal result.
template <typename T>
static void add_rndscale_tests(std::vector<TestCase> &tests, const char *suffix,
                              T sign, T inf, T one, T quiet) {
  constexpr int bytes = sizeof(T);
  const T snan = sign | inf | 0x13;
  const T tie = one + quiet / 4;
  const T values[] = {tie, T(sign | tie), T(tie + 1), T(tie - 1), T(tie + quiet / 2),
                      T(inf - 1), 1, T(sign | 1), sign, T(sign | inf), T(inf | quiet | 0x11), snan};
  for (bool compat : {false, true}) for (bool scalar : {false, true}) {
    for (int ll = 0; ll <= (scalar ? 0 : 2); ll++) {
      auto label = std::format("VRNDSCALE{}{} {} mode{} ", scalar ? "S" : "P", suffix,
                               128 << ll, compat ? 32 : 64);
      int n = scalar ? 1 : (16 << ll) / bytes;
      Evex e{.mm = 3, .pp = bytes != 2, .W = bytes == 8, .LL = ll, .vvvv = scalar,
             .rm = 2, .opcode = u8((scalar ? 10 : 8) + (bytes == 8))};
      ArchState s;
      for (int i = 0; i < 64 / bytes; i++) {
        s.xmm[1].set<T>(i, snan + i); // copied raw, even with invalid unmasked
        s.xmm[2].set<T>(i, one);
      }
      auto add = [&](std::string what, std::vector<u8> code, u32 csr = 0x1F84,
                     int fault = -1, u64 k = ~0ULL) -> TestCase & {
        TestCase t{label + what, "VRNDSCALE", std::move(code), s};
        t.compat_mode = compat;
        t.enable_paging = true;
        t.initial.mxcsr = csr;
        t.initial.kregs[1] = k;
        t.expect_fault = fault >= 0;
        t.expected_vector = fault;
        return tests.emplace_back(std::move(t));
      };
      for (int start = 0; start < int(std::size(values)); start += n) {
        for (int i = 0; i < n; i++)
          s.xmm[2].set<T>(i, values[(start + i) % std::size(values)]);
        for (u8 imm : {0x20, 0x21, 0x22, 0x23, 0x25, 0xFA}) {
          add(std::format("elements {} imm={:02x}", start, imm), e.encode_rr_imm(imm),
              imm == 0x25 ? 0xDFC4 : 0x1F84);
        }
      }

      e.aaa = 1;
      s.xmm[2].set<T>(0, tie);
      add("PE already set", e.encode_rr_imm(0x20), 0x0FA4, 19, 1);
      add("PE without OSXMMEXCPT", e.encode_rr_imm(0x20), 0x0F84, 6, 1).cr4_override =
          guest_cr4() & ~(1ULL << 10);
      add("SPE", e.encode_rr_imm(0x28), 0x0F84, -1, 1);
      auto alias = e;
      alias.reg = alias.rm;
      add("alias", alias.encode_rr_imm(0x22), 0x1F04, -1, 1);
      if (scalar) {
        alias.reg = alias.vvvv;
        add("alias upper", alias.encode_rr_imm(0x22), 0x1F04);
      }
      s.xmm[2].set<T>(0, snan);
      s.xmm[2].set<T>(1, tie);
      add("SPE invalid", e.encode_rr_imm(0x28), 0x1F04, 19, 1);
      add("masked SNaN", e.encode_rr_imm(0x20), 0x1F04, -1, 2);
      if (!scalar) add("invalid before precision", e.encode_rr_imm(0x20), 0x0F04, 19, 3);
      e.z = true;
      add("zero inactive", e.encode_rr_imm(0x20), 0x0F04, -1, 0);
      if (scalar || ll == 2) {
        auto sae = e;
        sae.b = true;
        for (int l = 0; l < 4; l++) {
          sae.LL = l;
          // RC stays upward even as L'L changes. SAE suppresses IE and PE.
          add(std::format("SAE LL={}", l), sae.encode_rr_imm(0x25), 0x4F04);
          TestCase &rc = add(std::format("SAE RC LL={}", l), sae.encode_rr_imm(0x25), 0x4F04);
          rc.initial.xmm[2].set<T>(0, tie);
        }
      }
      s.xmm[2].set<T>(0, 1);
      add("subnormal DM clear", e.encode_rr_imm(0xF2), 0x1E84, -1, 1);
      add("subnormal DAZ FTZ", e.encode_rr_imm(0xF2), 0x9EC4, -1, 1);
      if (bytes == 2) {
        add("SPE UE", e.encode_rr_imm(0xFA), 0x87C4, 19, 1);
        auto bad = e;
        bad.pp = 2; // APM Vol. 4 pp. 1700, 1706
        add("APM pp=10", bad.encode_rr_imm(0x20), 0x1F84, 6);
      }

      for (bool broadcast : {false, true}) {
        if (scalar && broadcast) continue;
        auto src = e;
        src.b = broadcast;
        int size = broadcast ? bytes : n * bytes;
        auto code = src.encode_rm_mem();
        code.back() |= 0x40;
        code.insert(code.end(), {1, 0x22});
        auto &disp = add(broadcast ? "broadcast disp8" : "memory disp8", code);
        disp.initial.rdi = DATA_ADDR + 1 - size;
        disp.init_data.resize(1 + size);
        memcpy(disp.init_data.data() + 1, s.xmm[2].q, size);
        auto page = [&](int mapped, u64 mask, int vec) {
          auto name = std::format("bcst={} mapped={} k={:x}", broadcast, mapped, mask);
          add(name, src.encode_rm_mem_imm(0x25), 0x1F84, vec, mask).initial.rdi =
              GUEST_MEM_SIZE - mapped;
        };
        page(0, 1ULL << n, -1);
        page(bytes, 1, -1);
        page(size - 1, 1ULL << (n - 1), 14);
        page(size, 1ULL << (n - 1), -1);
      }
      auto bad = e;
      if (scalar) bad.b = true;
      else bad.vvvv = 1;
      add(scalar ? "memory b" : "reserved vvvv", bad.encode_rm_mem_imm(0), 0x1F84, 6)
          .initial.rdi = GUEST_MEM_SIZE;
      bad = e;
      bad.LL = 3;
      add("reserved LL", bad.encode_rr_imm(0), 0x1F84, 6);
      bad = e;
      bad.aaa = 0;
      add("zero without mask", bad.encode_rr_imm(0), 0x1F84, 6);
      add("disabled opmask state", e.encode_rr_imm(0), 0x1F84, 6).xcr0_override = 7;
    }
  }
}

// SDM Vol. 2C pp. 5-661–673. Test the sign and NaN rules separately
// from exception masking. A QNaN paired with a subnormal suppresses
// DE, but DAZ still converts the numeric operand to signed zero.
static void add_range_tests(std::vector<TestCase> &tests) {
  for (bool w : {false, true}) for (bool scalar : {false, true}) {
    const int bytes = w ? 8 : 4;
    const u64 sign = 1ULL << (8 * bytes - 1), unit = 1ULL << (w ? 52 : 23);
    const u64 inf = sign - unit, qnan = inf | (unit / 2), snan = inf | 1;
    const u64 one = w ? 0x3ff0000000000000ULL : 0x3f800000;
    struct Pair { u64 a, b; };
    const Pair inputs[] = {
      {0, sign}, {sign, 0}, {one, sign | one}, {sign | one, one},
      {inf, sign | inf}, {one, sign | (one + 1)}, {1, sign | (unit - 1)},
      {sign | 1, unit}, {qnan | 3, sign | 1}, {sign | 1, qnan | 4},
      {qnan | 5, sign | qnan | 6}, {snan, sign | (snan + 2)},
      {sign | snan, qnan}, {qnan, sign | snan}, {snan, 1}, {1, snan}
    };
    auto put = [&](ArchState &s, int i, Pair v) {
      if (w) {
        s.xmm[1].q[i] = v.a;
        s.xmm[2].q[i] = v.b;
      } else {
        s.xmm[1].set<u32>(i, v.a);
        s.xmm[2].set<u32>(i, v.b);
      }
    };
    for (bool compat : {false, true}) for (int ll : {0, 1, 2}) {
      int n = scalar ? 1 : (16 << ll) / bytes;
      u64 high = 1ULL << (n - 1);
      auto tag = std::format("{} VRANGE{}{} LL={} ", compat ? 32 : 64,
                             scalar ? 'S' : 'P', w ? 'D' : 'S', ll);
      Evex e{.mm = 3, .pp = 1, .W = w, .LL = ll, .vvvv = 1, .rm = 2,
             .opcode = u8(scalar ? 0x51 : 0x50)};
      ArchState base;
      for (u64 &q : base.xmm[0].q) q = 0x9134567881234567ULL;
      for (int i = 0; i < 64 / bytes; i++)
        put(base, i, i ? inputs[i] : Pair{one, sign | 1});
      auto add = [&](std::string name, std::vector<u8> code, int fault = -1) -> TestCase & {
        TestCase t{tag + name, "VRANGE", std::move(code), base};
        t.compat_mode = compat;
        t.expect_fault = fault >= 0;
        t.expected_vector = fault;
        return tests.emplace_back(std::move(t));
      };
      add("register", e.encode_rr_imm(6));
      add("reserved high nibble", e.encode_rr_imm(0xf6));
      for (int alias : {1, 2}) {
        Evex m = e;
        m.aaa = 1;
        m.reg = alias;
        m.z = alias == 2;
        auto &t = add(alias == 1 ? "merge src1" : "zero src2", m.encode_rr_imm(6));
        t.initial.mxcsr = 0x1e20;
        t.initial.kregs[1] = 0xe;
        put(t.initial, 0, {snan, 1});
      }
      for (bool b : {false, true}) {
        Evex m = e;
        m.aaa = 1;
        m.b = b;
        int span = bytes * (b ? 1 : n);
        auto mem = [&](std::string label, u64 addr, u64 mask, int fault = -1) -> TestCase & {
          auto code = m.encode_rm_mem_imm(7);
          code[5] |= 0x40;
          code.insert(code.begin() + 6, 0xff);
          auto &t = add((b ? "broadcast " : "memory ") + label, std::move(code), fault);
          t.enable_paging = true;
          t.initial.rdi = addr + span;
          t.initial.kregs[1] = mask;
          return t;
        };
        if (b && scalar) {
          mem("reserved", GUEST_MEM_SIZE, 1, 6);
          continue;
        }
        auto &t = mem("unaligned disp8", DATA_ADDR + 1, ~0ULL);
        t.init_data.resize(1 + span);
        memcpy(t.init_data.data() + 1, base.xmm[2].q, span);
        mem("last", GUEST_MEM_SIZE - span, high);
        mem("inactive tail", GUEST_MEM_SIZE - span + 1, b ? 0 : high - 1);
        m.z = true;
        mem("empty", GUEST_MEM_SIZE, high << 1).initial.mxcsr = 0x1e20;
        auto &pf = mem("active tail", GUEST_MEM_SIZE - span + 1, ~0ULL, 14);
        pf.initial.mxcsr = 0x1e20;
        put(pf.initial, 0, {snan, 0});
      }
      if (ll != (scalar ? 0 : 2)) continue;
      // Preserve the comparison sign on ties, including signed zeros.
      for (int j = 0; j <= 4; j++) for (u8 imm : {4, 5, 6, 7}) {
        auto &t = add(std::format("tie {} op {}", j, imm), e.encode_rr_imm(imm));
        put(t.initial, 0, inputs[j]);
      }
      if (!scalar) for (int unmask : {0, 1, 2, 3}) {
        auto &t = add(std::format("IE and DE unmask {}", unmask),
                      e.encode_rr_imm(4), unmask ? 19 : -1);
        t.initial.mxcsr = 0x1fa0 & ~(unmask << 7);
        put(t.initial, 0, inputs[11]);
        put(t.initial, 1, inputs[7]);
      }
      for (bool daz : {false, true}) {
        // Cycle through all controls and the entire pair table.
        for (int imm = 0; imm < 16; imm++) {
          auto &t = add(std::format("controls {} DAZ={}", imm, daz), e.encode_rr_imm(imm));
          t.initial.mxcsr = 0x1fa0 | (daz << 6);
          for (int i = 0; i < n; i++) put(t.initial, i, inputs[(imm + i) % 16]);
        }
        for (int j = 6; j < 16; j++) {
          Evex m = e;
          m.aaa = 1;
          int fault = j >= 11 || (j <= 7 && !daz) ? 19 : -1;
          for (bool sae : {false, true}) {
            m.b = sae;
            auto &t = add(std::format("pair {} DAZ={} SAE={}", j, daz, sae),
                          m.encode_rr_imm(0xc), sae ? -1 : fault);
            t.initial.kregs[1] = 1;
            t.initial.mxcsr = 0x9e20 | (daz << 6); // FTZ, unmasked IE and DE
            put(t.initial, 0, inputs[j]);
          }
        }
      }
    }
  }
}

// SDM Vol. 2C pp. 5-191–206 and APM Vol. 4 pp. 1024–1032.
// The r/m input is a table, one nibble per class in its low dword.
// In particular, only the vvvv input is subject to DAZ.
static void add_fixup_tests(std::vector<TestCase> &tests) {
  constexpr u32 single[] = {0xffc01234, 0x7f800023, 0x80000000, 0x3f800000,
                            0xff800000, 0x7f800000, 0xc0123456, 0x40123456};
  constexpr u64 dbl[] = {0xfff8000000001234, 0x7ff0000000000023, 0x8000000000000000,
                         0x3ff0000000000000, 0xfff0000000000000, 0x7ff0000000000000,
                         0xc0023456789abcde, 0x40023456789abcde};
  for (bool w : {false, true}) for (bool scalar : {false, true}) {
    int bytes = w ? 8 : 4;
    auto put = [&](ZmmVal &v, int i, u64 data) {
      if (w) v.q[i] = data;
      else v.set<u32>(i, data);
    };
    ArchState s;
    for (int i = 0; i < 64 / bytes; ++i) {
      put(s.xmm[0], i, 0x8000000080000001 + i);
      put(s.xmm[1], i, w ? dbl[i % 8] : single[i % 8]);
      put(s.xmm[2], i, 0xdeadbeef76543210ULL ^ (0x11111111U * i));
    }
    const char *suffix = scalar ? (w ? "SD" : "SS") : (w ? "PD" : "PS");
    for (bool compat : {false, true}) {
      for (int ll = 0; ll <= (scalar ? 3 : 2); ++ll) {
        auto name = std::format("{} VFIXUPIMM{} LL={} ", compat ? 32 : 64, suffix, ll);
        Evex e{.mm = 3, .pp = 1, .W = w, .LL = ll, .vvvv = 1, .rm = 2,
               .opcode = u8(scalar ? 0x55 : 0x54)};
        auto add = [&](std::string label, std::vector<u8> code, int fault = -1) -> TestCase & {
          TestCase t{name + label, "VFIXUPIMM", std::move(code), s};
          t.compat_mode = compat;
          // Even LLIG reserves L'L = 11 without SAE (APM Vol. 4
          // §3.2.4). Check #UD before any memory access.
          if (ll == 3) fault = 6;
          t.expect_fault = fault >= 0;
          t.expected_vector = fault;
          return tests.emplace_back(std::move(t));
        };
        add("register", e.encode_rr_imm(0xff));
        for (int alias : {1, 2}) {
          Evex a = e;
          a.reg = alias;
          a.aaa = 1;
          a.z = alias == 2;
          auto &t = add(alias == 1 ? "merge src1" : "zero table", a.encode_rr_imm(0xff));
          t.initial.kregs[1] = 0x6996;
          if (scalar) {
            put(t.initial.xmm[1], 0, w ? dbl[1] : single[1]);
            t.initial.mxcsr = 0x1f00; // inactive SNaN, IM clear
          }
        }
        int n = scalar ? 1 : (16 << ll) / bytes;
        u64 last = 1ULL << (n - 1);
        for (bool broadcast : {false, true}) {
          Evex m = e;
          m.aaa = 1;
          m.b = broadcast;
          int scale = bytes * (broadcast ? 1 : n);
          auto mem = [&](const char *label, u64 addr, u64 mask, int fault = -1) -> TestCase & {
            auto code = m.encode_rm_mem_imm(3);
            code[5] |= 0x40;
            code.insert(code.begin() + 6, 1); // disp8
            auto &t = add(std::string(broadcast ? "broadcast " : "memory ") + label,
                          std::move(code), fault);
            t.enable_paging = true;
            t.initial.rdi = addr - scale;
            t.initial.kregs[1] = mask;
            put(t.initial.xmm[1], 0, 0);
            return t;
          };
          if (scalar && broadcast) {
            mem("reserved", GUEST_MEM_SIZE, 1, 6);
            continue;
          }
          auto &data = mem("disp8", DATA_ADDR + 1, ~0ULL).init_data;
          data.resize(scale + 1);
          memcpy(data.data() + 1, s.xmm[2].q, scale);
          mem("page end", GUEST_MEM_SIZE - scale, last);
          mem("inactive tail", GUEST_MEM_SIZE - scale + 1, broadcast ? 0 : last - 1);
          mem("active tail", GUEST_MEM_SIZE - scale + 1, ~0ULL, 14);
          tests.back().initial.mxcsr = 0x1d00; // #PF precedes IE and ZE
          m.z = true;
          mem("inactive", GUEST_MEM_SIZE, last << 1);
          tests.back().initial.mxcsr = 0x1d00;
        }
        if (ll != (scalar ? 0 : 2)) continue;

        // The mask bits in MXCSR control #XM on both processors.
        // Zero and +1 can each request IE and ZE at once.
        constexpr int token[] = {2, 2, 3, 3, 1, 4, 6, 5};
        for (int bit = 0; bit < 8; ++bit) {
          int j = token[bit];
          int flag = bit == 0 || bit == 2 ? 4 : 1;
          auto &t = add(std::format("imm bit {}", bit), e.encode_rr_imm(1 << bit), 19);
          put(t.initial.xmm[1], 0, w ? dbl[j] : single[j]);
          t.initial.mxcsr = (0x1fa0 | flag) & ~(flag << 7); // sticky flag already set
        }
        for (int unmask : {0, 1, 4, 5}) {
          auto &t = add(std::format("IE and ZE unmask {}", unmask), e.encode_rr_imm(3),
                        unmask ? 19 : -1);
          put(t.initial.xmm[1], 0, 0);
          t.initial.mxcsr = 0x1fa0 & ~(unmask << 7);
        }
        auto &ud = add("OSXMMEXCPT clear", e.encode_rr_imm(3), 6);
        put(ud.initial.xmm[1], 0, 0);
        ud.initial.mxcsr = 0x1d00;
        ud.cr4_override = guest_cr4() & ~(1ULL << 10);
        for (int i = 0; i < 4; ++i) {
          Evex sae = e;
          sae.b = true;
          sae.LL = i;
          auto &t = add(std::format("SAE LL={}", i), sae.encode_rr_imm(0xff));
          put(t.initial.xmm[1], 0, 0);
          t.initial.mxcsr = 0x1d20;
        }

        // DAZ retains the sign. Without DAZ a negative subnormal
        // selects the negative-value nibble and can request IE.
        Evex masked = e;
        masked.aaa = 1;
        for (bool daz : {false, true}) for (int response : {1, 2, 6}) {
          for (u8 imm : {1, 0x40}) {
            auto &t = add(std::format("negative tiny DAZ={} response={} imm={}", daz, response, imm),
                          masked.encode_rr_imm(imm), daz == (imm == 1) ? 19 : -1);
            put(t.initial.xmm[1], 0, w ? 0x8000000000000001ULL : 0x80000001);
            put(t.initial.xmm[2], 0, response * 0x11111111U);
            t.initial.kregs[1] = 1;
            t.initial.mxcsr = 0x1c00 | (daz ? 0x40 : 0); // IM, DM and ZM clear
          }
        }
        if (scalar) continue;
        // Rotate the response assigned to each class, covering every
        // token/response pair and ignoring the upper table dword.
        for (int offset = 0; offset < 16; ++offset) {
          u32 table = 0;
          for (int j = 0; j < 8; ++j) table |= u32((j + offset) % 16) << (4 * j);
          auto &t = add(std::format("responses {}", offset), e.encode_rr_imm(0xff));
          for (int i = 0; i < n; ++i)
            put(t.initial.xmm[2], i, 0xdeadbeef00000000ULL | table);
        }
      }
    }
  }
}

static void add_packed_dot_tests(std::vector<TestCase> &tests) {
  for (auto op : packed_dots) for (bool vex : {false, true}) {
    if (!vex && (!op.vnni() || !host_has_avx512() || !host_has(feature::AVX512_VNNI))) continue;
    // AVX_VNNI_INT8 and INT16 are absent from the model. Verify #UD
    // only on hosts that also lack the corresponding extension.
    if (!op.vnni() && host_has(7, 1, CPUID_EDX, op.extension_bit())) continue;
    bool enabled = !vex || (op.vnni() && host_has(feature::AVX_VNNI));
    ArchState s;
    s.rflags = 0x8D7;
    s.mxcsr = 0x9FE5;
    // All four lanes occur even in XMM. The first two overflow in
    // opposite directions. The third checks cancellation across
    // products. In the last word case, (-32768)^2 twice plus -1
    // fits exactly even though the sum of the products does not.
    const u32 acc[] = {0x7FFFFFFF, 0x80000000, 0x7FFFFFFE, 0xFFFFFFFF};
    const u32 bytes[] = {0x7F7F7F7F, 0x80808080, 0x80807F7F, 0x7F0180FE};
    const u32 words[] = {0x80008000, 0x7FFF7FFF, 0x7FFF8000, 0x80008000};
    for (int i = 0; i < 16; ++i) {
      s.xmm[0].set<u32>(i, acc[i % 4]);
      s.xmm[1].set<u32>(i, op.opcode < 0x52 ? 0xFFFFFFFF : 0x80008000);
      s.xmm[2].set<u32>(i, (op.opcode < 0x52 ? bytes : words)[i % 4] ^ (i / 4));
    }
    for (bool compat : {false, true}) for (int ll = 0; ll <= (vex ? 1 : 2); ++ll) {
      if (!vex && ll < 2 && !host_has(feature::AVX512VL)) continue;
      auto label = std::format("{} {} {}.{} ", compat ? 32 : 64, op.name,
                               vex ? "VEX" : "EVEX", 128 << ll);
      Vex v{.mm=2, .pp=op.pp, .L=bool(ll), .vvvv=1, .rm=2, .opcode=op.opcode};
      Evex e{.mm=2, .pp=1, .LL=ll, .vvvv=1, .rm=2, .opcode=op.opcode};
      auto rr = [&] { return vex ? v.encode_rr() : e.encode_rr(); };
      auto mem = [&] { return vex ? v.encode_rm_mem() : e.encode_rm_mem(); };
      auto add = [&](std::string desc, std::vector<u8> code, int fault = -1,
                     u64 addr = DATA_ADDR, u64 mask = ~0ULL) -> TestCase & {
        TestCase t{label + desc, "Packed dot product", std::move(code), s};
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
      if (!enabled) {
        add("disabled", rr(), 6);
        add("disabled before page fault", mem(), 6, GUEST_MEM_SIZE);
        continue;
      }
      add("limits", rr());
      v.rm = e.rm = 0;
      add("alias destination", rr());
      v.rm = e.rm = 2;
      v.vvvv = e.vvvv = 0;
      add("alias accumulator", rr());
      v.vvvv = e.vvvv = 1;
      int width = 16 << ll;
      add("unaligned", mem(), -1, DATA_ADDR + 1);
      add("last", mem(), -1, GUEST_MEM_SIZE - width);
      add("crossing", mem(), 14, GUEST_MEM_SIZE - width + 1);
      add("disabled state", mem(), 6, GUEST_MEM_SIZE).xcr0_override = vex ? 3 : 7;
      v.W = e.W = true;
      add("reserved W", mem(), 6, GUEST_MEM_SIZE);
      if (vex) continue;
      e.W = false;
      if (!compat) {
        e.vvvv = 17;
        auto &t = add("V' source", rr());
        t.initial.xmm[17] = s.xmm[2];
        e.vvvv = 1;
      }
      e.b = true;
      // Zen 4 ignores b on a register form that supports a memory
      // broadcast. Intel rejects the same encoding before execution.
      add("register b", rr(), amd_host() ? -1 : 6);
      add("broadcast", mem());
      add("last broadcast", mem(), -1, GUEST_MEM_SIZE - 4);
      add("crossing broadcast", mem(), 14, GUEST_MEM_SIZE - 3);
      e.aaa = 1;
      add("suppress broadcast", mem(), -1, GUEST_MEM_SIZE, 0);
      e.b = false;
      add("suppress tail", mem(), -1, GUEST_MEM_SIZE - 4, 1);
      add("fault lane 1", mem(), 14, GUEST_MEM_SIZE - 4, 2);
      add("merge", rr(), -1, DATA_ADDR, 0x5555);
      e.z = true;
      add("zero", rr(), -1, DATA_ADDR, 0xAAAA);
      e.aaa = 0;
      add("zero without mask", mem(), 6, GUEST_MEM_SIZE);
    }
  }
}

// Scale by floor of the second operand. In particular, a negative
// subnormal exponent can halve the first operand without raising DE.
static void add_scalef_tests(std::vector<TestCase> &tests) {
  auto forms = [&]<class T>(char suffix, T sign, T inf, T one, T quiet, T up, T down) {
    constexpr int bytes = sizeof(T);
    T min_normal = 2 * quiet;
    T neg_one = sign | one;
    T nan = sign | inf | quiet | 3;
    T snan = inf | 2;
    for (bool scalar : {false, true}) {
      for (int ll = 0; ll <= (scalar ? 0 : 2); ll++) {
        int width = scalar ? bytes : 16 << ll;
        Evex e{.mm = bytes == 2 ? 6 : 2, .pp = 1, .W = bytes == 8, .LL = ll, .reg = 1,
               .vvvv = 2, .rm = 3, .opcode = u8(scalar ? 0x2d : 0x2c)};
        auto add = [&](std::string label, Evex op, T x, T y, u32 csr = 0x1f80,
                       int fault = -1) -> TestCase & {
          TestCase t;
          t.name = std::format("vscalef{}{} {} {}", scalar ? 's' : 'p', suffix, 128 << ll, label);
          t.category = "Scale FP";
          t.code = op.encode_rr();
          t.expect_fault = fault >= 0;
          t.expected_vector = fault;
          t.initial.mxcsr = csr;
          auto &a = t.initial.xmm[op.vvvv];
          a = {};
          t.initial.xmm[3] = {};
          if (scalar) a.q[1] = 0x1122334455667788;
          for (int i = 0; i < width / bytes; i++) {
            a.set(i, x);
            t.initial.xmm[3].set(i, y);
          }
          return tests.emplace_back(std::move(t));
        };
        auto high = e;
        high.vvvv = 18;
        high.reg = 3;
        add("alias, high source", high, one, neg_one + 1);
        add("floor", e, one, neg_one + 1).compat_mode = true;
        auto k = e;
        k.aaa = 1;
        for (bool zero : {false, true}) {
          k.z = zero;
          auto &t = add(zero ? "zero" : "merge", k, one, one, 0);
          t.initial.xmm[2].set(0, snan);
          t.initial.kregs[1] = 2;
        }
        if (scalar) {
          for (int length = 1; length <= 3; length++) {
            auto lig = e;
            lig.LL = length;
            add(std::format("LL={}", length), lig, one, one, 0x1f80, length == 3 ? 6 : -1);
          }
        } else {
          auto &t = add("invalid and overflow", e, inf - 1, one, 0, 19);
          t.initial.xmm[2].set(0, snan);
        }
        if (scalar || ll == 2) {
          // The factor 2^up overflows and 2^down rounds to zero in
          // this precision. The scaled results are both normal.
          add("scale minimum subnormal", e, 1, up);
          add("scale maximum finite", e, inf - 1, down);

          for (T x : {T(0), sign, inf, T(sign | inf), nan, snan, T(1), neg_one}) {
            for (T y : {inf, T(sign | inf), T(inf | quiet | 5), snan})
              add(std::format("x={:#x} y={:#x}", x, y), e, x, y);
          }
          add("DM=0 exponent", e, one, sign | 1, 0x1e80);
          add("DM=0 value", e, 1, one, 0x1e80, 19);
          add("DM=0 value, NaN", e, 1, nan, 0x1e80);
          add("DAZ exponent", e, one, sign | 1, 0x9fc0);
          add("DAZ value", e, sign | 1, one, 0x9fc0);
          add("FTZ", e, min_normal, neg_one, 0x9f80);
          add("IM=0", e, 0, inf, 0x1f00, 19);
          add("OM=0", e, inf - 1, one, 0x1b80, 19);
          add("UM=0 exact", e, min_normal, neg_one, 0x1780, 19);
          add("UM=0 inexact", e, min_normal + 1, neg_one, 0x1780, 19);
          add("PM=0", e, min_normal + 1, neg_one, 0x0f80, 19);
          for (int rc = 0; rc < 4; rc++) {
            auto er = e;
            er.b = true;
            er.LL = rc;
            add(std::format("overflow RC={}", rc), e, inf - 1, one, 0x1f80 | (rc << 13));
            add(std::format("overflow ER={}", rc), er, inf - 1, one, 4);
            add(std::format("tiny ER={}", rc), er, min_normal + 1, neg_one, 4);
            add(std::format("invalid ER={}", rc), er, snan, one, 4);
          }
        }
        auto memory = [&](std::string name, Evex op, u64 address, int fault = -1) -> TestCase & {
          auto &t = add(name, op, one, 0, 0x1f80, fault);
          t.code = op.encode_rm_mem();
          t.enable_paging = true;
          t.initial.rdi = address;
          return t;
        };
        memory("last", e, GUEST_MEM_SIZE - width);
        memory("cross", e, GUEST_MEM_SIZE - width + 1, 14);
        memory("off", k, GUEST_MEM_SIZE).initial.kregs[1] = 0;
        memory("first", k, GUEST_MEM_SIZE - bytes).initial.kregs[1] = 1;
        if (!scalar) memory("second", k, GUEST_MEM_SIZE - bytes, 14).initial.kregs[1] = 2;
        for (bool bc : {false, true}) {
          auto op = e;
          op.b = bc;
          if (scalar && bc) {
            memory("reserved broadcast", op, GUEST_MEM_SIZE, 6);
            continue;
          }
          int n = bc ? bytes : width;
          auto &t = memory(bc ? "broadcast disp8" : "disp8", op, DATA_ADDR - n);
          t.code[5] |= 0x40;
          t.code.push_back(1);
          t.init_data.resize(n);
          memcpy(t.init_data.data(), &neg_one, bytes);
          if (bc) memory("broadcast last", op, GUEST_MEM_SIZE - bytes);
        }
        memory("XCR0", e, GUEST_MEM_SIZE, 6).xcr0_override = 7;
      }
    }
  };
  // up is the negated exponent of the least subnormal, down is -up-2.
  forms('d', u64(0x8000000000000000), u64(0x7ff0000000000000),
        u64(0x3ff0000000000000), u64(0x0008000000000000),
        u64(0x4090c80000000000), u64(0xc090d00000000000));
  forms('h', u16(0x8000), u16(0x7c00), u16(0x3c00), u16(0x0200), u16(0x4e00), u16(0xce80));
  forms('s', u32(0x80000000), u32(0x7f800000), u32(0x3f800000), u32(0x00400000),
        u32(0x43150000), u32(0xc3170000));
}

// VGETMANT uses the low two immediate bits for the interval and
// the next two for sign control. Test each exception in isolation.
static void add_getmant_tests(std::vector<TestCase> &tests) {
  auto forms = [&]<class T>(char suffix, T sign, T inf, T one, T half) {
    constexpr int bytes = sizeof(T);
    // half is the high fraction bit. one + half encodes 1.5.
    T values[] = {T(one + half - 1), T(one + half), T(one + 2 * half),
                  T(sign | one), T(sign | (one - 2 * half)), T(1), T(half - 1), T(sign | inf)};
    for (bool scalar : {false, true}) {
      for (int ll = 0; ll <= (scalar ? 0 : 2); ll++) {
        int width = scalar ? bytes : 16 << ll;
        Evex e{.mm = 3, .pp = bytes == 2 ? 0 : 1, .W = bytes == 8, .LL = ll, .reg = 1,
               .vvvv = scalar ? 2 : 0, .rm = 3, .opcode = u8(scalar ? 0x27 : 0x26)};
        auto add = [&](std::string label, std::vector<u8> code, int fault = -1) -> TestCase & {
          TestCase t;
          t.name = std::format("vgetmant{}{} {} {}", scalar ? 's' : 'p', suffix, 128 << ll, label);
          t.category = "Mantissa controls";
          t.code = std::move(code);
          t.enable_paging = true;
          t.expect_fault = fault >= 0;
          t.expected_vector = fault;
          if (scalar) {
            t.initial.xmm[2].q[0] = 0x1122334455667788;
            t.initial.xmm[2].q[1] = 0x99aabbccddeeff00;
          }
          return tests.emplace_back(std::move(t));
        };
        auto reg = [&](std::string label, Evex op, int imm, T low, int fault = -1) -> TestCase & {
          auto &t = add(label, op.encode_rr_imm(imm), fault);
          t.initial.xmm[3] = {};
          t.initial.xmm[3].set(0, low);
          return t;
        };
        // Set the unused bits while covering all four-bit controls.
        for (int imm = 0; imm < 16; imm++) {
          auto &t = reg(std::format("interval/sign {}", imm), e, 0xf0 | imm, T(one + half));
          for (int i = 1; i < width / bytes; i++) t.initial.xmm[3].set(i, values[i % 8]);
          t.compat_mode = true;
        }
        T snan = sign | inf | 0x15;
        auto alias = e;
        alias.reg = 3;
        reg("in place", alias, 3, T(one + half - 1));
        auto masked = e;
        masked.aaa = 1;
        for (bool z : {false, true}) {
          masked.z = z;
          auto &t = reg(z ? "zero" : "merge", masked, 8, snan);
          t.initial.kregs[1] = 2; // scalar uses only bit zero
          t.initial.mxcsr = 0;
        }
        if (scalar) {
          // Scalar forms ignore LL=1 and 2. LL=3 requires SAE.
          // The result always clears bits above the low XMM.
          for (int length = 1; length <= 3; length++) {
            auto lig = e;
            lig.LL = length;
            reg(std::format("LL={}", length), lig, 3, T(one + half), length == 3 ? 6 : -1);
            lig.b = true;
            reg(std::format("SAE LL={}", length), lig, 3, snan).initial.mxcsr = 0;
          }
        }
        if (scalar || ll == 2) {
          for (T x : {T(0), sign, inf, T(sign | inf), T(sign | inf | half | 7), snan,
                      T(sign | 1), T(sign | half), T(sign | one), T(one + half - 1)}) {
            for (int sc = 0; sc < 4; sc++) {
              auto &t = reg(std::format("bits={:#x} sc={}", x, sc), e, (sc << 2) | 1, x);
              t.initial.mxcsr = 0x1f84;
            }
          }
          for (bool daz : {false, true}) {
            bool de = bytes == 2 || !daz;
            auto &t = reg(std::format("DM=0 DAZ={}", daz), e, 1, 1, de ? 19 : -1);
            t.initial.mxcsr = daz ? 0x1ec0 : 0x1e80;
          }
          reg("SNaN IM=0", e, 0, snan, 19).initial.mxcsr = 0x1f00;
          reg("negative IM=0", e, 8, T(sign | one), 19).initial.mxcsr = 0x1f00;
          reg("negative zero IM=0", e, 8, sign).initial.mxcsr = 0x1f00;
          auto sae = e;
          sae.b = true;
          sae.LL = 0;
          reg("SAE invalid", sae, 0, snan).initial.mxcsr = 0x04;
          reg("SAE denormal", sae, 1, 1).initial.mxcsr = 0x04;
        }
        auto memory = [&](std::string name, Evex op, u64 addr, int fault = -1) -> TestCase & {
          auto &t = add(name, op.encode_rm_mem_imm(3), fault);
          t.initial.rdi = addr;
          return t;
        };
        memory("last", e, GUEST_MEM_SIZE - width);
        memory("cross", e, GUEST_MEM_SIZE - width + 1, 14);
        memory("no active elements", masked, GUEST_MEM_SIZE).initial.kregs[1] = 0;
        memory("one active", masked, GUEST_MEM_SIZE - bytes).initial.kregs[1] = 1;
        if (!scalar)
          memory("second faults", masked, GUEST_MEM_SIZE - bytes, 14).initial.kregs[1] = 2;
        for (bool bc : {false, true}) {
          auto op = e;
          op.b = bc;
          if (scalar && bc) {
            memory("illegal broadcast", op, GUEST_MEM_SIZE, 6);
            continue;
          }
          int n = bc ? bytes : width;
          auto &t = memory(bc ? "broadcast disp8" : "disp8", op, DATA_ADDR - n);
          t.code[5] |= 0x40;
          t.code.insert(t.code.begin() + 6, 1);
          t.init_data.resize(n);
          for (int i = 0; i < n / bytes; i++)
            memcpy(t.init_data.data() + bytes * i, &values[i % 8], bytes);
          if (bc) memory("broadcast last", op, GUEST_MEM_SIZE - bytes);
        }
        if (!scalar) {
          auto mixed = e;
          mixed.aaa = 1;
          auto &t = reg("masked invalid", mixed, 0x08, snan);
          t.initial.xmm[3].set(1, T(one + half));
          t.initial.kregs[1] = 2;
          t.initial.mxcsr = 0;
          mixed.b = true;
          memory("broadcast masked", mixed, GUEST_MEM_SIZE).initial.kregs[1] = 0;
          auto reserved = e;
          reserved.vvvv = 1;
          memory("reserved vvvv", reserved, GUEST_MEM_SIZE, 6);
        }
        memory("opmask state disabled", e, GUEST_MEM_SIZE, 6).xcr0_override = 7;
      }
    }
  };
  forms('d', u64(0x8000000000000000), u64(0x7ff0000000000000),
        u64(0x3ff0000000000000), u64(0x0008000000000000));
  forms('h', u16(0x8000), u16(0x7c00), u16(0x3c00), u16(0x0200));
  forms('s', u32(0x80000000), u32(0x7f800000), u32(0x3f800000), u32(0x00400000));
}

// VPLZCNT and VPMADD52 use full vector tuples with element broadcasts.
// The latter also reads the entire old qword destination.
static void add_lzcnt_ifma_tests(std::vector<TestCase> &tests) {
  struct Form { const char *name; u8 opcode; int elem; };
  constexpr Form forms[] = {
    {"vplzcntd", 0x44, 4}, {"vplzcntq", 0x44, 8},
    {"vpmadd52huq", 0xb5, 8}, {"vpmadd52luq", 0xb4, 8},
  };
  for (auto [name, opcode, elem] : forms) {
    bool count = opcode == 0x44;
    for (int ll = 0; ll < 3; ll++) {
      int bytes = 16 << ll;
      Evex e{.mm = 2, .pp = 1, .W = elem == 8, .LL = ll, .reg = 1,
             .vvvv = count ? 0 : 2, .rm = 3, .opcode = opcode};
      ZmmVal input{};
      ArchState s;
      if (count) {
        // Exercise zero, the top bit and a sole low bit at every VL.
        for (int i = 0; i < bytes / elem; i++) {
          u64 bits = i % 3 == 0 ? 0 : i % 3 == 1 ? 1 : 1ULL << (elem * 8 - 1);
          memcpy(reinterpret_cast<u8 *>(&input) + elem * i, &bits, elem);
        }
      } else {
        // Include a carry out of the accumulator, high input bits
        // above bit 51, and a product with just bit 52 set.
        for (int i = 0; i < bytes / 8; i++) {
          s.xmm[1].q[i] = 0xffffffffffffffffULL - i;
          s.xmm[2].q[i] = i % 2 ? 0xabc0000004000000ULL : 0xffffffffffffffffULL;
          input.q[i] = i % 2 ? 0x1230000004000000ULL : 0x800fffffffffffffULL;
        }
      }
      auto add = [&](std::string label, std::vector<u8> code, bool mem = false,
                     int fault = -1) -> TestCase & {
        TestCase t;
        t.name = std::format("{} {} {}", name, bytes * 8, label);
        t.category = "Leading zeros and IFMA";
        t.code = std::move(code);
        t.initial = s;
        t.enable_paging = true;
        t.expect_fault = fault >= 0;
        t.expected_vector = fault;
        if (mem) {
          t.initial.rdi = DATA_ADDR;
          t.init_data.resize(bytes);
          memcpy(t.init_data.data(), &input, bytes);
        } else t.initial.xmm[3] = input;
        return tests.emplace_back(std::move(t));
      };
      add("register", e.encode_rr());
      auto alias = e;
      alias.reg = 3;
      add("in place", alias.encode_rr()).compat_mode = true;
      if (count) {
        // A single set bit at every position gives counts from zero to width - 1.
        for (int base = 0; base < elem * 8; base += bytes / elem) {
          auto &t = add(std::format("bit {}", base), e.encode_rr());
          for (int i = 0; i < bytes / elem; i++) {
            u64 x = 1ULL << (base + i);
            memcpy(reinterpret_cast<u8 *>(&t.initial.xmm[3]) + elem * i, &x, elem);
          }
        }
        auto reserved = e;
        reserved.vvvv = 1;
        add("reserved vvvv", reserved.encode_rr(), false, 6);
      } else {
        auto bad = e;
        bad.W = false;
        add("W=0", bad.encode_rr(), false, 6);
        if (ll < 2) {
          // AVX-IFMA is a separate CPUID bit from AVX-512 IFMA.
          Vex v{.mm = 2, .pp = 1, .W = true, .L = ll == 1, .reg = 1,
                .vvvv = 2, .rm = 3, .opcode = opcode};
          int fault = host_has(7, 1, CPUID_EAX, 23) ? -1 : 6;
          add("VEX register", v.encode_rr(), false, fault);
          auto &vexmem = add("VEX memory", v.encode_rm_mem(), true, fault);
          vexmem.compat_mode = true;
          if (fault == 6) vexmem.initial.rdi = GUEST_MEM_SIZE;
        }
      }
      add("last", e.encode_rm_mem(), true).initial.rdi = GUEST_MEM_SIZE - bytes;
      add("cross", e.encode_rm_mem(), true, 14).initial.rdi = GUEST_MEM_SIZE - bytes + 1;
      add("XCR0", e.encode_rm_mem(), true, 6).xcr0_override = 7;
      e.aaa = 1;
      add("merge", e.encode_rr()).initial.kregs[1] = 0x55;
      auto &none = add("off", e.encode_rm_mem(), true);
      none.initial.kregs[1] = 0;
      none.initial.rdi = GUEST_MEM_SIZE;
      auto &one = add("one active", e.encode_rm_mem(), true);
      one.initial.rdi = GUEST_MEM_SIZE - elem;
      one.initial.kregs[1] = 1;
      auto &two = add("second faults", e.encode_rm_mem(), true, 14);
      two.initial.rdi = GUEST_MEM_SIZE - elem;
      two.initial.kregs[1] = 2;
      e.z = true;
      add("zero", e.encode_rr()).initial.kregs[1] = 0xaa;
      for (bool broadcast : {false, true}) {
        e.b = broadcast;
        auto &t = add(broadcast ? "broadcast disp8" : "disp8", e.encode_rm_mem(), true);
        t.compat_mode = true;
        t.code[5] |= 0x40;
        t.code.push_back(1);
        t.initial.rdi -= broadcast ? elem : bytes;
        t.initial.kregs[1] = 3;
        if (count) t.init_data[0] = 1;
      }
      auto &last = add("broadcast last", e.encode_rm_mem(), true);
      last.initial.rdi = GUEST_MEM_SIZE - elem;
      last.initial.kregs[1] = 2;
      auto &off = add("broadcast off", e.encode_rm_mem(), true);
      off.initial.rdi = GUEST_MEM_SIZE;
      off.initial.kregs[1] = 0;
    }
  }
}

// VSIB with a 16-bit address size and CR0.TS set. Both CPUs
// reject gathers before #NM. Only Zen 4 does so for scatters.
static void add_vsib_ts_tests(std::vector<TestCase> &tests) {
  for (u8 op : {0x90, 0x91, 0x92, 0x93, 0xa0, 0xa1, 0xa2, 0xa3}) {
    for (bool vex : {false, true}) for (bool w : {false, true}) {
      if (vex && op >= 0xa0) continue;
      for (bool a16 : {false, true}) {
        TestCase t{std::format("{} {:02x} W{} address {} TS", vex ? "VEX" : "EVEX",
                               op, int(w), a16 ? 16 : 32), "VSIB address size",
                   {0x0f, 0x22, 0xc0}}; // mov cr0,eax
        t.compat_mode = true;
        t.enable_paging = true;
        t.initial.rax = 0x80000019;
        t.flags_mask = FL_DF; // MOV CR0 leaves arithmetic flags undefined.
        if (a16) t.code.push_back(0x67);
        if (vex) t.code.insert(t.code.end(), {0xc4, 0xe2, u8(w ? 0xe5 : 0x65)});
        else t.code.insert(t.code.end(), {0x62, 0xf2, u8(w ? 0xfd : 0x7d), 0x49});
        t.code.insert(t.code.end(), {op, 0x0c, 0x17});
        t.expect_fault = true;
        t.expected_vector = a16 && (op < 0xa0 || amd_host()) ? 6 : 7;
        tests.push_back(std::move(t));
      }
    }
  }
}

// SDM Vol. 2C pp. 5-618–621 and 5-740–743. The wider of the
// index and the data element determines how many lanes exist.
static void add_scatter_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) for (int ll : {0, 1, 2}) {
    for (u8 op : {0xa0, 0xa1, 0xa2, 0xa3}) for (bool w : {false, true}) {
      int idx = op & 1 ? 8 : 4;
      int elem = w ? 8 : 4;
      int n = (16 << ll) / std::max(idx, elem);
      u64 last = 1ULL << (n - 1);
      auto name = std::format("{} v{}scatter{}{} VL={} ", compat ? 32 : 64,
                              op < 0xa2 ? "p" : "", idx == 4 ? "d" : "q",
                              op < 0xa2 ? (w ? "q" : "d") : (w ? "pd" : "ps"), 128 << ll);
      Evex e{.mm = 2, .pp = 1, .W = w, .LL = ll, .aaa = 1, .reg = 1, .opcode = op};
      auto index = [&](TestCase &t, int i, u64 value) {
        if (idx == 4) t.initial.xmm[2].set<u32>(i, value);
        else t.initial.xmm[2].set<u64>(i, value);
      };
      auto run = [&](std::string label, std::vector<u8> code, u64 mask, int vector = -1)
          -> TestCase & {
        TestCase t{name + label, "Scatter", code};
        t.compat_mode = compat;
        t.enable_paging = true;
        t.expect_fault = vector >= 0;
        t.expected_vector = vector;
        t.initial.rdi = DATA_ADDR + 0x400;
        t.initial.mxcsr = 0x4004;
        t.initial.kregs[1] = mask;
        t.init_data.assign(4096, 0xcc);
        for (int i = 0; i < 16; ++i) t.initial.xmm[1].set<u32>(i, 0x7f800001 + i * 257);
        for (int i = 0; i < 64 / idx; ++i)
          index(t, i, i < n ? 16 * i - 32 : GUEST_MEM_SIZE);
        tests.push_back(std::move(t));
        return tests.back();
      };
      auto code = e.encode_vsib(2, 1);
      run("signed", e.encode_vsib(2, 8), ~0ULL);
      run("no active lanes", code, ~(2 * last - 1)).initial.rdi = GUEST_MEM_SIZE + 64;
      auto disp = e.encode_vsib(2, 2);
      disp[5] |= 0x40;
      disp.push_back(0xff); // negative disp8 scaled by the data size
      run("disp8", disp, last | 1);
      auto &wrap = run("index wrap", compat ? code : concat({0x67}, code), last);
      index(wrap, n - 1, 0xffffffff00000020ULL);
      auto &overlap = run("overlap", code, ~0ULL);
      for (int i = 0; i < n; ++i) index(overlap, i, i & 1);
      auto &same = run("same address", code, last | 1);
      index(same, 0, 0);
      index(same, n - 1, 0);
      e.reg = 2;
      run("data aliases index", e.encode_vsib(2, 4), last | 1);
      e.reg = 1;

      // No selected lane follows the fault. Every mask and memory
      // bit can be compared, including mask bits above the last lane.
      auto fault = [&](std::string label, int left, u64 mask, int vector = 14) -> TestCase & {
        auto &t = run(label, code, mask, vector);
        index(t, n - 1, GUEST_MEM_SIZE - left - t.initial.rdi);
        return t;
      };
      fault("first access faults", 0, -last);
      fault("last access faults", 0, -last | 1);
      fault("split last", elem - 1, last | 1);
      auto &bp = fault("breakpoint then page fault", 0, last | 1, 1);
      bp.initial.dr[0] = bp.initial.rdi - 32;
      bp.initial.dr7 = 0x10001;
      if (op == 0xa0 && !w && ll == 1) {
        // Also exercise both gather decoders. Set CR2 to a nonzero
        // sentinel and check that #DB preserves it rather than resetting it.
        for (bool vex : {false, true}) {
          auto &g = fault(vex ? "VEX gather breakpoint" : "EVEX gather breakpoint",
                          0, last | 1, 1);
          g.name = std::format("{} {} vpgatherdd breakpoint then page fault",
                               compat ? 32 : 64, vex ? "VEX" : "EVEX");
          g.initial.dr[0] = g.initial.rdi - 32;
          g.initial.dr7 = 0x30001;
          g.initial.rax = 0x12345678;
          g.initial.xmm[1] = {};
          g.initial.xmm[3] = {};
          g.initial.xmm[3].set<u32>(0, ~0u);
          g.initial.xmm[3].set<u32>(n - 1, ~0u);
          // MOV CR2,EAX leaves the arithmetic flags undefined.
          g.flags_mask = FL_DF;
          g.code = {0x0f,0x22,0xd0};
          if (vex) g.code.insert(g.code.end(), {0xc4,0xe2,0x65,0x90,0x0c,0x17});
          else g.code.insert(g.code.end(), {0x62,0xf2,0x7d,0x29,0x90,0x0c,0x17});
        }
      }

      run("missing state", code, 1, 6).xcr0_override = 7;
      run("missing SIB", e.encode_rm_mem(), 1, 6);
      e.aaa = 0;
      run("k0", e.encode_vsib(2, 1), 1, 6);
      e.aaa = 1;
      e.z = true;
      run("z", e.encode_vsib(2, 1), 1, 6);
      if (compat) run("address size 16", concat({0x67}, code), 1, 6);
    }
  }
}

// VREDUCE suppresses precision during rounding to the fixed-point
// grid. SPE controls the subsequent subtraction. SAE also covers IE.
static void add_reduce_tests(std::vector<TestCase> &tests) {
  auto forms = [&]<class T>(char suffix, T sign, T inf, T one, T half) {
    constexpr int bytes = sizeof(T);
    T tie = one + half; // 1.5
    T snan = inf | 0x21;
    for (bool scalar : {false, true}) {
      for (int ll = 0; ll <= (scalar ? 0 : 2); ll++) {
        int n = scalar ? 1 : (16 << ll) / bytes;
        Evex e{.mm = 3, .pp = bytes != 2, .W = bytes == 8, .LL = ll,
               .vvvv = scalar ? 1 : 0, .rm = 2, .opcode = u8(scalar ? 0x57 : 0x56)};
        auto add = [&](std::string name, Evex op, u8 imm, T x, u32 csr = 0x1f80,
                       int fault = -1, u64 addr = 0) -> TestCase & {
          TestCase t;
          t.name = std::format("vreduce{}{} {} {}", scalar ? 's' : 'p', suffix, 128 << ll, name);
          t.category = "VREDUCE controls";
          t.initial.mxcsr = csr;
          if (scalar) {
            t.initial.xmm[1].q[0] = 0xfedcba9876543210;
            t.initial.xmm[1].q[1] = 0x0123456789abcdef;
          }
          if (addr) {
            t.initial.rdi = addr;
            t.code = op.encode_rm_mem_imm(imm);
            t.enable_paging = true;
          } else {
            t.initial.xmm[2] = {};
            t.initial.xmm[2].set(0, x);
            t.code = op.encode_rr_imm(imm);
          }
          t.expect_fault = fault >= 0;
          t.expected_vector = fault;
          return tests.emplace_back(std::move(t));
        };
        // Every fixed-point length, including subnormal grid points
        // for half precision at M=15. Select MXCSR.RC on odd scales.
        for (int m = 0; m < 16; m++) {
          u8 imm = (m << 4) | ((m & 1) << 2) | ((m >> 1) & 3);
          auto &t = add(std::format("scale {}", m), e, imm, T(one - 1),
                        0x1f80 | (((m + 2) & 3) << 13));
          t.compat_mode = true;
          for (int i = 1; i < n; i++) t.initial.xmm[2].set(i, T((one - i) | (i & 1 ? sign : 0)));
        }
        add("tie PM=0", e, 0, tie, 0x0f80);
        add("inexact PM=0", e, 2, 1, 0x0f80, 19);
        add("SPE PM=0", e, 10, 1, 0x0f80);
        add("SNaN SPE IM=0", e, 8, snan, 0x1f00, 19);
        add("negative QNaN", e, 3, T(sign | inf | half | 7));
        add("max finite", e, 0xf0, T(inf - 1), 0);
        add("tiny UM=0", e, 0xf0, T(sign | 1), 0x1780);
        add("tiny UM=0 FTZ DAZ", e, 0xf0, 1, 0x97c0);
        for (T x : {inf, T(inf | sign), T(0), sign, one})
          add(std::format("down {:#x}", x), e, 1, x, 0);
        if (scalar || ll == 2) {
          auto sae = e;
          sae.b = true;
          add("SAE invalid", sae, 0, snan, 4);
          add("SAE inexact", sae, 2, 1, 4);
        }
        auto masked = e;
        masked.aaa = 1;
        for (bool z : {false, true}) {
          masked.z = z;
          auto &t = add(z ? "zero invalid" : "merge invalid", masked, 0, snan, 0);
          t.initial.kregs[1] = 2;
          if (!z) t.initial.xmm[0].q[0] = 0x123456789abcdef0;
          if (!scalar) t.initial.xmm[2].set(1, tie);
        }
        auto mem = [&](std::string name, Evex op, u64 addr, u64 mask, int fault = -1)
                       -> TestCase & {
          auto &t = add(name, op, 0, 0, 0x1f80, fault, addr);
          t.initial.kregs[1] = mask;
          return t;
        };
        mem("inactive", masked, GUEST_MEM_SIZE, 1ULL << n);
        mem("one element", masked, GUEST_MEM_SIZE - bytes, 1);
        mem("split element", masked, GUEST_MEM_SIZE - bytes + 1, 1, 14);
        mem("disabled", masked, GUEST_MEM_SIZE, 1, 6).xcr0_override = 7;
        if (!scalar) {
          mem("second unmapped", masked, GUEST_MEM_SIZE - bytes, 2, 14);
          auto reserved = masked;
          reserved.vvvv = 1;
          mem("reserved vvvv", reserved, GUEST_MEM_SIZE, 1, 6);
        }
        for (bool bc : {false, true}) {
          masked.b = bc;
          if (scalar && bc) {
            mem("reserved broadcast", masked, GUEST_MEM_SIZE, 1, 6);
            continue;
          }
          int scale = bc ? bytes : n * bytes;
          auto &t = mem(bc ? "broadcast disp8" : "disp8", masked, DATA_ADDR - scale,
                        (1ULL << (n - 1)) | 1);
          t.code[5] |= 0x40;
          t.code.insert(t.code.begin() + 6, 1);
          t.init_data.resize(scale);
          memcpy(t.init_data.data(), &tie, bytes);
          if (!bc && !scalar) memcpy(t.init_data.data() + scale - bytes, &snan, bytes);
          if (bc) {
            mem("broadcast masked", masked, GUEST_MEM_SIZE, 0);
            mem("broadcast last", masked, GUEST_MEM_SIZE - bytes, 1ULL << (n - 1));
          }
        }
      }
    }
  };
  forms('d', u64(0x8000000000000000), u64(0x7ff0000000000000),
        u64(0x3ff0000000000000), u64(0x0008000000000000));
  forms('h', u16(0x8000), u16(0x7c00), u16(0x3c00), u16(0x0200));
  forms('s', u32(0x80000000), u32(0x7f800000), u32(0x3f800000), u32(0x00400000));
}

void add_avx_special_tests(std::vector<TestCase> &tests) {
  // With AVX enabled, an absent feature must still raise #UD before
  // checking the memory operand. VSHA512 only has register inputs.
  if (host_has(feature::AVX)) for (auto f : vex_sha_sm_forms) {
    if (host_has(7, 1, CPUID_EAX, f.feature_bit)) continue;
    for (bool compat : {false, true}) for (bool mem : {false, true}) {
      if (mem && f.feature_bit == 0) continue;
      TestCase t{std::format("{} {}.{} {}", compat ? 32 : 64, f.name,
                             f.wide ? 256 : 128, mem ? "memory" : "reg"),
                 "VEX SHA512 SM3 SM4 absent", f.encode(mem ? 7 : 0xc2)};
      t.compat_mode = compat;
      t.enable_paging = true;
      t.initial.rdi = GUEST_MEM_SIZE;
      t.expect_fault = true;
      t.expected_vector = 6;
      tests.push_back(std::move(t));
    }
  }

  add_lzcnt_ifma_tests(tests);
  add_vsib_ts_tests(tests);
  add_scatter_tests(tests);
  add_vector_operand_tests(tests);
  add_fixup_tests(tests);
  add_range_tests(tests);
  add_getmant_tests(tests);
  add_scalef_tests(tests);
  add_fpclass_tests(tests);
  add_packed_dot_tests(tests);
  add_compress_conflict_tests(tests);
  add_reduce_tests(tests);
  add_bf16_conversion_tests(tests);
  add_aes_operand_tests(tests);
  add_gfni_page_tests(tests);
  add_gfni_operand_tests(tests);
  std::string cat = "AVX special";

  // VPMADD52 reads a qword for every selected accumulator.
  {
    Evex e; e.mm = 2; e.pp = 1; e.W = true; e.vvvv = 1;
    e.opcode = 0xB4;
    add_evex_page_tests(tests, cat, "VPMADD52LUQ", e, GUEST_MEM_SIZE - 8, 1, 2);
    e.opcode = 0xB5;
    add_evex_page_tests(tests, cat, "VPMADD52HUQ", e, GUEST_MEM_SIZE - 8, 1, 2);
  }

  // Packed forms have one input element mapped. Scalar forms start
  // on the next page with only an unused mask bit set.
  for (bool W : {false, true}) {
    Evex e; e.mm = 2; e.pp = 1; e.W = W;
    auto packed = [&](const char *op, u8 opcode, int vvvv, int imm = -1) {
      e.opcode = opcode; e.vvvv = vvvv;
      std::string name = std::string(op) + (W ? "PD" : "PS");
      add_evex_page_tests(tests, cat, name, e, GUEST_MEM_SIZE - (W ? 8 : 4), 1, 2, imm);
    };
    auto scalar = [&](const char *op, u8 opcode, int vvvv, int imm = -1) {
      e.opcode = opcode; e.vvvv = vvvv;
      std::string name = std::string(op) + (W ? "SD" : "SS");
      add_evex_page_tests(tests, cat, name, e, GUEST_MEM_SIZE, 2, 1, imm);
    };
    packed("VSCALEF",  0x2C, 1);
    scalar("VSCALEF",  0x2D, 1);
    packed("VGETEXP",  0x42, 0);
    scalar("VGETEXP",  0x43, 1);
    scalar("VRCP14",   0x4D, 1);
    scalar("VRSQRT14", 0x4F, 1);
    e.mm = 3;
    packed("VRNDSCALE", W ? 0x09 : 0x08, 0, 0);
    scalar("VRNDSCALE", W ? 0x0B : 0x0A, 1, 0);
    packed("VGETMANT",  0x26, 0, 0);
    scalar("VGETMANT",  0x27, 1, 0);
    packed("VRANGE",    0x50, 1, 0);
    scalar("VRANGE",    0x51, 1, 0);
    packed("VFIXUPIMM", 0x54, 1, 0);
    scalar("VFIXUPIMM", 0x55, 1, 0);
    packed("VREDUCE",   0x56, 0, 0);
    scalar("VREDUCE",   0x57, 1, 0);
    packed("VFPCLASS",  0x66, 0, 2);
    scalar("VFPCLASS",  0x67, 0, 2);
  }

  // =====================================================================
  // VPTERNLOGD/Q: ternary logic with immediate truth table
  // EVEX.66.0F3A.W0 25 /r ib (VPTERNLOGD)
  // EVEX.66.0F3A.W1 25 /r ib (VPTERNLOGQ)
  // dst = ternop(dst, src1, src2, imm8) per element
  // =====================================================================
  {
    ArchState s = {};
    for (int i = 0; i < 16; i++) s.xmm[0].set<u32>(i, 0xFF00FF00);
    for (int i = 0; i < 16; i++) s.xmm[1].set<u32>(i, 0x0F0F0F0F);
    for (int i = 0; i < 16; i++) s.xmm[2].set<u32>(i, 0x33333333);

    Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = 0x25;
    e.reg = 0; e.vvvv = 1; e.rm = 2;

    // imm8 = 0xFE: A | B | C
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VPTERNLOGD ") + vl[ll] + " OR",
                       cat, e.encode_rr_imm(0xFE), s, FL_ALL, 0x7, false});
      // imm8 = 0x80: A & B & C
      tests.push_back({std::string("VPTERNLOGD ") + vl[ll] + " AND",
                       cat, e.encode_rr_imm(0x80), s, FL_ALL, 0x7, false});
      // imm8 = 0x96: A ^ B ^ C
      tests.push_back({std::string("VPTERNLOGD ") + vl[ll] + " XOR3",
                       cat, e.encode_rr_imm(0x96), s, FL_ALL, 0x7, false});
      // With mask
      e.aaa = 1; e.z = true;
      tests.push_back({std::string("VPTERNLOGD ") + vl[ll] + " OR {k1}{z}",
                       cat, concat(set_kmask(0xAAAA), e.encode_rr_imm(0xFE)), s, FL_ALL, 0x7, false});
    }
    e.z = false;
    add_evex_page_tests(tests, cat, "VPTERNLOGD", e, GUEST_MEM_SIZE - 4, 1, 2, 0x96);
  }
  {
    ArchState s = {};
    for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xFF00FF00FF00FF00ULL;
    for (int i = 0; i < 8; i++) s.xmm[1].q[i] = 0x0F0F0F0F0F0F0F0FULL;
    for (int i = 0; i < 8; i++) s.xmm[2].q[i] = 0x3333333333333333ULL;

    Evex e; e.mm = 3; e.pp = 1; e.W = true; e.opcode = 0x25;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VPTERNLOGQ ") + vl[ll] + " XOR3",
                       cat, e.encode_rr_imm(0x96), s, FL_ALL, 0x7, false});
    }
    add_evex_page_tests(tests, cat, "VPTERNLOGQ", e, GUEST_MEM_SIZE - 8, 1, 2, 0x96);
  }

  // =====================================================================
  // VNNI: VPDPBUSD/VPDPBUSDS/VPDPWSSD/VPDPWSSDS
  // EVEX.66.0F38 W0:
  //   VPDPBUSD:  50    VPDPBUSDS: 51
  //   VPDPWSSD:  52    VPDPWSSDS: 53
  // =====================================================================
  {
    ArchState s = {};
    // dst (accumulator)
    for (int i = 0; i < 16; i++) s.xmm[0].set<u32>(i, 100);
    // src1 (unsigned bytes for BUSD, signed words for WSSD)
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[1].q)[i] = 2;
    // src2 (signed bytes for BUSD, signed words for WSSD)
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[2].q)[i] = 3;

    struct { const char *name; u8 opcode; } vnni[] = {
      {"VPDPBUSD",  0x50}, {"VPDPBUSDS", 0x51},
      {"VPDPWSSD",  0x52}, {"VPDPWSSDS", 0x53},
    };
    for (const auto &v : vnni) {
      Evex e; e.mm = 2; e.pp = 1; e.W = false; e.opcode = v.opcode;
      e.reg = 0; e.vvvv = 1; e.rm = 2;
      add_evex_rr_tests(tests, cat, v.name, e, s, 0x7, 0xAAAA);
      // Both byte and word dot products consume a dword per result.
      e.LL = 2;
      add_evex_page_tests(tests, cat, v.name, e, GUEST_MEM_SIZE - 4, 1, 2);
    }
  }

  // =====================================================================
  // BF16: VDPBF16PS, VCVTNEPS2BF16, VCVTNE2PS2BF16
  // VDPBF16PS:    EVEX.F3.0F38.W0 52 /r  (BF16 dot product → f32)
  // VCVTNEPS2BF16: EVEX.F3.0F38.W0 72 /r  (f32 → BF16, narrowing)
  // VCVTNE2PS2BF16: EVEX.F2.0F38.W0 72 /r (two FP32 vectors → one BF16 vector)
  // =====================================================================
  {
    ArchState s = {};
    for (int i = 0; i < 16; i++) s.xmm[0].set<u32>(i, 0);  // accumulator
    float ones = 1.0f;
    u32 ones_u; memcpy(&ones_u, &ones, 4);
    // BF16 value 1.0 = 0x3F80 (upper 16 bits of float 1.0)
    for (int i = 0; i < 32; i++) s.xmm[1].set<u16>(i, 0x3F80);
    for (int i = 0; i < 32; i++) s.xmm[2].set<u16>(i, 0x3F80);

    Evex e; e.mm = 2; e.pp = 2; e.W = false; e.opcode = 0x52;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    add_evex_rr_tests(tests, cat, "VDPBF16PS", e, s, 0x7, 0xAAAA);
    e.LL = 2;
    add_evex_page_tests(tests, cat, "VDPBF16PS", e, GUEST_MEM_SIZE - 4, 1, 2);

    // Each half uses a fused multiply-add with DAZ, FTZ and round to
    // nearest, even when MXCSR selects truncation and unmasks faults.
    // The low pair is accumulated last and has first choice of NaN.
    s.mxcsr = 0x6008;
    auto lane = [&](int i, u32 acc, u32 a, u32 b) {
      s.xmm[0].set<u32>(i, acc);
      s.xmm[1].set<u32>(i, a);
      s.xmm[2].set<u32>(i, b);
    };
    lane(0, 0, 0x00800080, 0x3F003F00);          // both products tiny
    lane(1, 0xFF000000, 0x7F000000, 0x40000000); // high overflow cancels
    lane(2, 0xFF000000, 0x00007F00, 0x00004000); // low overflow cancels
    lane(3, 0x4B800000, 0x3F80CB80, 0x3F803F80); // 2^24 + 1 - 2^24
    lane(4, 0, 0x00800080, 0x3F003F80);
    lane(5, 0, 0x80800080, 0x3F003F80);
    lane(6, 0x00000001, 0x00018001, 0x7F7F7F7F);
    lane(7, 0x80000000, 0x80008000, 0x3F803F80);
    lane(8, 0x7FC00055, 0x7FC10000, 0x7FC20000);
    lane(9, 0x7FC00055, 0x7FC17FC3, 0x7FC27FC4);
    lane(10, 0x7FC00055, 0x7FC10000, 0x7FC27FC4);
    lane(11, 0x7FC00055, 0x7FC17F83, 0x7FC27FC4);
    add_evex_rr_tests(tests, cat, "VDPBF16PS rounding and NaNs", e, s, 0x7, 0xAAAA);
  }
  {
    ArchState s = {};
    float vals[] = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f,
                    9.0f, 10.0f, 11.0f, 12.0f, 13.0f, 14.0f, 15.0f, 16.0f};
    memcpy(s.xmm[1].q, vals, 64);

    // VCVTNEPS2BF16: narrowing, per VL
    Evex e; e.mm = 2; e.pp = 2; e.W = false; e.opcode = 0x72;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    // Merging into a nonzero destination must still clear bits 127:64
    // when the four input floats produce only four BF16 words.
    add_evex_rr_tests(tests, cat, "VCVTNEPS2BF16", e, s, 0x2, 0x5555);
    add_evex_page_tests(tests, cat, "VCVTNEPS2BF16", e, GUEST_MEM_SIZE - 4, 1, 2);
  }
  {
    ArchState s = {};
    float v1[] = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f,
                  9.0f, 10.0f, 11.0f, 12.0f, 13.0f, 14.0f, 15.0f, 16.0f};
    float v2[] = {10.0f, 20.0f, 30.0f, 40.0f, 50.0f, 60.0f, 70.0f, 80.0f,
                  90.0f, 100.0f, 110.0f, 120.0f, 130.0f, 140.0f, 150.0f, 160.0f};
    memcpy(s.xmm[1].q, v1, 64);
    memcpy(s.xmm[2].q, v2, 64);

    Evex e; e.mm = 2; e.pp = 3; e.W = false; e.opcode = 0x72;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    add_evex_rr_tests(tests, cat, "VCVTNE2PS2BF16", e, s, 0x6, 0x55555555);
  }

  // =====================================================================
  // VAES: VAESENC/VAESENCLAST/VAESDEC/VAESDECLAST
  // EVEX.66.0F38.WIG DC/DD/DE/DF /r (VAES + AVX512VL/F)
  // One AES round per 128-bit lane; no opmask, so only unmasked forms.
  // =====================================================================
  {
    ArchState s = {};
    for (int i = 0; i < 8; i++) {
      s.xmm[1].q[i] = 0x0123456789ABCDEFULL * (2 * i + 1);
      s.xmm[2].q[i] = 0x0F0E0D0C0B0A0908ULL + 0x1010101010101010ULL * i;
    }
    struct { const char *name; u8 opcode; } aes[] = {
      {"VAESENC",     0xDC}, {"VAESENCLAST", 0xDD},
      {"VAESDEC",     0xDE}, {"VAESDECLAST", 0xDF},
    };
    for (const auto &a : aes) {
      Evex e; e.mm = 2; e.pp = 1; e.W = false; e.opcode = a.opcode;
      e.reg = 0; e.vvvv = 1; e.rm = 2;
      add_evex_rr_tests(tests, cat, a.name, e, s, 0x6, 0);
    }
  }

  // =====================================================================
  // VPCONFLICTD/Q: detect conflicts (duplicate indices) in each element
  // EVEX.66.0F38.W0 C4 /r (VPCONFLICTD)
  // EVEX.66.0F38.W1 C4 /r (VPCONFLICTQ)
  // =====================================================================
  {
    ArchState s = {};
    // Put some duplicate values to create conflicts
    u32 dvals[] = {1, 2, 1, 3, 2, 1, 4, 5, 1, 2, 3, 4, 5, 6, 7, 8};
    memcpy(s.xmm[1].q, dvals, 64);

    Evex e; e.mm = 2; e.pp = 1; e.W = false; e.opcode = 0xC4;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    add_evex_rr_tests(tests, cat, "VPCONFLICTD", e, s, 0x2, 0xAAAA);
  }
  {
    ArchState s = {};
    u64 qvals[] = {10, 20, 10, 30, 20, 10, 40, 50};
    memcpy(s.xmm[1].q, qvals, 64);

    Evex e; e.mm = 2; e.pp = 1; e.W = true; e.opcode = 0xC4;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    add_evex_rr_tests(tests, cat, "VPCONFLICTQ", e, s, 0x2, 0x55);
  }

  // =====================================================================
  // VPMADD52LUQ/HUQ: multiply-add unsigned 52-bit integers
  // EVEX.66.0F38.W1 B4 /r (VPMADD52LUQ)
  // EVEX.66.0F38.W1 B5 /r (VPMADD52HUQ)
  // =====================================================================
  {
    ArchState s = {};
    for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 100;  // accumulator
    for (int i = 0; i < 8; i++) s.xmm[1].q[i] = 0x1000 * (i + 1);
    for (int i = 0; i < 8; i++) s.xmm[2].q[i] = 0x2000 * (i + 1);

    Evex e; e.mm = 2; e.pp = 1; e.W = true; e.reg = 0; e.vvvv = 1; e.rm = 2;
    e.opcode = 0xB4;
    add_evex_rr_tests(tests, cat, "VPMADD52LUQ", e, s, 0x7, 0x55);
    e.opcode = 0xB5;
    add_evex_rr_tests(tests, cat, "VPMADD52HUQ", e, s, 0x7, 0x55);
  }

  // =====================================================================
  // GF2P8: Galois Field operations
  // VGF2P8MULB:       EVEX.66.0F38.W0 CF /r
  // VGF2P8AFFINEQB:   EVEX.66.0F3A.W1 CE /r ib
  // VGF2P8AFFINEINVQB: EVEX.66.0F3A.W1 CF /r ib
  // =====================================================================
  {
    ArchState s = {};
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[1].q)[i] = i + 1;
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[2].q)[i] = 0x53;

    Evex e; e.mm = 2; e.pp = 1; e.W = false; e.opcode = 0xCF;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    add_evex_rr_tests(tests, cat, "VGF2P8MULB", e, s, 0x6, 0xAAAAAAAA);
  }
  {
    ArchState s = {};
    // Matrix in qword-granularity per lane
    for (int i = 0; i < 8; i++) s.xmm[1].q[i] = 0x0102030405060708ULL;
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[2].q)[i] = i + 1;

    Evex e; e.mm = 3; e.pp = 1; e.W = true; e.reg = 0; e.vvvv = 1; e.rm = 2;
    e.opcode = 0xCE;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VGF2P8AFFINEQB ") + vl[ll],
                       cat, e.encode_rr_imm(0x00), s, FL_ALL, 0x7, false});
    }
    e.opcode = 0xCF;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VGF2P8AFFINEINVQB ") + vl[ll],
                       cat, e.encode_rr_imm(0x00), s, FL_ALL, 0x7, false});
    }
  }

  // =====================================================================
  // VPMULTISHIFTQB: multishift bytes from qword
  // EVEX.66.0F38.W1 83 /r
  // =====================================================================
  {
    ArchState s = {};
    for (int i = 0; i < 8; i++) s.xmm[1].q[i] = 0x0706050403020100ULL + i * 8;
    for (int i = 0; i < 8; i++) s.xmm[2].q[i] = 0xFEDCBA9876543210ULL;

    Evex e; e.mm = 2; e.pp = 1; e.W = true; e.opcode = 0x83;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    add_evex_rr_tests(tests, cat, "VPMULTISHIFTQB", e, s, 0x6, 0xAAAAAAAA);
  }

  // =====================================================================
  // VDBPSADBW: double block packed sum of absolute differences
  // EVEX.66.0F3A.W0 42 /r ib
  // =====================================================================
  {
    ArchState s = {};
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[1].q)[i] = i;
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[2].q)[i] = 64 + i;

    Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = 0x42;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VDBPSADBW ") + vl[ll],
                       cat, e.encode_rr_imm(0), s, FL_ALL, 0x7, false});
    }
  }

  // =====================================================================
  // VPSHLDW/D/Q: concatenate and shift left (with immediate)
  // EVEX.66.0F3A.W1 70 /r ib (VPSHLDW)
  // EVEX.66.0F3A.W0 71 /r ib (VPSHLDD)
  // EVEX.66.0F3A.W1 71 /r ib (VPSHLDQ)
  // VPSHRDW/D/Q: concatenate and shift right
  // EVEX.66.0F3A.W1 72 /r ib (VPSHRDW)
  // EVEX.66.0F3A.W0 73 /r ib (VPSHRDD)
  // EVEX.66.0F3A.W1 73 /r ib (VPSHRDQ)
  // =====================================================================
  {
    ArchState s = {};
    for (int i = 0; i < 32; i++) s.xmm[1].set<u16>(i, 0x1234);
    for (int i = 0; i < 32; i++) s.xmm[2].set<u16>(i, 0x5678);

    Evex e; e.mm = 3; e.pp = 1; e.reg = 0; e.vvvv = 1; e.rm = 2;

    struct { const char *name; u8 opcode; bool W; } shld_shrd[] = {
      {"VPSHLDW", 0x70, true},  {"VPSHRDW", 0x72, true},
      {"VPSHLDD", 0x71, false}, {"VPSHRDD", 0x73, false},
      {"VPSHLDQ", 0x71, true},  {"VPSHRDQ", 0x73, true},
    };
    for (const auto &ss : shld_shrd) {
      e.W = ss.W; e.opcode = ss.opcode;
      int bytes = (ss.opcode & 1) ? (ss.W ? 8 : 4) : 2;
      e.LL = 2;
      add_evex_page_tests(tests, cat, ss.name, e, GUEST_MEM_SIZE - bytes, 1, 2, 4);
      for (int ll = 0; ll <= 2; ll++) {
        const char *vl[] = {"xmm", "ymm", "zmm"};
        e.LL = ll; e.aaa = 0; e.z = false;
        tests.push_back({std::string(ss.name) + " " + vl[ll],
                         cat, e.encode_rr_imm(4), s, FL_ALL, 0x7, false});
      }
    }
  }

  // =====================================================================
  // VPSHLDVW/D/Q: variable concatenate-shift-left
  // EVEX.66.0F38.W1 70 /r (VPSHLDVW)
  // EVEX.66.0F38.W0 71 /r (VPSHLDVD)
  // EVEX.66.0F38.W1 71 /r (VPSHLDVQ)
  // VPSHRDVW/D/Q: variable concatenate-shift-right
  // EVEX.66.0F38.W1 72 /r (VPSHRDVW)
  // EVEX.66.0F38.W0 73 /r (VPSHRDVD)
  // EVEX.66.0F38.W1 73 /r (VPSHRDVQ)
  // =====================================================================
  {
    ArchState s = {};
    for (int i = 0; i < 32; i++) s.xmm[0].set<u16>(i, 0x1234);
    for (int i = 0; i < 32; i++) s.xmm[1].set<u16>(i, 0x5678);
    for (int i = 0; i < 32; i++) s.xmm[2].set<u16>(i, 4);

    Evex e; e.mm = 2; e.pp = 1; e.reg = 0; e.vvvv = 1; e.rm = 2;

    struct { const char *name; u8 opcode; bool W; } shldv[] = {
      {"VPSHLDVW", 0x70, true},  {"VPSHRDVW", 0x72, true},
      {"VPSHLDVD", 0x71, false}, {"VPSHRDVD", 0x73, false},
      {"VPSHLDVQ", 0x71, true},  {"VPSHRDVQ", 0x73, true},
    };
    for (const auto &ss : shldv) {
      e.W = ss.W; e.opcode = ss.opcode;
      add_evex_rr_tests(tests, cat, ss.name, e, s, 0x7, 0x55555555);
      int bytes = (ss.opcode & 1) ? (ss.W ? 8 : 4) : 2;
      e.LL = 2;
      add_evex_page_tests(tests, cat, ss.name, e, GUEST_MEM_SIZE - bytes, 1, 2);
    }
  }

  // =====================================================================
  // VCOMPRESSPD/PS: compress packed elements using writemask
  // EVEX.66.0F38.W1 8A /r (VCOMPRESSPD)
  // EVEX.66.0F38.W0 8A /r (VCOMPRESSPS)
  // VPCOMPRESSD: EVEX.66.0F38.W0 8B /r
  // VPCOMPRESSQ: EVEX.66.0F38.W1 8B /r
  // VPCOMPRESSB: EVEX.66.0F38.W0 63 /r
  // VPCOMPRESSW: EVEX.66.0F38.W1 63 /r
  // =====================================================================
  {
    ArchState s = {};
    for (int i = 0; i < 16; i++) s.xmm[1].set<u32>(i, 0x100 * (i + 1));

    struct { const char *name; u8 opcode; bool W; u32 kmask; } compress[] = {
      {"VCOMPRESSPS",  0x8A, false, 0xAAAA},
      {"VCOMPRESSPD",  0x8A, true,  0x55},
      {"VPCOMPRESSD",  0x8B, false, 0xAAAA},
      {"VPCOMPRESSQ",  0x8B, true,  0x55},
      {"VPCOMPRESSB",  0x63, false, 0xAAAAAAAA},
      {"VPCOMPRESSW",  0x63, true,  0x55555555},
    };
    for (const auto &c : compress) {
      Evex e; e.mm = 2; e.pp = 1; e.W = c.W; e.opcode = c.opcode;
      e.reg = 1; e.vvvv = 0; e.rm = 0;  // src=reg(xmm1), dst=rm(xmm0)
      add_evex_rr_tests(tests, cat, c.name, e, s, 0x2, c.kmask);
    }
  }

  // =====================================================================
  // VEXPANDPD/PS: expand packed elements using writemask
  // EVEX.66.0F38.W1 88 /r (VEXPANDPD)
  // EVEX.66.0F38.W0 88 /r (VEXPANDPS)
  // VPEXPANDD: EVEX.66.0F38.W0 89 /r
  // VPEXPANDQ: EVEX.66.0F38.W1 89 /r
  // VPEXPANDB: EVEX.66.0F38.W0 62 /r
  // VPEXPANDW: EVEX.66.0F38.W1 62 /r
  // =====================================================================
  {
    ArchState s = {};
    for (int i = 0; i < 16; i++) s.xmm[1].set<u32>(i, 0x100 * (i + 1));

    struct { const char *name; u8 opcode; bool W; u32 kmask; } expand[] = {
      {"VEXPANDPS",  0x88, false, 0xAAAA},
      {"VEXPANDPD",  0x88, true,  0x55},
      {"VPEXPANDD",  0x89, false, 0xAAAA},
      {"VPEXPANDQ",  0x89, true,  0x55},
      {"VPEXPANDB",  0x62, false, 0xAAAAAAAA},
      {"VPEXPANDW",  0x62, true,  0x55555555},
    };
    std::vector<u8> data(64);
    for (int i = 0; i < 64; i++) data[i] = i + 1;
    for (const auto &x : expand) {
      Evex e; e.mm = 2; e.pp = 1; e.W = x.W; e.opcode = x.opcode;
      e.reg = 0; e.vvvv = 0; e.rm = 1;
      add_evex_rr_tests(tests, cat, x.name, e, s, 0x2, x.kmask);
      add_evex_rm_tests(tests, cat, x.name, e, {.rdi = DATA_ADDR}, 0, data, x.kmask);

      // One element fits. Even the highest destination lane reads it
      // from the base address. Selecting a second lane crosses the page.
      e.LL = 2;
      int bytes = (x.opcode == 0x62 ? 1 : 4) << x.W;
      u64 high = 1ULL << (64 / bytes - 1);
      add_evex_page_tests(tests, cat, x.name, e, GUEST_MEM_SIZE - bytes, high, high | 1);
      add_evex_page_tests(tests, cat, x.name, e, GUEST_MEM_SIZE, 0, 1);
    }
  }

  // =====================================================================
  // VCMPPS/PD: packed FP compare with immediate predicate → k-register
  // EVEX.NP.0F.W0 C2 /r ib (VCMPPS)
  // EVEX.66.0F.W1 C2 /r ib (VCMPPD)
  // =====================================================================
  {
    Evex e; e.opcode = 0xC2; e.vvvv = 1;
    add_evex_page_tests(tests, cat, "VCMPPS", e, GUEST_MEM_SIZE - 4, 1, 2, 0);
    e.pp = 1; e.W = true;
    add_evex_page_tests(tests, cat, "VCMPPD", e, GUEST_MEM_SIZE - 8, 1, 2, 0);
    e.pp = 2; e.W = false;
    add_evex_page_tests(tests, cat, "VCMPSS", e, GUEST_MEM_SIZE, 2, 1, 0);
    e.pp = 3; e.W = true;
    add_evex_page_tests(tests, cat, "VCMPSD", e, GUEST_MEM_SIZE, 2, 1, 0);
  }
  {
    static const std::vector<u8> kmovq_k0_rax = {0xC4, 0xE1, 0xFB, 0x93, 0xC0};

    ArchState s = {};
    float ps1[] = {1.0f, 5.0f, 3.0f, 5.0f, 5.0f, 2.0f, 7.0f, 5.0f,
                   1.0f, 5.0f, 3.0f, 5.0f, 5.0f, 2.0f, 7.0f, 5.0f};
    float ps2[] = {5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f,
                   5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f};
    memcpy(s.xmm[1].q, ps1, 64);
    memcpy(s.xmm[2].q, ps2, 64);

    Evex e; e.mm = 1; e.pp = 0; e.W = false; e.opcode = 0xC2;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      // imm=0: EQ
      auto code = e.encode_rr_imm(0);
      code.insert(code.end(), kmovq_k0_rax.begin(), kmovq_k0_rax.end());
      tests.push_back({std::string("VCMPPS EQ ") + vl[ll], cat, code, s, FL_ALL, 0, false});
      // imm=1: LT
      code = e.encode_rr_imm(1);
      code.insert(code.end(), kmovq_k0_rax.begin(), kmovq_k0_rax.end());
      tests.push_back({std::string("VCMPPS LT ") + vl[ll], cat, code, s, FL_ALL, 0, false});
    }
  }
  {
    static const std::vector<u8> kmovq_k0_rax = {0xC4, 0xE1, 0xFB, 0x93, 0xC0};

    ArchState s = {};
    double pd1[] = {1.0, 5.0, 3.0, 5.0, 5.0, 2.0, 7.0, 5.0};
    double pd2[] = {5.0, 5.0, 5.0, 5.0, 5.0, 5.0, 5.0, 5.0};
    memcpy(s.xmm[1].q, pd1, 64);
    memcpy(s.xmm[2].q, pd2, 64);

    Evex e; e.mm = 1; e.pp = 1; e.W = true; e.opcode = 0xC2;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      auto code = e.encode_rr_imm(0);
      code.insert(code.end(), kmovq_k0_rax.begin(), kmovq_k0_rax.end());
      tests.push_back({std::string("VCMPPD EQ ") + vl[ll], cat, code, s, FL_ALL, 0, false});
      code = e.encode_rr_imm(1);
      code.insert(code.end(), kmovq_k0_rax.begin(), kmovq_k0_rax.end());
      tests.push_back({std::string("VCMPPD LT ") + vl[ll], cat, code, s, FL_ALL, 0, false});
    }
  }

  // =====================================================================
  add_getexp_tests<u16>(tests, "H", 0x8000, 0x7C00, 0x3C00, 0x0200);
  add_getexp_tests<u32>(tests, "S", 0x80000000, 0x7F800000, 0x3F800000, 0x00400000);
  add_getexp_tests<u64>(tests, "D", 0x8000000000000000, 0x7FF0000000000000,
                        0x3FF0000000000000, 0x0008000000000000);

  // VGETEXPPS/PD: extract FP exponents
  // EVEX.66.0F38.W0 42 /r (VGETEXPPS)
  // EVEX.66.0F38.W1 42 /r (VGETEXPPD)
  // VSCALEFPS/PD: scale FP by integer exponents
  // EVEX.66.0F38.W0 2C /r (VSCALEFPS)
  // EVEX.66.0F38.W1 2C /r (VSCALEFPD)
  // =====================================================================
  {
    ArchState s = {};
    float vals[] = {1.0f, 2.0f, 4.0f, 8.0f, 0.5f, 0.25f, 16.0f, 64.0f,
                    1.0f, 2.0f, 4.0f, 8.0f, 0.5f, 0.25f, 16.0f, 64.0f};
    memcpy(s.xmm[1].q, vals, 64);

    Evex e; e.mm = 2; e.pp = 1; e.W = false; e.opcode = 0x42;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    add_evex_rr_tests(tests, cat, "VGETEXPPS", e, s, 0x2, 0xAAAA);
  }
  {
    ArchState s = {};
    double vals[] = {1.0, 2.0, 4.0, 8.0, 0.5, 0.25, 16.0, 64.0};
    memcpy(s.xmm[1].q, vals, 64);

    Evex e; e.mm = 2; e.pp = 1; e.W = true; e.opcode = 0x42;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    add_evex_rr_tests(tests, cat, "VGETEXPPD", e, s, 0x2, 0x55);
  }
  {
    ArchState s = {};
    float vals[] = {1.0f, 2.0f, 0.5f, 4.0f, 1.0f, 2.0f, 0.5f, 4.0f,
                    1.0f, 2.0f, 0.5f, 4.0f, 1.0f, 2.0f, 0.5f, 4.0f};
    float exps[] = {2.0f, 3.0f, -1.0f, 0.0f, 2.0f, 3.0f, -1.0f, 0.0f,
                    2.0f, 3.0f, -1.0f, 0.0f, 2.0f, 3.0f, -1.0f, 0.0f};
    memcpy(s.xmm[1].q, vals, 64);
    memcpy(s.xmm[2].q, exps, 64);

    Evex e; e.mm = 2; e.pp = 1; e.W = false; e.opcode = 0x2C;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    add_evex_rr_tests(tests, cat, "VSCALEFPS", e, s, 0x6, 0xAAAA);
  }
  {
    ArchState s = {};
    double vals[] = {1.0, 2.0, 0.5, 4.0, 1.0, 2.0, 0.5, 4.0};
    double exps[] = {2.0, 3.0, -1.0, 0.0, 2.0, 3.0, -1.0, 0.0};
    memcpy(s.xmm[1].q, vals, 64);
    memcpy(s.xmm[2].q, exps, 64);

    Evex e; e.mm = 2; e.pp = 1; e.W = true; e.opcode = 0x2C;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    add_evex_rr_tests(tests, cat, "VSCALEFPD", e, s, 0x6, 0x55);
  }

  {
    // The first product is exactly 4 despite 2^128 overflowing in f32.
    // Other lanes exercise an inexact tiny result, sNaN and overflow.
    ArchState s;
    s.xmm[1] = xmm_from_u64(0x0000000100800000, 0x7F7FFFFF7F800001);
    s.xmm[2] = xmm_from_u64(0xBF80000043000000, 0x3F80000000000000);
    for (bool daz : {false, true}) {
      s.mxcsr = daz ? 0x1FC0 : 0x1F80;
      for (int mask : {1, 2, 4, 8, 15}) {
        s.kregs[1] = mask;
        for (bool sae : {false, true}) {
          Evex e{.mm = 2, .pp = 1, .LL = 2, .aaa = 1, .b = sae, .vvvv = 1,
                 .rm = 2, .opcode = 0x2C};
          auto desc = std::format(" DAZ={} k1={:#x} SAE={}", daz, mask, sae);
          tests.push_back({"VSCALEFPS" + desc, cat, e.encode_rr(), s});
          e.opcode = 0x42; e.vvvv = 0; e.rm = 1;
          tests.push_back({"VGETEXPPS" + desc, cat, e.encode_rr(), s});
        }
      }
    }
  }

  // =====================================================================
  // VRCP14PS/PD: approximate reciprocal
  // EVEX.66.0F38.W0 4C /r (VRCP14PS)
  // EVEX.66.0F38.W1 4C /r (VRCP14PD)
  // VRSQRT14PS/PD: approximate reciprocal square root
  // EVEX.66.0F38.W0 4E /r (VRSQRT14PS)
  // EVEX.66.0F38.W1 4E /r (VRSQRT14PD)
  // =====================================================================
  {
    ArchState s = {};
    float vals[] = {1.0f, 2.0f, 4.0f, 8.0f, 0.5f, 0.25f, 16.0f, 64.0f,
                    1.0f, 2.0f, 4.0f, 8.0f, 0.5f, 0.25f, 16.0f, 64.0f};
    memcpy(s.xmm[1].q, vals, 64);

    Evex e; e.mm = 2; e.pp = 1; e.reg = 0; e.vvvv = 0; e.rm = 1;
    e.W = false; e.opcode = 0x4C;
    add_evex_rr_tests(tests, cat, "VRCP14PS", e, s, 0x2, 0xAAAA);
    e.W = false; e.opcode = 0x4E;
    add_evex_rr_approx_tests(tests, cat, "VRSQRT14PS", e, s, 0x2, 32);
  }
  // VRCP14PD/VRSQRT14PD need f64 source data
  {
    ArchState s = {};
    double vals[] = {1.0, 2.0, 4.0, 8.0, 0.5, 0.25, 16.0, 64.0};
    memcpy(s.xmm[1].q, vals, 64);

    Evex e; e.mm = 2; e.pp = 1; e.reg = 0; e.vvvv = 0; e.rm = 1;
    e.W = true; e.opcode = 0x4C;
    add_evex_rr_tests(tests, cat, "VRCP14PD", e, s, 0x2, 0xAA);
    e.W = true; e.opcode = 0x4E;
    add_evex_rr_approx_tests(tests, cat, "VRSQRT14PD", e, s, 0x2, 64);
  }

  // Lane 0 is exact. Lane 1 signals invalid and lane 2 is inexact for
  // rounding up (also for the subtraction in VREDUCE). Check k1 and SAE
  // separately with a sticky flag already set.
  {
    Evex e{.mm = 3, .pp = 1, .LL = 2, .aaa = 1, .rm = 2};
    ArchState s;
    s.mxcsr |= 4;
    s.xmm[1] = xmm_from_u64(0x400000003F800000, 0x800000003F800000);
    s.xmm[2] = xmm_from_u64(0x7F8000053F800000, 0x0000000000000001);
    auto check = [&](const char *name, u8 opcode, int src1, u8 imm) {
      e.opcode = opcode;
      e.vvvv = src1;
      for (int mask : {1, 2, 4, 15}) {
        s.kregs[1] = mask;
        for (bool sae : {false, true}) {
          e.b = sae;
          tests.push_back({std::format("{} flags k1={:#x} SAE={}", name, mask, sae),
                           cat, e.encode_rr_imm(imm), s});
        }
      }
    };
    check("VRNDSCALEPS", 0x08, 0, 2);
    check("VREDUCEPS", 0x56, 0, 2);
    check("VGETMANTPS", 0x26, 0, 8);
    check("VRANGEPS", 0x50, 1, 4);
  }

  add_rndscale_tests<u16>(tests, "H", 0x8000, 0x7C00, 0x3C00, 0x0200);
  add_rndscale_tests<u32>(tests, "S", 0x80000000, 0x7F800000, 0x3F800000, 0x00400000);
  add_rndscale_tests<u64>(tests, "D", 0x8000000000000000, 0x7FF0000000000000,
                          0x3FF0000000000000, 0x0008000000000000);

  // VRNDSCALEPS: EVEX.66.0F3A.W0 08 /r ib
  // VRNDSCALEPD: EVEX.66.0F3A.W1 09 /r ib
  {
    ArchState s = {};
    float vals[] = {1.3f, 2.7f, -1.5f, 3.9f, -0.1f, 4.5f, -2.2f, 8.8f,
                    1.3f, 2.7f, -1.5f, 3.9f, -0.1f, 4.5f, -2.2f, 8.8f};
    memcpy(s.xmm[1].q, vals, 64);

    Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = 0x08;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VRNDSCALEPS ") + vl[ll],
                       cat, e.encode_rr_imm(0x00), s, FL_ALL, 0x3, false});
    }
  }
  {
    ArchState s = {};
    double vals[] = {1.3, 2.7, -1.5, 3.9, -0.1, 4.5, -2.2, 8.8};
    memcpy(s.xmm[1].q, vals, 64);

    Evex e; e.mm = 3; e.pp = 1; e.W = true; e.opcode = 0x09;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VRNDSCALEPD ") + vl[ll],
                       cat, e.encode_rr_imm(0x00), s, FL_ALL, 0x3, false});
    }
  }

  // A tiny input reduces to itself before flushing. With FTZ set and
  // UM clear, Intel flushes the result and AMD keeps it. Check the sign,
  // precision flag, unmasked precision exception and its suppression.
  for (bool w : {false, true}) {
    for (bool scalar : {false, true}) {
      const char *suffix = scalar ? (w ? "SD" : "SS") : (w ? "PD" : "PS");
      Evex e{.mm = 3, .pp = 1, .W = w, .vvvv = scalar ? 1 : 0, .rm = 2,
             .opcode = u8(scalar ? 0x57 : 0x56)};
      for (u32 csr : {0x1780, 0x9F80, 0x9780, 0x8780, 0x97C0}) {
        ArchState s;
        s.mxcsr = csr;
        s.xmm[2] = {};
        s.xmm[2].q[0] = w ? 0x8000000000000001ULL : 0x0000000180000001ULL;
        for (u8 imm : {0, 8}) {
          TestCase tc{std::format("VREDUCE{} MXCSR={:#x} imm={}", suffix, csr, imm),
                      "VREDUCE FTZ", e.encode_rr_imm(imm), s};
          tc.may_fault = !(csr & 0x1000);
          tests.push_back(tc);
        }
      }
    }
  }

  // VREDUCEPS: EVEX.66.0F3A.W0 56 /r ib
  // VREDUCEPD: EVEX.66.0F3A.W1 56 /r ib
  {
    ArchState s = {};
    float vals[] = {3.14f, 6.28f, -1.5f, 100.9f, 0.5f, -255.1f, 0.0f, -1.0f,
                    3.14f, 6.28f, -1.5f, 100.9f, 0.5f, -255.1f, 0.0f, -1.0f};
    memcpy(s.xmm[1].q, vals, 64);

    Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = 0x56;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VREDUCEPS ") + vl[ll],
                       cat, e.encode_rr_imm(0x08), s, FL_ALL, 0x3, false});
    }
  }
  {
    ArchState s = {};
    double vals[] = {3.14, 6.28, -1.5, 100.9, 0.5, -255.1, 0.0, -1.0};
    memcpy(s.xmm[1].q, vals, 64);

    Evex e; e.mm = 3; e.pp = 1; e.W = true; e.opcode = 0x56;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VREDUCEPD ") + vl[ll],
                       cat, e.encode_rr_imm(0x08), s, FL_ALL, 0x3, false});
    }
  }

  // VRANGEPS: EVEX.66.0F3A.W0 50 /r ib
  // VRANGEPD: EVEX.66.0F3A.W1 50 /r ib
  {
    ArchState s = {};
    float v1[] = {1.0f, 5.0f, -3.0f, 10.0f, 1.0f, 5.0f, -3.0f, 10.0f,
                  1.0f, 5.0f, -3.0f, 10.0f, 1.0f, 5.0f, -3.0f, 10.0f};
    float v2[] = {3.0f, 2.0f, -1.0f, 7.0f, 3.0f, 2.0f, -1.0f, 7.0f,
                  3.0f, 2.0f, -1.0f, 7.0f, 3.0f, 2.0f, -1.0f, 7.0f};
    memcpy(s.xmm[1].q, v1, 64);
    memcpy(s.xmm[2].q, v2, 64);

    Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = 0x50;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VRANGEPS ") + vl[ll],
                       cat, e.encode_rr_imm(0), s, FL_ALL, 0x7, false});
    }
  }
  {
    ArchState s = {};
    double v1[] = {1.0, 5.0, -3.0, 10.0, 1.0, 5.0, -3.0, 10.0};
    double v2[] = {3.0, 2.0, -1.0, 7.0, 3.0, 2.0, -1.0, 7.0};
    memcpy(s.xmm[1].q, v1, 64);
    memcpy(s.xmm[2].q, v2, 64);

    Evex e; e.mm = 3; e.pp = 1; e.W = true; e.opcode = 0x50;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VRANGEPD ") + vl[ll],
                       cat, e.encode_rr_imm(0), s, FL_ALL, 0x7, false});
    }
  }

  // VGETMANT must preserve a NaN payload and distinguish negative
  // zero, negative infinity and negative finite inputs.
  {
    auto check = [&]<typename T>(const char *name, T sign, T inf, T one, T quiet) {
      Evex e; e.mm = 3; e.pp = sizeof(T) == 2 ? 0 : 1; e.W = sizeof(T) == 8;
      e.opcode = 0x26; e.LL = 2; e.rm = 1;
      T vals[] = {0, sign, inf, T(sign | inf), T(inf | quiet | 5),
                  T(sign | inf | 3), 3, T(sign | 3)};
      T nums[] = {one, T(sign | one), T(one | quiet), T(sign | one | quiet),
                  T(one + 2 * quiet), T(one - 2 * quiet), T(2 * quiet - 1), 1};
      for (bool daz : {false, true}) {
        for (bool special : {false, true}) {
          ArchState s;
          s.mxcsr = 0x1F80 | (daz ? 0x40 : 0);
          for (unsigned i = 0; i < 64 / sizeof(T); i++)
            s.xmm[1].set<T>(i, (special ? vals : nums)[i % 8]);
          for (int imm = 0; imm < 16; imm++)
            tests.push_back({std::format("{} {} DAZ={} imm={}", name,
                                         special ? "special" : "finite", daz, imm),
                             cat, e.encode_rr_imm(imm), s, FL_ALL, 0x3, false});
        }
      }
    };
    check("VGETMANTPH", u16(0x8000), u16(0x7C00), u16(0x3C00), u16(0x0200));
    check("VGETMANTPS", 0x80000000U, 0x7F800000U, 0x3F800000U, 0x00400000U);
    check("VGETMANTPD", 0x8000000000000000ULL, 0x7FF0000000000000ULL,
          0x3FF0000000000000ULL, 0x0008000000000000ULL);
  }

  // VGETMANTPS: EVEX.66.0F3A.W0 26 /r ib
  // VGETMANTPD: EVEX.66.0F3A.W1 26 /r ib
  {
    ArchState s = {};
    float vals[] = {1.5f, 2.5f, 4.0f, 8.0f, 0.5f, 0.25f, 16.0f, 64.0f,
                    1.5f, 2.5f, 4.0f, 8.0f, 0.5f, 0.25f, 16.0f, 64.0f};
    memcpy(s.xmm[1].q, vals, 64);

    Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = 0x26;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VGETMANTPS ") + vl[ll],
                       cat, e.encode_rr_imm(0), s, FL_ALL, 0x3, false});
    }
  }
  {
    ArchState s = {};
    double vals[] = {1.5, 2.5, 4.0, 8.0, 0.5, 0.25, 16.0, 64.0};
    memcpy(s.xmm[1].q, vals, 64);

    Evex e; e.mm = 3; e.pp = 1; e.W = true; e.opcode = 0x26;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VGETMANTPD ") + vl[ll],
                       cat, e.encode_rr_imm(0), s, FL_ALL, 0x3, false});
    }
  }

  // =====================================================================
  // VPCLMULQDQ: EVEX.66.0F3A.WIG 44 /r ib (VPCLMULQDQ + AVX512VL/F)
  // Carry-less multiply of one quadword per 128-bit lane; imm8[0] and
  // imm8[4] select the quadwords.  No opmask, so only unmasked forms.
  // =====================================================================
  {
    ArchState s = {};
    for (int i = 0; i < 8; i++) {
      s.xmm[1].q[i] = 0x0123456789ABCDEFULL * (2 * i + 1);
      s.xmm[2].q[i] = 0x8000000000000001ULL >> i;
    }
    Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = 0x44;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    const char *vl[] = {"xmm", "ymm", "zmm"};
    for (int ll = 0; ll <= 2; ll++) {
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VPCLMULQDQ ") + vl[ll] + " imm=0x00",
                       cat, e.encode_rr_imm(0x00), s, FL_ALL, 0x7, false});
      tests.push_back({std::string("VPCLMULQDQ ") + vl[ll] + " imm=0x01",
                       cat, e.encode_rr_imm(0x01), s, FL_ALL, 0x7, false});
      tests.push_back({std::string("VPCLMULQDQ ") + vl[ll] + " imm=0x10",
                       cat, e.encode_rr_imm(0x10), s, FL_ALL, 0x7, false});
      tests.push_back({std::string("VPCLMULQDQ ") + vl[ll] + " imm=0x11",
                       cat, e.encode_rr_imm(0x11), s, FL_ALL, 0x7, false});
    }
  }

  // =====================================================================
  // VBROADCASTI32X2: EVEX.66.0F38.W0 59 /r (xmm/ymm/zmm) and
  // VBROADCASTF32X2: EVEX.66.0F38.W0 19 /r (ymm/zmm only) [AVX512DQ]
  // Broadcast the low dword pair of xmm/m64; writemask per dword.
  // =====================================================================
  {
    ArchState s = {};
    s.xmm[1] = xmm_from_u64(0x2222222211111111, 0x4444444433333333);
    Evex e; e.mm = 2; e.pp = 1; e.W = false; e.reg = 0; e.vvvv = 0; e.rm = 1;
    e.opcode = 0x59;
    add_evex_rr_tests(tests, cat, "VBROADCASTI32X2", e, s, 0x2, 0xAAAA);
    e.opcode = 0x19;
    const char *vl[] = {"xmm", "ymm", "zmm"};
    for (int ll = 1; ll <= 2; ll++) {
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VBROADCASTF32X2 ") + vl[ll], cat, e.encode_rr(), s, FL_ALL, 0x3, false});
      e.aaa = 1; e.z = true;
      tests.push_back({std::string("VBROADCASTF32X2 ") + vl[ll] + " {k1}{z}", cat,
                       concat(set_kmask(0x5555), e.encode_rr()), s, FL_ALL, 0x3, false});
    }
  }

  // =====================================================================
  // VP2INTERSECTD/Q: EVEX.F2.0F38.W0/W1 68 /r -> even/odd mask-register pair
  // =====================================================================
  {
    ArchState s = {};
    for (int i = 0; i < 16; i++) {
      s.xmm[1].set<u32>(i, (i * 5) % 11);
      s.xmm[2].set<u32>(i, (i * 3 + 1) % 9);
    }
    const char *vl[] = {"xmm", "ymm", "zmm"};
    for (int w = 0; w <= 1; w++) {
      for (int ll = 0; ll <= 2; ll++) {
        Evex e; e.mm = 2; e.pp = 3; e.W = w; e.opcode = 0x68;
        e.reg = 3; e.vvvv = 1; e.rm = 2; e.LL = ll;  // k3 encodes the k2/k3 pair
        TestCase tc = {std::string(w ? "VP2INTERSECTQ " : "VP2INTERSECTD ") + vl[ll] + " -> k2/k3",
                       cat, e.encode_rr(), s, FL_ALL, 0x0, false};
        tc.kreg_mask = (1 << 2) | (1 << 3);
        tests.push_back(std::move(tc));
      }
    }
  }

  // =====================================================================
  // Each VFIXUPIMM exception-control bit has its own input class.
  // Select individual lanes to distinguish invalid and divide by zero.
  {
    Evex e{.mm = 3, .pp = 1, .LL = 2, .aaa = 1, .vvvv = 1, .rm = 2, .opcode = 0x54};
    ArchState s;
    s.xmm[1] = xmm_from_u64(0x3F80000000000000, 0x800000017F800001);
    s.xmm[2] = xmm_from_u64(0x1111111111111211, 0x1111111111111111);
    for (bool daz : {false, true}) {
      s.mxcsr = daz ? 0x1FC0 : 0x1F80;
      for (int mask : {1, 2, 4, 8}) {
        s.kregs[1] = mask;
        for (int imm : {0x05, 0x5A, 0xFF})
          tests.push_back({std::format("VFIXUPIMMPS DAZ={} k1={:#x} imm={:#x}", daz, mask, imm),
                           cat, e.encode_rr_imm(imm), s});
      }
    }
  }

  // VFIXUPIMMPS/PD v {k}{z}, v, v/m/bcst, imm8    EVEX.66.0F3A.W0/W1 54
  // VFPCLASSSS/SD k {k}, xmm/m32/m64, imm8         EVEX.66.0F3A.W0/W1 67
  // Scatters (EVEX.66.0F38 A0-A3) and gathers (90-93) with VSIB addressing
  // =====================================================================
  {
    const char *vl_name[] = {"xmm", "ymm", "zmm"};

    // VFIXUPIMM: the destination is also an input (response 0 keeps it), the
    // first source supplies the values to classify, and the second source is
    // the response table with one nibble per token type.  The lanes of src1
    // cover all eight token types; the table maps each type to a different
    // response, and a second table exercises the remaining responses.
    {
      ArchState s;
      float f32[16] = {0};
      double f64[8];
      u32 fq, fs;
      fq = 0x7FC00001; memcpy(&f32[0], &fq, 4);          // QNaN
      fs = 0x7F800001; memcpy(&f32[1], &fs, 4);          // SNaN
      f32[2] = 0.0f; f32[3] = 1.0f; f32[4] = -INFINITY; f32[5] = INFINITY;
      f32[6] = -3.5f; f32[7] = 2.25f; f32[8] = -0.0f; f32[9] = 100.0f;
      u32 fd = 0x00000001; memcpy(&f32[10], &fd, 4);     // denormal
      f32[11] = -1.0f; f32[12] = 1.0f; f32[13] = -1e30f; f32[14] = 0.5f; f32[15] = -0.0f;
      u64 dq = 0x7FF8000000000001ULL, ds = 0x7FF0000000000001ULL, dd = 1;
      memcpy(&f64[0], &dq, 8); memcpy(&f64[1], &ds, 8);
      f64[2] = 0.0; f64[3] = 1.0; f64[4] = -INFINITY; f64[5] = INFINITY; f64[6] = -3.5; f64[7] = 2.25;
      (void)dd;
      // token order: QNAN, SNAN, ZERO, POS_ONE, NEG_INF, POS_INF, NEG_VALUE, POS_VALUE
      // Response 2, QNaN(tsrc), is used only for NaN tokens: the SDM does
      // not define QNaN() of a non-NaN input.
      const u32 table_a = 0xFEDCBA98u;  // responses F..8 for tokens 7..0
      const u32 table_b = 0x76543102u;  // responses 7..3 for tokens 7..3, then 1, 0, 2
      const u32 table_c = 0x61D3C0A4u;  // a mixed table

      for (int w = 0; w <= 1; w++) {
        ArchState in = s;
        if (w) {
          memcpy(in.xmm[1].q, f64, 64);
          for (int i = 0; i < 8; i++) in.xmm[0].q[i] = 0x4000000000000000ULL + i;  // dst input: 2.0 + i ulp
        } else {
          memcpy(in.xmm[1].q, f32, 64);
          for (int i = 0; i < 16; i++) in.xmm[0].set<u32>(i, 0x40000000u + i);
        }
        Evex e; e.mm = 3; e.pp = 1; e.W = w; e.opcode = 0x54; e.reg = 0; e.vvvv = 1; e.rm = 2;
        for (u32 table : {table_a, table_b, table_c}) {
          ArchState t = in;
          if (w) for (int i = 0; i < 8; i++) t.xmm[2].q[i] = table;
          else for (int i = 0; i < 16; i++) t.xmm[2].set<u32>(i, table);
          t = with_vector_inputs(t, 0x7);
          for (int ll = 0; ll <= 2; ll++) {
            e.LL = ll;
            std::string name = std::format("{} {} table={:#x}", w ? "VFIXUPIMMPD" : "VFIXUPIMMPS", vl_name[ll], table);
            e.aaa = 0; e.z = false;
            tests.push_back({name, cat, e.encode_rr_imm(0), t, FL_ALL, 0, false});
            // imm8 bits only select which exceptions to signal; with all
            // SIMD exceptions masked they change MXCSR flags at most.
            tests.push_back({name + " imm=0xff", cat, e.encode_rr_imm(0xFF), t, FL_ALL, 0, false});
            ArchState km = t; km.kregs[1] = w ? 0x5A : 0xA5A5;
            e.aaa = 1; e.z = true;
            tests.push_back({name + " {k1}{z}", cat, e.encode_rr_imm(0), km, FL_ALL, 0, false});
            e.aaa = 1; e.z = false;
            tests.push_back({name + " {k1}", cat, e.encode_rr_imm(0), km, FL_ALL, 0, false});
          }
        }
        // table from memory, and broadcast from memory
        {
          std::vector<u8> mem(64);
          for (int i = 0; i < 64; i += 4) memcpy(&mem[i], &table_c, 4);
          ArchState t = with_vector_inputs(in, 0x3); t.rdi = DATA_ADDR;
          for (int ll = 0; ll <= 2; ll++) {
            e.LL = ll; e.aaa = 0; e.z = false;
            TestCase tc; tc.category = cat; tc.initial = t; tc.init_data = mem;
            tc.name = std::format("{} {} [rdi]", w ? "VFIXUPIMMPD" : "VFIXUPIMMPS", vl_name[ll]);
            tc.code = e.encode_rm_mem_imm(0);
            tests.push_back(std::move(tc));
            TestCase tb; tb.category = cat; tb.initial = t; tb.init_data = mem;
            tb.name = std::format("{} {} [rdi]{{1toN}}", w ? "VFIXUPIMMPD" : "VFIXUPIMMPS", vl_name[ll]);
            tb.code = e.encode_rm_bcast_imm(0);
            tests.push_back(std::move(tb));
          }
        }
      }
    }

    // VFPCLASSSS/SD: imm8 bit 0 qNaN, 1 +0, 2 -0, 3 +inf, 4 -inf, 5 denormal,
    // 6 finite negative, 7 sNaN.  Result bit 0 of k1, under the k2 mask.
    {
      u32 v32[] = {0x7FC00000, 0x7F800001, 0x00000000, 0x80000000, 0x7F800000, 0xFF800000,
                   0x00400000, 0x80000003, 0xC0200000, 0x40400000};
      u64 v64[] = {0x7FF8000000000000ULL, 0x7FF0000000000001ULL, 0, 0x8000000000000000ULL,
                   0x7FF0000000000000ULL, 0xFFF0000000000000ULL, 0x0008000000000000ULL,
                   0x8000000000000003ULL, 0xC004000000000000ULL, 0x4008000000000000ULL};
      const u8 imms[] = {0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x66, 0xFF};
      for (int w = 0; w <= 1; w++) {
        Evex e; e.mm = 3; e.pp = 1; e.W = w; e.opcode = 0x67; e.reg = 1; e.vvvv = 0; e.rm = 1; e.LL = 0;
        for (int vi = 0; vi < 10; vi++) {
          ArchState s;
          s.xmm[1].q[1] = 0xDEADDEADDEADDEADULL;  // upper qword must be ignored
          if (w) s.xmm[1].q[0] = v64[vi];
          else { s.xmm[1].q[0] = 0xDEADDEAD00000000ULL; s.xmm[1].set<u32>(0, v32[vi]); }
          for (u8 imm : imms) {
            std::string name = std::format("{} k1,xmm1,{:#x} value#{}", w ? "VFPCLASSSD" : "VFPCLASSSS", imm, vi);
            e.aaa = 0;
            tests.push_back({name, cat, e.encode_rr_imm(imm), with_vector_inputs(s, 0x2), FL_ALL, 0, false});
            if (imm == 0xFF) {
              ArchState km = with_vector_inputs(s, 0x2); km.kregs[2] = 0xFE;  // bit 0 clear: result masked to 0
              e.aaa = 2;
              tests.push_back({name + " {k2}", cat, e.encode_rr_imm(imm), km, FL_ALL, 0, false});
            }
          }
        }
        // memory operand
        e.aaa = 0;
        for (int vi : {0, 5, 6}) {
          std::vector<u8> mem(64, 0xCC);
          if (w) memcpy(mem.data(), &v64[vi], 8); else memcpy(mem.data(), &v32[vi], 4);
          TestCase tc; tc.category = cat;
          tc.name = std::format("{} k1,[rdi],0xff value#{}", w ? "VFPCLASSSD" : "VFPCLASSSS", vi);
          tc.code = e.encode_rm_mem_imm(0xFF);
          tc.initial = {.rdi = DATA_ADDR}; tc.init_data = mem;
          tests.push_back(std::move(tc));
        }
      }
    }

    // Scatters and gathers.  The index vector (zmm2) holds signed element
    // offsets; the base is the middle of the data page so negative indices
    // are exercised; one index is duplicated so the LSB-to-MSB write order
    // of the SDM shows.  The mask (k1) is required and is cleared by the
    // instruction; a partial mask leaves the unselected elements alone.
    {
      auto scatter_state = [&](bool qidx) {
        ArchState s;
        s.rdi = DATA_ADDR + 0x800;
        for (int i = 0; i < 8; i++) s.xmm[1].q[i] = 0x1111111111111111ULL * (i + 1) + 0x0F0E0D0C0B0A0908ULL;
        int32_t idx32[16] = {0, 3, -5, 8, 12, -20, 7, 3, 30, -33, 40, 45, -50, 55, 60, -63};
        int64_t idx64[8] = {0, 3, -5, 8, 12, -20, 7, 3};
        if (qidx) memcpy(s.xmm[2].q, idx64, 64); else memcpy(s.xmm[2].q, idx32, 64);
        return s;
      };
      struct { const char *name; u8 op; bool W; bool qidx; int scale; } sc[] = {
        {"VPSCATTERDD", 0xA0, false, false, 4}, {"VPSCATTERDQ", 0xA0, true, false, 8},
        {"VPSCATTERQD", 0xA1, false, true, 4},  {"VPSCATTERQQ", 0xA1, true, true, 8},
        {"VSCATTERDPS", 0xA2, false, false, 4}, {"VSCATTERDPD", 0xA2, true, false, 8},
        {"VSCATTERQPS", 0xA3, false, true, 4},  {"VSCATTERQPD", 0xA3, true, true, 8},
        {"VPSCATTERDD scale 1", 0xA0, false, false, 1}, {"VPSCATTERQQ scale 2", 0xA1, true, true, 2},
      };
      for (auto &c : sc) {
        Evex e; e.mm = 2; e.pp = 1; e.W = c.W; e.opcode = c.op; e.reg = 1;
        for (int ll = 0; ll <= 2; ll++) {
          e.LL = ll;
          for (u64 mask : {~0ULL, 0x5AULL, 0x3ULL}) {
            ArchState s = with_vector_inputs(scatter_state(c.qidx), 0x6);
            s.kregs[1] = mask;
            e.aaa = 1;
            TestCase tc; tc.category = cat;
            tc.name = std::format("{} [rdi+{}*{}]{{k1}},{}1 mask={:#x}", c.name, vl_name[ll], c.scale, vl_name[ll], mask & 0xFFFF);
            tc.code = e.encode_vsib(2, c.scale);
            tc.initial = s;
            tc.init_data = std::vector<u8>(4096, 0xCC); tc.compare_data_len = 4096;
            tests.push_back(std::move(tc));
          }
        }
      }
      // Index registers above 7 exercise EVEX.X (zmm9) and EVEX.V' (zmm17,
      // zmm25): VIDX = {EVEX.V', EVEX.X, sib.index} (SDM Table 1-33).  The
      // source zmm1 and the low index registers hold other data so a
      // misdecoded index would scatter different values or fault.
      for (int idx : {9, 17, 25}) {
        Evex e; e.mm = 2; e.pp = 1; e.W = false; e.opcode = 0xA0; e.reg = 1; e.LL = 2; e.aaa = 1;
        ArchState s = scatter_state(false);
        s.xmm[idx] = s.xmm[2];
        for (int i = 0; i < 8; i++) s.xmm[2].q[i] = 0x0000000200000001ULL;
        s.xmm[idx & 15] = s.xmm[2];
        s = with_vector_inputs(s, 0x2 | (1u << idx) | (1u << (idx & 15)));
        s.kregs[1] = ~0ULL;
        TestCase tc; tc.category = cat;
        tc.name = std::format("VPSCATTERDD [rdi+zmm{}*4]{{k1}},zmm1", idx);
        tc.code = e.encode_vsib(idx, 4);
        tc.initial = s;
        tc.init_data = std::vector<u8>(4096, 0xCC); tc.compare_data_len = 4096;
        tests.push_back(std::move(tc));
      }

      // Gathers read the same layout back; masked-off elements keep the
      // destination's value, so the destination is an input.
      std::vector<u8> gmem(4096);
      for (int i = 0; i < 4096; i++) gmem[i] = (u8)(i * 7 + 3);
      struct { const char *name; u8 op; bool W; bool qidx; int scale; } ga[] = {
        {"VPGATHERDD", 0x90, false, false, 4}, {"VPGATHERDQ", 0x90, true, false, 8},
        {"VPGATHERQD", 0x91, false, true, 4},  {"VPGATHERQQ", 0x91, true, true, 8},
        {"VGATHERDPS", 0x92, false, false, 4}, {"VGATHERDPD", 0x92, true, false, 8},
        {"VGATHERQPS", 0x93, false, true, 4},  {"VGATHERQPD", 0x93, true, true, 8},
      };
      for (auto &g : ga) {
        Evex e; e.mm = 2; e.pp = 1; e.W = g.W; e.opcode = g.op; e.reg = 0;
        for (int ll = 0; ll <= 2; ll++) {
          e.LL = ll;
          for (u64 mask : {~0ULL, 0xA5ULL}) {
            ArchState s = scatter_state(g.qidx);
            for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEADULL;
            s = with_vector_inputs(s, 0x5);
            s.kregs[1] = mask;
            e.aaa = 1;
            TestCase tc; tc.category = cat;
            tc.name = std::format("{} {}0{{k1}},[rdi+{}*{}] mask={:#x}", g.name, vl_name[ll], vl_name[ll], g.scale, mask & 0xFFFF);
            tc.code = e.encode_vsib(2, g.scale);
            tc.initial = s; tc.init_data = gmem;
            tests.push_back(std::move(tc));
          }
        }
      }

      // A fault on element f of n leaves the elements below it completed:
      // "if a fault is triggered by an element and delivered, all elements
      // closer to the LSB of the destination zmm will be completed (and
      // non-faulting).  Individual elements closer to the MSB may or may
      // not be completed" (SDM VPGATHERDD etc., Vol.2C p.5-548; VPSCATTERDD
      // p.5-619; APM Vol.4 §1.3.3, p.11).  Open, then: the elements above f,
      // in the destination of a gather and the memory of a scatter, and
      // their k1 bits; and for dword elements with qword indices "the
      // higher part of the destination register and the mask register",
      // which a gather "may update ... even if the instruction triggers an
      // exception" (p.5-548).
      auto vsib_fault_undefined = [](TestCase &tc, bool scatter, int n, int f, int iw, int ew) {
        bool narrow = !scatter && ew < iw;
        if (!scatter)
          for (int b = (f + 1) * ew; b < (narrow ? 512 : n * ew); b++)
            tc.undefined.zmm[0][b / 64] |= 1ULL << (b % 64);
        for (int b = f + 1; b < (narrow ? 64 : n); b++) tc.undefined.kregs[1] |= 1ULL << b;
      };
      // Below, element i is at RDI + 8i, but the faulting element f = n/2
      // reaches the unmapped page at 8000h (RDI + 4 * -2600h), and element
      // 1 below f is not selected.  The k1 bits above the elements and,
      // but for the narrow gathers, the destination bits above them are
      // compared. After a partial EVEX gather, both Xeon and Zen 4
      // preserve the upper mask bits and clear the destination above VL.
      struct Vsib { const char *name; u8 op; bool W; bool qidx; };
      static const Vsib vsibs[] = {
        {"VPGATHERDD", 0x90, false, false}, {"VPGATHERDQ", 0x90, true, false},
        {"VPGATHERQD", 0x91, false, true},  {"VPGATHERQQ", 0x91, true, true},
        {"VGATHERDPS", 0x92, false, false}, {"VGATHERDPD", 0x92, true, false},
        {"VGATHERQPS", 0x93, false, true},  {"VGATHERQPD", 0x93, true, true},
        {"VPSCATTERDD", 0xA0, false, false}, {"VPSCATTERDQ", 0xA0, true, false},
        {"VPSCATTERQD", 0xA1, false, true},  {"VPSCATTERQQ", 0xA1, true, true},
        {"VSCATTERDPS", 0xA2, false, false}, {"VSCATTERDPD", 0xA2, true, false},
        {"VSCATTERQPS", 0xA3, false, true},  {"VSCATTERQPD", 0xA3, true, true},
      };
      // A case of form c at EVEX.L'L = ll whose element f has the index
      // fault_index (2f, its place in the page, for a case without a fault),
      // with a data breakpoint at dr0 when dr0_rw (its R/W field) is set.
      auto add_vsib_fault = [&](const Vsib &c, int ll, int f, int64_t fault_index,
                                const std::string &what, int vec, u64 dr0 = 0, unsigned dr0_rw = 0) {
        bool scatter = c.op >= 0xA0;
        bool faults = fault_index != 2 * f;
        int iw = c.qidx ? 64 : 32, ew = c.W ? 64 : 32, n = (128 << ll) / std::max(iw, ew);
        ArchState s = scatter_state(c.qidx);
        for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEADULL;
        for (int i = 0; i < n; i++) {
          int64_t idx = i == f ? fault_index : 2 * i;
          if (c.qidx) s.xmm[2].set<int64_t>(i, idx); else s.xmm[2].set<int32_t>(i, int32_t(idx));
        }
        s = with_vector_inputs(s, scatter ? 0x6 : 0x5);
        s.kregs[1] = f > 1 ? ~0x2ULL : ~0ULL;
        if (dr0_rw) {
          s.dr[0] = dr0;
          s.dr7 = 0x1 | ((u64)dr0_rw << 16) | ((ew == 64 ? 2ULL : 3ULL) << 18);  // LEN = 8 or 4
        }
        Evex e; e.mm = 2; e.pp = 1; e.W = c.W; e.opcode = c.op; e.reg = scatter ? 1 : 0;
        e.LL = ll; e.aaa = 1;
        TestCase tc; tc.category = cat;
        tc.name = std::format("{} {}{{k1}} element {} {}", c.name, vl_name[ll], f, what);
        tc.code = e.encode_vsib(2, 4);
        tc.initial = s;
        tc.init_data = scatter ? std::vector<u8>(4096, 0xCC) : gmem;
        tc.expect_fault = true; tc.expected_vector = vec;
        tc.enable_paging = true;
        if (faults) {
          vsib_fault_undefined(tc, scatter, n, f, iw, ew);
          if (scatter)
            for (int i = f + 1; i < n; i++)
              if (s.kregs[1] >> i & 1)
                for (int b = 0; b < ew / 8; b++) tc.data_undefined.push_back({u16(0x800 + 8 * i + b), 0xFF});
        }
        tests.push_back(std::move(tc));
      };
      for (const Vsib &c : vsibs)
        for (int ll = 0; ll <= 2; ll++) {
          int n = (128 << ll) / (c.W || c.qidx ? 64 : 32);
          add_vsib_fault(c, ll, n / 2, -0x2600, "unmapped (#PF)", 14);
        }
      // No element can complete before the first active lane faults.
      // Check every destination bit, including those above VL.
      for (int ll : {0, 1}) {
        for (int first : {0, 1}) {
          add_vsib_fault(vsibs[0], ll, first, -0x2600, "first selected, unmapped (#PF)", 14);
          tests.back().initial.kregs[1] = u64(1) << first;
          tests.back().undefined = {};
        }
      }
      // VPGATHERQQ and VPSCATTERQQ zmm with a non-canonical address for
      // element 4 (RDI + 8000000000000000h): #GP(0) after elements 0 to 3.
      // With a data breakpoint on element 0 as well (DR0, LEN = 8, R/W = 11b
      // for the gather, 01b for the scatter), its trap takes the fault's
      // place: "If any traps or interrupts are pending from already
      // gathered elements, they will be delivered in lieu of the exception;
      // in this case, EFLAG.RF is set to one so an instruction breakpoint
      // is not re-triggered when the instruction is continued" (p.5-548,
      // VPSCATTERDD p.5-619; APM VPGATHERDD p.1397, VPSCATTERDD p.1573), a
      // #DB with B0 and the instruction's RIP. Intel sets RF in the image,
      // AMD clears it (APM Vol.2 §8.2.2). Without the fault the #DB follows
      // the instruction (Vol.3B §20.3.1.2).
      for (const Vsib &c : {vsibs[3], vsibs[11]}) {
        bool scatter = c.op >= 0xA0;
        const int64_t nc = 0x2000000000000000LL;
        add_vsib_fault(c, 2, 4, nc, "non-canonical (#GP)", 13);
        add_vsib_fault(c, 2, 4, nc, "non-canonical, data bp on element 0 (#DB in lieu)", 1,
                       DATA_ADDR + 0x800, scatter ? 1 : 3);
        add_vsib_fault(c, 2, 4, 8, "with a data bp (#DB after)", 1, DATA_ADDR + 0x800 + 32,
                       scatter ? 1 : 3);
      }

      // The address size and segment of a VSIB address, as for the VEX
      // gathers in kvm-tests-avx-vex.cpp: with 67h EDI (its upper half
      // ignored) and a sum that wraps at 4 GB, the FS and GS bases with
      // their overrides, and SS for an RBP base (#SS(0) when not
      // canonical).  Each case lets the hardware decide whether it faults.
      for (bool scatter : {false, true}) {
        Evex e; e.mm = 2; e.pp = 1; e.W = false; e.LL = 2; e.aaa = 1;
        e.opcode = scatter ? 0xA0 : 0x90; e.reg = scatter ? 1 : 0;
        const char *name = scatter ? "VPSCATTERDD" : "VPGATHERDD";
        ArchState st = scatter_state(false);
        for (int i = 0; i < 8; i++) st.xmm[0].q[i] = 0xDEADDEADDEADDEADULL;
        st = with_vector_inputs(st, scatter ? 0x6 : 0x5);
        st.kregs[1] = 0xF0F5;
        // A case that faults does so on element 0 (of 16).
        auto add_vsib = [&](const std::string &form, std::vector<u8> code, const ArchState &init,
                            bool faults = false) {
          TestCase tc; tc.category = cat;
          tc.name = std::format("{} {} zmm", name, form);
          tc.code = std::move(code); tc.initial = init; tc.init_data = gmem;
          tc.may_fault = true;
          tc.enable_paging = true;  // an unwrapped sum reaches unmapped memory
          if (faults) vsib_fault_undefined(tc, scatter, 16, 0, 32, 32);
          tests.push_back(std::move(tc));
        };
        std::vector<u8> code = e.encode_vsib(2, 4);
        ArchState a = st;
        a.rdi = 0x1234567800000000ULL | (DATA_ADDR + 0x800);
        add_vsib("[edi+zmm2*4] (67h, RDI[63:32] ignored)", concat({0x67}, code), a);
        add_vsib("[rdi+zmm2*4] (RDI non-canonical)", code, a, true);
        // EDI = FFFFF000h, index*1 = 12800h + 4i: 32-bit sums wrap into the page.
        ArchState w = st;
        w.rdi = 0xFFFFF000;
        for (int i = 0; i < 16; i++) w.xmm[2].set<int32_t>(i, 0x12800 + 4 * (i * 7 % 16 - 8));
        add_vsib("[edi+zmm2*1] (67h, wraps at 4 GB)", concat({0x67}, e.encode_vsib(2, 1)), w);
        add_vsib("[rdi+zmm2*1] (no wrap)", e.encode_vsib(2, 1), w, true);
        ArchState f = st;
        f.rsi = 0x100000;
        f.rdi = DATA_ADDR + 0x800 - 0x100000;
        add_vsib("fs:[rdi+zmm2*4]", concat({0xF3, 0x48, 0x0F, 0xAE, 0xD6, 0x64}, code), f);
        add_vsib("gs:[rdi+zmm2*4]", concat({0xF3, 0x48, 0x0F, 0xAE, 0xDE, 0x65}, code), f);
        // [rbp+zmm2*4+0]: mod = 01, SIB.base = 101b, disp8 = 0.
        std::vector<u8> bp = code;
        bp[5] = (bp[5] & 0x3F) | 0x40;
        bp[6] = (bp[6] & 0xF8) | 5;
        bp.push_back(0);
        ArchState b = st;
        b.rbp = DATA_ADDR + 0x800;
        add_vsib("[rbp+zmm2*4+0]", bp, b);
        b.rbp = 0x8000000000000000ULL | (DATA_ADDR + 0x800);
        add_vsib("[rbp+zmm2*4+0] (RBP non-canonical)", bp, b, true);
        add_vsib("ds:[rbp+zmm2*4+0] (RBP non-canonical)", concat({0x3E}, bp), b, true);
      }

      // The same 67h and FS/GS prefixes before an EVEX instruction without
      // VSIB: VMOVDQU32 zmm0,[rdi] (62 F1 7E 48 6F 07) and the store
      // VMOVDQU32 [rdi],zmm1 (62 F1 7E 48 7F 0F).
      {
        ArchState st = with_vector_inputs(scatter_state(false), 0x6);
        ArchState a = st;
        a.rdi = 0x1234567800000000ULL | (DATA_ADDR + 0x800);
        ArchState f = st;
        f.rsi = 0x100000;
        f.rdi = DATA_ADDR + 0x800 - 0x100000;
        struct Mem { const char *name; const char *op; std::vector<u8> code; };
        const Mem mems[] = {
          {"VMOVDQU32 zmm0,", "", {0x62, 0xF1, 0x7E, 0x48, 0x6F, 0x07}},
          {"VMOVDQU32 ", ",zmm1", {0x62, 0xF1, 0x7E, 0x48, 0x7F, 0x0F}},
        };
        for (const Mem &m : mems) {
          auto add_mem = [&](const std::string &form, std::vector<u8> code, const ArchState &init) {
            TestCase tc; tc.category = cat;
            tc.name = std::format("{}{}{}", m.name, form, m.op);
            tc.code = std::move(code); tc.initial = init; tc.init_data = gmem;
            tc.may_fault = true;
            tc.enable_paging = true;
            tests.push_back(std::move(tc));
          };
          add_mem("[edi] (67h, RDI[63:32] ignored)", concat({0x67}, m.code), a);
          add_mem("fs:[rdi]", concat({0xF3, 0x48, 0x0F, 0xAE, 0xD6, 0x64}, m.code), f);
          add_mem("gs:[rdi]", concat({0xF3, 0x48, 0x0F, 0xAE, 0xDE, 0x65}, m.code), f);
        }
      }
    }
  }
}
