#include "kvm-avx-encoder.h"
#include "shuffle-forms.h"
#include "packed-multiply.h"
#include "packed-select.h"
#include "packed-arithmetic.h"

// The two flag tests are asymmetric. Exercise all four combinations
// of ZF and CF using bits in the last qword, including a non-sign bit.
static void add_ptest_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) for (int form : {0, 1, 2}) {
    bool legacy = form == 0;
    if (!host_has(legacy ? feature::SSE4_1 : feature::AVX)) continue;
    int bytes = form == 2 ? 32 : 16;
    std::vector<u8> prefix = legacy ? std::vector<u8>{0x66,0x0F,0x38,0x17}
                                    : std::vector<u8>{0xC4,0xE2,u8(form == 1 ? 0x79 : 0xFD),0x17};
    auto add = [&](std::string name, u8 modrm, u64 addr, int fault = -1) -> TestCase & {
      TestCase t{std::format("{} {}{} {}", compat ? 32 : 64, legacy ? "ptest" : "vptest",
                             bytes * 8, name), "Packed bit tests", prefix};
      t.code.push_back(modrm);
      t.initial.rdi = addr;
      t.initial.mxcsr = 4;
      t.compat_mode = compat;
      t.enable_paging = true;
      t.expect_fault = fault >= 0;
      t.expected_vector = fault;
      return tests.emplace_back(std::move(t));
    };
    for (bool mem : {false, true}) for (int set : {0, 1, 2, 3}) {
      auto &t = add(std::format("{} bits={}", mem ? "mem" : "reg", set), mem ? 7 : 0xC2, DATA_ADDR);
      ZmmVal b{};
      t.initial.xmm[0].q[bytes / 8 - 1] = 1;
      b.q[bytes / 8 - 1] = (set & 1) | (u64(set >> 1) << 63);
      if (mem) {
        t.init_data.resize(bytes);
        memcpy(t.init_data.data(), b.q, bytes);
      } else t.initial.xmm[2] = b;
    }
    add("same register", 0xC0, 0);
    add("unaligned", 7, DATA_ADDR + 1, legacy ? 13 : -1);
    add("last vector", 7, GUEST_MEM_SIZE - bytes);
    add("missing page", 7, GUEST_MEM_SIZE, 14);
    if (!legacy) {
      add("split", 7, GUEST_MEM_SIZE - bytes + 1, 14);
      add("reserved vvvv", 7, GUEST_MEM_SIZE, 6).code[2] &= ~8;
    } else {
      auto &code = add("lock", 7, GUEST_MEM_SIZE, 6).code;
      code.insert(code.begin(), 0xF0);
    }
  }
}

// SDM Type E4NF for packs and unpacks, E4 for element-wise operations. Compare
// both sides of the page boundary with identical mask bits.
static void add_packed_arithmetic_tests(std::vector<TestCase> &tests) {
  ZmmVal a{}, b{};
  // Two's-complement minima, signed and unsigned saturation boundaries,
  // carry out of each element, and distinct halves of each 128-bit lane.
  constexpr u64 left[] = {
    0x80007fff807fff01, 0x00008000ffff7fff, 0x007fff80010000ff, 0x7fffffff80000000,
    0x0000ffff00010000, 0xffff0000fffeffff, 0x7ff000017f800001, 1,
  };
  constexpr u64 right[] = {
    0x8000000080000180, 0x8000000000000000, 0x0080ff7f00ff0100, 0x00007fffffff8000,
    0x0000fffe00010001, 0x00008001ffff7ffe, 0x00fd000200040003, 0xff01ff81017f0080,
  };
  memcpy(a.q, left, 64);
  memcpy(b.q, right, 64);
  for (bool compat : {false, true}) {
    packed_arithmetic_forms(host_has(feature::SSSE3), host_has(feature::SSE4_1),
                            host_has(feature::AVX), host_has(feature::AVX2), host_has_avx512(),
                            host_has(feature::AVX512VL), host_has(feature::AVX512BW),
                            host_has(feature::AVX512DQ),
                            [&](PackedArithmetic op, std::string tag, std::vector<u8> prefix, int bytes) {
      bool full = op.pack() || op.unpack();
      bool unpack_or_xor = op.unpack() || op.pxor();
      auto category = [&](bool control) {
        if (op.fp_unpack()) return "FP unpack";
        if (unpack_or_xor) return control ? "Unpack and XOR controls" : "Packed unpack and XOR";
        return control ? "Packed controls" : "Packed arithmetic";
      };
      bool mmx = bytes == 8;
      bool legacy = prefix[0] == 0x66 || prefix[0] == 0x0f;
      auto add = [&](std::string name, u64 addr, int fault = -1, u8 evex_bits = 0, u64 k = 0) {
        TestCase t{std::format("{} {} {}", compat ? 32 : 64, tag, name), category(false), prefix};
        t.compat_mode = compat;
        t.enable_paging = true;
        t.expect_fault = fault >= 0;
        t.expected_vector = fault;
        t.code.push_back(addr ? 7 : 0xc2); // [rdi] or register 2
        t.initial.mxcsr = 0; // unmask all FP exceptions even for OR of signaling NaNs
        if (evex_bits) {
          t.code[3] |= evex_bits;
          t.initial.kregs[1] = k;
        }
        if (addr) t.initial.rdi = addr;
        if (mmx) {
          if (fault < 0) {
            // MM0 and MM2 from memory. Leave the x87 tags and results visible.
            t.initial.rsi = DATA_ADDR;
            t.init_data.resize(16);
            memcpy(t.init_data.data(), a.q, 8);
            memcpy(t.init_data.data() + 8, b.q, 8);
            t.code.insert(t.code.begin(), {0x0f,0x6f,0x06, 0x0f,0x6f,0x56,8});
          } else {
            // FLDPI leaves TOP=7 before the faulting instruction.
            t.code.insert(t.code.begin(), {0xd9,0xeb});
          }
        } else {
          if (!op.absolute()) {
            auto &first = t.initial.xmm[legacy ? 0 : 1];
            first = a;
            if (op.logical()) {
              first.q[0] = 0x7ff000017f800001;
              first.q[1] = 1;
            }
          }
          if (addr) {
            t.init_data.resize(64);
            memcpy(t.init_data.data(), b.q, 64);
          } else {
            t.initial.xmm[2] = b;
          }
        }
        tests.push_back(std::move(t));
      };

      // Probe each opcode at the shortest length of each encoding.
      // All operands point to an unmapped page. CMP defines all six
      // arithmetic flags after MOV CR0.
      if (bytes <= 16) {
        auto control = [&](std::string name, int vector, u32 cr0 = 0) -> TestCase & {
          TestCase t{std::format("{} {} {}", compat ? 32 : 64, tag, name), category(true), prefix};
          t.code.push_back(7);
          t.initial.rdi = GUEST_MEM_SIZE;
          t.expect_fault = true;
          t.expected_vector = vector;
          t.compat_mode = compat;
          t.enable_paging = true;
          if (cr0) {
            t.initial.rax = 0x80000011 | cr0;
            t.code.insert(t.code.begin(), {0x0f,0x22,0xc0, 0x39,0xc9});
          }
          return tests.emplace_back(std::move(t));
        };
        control("TS", 7, 8);
        control("EM", legacy ? 6 : 14, 4);
        if (legacy) {
          control("OSFXSR clear", mmx ? 14 : 6).cr4_override = guest_cr4() & ~CR4_OSFXSR;
          // Enable CR0.NE and unmask divide by zero. Only MMX waits
          // for the pending exception raised by FDIVP.
          auto &t = control("pending ZE", mmx ? 16 : 14, 0x20);
          t.initial.rsi = DATA_ADDR;
          t.init_data = {0x7b,0x03};
          // Insert FLDCW [rsi], FLD1, FLDZ, FDIVP after MOV CR0 and CMP.
          t.code.insert(t.code.begin() + 5, {0xd9,0x2e, 0xd9,0xe8, 0xd9,0xee, 0xde,0xf9});
        } else {
          control("OSXSAVE clear", 6).cr4_override = guest_cr4() & ~CR4_OSXSAVE;
          control("missing state", 6).xcr0_override = prefix[0] == 0xc4 ? 3 : 7;
        }
      }

      add("reg", 0);
      add("mem", DATA_ADDR + (mmx ? 8 : 0));
      if (op.fp_unpack()) {
        // Interleave the raw payloads, including SNaNs. The first
        // source aliases the destination for SSE, the second for
        // VEX and EVEX. MXCSR has every exception unmasked.
        add("alias with SNaNs", 0);
        auto &t = tests.back();
        if (!legacy) t.code.back() = 0xd2;
        for (int i = 0; i < bytes / op.element; ++i) {
          auto &first = t.initial.xmm[legacy ? 0 : 1];
          if (op.element == 4) {
            first.set<u32>(i, 0x7f800001 + i);
            t.initial.xmm[2].set<u32>(i, 0xff800011 + i);
          } else {
            first.set<u64>(i, 0x7ff0000000000001ULL + i);
            t.initial.xmm[2].set<u64>(i, 0xfff0000000000011ULL + i);
          }
        }
      }
      if (std::string_view(op.name).starts_with("PSUB")) {
        // Alternate MIN - MAX and MAX - MIN in every pair. Use
        // destination = second source where three operands exist.
        add("opposite endpoints", 0);
        auto &t = tests.back();
        ZmmVal lo{}, hi{};
        for (int i = 0; i < bytes; i += op.element) {
          u64 sign = 1ULL << (8 * op.element - 1);
          u64 x = (i / op.element) % 2 ? sign - 1 : sign;
          u64 y = ~x;
          memcpy(reinterpret_cast<u8 *>(&lo) + i, &x, op.element);
          memcpy(reinterpret_cast<u8 *>(&hi) + i, &y, op.element);
        }
        if (mmx) {
          memcpy(t.init_data.data(), lo.q, 8);
          memcpy(t.init_data.data() + 8, hi.q, 8);
        } else {
          t.initial.xmm[legacy ? 0 : 1] = lo;
          t.initial.xmm[2] = hi;
          if (!legacy) t.code.back() = 0xD2; // vpsub* reg2,reg1,reg2
        }
      }
      if (legacy) {
        if (mmx) {
          // Only PUNPCKL mm,mm/m32 reads four bytes. The high forms
          // read all eight, including the unused low dword.
          int size = op.unpack() && op.opcode <= 0x62 ? 4 : 8;
          if (unpack_or_xor) add("page end", GUEST_MEM_SIZE - size);
          add("cross page", GUEST_MEM_SIZE - size + 1, 14);
        } else {
          add("misaligned", DATA_ADDR + 1, 13);
        }
        return;
      }
      if (unpack_or_xor) {
        add("page end", GUEST_MEM_SIZE - bytes);
        if (op.unpack()) {
          // Zero second input extends the selected half of each lane.
          add("zero source", 0);
          tests.back().initial.xmm[2] = {};
        }
      }
      if (op.absolute()) {
        // PABS reserves vvvv in both VEX and EVEX.
        add("reserved vvvv", GUEST_MEM_SIZE, 6);
        tests.back().code[2] &= ~8;
      }
      if (prefix[0] == 0xc4) {
        add("cross page", GUEST_MEM_SIZE - bytes + 1, 14);
        return;
      }
      if (op.fp_unpack()) {
        // Zen 4 ignores b on a register when memory would support
        // broadcast. Intel rejects it. Compare the entire result.
        add("register b", 0, amd_host() ? -1 : 6, 0x10);
        add("zero without mask", 0, 6, 0x80);
        add("wrong W", GUEST_MEM_SIZE, 6);
        tests.back().code[2] ^= 0x80;
        for (bool bcst : {false, true}) {
          // Full tuple. The effective address should equal DATA_ADDR
          // in both cases. A 32-bit broadcast repeats every 32 bits.
          int scale = bcst ? op.element : bytes;
          add(bcst ? "broadcast disp8" : "full disp8", DATA_ADDR - scale, -1, bcst ? 0x10 : 0);
          auto &t = tests.back();
          t.code.back() |= 0x40;
          t.code.push_back(1);
        }
      }
      if (op.opcode == 0x2b && bytes == 64) {
        // Distinguish all 32 output words in the EVEX.512 VPACKUSDW
        // pseudocode, including elements 20, 22 and 29–31.
        add("lane order", 0);
        for (int reg : {1, 2})
          for (int i = 0; i < 16; ++i)
            tests.back().initial.xmm[reg].set<u32>(i, reg * 0x1000 + i);
      }
      // EVEX merging and zeroing both apply to the output element.
      add("merge", 0, -1, 1, 0x9696969696969696);
      add("zero", DATA_ADDR, -1, 0x81, 0x5555555555555555);
      add("inactive", GUEST_MEM_SIZE, full ? 14 : -1, 1);
      add("only first mapped", GUEST_MEM_SIZE - op.element, full ? 14 : -1, 0x81, 1);
      add("second unmapped", GUEST_MEM_SIZE - op.element, 14, 0x81, 2);
      if (op.element < 4) {
        add("reserved broadcast", GUEST_MEM_SIZE, 6, 0x10);
      } else {
        add("broadcast", DATA_ADDR, -1, 0x11, 0xaaaaaaaaaaaaaaaa);
        add("broadcast inactive", GUEST_MEM_SIZE, full ? 14 : -1, 0x11);
        add("broadcast last", GUEST_MEM_SIZE - op.element, -1, 0x91, ~0ULL);
        add("broadcast crosses page", GUEST_MEM_SIZE - op.element + 1, 14, 0x91, ~0ULL);
      }
    });
  }
}

static void add_packed_select_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) {
    packed_select_forms(!compat, host_has(feature::SSE4_1), host_has(feature::AVX),
                        host_has(feature::AVX2), host_has_avx512(),
                        host_has(feature::AVX512VL), host_has(feature::AVX512BW),
        [&](PackedSelect op, std::string name, std::vector<u8> prefix, int bytes) {
      const bool mmx = bytes == 8;
      const bool vex = prefix[0] == 0xc4;
      const bool evex = prefix[0] == 0x62;
      const bool aligned = !mmx && !vex && !evex && op.compare();
      const char *cat = op.mask() ? "PMOVMSKB forms"
                      : op.compare() ? "Packed minmax forms" : "PMOV extension forms";
      // Reverse the order across the sign boundary. All masks and byte
      // comparisons must be independent of the neighboring byte.
      ZmmVal a, b;
      for (int i = 0; i < 8; i++) {
        a.q[i] = 0x7fff80000001fe80ULL ^ (u64(i) << 56);
        b.q[i] = 0x80007ffffffe817fULL ^ (u64(i) << 8);
        if (i & 1) std::swap(a.q[i], b.q[i]);
      }
      auto add = [&](std::string label, u64 addr = 0, int fault = -1,
                     bool mm7 = false) -> TestCase & {
        TestCase tc{std::format("{} {} {}", compat ? 32 : 64, name, label), cat, prefix};
        tc.compat_mode = compat;
        tc.enable_paging = true;
        tc.code.push_back(addr ? 7 : 0xc2);
        if (addr) {
          tc.initial.rdi = addr;
          if (addr >= DATA_ADDR && addr < DATA_ADDR + 64) {
            tc.init_data.resize(128);
            memcpy(tc.init_data.data() + (addr - DATA_ADDR), b.q, 64);
          }
        }
        if (mm7) {
          // FLDPI leaves TOP=7 and MM7 nonempty. A preceding MOVQ would
          // hide a premature transition to MMX state on a load fault.
          tc.code.back() = op.mask() ? 0xc7 : 0x3f;
          tc.code.insert(tc.code.begin(), {0xd9, 0xeb});
        } else if (mmx) {
          // Keep MMX inputs separate from the [RDI] page boundary.
          tc.initial.rsi = DATA_ADDR + 128;
          tc.init_data.resize(144);
          memcpy(tc.init_data.data() + 128, a.q, 8);
          memcpy(tc.init_data.data() + 136, b.q, 8);
          if (!addr) tc.code.insert(tc.code.begin(), {0x0f, 0x6f, 0x56, 8});
          if (op.compare()) tc.code.insert(tc.code.begin(), {0x0f, 0x6f, 6});
        } else {
          if (!addr) tc.initial.xmm[2] = b;
          if (op.compare()) memcpy(tc.initial.xmm[vex || evex ? 1 : 0].q, a.q, bytes);
        }
        tc.expect_fault = fault >= 0;
        tc.expected_vector = fault;
        tests.push_back(std::move(tc));
        return tests.back();
      };
      add("register");
      if (mmx) {
        if (op.mask()) add("mm7", 0, -1, true);
        else add("mm7 page fault", GUEST_MEM_SIZE - 7, 14, true);
      }
      if (!op.compare() && (vex || evex))
        add("reserved vvvv", GUEST_MEM_SIZE, 6).code[2] &= ~8;
      if (op.mask()) {
        add("invalid memory source", GUEST_MEM_SIZE, 6);
        if (!compat && !mmx && !vex && prefix.size() == 3) {
          // Distinguish REX.R (destination) from REX.B (source).
          for (u8 rex : {0x44, 0x41}) {
            TestCase &tc = add(rex == 0x44 ? "r8d,xmm2" : "eax,xmm10");
            tc.code.insert(tc.code.begin() + 1, rex);
            if (rex == 0x41) std::swap(tc.initial.xmm[2], tc.initial.xmm[10]);
          }
        }
        return;
      }
      int lanes = bytes / op.dst;
      int size = lanes * op.src;
      add("memory", DATA_ADDR + !aligned);
      if (aligned) add("misaligned", DATA_ADDR + 1, 13);
      add("end of page", GUEST_MEM_SIZE - size);
      add("page fault", GUEST_MEM_SIZE - (aligned ? 0 : size - 1), 14);
      if (!evex) return;

      auto mask = [&](TestCase &tc, u64 bits, bool zero = false) {
        tc.code[3] |= zero ? 0x81 : 1;
        tc.initial.kregs[1] = bits;
      };
      mask(add("merge"), 0xa596a596a596a596);
      mask(add("zero"), 0xa596a596a596a596, true);
      // With the last input off page, enable or disable just that
      // element. For widening operations it is smaller than the result.
      u64 last = 1ULL << (lanes - 1);
      u64 edge = GUEST_MEM_SIZE - size + op.src;
      mask(add("last masked", edge), ~last);
      mask(add("last active", edge, 14), last);
      mask(add("empty mask", GUEST_MEM_SIZE), 0, true);
      auto &scaled = add("disp8", DATA_ADDR + size);
      scaled.initial.rdi -= size;
      scaled.code.back() |= 0x40;
      scaled.code.push_back(1);

      if (op.compare() && op.src >= 4) {
        add("broadcast", DATA_ADDR + 1).code[3] |= 0x10;
        add("broadcast page end", GUEST_MEM_SIZE - op.src).code[3] |= 0x10;
        for (bool active : {false, true}) {
          auto &tc = add(active ? "broadcast active" : "broadcast masked",
                         GUEST_MEM_SIZE - op.src + 1, active ? 14 : -1);
          tc.code[3] |= 0x10;
          mask(tc, active ? last : last << 1);
        }
      } else {
        add("reserved EVEX.b", GUEST_MEM_SIZE, 6).code[3] |= 0x10;
      }
    });
  }
}

// Horizontal integer operations and multiply-adds. Give both halves of
// the YMM operands distinct data so that crossing bit 128 is visible.
static void add_horizontal_int_tests(std::vector<TestCase> &tests) {
  struct Op { const char *name; u8 opcode; };
  for (Op op : {Op{"phaddw", 1}, {"phaddd", 2}, {"phaddsw", 3}, {"pmaddubsw", 4},
                {"phsubw", 5}, {"phsubd", 6}, {"phsubsw", 7}, {"phminposuw", 0x41},
                {"pmaddwd", 0xf5}}) {
    bool minpos = op.opcode == 0x41, wd = op.opcode == 0xf5;
    int map = wd ? 1 : 2;
    if (!wd && !host_has(minpos ? feature::SSE4_1 : feature::SSSE3)) continue;
    ZmmVal a{}, b{};
    for (int i = 0; i < 32; ++i) {
      a.set<u16>(i, 1 + i * i);
      b.set<u16>(i, 100 + i);
    }
    // Wrap or saturate both ways. For PMADDWD, two products
    // (-32768)*(-32768) are the unique overflow case.
    switch (op.opcode) {
    case 1: case 3: a.lo = 0xffff800000017fff; break;
    case 2: a.lo = 0x000000017fffffff; b.lo = 0xffffffff80000000; break;
    case 4: a.lo = 0x02fffeffffffffff; b.lo = 0x7fff807f80807f7f; break;
    case 5: case 7: a.lo = 0x00018000ffff7fff; break;
    case 6: a.lo = 0xffffffff7fffffff; b.lo = 0x0000000180000000; break;
    case 0x41: b.lo = 0x0001ffff80007fff; b.hi = 0x000180000001ffff; break;
    case 0xf5: a.lo = 0xfffe7fff80008000; b.lo = 0x7fff800080008000; break;
    }
    for (bool compat : {false, true}) {
      using Code = std::vector<u8>;
      auto add = [&](std::string name, Code code, int vector = -1) -> TestCase & {
        TestCase tc{std::format("{} {} {}", compat ? 32 : 64, op.name, name),
                    "Horizontal integer", std::move(code)};
        tc.initial.mxcsr = 4; // unmasked, ZE already sticky
        tc.compat_mode = compat;
        tc.enable_paging = true;
        tc.expect_fault = vector >= 0;
        tc.expected_vector = vector;
        return tests.emplace_back(std::move(tc));
      };
      auto form = [&](std::string kind, Code code, int bytes, bool legacy) {
        bool mmx = bytes == 8;
        auto &reg = add(kind + " reg", code);
        if (mmx) {
          // MOVQ mm0,[rsi] and mm2,[rsi+8].
          reg.code.insert(reg.code.begin(), {0x0f,0x6f,0x06, 0x0f,0x6f,0x56,8});
          reg.initial.rsi = DATA_ADDR;
          reg.init_data.resize(16);
          memcpy(reg.init_data.data(), &a, 8);
          memcpy(reg.init_data.data() + 8, &b, 8);
        } else {
          if (!minpos) memcpy(&reg.initial.xmm[legacy ? 0 : 1], &a, bytes);
          memcpy(&reg.initial.xmm[2], &b, bytes);
        }
        if (minpos) {
          // Unsigned minimum at each position, tied with every later word.
          for (int i = 0; i < 8; ++i) {
            auto &t = add(std::format("{} first minimum {}", kind, i), code);
            for (int j = 0; j < 8; ++j) t.initial.xmm[2].set<u16>(j, j < i ? 0xffff : 0x7fff);
          }
        }

        code.back() = 7; // [rdi] or [edi]
        auto read = [&](std::string desc, u64 addr, int vector = -1) -> TestCase & {
          auto &tc = add(kind + " " + desc, code, vector);
          // FLDPI starts MMX with TOP=7 and one tag set. Check the
          // transition on success and the old state on a page fault.
          if (mmx) tc.code.insert(tc.code.begin(), {0xd9,0xeb});
          else if (!minpos) memcpy(&tc.initial.xmm[legacy ? 0 : 1], &a, bytes);
          tc.initial.rdi = addr;
          if (addr == DATA_ADDR || addr == DATA_ADDR + 1) {
            tc.init_data.resize(bytes + addr - DATA_ADDR);
            memcpy(tc.init_data.data() + (addr - DATA_ADDR), &b, bytes);
          }
          return tc;
        };
        if (legacy && !mmx) {
          read("aligned", DATA_ADDR);
          read("misaligned", DATA_ADDR + 1, 13);
          if (host_mxcsr_mask() & (1u << 17))
            read("misaligned MM", DATA_ADDR + 1).initial.mxcsr |= 1u << 17;
          read("unmapped", GUEST_MEM_SIZE, 14);
        } else {
          read("unaligned", DATA_ADDR + 1);
          read("ends at page", GUEST_MEM_SIZE - bytes);
          read("crosses page", GUEST_MEM_SIZE - bytes + 1, 14);
        }
        // MOV CR0, then CMP to define all arithmetic flags. Avoid
        // x87 setup so that the instruction under test takes the fault.
        for (bool ts : {false, true}) {
          auto &tc = add(kind + (ts ? " TS" : " EM"), code, ts ? 7 : legacy ? 6 : 14);
          tc.code.insert(tc.code.begin(), {0x0f,0x22,0xc0, 0x39,0xc9});
          tc.initial.rax = 0x80000011 | (ts ? 8 : 4);
          tc.initial.rdi = GUEST_MEM_SIZE;
        }
        if (mmx) {
          read("OSFXSR clear", DATA_ADDR + 1).cr4_override = guest_cr4() & ~CR4_OSFXSR;
          // Enable CR0.NE, define the flags and issue FABS on an
          // empty stack with invalid unmasked. #MF takes priority.
          auto &tc = add(kind + " pending invalid", code, 16);
          tc.code.insert(tc.code.begin(), {0x0f,0x22,0xc0, 0x39,0xc9, 0xd9,0x2e, 0xd9,0xe1});
          tc.init_data = {0x7e, 0x03};
          tc.initial.rax = 0x80000031;
          tc.initial.rsi = DATA_ADDR;
          tc.initial.rdi = GUEST_MEM_SIZE;
        } else if (legacy) {
          auto &tc = add(kind + " OSFXSR clear", code, 6);
          tc.initial.rdi = GUEST_MEM_SIZE;
          tc.cr4_override = guest_cr4() & ~CR4_OSFXSR;
        } else {
          auto &tc = add(kind + " OSXSAVE clear", code, 6);
          tc.initial.rdi = GUEST_MEM_SIZE;
          tc.cr4_override = guest_cr4() & ~CR4_OSXSAVE;
        }
      };
      Code legacy = {0x0f};
      if (!wd) legacy.push_back(0x38);
      legacy.insert(legacy.end(), {op.opcode, 0xc2});
      if (!minpos) form("MMX", legacy, 8, true);
      legacy.insert(legacy.begin(), 0x66);
      form("XMM", legacy, 16, true);
      if (!host_has(feature::AVX)) continue;
      Vex v{.mm = map, .pp = 1, .W = true, .vvvv = minpos ? 0 : 1, .rm = 2, .opcode = op.opcode};
      form("VEX.128", v.encode_rr(), 16, false);
      v.L = true;
      if (minpos) {
        add("VEX.L=1", v.encode_rm_mem(), 6).initial.rdi = GUEST_MEM_SIZE;
        v.L = false;
        v.vvvv = 1;
        add("reserved vvvv", v.encode_rm_mem(), 6).initial.rdi = GUEST_MEM_SIZE;
      } else if (host_has(feature::AVX2)) {
        form("VEX.256", v.encode_rr(), 32, false);
      }
      if (!(wd || op.opcode == 4)) continue;
      for (int ll = 0; ll <= 2; ++ll) {
        Evex e{.mm = map, .pp = 1, .W = true, .LL = ll, .vvvv = 1, .rm = 2, .opcode = op.opcode};
        std::string kind = "EVEX." + std::to_string(128 << ll);
        form(kind, e.encode_rr(), 16 << ll, false);
        add(kind + " reserved b", e.encode_rm_bcast(), 6).initial.rdi = GUEST_MEM_SIZE;
        e.aaa = 1;
        for (bool z : {false, true}) {
          e.z = z;
          auto &s = add(kind + (z ? " zero" : " merge"), e.encode_rr()).initial;
          s.xmm[1] = a;
          s.xmm[2] = b;
          // Enable only the first and last result pair at this VL.
          s.kregs[1] = 1 | (1u << (((wd ? 4 : 8) << ll) - 1));
        }
      }
    }
  }
}

// SDM Vol. 2B pp. 4-372–397. Keep odd dwords distinct from the even
// inputs to PMUL{U}DQ. For PMULHRSW include -32768 squared, positive
// and negative half-way products, and values on either side of a tie.
static void add_pmul_tests(std::vector<TestCase> &tests) {
  ZmmVal a{}, b{};
  const u16 left[]  = {0x8000, 1, 0xFFFF, 0x7FFF, 1, 1, 0xFFFF, 0xFFFF};
  const u16 right[] = {0x8000, 0x4000, 0x4000, 0x7FFF, 0x3FFF, 0x4001, 0x3FFF, 0x4001};
  for (int i = 0; i < 8; i++) {
    a.set<u16>(i, left[i]);
    b.set<u16>(i, right[i]);
  }
  for (int i = 2; i < 8; i++) {
    a.q[i] = 0xDEADBEEF80000000ULL + i;
    b.q[i] = 0x13579BDEFFFFFFFFULL - i;
  }
  for (bool compat : {false, true}) for (auto [name, map, op, n, mmx] : packed_multiply_forms) {
    bool q = op == 0x40 && n == 8;
    if (op == 0x0B && !host_has(feature::SSSE3)) continue;
    if (map == 2 && op != 0x0B && !host_has(feature::SSE4_1)) continue;
    ZmmVal lhs = a, rhs = b;
    if (n == 8) {
      lhs.q[0] = 0x8000000180000000ULL;
      rhs.q[0] = 0xBBBBBBBBFFFFFFFFULL;
      lhs.q[1] = 0x33333333FFFFFFFFULL;
      rhs.q[1] = 0xDDDDDDDD80000001ULL;
    }
    std::string label = std::string(compat ? "32 " : "64 ") + name + " ";
    auto add = [&](std::string desc, std::vector<u8> code, u64 addr = DATA_ADDR,
                   int fault = -1, u64 mask = 0) {
      TestCase t{label + desc, "PMUL forms", std::move(code)};
      t.compat_mode = compat;
      t.enable_paging = true;
      t.expect_fault = fault >= 0;
      t.expected_vector = fault;
      t.initial.rdi = addr;
      if (t.code[0] == 0x66 || t.code[0] == 0xF2) t.initial.xmm[0] = lhs;
      t.initial.xmm[1] = lhs;
      t.initial.xmm[2] = rhs;
      t.initial.kregs[1] = mask;
      t.init_data.resize(128);
      memcpy(t.init_data.data(), rhs.q, 64);
      memcpy(t.init_data.data() + 64, lhs.q, 64);
      tests.push_back(std::move(t));
    };

    if (!q) for (bool mm : {false, true}) {
      if (mm && !mmx) continue;
      auto legacy = [&](bool mem) {
        std::vector<u8> code;
        if (mm) {
          // MOVDQ2Q mm0,xmm0 and MOVDQ2Q mm2,xmm2 in either mode.
          code = {0xF2,0x0F,0xD6,0xC0, 0xF2,0x0F,0xD6,0xD2};
        } else code.push_back(0x66);
        code.push_back(0x0F);
        if (map == 2) code.push_back(0x38);
        code.insert(code.end(), {op, u8(mem ? 7 : 0xC2)});
        return code;
      };
      std::string form = mm ? "mm " : "xmm ";
      add(form + "reg", legacy(false));
      add(form + "mem", legacy(true));
      add(form + "unaligned", legacy(true), DATA_ADDR + 1, mm ? -1 : 13);
      add(form + "unmapped", legacy(true), GUEST_MEM_SIZE, 14);
      auto lock = legacy(true);
      lock.insert(lock.begin() + (mm ? 8 : 0), 0xF0);
      add(form + "LOCK", lock, GUEST_MEM_SIZE, 6);
    }

    if (!q && host_has(feature::AVX)) for (bool l : {false, true}) {
      if (l && !host_has(feature::AVX2)) continue;
      Vex v{.mm=map, .pp=1, .L=l, .vvvv=1, .rm=2, .opcode=op};
      std::string form = l ? "VEX256 " : "VEX128 ";
      add(form + "reg", v.encode_rr());
      add(form + "mem", v.encode_rm_mem(), DATA_ADDR + 1);
      add(form + "crossing", v.encode_rm_mem(), GUEST_MEM_SIZE - (l ? 31 : 15), 14);
      v.W = true;
      v.reg = 2;
      add(form + "WIG alias", v.encode_rr());
    }

    if (!host_has(feature::AVX512F) || (q && !host_has(feature::AVX512DQ)) ||
        (n == 2 && !host_has(feature::AVX512BW))) continue;
    for (int ll : {0, 1, 2}) {
      if (ll < 2 && !host_has(feature::AVX512VL)) continue;
      int bytes = 16 << ll;
      auto form = std::format("EVEX{} ", bytes * 8);
      Evex e{.mm=map, .pp=1, .W=n == 8, .LL=ll, .vvvv=1, .rm=2, .opcode=op};
      add(form + "reg", e.encode_rr());
      add(form + "mem", e.encode_rm_mem(), DATA_ADDR + 1);
      // A scaled displacement of one must select the second pattern.
      auto disp8 = [&](bool broadcast) {
        auto code = broadcast ? e.encode_rm_bcast() : e.encode_rm_mem();
        code.back() |= 0x40;
        code.push_back(1);
        add(form + (broadcast ? "broadcast disp8" : "disp8"), code,
            DATA_ADDR + 64 - (broadcast ? n : bytes));
      };
      disp8(false);
      if (n > 2) disp8(true);
      Evex bad = e;
      bad.z = true;
      add(form + "zero without mask", bad.encode_rm_mem(), GUEST_MEM_SIZE, 6);
      bad = e;
      bad.b = true;
      // Zen 4 ignores b here only if the memory form allows broadcast.
      add(form + "register b", bad.encode_rr(), DATA_ADDR, amd_host() && n > 2 ? -1 : 6);
      if (n == 2) {
        e.W = true;
        add(form + "WIG", e.encode_rr());
        add(form + "reserved b", e.encode_rm_bcast(), GUEST_MEM_SIZE, 6);
      } else if (op != 0x40) {
        bad = e;
        bad.W = false;
        add(form + "reserved W", bad.encode_rm_mem(), GUEST_MEM_SIZE, 6);
      }
      e.aaa = 1;
      add(form + "merge", e.encode_rr(), DATA_ADDR, -1, 0x55555555);
      add(form + "unmapped masked", e.encode_rm_mem(), GUEST_MEM_SIZE);
      add(form + "only first", e.encode_rm_mem(), GUEST_MEM_SIZE - n, -1, 1);
      add(form + "second faults", e.encode_rm_mem(), GUEST_MEM_SIZE - n, 14, 2);
      add(form + "partial first", e.encode_rm_mem(), GUEST_MEM_SIZE - n + 1, 14, 1);
      e.z = true;
      add(form + "zero", e.encode_rm_mem(), DATA_ADDR, -1, 0xAAAAAAAA);
      if (n > 2) {
        add(form + "broadcast", e.encode_rm_bcast(), DATA_ADDR, -1, 0x55555555);
        add(form + "broadcast masked", e.encode_rm_bcast(), GUEST_MEM_SIZE);
        add(form + "broadcast last", e.encode_rm_bcast(), GUEST_MEM_SIZE - n, -1, 2);
        add(form + "broadcast crosses", e.encode_rm_bcast(), GUEST_MEM_SIZE - n + 1, 14, 2);
      }
    }
  }
}

static void add_shuffle_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) {
    shuffle_forms(host_has(feature::SSSE3), host_has(feature::AVX), host_has(feature::AVX2),
                  host_has_avx512(), host_has(feature::AVX512VL), host_has(feature::AVX512BW),
                  [&](ShuffleForm f) {
      u8 op = f.prefix.back();
      ZmmVal a{}, b{};
      for (int i = 0; i < 64; i++) {
        a.set<u8>(i, i + 1);
        b.set<u8>(i, 0xa0 ^ i);
      }
      if (op == 0xf6) {
        // Each group of eight bytes has a distinct sum, starting
        // with 2040, the largest possible unsigned result.
        a = {};
        for (int i = 0; i < 64; i++) b.set<u8>(i, 255 - i / 8);
      } else if (op == 0) {
        // Bit 7 zeros the byte. Bits 6:4 are ignored, as is bit 3 for MMX.
        constexpr u8 ctrl[] = {0x0f, 0x08, 0x80, 0x70, 0x7e, 0x81, 0x77, 0xff};
        for (int i = 0; i < 64; i++) b.set<u8>(i, ctrl[i % 8]);
      } else if (op >= 8 && op <= 10) {
        // PSIGN negates the signed minimum modulo the element width.
        int bytes = 1 << (op - 8);
        for (int i = 0; i < 64 / bytes; i++) {
          u32 x = i % 4 ? 0x15263740 + i : 1u << (8 * bytes - 1);
          u32 sign = i % 4 == 1 ? 0 : i % 4 == 2 ? 1 : ~0u;
          memcpy(reinterpret_cast<u8 *>(a.q) + i * bytes, &x, bytes);
          memcpy(reinterpret_cast<u8 *>(b.q) + i * bytes, &sign, bytes);
        }
      }
      auto add = [&](std::string label, u64 addr = 0, int fault = -1, u8 order = 0x1b,
                     bool masked = false, u64 k = 0, bool zero = false, bool bcast = false) {
        auto code = f.encode(addr ? 7 : 0xc2, order);
        ArchState s;
        if (!f.imm()) s.xmm[f.legacy() ? 0 : 1] = a;
        if (!addr) s.xmm[2] = b;
        else s.rdi = addr;
        if (masked) {
          code[3] |= 1 | (zero << 7);
          s.kregs[1] = k;
          if (!zero) for (u64 &q : s.xmm[0].q) q = 0x9182736455463728;
        }
        if (bcast) code[3] |= 0x10;
        TestCase tc{std::format("{} {} {}", compat ? 32 : 64, f.name, label),
                    "Packed shuffles", code, s};
        if (addr == DATA_ADDR || addr == DATA_ADDR + 1) {
          tc.init_data.resize(65);
          memcpy(tc.init_data.data() + (addr - DATA_ADDR), b.q, 64);
        }
        tc.compat_mode = compat;
        tc.enable_paging = true;
        tc.expect_fault = fault >= 0;
        tc.expected_vector = fault;
        tests.push_back(std::move(tc));
      };
      add("register");
      if (f.imm()) add("repeat", 0, -1, 0x55);
      add("memory", DATA_ADDR);
      bool aligned = f.legacy() && !f.mmx();
      add("misaligned", DATA_ADDR + 1, aligned ? 13 : -1);
      add("last vector", GUEST_MEM_SIZE - f.bytes);
      add("unmapped", aligned ? GUEST_MEM_SIZE : GUEST_MEM_SIZE - f.bytes + 1, 14);
      if (f.mmx() && f.imm() && !compat) {
        // REX.R still selects MM0 for PSHUFW. See SDM p. 4-436.
        f.prefix.insert(f.prefix.begin(), 0x44);
        add("REX.R", DATA_ADDR);
      }
      if (!f.evex()) return;
      if (op == 0xf6) {
        add("reserved mask", GUEST_MEM_SIZE, 6, 0, true);
        return;
      }
      constexpr u64 stripes = 0xa65b98760f1e2d3c;
      add("merge", 0, -1, 0x1b, true, stripes);
      add("zero", DATA_ADDR + 1, -1, 0x1b, true, stripes, true);
      // VPORD/Q suppress inactive memory elements. VPSHUF* reads the
      // full operand even when every destination element is masked.
      bool suppress = op == 0xeb;
      add("empty mask", GUEST_MEM_SIZE, suppress ? -1 : 14, 0, true);
      if (suppress) {
        u64 edge = GUEST_MEM_SIZE - f.broadcast;
        add("first element", edge, -1, 0, true, 1);
        add("second element", edge, 14, 0, true, 2);
      }
      if (f.broadcast) {
        add("broadcast", DATA_ADDR + 1, -1, 0x1b, true, stripes, false, true);
        add("broadcast end", GUEST_MEM_SIZE - f.broadcast, -1, 0, false, 0, false, true);
        add("broadcast empty", GUEST_MEM_SIZE, suppress ? -1 : 14, 0, true, 0, false, true);
      }
    });
  }
}

void add_avx_int_tests(std::vector<TestCase> &tests) {
  add_shuffle_tests(tests);
  add_packed_arithmetic_tests(tests);
  add_ptest_tests(tests);
  add_horizontal_int_tests(tests);
  add_packed_select_tests(tests);
  add_pmul_tests(tests);
  std::string cat;

  // Helper: fill ZMM with byte pattern
  auto fill_bytes = [](ZmmVal &v, u8 start) {
    for (int i = 0; i < 64; i++) ((u8 *)v.q)[i] = start + i;
  };

  // Helper: fill ZMM with word pattern
  auto fill_words = [](ZmmVal &v, u16 start, u16 step) {
    for (int i = 0; i < 32; i++) v.set<u16>(i, start + i * step);
  };

  // Helper: fill ZMM with dword pattern
  auto fill_dwords = [](ZmmVal &v, u32 start, u32 step) {
    for (int i = 0; i < 16; i++) v.set<u32>(i, start + i * step);
  };

  // Helper: fill ZMM with qword pattern
  auto fill_qwords = [](ZmmVal &v, u64 start, u64 step) {
    for (int i = 0; i < 8; i++) v.q[i] = start + i * step;
  };

  auto zmm_to_data = [](const ZmmVal &v) {
    std::vector<u8> d(64);
    memcpy(d.data(), v.q, 64);
    return d;
  };

  // Generic binary int test: reg-reg + reg-mem + writemask
  auto add_int_binary = [&](const char *name, int mm, int pp, bool W, u8 opcode,
                             ArchState s, u32 kmask, u32 xmm_inputs = 0x6) {
    Evex e;
    e.mm = mm; e.pp = pp; e.W = W; e.opcode = opcode;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    add_evex_rr_tests(tests, cat, name, e, s, xmm_inputs, kmask);

    // reg-mem
    ArchState sm = s;
    sm.rdi = DATA_ADDR;
    add_evex_rm_tests(tests, cat, name, e, sm, 0x2, zmm_to_data(s.xmm[2]), kmask);
  };

  // VEX misaligned memory helpers (VEX computational → align=no)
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
  auto vex_bin = [](int pp, u8 op, bool L) {
    Vex v; v.mm = 1; v.pp = pp; v.W = false; v.opcode = op;
    v.reg = 0; v.vvvv = 1; v.L = L;
    return v.encode_rm_mem();
  };
  auto vex38_bin = [](int pp, u8 op, bool L) {
    Vex v; v.mm = 2; v.pp = pp; v.W = false; v.opcode = op;
    v.reg = 0; v.vvvv = 1; v.L = L;
    return v.encode_rm_mem();
  };
  auto vex38_un = [](int pp, u8 op, bool L) {
    Vex v; v.mm = 2; v.pp = pp; v.W = false; v.opcode = op;
    v.reg = 0; v.vvvv = 0; v.L = L;
    return v.encode_rm_mem();
  };

  // =====================================================================
  cat = "AVX int";
  // =====================================================================
  {
    // --- VPADD/VPSUB byte/word ---
    // VPADDB: 66 0F FC, WIG   VPADDW: 66 0F FD, WIG
    // VPSUBB: 66 0F F8, WIG   VPSUBW: 66 0F F9, WIG
    {
      ArchState s;
      fill_bytes(s.xmm[1], 0);
      fill_bytes(s.xmm[2], 64);
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

      add_int_binary("VPADDB", 1, 1, false, 0xFC, s, 0xAAAAAAAA);
      add_vok("VPADDB xmm,[rdi] misaligned", vex_bin(1, 0xFC, false), {1});
      add_int_binary("VPSUBB", 1, 1, false, 0xF8, s, 0xAAAAAAAA);
      add_vok("VPSUBB xmm,[rdi] misaligned", vex_bin(1, 0xF8, false), {1});
    }
    {
      ArchState s;
      fill_words(s.xmm[1], 100, 100);
      fill_words(s.xmm[2], 200, 200);
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

      add_int_binary("VPADDW", 1, 1, false, 0xFD, s, 0x55555555);
      add_vok("VPADDW xmm,[rdi] misaligned", vex_bin(1, 0xFD, false), {1});
      add_int_binary("VPSUBW", 1, 1, false, 0xF9, s, 0x55555555);
      add_vok("VPSUBW xmm,[rdi] misaligned", vex_bin(1, 0xF9, false), {1});
    }

    // --- VPADD/VPSUB dword/qword ---
    // VPADDD: 66 0F FE, W0    VPADDQ: 66 0F D4, W1
    // VPSUBD: 66 0F FA, W0    VPSUBQ: 66 0F FB, W1
    {
      ArchState s;
      fill_dwords(s.xmm[1], 0x10000000, 0x10000000);
      fill_dwords(s.xmm[2], 0x01000000, 0x01000000);
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

      add_int_binary("VPADDD", 1, 1, false, 0xFE, s, 0xAAAA);
      add_vok("VPADDD xmm,[rdi] misaligned", vex_bin(1, 0xFE, false), {1});
      add_int_binary("VPSUBD", 1, 1, false, 0xFA, s, 0xAAAA);
      add_vok("VPSUBD xmm,[rdi] misaligned", vex_bin(1, 0xFA, false), {1});
    }
    {
      ArchState s;
      fill_qwords(s.xmm[1], 0x100000000ULL, 0x100000000ULL);
      fill_qwords(s.xmm[2], 0x200000000ULL, 0x200000000ULL);
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

      add_int_binary("VPADDQ", 1, 1, true, 0xD4, s, 0x55);
      add_vok("VPADDQ xmm,[rdi] misaligned", vex_bin(1, 0xD4, false), {1});
      add_int_binary("VPSUBQ", 1, 1, true, 0xFB, s, 0x55);
      add_vok("VPSUBQ xmm,[rdi] misaligned", vex_bin(1, 0xFB, false), {1});
    }

    // The first addend from memory fits at the end of the page, the
    // second does not. A broadcast reads one element for any active lane.
    {
      Evex e; e.pp = 1; e.LL = 2; e.vvvv = 1;
      e.opcode = 0xFC;
      add_evex_page_tests(tests, cat, "VPADDB", e, GUEST_MEM_SIZE - 1, 1, 2);
      e.opcode = 0xFD;
      add_evex_page_tests(tests, cat, "VPADDW", e, GUEST_MEM_SIZE - 2, 1, 2);
      e.opcode = 0xFE;
      add_evex_page_tests(tests, cat, "VPADDD", e, GUEST_MEM_SIZE - 4, 1, 2);
      e.b = true;
      add_evex_page_tests(tests, cat, "VPADDD zmm {1toN}", e, GUEST_MEM_SIZE, 0x10000, 0x8000);
      e.opcode = 0xD4; e.W = true; e.b = false;
      add_evex_page_tests(tests, cat, "VPADDQ", e, GUEST_MEM_SIZE - 8, 1, 2);
    }

    // VPSHUFB shuffles within each 128-bit lane, with one mask bit per byte.
    {
      ArchState s;
      fill_bytes(s.xmm[1], 1);
      fill_bytes(s.xmm[2], 3);
      add_int_binary("VPSHUFB", 2, 1, false, 0x00, s, 0xAAAAAAAA);
      // Even with only the first byte selected, the rest of the
      // memory operand can fault.
      Evex e; e.mm = 2; e.pp = 1; e.opcode = 0x00; e.LL = 2; e.vvvv = 1; e.aaa = 1;
      TestCase tc = {"VPSHUFB zmm0{k1},zmm1,[rdi] crosses page", cat, e.encode_rm_mem()};
      tc.initial.rdi = GUEST_MEM_SIZE - 1;
      tc.initial.kregs[1] = 1;
      tc.enable_paging = true;
      tc.expect_fault = true;
      tc.expected_vector = 14;
      tests.push_back(std::move(tc));
    }

    // --- Saturating add/sub ---
    // VPADDSB: 66 0F EC, WIG   VPADDSW: 66 0F ED, WIG
    // VPSUBSB: 66 0F E8, WIG   VPSUBSW: 66 0F E9, WIG
    // VPADDUSB: 66 0F DC, WIG  VPADDUSW: 66 0F DD, WIG
    // VPSUBUSB: 66 0F D8, WIG  VPSUBUSW: 66 0F D9, WIG
    {
      ArchState s;
      // Test saturation: values near boundaries
      for (int i = 0; i < 64; i++) ((u8 *)s.xmm[1].q)[i] = 120 + (i % 16);  // near 127
      for (int i = 0; i < 64; i++) ((u8 *)s.xmm[2].q)[i] = 10 + (i % 8);
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

      add_int_binary("VPADDSB",  1, 1, false, 0xEC, s, 0xAAAAAAAA);
      add_vok("VPADDSB xmm,[rdi] misaligned", vex_bin(1, 0xEC, false), {1});
      add_int_binary("VPSUBSB",  1, 1, false, 0xE8, s, 0xAAAAAAAA);
      add_vok("VPSUBSB xmm,[rdi] misaligned", vex_bin(1, 0xE8, false), {1});
      add_int_binary("VPADDUSB", 1, 1, false, 0xDC, s, 0xAAAAAAAA);
      add_vok("VPADDUSB xmm,[rdi] misaligned", vex_bin(1, 0xDC, false), {1});
      add_int_binary("VPSUBUSB", 1, 1, false, 0xD8, s, 0xAAAAAAAA);
      add_vok("VPSUBUSB xmm,[rdi] misaligned", vex_bin(1, 0xD8, false), {1});
    }
    {
      ArchState s;
      for (int i = 0; i < 32; i++) s.xmm[1].set<u16>(i, 32000 + i * 100);
      for (int i = 0; i < 32; i++) s.xmm[2].set<u16>(i, 1000 + i * 50);
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

      add_int_binary("VPADDSW",  1, 1, false, 0xED, s, 0x55555555);
      add_vok("VPADDSW xmm,[rdi] misaligned", vex_bin(1, 0xED, false), {1});
      add_int_binary("VPSUBSW",  1, 1, false, 0xE9, s, 0x55555555);
      add_vok("VPSUBSW xmm,[rdi] misaligned", vex_bin(1, 0xE9, false), {1});
      add_int_binary("VPADDUSW", 1, 1, false, 0xDD, s, 0x55555555);
      add_vok("VPADDUSW xmm,[rdi] misaligned", vex_bin(1, 0xDD, false), {1});
      add_int_binary("VPSUBUSW", 1, 1, false, 0xD9, s, 0x55555555);
      add_vok("VPSUBUSW xmm,[rdi] misaligned", vex_bin(1, 0xD9, false), {1});
    }

    // --- Average ---
    // VPAVGB: 66 0F E0, WIG   VPAVGW: 66 0F E3, WIG
    {
      ArchState s;
      fill_bytes(s.xmm[1], 10);
      fill_bytes(s.xmm[2], 20);
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

      add_int_binary("VPAVGB", 1, 1, false, 0xE0, s, 0xAAAAAAAA);
      add_vok("VPAVGB xmm,[rdi] misaligned", vex_bin(1, 0xE0, false), {1});
    }
    {
      ArchState s;
      fill_words(s.xmm[1], 1000, 100);
      fill_words(s.xmm[2], 2000, 200);
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

      add_int_binary("VPAVGW", 1, 1, false, 0xE3, s, 0x55555555);
      add_vok("VPAVGW xmm,[rdi] misaligned", vex_bin(1, 0xE3, false), {1});
    }

    // --- Multiply ---
    // VPMULLW:  66 0F D5, WIG (word * word → low word)
    // VPMULHW:  66 0F E5, WIG (signed word * word → high word)
    // VPMULHUW: 66 0F E4, WIG (unsigned word * word → high word)
    // VPMULHRSW: 66 0F38 0B, WIG (signed word multiply, round, high)
    // VPMULLD:  66 0F38 40, W0 (dword * dword → low dword)
    // VPMULLQ:  66 0F38 40, W1 (qword * qword → low qword)
    // VPMULUDQ: 66 0F F4, W1 (unsigned dword → qword)
    // VPMULDQ:  66 0F38 28, W1 (signed dword → qword)
    {
      ArchState s;
      fill_words(s.xmm[1], 100, 7);
      fill_words(s.xmm[2], 200, 11);
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

      add_int_binary("VPMULLW",   1, 1, false, 0xD5, s, 0x55555555);
      add_vok("VPMULLW xmm,[rdi] misaligned", vex_bin(1, 0xD5, false), {1});
      add_int_binary("VPMULHW",   1, 1, false, 0xE5, s, 0x55555555);
      add_vok("VPMULHW xmm,[rdi] misaligned", vex_bin(1, 0xE5, false), {1});
      add_int_binary("VPMULHUW",  1, 1, false, 0xE4, s, 0x55555555);
      add_vok("VPMULHUW xmm,[rdi] misaligned", vex_bin(1, 0xE4, false), {1});
      add_int_binary("VPMULHRSW", 2, 1, false, 0x0B, s, 0x55555555);  // 0F38 map
      add_vok("VPMULHRSW xmm,[rdi] misaligned", vex38_bin(1, 0x0B, false), {1});
    }
    {
      ArchState s;
      fill_dwords(s.xmm[1], 100, 7);
      fill_dwords(s.xmm[2], 200, 11);
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

      add_int_binary("VPMULLD",  2, 1, false, 0x40, s, 0xAAAA);       // 0F38 map
      add_vok("VPMULLD xmm,[rdi] misaligned", vex38_bin(1, 0x40, false), {1});
    }
    {
      ArchState s;
      fill_qwords(s.xmm[1], 100, 7);
      fill_qwords(s.xmm[2], 200, 11);
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

      add_int_binary("VPMULLQ",  2, 1, true, 0x40, s, 0x55);          // 0F38 W1
      add_int_binary("VPMULUDQ", 1, 1, true, 0xF4, s, 0x55);
      add_vok("VPMULUDQ xmm,[rdi] misaligned", vex_bin(1, 0xF4, false), {1});
      add_int_binary("VPMULDQ",  2, 1, true, 0x28, s, 0x55);          // 0F38 W1
      add_vok("VPMULDQ xmm,[rdi] misaligned", vex38_bin(1, 0x28, false), {1});
    }

    // --- MADD ---
    // E4NF.nb. A complete first pair is insufficient, even with only
    // bit 0 of the writemask set. An empty mask still needs the source.
    for (bool wd : {false, true}) for (int ll = 0; ll < 3; ++ll) {
      int bytes = 16 << ll;
      Evex e{.mm = wd ? 1 : 2, .pp = 1, .LL = ll, .aaa = 1, .z = true,
             .vvvv = 1, .opcode = u8(wd ? 0xF5 : 0x04)};
      for (bool compat : {false, true}) for (int mapped : {bytes, bytes - 1, wd ? 4 : 2, 0}) {
        TestCase tc{std::format("{} VPMADD{} VL{} mapped={}", compat ? 32 : 64,
                                wd ? "WD" : "UBSW", 8 * bytes, mapped),
                    "VPMADD pages", e.encode_rm_mem()};
        tc.compat_mode = compat;
        tc.enable_paging = true;
        tc.initial.rdi = GUEST_MEM_SIZE - mapped;
        tc.initial.kregs[1] = mapped ? 1 : 0;
        fill_bytes(tc.initial.xmm[1], 0x71);
        tc.expect_fault = mapped < bytes;
        if (tc.expect_fault) tc.expected_vector = 14;
        tests.push_back(std::move(tc));
      }
    }

    // VPMADDWD:  66 0F F5, WIG (pairs of words → dwords)
    // VPMADDUBSW: 66 0F38 04, WIG (unsigned*signed byte pairs → words with sat)
    {
      ArchState s;
      fill_words(s.xmm[1], 10, 3);
      fill_words(s.xmm[2], 20, 5);
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

      add_int_binary("VPMADDWD", 1, 1, false, 0xF5, s, 0xAAAA);
      add_vok("VPMADDWD xmm,[rdi] misaligned", vex_bin(1, 0xF5, false), {1});
    }
    {
      ArchState s;
      fill_bytes(s.xmm[1], 1);
      fill_bytes(s.xmm[2], 2);
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

      add_int_binary("VPMADDUBSW", 2, 1, false, 0x04, s, 0x55555555); // 0F38 map
      add_vok("VPMADDUBSW xmm,[rdi] misaligned", vex38_bin(1, 0x04, false), {1});
    }

    // --- VPSADBW: 66 0F F6, WIG ---
    {
      ArchState s;
      fill_bytes(s.xmm[1], 10);
      fill_bytes(s.xmm[2], 20);
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

      add_int_binary("VPSADBW", 1, 1, false, 0xF6, s, 0);  // no writemask for BW
      add_vok("VPSADBW xmm,[rdi] misaligned", vex_bin(1, 0xF6, false), {1});
    }
  }

  // =====================================================================
  cat = "AVX int";
  // =====================================================================
  {
    // VPANDD: 66 0F DB, W0    VPANDQ: 66 0F DB, W1
    // VPORD:  66 0F EB, W0    VPORQ:  66 0F EB, W1
    // VPXORD: 66 0F EF, W0    VPXORQ: 66 0F EF, W1
    // VPANDND: 66 0F DF, W0   VPANDNQ: 66 0F DF, W1
    ArchState sd;
    fill_dwords(sd.xmm[1], 0xFF00FF00, 1);
    fill_dwords(sd.xmm[2], 0x0F0F0F0F, 0);
    for (int i = 0; i < 8; i++) sd.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    add_int_binary("VPANDD",  1, 1, false, 0xDB, sd, 0xAAAA);
    add_vok("VPAND xmm,[rdi] misaligned", vex_bin(1, 0xDB, false), {1});
    add_int_binary("VPORD",   1, 1, false, 0xEB, sd, 0xAAAA);
    add_vok("VPOR xmm,[rdi] misaligned", vex_bin(1, 0xEB, false), {1});
    add_int_binary("VPXORD",  1, 1, false, 0xEF, sd, 0xAAAA);
    add_vok("VPXOR xmm,[rdi] misaligned", vex_bin(1, 0xEF, false), {1});
    add_int_binary("VPANDND", 1, 1, false, 0xDF, sd, 0xAAAA);
    add_vok("VPANDN xmm,[rdi] misaligned", vex_bin(1, 0xDF, false), {1});

    ArchState sq;
    fill_qwords(sq.xmm[1], 0xFF00FF00FF00FF00ULL, 1);
    fill_qwords(sq.xmm[2], 0x0F0F0F0F0F0F0F0FULL, 0);
    for (int i = 0; i < 8; i++) sq.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    add_int_binary("VPANDQ",  1, 1, true, 0xDB, sq, 0x55);
    add_int_binary("VPORQ",   1, 1, true, 0xEB, sq, 0x55);
    add_int_binary("VPXORQ",  1, 1, true, 0xEF, sq, 0x55);
    add_int_binary("VPANDNQ", 1, 1, true, 0xDF, sq, 0x55);
  }

  // =====================================================================
  cat = "AVX int";
  // =====================================================================
  {
    // VPMINSB: 66 0F38 38, WIG   VPMINUB: 66 0F DA, WIG
    // VPMAXSB: 66 0F38 3C, WIG   VPMAXUB: 66 0F DE, WIG
    {
      ArchState s;
      for (int i = 0; i < 64; i++) ((u8 *)s.xmm[1].q)[i] = i * 3;
      for (int i = 0; i < 64; i++) ((u8 *)s.xmm[2].q)[i] = 100 + i;
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

      add_int_binary("VPMINSB", 2, 1, false, 0x38, s, 0xAAAAAAAA);
      add_vok("VPMINSB xmm,[rdi] misaligned", vex38_bin(1, 0x38, false), {1});
      add_int_binary("VPMAXSB", 2, 1, false, 0x3C, s, 0xAAAAAAAA);
      add_vok("VPMAXSB xmm,[rdi] misaligned", vex38_bin(1, 0x3C, false), {1});
      add_int_binary("VPMINUB", 1, 1, false, 0xDA, s, 0xAAAAAAAA);
      add_vok("VPMINUB xmm,[rdi] misaligned", vex_bin(1, 0xDA, false), {1});
      add_int_binary("VPMAXUB", 1, 1, false, 0xDE, s, 0xAAAAAAAA);
      add_vok("VPMAXUB xmm,[rdi] misaligned", vex_bin(1, 0xDE, false), {1});
    }

    // VPMINSW: 66 0F EA, WIG   VPMINUW: 66 0F38 3A, WIG
    // VPMAXSW: 66 0F EE, WIG   VPMAXUW: 66 0F38 3E, WIG
    {
      ArchState s;
      fill_words(s.xmm[1], 100, 50);
      fill_words(s.xmm[2], 1000, 30);
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

      add_int_binary("VPMINSW", 1, 1, false, 0xEA, s, 0x55555555);
      add_vok("VPMINSW xmm,[rdi] misaligned", vex_bin(1, 0xEA, false), {1});
      add_int_binary("VPMAXSW", 1, 1, false, 0xEE, s, 0x55555555);
      add_vok("VPMAXSW xmm,[rdi] misaligned", vex_bin(1, 0xEE, false), {1});
      add_int_binary("VPMINUW", 2, 1, false, 0x3A, s, 0x55555555);
      add_vok("VPMINUW xmm,[rdi] misaligned", vex38_bin(1, 0x3A, false), {1});
      add_int_binary("VPMAXUW", 2, 1, false, 0x3E, s, 0x55555555);
      add_vok("VPMAXUW xmm,[rdi] misaligned", vex38_bin(1, 0x3E, false), {1});
    }

    // VPMINSD: 66 0F38 39, W0   VPMINUD: 66 0F38 3B, W0
    // VPMAXSD: 66 0F38 3D, W0   VPMAXUD: 66 0F38 3F, W0
    {
      ArchState s;
      fill_dwords(s.xmm[1], 100, 1000);
      fill_dwords(s.xmm[2], 8000, 500);
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

      add_int_binary("VPMINSD", 2, 1, false, 0x39, s, 0xAAAA);
      add_vok("VPMINSD xmm,[rdi] misaligned", vex38_bin(1, 0x39, false), {1});
      add_int_binary("VPMAXSD", 2, 1, false, 0x3D, s, 0xAAAA);
      add_vok("VPMAXSD xmm,[rdi] misaligned", vex38_bin(1, 0x3D, false), {1});
      add_int_binary("VPMINUD", 2, 1, false, 0x3B, s, 0xAAAA);
      add_vok("VPMINUD xmm,[rdi] misaligned", vex38_bin(1, 0x3B, false), {1});
      add_int_binary("VPMAXUD", 2, 1, false, 0x3F, s, 0xAAAA);
      add_vok("VPMAXUD xmm,[rdi] misaligned", vex38_bin(1, 0x3F, false), {1});
    }

    // VPMINSQ: 66 0F38 39, W1   VPMINUQ: 66 0F38 3B, W1
    // VPMAXSQ: 66 0F38 3D, W1   VPMAXUQ: 66 0F38 3F, W1
    {
      ArchState s;
      fill_qwords(s.xmm[1], 100, 1000);
      fill_qwords(s.xmm[2], 4000, 500);
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

      add_int_binary("VPMINSQ", 2, 1, true, 0x39, s, 0x55);
      add_int_binary("VPMAXSQ", 2, 1, true, 0x3D, s, 0x55);
      add_int_binary("VPMINUQ", 2, 1, true, 0x3B, s, 0x55);
      add_int_binary("VPMAXUQ", 2, 1, true, 0x3F, s, 0x55);
    }
  }

  // =====================================================================
  cat = "AVX int";
  // =====================================================================
  {
    // VPABSB: 66 0F38 1C, WIG   (unary: vvvv must be 1111)
    // VPABSW: 66 0F38 1D, WIG
    // VPABSD: 66 0F38 1E, W0
    // VPABSQ: 66 0F38 1F, W1
    auto add_unary = [&](const char *name, int bytes, bool W, u8 opcode,
                         ArchState s, u32 kmask) {
      Evex e; e.mm = 2; e.pp = 1; e.W = W; e.opcode = opcode; e.rm = 1;
      add_evex_rr_tests(tests, cat, name, e, s, 0x2, kmask);
      e.LL = 2;
      add_evex_page_tests(tests, cat, name, e, GUEST_MEM_SIZE - bytes, 1, 2);
    };

    {
      ArchState s;
      // Mix of positive and negative values
      for (int i = 0; i < 64; i++) ((int8_t *)s.xmm[1].q)[i] = -64 + i;
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;
      add_unary("VPABSB", 1, false, 0x1C, s, 0xAAAAAAAA);
      add_vok("VPABSB xmm,[rdi] misaligned", vex38_un(1, 0x1C, false));
    }
    {
      ArchState s;
      for (int i = 0; i < 32; i++) s.xmm[1].set<int16_t>(i, -16000 + i * 1000);
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;
      add_unary("VPABSW", 2, false, 0x1D, s, 0x55555555);
      add_vok("VPABSW xmm,[rdi] misaligned", vex38_un(1, 0x1D, false));
    }
    {
      ArchState s;
      for (int i = 0; i < 16; i++) s.xmm[1].set<int32_t>(i, -8000 + i * 1000);
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;
      add_unary("VPABSD", 4, false, 0x1E, s, 0xAAAA);
      add_vok("VPABSD xmm,[rdi] misaligned", vex38_un(1, 0x1E, false));
    }
    {
      ArchState s;
      for (int i = 0; i < 8; i++) s.xmm[1].q[i] = (u64)((int64_t)(-4000) + i * 1000);
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;
      add_unary("VPABSQ", 8, true, 0x1F, s, 0x55);
    }

    // VPOPCNTB: 66 0F38 54, W0  VPOPCNTW: 66 0F38 54, W1
    // VPOPCNTD: 66 0F38 55, W0  VPOPCNTQ: 66 0F38 55, W1
    {
      ArchState s;
      fill_bytes(s.xmm[1], 0);
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

      add_unary("VPOPCNTB", 1, false, 0x54, s, 0xAAAAAAAA);
      add_unary("VPOPCNTW", 2, true,  0x54, s, 0x55555555);
    }
    {
      ArchState s;
      fill_dwords(s.xmm[1], 0, 0x11111111);
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

      add_unary("VPOPCNTD", 4, false, 0x55, s, 0xAAAA);
      add_unary("VPOPCNTQ", 8, true,  0x55, s, 0x55);
    }

    // VPLZCNTD: 66 0F38 44, W0  VPLZCNTQ: 66 0F38 44, W1
    {
      ArchState s;
      fill_dwords(s.xmm[1], 1, 0x100);
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;
      add_unary("VPLZCNTD", 4, false, 0x44, s, 0xAAAA);
    }
    {
      ArchState s;
      fill_qwords(s.xmm[1], 1, 0x10000);
      for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;
      add_unary("VPLZCNTQ", 8, true, 0x44, s, 0x55);
    }
  }
}
