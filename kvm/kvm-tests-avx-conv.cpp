#include "kvm-avx-encoder.h"
#include "packed-conversions.h"
#include "scalar-conversions.h"

// SDM Vol. 2A pp. 3-208 to 3-256, excluding the MMX conversions.
// VL describes the wider operand. A conversion can read half as many
// bytes as it writes, and a scalar integer's width depends on the mode.
static void add_conversion_forms(std::vector<TestCase> &tests) {
  enum Type { DQ, PS, PD, SI, SS, SD };
  struct Op { const char *name; u8 opcode, pp; Type from, to; };
  constexpr Op ops[] = {
    {"CVTDQ2PD",  0xE6, 2, DQ, PD}, {"CVTDQ2PS",  0x5B, 0, DQ, PS},
    {"CVTPD2DQ",  0xE6, 3, PD, DQ}, {"CVTPD2PS",  0x5A, 1, PD, PS},
    {"CVTPS2DQ",  0x5B, 1, PS, DQ}, {"CVTPS2PD",  0x5A, 0, PS, PD},
    {"CVTSD2SI",  0x2D, 3, SD, SI}, {"CVTSD2SS",  0x5A, 3, SD, SS},
    {"CVTSI2SD",  0x2A, 3, SI, SD}, {"CVTSI2SS",  0x2A, 2, SI, SS},
    {"CVTSS2SD",  0x5A, 2, SS, SD}, {"CVTSS2SI",  0x2D, 2, SS, SI},
    {"CVTTPD2DQ", 0xE6, 1, PD, DQ}, {"CVTTPS2DQ", 0x5B, 2, PS, DQ},
    {"CVTTSD2SI", 0x2C, 3, SD, SI}, {"CVTTSS2SI", 0x2C, 2, SS, SI},
  };
  for (Op op : ops) {
    bool scalar = op.from == SI || op.from == SS || op.from == SD;
    bool gpr = op.from == SI || op.to == SI;
    int vvvv = scalar && op.to != SI ? 1 : 0;
    for (bool compat : {false, true}) {
      for (int ll = 0; ll <= (scalar ? 0 : 2); ll++) {
        for (int w = 0; w <= int(gpr); w++) {
          // Outside 64-bit mode VEX.W1 and EVEX.W1 on a GPR form act as W0.
          bool wide = w && !compat;
          int elem = op.from == SI ? (wide ? 8 : 4) : (op.from == PD || op.from == SD ? 8 : 4);
          int lanes = scalar ? 1 : (16 << ll) / (op.to == PD ? 8 : elem);
          int bytes = elem * lanes;
          // Signed values distinguish rounded from truncated results
          // and require rounding in integer-to-float conversions.
          ZmmVal src{};
          for (int i = 0; i < lanes; ++i) {
            if (op.from == SI || op.from == DQ) {
              if (wide) src.q[i] = 0xC000000080000181;
              else src.set<u32>(i, 0x80000181 + 0x01010101 * i);
            } else if (elem == 8) {
              src.set<double>(i, -2.750000111 + 7.5 * i);
            } else {
              src.set<float>(i, -2.75f + 7.5f * i);
            }
          }

          auto form = [&](const char *kind, std::vector<u8> code, bool legacy = false) {
            auto name = std::format("{} {} {} VL={}", compat ? 32 : 64, kind, op.name, 128 << ll);
            if (gpr) name += std::format(" W={}", w);
            TestCase tc{name + " register", "Conversion forms", code};
            tc.compat_mode = compat;
            if (!legacy && vvvv)
              tc.initial.xmm[1] = xmm_from_u64(0x123456789ABCDEF0, 0xFEDCBA9876543210);

            TestCase reg = tc;
            if (op.from == SI) reg.initial.rdx = src.q[0];
            else memcpy(reg.initial.xmm[2].q, src.q, bytes);
            tests.push_back(reg);

            // Register operands use /r with r/m=2. Change to [rdi]
            // or [edi] and test the last possible mapped source.
            tc.code.back() = 0x07;
            tc.enable_paging = true;
            auto mem = [&](const char *label, u64 addr, int fault = -1) {
              TestCase m = tc;
              m.name = name + " " + label;
              m.initial.rdi = addr;
              if (addr == DATA_ADDR) {
                m.init_data.resize(bytes);
                memcpy(m.init_data.data(), src.q, bytes);
              }
              m.expect_fault = fault >= 0;
              m.expected_vector = fault;
              tests.push_back(std::move(m));
            };
            mem("memory", DATA_ADDR);
            mem("page end", GUEST_MEM_SIZE - bytes);
            if (legacy && bytes == 16)
              mem("misaligned", DATA_ADDR + 1, 13);
            else
              mem("crosses page", GUEST_MEM_SIZE - bytes + 1, 14);
            return reg;
          };

          if (!ll && !(w && compat)) {
            static constexpr u8 prefix[] = {0, 0x66, 0xF3, 0xF2};
            std::vector<u8> code;
            if (op.pp) code.push_back(prefix[op.pp]);
            if (wide) code.push_back(0x48);
            code.insert(code.end(), {0x0F, op.opcode, 0xC2});
            form("legacy", code, true);
          }
          if (ll < 2 && host_has(feature::AVX)) {
            Vex v{.pp = op.pp, .W = bool(w), .L = bool(ll), .vvvv = vvvv, .rm = 2, .opcode = op.opcode};
            form("VEX", v.encode_rr());
          }
          Evex e{.pp = op.pp, .W = gpr ? bool(w) : elem == 8, .LL = ll,
                 .vvvv = vvvv, .rm = 2, .opcode = op.opcode};
          TestCase reg = form("EVEX", e.encode_rr());
          // A register with EVEX.b=1 selects SAE or embedded rounding.
          // Even the exact DQ/SI to double conversions accept it. In
          // packed forms it implies a 512-bit VL for all four L'L values.
          if (scalar || ll == 2) {
            Evex sae = e;
            sae.b = true;
            for (int rc = 0; rc < 4; ++rc) {
              sae.LL = rc;
              TestCase tc = reg;
              tc.name += std::format(" SAE LL={}", rc);
              tc.category = "Conversion rounding";
              tc.code = sae.encode_rr();
              // Opposite MXCSR.RC, unmasked precision and sticky ZE.
              tc.initial.mxcsr = 0x0F84 | ((rc ^ 3) << 13);
              tests.push_back(std::move(tc));
            }
          }
          if (gpr) {
            // Scalar GPR conversions have no writemask, including
            // VCVTSI2SS (despite the prose on SDM p. 3-238). #UD
            // precedes a page fault for the unmapped source.
            e.aaa = 1;
            TestCase bad{std::format("{} {} W={} reserved aaa [mem]",
                                     compat ? 32 : 64, op.name, w),
                         "Conversion encodings", e.encode_rm_mem()};
            bad.compat_mode = compat;
            bad.initial.rdi = GUEST_MEM_SIZE;
            bad.enable_paging = true;
            bad.expect_fault = true;
            bad.expected_vector = 6;
            tests.push_back(std::move(bad));
          }
          if (!scalar) {
            // A broadcast converts a single source element, even for
            // the last result lane. A bit past that lane has no effect.
            e.aaa = 1;
            e.z = true;
            TestCase tc{std::format("{} {} VL={} broadcast", compat ? 32 : 64, op.name, 128 << ll),
                        "Conversion broadcasts", e.encode_rm_bcast()};
            tc.compat_mode = compat;
            tc.enable_paging = true;
            tc.initial.kregs[1] = 1ULL << (lanes - 1);
            tc.initial.rdi = DATA_ADDR;
            tc.init_data.resize(elem);
            memcpy(tc.init_data.data(), src.q, elem);
            tests.push_back(tc);
            tc.init_data.clear();
            tc.initial.rdi = GUEST_MEM_SIZE - elem;
            auto name = tc.name;
            tc.name = name + " page end";
            tests.push_back(tc);
            tc.initial.rdi++;
            tc.initial.kregs[1] <<= 1;
            tc.name = name + " crosses page masked off";
            tests.push_back(tc);
            tc.initial.kregs[1] >>= 1;
            tc.name = name + " crosses page last lane enabled";
            tc.expect_fault = true;
            tc.expected_vector = 14;
            tests.push_back(tc);
          }
        }
      }
    }
  }
}

// Test each width with its own register, tuple and broadcast encodings.
// The first lane is inexact (except for exact UDQ->PD), the second exact.
static ZmmVal packed_conversion_input(PackedConversion op, int n) {
  ZmmVal v{};
  if (op.from_half()) {
    // Fractions of either sign, SNaN, signed word limits, subnormals,
    // infinities, QNaN and the largest finite magnitudes.
    constexpr u16 a[] = {0x3e00, 0x4000, 0x7c01, 0xb800, 0x7800, 0xf800, 0xbc00, 1,
                         0xfe01, 0x8000, 0x7c00, 0xfc00, 0x7bff, 0xfbff, 0x8001, 0xbe00};
    for (int i = 0; i < n; ++i) v.set<u16>(i, a[i % 16]);
  } else if (op.dst == 2) {
    constexpr u64 a[] = {2049, 2048, 65520, 65519, 65504, 65536, 32768, ~0ULL,
                         2051, 0, 65505, 65535, 32767, 32769, 63487, 63485};
    for (int i = 0; i < n; ++i)
      memcpy(reinterpret_cast<u8 *>(v.q) + i * op.src, &a[i % 16], op.src);
  } else if (op.source != PackedSource::Unsigned) {
    u64 tie = (1ULL << (op.dst == 8 ? 53 : 24)) + 1;
    for (int i = 0; i < n; ++i) {
      if (op.from_integer())
        v.q[i] = i == 0 ? tie : i == 1 ? -2ULL : -tie - 2 * i;
      else if (op.src == 8)
        v.set<double>(i, i == 1 ? 2.0 : 1.5 + i);
      else
        v.set<float>(i, i == 1 ? 2.0f : 1.5f + i);
    }
  } else if (op.src == 4) {
    constexpr u32 a[] = {0x80000081, 0x80000000, ~0u, 0x80000080, 0, 1, 16777217, 16777219};
    for (int i = 0; i < n; ++i) v.set<u32>(i, a[i % 8]);
  } else {
    // One above the halfway point for a single. Rounding via double
    // would lose that low bit and give the wrong nearest-even result.
    u64 half = (1ULL << 63) + (1ULL << (op.dst == 4 ? 39 : 10));
    v = {{half + 1, 1ULL << 63, ~0ULL, half, half - 1, 0, 1, (1ULL << 53) + 3}};
  }
  return v;
}

// VL names the wider operand. Check the effective source width and
// the inactive high destination bits independently at every length.
static void add_packed_conversions(std::vector<TestCase> &tests) {
  if (!host_has_avx512()) return;
  for (auto op : packed_conversions) {
    if (op.needs_dq() && !host_has(feature::AVX512DQ)) continue;
    for (int ll = host_has(feature::AVX512VL) ? 0 : 2; ll <= 2; ll++) {
      Evex e{.mm = op.map(), .pp = op.pp, .W = op.src == 8, .LL = ll, .rm = 2, .opcode = op.opcode};
      int n = op.lanes(ll);
      u64 last = 1ULL << (n - 1);
      int bytes = n * op.src;
      ZmmVal input = packed_conversion_input(op, n);
      bool exact = op.src == 4 && op.dst == 8 && op.from_integer(); // UDQ -> PD
      for (bool compat : {false, true}) {
        auto add = [&](std::string label, std::vector<u8> code, int vector = -1) -> TestCase & {
          TestCase t{std::format("{} {}.{} {}", compat ? 32 : 64, op.name, 128 << ll, label),
                     "Packed conversions", std::move(code)};
          t.compat_mode = compat;
          t.enable_paging = true;
          t.expect_fault = vector >= 0;
          t.expected_vector = vector;
          t.initial.xmm[2] = input;
          return tests.emplace_back(std::move(t));
        };
        add("reg", e.encode_rr());
        auto alias = e;
        alias.reg = 2;
        alias.aaa = 1;
        add("alias merge", alias.encode_rr()).initial.kregs[1] = 0x55555555;
        alias.z = true;
        add("alias zero", alias.encode_rr()).initial.kregs[1] = 0xaaaaaaaa;
        auto bad = e;
        bad.vvvv = 1;
        add("reserved vvvv", bad.encode_rm_mem(), 6).initial.rdi = GUEST_MEM_SIZE;

        for (bool broadcast : {false, true}) {
          auto m = e;
          m.b = broadcast;
          int size = broadcast ? op.src : bytes;
          std::string tag = broadcast ? "broadcast " : "memory ";
          auto mem = [&](std::string label, u64 addr, int vector = -1) -> TestCase & {
            auto &t = add(tag + label, m.encode_rm_mem(), vector);
            t.initial.rdi = addr;
            return t;
          };
          // disp8 scales by tuple size. The data are unaligned, and
          // all but the first source element differ from lane zero.
          auto &disp = mem("disp8", DATA_ADDR + 1 - size);
          disp.code.back() |= 0x40;
          disp.code.push_back(1);
          disp.init_data.resize(size + 1);
          memcpy(disp.init_data.data() + 1, input.q, size);
          mem("at page end", GUEST_MEM_SIZE - size);
          u64 cross = GUEST_MEM_SIZE - size + 1;
          m.aaa = 1;
          mem("last active", cross, 14).initial.kregs[1] = last;
          mem("last inactive", cross).initial.kregs[1] = broadcast ? last << 1 : last - 1;
          m.z = true;
          mem("empty", GUEST_MEM_SIZE).initial.kregs[1] = 0;
          auto &ex = mem("precision", DATA_ADDR, exact ? -1 : 19);
          ex.initial.mxcsr = 0x0f84;
          ex.initial.kregs[1] = broadcast ? last : 1;
          ex.init_data.resize(size);
          memcpy(ex.init_data.data(), input.q, size);
        }
        auto masked = e;
        masked.aaa = 1;
        for (bool active : {false, true}) {
          auto &t = add(active ? "precision" : "masked precision",
                        masked.encode_rr(), active && !exact ? 19 : -1);
          t.initial.mxcsr = 0x0fa4; // PE and ZE already set
          t.initial.kregs[1] = active ? 1 : 2;
        }
        if (ll != 2) continue;
        auto &ud = add("OSXMMEXCPT clear", e.encode_rr(), exact ? -1 : 6);
        ud.initial.mxcsr = 0x0f84;
        ud.cr4_override = guest_cr4() & ~(1ULL << 10);
        // All four L'L values with register b select 512 bits. CVTT
        // suppresses exceptions but still truncates toward zero.
        for (int rc = 0; rc < 4; ++rc) {
          auto er = e;
          er.b = true;
          er.LL = rc;
          add(std::format("SAE {}", rc), er.encode_rr()).initial.mxcsr = 4 | ((rc ^ 3) << 13);
          auto &t = add(std::format("RC {}", rc), e.encode_rr());
          t.initial.mxcsr = 0x1f84 | (rc << 13);
          if (op.map() == 5 || op.source == PackedSource::Unsigned) continue;
          if (op.from_integer()) {
            t.initial.xmm[2].q[2] = 0x7fffffffffffffffULL;
            t.initial.xmm[2].q[3] = 0x8000000000000000ULL;
            t.initial.xmm[2].q[4] = 0x8000000000000001ULL;
          } else {
            // -0.5 fits an unsigned result only when rounded to zero.
            // 2^32 - 0.5 can round either side of the dword boundary.
            if (op.src == 8) {
              t.initial.xmm[2].set<double>(0, -0.5);
              t.initial.xmm[2].set<double>(1, 4294967295.5);
            } else {
              t.initial.xmm[2].set<float>(0, -0.5f);
              t.initial.xmm[2].set<float>(1, -1.5f);
            }
          }
        }
        if (op.map() == 5) {
          auto check = [&](const char *label, u32 unmask, u64 mask, bool fault = true) {
            auto &t = add(label, masked.encode_rr(), fault ? 19 : -1);
            t.initial.mxcsr = 0x1f84 & ~(unmask << 7);
            t.initial.kregs[1] = mask;
          };
          check("inactive exceptions", 0x29, 2, false);
          if (op.from_half()) {
            check("invalid", 1, 4);
            check("invalid and inexact", 0x21, 5);
            check("subnormal with DAZ FTZ", 0x20, 0x80);
            tests.back().initial.mxcsr |= 0x8040;
          } else if (op.source == PackedSource::Unsigned) {
            check("overflow", 8, 4);
            check("overflow with unmasked precision", 0x20, 4);
          }
          continue;
        }
        if (op.from_integer()) continue;
        // Adjacent FP values around each positive limit, the negative
        // endpoint, both NaN kinds, infinity, and 2^32 for UQQ.
        u64 top = op.dst == 4 ? 32 : op.signed_result() ? 63 : 64;
        int fraction = op.src == 8 ? 52 : 23;
        u64 sign = 1ULL << (op.src * 8 - 1);
        u64 limit = (top + (op.src == 8 ? 1023 : 127)) << fraction;
        u64 inf = op.src == 8 ? 0x7ff0000000000000ULL : 0x7f800000;
        u64 values[] = {limit - 1, limit, limit | sign, (limit + 1) | sign,
                        inf, inf + 1, inf | (1ULL << (fraction - 1)),
                        op.src == 8 ? 0x41f0000000000000ULL : 0x4f800000};
        ZmmVal limits{};
        for (int i = 0; i < 8; i++) {
          if (op.src == 4) limits.set<u32>(i, values[i]);
          else limits.q[i] = values[i];
        }
        add("limits", e.encode_rr()).initial.xmm[2] = limits;
        auto &invalid = add("invalid", masked.encode_rr(), 19);
        invalid.initial.xmm[2] = limits;
        invalid.initial.mxcsr = 0x1f04;
        invalid.initial.kregs[1] = 2;
        // The double just below 2^32 still rounds to 2^32 under
        // nearest-even and round-up. Select it alone, then check
        // -0.5 against the lower bound with the same RC.
        for (int rc = 0; rc < 4; ++rc) {
          bool high = op.src == 8 && op.dst == 4 && !op.truncate() && (rc == 0 || rc == 2);
          auto &t = add(std::format("below limit RC={}", rc), masked.encode_rr(), high ? 19 : -1);
          t.initial.xmm[2] = limits;
          t.initial.mxcsr = 0x1f04 | (rc << 13);
          t.initial.kregs[1] = 1;
          bool low = !op.signed_result() && !op.truncate() && rc == 1;
          auto &neg = add(std::format("negative half RC={}", rc), masked.encode_rr(), low ? 19 : -1);
          if (op.src == 8) neg.initial.xmm[2].set<double>(0, -0.5);
          else neg.initial.xmm[2].set<float>(0, -0.5f);
          neg.initial.mxcsr = 0x1f04 | (rc << 13);
          neg.initial.kregs[1] = 1;
        }
        for (bool daz : {true, false}) {
          auto &t = add(daz ? "DAZ" : "tiny", e.encode_rr());
          t.initial.xmm[2] = xmm_from_u64(1, 0);
          t.initial.mxcsr = 0x5e80 | (daz ? 0x40 : 0); // round up, DM clear
        }
      }
    }
  }
}

static void add_scalar_evex_conversions(std::vector<TestCase> &tests) {
  for (auto op : scalar_conversions) for (bool compat : {false, true}) {
    for (int w = 0; w <= int(op.gpr()); ++w) {
      bool wide = w && !compat;
      int bytes = op.src ? op.src : (wide ? 8 : 4);
      Evex e{.mm = op.map, .pp = op.pp, .W = op.w(w), .vvvv = op.dst ? 1 : 0,
             .rm = 2, .opcode = op.opcode};
      auto name = std::format("{} {} W={}", compat ? 32 : 64, op.name, int(e.W));
      auto run = [&](std::string label, Evex enc, u64 value, u32 mxcsr = 0x1f80,
                     int fault = -1, u64 addr = 0, u64 k1 = 1) {
        auto code = addr ? enc.encode_rm_mem() : enc.encode_rr();
        TestCase t{name + " " + label, "Scalar EVEX conversions", code};
        t.compat_mode = compat;
        t.initial.mxcsr = mxcsr;
        t.initial.kregs[1] = k1;
        t.initial.xmm[1] = xmm_from_u64(0x0123456789abcdef, 0xfedcba9876543210);
        if (addr) {
          t.enable_paging = true;
          t.initial.rdi = addr;
          if (addr == DATA_ADDR) {
            t.init_data.resize(bytes);
            memcpy(t.init_data.data(), &value, bytes);
          }
        } else if (op.src) {
          t.initial.xmm[2] = xmm_from_u64(value, ~value);
        } else {
          t.initial.rdx = value;
        }
        t.expect_fault = fault >= 0;
        t.expected_vector = fault;
        tests.push_back(std::move(t));
      };
      // Positive 2.75 or a value requiring a rounding choice in FP16.
      u64 x = op.src == 2 ? 0x4180 : op.src == 4 ? 0x40300001 :
              op.src == 8 ? 0x4006000000000001 : 0x8000000001000801;
      run("reg", e, x);
      // LLIG still reserves L'L=11 without embedded rounding or SAE
      // (APM Vol. 4 §3.2.4). Check both operands with that setting.
      for (int ll : {1, 2, 3}) {
        Evex lig = e;
        lig.LL = ll;
        run(std::format("LL={}", ll), lig, x, 0x1f80, ll == 3 ? 6 : -1);
        if (ll == 3) run("reserved LL memory", lig, x, 0x1f80, 6, GUEST_MEM_SIZE);
      }
      run("ZMM state disabled", e, x, 0x1f80, 6, GUEST_MEM_SIZE);
      tests.back().xcr0_override = 7;
      if (!compat) {
        run("TS before page fault", e, x, 0x1f80, 7, GUEST_MEM_SIZE);
        auto &t = tests.back();
        t.initial.r11 = 0x80000019;
        // MOV CR0,R11 then CMP ECX,ECX defines arithmetic flags.
        t.code.insert(t.code.begin(), {0x41,0x0f,0x22,0xc3, 0x39,0xc9});
      }
      if (op.map == 1 && op.pp == 2 && op.opcode == 0x79 && wide) {
        // SDM p. 5-99 also mentions VEX.W1. Only EVEX is assigned.
        run("VEX.W1", e, x, 0x1f80, 6);
        tests.back().code = Vex{.pp = 2, .W = true, .rm = 2, .opcode = 0x79}.encode_rr();
      }
      // An offset of one in compressed disp8 advances by just
      // the encoded scalar input width, even for widening ops.
      run("disp8", e, x, 0x1f80, -1, DATA_ADDR);
      tests.back().initial.rdi -= bytes;
      tests.back().code.back() = 0x47;
      tests.back().code.push_back(1);
      run("memory", e, x, 0x1f80, -1, DATA_ADDR);
      run("page end", e, x, 0x1f80, -1, GUEST_MEM_SIZE - bytes);
      run("split page", e, x, 0x1f80, 14, GUEST_MEM_SIZE - bytes + 1);
      Evex bad = e;
      bad.b = true;
      run("reserved b memory", bad, x, 0x1f80, 6, GUEST_MEM_SIZE);
      if (op.gpr()) {
        bad = e;
        bad.aaa = 1;
        run("reserved aaa", bad, x, 0x1f80, 6, GUEST_MEM_SIZE);
      }
      if (!op.dst) {
        bad = e;
        bad.vvvv = 1;
        run("reserved vvvv", bad, x, 0x1f80, 6, GUEST_MEM_SIZE);
      }
      // Use opposite MXCSR rounding, sticky ZE and all traps enabled.
      for (int rc = 0; rc < 4; ++rc) {
        Evex sae = e;
        sae.b = true;
        sae.LL = rc;
        run(std::format("embedded LL={}", rc), sae, x, 4 | ((rc ^ 3) << 13));
        run(std::format("mxcsr rc={}", rc), e, x, 0x1f80 | (rc << 13));
      }
      if (op.src) {
        u64 snan = bytes == 2 ? 0x7c01 : bytes == 4 ? 0x7f800001 : 0x7ff0000000000001;
        run("sNaN", e, snan);
        run("unmasked invalid", e, snan, 0x1f00, 19);
        run("OSXMMEXCPT clear", e, snan, 0x1f00, 6);
        tests.back().cr4_override = guest_cr4() & ~(1ULL << 10);
        run("denormal", e, 1);
        run("denormal DAZ FTZ", e, 1, 0x9fc0);
        Evex sae = e;
        sae.b = true;
        run("SAE sNaN", sae, snan, 4);
        if (op.dst == 2) {
          // 2^-24 is the least positive subnormal FP16 and 2^-25
          // is exactly halfway from zero. FP16 output ignores FTZ.
          u64 tiny = bytes == 4 ? 0x33800000 : 0x3e70000000000000;
          u64 half = bytes == 4 ? 0x33000000 : 0x3e60000000000000;
          u64 large = bytes == 4 ? 0x47800000 : 0x40f0000000000000;
          run("exact FTZ", e, tiny, 0x9f80);
          run("underflow tie", e, half);
          run("unmasked underflow", e, half, 0x1780, 19);
          run("unmasked overflow", e, large, 0x1b80, 19);
        }
        if (!op.gpr()) run("unmasked denormal", e, 1, 0x1e80, 19);
        if (!op.gpr()) {
          // Only k1[0] predicates the low result and its exceptions.
          for (bool z : {false, true}) {
            Evex m = e;
            m.aaa = 1;
            m.z = z;
            auto label = std::string(z ? "zero " : "merge ");
            run(label + "inactive sNaN", m, snan, 0x1f00, -1, 0, 2);
            run(label + "inactive page", m, x, 0x1f80, -1, GUEST_MEM_SIZE, 2);
            run(label + "active split", m, x, 0x1f80, 14, GUEST_MEM_SIZE - bytes + 1);
          }
        }
        if (!op.dst) {
          u64 negative = bytes == 2 ? 0xba00 : bytes == 4 ? 0xbf400000 : 0xbfe8000000000000;
          run("negative fraction", e, negative);
          run("negative fraction toward zero", e, negative, 0x7f80);
          run("unmasked precision", e, x, 0x0f80, 19);
          if (bytes != 2) {
            u64 sign = bytes == 4 ? (wide ? 0x5f000000 : 0x4f000000)
                                  : (wide ? 0x43e0000000000000 : 0x41e0000000000000);
            u64 limit = sign + (1ULL << (bytes == 4 ? 23 : 52));
            run("unsigned sign bit", e, sign);
            run("last below limit", e, limit - 1);
            run("unsigned overflow", e, limit);
          }
        }
      } else if (op.dst == 2) {
        run("largest finite", e, 65504);
        run("overflow tie", e, 65520);
        run("unmasked overflow", e, 65536, 0x1b80, 19);
      } else if (wide || op.dst == 4) {
        run("unmasked precision", e, x, 0x0f80, 19);
      }
    }
  }
}

void add_avx_conv_tests(std::vector<TestCase> &tests) {
  add_scalar_evex_conversions(tests);
  std::string cat = "AVX conv";
  add_conversion_forms(tests);
  add_packed_conversions(tests);

  // 2^31 - 0.5 is an exact binary64 halfway case. The rounded result
  // can be outside the signed range even when truncation fits. A masked
  // lane must affect neither IE nor PE and a fault must preserve all
  // destination bits, even those zeroed on a successful conversion.
  for (bool truncate : {false, true}) {
    for (int rc = 0; rc < 4; ++rc) {
      bool invalid = !truncate && (rc == 0 || rc == 2);
      for (u32 unmask : {0, 1, 32}) {
        for (u64 mask : {1, 2}) {
          Evex e{.pp = truncate ? 1 : 3, .W = true, .aaa = 1, .rm = 1, .opcode = 0xE6};
          TestCase tc{std::format("vcvt{}pd2dq RC={} unmask={} k1={}",
                                  truncate ? "t" : "", rc, unmask, mask),
                      "Conversion rounding", e.encode_rr()};
          tc.initial.xmm[0] = xmm_from_u64(0x123456789ABCDEF0, 0x97531);
          tc.initial.xmm[1] = xmm_from_f64(2147483647.5, -2147483648.0);
          tc.initial.kregs[1] = mask;
          tc.initial.mxcsr = (0x1F84 | (rc << 13)) & ~(unmask << 7);
          if (mask == 1 && unmask == (invalid ? 1 : 32)) {
            tc.expect_fault = true;
            tc.expected_vector = 19;
          }
          tests.push_back(std::move(tc));
        }
      }
    }
  }

  // Leave one input element mapped even when the result changes width.
  {
    Evex e; e.LL = 2;
    auto check = [&](const char *name, u8 opcode, int pp, bool W) {
      e.opcode = opcode; e.pp = pp; e.W = W;
      add_evex_page_tests(tests, cat, name, e, GUEST_MEM_SIZE - (W ? 8 : 4), 1, 2);
    };
    check("VCVTPS2PD",   0x5A, 0, false);
    check("VCVTPD2PS",   0x5A, 1, true);
    check("VCVTDQ2PS",   0x5B, 0, false);
    check("VCVTQQ2PS",   0x5B, 0, true);
    check("VCVTPS2DQ",   0x5B, 1, false);
    check("VCVTTPS2DQ",  0x5B, 2, false);
    check("VCVTTPS2UDQ", 0x78, 0, false);
    check("VCVTTPD2UDQ", 0x78, 0, true);
    check("VCVTTPS2UQQ", 0x78, 1, false);
    check("VCVTTPD2UQQ", 0x78, 1, true);
    check("VCVTPS2UDQ",  0x79, 0, false);
    check("VCVTPD2UDQ",  0x79, 0, true);
    check("VCVTPS2UQQ",  0x79, 1, false);
    check("VCVTPD2UQQ",  0x79, 1, true);
    check("VCVTTPS2QQ",  0x7A, 1, false);
    check("VCVTTPD2QQ",  0x7A, 1, true);
    check("VCVTUDQ2PD",  0x7A, 2, false);
    check("VCVTUQQ2PD",  0x7A, 2, true);
    check("VCVTUDQ2PS",  0x7A, 3, false);
    check("VCVTUQQ2PS",  0x7A, 3, true);
    check("VCVTPS2QQ",   0x7B, 1, false);
    check("VCVTPD2QQ",   0x7B, 1, true);
    check("VCVTTPD2DQ",  0xE6, 1, true);
    check("VCVTDQ2PD",   0xE6, 2, false);
    check("VCVTQQ2PD",   0xE6, 2, true);
    check("VCVTPD2DQ",   0xE6, 3, true);
  }

  // Only bit zero can enable a scalar conversion.
  {
    Evex e; e.opcode = 0x5A; e.vvvv = 1; e.pp = 2;
    add_evex_page_tests(tests, cat, "VCVTSS2SD", e, GUEST_MEM_SIZE, 2, 1);
    e.pp = 3; e.W = true;
    add_evex_page_tests(tests, cat, "VCVTSD2SS", e, GUEST_MEM_SIZE, 2, 1);
  }

  // In the 128-bit form only bits 0 and 1 can request the broadcast.
  {
    Evex e; e.opcode = 0x5A; e.b = true;
    add_evex_page_tests(tests, cat, "VCVTPS2PD m32bcst", e, GUEST_MEM_SIZE, 4, 2);
    e.pp = 1; e.W = true;
    add_evex_page_tests(tests, cat, "VCVTPD2PS m64bcst", e, GUEST_MEM_SIZE, 4, 2);
  }

  // VCVTPH2PS reads one half per selected single.
  {
    Evex e; e.mm = 2; e.pp = 1; e.opcode = 0x13; e.LL = 2;
    add_evex_page_tests(tests, cat, "VCVTPH2PS", e, GUEST_MEM_SIZE - 2, 1, 2);
  }

  // =====================================================================
  // Same-width conversions (VL stays the same)
  // VCVTPS2DQ:  EVEX.66.0F.W0  5B /r  (f32→i32)
  // VCVTTPS2DQ: EVEX.F3.0F.W0  5B /r  (f32→i32 truncate)
  // VCVTDQ2PS:  EVEX.NP.0F.W0  5B /r  (i32→f32)
  // VCVTPS2UDQ: EVEX.NP.0F.W0  79 /r  (f32→u32)
  // VCVTTPS2UDQ:EVEX.NP.0F.W0  78 /r  (f32→u32 truncate)
  // VCVTUDQ2PS: EVEX.F2.0F.W0  7A /r  (u32→f32)
  // =====================================================================
  {
    ArchState s = {};
    float vals[] = {1.5f, -2.7f, 3.0f, 100.9f, -0.5f, 255.1f, 0.0f, -1.0f,
                    1000.5f, -999.9f, 42.42f, 0.001f, 65535.5f, -32768.5f, 1.0f, -0.0f};
    memcpy(s.xmm[1].q, vals, 64);

    Evex e; e.mm = 1; e.W = false; e.opcode = 0x5B; e.reg = 0; e.vvvv = 0; e.rm = 1;

    e.pp = 1; // 66
    add_evex_rr_tests(tests, cat, "VCVTPS2DQ", e, s, 0x2, 0xAAAA);
    e.pp = 2; // F3
    add_evex_rr_tests(tests, cat, "VCVTTPS2DQ", e, s, 0x2, 0xAAAA);
    e.pp = 0; // NP
    add_evex_rr_tests(tests, cat, "VCVTDQ2PS", e, s, 0x2, 0xAAAA);
  }
  {
    ArchState s = {};
    float vals[] = {1.5f, 2.7f, 3.0f, 100.9f, 0.5f, 255.1f, 0.0f, 1.0f,
                    1000.5f, 999.9f, 42.42f, 0.001f, 65535.5f, 32768.5f, 1.0f, 0.0f};
    memcpy(s.xmm[1].q, vals, 64);

    Evex e; e.mm = 1; e.W = false; e.reg = 0; e.vvvv = 0; e.rm = 1;
    e.pp = 0; e.opcode = 0x79;
    add_evex_rr_tests(tests, cat, "VCVTPS2UDQ", e, s, 0x2, 0xAAAA);
    e.pp = 0; e.opcode = 0x78;
    add_evex_rr_tests(tests, cat, "VCVTTPS2UDQ", e, s, 0x2, 0xAAAA);
  }
  {
    ArchState s = {};
    for (int i = 0; i < 16; i++) s.xmm[1].set<u32>(i, i * 1000 + 42);

    Evex e; e.mm = 1; e.pp = 3; e.W = false; e.opcode = 0x7A;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    add_evex_rr_tests(tests, cat, "VCVTUDQ2PS", e, s, 0x2, 0xAAAA);
  }

  // =====================================================================
  // QWord ↔ FP64 conversions (same width)
  // VCVTQQ2PD:  EVEX.F3.0F.W1  E6 /r  (i64→f64)
  // VCVTPD2QQ:  EVEX.66.0F.W1  7B /r  (f64→i64)
  // VCVTTPD2QQ: EVEX.66.0F.W1  7A /r  (f64→i64 truncate)
  // VCVTUQQ2PD: EVEX.F3.0F.W1  7A /r  (u64→f64)
  // VCVTPD2UQQ: EVEX.66.0F.W1  79 /r  (f64→u64)
  // VCVTTPD2UQQ:EVEX.66.0F.W1  78 /r  (f64→u64 truncate)
  // =====================================================================
  {
    ArchState s = {};
    for (int i = 0; i < 8; i++) s.xmm[1].q[i] = 1000 * (i + 1) + 42;

    Evex e; e.mm = 1; e.W = true; e.reg = 0; e.vvvv = 0; e.rm = 1;
    e.pp = 2; e.opcode = 0xE6;
    add_evex_rr_tests(tests, cat, "VCVTQQ2PD", e, s, 0x2, 0x55);
  }
  {
    ArchState s = {};
    double vals[] = {1.5, -2.7, 3.0, 100.9, -0.5, 255.1, 0.0, -1.0};
    memcpy(s.xmm[1].q, vals, 64);

    Evex e; e.mm = 1; e.W = true; e.reg = 0; e.vvvv = 0; e.rm = 1;
    e.pp = 1; e.opcode = 0x7B;
    add_evex_rr_tests(tests, cat, "VCVTPD2QQ", e, s, 0x2, 0x55);
    e.pp = 1; e.opcode = 0x7A;
    add_evex_rr_tests(tests, cat, "VCVTTPD2QQ", e, s, 0x2, 0x55);
  }
  {
    ArchState s = {};
    for (int i = 0; i < 8; i++) s.xmm[1].q[i] = 1000 * (i + 1) + 42;

    Evex e; e.mm = 1; e.W = true; e.reg = 0; e.vvvv = 0; e.rm = 1;
    e.pp = 2; e.opcode = 0x7A;
    add_evex_rr_tests(tests, cat, "VCVTUQQ2PD", e, s, 0x2, 0x55);
  }
  {
    ArchState s = {};
    double vals[] = {1.5, 2.7, 3.0, 100.9, 0.5, 255.1, 0.0, 1.0};
    memcpy(s.xmm[1].q, vals, 64);

    Evex e; e.mm = 1; e.W = true; e.reg = 0; e.vvvv = 0; e.rm = 1;
    e.pp = 1; e.opcode = 0x79;
    add_evex_rr_tests(tests, cat, "VCVTPD2UQQ", e, s, 0x2, 0x55);
    e.pp = 1; e.opcode = 0x78;
    add_evex_rr_tests(tests, cat, "VCVTTPD2UQQ", e, s, 0x2, 0x55);
  }

  // =====================================================================
  // Narrowing: f64→f32 (VCVTPD2PS) — result is half-width
  // These need per-VL dispatch since source and dest widths differ.
  // VCVTPD2PS: EVEX.66.0F.W1 5A /r
  // VCVTPS2PD: EVEX.NP.0F.W0 5A /r (widening: f32→f64)
  // =====================================================================
  // For VCVTPD2PS: VL128→xmm(low 64 used), VL256→xmm, VL512→ymm
  // Test each VL individually
  {
    ArchState s = {};
    double vals[] = {1.5, -2.7, 3.0, 100.9, -0.5, 255.1, 0.0, -1.0};
    memcpy(s.xmm[1].q, vals, 64);

    Evex e; e.mm = 1; e.pp = 1; e.W = true; e.opcode = 0x5A;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VCVTPD2PS ") + vl[ll],
                       cat, e.encode_rr(), s, FL_ALL, 0x3, false});
    }
  }

  // VCVTPS2PD: VL128→xmm(low 64 read), VL256→xmm read, VL512→ymm read
  {
    ArchState s = {};
    float vals[] = {1.5f, -2.7f, 3.0f, 100.9f, -0.5f, 255.1f, 0.0f, -1.0f,
                    1000.5f, -999.9f, 42.42f, 0.001f, 65535.5f, -32768.5f, 1.0f, -0.0f};
    memcpy(s.xmm[1].q, vals, 64);

    Evex e; e.mm = 1; e.pp = 0; e.W = false; e.opcode = 0x5A;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VCVTPS2PD ") + vl[ll],
                       cat, e.encode_rr(), s, FL_ALL, 0x3, false});
    }
  }

  // =====================================================================
  // Narrowing: f64→i32 (VCVTPD2DQ, VCVTTPD2DQ)
  // VCVTPD2DQ:  EVEX.F2.0F.W1 E6 /r
  // VCVTTPD2DQ: EVEX.66.0F.W1 E6 /r
  // VCVTPD2UDQ: EVEX.NP.0F.W1 79 /r
  // VCVTTPD2UDQ:EVEX.NP.0F.W1 78 /r
  // =====================================================================
  {
    ArchState s = {};
    double vals[] = {1.5, -2.7, 3.0, 100.9, -0.5, 255.1, 0.0, -1.0};
    memcpy(s.xmm[1].q, vals, 64);

    Evex e; e.mm = 1; e.W = true; e.reg = 0; e.vvvv = 0; e.rm = 1;
    e.pp = 3; e.opcode = 0xE6; // F2
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VCVTPD2DQ ") + vl[ll],
                       cat, e.encode_rr(), s, FL_ALL, 0x3, false});
    }
    e.pp = 1; e.opcode = 0xE6; // 66
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VCVTTPD2DQ ") + vl[ll],
                       cat, e.encode_rr(), s, FL_ALL, 0x3, false});
    }
  }
  {
    ArchState s = {};
    double vals[] = {1.5, 2.7, 3.0, 100.9, 0.5, 255.1, 0.0, 1.0};
    memcpy(s.xmm[1].q, vals, 64);

    Evex e; e.mm = 1; e.W = true; e.reg = 0; e.vvvv = 0; e.rm = 1;
    e.pp = 0; e.opcode = 0x79; // NP
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VCVTPD2UDQ ") + vl[ll],
                       cat, e.encode_rr(), s, FL_ALL, 0x3, false});
    }
    e.pp = 0; e.opcode = 0x78;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VCVTTPD2UDQ ") + vl[ll],
                       cat, e.encode_rr(), s, FL_ALL, 0x3, false});
    }
  }

  // =====================================================================
  // Narrowing/widening: i64↔f32
  // VCVTQQ2PS:  EVEX.NP.0F.W1 5B /r  (i64→f32)
  // VCVTUQQ2PS uses EVEX.F2.0F.W1 7A and is covered above.
  // =====================================================================
  {
    ArchState s = {};
    for (int i = 0; i < 8; i++) s.xmm[1].q[i] = 1000 * (i + 1) + 42;

    Evex e; e.mm = 1; e.pp = 0; e.W = true; e.opcode = 0x5B;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VCVTQQ2PS ") + vl[ll],
                       cat, e.encode_rr(), s, FL_ALL, 0x3, false});
    }
  }

  // =====================================================================
  // Scalar conversions
  // VCVTSD2SS: EVEX.F2.0F.W1 5A /r (f64→f32, scalar)
  // VCVTSS2SD: EVEX.F3.0F.W0 5A /r (f32→f64, scalar)
  // VCVTSI2SS: EVEX.F3.0F.W0 2A /r (i32→f32, from GPR)
  // VCVTSI2SD: EVEX.F2.0F.W0 2A /r (i32→f64, from GPR)
  // =====================================================================
  {
    ArchState s = {};
    double d = 3.14159; memcpy(&s.xmm[1].q[0], &d, 8);
    s.xmm[1].q[1] = 0xBBBBBBBBBBBBBBBB;
    s.xmm[0].q[0] = 0xAAAAAAAAAAAAAAAA;
    s.xmm[0].q[1] = 0xDDDDDDDDDDDDDDDD;

    Evex e; e.mm = 1; e.pp = 3; e.W = true; e.opcode = 0x5A;
    e.reg = 0; e.vvvv = 0; e.rm = 1; e.LL = 0; e.aaa = 0; e.z = false;
    tests.push_back({"VCVTSD2SS xmm", cat, e.encode_rr(), s, FL_ALL, 0x3, false});
  }
  {
    ArchState s = {};
    float f = 3.14f; memcpy(&s.xmm[1].q[0], &f, 4);
    s.xmm[1].q[1] = 0xBBBBBBBBBBBBBBBB;
    s.xmm[0].q[0] = 0xAAAAAAAAAAAAAAAA;
    s.xmm[0].q[1] = 0xDDDDDDDDDDDDDDDD;

    Evex e; e.mm = 1; e.pp = 2; e.W = false; e.opcode = 0x5A;
    e.reg = 0; e.vvvv = 0; e.rm = 1; e.LL = 0; e.aaa = 0; e.z = false;
    tests.push_back({"VCVTSS2SD xmm", cat, e.encode_rr(), s, FL_ALL, 0x3, false});
  }

  // =====================================================================
  // More scalar conversions
  // VCVTSI2SS: EVEX.F3.0F.W0 2A /r (i32→f32 from GPR)
  // VCVTSI2SD: EVEX.F2.0F.W0 2A /r (i32→f64 from GPR)
  // VCVTUSI2SS: EVEX.F3.0F.W0 7B /r (u32→f32)
  // VCVTUSI2SD: EVEX.F2.0F.W0 7B /r (u32→f64)
  // VCVTSS2SI: EVEX.F3.0F.W0 2D /r (f32→i32 to GPR)
  // VCVTSD2SI: EVEX.F2.0F.W0 2D /r (f64→i32 to GPR)  [W1 for 64-bit]
  // VCVTTSS2SI: EVEX.F3.0F.W0 2C /r (f32→i32 truncate)
  // VCVTTSD2SI: EVEX.F2.0F.W0 2C /r (f64→i32 truncate) [W1 for 64-bit]
  // VCVTSS2USI: EVEX.F3.0F.W0 79 /r
  // VCVTSD2USI: EVEX.F2.0F.W0 79 /r [W1 for 64-bit]
  // VCVTTSS2USI: EVEX.F3.0F.W0 78 /r
  // VCVTTSD2USI: EVEX.F2.0F.W0 78 /r [W1 for 64-bit]
  // =====================================================================
  {
    ArchState s = {};
    s.rax = 12345;
    s.xmm[1] = xmm_from_u64(0xBBBBBBBBBBBBBBBB, 0xCCCCCCCCCCCCCCCC);

    Evex e; e.mm = 1; e.reg = 0; e.vvvv = 1; e.rm = 0;  // rm=rax(GPR)
    e.LL = 0; e.aaa = 0; e.z = false;

    // VCVTSI2SS xmm0, xmm1, eax
    e.pp = 2; e.W = false; e.opcode = 0x2A;
    tests.push_back({"VCVTSI2SS xmm,xmm,eax", cat, e.encode_rr(), s, FL_ALL, 0x3, false});
    // VCVTSI2SD xmm0, xmm1, eax
    e.pp = 3; e.W = false; e.opcode = 0x2A;
    tests.push_back({"VCVTSI2SD xmm,xmm,eax", cat, e.encode_rr(), s, FL_ALL, 0x3, false});
    // VCVTUSI2SS xmm0, xmm1, eax
    e.pp = 2; e.W = false; e.opcode = 0x7B;
    tests.push_back({"VCVTUSI2SS xmm,xmm,eax", cat, e.encode_rr(), s, FL_ALL, 0x3, false});
    // VCVTUSI2SD xmm0, xmm1, eax
    e.pp = 3; e.W = false; e.opcode = 0x7B;
    tests.push_back({"VCVTUSI2SD xmm,xmm,eax", cat, e.encode_rr(), s, FL_ALL, 0x3, false});
  }
  {
    ArchState s = {};
    float f = 42.7f; memcpy(&s.xmm[1].q[0], &f, 4);
    Evex e; e.mm = 1; e.reg = 0; e.vvvv = 0; e.rm = 1;
    e.LL = 0; e.aaa = 0; e.z = false;

    // VCVTSS2SI eax, xmm1
    e.pp = 2; e.W = false; e.opcode = 0x2D;
    tests.push_back({"VCVTSS2SI eax,xmm1", cat, e.encode_rr(), s, FL_ALL, 0, false});
    // VCVTTSS2SI eax, xmm1
    e.opcode = 0x2C;
    tests.push_back({"VCVTTSS2SI eax,xmm1", cat, e.encode_rr(), s, FL_ALL, 0, false});
    // VCVTSS2USI eax, xmm1
    e.opcode = 0x79;
    tests.push_back({"VCVTSS2USI eax,xmm1", cat, e.encode_rr(), s, FL_ALL, 0, false});
    // VCVTTSS2USI eax, xmm1
    e.opcode = 0x78;
    tests.push_back({"VCVTTSS2USI eax,xmm1", cat, e.encode_rr(), s, FL_ALL, 0, false});
  }
  {
    ArchState s = {};
    double d = 42.7; memcpy(&s.xmm[1].q[0], &d, 8);
    Evex e; e.mm = 1; e.reg = 0; e.vvvv = 0; e.rm = 1;
    e.LL = 0; e.aaa = 0; e.z = false;

    // VCVTSD2SI eax, xmm1
    e.pp = 3; e.W = false; e.opcode = 0x2D;
    tests.push_back({"VCVTSD2SI eax,xmm1", cat, e.encode_rr(), s, FL_ALL, 0, false});
    // VCVTTSD2SI eax, xmm1
    e.opcode = 0x2C;
    tests.push_back({"VCVTTSD2SI eax,xmm1", cat, e.encode_rr(), s, FL_ALL, 0, false});
    // VCVTSD2USI eax, xmm1
    e.opcode = 0x79;
    tests.push_back({"VCVTSD2USI eax,xmm1", cat, e.encode_rr(), s, FL_ALL, 0, false});
    // VCVTTSD2USI eax, xmm1
    e.opcode = 0x78;
    tests.push_back({"VCVTTSD2USI eax,xmm1", cat, e.encode_rr(), s, FL_ALL, 0, false});
  }
  // The same with EVEX.R'̄ = 0, which would name a GPR above R15: #UD in
  // 64-bit mode (SDM Vol.2A Table 2-41, "EVEX.R' | ModRM.reg encodes k-reg
  // or GPR | If 0"; APM Vol.4 §3.2.4, "EVEX.R' == 0 | When ModR/M.reg
  // specifies a K register or a General Purpose Register | #UD").
  {
    ArchState s = {};
    double d = 42.7; memcpy(&s.xmm[1].q[0], &d, 8);
    struct { const char *name; int pp; u8 op; } cvts[] = {
      {"VCVTSS2SI", 2, 0x2D}, {"VCVTTSS2SI", 2, 0x2C}, {"VCVTSS2USI", 2, 0x79},
      {"VCVTTSS2USI", 2, 0x78}, {"VCVTSD2SI", 3, 0x2D}, {"VCVTTSD2SI", 3, 0x2C},
      {"VCVTSD2USI", 3, 0x79}, {"VCVTTSD2USI", 3, 0x78},
    };
    for (auto &c : cvts) {
      Evex e; e.mm = 1; e.pp = c.pp; e.opcode = c.op; e.reg = 16; e.rm = 1;
      TestCase tc; tc.name = std::format("{} eax,xmm1 EVEX.R'̄=0 #UD", c.name); tc.category = cat;
      tc.code = e.encode_rr(); tc.initial = s;
      tc.expect_fault = true; tc.expected_vector = 6;
      tests.push_back(std::move(tc));
    }
  }

  // =====================================================================
  // VCVTDQ2PD: EVEX.F3.0F.W0 E6 /r (i32→f64, widening)
  // VCVTUDQ2PD: EVEX.F3.0F.W0 7A /r (u32→f64, widening)
  // VCVTPS2QQ: EVEX.66.0F.W0 7B /r (f32→i64, widening)
  // VCVTPS2UQQ: EVEX.66.0F.W0 79 /r (f32→u64, widening)
  // VCVTTPS2QQ: EVEX.66.0F.W0 7A /r (f32→i64, trunc)
  // VCVTTPS2UQQ: EVEX.66.0F.W0 78 /r (f32→u64, trunc)
  // VCVTUQQ2PS: EVEX.F2.0F.W1 7A /r (u64→f32, narrowing)
  // =====================================================================
  {
    ArchState s = {};
    int32_t ivals[] = {1, -2, 3, -4, 5, -6, 7, -8, 9, -10, 11, -12, 13, -14, 15, -16};
    memcpy(s.xmm[1].q, ivals, 64);

    Evex e; e.mm = 1; e.pp = 2; e.W = false; e.opcode = 0xE6;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VCVTDQ2PD ") + vl[ll], cat, e.encode_rr(), s, FL_ALL, 0x3, false});
    }
  }
  {
    ArchState s = {};
    u32 uvals[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    memcpy(s.xmm[1].q, uvals, 64);

    Evex e; e.mm = 1; e.pp = 2; e.W = false; e.opcode = 0x7A;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VCVTUDQ2PD ") + vl[ll], cat, e.encode_rr(), s, FL_ALL, 0x3, false});
    }
  }
  {
    ArchState s = {};
    float fvals[] = {1.5f, 2.7f, -3.0f, 100.9f, 0.5f, -255.1f, 0.0f, -1.0f,
                     1000.5f, -999.9f, 42.42f, 0.001f, 65535.5f, -32768.5f, 1.0f, -0.0f};
    memcpy(s.xmm[1].q, fvals, 64);

    Evex e; e.mm = 1; e.pp = 1; e.W = false; e.reg = 0; e.vvvv = 0; e.rm = 1;
    e.opcode = 0x7B;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VCVTPS2QQ ") + vl[ll], cat, e.encode_rr(), s, FL_ALL, 0x3, false});
    }
    e.opcode = 0x7A;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VCVTTPS2QQ ") + vl[ll], cat, e.encode_rr(), s, FL_ALL, 0x3, false});
    }
  }
  // VCVTPS2UQQ/VCVTTPS2UQQ (unsigned)
  {
    ArchState s = {};
    float fvals[] = {1.5f, 2.7f, 3.0f, 100.9f, 0.5f, 255.1f, 0.0f, 1.0f,
                     1000.5f, 999.9f, 42.42f, 0.001f, 65535.5f, 32768.5f, 1.0f, 0.0f};
    memcpy(s.xmm[1].q, fvals, 64);

    Evex e; e.mm = 1; e.pp = 1; e.W = false; e.reg = 0; e.vvvv = 0; e.rm = 1;
    e.opcode = 0x79;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VCVTPS2UQQ ") + vl[ll], cat, e.encode_rr(), s, FL_ALL, 0x3, false});
    }
    e.opcode = 0x78;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VCVTTPS2UQQ ") + vl[ll], cat, e.encode_rr(), s, FL_ALL, 0x3, false});
    }
  }
  // VCVTUQQ2PS: narrowing u64→f32
  {
    ArchState s = {};
    for (int i = 0; i < 8; i++) s.xmm[1].q[i] = 1000 * (i + 1) + 42;
    Evex e; e.mm = 1; e.pp = 3; e.W = true; e.opcode = 0x7A;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    for (int ll = 0; ll <= 2; ll++) {
      const char *vl[] = {"xmm", "ymm", "zmm"};
      e.LL = ll; e.aaa = 0; e.z = false;
      tests.push_back({std::string("VCVTUQQ2PS ") + vl[ll], cat, e.encode_rr(), s, FL_ALL, 0x3, false});
    }
  }

  // =====================================================================
  // Scalar FP compare with immediate
  // VCMPSS: EVEX.F3.0F.W0 C2 /r ib
  // VCMPSD: EVEX.F2.0F.W1 C2 /r ib
  // =====================================================================
  {
    static const std::vector<u8> kmovq_k0_rax = {0xC4, 0xE1, 0xFB, 0x93, 0xC0};

    ArchState s = {};
    float f1 = 3.0f, f2 = 5.0f;
    memcpy(&s.xmm[1].q[0], &f1, 4);
    memcpy(&s.xmm[2].q[0], &f2, 4);

    Evex e; e.mm = 1; e.pp = 2; e.W = false; e.opcode = 0xC2;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    e.LL = 0; e.aaa = 0; e.z = false;

    auto code = e.encode_rr_imm(0);  // EQ
    code.insert(code.end(), kmovq_k0_rax.begin(), kmovq_k0_rax.end());
    tests.push_back({"VCMPSS EQ", cat, code, s, FL_ALL, 0, false});
    code = e.encode_rr_imm(1);  // LT
    code.insert(code.end(), kmovq_k0_rax.begin(), kmovq_k0_rax.end());
    tests.push_back({"VCMPSS LT", cat, code, s, FL_ALL, 0, false});
  }
  {
    static const std::vector<u8> kmovq_k0_rax = {0xC4, 0xE1, 0xFB, 0x93, 0xC0};

    ArchState s = {};
    double d1 = 3.0, d2 = 5.0;
    memcpy(&s.xmm[1].q[0], &d1, 8);
    memcpy(&s.xmm[2].q[0], &d2, 8);

    Evex e; e.mm = 1; e.pp = 3; e.W = true; e.opcode = 0xC2;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    e.LL = 0; e.aaa = 0; e.z = false;

    auto code = e.encode_rr_imm(0);
    code.insert(code.end(), kmovq_k0_rax.begin(), kmovq_k0_rax.end());
    tests.push_back({"VCMPSD EQ", cat, code, s, FL_ALL, 0, false});
    code = e.encode_rr_imm(1);
    code.insert(code.end(), kmovq_k0_rax.begin(), kmovq_k0_rax.end());
    tests.push_back({"VCMPSD LT", cat, code, s, FL_ALL, 0, false});
  }

  // Negative fractions can round to unsigned zero. Choose the lanes
  // that set IE and PE independently, with ZE already sticky.
  {
    auto packed = [&](const char *name, Evex e, ZmmVal src) {
      ArchState s;
      s.mxcsr = 0x1F84;
      s.xmm[1] = src;
      for (u64 mask : {1, 2, 3}) {
        s.kregs[1] = mask;
        tests.push_back({std::format("{} k1={}", name, mask), "AVX conversion flags",
                         e.encode_rr(), s});
      }
      e.b = true;
      e.LL = 0;
      tests.push_back({std::format("{} k1=3 SAE", name), "AVX conversion flags",
                       e.encode_rr(), s});
    };
    auto floats = xmm_from_f32(-0.5f, -1.0f, 0, 0);
    packed("VCVTPS2UDQ", {.LL = 2, .aaa = 1, .rm = 1, .opcode = 0x79}, floats);
    packed("VCVTPS2UQQ", {.pp = 1, .LL = 2, .aaa = 1, .rm = 1, .opcode = 0x79}, floats);
    packed("VCVTTPD2UDQ", {.W = true, .LL = 2, .aaa = 1, .rm = 1, .opcode = 0x78},
           xmm_from_f64(-0.75, -1.0));
  }
  {
    Evex e{.pp = 3, .W = true, .rm = 1, .opcode = 0x78};
    ArchState s;
    s.xmm[1] = xmm_from_f64(-0.75, 0);
    tests.push_back({"VCVTTSD2USI rax,-0.75", "AVX conversion flags", e.encode_rr(), s});
    e.b = true;
    tests.push_back({"VCVTTSD2USI rax,-0.75 SAE", "AVX conversion flags", e.encode_rr(), s});
  }
  {
    Evex e{.pp = 3, .W = true, .vvvv = 1, .opcode = 0x7B};
    ArchState s = {.rax = ~0ULL};
    tests.push_back({"VCVTUSI2SD UINT64_MAX", "AVX conversion flags", e.encode_rr(), s});
    e.b = true;
    e.LL = 1;
    tests.push_back({"VCVTUSI2SD UINT64_MAX RD SAE", "AVX conversion flags", e.encode_rr(), s});
  }

  // =====================================================================
  // VCVTPS2PH xmm/m64 {k1}{z}, xmm, imm8  EVEX.128.66.0F3A.W0 1D
  // VCVTPS2PH xmm/m128, ymm / ymm/m256, zmm at the other lengths.
  // imm8[2] = 0 selects the rounding mode in imm8[1:0], 1 uses MXCSR.RC.
  // The source is ModRM:reg, the destination ModRM:r/m; the values need
  // rounding, and round across the largest finite value, so the mode
  // matters.
  // =====================================================================
  {
    // Tiny results and overflows follow the rounding direction (SDM
    // VCVTPS2PH: tiny results become denormals, FTZ is ignored; Vol.1
    // §4.8.4): below 2^-25 the result is 0 or the smallest denormal, at
    // exactly 2^-25 it is a tie, above 65520 it is infinity or 65504.
    ArchState edge;
    float evals[16] = {0x1p-24f, 0x1p-25f, 0x1.8p-25f, 1.0e-8f, -1.0e-9f, -0x1p-25f, 1.17549435e-38f, 1.0e-40f,
                       70000.0f, -70000.0f, 65536.0f, 3.4028235e38f, -3.4028235e38f, 1.0e30f, 0.0f, -0.0f};
    memcpy(edge.xmm[1].q, evals, 64);
    for (int i = 0; i < 8; i++) edge.xmm[0].q[i] = 0xDEADDEADDEADDEADULL;
    {
      Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = 0x1D; e.reg = 1; e.vvvv = 0; e.rm = 0; e.LL = 2;
      for (u8 imm : {0x00, 0x01, 0x02, 0x03})
        tests.push_back({std::format("VCVTPS2PH ymm0,zmm1,{:#x} tiny and overflow", imm), cat,
                         e.encode_rr_imm(imm), with_vector_inputs(edge, 0x2), FL_ALL, 0, false});
      for (u32 rc : {0x2000u, 0x4000u, 0x6000u}) {
        ArchState m = with_vector_inputs(edge, 0x2); m.mxcsr = 0x1F80 | rc;
        tests.push_back({std::format("VCVTPS2PH ymm0,zmm1,0x4 tiny and overflow MXCSR.RC={}", rc >> 13), cat,
                         e.encode_rr_imm(0x04), m, FL_ALL, 0, false});
      }
    }

    ArchState s;
    float vals[16] = {1.0f, 1.00048828125f, 65504.0f, 65520.0f, 65519.0f, -0.0f, NAN, INFINITY,
                      0.1f, -2.5f, 3.0517578125e-05f, 6.103515625e-05f, -65519.0f, 1234.5678f, 3.0e-5f, -2.0e-5f};
    memcpy(s.xmm[1].q, vals, 64);
    for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEADULL;
    const char *vl_name[] = {"xmm", "ymm", "zmm"};
    Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = 0x1D; e.reg = 1; e.vvvv = 0; e.rm = 0;
    for (int ll = 0; ll <= 2; ll++) {
      e.LL = ll;
      for (u8 imm : {0x00, 0x01, 0x02, 0x03, 0x04}) {
        std::string name = std::format("VCVTPS2PH xmm0,{}1,{:#x}", vl_name[ll], imm);
        e.aaa = 0; e.z = false;
        tests.push_back({name, cat, e.encode_rr_imm(imm), with_vector_inputs(s, 0x2), FL_ALL, 0, false});
        if (imm == 0x04) {
          // MXCSR.RC = round toward zero
          ArchState rz = with_vector_inputs(s, 0x2); rz.mxcsr = 0x7F80;
          tests.push_back({name + " MXCSR.RC=RZ", cat, e.encode_rr_imm(imm), rz, FL_ALL, 0, false});
        }
      }
      ArchState km = with_vector_inputs(s, 0x2); km.kregs[1] = 0xA5A5;
      e.aaa = 1; e.z = true;
      tests.push_back({std::format("VCVTPS2PH xmm0,{}1,0 {{k1}}{{z}}", vl_name[ll]), cat, e.encode_rr_imm(0), km, FL_ALL, 0, false});
      e.aaa = 1; e.z = false;
      tests.push_back({std::format("VCVTPS2PH xmm0,{}1,0 {{k1}}", vl_name[ll]), cat, e.encode_rr_imm(0),
                       with_merge_input(km, 0x2, 0), FL_ALL, 0, false});
      // memory destination: the store is 8/16/32 bytes, masked per element
      for (int masked = 0; masked <= 1; masked++) {
        e.aaa = masked; e.z = false;
        TestCase tc; tc.category = cat;
        tc.name = std::format("VCVTPS2PH [rdi]{},{}1,0", masked ? "{k1}" : "", vl_name[ll]);
        tc.code = e.encode_rm_mem_imm(0);
        tc.initial = with_vector_inputs(s, 0x2); tc.initial.rdi = DATA_ADDR;
        if (masked) tc.initial.kregs[1] = 0xA5A5;
        tc.init_data = std::vector<u8>(64, 0xCC); tc.compare_data_len = 64;
        tests.push_back(std::move(tc));
      }
    }
  }
}
