#include "kvm-avx-encoder.h"

// 30 values chosen to hit: zero, one, -1, signed min/max at each operand
// size (8/16/32/64), unsigned max at each size, just-past-boundary values,
// near-boundary ±1 values, alternating bit patterns, and sign-extension edges.
static const u64 VALS[] = {
    0x0000000000000000,  // zero
    0x0000000000000001,  // one
    0xFFFFFFFFFFFFFFFF,  // -1 / all bits set
    0x7FFFFFFFFFFFFFFF,  // INT64_MAX
    0x8000000000000000,  // INT64_MIN
    0x00000000FFFFFFFF,  // UINT32_MAX / lower half set
    0x0000000080000000,  // INT32_MIN (sign bit of dword)
    0x000000007FFFFFFF,  // INT32_MAX
    0x000000000000FFFF,  // UINT16_MAX
    0x0000000000008000,  // INT16_MIN (sign bit of word)
    0x0000000000007FFF,  // INT16_MAX
    0x00000000000000FF,  // UINT8_MAX
    0x0000000000000080,  // INT8_MIN (sign bit of byte)
    0x000000000000007F,  // INT8_MAX
    0x5555555555555555,  // alternating 01
    0xAAAAAAAAAAAAAAAA,  // alternating 10
    0x0000000100000000,  // bit 32 (dword/qword boundary)
    0x0000000000000002,  // two
    0xFFFFFFFFFFFFFFFE,  // -2
    0x7FFFFFFFFFFFFFFE,  // INT64_MAX - 1
    0x8000000000000001,  // INT64_MIN + 1
    0x123456789ABCDEF0,  // non-trivial mixed pattern
    // --- off-by-one / cross-boundary additions ---
    0x0000000000000100,  // UINT8_MAX + 1 (256): 8→16 bit overflow boundary
    0x0000000000010000,  // UINT16_MAX + 1 (65536): 16→32 bit overflow boundary
    0x00000000FFFFFFFE,  // UINT32_MAX - 1: near 32-bit unsigned wrap
    0x00000000000000FE,  // UINT8_MAX - 1: near 8-bit unsigned wrap
    0x000000000000FFFE,  // UINT16_MAX - 1: near 16-bit unsigned wrap
    0xFFFFFFFF00000000,  // upper dword set: sign-extension edge (32-bit ops see 0)
    0x000000007FFFFFFE,  // INT32_MAX - 1: near 32-bit signed overflow
    0x0000000080000001,  // INT32_MIN + 1: near 32-bit signed underflow
};
constexpr int NVALS = sizeof(VALS) / sizeof(u64);

// 9 and 17 are the size of an 8- and a 16-bit operand plus 1, the length of
// RCL's and RCR's rotation: by 0 bits there, with a masked count that is not 0.
static const u64 SHIFT_COUNTS[] = {0, 1, 2, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63};
constexpr int NSHIFTS = sizeof(SHIFT_COUNTS) / sizeof(u64);

static const char *GPR_NAMES[] = {
    "rax","rcx","rdx","rbx","rsp","rbp","rsi","rdi",
    "r8","r9","r10","r11","r12","r13","r14","r15"
};

static void set_gpr(ArchState &s, int reg, u64 val) {
  switch (reg) {
  case 0:  s.rax = val; break;
  case 1:  s.rcx = val; break;
  case 2:  s.rdx = val; break;
  case 3:  s.rbx = val; break;
  case 4:  s.rsp = val; break;
  case 5:  s.rbp = val; break;
  case 6:  s.rsi = val; break;
  case 7:  s.rdi = val; break;
  case 8:  s.r8  = val; break;
  case 9:  s.r9  = val; break;
  case 10: s.r10 = val; break;
  case 11: s.r11 = val; break;
  case 12: s.r12 = val; break;
  case 13: s.r13 = val; break;
  case 14: s.r14 = val; break;
  case 15: s.r15 = val; break;
  }
}

// Encode ALU reg,reg: OP r/m, reg  (reg field = src, r/m = dst)
// base: base opcode (0x00=ADD, 0x08=OR, 0x10=ADC, 0x18=SBB,
//        0x20=AND, 0x28=SUB, 0x30=XOR, 0x38=CMP, 0x84=TEST)
// 8-bit uses base, 16/32/64-bit uses base+1.
static std::vector<u8> encode_alu_rr(u8 base, int sz, int dst, int src) {
  u8 modrm = 0xC0 | ((src & 7) << 3) | (dst & 7);
  bool need_rex = (sz == 64) || src >= 8 || dst >= 8;
  u8 rex = 0x40 | ((sz == 64) ? 8 : 0)
               | ((src >= 8) ? 4 : 0) | ((dst >= 8) ? 1 : 0);
  std::vector<u8> code;
  if (sz == 16) code.push_back(0x66);
  if (need_rex) code.push_back(rex);
  code.push_back(sz == 8 ? base : (u8)(base + 1));
  code.push_back(modrm);
  return code;
}

// Encode shift by CL: D2/D3 /digit
static std::vector<u8> encode_shift_cl(int digit, int sz, int reg) {
  u8 modrm = 0xC0 | (digit << 3) | (reg & 7);
  bool need_rex = (sz == 64) || reg >= 8;
  u8 rex = 0x40 | ((sz == 64) ? 8 : 0) | ((reg >= 8) ? 1 : 0);
  std::vector<u8> code;
  if (sz == 16) code.push_back(0x66);
  if (need_rex) code.push_back(rex);
  code.push_back(sz == 8 ? (u8)0xD2 : (u8)0xD3);
  code.push_back(modrm);
  return code;
}

// Reuse unextended Group 2 and double-shift encodings in 32-bit
// code. Even a masked count of zero needs a writable destination.
// A page fault must leave the input flags intact.
static void add_shift_modes(std::vector<TestCase> &tests, TestCase tc,
                            int width, bool mem, int count) {
  tc.category = "Shift modes";
  if (width != 64) {
    tc.compat_mode = true;
    tests.push_back(tc);
  }
  if (!mem || (count != 1 && count != (width == 64 ? 64 : 32))) return;
  tc.enable_paging = true;
  tc.initial.rdi = GUEST_MEM_SIZE - width / 8 + 1;
  // A shorter access or a register variant can complete. Retain the
  // count-dependent mask for that outcome and check every flag on #PF.
  tc.preserve_flags_on_fault = true;
  tc.expect_fault = true;
  tc.expected_vector = 14;
  tc.name += " #PF";
  if (tc.compat_mode) tests.push_back(tc);
  tc.compat_mode = false;
  tc.name = "long " + tc.name;
  tests.push_back(std::move(tc));
}

// Check every count byte in both encodings. The CL tests below vary
// the data at selected counts, but don't cover all the aliases of 0
// and 1. Use different initial CF and OF, and let both fills vary them.
static void add_group2_count_tests(std::vector<TestCase> &tests) {
  // /4 encodes both SHL and SAL. Hardware also accepts /6 as SHL.
  const char *names[] = {"rol", "ror", "rcl", "rcr", "shl", "shr", "shl /6", "sar"};
  for (int digit = 0; digit < 8; ++digit) {
    const char *category = digit < 4 ? "Rotate counts" : "Shift counts";
    for (int width : {8, 16, 32, 64}) {
      auto add = [&](u8 opcode, int count, bool mem) {
        ArchState s;
        s.rax = 0x8123456789ABCDF3;
        // Distinguish fetching imm8 (or using 1) from reading CL.
        s.rcx = 0xFEDCBA9876543200 | (opcode == 0xD2 ? count : count ^ 1);
        s.rflags = initial_flags() ^ (FL_CF | FL_PF | FL_SF);
        TestCase tc;
        tc.category = category;
        u8 op = opcode + (width != 8);
        tc.name = std::format("{} {} {} count={} opcode={:02x}", names[digit],
                              width, mem ? "[rdi]" : "reg", count, op);
        if (width == 16) tc.code.push_back(0x66);
        if (width == 64) tc.code.push_back(0x48);
        tc.code.push_back(op);
        tc.code.push_back((digit << 3) | (mem ? 7 : 0xC0));
        if (opcode == 0xC0) tc.code.push_back(count);
        if (mem) {
          s.rdi = DATA_ADDR;
          tc.init_data.resize(8);
          memcpy(tc.init_data.data(), &s.rax, 8);
          tc.init_data[0] = 1;
        }
        tc.initial = s;
        tc.flags_mask = shift_flags_mask(digit, width, count);
        if (digit >= 4 && (mem || count == 1 || count == 16 || count == 32 || count == 33))
          add_shift_modes(tests, tc, width, mem, count);
        tests.push_back(std::move(tc));
      };
      for (int count = 0; count < 256; ++count) {
        add(0xC0, count, false);  // imm8
        add(0xD2, count, false);  // CL
      }
      for (int count : {0, 1, 2, 8, 9, 16, 17, 32, 33, 64, 65, 255}) {
        add(0xC0, count, true);
        add(0xD2, count, true);
      }
      add(0xD0, 1, false);  // implicit one
      add(0xD0, 1, true);
    }

    // The same r/m field selects AH without REX and SPL with REX.
    // REX.B selects R12B. REX.R leaves the opcode extension alone.
    // When CL itself is the destination the original CL is the count.
    for (int count : {0, 1, 2, 9, 32, 33, 255}) {
      ArchState s;
      s.rax = 0x123456789ABC01EF;
      s.rsp = STACK_TOP - 8;
      s.r12 = 0xFEDCBA9876543281;
      s.rcx = 0xFEDCBA9876543200 | count;
      u64 mask = shift_flags_mask(digit, 8, count);
      u8 m = 0xC4 | (digit << 3);
      auto add = [&](const char *reg, std::vector<u8> code) {
        auto name = std::format("{} {},cl count={}", names[digit], reg, count);
        tests.push_back({name, category, std::move(code), s, mask});
      };
      add("ah", {0xD2, m});
      add("spl", {0x40, 0xD2, m});
      add("spl (REX.R)", {0x44, 0xD2, m});
      add("r12b", {0x41, 0xD2, m});
      add("cl", encode_shift_cl(digit, 8, 1));
    }
  }
}

static void add_double_shift_tests(std::vector<TestCase> &tests) {
  for (bool left : {true, false}) {
    for (int width : {16, 32, 64}) {
      auto add = [&](int count, bool imm, int dst, int src, bool mem = false) {
        TestCase tc;
        tc.category = "Double shift counts";
        tc.name = std::format("{} {} {},{},{} count={}", left ? "shld" : "shrd",
                              width, mem ? "[rdi]" : GPR_NAMES[dst], GPR_NAMES[src],
                              imm ? "imm8" : "cl", count);
        if (width == 16) tc.code.push_back(0x66);
        u8 rex = 0x40 | (width == 64 ? 8 : 0) | (src >= 8 ? 4 : 0) | (dst >= 8);
        if (rex != 0x40) tc.code.push_back(rex);
        tc.code.push_back(0x0F);
        tc.code.push_back((left ? 0xA4 : 0xAC) + !imm);
        tc.code.push_back((mem ? 0 : 0xC0) | ((src & 7) << 3) | (dst & 7));
        if (imm) tc.code.push_back(count);

        ArchState &s = tc.initial;
        s.rax = 0x8123456789ABCDF3;
        s.rbx = 0xB64A9A7D3120C119;
        s.rcx = 0xFEDCBA9876543200 | (imm ? count ^ 1 : count);
        s.r8 = 0xF06426C7E1390421;
        s.r11 = 0x35AB408710557F02;
        s.rflags = initial_flags() ^ (FL_CF | FL_ZF | FL_PF);
        if (mem) {
          s.rdi = DATA_ADDR;
          // Detect writes past the end of a word or dword.
          tc.init_data = {0x01, 0x80, 0x34, 0x92, 0x55, 0x66, 0x77, 0x88};
        }
        tc.flags_mask = double_shift_flags_mask(width, count);
        if (mem || (dst == 0 && src == 3 &&
                    (count == 1 || count == 16 || count == 32 || count == 33)))
          add_shift_modes(tests, tc, width, mem, count);
        tests.push_back(std::move(tc));
      };

      // SDM Vol. 2B pp. 4-641 and 4-644. A full word shift has
      // defined data and CF. Beyond it even the result is undefined.
      for (int count = 0; count < 256; ++count) {
        if (width == 16 && count % 32 > 16) continue;
        add(count, true, 0, 3);
        add(count, false, 0, 3);
      }
      for (int count : {0, 1, 2, 15, 16, 31, 32, 33, 63, 64, 65, 255}) {
        if (width == 16 && count % 32 > 16) continue;
        for (bool imm : {true, false}) {
          add(count, imm, 7, 3, true);
          add(count, imm, 8, 11);  // REX.B and REX.R
          add(count, imm, 0, 0);   // identical source and destination
        }
        add(count, false, 1, 3);   // CL aliases the destination
        add(count, false, 0, 1);   // CL aliases the source
      }
    }
  }
}

// Vol. 2B, pp. 4-533–537. The exhaustive CL and imm8 sweep above
// runs in 64-bit mode. Cover all three count sources in compatibility
// mode and check memory access even when the masked count is zero.
static void add_rotate_tests(std::vector<TestCase> &tests) {
  constexpr const char *ops[] = {"rol", "ror", "rcl", "rcr"};
  constexpr u64 src = 0x81234567654321F3;
  constexpr u64 noncanonical = 1ULL << 60;
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, ArchState s,
                   int fault = -1, u64 flags = FL_ALL) {
      tests.push_back({.name = std::format("{} {}", compat ? 32 : 64, name),
                       .category = "Rotate addressing", .code = std::move(code),
                       .initial = s, .flags_mask = flags,
                       .init_data = {0x81,0x7f,0xfe,0xcc,0x38,0x21,0x56,0x87,0xef},
                       .expect_fault = fault >= 0, .expected_vector = fault,
                       .compat_mode = compat, .enable_paging = true});
    };
    // Relative to the address following the immediate byte.
    auto relative = [&](std::vector<u8> code) {
      u32 disp = DATA_ADDR - (CODE_ADDR + code.size() + 5);
      for (int i = 0; i < 4; i++) code.push_back(disp >> (8 * i));
      code.push_back(1);
      return code;
    };
    for (u8 digit = 0; digit < 4; ++digit) {
      std::string name = ops[digit];
      u8 mem = (digit << 3) | 7;
      for (int bits : {8, 16, 32, 64}) {
        if (compat && bits == 64) continue;
        auto encode = [&](u8 op, bool reg, u8 count) {
          std::vector<u8> code;
          code.reserve(4);
          if (bits == 16) code.push_back(0x66);
          if (bits == 64) code.push_back(0x48);
          code.push_back(op + (bits != 8));
          code.push_back(reg ? 0xc0 | (digit << 3) : mem);
          if (op == 0xc0) code.push_back(count);
          return code;
        };
        for (u8 op : {0xd0, 0xd2, 0xc0}) {
          if (compat) for (bool reg : {false, true})
          for (u8 count : {1, 8, 9, 16, 17, 32, 33, 255}) {
            if (op == 0xd0 && count != 1) continue;
            add(std::format("{} {} {} op={:x} count={}", name, bits,
                            reg ? "reg" : "mem", op, count),
                encode(op, reg, count),
                {.rax = src, .rcx = u64(op == 0xd2 ? count : count ^ 1), .rdi = DATA_ADDR},
                -1, shift_flags_mask(digit, bits, count));
          }
          // A crossing access must report a write #PF and preserve
          // the flags even for a nonzero encoded count.
          u8 count = op == 0xd0 ? 1 : bits == 64 ? 64 : 32;
          add(std::format("{} {} op={:x} page fault", name, bits, op),
              encode(op, false, count),
              {.rcx = count, .rdi = GUEST_MEM_SIZE - bits / 8 + 1}, 14);
        }
      }
      for (int ds : {0, 0x38})
        add(std::format("{} zero count ds={:#x}", name, ds),
            {0x8e,0xd8, 0xc1,mem,32}, {.rax = u64(ds), .rdi = DATA_ADDR}, compat ? 13 : -1);
      add(name + " LOCK before PF", {0xf0,0xc1,mem,0}, {.rdi = GUEST_MEM_SIZE}, 6);
      if (!compat) {
        add(name + " noncanonical DS", {0xc1,mem,0}, {.rdi = noncanonical}, 13);
        add(name + " noncanonical SS", {0xc1,u8((digit << 3) | 0x45),0,0},
            {.rbp = noncanonical}, 12);
        add(name + " RIP relative", relative({0x48,0xc1,u8((digit << 3) | 5)}), {});
      }
    }

    // Vol. 2B, p. 4-582. Both W values select a dword in compatibility
    // mode. RORX masks the immediate and preserves every flag.
    if (!host_has(feature::BMI2)) continue;
    for (u8 p : {0x7b, 0xfb}) {
      std::string name = std::format("rorx W{} ", p >> 7);
      int bytes = !compat && p == 0xfb ? 8 : 4;
      for (int n = 0; n < 256; ++n)
        add(name + std::to_string(n), {0xc4,0xe3,p,0xf0,0xc1,u8(n)},
            {.rax = ~src, .rcx = src, .rflags = initial_flags() | FL_DF});
      add(name + "alias", {0xc4,0xe3,p,0xf0,0xc0,63}, {.rax = src});
      tests.back().cr4_override = guest_cr4() & ~CR4_OSXSAVE;
      tests.back().xcr0_override = 3;
      for (u8 count : {0, 1, 31, 32, 33, 63, 64, 255})
        add(name + "unaligned " + std::to_string(count), {0xc4,0xe3,p,0xf0,7,count},
            {.rdi = DATA_ADDR + 1});
      std::vector<u8> mem = {0xc4,0xe3,p,0xf0,7,0};
      add(name + "ends at page", mem, {.rdi = GUEST_MEM_SIZE - bytes});
      add(name + "crosses page", mem, {.rdi = GUEST_MEM_SIZE - bytes + 1}, 14);
      add(name + "L=1", {0xc4,0xe3,u8(p | 4),0xf0,7,1}, {.rdi = GUEST_MEM_SIZE}, 6);
      add(name + "vvvv", {0xc4,0xe3,u8(p ^ 8),0xf0,7,1}, {.rdi = GUEST_MEM_SIZE}, 6);
      add(name + "LOCK", {0xf0,0xc4,0xe3,p,0xf0,7,1}, {.rdi = GUEST_MEM_SIZE}, 6);
      if (!compat) {
        add(name + "R8,R9", {0xc4,0x43,p,0xf0,0xc1,1}, {.r9 = src});
        add(name + "RIP relative", relative({0xc4,0xe3,p,0xf0,5}), {});
        add(name + "noncanonical DS", mem, {.rdi = noncanonical}, 13);
        add(name + "noncanonical SS", {0xc4,0xe3,p,0xf0,0x45,0,1}, {.rbp = noncanonical}, 12);
      } else {
        add(name + "null DS", {0x8e,0xd8,0xc4,0xe3,p,0xf0,7,1}, {.rax = 0, .rdi = DATA_ADDR}, 13);
        add(name + "read-only DS", {0x8e,0xd8,0xc4,0xe3,p,0xf0,7,1},
            {.rax = 0x38, .rdi = DATA_ADDR});
      }
    }
  }
}

// SDM Vol. 2A, pp. 3-77, 3-87–89 and 3-120. F3 /1–3 puts the
// destination in VEX.vvvv. F5 and F7 put a control register there.
// VEX.W is ignored outside 64-bit mode, even at a page boundary.
static void add_bmi_tests(std::vector<TestCase> &tests) {
  struct Op {
    const char *name;
    u8 opcode;
    int digit;
  };
  constexpr Op ops[] = {
    {"bextr", 0xF7, 0}, {"blsi", 0xF3, 3}, {"blsmsk", 0xF3, 2},
    {"blsr", 0xF3, 1}, {"bzhi", 0xF5, 0},
  };
  for (bool compat : {false, true}) {
    for (bool w : {false, true}) {
      int bits = w && !compat ? 64 : 32;
      auto add = [&](std::string name, std::vector<u8> code, ArchState init,
                     u64 flags, int fault = -1) {
        tests.push_back({.name = std::format("{} W{} {}", compat ? 32 : 64, int(w), name),
                         .category = "BMI boundaries", .code = std::move(code),
                         .initial = init, .flags_mask = fault < 0 ? flags : FL_ALL,
                         .expect_fault = fault >= 0, .expected_vector = fault,
                         .compat_mode = compat, .enable_paging = true});
      };
      for (auto [op, opcode, digit] : ops) {
        if (!host_has(opcode == 0xF5 ? feature::BMI2 : feature::BMI1)) continue;
        bool control = digit == 0;
        bool extract = opcode == 0xF7;
        Vex v{.mm = 2, .W = w, .reg = digit, .vvvv = control ? 1 : 0,
              .rm = 2, .opcode = opcode};
        u64 flags = FL_NO_AF & ~FL_PF;
        if (extract) flags &= ~FL_SF;
        // Exercise the top bit at both widths. Set unused control bits
        // and DF to catch any influence on the result or unrelated flags.
        constexpr u64 src = 0x8123456789ABCDF0;
        auto reg = [&](u64 x, int ctrl = 0) {
          ArchState s = {.rdx = x, .rflags = initial_flags() | FL_DF};
          if (control) s.rcx = 0xFEDCBA9876540000 | ctrl;
          add(std::format("{} src={:#x} ctrl={:#x}", op, x, ctrl), v.encode_rr(), s, flags);
        };
        if (extract) {
          for (int start : {0, 1, bits - 1, bits, bits + 1, 255})
            for (int len : {0, 1, bits - 1, bits, bits + 1, 255})
              reg(src, len << 8 | start);
        } else if (control) {
          // N = bits - 1 clears the sign bit, N >= bits preserves it.
          for (int n : {0, 1, 4, 5, bits - 1, bits, bits + 1, 127, 128, 255, 256})
            reg(src, n);
        } else {
          reg(0);
          reg(src);
          for (int i = 0; i < bits; i++) reg(1ULL << i);
        }

        // An alias must use the old source. Type 13 has no AVX state
        // requirement, even for an instruction encoded with VEX.W1.
        auto alias = v;
        alias.rm = 0;
        ArchState s = {.rax = src};
        if (control) s.rcx = 0x081C;
        add(std::format("{} dst=src", op), alias.encode_rr(), s, flags);
        tests.back().cr4_override = guest_cr4() & ~CR4_OSXSAVE;
        tests.back().xcr0_override = 3;

        ArchState m = {.rdi = DATA_ADDR + 1};
        if (control) m.rcx = 0x081C;
        add(std::format("{} unaligned", op), v.encode_rm_mem(), m, flags);
        tests.back().init_data.resize(1 + sizeof(src));
        memcpy(tests.back().init_data.data() + 1, &src, sizeof(src));
        m.rdi = GUEST_MEM_SIZE - bits / 8;
        add(std::format("{} ends at page", op), v.encode_rm_mem(), m, flags);
        m.rdi++;
        // Even with zero length or index the r/m input must be read.
        if (control) m.rcx = 0;
        add(std::format("{} crosses page", op), v.encode_rm_mem(), m, flags, 14);
        v.L = true;
        add(std::format("{} L=1", op), v.encode_rm_mem(), {.rdi = GUEST_MEM_SIZE}, flags, 6);
      }
      // SDM Vol. 2B p. 4-609. VEX.vvvv holds the count, r/m the
      // data. Exercise every effective count with its unused bits
      // set, both signs, all three destination choices and both W
      // values. Type 13 needs no enabled AVX state.
      if (host_has(feature::BMI2)) {
        for (int pp : {1, 2, 3}) {
          const std::string op = pp == 1 ? "shlx" : pp == 2 ? "sarx" : "shrx";
          Vex v{.mm = 2, .pp = pp, .W = w, .vvvv = 1, .rm = 2, .opcode = 0xF7};
          constexpr u64 data = 0x8123456789ABCDF3;
          for (u64 value : {data, ~data}) {
            ArchState s = {.rdx = value, .rflags = initial_flags() | FL_DF};
            for (int count = 0; count < bits; count++) {
              s.rcx = ~u64(bits - 1) | count;
              add(std::format("{} data={:#x} count={}", op, value, count),
                  v.encode_rr(), s, FL_ALL);
            }
          }
          // Even a small first source uses the masked count.
          add(op + " data=1", v.encode_rr(), {.rcx = u64(bits + 1), .rdx = 1}, FL_ALL);
          for (int dst : {1, 2}) {
            auto alias = v;
            alias.reg = dst;
            add(std::format("{} dst=r{}", op, dst), alias.encode_rr(),
                {.rcx = 33, .rdx = data}, FL_ALL);
            tests.back().cr4_override = guest_cr4() & ~CR4_OSXSAVE;
            tests.back().xcr0_override = 3;
          }
          if (!compat) {
            auto ext = v;
            ext.reg = 8;
            ext.vvvv = 9;
            ext.rm = 10;
            add(op + " extended", ext.encode_rr(), {.r9 = 41, .r10 = data}, FL_ALL);
          }
          add(op + " unaligned", v.encode_rm_mem(),
              {.rcx = 33, .rdi = DATA_ADDR + 1}, FL_ALL);
          tests.back().init_data.resize(1 + sizeof(data));
          memcpy(tests.back().init_data.data() + 1, &data, sizeof(data));
          u64 end = GUEST_MEM_SIZE - bits / 8;
          add(op + " at page end", v.encode_rm_mem(), {.rcx = 1, .rdi = end}, FL_ALL);
          add(op + " across page", v.encode_rm_mem(), {.rcx = 0, .rdi = end + 1}, FL_ALL, 14);
          v.L = true;
          add(op + " L=1", v.encode_rm_mem(), {.rdi = GUEST_MEM_SIZE}, FL_ALL, 6);
        }
      }
      // SDM Vol. 2B pp. 4-282–285. PDEP and PEXT take data in vvvv
      // and the mask in r/m. No mask bit or input flag is undefined.
      if (host_has(feature::BMI2)) {
        for (int pp : {2, 3}) {
          const std::string op = pp == 2 ? "pext" : "pdep";
          Vex v{.mm = 2, .pp = pp, .W = w, .vvvv = 1, .rm = 2, .opcode = 0xF5};
          constexpr u64 src = 0x81f4826be143a55b;
          u64 top = u64(1) << (bits - 1);
          auto reg = [&](u64 mask) {
            add(std::format("{} mask={:#x}", op, mask), v.encode_rr(),
                {.rcx = src, .rdx = mask}, FL_ALL);
          };
          reg(0);
          reg(~u64(0));
          reg(0xaaaaaaaa55555555);
          reg(top | 1);
          for (int i = 0; i < bits; i++) reg(u64(1) << i);
          for (int dst : {1, 2}) {
            v.reg = dst;
            add(std::format("{} alias r{}", op, dst), v.encode_rr(),
                {.rcx = src, .rdx = top | 0x53}, FL_ALL);
            tests.back().cr4_override = guest_cr4() & ~CR4_OSXSAVE;
            tests.back().xcr0_override = 3;
          }
          v.reg = 0;
          add(op + " unaligned", v.encode_rm_mem(),
              {.rcx = src, .rdi = DATA_ADDR + 1}, FL_ALL);
          u64 mask = 0xfc001234fedcba09;
          tests.back().init_data.resize(1 + sizeof(mask));
          memcpy(tests.back().init_data.data() + 1, &mask, sizeof(mask));
          u64 end = GUEST_MEM_SIZE - bits / 8;
          add(op + " at page end", v.encode_rm_mem(), {.rcx = src, .rdi = end}, FL_ALL);
          add(op + " across page", v.encode_rm_mem(), {.rcx = 0, .rdi = end + 1}, FL_ALL, 14);
          v.L = true;
          add(op + " L=1", v.encode_rm_mem(), {.rdi = GUEST_MEM_SIZE}, FL_ALL, 6);
        }
      }
      for (int digit : {0, 4, 5, 6, 7}) {
        Vex v{.mm = 2, .W = w, .reg = digit, .opcode = 0xF3};
        add(std::format("invalid F3 /{}", digit), v.encode_rm_mem(),
            {.rdi = GUEST_MEM_SIZE}, FL_ALL, 6);
      }
    }
  }
}

// SDM Vol. 2A pp. 3-257, 3-262–266. The high half of a DIV dividend
// equal to the divisor is the first overflowing case. Reducing that
// half by one and filling the low half with ones gives the maximum
// quotient and remainder. Check the entire register state on faults.
static void add_division_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, ArchState s, u64 flags = FL_ALL,
                   int fault = -1, std::vector<u8> data = {}) {
      tests.push_back({.name = std::format("{} {}", compat ? 32 : 64, name),
                       .category = "Division and decrement", .code = std::move(code),
                       .initial = s, .flags_mask = fault < 0 ? flags : FL_ALL,
                       .init_data = std::move(data), .expect_fault = fault >= 0,
                       .expected_vector = fault, .compat_mode = compat, .enable_paging = true});
    };
    for (int bits : {8, 16, 32, 64}) {
      if (bits == 64 && compat) continue;
      u64 sign = 1ULL << (bits - 1);
      u64 mask = (sign - 1) | sign;
      auto encode = [&](u8 opcode, int modrm = -1, bool lock = false) {
        std::vector<u8> code;
        if (lock) code.push_back(0xF0);
        if (bits == 16) code.push_back(0x66);
        if (bits == 64) code.push_back(0x48);
        code.push_back(opcode);
        if (modrm >= 0) code.push_back(modrm);
        return code;
      };
      if (bits != 8) {
        // The accumulator is unchanged even for a dword operation.
        for (u64 x : {sign, ~sign})
          add(std::format("sign extend {} {:#x}", bits, x), encode(0x99), {.rax = x});
        add(std::format("lock 99 {}", bits), encode(0x99, -1, true), {}, FL_ALL, 6);
      }

      auto data = [&](u64 x) {
        std::vector<u8> bytes(bits / 8);
        memcpy(bytes.data(), &x, bytes.size());
        return bytes;
      };
      u8 dec = bits == 8 ? 0xFE : 0xFF;
      for (u64 x : {u64(0), u64(1), u64(0x10), sign}) {
        auto name = std::format("dec{} {:#x}", bits, x);
        add(name + " reg", encode(dec, 0xC9), {.rcx = x});
        if (compat && bits != 8)
          add(name + " short", encode(0x49), {.rcx = x});
        for (bool lock : {false, true})
          add(name + (lock ? " lock mem" : " mem"), encode(dec, 0x0F, lock),
              {.rdi = DATA_ADDR}, FL_ALL, -1, data(x));
      }
      add(std::format("lock dec{} reg", bits), encode(dec, 0xC9, true), {}, FL_ALL, 6);
      ArchState crossing = {.rdi = GUEST_MEM_SIZE - bits / 8 + 1};
      add(std::format("dec{} write fault", bits), encode(dec, 0x0F), crossing, FL_ALL, 14);

      u8 div = bits == 8 ? 0xF6 : 0xF7;
      auto dividend = [&](u64 hi, u64 lo) {
        ArchState s;
        s.rax = bits == 8 ? 0xFEDCBA9876540000 | (hi << 8) | lo : (~mask | lo);
        if (bits != 8) s.rdx = ~mask | hi;
        return s;
      };
      auto divide = [&](const char *kind, u64 hi, u64 lo, u64 d, int fault = -1) {
        auto name = std::format("div{} {}", bits, kind);
        ArchState reg = dividend(hi, lo);
        reg.rcx = d;
        add(name + " reg", encode(div, 0xF1), reg, FL_NONE, fault);
        ArchState mem = dividend(hi, lo);
        mem.rdi = DATA_ADDR;
        add(name + " mem", encode(div, 0x37), mem, FL_NONE, fault, data(d));
      };
      divide("quotient and remainder", 0, 10, 3);
      divide("largest quotient", sign, mask, sign + 1);
      divide("first overflow", sign + 1, 0, sign + 1, 0);
      divide("zero divisor", 0, 10, 0, 0);
      add(std::format("div{} by low half", bits), encode(div, 0xF0), dividend(0, 10), FL_NONE);
      ArchState s = dividend(mask, 0);
      s.rdi = crossing.rdi;
      add(std::format("div{} read fault", bits), encode(div, 0x37), s, FL_ALL, 14);
      add(std::format("lock div{} mem", bits), encode(div, 0x37, true), crossing, FL_ALL, 6);
    }
    add("dec bh", {0xFE,0xCF}, {.rbx = 0x8100});
    add("div bh", {0xF6,0xF7}, {.rax = 10, .rbx = 0x300}, FL_NONE);
    if (!compat) {
      // ModR/M.reg is an opcode extension. REX.B extends r/m.
      add("dec dil", {0x40,0xFE,0xCF}, {.rdi = 0x81});
      add("dec ecx REX.R", {0x44,0xFF,0xC9}, {.rcx = 0x80});
      add("dec r9d", {0x41,0xFF,0xC9}, {.r9 = 0x80});
      add("div dil", {0x40,0xF6,0xF7}, {.rax = 10, .rdi = 3}, FL_NONE);
      add("div ecx REX.R", {0x44,0xF7,0xF1}, {.rax = 10, .rcx = 3, .rdx = 0}, FL_NONE);
      add("div r9d", {0x41,0xF7,0xF1}, {.rax = 10, .rdx = 0, .r9 = 3}, FL_NONE);
    }
  }
}

// SDM Vol. 2A pp. 3-448–454 and 3-457–458. Check both sides of
// signed overflow thresholds and the faulting memory access type.
static void add_signed_integer_tests(std::vector<TestCase> &tests) {
  constexpr u64 mul_flags = FL_CF | FL_OF;
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, ArchState s, u64 flags,
                   int fault = -1, std::vector<u8> data = {}) {
      tests.push_back({.name = std::format("{} {}", compat ? 32 : 64, name),
                       .category = "Signed arithmetic and increment", .code = std::move(code),
                       .initial = s, .flags_mask = fault < 0 ? flags : FL_ALL,
                       .init_data = std::move(data), .expect_fault = fault >= 0,
                       .expected_vector = fault, .compat_mode = compat, .enable_paging = true});
    };
    for (int bits : {8, 16, 32, 64}) {
      if (bits == 64 && compat) continue;
      u64 sign = 1ULL << (bits - 1);
      u64 mask = sign | (sign - 1);
      auto encode = [&](u8 opcode, int modrm, u32 imm = 0) {
        std::vector<u8> code;
        if (bits == 16) code.push_back(0x66);
        if (bits == 64) code.push_back(0x48);
        if (opcode == 0xAF) code.push_back(0x0F);
        code.push_back(opcode);
        if (modrm >= 0) code.push_back(modrm);
        int size = opcode == 0x6B ? 1 : opcode == 0x69 ? (bits == 16 ? 2 : 4) : 0;
        for (int i = 0; i < size; i++) code.push_back(imm >> (i * 8));
        return code;
      };
      auto data = [&](u64 x) {
        std::vector<u8> bytes(bits / 8);
        memcpy(bytes.data(), &x, bytes.size());
        return bytes;
      };
      ArchState crossing = {.rdi = GUEST_MEM_SIZE - bits / 8 + 1};
      u8 inc = bits == 8 ? 0xFE : 0xFF;
      for (u64 x : {u64(0), u64(15), sign - 1, mask}) {
        auto name = std::format("inc{} {:#x}", bits, x);
        add(name + " reg", encode(inc, 0xC1), {.rcx = x}, FL_ALL);
        if (compat && bits != 8) add(name + " short", encode(0x41, -1), {.rcx = x}, FL_ALL);
        auto mem = encode(inc, 0x07);
        add(name + " mem", mem, {.rdi = DATA_ADDR}, FL_ALL, -1, data(x));
        mem.insert(mem.begin(), 0xF0);
        add(name + " lock mem", mem, {.rdi = DATA_ADDR}, FL_ALL, -1, data(x));
      }
      auto reg = encode(inc, 0xC1);
      reg.insert(reg.begin(), 0xF0);
      add(std::format("lock inc{} reg", bits), reg, {}, FL_ALL, 6);
      add(std::format("inc{} write fault", bits), encode(inc, 0x07), crossing, FL_ALL, 14);

      // The byte form reads AX. The wider forms read DX:AX or its
      // wider counterparts. Use unsigned halves even for negative input.
      u8 group3 = bits == 8 ? 0xF6 : 0xF7;
      auto divide = [&](const char *kind, u64 hi, u64 lo, u64 d, int fault = -1) {
        auto name = std::format("idiv{} {}", bits, kind);
        ArchState s;
        s.rax = bits == 8 ? (hi << 8) | lo : ~mask | lo;
        if (bits != 8) s.rdx = ~mask | hi;
        ArchState r = s;
        r.rcx = d;
        add(name + " reg", encode(group3, 0xF9), r, FL_NONE, fault);
        s.rdi = DATA_ADDR;
        add(name + " mem", encode(group3, 0x3F), s, FL_NONE, fault, data(d));
      };
      divide("-10 / 3", mask, mask - 9, 3);
      divide("-10 / -3", mask, mask - 9, mask - 2);
      divide("10 / -3", 0, 10, mask - 2);
      divide("max", 0, sign - 1, 1);
      divide("min", mask, sign, 1);
      divide("min - 1", mask, sign - 1, 1, 0);
      divide("min / -1", mask, sign, mask, 0);
      divide("wide min / -1", sign, 0, mask, 0);
      divide("zero", 0, 10, 0, 0);
      add(std::format("idiv{} read fault", bits), encode(group3, 0x3F), crossing, FL_ALL, 14);
      auto locked = encode(group3, 0x3F);
      locked.insert(locked.begin(), 0xF0);
      add(std::format("lock idiv{}", bits), locked, crossing, FL_ALL, 6);

      for (u8 op : {group3, u8(0xAF), u8(0x69), u8(0x6B)}) {
        if (bits == 8 && op != group3) continue;
        auto prefix = std::format("imul{} {:02x} ", bits, op);
        u8 digit = op == group3 ? 0x28 : 0;
        bool imm = op == 0x69 || op == 0x6B;
        auto multiply = [&](const char *kind, u64 a, u64 b) {
          // F6/F7 and 0F AF read the accumulator. 69 and 6B write it.
          ArchState s;
          if (!imm) s.rax = a;
          ArchState r = s;
          r.rcx = imm ? a : b;
          add(prefix + kind + " reg", encode(op, digit | 0xC1, b), r, mul_flags);
          s.rdi = DATA_ADDR;
          add(prefix + kind + " mem", encode(op, digit | 7, b), s, mul_flags, -1, data(imm ? a : b));
        };
        multiply("min * 1", sign, 1);
        multiply("min * -1", sign, mask);
        multiply("-2 * -3", mask - 1, mask - 2);
        multiply("max * 2", sign - 1, 2);
        if (imm) multiply("negative immediate", 1, op == 0x6B ? 0x80 : bits == 16 ? 0x8000 : 0x80000000);
        auto mem = encode(op, digit | 7, 1);
        add(prefix + "read fault", mem, crossing, FL_ALL, 14);
        mem.insert(mem.begin(), 0xF0);
        add(prefix + "lock mem", mem, crossing, FL_ALL, 6);
      }
    }
    add("idiv ah", {0xF6, 0xFC}, {.rax = 0xFF0A}, FL_NONE, 0);
    add("imul ah", {0xF6, 0xEC}, {.rax = 0xFC07}, mul_flags);
    add("inc ah", {0xFE, 0xC4}, {.rax = 0x7F00}, FL_ALL);
    if (!compat) {
      for (u8 rex : {0x41, 0x44}) {
        bool ext = rex == 0x41;
        auto name = std::format("REX.{:02x} ", rex);
        ArchState s;
        if (ext) s.r9 = 3;
        else s.rcx = 3;
        add(name + "inc", {rex, 0xFF, 0xC1}, s, FL_ALL);
        s.rax = 10;
        add(name + "imul", {rex, 0xF7, 0xE9}, s, mul_flags);
        s.rdx = 0;
        add(name + "idiv", {rex, 0xF7, 0xF9}, s, FL_NONE);
      }
      add("imul r9d,r9d", {0x45, 0x0F, 0xAF, 0xC9}, {.r9 = 0x80000001}, mul_flags);
      add("imul r9,rcx,-1", {0x4C, 0x6B, 0xC9, 0xFF}, {.rcx = 0x8000000000000000}, mul_flags);
    }
  }
}

// Encode unary: FE/FF /digit (INC/DEC) or F6/F7 /digit (NEG/NOT)
static std::vector<u8> encode_unary(u8 op8, u8 op, int digit, int sz, int reg) {
  u8 modrm = 0xC0 | (digit << 3) | (reg & 7);
  bool need_rex = (sz == 64) || reg >= 8;
  u8 rex = 0x40 | ((sz == 64) ? 8 : 0) | ((reg >= 8) ? 1 : 0);
  std::vector<u8> code;
  if (sz == 16) code.push_back(0x66);
  if (need_rex) code.push_back(rex);
  code.push_back(sz == 8 ? op8 : op);
  code.push_back(modrm);
  return code;
}

// Group 3 uses ModR/M.reg as an opcode extension. REX.B extends the
// register operand. REX.R alone leaves it unchanged.
static void test_neg_not_or_edges(std::vector<TestCase> &tests, bool compat) {
  auto add = [&](std::string name, std::vector<u8> code, ArchState init, int vector = -1,
                 std::vector<u8> data = {}) {
    tests.push_back({.name = std::format("{} {}", compat ? 32 : 64, name),
                     .category = "NEG and NOT",
                     .code = std::move(code), .initial = init,
                     .init_data = std::move(data),
                     .expect_fault = vector >= 0, .expected_vector = vector,
                     .compat_mode = compat, .enable_paging = true});
  };
  constexpr u64 a = 0x0123456789ABCDEF;
  for (int digit : {2, 3}) {
    std::string op = digit == 2 ? "not " : "neg ";
    u8 ext = digit << 3;
    for (int bits : {8, 16, 32, 64}) {
      if (compat && bits == 64) continue;
      auto code = encode_unary(0xF6, 0xF7, digit, bits, 7);
      code.back() &= 0x3F; // [RDI]
      for (u64 x : {u64(0), u64(1) << (bits - 1), a}) {
        std::vector<u8> data(sizeof(x));
        memcpy(data.data(), &x, sizeof(x));
        auto name = std::format("m{} {:x}", bits, x);
        add(op + name, code, {.rdi = DATA_ADDR}, -1, data);
        auto locked = code;
        locked.insert(locked.begin(), 0xF0);
        add("lock " + op + name, locked, {.rdi = DATA_ADDR}, -1, data);
      }
      add(op + std::format("m{} write fault", bits), code,
          {.rdi = GUEST_MEM_SIZE - (bits / 8 - 1)}, 14);
    }
    add(op + "dh", {0xF6, u8(ext | 0xC6)}, {.rdx = a});
    add("lock " + op + "eax", {0xF0, 0xF7, u8(ext | 0xC0)}, {}, 6);
    if (!compat) {
      add(op + "sil", {0x40, 0xF6, u8(ext | 0xC6)}, {.rsi = a});
      for (u8 rex : {0x41, 0x44})
        add(op + (rex == 0x41 ? "r9d" : "ecx with REX.R"),
            {rex, 0xF7, u8(ext | 0xC1)}, {.rcx = a, .r9 = 0x80000000});
    }
  }
  auto add_or = [&](std::string name, std::vector<u8> code, ArchState init, int vector = -1) {
    add(std::move(name), std::move(code), init, vector);
    tests.back().category = "OR forms";
    if (vector < 0) tests.back().flags_mask = FL_NO_AF;
  };
  add_or("or dh,bh", {0x0A, 0xF7}, {.rbx = a, .rdx = 0x1200});
  add_or("or m32,0 write fault", {0x83, 0x0F, 0}, {.rdi = GUEST_MEM_SIZE - 1}, 14);
  add_or("or eax,m32 read fault", {0x0B, 0x07}, {.rax = ~u64(0), .rdi = GUEST_MEM_SIZE}, 14);
  add_or("lock or eax,ecx", {0xF0, 0x09, 0xC8}, {}, 6);
  add_or("lock or eax,m32", {0xF0, 0x0B, 0x07}, {.rdi = GUEST_MEM_SIZE}, 6);
  if (!compat) {
    add_or("or sil,dil", {0x40, 0x0A, 0xF7}, {.rsi = 0x10, .rdi = a});
    add_or("or r9d,imm8", {0x41, 0x83, 0xC9, 0x80}, {.rcx = 2, .r9 = a});
    add_or("or ecx,imm8 with REX.R", {0x44, 0x83, 0xC9, 0x80}, {.rcx = 2, .r9 = a});
    add_or("or 82 /1 in long mode", {0x82, 0xC8, 0x80}, {}, 6);
  }
}

// SDM Vol. 2A pp. 3-9, 3-14 and Vol. 2B pp. 4-163, 4-613, 4-685. Try
// both ModR/M directions and all immediate sizes with the sign bit set.
static void test_alu_operand_forms(std::vector<TestCase> &tests, bool compat, int width) {
  int mode = compat ? 32 : 64;
  constexpr u64 a = 0xFEDCBA987FFFFF7FULL;
  constexpr u64 b = 0x0123456780000080ULL;
  auto init_operands = [&](TestCase &tc, bool mem, bool accumulator_imm = false) {
    tc.compat_mode = compat;
    tc.enable_paging = true;
    if (accumulator_imm) return;
    if (mem) {
      tc.initial.rdi = DATA_ADDR;
      tc.init_data.resize(sizeof(b));
      memcpy(tc.init_data.data(), &b, sizeof(b));
    } else {
      tc.initial.rcx = b;
    }
  };
  // The base is also the Group 1 extension shifted left by three.
  struct Op { u8 base; const char *name; const char *category; };
  constexpr Op ops[] = {
    {0x00, "add", "Addition forms"}, {0x10, "adc", "Addition forms"},
    {0x08, "or", "OR forms"}, {0x18, "sbb", "SBB forms"},
    {0x28, "sub", "SUB forms"},
  };
  for (auto [base, name, category] : ops) {
    u8 op = base + (width != 8);
    auto emit = [&](std::vector<u8> code, ArchState input, bool mem, int imm_bytes = 0) {
      u8 opcode = code.front();
      if (width == 16) code.insert(code.begin(), 0x66);
      if (width == 64) code.insert(code.begin(), 0x48);
      for (int i = 0; i < imm_bytes; ++i)
        code.push_back(0x91A2B3C4U >> (8 * i));

      TestCase tc;
      tc.category = category;
      tc.flags_mask = base == 0x08 ? FL_NO_AF : FL_ALL;
      tc.name = std::format("{} mode={} width={} opcode={:02x} {}",
                            name, mode, width, opcode, mem ? "mem" : "reg");
      tc.code = std::move(code);
      tc.initial = input;
      if (base == 0x10) tc.initial.rflags = initial_flags(FL_CF, FL_CF);
      init_operands(tc, mem, opcode == op + 4);
      tests.push_back(tc);
      if (mem && opcode != op + 2) {  // Only a memory destination accepts LOCK.
        tc.code.insert(tc.code.begin(), 0xF0);
        tc.name = "lock " + tc.name;
        tests.push_back(std::move(tc));
      }
    };

    int bytes = width == 64 ? 4 : width / 8;
    emit({u8(op + 4)}, {.rax = a}, false, bytes);
    for (bool mem : {false, true}) {
      // ModR/M.reg selects the accumulator. r/m selects RCX or [RDI].
      u8 rm = mem ? 0x07 : 0xC1;
      u8 group = base | rm;
      if (width == 8) {
        emit({0x80, group}, {}, mem, 1);
        if (compat) emit({0x82, group}, {}, mem, 1);
      } else {
        emit({0x81, group}, {}, mem, bytes);
        emit({0x83, group}, {}, mem, 1);
      }
      emit({op, rm}, {.rax = a}, mem);
      emit({u8(op + 2), rm}, {.rax = a}, mem);
    }
  }

  if (width < 32 || !host_has(feature::ADX)) return;
  for (bool adox : {false, true}) {
    for (bool mem : {false, true}) {
      for (int carry : {0, 1}) {
        TestCase tc;
        tc.category = "Addition forms";
        tc.name = std::format("{} mode={} width={} {} carry={}", adox ? "adox" : "adcx",
                              mode, width, mem ? "mem" : "reg", carry);
        tc.code.push_back(adox ? 0xF3 : 0x66);
        if (width == 64) tc.code.push_back(0x48);
        tc.code.insert(tc.code.end(), {0x0F, 0x38, 0xF6, u8(mem ? 0x07 : 0xC1)});
        u64 flag = adox ? FL_OF : FL_CF;
        tc.initial.rflags = initial_flags(flag, carry ? flag : 0);
        // a + b is all ones. Only the incoming carry wraps it to zero.
        tc.initial.rax = a;
        init_operands(tc, mem);
        tests.push_back(std::move(tc));
      }
    }
  }
}

// Non-ADX 0F 38 F6 fault priority is checked separately. Here the
// encodings are valid except where LOCK or long mode forbids them.
static void test_addition_edges(std::vector<TestCase> &tests, bool compat) {
  constexpr u64 noncanonical = 0x0100000000000000;
  auto add = [&](std::string name, std::vector<u8> code, ArchState initial, int vector = -1) {
    tests.push_back({.name = std::move(name),
                     .category = compat ? "Addition compatibility" : "Addition long mode",
                     .code = std::move(code), .initial = initial,
                     .expect_fault = vector >= 0, .expected_vector = vector,
                     .compat_mode = compat, .enable_paging = true});
  };

  for (bool adc : {false, true}) {
    u8 base = adc ? 0x10 : 0;
    std::string name = adc ? "adc " : "add ";
    u64 flags = initial_flags(adc ? FL_CF : 0, FL_CF);
    constexpr u64 a = 0xA53C00117F80C0FF, b = 0x01020304FFFF5B12;
    add(name + "dh,bh", {u8(base + 2), 0xF7}, {.rbx = b, .rdx = a, .rflags = flags});
    if (!compat) {
      add(name + "sil,dil", {0x40, u8(base + 2), 0xF7}, {.rsi = a, .rdi = b, .rflags = flags});
      add(name + "82h alias", {0x82, u8(base | 0xC1), 0x80}, {}, 6);
      add(name + "noncanonical DS", {u8(base + 1), 0x07},
          {.rax = a, .rdi = noncanonical, .rflags = flags}, 13);
      add(name + "noncanonical SS", {u8(base + 1), 0x45, 0},
          {.rax = a, .rbp = noncanonical, .rflags = flags}, 12);
    }

    ArchState fault{.rax = a, .rdi = GUEST_MEM_SIZE, .rflags = flags};
    add(name + "write fault", {u8(base + 1), 0x07}, fault, 14);
    add(name + "read fault", {u8(base + 3), 0x07}, fault, 14);
    add("lock " + name + "ecx,eax", {0xF0, u8(base + 1), 0xC1}, {}, 6);
    add("lock " + name + "eax,[rdi]", {0xF0, u8(base + 3), 0x07}, {.rdi = GUEST_MEM_SIZE}, 6);
    add("lock " + name + "ecx,imm8", {0xF0, 0x83, u8(base | 0xC1), 0x80}, {}, 6);
  }

  if (host_has(feature::ADX)) {
    for (u8 prefix : {0x66, 0xF3}) {
      std::string name = prefix == 0x66 ? "adcx " : "adox ";
      u64 flag = prefix == 0x66 ? FL_CF : FL_OF;
      u64 flags = initial_flags(flag, flag);
      add(name + "eax,eax without AVX state", {prefix, 0x0F, 0x38, 0xF6, 0xC0},
          {.rax = 0xABCD12347FFFFFFF, .rflags = flags});
      tests.back().xcr0_override = 3;
      if (!compat) {
        add(name + "noncanonical DS", {prefix, 0x0F, 0x38, 0xF6, 0x07},
            {.rax = 1, .rdi = noncanonical, .rflags = flags}, 13);
        add(name + "noncanonical SS", {prefix, 0x0F, 0x38, 0xF6, 0x45, 0},
            {.rax = 1, .rbp = noncanonical, .rflags = flags}, 12);
      }
      add(name + "read fault", {prefix, 0x0F, 0x38, 0xF6, 0x07},
          {.rax = 1, .rdi = GUEST_MEM_SIZE, .rflags = flags}, 14);
      add("lock " + name + "eax,[rdi]", {0xF0, prefix, 0x0F, 0x38, 0xF6, 0x07},
          {.rdi = GUEST_MEM_SIZE}, 6);
    }
  }
}

void add_systematic_tests(std::vector<TestCase> &tests) {
  std::string name;
  int sizes[] = {8, 16, 32, 64};
  const char *sz_sfx[] = {"8", "16", "32", "64"};
  std::string cat;

  auto add = [&](const std::string &n, std::vector<u8> code, ArchState init,
                 u64 mask) {
    tests.push_back({n, cat, std::move(code), init, mask});
  };

  // 0F 38 F6 needs 66 or F3 for ADX. Without a prefix it would
  // be WRSSD, which is unavailable with CET disabled. In both cases
  // below, #UD precedes any #PF on the apparent memory operand.
  for (bool f2 : {false, true}) {
    TestCase tc;
    tc.name = f2 ? "f2 0f 38 f6 [rdi]" : "0f 38 f6 [rdi] without mandatory prefix";
    tc.category = "Addition prefix faults";
    tc.code = {0x0F, 0x38, 0xF6, 0x07};
    if (f2) tc.code.insert(tc.code.begin(), 0xF2);
    tc.initial = {.rdi = GUEST_MEM_SIZE};
    tc.expect_fault = true;
    tc.expected_vector = 6;
    tc.enable_paging = true;
    tests.push_back(std::move(tc));
  }

  // SDM Vol. 2A §2.2.1.6. The negative displacement makes RIP+disp32
  // underflow. Both addresses fault on access, but CR2 distinguishes
  // them. LEA uses the address directly. BT fixes it up before indexing
  // the bit string. ADD includes a trailing immediate in the base, and
  // VPADDD uses the EVEX ModR/M decoder.
  for (bool addr32 : {false, true}) {
    auto check = [&](const char *op, std::vector<u8> code, ArchState input, bool fault = true) {
      if (addr32) code.insert(code.begin(), 0x67);
      TestCase tc;
      tc.name = std::format("{} [{}-0x80000000]", op, addr32 ? "eip" : "rip");
      tc.category = "Addition relative addressing";
      tc.code = std::move(code);
      tc.initial = input;
      tc.expect_fault = fault;
      tc.expected_vector = fault ? 14 : -1;
      tc.enable_paging = true;
      tests.push_back(std::move(tc));
    };
    check("lea rax,", {0x48, 0x8D, 0x05, 0, 0, 0, 0x80}, {}, false);
    check("bt", {0x0F, 0xA3, 0x0D, 0, 0, 0, 0x80}, {.rcx = 32});
    check("add", {0x83, 0x05, 0, 0, 0, 0x80, 1}, {});
    ArchState s;
    s.xmm[1] = {};
    check("vpaddd zmm0,zmm1,", {0x62, 0xF1, 0x75, 0x48, 0xFE, 0x05, 0, 0, 0, 0x80}, s);
  }

  // ================================================================
  // 1. ALU reg,reg — 8 ops × 4 sizes × NVALS × NVALS
  //    Tests all flag-setting ALU operations with boundary values.
  // ================================================================
  cat = "ALU reg,reg";
  struct AluOp { const char *name; u8 base; u64 mask; };
  AluOp alu_ops[] = {
    {"add", 0x00, FL_ALL}, {"or",  0x08, FL_NO_AF},
    {"adc", 0x10, FL_ALL}, {"sbb", 0x18, FL_ALL},
    {"and", 0x20, FL_NO_AF}, {"sub", 0x28, FL_ALL},
    {"xor", 0x30, FL_NO_AF}, {"cmp", 0x38, FL_ALL},
  };

  for (int si = 0; si < 4; si++) {
    for (auto &op : alu_ops) {
      name = std::format("ALU {} {}", op.name, sz_sfx[si]);
      cat = name;
      for (int i = 0; i < NVALS; i++) {
        for (int j = 0; j < NVALS; j++) {
          ArchState init = {
            .rax = VALS[i], .rbx = VALS[j],
            .rflags = initial_flags(op.base == 0x10 || op.base == 0x18 ? FL_CF : 0),
          };
          name = std::format("S {}{} {},{}", op.name, sz_sfx[si], i, j);
          add(name, encode_alu_rr(op.base, sizes[si], 0, 3),
              init, op.mask);
        }
      }
    }
  }

  // ADC/SBB with CF=1 — exercises carry-in path with all value pairs
  for (int oi : {2, 3}) {
    auto &op = alu_ops[oi];
    for (int si = 0; si < 4; si++) {
      name = std::format("ADC/SBB CF=1 {} {}", op.name, sz_sfx[si]);
      cat = name;
      for (int i = 0; i < NVALS; i++) {
        for (int j = 0; j < NVALS; j++) {
          ArchState init = {.rax = VALS[i], .rbx = VALS[j],
                            .rflags = initial_flags(FL_CF, FL_CF)};
          name = std::format("S {}{} cf {},{}", op.name, sz_sfx[si], i, j);
          add(name, encode_alu_rr(op.base, sizes[si], 0, 3),
              init, op.mask);
        }
      }
    }
  }

  // TEST reg,reg — like AND but only sets flags, doesn't write result
  for (int si = 0; si < 4; si++) {
    name = std::format("TEST {}", sz_sfx[si]);
    cat = name;
    for (int i = 0; i < NVALS; i++) {
      for (int j = 0; j < NVALS; j++) {
        ArchState init = {.rax = VALS[i], .rbx = VALS[j]};
        name = std::format("S test{} {},{}", sz_sfx[si], i, j);
        add(name, encode_alu_rr(0x84, sizes[si], 0, 3),
            init, FL_NO_AF);
      }
    }
  }

  add_rotate_tests(tests);
  add_bmi_tests(tests);
  add_division_tests(tests);
  add_signed_integer_tests(tests);

  // ================================================================
  // 2. Shifts by CL — 7 ops × 4 sizes × NSHIFTS × NVALS
  //    Tests shift/rotate with boundary counts and values.
  //    Check every defined flag, including preserved flags at zero count.
  // ================================================================
  add_group2_count_tests(tests);
  add_double_shift_tests(tests);
  struct ShiftOp { const char *name; int digit; bool needs_cf; };
  ShiftOp shift_ops[] = {
    {"shl", 4, false},
    {"shr", 5, false},
    {"sar", 7, false},
    {"rol", 0, false},
    {"ror", 1, false},
    {"rcl", 2, true},
    {"rcr", 3, true},
  };

  for (auto &op : shift_ops) {
    for (int si = 0; si < 4; si++) {
      cat = std::format("Shift {} {}", op.name, sz_sfx[si]);
      for (int ci = 0; ci < NSHIFTS; ci++) {
        for (int vi = 0; vi < NVALS; vi++) {
          ArchState init = {
            .rax = VALS[vi], .rcx = SHIFT_COUNTS[ci],
            .rflags = initial_flags(shift_input_flags_mask(op.digit, sizes[si], SHIFT_COUNTS[ci])),
          };
          name = std::format("S {}{} c{} {}", op.name, sz_sfx[si], (int)SHIFT_COUNTS[ci], vi);
          add(name, encode_shift_cl(op.digit, sizes[si], 0),
              init, shift_flags_mask(op.digit, sizes[si], SHIFT_COUNTS[ci]));
        }
      }
    }

    // RCL/RCR with CF=1 — carry is rotated through the value
    if (op.needs_cf) {
      for (int si = 0; si < 4; si++) {
        cat = std::format("Shift {} CF=1 {}", op.name, sz_sfx[si]);
        for (int ci = 0; ci < NSHIFTS; ci++) {
          for (int vi = 0; vi < NVALS; vi++) {
            ArchState init = {
              .rax = VALS[vi], .rcx = SHIFT_COUNTS[ci],
              .rflags = initial_flags(shift_input_flags_mask(op.digit, sizes[si], SHIFT_COUNTS[ci]), FL_CF),
            };
            name = std::format("S {}{} cf c{} {}", op.name, sz_sfx[si], (int)SHIFT_COUNTS[ci], vi);
            add(name, encode_shift_cl(op.digit, sizes[si], 0),
                init, shift_flags_mask(op.digit, sizes[si], SHIFT_COUNTS[ci]));
          }
        }
      }
    }
  }

  // ================================================================
  // 3. Unary ops — INC/DEC/NEG/NOT × 4 sizes × NVALS
  //    Both initial backgrounds verify that INC/DEC preserve carry.
  // ================================================================
  cat = "Unary ops";
  struct UnaryOp { const char *name; u8 op8; u8 op; int digit; u64 mask; };
  UnaryOp unary_ops[] = {
    {"inc", 0xFE, 0xFF, 0, FL_ALL},
    {"dec", 0xFE, 0xFF, 1, FL_ALL},
    {"neg", 0xF6, 0xF7, 3, FL_ALL},
    {"not", 0xF6, 0xF7, 2, FL_ALL},
  };

  for (auto &op : unary_ops) {
    for (int si = 0; si < 4; si++) {
      for (int vi = 0; vi < NVALS; vi++) {
        ArchState init = {.rax = VALS[vi]};
        name = std::format("S {}{} {}", op.name, sz_sfx[si], vi);
        add(name, encode_unary(op.op8, op.op, op.digit, sizes[si], 0),
            init, op.mask);
      }
    }
  }

  // ================================================================
  // 4. MUL/IMUL 1-operand (64-bit) — NVALS × NVALS
  //    RAX * RBX -> RDX:RAX. Only CF and OF are defined.
  // ================================================================
  cat = "MUL";
  for (int i = 0; i < NVALS; i++) {
    for (int j = 0; j < NVALS; j++) {
      ArchState init = {.rax = VALS[i], .rbx = VALS[j]};
      name = std::format("S mul64 {},{}", i, j);
      add(name, {0x48, 0xF7, 0xE3}, init, FL_CF_OF);
    }
  }

  cat = "IMUL";
  for (int i = 0; i < NVALS; i++) {
    for (int j = 0; j < NVALS; j++) {
      ArchState init = {.rax = VALS[i], .rbx = VALS[j]};
      name = std::format("S imul64 {},{}", i, j);
      add(name, {0x48, 0xF7, 0xEB}, init, FL_CF_OF);
    }
  }

  // ================================================================
  // 5. DIV/IDIV (64-bit) — NVALS × NVALS (skip div-by-zero / overflow)
  //    RDX:RAX / RBX -> RAX=quot, RDX=rem. Arithmetic flags undefined.
  // ================================================================
  cat = "DIV";
  for (int i = 0; i < NVALS; i++) {
    for (int j = 0; j < NVALS; j++) {
      if (VALS[j] == 0) continue;

      // DIV: RDX=0 so quotient always fits (dividend < 2^64, divisor > 0)
      ArchState init = {.rax = VALS[i], .rbx = VALS[j], .rdx = 0};
      name = std::format("S div64 {},{}", i, j);
      add(name, {0x48, 0xF7, 0xF3}, init, FL_NONE);
    }
  }

  cat = "IDIV";
  for (int i = 0; i < NVALS; i++) {
    for (int j = 0; j < NVALS; j++) {
      if (VALS[j] == 0) continue;

      // IDIV: sign-extend RAX into RDX:RAX.
      // Skip INT64_MIN / -1 (quotient overflow -> #DE).
      i64 dividend = (i64)VALS[i];
      i64 divisor = (i64)VALS[j];
      if (dividend == (i64)0x8000000000000000 && divisor == -1)
        continue;

      ArchState init = {
        .rax = VALS[i],
        .rbx = VALS[j],
        .rdx = (dividend < 0) ? 0xFFFFFFFFFFFFFFFF : 0ULL,
      };
      name = std::format("S idiv64 {},{}", i, j);
      add(name, {0x48, 0xF7, 0xFB}, init, FL_NONE);
    }
  }

  // ================================================================
  // 6. Register variation — ADD r64,r64 with all non-RSP register pairs
  //    Catches REX.R / REX.B encoding bugs.
  // ================================================================
  cat = "Register variation";
  for (int dst = 0; dst < 16; dst++) {
    if (dst == 4) continue;  // skip RSP
    for (int src = 0; src < 16; src++) {
      if (src == 4 || src == dst) continue;
      ArchState init = {};
      set_gpr(init, dst, 0x123456789ABCDEF0);
      set_gpr(init, src, 0x0FEDCBA987654321);
      name = std::format("S add {},{}", GPR_NAMES[dst], GPR_NAMES[src]);
      add(name, encode_alu_rr(0x00, 64, dst, src), init, FL_ALL);
    }
  }

  // ================================================================
  // 7. Random testing — supplement stratified tests with randomized
  //    inputs biased 75% toward interesting values.
  // ================================================================
  cat = "Random";
  std::mt19937_64 rng(12345);  // fixed seed for reproducibility
  for (int t = 0; t < 1000; t++) {
    int oi = rng() % 8;
    int si = rng() % 4;
    auto &op = alu_ops[oi];

    u64 a = (rng() % 4) ? VALS[rng() % NVALS] : rng();
    u64 b = (rng() % 4) ? VALS[rng() % NVALS] : rng();
    u64 fl = 0x2 | ((rng() & 1) ? FL_CF : 0ULL);
    ArchState init = {
      .rax = a, .rbx = b,
      .rflags = initial_flags(op.base == 0x10 || op.base == 0x18 ? FL_CF : 0, fl),
    };

    name = std::format("S rand {}{} {}", op.name, sz_sfx[si], t);
    add(name, encode_alu_rr(op.base, sizes[si], 0, 3), init, op.mask);
  }

  for (bool compat : {false, true}) {
    for (int width : sizes)
      if (!compat || width != 64) test_alu_operand_forms(tests, compat, width);
    test_addition_edges(tests, compat);
    test_neg_not_or_edges(tests, compat);

    for (bool borrow : {true, false}) {
      u8 base = borrow ? 0x18 : 0x28;
      auto sub = [&](std::string name, std::vector<u8> code, ArchState s, int fault = -1) {
        tests.push_back({.name = std::format("{} {} {}", compat ? 32 : 64,
                                             borrow ? "sbb" : "sub", name),
                         .category = borrow ? "SBB edges" : "SUB edges",
                         .code = std::move(code), .initial = s,
                         .expect_fault = fault >= 0, .expected_vector = fault,
                         .compat_mode = compat, .enable_paging = true});
      };
      // With CF=1, -1 plus borrow wraps to zero in SBB. Subtracting
      // the full value from zero sets both CF and the initially clear
      // AF. SUB ignores incoming CF and produces one for both fills.
      sub("eax,-1", {0x83, u8(base | 0xc0), 0xff},
          {.rax = 0xfedcba9800000000, .rflags = initial_flags(FL_AF, 0)});
      sub("dh,bh", {u8(base + 2), 0xf7}, {.rbx = 0x7f00, .rdx = 0x8000});
      sub("read fault", {u8(base + 3), 7}, {.rdi = GUEST_MEM_SIZE}, 14);
      sub("locked write fault", {0xf0, 0x83, u8(base | 7), 0xff}, {.rdi = GUEST_MEM_SIZE}, 14);
      sub("lock register", {0xf0, u8(base + 1), 0xc8}, {}, 6);
      sub("lock memory source", {0xf0, u8(base + 3), 7}, {.rdi = GUEST_MEM_SIZE}, 6);
      if (!compat) {
        sub("sil,dil", {0x40, u8(base + 2), 0xf7}, {.rsi = 0x80, .rdi = 0x7f});
        sub(borrow ? "82 /3 in long mode" : "82 /5 in long mode",
            {0x82, u8(base | 0xc0), 0x81}, {}, 6);
        sub("noncanonical DS", {u8(base + 1), 7}, {.rdi = 0x0100000000000000}, 13);
        sub("noncanonical SS", {u8(base + 1), 0x45, 0}, {.rbp = 0x0100000000000000}, 12);
      }
    }
  }
}
