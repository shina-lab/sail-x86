#include "kvm-avx-encoder.h"
#include "packed-shifts.h"
#include "evex-bitops.h"
#include "packed-bit-ops.h"

// SDM Vol. 2C pp. 5-634–660. Include the old destination when testing
// ternary logic and distinguish bitwise AND from testing each bit alone.
static void add_packed_bit_tests(std::vector<TestCase> &tests) {
  packed_bit_forms(host_has(feature::AVX2), host_has_avx512(), host_has(feature::AVX512VL),
                   host_has(feature::AVX512BW), host_has(feature::AVX512_BITALG),
      [&](const PackedBitForm &f) {
    for (bool compat : {false, true}) {
      const int n = f.bytes / f.elem;
      const int bits = f.elem * 8;
      const u64 sign = 1ULL << (bits - 1);
      ArchState s;
      s.rflags = 0xcd7;
      s.mxcsr = 0x1fbf;
      s.kregs[0] = ~0ULL;
      auto set = [&](int reg, int i, u64 x) {
        memcpy(reinterpret_cast<u8 *>(s.xmm[reg].q) + i * f.elem, &x, f.elem);
      };
      for (int i = 0; i < 8; i++) {
        s.xmm[0].q[i] = 0xf0f0f0f0f0f0f0f0;
        s.xmm[1].q[i] = 0xcccccccccccccccc;
        s.xmm[2].q[i] = 0xaaaaaaaaaaaaaaaa;
      }
      if (f.shuffle()) {
        for (int i = 0; i < 8; i++) {
          s.xmm[1].q[i] = (i & 1 ? 1ULL << 63 : 1) | (1ULL << (i + 1));
          s.xmm[2].q[i] = 0xffbf7f3f00c08040 | (u64(i + 1) << 24) |
                          (u64((i ^ 1) + 1) << 16);
        }
      } else if (f.mask_dest()) {
        for (int i = 0; i < n; i++) {
          set(1, i, i & 1 ? sign : 1);
          set(2, i, i & 2 ? sign : 1);
        }
      } else if (!f.ternary()) {
        const u64 counts[] = {u64(bits), u64(bits - 1), 0, 1, sign, 0x100, ~0ULL, u64(bits + 1)};
        for (int i = 0; i < n; i++) {
          set(1, i, (i & 1 ? 0 : sign) | 3);
          set(2, i, counts[i & 7]);
        }
      }
      auto add = [&](std::string label, std::vector<u8> code, u64 addr = DATA_ADDR,
                     int fault = -1, u64 mask = ~0ULL) -> TestCase & {
        auto name = std::format("{} {} {}", compat ? 32 : 64, f.name, label);
        const char *cat = f.mask_dest() ? "Packed bit masks" :
                          f.ternary() ? "Ternary logic" : "Variable shifts";
        TestCase t{name, cat, std::move(code), s};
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
      add("register", f.encode());
      if (f.ternary()) {
        // Every byte of F0h, CCh, AAh yields indices 0 through 7.
        for (int i = 0; i < 8; ++i)
          add(std::format("truth table bit {}", i), f.encode(-1, 0, 1 << i));
      } else if (!f.mask_dest()) {
        for (u64 count : {sign, u64(0x100), u64(~0ULL)}) {
          auto &t = add(std::format("count={:#x}", count), f.encode());
          for (int i = 0; i < n; i++)
            memcpy(reinterpret_cast<u8 *>(t.initial.xmm[2].q) + i * f.elem, &count, f.elem);
        }
      }
      add("unaligned", f.encode(7), DATA_ADDR + 1);
      add("last", f.encode(7), GUEST_MEM_SIZE - f.bytes);
      add("crossing", f.encode(7), GUEST_MEM_SIZE - f.bytes + 1, 14);
      add("OSXSAVE clear", f.encode(7), GUEST_MEM_SIZE, 6).cr4_override = guest_cr4() & ~CR4_OSXSAVE;
      if (!f.mask_dest()) {
        add("dest = source 1", f.encode(-1, 1));
        add("dest = source 2", f.encode(-1, 2));
      }
      if (!f.evex()) {
        if (f.opcode == 0x46)
          add("reserved W", f.encode(7), GUEST_MEM_SIZE, 6).code[2] |= 0x80;
        continue;
      }
      add("incomplete XCR0", f.encode(7), GUEST_MEM_SIZE, 6).xcr0_override = 7;
      auto disp = [&](bool b) {
        auto code = f.encode(7);
        if (b) code[3] |= 0x10;
        code[5] |= 0x40;
        code.insert(code.begin() + 6, 1);
        int scale = b ? f.elem : f.bytes;
        add(std::format("disp8 N={}", scale), code, DATA_ADDR - scale);
      };
      disp(false);
      auto masked = [&](const char *label, u64 addr, u64 mask, int fault = -1, bool b = false) {
        auto code = f.encode(7);
        code[3] |= 1 | (b << 4);
        add(label, code, addr, fault, mask);
      };
      masked("inactive", GUEST_MEM_SIZE, 0);
      masked("first active", GUEST_MEM_SIZE - f.elem, 1);
      masked("second active", GUEST_MEM_SIZE - f.elem, 2, 14);
      if (f.elem > 1) masked("split active", GUEST_MEM_SIZE - f.elem + 1, 1, 14);
      if (f.broadcast()) {
        disp(true);
        masked("broadcast", DATA_ADDR, 2, -1, true);
        masked("broadcast last", GUEST_MEM_SIZE - f.elem, 2, -1, true);
        masked("broadcast crossing", GUEST_MEM_SIZE - f.elem + 1, 2, 14, true);
        masked("broadcast inactive", GUEST_MEM_SIZE, 0, -1, true);
      } else {
        masked("reserved b", GUEST_MEM_SIZE, 0, 6, true);
      }
      for (bool z : {false, true}) {
        auto code = f.encode(-1, f.mask_dest() ? 1 : 0);
        code[3] |= 1 | (z << 7);
        add(z ? "z bit" : f.mask_dest() ? "k1{k1}" : "merge", code, DATA_ADDR,
            z && f.mask_dest() ? 6 : -1, 0x5555555555555555);
      }
    }
  });
}

static void add_packed_shifts(std::vector<TestCase> &tests) {
  ZmmVal data{};
  // Distinct 128-bit lanes with both signs in each element size.
  for (int i = 0; i < 8; ++i)
    data.q[i] = (i & 1 ? 0x7811802220338044 : 0x81234567f0edcba9) + i;
  for (bool compat : {false, true}) {
    packed_shift_forms(host_has(feature::AVX), host_has(feature::AVX2), host_has_avx512(),
                       host_has(feature::AVX512VL), host_has(feature::AVX512BW),
        [&](PackedShiftForm f) {
      auto add = [&](std::string label, u64 count, u64 addr = 0, int fault = -1,
                     int mask = -1, bool z = false, bool b = false, bool alias = false)
          -> std::vector<u8> & {
        ArchState s;
        std::vector<u8> buf(80);
        memcpy(buf.data(), data.q, 64);
        auto code = f.encode(count, addr ? 7 : -1, alias);
        if (addr) s.rdi = addr;
        if (mask >= 0) {
          code[3] |= 1 | (z << 7);
          s.kregs[1] = mask;
          if (!z)
            for (auto &q : s.xmm[0].q) q = 0xaba5ababcdcdcdef;
        }
        if (b) code[3] |= 0x10;
        if (f.mmx()) {
          s.rsi = DATA_ADDR;
          // MOVQ mm1,[rsi]. Supply the count in MM2 or at [RDI].
          std::vector<u8> setup = {0x0f, 0x6f, 0x0e};
          if (!f.immediate() && !addr)
            setup.insert(setup.end(), {0x0f, 0x6f, 0x56, 16});
          code.insert(code.begin(), setup.begin(), setup.end());
        } else {
          if (!f.immediate() || !addr) s.xmm[1] = data;
          if (!f.immediate() && !addr)
            s.xmm[2] = xmm_from_u64(count, ~count);
        }
        if (!f.immediate())
          memcpy(buf.data() + 16, &count, 8);
        tests.push_back({.name = std::format("{} {} {} {:#x}", compat ? 32 : 64, f.name, label, count),
                         .category = "Packed shifts", .code = std::move(code), .initial = s,
                         .init_data = std::move(buf), .expect_fault = fault >= 0,
                         .expected_vector = fault, .compat_mode = compat, .enable_paging = true});
        return tests.back().code;
      };

      int limit = f.bits == 128 ? 16 : f.bits; // DQ takes bytes
      for (int n : {0, 1, limit - 1, limit, 255}) add("register", n);
      if (!f.immediate()) {
        add("high count bit", 1ULL << 63);
        add("all count bits", ~0ULL);
      }
      if (!f.legacy()) add("alias", 3, 0, -1, -1, false, false, true);
      if (!f.memory()) {
        add("forbidden memory", 3, GUEST_MEM_SIZE, 6);
        // ModR/M.reg is an opcode extension. Only REX.B can extend
        // the read-write register of the legacy immediate forms.
        if (!compat && f.legacy() && !f.mmx()) {
          for (u8 rex : {0x41, 0x44}) {
            auto code = f.encode(3);
            code.insert(code.begin() + 1, rex);
            ArchState s;
            s.xmm[rex == 0x41 ? 9 : 1] = data;
            tests.push_back({std::format("64 {} rex={:#x}", f.name, rex),
                             "Packed shifts", std::move(code), s});
          }
        }
        return;
      }
      // A non-immediate count occupies an entire m128 (m64 for MMX),
      // even though only bits 63:0 participate in the shift.
      int bytes = f.immediate() ? 16 << f.ll : f.mmx() ? 8 : 16;
      bool aligned = f.legacy() && !f.mmx();
      add("memory", 3, DATA_ADDR + (f.immediate() ? 0 : 16));
      add("end of page", 3, GUEST_MEM_SIZE - bytes);
      add("page fault", 3, GUEST_MEM_SIZE - (aligned ? 0 : bytes - 1), 14);
      if (aligned) add("unaligned count", 3, DATA_ADDR + 1, 13);
      if (!f.evex()) return;
      if (!f.broadcast()) add("forbidden broadcast", 3, GUEST_MEM_SIZE, 6)[3] |= 0x10;
      if (f.bits == 16 || f.bits == 128) add("WIG", 3)[2] |= 0x80;
      if (f.bits == 128) {
        add("forbidden mask", 3, GUEST_MEM_SIZE, 6)[3] |= 1;
        return;
      }
      add("merge", 3, 0, -1, 0x55);
      add("zero", 3, 0, -1, 0x55, true);
      // A scalar count uses Mem128 (E4NF), even for a zero mask.
      add("empty mask", 3, GUEST_MEM_SIZE, f.immediate() ? -1 : 14, 0);
      if (!f.immediate()) {
        add("high qword inaccessible", 3, GUEST_MEM_SIZE - 8, 14, 1);
        return;
      }
      int elem = f.bits / 8;
      add("first element", 3, GUEST_MEM_SIZE - elem, -1, 1);
      add("second element", 3, GUEST_MEM_SIZE - elem, 14, 2);
      if (f.broadcast()) {
        add("broadcast", 3, DATA_ADDR, -1, 2, true, true);
        add("broadcast end", 3, GUEST_MEM_SIZE - elem, -1, 2, false, true);
        add("broadcast cross", 3, GUEST_MEM_SIZE - elem + 1, 14, 2, true, true);
        add("empty broadcast", 3, GUEST_MEM_SIZE, -1, 0, true, true);
      }
    });
  }
}

static void add_evex_bitops(std::vector<TestCase> &tests) {
  for (auto op : evex_bitops) for (int ll : {0, 1, 2}) {
    const int bytes = 16 << ll;
    const int width = op.bits / 8;
    ArchState s;
    for (int i = 0; i < 8; i++) {
      s.xmm[0].q[i] = 0x935ba803d17e460fULL ^ i;
      // Offsets 57..63 cross the qword boundary. Include high bits
      // that the byte controls must ignore.
      s.xmm[1].q[i] = op.multishift() ? 0xfffefdfcfbfaf900ULL + i
                                      : 0x68b51dac8034e791ULL + i;
      s.xmm[2].q[i] = 0x0192837465abfedcULL + i;
    }
    if (op.popcnt()) {
      s.xmm[2].q[0] = 0xfedcba9800000000ULL;
      s.xmm[2].q[1] = ~0ULL;
    }
    for (bool compat : {false, true}) {
      auto name = std::format("{} {} mode{} ", op.name, bytes * 8, compat ? 32 : 64);
      auto add = [&](std::string desc, std::vector<u8> code, int fault = -1,
                     u64 addr = DATA_ADDR, u64 mask = ~0ULL) -> TestCase & {
        TestCase t{name + desc, "EVEX bit operations", std::move(code), s};
        t.compat_mode = compat;
        t.initial.rdi = addr;
        t.initial.kregs[1] = mask;
        t.enable_paging = true;
        t.expect_fault = fault >= 0;
        t.expected_vector = fault;
        return tests.emplace_back(std::move(t));
      };
      if (op.variable() || op.immediate()) {
        for (int count : {0, 1, op.bits - 1, op.bits, op.bits + 1, 255}) {
          auto &t = add(std::format("count={}", count), op.encode(ll, count));
          if (op.variable()) for (int i = 0; i < bytes / width; i++) {
            u64 c = i & 1 ? ~u64(count) : count;
            memcpy(reinterpret_cast<u8 *>(t.initial.xmm[2].q) + i * width, &c, width);
          }
        }
      }
      for (bool zero : {false, true}) {
        auto code = op.encode(ll, 7, 0xc2, 2);
        code[3] |= 1 | (zero << 7);
        add(zero ? "alias zero" : "alias merge", code, -1, DATA_ADDR, 0xaaa5555aa55a5aa5ULL);
      }
      if (op.vvvv_source())
        add("destination equals vvvv", op.encode(ll, 7, 0xc2, 1));
      auto reg = op.encode(ll, 3);
      reg[3] |= 0x10;
      add("register EVEX.b", reg, amd_host() && op.broadcast_bytes() ? -1 : 6);
      if (op.digit >= 0 && !compat) {
        auto code = op.encode(ll, 31);
        code[3] ^= 8; // EVEX.V' extends the destination to register 16.
        add("high destination", code);
        code[1] ^= 0x90; // R and R' cannot extend an opcode digit.
        add("extended digit", code);
      }
      auto mem = op.encode(ll, 3, 7);
      mem[3] |= 1;
      auto &data = add("unaligned", mem, -1, DATA_ADDR + 1);
      data.init_data.resize(bytes + 1);
      memcpy(data.init_data.data() + 1, s.xmm[2].q, bytes);
      add("end of page", mem, -1, GUEST_MEM_SIZE - bytes);
      add("short tuple", mem, 14, GUEST_MEM_SIZE - bytes + 1);
      // VPMULTISHIFTQB uses E4NF, so an empty mask cannot suppress
      // the load. The other operations can read a single active lane.
      int masked = op.multishift() ? 14 : -1;
      add("empty", mem, masked, GUEST_MEM_SIZE, 0);
      add("first lane", mem, masked, GUEST_MEM_SIZE - width, 1);
      add("partial first lane", mem, 14, GUEST_MEM_SIZE - width + 1, 1);
      add("disabled", mem, 6, GUEST_MEM_SIZE, 0).xcr0_override = 7;
      for (bool broadcast : {false, true}) {
        int scale = broadcast ? op.broadcast_bytes() : bytes;
        auto code = mem;
        if (broadcast) {
          code[3] |= 0x10;
          if (!scale) {
            add("reserved broadcast", code, 6, GUEST_MEM_SIZE);
            continue;
          }
          add("broadcast end", code, -1, GUEST_MEM_SIZE - scale);
          add("short broadcast", code, 14, GUEST_MEM_SIZE - scale + 1);
          add("empty broadcast", code, masked, GUEST_MEM_SIZE, 0);
        }
        code[5] |= 0x40;
        code.insert(code.begin() + 6, 1);
        auto &t = add(broadcast ? "broadcast disp8" : "disp8", code);
        t.init_data.assign(scale * 2, 0xff);
        memcpy(t.init_data.data() + scale, s.xmm[2].q, scale);
      }
      if (op.popcnt()) {
        mem[2] ^= 8;
        add("reserved vvvv", mem, 6, GUEST_MEM_SIZE);
      }
    }
  }
}

void add_avx_shift_tests(std::vector<TestCase> &tests) {
  add_packed_shifts(tests);
  add_evex_bitops(tests);
  add_packed_bit_tests(tests);
  std::string cat = "AVX shift";

  auto zmm_to_data = [](const ZmmVal &v) {
    std::vector<u8> d(64);
    memcpy(d.data(), v.q, 64);
    return d;
  };

  auto fill_dwords = [](ZmmVal &v, u32 start, u32 step) {
    for (int i = 0; i < 16; i++) v.set<u32>(i, start + i * step);
  };

  auto fill_qwords = [](ZmmVal &v, u64 start, u64 step) {
    for (int i = 0; i < 8; i++) v.q[i] = start + i * step;
  };

  auto fill_words = [](ZmmVal &v, u16 start, u16 step) {
    for (int i = 0; i < 32; i++) v.set<u16>(i, start + i * step);
  };

  // Binary shift by xmm count: dst = vvvv shift rm (count in low 64 bits of rm)
  auto add_shift_reg = [&](const char *name, int pp, bool W, u8 opcode,
                            ArchState s, u32 kmask) {
    Evex e;
    e.mm = 1; e.pp = pp; e.W = W; e.opcode = opcode;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    add_evex_rr_tests(tests, cat, name, e, s, 0x6, kmask);
  };

  // Shift by immediate: opcode /digit with imm8
  // These use modrm.reg as opcode extension, rm as source
  auto add_shift_imm = [&](const char *name, bool W, u8 opcode, int reg_ext,
                             ArchState s, u32 kmask, u8 imm) {
    s = with_vector_inputs(s, 0x2);
    Evex e;
    e.mm = 1; e.pp = 1; e.W = W; e.opcode = opcode;
    e.reg = reg_ext;  // opcode extension in reg field
    e.vvvv = 0;       // destination = vvvv
    e.rm = 1;         // source
    if (kmask) {
      int bytes = opcode == 0x71 ? 2 : W ? 8 : 4;
      add_evex_page_tests(tests, cat, name, e, GUEST_MEM_SIZE - bytes, 1, 2, imm);
    }
    // For shift-by-imm, the encoding is: EVEX opcode modrm imm8
    // reg field = opcode extension, rm = source, vvvv = destination
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl_name[] = {"xmm", "ymm", "zmm"};
      e.LL = ll;

      // No mask
      e.aaa = 0; e.z = false;
      tests.push_back({
        std::string(name) + " " + vl_name[ll] + " imm=" + std::to_string(imm),
        cat, e.encode_rr_imm(imm), s, FL_ALL, 0x3, false
      });

      // Zeroing mask
      if (kmask) {
        e.aaa = 1; e.z = true;
        tests.push_back({
          std::string(name) + " " + vl_name[ll] + " imm=" + std::to_string(imm) + " {k1}{z}",
          cat, concat(set_kmask(kmask), e.encode_rr_imm(imm)), s, FL_ALL, 0x3, false
        });
      }
    }
  };

  // Variable shift: dst = vvvv shift rm (per-element count in rm)
  auto add_var_shift = [&](const char *name, int mm, bool W, u8 opcode,
                            ArchState s, u32 kmask) {
    Evex e;
    e.mm = mm; e.pp = 1; e.W = W; e.opcode = opcode;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    add_evex_rr_tests(tests, cat, name, e, s, 0x6, kmask);

    ArchState sm = s;
    sm.rdi = DATA_ADDR;
    add_evex_rm_tests(tests, cat, name, e, sm, 0x2, zmm_to_data(s.xmm[2]), kmask);
  };

  std::vector<u8> adata(64, 0x42);
  auto add_vok = [&](const std::string &name, std::vector<u8> code) {
    TestCase tc; tc.name = name; tc.category = cat;
    tc.code = std::move(code);
    tc.initial = {.rdi = DATA_ADDR + 1};
    tc.initial.xmm[1] = xmm_from_u64(0, 0); // input; the count comes from memory
    tc.xmm_mask = 0x1; tc.init_data = adata;
    tests.push_back(std::move(tc));
  };

  // ---- Shift by xmm count (count in low 64-bit of xmm2) ----
  // VPSLLW: 66 0F F1, WIG   VPSRLW: 66 0F D1, WIG   VPSRAW: 66 0F E1, WIG
  // VPSLLD: 66 0F F2, W0    VPSRLD: 66 0F D2, W0    VPSRAD: 66 0F E2, W0
  // VPSLLQ: 66 0F F3, W1    VPSRLQ: 66 0F D3, W1    VPSRAQ: 66 0F E2, W1
  {
    ArchState sw;
    fill_words(sw.xmm[1], 0x8001, 0x100);
    sw.xmm[2] = xmm_from_u64(4, 0);  // shift count = 4
    for (int i = 0; i < 8; i++) sw.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    add_shift_reg("VPSLLW", 1, false, 0xF1, sw, 0x55555555);
    add_shift_reg("VPSRLW", 1, false, 0xD1, sw, 0x55555555);
    add_shift_reg("VPSRAW", 1, false, 0xE1, sw, 0x55555555);
    // VEX shift-by-count misaligned (count from [rdi])
    { Vex v; v.mm = 1; v.pp = 1; v.W = false; v.reg = 0; v.vvvv = 1; v.L = false;
      v.opcode = 0xF1; add_vok("VPSLLW xmm,[rdi] misaligned", v.encode_rm_mem());
      v.opcode = 0xD1; add_vok("VPSRLW xmm,[rdi] misaligned", v.encode_rm_mem());
      v.opcode = 0xE1; add_vok("VPSRAW xmm,[rdi] misaligned", v.encode_rm_mem()); }
  }
  {
    ArchState sd;
    fill_dwords(sd.xmm[1], 0x80000001, 0x11111111);
    sd.xmm[2] = xmm_from_u64(8, 0);
    for (int i = 0; i < 8; i++) sd.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    add_shift_reg("VPSLLD", 1, false, 0xF2, sd, 0xAAAA);
    add_shift_reg("VPSRLD", 1, false, 0xD2, sd, 0xAAAA);
    { Vex v; v.mm = 1; v.pp = 1; v.W = false; v.reg = 0; v.vvvv = 1; v.L = false;
      v.opcode = 0xF2; add_vok("VPSLLD xmm,[rdi] misaligned", v.encode_rm_mem());
      v.opcode = 0xD2; add_vok("VPSRLD xmm,[rdi] misaligned", v.encode_rm_mem());
      v.opcode = 0xE2; add_vok("VPSRAD xmm,[rdi] misaligned", v.encode_rm_mem()); }
    add_shift_reg("VPSRAD", 1, false, 0xE2, sd, 0xAAAA);
  }
  {
    ArchState sq;
    fill_qwords(sq.xmm[1], 0x8000000000000001ULL, 0x1111111111111111ULL);
    sq.xmm[2] = xmm_from_u64(16, 0);
    for (int i = 0; i < 8; i++) sq.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    add_shift_reg("VPSLLQ", 1, true, 0xF3, sq, 0x55);
    add_shift_reg("VPSRLQ", 1, true, 0xD3, sq, 0x55);
    add_shift_reg("VPSRAQ", 1, true, 0xE2, sq, 0x55);  // same opcode as VPSRAD, W1
    { Vex v; v.mm = 1; v.pp = 1; v.W = false; v.reg = 0; v.vvvv = 1; v.L = false;
      v.opcode = 0xF3; add_vok("VPSLLQ xmm,[rdi] misaligned", v.encode_rm_mem());
      v.opcode = 0xD3; add_vok("VPSRLQ xmm,[rdi] misaligned", v.encode_rm_mem()); }
  }

  // Register counts use all 64 bits. Large counts must sign-fill without
  // constructing an intermediate bitvector as large as the count itself.
  for (u64 count : {0ULL, 15ULL, 16ULL, 31ULL, 32ULL, 63ULL, 64ULL,
                    1ULL << 32, ~0ULL}) {
    ArchState s = {};
    for (u64 &word : s.xmm[1].q)
      word = 0x800180017FFE7FFEULL;
    s.xmm[2] = xmm_from_u64(count, 0);
    std::string suffix = " count=" + std::to_string(count);
    add_shift_reg(("VPSRAW" + suffix).c_str(), 1, false, 0xE1, s, 0);
    add_shift_reg(("VPSRAD" + suffix).c_str(), 1, false, 0xE2, s, 0);
    add_shift_reg(("VPSRAQ" + suffix).c_str(), 1, true, 0xE2, s, 0);
  }

  // ---- Shift by immediate ----
  // VPSLLW imm: 66 0F 71 /6 ib    VPSRLW imm: 66 0F 71 /2 ib    VPSRAW imm: 66 0F 71 /4 ib
  // VPSLLD imm: 66 0F 72 /6 ib    VPSRLD imm: 66 0F 72 /2 ib    VPSRAD imm: 66 0F 72 /4 ib
  // VPSLLQ imm: 66 0F 73 /6 ib    VPSRLQ imm: 66 0F 73 /2 ib    VPSRAQ imm: 66 0F 72 /4 W1 ib
  {
    ArchState sw;
    fill_words(sw.xmm[1], 0x8001, 0x100);
    for (int i = 0; i < 8; i++) sw.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    add_shift_imm("VPSLLW", false, 0x71, 6, sw, 0x55555555, 4);
    add_shift_imm("VPSRLW", false, 0x71, 2, sw, 0x55555555, 4);
    add_shift_imm("VPSRAW", false, 0x71, 4, sw, 0x55555555, 4);
  }
  {
    ArchState sd;
    fill_dwords(sd.xmm[1], 0x80000001, 0x11111111);
    for (int i = 0; i < 8; i++) sd.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    add_shift_imm("VPSLLD", false, 0x72, 6, sd, 0xAAAA, 8);
    add_shift_imm("VPSRLD", false, 0x72, 2, sd, 0xAAAA, 8);
    add_shift_imm("VPSRAD", false, 0x72, 4, sd, 0xAAAA, 8);
  }
  {
    ArchState sq;
    fill_qwords(sq.xmm[1], 0x8000000000000001ULL, 0x1111111111111111ULL);
    for (int i = 0; i < 8; i++) sq.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    add_shift_imm("VPSLLQ", true, 0x73, 6, sq, 0x55, 16);
    add_shift_imm("VPSRLQ", true, 0x73, 2, sq, 0x55, 16);
    add_shift_imm("VPSRAQ", true, 0x72, 4, sq, 0x55, 16);  // W1
  }

  // ---- Byte shift (VPSLLDQ / VPSRLDQ) ----
  // VPSLLDQ: 66 0F 73 /7 ib    VPSRLDQ: 66 0F 73 /3 ib
  {
    ArchState s;
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[1].q)[i] = i + 1;
    for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    add_shift_imm("VPSLLDQ", false, 0x73, 7, s, 0, 4);
    add_shift_imm("VPSRLDQ", false, 0x73, 3, s, 0, 4);
  }

  // ---- Variable shifts (per-element count in xmm2) ----
  // VPSLLVW: 66 0F38 12, W1   VPSRLVW: 66 0F38 10, W1   VPSRAVW: 66 0F38 11, W1
  // VPSLLVD: 66 0F38 47, W0   VPSRLVD: 66 0F38 45, W0   VPSRAVD: 66 0F38 46, W0
  // VPSLLVQ: 66 0F38 47, W1   VPSRLVQ: 66 0F38 45, W1   VPSRAVQ: 66 0F38 46, W1
  {
    ArchState sw;
    fill_words(sw.xmm[1], 0x8001, 0x100);
    // Per-element shift counts: 0,1,2,3,4,...
    for (int i = 0; i < 32; i++) sw.xmm[2].set<u16>(i, i % 16);
    for (int i = 0; i < 8; i++) sw.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    add_var_shift("VPSLLVW", 2, true, 0x12, sw, 0x55555555);
    add_var_shift("VPSRLVW", 2, true, 0x10, sw, 0x55555555);
    add_var_shift("VPSRAVW", 2, true, 0x11, sw, 0x55555555);
  }
  {
    ArchState sd;
    fill_dwords(sd.xmm[1], 0x80000001, 0x11111111);
    for (int i = 0; i < 16; i++) sd.xmm[2].set<u32>(i, i % 32);
    for (int i = 0; i < 8; i++) sd.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    add_var_shift("VPSLLVD", 2, false, 0x47, sd, 0xAAAA);
    add_var_shift("VPSRLVD", 2, false, 0x45, sd, 0xAAAA);
    add_var_shift("VPSRAVD", 2, false, 0x46, sd, 0xAAAA);
    // VEX variable shift misaligned
    { Vex v; v.mm = 2; v.pp = 1; v.W = false; v.reg = 0; v.vvvv = 1; v.L = false;
      v.opcode = 0x47; add_vok("VPSLLVD xmm,[rdi] misaligned", v.encode_rm_mem());
      v.opcode = 0x45; add_vok("VPSRLVD xmm,[rdi] misaligned", v.encode_rm_mem());
      v.opcode = 0x46; add_vok("VPSRAVD xmm,[rdi] misaligned", v.encode_rm_mem()); }
  }
  {
    ArchState sq;
    fill_qwords(sq.xmm[1], 0x8000000000000001ULL, 0x1111111111111111ULL);
    for (int i = 0; i < 8; i++) sq.xmm[2].q[i] = i * 8;
    for (int i = 0; i < 8; i++) sq.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    add_var_shift("VPSLLVQ", 2, true, 0x47, sq, 0x55);
    add_var_shift("VPSRLVQ", 2, true, 0x45, sq, 0x55);
    add_var_shift("VPSRAVQ", 2, true, 0x46, sq, 0x55);
    { Vex v; v.mm = 2; v.pp = 1; v.W = true; v.reg = 0; v.vvvv = 1; v.L = false;
      v.opcode = 0x47; add_vok("VPSLLVQ xmm,[rdi] misaligned", v.encode_rm_mem());
      v.opcode = 0x45; add_vok("VPSRLVQ xmm,[rdi] misaligned", v.encode_rm_mem()); }
  }

  // ---- Variable shifts with counts at and above the element width ----
  // SDM VPSLLV*/VPSRLV*: a count "greater than 15 (for word), 31 (for
  // doublewords), or 63 (for a quadword)" writes 0; VPSRAV*: every bit is
  // the sign bit.  The counts include the widest lane values, which the
  // model once shifted by literally.
  {
    ArchState sw;
    fill_words(sw.xmm[1], 0x8001, 0x100);
    static const u16 counts_w[] = {15, 16, 17, 0x7FFF, 0x8000, 0xFFFF, 0, 1};
    for (int i = 0; i < 32; i++) sw.xmm[2].set<u16>(i, counts_w[i % 8]);
    for (int i = 0; i < 8; i++) sw.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    add_var_shift("VPSLLVW count>=16", 2, true, 0x12, sw, 0x55555555);
    add_var_shift("VPSRLVW count>=16", 2, true, 0x10, sw, 0x55555555);
    add_var_shift("VPSRAVW count>=16", 2, true, 0x11, sw, 0x55555555);
  }
  {
    ArchState sd;
    fill_dwords(sd.xmm[1], 0x80000001, 0x11111111);
    static const u32 counts_d[] = {31, 32, 33, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0, 1};
    for (int i = 0; i < 16; i++) sd.xmm[2].set<u32>(i, counts_d[i % 8]);
    for (int i = 0; i < 8; i++) sd.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    add_var_shift("VPSLLVD count>=32", 2, false, 0x47, sd, 0xAAAA);
    add_var_shift("VPSRLVD count>=32", 2, false, 0x45, sd, 0xAAAA);
    add_var_shift("VPSRAVD count>=32", 2, false, 0x46, sd, 0xAAAA);
    // The VEX forms with the same counts
    for (int L = 0; L <= 1; L++) {
      Vex v; v.mm = 2; v.pp = 1; v.W = false; v.reg = 0; v.vvvv = 1; v.rm = 2; v.L = L;
      for (auto [name, op] : {std::pair{"VPSLLVD", 0x47}, std::pair{"VPSRLVD", 0x45},
                              std::pair{"VPSRAVD", 0x46}}) {
        v.opcode = op;
        tests.push_back({std::format("VEX {} {} count>=32", name, L ? "ymm" : "xmm"), cat,
                         v.encode_rr(), with_vector_inputs(sd, 0x6), FL_ALL, 0x1, false});
      }
    }
  }
  {
    ArchState sq;
    fill_qwords(sq.xmm[1], 0x8000000000000001ULL, 0x1111111111111111ULL);
    static const u64 counts_q[] = {63, 64, 65, 0x7FFFFFFFFFFFFFFFULL,
                                   0x8000000000000000ULL, ~0ULL, 0, 1};
    for (int i = 0; i < 8; i++) sq.xmm[2].q[i] = counts_q[i];
    for (int i = 0; i < 8; i++) sq.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    add_var_shift("VPSLLVQ count>=64", 2, true, 0x47, sq, 0x55);
    add_var_shift("VPSRLVQ count>=64", 2, true, 0x45, sq, 0x55);
    add_var_shift("VPSRAVQ count>=64", 2, true, 0x46, sq, 0x55);
    for (int L = 0; L <= 1; L++) {
      Vex v; v.mm = 2; v.pp = 1; v.W = true; v.reg = 0; v.vvvv = 1; v.rm = 2; v.L = L;
      for (auto [name, op] : {std::pair{"VPSLLVQ", 0x47}, std::pair{"VPSRLVQ", 0x45}}) {
        v.opcode = op;
        tests.push_back({std::format("VEX {} {} count>=64", name, L ? "ymm" : "xmm"), cat,
                         v.encode_rr(), with_vector_inputs(sq, 0x6), FL_ALL, 0x1, false});
      }
    }
  }

  // ---- Rotate by immediate (AVX-512 VBMI2) ----
  // VPROLD: 66 0F 72 /1 ib, W0    VPROLQ: 66 0F 72 /1 ib, W1
  // VPRORD: 66 0F 72 /0 ib, W0    VPRORQ: 66 0F 72 /0 ib, W1
  {
    ArchState sd;
    fill_dwords(sd.xmm[1], 0x80000001, 0x11111111);
    for (int i = 0; i < 8; i++) sd.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    add_shift_imm("VPROLD", false, 0x72, 1, sd, 0xAAAA, 5);
    add_shift_imm("VPRORD", false, 0x72, 0, sd, 0xAAAA, 5);
  }
  {
    ArchState sq;
    fill_qwords(sq.xmm[1], 0x8000000000000001ULL, 0x1111111111111111ULL);
    for (int i = 0; i < 8; i++) sq.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    add_shift_imm("VPROLQ", true, 0x72, 1, sq, 0x55, 13);
    add_shift_imm("VPRORQ", true, 0x72, 0, sq, 0x55, 13);
  }

  // ---- Variable rotate (AVX-512) ----
  // VPROLVD: 66 0F38 15, W0   VPROLVQ: 66 0F38 15, W1
  // VPRORVD: 66 0F38 14, W0   VPRORVQ: 66 0F38 14, W1
  {
    ArchState sd;
    fill_dwords(sd.xmm[1], 0x80000001, 0x11111111);
    for (int i = 0; i < 16; i++) sd.xmm[2].set<u32>(i, (i * 3) % 32);
    for (int i = 0; i < 8; i++) sd.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    add_var_shift("VPROLVD", 2, false, 0x15, sd, 0xAAAA);
    add_var_shift("VPRORVD", 2, false, 0x14, sd, 0xAAAA);
  }
  {
    ArchState sq;
    fill_qwords(sq.xmm[1], 0x8000000000000001ULL, 0x1111111111111111ULL);
    for (int i = 0; i < 8; i++) sq.xmm[2].q[i] = (i * 7) % 64;
    for (int i = 0; i < 8; i++) sq.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    add_var_shift("VPROLVQ", 2, true, 0x15, sq, 0x55);
    add_var_shift("VPRORVQ", 2, true, 0x14, sq, 0x55);
  }
}
