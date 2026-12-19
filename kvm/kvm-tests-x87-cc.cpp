// x87 condition codes that report on the operation rather than compare:
// C2 of FSIN, FCOS, FSINCOS and FPTAN for a source out of range, and the
// quotient bits and C2 (partial remainder) of FPREM and FPREM1; and the
// stack faults of these and of FCOMI and FCMOVcc.
//
// Each case loads an explicit x87 state with FRSTOR (TOP = 3, the
// condition codes all clear or C3, C2, C1 and C0 all set, so that a code
// the instruction leaves is told from one it sets or clears), executes the
// instruction, and reads the status word with FNSTSW AX. Keep both the
// guest-visible status and all live results for comparison. For example,
// range reduction near 2^63 can differ between implementations.

#include "kvm-harness.h"
#include <optional>

namespace {

struct F80 {
  u64 m;   // significand, integer bit 63
  u16 se;  // sign and biased exponent
};

constexpr u64 INT_BIT = 1ull << 63;

// A value the host's long double holds exactly.
F80 f80(long double x) {
  F80 v;
  memcpy(&v.m, &x, 8);
  memcpy(&v.se, reinterpret_cast<const u8 *>(&x) + 8, 2);
  return v;
}

// The tag of a non-empty register (SDM Vol.1 §8.1.7, Figure 8-7).
u16 tag_of(F80 v) {
  u16 exp = v.se & 0x7FFF;
  if (exp == 0) return v.m == 0 ? 1 : 2;
  if (exp == 0x7FFF || !(v.m & INT_BIT)) return 2;
  return 0;
}

// The 108-byte FRSTOR image (32-bit protected-mode layout, SDM Vol.1
// Figure 8-9) with TOP = 3 and st[i] in ST(i); an empty optional is an
// empty register.
std::vector<u8> x87_image(u16 cw, u16 cc, const std::vector<std::optional<F80>> &st) {
  constexpr unsigned TOP = 3;
  std::vector<u8> image(108, 0);
  u16 sw = (TOP << 11) | cc, tw = 0xFFFF;
  for (unsigned i = 0; i < st.size(); i++) {
    if (!st[i]) continue;
    unsigned phys = (TOP + i) & 7;
    tw = (tw & ~(3u << (2 * phys))) | (tag_of(*st[i]) << (2 * phys));
    memcpy(&image[28 + 10 * i], &st[i]->m, 8);
    memcpy(&image[28 + 10 * i + 8], &st[i]->se, 2);
  }
  memcpy(&image[0], &cw, 2);
  memcpy(&image[4], &sw, 2);
  memcpy(&image[8], &tw, 2);
  return image;
}

// frstor [rdi+0x100], instruction sequence, fnstsw ax
// An insn that ends having read the status word into AX itself sets
// read_sw = false: FNSTSW leaves the condition codes undefined.
TestCase x87_case(const std::string &category, const std::string &name, std::vector<u8> image,
                  const std::vector<u8> &insn, bool read_sw = true) {
  TestCase tc;
  tc.name = name;
  tc.category = category;
  tc.code = {0xDD, 0xA7, 0x00, 0x01, 0x00, 0x00};
  tc.code.insert(tc.code.end(), insn.begin(), insn.end());
  if (read_sw) tc.code.insert(tc.code.end(), {0xDF, 0xE0});
  tc.initial.rdi = DATA_ADDR;
  tc.init_data = std::vector<u8>(0x100, 0);
  tc.init_data.insert(tc.init_data.end(), image.begin(), image.end());
  return tc;
}

// FRSTOR preloads a nonzero TOP. The harness compares the live FSW, tags
// and every occupied register even for instructions that do not pop.
static void add_x87_operand_tests(std::vector<TestCase> &tests) {
  const F80 zero = f80(0), one = f80(1), inf{INT_BIT, 0x7fff};
  const F80 qnan{0xc000000000000007ull, 0x7fff}, snan{INT_BIT + 3, 0x7fff};
  using Stack = std::vector<std::optional<F80>>;
  const Stack full{f80(-7), f80(3), one, f80(5), f80(8), f80(-2), f80(-3), f80(-4)};
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> op, const Stack &st, u16 cw = 0x37f,
                   u16 sw = 0x4700) -> TestCase & {
      auto tc = x87_case("x87 operands", std::format("{} {} cw={:04x}", compat ? 32 : 64, name, cw),
                         x87_image(cw, sw, st), op);
      tc.compat_mode = compat;
      return tests.emplace_back(std::move(tc));
    };

    // ST(i) ranges over the full logical stack, including aliasing ST(0)
    // and wrapping through physical register zero.
    for (u8 i = 0; i < 8; i++) {
      const struct { const char *name; u8 op, base; } ops[] = {
        {"fadd", 0xd8, 0xc0}, {"fadd to", 0xdc, 0xc0}, {"faddp", 0xde, 0xc0},
        {"fdiv", 0xd8, 0xf0}, {"fdiv to", 0xdc, 0xf8}, {"fdivp", 0xde, 0xf8},
        {"fdivr", 0xd8, 0xf8}, {"fdivr to", 0xdc, 0xf0}, {"fdivrp", 0xde, 0xf0},
        {"fcom", 0xd8, 0xd0}, {"fcomp", 0xd8, 0xd8},
        {"fcomi", 0xdb, 0xf0}, {"fcomip", 0xdf, 0xf0},
        {"fucomi", 0xdb, 0xe8}, {"fucomip", 0xdf, 0xe8}, {"ffree", 0xdd, 0xc0},
      };
      for (auto [name, op, base] : ops)
        add(std::format("{} st({})", name, i), {op, u8(base + i)}, full);

      for (u8 n = 0; n < 8; n++) {
        constexpr u64 inputs[] = {FL_CF, FL_ZF, FL_CF | FL_ZF, FL_PF};
        u64 bits = inputs[n % 4];
        for (u64 flags : {u64(0), FL_CF, FL_PF, FL_ZF, FL_CF | FL_ZF}) {
          if (flags & ~bits) continue;
          auto &tc = add(std::format("fcmov cc={} st({}) flags={:x}", n, i, flags),
                         {u8(0xda + n / 4), u8(0xc0 + n % 4 * 8 + i)}, full);
          tc.initial.rflags = initial_flags(bits, flags);
        }
      }
    }
    add("fcompp", {0xde, 0xd9}, full);
    add("fdecstp wrap", {0xd9,0xf6, 0xd9,0xf6, 0xd9,0xf6, 0xd9,0xf6}, full);

    // FABS and FCHS only change the sign bit, including on unsupported
    // encodings. Keep F2XM1 inside its specified closed interval.
    for (F80 v : {zero, f80(-0.L), f80(-1), f80(1), f80(0.5L), F80{1,0}, F80{1,0x8000}}) {
      for (u16 cw : {0x037f, 0x037d}) {
        add(std::format("f2xm1 {:04x}:{:016x}", v.se, v.m), {0xd9,0xf0}, {v}, cw);
        add(std::format("fcos {:04x}:{:016x}", v.se, v.m), {0xd9,0xff}, {v}, cw);
      }
    }
    for (F80 v : {f80(-0.L), inf, snan, qnan, F80{5,0xc141}, F80{3,0x8000}}) {
      auto arg = std::format("{:04x}:{:016x}", v.se, v.m);
      add("fabs " + arg, {0xd9,0xe1}, {v}, 0x37c);
      add("fchs " + arg, {0xd9,0xe0}, {v}, 0x37c);
    }
    for (F80 numerator : {zero, one, inf, qnan, snan}) {
      auto arg = std::format("{:04x}:{:016x} / 0", numerator.se, numerator.m);
      for (u16 cw : {0x037f, 0x037a}) {
        add("fdivp " + arg, {0xde,0xf9}, {zero, numerator}, cw);
        add("fdivrp " + arg, {0xde,0xf1}, {numerator, zero}, cw);
      }
    }

    // D8/DC operate on binary32/64, DA/DE on signed dwords/words.
    // The low word of -65535 is +1. A page split checks each access size.
    for (u8 op : {0xd8,0xdc,0xda,0xde,0xdf}) {
      int bytes = op == 0xdf ? 10 : op == 0xdc ? 8 : op == 0xde ? 2 : 4;
      for (u8 reg : {0,2,3,4,6,7}) {
        if (op == 0xdf ? reg != 4 && reg != 6 : reg == 4) continue;
        auto name = std::format("{:02x} /{} m{}", op, reg, bytes * 8);
        auto &tc = add(name, {op, u8(8 * reg + 7)}, {f80(3), one});
        if (op == 0xdf) {
          std::fill_n(tc.init_data.begin(), 9, 0x99);
          tc.init_data[9] = 0x80; // -999999999999999999
        } else {
          u64 v = op == 0xdc ? 0xbff8000000000000ull : op == 0xd8 ? 0xbfc00000 : 0xffff0001;
          memcpy(tc.init_data.data(), &v, bytes);
        }
        if (op == 0xdf && reg == 6) continue; // FBSTP below
        for (bool over : {false, true}) {
          auto &edge = add(name + (over ? " across page" : " at page"),
                           {op, u8(8 * reg + 6)}, {f80(3), one});
          edge.initial.rsi = GUEST_MEM_SIZE - bytes + over;
          edge.enable_paging = true;
          edge.expect_fault = over;
          edge.expected_vector = over ? 14 : -1;
        }
      }
    }
    // Check all splits, including eight or nine writable bytes on
    // Emerald Rapids, where the first eight are committed before #PF.
    for (bool packed : {false, true}) {
      for (int avail = 1; avail <= 10; avail++) {
        auto name = std::format("{} m80 with {} bytes mapped", packed ? "fbstp" : "fstp", avail);
        std::vector<u8> op = packed ? std::vector<u8>{0xdf,0x36} : std::vector<u8>{0xdb,0x3e};
        auto &edge = add(name, op, {f80(-123456789123456789.L), one});
        edge.initial.rsi = GUEST_MEM_SIZE - avail;
        edge.enable_paging = true;
        edge.expect_fault = avail < 10;
        edge.expected_vector = avail < 10 ? 14 : -1;
      }
    }
    for (u16 cw : {0x037f, 0x037e}) {
      for (u8 op : {0xde, 0xda}) {
        for (u8 modrm : {0x17, 0x1f})
          add(std::format("ficom qnan {:02x} {:02x}", op, modrm), {op,modrm}, {qnan}, cw, 0);
      }
      add("fbld full stack", {0xdf,0x27}, full, cw);
      add("fbstp empty", {0xdf,0x37}, {}, cw);
      add("fbstp qnan", {0xdf,0x37}, {qnan,one}, cw);
      add("fbstp 19 digits", {0xdf,0x37}, {f80(1e18L),one}, cw);
    }
    add("fbld negative zero", {0xdf,0x27}, {}).init_data[9] = 0x80;
    for (u16 cw : {0x037f, 0x077f, 0x0b7f, 0x0f7f, 0x035f})
      for (long double v : {-0.L, 0.5L, -1.5L, 999999999999999999.5L})
        add(std::format("fbstp {:.1f}", v), {0xdf,0x37}, {f80(v),one}, cw);

    // Enable CR0.NE and define the arithmetic flags with CMP after
    // MOV CR0. Restore a sticky IE, masked or pending. The waiting
    // instructions must deliver #MF even before an unmapped operand.
    auto sticky = [&](std::string name, std::vector<u8> op, bool pending, bool wait) {
      auto &tc = add(name, op, full, pending ? 0x37e : 0x37f, 0x477f);
      tc.code.insert(tc.code.begin(), {0x0f,0x22,0xc0, 0x39,0xc9});
      tc.initial.rax = 0x80000031;
      tc.initial.rcx = 0;
      tc.initial.rsi = GUEST_MEM_SIZE;
      tc.initial.mxcsr = 0x1fbf;
      tc.enable_paging = true;
      if (pending && wait) {
        tc.expect_fault = true;
        tc.expected_vector = 16;
      }
    };
    for (bool pending : {false, true}) {
      sticky("fclex", {0x9b,0xdb,0xe2}, pending, true);
      sticky("fnclex", {0xdb,0xe2}, pending, false);
    }
    sticky("f2xm1 pending", {0xd9,0xf0}, true, true);
    sticky("fabs pending", {0xd9,0xe1}, true, true);
    sticky("fchs pending", {0xd9,0xe0}, true, true);
    sticky("fcmovb pending", {0xda,0xc1}, true, true);
    sticky("fadd pending", {0xd8,0x06}, true, true);
    sticky("fbld pending", {0xdf,0x26}, true, true);
    sticky("fbstp pending", {0xdf,0x36}, true, true);
    sticky("fcom pending", {0xd8,0x16}, true, true);
    sticky("fidiv pending", {0xde,0x36}, true, true);
    sticky("fidivr pending", {0xda,0x3e}, true, true);
    sticky("ficom pending", {0xde,0x16}, true, true);
  }

  // At offset FFFFFFF8h the low qword reaches DATA_ADDR via FS.
  // The high word wraps to FS:0, which is unmapped. Also check an
  // ordinary RIP-relative operand with a nonzero high word.
  const struct { const char *name; u8 op, reg; } forms[] = {
    {"fld",0xdb,5}, {"fstp",0xdb,7}, {"fbld",0xdf,4}, {"fbstp",0xdf,6}
  };
  for (auto [name, op, reg] : forms) {
    for (bool wrap : {false, true}) {
      if (wrap && !host_has(feature::FSGSBASE)) continue;
      for (bool relative : {false, true}) {
        if (!wrap && !relative) continue;
        auto desc = std::format("{} m80 {}", name, !wrap ? "[rip+disp32]" :
                                relative ? "fs:[eip+disp32]" : "fs:[ebx]");
        auto tc = x87_case("x87 m80 addressing", desc, x87_image(0x37f, 0x4700, {f80(-1)}), {}, false);
        u32 offset = wrap ? 0xfffffff8U : DATA_ADDR;
        if (wrap) {
          tc.initial.rsi = DATA_ADDR - u64(offset);
          tc.code.insert(tc.code.end(), {0xf3,0x48,0x0f,0xae,0xd6, 0x64,0x67}); // wrfsbase rsi; fs: 67h
        }
        tc.code.insert(tc.code.end(), {op, u8(8 * reg + (relative ? 5 : 3))});
        if (relative) {
          u32 disp = offset - CODE_ADDR - tc.code.size() - 4;
          for (int i = 0; i < 4; i++) tc.code.push_back(u8(disp >> (8 * i)));
        } else tc.initial.rbx = offset;
        if (reg == 4) {
          tc.init_data[0] = 0x12;
          tc.init_data[9] = 0x80;
        } else if (reg == 5) {
          tc.init_data[7] = 0x80;
          tc.init_data[8] = 0xff;
          tc.init_data[9] = 0xbf;
        }
        tc.enable_paging = true;
        tc.expect_fault = wrap;
        tc.expected_vector = wrap ? 14 : -1;
        tests.push_back(std::move(tc));
      }
    }
  }
}

}  // namespace

void add_x87_cc_tests(std::vector<TestCase> &tests) {
  add_x87_operand_tests(tests);
  const F80 five = {0xA000000000000000ull, 0x4001};
  const F80 seven = {0xE000000000000000ull, 0x4001};

  // SDM Table 3-44. Use the raw 80-bit encoding to distinguish real and
  // pseudo-denormals, the unsupported encodings with J=0, NaNs and
  // infinities. Empty registers retain the sign of the old value.
  for (bool compat : {false, true}) {
    for (u16 sign : {0, 0x8000}) {
      auto examine = [&](const char *kind, u16 exp, u64 m, bool empty = false) {
        F80 x = {m, u16(exp | sign)};
        auto name = std::format("{} fxam {} sign={}", compat ? 32 : 64, kind, sign >> 15);
        auto tc = x87_case("x87 examine", name, x87_image(0x037F, 0x4700, {x}),
                           empty ? std::vector<u8>{0xDD, 0xC0, 0xD9, 0xE5}
                                 : std::vector<u8>{0xD9, 0xE5});
        tc.compat_mode = compat;
        tests.push_back(std::move(tc));
      };
      examine("zero", 0, 0);
      examine("denormal", 0, 1);
      examine("pseudo-denormal", 0, INT_BIT);
      examine("normal", 1, INT_BIT);
      examine("unnormal", 1, 1);
      examine("pseudo-infinity", 0x7FFF, 0);
      examine("pseudo-NaN", 0x7FFF, 1);
      examine("infinity", 0x7FFF, INT_BIT);
      examine("SNaN", 0x7FFF, INT_BIT | 1);
      examine("QNaN", 0x7FFF, INT_BIT | (INT_BIT >> 1));
      examine("empty", 0x3FFF, INT_BIT, true);
    }
  }

  // For an unmasked numerical exception that suppresses the store,
  // Zen 4 checks the address first. Emerald Rapids omits the access.
  // A masked stack fault still attempts to write the indefinite.
  for (bool compat : {false, true}) {
    auto check = [&](const char *op, u8 escape, u8 digit, u16 cw, bool empty) {
      auto img = empty ? x87_image(cw, 0x4700, {})
                       : x87_image(cw, 0x4700, {F80{INT_BIT, 0x6000}});
      for (bool page : {false, true}) {
        std::vector<u8> insn;
        if (!page && compat) insn.push_back(0x2E); // CS is read-only
        insn.insert(insn.end(), {escape, u8((digit << 3) | 6)});
        auto name = std::format("{} {} {} cw={:04x} {}", compat ? 32 : 64, op,
                                empty ? "empty" : "large", cw,
                                page ? "page crossing" : compat ? "CS" : "noncanonical");
        auto tc = x87_case("x87 store faults", name, img, insn);
        tc.initial.rsi = page ? GUEST_MEM_SIZE - 1
                              : compat ? DATA_ADDR : 0x0100000000000000ULL;
        tc.compat_mode = compat;
        tc.enable_paging = page;
        if (amd_host() || cw == 0x037F) {
          tc.expect_fault = true;
          tc.expected_vector = page ? 14 : 13;
        }
        tests.push_back(std::move(tc));
      }
    };
    for (u16 cw : {0x037E, 0x037F}) {
      check("fst m32", 0xD9, 2, cw, true);
      check("fstp m32", 0xD9, 3, cw, true);
      check("fst m64", 0xDD, 2, cw, true);
      check("fstp m64", 0xDD, 3, cw, true);
      check("fstp m80", 0xDB, 7, cw, true);
      check("fist m16", 0xDF, 2, cw, true);
      check("fistp m32", 0xDB, 3, cw, true);
      check("fistp m64", 0xDF, 7, cw, true);
      if (host_has(feature::SSE3)) check("fisttp m64", 0xDD, 1, cw, true);
      check("fbstp", 0xDF, 6, cw, true);
    }
    check("fstp m32", 0xD9, 3, 0x0377, false);
    check("fist m16", 0xDF, 2, 0x037E, false);
  }

  // Exercise zero, infinity, finite and exceptional inputs. Keep
  // finite FYL2XP1 inputs within both documented domains.
  for (bool compat : {false, true}) {
    for (u16 cw : {0x037F, 0x037B, 0x037E}) {
      auto check = [&](const char *op, u8 byte, F80 x, F80 y) {
        auto name = std::format("{} {} cw={:04x} x={:04x}:{:016x} y={:04x}",
                                compat ? 32 : 64, op, cw, x.se, x.m, y.se);
        auto tc = x87_case("x87 components", name, x87_image(cw, 0x4700, {x, y}), {0xD9, byte});
        tc.compat_mode = compat;
        tests.push_back(std::move(tc));
      };
      const F80 inf = {INT_BIT, 0x7FFF}, nan = {INT_BIT | 1, 0x7FFF};
      for (auto x : {f80(0.0L), f80(-0.0L), f80(-0.25L), f80(0.25L), nan, inf, F80{1, 0}}) {
        check("fxtract", 0xF4, x, five);
        check("ftst", 0xE4, x, five);
        if (x.se != 0x7FFF || x.m != INT_BIT) {
          check("fyl2xp1", 0xF9, x, five);
          check("fyl2xp1", 0xF9, x, inf);
        }
        check("fyl2x", 0xF1, x, five);
        check("fyl2x", 0xF1, x, f80(0.0L));
        check("fyl2x", 0xF1, x, inf);
      }
      check("fyl2x", 0xF1, f80(1.0L), inf);
      check("fyl2x", 0xF1, f80(2.0L), f80(-3.0L));
    }
  }

  // FSTCW, FSTSW and FSTENV are FWAIT followed by the no-wait
  // encoding. With ZE pending, the wait must fault at its own RIP.
  for (bool compat : {false, true}) {
    for (bool wait : {false, true}) {
      for (bool pending : {false, true}) {
        auto check = [&](const char *what, std::vector<u8> code, bool env = false) {
          bool o16 = code[0] == 0x66;
          if (wait) code.insert(code.begin(), 0x9B);
          auto name = std::format("{} f{}{} pending={}", compat ? 32 : 64,
                                  wait ? "" : "n", what, pending);
          auto image = x87_image(0x037B, pending ? 0x4704 : 0x4700, {five, seven});
          auto tc = x87_case("x87 control stores", name, image, code, false);
          tc.compat_mode = compat;
          memset(tc.init_data.data(), 0xA5, 32);
          if (pending) {
            // Enable native delivery. Otherwise FWAIT with ES set
            // invokes the external FERR#/IGNNE# protocol.
            tc.initial.rcx = 0x80000031;
            tc.enable_paging = true;
            // MOV CR0 leaves arithmetic flags undefined. Restore the
            // input flags before FRSTOR so every flag is compared.
            tc.code.insert(tc.code.begin(), {0x9C, 0x0F, 0x22, 0xC1, 0x9D});
          }
          if (pending && wait) {
            tc.expect_fault = true;
            tc.expected_vector = 16;
          } else if (env) {
            x87_env_undefined(tc, 0, 0, o16);
          }
          tests.push_back(std::move(tc));
        };
        check("stcw", {0xD9, 0x3F});
        check("stsw m16", {0xDD, 0x3F});
        check("stsw ax", {0xDF, 0xE0});
        check("stenv m14", {0x66, 0xD9, 0x37}, true);
        check("stenv m28", {0xD9, 0x37}, true);
      }
    }
  }

  // Even an exact subnormal result raises unmasked underflow on
  // FST(P). Check the destination and whether FSTP advances TOP.
  for (bool dbl : {false, true}) {
    for (bool pop : {false, true}) {
      for (u16 cw : {0x037F, 0x036F}) {
        int emin = dbl ? -1022 : -126;
        auto store = [&](const char *kind, int exp, u64 m) {
          auto name = std::format("fst{} m{} {} cw={:04x}", pop ? "p" : "",
                                  dbl ? 64 : 32, kind, cw);
          F80 a = {m, u16(0x3FFF + exp)};
          auto tc = x87_case("x87 store range", name, x87_image(cw, 0x0200, {a, seven}),
                             {u8(dbl ? 0xDD : 0xD9), u8(pop ? 0x1F : 0x17)});
          memset(tc.init_data.data(), 0xA5, 8);
          tests.push_back(std::move(tc));
        };
        store("min normal", emin, INT_BIT);
        store("half min normal", emin - 1, INT_BIT);
        store("min subnormal", emin - (dbl ? 52 : 23), INT_BIT);
        store("round to normal", emin - 1, ~0ull);
        store("round to zero", emin - (dbl ? 53 : 24), INT_BIT);
      }
    }
  }

  // Compare a tiny dividend modulo a finite value and infinity.
  // With an infinite divisor the input is already the remainder.
  for (u8 modrm : {0xF8, 0xF5}) {
    for (u16 cw : {0x037F, 0x036F, 0x036D}) {
      for (u16 exp : {0x3FFF, 0x7FFE, 0x7FFF, 0xFFFF}) {
        for (u64 m : {u64(1), INT_BIT - 1, INT_BIT + 1}) {
          auto name = std::format("fprem{} CW={:04x} dividend={:016x} divisor={:04x}",
                                  modrm == 0xF5 ? "1" : "", cw, m, exp);
          tests.push_back(x87_case("x87 fprem", name,
                                   x87_image(cw, 0x4700, {F80{m, 0}, F80{INT_BIT, exp}}),
                                   {0xD9, modrm}));
        }
      }
    }
  }

  // Compare the EFLAGS and status word forms with C1 set. Both
  // processors report unordered on an unmasked invalid operand even
  // when the exception suppresses the pop (SDM Vol.2A, Tables 3-23,
  // 3-24 and 3-43 say the comparison flags are not set in this case).
  {
    const struct { const char *name; u8 op, modrm; } ops[] = {
      {"fcomi", 0xDB, 0xF1}, {"fcomip", 0xDF, 0xF1},
      {"fucomi", 0xDB, 0xE9}, {"fucomip", 0xDF, 0xE9},
      {"fcom", 0xD8, 0xD1}, {"fcomp", 0xD8, 0xD9}, {"fcompp", 0xDE, 0xD9},
      {"fucom", 0xDD, 0xE1}, {"fucomp", 0xDD, 0xE9}, {"fucompp", 0xDA, 0xE9},
    };
    const F80 inputs[] = {seven, {INT_BIT + 1, 0x7FFF}, {0xC000000000000001ull, 0x7FFF}, {1, 0}};
    for (auto [name, op, modrm] : ops) {
      for (u16 cw : {0x037F, 0x037C}) {
        for (F80 b : inputs) {
          for (u16 cc : {0x0200, 0x4700}) {
            auto what = std::format("{} cw={:#x} cc={:#x} ST1={:04x}{:016x}",
                                    name, cw, cc, b.se, b.m);
            tests.push_back(x87_case("x87 compare flags", what,
                                     x87_image(cw, cc, {five, b}), {op, modrm}));
          }
        }
      }
    }
  }

  // Widening an m32fp/m64fp arithmetic operand is part of the
  // operation. A separate FLD would quiet SNaNs and raise DE too soon.
  {
    const F80 qnan = {0xC000000000000007ull, 0x7FFF};
    const F80 snan = {INT_BIT + 5, 0x7FFF};
    const F80 unsupported = {5, 0x4141};
    for (u8 op : {0xD8, 0xDC}) {
      for (u16 cw : {0x037F, 0x037E, 0x037D, 0x0340}) {
        auto add = [&](const char *name, u8 reg, F80 st0, u64 data) {
          auto tc = x87_case("x87 memory arithmetic",
                             std::format("{} m{} cw={:#x}", name, op == 0xD8 ? 32 : 64, cw),
                             x87_image(cw, 0x0200, {st0, seven}), {op, u8(8 * reg + 7)});
          memcpy(tc.init_data.data(), &data, sizeof(data));
          tests.push_back(std::move(tc));
        };
        add("fadd qnan,snan", 0, qnan, op == 0xD8 ? 0x7F800001 : 0x7FF0000000000001ull);
        add("fmul qnan,tiny", 1, qnan, 1);
        add("fsub snan,tiny", 4, snan, 1);
        add("fsubr unsupported,tiny", 5, unsupported, 1);
        add("fdivr tiny,zero", 7, f80(0), 1);
        add("fmul small,tiny", 1, {INT_BIT, 1}, 1);
        add("fcomp qnan,tiny", 3, qnan, 1);
        add("fcomp normal,tiny", 3, five, 1);
      }
    }
  }

  // An unmasked overflow or underflow returns a rounded register
  // result with an adjusted exponent. Include exact tiny products,
  // inexact quotients, pop forms and operations with two results.
  {
    const F80 large = {INT_BIT, 0x7FFE};
    const F80 small = {INT_BIT, 1};
    const F80 tiny = {1, 0};
    for (u16 pc : {0x007F, 0x027F, 0x037F}) {
      for (u16 mask : {0, 0x18, 0x1A}) {
        u16 cw = pc & ~mask;
        auto add = [&](const char *name, F80 a, F80 b, u8 op, u8 modrm) {
          tests.push_back(x87_case("x87 register range", std::format("{} cw={:#x}", name, cw),
                                   x87_image(cw, 0, {a, b}), {op, modrm}));
        };
        add("fmul overflow", large, f80(2), 0xD8, 0xC9);
        add("faddp overflow", large, large, 0xDE, 0xC1);
        add("fdiv overflow", large, f80(0.375L), 0xD8, 0xF1);
        add("fmul underflow", small, f80(0.5L), 0xD8, 0xC9);
        add("fdiv underflow", small, seven, 0xD8, 0xF1);
        add("fscale underflow", small, f80(-1), 0xD9, 0xFD);
        add("fsincos tiny", tiny, seven, 0xD9, 0xFB);
        add("fptan tiny", tiny, seven, 0xD9, 0xF2);
        add("fdiv denormal divisor", large, tiny, 0xD8, 0xF1);
      }
    }
  }

  // Comparisons against an empty register report unordered even when
  // the unmasked stack fault prevents the pop. Read the status into AX.
  {
    const std::string cat = "x87 stack fault";
    const struct { const char *name; u8 op, modrm; } ops[] = {
      {"fcom", 0xD8, 0xD1}, {"fcomp", 0xD8, 0xD9}, {"fcompp", 0xDE, 0xD9},
      {"fucom", 0xDD, 0xE1}, {"fucomp", 0xDD, 0xE9}, {"fucompp", 0xDA, 0xE9},
      {"ftst", 0xD9, 0xE4}, {"fcom m32", 0xD8, 0x17}, {"fcomp m64", 0xDC, 0x1F},
      {"ficom m16", 0xDE, 0x17}, {"ficomp m32", 0xDA, 0x1F},
    };
    for (u16 cw : {0x037F, 0x037E}) {
      for (auto [name, op, modrm] : ops) {
        for (int empty : {0, 1}) {
          if (empty == 1 && (modrm < 0xC0 || op == 0xD9)) continue;
          std::vector<std::optional<F80>> st = {five, seven};
          st[empty] = std::nullopt;
          tests.push_back(x87_case(cat, std::format("{} empty={} cw={:#x}", name, empty, cw),
                                   x87_image(cw, 0x0200, st), {op, modrm}));
        }
      }
    }
  }

  // A push can have both an empty source and an occupied push slot.
  for (u16 cw : {0x037F, 0x037E}) {
    for (bool empty : {false, true}) {
      const struct { const char *name; u8 modrm; int src; } ops[] = {
        {"fld st1", 0xC1, 1}, {"fptan", 0xF2, 0}, {"fxtract", 0xF4, 0}, {"fsincos", 0xFB, 0},
      };
      for (auto [name, modrm, src] : ops) {
        std::vector<std::optional<F80>> st(8, five);
        if (empty) st[src] = std::nullopt;
        tests.push_back(x87_case("x87 stack fault",
                                 std::format("{} full slot empty={} cw={:#x}", name, empty, cw),
                                 x87_image(cw, 0, st), {0xD9, modrm}));
      }
    }
  }

  // A status read must expose the same flags to a second reader. Also
  // check the implicit wait in FSTSW and the conditions left by FLD.
  {
    const std::string cat = "x87 condition codes";
    for (u16 cc : {0x0000, 0x4700}) {
      auto image = x87_image(0x037F, cc, {five, seven});
      tests.push_back(x87_case(cat, std::format("fnstsw twice (SW={:04x})", cc),
                               image, {0xDF, 0xE0, 0x66, 0x89, 0xC3}));  // mov bx, ax
      tests.push_back(x87_case(cat, std::format("fstsw ax (SW={:04x})", cc),
                               image, {0x9B}));
      tests.push_back(x87_case(cat, std::format("fld st(1) (SW={:04x})", cc),
                               image, {0xD9, 0xC1}));
    }
  }

  // FSIN, FCOS, FSINCOS and FPTAN take a source in -2^63 < x < 2^63.
  // Outside it, "the C2 flag in the FPU status word is set, and the value
  // in register ST(0) remains unchanged.  The instruction does not raise
  // an exception"; FSINCOS and FPTAN push nothing.  Inside it, C2 := 0
  // (SDM Vol.2A, each instruction's Description and Operation).  C0 and C3
  // are undefined, and C1 is undefined when C2 is 1 (Vol.1 Table 8-1,
  // "Undefined if C2 = 1").  An infinity is not out of range but invalid,
  // with "clear condition code flag C2 to 0" (Vol.1 Table 8-10; APM Vol.1
  // Table 6-21).  For a NaN or an unsupported format, which is #IA or
  // propagated, the manuals give no C2.
  {
    const std::string cat = "x87 trig range";
    struct Op { const char *name; u8 modrm; bool pushes; };
    const Op ops[] = {{"fsin", 0xFE, false}, {"fcos", 0xFF, false},
                      {"fsincos", 0xFB, true}, {"fptan", 0xF2, true}};
    struct Src { const char *name; F80 v; };
    const Src srcs[] = {
      {"+0", {0, 0x0000}},
      {"-0", {0, 0x8000}},
      {"2^63 - ulp", {~0ull, 0x403D}},
      {"-(2^63 - ulp)", {~0ull, 0xC03D}},
      {"2^63", {INT_BIT, 0x403E}},
      {"-2^63", {INT_BIT, 0xC03E}},
      {"2^63 + ulp", {INT_BIT | 1, 0x403E}},
      {"2^64", {INT_BIT, 0x403F}},
      {"-2^64", {INT_BIT, 0xC03F}},
      {"1e300", {0xBE2DE0F1B0B0E5EAull, 0x43E3}},
      {"largest finite", {~0ull, 0x7FFE}},
      {"-largest finite", {~0ull, 0xFFFE}},
      {"+inf", {INT_BIT, 0x7FFF}},
      {"-inf", {INT_BIT, 0xFFFF}},
      {"QNaN", {0xC000000000000001ull, 0x7FFF}},
      {"-SNaN", {0x8000000000000003ull, 0xFFFF}},
      {"unnormal, exponent 403EH", {1, 0x403E}},
    };
    for (const Op &op : ops) {
      for (const Src &src : srcs) {
        for (u16 cc : {0x0000, 0x4700}) {
          tests.push_back(x87_case(cat, std::format("{} {} (SW={:04x})", op.name, src.name, cc),
                                   x87_image(0x037F, cc, {src.v, five}), {0xD9, op.modrm}));
        }
      }
    }
    // FSINCOS and FPTAN need a free register even if the source is
    // out of range. Check stack overflow before and after the 2^63
    // boundary, and stack underflow for an empty ST(0) on all four
    // instructions. Masked faults supply the indefinite to both results.
    // Unmasked faults leave the registers and TOP intact.
    const F80 big = {INT_BIT, 0x403E}, zero = {0, 0x0000};
    for (const Op &op : ops) {
      for (u16 cw : {0x037F, 0x037E}) {
        bool masked = cw == 0x037F;
        const char *how = masked ? "masked" : "unmasked";
        if (op.pushes) {
          tests.push_back(x87_case(cat, std::format("{} 2^63, ST(7) full (out of range, {})", op.name, how),
                                   x87_image(cw, 0x4700, {big, five, {}, {}, {}, {}, {}, seven}),
                                   {0xD9, op.modrm}));
          tests.push_back(x87_case(cat, std::format("{} +0, ST(7) full ({} overflow)", op.name, how),
                                   x87_image(cw, 0x4700, {zero, five, {}, {}, {}, {}, {}, seven}),
                                   {0xD9, op.modrm}));
        }
        tests.push_back(x87_case(cat, std::format("{} ST(0) empty ({} underflow)", op.name, how),
                                 x87_image(cw, 0x4700, {std::nullopt, five}), {0xD9, op.modrm}));
      }
    }
  }

  // FPREM and FPREM1: C2 = 0 and C0, C3, C1 = Q2, Q1, Q0 of the quotient
  // for a complete reduction (exponents less than 64 apart), C2 = 1 for a
  // partial remainder, which the instruction reduces by 32 to 63 in the
  // exponent and which software reduces further by executing it again
  // (SDM Vol.2A FPREM and FPREM1, Description and Operation).  The results
  // are exact for complete reductions. ST(1) = b.
  //
  // The manuals differ on two cases. Compare the host's actual results.
  // - A partial step (D >= 64).  The APM defines it: "N = 32 + (ExpDiff
  //   mod 32)", "SW.C2 = 1", "{SW.C0, SW.C3, SW.C1} = 0" (Vol.5 FPREM
  //   and FPREM1, Action, p.282 and p.284), which the externs compute.
  //   The SDM leaves it open: "N := An implementation-dependent number
  //   between 32 and 63", and its ELSE branch sets only "C2 := 1" (Vol.2A
  //   FPREM and FPREM1, Operation, p.3-367 and p.3-369).  The partial
  //   remainder, C0, C3 and C1 are open in the SDM.
  // - FPREM1 with D = -1.  The SDM defines it: for "IF D < 64" its
  //   Operation computes the complete remainder, as the externs do.  The
  //   APM leaves it open, since its Action leaves ST(0) for "IF (ExpDiff <
  //   0)" while its Description says "The remainder returned is a complete
  //   remainder and is less than or equal to one half of the magnitude of
  //   the divisor".  So where |ST(0)| is above half of |ST(1)| there (the
  //   quotient rounds to 1), ST(0) and C1 are open.
  {
    const std::string cat = "x87 fprem";
    struct Op { const char *name; u8 modrm; };
    const Op ops[] = {{"fprem", 0xF8}, {"fprem1", 0xF5}};
    auto add = [&](const Op &op, const std::string &what, F80 a, F80 b, u16 cc) {
      tests.push_back(x87_case(cat, std::format("{} {} (SW={:04x})", op.name, what, cc),
                               x87_image(0x037F, cc, {a, b}), {0xD9, op.modrm}));
    };
    for (const Op &op : ops) {
      // An exact nonzero remainder below the normal range signals
      // underflow when UM is clear. Test normal and denormal inputs,
      // including a rounded-up quotient and a denormal-operand trap.
      for (u16 cw : {0x037F, 0x036F, 0x036D}) {
        const F80 small = {INT_BIT, 1};
        const F80 inputs[] = {small, {INT_BIT + 1, 1}, {~0ull, 1}, {1, 0x8000}};
        for (F80 a : inputs) {
          auto name = std::format("{} tiny remainder CW={:#x} ST0={:04x}{:016x}",
                                  op.name, cw, a.se, a.m);
          tests.push_back(x87_case(cat, name, x87_image(cw, 0, {a, small}), {0xD9, op.modrm}));
        }
      }

      for (u16 cc : {0x0000, 0x4700}) {
        // Every value of the quotient's low three bits, from a truncated
        // (FPREM) and a rounded (FPREM1) quotient: q + 1/4 rounds down,
        // q + 3/4 up (a negative remainder), q + 1/2 to even.
        for (int q = 0; q <= 8; q++)
          for (double f : {0.25, 0.5, 0.75})
            add(op, std::format("{} / 1", q + f), f80(q + f), f80(1.0), cc);
        // Signs: the quotient bits are those of |Q|; the remainder has the
        // dividend's sign, less a rounded-up quotient's.
        for (double a : {7.25, -7.25})
          for (double b : {2.0, -2.0})
            add(op, std::format("{} / {}", a, b), f80(a), f80(b), cc);
        add(op, "-6 / 3 (zero remainder)", f80(-6.0), f80(3.0), cc);
        add(op, "10 / 3", f80(10.0), f80(3.0), cc);
        add(op, "-11 / 3", f80(-11.0), f80(3.0), cc);
        add(op, "-0 / 3", f80(-0.0), f80(3.0), cc);
        add(op, "5 / +inf", f80(5.0), {INT_BIT, 0x7FFF}, cc);
        add(op, "1e18 / 3", f80(1e18), f80(3.0), cc);
        // Exponents 62 to 127 apart: complete below 64, partial from 64
        const F80 b = {0xADF85458A2B5A3EBull, 0x3FFF};
        for (int d : {62, 63, 64, 65, 95, 96, 100, 127})
          add(op, std::format("exponents {} apart", d),
              {0xC90FDAA22168C234ull, u16(0x3FFF + d)}, b, cc);
        // Denormal operands, and a pseudo-denormal dividend, which the
        // result normalizes (exponent 1). All three set DE.
        const F80 tiny3 = {3, 0}, tiny2 = {2, 0}, pseudo = {INT_BIT | 1, 0};
        add(op, "denormal 3 / denormal 2", tiny3, tiny2, cc);
        add(op, "1 / denormal (partial)", f80(1.0), tiny2, cc);
        add(op, "pseudo-denormal / 1", pseudo, f80(1.0), cc);
        add(op, "denormal / 3", tiny3, f80(3.0), cc);
        // No quotient, and no condition codes in the manuals but "clear
        // condition code flag C2 to 0" for a zero divisor or an infinite
        // dividend (SDM Vol.1 Table 8-10, APM Vol.1 Table 6-21); the model
        // clears C2 and C1 and leaves C0 and C3.
        add(op, "1 / 0", f80(1.0), f80(0.0), cc);
        add(op, "+inf / 1", {INT_BIT, 0x7FFF}, f80(1.0), cc);
        add(op, "QNaN / 1", {0xC000000000000005ull, 0x7FFF}, f80(1.0), cc);
        add(op, "1 / -SNaN", f80(1.0), {0x8000000000000003ull, 0xFFFF}, cc);
        add(op, "QNaN / QNaN (larger significand)", {0xC000000000000005ull, 0x7FFF},
            {0xC000000000000009ull, 0xFFFF}, cc);
        // An unmasked operand exception leaves the destination intact.
        tests.push_back(x87_case(cat, std::format("{} 1 / 0 (unmasked, SW={:04x})", op.name, cc),
                                 x87_image(0x037E, cc, {f80(1.0), f80(0.0)}), {0xD9, op.modrm}));
        tests.push_back(x87_case(cat, std::format("{} denormal (unmasked, SW={:04x})", op.name, cc),
                                 x87_image(0x037D, cc, {tiny3, tiny2}), {0xD9, op.modrm}));
        // Stack underflow: the indefinite (masked); nothing but the status
        // word (unmasked); C1 = 0 either way ("Set to 0 if stack underflow
        // occurred", SDM FPREM, FPU Flags Affected).  The manuals give no
        // C0, C2 and C3 for it.
        for (u16 cw : {0x037F, 0x037E})
          tests.push_back(x87_case(cat, std::format("{} ST(1) empty ({}, SW={:04x})", op.name,
                                                    cw == 0x037F ? "masked" : "unmasked", cc),
                                   x87_image(cw, cc, {f80(7.0)}), {0xD9, op.modrm}));
      }
      // Repeated until the reduction is complete, counting the executions
      // in ECX: xor ecx, ecx; 1: fprem; inc ecx; fnstsw ax; test ah, 4;
      // jnz 1b.  The last FNSTSW gives the status word.  (The harness runs
      // the model for at most 1000 instructions.)  The final remainder does
      // not depend on N, and the final quotient bits locate "the original
      // angle in the correct one of eight sectors" (SDM FPREM and FPREM1,
      // Description), so they are compared.  The count depends on N, which
      // the APM defines and the SDM leaves open (above).
      for (int d : {64, 100, 1000, 5000}) {
        std::vector<u8> loop = {0x31, 0xC9, 0xD9, op.modrm, 0xFF, 0xC1,
                                0xDF, 0xE0, 0xF6, 0xC4, 0x04, 0x75, 0xF5};
        TestCase tc = x87_case(cat, std::format("{} loop, exponents {} apart", op.name, d),
                               x87_image(0x037F, 0x4700,
                                         {F80{0xC90FDAA22168C234ull, u16(0x3FFF + d)},
                                          F80{0xADF85458A2B5A3EBull, 0x3FFF}}),
                               loop, false);
        tc.flags_mask = FL_NO_AF;  // TEST AH, 4 leaves AF undefined.
        tests.push_back(std::move(tc));
      }
    }
  }

  // The stack faults of FCOMI, FCMOVcc, FXCH and FXTRACT.  A stack fault
  // is an invalid-operation exception detected before the operation;
  // unmasked, the destination "appears as if the offending instruction has
  // not been executed" (SDM Vol.1 §4.9.2, p.4-25), "The destination and
  // the TOP are not changed." (APM Vol.1 Table 6-22, p.337).
  {
    const std::string cat = "x87 stack fault";

    // FCOMI, FCOMIP, FUCOMI and FUCOMIP write ZF, PF and CF, and "set the
    // OF, SF, and AF flags to zero ... (regardless of whether an
    // invalid-operation exception is detected)" (SDM Vol.2A FCOMI,
    // p.3-327). An empty register compares unordered (111) on both
    // hosts even with IE unmasked. Start with all flags clear or all set.
    // C1 is 0, C0, C2 and C3 are not affected, and
    // FCOMIP and FUCOMIP pop only when masked. LAHF, MOV BL, AH and
    // SETO BH also capture the flags in BX.
    struct Cmp { const char *name; u8 op, modrm; };
    const Cmp cmps[] = {{"fcomi", 0xDB, 0xF1}, {"fcomip", 0xDF, 0xF1},
                        {"fucomi", 0xDB, 0xE9}, {"fucomip", 0xDF, 0xE9}};
    for (const Cmp &c : cmps) {
      for (u16 cw : {0x037F, 0x037E}) {
        for (bool flags_set : {false, true}) {
          for (int empty : {0, 1}) {
            std::vector<std::optional<F80>> st = {five, seven};
            st[empty] = std::nullopt;
            TestCase tc = x87_case(
                cat,
                std::format("{} st(0),st(1) ({} underflow, flags {}), ST({}) empty", c.name,
                            cw == 0x037F ? "masked" : "unmasked", flags_set ? "set" : "clear",
                            empty),
                x87_image(cw, 0x4700, st), {c.op, c.modrm, 0x9F, 0x88, 0xE3, 0x0F, 0x90, 0xC7});
            tc.initial.rflags = initial_flags(FL_ARITH, flags_set ? FL_ARITH : 0);
            tests.push_back(std::move(tc));
          }
        }
      }
    }

    // FCMOVcc checks both operand tags even if the condition is false.
    // Check the selected result with valid inputs, then empty each input
    // in turn. A masked stack fault writes the indefinite to ST(0).
    for (u16 cw : {0x037F, 0x037E}) {
      const char *how = cw == 0x037F ? "masked" : "unmasked";
      for (bool taken : {false, true}) {
        if (cw == 0x037F) {
          TestCase tc = x87_case(
              cat, std::format("fcmovb st(0),st(1), both valid, CF = {}", int(taken)),
              x87_image(cw, 0x4700, {seven, five}), {0xDA, 0xC1});
          tc.initial.rflags = initial_flags(FL_CF, taken ? FL_CF : 0);
          tests.push_back(std::move(tc));
        }
        for (int empty : {0, 1}) {
          std::vector<std::optional<F80>> st = {seven, five};
          st[empty] = std::nullopt;
          TestCase tc = x87_case(
              cat,
              std::format("fcmovb st(0),st(1), ST({}) empty, CF = {} ({})", empty, int(taken), how),
              x87_image(cw, 0x4700, st), {0xDA, 0xC1});
          tc.initial.rflags = initial_flags(FL_CF, taken ? FL_CF : 0);
          tests.push_back(std::move(tc));
        }
      }
    }

    // FXCH: "Load empty registers with the QNaN floating-point indefinite
    // value, then perform the exchange" (SDM Vol.1 Table 8-10, p.8-27;
    // APM Vol.1 Table 6-21, p.335) when masked.  FXTRACT, like FSINCOS and
    // FPTAN above, has two results. Check both on a masked stack fault.
    // Unmasked, neither changes a register or TOP. C0, C2 and C3 are undefined.
    for (u16 cw : {0x037F, 0x037E}) {
      bool masked = cw == 0x037F;
      const char *how = masked ? "masked" : "unmasked";
      for (int empty : {0, 1}) {
        std::vector<std::optional<F80>> st = {five, seven};
        st[empty] = std::nullopt;
        tests.push_back(x87_case(cat, std::format("fxch st(1), ST({}) empty ({} underflow)", empty, how),
                                 x87_image(cw, 0x4700, st), {0xD9, 0xC9}));
      }
      tests.push_back(x87_case(cat, std::format("fxtract ST(0) empty ({} underflow)", how),
                               x87_image(cw, 0x4700, {std::nullopt, five}), {0xD9, 0xF4}));
      tests.push_back(x87_case(cat, std::format("fxtract 5, ST(7) full ({} overflow)", how),
                               x87_image(cw, 0x4700, {five, seven, {}, {}, {}, {}, {}, seven}),
                               {0xD9, 0xF4}));
    }
  }
}
