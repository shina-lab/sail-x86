// Basic tests for system-level emulator.
// Tests that the emulator can execute simple instructions with
// physical memory backed by the PhysicalMemory manager.

#include <vector>
#include "sail_x86_model.h"
#include "x86-helpers.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <xmmintrin.h>

static void init_model(x86::Model &model, u64 ram_size = 4 * 1024 * 1024) {
  model.model_init();
  model.zinitializze_registers(UNIT);
  enable_all_features(model);

  // Use system_mode=false for these tests since no IDT is set up.
  // Faults return to C++ directly rather than going through IDT delivery.
  model.zsystem_mode = false;
  model.zcur_mode = x86::zLongMode;
  model.zcur_cpl = 0;
  // Flat usable segments, as a test that leaves 64-bit mode needs them.
  for (int i = 0; i < 6; i++) {
    model.zSegCache.data[i].zseg_limit = 0xFFFFFFFF;
    model.zSegCache.data[i].zseg_present = 1;
    model.zSegCache.data[i].zseg_s = 1;
    model.zSegCache.data[i].zseg_type = i == x86::SEG_CS ? 0xB : 0x3;
    model.zSegCache.data[i].zseg_g = 1;
  }
  model.zSegCache.data[x86::SEG_CS].zseg_l = 1;

  // CR0: PE + ET + NE + WP + PG
  model.zCR0 = (1UL << 0) | (1UL << 4) | (1UL << 5) | (1UL << 16) | (1UL << 31);
  // CR4: PAE + OSFXSR
  model.zCR4 = (1UL << 5) | (1UL << 9);
  // EFER: SCE + LME + LMA + NXE
  model.zEFER = (1UL << 0) | (1UL << 8) | (1UL << 10) | (1UL << 11);

  assert(model.phys_mem.init(ram_size));

  // Set up identity-mapped page tables using 2MB pages
  // PML4 at 0x1000, PDPT at 0x2000, PD at 0x3000
  model.phys_mem.write64(0x1000, 0x2000 | 0x07);  // PML4[0] -> PDPT (user: the leaves decide)
  model.phys_mem.write64(0x2000, 0x3000 | 0x07);  // PDPT[0] -> PD
  for (u64 j = 0; j < 512; j++) {
    u64 phys = j << 21;
    if (phys >= ram_size) break;
    model.phys_mem.write64(0x3000 + j * 8, phys | 0x83);  // 2MB page
  }
  model.zCR3 = 0x1000;

  // Zero GPRs
  for (int i = 0; i < 16; i++)
    model.zGPR.data[i] = 0;
  model.zGPR.data[4] = 0x80000; // RSP

  model.zGDTR_base = 0;
  model.zGDTR_limit = 0;
  model.zIDTR_base = 0;
  model.zIDTR_limit = 0;
  model.zKERNEL_GS_BASE = 0;
}

// Run result codes (replacing the old zExecutionResult kind enum)
enum RunResult { RUN_OK = 0, RUN_HALTED = 1, RUN_FAULTED = 2 };

// Run code loaded at code_addr until HLT or fault.
static int run_code(x86::Model &model, u64 code_addr, const u8 *code, size_t len,
                    u64 max_insns = 1000) {
  model.phys_mem.write_bytes(code_addr, code, len);
  model.zRIP = code_addr;

  u64 count = 0;
  while (count < max_insns) {
    model.zstep(UNIT);
    if (model.zfault_pending) return RUN_FAULTED;
    if (model.zsystem_state == x86::zSysHalted) return RUN_HALTED;
    count++;
  }
  return RUN_OK;
}

static int tests_passed = 0;
static int tests_failed = 0;

#define TEST(name) \
  static void test_##name(); \
  static void run_test_##name() { \
    printf("  %-50s", #name); \
    auto before = tests_failed; \
    test_##name(); \
    if (tests_failed != before) return; \
    printf("PASS\n"); \
    tests_passed++; \
  } \
  static void test_##name()

#define ASSERT_EQ(a, b) do { \
  auto _a = (a); auto _b = (b); \
  if (_a != _b) { \
    printf("FAIL\n    %s:%d: %s == 0x%lx, expected 0x%lx\n", \
           __FILE__, __LINE__, #a, (u64)_a, (u64)_b); \
    tests_failed++; \
    return; \
  } \
} while(0)

// =========================================================================
// Tests
// =========================================================================

TEST(div64_unsigned_dividend_and_overflow) {
  // SDM Vol.2A, DIV: divide the unsigned RDX:RAX by r/m64, and
  // raise #DE without committing registers when the quotient won't fit.
  // The first case exposed signed-i128 division in sail-llvm while
  // Alpine/OpenSSL was verifying the live CD's APK index signature.
  struct Case { u64 high, low, divisor; };
  const Case cases[] = {
    {0xafe1f3ed928c2ab1ULL, 0x08d23fba8f3254e1ULL, 0xb0a526350a0b27eaULL},
    {0xfffffffffffffffeULL, 0xffffffffffffffffULL, 0xffffffffffffffffULL},
    {0x8000000000000000ULL, 0, 0xffffffffffffffffULL},
    {0, 0xffffffffffffffffULL, 1},
    {1, 0, 3},
    {0xffffffffffffffffULL, 0xffffffffffffffffULL, 1},
    {0xffffffffffffffffULL, 0xffffffffffffffffULL, 0xffffffffffffffffULL},
    {0x7fffffffffffffffULL, 0, 1},
    {1, 0, 0},
  };
  for (const auto &c : cases) {
    x86::Model model;
    init_model(model);
    const u8 code[] = {0x48, 0xf7, 0xf1}; // div rcx
    model.phys_mem.write_bytes(0x10000, code, sizeof(code));
    model.zRIP = 0x10000;
    model.zGPR.data[0] = c.low;
    model.zGPR.data[1] = c.divisor;
    model.zGPR.data[2] = c.high;
    model.zstep(UNIT);
    if (c.divisor == 0 || c.high >= c.divisor) {
      ASSERT_EQ(model.zfault_pending, true);
      ASSERT_EQ(model.zfault_vector, 0);
      ASSERT_EQ(model.zRIP, 0x10000);
      ASSERT_EQ(model.zGPR.data[0], c.low);
      ASSERT_EQ(model.zGPR.data[2], c.high);
    } else {
      const unsigned __int128 dividend =
          (static_cast<unsigned __int128>(c.high) << 64) | c.low;
      ASSERT_EQ(model.zfault_pending, false);
      ASSERT_EQ(model.zRIP, 0x10003);
      ASSERT_EQ(model.zGPR.data[0], u64(dividend / c.divisor));
      ASSERT_EQ(model.zGPR.data[2], u64(dividend % c.divisor));
    }
    ASSERT_EQ(model.zGPR.data[1], c.divisor);
    model.model_fini();
  }
}

TEST(vbe_lazy_framebuffer) {
  BochsVBE vbe;
  auto set = [&](u16 reg, u16 value) {
    vbe.write(0x1ce, reg);
    vbe.write(0x1cf, value);
  };
  auto base = vbe.lfb_base;
  ASSERT_EQ(vbe.read_mem(base), 0);
  ASSERT_EQ(vbe.vram.empty(), true);
  // An LFB write before enabling graphics survives a no-clear mode set.
  vbe.write_mem(base, 0x12);
  ASSERT_EQ(vbe.read_mem(base + BochsVBE::VRAM_SIZE - 1), 0);
  set(1, 1);
  set(2, 1);
  set(3, 32);
  set(4, 0x81);
  ASSERT_EQ(vbe.read_mem(0xa0000), 0x12);
  set(4, 0);
  set(4, 1);
  ASSERT_EQ(vbe.read_mem(base), 0);
  // Enabling a fresh device must also provide zeroed scanout storage.
  vbe = BochsVBE{};
  set(1, 1);
  set(2, 1);
  set(3, 32);
  set(4, 0x81);
  ASSERT_EQ(vbe.rgb(nullptr, 0xff) == std::vector<u8>(3), true);
}

TEST(phys_mem_read_write) {
  PhysicalMemory mem;
  assert(mem.init(4096));

  mem.write8(0, 0x42);
  ASSERT_EQ(mem.read8(0), 0x42);

  mem.write16(16, 0xBEEF);
  ASSERT_EQ(mem.read16(16), 0xBEEF);

  mem.write32(32, 0xDEADBEEF);
  ASSERT_EQ(mem.read32(32), 0xDEADBEEF);

  mem.write64(64, 0x123456789ABCDEF0ULL);
  ASSERT_EQ(mem.read64(64), 0x123456789ABCDEF0ULL);

  // Out-of-range reads return 0xFF...
  ASSERT_EQ(mem.read8(5000), 0xFF);
  ASSERT_EQ(mem.read16(5000), 0xFFFF);
  ASSERT_EQ(mem.read32(5000), 0xFFFFFFFF);
  ASSERT_EQ(mem.read64(5000), 0xFFFFFFFFFFFFFFFFULL);
}

TEST(phys_mem_bulk) {
  PhysicalMemory mem;
  assert(mem.init(4096));

  u8 data[] = {1, 2, 3, 4, 5, 6, 7, 8};
  mem.write_bytes(100, data, sizeof(data));

  u8 out[8] = {};
  mem.read_bytes(100, out, sizeof(out));
  ASSERT_EQ(memcmp(data, out, 8), 0);
}

TEST(sse_exception_status) {
  x86::Model model;
  init_model(model);
  // Seed a different rounding mode and status on the host. The guest's
  // divide must preserve both, including the host's clear ZE bit.
  const u32 saved = _mm_getcsr();
  _mm_setcsr(0x5F90);
  const u64 one = 0x3FF0000000000000;
  const u64 inf = model.z__f64_div(one, 0);
  const u32 after = _mm_getcsr();
  _mm_setcsr(saved);
  ASSERT_EQ(after, 0x5F90);
  ASSERT_EQ(inf, 0x7FF0000000000000ULL);

  // A previous external evaluation must not leak into an exact ADD.
  const u64 a[8] = {one};
  const u64 b[8] = {};
  x86::bytes_to_bits(&model.zZMM.data[0], reinterpret_cast<const u8 *>(a), sizeof(a), 512);
  x86::bytes_to_bits(&model.zZMM.data[1], reinterpret_cast<const u8 *>(b), sizeof(b), 512);
  const u8 add[] = {0xF2, 0x0F, 0x58, 0xC1};
  const u8 div[] = {0xF2, 0x0F, 0x5E, 0xC1};
  model.z__ldmxcsr(0x1F82);
  ASSERT_EQ(run_code(model, 0x100000, add, sizeof(add), 1), RUN_OK);
  ASSERT_EQ(model.z__stmxcsr(UNIT), 0x1F82);
  ASSERT_EQ(run_code(model, 0x100000, div, sizeof(div), 1), RUN_OK);
  ASSERT_EQ(model.z__stmxcsr(UNIT), 0x1F86);
  model.model_fini();
}

TEST(reciprocal_status) {
  x86::Model model;
  init_model(model);
  model.z__ldmxcsr(0x6008);
  model.z__put_fp_flags(2);
  const u32 saved = _mm_getcsr();
  _mm_setcsr(0x3F90);
  const u64 tiny = model.z__f32_rcp(0xFF000000);
  const u64 neg_zero = model.z__f32_rsqrt(0x80000001);
  const u32 after_sse = _mm_getcsr();
  // Enable DAZ and FTZ only on the host for the EVEX forms.
  _mm_setcsr(0xBFD0);
  const u64 subnormal = model.z__f64_rcp14(0x7FE0000000000000);
  const u64 normal = model.z__f32_rsqrt14(0x00200000);
  const u32 after = _mm_getcsr();
  _mm_setcsr(saved);
  ASSERT_EQ(after_sse, 0x3F90);
  ASSERT_EQ(after, 0xBFD0);
  ASSERT_EQ(tiny, 0x80000000);
  ASSERT_EQ(neg_zero, 0xFF800000);
  ASSERT_EQ(subnormal, 0x0008000000000000ULL);
  ASSERT_EQ(normal, 0x5F800000);
  ASSERT_EQ(model.z__stmxcsr(UNIT), 0x6008);
  ASSERT_EQ(model.z__take_fp_flags(UNIT), 2);
  model.model_fini();
}

// Neither test host implements AVX512ER. Exercise every form both with
// the feature disabled and with it enabled independently of AVX512VL.
TEST(avx512er) {
  x86::Model m;
  init_model(m);
  m.zCR4 |= (1ULL << 18) | (1ULL << 10);
  m.zXCR0 = 0xE7;
  m.zhas_avx512vl = false;
  m.zGPR.data[7] = 0x400000; // unmapped
  auto put = [&](int reg, u64 x) {
    const u64 data[8] = {x, 0x1234, 0x5678};
    x86::bytes_to_bits(&m.zZMM.data[reg], reinterpret_cast<const u8 *>(data), 64, 512);
  };
  put(1, 0x1234567800000000);
  struct Case { u8 op; bool w; u64 input, expected; u32 flags; };
  const Case cases[] = {
    {0xC8, false, 0x43000000, 0x7F800000, 8}, // exp2(128)
    {0xC8, true, 0xC090000000000000, 0, 0}, // exp2(-1024) flushes
    {0xCA, false, 0x80000001, 0xFF800000, 4}, // -denormal
    {0xCA, true, 0xFFE0000000000000, 0x8000000000000000, 0}, // -2^1023
    {0xCB, false, 0x7F801234, 0x7FC01234, 1}, // SNaN
    {0xCB, true, 0x4000000000000000, 0x3FE0000000000000, 0},
    {0xCC, false, 0xBF800000, 0xFFC00000, 1}, // -1
    {0xCC, true, 0x8000000000000001, 0xFFF0000000000000, 4},
    {0xCD, false, 0x40800000, 0x3F000000, 0},
    {0xCD, true, 0xFFF0000000000000, 0xFFF8000000000000, 1}, // -infinity
  };
  for (auto c : cases) {
    const bool scalar = c.op & 1;
    u8 code[] = {0x62, 0xF2, u8((scalar ? 0x75 : 0x7D) | (c.w << 7)),
                 u8(scalar ? 0x09 : 0x49), c.op, 0x07}; // [rdi]
    auto run = [&] { return run_code(m, 0x100000, code, sizeof(code), 1); };
    m.z__ldmxcsr(0x1F80);
    m.zhas_avx512er = false;
    m.zKREG.data[1] = 0;
    ASSERT_EQ(run(), RUN_FAULTED);
    ASSERT_EQ(m.zfault_vector, 6);
    m.zhas_avx512er = true;
    ASSERT_EQ(run(), RUN_OK);
    ASSERT_EQ(m.z__stmxcsr(UNIT), 0x1F80);
    m.zKREG.data[1] = 1;
    ASSERT_EQ(run(), RUN_FAULTED);
    ASSERT_EQ(m.zfault_vector, 14);

    code[5] = 0xC2; // zmm2 or xmm2
    put(2, c.input);
    put(0, 0);
    ASSERT_EQ(run(), RUN_OK);
    u64 out[8];
    x86::bits_to_bytes(m.zZMM.data[0], reinterpret_cast<u8 *>(out), 64);
    ASSERT_EQ(out[0], c.expected | (scalar && !c.w ? 0x1234567800000000 : 0));
    ASSERT_EQ(out[1], 0x1234);
    ASSERT_EQ(out[2], scalar ? 0 : 0x5678);
    ASSERT_EQ(m.z__stmxcsr(UNIT), 0x1F80 | c.flags);
    if (c.flags) {
      m.z__ldmxcsr(0x1F80 & ~(c.flags << 7));
      put(0, 42);
      ASSERT_EQ(run(), RUN_FAULTED);
      ASSERT_EQ(m.zfault_vector, 19);
      x86::bits_to_bytes(m.zZMM.data[0], reinterpret_cast<u8 *>(out), 64);
      ASSERT_EQ(out[0], 42);
      code[3] = 0x19; // SAE
      m.z__ldmxcsr(0x20);
      ASSERT_EQ(run(), RUN_OK);
      ASSERT_EQ(m.z__stmxcsr(UNIT), 0x20);
    }
  }
  // Only the first float is mapped. The masked vector load and the
  // broadcast can both consume that element without reading beyond it.
  m.zGPR.data[7] = 0x3FFFFC;
  m.phys_mem.write32(0x3FFFFC, 0x40000000);
  for (bool broadcast : {false, true}) {
    const u8 code[] = {0x62, 0xF2, 0x7D, u8(broadcast ? 0xD9 : 0xC9), 0xCA, 0x07};
    m.zKREG.data[1] = broadcast ? 3 : 1;
    m.z__ldmxcsr(0x1F80);
    ASSERT_EQ(run_code(m, 0x100000, code, sizeof(code), 1), RUN_OK);
    u64 out[8];
    x86::bits_to_bytes(m.zZMM.data[0], reinterpret_cast<u8 *>(out), 64);
    ASSERT_EQ(out[0], broadcast ? 0x3F0000003F000000ULL : 0x3F000000);
    ASSERT_EQ(m.z__stmxcsr(UNIT), 0x1F80);
  }
  m.model_fini();
}

// Keep direct value and feature checks on hosts without AVX-512 FP16.
// The scalar arithmetic forms copy bits 127:16 from the first source.
TEST(fp16_extrema_moves) {
  x86::Model m;
  init_model(m);
  m.zCR4 |= (1ULL << 18) | (1ULL << 10);
  m.zXCR0 = 0xE7;
  m.zKREG.data[1] = 1;
  auto put = [&](int reg, u32 low) {
    const u32 x[16] = {low, 1, 2, 3, 4};
    x86::bytes_to_bits(&m.zZMM.data[reg], reinterpret_cast<const u8 *>(x), 64, 512);
  };
  auto check = [&](const u8 *code, u32 expected, u32 flags, int words, bool needs_vl) {
    m.z__ldmxcsr(0x9FC4); // DAZ and FTZ do not apply to these half operations.
    put(0, 0xABCD4589);
    m.zhas_avx512_fp16 = false;
    ASSERT_EQ(run_code(m, 0x100000, code, 6, 1), RUN_FAULTED);
    ASSERT_EQ(m.zfault_vector, 6);
    m.zhas_avx512_fp16 = true;
    m.zhas_avx512vl = false;
    if (needs_vl) {
      ASSERT_EQ(run_code(m, 0x100000, code, 6, 1), RUN_FAULTED);
      ASSERT_EQ(m.zfault_vector, 6);
      m.zhas_avx512vl = true;
    }
    ASSERT_EQ(run_code(m, 0x100000, code, 6, 1), RUN_OK);
    u32 out[16];
    x86::bits_to_bytes(m.zZMM.data[0], reinterpret_cast<u8 *>(out), 64);
    ASSERT_EQ(out[0], expected);
    for (int i = 1; i < 16; i++) ASSERT_EQ(out[i], i < words && i <= 4 ? i : 0);
    ASSERT_EQ(m.z__stmxcsr(UNIT), 0x9FC4 | flags);
  };
  for (u8 op : {0x5D, 0x5F, 0x59}) for (bool scalar : {false, true}) {
    for (int ll : {0, 1, 2}) {
      if (scalar && ll) continue;
      const u8 code[] = {0x62, 0xF5, u8(scalar ? 0x76 : 0x74), u8(9 | (ll << 5)), op, 0xC2};
      auto pair = [&](u16 a, u16 b, u16 result, u32 flags = 0) {
        put(1, 0x12340000 | a);
        put(2, b);
        check(code, (scalar ? 0x12340000 : 0xABCD0000) | result, flags,
              4 << ll, !scalar && ll < 2);
      };
      if (op == 0x59) {
        pair(0x0400, 0x3800, 0x0200); // exact subnormal
        pair(0x8000, 0x3C00, 0x8000);
        pair(1, 0x3C00, 1, 2);
      } else {
        pair(0x3C00, 0xBC00, op == 0x5D ? 0xBC00 : 0x3C00);
        pair(0, 0x8000, 0x8000);
        pair(0x8000, 0, 0);
        pair(0x7E01, 0x3C00, 0x3C00, 1);
        pair(0x3C00, 0x7C22, 0x7C22, 1); // second SNaN stays signaling
      }
    }
  }
  // With a register source, EVEX.b suppresses the invalid exception
  // from lane 0. Lane 1 still uses its own source word.
  m.zKREG.data[1] = 3;
  put(1, 0x38003C00);
  put(2, 0x3C007C21);
  for (u8 op : {0x5D, 0x5F}) {
    const u8 sae[] = {0x62, 0xF5, 0x74, 0x19, op, 0xC2};
    check(sae, op == 0x5D ? 0x38007C21 : 0x3C007C21, 0, 16, false);
  }
  m.zKREG.data[1] = 1;
  put(1, 0x12343C00);
  put(2, 0xABCD7C22);
  for (bool store : {false, true}) {
    const u8 sh[] = {0x62, 0xF5, 0x76, 9, u8(store ? 0x11 : 0x10), u8(store ? 0xD0 : 0xC2)};
    check(sh, 0x12347C22, 0, 4, false);
    for (u8 p1 : {0x7D, 0xFD}) {
      const u8 word[] = {0x62, 0xF5, p1, 8, u8(store ? 0x7E : 0x6E), u8(store ? 0xD0 : 0xC2)};
      m.zGPR.data[0] = ~0ULL;
      m.zGPR.data[2] = 0xFFFF7C11;
      check(word, store ? 0xABCD4589 : 0x7C11, 0, store ? 16 : 0, false);
      ASSERT_EQ(m.zGPR.data[0], store ? 0x7C22 : ~0ULL);
    }
  }
  m.model_fini();
}

TEST(fp16_reciprocal_status) {
  x86::Model model;
  init_model(model);
  model.z__ldmxcsr(0x8048);
  model.z__put_fp_flags(2);
  const u32 saved = _mm_getcsr();
  _mm_setcsr(0x3F90);
  const u64 overflow = model.z__f16_rcp(0x0100);
  const u64 inf = model.z__f16_rcp(0);
  const u64 invalid = model.z__f16_rsqrt(0x8001);
  const u64 finite = model.z__f16_rsqrt(0x0100);
  const u32 after = _mm_getcsr();
  _mm_setcsr(saved);
  ASSERT_EQ(after, 0x3F90);
  ASSERT_EQ(overflow, 0x7C00);
  ASSERT_EQ(inf, 0x7C00);
  ASSERT_EQ(invalid, 0xFE00);
  ASSERT_EQ(finite, 0x5C00);
  ASSERT_EQ(model.z__stmxcsr(UNIT), 0x8048);
  ASSERT_EQ(model.z__take_fp_flags(UNIT), 2);
  model.model_fini();
}

// Evaluate the error against the mathematical function, independently
// of which allowed approximation the host chooses. A product of three
// finite binary16 values has at most 33 significant bits in binary64.
TEST(fp16_reciprocal_error) {
  x86::Model model;
  init_model(model);
  auto magnitude = [](unsigned x) {
    int e = x >> 10;
    return std::ldexp(double((x & 1023) + (e ? 1024 : 0)), e ? e - 25 : -24);
  };
  constexpr double bound = 0x1p-11 + 0x1p-14;
  auto valid = [&](unsigned input, unsigned result, bool root) {
    unsigned x = input & 0x7FFF, sign = input & 0x8000;
    if (x > 0x7C00) return result == (input | 0x0200); // quiet NaN
    if (x == 0) return result == (sign | 0x7C00);
    if (root && sign) return result == 0xFE00;
    if (x == 0x7C00) return result == sign;
    if (!root && x <= 0x0100) return result == (sign | 0x7C00);
    unsigned y = result & 0x7FFF;
    if ((result & 0x8000) != sign || !y || y >= 0x7C00) return false;
    double a = magnitude(x), b = magnitude(y);
    if (root) {
      // Square the positive bounds to avoid a rounded square root.
      double p = a * b * b;
      return (1 - bound) * (1 - bound) < p && p < (1 + bound) * (1 + bound);
    }
    // The model rounds subnormal reciprocals to nearest. Half a unit
    // there is 2^-25. Some inputs have no representable result within
    // the relative bound (SDM Vol. 2C pp. 5-682 and 5-684).
    if (a > 0x1p14) return std::abs(1 - a * b) <= a * 0x1p-25;
    return std::abs(1 - a * b) < bound;
  };
  for (u32 csr : {0x1F80, 0xE048}) {
    model.z__ldmxcsr(csr);
    model.z__put_fp_flags(2);
    for (unsigned i = 0; i < 65536; ++i) for (bool root : {false, true}) {
      unsigned r = root ? model.z__f16_rsqrt(i) : model.z__f16_rcp(i);
      if (!valid(i, r, root)) {
        printf("FAIL\n    %s input=%04x result=%04x mxcsr=%04x\n",
               root ? "rsqrt" : "rcp", i, r, csr);
        model.model_fini();
        ++tests_failed;
        return;
      }
    }
    ASSERT_EQ(model.z__stmxcsr(UNIT), csr);
    ASSERT_EQ(model.z__take_fp_flags(UNIT), 2);
  }
  model.model_fini();
}

TEST(bf16_dot_product_status) {
  x86::Model model;
  init_model(model);
  model.z__ldmxcsr(0x6008);
  model.z__put_fp_flags(2);
  const u32 saved = _mm_getcsr();
  _mm_setcsr(0x3F90);
  const u64 result = model.z__vdpbf16ps_elem(0xFF000000, 0x7F000000, 0x40000000);
  const u32 after = _mm_getcsr();
  _mm_setcsr(saved);
  ASSERT_EQ(after, 0x3F90);
  ASSERT_EQ(result, 0x7F000000);
  ASSERT_EQ(model.z__stmxcsr(UNIT), 0x6008);
  ASSERT_EQ(model.z__take_fp_flags(UNIT), 2);
  model.model_fini();
}

TEST(simd_compare_host_daz) {
  x86::Model model;
  init_model(model);
  // The smallest positive subnormal is greater than zero unless the
  // guest requests DAZ. Give the host the opposite setting in each run.
  const u64 a[8] = {1}, b[8] = {};
  x86::bytes_to_bits(&model.zZMM.data[0], reinterpret_cast<const u8 *>(a), sizeof(a), 512);
  x86::bytes_to_bits(&model.zZMM.data[1], reinterpret_cast<const u8 *>(b), sizeof(b), 512);
  const u8 ucomisd[] = {0x66, 0x0F, 0x2E, 0xC1};
  for (int offset : {0, 1}) { // UCOMISD, UCOMISS
    for (bool daz : {false, true}) {
      model.z__ldmxcsr(daz ? 0x1FC0 : 0x1F80);
      const u32 saved = _mm_getcsr();
      const u32 host = daz ? 0x1F80 : 0x1FC0;
      _mm_setcsr(host);
      const int result = run_code(model, 0x100000, ucomisd + offset, sizeof(ucomisd) - offset, 1);
      const u32 after = _mm_getcsr();
      _mm_setcsr(saved);
      ASSERT_EQ(result, RUN_OK);
      ASSERT_EQ(after, host);
      ASSERT_EQ(model.zZF, daz);
      ASSERT_EQ(model.zCF, 0);
      ASSERT_EQ(model.zPF, 0);
      ASSERT_EQ(model.z__stmxcsr(UNIT), daz ? 0x1FC0 : 0x1F82);
    }
  }
  model.model_fini();
}

// Check feature and state gates before a deliberately unmapped source.
// Keep a positive control for every encoding so a bad prefix cannot
// accidentally satisfy the expected #UD.
TEST(packed_multiply_controls) {
  x86::Model m;
  init_model(m);
  m.zCR4 |= 1ULL << 18; // OSXSAVE
  m.zXCR0 = 0xE7;
  m.zGPR.data[7] = 0x400000;
  enum Kind { MMX, SSE, VEX, EVEX };
  struct Case { Kind kind; std::initializer_list<u8> code; bool *feature; };
  const Case cases[] = {
    {MMX,  {0x0F,0x38,0x0B,7}, &m.zhas_ssse3},           // PMULHRSW
    {SSE,  {0x66,0x0F,0x38,0x0B,7}, &m.zhas_ssse3},
    {SSE,  {0x66,0x0F,0x38,0x28,7}, &m.zhas_sse4_1},     // PMULDQ
    {SSE,  {0x66,0x0F,0x38,0x40,7}, &m.zhas_sse4_1},     // PMULLD
    {VEX,  {0xC5,0xF5,0xE5,7}, nullptr},                 // VPMULHW
    {EVEX, {0x62,0xF1,0x75,0x48,0xE4,7}, &m.zhas_avx512bw}, // VPMULHUW
    {EVEX, {0x62,0xF1,0x75,0x08,0xD5,7}, &m.zhas_avx512vl}, // VPMULLW
    {EVEX, {0x62,0xF1,0xF5,0x48,0xF4,7}, &m.zhas_avx512f},  // VPMULUDQ
    {EVEX, {0x62,0xF2,0xF5,0x48,0x40,7}, &m.zhas_avx512dq}, // VPMULLQ
  };
  for (auto &t : cases) {
    auto vector = [&] {
      return run_code(m, 0x100000, t.code.begin(), t.code.size(), 1) == RUN_FAULTED
          ? int(m.zfault_vector) : -1;
    };
    ASSERT_EQ(vector(), 14);
    m.zCR0 |= 8;
    ASSERT_EQ(vector(), 7);
    m.zCR0 &= ~8ULL;
    if (t.feature) {
      *t.feature = false;
      ASSERT_EQ(vector(), 6);
      *t.feature = true;
    }
    if (t.kind == MMX || t.kind == SSE) {
      m.zCR4 &= ~(1ULL << 9); // Only the XMM form requires OSFXSR.
      ASSERT_EQ(vector(), t.kind == MMX ? 14 : 6);
      m.zCR4 |= 1ULL << 9;
      m.zCR0 |= 4;
      ASSERT_EQ(vector(), 6);
      m.zCR0 &= ~4ULL;
    } else {
      m.zXCR0 = t.kind == EVEX ? 7 : 3;
      ASSERT_EQ(vector(), 6);
      m.zXCR0 = 0xE7;
    }
  }
  m.model_fini();
}

// SDM Vol. 2C pp. 5-433–434. Most AVX-512 hosts lack VP2INTERSECT.
// Exercise both encodings of each mask pair even on those hosts.
TEST(vp2intersect) {
  x86::Model m;
  init_model(m);
  m.zCR4 |= 1ULL << 18;
  m.zXCR0 = 0xe7;
  for (int width : {4, 8}) for (int ll = 0; ll <= 2; ll++) {
    const int vl = 16 << ll, n = vl / width;
    u8 a[64]{}, b[64]{};
    for (int i = 0; i < n; i++) {
      // Duplicate matches in a, one match in b. For qwords only
      // the high halves distinguish the values.
      a[width * i + width - 1] = i == n - 1 ? 1 : i + 1;
      b[width * i + width - 1] = i == 0 ? 1 : 0xff;
    }
    x86::bytes_to_bits(&m.zZMM.data[1], a, 64, 512);
    x86::bytes_to_bits(&m.zZMM.data[2], b, 64, 512);
    for (int reg = 0; reg < 8; reg++) for (int kind : {0, 1, 2}) {
      bool mem = kind != 0, bcst = kind == 2;
      int bytes = bcst ? width : vl;
      u8 code[] = {0x62, 0xf2, u8(width == 8 ? 0xf7 : 0x77),
                   u8(8 | (ll << 5) | (bcst ? 0x10 : 0)), 0x68,
                   u8((reg << 3) | (mem ? 0x47 : 0xc2)), 1};
      // [rdi + disp8 * tuple size], ending exactly at a page boundary.
      m.zGPR.data[7] = 0x400000 - 2 * bytes;
      m.phys_mem.write_bytes(0x400000 - bytes, b, bytes);
      for (int i = 0; i < 8; i++) m.zKREG.data[i] = ~u64(i);
      ASSERT_EQ(run_code(m, 0x100000, code, sizeof(code) - !mem, 1), RUN_OK);
      u64 even = 1 | (1ULL << (n - 1)), odd = bcst ? (1ULL << n) - 1 : 1;
      for (int i = 0; i < 8; i++) {
        u64 expected = i == (reg & ~1) ? even : i == (reg | 1) ? odd : ~u64(i);
        ASSERT_EQ(m.zKREG.data[i], expected);
      }
      if (!mem) continue;
      m.zGPR.data[7]++;
      for (int i = 0; i < 8; i++) m.zKREG.data[i] = ~u64(i);
      ASSERT_EQ(run_code(m, 0x100000, code, sizeof(code), 1), RUN_FAULTED);
      ASSERT_EQ(m.zfault_vector, 14);
      for (int i = 0; i < 8; i++) ASSERT_EQ(m.zKREG.data[i], ~u64(i));
    }
  }
  for (u8 control : {0x49, 0xc8, 0x48}) {
    m.zhas_avx512_vp2intersect = control != 0x48;
    u8 code[] = {0x62, 0xf2, 0x77, control, 0x68, 0xc2};
    ASSERT_EQ(run_code(m, 0x100000, code, sizeof(code), 1), RUN_FAULTED);
    ASSERT_EQ(m.zfault_vector, 6);
  }
}

TEST(simd_unmasked_exceptions) {
  x86::Model model;
  init_model(model);
  // Lane 0 divides by zero, lane 1 computes 1/3. The pre-computation
  // fault suppresses the second lane's precision flag. Retry without
  // clearing ZE to check that a sticky flag cannot hide a new fault.
  const u32 a[16] = {0x3F800000, 0x3F800000, 0, 0, 0x12345678};
  const u32 b[16] = {0, 0x40400000, 0x3F800000, 0x3F800000};
  x86::bytes_to_bits(&model.zZMM.data[0], reinterpret_cast<const u8 *>(a), sizeof(a), 512);
  x86::bytes_to_bits(&model.zZMM.data[1], reinterpret_cast<const u8 *>(b), sizeof(b), 512);
  const u8 divps[] = {0x0F, 0x5E, 0xC1};
  model.z__ldmxcsr(0x1D82);
  for (bool os : {false, true}) {
    if (os) model.zCR4 |= 1ULL << 10;
    ASSERT_EQ(run_code(model, 0x100000, divps, sizeof(divps), 1), RUN_FAULTED);
    ASSERT_EQ(model.zfault_vector, os ? 19 : 6);
    ASSERT_EQ(model.zRIP, 0x100000);
    ASSERT_EQ(model.z__stmxcsr(UNIT), 0x1D86);
    u32 result[16];
    x86::bits_to_bytes(model.zZMM.data[0], reinterpret_cast<u8 *>(result), sizeof(result));
    ASSERT_EQ(memcmp(result, a, sizeof(a)), 0);
  }
  // With divide-by-zero masked the post-computation exception is visible.
  model.z__ldmxcsr(0x0F80);
  ASSERT_EQ(run_code(model, 0x100000, divps, sizeof(divps), 1), RUN_FAULTED);
  ASSERT_EQ(model.zfault_vector, 19);
  ASSERT_EQ(model.z__stmxcsr(UNIT), 0x0FA4);
  model.model_fini();
}

TEST(fp16_conversion_status) {
  x86::Model model;
  init_model(model);
  model.zCR4 |= 1ULL << 18;  // OSXSAVE
  model.zXCR0 = 0xE7;

  // VCVTPH2UDQ xmm0{k1}, xmm1. Negative one is out of range, while
  // negative one quarter rounds to zero. Only enabled lanes count.
  const u16 input[32] = {0xBC00, 0xB400, 0x3C00};
  x86::bytes_to_bits(&model.zZMM.data[1], reinterpret_cast<const u8 *>(input), sizeof(input), 512);
  const u8 cvt[] = {0x62, 0xF5, 0x7C, 0x09, 0x79, 0xC1};
  model.z__ldmxcsr(0x1F84);
  for (u32 mask : {4, 2, 1}) {
    model.zKREG.data[1] = mask;
    ASSERT_EQ(run_code(model, 0x100000, cvt, sizeof(cvt), 1), RUN_OK);
    ASSERT_EQ(model.z__stmxcsr(UNIT), mask == 4 ? 0x1F84 : mask == 2 ? 0x1FA4 : 0x1FA5);
  }
  u32 result[16];
  x86::bits_to_bytes(model.zZMM.data[0], reinterpret_cast<u8 *>(result), sizeof(result));
  ASSERT_EQ(result[0], 0xFFFFFFFFu);
  ASSERT_EQ(result[1], 0u);
  ASSERT_EQ(result[2], 1u);

  // VCVTSS2SH xmm0, xmm1, xmm2, {ru-sae} rounds a midpoint upward
  // without raising precision or changing MXCSR.RC.
  const u32 midpoint[16] = {0x3F801000};
  x86::bytes_to_bits(&model.zZMM.data[2], reinterpret_cast<const u8 *>(midpoint), sizeof(midpoint), 512);
  const u8 er[] = {0x62, 0xF5, 0x74, 0x58, 0x1D, 0xC2};
  model.z__ldmxcsr(0x1F80);
  ASSERT_EQ(run_code(model, 0x100000, er, sizeof(er), 1), RUN_OK);
  ASSERT_EQ(model.z__stmxcsr(UNIT), 0x1F80);
  x86::bits_to_bytes(model.zZMM.data[0], reinterpret_cast<u8 *>(result), sizeof(result));
  ASSERT_EQ(result[0] & 0xFFFF, 0x3C01);

  // VCVTSI2SH xmm0, xmm1, rax overflows, including at INT64_MIN.
  const u8 from_int[] = {0x62, 0xF5, 0xF6, 0x08, 0x2A, 0xC0};
  model.zGPR.data[0] = 1ULL << 63;
  ASSERT_EQ(run_code(model, 0x100000, from_int, sizeof(from_int), 1), RUN_OK);
  ASSERT_EQ(model.z__stmxcsr(UNIT), 0x1FA8);

  // VCVTPS2PH with underflow unmasked. Both CPUs report DE and UE
  // on a denormal input. Zen 4 sets PE only if normalization leaves
  // more than eleven significant bits. Check both profiles on any host.
  const u8 narrow[] = {0xC4, 0xE3, 0x79, 0x1D, 0xC8, 0};
  model.zCR4 |= 1ULL << 10;
  for (auto vendor : {x86::zVendor_Intel, x86::zVendor_AMD}) {
    model.zvendor = vendor;
    for (u32 bits : {0x00400000, 0x00400800, 0x00800000}) {
      const u32 src[16] = {bits};
      x86::bytes_to_bits(&model.zZMM.data[1], reinterpret_cast<const u8 *>(src), sizeof(src), 512);
      model.z__ldmxcsr(0x1780);
      ASSERT_EQ(run_code(model, 0x100000, narrow, sizeof(narrow), 1), RUN_FAULTED);
      ASSERT_EQ(model.zfault_vector, 19);
      u32 expected = bits == 0x00800000 ? 0x1790 : 0x17B2;
      if (bits == 0x00400000 && vendor == x86::zVendor_AMD) expected = 0x1792;
      ASSERT_EQ(model.z__stmxcsr(UNIT), expected);
    }
  }
  model.model_fini();
}

// APM Vol. 2 Tables 8-7 and 8-9. Zen 4 checks both m128 and m256
// against a 16-byte boundary, including a fully masked EVEX insert.
TEST(vinsert_alignment) {
  x86::Model m;
  init_model(m);
  m.phys_mem.write64(0x1000, 0x2007); // user mappings
  m.phys_mem.write64(0x2000, 0x3007);
  m.phys_mem.write64(0x3000, 0x87);
  m.phys_mem.write64(0x3008, 0x200087);
  m.zCR4 |= 1ULL << 18;
  m.zXCR0 = 0xe7;
  m.zKREG.data[1] = 0;
  const u64 am = 1ULL << 18;
  const u8 initial[64] = {0xaa};
  auto check = [&](std::vector<u8> code) {
    auto run = [&](u64 addr) {
      m.zGPR.data[7] = addr;
      return run_code(m, 0x100000, code.data(), code.size(), 1) == RUN_FAULTED
             ? int(m.zfault_vector) : -1;
    };
    m.zvendor = x86::zVendor_AMD;
    m.zcur_cpl = 3;
    m.zCR0 |= am;
    m.zAC_flag = 1;
    m.zCR2 = 0x1234;
    x86::bytes_to_bits(&m.zZMM.data[0], initial, 64, 512);
    ASSERT_EQ(run(0x200008), 17);
    ASSERT_EQ(m.zfault_error_code, 0);
    ASSERT_EQ(m.zRIP, 0x100000);
    u8 out[64];
    x86::bits_to_bytes(m.zZMM.data[0], out, 64);
    ASSERT_EQ(memcmp(out, initial, 64), 0);
    ASSERT_EQ(run(0x3fffff), 17); // only the first byte is mapped
    m.zKREG.data[1] = 0xffff;
    ASSERT_EQ(run(0x400001), 17); // first byte unmapped
    m.zKREG.data[1] = 0;
    ASSERT_EQ(run(0x0100000000000001), 13);
    ASSERT_EQ(m.zCR2, 0x1234);
    ASSERT_EQ(run(0x400000), 14);
    ASSERT_EQ(m.zCR2, 0x400000);
    ASSERT_EQ(run(0x200010), -1);
    m.zAC_flag = 0;
    ASSERT_EQ(run(0x200001), -1);
    ASSERT_EQ(run(0x3fffff), 14);
    m.zAC_flag = 1;
    m.zCR0 &= ~am;
    ASSERT_EQ(run(0x200001), -1);
    m.zCR0 |= am;
    m.zcur_cpl = 0;
    ASSERT_EQ(run(0x200001), -1);
    m.zcur_cpl = 3;
    m.zvendor = x86::zVendor_Intel;
    ASSERT_EQ(run(0x200001), -1);
    ASSERT_EQ(run(0x3fffff), 14);
  };
  for (u8 op : {0x18, 0x38}) {
    check({0xc4,0xe3,0x75,op,0x07,1});
    for (u8 p1 : {0x75, 0xf5}) {
      check({0x62,0xf3,p1,0xa9,op,0x07,1});
      check({0x62,0xf3,p1,0xc9,op,0x07,1});
      check({0x62,0xf3,p1,0xc9,u8(op+2),0x07,1});
    }
  }
  // Use the linear address, including FS.base. A register operand
  // ignores both the segment override and the misaligned pointer.
  m.zvendor = x86::zVendor_AMD;
  m.zSegCache.data[x86::SEG_FS].zseg_base = 1;
  u8 fs[] = {0x64,0xc4,0xe3,0x75,0x18,0x07,1};
  m.zGPR.data[7] = 0x20000f;
  ASSERT_EQ(run_code(m, 0x100000, fs, sizeof(fs), 1), RUN_OK);
  m.zGPR.data[7] = 0x200010;
  ASSERT_EQ(run_code(m, 0x100000, fs, sizeof(fs), 1), RUN_FAULTED);
  ASSERT_EQ(m.zfault_vector, 17);
  fs[5] = 0xc2;
  ASSERT_EQ(run_code(m, 0x100000, fs, sizeof(fs), 1), RUN_OK);
  m.model_fini();
}

// An ordinary page fault leaves the faulting element selected.
// Restart with the failed page mapped and a sentinel at the first
// destination so that replay of a completed store is observable.
TEST(scatter_restart) {
  x86::Model m;
  init_model(m);
  m.zCR4 |= (1ULL << 18) | (1ULL << 10);
  m.zXCR0 = 0xe7;
  m.zGPR.data[7] = 0x1fff00;
  u32 data[16];
  for (int i = 0; i < 16; i++) data[i] = 0x7f800001 + i;
  x86::bytes_to_bits(&m.zZMM.data[1], reinterpret_cast<const u8 *>(data), 64, 512);
  for (u8 op : {0xa0, 0xa1, 0xa2, 0xa3}) for (bool w : {false, true}) {
    for (int ll : {0, 1, 2}) {
      int n = (16 << ll) / (w || (op & 1) ? 8 : 4);
      int i = n - 1;
      u32 indices[16] = {};
      indices[(op & 1) ? 2 * i : i] = 0x100;
      x86::bytes_to_bits(&m.zZMM.data[2], reinterpret_cast<const u8 *>(indices), 64, 512);
      m.zKREG.data[1] = (1ULL << i) | 1;
      m.phys_mem.write64(0x1fff00, 0);
      m.phys_mem.write64(0x200000, 0);
      m.phys_mem.write64(0x3008, 0);
      m.z__tlb_flush(UNIT);
      const u8 code[] = {0x62,0xf2,u8(w ? 0xfd : 0x7d),u8(9 | ll << 5),op,0x0c,0x17};
      ASSERT_EQ(run_code(m, 0x100000, code, sizeof(code), 1), RUN_FAULTED);
      ASSERT_EQ(m.zfault_vector, 14);
      ASSERT_EQ(m.zCR2, 0x200000);
      ASSERT_EQ(m.zRIP, 0x100000);
      ASSERT_EQ(m.zKREG.data[1], 1ULL << i);
      ASSERT_EQ(m.phys_mem.read64(0x1fff00), w ? (u64(data[1]) << 32) | data[0] : data[0]);
      ASSERT_EQ(m.phys_mem.read64(0x200000), 0);

      m.phys_mem.write64(0x1fff00, 0x12345678);
      m.phys_mem.write64(0x3008, 0x200083);
      m.z__tlb_flush(UNIT);
      ASSERT_EQ(run_code(m, m.zRIP, code, sizeof(code), 1), RUN_OK);
      ASSERT_EQ(m.zRIP, 0x100000 + sizeof(code));
      ASSERT_EQ(m.zKREG.data[1], 0);
      ASSERT_EQ(m.phys_mem.read64(0x1fff00), 0x12345678);
      ASSERT_EQ(m.phys_mem.read64(0x200000), w ? (u64(data[2 * i + 1]) << 32) | data[2 * i] : data[i]);
    }
  }
  m.model_fini();
}

// The AVX512PF prefetch hints need a VSIB address and a nonzero
// opmask selector. Both gather (/1,/2) and scatter (/5,/6) can skip
// every prefetch and leave k1 intact.
TEST(scatter_prefetch) {
  x86::Model m;
  init_model(m);
  m.zCR4 |= (1ULL << 18) | (1ULL << 10);
  m.zXCR0 = 0xe7;
  const u8 indices[64] = {};
  x86::bytes_to_bits(&m.zZMM.data[2], indices, 64, 512);
  for (u8 op : {0xc6, 0xc7}) for (u8 reg : {1, 2, 5, 6}) for (bool w : {false, true}) {
    m.zKREG.data[1] = 0xf0a5;
    m.zGPR.data[7] = 0x400000; // unmapped
    m.zCR2 = 0x1234;
    auto run = [&](u8 p2, u8 rm) {
      const u8 code[] = {0x62,0xf2,u8(w ? 0xfd : 0x7d),p2,op,u8((reg << 3) | rm),0x17};
      return run_code(m, 0x100000, code, sizeof(code), 1) == RUN_FAULTED
             ? int(m.zfault_vector) : -1;
    };
    m.zhas_avx512pf = false;
    ASSERT_EQ(run(0x49, 4), 6);
    m.zhas_avx512pf = true;
    ASSERT_EQ(run(0x49, 4), -1);
    ASSERT_EQ(m.zRIP, 0x100007);
    ASSERT_EQ(m.zKREG.data[1], 0xf0a5);
    ASSERT_EQ(m.zCR2, 0x1234);
    ASSERT_EQ(run(0x48, 4), 6); // k0
    ASSERT_EQ(run(0x49, 7), 6); // no SIB
    ASSERT_EQ(run(0x29, 4), 6); // VL=256
  }
  m.model_fini();
}

// The AMD test machine has no FP16. Check its modeled arithmetic
// against explicit results, including the register form of EVEX.b.
TEST(fp16_add_compare) {
  x86::Model m;
  init_model(m);
  m.zCR4 |= (1ULL << 18) | (1ULL << 10);
  m.zXCR0 = 0xE7;
  auto run = [&](std::initializer_list<u8> code) {
    return run_code(m, 0x100000, code.begin(), code.size(), 1) == RUN_FAULTED
        ? int(m.zfault_vector) : -1;
  };
  const u16 a[32] = {0x3C00, 0x4000, 0x7E12, 1};
  const u16 b[32] = {0x3C00, 0x4000, 0, 0};
  x86::bytes_to_bits(&m.zZMM.data[1], reinterpret_cast<const u8 *>(a), 64, 512);
  x86::bytes_to_bits(&m.zZMM.data[2], reinterpret_cast<const u8 *>(b), 64, 512);
  // VCMPPH k0,zmm1,zmm2,{sae},EQ_OQ. A broadcast of b[0] would
  // also make the comparison in lane 1 false. SAE suppresses DE.
  m.z__ldmxcsr(0x9EC0);
  ASSERT_EQ(run({0x62,0xF3,0x74,0x18,0xC2,0xC2,0}), -1);
  ASSERT_EQ(m.zKREG.data[0], 0xFFFFFFF3);
  ASSERT_EQ(m.z__stmxcsr(UNIT), 0x9EC0);
  // VCMPPH k0,zmm1,[rax]{1to32},EQ_OQ.
  m.zGPR.data[0] = 0x110000;
  m.phys_mem.write16(0x110000, b[0]);
  m.z__ldmxcsr(0x9FC0);
  ASSERT_EQ(run({0x62,0xF3,0x74,0x58,0xC2,0,0}), -1);
  ASSERT_EQ(m.zKREG.data[0], 1);
  ASSERT_EQ(m.z__stmxcsr(UNIT), 0x9FC2);

  // VADDPH retains the least subnormal with both DAZ and FTZ set.
  u16 out[32];
  m.z__ldmxcsr(0x9FC0);
  ASSERT_EQ(run({0x62,0xF5,0x74,0x08,0x58,0xC2}), -1);
  x86::bits_to_bytes(m.zZMM.data[0], reinterpret_cast<u8 *>(out), 64);
  ASSERT_EQ(out[0], 0x4000);
  ASSERT_EQ(out[1], 0x4400);
  ASSERT_EQ(out[2], 0x7E12);
  ASSERT_EQ(out[3], 1);
  ASSERT_EQ(m.z__stmxcsr(UNIT), 0x9FC2);

  // The scalar forms do not require AVX512VL.
  m.zhas_avx512vl = false;
  ASSERT_EQ(run({0x62,0xF5,0x74,0x08,0x58,0xC2}), 6);
  ASSERT_EQ(run({0x62,0xF3,0x74,0x28,0xC2,0xC2,0}), 6);
  ASSERT_EQ(run({0x62,0xF5,0x76,0x08,0x58,0xC2}), -1);
  x86::bits_to_bytes(m.zZMM.data[0], reinterpret_cast<u8 *>(out), 64);
  ASSERT_EQ(out[0], 0x4000);
  for (int i = 1; i < 32; i++) ASSERT_EQ(out[i], i < 8 ? a[i] : 0);
  ASSERT_EQ(run({0x62,0xF3,0x76,0x08,0xC2,0xC2,0}), -1);
  ASSERT_EQ(m.zKREG.data[0], 1);
  ASSERT_EQ(run({0x62,0xF5,0x7C,0x08,0x2F,0xCA}), -1);
  ASSERT_EQ(m.zZF, 1);
  ASSERT_EQ(m.zPF, 0);
  ASSERT_EQ(m.zCF, 0);

  m.zhas_avx512_fp16 = false;
  m.zGPR.data[0] = 0x400000;
  ASSERT_EQ(run({0x62,0xF5,0x74,0x48,0x58,0}), 6);
  ASSERT_EQ(run({0x62,0xF5,0x76,0x08,0x58,0}), 6);
  ASSERT_EQ(run({0x62,0xF3,0x74,0x48,0xC2,0,0}), 6);
  ASSERT_EQ(run({0x62,0xF3,0x76,0x08,0xC2,0,0}), 6);
  ASSERT_EQ(run({0x62,0xF5,0x7C,0x08,0x2F,8}), 6);
  m.model_fini();
}

// With a = 1 + 2i and b = 3 + 4i, ab = -5 + 10i and a*conj(b) = 11 + 2i.
// The SDM opcode descriptions reverse the conjugate and normal forms.
// Check the signs directly, even on a host without FP16.
TEST(fp16_div_complex) {
  x86::Model m;
  init_model(m);
  m.zCR4 |= (1ULL << 18) | (1ULL << 10);
  m.zXCR0 = 0xE7;
  m.zKREG.data[1] = 1;
  const u32 a[16] = {0x40003C00, 1, 2, 3, 4};
  const u32 b[16] = {0x44004200};
  const u32 acc[16] = {0xC3004500, 5, 6, 7, 8}; // 5 - 3.5i
  x86::bytes_to_bits(&m.zZMM.data[1], reinterpret_cast<const u8 *>(a), 64, 512);
  x86::bytes_to_bits(&m.zZMM.data[2], reinterpret_cast<const u8 *>(b), 64, 512);
  for (u8 op : {0x5E, 0x56, 0x57, 0xD6, 0xD7}) for (bool alt : {false, true}) {
    bool div = op == 0x5E, scalar = div ? alt : op & 1;
    u8 p1 = div ? (scalar ? 0x76 : 0x74) : (alt ? 0x77 : 0x76);
    for (int ll : {0, 1, 2}) {
      if (scalar && ll) continue;
      const u8 code[] = {0x62, u8(div ? 0xF5 : 0xF6), p1, u8(9 | (ll << 5)), op, 0xC2};
      m.zhas_avx512_fp16 = false;
      ASSERT_EQ(run_code(m, 0x100000, code, sizeof(code), 1), RUN_FAULTED);
      ASSERT_EQ(m.zfault_vector, 6);
      m.zhas_avx512_fp16 = true;
      m.zhas_avx512vl = false;
      if (!scalar && ll < 2) {
        ASSERT_EQ(run_code(m, 0x100000, code, sizeof(code), 1), RUN_FAULTED);
        ASSERT_EQ(m.zfault_vector, 6);
        m.zhas_avx512vl = true;
      }
      for (int rc = 0; rc < 4; rc++) {
        const u32 control = 0x1F80 | (rc << 13);
        m.z__ldmxcsr(control);
        x86::bytes_to_bits(&m.zZMM.data[0], reinterpret_cast<const u8 *>(acc), 64, 512);
        ASSERT_EQ(run_code(m, 0x100000, code, sizeof(code), 1), RUN_OK);
        u32 out[16];
        x86::bits_to_bytes(m.zZMM.data[0], reinterpret_cast<u8 *>(out), 64);
        // 1/3 rounds to 3555h or 3556h. The other half merges or comes from src1.
        if (div) ASSERT_EQ(out[0], (scalar ? 0x40003555 : 0xC3003555) + (rc == 2));
        else if (op & 0x80) ASSERT_EQ(out[0], alt ? 0x40004980 : 0x4900C500);
        // Exact cancellation in the real part yields -0 when rounding down.
        else ASSERT_EQ(out[0], alt ? 0xBE004C00 : rc == 1 ? 0x46808000 : 0x46800000);
        ASSERT_EQ(m.z__stmxcsr(UNIT), control | (div ? 0x20 : 0));
        for (int i = 1; i < 16; i++)
          ASSERT_EQ(out[i], i >= (4 << ll) ? 0 : scalar ? a[i] : acc[i]);
      }
      m.zhas_avx512vl = true;
    }
  }
  m.model_fini();
}

// With the EVEX extension enabled a valid encoding reaches the
// unmapped operand. Only the short packed forms depend on AVX512VL.
TEST(fpclass_controls) {
  x86::Model m;
  init_model(m);
  m.zCR4 |= 1ULL << 18;
  m.zXCR0 = 0xe7;
  m.zGPR.data[7] = 0x400000;
  const u8 cpuid[] = {0x0f, 0xa2};
  for (u8 p1 : {0x7c, 0x7d, 0xfd}) {
    bool half = p1 == 0x7c;
    bool &feature = half ? m.zhas_avx512_fp16 : m.zhas_avx512dq;
    for (bool scalar : {false, true}) for (int ll : {0, 1, 2}) {
      if (scalar && ll) continue;
      const u8 code[] = {0x62, 0xf3, p1, u8(8 | (ll << 5)), u8(scalar ? 0x67 : 0x66), 0x0f, 0xff};
      auto vector = [&] {
        return run_code(m, 0x100000, code, sizeof(code), 1) == RUN_FAULTED
            ? int(m.zfault_vector) : -1;
      };
      for (bool on : {false, true}) {
        feature = on;
        m.zGPR.data[0] = 7;
        m.zGPR.data[1] = 0;
        ASSERT_EQ(run_code(m, 0x100000, cpuid, sizeof(cpuid), 1), RUN_OK);
        ASSERT_EQ((m.zGPR.data[half ? 2 : 3] >> (half ? 23 : 17)) & 1, on);
        ASSERT_EQ(vector(), on ? 14 : 6);
      }
      m.zhas_avx512vl = false;
      ASSERT_EQ(vector(), scalar || ll == 2 ? 14 : 6);
      m.zhas_avx512vl = true;
      m.zCR0 |= 8;
      ASSERT_EQ(vector(), 7);
      m.zCR0 &= ~8ULL;
    }
  }
  m.model_fini();
}

TEST(fp16_arithmetic_status) {
  x86::Model model;
  init_model(model);
  model.zCR4 |= 1ULL << 18;  // OSXSAVE
  model.zXCR0 = 0xE7;
  const u16 a[32] = {0x3C00, 0, 0x3C00};
  const u16 b[32] = {0x4000, 0, 0};
  x86::bytes_to_bits(&model.zZMM.data[1], reinterpret_cast<const u8 *>(a), sizeof(a), 512);
  x86::bytes_to_bits(&model.zZMM.data[2], reinterpret_cast<const u8 *>(b), sizeof(b), 512);

  // VDIVPH xmm0{k1}, xmm1, xmm2. Select 1/2 alone, then 0/0 and 1/0.
  const u8 div[] = {0x62, 0xF5, 0x74, 0x09, 0x5E, 0xC2};
  model.z__ldmxcsr(0x1FA0);
  model.zKREG.data[1] = 1;
  ASSERT_EQ(run_code(model, 0x100000, div, sizeof(div), 1), RUN_OK);
  ASSERT_EQ(model.z__stmxcsr(UNIT), 0x1FA0);
  model.zKREG.data[1] = 6;
  ASSERT_EQ(run_code(model, 0x100000, div, sizeof(div), 1), RUN_OK);
  ASSERT_EQ(model.z__stmxcsr(UNIT), 0x1FA5);

  // EVEX.b suppresses exceptions for VDIVPH zmm0, zmm1, zmm2, {rn-sae},
  // but broadcasts the divisor for VDIVPH zmm0, zmm1, [rax]{1to32}.
  const u8 sae[] = {0x62, 0xF5, 0x74, 0x18, 0x5E, 0xC2};
  const u8 bcast[] = {0x62, 0xF5, 0x74, 0x58, 0x5E, 0x00};
  model.z__ldmxcsr(0x1F80);
  ASSERT_EQ(run_code(model, 0x100000, sae, sizeof(sae), 1), RUN_OK);
  ASSERT_EQ(model.z__stmxcsr(UNIT), 0x1F80);
  model.zGPR.data[0] = 0x110000;
  model.phys_mem.write16(0x110000, 0);
  ASSERT_EQ(run_code(model, 0x100000, bcast, sizeof(bcast), 1), RUN_OK);
  ASSERT_EQ(model.z__stmxcsr(UNIT), 0x1F85);
  model.model_fini();
}

TEST(mov_eax_imm32_hlt) {
  x86::Model model;
  init_model(model);

  // mov eax, 0x42; hlt
  u8 code[] = { 0xB8, 0x42, 0x00, 0x00, 0x00, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[0], 0x42UL);

  model.model_fini();
}

TEST(mov_rax_imm64_hlt) {
  x86::Model model;
  init_model(model);

  // mov rax, 0x123456789ABCDEF0 (REX.W + B8 + imm64); hlt
  u8 code[] = {
    0x48, 0xB8, 0xF0, 0xDE, 0xBC, 0x9A, 0x78, 0x56, 0x34, 0x12,
    0xF4
  };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[0], 0x123456789ABCDEF0UL);

  model.model_fini();
}

TEST(add_rax_rbx_hlt) {
  x86::Model model;
  init_model(model);

  model.zGPR.data[0] = 10; // RAX
  model.zGPR.data[3] = 32; // RBX

  // add rax, rbx (48 01 D8); hlt
  u8 code[] = { 0x48, 0x01, 0xD8, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[0], 42UL);

  model.model_fini();
}

TEST(mem_store_load_hlt) {
  x86::Model model;
  init_model(model);

  // mov qword [0x200000], 0x42  ; can't encode this directly, use:
  // mov rax, 0x42
  // mov [rdi], rax
  // mov rbx, [rdi]
  // hlt
  model.zGPR.data[7] = 0x200000; // RDI = address to store to

  u8 code[] = {
    0x48, 0xC7, 0xC0, 0x42, 0x00, 0x00, 0x00,  // mov rax, 0x42
    0x48, 0x89, 0x07,                            // mov [rdi], rax
    0x48, 0x8B, 0x1F,                            // mov rbx, [rdi]
    0xF4,                                        // hlt
  };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[3], 0x42UL); // RBX should be 0x42

  // Verify it's actually in physical memory
  ASSERT_EQ(model.phys_mem.read64(0x200000), 0x42UL);

  model.model_fini();
}

TEST(push_pop_hlt) {
  x86::Model model;
  init_model(model);

  model.zGPR.data[0] = 0xDEADBEEF; // RAX

  // push rax; pop rbx; hlt
  u8 code[] = { 0x50, 0x5B, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[3], 0xDEADBEEFUL); // RBX

  model.model_fini();
}

TEST(jmp_forward_hlt) {
  x86::Model model;
  init_model(model);

  // jmp +2 (skip next 2 bytes); mov eax, 0xFF (should be skipped); mov eax, 0x42; hlt
  u8 code[] = {
    0xEB, 0x05,                            // jmp +5 (skip mov eax, 0xFF)
    0xB8, 0xFF, 0x00, 0x00, 0x00,         // mov eax, 0xFF (skipped)
    0xB8, 0x42, 0x00, 0x00, 0x00,         // mov eax, 0x42
    0xF4,                                  // hlt
  };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[0], 0x42UL);

  model.model_fini();
}

TEST(loop_counter_hlt) {
  x86::Model model;
  init_model(model);

  // xor eax, eax    ; 31 C0
  // mov ecx, 10     ; B9 0A 00 00 00
  // .loop:
  //   inc eax       ; FF C0
  //   dec ecx       ; FF C9
  //   jnz .loop     ; 75 FA (-6)
  // hlt             ; F4
  u8 code[] = {
    0x31, 0xC0,                            // xor eax, eax
    0xB9, 0x0A, 0x00, 0x00, 0x00,         // mov ecx, 10
    0xFF, 0xC0,                            // inc eax
    0xFF, 0xC9,                            // dec ecx
    0x75, 0xFA,                            // jnz -6
    0xF4,                                  // hlt
  };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[0], 10UL); // RAX = 10

  model.model_fini();
}

TEST(system_regs_initial_values) {
  x86::Model model;
  init_model(model);

  // Verify system register initial values
  ASSERT_EQ((u64)model.zCR0 & 1, 1UL);     // PE=1
  ASSERT_EQ(((u64)model.zCR0 >> 31) & 1, 1UL); // PG=1
  ASSERT_EQ(((u64)model.zCR4 >> 5) & 1, 1UL);  // PAE=1
  ASSERT_EQ(((u64)model.zEFER >> 8) & 1, 1UL);  // LME=1
  ASSERT_EQ(((u64)model.zEFER >> 10) & 1, 1UL); // LMA=1
  ASSERT_EQ((u64)model.zCR3, 0x1000UL);

  model.model_fini();
}

// =========================================================================
// Privileged instruction tests
// =========================================================================

TEST(invalid_system_register_encodings) {
  x86::Model model;
  init_model(model);
  model.zCR0 &= ~(1ULL << 31); // isolate decoding from page permissions
  model.zGPR.data[0] = 0x1234;
  model.zDR0 = 0x5678;
  for (int cpl : {0, 3}) {
    model.zcur_cpl = cpl;
    for (u8 opcode : {0x21, 0x23}) {
      const u8 code[] = {0x44, 0x0F, opcode, 0xC0}; // REX.R would select DR8
      ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code), 1), RUN_FAULTED);
      ASSERT_EQ(model.zfault_vector, 6);
      ASSERT_EQ(model.zGPR.data[0], 0x1234);
      ASSERT_EQ(model.zDR0, 0x5678);
    }
    // Group 7 register forms with no instruction in this model. Some
    // select extensions on other CPUs, so test the model in isolation.
    for (u8 modrm : {0xD2, 0xDA, 0xFE}) {
      const u8 code[] = {0x0F, 0x01, modrm};
      ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code), 1), RUN_FAULTED);
      ASSERT_EQ(model.zfault_vector, 6);
    }
  }
  model.model_fini();
}

// Run both profiles even on a host that can exercise only one in KVM.
TEST(cr0_decode_fault_priority) {
  x86::Model model;
  init_model(model);
  model.zCR0 |= 0xC;       // EM and TS
  model.zCR4 |= 1 << 18;   // OSXSAVE
  model.zXCR0 = 0xE7;      // x87, SSE, AVX and AVX-512 state
  constexpr int UD = 6, NM = 7;
  const struct {
    std::initializer_list<u8> code;
    int intel, amd;
  } cases[] = {
    {{0xD9, 0xD1}, NM, NM},                          // reserved x87 subopcode
    {{0xF0, 0xD9, 0xE8}, UD, UD},                    // LOCK FLD1
    {{0x0F, 0xAE, 0xC0}, UD, NM},                    // FXSAVE register form
    {{0xF3, 0x0F, 0xAE, 0x0F}, NM, UD},              // F3 FXRSTOR
    {{0xC5, 0xF8, 0xAE, 0x07}, NM, UD},              // VEX FXSAVE
    {{0x62, 0xF1, 0x7C, 0x48, 0xAE, 0x0F}, NM, UD},  // EVEX FXRSTOR
    {{0xC5, 0xF8, 0xAE, 0x17}, NM, UD},              // VLDMXCSR
    {{0xC5, 0xF8, 0xAE, 0x1F}, NM, UD},              // VSTMXCSR
  };
  for (auto vendor : {x86::zVendor_Intel, x86::zVendor_AMD}) {
    model.zvendor = vendor;
    for (const auto &t : cases) {
      ASSERT_EQ(run_code(model, 0x100000, t.code.begin(), t.code.size(), 1), RUN_FAULTED);
      ASSERT_EQ(model.zfault_vector, vendor == x86::zVendor_AMD ? t.amd : t.intel);
      ASSERT_EQ(model.zRIP, 0x100000);
    }
  }
  model.model_fini();
}

TEST(dr6_writable_status) {
  // Write DR6 through its alias DR4, then transfer DR6 to RCX.
  const u8 code[] = {0x0F, 0x23, 0xE0, 0x0F, 0x21, 0xF1};
  for (u64 extra : {0u, 0x800u, 0x10000u, 0x10800u}) {
    x86::Model model;
    init_model(model);
    ASSERT_EQ(model.zdr6_writable_extra, 0);
    model.zdr6_writable_extra = extra;
    for (u64 x : {0u, 0xFFFFFFFFu}) {
      model.zGPR.data[0] = x;
      ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code), 2), RUN_OK);
      ASSERT_EQ(model.zGPR.data[1], x ? 0xFFFFEFFF : (0xFFFF0FF0 & ~extra));
    }
    // Writing through DR5 tests DR7.RTM. BLD alone does not make
    // this bit writable even though BLD occupies bit 11 of DR6.
    const u8 control[] = {0x0F, 0x23, 0xE8, 0x0F, 0x21, 0xF9};
    model.zGPR.data[0] = 0xDC00;
    ASSERT_EQ(run_code(model, 0x100000, control, sizeof(control), 2), RUN_OK);
    ASSERT_EQ(model.zGPR.data[1], (extra & 0x10000) ? 0xC00 : 0x400);
    model.model_fini();
  }
}

TEST(general_detect_fault) {
  struct Case { x86::zVendor vendor; bool guest; u64 rf; };
  const Case cases[] = {
    {x86::zVendor_Intel, false, 1}, {x86::zVendor_Intel, true, 0},
    {x86::zVendor_AMD, false, 1},   {x86::zVendor_AMD, true, 0},
  };
  for (auto c : cases) {
    x86::Model model;
    init_model(model);
    model.zvendor = c.vendor;
    ASSERT_EQ(model.zkvm_guest, false);
    model.zkvm_guest = c.guest;
    const u8 mov_dr[] = {0x0F, 0x21, 0xC0};  // mov rax, dr0
    model.zDR7 = 0x2400;
    model.zDR6 = 0;
    ASSERT_EQ(run_code(model, 0x100000, mov_dr, sizeof(mov_dr), 1), RUN_FAULTED);
    ASSERT_EQ(model.zfault_vector, 1);
    ASSERT_EQ(model.zRIP, 0x100000);
    ASSERT_EQ(model.zRF, c.rf);
    ASSERT_EQ(model.zDR6 & 0x2000, 0x2000);
    ASSERT_EQ(model.zDR7 & 0x2000, 0);
    model.model_fini();
  }
}

TEST(int1_trap) {
  for (auto vendor : {x86::zVendor_Intel, x86::zVendor_AMD}) {
    x86::Model model;
    init_model(model);
    model.zvendor = vendor;
    const u8 int1[] = {0xF1};
    ASSERT_EQ(run_code(model, 0x100000, int1, sizeof(int1), 1), RUN_FAULTED);
    ASSERT_EQ(model.zfault_vector, 1);
    ASSERT_EQ(model.zRIP, 0x100001);
    ASSERT_EQ(model.zRF, 0);
    model.model_fini();
  }
}

// SDM Vol. 2B p. 4-743. A successful return disarms the user
// monitor. TPAUSE leaves it armed and UMWAIT consumes it.
TEST(umonitor_wait_and_fast_return) {
  for (u8 op : {0x07, 0x35}) {
    x86::Model model;
    init_model(model);
    model.zvendor = x86::zVendor_Intel;
    model.zGPR.data[7] = 0x8000;
    const u8 arm[] = {0xF3,0x0F,0xAE,0xF7}; // umonitor rdi
    const u8 pause[] = {0x66,0x0F,0xAE,0xF3};
    const u8 wait[] = {0xF2,0x0F,0xAE,0xF3};
    ASSERT_EQ(run_code(model, 0x100000, arm, sizeof(arm), 1), RUN_OK);
    ASSERT_EQ(run_code(model, 0x100000, pause, sizeof(pause), 1), RUN_OK);
    ASSERT_EQ(model.zumonitor_armed, true);
    ASSERT_EQ(run_code(model, 0x100000, wait, sizeof(wait), 1), RUN_OK);
    ASSERT_EQ(model.zumonitor_armed, false);
    ASSERT_EQ(run_code(model, 0x100000, arm, sizeof(arm), 1), RUN_OK);
    ASSERT_EQ(model.zumonitor_armed, true);
    model.zmsr_write(0x174, 8);
    model.zmsr_write(0xC0000081, 0x0010000000000000ULL);
    model.zGPR.data[1] = 0x1000;
    model.zGPR.data[2] = 0x2000;
    model.zGPR.data[11] = 2;
    const u8 ret[] = {0x48,0x0F,op};
    ASSERT_EQ(run_code(model, 0x100000, ret, sizeof(ret), 1), RUN_OK);
    ASSERT_EQ(model.zcur_cpl, 3);
    ASSERT_EQ(model.zumonitor_armed, false);
    model.model_fini();
  }
}

// APM Vol. 3 pp. 156, 238–239. KVM on Zen 4 omits the MONITORX
// address checks. Verify those independently in the native profile.
TEST(amd_cache_line_and_monitor) {
  x86::Model m;
  init_model(m);
  m.zvendor = x86::zVendor_AMD;
  const u8 cpuid[] = {0x0F,0xA2};
  const u8 monitor[] = {0x67,0x0F,0x01,0xFA};
  const u8 zero[] = {0x64,0x0F,0x01,0xFC};
  for (bool enabled : {false, true}) {
    m.zhas_clzzero = m.zhas_monitorx = enabled;
    m.zGPR.data[0] = 0x80000008;
    ASSERT_EQ(run_code(m, 0x100000, cpuid, sizeof(cpuid), 1), RUN_OK);
    ASSERT_EQ(m.zGPR.data[3] & 1, enabled);
    m.zGPR.data[0] = 0x80000001;
    ASSERT_EQ(run_code(m, 0x100000, cpuid, sizeof(cpuid), 1), RUN_OK);
    ASSERT_EQ((m.zGPR.data[1] >> 29) & 1, enabled);
    m.zGPR.data[0] = 5;
    ASSERT_EQ(run_code(m, 0x100000, cpuid, sizeof(cpuid), 1), RUN_OK);
    ASSERT_EQ(m.zGPR.data[0], enabled ? 64 : 0);
    ASSERT_EQ(m.zGPR.data[1], enabled ? 3 : 0);

    m.zGPR.data[1] = 0;
    for (int skip : {0, 1}) {
      m.zGPR.data[0] = 0x80000000003FFFFFULL;
      bool ok = enabled && !skip;
      ASSERT_EQ(run_code(m, 0x100000, monitor + skip, sizeof(monitor) - skip, 1),
                ok ? RUN_OK : RUN_FAULTED);
      if (!ok) ASSERT_EQ(m.zfault_vector, enabled ? 13 : 6);
    }
    m.zGPR.data[0] = 0x400000;
    ASSERT_EQ(run_code(m, 0x100000, monitor, sizeof(monitor), 1), RUN_FAULTED);
    ASSERT_EQ(m.zfault_vector, enabled ? 14 : 6);

    // An unaligned FS base puts the selected byte on the next line.
    m.zSegCache.data[x86::SEG_FS].zseg_base = 0x8001;
    m.zGPR.data[0] = 63;
    for (u64 p = 0x803F; p <= 0x8080; p++) m.phys_mem.write8(p, 0xA5);
    ASSERT_EQ(run_code(m, 0x100000, zero, sizeof(zero), 1), enabled ? RUN_OK : RUN_FAULTED);
    if (!enabled) ASSERT_EQ(m.zfault_vector, 6);
    for (u64 p = 0x803F; p <= 0x8080; p++)
      ASSERT_EQ(m.phys_mem.read8(p), enabled && p >= 0x8040 && p < 0x8080 ? 0 : 0xA5);
  }
  m.model_fini();
}

TEST(umonitor_byte_access) {
  x86::Model model;
  init_model(model);
  model.zvendor = x86::zVendor_Intel;
  const u8 code[] = {0xF3, 0x0F, 0xAE, 0xF7};  // umonitor rdi
  for (bool guest : {false, true}) {
    model.zkvm_guest = guest;
    model.zhas_waitpkg = true;
    for (u64 address : {0x8000000000000000ULL, 0x400000ULL, 0x3FFFFFULL}) {
      model.zGPR.data[7] = address;
      model.zumonitor_armed = false;
      const bool completes = guest || address == 0x3FFFFF;
      ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code), 1), completes ? RUN_OK : RUN_FAULTED);
      ASSERT_EQ(model.zumonitor_armed, completes);
      if (!completes) ASSERT_EQ(model.zfault_vector, address == 0x400000 ? 14 : 13);
    }
    model.zhas_waitpkg = false;
    ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code), 1), RUN_FAULTED);
    ASSERT_EQ(model.zfault_vector, 6);
  }
  model.model_fini();
}

TEST(fxrstor_mxcsr_without_osfxsr) {
  for (auto vendor : {x86::zVendor_Intel, x86::zVendor_AMD}) {
    x86::Model model;
    init_model(model);
    model.zvendor = vendor;
    model.zCR4 &= ~(1ULL << 9);
    model.zGPR.data[7] = 0x200000;
    const u8 load[] = {0x0F, 0xAE, 0x0F};  // fxrstor [rdi]
    const u8 save[] = {0x0F, 0xAE, 0x07};  // fxsave [rdi]
    model.phys_mem.write16(0x200000, 0x037F);
    for (u32 mxcsr : {0x1F80, 0x5FA0}) {
      model.z__ldmxcsr(0x7F80);
      model.phys_mem.write32(0x200018, mxcsr);
      ASSERT_EQ(run_code(model, 0x100000, load, sizeof(load), 1), RUN_OK);
      ASSERT_EQ(model.z__stmxcsr(UNIT), mxcsr);
      model.phys_mem.write32(0x200018, 0);
      ASSERT_EQ(run_code(model, 0x100000, save, sizeof(save), 1), RUN_OK);
      ASSERT_EQ(model.phys_mem.read32(0x200018), mxcsr);
    }
    model.model_fini();
  }
}

TEST(invalidation_effects) {
  x86::Model model;
  init_model(model);
  // Guest instruction and operand accesses are in other TLB slots.
  constexpr u64 page = 0x7000;
  constexpr unsigned slot = page >> 12;
  model.z__tlb_insert(page, page, 0);

  const u8 invd[] = {0x0F, 0x08};
  ASSERT_EQ(run_code(model, 0x100000, invd, sizeof(invd), 1), RUN_OK);
  ASSERT_EQ(model.tlb[slot].keys != 0, true);

  const u8 invlpg[] = {0x0F, 0x01, 0x3F};
  // CR4.LA57=0. This address is noncanonical for paging, so INVLPG
  // preserves the TLB even though INVPCID type 0 can accept the address.
  model.zGPR.data[7] = 0x0000800000000000;
  ASSERT_EQ(run_code(model, 0x100000, invlpg, sizeof(invlpg), 1), RUN_OK);
  ASSERT_EQ(model.tlb[slot].keys != 0, true);
  model.zGPR.data[7] = page + 7;
  ASSERT_EQ(run_code(model, 0x100000, invlpg, sizeof(invlpg), 1), RUN_OK);
  ASSERT_EQ(model.tlb[slot].keys != 0, false);

  const u8 invpcid[] = {0x66, 0x0F, 0x38, 0x82, 0x07};
  model.zGPR.data[7] = 0x8000;
  model.phys_mem.write64(0x8000, 0);
  model.phys_mem.write64(0x8008, 0x0000800000000000);
  model.zGPR.data[0] = 0;
  for (bool la57 : {false, true}) {
    model.zhas_la57 = la57;
    ASSERT_EQ(run_code(model, 0x100000, invpcid, sizeof(invpcid), 1),
              la57 ? RUN_OK : RUN_FAULTED);
    if (!la57) ASSERT_EQ(model.zfault_vector, 13);
  }
  model.zCR4 |= 1ULL << 17; // PCIDE permits nonzero PCIDs for types 0 and 1
  model.phys_mem.write64(0x8000, 0xFFF);
  for (int type = 0; type < 4; type++) {
    model.zGPR.data[0] = type;
    model.z__tlb_insert(page, page, 0);
    ASSERT_EQ(run_code(model, 0x100000, invpcid, sizeof(invpcid), 1), RUN_OK);
    // This emulator always flushes every entry. Type 2 requires it.
    if (type == 2) ASSERT_EQ(model.tlb[slot].keys != 0, false);
  }

  const u8 cpuid[] = {0x0F, 0xA2};
  for (bool enabled : {true, false}) {
    if (!enabled) model.zenable_features_v1(UNIT);
    model.zGPR.data[0] = 7;
    model.zGPR.data[1] = 0;
    ASSERT_EQ(run_code(model, 0x100000, cpuid, sizeof(cpuid), 1), RUN_OK);
    ASSERT_EQ((model.zGPR.data[3] >> 10) & 1, enabled);
    model.zGPR.data[0] = 2;
    model.zGPR.data[7] = enabled ? 0x8000 : 0x400000; // unmapped on #UD
    ASSERT_EQ(run_code(model, 0x100000, invpcid, sizeof(invpcid), 1),
              enabled ? RUN_OK : RUN_FAULTED);
    if (!enabled) ASSERT_EQ(model.zfault_vector, 6);
  }
  model.model_fini();
}

TEST(smap_profile_reset) {
  x86::Model model;
  init_model(model);
  // The KVM guest can enable SMAP. Reloading a built-in profile
  // clears the feature and restores #UD on both CLAC and STAC.
  model.zhas_smap = true;
  model.zenable_features_v1(UNIT);
  const u8 cpuid[] = {0x0F, 0xA2};
  model.zGPR.data[0] = 7;
  model.zGPR.data[1] = 0;
  ASSERT_EQ(run_code(model, 0x100000, cpuid, sizeof(cpuid), 1), RUN_OK);
  ASSERT_EQ((model.zGPR.data[3] >> 20) & 1, 0);
  for (u8 op : {0xCA, 0xCB}) {
    const u8 code[] = {0x0F, 0x01, op};
    model.zAC_flag = op == 0xCA;
    ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code), 1), RUN_FAULTED);
    ASSERT_EQ(model.zfault_vector, 6);
    ASSERT_EQ(model.zAC_flag, op == 0xCA);
  }
  model.model_fini();
}

TEST(prefixed_clac) {
  x86::Model model;
  init_model(model);
  model.zCR0 &= ~(1ULL << 31);  // allow the CPL 3 instruction fetch
  for (auto vendor : {x86::zVendor_Intel, x86::zVendor_AMD})
    for (bool smap : {false, true})
      for (int cpl : {0, 3})
        for (u8 prefix : {0xF2, 0xF3}) {
          model.zvendor = vendor;
          model.zhas_smap = smap;
          model.zcur_cpl = cpl;
          model.zAC_flag = 1;
          const u8 code[] = {prefix, 0x0F, 0x01, 0xCA};
          bool clac = vendor == x86::zVendor_AMD && smap && cpl == 0;
          ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code), 1), clac ? RUN_OK : RUN_FAULTED);
          if (!clac) ASSERT_EQ(model.zfault_vector, 6);
          ASSERT_EQ(model.zAC_flag, clac ? 0 : 1);
        }
  model.model_fini();
}

// APM Vol. 3 pp. 491–494. The native AMD #UD takes precedence
// over the null selector and privilege checks in both long modes.
// KVM intercepts #UD and emulates SYSEXIT on the AMD test host.
TEST(amd_long_mode_sysenter_sysexit) {
  for (bool compat : {false, true})
    for (int cpl : {0, 3})
      for (u8 opcode : {0x34, 0x35}) {
        x86::Model model;
        init_model(model);
        model.zvendor = x86::zVendor_AMD;
        model.zCR0 &= ~(1ULL << 31); // allow CPL 3 instruction fetch
        model.zcur_mode = compat ? x86::zCompatibilityMode : x86::zLongMode;
        model.zSegCache.data[x86::SEG_CS].zseg_l = !compat;
        model.zSegCache.data[x86::SEG_CS].zseg_db = compat;
        model.zcur_cpl = cpl;
        model.zmsr_write(0x174, 0);
        const u8 code[] = {0x0F, opcode};
        ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code), 1), RUN_FAULTED);
        ASSERT_EQ(model.zfault_vector, 6);
        ASSERT_EQ(model.zRIP, 0x100000);
        ASSERT_EQ(model.zcur_cpl, cpl);
        ASSERT_EQ(model.zGPR.data[4], 0x80000);
        model.model_fini();
      }
}

TEST(sysret_compatibility_mode) {
  for (auto vendor : {x86::zVendor_Intel, x86::zVendor_AMD}) {
    x86::Model model;
    init_model(model);
    model.zvendor = vendor;
    model.zCR0 &= ~(1ULL << 31);  // allow the CPL 3 instruction fetch
    model.zGPR.data[1] = 0x123400100002ULL; // RCX, ECX points at the second SYSRET
    model.zGPR.data[11] = 0x202;
    const u8 code[] = {0x0F, 0x07, 0x0F, 0x07};
    ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code), 2), RUN_FAULTED);
    ASSERT_EQ(model.zcur_mode, x86::zCompatibilityMode);
    ASSERT_EQ(model.zcur_cpl, 3);
    ASSERT_EQ(model.zRIP, 0x100002);
    ASSERT_EQ(model.zGPR.data[1], 0x123400100002ULL);
    ASSERT_EQ(model.zfault_vector, vendor == x86::zVendor_AMD ? 13 : 6);
    model.model_fini();
  }
}

TEST(mov_cr0_read_write) {
  x86::Model model;
  init_model(model);

  // Read CR0 into RAX, then store it, modify, write back
  // mov rax, cr0     ; 0F 20 C0
  // hlt
  u8 code[] = { 0x0F, 0x20, 0xC0, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[0], (u64)model.zCR0);

  model.model_fini();
}

TEST(mov_cr_operand_size) {
  // CR2 accepts all bit patterns, so its full value reveals an
  // unintended 16-bit or 64-bit transfer even without a fault.
  for (auto mode : {x86::zRealMode, x86::zProtectedMode, x86::zCompatibilityMode, x86::zLongMode}) {
    x86::Model model;
    init_model(model);
    model.zcur_mode = mode;
    auto &cs = model.zSegCache.data[x86::SEG_CS];
    cs.zseg_l = mode == x86::zLongMode;
    cs.zseg_db = mode == x86::zProtectedMode || mode == x86::zCompatibilityMode;
    cs.zseg_limit = 0xFFFF;
    if (mode == x86::zRealMode || mode == x86::zProtectedMode) {
      model.zCR0 = mode == x86::zRealMode ? 0x30 : 0x31;
      model.zCR4 = model.zEFER = 0;
    }
    const u8 code[] = {0x0F, 0x22, 0xD0, 0x0F, 0x20, 0xD3}; // mov cr2,rax; mov rbx,cr2
    const u64 value = 0x12345678ABCDEF01;
    model.zGPR.data[0] = value;
    ASSERT_EQ(run_code(model, 0x5000, code, sizeof(code), 2), RUN_OK);
    ASSERT_EQ(model.zCR2, mode == x86::zLongMode ? value : u32(value));
    ASSERT_EQ(u32(model.zGPR.data[3]), u32(value));
    model.model_fini();
  }
}

TEST(mov_cr_reserved_bits) {
  x86::Model m;
  init_model(m);
  auto write = [&](u8 modrm, u64 val) {
    const u8 mov[] = {0x0F, 0x22, modrm};
    m.zGPR.data[0] = val;
    return run_code(m, 0x100000, mov, sizeof(mov), 1);
  };
  const u64 cr0 = m.zCR0, cr3 = m.zCR3, cr4 = m.zCR4;
  ASSERT_EQ(write(0xC0, cr0 & ~0x10ULL), RUN_OK);
  ASSERT_EQ(m.zCR0, cr0);

  // The guest's physical width can differ from either KVM host.
  const u8 cpuid[] = {0x0F, 0xA2};
  m.zGPR.data[0] = 0x80000008;
  ASSERT_EQ(run_code(m, 0x100000, cpuid, sizeof(cpuid), 1), RUN_OK);
  int width = m.zGPR.data[0] & 0xFF;
  ASSERT_EQ(width, 39);
  for (int bit : {width, 62, 63}) {
    ASSERT_EQ(write(0xD8, cr3 | (1ULL << bit)), RUN_FAULTED);
    ASSERT_EQ(m.zfault_vector, 13);
    ASSERT_EQ(m.zCR3, cr3);
  }
  ASSERT_EQ(write(0xD8, cr3 | (1ULL << (width - 1))), RUN_OK);
  ASSERT_EQ(m.zCR3, cr3 | (1ULL << (width - 1)));
  m.zCR3 = cr3;

  // CR3 is aligned and WP is set, so neither hides a missing
  // feature check for PCIDE or CET.
  m.zhas_la57 = m.zhas_vmx = m.zhas_fsgsbase = m.zhas_xsave = m.zhas_smap = false;
  m.zhas_pcid = false;
  for (int bit = 11; bit < 64; bit++) {
    ASSERT_EQ(write(0xE0, cr4 | (1ULL << bit)), RUN_FAULTED);
    ASSERT_EQ(m.zfault_vector, 13);
    ASSERT_EQ(m.zCR4, cr4);
  }

  // PCIDE is also invalid with a nonzero PCID.
  m.zhas_pcid = true;
  const u64 pcide = 1ULL << 17;
  m.zCR3 = cr3 | 7;
  ASSERT_EQ(write(0xE0, cr4 | pcide), RUN_FAULTED);
  ASSERT_EQ(m.zfault_vector, 13);
  ASSERT_EQ(m.zCR4, cr4);
  // Inject PCIDE to exercise the CR3 input hint and the restriction
  // on clearing CR0.PG even in compatibility mode.
  m.zCR3 = cr3;
  m.zCR4 = cr4 | pcide;
  ASSERT_EQ(write(0xD8, (1ULL << 63) | cr3 | 7), RUN_OK);
  ASSERT_EQ(m.zCR3, cr3 | 7);

  m.zcur_mode = x86::zCompatibilityMode;
  auto &cs = m.zSegCache.data[x86::SEG_CS];
  cs.zseg_l = 0;
  cs.zseg_db = 1;
  cs.zseg_limit = 0xFFFFFFFF; // Keep the fetch at 100000h in range.
  ASSERT_EQ(write(0xC0, cr0 & ~(1ULL << 31)), RUN_FAULTED);
  ASSERT_EQ(m.zfault_vector, 13);
  ASSERT_EQ(m.zCR0, cr0);
  m.zCR4 = cr4;
  ASSERT_EQ(write(0xC0, cr0 & ~(1ULL << 31)), RUN_OK);
  ASSERT_EQ(m.zcur_mode, x86::zProtectedMode);
  m.model_fini();
}

TEST(mov_cr0_activate_long_mode) {
  // APM Vol. 2 Table 14-5 and SDM Vol. 2B p. 4-33. A failed
  // transition must preserve CR0, EFER.LMA and the current mode.
  for (auto vendor : {x86::zVendor_Intel, x86::zVendor_AMD}) {
    enum State { Ready, NoPAE, LongCS, TSS16 };
    for (State state : {Ready, NoPAE, LongCS, TSS16}) {
      if (state == TSS16 && vendor != x86::zVendor_Intel) continue;
      x86::Model m;
      init_model(m);
      m.zvendor = vendor;
      m.zcur_mode = x86::zProtectedMode;
      auto &cs = m.zSegCache.data[x86::SEG_CS];
      cs.zseg_l = state == LongCS;
      cs.zseg_db = !cs.zseg_l;
      cs.zseg_limit = 0xFFFF;
      m.zTR_type = state == TSS16 ? 3 : 0xB;
      m.zEFER = 0x100; // LME
      m.zCR0 = 0x11;
      m.zCR4 = state == NoPAE ? 0 : 0x20;
      m.zGPR.data[0] = 0x80000011;
      const u8 mov[] = {0x0F, 0x22, 0xC0};
      bool fault = state != Ready;
      ASSERT_EQ(run_code(m, 0x5000, mov, sizeof(mov), 1), fault ? RUN_FAULTED : RUN_OK);
      if (fault) ASSERT_EQ(m.zfault_vector, 13);
      ASSERT_EQ(m.zCR0, fault ? 0x11 : 0x80000011);
      ASSERT_EQ(m.zEFER, fault ? 0x100 : 0x500);
      ASSERT_EQ(m.zcur_mode, fault ? x86::zProtectedMode : x86::zCompatibilityMode);
      m.model_fini();
    }
  }
}

TEST(mov_cr3_write) {
  x86::Model model;
  init_model(model);

  // Set up valid page tables at 0x5000 before switching CR3
  // PML4 at 0x5000 -> PDPT at 0x6000 -> PD at 0x7000
  model.phys_mem.write64(0x5000, 0x6000 | 0x03);
  model.phys_mem.write64(0x6000, 0x7000 | 0x03);
  // Identity map first 8MB with 2MB pages
  for (u64 j = 0; j < 4; j++)
    model.phys_mem.write64(0x7000 + j * 8, (j << 21) | 0x83);

  // mov rax, 0x5000; mov cr3, rax; mov rbx, cr3; hlt
  u8 code[] = {
    0x48, 0xC7, 0xC0, 0x00, 0x50, 0x00, 0x00,  // mov rax, 0x5000
    0x0F, 0x22, 0xD8,                            // mov cr3, rax
    0x0F, 0x20, 0xDB,                            // mov rbx, cr3
    0xF4,                                        // hlt
  };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zCR3, 0x5000UL);
  ASSERT_EQ((u64)model.zGPR.data[3], 0x5000UL); // RBX = CR3

  model.model_fini();
}

TEST(lgdt_sgdt) {
  x86::Model model;
  init_model(model);

  // Set up a GDT descriptor in memory at 0x200000
  // limit = 0x00FF, base = 0x0000000000300000
  u16 limit = 0x00FF;
  u64 base = 0x300000;
  model.phys_mem.write_bytes(0x200000, &limit, 2);
  model.phys_mem.write_bytes(0x200002, &base, 8);

  // lgdt [rdi]       ; 0F 01 17
  // sgdt [rsi]       ; 0F 01 06
  // hlt
  model.zGPR.data[7] = 0x200000; // RDI
  model.zGPR.data[6] = 0x200100; // RSI

  u8 code[] = {
    0x0F, 0x01, 0x17,  // lgdt [rdi]
    0x0F, 0x01, 0x06,  // sgdt [rsi]
    0xF4,              // hlt
  };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGDTR_limit, 0x00FFUL);
  ASSERT_EQ((u64)model.zGDTR_base, 0x300000UL);

  // Verify SGDT wrote to memory correctly
  u16 stored_limit;
  u64 stored_base;
  model.phys_mem.read_bytes(0x200100, &stored_limit, 2);
  model.phys_mem.read_bytes(0x200102, &stored_base, 8);
  ASSERT_EQ(stored_limit, 0x00FF);
  ASSERT_EQ(stored_base, 0x300000UL);

  model.model_fini();
}

TEST(lidt_sidt) {
  x86::Model model;
  init_model(model);

  u16 limit = 0x0FFF;
  u64 base = 0x400000;
  model.phys_mem.write_bytes(0x200000, &limit, 2);
  model.phys_mem.write_bytes(0x200002, &base, 8);

  model.zGPR.data[7] = 0x200000;
  model.zGPR.data[6] = 0x200100;

  // lidt [rdi]; sidt [rsi]; hlt
  u8 code[] = {
    0x0F, 0x01, 0x1F,  // lidt [rdi]
    0x0F, 0x01, 0x0E,  // sidt [rsi]
    0xF4,
  };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zIDTR_limit, 0x0FFFUL);
  ASSERT_EQ((u64)model.zIDTR_base, 0x400000UL);

  model.model_fini();
}

// VMX capability MSRs are read-only and absent without VMX.
// Either RDTSCP or RDPID provides access to TSC_AUX.
TEST(msr_features) {
  for (bool wr : {false, true}) for (bool hw : {false, true})
    for (u32 msr : {0x480u, 0x490u, 0x491u, 0x492u, 0xC0000103u}) {
      x86::Model model;
      init_model(model);
      model.zhas_vmx = model.zhas_rdpid = hw;
      model.zhas_rdtscp = false;
      model.zGPR.data[1] = msr;
      const u8 op[] = {0x0F, u8(wr ? 0x30 : 0x32)};
      // This profile has VM functions but no tertiary controls.
      bool fault = !hw || msr == 0x492 || (wr && msr != 0xC0000103);
      ASSERT_EQ(run_code(model, 0x100000, op, sizeof(op), 1), fault ? RUN_FAULTED : RUN_OK);
      if (fault) ASSERT_EQ(model.zfault_vector, 13);
      model.model_fini();
    }
}

// A mapped MSR bitmap slot or a value in the backing store does
// not imply that the selected register exists on the processor.
TEST(msr_addresses) {
  x86::Model m;
  init_model(m);
  m.zhas_vmx = false;
  auto access = [&](u32 index, bool write, bool fault) {
    const u8 op[] = {0x0F, u8(write ? 0x30 : 0x32)};
    m.zGPR.data[0] = m.zGPR.data[2] = ~0ULL;
    m.zGPR.data[1] = index;
    ASSERT_EQ(run_code(m, 0x100000, op, sizeof(op), 1), fault ? RUN_FAULTED : RUN_OK);
    if (fault) {
      ASSERT_EQ(m.zfault_vector, 13);
      ASSERT_EQ(m.zGPR.data[0], ~0ULL);
      ASSERT_EQ(m.zGPR.data[2], ~0ULL);
    }
  };
  for (u32 index : {0x3A, 0x17B, 0x210, 0x251, 0x25A, 0x267, 0x270, 0x493,
                    0x570, 0x6A0, 0x6A8, 0xD90, 0xD9F}) {
    m.zmsr_write(index, 0x1234);
    access(index, false, true);
    access(index, true, true);
    ASSERT_EQ(m.zmsr_read(index), 0x1234);
  }
  // VM_HSAVE_PA and VIRT_SPEC_CTRL are distinct. Neither extension
  // exists in the model's CPU profiles (APM Vol. 2 Appendix A).
  for (auto vendor : {x86::zVendor_Intel, x86::zVendor_AMD}) {
    m.zvendor = vendor;
    for (u32 index : {0xC0010117u, 0xC001011Fu}) {
      m.zmsr_write(index, 0x1234);
      access(index, false, true);
      access(index, true, true);
      ASSERT_EQ(m.zmsr_read(index), 0x1234);
    }
  }
  for (u32 index : {0xFE, 0x179}) {
    u64 initial = m.zmsr_read(index);
    access(index, false, false);
    ASSERT_EQ(m.zGPR.data[0], initial);
    access(index, true, true);
    ASSERT_EQ(m.zmsr_read(index), initial);
  }
  for (u32 index : {0x200, 0x20F, 0x250, 0x258, 0x259, 0x268, 0x26F, 0x2FF}) {
    m.zmsr_write(index, 0);
    access(index, false, false);
    ASSERT_EQ(m.zGPR.data[0], 0);
  }
  m.model_fini();
}

// SDM Vol. 3A §14.11 and Table 14-10, APM Vol. 2 Tables 7-6 and
// 7-9. A rejected write must leave the complete old register intact.
TEST(wrmsr_memory_types) {
  const int failures_before = tests_failed;
  x86::Model m;
  init_model(m);
  auto write = [&](u32 msr, u64 value, bool valid) {
    if (tests_failed != failures_before) return;
    constexpr u8 code[] = {0x0f, 0x30};
    u64 old = m.zmsr_read(msr);
    m.zGPR.data[0] = u32(value);
    m.zGPR.data[1] = msr;
    m.zGPR.data[2] = value >> 32;
    ASSERT_EQ(run_code(m, 0x100000, code, sizeof(code), 1), valid ? RUN_OK : RUN_FAULTED);
    if (!valid) {
      ASSERT_EQ(m.zfault_vector, 13);
      ASSERT_EQ(m.zfault_error_code, 0);
      ASSERT_EQ(m.zRIP, 0x100000);
    }
    ASSERT_EQ(m.zmsr_read(msr), valid ? value : old);
  };
  for (u32 msr : {0x250, 0x277}) {
    m.zmsr_write(msr, 0);
    for (int byte = 0; byte < 8; ++byte) {
      for (u64 type = 0; type < 256; ++type) {
        bool valid = type == 0 || type == 1 || type == 4 || type == 5 || type == 6 ||
                     (msr == 0x277 && type == 7);
        u64 fields = 0x0605040106050401ULL & ~(0xffULL << (8 * byte));
        write(msr, fields | (type << (8 * byte)), valid);
      }
    }
  }
  const unsigned width = m.zcpuid(0x80000008, 0).ztup0 & 255;
  for (u32 index : {0x200, 0x20e}) {
    m.zmsr_write(index, 0);
    m.zmsr_write(index + 1, 0);
    for (unsigned bit = 0; bit < 64; ++bit) {
      write(index, 1ULL << bit, bit == 0 || bit == 2 || (bit >= 12 && bit < width));
      write(index + 1, 1ULL << bit, bit >= 11 && bit < width);
    }
    write(index, 0x1006, true);
    write(index, 0x1007, false);
  }
  m.zmsr_write(0x2ff, 0);
  for (unsigned bit = 0; bit < 64; ++bit)
    write(0x2ff, 1ULL << bit, bit == 0 || bit == 2 || bit == 10 || bit == 11);
  write(0x2ff, 0xc06, true);
  write(0x2ff, 0xc07, false);
  m.model_fini();
}

// SDM Vol. 2D p. 6-8. Change a global mapping behind the software
// TLB, then check that a successful WRMSR to each MTRR class evicts it.
TEST(wrmsr_mtrr_flush) {
  x86::Model m;
  init_model(m);
  m.zCR4 |= 1 << 7;
  constexpr u8 code[] = {0x0f, 0x30};
  for (u32 msr : {0x200, 0x20f, 0x250, 0x258, 0x259, 0x268, 0x26f, 0x2ff}) {
    m.z__tlb_flush(UNIT);
    m.phys_mem.write64(0x3008, 0x200183);
    ASSERT_EQ(m.ztranslate_addr(0x209123, x86::zPT_Read), 0x209123);
    m.phys_mem.write64(0x3008, 0x183);
    m.zGPR.data[1] = msr;
    ASSERT_EQ(run_code(m, 0x100000, code, sizeof(code), 1), RUN_OK);
    ASSERT_EQ(m.ztranslate_addr(0x209123, x86::zPT_Read), 0x9123);
  }
  m.model_fini();
}

TEST(wrmsr_controls) {
  for (bool amd : {false, true}) for (bool guest : {false, true}) {
    x86::Model m;
    init_model(m);
    m.zvendor = amd ? x86::zVendor_AMD : x86::zVendor_Intel;
    m.zkvm_guest = guest;
    auto write = [&](u32 msr, u64 val, bool fault) {
      const u8 code[] = {0x0F, 0x30};
      m.zGPR.data[0] = u32(val);
      m.zGPR.data[1] = msr;
      m.zGPR.data[2] = val >> 32;
      ASSERT_EQ(run_code(m, 0x100000, code, sizeof(code), 1), fault ? RUN_FAULTED : RUN_OK);
      if (fault) ASSERT_EQ(m.zfault_vector, 13);
    };
    // With paging enabled, LME cannot change. On a native AMD
    // profile the source must also preserve LMA.
    bool native_amd = amd && !guest;
    m.zEFER = 0x500;
    for (u64 bad : {0x400, 0x700, 0x1500, 0x4500}) {
      write(0xC0000080, bad, true);
      ASSERT_EQ(m.zEFER, 0x500);
    }
    write(0xC0000080, 0x502, !native_amd);
    ASSERT_EQ(m.zEFER, 0x500);
    write(0xC0000080, 0x901, native_amd);
    ASSERT_EQ(m.zEFER, native_amd ? 0x500 : 0xD01);
    write(0xC0000103, 0x12345678, false);
    write(0xC0000103, 0x10ABCDEF0, !amd);
    ASSERT_EQ(m.zmsr_read(0xC0000103), amd ? 0xABCDEF0 : 0x12345678);
    m.model_fini();
  }
}

TEST(wrmsr_rdmsr_star) {
  x86::Model model;
  init_model(model);

  // Write IA32_STAR (0xC0000081) = 0x0023001000000000
  // wrmsr: ECX = MSR addr, EDX:EAX = value
  // mov ecx, 0xC0000081; mov edx, 0x00230010; mov eax, 0; wrmsr
  // mov ecx, 0xC0000081; rdmsr; hlt
  u8 code[] = {
    0xB9, 0x81, 0x00, 0x00, 0xC0,              // mov ecx, 0xC0000081
    0xBA, 0x10, 0x00, 0x23, 0x00,              // mov edx, 0x00230010
    0xB8, 0x00, 0x00, 0x00, 0x00,              // mov eax, 0
    0x0F, 0x30,                                 // wrmsr
    0xB9, 0x81, 0x00, 0x00, 0xC0,              // mov ecx, 0xC0000081
    0x0F, 0x32,                                 // rdmsr
    0xF4,                                       // hlt
  };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[0], 0UL);          // EAX = low 32
  ASSERT_EQ((u64)model.zGPR.data[2], 0x00230010UL);  // EDX = high 32

  model.model_fini();
}

TEST(wrmsr_rdmsr_efer) {
  x86::Model model;
  init_model(model);

  // Write EFER (0xC0000080) via WRMSR, then read back via RDMSR
  u8 code[] = {
    0xB9, 0x80, 0x00, 0x00, 0xC0,              // mov ecx, 0xC0000080
    0xBA, 0x00, 0x00, 0x00, 0x00,              // mov edx, 0
    0xB8, 0x01, 0x0D, 0x00, 0x00,              // mov eax, 0x0D01 (SCE+LME+LMA+NXE)
    0x0F, 0x30,                                 // wrmsr
    0xB9, 0x80, 0x00, 0x00, 0xC0,              // mov ecx, 0xC0000080
    0x0F, 0x32,                                 // rdmsr
    0xF4,                                       // hlt
  };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zEFER, 0x0D01UL);
  ASSERT_EQ((u64)model.zGPR.data[0], 0x0D01UL);

  model.model_fini();
}

TEST(wrmsr_efer_checks) {
  // SDM Vol.4 Table 2-2, Vol.3 §10.8.5: a reserved bit or a change of LME
  // while CR0.PG = 1 is #GP(0); LMA is read-only, so a write leaves it.
  struct Case { u32 eax; bool faults; u64 efer; };
  const Case cases[] = {
    {0x00001D01, true, 0x0D01},   // SVME (AMD, not in the model's CPUID)
    {0x00000C01, true, 0x0D01},   // clears LME with PG = 1
    {0x00000901, false, 0x0D01},  // clears LMA: ignored
    {0x00000501, false, 0x0501},  // clears NXE
  };
  for (const Case &c : cases) {
    x86::Model model;
    init_model(model);
    u8 code[] = {
      0xB9, 0x80, 0x00, 0x00, 0xC0,              // mov ecx, 0xC0000080
      0x31, 0xD2,                                 // xor edx, edx
      0xB8, (u8)c.eax, (u8)(c.eax >> 8), (u8)(c.eax >> 16), (u8)(c.eax >> 24),
      0x0F, 0x30,                                 // wrmsr
      0xF4,                                       // hlt
    };
    int kind = run_code(model, 0x100000, code, sizeof(code));
    ASSERT_EQ(kind, c.faults ? RUN_FAULTED : RUN_HALTED);
    if (c.faults) ASSERT_EQ(model.zfault_vector, 13);
    ASSERT_EQ((u64)model.zEFER, c.efer);
    model.model_fini();
  }
}

TEST(swapgs) {
  x86::Model model;
  init_model(model);

  model.zSegCache.data[x86::SEG_GS].zseg_base = 0xAAAA0000;
  model.zKERNEL_GS_BASE = 0xBBBB0000;

  // swapgs ; 0F 01 F8
  // hlt
  u8 code[] = { 0x0F, 0x01, 0xF8, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_GS].zseg_base, 0xBBBB0000UL);
  ASSERT_EQ((u64)model.zKERNEL_GS_BASE, 0xAAAA0000UL);

  model.model_fini();
}

TEST(cli_sti) {
  x86::Model model;
  init_model(model);

  model.zIF_flag = 0b1;  // Start with IF=1

  // cli; hlt  (should clear IF)
  u8 code[] = { 0xFA, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zIF_flag, 0UL);

  // sti; hlt  (should set IF)
  u8 code2[] = { 0xFB, 0xF4 };
  kind = run_code(model, 0x100000, code2, sizeof(code2));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zIF_flag, 1UL);

  model.model_fini();
}

TEST(cache_line_features) {
  x86::Model model;
  init_model(model);
  const u8 cpuid[] = {0x0F, 0xA2};
  for (unsigned features = 0; features < 4; features++) {
    // CPUID.(7,0):EBX bits 23 and 24 select separate 66 0F AE forms.
    model.zhas_clflushopt = features & 1;
    model.zhas_clwb = features & 2;
    model.zGPR.data[0] = 7;
    model.zGPR.data[1] = 0;
    ASSERT_EQ(run_code(model, 0x100000, cpuid, sizeof(cpuid), 1), RUN_OK);
    ASSERT_EQ((model.zGPR.data[3] >> 23) & 3, features);
    // CLFLUSH is a baseline instruction, independent of both bits.
    for (unsigned bit : {0, 1, 2}) {
      const u8 code[] = {0x66, 0x0F, 0xAE, u8(bit == 2 ? 0x37 : 0x3F)};
      const int skip = bit == 0;
      const bool supported = bit == 0 || (features & bit);
      // The last mapped byte is in a read-only 2 MiB page. A successful
      // translation sets A and leaves D clear, even for writeback.
      model.phys_mem.write64(0x3008, 0x200081);
      model.z__tlb_flush(UNIT);
      model.zGPR.data[7] = 0x3FFFFF;
      ASSERT_EQ(run_code(model, 0x100000, code + skip, sizeof(code) - skip, 1),
                supported ? RUN_OK : RUN_FAULTED);
      if (!supported) ASSERT_EQ(model.zfault_vector, 6);
      ASSERT_EQ(model.phys_mem.read64(0x3008), supported ? 0x2000A1 : 0x200081);

      // Without the CPUID bit #UD precedes this byte's #PF.
      model.zGPR.data[7] = 0x400000;
      ASSERT_EQ(run_code(model, 0x100000, code + skip, sizeof(code) - skip, 1), RUN_FAULTED);
      ASSERT_EQ(model.zfault_vector, supported ? 14 : 6);
    }
  }
  model.model_fini();
}

// The review Xeon hides HLE and RTM but still decodes the forced-abort
// instructions. Load tracking has an independent CPUID bit.
TEST(tsx_disabled_and_forced_abort) {
  x86::Model m;
  init_model(m);
  auto vector = [&](std::initializer_list<u8> code) {
    return run_code(m, 0x100000, code.begin(), code.size(), 1) == RUN_FAULTED
        ? int(m.zfault_vector) : -1;
  };
  for (bool abort : {false, true}) for (bool tracking : {false, true}) {
    m.zrtm_force_abort = abort;
    m.zhas_tsxldtrk = tracking;
    m.zGPR.data[0] = 7;
    m.zGPR.data[1] = 0;
    ASSERT_EQ(vector({0x0f,0xa2}), -1);
    ASSERT_EQ(m.zGPR.data[3] & ((1u << 4) | (1u << 11)), 0);
    ASSERT_EQ((m.zGPR.data[2] >> 16) & 1, tracking);
    ASSERT_EQ(vector({0xf2,0x0f,1,0xe8}), tracking ? -1 : 6);
    ASSERT_EQ(vector({0xf2,0x0f,1,0xe9}), tracking ? -1 : 6);
    ASSERT_EQ(vector({0x0f,1,0xd5}), abort ? 13 : 6);
    ASSERT_EQ(vector({0x0f,1,0xd6}), abort ? -1 : 6);
    const u64 initial = 0x12345678abcdef00ULL;
    m.zGPR.data[0] = initial;
    ASSERT_EQ(vector({0xc6,0xf8,0xa5}), abort ? -1 : 6);
    ASSERT_EQ(m.zGPR.data[0], initial);
    // A negative rel16 keeps the upper address bits.
    ASSERT_EQ(vector({0x66,0xc7,0xf8,0xf0,0xff}), abort ? -1 : 6);
    ASSERT_EQ(m.zRIP, abort ? 0xffff5 : 0x100000);
    ASSERT_EQ(m.zGPR.data[0], abort ? 0 : initial);
  }
  m.model_fini();
}

TEST(xbegin_fallback_status) {
  // SDM Vol. 1 Table 17-1 and Vol. 2D pp. 6-29–30. Both encodings
  // update EAX after checking the full fallback IP. Only long mode
  // specifies the high dword of RAX after this 32-bit write.
  for (auto mode : {x86::zRealMode, x86::zProtectedMode, x86::zCompatibilityMode, x86::zLongMode}) {
    x86::Model m;
    init_model(m);
    m.zcur_mode = mode;
    m.zrtm_force_abort = true;
    auto &cs = m.zSegCache.data[x86::SEG_CS];
    cs.zseg_l = mode == x86::zLongMode;
    cs.zseg_db = mode == x86::zProtectedMode || mode == x86::zCompatibilityMode;
    cs.zseg_limit = 0xffff;
    if (mode == x86::zRealMode || mode == x86::zProtectedMode) {
      m.zCR0 = mode == x86::zRealMode ? 0x30 : 0x31;
      m.zCR4 = m.zEFER = 0;
    }
    for (bool rel32 : {false, true}) for (bool over : {false, true}) {
      const bool prefix = rel32 == (mode == x86::zRealMode);
      const u8 code[] = {0x66, 0xc7, 0xf8, u8(over ? 0 : 0xf0), u8(over ? 0 : 0xff),
                         u8(over ? 0 : 0xff), u8(over ? 0 : 0xff)};
      const unsigned len = (rel32 ? 6 : 4) + prefix;
      const u64 start = 0x10000 - len;
      const u64 initial = 0x12345678abcdef00ULL;
      m.zGPR.data[0] = initial;
      m.zwrite_rflags(0xcd7);
      auto rc = run_code(m, start, code + !prefix, len, 1);
      if (over && mode != x86::zLongMode) {
        ASSERT_EQ(rc, RUN_FAULTED);
        ASSERT_EQ(m.zfault_vector, 13);
        ASSERT_EQ(m.zfault_error_code, 0);
        ASSERT_EQ(m.zRIP, start);
        ASSERT_EQ(m.zGPR.data[0], initial);
      } else {
        ASSERT_EQ(rc, RUN_OK);
        ASSERT_EQ(m.zRIP, over ? 0x10000 : 0xfff0);
        ASSERT_EQ(u32(m.zGPR.data[0]), 0);
        if (mode == x86::zLongMode) ASSERT_EQ(m.zGPR.data[0], 0);
      }
      ASSERT_EQ(m.zread_rflags(UNIT) & 0xcd5, 0xcd5);
    }
    m.model_fini();
  }
}

TEST(serialize_feature_and_prefixes) {
  x86::Model model;
  init_model(model);
  const u8 cpuid[] = {0x0F, 0xA2};
  const u8 serialize[] = {0x0F, 0x01, 0xE8};
  for (bool enabled : {true, false}) {
    if (!enabled) model.zenable_features_v4(UNIT);
    model.zGPR.data[0] = 7;
    model.zGPR.data[1] = 0;
    ASSERT_EQ(run_code(model, 0x100000, cpuid, sizeof(cpuid), 1), RUN_OK);
    ASSERT_EQ((model.zGPR.data[2] >> 14) & 1, enabled);
    ASSERT_EQ(run_code(model, 0x100000, serialize, sizeof(serialize), 1),
              enabled ? RUN_OK : RUN_FAULTED);
    if (!enabled) ASSERT_EQ(model.zfault_vector, 6);
    for (u8 prefix : {0x66, 0xF2, 0xF3}) {
      const u8 code[] = {prefix, 0x0F, 0x01, 0xE8};
      ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code), 1), RUN_FAULTED);
      ASSERT_EQ(model.zfault_vector, 6);
    }
  }
  model.model_fini();
}

// Low byte F0h, CCh, AAh enumerates all three-input combinations
// in order. Every result byte must be the truth table itself.
TEST(vptest_masks) {
  x86::Model m;
  init_model(m);
  m.zCR4 |= 1U << 18;
  m.zXCR0 = 0xe7;
  auto fill = [&](int i, u64 q) {
    u64 src[8];
    for (u64 &x : src) x = q;
    x86::bytes_to_bits(&m.zZMM.data[i], reinterpret_cast<const u8 *>(src), 64, 512);
  };
  fill(1, 0xcccccccccccccccc);
  fill(2, 0xaaaaaaaaaaaaaaaa);
  for (int ll : {0, 1, 2}) for (u8 p1 : {0x75, 0xf5}) {
    u8 code[] = {0x62, 0xf3, p1, u8(8 | (ll << 5)), 0x25, 0xc2, 0};
    m.zhas_avx512vl = false;
    if (ll < 2) {
      ASSERT_EQ(run_code(m, 0x100000, code, sizeof(code), 1), RUN_FAULTED);
      ASSERT_EQ(m.zfault_vector, 6);
      m.zhas_avx512vl = true;
    }
    for (int imm = 0; imm < 256; imm++) {
      code[6] = imm;
      fill(0, 0xf0f0f0f0f0f0f0f0);
      ASSERT_EQ(run_code(m, 0x100000, code, sizeof(code), 1), RUN_OK);
      u8 out[64];
      x86::bits_to_bytes(m.zZMM.data[0], out, 64);
      for (int i = 0; i < 64; i++) ASSERT_EQ(out[i], i < (16 << ll) ? imm : 0);
    }
  }
  m.zhas_avx512vl = true;
  // VPTESTNMD with a broadcast still writes one bit per dword.
  // The AND results alternate between 1 and 0. Replace k1 using
  // the old k1 as the input mask and clear all bits above KL.
  m.zGPR.data[7] = 0x200000;
  m.phys_mem.write64(0x200000, 1);
  fill(1, 0x0000000200000001);
  for (u8 p1 : {0x75, 0x76}) {
    const u8 test[] = {0x62, 0xf2, p1, 0x59, 0x27, 0x0f};
    m.zKREG.data[1] = 0xffffffffffff3333;
    ASSERT_EQ(run_code(m, 0x100000, test, sizeof(test), 1), RUN_OK);
    ASSERT_EQ(m.zKREG.data[1], p1 == 0x75 ? 0x1111 : 0x2222);
  }
  for (u8 op : {0x8f, 0x26, 0x27}) {
    const u8 code[] = {0x62, 0xf2, 0x75, 0x48, op, 0xc2};
    bool &enabled = op == 0x8f ? m.zhas_avx512_bitalg :
                    op == 0x26 ? m.zhas_avx512bw : m.zhas_avx512f;
    enabled = false;
    ASSERT_EQ(run_code(m, 0x100000, code, sizeof(code), 1), RUN_FAULTED);
    ASSERT_EQ(m.zfault_vector, 6);
    enabled = true;
    ASSERT_EQ(run_code(m, 0x100000, code, sizeof(code), 1), RUN_OK);
  }
  m.model_fini();
}

// VEX.128 VPCLMULQDQ checks a different CPUID bit from VEX.256
// and EVEX. The 128- and 256-bit EVEX forms also require AVX512VL.
TEST(packed_integer_extensions) {
  x86::Model m;
  init_model(m);
  m.zCR4 |= 1U << 18;
  m.zXCR0 = 0xe7;
  const u8 cpuid[] = {0x0f,0xa2};
  struct Form {
    bool &flag;
    u32 leaf, reg, bit;
    std::initializer_list<u8> code;
  };
  const Form forms[] = {
    {m.zhas_ssse3, 1,1,9, {0x0f,0x3a,0x0f,0xc2,8}},
    {m.zhas_ssse3, 1,1,9, {0x66,0x0f,0x3a,0x0f,0xc2,16}},
    {m.zhas_sse4_1, 1,1,19, {0x66,0x0f,0x38,0x10,0xca}},
    {m.zhas_sse4_1, 1,1,19, {0x66,0x0f,0x3a,0x0e,0xc2,0x81}},
    {m.zhas_sha, 7,3,29, {0x0f,0x38,0xc8,0xca}},
    {m.zhas_sha, 7,3,29, {0x0f,0x38,0xc9,0xca}},
    {m.zhas_sha, 7,3,29, {0x0f,0x38,0xca,0xca}},
    {m.zhas_sha, 7,3,29, {0x0f,0x3a,0xcc,0xca,3}},
    {m.zhas_sha, 7,3,29, {0x0f,0x38,0xcb,0xca}},
    {m.zhas_sha, 7,3,29, {0x0f,0x38,0xcc,0xca}},
    {m.zhas_sha, 7,3,29, {0x0f,0x38,0xcd,0xca}},
    {m.zhas_pclmulqdq, 1,1,1, {0x66,0x0f,0x3a,0x44,0xc2,0}},
    {m.zhas_pclmulqdq, 1,1,1, {0xc4,0xe3,0x71,0x44,0xc2,0}},
    {m.zhas_vpclmulqdq, 7,1,10, {0xc4,0xe3,0x75,0x44,0xc2,0}},
    {m.zhas_vpclmulqdq, 7,1,10, {0x62,0xf3,0x75,0x48,0x44,0xc2,0}},
    {m.zhas_avx512f, 7,3,16, {0x62,0xf1,0x75,0x48,0xdb,0xc2}},
    {m.zhas_avx512f, 7,3,16, {0x62,0xf3,0x75,0x48,0x44,0xc2,0}},
    {m.zhas_avx512bw, 7,3,30, {0x62,0xf1,0x75,0x48,0xe3,0xc2}},
    {m.zhas_avx512bw, 7,3,30, {0x62,0xf3,0x75,0x48,0x0f,0xc2,16}},
    {m.zhas_avx512vl, 7,3,31, {0x62,0xf1,0xf5,0x08,0xdf,0xc2}},
    {m.zhas_avx512vl, 7,3,31, {0x62,0xf3,0x75,0x28,0x44,0xc2,0}},
    {m.zhas_avx512_vbmi,      7,1, 1, {0x62,0xf2,0xf5,0x48,0x83,0xc2}},    // VPMULTISHIFTQB
    {m.zhas_avx512_bitalg,    7,1,12, {0x62,0xf2,0x7d,0x48,0x54,0xc2}},    // VPOPCNTB
    {m.zhas_avx512_vpopcntdq, 7,1,14, {0x62,0xf2,0xfd,0x48,0x55,0xc2}},    // VPOPCNTQ
    {m.zhas_avx512f,          7,3,16, {0x62,0xf1,0x7d,0x48,0x72,0xca,31}}, // VPROLD
    {m.zhas_avx512f,          7,3,16, {0x62,0xf2,0xf5,0x48,0x14,0xc2}},    // VPRORVQ
    {m.zhas_avx512_vbmi2,     7,1, 6, {0x62,0xf3,0xf5,0x48,0x70,0xc2,15}}, // VPSHLDW
    {m.zhas_avx512_vbmi2,     7,1, 6, {0x62,0xf2,0x75,0x48,0x71,0xc2}},    // VPSHLDVD
    {m.zhas_avx512_vbmi2,     7,1, 6, {0x62,0xf3,0xf5,0x48,0x73,0xc2,63}}, // VPSHRDQ
    {m.zhas_avx512_vbmi2,     7,1, 6, {0x62,0xf2,0xf5,0x48,0x72,0xc2}},    // VPSHRDVW
    {m.zhas_avx512vl,         7,3,31, {0x62,0xf2,0xf5,0x28,0x83,0xc2}},    // VPMULTISHIFTQB
    {m.zhas_avx512vl,         7,3,31, {0x62,0xf3,0x75,0x08,0x71,0xc2,3}},  // VPSHLDD
  };
  for (const auto &f : forms) {
    for (bool on : {false, true}) {
      f.flag = on;
      m.zGPR.data[0] = f.leaf;
      m.zGPR.data[1] = 0;
      ASSERT_EQ(run_code(m, 0x100000, cpuid, sizeof(cpuid), 1), RUN_OK);
      ASSERT_EQ((m.zGPR.data[f.reg] >> f.bit) & 1, on);
      ASSERT_EQ(run_code(m, 0x100000, f.code.begin(), f.code.size(), 1),
                on ? RUN_OK : RUN_FAULTED);
      if (!on) ASSERT_EQ(m.zfault_vector, 6);
    }
  }
  // All profiles leave PBNDKB unavailable including at CPL 0.
  m.zGPR.data[0] = 7;
  m.zGPR.data[1] = 1;
  ASSERT_EQ(run_code(m, 0x100000, cpuid, sizeof(cpuid), 1), RUN_OK);
  ASSERT_EQ(m.zGPR.data[3] & 2, 0UL);
  const u8 pbndkb[] = {0x0f,0x01,0xc7};
  ASSERT_EQ(run_code(m, 0x100000, pbndkb, sizeof(pbndkb), 1), RUN_FAULTED);
  ASSERT_EQ(m.zfault_vector, 6);
  m.model_fini();
}

// CPUID leaf 0 must return the same vendor ID on every invocation.
TEST(cpuid_vendor_id) {
  const u8 cpuid[] = {0x0F, 0xA2};
  for (bool amd : {false, true}) {
    x86::Model model;
    init_model(model);
    const char *vendor = amd ? "AuthenticAMD" : "GenuineIntel";
    if (amd) {
      // The configuration stores EBX, ECX, EDX from low to high.
      const u32 fields[] = {0x68747541, 0x444D4163, 0x69746E65}; // Auth, cAMD, enti
      x86::bytes_to_bits(&model.zcpuid_vendor_id, (const u8 *)fields, sizeof(fields), 96);
    }
    for (int i = 0; i < 2; i++) {
      model.zGPR.data[0] = model.zGPR.data[1] = 0;
      ASSERT_EQ(run_code(model, 0x100000, cpuid, sizeof(cpuid), 1), RUN_OK);
      // The string is returned in EBX, EDX, ECX order.
      u32 id[] = {(u32)model.zGPR.data[3], (u32)model.zGPR.data[2],
                  (u32)model.zGPR.data[1]};
      ASSERT_EQ(memcmp(id, vendor, sizeof(id)), 0);
    }
    model.model_fini();
  }
}

// AVX and AVX2 enumerate CPU capabilities. Changing the OS state
// affects OSXSAVE and the XSAVE area size, even when AVX cannot run.
TEST(cpuid_avx_state) {
  x86::Model model;
  init_model(model);
  model.zenable_features_v3(UNIT);
  const u8 cpuid[] = {0x0F, 0xA2};
  const u8 xsetbv[] = {0x0F, 0x01, 0xD1};
  const u8 vaddps[] = {0xC5, 0xF8, 0x58, 0xC0};
  auto query = [&](u32 leaf) {
    model.zGPR.data[0] = leaf;
    model.zGPR.data[1] = 0;
    return run_code(model, 0x100000, cpuid, sizeof(cpuid), 1);
  };
  for (u32 xcr0 : {7, 3, 7}) {
    model.zGPR.data[0] = xcr0;
    model.zGPR.data[1] = model.zGPR.data[2] = 0;
    ASSERT_EQ(run_code(model, 0x100000, xsetbv, sizeof(xsetbv), 1), RUN_OK);
    ASSERT_EQ(query(1), RUN_OK);
    ASSERT_EQ((model.zGPR.data[1] >> 26) & 7, 7U); // XSAVE, OSXSAVE, AVX
    ASSERT_EQ(query(7), RUN_OK);
    ASSERT_EQ((model.zGPR.data[3] >> 5) & 1, 1U);  // AVX2
    ASSERT_EQ(query(0xD), RUN_OK);
    ASSERT_EQ(model.zGPR.data[0], 7U);
    ASSERT_EQ(model.zGPR.data[3], xcr0 == 7 ? 832U : 576U);
    ASSERT_EQ(model.zGPR.data[1], 832U);
    ASSERT_EQ(run_code(model, 0x100000, vaddps, sizeof(vaddps), 1),
              xcr0 == 7 ? RUN_OK : RUN_FAULTED);
    if (xcr0 == 3) ASSERT_EQ(model.zfault_vector, 6);
  }
  model.zCR4 &= ~(1ULL << 18);
  ASSERT_EQ(query(1), RUN_OK);
  ASSERT_EQ((model.zGPR.data[1] >> 26) & 7, 5U);
  ASSERT_EQ(run_code(model, 0x100000, vaddps, sizeof(vaddps), 1), RUN_FAULTED);
  ASSERT_EQ(model.zfault_vector, 6);
  model.model_fini();
}

// SDM Vol. 1 Table 21-90 and APM Vol. 3 Fn8000_0001_EDX. SYSCALL
// follows the execution mode on Intel. NX stays set on both vendors.
TEST(cpuid_syscall_mode) {
  for (auto vendor : {x86::zVendor_Intel, x86::zVendor_AMD}) {
    for (auto mode : {x86::zRealMode, x86::zProtectedMode, x86::zCompatibilityMode, x86::zLongMode}) {
      x86::Model model;
      init_model(model);
      model.zvendor = vendor;
      model.zcur_mode = mode;
      auto &cs = model.zSegCache.data[x86::SEG_CS];
      cs.zseg_l = mode == x86::zLongMode;
      cs.zseg_db = mode == x86::zProtectedMode || mode == x86::zCompatibilityMode;
      cs.zseg_limit = 0xFFFF;
      if (mode == x86::zRealMode || mode == x86::zProtectedMode) {
        model.zCR0 = mode == x86::zRealMode ? 0x30 : 0x31;
        model.zCR4 = model.zEFER = 0;
      }
      const u8 cpuid[] = {0x0F, 0xA2};
      // KVM supplies the same CPUID entry for both code widths.
      for (bool guest : {false, true}) {
        model.zkvm_guest = guest;
        model.zGPR.data[0] = 0xFFFFFFFF80000001;
        model.zGPR.data[1] = model.zGPR.data[2] = model.zGPR.data[3] = ~0ULL;
        ASSERT_EQ(run_code(model, 0x5000, cpuid, sizeof(cpuid), 1), RUN_OK);
        bool bit = guest || vendor == x86::zVendor_AMD || mode == x86::zLongMode;
        ASSERT_EQ((model.zGPR.data[2] >> 11) & 1, bit);
        ASSERT_EQ((model.zGPR.data[2] >> 20) & 1, 1UL);
        for (int i = 0; i < 4; i++) ASSERT_EQ(model.zGPR.data[i] >> 32, 0UL);
      }
      model.model_fini();
    }
  }
}

// CR0.EM raises #UD before CR0.TS can raise #NM on processors configured
// to check EM. Test both encodings of VADDPS.
TEST(vex_em_configuration) {
  const u8 vex[] = {0xC5, 0xF8, 0x58, 0xC0};
  const u8 evex[] = {0x62, 0xF1, 0x7C, 0x48, 0x58, 0xC0};
  for (bool use_evex : {false, true}) {
    for (bool check_em : {false, true}) {
      x86::Model model;
      init_model(model);
      model.zCR4 |= 1ULL << 18;
      model.zXCR0 = 0xE7;
      model.zCR0 |= 4;
      model.zcpu_vex_em_ud = check_em;
      for (bool ts : {false, true}) {
        if (ts) model.zCR0 |= 8;
        ASSERT_EQ(run_code(model, 0x5000, use_evex ? evex : vex,
                           use_evex ? sizeof(evex) : sizeof(vex), 1),
                  check_em || ts ? RUN_FAULTED : RUN_OK);
        if (check_em || ts) ASSERT_EQ(model.zfault_vector, check_em ? 6 : 7);
      }
      model.model_fini();
    }
  }
}

// Loading a null selector clears the segment base unless the processor is
// configured to keep it, like AMD processors before NullSelectorClearsBase.
TEST(null_selector_base_configuration) {
  for (bool keep : {false, true}) {
    x86::Model model;
    init_model(model);
    model.zcpu_null_selector_keeps_base = keep;
    model.zSegCache.data[x86::SEG_FS].zseg_base = 0x123456789000ULL;
    model.zGPR.data[0] = 0;
    const u8 mov_fs_ax[] = {0x8E, 0xE0};
    ASSERT_EQ(run_code(model, 0x5000, mov_fs_ax, sizeof(mov_fs_ax), 1), RUN_OK);
    ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_FS].zseg_base, keep ? 0x123456789000ULL : 0UL);
    model.model_fini();
  }
}

// The CPUID bit describes the hardware even while CR4 disables it.
// Test the feature gate independently of the software enable and check
// that a failed write leaves the old segment base intact.
TEST(cpuid_fsgsbase) {
  x86::Model model;
  init_model(model);
  const u8 cpuid[] = {0x0F, 0xA2};
  for (bool hw : {false, true}) for (bool os : {false, true}) {
    model.zhas_fsgsbase = hw;
    model.zCR4 = (model.zCR4 & ~(1ULL << 16)) | (u64(os) << 16);
    model.zGPR.data[0] = 7;
    model.zGPR.data[1] = 0;
    ASSERT_EQ(run_code(model, 0x100000, cpuid, sizeof(cpuid), 1), RUN_OK);
    ASSERT_EQ(model.zGPR.data[3] & 1, hw);
    for (int op = 0; op < 4; op++) {
      const u8 code[] = {0xF3, 0x48, 0x0F, 0xAE, u8(0xC0 | (op << 3))};
      auto &base = model.zSegCache.data[op & 1 ? x86::SEG_GS : x86::SEG_FS].zseg_base;
      base = 0x123456789ABC;
      model.zGPR.data[0] = 0x800000000000; // 57-bit canonical, outside 48 bits
      ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code), 1),
                hw && os && op < 2 ? RUN_OK : RUN_FAULTED);
      if (!hw || !os) ASSERT_EQ(model.zfault_vector, 6);
      else if (op >= 2) ASSERT_EQ(model.zfault_vector, 13);
      else ASSERT_EQ(model.zGPR.data[0], base);
      ASSERT_EQ(base, 0x123456789ABCUL);
    }
  }
  model.model_fini();
}

// A write to IA32_TIME_STAMP_COUNTER changes the architectural epoch.
// The raw counter still drives system timers and continues advancing.
TEST(tsc_msr) {
  x86::Model model;
  init_model(model);
  model.zsystem_mode = model.za20_enabled = true;
  model.tsc = 0x10203040;
  const u8 wrmsr[] = {0x0F,0x30};
  model.zGPR.data[0] = 0xFFFFFFF0;
  model.zGPR.data[1] = 0x10;
  model.zGPR.data[2] = 0x89ABCDEF;
  ASSERT_EQ(run_code(model, 0x100000, wrmsr, sizeof(wrmsr), 1), RUN_OK);
  ASSERT_EQ(model.tsc, 0x10203040);
  model.tsc += 0x20;
  const u8 rdmsr[] = {0x0F,0x32};
  const u8 rdtsc[] = {0x0F,0x31};
  const u8 rdtscp[] = {0x0F,0x01,0xF9};
  for (const u8 *op : {rdmsr, rdtsc, rdtscp}) {
    model.zGPR.data[0] = model.zGPR.data[2] = ~0ULL;
    ASSERT_EQ(run_code(model, 0x100000, op, op == rdtscp ? 3 : 2, 1), RUN_OK);
    ASSERT_EQ(model.zGPR.data[0], 0x10);
    ASSERT_EQ(model.zGPR.data[2], 0x89ABCDF0);
  }
  model.model_fini();
}

// CR4.TSD restricts a supported RDTSCP at CPL 3. Without RDTSCP
// support, #UD takes priority. The simulated clock allows comparing
// every bit of the timestamp independently of the KVM host clock.
TEST(cpuid_rdtscp) {
  const u8 cpuid[] = {0x0F, 0xA2};
  const u8 rdtscp[] = {0x0F, 0x01, 0xF9};
  for (bool hw : {false, true}) for (bool tsd : {false, true}) for (int cpl : {0, 3}) {
    x86::Model model;
    init_model(model);
    model.zhas_rdtscp = hw;
    model.zcur_cpl = cpl;
    model.zCR0 &= ~(1ULL << 31); // allow CPL 3 instruction fetch
    if (tsd) model.zCR4 |= 4;
    model.zGPR.data[0] = 0x80000001;
    ASSERT_EQ(run_code(model, 0x100000, cpuid, sizeof(cpuid), 1), RUN_OK);
    ASSERT_EQ((model.zGPR.data[2] >> 27) & 1, hw);
    const bool allowed = hw && (!tsd || cpl == 0);
    // The simulated TSC requires system mode. Enable A20 so the
    // successful cases fetch the three-byte instruction at 1 MiB.
    model.za20_enabled = true;
    model.zsystem_mode = allowed; // faults return to the caller without an IDT
    model.tsc = 0x89ABCDEF01234567;
    model.zmsr_write(0xC0000103, 0xFEDCBA98);
    model.zGPR.data[0] = model.zGPR.data[1] = model.zGPR.data[2] = ~0ULL;
    ASSERT_EQ(run_code(model, 0x100000, rdtscp, sizeof(rdtscp), 1), allowed ? RUN_OK : RUN_FAULTED);
    ASSERT_EQ(model.zRIP, allowed ? 0x100003 : 0x100000);
    if (!allowed) ASSERT_EQ(model.zfault_vector, hw ? 13 : 6);
    ASSERT_EQ(model.zGPR.data[0], allowed ? 0x01234567 : ~0ULL);
    ASSERT_EQ(model.zGPR.data[1], allowed ? 0xFEDCBA98 : ~0ULL);
    ASSERT_EQ(model.zGPR.data[2], allowed ? 0x89ABCDEF : ~0ULL);
    model.model_fini();
  }
}

// The v1 profile lacks the three register reads in Group 9. In
// particular F3 /7 requires RDPID even on a machine with RDTSCP.
TEST(group9_read_features) {
  x86::Model model;
  init_model(model);
  model.zenable_features_v1(UNIT);
  const u8 cpuid[] = {0x0F,0xA2};
  model.zGPR.data[0] = 1;
  ASSERT_EQ(run_code(model, 0x100000, cpuid, sizeof(cpuid), 1), RUN_OK);
  ASSERT_EQ((model.zGPR.data[1] >> 30) & 1, 0); // RDRAND
  model.zGPR.data[0] = 7;
  model.zGPR.data[1] = 0;
  ASSERT_EQ(run_code(model, 0x100000, cpuid, sizeof(cpuid), 1), RUN_OK);
  ASSERT_EQ((model.zGPR.data[3] >> 18) & 1, 0); // RDSEED
  ASSERT_EQ((model.zGPR.data[1] >> 22) & 1, 0); // RDPID
  for (int op = 0; op < 3; op++) {
    const u8 code[] = {0xF3,0x0F,0xC7,u8(op == 0 ? 0xF3 : 0xFB)};
    model.zGPR.data[3] = 0x123456789ABCDEF0;
    const int skip = op != 2;
    ASSERT_EQ(run_code(model, 0x100000, code + skip, sizeof(code) - skip, 1), RUN_FAULTED);
    ASSERT_EQ(model.zfault_vector, 6);
    ASSERT_EQ(model.zRIP, 0x100000);
    ASSERT_EQ(model.zGPR.data[3], 0x123456789ABCDEF0);
  }
  model.model_fini();
}

// The default KVM quirk treats MONITOR and MWAIT as hints at CPL 0.
// Check the model's disabled path against the CPUID bits directly.
TEST(cpuid_monitor_mwait_disabled) {
  x86::Model model;
  init_model(model);
  const u8 cpuid[] = {0x0F, 0xA2};
  model.zGPR.data[0] = 1;
  ASSERT_EQ(run_code(model, 0x100000, cpuid, sizeof(cpuid), 1), RUN_OK);
  ASSERT_EQ((model.zGPR.data[1] >> 3) & 1, 0UL);
  model.zGPR.data[0] = 7;
  model.zGPR.data[1] = 1;
  ASSERT_EQ(run_code(model, 0x100000, cpuid, sizeof(cpuid), 1), RUN_OK);
  ASSERT_EQ((model.zGPR.data[2] >> 23) & 1, 0UL);
  for (u8 op : {0xC8, 0xC9}) {
    const u8 code[] = {0x0F, 0x01, op};
    model.zGPR.data[0] = op == 0xC8 ? 0x100000 : 0;
    model.zGPR.data[1] = model.zGPR.data[2] = 0;
    ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code), 1), RUN_FAULTED);
    ASSERT_EQ(model.zfault_vector, 6);
    ASSERT_EQ(model.zRIP, 0x100000UL);
  }
  model.model_fini();
}

// SDM Vol. 1 Table 21-22, Vol. 2A pp. 3-163–167 and Table 2-31.
// Neither differential test host has this optional GPR feature.
TEST(cmpccxadd) {
  x86::Model m;
  init_model(m);
  ASSERT_EQ(m.zhas_cmpccxadd, true);
  m.zenable_features_v4(UNIT);
  ASSERT_EQ(m.zhas_cmpccxadd, false);
  m.zhas_avx_vnni = m.zhas_avx512_bf16 = false;
  m.zCR0 |= 0xC; // EM and TS
  m.zCR4 &= ~((1ULL << 18) | (1ULL << 9)); // no OSXSAVE or OSFXSR
  m.zXCR0 = 1;
  constexpr u64 ip = 0x100000, addr = 0x200000;
  auto run = [&](std::initializer_list<u8> code) {
    return run_code(m, ip, code.begin(), code.size(), 1) == RUN_FAULTED
           ? int(m.zfault_vector) : -1;
  };
  for (bool enabled : {false, true}) {
    m.zhas_cmpccxadd = enabled;
    for (int sub : {0, 1}) {
      m.zGPR.data[0] = 7;
      m.zGPR.data[1] = sub;
      ASSERT_EQ(run({0x0F,0xA2}), -1);
      ASSERT_EQ(m.zGPR.data[0], enabled ? (sub ? 0x80U : 1U) : 0U);
    }
    m.zGPR.data[7] = 0x400000;
    ASSERT_EQ(run({0xC4,0xE2,0x71,0xE4,0x07}), enabled ? 14 : 6);
  }

  // Expected flags of old - cmp. Cover both outcomes of each condition,
  // including signed overflow, unsigned borrow and opposite parities.
  for (bool wide : {false, true}) {
    u64 mask = wide ? ~0ULL : 0xFFFFFFFF;
    u64 sign = (mask >> 1) + 1;
    constexpr u64 sentinel = 0xA5A5A5A500000000;
    struct Row { u64 old, cmp, flags; };
    const Row rows[] = {{3,3,0x44}, {0,1,0x95}, {1,0,0}, {mask,0,0x84},
                        {sign,1,0x814}, {sign-1,mask,0x885}};
    for (auto [old, cmp, flags] : rows) {
      bool less = (old ^ sign) < (cmp ^ sign);
      bool even_cc[] = {bool(flags & 0x800), old < cmp, old == cmp, old <= cmp,
                        bool(flags & 0x80), bool(flags & 4), less, less || old == cmp};
      for (unsigned cc = 0; cc < 16; cc++) {
        m.phys_mem.write64(addr, (sentinel & ~mask) | old);
        m.zGPR.data[7] = addr;
        m.zGPR.data[0] = cmp | (sentinel & ~mask);
        m.zGPR.data[1] = 7;
        m.zDF = 1;
        ASSERT_EQ(run({0xC4,0xE2,u8(wide ? 0xF1 : 0x71),u8(0xE0 + cc),0x07}), -1);
        bool add = even_cc[cc / 2] != bool(cc & 1);
        ASSERT_EQ(m.phys_mem.read64(addr), (sentinel & ~mask) | ((old + (add ? 7 : 0)) & mask));
        ASSERT_EQ(m.zGPR.data[0], old);
        ASSERT_EQ(m.zGPR.data[1], 7U);
        ASSERT_EQ(m.zDF, 1U);
        ASSERT_EQ(m.zCF | m.zPF<<2 | m.zAF<<4 | m.zZF<<6 | m.zSF<<7 | m.zOF<<11, flags);
      }
    }
  }
  // Both source registers may alias the base. Extended registers also
  // apply to the SIB index, memory base, comparison and addend.
  m.phys_mem.write64(addr, 3);
  m.zGPR.data[0] = addr;
  ASSERT_EQ(run({0xC4,0xE2,0xF9,0xE5,0}), -1); // cmpnzxadd [rax],rax,rax
  ASSERT_EQ(m.zGPR.data[0], 3U);
  ASSERT_EQ(m.phys_mem.read64(addr), addr + 3);
  m.zGPR.data[9] = 1;
  m.zGPR.data[10] = 8;
  m.zGPR.data[12] = addr - 16;
  ASSERT_EQ(run({0xC4,0x02,0xA9,0xE5,0x4C,0x14,8}), -1); // cmpnzxadd [r12+r10+8],r9,r10
  ASSERT_EQ(m.phys_mem.read64(addr), addr + 11);
  ASSERT_EQ(m.zGPR.data[9], addr + 3);
  m.zGPR.data[7] = (1ULL << 60) | addr;
  ASSERT_EQ(run({0x67,0xC4,0xE2,0x71,0xE4,0x07}), -1);
  ASSERT_EQ(m.zGPR.data[0], addr + 11);

  m.zGPR.data[7] = 0x400000;
  for (u8 pre : {0xF0,0xF2,0xF3,0x66,0x48})
    ASSERT_EQ(run({pre,0xC4,0xE2,0x71,0xE4,0x07}), 6);
  for (u8 b : {0x70,0x72,0x73,0x75})
    ASSERT_EQ(run({0xC4,0xE2,b,0xE4,0x07}), 6);
  ASSERT_EQ(run({0xC4,0xE2,0x71,0xE4,0xC0}), 6);
  for (auto mode : {x86::zProtectedMode, x86::zCompatibilityMode}) {
    m.zcur_mode = mode;
    ASSERT_EQ(run({0xC4,0xE2,0x71,0xE4,0x07}), 6);
  }
  m.zcur_mode = x86::zLongMode;
  m.zGPR.data[5] = m.zGPR.data[7] = 1ULL << 60;
  ASSERT_EQ(run({0xC4,0xE2,0x71,0xE4,0x07}), 13);
  ASSERT_EQ(run({0xC4,0xE2,0x71,0xE4,0x45,0}), 12);

  // Even a false condition writes the original value. With WP enabled
  // the fault must precede any change to flags, RAX or the target word.
  m.phys_mem.write64(0x3008, addr | 0x81);
  m.z__tlb_flush(UNIT);
  m.phys_mem.write64(addr, 3);
  m.zGPR.data[7] = addr;
  m.zGPR.data[0] = 8;
  m.zZF = 1;
  ASSERT_EQ(run({0xC4,0xE2,0x71,0xE4,0x07}), 14);
  ASSERT_EQ(m.zfault_error_code, 3U);
  ASSERT_EQ(m.zRIP, ip);
  ASSERT_EQ(m.zZF, 1U);
  ASSERT_EQ(m.zGPR.data[0], 8U);
  ASSERT_EQ(m.phys_mem.read64(addr), 3U);

  m.phys_mem.write64(0x1000, 0x2007);
  m.phys_mem.write64(0x2000, 0x3007);
  m.phys_mem.write64(0x3000, 0x87);
  m.phys_mem.write64(0x3008, addr | 0x87);
  m.z__tlb_flush(UNIT);
  m.zcur_cpl = 3;
  m.zCR0 |= 1U << 18;
  m.zAC_flag = 1;
  m.zGPR.data[7] = addr + 4;
  ASSERT_EQ(run({0xC4,0xE2,0x71,0xE4,0x07}), -1);
  ASSERT_EQ(run({0xC4,0xE2,0xF1,0xE4,0x07}), 17);
  m.zGPR.data[7] = 0x3FFFFF;
  ASSERT_EQ(run({0xC4,0xE2,0x71,0xE4,0x07}), 17);
  m.zAC_flag = 0;
  ASSERT_EQ(run({0xC4,0xE2,0x71,0xE4,0x07}), 14);
  ASSERT_EQ(m.zfault_error_code, 6U);
  ASSERT_EQ(m.zCR2, 0x400000U);
  m.model_fini();
}

// SDM Vol. 1 §21.1.3 distinguishes a hole inside a CPUID range
// from a query beyond its end. The highest basic leaf changes with
// the AMX profile, and the extended range uses the same fallback.
TEST(cpuid_leaf_ranges) {
  x86::Model model;
  init_model(model);
  auto query = [&](u32 leaf, u32 sub = 0) {
    const u8 cpuid[] = {0x0F, 0xA2};
    model.zGPR.data[0] = 0xFFFFFFFF00000000ULL | leaf;
    model.zGPR.data[1] = 0xFFFFFFFF00000000ULL | sub;
    return run_code(model, 0x100000, cpuid, sizeof(cpuid), 1);
  };
  for (bool amx : {true, false}) {
    if (!amx) model.zenable_features_v1(UNIT);
    const u32 last = amx ? 0x1E : 0x16;
    for (auto vendor : {x86::zVendor_Intel, x86::zVendor_AMD}) {
      model.zvendor = vendor;
      ASSERT_EQ(query(0), RUN_OK);
      ASSERT_EQ(model.zGPR.data[0], last);
      ASSERT_EQ(query(0x80000000), RUN_OK);
      ASSERT_EQ(model.zGPR.data[0], 0x80000008U);
      ASSERT_EQ(query(last), RUN_OK);
      const auto &r = model.zGPR.data;
      ASSERT_EQ(r[3], amx ? 0x4010 : 1000);
      const u64 expected[] = {r[0], r[1], r[2], r[3]};
      for (u32 leaf : {last + 1, 0x7FFFFFFFU, 0x80000009U, 0xFFFFFFFFU}) {
        ASSERT_EQ(query(leaf), RUN_OK);
        for (unsigned i = 0; i < 4; i++)
          ASSERT_EQ(r[i], vendor == x86::zVendor_Intel ? expected[i] : 0);
      }
      // The last extended leaf remains reachable. MONITOR, XSAVE and
      // processor trace expose no information in the v1 profile.
      ASSERT_EQ(query(0x80000008), RUN_OK);
      ASSERT_EQ(r[0] & 0xFF, 39);
      ASSERT_EQ(query(7, 2), RUN_OK);
      ASSERT_EQ(r[0] | r[1] | r[2] | r[3], 0);
      if (!amx) {
        for (u32 leaf : {5, 0xD, 0x14}) {
          ASSERT_EQ(query(leaf), RUN_OK);
          ASSERT_EQ(r[0] | r[1] | r[2] | r[3], 0);
        }
      }
    }
  }
  model.model_fini();
}

// SDM Vol. 1 Table 21-2. Write the control MSRs through the instruction
// decoder, then ask CPUID about the state that software can observe.
TEST(cpuid_control_msrs) {
  x86::Model m;
  init_model(m);
  const u8 wrmsr[] = {0x0F, 0x30};
  const u8 cpuid[] = {0x0F, 0xA2};
  auto write = [&](u32 msr, u32 value) {
    m.zGPR.data[1] = msr;
    m.zGPR.data[0] = value;
    m.zGPR.data[2] = 0;
    return run_code(m, 0x100000, wrmsr, sizeof(wrmsr), 1);
  };
  auto query = [&](u32 leaf) {
    m.zGPR.data[0] = leaf;
    m.zGPR.data[1] = 0;
    return run_code(m, 0x100000, cpuid, sizeof(cpuid), 1);
  };
  for (auto vendor : {x86::zVendor_Intel, x86::zVendor_AMD}) {
    m.zvendor = vendor;
    for (bool enabled : {false, true}) {
      ASSERT_EQ(write(0x1B, enabled ? 0xFEE00900 : 0xFEE00100), RUN_OK);
      ASSERT_EQ(query(1), RUN_OK);
      ASSERT_EQ((m.zGPR.data[2] >> 9) & 1, enabled);
      // APM Vol. 3 pp. 652–653. The repeated bits include MSR,
      // required for RDMSR and WRMSR, and the live APIC bit.
      constexpr u32 shared = 0x0183F3FF;
      u32 basic = m.zGPR.data[2] & shared;
      ASSERT_EQ((basic >> 5) & 1, 1U);
      ASSERT_EQ(query(0x80000001), RUN_OK);
      ASSERT_EQ(m.zGPR.data[2] & shared, vendor == x86::zVendor_AMD ? basic : 0U);
    }
  }
  m.zvendor = x86::zVendor_Intel;
  for (bool limited : {true, false}) {
    ASSERT_EQ(write(0x1A0, limited ? 0x400001 : 1), RUN_OK);
    ASSERT_EQ(query(0), RUN_OK);
    ASSERT_EQ(m.zGPR.data[0], limited ? 2 : 0x1E);
    ASSERT_EQ(query(0x80000000), RUN_OK);
    ASSERT_EQ(m.zGPR.data[0], 0x80000008U);
    ASSERT_EQ(query(0x1E), RUN_OK);
    ASSERT_EQ(m.zGPR.data[3], limited ? 0x00F0B5FF : 0x4010);
  }
  m.model_fini();
}

TEST(cpuid_profile_reset) {
  x86::Model model;
  init_model(model);
  const u8 cpuid[] = {0x0F, 0xA2};
  for (bool v2 : {false, true}) {
    model.zenable_features_all(UNIT);
    model.zhas_la57 = model.zhas_smap = true;
    model.zCR4 |= (1UL << 12) | (1UL << 13) | (1UL << 16) | (1UL << 21);
    if (v2) model.zenable_features_v2(UNIT);
    else model.zenable_features_v1(UNIT);
    // Preserve PAE and FSGSBASE, and VMXE only where still supported.
    ASSERT_EQ(model.zCR4, 0x10620UL | (u64(v2) << 13));
    const u8 mov_cr4[] = {0x0f,0x22,0xe0};
    model.zGPR.data[0] = model.zCR4;
    ASSERT_EQ(run_code(model, 0x100000, mov_cr4, sizeof(mov_cr4), 1), RUN_OK);
    model.zGPR.data[0] = 1;
    model.zGPR.data[1] = 0;
    ASSERT_EQ(run_code(model, 0x100000, cpuid, sizeof(cpuid), 1), RUN_OK);
    ASSERT_EQ((model.zGPR.data[1] >> 26) & 7, u64(v2));
  }
  model.model_fini();
}

// SDM Vol. 2A p. 3-207. CRC32 has the SSE4.2 feature bit, but no
// dependence on OSFXSR. A disabled instruction faults before paging.
TEST(crc32_sse42) {
  x86::Model model;
  init_model(model);
  model.zCR4 &= ~(1ULL << 9);
  const u8 cpuid[] = {0x0F, 0xA2};
  const u8 crc[] = {0xF2, 0x0F, 0x38, 0xF0, 0x07};
  for (bool enabled : {false, true}) {
    model.zhas_sse4_2 = enabled;
    model.zGPR.data[0] = 1;
    model.zGPR.data[1] = 0;
    ASSERT_EQ(run_code(model, 0x100000, cpuid, sizeof(cpuid), 1), RUN_OK);
    ASSERT_EQ((model.zGPR.data[1] >> 20) & 1, enabled);
    model.zGPR.data[0] = 0xFFFFFFFF00000000;
    model.zGPR.data[7] = 0x400000;
    ASSERT_EQ(run_code(model, 0x100000, crc, sizeof(crc), 1), RUN_FAULTED);
    ASSERT_EQ(model.zfault_vector, enabled ? 14 : 6);
    ASSERT_EQ(model.zGPR.data[0], 0xFFFFFFFF00000000UL);
    model.zGPR.data[7] = 0x200000;
    model.phys_mem.write8(0x200000, 1);
    ASSERT_EQ(run_code(model, 0x100000, crc, sizeof(crc), 1), enabled ? RUN_OK : RUN_FAULTED);
    ASSERT_EQ(model.zGPR.data[0], enabled ? 0xF26B8303UL : 0xFFFFFFFF00000000UL);
  }
  model.model_fini();
}

TEST(wbinvd) {
  x86::Model model;
  init_model(model);

  // wbinvd (0F 09) should be a NOP at CPL=0
  // hlt
  u8 code[] = { 0x0F, 0x09, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);

  model.model_fini();
}

TEST(clts) {
  x86::Model model;
  init_model(model);

  // Set TS bit in CR0
  model.zCR0 = (u64)model.zCR0 | (1UL << 3);

  // clts (0F 06); mov rax, cr0; hlt
  u8 code[] = { 0x0F, 0x06, 0x0F, 0x20, 0xC0, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ(((u64)model.zCR0 >> 3) & 1, 0UL); // TS should be cleared

  model.model_fini();
}

// =========================================================================
// String I/O tests (INS/OUTS)
// =========================================================================

TEST(insb_single) {
  // INSB reads a byte from port DX and stores to [RDI], then increments RDI
  x86::Model model;
  init_model(model);

  // Port 0x80 (debug port) reads as 0xFF
  model.zGPR.data[2] = 0x80;     // RDX = port
  model.zGPR.data[7] = 0x200000; // RDI = destination
  model.zDF = 0;                  // DF=0 (forward)

  // insb (6C); hlt
  u8 code[] = { 0x6C, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ(model.phys_mem.read8(0x200000), 0xFF);
  ASSERT_EQ((u64)model.zGPR.data[7], 0x200001UL); // RDI incremented by 1
}

TEST(outsb_single) {
  // OUTSB reads a byte from [RSI] and outputs to port DX, then increments RSI
  x86::Model model;
  init_model(model);

  model.phys_mem.write8(0x200000, 0x42);
  model.zGPR.data[2] = 0x80;     // RDX = port
  model.zGPR.data[6] = 0x200000; // RSI = source
  model.zDF = 0;

  // outsb (6E); hlt
  u8 code[] = { 0x6E, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[6], 0x200001UL); // RSI incremented by 1
}

// SDM Vol. 1 §3.3.7.1 and APM Vol. 3 §1.2.4 ignore the SS override
// in 64-bit mode. The KVM emulator preserves it for string I/O.
// See docs/review-out.md for the differential probe and counters.
TEST(outs_ignored_ss_override) {
  x86::Model model;
  init_model(model);
  constexpr u64 bad = 0x0100000000000000;
  for (u8 op : {0x6E, 0x6F}) for (bool rep : {false, true}) {
    const u8 code[] = {0xF3, 0x36, op};
    model.zGPR.data[1] = 2;
    model.zGPR.data[2] = 0x80;
    model.zGPR.data[6] = bad;
    ASSERT_EQ(run_code(model, 0x100000, code + !rep, sizeof(code) - !rep, 1), RUN_FAULTED);
    ASSERT_EQ(model.zfault_vector, 13);
    ASSERT_EQ(model.zRIP, 0x100000UL);
    ASSERT_EQ(model.zGPR.data[1], 2UL);
    ASSERT_EQ(model.zGPR.data[6], bad);
  }
  model.model_fini();
}

// Only the intercepted OUTS uses the last override. Native OUTS
// and ordinary LODS both retain the earlier FS or GS base.
TEST(outs_segment_order) {
  for (bool guest : {false, true}) for (bool gs : {false, true})
    for (bool reverse : {false, true}) for (u8 op : {0x6E, 0x6F, 0xAC, 0xAD}) {
      x86::Model model;
      init_model(model);
      model.zkvm_guest = guest;
      model.phys_mem.write64(0x3000, 0); // unmap the low 2 MiB
      model.zSegCache.data[gs ? x86::SEG_GS : x86::SEG_FS].zseg_base = 0x300000;
      model.zGPR.data[2] = 0x80;
      model.zGPR.data[6] = 3;
      const u8 seg = gs ? 0x65 : 0x64;
      const u8 cs = 0x2E;
      const u8 code[] = {reverse ? cs : seg, reverse ? seg : cs, op};
      const bool fault = guest && !reverse && op < 0xAC;
      ASSERT_EQ(run_code(model, 0x200000, code, sizeof(code), 1), fault ? RUN_FAULTED : RUN_OK);
      if (fault) ASSERT_EQ(model.zfault_vector, 14);
      ASSERT_EQ(model.zGPR.data[6], fault ? 3 : (op & 1) ? 7 : 4);
      model.model_fini();
    }
}

TEST(outs_reads_only_operand_width) {
  // SDM Vol.2B OUTS, pp.4-173--4-176: the source is exactly one byte,
  // word or dword. A valid final element must not read beyond its segment
  // or into an unmapped page, including with a source segment override.
  for (unsigned width : {8u, 16u, 32u})
    for (bool paged : {false, true})
      for (bool override_seg : {false, true})
        for (bool backwards : {false, true}) {
          x86::Model model;
          init_model(model);
          unsigned bytes = width / 8;
          u64 base, offset;
          if (paged) {
            // The first 2 MiB are mapped; the following page is absent.
            model.phys_mem.write64(0x3008, 0);
            base = override_seg ? 0x10000 : 0;
            model.zSegCache.data[x86::SEG_FS].zseg_base = base;
            offset = 0x200000 - base - bytes;
          } else {
            model.zcur_mode = x86::zProtectedMode;
            model.zCR0 = 0x31;
            model.zCR4 = model.zEFER = 0;
            model.zSegCache.data[x86::SEG_CS].zseg_l = 0;
            model.zSegCache.data[x86::SEG_CS].zseg_db = 1;
            model.zSegCache.data[x86::SEG_CS].zseg_limit = 0x3fffff;
            unsigned seg = override_seg ? x86::SEG_FS : x86::SEG_DS;
            auto &cache = model.zSegCache.data[seg];
            base = override_seg ? 0x30000 : 0x20000;
            cache.zseg_base = base;
            cache.zseg_limit = 0xffff;
            cache.zseg_present = cache.zseg_s = 1;
            cache.zseg_type = 3;
            model.zSegReg.data[seg] = 0x10;
            offset = 0x10000 - bytes;
          }
          for (unsigned i = 0; i < bytes; ++i)
            model.phys_mem.write8(base + offset + i, 0x5a + i * 11);
          u8 code[3];
          unsigned len = 0;
          if (override_seg) code[len++] = 0x64;
          if (width == 16) code[len++] = 0x66;
          code[len++] = width == 8 ? 0x6e : 0x6f;
          model.phys_mem.write_bytes(0x100000, code, len);
          model.zRIP = 0x100000;
          model.zGPR.data[2] = 0x3ff; // UART scratch register, no TX output.
          model.zGPR.data[6] = offset;
          model.zDF = backwards;
          model.zCF = model.zOF = 1;
          u64 flags = model.zread_rflags(UNIT);
          model.zstep(UNIT);
          ASSERT_EQ(model.zfault_pending, false);
          ASSERT_EQ(model.uart.read(0x3ff), 0x5a);
          ASSERT_EQ((u64)model.zGPR.data[6], backwards ? offset - bytes : offset + bytes);
          ASSERT_EQ(model.zread_rflags(UNIT), flags);

          // Moving the operand one byte forward must fault before output
          // or index advancement, with the real failing page in CR2.
          model.uart.write(0x3ff, 0xa6);
          model.zRIP = 0x100000;
          model.zGPR.data[6] = offset + 1;
          model.zstep(UNIT);
          ASSERT_EQ(model.zfault_pending, true);
          ASSERT_EQ((unsigned)model.zfault_vector, paged ? 14u : 13u);
          ASSERT_EQ(model.uart.read(0x3ff), 0xa6);
          ASSERT_EQ((u64)model.zGPR.data[6], offset + 1);
          if (paged) ASSERT_EQ((u64)model.zCR2, 0x200000);
        }
}

TEST(rep_insb) {
  // REP INSB: read 4 bytes from port 0x80 to [RDI], decrementing RCX each time
  x86::Model model;
  init_model(model);

  model.zGPR.data[2] = 0x80;     // RDX = port
  model.zGPR.data[7] = 0x200000; // RDI = destination
  model.zGPR.data[1] = 4;        // RCX = count
  model.zDF = 0;

  // rep insb (F3 6C); hlt
  u8 code[] = { 0xF3, 0x6C, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[1], 0UL);        // RCX = 0
  ASSERT_EQ((u64)model.zGPR.data[7], 0x200004UL); // RDI advanced by 4
  // All 4 bytes should be 0xFF (from port 0x80)
  ASSERT_EQ(model.phys_mem.read32(0x200000), 0xFFFFFFFFUL);
}

// SDM Vol. 2B pp. 4-30–31 and Vol. 3A Table 7-7. Use the memory
// width even when the result or the encoded immediate has another size.
TEST(mov_alignment) {
  x86::Model m;
  init_model(m);
  m.phys_mem.write64(0x1000, 0x2007);
  m.phys_mem.write64(0x2000, 0x3007);
  m.phys_mem.write64(0x3000, 0x87);
  m.phys_mem.write64(0x3008, 0x200087);
  constexpr u64 am = 1ULL << 18;
  constexpr u64 data = 0x887766554433ffff;
  m.zcur_cpl = 3;
  m.zCR0 |= am;
  m.zAC_flag = 1;
  m.zCR2 = 0x1234;
  m.zSegReg.data[x86::SEG_ES] = 0x23;
  auto run = [&](std::initializer_list<u8> code, u64 addr = 0x200001) {
    m.zGPR.data[0] = 0x12345678;
    m.zGPR.data[7] = addr;
    return run_code(m, 0x100000, code.begin(), code.size(), 1) == RUN_FAULTED
           ? int(m.zfault_vector) : -1;
  };
  m.phys_mem.write64(0x200001, data);
  ASSERT_EQ(run({0x66,0x8b,7}), 17);
  ASSERT_EQ(m.zfault_error_code, 0);
  ASSERT_EQ(m.zRIP, 0x100000);
  ASSERT_EQ(m.zGPR.data[0], 0x12345678);
  ASSERT_EQ(run({0x89,7}, 0x200002), 17);
  ASSERT_EQ(run({0x48,0xc7,7,1,2,3,4}, 0x200004), 17);
  ASSERT_EQ(run({0x67,0x48,0xa1,1,0,0x20,0}), 17);
  ASSERT_EQ(run({0x67,0x66,0xa3,1,0,0x20,0}), 17);
  ASSERT_EQ(run({0x48,0x8c,7}), 17);
  ASSERT_EQ(run({0x48,0x8e,7}), 17); // before validating FFFFh
  ASSERT_EQ(m.zSegReg.data[x86::SEG_ES], 0x23);
  ASSERT_EQ(run({0x48,0x0f,0x38,0xf0,7}, 0x200004), 17);
  ASSERT_EQ(run({0x66,0x0f,0x38,0xf1,7}), 17);
  ASSERT_EQ(m.phys_mem.read64(0x200001), data);
  ASSERT_EQ(run({0x48,0x0f,0xbf,7}), 17);
  ASSERT_EQ(run({0x48,0x0f,0xb7,7}), 17);
  ASSERT_EQ(run({0x48,0x63,7}, 0x200002), 17);
  ASSERT_EQ(run({0x48,0x63,7}, 0x200004), -1);
  m.zvendor = x86::zVendor_AMD;
  ASSERT_EQ(run({0x66,0x63,7}, 0x200002), 17);
  m.zvendor = x86::zVendor_Intel;
  ASSERT_EQ(run({0x66,0x63,7}, 0x200002), -1);
  ASSERT_EQ(run({0x48,0x8c,7}, 0x200002), -1);
  ASSERT_EQ(run({0x48,0x0f,0xb7,7}, 0x200002), -1);
  ASSERT_EQ(run({0x8a,7}), -1);
  ASSERT_EQ(run({0xf0,0x89,7}), 6);
  ASSERT_EQ(run({0x8b,7}, 0x0100000000000001), 13);
  ASSERT_EQ(run({0x89,7}, 0x3fffff), 17);
  ASSERT_EQ(run({0x8b,7}, 0x400001), 17);
  ASSERT_EQ(m.zCR2, 0x1234);
  m.zSegCache.data[x86::SEG_FS].zseg_base = 1;
  ASSERT_EQ(run({0x64,0x8b,7}, 0x200000), 17);
  ASSERT_EQ(run({0x64,0x8b,7}, 0x200003), -1);
  m.zAC_flag = 0;
  ASSERT_EQ(run({0x89,7}, 0x3fffff), 14);
  ASSERT_EQ(m.zCR2, 0x400000);
  m.zAC_flag = 1;
  m.zCR0 &= ~am;
  ASSERT_EQ(run({0x8b,7}), -1);
  m.zCR0 |= am;
  m.zcur_cpl = 0;
  ASSERT_EQ(run({0x89,7}), -1);
  m.model_fini();
}

// SDM Vol. 2A pp. 3-465–466 and APM Vol. 3 pp. 193, 279.
// KVM emulates intercepted string I/O, so check #AC directly.
TEST(string_io_alignment) {
  x86::Model m;
  init_model(m);
  m.phys_mem.write64(0x1000, 0x2007); // user pages
  m.phys_mem.write64(0x2000, 0x3007);
  m.phys_mem.write64(0x3000, 0x87);
  m.phys_mem.write64(0x3008, 0x200087);
  constexpr u64 am = 1ULL << 18;
  for (bool input : {false, true}) for (bool rep : {false, true}) {
    unsigned reg = input ? 7 : 6;
    m.zGPR.data[2] = input ? 0xe000 : 0xcf8; // empty bus or PCI address
    m.zcur_cpl = m.zIOPL = 3;
    m.zCR0 |= am;
    m.zAC_flag = 1;
    m.zCR2 = 0x1234;
    auto run = [&](unsigned bytes, u64 addr, unsigned count = 1) {
      std::vector<u8> code;
      if (rep) code.push_back(0xf3);
      if (bytes == 2) code.push_back(0x66);
      code.push_back((input ? 0x6c : 0x6e) + (bytes != 1));
      m.zGPR.data[1] = count;
      m.zGPR.data[reg] = addr;
      return run_code(m, 0x100000, code.data(), code.size(), 1) == RUN_FAULTED
             ? int(m.zfault_vector) : -1;
    };
    m.phys_mem.write32(0x200001, 0x80000080);
    m.pci.write_addr(0);
    for (unsigned bytes : {2, 4}) {
      ASSERT_EQ(run(bytes, 0x200001), 17);
      ASSERT_EQ(m.zfault_error_code, 0);
      ASSERT_EQ(m.zRIP, 0x100000);
      ASSERT_EQ(m.zGPR.data[reg], 0x200001);
      ASSERT_EQ(m.zGPR.data[1], 1);
      ASSERT_EQ(m.phys_mem.read32(0x200001), 0x80000080);
      ASSERT_EQ(m.pci.read_addr(), 0);
    }
    ASSERT_EQ(run(4, 0x200002), 17);
    ASSERT_EQ(run(2, 0x3fffff), 17); // split with an unmapped page
    ASSERT_EQ(run(2, 0x400001), 17);
    ASSERT_EQ(run(2, 0x0100000000000001), 13);
    m.zIOPL = 0;
    m.zTR_limit = 0;
    ASSERT_EQ(run(2, 0x200001), 13); // permission before #AC
    m.zIOPL = 3;
    ASSERT_EQ(m.zCR2, 0x1234);
    if (rep) ASSERT_EQ(run(2, 0x400001, 0), -1);
    ASSERT_EQ(run(1, 0x200001), -1);
    ASSERT_EQ(run(2, 0x200002), -1);
    ASSERT_EQ(run(4, 0x200004), -1);
    m.zAC_flag = 0;
    ASSERT_EQ(run(4, 0x400001), 14);
    ASSERT_EQ(m.zCR2, 0x400001);
    ASSERT_EQ(run(2, 0x200001), -1);
    m.zAC_flag = 1;
    m.zCR0 &= ~am;
    ASSERT_EQ(run(2, 0x200001), -1);
    m.zCR0 |= am;
    m.zcur_cpl = 0;
    ASSERT_EQ(run(2, 0x200001), -1);
  }
  m.model_fini();
}

// SDM Vol. 2B p. 4-564. After a fault, RCX and RDI describe only
// unfinished transfers. KVM can instead restart a whole batch of reads
// (docs/review-io.md). Check the architectural rule independently.
TEST(rep_ins_restart) {
  x86::Model m;
  init_model(m);
  constexpr u64 page = 0x200000;
  for (unsigned bytes : {1, 2, 4}) for (unsigned done : {0, 1}) {
    const u8 code[] = {0x66, 0xf3, u8(bytes == 1 ? 0x6c : 0x6d)};
    const unsigned skip = bytes != 2;
    m.zGPR.data[1] = 3;
    m.zGPR.data[2] = 0xe000;  // empty bus, each byte reads as FFh
    m.zGPR.data[7] = page - bytes * done;
    m.zDF = 0;
    m.phys_mem.write32(page - 4, 0);
    m.phys_mem.write64(page, 0);
    m.phys_mem.write64(0x3008, 0);
    m.z__tlb_flush(UNIT);
    ASSERT_EQ(run_code(m, 0x100000, code + skip, sizeof(code) - skip, 1), RUN_FAULTED);
    ASSERT_EQ(m.zfault_vector, 14);
    ASSERT_EQ(m.zfault_error_code, 2);
    ASSERT_EQ(m.zCR2, page);
    ASSERT_EQ(m.zRIP, 0x100000);
    ASSERT_EQ(m.zGPR.data[1], 3 - done);
    ASSERT_EQ(m.zGPR.data[7], page);
    for (unsigned i = 1; i <= 4; i++)
      ASSERT_EQ(m.phys_mem.read8(page - i), i <= bytes * done ? 0xff : 0);
    ASSERT_EQ(m.phys_mem.read64(page), 0);

    // Detect replay of the completed store after mapping the next page.
    m.phys_mem.write32(page - 4, 0x12345678);
    m.phys_mem.write64(0x3008, 0x200083);
    m.z__tlb_flush(UNIT);
    ASSERT_EQ(run_code(m, m.zRIP, code + skip, sizeof(code) - skip, 1), RUN_OK);
    ASSERT_EQ(m.zGPR.data[1], 0);
    ASSERT_EQ(m.zGPR.data[7], page + bytes * (3 - done));
    ASSERT_EQ(m.phys_mem.read32(page - 4), 0x12345678);
    for (unsigned i = 0; i < bytes * (3 - done); i++)
      ASSERT_EQ(m.phys_mem.read8(page + i), 0xff);
  }
  m.model_fini();
}

TEST(rep_outsb) {
  // REP OUTSB: write 4 bytes from [RSI] to port 0x80
  x86::Model model;
  init_model(model);

  model.phys_mem.write32(0x200000, 0xDEADBEEF);
  model.zGPR.data[2] = 0x80;     // RDX = port
  model.zGPR.data[6] = 0x200000; // RSI = source
  model.zGPR.data[1] = 4;        // RCX = count
  model.zDF = 0;

  // rep outsb (F3 6E); hlt
  u8 code[] = { 0xF3, 0x6E, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[1], 0UL);        // RCX = 0
  ASSERT_EQ((u64)model.zGPR.data[6], 0x200004UL); // RSI advanced by 4
}

TEST(rep_insd) {
  // REP INSD: read 3 dwords from port 0x80, DF=1 (backward)
  x86::Model model;
  init_model(model);

  model.zGPR.data[2] = 0x80;     // RDX = port
  model.zGPR.data[7] = 0x200008; // RDI = destination (start high, go down)
  model.zGPR.data[1] = 3;        // RCX = count
  model.zDF = 1;                  // DF=1 (backward)

  // rep insd (F3 6D); hlt
  u8 code[] = { 0xF3, 0x6D, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[1], 0UL);        // RCX = 0
  ASSERT_EQ((u64)model.zGPR.data[7], 0x1FFFFCUL); // RDI decremented by 3*4=12
  // Port 0x80 = 0xFF (POST code), 0x81-0x83 = DMA page registers (0x00).
  // 32-bit INS reads 4 consecutive ports: 0x80,0x81,0x82,0x83 → 0x000000FF.
  ASSERT_EQ(model.phys_mem.read32(0x200008), 0x000000FFUL);
  ASSERT_EQ(model.phys_mem.read32(0x200004), 0x000000FFUL);
  ASSERT_EQ(model.phys_mem.read32(0x200000), 0x000000FFUL);
}

TEST(insb_df_backward) {
  // Single INSB with DF=1: RDI should decrement
  x86::Model model;
  init_model(model);

  model.zGPR.data[2] = 0x80;
  model.zGPR.data[7] = 0x200010;
  model.zDF = 1;

  // insb; hlt
  u8 code[] = { 0x6C, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ(model.phys_mem.read8(0x200010), 0xFF);
  ASSERT_EQ((u64)model.zGPR.data[7], 0x20000FUL); // RDI decremented by 1
}

// =========================================================================
// Direct store tests (MOVDIRI/MOVDIR64B)
// =========================================================================

TEST(movdiri_32) {
  // MOVDIRI [RDI], EAX: NP 0F 38 F9 07
  x86::Model model;
  init_model(model);

  model.zGPR.data[7] = 0x200000; // RDI = destination
  model.zGPR.data[0] = 0xDEADBEEF12345678ULL; // RAX

  // movdiri [rdi], eax; hlt
  u8 code[] = { 0x0F, 0x38, 0xF9, 0x07, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ(model.phys_mem.read32(0x200000), 0x12345678UL); // low 32 bits only
}

TEST(movdiri_64) {
  // MOVDIRI [RDI], RAX: REX.W 0F 38 F9 07
  x86::Model model;
  init_model(model);

  model.zGPR.data[7] = 0x200000;
  model.zGPR.data[0] = 0xDEADBEEF12345678ULL;

  u8 code[] = { 0x48, 0x0F, 0x38, 0xF9, 0x07, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ(model.phys_mem.read64(0x200000), 0xDEADBEEF12345678ULL);
}

TEST(movdir64b) {
  // MOVDIR64B RAX, [RDI]: 66 0F 38 F8 07
  // reg=RAX=destination address, r/m=[RDI]=source
  x86::Model model;
  init_model(model);

  // Write 64-byte source pattern at 0x200000
  for (int i = 0; i < 64; i++)
    model.phys_mem.write8(0x200000 + i, (u8)(i + 1));

  model.zGPR.data[7] = 0x200000;  // RDI = source address
  model.zGPR.data[0] = 0x200100;  // RAX = destination address (64-byte aligned)

  // movdir64b rax, [rdi]; hlt
  u8 code[] = { 0x66, 0x0F, 0x38, 0xF8, 0x07, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);

  // Verify all 64 bytes were copied
  for (int i = 0; i < 64; i++)
    ASSERT_EQ(model.phys_mem.read8(0x200100 + i), (u8)(i + 1));
}

TEST(movdir64b_unaligned_faults) {
  // MOVDIR64B with unaligned destination should #GP(0)
  x86::Model model;
  init_model(model);

  model.zGPR.data[7] = 0x200000;  // source (aligned, doesn't matter)
  model.zGPR.data[0] = 0x200001;  // destination NOT 64-byte aligned

  u8 code[] = { 0x66, 0x0F, 0x38, 0xF8, 0x07, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_FAULTED);
}

// =========================================================================
// 32-bit protected mode tests
// =========================================================================

static void init_model_32(x86::Model &model, u64 ram_size = 4 * 1024 * 1024) {
  model.model_init();
  model.zinitializze_registers(UNIT);
  enable_all_features(model);

  model.zsystem_mode = false;
  model.zcur_mode = x86::zProtectedMode;
  model.zcur_cpl = 0;

  // CR0: PE + ET + NE + WP + PG
  model.zCR0 = (1UL << 0) | (1UL << 4) | (1UL << 5) | (1UL << 16) | (1UL << 31);
  // CR4: PSE + OSFXSR (no PAE)
  model.zCR4 = (1UL << 4) | (1UL << 9);
  model.zEFER = 0;  // No LME, no LMA

  assert(model.phys_mem.init(ram_size));

  // Identity-mapped 4MB pages
  u64 pd_addr = 0x10000;
  model.zCR3 = pd_addr;
  model.phys_mem.write32(pd_addr + 0 * 4, 0x00000083);
  model.phys_mem.write32(pd_addr + 1 * 4, 0x00400083);

  for (int i = 0; i < 16; i++)
    model.zGPR.data[i] = 0;
  model.zGPR.data[4] = 0x80000;

  // Flat 4GB segments: CS.D=1, SS.B=1
  for (int i = 0; i < 6; i++) {
    model.zSegCache.data[i].zseg_base = 0;
    model.zSegCache.data[i].zseg_limit = 0xFFFFFFFF;
    model.zSegCache.data[i].zseg_present = 1;
    model.zSegCache.data[i].zseg_s = 1;
    model.zSegCache.data[i].zseg_type = i == x86::SEG_CS ? 0xa : 0x2;
    model.zSegCache.data[i].zseg_g = 1;
    model.zSegCache.data[i].zseg_db = 1;
  }

  model.zGDTR_base = 0;
  model.zGDTR_limit = 0;
  model.zIDTR_base = 0;
  model.zIDTR_limit = 0;
  model.zKERNEL_GS_BASE = 0;
}

TEST(lgdt_sgdt_32bit) {
  // In 32-bit mode, LGDT reads 6 bytes (2 limit + 4 base),
  // SGDT writes 6 bytes.
  x86::Model model;
  init_model_32(model);

  // Set up a 6-byte GDT descriptor at 0x200000:
  // limit = 0x00FF, base = 0x00300000 (4 bytes)
  u16 limit = 0x00FF;
  u32 base = 0x00300000;
  model.phys_mem.write16(0x200000, limit);
  model.phys_mem.write32(0x200002, base);

  // lgdt [edi] ; sgdt [esi] ; hlt
  model.zGPR.data[7] = 0x200000; // EDI
  model.zGPR.data[6] = 0x200100; // ESI

  u8 code[] = {
    0x0F, 0x01, 0x17,  // lgdt [edi]
    0x0F, 0x01, 0x06,  // sgdt [esi]
    0xF4,              // hlt
  };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGDTR_limit, 0x00FFUL);
  ASSERT_EQ((u64)model.zGDTR_base, 0x00300000UL);

  // Verify SGDT wrote 6 bytes (not 10)
  u16 stored_limit = model.phys_mem.read16(0x200100);
  u32 stored_base  = model.phys_mem.read32(0x200102);
  ASSERT_EQ((u64)stored_limit, 0x00FFUL);
  ASSERT_EQ((u64)stored_base, 0x00300000UL);

  // Byte at offset 6 should be untouched (not overwritten by an 8-byte store)
  // Write a sentinel first, then verify it survives
  model.model_fini();
}

TEST(lidt_sidt_32bit) {
  // In 32-bit mode, LIDT reads 6 bytes, SIDT writes 6 bytes.
  x86::Model model;
  init_model_32(model);

  u16 limit = 0x07FF;
  u32 base = 0x00400000;
  model.phys_mem.write16(0x200000, limit);
  model.phys_mem.write32(0x200002, base);

  model.zGPR.data[7] = 0x200000;
  model.zGPR.data[6] = 0x200100;

  // Write sentinel at 0x200106 (byte after 6-byte SIDT output)
  model.phys_mem.write_bytes(0x200106, (const u8[]){0xAA}, 1);

  u8 code[] = {
    0x0F, 0x01, 0x1F,  // lidt [edi]
    0x0F, 0x01, 0x0E,  // sidt [esi]
    0xF4,
  };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zIDTR_limit, 0x07FFUL);
  ASSERT_EQ((u64)model.zIDTR_base, 0x00400000UL);

  // Verify 6-byte format
  u16 stored_limit = model.phys_mem.read16(0x200100);
  u32 stored_base  = model.phys_mem.read32(0x200102);
  ASSERT_EQ((u64)stored_limit, 0x07FFUL);
  ASSERT_EQ((u64)stored_base, 0x00400000UL);

  // Sentinel should be untouched (SIDT only wrote 6 bytes, not 10)
  u8 sentinel = 0;
  model.phys_mem.read_bytes(0x200106, &sentinel, 1);
  ASSERT_EQ((u64)sentinel, 0xAAUL);

  model.model_fini();
}

TEST(seg_limit_byte_within) {
  // 1-byte read at the last valid offset should succeed
  x86::Model model;
  init_model_32(model);

  // DS limit = 0x200FFF (covers 0..0x200FFF)
  model.zSegCache.data[x86::SEG_DS].zseg_limit = 0x200FFF;

  // Write value at physical 0x200FFF
  model.phys_mem.write_bytes(0x200FFF, (const u8[]){0x42}, 1);

  // MOV AL, [EDI] ; HLT — 1-byte read at offset 0x200FFF
  model.zGPR.data[7] = 0x200FFF;  // EDI
  u8 code[] = { 0x8A, 0x07, 0xF4 };  // mov al, [edi]; hlt
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)(model.zGPR.data[0] & 0xFF), 0x42UL);

  model.model_fini();
}

TEST(seg_limit_dword_crosses) {
  // 4-byte read at offset 0x200FFD spans 0x200FFD..0x201000, which exceeds
  // the limit of 0x200FFF. Should fault with #GP(0).
  x86::Model model;
  init_model_32(model);

  // DS limit = 0x200FFF
  model.zSegCache.data[x86::SEG_DS].zseg_limit = 0x200FFF;

  // MOV EAX, [EDI] — 4-byte read at offset 0x200FFD
  model.zGPR.data[7] = 0x200FFD;  // EDI
  u8 code[] = { 0x8B, 0x07, 0xF4 };  // mov eax, [edi]; hlt
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_FAULTED);
  ASSERT_EQ((u64)model.zfault_vector, 13UL);  // #GP

  model.model_fini();
}

TEST(seg_limit_dword_within) {
  // 4-byte read at offset 0x200FFC spans 0x200FFC..0x200FFF — exactly
  // within the limit of 0x200FFF. Should succeed.
  x86::Model model;
  init_model_32(model);

  // DS limit = 0x200FFF
  model.zSegCache.data[x86::SEG_DS].zseg_limit = 0x200FFF;

  u32 magic = 0xCAFEBABE;
  model.phys_mem.write32(0x200FFC, magic);

  // MOV EAX, [EDI] — 4-byte read at offset 0x200FFC
  model.zGPR.data[7] = 0x200FFC;  // EDI
  u8 code[] = { 0x8B, 0x07, 0xF4 };  // mov eax, [edi]; hlt
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)(u32)model.zGPR.data[0], 0xCAFEBABEUL);

  model.model_fini();
}

TEST(expand_down_data_segment_bounds) {
  // SDM Vol.3A 6.3: offsets must exceed the limit and the entire access
  // must fit below the upper bound selected by D/B, even for FS or GS.
  struct Case { bool big; u32 limit, offset; bool fault; };
  const Case cases[] = {
    {false, 0xefff, 0xf000, false},
    {false, 0xefff, 0xfffc, false},
    {false, 0xefff, 0xefff, true},
    {false, 0xefff, 0xfffd, true},
    {false, 0xefff, 0x10000, true},
    {true, 0xffff, 0x10000, false},
    {true, 0xffff, 0x20000, false},
    {true, 0xffff, 0xffff, true},
    {true, 0xffff, 0, true},
    {true, 0xffff, 0xfffffffd, true},
    {true, 0xffffffff, 0xffffffff, true},
  };
  for (bool stack : {false, true}) {
    for (const auto &t : cases) {
      x86::Model model;
      init_model_32(model);
      model.zCR0 &= ~(1ULL << 31); // isolate segment bounds from paging
      int seg = stack ? x86::SEG_SS : x86::SEG_FS;
      model.zSegCache.data[seg].zseg_type = 6; // writable expand-down data
      model.zSegCache.data[seg].zseg_db = t.big;
      model.zSegCache.data[seg].zseg_limit = t.limit;
      model.zGPR.data[7] = t.offset;
      model.zGPR.data[0] = 0xfeedface;
      if (!t.fault) model.phys_mem.write32(t.offset, 0x12345678);
      const u8 code[] = {u8(stack ? 0x36 : 0x64), 0x8b, 0x07}; // mov eax,seg:[edi]
      model.phys_mem.write_bytes(0x100000, code, sizeof(code));
      model.zRIP = 0x100000;
      model.zstep(UNIT);
      ASSERT_EQ(model.zfault_pending, t.fault);
      if (t.fault) {
        ASSERT_EQ((u64)model.zfault_vector, stack ? 12UL : 13UL);
        ASSERT_EQ((u64)model.zfault_error_code, 0UL);
        ASSERT_EQ((u64)model.zGPR.data[0], 0xfeedfaceUL);
      } else {
        ASSERT_EQ((u64)model.zGPR.data[0], 0x12345678UL);
      }
      model.model_fini();
    }
  }
}

TEST(conforming_code_segment_keeps_expand_up_bounds) {
  x86::Model model;
  init_model_32(model);
  model.zSegCache.data[x86::SEG_FS].zseg_type = 0xe; // readable conforming code
  model.zSegCache.data[x86::SEG_FS].zseg_limit = 0xffff;
  model.zGPR.data[7] = 0x800;
  model.phys_mem.write32(0x800, 0x12345678);
  const u8 code[] = {0x64, 0x8b, 0x07};
  model.phys_mem.write_bytes(0x100000, code, sizeof(code));
  model.zRIP = 0x100000;
  model.zstep(UNIT);
  ASSERT_EQ(model.zfault_pending, false);
  ASSERT_EQ((u64)model.zGPR.data[0], 0x12345678UL);
  model.model_fini();
}

TEST(seg_limit_ss_fault) {
  // SS limit violation should raise #SS(0), not #GP(0).
  // MOV [EBP+disp], EAX defaults to SS segment. If the offset exceeds
  // SS limit, the processor raises #SS(0).
  x86::Model model;
  init_model_32(model);

  // SS limit = 0x200FFF (tight)
  model.zSegCache.data[x86::SEG_SS].zseg_limit = 0x200FFF;

  // MOV [EBP+0x10], EAX — writes 4 bytes to SS:[EBP+0x10]
  // EBP = 0x200FFC, so offset = 0x200FFC + 0x10 = 0x20100C → exceeds limit
  model.zGPR.data[5] = 0x200FFC;  // EBP
  model.zGPR.data[0] = 0x42;

  // mov [ebp+0x10], eax = 89 45 10
  u8 code[] = { 0x89, 0x45, 0x10, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_FAULTED);
  ASSERT_EQ((u64)model.zfault_vector, 12UL);  // #SS

  model.model_fini();
}

// =========================================================================
// Real mode helpers and tests
// =========================================================================

static void init_model_16(x86::Model &model, u64 ram_size = 4 * 1024 * 1024) {
  model.model_init();
  model.zinitializze_registers(UNIT);
  enable_all_features(model);

  model.zsystem_mode = false;
  model.zcur_mode = x86::zRealMode;
  model.zcur_cpl = 0;

  // CR0: no PE, no PG (real mode)
  model.zCR0 = (1UL << 4) | (1UL << 5);  // ET + NE only
  model.zCR4 = 0;
  model.zEFER = 0;

  assert(model.phys_mem.init(ram_size));

  // No paging in real mode
  model.zCR3 = 0;

  for (int i = 0; i < 16; i++)
    model.zGPR.data[i] = 0;
  model.zGPR.data[4] = 0xFFFE;  // SP = 0xFFFE

  // Real mode segment setup: all bases = selector << 4
  for (int i = 0; i < 6; i++) {
    model.zSegReg.data[i] = 0;
    model.zSegCache.data[i].zseg_base = 0;
    model.zSegCache.data[i].zseg_limit = 0xFFFF;
    model.zSegCache.data[i].zseg_present = 1;
    model.zSegCache.data[i].zseg_s = 1;
    model.zSegCache.data[i].zseg_type = 0x3;  // data R/W
    model.zSegCache.data[i].zseg_dpl = 0;
    model.zSegCache.data[i].zseg_db = 0;  // 16-bit default
    model.zSegCache.data[i].zseg_l = 0;
    model.zSegCache.data[i].zseg_g = 0;
  }
  // CS type should be code
  model.zSegCache.data[x86::SEG_CS].zseg_type = 0xB;  // code, R, accessed

  model.zGDTR_base = 0;
  model.zGDTR_limit = 0;
  model.zIDTR_base = 0;
  model.zIDTR_limit = 0x3ff;
  model.zKERNEL_GS_BASE = 0;
}

// SDM Vol. 2B pp. 4-523, 4-526–529. Both hosts deliver #SS for a
// store spanning FFFFh. At SP=1, 3 or 5 the six-byte real-mode
// exception frame also faults. A word push at SP=0 wraps cleanly.
TEST(real_push_stack_limit) {
  for (u8 op : {0x54, 0x60, 0x9c}) for (unsigned slot : {2u, 4u}) {
    unsigned size = op == 0x60 ? 8 * slot : slot;
    for (unsigned sp = 0; sp <= size + 1; sp++) {
      x86::Model model;
      init_model_16(model, 0x40000);
      model.zsystem_mode = true;
      model.zSegReg.data[x86::SEG_SS] = 0x1000;
      model.zSegCache.data[x86::SEG_SS].zseg_base = 0x10000;
      model.zGPR.data[4] = 0x12340000 + sp;
      model.phys_mem.write32(12 * 4, 0x200c);
      const u8 code[] = {0x66, op, 0xf4};
      unsigned skip = slot == 2;
      int result = run_code(model, 0x1000, code + skip, sizeof(code) - skip, 1);
      if (sp < size && sp % slot != 0) {
        if (sp == 1 || sp == 3 || sp == 5) {
          // The system model reports a triple fault as a terminal #MC.
          ASSERT_EQ(result, RUN_FAULTED);
          ASSERT_EQ(model.zfault_vector, model.zEXN_MC);
        } else {
          ASSERT_EQ(result, RUN_OK);
          ASSERT_EQ(model.zRIP, 0x200c);
          ASSERT_EQ(model.zGPR.data[4], 0x12340000u + u16(sp - 6));
          ASSERT_EQ(model.phys_mem.read16(0x10000 + u16(sp - 6)), 0x1000);
        }
      } else {
        ASSERT_EQ(result, RUN_OK);
        ASSERT_EQ(model.zRIP, 0x1002 - skip);
        ASSERT_EQ(model.zGPR.data[4], 0x12340000u + u16(sp - size));
      }
      model.model_fini();
    }
  }
}

// Real-mode RETF with dword slots (SDM Vol. 2B p. 4-571).
// Both CPUs enforce the CS limit before switching segments, wrap
// SP between slots and release the immediate at stack width.
TEST(real_retf_limits) {
  for (auto vendor : {x86::zVendor_Intel, x86::zVendor_AMD}) {
    for (unsigned sp : {0xff00, 0xfffa, 0xfffb, 0xfffc}) for (bool high : {false, true}) {
      x86::Model model;
      init_model_16(model, 0x40000);
      model.zvendor = vendor;
      model.zSegReg.data[x86::SEG_SS] = 0x2000;
      model.zSegCache.data[x86::SEG_SS].zseg_base = 0x20000;
      model.zGPR.data[4] = 0x12340000 + sp;
      model.phys_mem.write32(0x20000 + sp, high ? 0x10080 : 0x80);
      model.phys_mem.write32(0x20000 + u16(sp + 4), 0x400);
      const u8 code[] = {0x66, 0xca, 0, 2};  // retf 200h
      int result = run_code(model, 0x2000, code, sizeof(code), 1);
      bool short_cs = sp == 0xfffb || (sp == 0xfffa && vendor == x86::zVendor_AMD);
      if (short_cs || high) {
        ASSERT_EQ(result, RUN_FAULTED);
        ASSERT_EQ(model.zfault_vector, short_cs ? 12 : 13);
        ASSERT_EQ(model.zSegReg.data[x86::SEG_CS], 0);
        ASSERT_EQ(model.zGPR.data[4], 0x12340000 + sp);
      } else {
        ASSERT_EQ(result, RUN_OK);
        ASSERT_EQ(model.zSegReg.data[x86::SEG_CS], 0x400);
        ASSERT_EQ(model.zSegCache.data[x86::SEG_CS].zseg_base, 0x4000);
        ASSERT_EQ(model.zRIP, 0x80);
        ASSERT_EQ(model.zGPR.data[4], 0x12340000u + u16(sp + 8 + 0x200));
      }
      model.model_fini();
    }
  }
}

TEST(invpcid_16bit_code) {
  // Real-mode KVM on both hosts reads EAX, including bit 16.
  x86::Model model;
  init_model_16(model);
  const u8 code[] = {0x66, 0x0F, 0x38, 0x82, 0x06, 0, 0x0A};
  model.phys_mem.write64(0xA00, 0);
  model.phys_mem.write64(0xA08, 0);
  for (u32 type : {0, 1, 2, 3, 4, 65536}) {
    model.zGPR.data[0] = 0xFFFFFFFF00000000 | type;
    ASSERT_EQ(run_code(model, 0x8000, code, sizeof(code), 1),
              type <= 3 ? RUN_OK : RUN_FAULTED);
    if (type > 3) ASSERT_EQ(model.zfault_vector, 13);
  }
  model.model_fini();
}

// KVM does not expose a writable IA32_PASID. Test a valid PASID here
// for each address size and compare the entire destination on retry.
TEST(enqueue_to_memory) {
  const struct { int bits, cpl; } modes[] = {{16, 0}, {32, 0}, {32, 3}, {64, 0}};
  for (auto [bits, cpl] : modes) {
    for (bool supervisor : {false, true}) {
      for (u32 low : {0u, 1u, 0x800FFFFFu, 0x00100000u, 0x40000000u}) {
        x86::Model model;
        if (bits == 16) init_model_16(model);
        else if (bits == 32) {
          init_model_32(model);
          model.zcur_cpl = cpl;
          model.phys_mem.write32(model.zCR3, 0x87);  // user-accessible page
          for (int i = 0; i < 6; i++) {
            model.zSegCache.data[i].zseg_type = i == x86::SEG_CS ? 0xB : 3;
            model.zSegCache.data[i].zseg_dpl = cpl;
          }
        } else init_model(model);
        model.zhas_enqcmd = true;
        model.zIA32_PASID = 0x80012345;
        model.zGPR.data[0] = bits == 16 ? 0xABCD6080 : 0x6080;
        model.zGPR.data[7] = bits == 16 ? 0xABCD6001 : 0x6001;
        model.zwrite_rflags(0xC97);  // DF, all arithmetic flags except ZF
        u32 words[16] = {low};
        for (int i = 1; i < 16; i++) words[i] = 0x80010203 + i;
        for (int i = 0; i < 16; i++) model.phys_mem.write32(0x6001 + 4 * i, words[i]);
        for (int i = 0; i < 64; i++)
          model.phys_mem.write8(0x6080 + i, 0x80 + i);
        const u8 code[] = {u8(supervisor ? 0xF3 : 0xF2), 0x0F, 0x38, 0xF8,
                           u8(bits == 16 ? 5 : 7)};
        bool invalid = supervisor ? cpl != 0 || (low & 0x7FF00000) != 0 : low != 0;
        ASSERT_EQ(run_code(model, 0x5000, code, sizeof(code), 1),
                  invalid ? RUN_FAULTED : RUN_OK);
        if (invalid) ASSERT_EQ(model.zfault_vector, 13);
        ASSERT_EQ(model.zRIP, invalid ? 0x5000UL : 0x5005UL);
        // The fault image has RF set. A retry sets ZF and preserves DF.
        ASSERT_EQ(model.zread_rflags(UNIT), invalid ? 0x10C97UL : 0x442UL);
        ASSERT_EQ(model.zGPR.data[0], bits == 16 ? 0xABCD6080UL : 0x6080UL);
        ASSERT_EQ(model.zIA32_PASID, 0x80012345UL);
        if (!invalid) {
          // RAM drops the store. Check the payload builder separately,
          // including the privilege bit and all 60 device-specific bytes.
          lbits src, payload;
          CREATE(lbits)(&src);
          CREATE(lbits)(&payload);
          x86::bytes_to_bits(&src, reinterpret_cast<const u8 *>(words), sizeof(words), 512);
          model.zenqcmd_payload(&payload, supervisor, src, model.zIA32_PASID);
          u32 out[16];
          x86::bits_to_bytes(payload, reinterpret_cast<u8 *>(out), sizeof(out));
          KILL(lbits)(&src);
          KILL(lbits)(&payload);
          ASSERT_EQ(out[0], supervisor ? low : 0x12345u);
          for (int i = 1; i < 16; i++) ASSERT_EQ(out[i], words[i]);
        }
        for (int i = 0; i < 64; i++)
          ASSERT_EQ(model.phys_mem.read8(0x6080 + i), 0x80 + i);
        model.model_fini();
      }
    }
  }
}

TEST(x87_real_environment) {
  x86::Model model;
  init_model_16(model);
  model.zload_segment_register(x86::SEG_DS, 0x3FFF);
  model.zGPR.data[7] = 0x1200;
  constexpr u64 base = 0x3FFF0 + 0x1200;
  model.phys_mem.write16(base + 0x40, 0x037B);
  model.phys_mem.write16(base + 0x44, 0);
  const u8 code[] = {
    0xDB,0xE3,                 // fninit
    0xD9,0x6D,0x40,            // fldcw [di+40h]
    0xD9,0xE8,                 // fld1
    0xDE,0x75,0x44,            // fidiv word [di+44h] at 5007h
    0xD9,0x35,                 // fnstenv [di]
    0x9B,0x66,0xD9,0x75,0x20,  // fstenv [di+20h]
    0xF4,
  };
  ASSERT_EQ(run_code(model, 0x5000, code, sizeof(code)), RUN_HALTED);
  // The first image retains ZE and ES. The second shows masked
  // exceptions, ZE still set and ES cleared by the first FNSTENV.
  ASSERT_EQ(model.phys_mem.read16(base), 0x037Bu);
  ASSERT_EQ(model.phys_mem.read16(base + 2), 0xB884u);
  ASSERT_EQ(model.phys_mem.read16(base + 6), 0x5007u);
  ASSERT_EQ(model.phys_mem.read16(base + 8), 0x0675u);
  ASSERT_EQ(model.phys_mem.read16(base + 10), 0x1234u);
  ASSERT_EQ(model.phys_mem.read16(base + 12), 0x4000u);
  ASSERT_EQ(model.phys_mem.read16(base + 32), 0x037Fu);
  ASSERT_EQ(model.phys_mem.read16(base + 36), 0x3804u);
  ASSERT_EQ(model.phys_mem.read16(base + 44), 0x5007u);
  ASSERT_EQ(model.phys_mem.read32(base + 48), 0x0675u);
  ASSERT_EQ(model.phys_mem.read16(base + 52), 0x1234u);
  ASSERT_EQ(model.phys_mem.read32(base + 56), 0x4000u);
  model.model_fini();
}

TEST(f2_string_repetition) {
  // SDM Vol.2A 2.1.1: F2 and F3 repeat string and I/O instructions.
  // Only CMPS/SCAS condition repetition on ZF (Vol.1 7.3.9.2).
  // MS-DOS FORMAT uses F2 MOVSB to copy its BPB; its MBR uses F2 MOVSW.
  for (u8 op : {0xa4, 0xa5, 0xaa, 0xab, 0xac, 0xad, 0x6c, 0x6d, 0x6e, 0x6f})
  for (unsigned wide : {0U, 1U}) for (unsigned df : {0U, 1U})
  for (unsigned zf : {0U, 1U}) for (unsigned count : {0U, 3U}) {
    x86::Model model;
    init_model_16(model);
    model.zload_segment_register(x86::SEG_DS, 0x2000);
    model.zload_segment_register(x86::SEG_ES, 0x3000);
    const unsigned size = !(op & 1) ? 1 : wide ? 4 : 2;
    const bool source = op == 0xa4 || op == 0xa5 || op == 0xac ||
                        op == 0xad || op == 0x6e || op == 0x6f;
    const bool dest = op == 0xa4 || op == 0xa5 || op == 0xaa ||
                      op == 0xab || op == 0x6c || op == 0x6d;
    model.zGPR.data[0] = 0x76543210;
    model.zGPR.data[1] = 0xabcd0000 | count;
    model.zGPR.data[2] = 0x80;
    model.zGPR.data[6] = 0x100;
    model.zGPR.data[7] = 0x200;
    model.zDF = df;
    model.zZF = zf;
    for (unsigned i = 0; i < 32; ++i) {
      model.phys_mem.write8(0x200f0 + i, 0x40 + i);
      model.phys_mem.write8(0x301f0 + i, 0xcc);
    }
    const u8 code[] = {0x66, 0xf2, op, 0xf4};
    ASSERT_EQ(run_code(model, 0x5000, code + !wide, sizeof(code) - !wide), RUN_HALTED);
    ASSERT_EQ((u64)model.zGPR.data[1], 0xabcd0000UL);
    const int delta = (df ? -1 : 1) * int(size * count);
    ASSERT_EQ((u64)model.zGPR.data[6], 0x100U + (source ? delta : 0));
    ASSERT_EQ((u64)model.zGPR.data[7], 0x200U + (dest ? delta : 0));
    ASSERT_EQ((u64)model.zZF, zf);
    for (unsigned i = 0; i < count; ++i) {
      const int off = (df ? -1 : 1) * int(i * size);
      for (unsigned b = 0; b < size; ++b) {
        unsigned expected = 0xcc;
        if (op == 0xa4 || op == 0xa5) expected = model.phys_mem.read8(0x20100 + off + b);
        if (op == 0xaa || op == 0xab) expected = (0x76543210U >> (b * 8)) & 0xff;
        if (op == 0x6c || op == 0x6d) expected = b == 0 ? 0xff : 0;
        ASSERT_EQ(model.phys_mem.read8(0x30200 + off + b), expected);
      }
    }
    if (!count) ASSERT_EQ(model.phys_mem.read32(0x30200), 0xccccccccU);
    if (count && (op == 0xac || op == 0xad)) {
      const int off = (df ? -1 : 1) * int((count - 1) * size);
      const u64 mask = (1ULL << (size * 8)) - 1;
      ASSERT_EQ((u64)model.zGPR.data[0] & mask,
                model.phys_mem.read32(0x20100 + off) & mask);
    }
    model.model_fini();
  }
}

// SDM Vol.2A Tables 2-21, 2-29 and 2-51. Even with all the state
// enabled, neither VEX nor EVEX is valid in real mode. The same bytes
// with CS.D still clear become valid when protected mode is enabled.
TEST(real_mode_vector_prefixes) {
  x86::Model model;
  init_model_16(model);
  model.zCR4 = (1 << 9) | (1 << 18); // OSFXSR, OSXSAVE
  model.zXCR0 = 0xE7;
  const std::initializer_list<u8> cases[] = {
    {0xC4, 0xE2, 0x70, 0xF2, 0xC2},       // ANDN eax,ecx,edx
    {0xC5, 0xF0, 0x55, 0xC2},             // VANDNPS xmm0,xmm1,xmm2
    {0x62, 0xF1, 0x74, 0x48, 0x54, 0xC2}, // VANDPS zmm0,zmm1,zmm2
  };
  for (auto code : cases) {
    ASSERT_EQ(run_code(model, 0x5000, code.begin(), code.size(), 1), RUN_FAULTED);
    ASSERT_EQ(model.zfault_vector, 6);
    ASSERT_EQ(model.zRIP, 0x5000);
  }
  model.zcur_mode = x86::zProtectedMode;
  model.zCR0 |= 1;
  for (auto code : cases)
    ASSERT_EQ(run_code(model, 0x5000, code.begin(), code.size(), 1), RUN_OK);
  model.model_fini();
}

// Group 6, LAR and LSL raise #UD in real mode. A memory form with
// a selector straddling FFFFh also checks priority over #GP.
TEST(real_mode_descriptor_queries) {
  x86::Model model;
  init_model_16(model);
  const std::initializer_list<u8> cases[] = {
    {0x0f, 0x00, 0xc0}, {0x0f, 0x00, 0xc8}, // SLDT, STR
    {0x0f, 0x00, 0xd0}, {0x0f, 0x00, 0xd8}, // LLDT, LTR
    {0x0f, 0x00, 0xe0}, {0x0f, 0x00, 0xe8}, // VERR, VERW
    {0x0f, 0x02, 0xc0}, {0x0f, 0x03, 0xc0}, // LAR, LSL
    {0x0f, 0x02, 0x06, 0xff, 0xff},
    {0x0f, 0x03, 0x06, 0xff, 0xff},
  };
  for (auto code : cases) {
    ASSERT_EQ(run_code(model, 0x5000, code.begin(), code.size(), 1), RUN_FAULTED);
    ASSERT_EQ(model.zfault_vector, 6);
    ASSERT_EQ(model.zRIP, 0x5000);
  }
  model.model_fini();
}

TEST(real_mode_mov_ax_hlt) {
  // Basic 16-bit real mode: mov ax, 0x1234; hlt
  x86::Model model;
  init_model_16(model);

  // In 16-bit mode (CS.D=0), B8 is "mov ax, imm16"
  u8 code[] = { 0xB8, 0x34, 0x12, 0xF4 };
  int kind = run_code(model, 0x0000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)(model.zGPR.data[0] & 0xFFFF), 0x1234UL);

  model.model_fini();
}

// CPUID.(7,0):EBX.BMI1 selects TZCNT. Without it the very same
// bytes execute BSF. ZF distinguishes even a source of one.
TEST(tzcnt_feature_and_bsf_fallback) {
  for (auto vendor : {x86::zVendor_Intel, x86::zVendor_AMD}) {
    x86::Model model;
    init_model(model);
    model.zvendor = vendor;
    for (bool enabled : {false, true}) {
      model.zhas_bmi1 = enabled;
      model.zGPR.data[0] = 7;
      model.zGPR.data[1] = 0;
      const u8 cpuid[] = {0x0f,0xa2};
      ASSERT_EQ(run_code(model, 0x8000, cpuid, sizeof(cpuid), 1), RUN_OK);
      ASSERT_EQ((model.zGPR.data[3] >> 3) & 1, enabled);
      for (unsigned width : {16, 32, 64}) {
        std::vector<u8> code{0xf3};
        if (width != 32) code.push_back(width == 16 ? 0x66 : 0x48);
        code.insert(code.end(), {0x0f, 0xbc, 0xc8});
        for (u64 src : {0ULL, 1ULL, 1ULL << (width - 1)}) {
          constexpr u64 old = 0x12345678;
          model.zGPR.data[0] = src;
          model.zGPR.data[1] = old;
          ASSERT_EQ(run_code(model, 0x8000, code.data(), code.size(), 1), RUN_OK);
          u64 count = src == 0 ? width : src == 1 ? 0 : width - 1;
          u64 expected = width == 16 ? (old & ~0xffffULL) | count : count;
          ASSERT_EQ(model.zGPR.data[1], !enabled && !src ? old : expected);
          ASSERT_EQ(model.zZF, enabled ? src == 1 : src == 0);
          if (enabled) ASSERT_EQ(model.zCF, src == 0);
        }
      }
    }
    model.model_fini();
  }
}

TEST(bit_scans_and_bswap_16bit) {
  for (auto mode : {x86::zRealMode, x86::zProtectedMode, x86::zVirtual8086Mode}) {
    x86::Model m;
    init_model_16(m);
    m.zcur_mode = mode;
    if (mode != x86::zRealMode) m.zCR0 |= 1;
    if (mode == x86::zProtectedMode) m.zSegReg.data[x86::SEG_DS] = 0x10;
    if (mode == x86::zVirtual8086Mode) {
      m.zcur_cpl = 3;
      for (int i = 0; i < 6; ++i) m.zSegCache.data[i].zseg_dpl = 3;
    }
    m.zGPR.data[3] = 0x800;
    m.phys_mem.write32(0x800, 0x80004004);
    for (u8 op : {0xBC, 0xBD}) {
      const u8 scan[] = {0x66, 0x0F, op, 0x07}; // BSF/BSR (E)AX,[BX]
      m.zGPR.data[0] = 0x12345678;
      ASSERT_EQ(run_code(m, 0x1000, scan + 1, 3, 1), RUN_OK);
      ASSERT_EQ(m.zGPR.data[0] & 0xFFFFFFFF, op == 0xBC ? 0x12340002 : 0x1234000E);
      ASSERT_EQ(m.zZF, 0u);
      ASSERT_EQ(run_code(m, 0x1000, scan, 4, 1), RUN_OK);
      ASSERT_EQ(m.zGPR.data[0] & 0xFFFFFFFF, op == 0xBC ? 2 : 31);

      // Without BMI1 or LZCNT, F3 still selects the bit scan. With
      // the feature enabled a zero source instead yields the width.
      const u8 count[] = {0xF3, 0x0F, op, 0xC1}; // (T/L)ZCNT AX,CX
      for (bool enabled : {false, true}) {
        m.zhas_bmi1 = op == 0xBC ? enabled : !enabled;
        m.zhas_lzzcnt = op == 0xBD ? enabled : !enabled;
        m.zGPR.data[1] = 0xFFFF0000;
        m.zGPR.data[0] = 0x12345678;
        ASSERT_EQ(run_code(m, 0x1000, count, 4, 1), RUN_OK);
        ASSERT_EQ(m.zGPR.data[0] & 0xFFFFFFFF, enabled ? 0x12340010 : 0x12345678);
        ASSERT_EQ(m.zZF, !enabled);
        if (enabled) ASSERT_EQ(m.zCF, 1u);
      }
    }
    const u8 swap[] = {0x66, 0x0F, 0xC8}; // BSWAP (E)AX
    m.zGPR.data[0] = 0x12345678;
    u64 flags = m.zread_rflags(UNIT);
    ASSERT_EQ(run_code(m, 0x1000, swap, 3, 1), RUN_OK);
    ASSERT_EQ(m.zGPR.data[0] & 0xFFFFFFFF, 0x78563412);
    ASSERT_EQ(m.zread_rflags(UNIT), flags);
    ASSERT_EQ(run_code(m, 0x1000, swap + 1, 2, 1), RUN_OK);
    ASSERT_EQ(m.zGPR.data[0] & 0xFFFF0000, 0x78560000);
    ASSERT_EQ(m.zread_rflags(UNIT), flags);
    m.model_fini();
  }
}

// APM Vol. 3 pp. 426–428. Compare all flags and the high halves
// outside 64-bit mode. F0 selects CR8 only with the CPUID bit.
TEST(alt_mov_cr8) {
  for (auto vendor : {x86::zVendor_Intel, x86::zVendor_AMD})
  for (bool feature : {false, true}) {
    x86::Model m;
    init_model_16(m);
    m.zvendor = vendor;
    m.zhas_altmovcr8 = feature;
    bool enabled = vendor == x86::zVendor_AMD && feature;
    const u8 cpuid[] = {0x0F, 0xA2};
    m.zGPR.data[0] = 0x80000001;
    ASSERT_EQ(run_code(m, 0x5000, cpuid, sizeof(cpuid), 1), RUN_OK);
    ASSERT_EQ((m.zGPR.data[1] >> 4) & 1, enabled);
    const u8 code[] = {0xF0,0x0F,0x22,0xC0, 0xF0,0x0F,0x20,0xC3};
    m.zGPR.data[0] = 0xFFFFFFFF00000007;
    m.zGPR.data[3] = ~0ULL;
    m.zwrite_rflags(0x8D7);
    ASSERT_EQ(run_code(m, 0x5000, code, sizeof(code), 2), enabled ? RUN_OK : RUN_FAULTED);
    if (enabled) ASSERT_EQ(m.zGPR.data[3], 7UL);
    else ASSERT_EQ(m.zfault_vector, 6);
    ASSERT_EQ(m.zread_rflags(UNIT) & 0x8D5, 0x8D5UL);
    if (vendor == x86::zVendor_AMD) {
      const u8 dr[] = {0x0F,0x23,0xC0, 0x0F,0x21,0xC3};
      m.zGPR.data[3] = ~0ULL;
      ASSERT_EQ(run_code(m, 0x5000, dr, sizeof(dr), 2), RUN_OK);
      ASSERT_EQ(m.zGPR.data[3], 7UL);
      ASSERT_EQ(m.zread_rflags(UNIT) & 0x8D5, 0x8D5UL);
    }
    m.model_fini();
  }
}

// SDM Vol. 2A pp. 3-159 to 3-162. A false condition suppresses the
// move, but the source must fit in its segment even in real mode.
TEST(compare_and_move_16) {
  x86::Model model;
  init_model_16(model);
  model.zGPR.data[0] = 0x8000;
  model.zGPR.data[2] = 0x12345678;
  model.zGPR.data[7] = 0xFFFC;
  model.phys_mem.write32(0xFFFC, 0x89ABCDEF);
  const u8 compare[] = {
    0x3D, 0x01, 0x00,        // cmp ax,1 (signed less, unsigned above)
    0x0F, 0x4C, 0x15,        // cmovl dx,[di]
    0x66, 0x0F, 0x47, 0x0D,  // cmova ecx,[di]
  };
  ASSERT_EQ(run_code(model, 0x5000, compare, sizeof(compare), 3), RUN_OK);
  ASSERT_EQ(model.zGPR.data[0], 0x8000UL);
  ASSERT_EQ(model.zGPR.data[2], 0x1234CDEFUL);
  ASSERT_EQ(model.zGPR.data[1] & 0xFFFFFFFF, 0x89ABCDEFUL);
  ASSERT_EQ(model.zread_rflags(UNIT) & 0x8D5, 0x814UL); // OF, AF, PF

  model.zGPR.data[7] = model.zGPR.data[5] = 0xFFFF;
  struct Fault { std::initializer_list<u8> code; unsigned vector; };
  const Fault faults[] = {
    {{0x0F, 0x42, 0x05}, 13},     // cmovb ax,[di]
    {{0x0F, 0x42, 0x46, 0}, 12},  // cmovb ax,[bp]
    {{0xF0, 0x39, 0x05}, 6},      // lock cmp [di],ax
  };
  for (auto [code, vector] : faults) {
    ASSERT_EQ(run_code(model, 0x5000, code.begin(), code.size(), 1), RUN_FAULTED);
    ASSERT_EQ(model.zfault_vector, vector);
    ASSERT_EQ(model.zRIP, 0x5000UL);
    ASSERT_EQ(model.zGPR.data[0], 0x8000UL);
    ASSERT_EQ(model.zread_rflags(UNIT) & 0x8D5, 0x814UL);
  }
  model.model_fini();
}

TEST(xlat_segmented_table) {
  // SDM Vol.2D, XLAT: the table is DS:(E)BX, with segment overrides.
  // A nonzero segment base caught ScanDisk's printf lookup reading DOS
  // memory instead of its character-classification table.
  for (bool override_es : {false, true}) {
    x86::Model model;
    init_model_16(model);
    model.zSegReg.data[x86::SEG_DS] = 0x2000;
    model.zSegCache.data[x86::SEG_DS].zseg_base = 0x20000;
    model.zSegReg.data[x86::SEG_ES] = 0x3000;
    model.zSegCache.data[x86::SEG_ES].zseg_base = 0x30000;
    model.zGPR.data[0] = 0x123456789ABC0080;
    model.zGPR.data[3] = 0x100002000;
    model.zCF = 1; model.zZF = 1; model.zOF = 1;
    model.phys_mem.write8(0x2080, 0xEE); // wrong, unsegmented address
    model.phys_mem.write8(0x22080, 0x42);
    model.phys_mem.write8(0x32080, 0x73);
    const u8 code[] = {0x26, 0xD7, 0xF4}; // ES: XLAT; HLT
    ASSERT_EQ(run_code(model, 0x1000, code + !override_es,
                       sizeof(code) - !override_es), RUN_HALTED);
    ASSERT_EQ(model.zGPR.data[0], 0x123456789ABC0000UL | (override_es ? 0x73 : 0x42));
    ASSERT_EQ(model.zCF, 1u);
    ASSERT_EQ(model.zZF, 1u);
    ASSERT_EQ(model.zOF, 1u);
    model.model_fini();
  }
}

TEST(xlat_address_size_and_segment_limit) {
  for (bool address32 : {false, true}) {
    x86::Model model;
    init_model_16(model);
    model.zSegReg.data[x86::SEG_DS] = 0x2000;
    model.zSegCache.data[x86::SEG_DS].zseg_base = 0x20000;
    model.zGPR.data[0] = 2;
    model.zGPR.data[3] = 0xFFFFFFFF;
    model.phys_mem.write8(0x20001, 0x5A);
    const u8 code[] = {0x67, 0xD7, 0xF4};
    ASSERT_EQ(run_code(model, 0x1000, code + !address32,
                       sizeof(code) - !address32), RUN_HALTED);
    ASSERT_EQ(model.zGPR.data[0], 0x5Au);
    model.model_fini();
  }

  x86::Model model;
  init_model_16(model);
  model.zSegReg.data[x86::SEG_SS] = 0x3000;
  model.zSegCache.data[x86::SEG_SS].zseg_base = 0x30000;
  model.zSegCache.data[x86::SEG_SS].zseg_limit = 0x100;
  model.zGPR.data[0] = 1;
  model.zGPR.data[3] = 0x100;
  const u8 code[] = {0x36, 0xD7, 0xF4}; // SS: XLAT beyond the limit
  ASSERT_EQ(run_code(model, 0x1000, code, sizeof(code)), RUN_FAULTED);
  ASSERT_EQ(model.zfault_vector, 12u); // #SS
  ASSERT_EQ(model.zGPR.data[0], 1u);
  model.model_fini();
}

TEST(real_mode_far_jmp_ea) {
  // Far JMP (EA) in real mode: ljmp 0x1000:0x0010
  // Should set CS=0x1000, CS.base=0x10000, EIP=0x0010
  x86::Model model;
  init_model_16(model);

  // Place a HLT at the target address (linear 0x10010 = 0x1000*16 + 0x0010)
  model.phys_mem.write_bytes(0x10010, (const u8[]){0xF4}, 1);

  // EA 10 00 00 10 = JMP 0x1000:0x0010 (offset first, then selector, little-endian)
  u8 code[] = { 0xEA, 0x10, 0x00, 0x00, 0x10 };
  int kind = run_code(model, 0x0000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_CS], 0x1000UL);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_CS].zseg_base, 0x10000UL);

  model.model_fini();
}

TEST(real_mode_far_call_9a) {
  // Far CALL (9A) in real mode: lcall 0x0000:target
  // Should push old CS:IP, set CS=0, EIP=target
  x86::Model model;
  init_model_16(model);

  // Set up SS:SP for the stack (SS=0, SP=0xFFFE)
  model.zSegReg.data[x86::SEG_SS] = 0;
  model.zSegCache.data[x86::SEG_SS].zseg_base = 0;

  // target = 0x0020, so code at linear 0x0020 should be HLT
  model.phys_mem.write_bytes(0x0020, (const u8[]){0xF4}, 1);

  // 9A 20 00 00 00 = CALL 0x0000:0x0020
  u8 code[] = { 0x9A, 0x20, 0x00, 0x00, 0x00 };
  int kind = run_code(model, 0x0000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);

  // Old CS (0x0000) and old IP (0x0005, after the 5-byte CALL) should be on stack
  // SP should have decreased by 4 (two 16-bit pushes)
  u64 sp = model.zGPR.data[4] & 0xFFFF;
  ASSERT_EQ(sp, 0xFFFAUL);  // 0xFFFE - 4
  // Stack at 0xFFFA: old_CS(16-bit) then old_IP(16-bit)
  // Push order: push CS first, then push IP
  // So mem[0xFFFC] = old_CS, mem[0xFFFA] = old_IP
  u16 saved_cs = model.phys_mem.read16(0xFFFC);
  u16 saved_ip = model.phys_mem.read16(0xFFFA);
  ASSERT_EQ((u64)saved_cs, 0x0000UL);
  ASSERT_EQ((u64)saved_ip, 0x0005UL);

  model.model_fini();
}

// Helper to build a GDT code segment descriptor.
// base, limit (20-bit raw), type, S, DPL, P, D/B, L, G
static void write_gdt_code_desc(x86::Model &model, u64 gdt_base, int index,
                                u32 base, u32 limit_raw, int dpl, bool db, bool g) {
  u64 offset = gdt_base + index * 8;
  // Descriptor format (SDM Vol.3A §3.4.5):
  // lo[15:0]  = limit[15:0]
  // lo[31:16] = base[15:0]
  // hi[7:0]   = base[23:16]
  // hi[11:8]  = type (code: 0xB = exec/read/accessed)
  // hi[12]    = S (1 = code/data)
  // hi[14:13] = DPL
  // hi[15]    = P (present)
  // hi[19:16] = limit[19:16]
  // hi[21]    = L
  // hi[22]    = D/B
  // hi[23]    = G
  // hi[31:24] = base[31:24]
  u32 lo = (limit_raw & 0xFFFF) | ((base & 0xFFFF) << 16);
  u32 hi = ((base >> 16) & 0xFF)
         | (0xBU << 8)          // type = code, R, accessed
         | (1U << 12)           // S = code/data
         | ((dpl & 3U) << 13)
         | (1U << 15)           // P = present
         | (((limit_raw >> 16) & 0xF) << 16)
         | (db ? (1U << 22) : 0)
         | (g ? (1U << 23) : 0)
         | ((base >> 24) << 24);
  model.phys_mem.write32(offset, lo);
  model.phys_mem.write32(offset + 4, hi);
}

static void write_gdt_data_desc(x86::Model &model, u64 gdt_base, int index,
                                u32 base, u32 limit_raw, int dpl, bool db, bool g) {
  u64 offset = gdt_base + index * 8;
  u32 lo = (limit_raw & 0xFFFF) | ((base & 0xFFFF) << 16);
  u32 hi = ((base >> 16) & 0xFF)
         | (0x3U << 8)          // type = data, R/W, accessed
         | (1U << 12)           // S = code/data
         | ((dpl & 3U) << 13)
         | (1U << 15)           // P = present
         | (((limit_raw >> 16) & 0xF) << 16)
         | (db ? (1U << 22) : 0)
         | (g ? (1U << 23) : 0)
         | ((base >> 24) << 24);
  model.phys_mem.write32(offset, lo);
  model.phys_mem.write32(offset + 4, hi);
}

TEST(segment_descriptor_accessed_bits) {
  // SDM Vol.3A 3.4.5.1: loading a code/data selector sets A in the
  // descriptor and cache. A=1 avoids another descriptor write.
  for (bool ldt : {false, true}) for (unsigned seg : {0U, 2U, 3U, 4U, 5U}) {
    x86::Model m; init_model_32(m);
    constexpr u64 table = 0x9000;
    write_gdt_data_desc(m, table, 1, 0, 0xfffff, 0, true, true);
    m.phys_mem.write8(table + 13, 0x92);
    m.zGDTR_base = table; m.zGDTR_limit = 15;
    m.zLDTR_base = table; m.zLDTR_limit = 15; m.zLDTR_valid = true;
    m.zGPR.data[0] = ldt ? 12 : 8;
    const u8 code[] = {0x8e, static_cast<u8>(0xc0 | (seg << 3)), 0xf4};
    ASSERT_EQ(run_code(m, 0x5000, code, sizeof(code)), RUN_HALTED);
    ASSERT_EQ(m.phys_mem.read8(table + 13), 0x93);
    ASSERT_EQ(m.zSegCache.data[seg].zseg_type, 3U);
    m.model_fini();
  }
  for (bool accessed : {false, true}) for (bool wp : {false, true}) {
    x86::Model m; init_model(m);
    constexpr u64 table = 0x200000;
    write_gdt_data_desc(m, table, 1, 0, 0xfffff, 3, true, true);
    m.phys_mem.write8(table + 13, accessed ? 0xf3 : 0xf2);
    m.phys_mem.write64(0x3000, 0x87); // user code
    m.phys_mem.write64(0x3008, 0x200081); // supervisor, read-only GDT
    m.zGDTR_base = table; m.zGDTR_limit = 15; m.zcur_cpl = 3;
    if (!wp) m.zCR0 &= ~(1ULL << 16);
    m.zGPR.data[0] = 11;
    const u8 code[] = {0x8e, 0xe8}; // MOV GS, AX
    const int result = run_code(m, 0x5000, code, sizeof(code), 1);
    if (!accessed && wp) {
      ASSERT_EQ(result, RUN_FAULTED);
      ASSERT_EQ(m.zfault_vector, 14U);
      ASSERT_EQ(m.zfault_error_code, 3U); // supervisor write, present
      ASSERT_EQ(m.zCR2 >> 12, table >> 12);
      ASSERT_EQ(m.zSegReg.data[x86::SEG_GS], 0U);
    } else {
      ASSERT_EQ(result, RUN_OK);
      ASSERT_EQ(m.phys_mem.read8(table + 13), 0xf3);
      ASSERT_EQ(m.zSegCache.data[x86::SEG_GS].zseg_type, 3U);
    }
    m.model_fini();
  }
  // An outer IRETD must not commit CS before a fault setting SS.A.
  {
    x86::Model m; init_model(m);
    m.zcur_mode = x86::zCompatibilityMode;
    m.zSegCache.data[x86::SEG_CS].zseg_l = 0;
    m.zSegCache.data[x86::SEG_CS].zseg_db = 1;
    // The IRET frame is read using the current compatibility-mode SS.
    auto &ss = m.zSegCache.data[x86::SEG_SS];
    ss.zseg_db = 1;
    ss.zseg_limit = 0xffffffff;
    ss.zseg_s = ss.zseg_present = 1;
    ss.zseg_type = 3;
    write_gdt_code_desc(m, 0x200000, 1, 0, 0xfffff, 3, true, true);
    write_gdt_data_desc(m, 0x200000, 2, 0, 0xfffff, 3, true, true);
    m.phys_mem.write8(0x200015, 0xf2);
    m.phys_mem.write64(0x3008, 0x200081);
    m.zGDTR_base = 0x200000; m.zGDTR_limit = 23;
    const u32 frame[] = {0x6000, 11, 2, 0x8000, 19};
    m.phys_mem.write_bytes(0x80000, frame, sizeof(frame));
    const u8 code[] = {0xcf};
    ASSERT_EQ(run_code(m, 0x5000, code, sizeof(code)), RUN_FAULTED);
    ASSERT_EQ(m.zfault_vector, 14U);
    ASSERT_EQ(m.zSegReg.data[x86::SEG_CS], 0U);
    ASSERT_EQ(m.zSegCache.data[x86::SEG_CS].zseg_dpl, 0U);
    ASSERT_EQ(m.zGPR.data[4], 0x80000U);
    ASSERT_EQ(m.zcur_cpl, 0U);
    m.model_fini();
  }
  // A successful far JMP sets A on the destination code descriptor.
  x86::Model m; init_model_32(m);
  write_gdt_code_desc(m, 0x9000, 1, 0, 0xfffff, 0, true, true);
  m.phys_mem.write8(0x900d, 0x9a);
  m.zGDTR_base = 0x9000; m.zGDTR_limit = 15;
  const u8 jmp[] = {0xea, 0x00, 0x60, 0, 0, 8, 0};
  m.phys_mem.write8(0x6000, 0xf4);
  ASSERT_EQ(run_code(m, 0x5000, jmp, sizeof(jmp)), RUN_HALTED);
  ASSERT_EQ(m.phys_mem.read8(0x900d), 0x9b);
  ASSERT_EQ(m.zSegCache.data[x86::SEG_CS].zseg_type, 11U);
  m.model_fini();
}

TEST(far_pointer_load_destination_width_and_faults) {
  // SDM Vol.2A LDS/LES/LFS/LGS/LSS and Vol.1 3.4.1.1: the offset
  // updates the operand-sized destination. In particular, r16 preserves
  // the high bits that OS/2 keeps live across 16-bit LDS/LES calls.
  struct Op { u8 opcode; unsigned segment; bool escaped; };
  const Op ops[] = {{0xc4, x86::SEG_ES, false}, {0xc5, x86::SEG_DS, false},
      {0xb2, x86::SEG_SS, true}, {0xb4, x86::SEG_FS, true},
      {0xb5, x86::SEG_GS, true}};
  for (const auto &op : ops) for (unsigned mode : {16, 32, 64}) {
    if (mode == 64 && !op.escaped) continue;
    for (unsigned width : {16, 32, 64}) {
      if (width == 64 && mode != 64) continue;
      for (bool bad_selector : {false, true}) {
        x86::Model model;
        if (mode == 64) init_model(model);
        else {
          init_model_16(model);
          model.zcur_mode = x86::zProtectedMode;
          model.zCR0 |= 1;
          model.zSegCache.data[x86::SEG_CS].zseg_db = mode == 32;
        }
        model.zGDTR_base = 0x4000;
        model.zGDTR_limit = 0x0f;
        write_gdt_data_desc(model, 0x4000, 1, 0x9000, 0xffff, 0, true, false);
        const u64 initial = 0x12345678abcd5e40ULL;
        const u64 offset = 0x987654329abc3456ULL;
        model.zGPR.data[7] = initial;
        model.zGPR.data[3] = 0x6000;
        model.phys_mem.write64(0x6000, offset);
        model.phys_mem.write16(0x6000 + width / 8, bad_selector ? 0x18 : 8);
        std::vector<u8> code;
        if ((width == 16) != (mode == 16)) code.push_back(0x66);
        if (mode == 16) code.push_back(0x67); // [EBX], independent of operand size
        if (width == 64) code.push_back(0x48);
        if (op.escaped) code.push_back(0x0f);
        code.push_back(op.opcode);
        code.push_back(0x3b); // destination DI/EDI/RDI, memory source [BX/EBX/RBX]
        const auto old_segment = model.zSegReg.data[op.segment];
        const auto old_base = model.zSegCache.data[op.segment].zseg_base;
        const int result = run_code(model, 0x8000, code.data(), code.size(), 1);
        if (bad_selector) {
          ASSERT_EQ(result, RUN_FAULTED);
          ASSERT_EQ((u64)model.zGPR.data[7], initial);
          ASSERT_EQ(model.zSegReg.data[op.segment], old_segment);
          ASSERT_EQ(model.zSegCache.data[op.segment].zseg_base, old_base);
          ASSERT_EQ((u64)model.zRIP, 0x8000UL);
        } else {
          ASSERT_EQ(result, RUN_OK);
          const u64 expected = width == 16 ? (initial & ~0xffffULL) | (offset & 0xffff)
              : width == 32 ? u32(offset) : offset;
          ASSERT_EQ((u64)model.zGPR.data[7], expected);
          ASSERT_EQ((u64)model.zSegReg.data[op.segment], 8UL);
          ASSERT_EQ((u64)model.zSegCache.data[op.segment].zseg_base, 0x9000UL);
        }
        model.model_fini();
      }
    }
  }
}

static void init_call_gate(x86::Model &model, bool tss32, bool gate32,
                          unsigned params, unsigned target_dpl = 0) {
  init_model_16(model);
  model.zcur_mode = x86::zProtectedMode;
  model.zCR0 |= 1;
  model.zGDTR_base = 0x1000;
  model.zGDTR_limit = 0x3f;
  write_gdt_code_desc(model, 0x1000, 1, 0x10000, 0xffff, 3, false, false);
  write_gdt_code_desc(model, 0x1000, 2, 0x20000, 0xffff, target_dpl, false, false);
  write_gdt_data_desc(model, 0x1000, 3, 0x30000, 0xffff, 3, false, false);
  write_gdt_data_desc(model, 0x1000, 4, 0x40000, 0xffff, target_dpl, false, false);
  // Available 16- or 32-bit TSS at selector 28h, then load it with LTR.
  model.phys_mem.write64(0x1028, 0x60000000ULL | (tss32 ? 0x67 : 0x2b)
      | ((u64)(tss32 ? 0x89 : 0x81) << 40));
  model.zload_segment_register(x86::SEG_CS, 8);
  model.zRIP = 0x100;
  const u8 ltr[] = {0xb8, 0x28, 0, 0x0f, 0, 0xd8};
  model.phys_mem.write_bytes(0x10100, ltr, sizeof(ltr));
  model.zstep(UNIT);
  model.zstep(UNIT);
  const unsigned off = tss32 ? target_dpl * 8 + 4 : target_dpl * 4 + 2;
  if (tss32) model.phys_mem.write32(0x6000 + off, 0x900);
  else model.phys_mem.write16(0x6000 + off, 0x900);
  model.phys_mem.write16(0x6000 + off + (tss32 ? 4 : 2), 0x20 | target_dpl);
  // DPL3 call gate. High offset bits deliberately nonzero for the 16-bit gate.
  model.phys_mem.write64(0x1030, 0x0300 | (0x10ULL << 16)
      | ((u64)params << 32) | ((u64)(gate32 ? 0xec : 0xe4) << 40)
      | (gate32 ? 0 : 0xabcd000000000000ULL));
  model.zcur_cpl = 3;
  model.zload_segment_register(x86::SEG_CS, 0xb);
  model.zload_segment_register(x86::SEG_SS, 0x1b);
  model.zGPR.data[4] = 0x800;
  model.zRIP = 0x100;
  const u8 call[] = {0x9a, 0xad, 0xde, 0x33, 0};
  model.phys_mem.write_bytes(0x10100, call, sizeof(call));
}

TEST(ia32e_call_gate) {
  // Use an LDT gate and a GDT target. The old stack pointer names an
  // unmapped page, so copying even one parameter would fault.
  for (unsigned level : {0, 1, 2}) for (int variant = 0; variant < 6; ++variant) {
    x86::Model m;
    init_model(m);
    m.phys_mem.write64(0x1000, 0x2007);
    m.phys_mem.write64(0x2000, 0x3007);
    m.phys_mem.write64(0x3000, 0x87); // caller pages, 2nd MiB pair is supervisor
    m.zcur_cpl = 3;
    m.zSegReg.data[x86::SEG_CS] = 0x1b;
    m.zSegReg.data[x86::SEG_SS] = 0x23;
    m.zSegCache.data[x86::SEG_CS].zseg_dpl = 3;
    m.zSegCache.data[x86::SEG_SS].zseg_dpl = 3;
    m.zGDTR_base = 0x4000;
    m.zGDTR_limit = 0x27;
    m.zLDTR_base = 0x5000;
    m.zLDTR_limit = 0x17;
    m.zLDTR_valid = true;
    m.zTR = 0x28;
    m.zTR_base = 0x6000;
    m.zTR_limit = 11 + level * 8;
    const u64 old_sp = 0x123456780000ULL;
    const u64 top = 0x280003;
    const u64 dest = 0x123400008000ULL;
    m.zGPR.data[4] = old_sp;
    m.zGPR.data[7] = 0x7000;
    m.phys_mem.write64(0x4010, 0x00af9a000000ffffULL | (u64(level) << 45));
    m.phys_mem.write64(0x5008, 0x0000ec1f00138000ULL);
    m.phys_mem.write64(0x5010, dest >> 32);
    m.phys_mem.write64(0x6004 + 8 * level, top);
    m.phys_mem.write16(0x7004, 0xf); // gate in the LDT, RPL=3
    if (variant == 1) m.zTR_limit--; // RSP ends one byte beyond the TSS
    if (variant == 2) m.zLDTR_limit--; // upper gate entry truncated
    if (variant == 3) m.phys_mem.write8(0x4016, 0xef); // L=D=1
    if (variant == 4) m.phys_mem.write8(0x4015, 0x1a | (level << 5)); // absent
    if (variant == 5) m.phys_mem.write64(0x6004 + 8 * level, 0x4000000000000000ULL);
    const u8 code[] = {0xff, 0x1f};
    auto rc = run_code(m, 0x8000, code, sizeof(code), 1);
    if (variant == 0) {
      ASSERT_EQ(rc, RUN_OK);
      ASSERT_EQ(m.zcur_cpl, level);
      ASSERT_EQ(m.zSegReg.data[x86::SEG_CS], 0x10U | level);
      ASSERT_EQ(m.zSegReg.data[x86::SEG_SS], level);
      ASSERT_EQ(m.zSegCache.data[x86::SEG_SS].zseg_dpl, level);
      ASSERT_EQ(m.zRIP, dest);
      ASSERT_EQ(m.zGPR.data[4], top - 32);
      ASSERT_EQ(m.phys_mem.read64(top - 8), 0x23UL);
      ASSERT_EQ(m.phys_mem.read64(top - 16), old_sp);
      ASSERT_EQ(m.phys_mem.read64(top - 24), 0x1bUL);
      ASSERT_EQ(m.phys_mem.read64(top - 32), 0x8002UL);
      ASSERT_EQ(m.phys_mem.read8(0x4015), 0x9bU | (level << 5));
    } else {
      constexpr unsigned vec[] = {0, 10, 13, 13, 11, 12};
      constexpr unsigned err[] = {0, 0x28, 0xc, 0x10, 0x10, 0};
      ASSERT_EQ(rc, RUN_FAULTED);
      ASSERT_EQ(m.zfault_vector, vec[variant]);
      ASSERT_EQ(m.zfault_error_code, err[variant]);
      ASSERT_EQ(m.zcur_cpl, 3U);
      ASSERT_EQ(m.zGPR.data[4], old_sp);
      ASSERT_EQ(m.zSegReg.data[x86::SEG_SS], 0x23U);
      ASSERT_EQ(m.zRIP, 0x8000UL);
    }
    m.model_fini();
  }
}

TEST(legacy_jmp_call_gate) {
  // SDM Vol.2A JMP, CALL-GATE: gate width selects the offset; JMP
  // ignores parameter count and never switches stacks or privilege.
  for (bool gate32 : {false, true}) for (bool operand32 : {false, true})
      for (bool indirect : {false, true}) {
    x86::Model m; init_call_gate(m, true, gate32, 31, 3);
    write_gdt_code_desc(m, 0x1000, 2, 0x20000, 0x1ffff, 3, false, true);
    m.phys_mem.write8(0x1015, 0xfa); // code A=0
    if (gate32) m.phys_mem.write16(0x1036, 1); // offset 10300h
    m.zTR_limit = 0; // JMP must not read a privilege stack.
    m.phys_mem.write32(0x307fc, 0x12345678);
    std::vector<u8> code;
    if (operand32) code.push_back(0x66);
    if (indirect) {
      m.zGPR.data[3] = 0x700;
      m.phys_mem.write32(0x700, 0xdeadbeef);
      m.phys_mem.write16(0x700 + (operand32 ? 4 : 2), 0x33);
      code.insert(code.end(), {0xff, 0x2f}); // JMP FAR [BX]
    } else {
      code.insert(code.end(), {0xea, 0xef, 0xbe});
      if (operand32) code.insert(code.end(), {0xad, 0xde});
      code.insert(code.end(), {0x33, 0});
    }
    m.phys_mem.write_bytes(0x10100, code.data(), code.size());
    m.zstep(UNIT);
    ASSERT_EQ(m.zfault_pending, false);
    ASSERT_EQ(m.zRIP, gate32 ? 0x10300U : 0x300U);
    ASSERT_EQ(m.zSegReg.data[x86::SEG_CS], 0x13U);
    ASSERT_EQ(m.zcur_cpl, 3U);
    ASSERT_EQ(m.zGPR.data[4], 0x800U);
    ASSERT_EQ(m.zSegReg.data[x86::SEG_SS], 0x1bU);
    ASSERT_EQ(m.phys_mem.read32(0x307fc), 0x12345678U);
    ASSERT_EQ(m.phys_mem.read8(0x1015), 0xfbU);
    m.model_fini();
  }
  for (unsigned variant = 0; variant < 8; ++variant) {
    x86::Model m; init_call_gate(m, true, false, 0, 3);
    const u8 jmp[] = {0xea, 0, 0, 0x33, 0};
    m.phys_mem.write_bytes(0x10100, jmp, sizeof(jmp));
    if (variant == 0) m.phys_mem.write8(0x1035, 0xc4); // gate DPL2
    if (variant == 1) m.phys_mem.write8(0x1035, 0x64); // gate absent
    if (variant == 2) m.phys_mem.write16(0x1032, 0); // null target
    if (variant == 3) m.phys_mem.write8(0x1015, 0xda); // inward nonconforming
    if (variant == 4) m.phys_mem.write8(0x1015, 0x7a); // absent target
    if (variant == 5) m.phys_mem.write16(0x1010, 0x2ff); // offset > limit
    if (variant == 6) m.phys_mem.write8(0x1015, 0xf2); // data target
    if (variant == 7) m.phys_mem.write8(0x1015, 0xde); // conforming DPL2: valid
    m.zstep(UNIT);
    if (variant == 7) {
      ASSERT_EQ(m.zfault_pending, false);
      ASSERT_EQ(m.zRIP, 0x300U);
      ASSERT_EQ(m.zcur_cpl, 3U);
      ASSERT_EQ(m.zSegReg.data[x86::SEG_CS], 0x13U);
    } else {
      ASSERT_EQ(m.zfault_pending, true);
      ASSERT_EQ(m.zfault_vector, variant == 1 || variant == 4 ? 11U : 13U);
      ASSERT_EQ(m.zfault_error_code, variant < 2 ? 0x30U :
          variant == 2 || variant == 5 ? 0U : 0x10U);
      ASSERT_EQ(m.zRIP, 0x100U);
      ASSERT_EQ(m.zSegReg.data[x86::SEG_CS], 0xbU);
      ASSERT_EQ(m.zcur_cpl, 3U);
    }
    ASSERT_EQ(m.zGPR.data[4], 0x800U);
    m.model_fini();
  }
}

TEST(legacy_call_gate_privilege_stacks) {
  // Gate width and TSS width are independent. Check both TSS layouts,
  // CPL0/CPL1 targets, nonzero stack bases, copied parameters and ignored
  // operand offsets (SDM Vol.2A CALL, MORE-PRIVILEGE).
  for (bool tss32 : {false, true}) for (bool gate32 : {false, true}) {
    x86::Model model;
    const unsigned level = tss32 ? 1 : 0;
    init_call_gate(model, tss32, gate32, 2, level);
    model.zGPR.data[4] = 0x11220800;
    const unsigned slot = gate32 ? 4 : 2;
    for (unsigned i = 0; i < 2; ++i) {
      if (gate32) model.phys_mem.write32(0x30800 + i * slot, 0xabcd1234 + i);
      else model.phys_mem.write16(0x30800 + i * slot, 0x1234 + i);
    }
    model.zstep(UNIT);
    ASSERT_EQ(model.zfault_pending, false);
    ASSERT_EQ((u64)model.zcur_cpl, level);
    ASSERT_EQ((u64)model.zRIP, 0x300UL);
    ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_CS], 0x10UL | level);
    ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_SS], 0x20UL | level);
    ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_SS].zseg_base, 0x40000UL);
    const u64 sp = 0x900 - 6 * slot;
    ASSERT_EQ((u64)model.zGPR.data[4], 0x11220000 | sp);
    const u32 expected[] = {0x105, 0xb, gate32 ? 0xabcd1234U : 0x1234U,
        gate32 ? 0xabcd1235U : 0x1235U, gate32 ? 0x11220800U : 0x800U, 0x1b};
    for (unsigned i = 0; i < 6; ++i) {
      const u32 actual = gate32 ? model.phys_mem.read32(0x40000 + sp + i * slot)
                               : model.phys_mem.read16(0x40000 + sp + i * slot);
      ASSERT_EQ(actual, expected[i]);
    }
    ASSERT_EQ(model.phys_mem.read16(0x800), 0);
    model.model_fini();
  }
}

TEST(legacy_call_gate_same_privilege_and_faults) {
  for (unsigned variant = 0; variant < 5; ++variant) {
    x86::Model model;
    init_call_gate(model, false, false, 0, variant == 0 ? 3 : 0);
    if (variant == 0) model.zTR_limit = 0; // Same CPL must not inspect TSS.
    if (variant == 1) model.phys_mem.write8(0x1035, 0x64); // Gate not present.
    if (variant == 2) model.phys_mem.write8(0x1035, 0x84); // Gate DPL0.
    if (variant == 3) model.zTR_limit = 4; // SS0 extends beyond TSS limit.
    if (variant == 4) model.phys_mem.write16(0x6004, 0x23); // Wrong stack RPL.
    model.zstep(UNIT);
    if (variant == 0) {
      ASSERT_EQ(model.zfault_pending, false);
      ASSERT_EQ((u64)model.zcur_cpl, 3UL);
      ASSERT_EQ((u64)model.zGPR.data[4], 0x7fcUL);
      ASSERT_EQ(model.phys_mem.read16(0x307fc), 0x105);
      ASSERT_EQ(model.phys_mem.read16(0x307fe), 0xb);
      // A normal far return recovers the segmented caller stack.
      model.phys_mem.write8(0x20300, 0xcb);
      model.zstep(UNIT);
      ASSERT_EQ((u64)model.zRIP, 0x105UL);
      ASSERT_EQ((u64)model.zGPR.data[4], 0x800UL);
    } else {
      ASSERT_EQ(model.zfault_pending, true);
      ASSERT_EQ((u64)model.zfault_vector, variant == 1 ? 11UL : variant == 2 ? 13UL : 10UL);
      ASSERT_EQ((u64)model.zfault_error_code, variant < 3 ? 0x30UL : variant == 3 ? 0x28UL : 0x20UL);
      ASSERT_EQ((u64)model.zcur_cpl, 3UL);
      ASSERT_EQ((u64)model.zGPR.data[4], 0x800UL);
      ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_SS], 0x1bUL);
    }
    model.model_fini();
  }
}

TEST(legacy_privilege_stack_descriptor_faults) {
  // SDM Vol.2A CALL, MORE-PRIVILEGE: an invalid SS descriptor-table
  // index causes #TS, but paging faults during its implicit read remain #PF.
  for (bool page_fault : {false, true}) {
    x86::Model model;
    init_call_gate(model, true, true, 0);
    model.phys_mem.write16(0x6008, 0x1000); // SS0 descriptor at linear 0x2000.
    model.zGDTR_limit = page_fault ? 0x1007 : 0x3f;
    model.zCR0 |= 1UL << 31;
    model.zCR4 = 0;
    model.zCR3 = 0x7000;
    model.phys_mem.write32(0x7000, 0x8007);
    for (unsigned i = 0; i < 1024; ++i)
      model.phys_mem.write32(0x8000 + i * 4, i == 2 ? 0 : (i << 12) | 7);
    model.zstep(UNIT);
    ASSERT_EQ(model.zfault_pending, true);
    ASSERT_EQ((u64)model.zfault_vector, page_fault ? 14UL : 10UL);
    ASSERT_EQ((u64)model.zfault_error_code, page_fault ? 0UL : 0x1000UL);
    if (page_fault) ASSERT_EQ((u64)model.zCR2, 0x2000UL);
    ASSERT_EQ((u64)model.zcur_cpl, 3UL);
    ASSERT_EQ((u64)model.zRIP, 0x100UL);
    ASSERT_EQ((u64)model.zGPR.data[4], 0x800UL);
    ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_SS], 0x1bUL);
    model.model_fini();
  }
}

TEST(legacy_retf_code_validation) {
  // A Win16 loader returns to a not-present segment to demand-load it.
  // Check the whole return target, both operand widths and fault atomicity.
  for (bool wide : {false, true}) for (unsigned variant = 0; variant < 7; ++variant) {
    x86::Model model;
    init_call_gate(model, false, false, 0, 3);
    const unsigned slot = wide ? 4 : 2;
    const u8 ret[] = {0x66, 0xcb};
    model.phys_mem.write_bytes(0x10100, ret + !wide, wide ? 2 : 1);
    const u16 cs = variant == 2 ? 0 : variant == 3 ? 0x43 : 0x13;
    if (wide) {
      model.phys_mem.write32(0x30800, 0x300);
      model.phys_mem.write32(0x30804, cs);
    } else {
      model.phys_mem.write16(0x30800, 0x300);
      model.phys_mem.write16(0x30802, cs);
    }
    if (variant == 1) model.phys_mem.write8(0x1015, 0x7b); // NP
    if (variant == 4) model.phys_mem.write8(0x1015, 0xf3); // Data
    if (variant == 5) model.phys_mem.write8(0x1015, 0x9b); // DPL0
    if (variant == 6) model.phys_mem.write16(0x1010, 0x2ff); // Limit
    model.zumonitor_armed = true;
    model.zstep(UNIT);
    ASSERT_EQ(model.zumonitor_armed, true);
    if (variant == 0) {
      ASSERT_EQ(model.zfault_pending, false);
      ASSERT_EQ((u64)model.zRIP, 0x300UL);
      ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_CS], 0x13UL);
      ASSERT_EQ((u64)model.zGPR.data[4], 0x800UL + 2 * slot);
    } else {
      ASSERT_EQ(model.zfault_pending, true);
      ASSERT_EQ((u64)model.zfault_vector, variant == 1 ? 11UL : 13UL);
      ASSERT_EQ((u64)model.zfault_error_code,
          variant == 2 || variant == 6 ? 0UL : variant == 3 ? 0x40UL : 0x10UL);
      ASSERT_EQ((u64)model.zRIP, 0x100UL);
      ASSERT_EQ((u64)model.zGPR.data[4], 0x800UL);
      ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_CS], 0xbUL);
      ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_SS], 0x1bUL);
      ASSERT_EQ((u64)model.zcur_cpl, 3UL);
    }
    model.model_fini();
  }
}

TEST(legacy_retf_outer_parameters_and_faults) {
  for (bool wide : {false, true}) for (unsigned variant = 0; variant < 3; ++variant) {
    x86::Model model;
    init_call_gate(model, wide, wide, 2, wide ? 1 : 0);
    model.zstep(UNIT);
    ASSERT_EQ(model.zfault_pending, false);
    const unsigned slot = wide ? 4 : 2;
    const u8 ret[] = {0x66, 0xca, (u8)(2 * slot), 0};
    model.phys_mem.write_bytes(0x20300, ret + !wide, wide ? 4 : 3);
    model.zload_segment_register(x86::SEG_DS, wide ? 0x21 : 0x20);
    model.zload_segment_register(x86::SEG_ES, 0x1b);
    if (variant == 0) model.zGPR.data[4] |= 0x33440000; // High half before RETF
    if (variant == 1) model.phys_mem.write8(0x101d, 0x73); // Outer SS not present
    if (variant == 2) model.phys_mem.write8(0x101d, 0xd3); // Outer SS DPL2
    model.zumonitor_armed = true;
    model.zstep(UNIT);
    ASSERT_EQ(model.zumonitor_armed, variant != 0);
    if (variant == 0) {
      ASSERT_EQ(model.zfault_pending, false);
      ASSERT_EQ((u64)model.zRIP, 0x105UL);
      ASSERT_EQ((u64)model.zGPR.data[4], 0x33440800UL + 2 * slot);
      ASSERT_EQ((u64)model.zcur_cpl, 3UL);
      ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_CS], 0xbUL);
      ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_SS], 0x1bUL);
      ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_SS].zseg_base, 0x30000UL);
      ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_DS], 0UL);
      ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_ES], 0x1bUL);
    } else {
      ASSERT_EQ(model.zfault_pending, true);
      ASSERT_EQ((u64)model.zfault_vector, variant == 1 ? 12UL : 13UL);
      ASSERT_EQ((u64)model.zfault_error_code, 0x18UL);
      ASSERT_EQ((u64)model.zRIP, 0x300UL);
      ASSERT_EQ((u64)model.zcur_cpl, wide ? 1UL : 0UL);
      ASSERT_EQ((u64)model.zGPR.data[4], 0x900UL - 6 * slot);
      ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_SS], wide ? 0x21UL : 0x20UL);
    }
    model.model_fini();
  }
}

// Alignment checking precedes selector validation. Only the explicit
// word operand can raise #AC, even with an odd GDTR base.
TEST(descriptor_query_alignment) {
  x86::Model m;
  init_model(m);
  m.phys_mem.write64(0x1000, 0x2007);
  m.phys_mem.write64(0x2000, 0x3007);
  m.phys_mem.write64(0x3000, 0x87); // first 2 MiB user accessible
  m.phys_mem.write64(0x3008, 0);
  m.zGDTR_base = 0x9001;
  m.zGDTR_limit = 15;
  m.phys_mem.write64(0x9009, 0x00cff2000000ffff); // writable user data
  const u64 am = 1ULL << 18;
  const u8 cases[][3] = {
    {0x0f,0,0x27}, {0x0f,0,0x2f}, // VERR and VERW [rdi]
    {0x0f,2,7}, {0x0f,3,7},       // LAR and LSL eax,[rdi]
  };
  for (const auto &code : cases) {
    auto run = [&](u64 addr) {
      m.zGPR.data[7] = addr;
      return run_code(m, 0x100000, code, sizeof(code), 1) == RUN_FAULTED
             ? int(m.zfault_vector) : -1;
    };
    m.zcur_cpl = 3;
    m.zCR0 |= am;
    m.zAC_flag = 1;
    m.zCR2 = 0x1234;
    for (u16 sel : {0, 0xb, 0xfffb}) {
      m.phys_mem.write16(0x8001, sel);
      m.zGPR.data[0] = 0x123456789abcdef0;
      m.zZF = sel != 0xb;
      ASSERT_EQ(run(0x8001), 17);
      ASSERT_EQ(m.zfault_error_code, 0);
      ASSERT_EQ(m.zRIP, 0x100000);
      ASSERT_EQ(m.zZF, sel != 0xb);
      ASSERT_EQ(m.zGPR.data[0], 0x123456789abcdef0);
      m.phys_mem.write16(0x8000, sel);
      ASSERT_EQ(run(0x8000), -1);
      ASSERT_EQ(m.zZF, sel == 0xb);
    }
    ASSERT_EQ(run(0x1fffff), 17);
    ASSERT_EQ(run(0x200001), 17);
    ASSERT_EQ(run(0x0100000000000001), 13);
    ASSERT_EQ(m.zCR2, 0x1234);
    ASSERT_EQ(run(0x200000), 14);
    ASSERT_EQ(m.zCR2, 0x200000);
    m.zAC_flag = 0;
    ASSERT_EQ(run(0x8001), -1);
    ASSERT_EQ(run(0x1fffff), 14);
    m.zAC_flag = 1;
    m.zCR0 &= ~am;
    ASSERT_EQ(run(0x8001), -1);
    m.zCR0 |= am;
    m.zcur_cpl = 0;
    ASSERT_EQ(run(0x8001), -1);
  }
  m.model_fini();
}

TEST(ldt_cached_descriptor_lookup) {
  x86::Model model;
  init_model_16(model);
  model.zcur_mode = x86::zProtectedMode;
  model.zCR0 |= 1;
  model.zGDTR_base = 0x1000;
  model.zGDTR_limit = 0x17;
  // GDT selector 10h describes LDT at 5000h, length 16 bytes.
  model.phys_mem.write64(0x1010, 0x000082005000000fULL);
  write_gdt_data_desc(model, 0x5000, 1, 0x30000, 0x4567, 0, false, false);
  model.zGPR.data[0] = 0x10;
  const u8 lldt[] = {0x0f, 0, 0xd0};
  model.phys_mem.write_bytes(0x200, lldt, sizeof(lldt));
  model.zRIP = 0x200;
  model.zstep(UNIT);
  ASSERT_EQ(model.zfault_pending, false);
  ASSERT_EQ((u64)model.zLDTR, 0x10UL);
  // Changing the GDT entry cannot change the LDTR's hidden cached base.
  model.phys_mem.write64(0x1010, 0);
  model.zGPR.data[0] = 0x0c; // LDT entry 1, RPL0
  const u8 lookups[] = {
    0x8e, 0xc0,       // mov es,ax
    0x0f, 0x02, 0xd8, // lar bx,ax
    0x0f, 0x03, 0xc8, // lsl cx,ax
    0x0f, 0x00, 0xe0, // verr ax
    0x0f, 0x00, 0xe8, // verw ax
  };
  model.phys_mem.write_bytes(0x300, lookups, sizeof(lookups));
  model.zRIP = 0x300;
  model.zstep(UNIT);
  ASSERT_EQ(model.zfault_pending, false);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_ES].zseg_base, 0x30000UL);
  for (unsigned i = 0; i < 4; ++i) {
    model.zstep(UNIT);
    ASSERT_EQ(model.zfault_pending, false);
    ASSERT_EQ((u64)model.zZF, 1UL);
  }
  ASSERT_EQ((u64)model.zGPR.data[3], 0x9300UL);
  ASSERT_EQ((u64)model.zGPR.data[1], 0x4567UL);
  // LLDT NULL invalidates future LDT references, but not loaded ES.
  model.zGPR.data[0] = 0;
  model.zRIP = 0x200;
  model.zstep(UNIT);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_ES].zseg_base, 0x30000UL);
  model.zGPR.data[0] = 0xc;
  model.zRIP = 0x302;
  model.zstep(UNIT); // LAR reports ZF=0 instead of raising an exception.
  ASSERT_EQ(model.zfault_pending, false);
  ASSERT_EQ((u64)model.zZF, 0UL);
  model.zRIP = 0x300;
  model.zstep(UNIT);
  ASSERT_EQ(model.zfault_pending, true);
  ASSERT_EQ((u64)model.zfault_vector, 13UL);
  ASSERT_EQ((u64)model.zfault_error_code, 0xcUL);
  model.model_fini();
}

TEST(lldt_descriptor_validation) {
  for (unsigned variant = 0; variant < 5; ++variant) {
    x86::Model model;
    init_model_16(model);
    model.zcur_mode = x86::zProtectedMode;
    model.zCR0 |= 1;
    model.zGDTR_base = 0x1000;
    model.zGDTR_limit = variant == 0 ? 0x16 : 0x17;
    model.phys_mem.write64(0x1010, 0x000082005000000fULL);
    if (variant == 1) model.phys_mem.write8(0x1015, 0x92); // data segment
    if (variant == 2) model.phys_mem.write8(0x1015, 2); // absent LDT
    if (variant == 4) model.zcur_mode = x86::zRealMode;
    model.zGPR.data[0] = variant == 3 ? 0x14 : 0x10;
    const u8 lldt[] = {0x0f, 0, 0xd0};
    model.phys_mem.write_bytes(0x200, lldt, sizeof(lldt));
    model.zRIP = 0x200;
    model.zstep(UNIT);
    ASSERT_EQ(model.zfault_pending, true);
    ASSERT_EQ((u64)model.zfault_vector, variant == 2 ? 11UL : variant == 4 ? 6UL : 13UL);
    ASSERT_EQ((u64)model.zLDTR, 0UL);
    model.model_fini();
  }
}

TEST(far_pointer_load_16_preserves_upper_register) {
  // SDM Vol.2A LDS/LES/LFS/LGS/LSS: m16:16 loads only r16. Windows 95
  // executes LES BP in VM86 with a live pointer in EBP's upper half.
  const u8 opcodes[5][2] = {{0xc4, 0}, {0xc5, 0},
                           {0x0f, 0xb2}, {0x0f, 0xb4}, {0x0f, 0xb5}};
  const int segments[] = {x86::SEG_ES, x86::SEG_DS, x86::SEG_SS,
                          x86::SEG_FS, x86::SEG_GS};
  for (unsigned mode = 0; mode < 3; ++mode) {
    for (unsigned op = 0; op < 5; ++op) {
      x86::Model model;
      init_model_16(model);
      if (mode != 0) {
        model.zCR0 |= 1;
        model.zcur_mode = mode == 1 ? x86::zProtectedMode : x86::zVirtual8086Mode;
        model.zcur_cpl = mode == 2 ? 3 : 0;
        model.zGDTR_base = 0x1000;
        model.zGDTR_limit = 0x17;
        model.phys_mem.write64(0x1010, 0x000092000000ffffULL);
        if (mode == 1) model.zSegReg.data[x86::SEG_DS] = 0x10;
        if (mode == 2)
          for (int seg = 0; seg < 6; ++seg) model.zSegCache.data[seg].zseg_dpl = 3;
      }
      model.zGPR.data[3] = 0x800;
      model.zGPR.data[5] = 0xc13c0900;
      model.phys_mem.write16(0x800, 0x13c0);
      model.phys_mem.write16(0x802, 0x10);
      u8 code[] = {opcodes[op][0], opcodes[op][1], 0x2f}; // r16=BP, [BX]
      if (op < 2) { code[1] = 0x2f; }
      model.phys_mem.write_bytes(0x200, code, op < 2 ? 2 : 3);
      model.zRIP = 0x200;
      model.zstep(UNIT);
      ASSERT_EQ(model.zfault_pending, false);
      ASSERT_EQ((u64)model.zGPR.data[5], 0xc13c13c0UL);
      ASSERT_EQ((u64)model.zSegReg.data[segments[op]], 0x10UL);
      model.model_fini();
    }
  }
}

TEST(far_pointer_load_32_zero_extends_register) {
  for (u8 opcode : {u8(0xb4), u8(0xb5)}) {
    x86::Model model;
    init_model(model);
    model.zGPR.data[3] = 0x80000;
    model.zGPR.data[5] = 0xaabbccddc13c0900ULL;
    model.phys_mem.write32(0x80000, 0x123413c0);
    model.phys_mem.write16(0x80004, 0); // null FS/GS selector is permitted
    const u8 code[] = {0x0f, opcode, 0x2b}; // LFS/LGS EBP,[RBX]
    model.phys_mem.write_bytes(0x100000, code, sizeof(code));
    model.zRIP = 0x100000;
    model.zstep(UNIT);
    ASSERT_EQ(model.zfault_pending, false);
    ASSERT_EQ((u64)model.zGPR.data[5], 0x123413c0UL);
    model.model_fini();
  }
}

TEST(far_pointer_load_fault_preserves_destination) {
  // The SDM performs segment checks before assigning DEST := Offset(SRC).
  const u8 opcodes[5][2] = {{0xc4, 0}, {0xc5, 0},
                           {0x0f, 0xb2}, {0x0f, 0xb4}, {0x0f, 0xb5}};
  for (unsigned op = 0; op < 5; ++op) {
    x86::Model model;
    init_model_16(model);
    model.zCR0 |= 1;
    model.zcur_mode = x86::zProtectedMode;
    model.zGDTR_base = 0x1000;
    model.zGDTR_limit = 0x17;
    model.zSegReg.data[x86::SEG_DS] = 0x10;
    model.phys_mem.write64(0x1010, 0x000092000000ffffULL);
    model.zGPR.data[3] = 0x800;
    model.zGPR.data[5] = 0xc13c7f70;
    model.phys_mem.write16(0x800, 0x13c0);
    model.phys_mem.write16(0x802, 0x18); // beyond the GDT limit
    u8 code[] = {opcodes[op][0], opcodes[op][1], 0x2f};
    if (op < 2) { code[1] = 0x2f; }
    model.phys_mem.write_bytes(0x200, code, op < 2 ? 2 : 3);
    model.zRIP = 0x200;
    model.zstep(UNIT);
    ASSERT_EQ(model.zfault_pending, true);
    ASSERT_EQ((u64)model.zfault_vector, 13UL);
    ASSERT_EQ((u64)model.zfault_error_code, 0x18UL);
    ASSERT_EQ((u64)model.zGPR.data[5], 0xc13c7f70UL);
    ASSERT_EQ((u64)model.zRIP, 0x200UL);
    model.model_fini();
  }
}

TEST(iret_64bit_checks) {
  // SDM Vol.2A IRET, IA-32e-MODE: 64-bit mode pops SS:RSP at every
  // operand size; a return to an outer level nulls data segments the new
  // CPL may not use; the code descriptor's DPL must match the RPL.
  auto desc = [](x86::Model &m, int index, u32 type, int dpl, bool l, bool db) {
    m.phys_mem.write32(0x9000 + index * 8, 0xFFFF);
    m.phys_mem.write32(0x9000 + index * 8 + 4,
                       (type << 8) | (1U << 12) | (dpl << 13) | (1U << 15) |
                       (0xFU << 16) | (l ? 1U << 21 : 0) | (db ? 1U << 22 : 0) | (1U << 23));
  };
  struct Case { const char *name; bool q; u16 cs; u16 ss; int cs_dpl; u32 vector; u32 err; };
  const Case cases[] = {
    {"IRETD same CPL", false, 0x08, 0x10, 0, 0, 0},
    {"IRETQ to CPL 3", true, 0x1B, 0x23, 3, 0, 0},
    {"IRETQ, DPL != RPL", true, 0x18, 0x10, 3, 13, 0x18},
    {"IRETQ, SS RPL != RPL", true, 0x1B, 0x20, 3, 13, 0x20},
  };
  for (const Case &c : cases) {
    x86::Model model;
    init_model(model);
    desc(model, 1, 0xB, 0, true, false);
    desc(model, 2, 0x3, 0, false, true);
    desc(model, 3, 0xB, c.cs_dpl, true, false);
    desc(model, 4, 0x3, 3, false, true);
    model.zGDTR_base = 0x9000;
    model.zGDTR_limit = 0x27;
    model.zSegReg.data[x86::SEG_DS] = 0x10;
    model.zSegCache.data[x86::SEG_DS].zseg_dpl = 0;
    u64 sp = 0x8000;
    unsigned w = c.q ? 8 : 4;
    const u64 frame[] = {0x7000, c.cs, 0x202, 0x7800, c.ss};
    for (unsigned i = 0; i < 5; i++)
      c.q ? model.phys_mem.write64(sp + i * w, frame[i])
          : model.phys_mem.write32(sp + i * w, (u32)frame[i]);
    model.zGPR.data[4] = sp;
    const u8 code[] = {0x48, 0xCF};
    model.phys_mem.write_bytes(0x6000, c.q ? code : code + 1, c.q ? 2 : 1);
    model.zRIP = 0x6000;
    model.zstep(UNIT);
    if (c.vector) {
      ASSERT_EQ(model.zfault_pending, true);
      ASSERT_EQ((u64)model.zfault_vector, (u64)c.vector);
      ASSERT_EQ((u64)model.zfault_error_code, (u64)c.err);
    } else {
      ASSERT_EQ(model.zfault_pending, false);
      ASSERT_EQ((u64)model.zRIP, 0x7000UL);
      ASSERT_EQ((u64)model.zGPR.data[4], 0x7800UL);
      ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_CS], (u64)c.cs);
      ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_SS], (u64)c.ss);
      ASSERT_EQ((u64)model.zcur_cpl, (u64)(c.cs & 3));
      ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_DS], (c.cs & 3) ? 0UL : 0x10UL);
      ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_DS].zseg_present, (c.cs & 3) ? 0UL : 1UL);
    }
    model.model_fini();
  }
}

TEST(retf_64bit_checks) {
  // SDM Vol.2B RET, IA-32e Mode: the return CS is checked like in
  // protected mode and an outer return validates SS and nulls DS.
  auto desc = [](x86::Model &m, int index, u32 type, int dpl, bool l, bool db) {
    m.phys_mem.write32(0x9000 + index * 8, 0xFFFF);
    m.phys_mem.write32(0x9000 + index * 8 + 4,
                       (type << 8) | (1U << 12) | (dpl << 13) | (1U << 15) |
                       (0xFU << 16) | (l ? 1U << 21 : 0) | (db ? 1U << 22 : 0) | (1U << 23));
  };
  struct Case { u16 cs; u16 ss; u32 cs_type; u32 vector; u32 err; };
  const Case cases[] = {
    {0x1B, 0x23, 0xB, 0, 0},
    {0x1B, 0x23, 0x3, 13, 0x18},  // not a code segment
    {0x1B, 0x10, 0xB, 13, 0x10},  // SS DPL 0 at CPL 3
    {0x1B, 0x03, 0xB, 13, 0},     // null SS returning to CPL 3
  };
  for (const Case &c : cases) {
    x86::Model model;
    init_model(model);
    desc(model, 2, 0x3, 0, false, true);
    desc(model, 3, c.cs_type, 3, true, false);
    desc(model, 4, 0x3, 3, false, true);
    model.zGDTR_base = 0x9000;
    model.zGDTR_limit = 0x27;
    model.zSegReg.data[x86::SEG_DS] = 0x10;
    const u64 frame[] = {0x7000, c.cs, 0x7800, c.ss};
    for (unsigned i = 0; i < 4; i++) model.phys_mem.write64(0x8000 + i * 8, frame[i]);
    model.zGPR.data[4] = 0x8000;
    const u8 code[] = {0x48, 0xCB};  // RETFQ
    model.phys_mem.write_bytes(0x6000, code, sizeof(code));
    model.zRIP = 0x6000;
    model.zstep(UNIT);
    if (c.vector) {
      ASSERT_EQ(model.zfault_pending, true);
      ASSERT_EQ((u64)model.zfault_vector, (u64)c.vector);
      ASSERT_EQ((u64)model.zfault_error_code, (u64)c.err);
      ASSERT_EQ((u64)model.zcur_cpl, 0UL);
    } else {
      ASSERT_EQ(model.zfault_pending, false);
      ASSERT_EQ((u64)model.zRIP, 0x7000UL);
      ASSERT_EQ((u64)model.zGPR.data[4], 0x7800UL);
      ASSERT_EQ((u64)model.zcur_cpl, 3UL);
      ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_SS], 0x23UL);
      ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_DS], 0UL);
    }
    model.model_fini();
  }
}

TEST(protected_mode_far_jmp_ea) {
  // Far JMP (EA) in protected mode:
  // Set up GDT with a flat 32-bit code segment at selector 0x08.
  // Execute EA xx xx 08 00 to jump to CS=0x08:offset.
  x86::Model model;
  init_model_32(model);

  u64 gdt_base = 0x200000;
  // GDT[0] = null
  model.phys_mem.write32(gdt_base, 0);
  model.phys_mem.write32(gdt_base + 4, 0);
  // GDT[1] = flat 32-bit code segment (selector 0x08)
  write_gdt_code_desc(model, gdt_base, 1, 0, 0xFFFFF, 0, true, true);
  // GDT[2] = flat 32-bit data segment (selector 0x10)
  write_gdt_data_desc(model, gdt_base, 2, 0, 0xFFFFF, 0, true, true);

  model.zGDTR_base = gdt_base;
  model.zGDTR_limit = 0x17;  // 3 entries * 8 - 1

  // Place HLT at target 0x100020
  model.phys_mem.write_bytes(0x100020, (const u8[]){0xF4}, 1);

  // EA 20 00 10 00 08 00 = JMP 0x0008:0x00100020
  u8 code[] = { 0xEA, 0x20, 0x00, 0x10, 0x00, 0x08, 0x00 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)(model.zSegReg.data[x86::SEG_CS] & 0xFFFC), 0x0008UL);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_CS].zseg_base, 0UL);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_CS].zseg_db, 1UL);

  model.model_fini();
}

TEST(protected_mode_far_jmp_ff5) {
  // Far JMP indirect (FF /5) in protected mode
  x86::Model model;
  init_model_32(model);

  u64 gdt_base = 0x200000;
  model.phys_mem.write32(gdt_base, 0);
  model.phys_mem.write32(gdt_base + 4, 0);
  write_gdt_code_desc(model, gdt_base, 1, 0, 0xFFFFF, 0, true, true);
  model.zGDTR_base = gdt_base;
  model.zGDTR_limit = 0x0F;

  // Place HLT at target
  model.phys_mem.write_bytes(0x100030, (const u8[]){0xF4}, 1);

  // Far pointer at 0x300000: offset(32) + selector(16)
  model.phys_mem.write32(0x300000, 0x00100030);  // offset
  model.phys_mem.write16(0x300004, 0x0008);       // selector

  model.zGPR.data[7] = 0x300000;  // EDI

  // FF 2F = JMP far [EDI] (FF /5, ModR/M = 0x2F: reg=5, rm=7)
  u8 code[] = { 0xFF, 0x2F, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)(model.zSegReg.data[x86::SEG_CS] & 0xFFFC), 0x0008UL);

  model.model_fini();
}

TEST(real_to_protected_mode_transition) {
  // Classic boot sequence: real mode → protected mode via far JMP
  x86::Model model;
  init_model_16(model);

  u64 gdt_base = 0x1000;

  // GDT[0] = null descriptor
  model.phys_mem.write32(gdt_base, 0);
  model.phys_mem.write32(gdt_base + 4, 0);
  // GDT[1] = flat 32-bit code segment, selector 0x08
  write_gdt_code_desc(model, gdt_base, 1, 0, 0xFFFFF, 0, true, true);
  // GDT[2] = flat 32-bit data segment, selector 0x10
  write_gdt_data_desc(model, gdt_base, 2, 0, 0xFFFFF, 0, true, true);

  // GDT descriptor for LGDT: 6 bytes at 0x2000
  // limit = 23 (3 entries * 8 - 1)
  model.phys_mem.write16(0x2000, 0x17);
  // base = 0x1000 (32-bit in real mode via 66h override)
  model.phys_mem.write32(0x2002, gdt_base);

  // Protected mode entry point: at linear 0x3000
  // mov ax, 0x10; mov ds, ax; mov eax, 0xDEAD; hlt
  u8 pm_code[] = {
    0x66, 0xB8, 0x10, 0x00, 0x00, 0x00,  // mov eax, 0x10
    0x8E, 0xD8,                            // mov ds, ax
    0x66, 0xB8, 0xAD, 0xDE, 0x00, 0x00,  // mov eax, 0xDEAD
    0xF4,                                  // hlt
  };
  model.phys_mem.write_bytes(0x3000, pm_code, sizeof(pm_code));

  // Real mode code at 0x0000:
  // cli                        ; FA
  // lgdt [0x2000]              ; 66 0F 01 16 00 20 (with 66h for 32-bit base)
  // mov eax, cr0               ; 0F 20 C0
  // or al, 1                   ; 0C 01
  // mov cr0, eax               ; 0F 22 C0
  // jmp 0x08:0x3000            ; EA 00 30 08 00 (16-bit offset in real mode)
  //
  // Wait — after setting PE, we need a 32-bit far jmp. Use 66h prefix:
  // 66 EA 00 30 00 00 08 00    ; JMP 0x0008:0x00003000 (32-bit operand size)
  u8 rm_code[] = {
    0xFA,                                  // cli
    0x66, 0x0F, 0x01, 0x16, 0x00, 0x20,  // lgdt [0x2000] (addr-size 16, 32-bit base via 66h)
    0x0F, 0x20, 0xC0,                     // mov eax, cr0
    0x0C, 0x01,                            // or al, 1
    0x0F, 0x22, 0xC0,                     // mov cr0, eax
    0x66, 0xEA, 0x00, 0x30, 0x00, 0x00, 0x08, 0x00,  // jmp 0x0008:0x00003000
  };
  int kind = run_code(model, 0x0000, rm_code, sizeof(rm_code));
  ASSERT_EQ(kind, RUN_HALTED);

  // Verify we're in protected mode
  ASSERT_EQ((u64)(model.zCR0 & 1), 1UL);  // PE=1
  ASSERT_EQ((u64)(model.zSegReg.data[x86::SEG_CS] & 0xFFFC), 0x0008UL);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_CS].zseg_db, 1UL);  // 32-bit code
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_CS].zseg_base, 0UL);
  // DS should be loaded with selector 0x10
  ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_DS], 0x0010UL);
  // EAX should be 0xDEAD
  ASSERT_EQ((u64)(u32)model.zGPR.data[0], 0xDEADUL);

  model.model_fini();
}

TEST(mov_cr0_ignores_upper_half_outside_64bit) {
  // SDM Vol.2B MOV CR: outside 64-bit mode the operand is 32 bits, so
  // RAX[63:32] (undefined after a 32-bit write there) must not cause #GP.
  x86::Model model;
  init_model_16(model);
  model.zGPR.data[0] = 0xFFFFFFFF00000011ULL;
  const u8 code[] = {0x0F, 0x22, 0xC0, 0xF4};  // mov cr0, eax; hlt
  ASSERT_EQ(run_code(model, 0x2000, code, sizeof(code)), RUN_HALTED);
  ASSERT_EQ(model.zCR0, 0x11u);
  ASSERT_EQ(model.zcur_mode, x86::zProtectedMode);
  model.model_fini();
}

TEST(lmsw_enters_protected_mode) {
  // SDM Vol.2A LMSW: setting PE enters protected mode. The following
  // far jump must use the descriptor base, not selector << 4.
  for (bool memory_source : {false, true}) {
    x86::Model model;
    init_model_16(model);
    write_gdt_code_desc(model, 0x5000, 1, 0x10000, 0xFFFF, 0, false, false);
    model.zGDTR_base = 0x5000;
    model.zGDTR_limit = 15;
    model.phys_mem.write16(0x4000, 0xFFF1);
    model.zGPR.data[0] = 0xFFF1;
    const u8 reg_code[] = {0x0F, 0x01, 0xF0, 0xEA, 0x00, 0x30, 0x08, 0x00};
    const u8 mem_code[] = {0x66, 0x0F, 0x01, 0x36, 0x00, 0x40,
                          0xEA, 0x00, 0x30, 0x08, 0x00};
    const u8 target[] = {0xB8, 0xEF, 0xBE, 0xF4};
    model.phys_mem.write_bytes(0x13000, target, sizeof(target));
    model.phys_mem.write8(0x3080, 0xF4); // old, incorrect real-mode target
    ASSERT_EQ(run_code(model, 0x2000,
                       memory_source ? mem_code : reg_code,
                       memory_source ? sizeof(mem_code) : sizeof(reg_code)), RUN_HALTED);
    ASSERT_EQ(model.zcur_mode, x86::zProtectedMode);
    ASSERT_EQ(model.zCR0, 0x31u); // high source bits leave CR0 unchanged
    ASSERT_EQ(model.zSegCache.data[x86::SEG_CS].zseg_base, 0x10000u);
    ASSERT_EQ(model.zGPR.data[0], 0xBEEFu);
    model.model_fini();
  }
}

TEST(lmsw_preserves_pe_and_long_mode) {
  x86::Model model;
  init_model(model);
  u64 original_cr0 = model.zCR0;
  // A zero PE source cannot leave protected/IA-32e mode; MP/EM/TS load.
  model.zGPR.data[0] = 0x000E;
  const u8 code[] = {0x0F, 0x01, 0xF0, 0xF4};
  ASSERT_EQ(run_code(model, 0x5000, code, sizeof(code)), RUN_HALTED);
  ASSERT_EQ(model.zCR0, original_cr0 | 0xEu);
  ASSERT_EQ(model.zcur_mode, x86::zLongMode);
  model.model_fini();
}

// =========================================================================
// Legacy state and interrupt returns
// =========================================================================

TEST(x87_host_environment) {
  x86::Model model;
  init_model(model);
  model.zx87_init(UNIT);
  model.z__f80_from_f64(&model.zx87_ST.data[0], 0x3FF8000000000000ULL); // 1.5

  // Host rounds down and has IE set after 0/0. Guest rounds to nearest
  // and sets PE instead. Restore the host environment before assertions.
  u8 saved[108];
  const u16 control = 0x077F;
  asm volatile("fnsave %[saved]\n\t"
               "fldcw %[cw]\n\t"
               "fldz\n\tfldz\n\tfdivp\n\tfstp %%st(0)"
               : [saved] "=&m"(saved) : [cw] "m"(control) : "memory");
  const u64 rounded = model.z__f80_to_int32(model.zx87_ST.data[0]);
  u16 cw, sw;
  asm volatile("fnstcw %[cw]\n\tfnstsw %[sw]\n\tfrstor %[saved]"
               : [cw] "=m"(cw), [sw] "=m"(sw) : [saved] "m"(saved) : "memory");
  ASSERT_EQ(cw, control);
  ASSERT_EQ(sw & 0x3F, 1);
  ASSERT_EQ(rounded, 2u);
  ASSERT_EQ(model.z__take_x87_flags(UNIT), 0x220u);
  model.model_fini();
}

TEST(x87_numerical_status) {
  x86::Model model;
  init_model(model);
  model.zGPR.data[7] = 0x8000;
  model.phys_mem.write64(0x8000, 0x3FF8000000000000ULL);  // 1.5
  model.phys_mem.write32(0x8008, 1);                      // smallest positive binary32
  const u8 code[] = {
    0xDB, 0xE3,        // FNINIT
    0xDD, 0x07,        // FLD qword [RDI]
    0xDB, 0x57, 0x10,  // FIST dword [RDI+16], rounds up to 2
    0xDF, 0xE0,        // FNSTSW AX
    0xDD, 0x5F, 0x18,  // FSTP qword [RDI+24], exact
    0xDD, 0x7F, 0x20,  // FNSTSW [RDI+32]
    0xD9, 0x47, 0x08,  // FLD dword [RDI+8], denormal
    0xDB, 0x5F, 0x28,  // FISTP dword [RDI+40]
    0xF4,
  };
  ASSERT_EQ(run_code(model, 0x5000, code, sizeof(code)), RUN_HALTED);
  ASSERT_EQ(model.phys_mem.read32(0x8010), 2u);
  ASSERT_EQ(model.zGPR.data[0], 0x3A20u);            // TOP=7, C1 and PE
  ASSERT_EQ(model.phys_mem.read16(0x8020), 0x20u);   // PE remains set
  ASSERT_EQ(model.zx87_sw, 0x22u);                    // DE and PE
  model.model_fini();
}

TEST(fisttp_sse3) {
  x86::Model model;
  init_model(model);
  for (bool sse3 : {true, false}) {
    if (sse3) model.zenable_features_v2(UNIT);
    else model.zenable_features_v1(UNIT);
    model.zGPR.data[0] = 1;
    const u8 cpuid[] = {0x0F, 0xA2};
    ASSERT_EQ(run_code(model, 0x5000, cpuid, sizeof(cpuid), 1), RUN_OK);
    ASSERT_EQ(model.zGPR.data[1] & 1, sse3);

    // FISTTP is an x87 instruction even though SSE3 introduced it.
    model.zCR4 &= ~(1UL << 9); // OSFXSR
    for (u8 op : {0xDF, 0xDB, 0xDD}) {
      // The register encodings are FCMOVNE (DB) and FXCH aliases (DF, DD).
      const u8 setup[] = {0xDB, 0xE3, 0xD9, 0xE8, op, 0xC8}; // fninit; fld1; op st(0)
      ASSERT_EQ(run_code(model, 0x5000, setup, sizeof(setup), 3), RUN_OK);
      const u8 store[] = {op, 0x0F}; // fisttp [rdi]
      model.zGPR.data[7] = 0x400000; // unmapped
      ASSERT_EQ(run_code(model, 0x6000, store, sizeof(store), 1), RUN_FAULTED);
      ASSERT_EQ(model.zfault_vector, sse3 ? 14 : 6);
      ASSERT_EQ(model.zx87_sw, 0x3800u);

      model.zGPR.data[7] = 0x8000;
      model.phys_mem.write64(0x8000, 0);
      ASSERT_EQ(run_code(model, 0x6000, store, sizeof(store), 1),
                sse3 ? RUN_OK : RUN_FAULTED);
      if (!sse3) ASSERT_EQ(model.zfault_vector, 6);
      ASSERT_EQ(model.phys_mem.read64(0x8000), sse3 ? 1u : 0u);
      ASSERT_EQ(model.zx87_sw, sse3 ? 0u : 0x3800u);
    }
  }
  model.model_fini();
}

TEST(x87_unmasked_precision_pointers) {
  x86::Model model;
  init_model(model);
  model.zvendor = x86::zVendor_Intel;
  model.zhas_fdp_excptn_only = true;
  model.zGPR.data[7] = 0x8000;
  model.phys_mem.write64(0x8000, 0x3FF8000000000000ULL); // 1.5
  model.phys_mem.write16(0x8008, 0x035F); // unmask precision
  const u8 code[] = {
    0xDB, 0xE3,        // FNINIT
    0xD9, 0x6F, 0x08,  // FLDCW [RDI+8]
    0xDD, 0x07,        // FLD qword [RDI]
    0xDB, 0x5F, 0x10,  // FISTP dword [RDI+16]
    0xF4,
  };
  ASSERT_EQ(run_code(model, 0x5000, code, sizeof(code)), RUN_HALTED);
  ASSERT_EQ(model.phys_mem.read32(0x8010), 2u);
  ASSERT_EQ(model.zx87_fop, 0x35Fu);
  ASSERT_EQ(model.zx87_fdp, 0x8010u);
  model.model_fini();
}

TEST(x87_pending_exception) {
  x86::Model model;
  init_model(model);
  model.zGPR.data[7] = 0x8000;
  model.phys_mem.write16(0x8000, 0x037B); // unmask divide by zero
  // Create ZE while masked, then unmask it. FLDCW must finish before
  // the following instruction sees the pending exception.
  const u8 setup[] = {
    0xDB, 0xE3,              // fninit
    0xD9, 0xE8, 0xD9, 0xEE,  // fld1; fldz
    0xDE, 0xF9,              // fdivp
    0xD9, 0x2F,              // fldcw [rdi]
  };
  ASSERT_EQ(run_code(model, 0x5000, setup, sizeof(setup), 5), RUN_OK);
  ASSERT_EQ(model.zx87_sw & 0x8084, 0x8084u); // B, ES and ZE
  const u64 sw = model.zx87_sw, tw = model.zx87_tw, fip = model.zx87_fip;
  const struct { u8 code[2]; int vector; u64 cr0; } cases[] = {
    {{0x9B},       16, 0},   // fwait
    {{0xDD, 0x1F}, 16, 0},   // fstp must not pop or write
    {{0xD9, 0xD1},  6, 0},   // reserved encoding
    {{0x9B},        7, 0xA}, // MP and TS take priority over #MF
  };
  const u64 cr0 = model.zCR0;
  for (const auto &c : cases) {
    model.zCR0 = cr0 | c.cr0;
    ASSERT_EQ(run_code(model, 0x6000, c.code, sizeof(c.code), 1), RUN_FAULTED);
    ASSERT_EQ(model.zfault_vector, c.vector);
    ASSERT_EQ(model.zRIP, 0x6000u);
    ASSERT_EQ(model.zx87_sw, sw);
    ASSERT_EQ(model.zx87_tw, tw);
    ASSERT_EQ(model.zx87_fip, fip);
    ASSERT_EQ(model.phys_mem.read16(0x8000), 0x037Bu);
  }
  model.zCR0 = cr0;
  const u8 clear[] = {0xDB, 0xE2, 0x9B}; // fnclex; fwait
  ASSERT_EQ(run_code(model, 0x6000, clear, sizeof(clear), 2), RUN_OK);
  ASSERT_EQ(model.zx87_sw & 0x80FF, 0u);
  model.model_fini();
}

TEST(x87_save_restore_large_memory_operand) {
  for (u64 save_addr : {0x8000UL, 0x8FE0UL}) {
    x86::Model model;
    init_model(model);
    // Replace the first 2MB mapping with 4KB pages. The page following
    // the save area's first page is deliberately noncontiguous.
    model.phys_mem.write64(0x3000, 0x4000 | 3);
    for (u64 i = 0; i < 512; ++i)
      model.phys_mem.write64(0x4000 + i * 8, (i << 12) | 3);
    model.phys_mem.write64(0x4000 + 9 * 8, 0x19000 | 3);
    model.phys_mem.write64(0x9000, 0xA5A5A5A5A5A5A5A5UL);
    model.zGPR.data[0] = save_addr;
    model.zGPR.data[3] = 0x20000;
    const u8 code[] = {
      0xDB, 0xE3, // FNINIT
      0xD9, 0xE8, // FLD1
      0xDD, 0x30, // FNSAVE [RAX]: write 108 bytes, then initialize x87
      0xDD, 0x20, // FRSTOR [RAX]: read the same complete state
      0xDD, 0x1B, // FSTP qword [RBX]
      0xF4,
    };
    ASSERT_EQ(run_code(model, 0x5000, code, sizeof(code)), RUN_HALTED);
    ASSERT_EQ(model.phys_mem.read16(save_addr), 0x037Fu);
    ASSERT_EQ(model.phys_mem.read16(save_addr + 4), 0x3800u); // saved TOP=7
    ASSERT_EQ(model.phys_mem.read64(0x20000), 0x3FF0000000000000UL); // 1.0
    ASSERT_EQ(model.phys_mem.read64(0x9000), 0xA5A5A5A5A5A5A5A5UL);
    model.model_fini();
  }
}

TEST(real_mode_iret_no_pop_sp_ss) {
  // In real mode, IRET pops only IP, CS, FLAGS (3 words).
  // SP/SS must NOT be popped. Verify SP is only adjusted by 6 bytes.
  x86::Model model;
  init_model_16(model);

  // Enable system_mode so INT delivers through IVT
  model.zsystem_mode = true;

  // Set up IVT entry for INT 0x80 at 0x0000:(0x80*4)
  // Handler at 0x0500: just IRET
  u16 handler_ip = 0x0500;
  u16 handler_cs = 0x0000;
  model.phys_mem.write16(0x80 * 4, handler_ip);
  model.phys_mem.write16(0x80 * 4 + 2, handler_cs);

  // Handler code: IRET
  model.phys_mem.write_bytes(0x0500, (const u8[]){0xCF}, 1);

  // Set SS:SP = 0x0000:0x8000
  model.zSegReg.data[x86::SEG_SS] = 0x0000;
  model.zSegCache.data[x86::SEG_SS].zseg_base = 0;
  model.zGPR.data[4] = 0x8000;  // SP

  // Code: INT 0x80; HLT
  // INT pushes FLAGS(2), CS(2), IP(2) = 6 bytes → SP -= 6
  // IRET pops IP, CS, FLAGS = 6 bytes → SP += 6
  // Net effect: SP unchanged at 0x8000
  u8 code[] = { 0xCD, 0x80, 0xF4 };
  int kind = run_code(model, 0x1000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  // SP should be back to 0x8000 (INT pushed 6, IRET popped 6)
  ASSERT_EQ((u64)(model.zGPR.data[4] & 0xFFFF), 0x8000UL);
  // CS should be restored to original
  ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_CS], 0x0000UL);

  model.model_fini();
}

TEST(real_mode_iret_with_nt) {
  // SDM Vol. 2A, IRET Operation: real-address-mode return precedes
  // the protected-mode NT/task-return test. Check both operand sizes
  // and both values of NT in the flags image being restored.
  for (unsigned width : {2u, 4u}) {
    for (unsigned restored_nt : {0u, 1u}) {
      x86::Model model;
      init_model_16(model);
      model.zNT = 1;
      model.zGPR.data[4] = 0x8000;
      u32 flags = 0x3002 | (restored_nt << 14);
      if (width == 2) {
        model.phys_mem.write16(0x8000, 0x1100);
        model.phys_mem.write16(0x8002, 0);
        model.phys_mem.write16(0x8004, flags);
      } else {
        model.phys_mem.write32(0x8000, 0x1100);
        model.phys_mem.write32(0x8004, 0);
        model.phys_mem.write32(0x8008, flags);
      }
      model.phys_mem.write8(0x1100, 0xF4); // HLT at the return address
      const u8 code[] = {0x66, 0xCF};
      int kind = run_code(model, 0x1000, code + (width == 2), width == 2 ? 1 : 2);
      ASSERT_EQ(kind, RUN_HALTED);
      ASSERT_EQ(model.zGPR.data[4], 0x8000 + 3 * width);
      ASSERT_EQ(model.zNT, restored_nt);
      ASSERT_EQ(model.zSegReg.data[x86::SEG_CS], 0u);
      model.model_fini();
    }
  }
}

TEST(real_mode_int_limit) {
  x86::Model model;
  init_model_16(model);
  model.zsystem_mode = true;
  model.zGPR.data[4] = 0x8000;
  model.zIDTR_base = 0x1000;
  model.zAC_flag = 1;
  model.zIDTR_limit = 0x21 * 4 + 2;  // last byte of INT 21h is outside
  model.phys_mem.write32(0x1000 + 13 * 4, 0x600);
  const u8 code[] = {0xCD, 0x21};
  ASSERT_EQ(run_code(model, 0x2000, code, sizeof(code), 1), RUN_OK);
  ASSERT_EQ(model.zRIP, 0x600UL);
  // The first instruction of the #GP handler sees AC and RF clear.
  ASSERT_EQ(model.zAC_flag, 0u);
  ASSERT_EQ(model.zRF, 0u);
  ASSERT_EQ(model.zGPR.data[4], 0x7FFAUL);
  ASSERT_EQ(model.phys_mem.read16(0x7FFA), 0x2000U);  // retry INT
  model.model_fini();
}

TEST(real_mode_iretd_limit) {
  x86::Model model;
  init_model_16(model);
  model.zGPR.data[4] = 0x8000;
  model.phys_mem.write32(0x8000, 0x10000);  // beyond CS.limit
  model.phys_mem.write32(0x8004, 0x1234);
  model.phys_mem.write32(0x8008, 0x202);
  const u8 code[] = {0x66, 0xCF};
  ASSERT_EQ(run_code(model, 0x2000, code, sizeof(code), 1), RUN_FAULTED);
  ASSERT_EQ(model.zfault_vector, 13);
  ASSERT_EQ(model.zRIP, 0x2000UL);
  ASSERT_EQ(model.zSegReg.data[x86::SEG_CS], 0UL);
  ASSERT_EQ(model.zGPR.data[4], 0x8000UL);
  model.model_fini();
}

TEST(real_mode_int_iret_preserves_regs) {
  // INT+IRET round-trip in real mode should return to the instruction
  // after INT with the same CS:IP and FLAGS (except IF/TF cleared by INT).
  x86::Model model;
  init_model_16(model);
  model.zsystem_mode = true;

  // The 16-bit IRET cannot restore AC after INT clears it.
  model.zAC_flag = 1;
  // Relocate the IVT and put the selected vector at its limit.
  model.zIDTR_base = 0x1000;
  model.zIDTR_limit = 0x21 * 4 + 3;
  model.phys_mem.write16(0x1000 + 0x21 * 4, 0x0600);
  model.phys_mem.write16(0x1000 + 0x21 * 4 + 2, 0x0000);

  // Handler: mov bx, 0xBEEF; iret
  u8 handler[] = { 0xBB, 0xEF, 0xBE, 0xCF };
  model.phys_mem.write_bytes(0x0600, handler, sizeof(handler));

  model.zGPR.data[4] = 0x8000;  // SP

  // Code at 0x2000: mov ax, 0x1234; int 0x21; hlt
  u8 code[] = {
    0xB8, 0x34, 0x12,  // mov ax, 0x1234
    0xCD, 0x21,        // int 0x21
    0xF4,              // hlt
  };
  int kind = run_code(model, 0x2000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ(model.zAC_flag, 0u);
  // AX should still be 0x1234 (handler didn't change it)
  ASSERT_EQ((u64)(model.zGPR.data[0] & 0xFFFF), 0x1234UL);
  // BX should be 0xBEEF (set by handler)
  ASSERT_EQ((u64)(model.zGPR.data[3] & 0xFFFF), 0xBEEFUL);
  // SP should be back to 0x8000
  ASSERT_EQ((u64)(model.zGPR.data[4] & 0xFFFF), 0x8000UL);
  // RIP should have advanced past HLT (0x2006)
  // (run_code checks for HLT state, so we're at the HLT instruction)

  model.model_fini();
}

TEST(protected_mode_iret_same_privilege) {
  // In protected mode same-privilege IRET (return RPL == CPL),
  // only EIP, CS, EFLAGS are popped (not ESP/SS).
  x86::Model model;
  init_model_32(model);

  model.zGDTR_base = 0x5000;
  model.zGDTR_limit = 15;
  model.phys_mem.write64(0x5008, 0x00cf9b000000ffff);

  // Manually push EFLAGS, CS (with RPL=0), EIP onto stack.
  // CPL = 0 and CS RPL = 0 → same privilege, no SP/SS pop.
  u64 sp = model.zGPR.data[4];  // ESP = 0x80000

  // Push in reverse order (stack grows down):
  // EFLAGS = 0x00000202 (IF=1, reserved bit 1=1)
  // CS = 0x0008 (RPL=0, same as CPL=0)
  // EIP = target (where HLT is)
  u32 target_eip = 0x100100;
  model.phys_mem.write_bytes(target_eip, (const u8[]){0xF4}, 1);  // HLT
  // The flat code segment that CS 0x0008 selects.
  write_gdt_code_desc(model, 0x9000, 1, 0, 0xfffff, 0, true, true);
  model.zGDTR_base = 0x9000;
  model.zGDTR_limit = 15;

  sp -= 4; model.phys_mem.write32(sp, 0x00000202);   // EFLAGS
  sp -= 4; model.phys_mem.write32(sp, 0x00000008);   // CS (RPL=0)
  sp -= 4; model.phys_mem.write32(sp, target_eip);   // EIP
  model.zGPR.data[4] = sp;

  // Put sentinel values after the 3 dwords we pushed — if IRET
  // incorrectly pops ESP/SS, it will pick up garbage.
  // (We already have valid stack data above, so the sentinel
  // test is that ESP ends up at sp+12, not sp+20.)
  u64 expected_sp = sp + 12;  // 3 dwords popped

  // Code: 66 CF = IRETD (32-bit operand size in 32-bit mode, prefix is redundant but harmless)
  // Actually in 32-bit mode, CF is IRETD by default.
  u8 code[] = { 0xCF };  // IRETD
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  // ESP should be sp + 12 (popped 3 dwords, not 5)
  ASSERT_EQ((u64)(u32)model.zGPR.data[4], expected_sp);

  model.model_fini();
}

// APM Vol. 2 §4.5.1. With NullSelectorClearsBase, only an implicit
// null load on return to an outer privilege preserves both fields.
TEST(amd_outer_return_segment_caches) {
  for (bool iret : {false, true}) {
    x86::Model m;
    init_model_32(m);
    m.zvendor = x86::zVendor_AMD;
    m.zGDTR_base = 0x5000;
    m.zGDTR_limit = 0x27;
    m.phys_mem.write64(0x5008, 0x00CF9B000000FFFFULL);
    m.phys_mem.write64(0x5010, 0x00CF93000000FFFFULL);
    m.phys_mem.write64(0x5018, 0x00CFFB000000FFFFULL);
    m.phys_mem.write64(0x5020, 0x00CFF3000000FFFFULL);
    m.zload_segment_register(x86::SEG_CS, 8);
    m.zload_segment_register(x86::SEG_SS, 16);
    const int segments[] = {x86::SEG_DS, x86::SEG_ES, x86::SEG_FS, x86::SEG_GS};
    for (int seg : segments) {
      m.zload_data_segment_register(seg, 16);
      auto &cache = m.zSegCache.data[seg];
      cache.zseg_base = 0x12000 + seg;
      cache.zseg_limit = 0x3456 + seg;
    }
    m.zRIP = 0x100;
    m.phys_mem.write8(0x100, iret ? 0xcf : 0xcb);
    m.zwrite_rflags(2);
    m.zGPR.data[4] = 0x8000;
    m.phys_mem.write32(0x8000, 0x200);
    m.phys_mem.write32(0x8004, 0x1b);
    if (iret) m.phys_mem.write32(0x8008, 2);
    m.phys_mem.write32(iret ? 0x800c : 0x8008, 0x7000);
    m.phys_mem.write32(iret ? 0x8010 : 0x800c, 0x23);
    m.zstep(UNIT);
    ASSERT_EQ(m.zfault_pending, false);
    ASSERT_EQ((u64)m.zcur_cpl, 3UL);
    for (int seg : segments) {
      auto &cache = m.zSegCache.data[seg];
      ASSERT_EQ((u64)m.zSegReg.data[seg], 0UL);
      ASSERT_EQ((u64)cache.zseg_present, 0UL);
      ASSERT_EQ((u64)cache.zseg_base, 0x12000UL + seg);
      ASSERT_EQ((u64)cache.zseg_limit, 0x3456UL + seg);
      m.zload_data_segment_register(seg, 0);
      ASSERT_EQ((u64)cache.zseg_base, 0UL);
      ASSERT_EQ((u64)cache.zseg_limit, 0UL);
    }
    m.model_fini();
  }
}

TEST(iret_respects_original_privilege_for_flags) {
  // SDM Vol.2A IRET, RETURN-TO-SAME/OUTER-PRIVILEGE-LEVEL:
  // IOPL changes only at the original CPL 0; IF changes only at CPL <=
  // the original IOPL. DOSX uses a ring-3 IRET with IOPL=0 in its frame.
  for (unsigned width : {16u, 32u, 64u})
    for (unsigned cpl : {0u, 1u, 3u})
      for (unsigned iopl : {0u, 1u, 3u})
        for (unsigned initial_if : {0u, 1u})
          for (bool outer : {false, true}) {
    if (outer && cpl == 3) continue;
    x86::Model m;
    if (width == 64) {
      init_model(m);
      m.phys_mem.write64(0x1000, 0x2007);
      m.phys_mem.write64(0x2000, 0x3007);
      m.phys_mem.write64(0x3000, 0x87);
    } else {
      init_model_32(m);
      m.zCR0 &= ~(1UL << 31);
    }
    m.zGDTR_base = 0x5000;
    m.zGDTR_limit = 0x47;
    for (unsigned level : {0u, 1u, 3u}) {
      u64 code = (width == 64 ? 0x00AF9B000000FFFFULL :
                  width == 32 ? 0x00CF9B000000FFFFULL : 0x00009B000000FFFFULL);
      m.phys_mem.write64(0x5008 + level * 16, code | (u64(level) << 45));
      m.phys_mem.write64(0x5010 + level * 16, 0x00CF93000000FFFFULL | (u64(level) << 45));
    }
    m.zload_segment_register(x86::SEG_CS, 8 + cpl * 16 + cpl);
    m.zload_segment_register(x86::SEG_SS, 16 + cpl * 16 + cpl);
    m.zcur_cpl = cpl;
    m.zwrite_rflags(2 | (iopl << 12) | (initial_if << 9));
    m.zVIF = m.zVIP = m.zRF = 0;
    m.zRIP = 0x100;
    const u8 insn[] = {0x48, 0xCF};
    m.phys_mem.write_bytes(0x100, insn + (width != 64), width == 64 ? 2 : 1);
    const unsigned target_cpl = outer ? 3 : cpl;
    const u64 image = 3 | ((1 - initial_if) << 9) | ((3 - iopl) << 12) |
                      (1UL << 16) | (1UL << 18) | (1UL << 19) | (1UL << 20) | (1UL << 21);
    const u64 frame[] = {0x200, 8 + target_cpl * 16 + target_cpl, image,
                         0x7000, 16 + target_cpl * 16 + target_cpl};
    const unsigned count = outer || width == 64 ? 5 : 3;
    m.zGPR.data[4] = 0x8000;
    for (unsigned i = 0; i < count; ++i) {
      u64 addr = 0x8000 + i * (width / 8);
      if (width == 16) m.phys_mem.write16(addr, frame[i]);
      else if (width == 32) m.phys_mem.write32(addr, frame[i]);
      else m.phys_mem.write64(addr, frame[i]);
    }
    m.zumonitor_armed = true;
    m.zstep(UNIT);
    ASSERT_EQ(m.zumonitor_armed, false);
    ASSERT_EQ(m.zfault_pending, false);
    ASSERT_EQ((u64)m.zRIP, 0x200UL);
    ASSERT_EQ((u64)m.zcur_cpl, u64(target_cpl));
    ASSERT_EQ((u64)m.zIOPL, u64(cpl == 0 ? 3 - iopl : iopl));
    ASSERT_EQ((u64)m.zIF_flag, u64(cpl <= iopl ? 1 - initial_if : initial_if));
    ASSERT_EQ((u64)m.zCF, 1UL);
    ASSERT_EQ((u64)m.zAC_flag, u64(width != 16));
    ASSERT_EQ((u64)m.zID, u64(width != 16));
    ASSERT_EQ((u64)m.zVIF, u64(width != 16 && cpl == 0));
    ASSERT_EQ((u64)m.zVIP, u64(width != 16 && cpl == 0));
    m.model_fini();
  }
}

TEST(ia32e_iretq_to_compat_loads_ss_descriptor) {
  // Regression: IRETQ (64-bit IRET) from a long-mode kernel back to a
  // 32-bit compatibility-mode user process must reload the *hidden*
  // part of SS (the descriptor cache) from the GDT, not just the
  // visible SS selector. The D/B bit that lives in the descriptor
  // cache drives stack_addr_size(), which is how POP/PUSH decide
  // whether to use ESP (32-bit) or SP (16-bit).
  //
  // If IRETQ only writes the selector (the bug), SegCache[SS].seg_db
  // retains whatever stale value it had beforehand. The symptom shown
  // by `/bin/hello32` on the Linux boot is: the first `pop %esi` in
  // _start faults at (ESP & 0xFFFF) because stack_addr_size() returns
  // 16 instead of 32.
  x86::Model model;
  init_model(model);  // long mode, CPL 0, RSP = 0x80000

  // Build a GDT at 0x200000:
  //   selector 0x08 — long-mode kernel code (L=1), for completeness
  //   selector 0x20|3 = 0x23 — compat-mode user CS (L=0, D=1, DPL=3)
  //   selector 0x28|3 = 0x2B — 32-bit user SS (D/B=1, DPL=3)
  u64 gdt_base = 0x200000;
  model.phys_mem.write32(gdt_base, 0);
  model.phys_mem.write32(gdt_base + 4, 0);
  {
    // Kernel 64-bit code at index 1 (selector 0x08).
    u32 lo = 0xFFFF | (0u << 16);
    u32 hi = 0u
           | (0xBu << 8)    // type = exec/read code, accessed
           | (1u << 12)     // S = code/data
           | (0u << 13)     // DPL 0
           | (1u << 15)     // P
           | (0xFu << 16)   // limit[19:16]
           | (1u << 21)     // L = 1 (64-bit)
           | (1u << 23);    // G
    model.phys_mem.write32(gdt_base + 8, lo);
    model.phys_mem.write32(gdt_base + 12, hi);
  }
  // Compat-mode user CS at index 4 (selector 0x20), DPL 3, D/B=1.
  write_gdt_code_desc(model, gdt_base, 4, 0, 0xFFFFF, 3, /*db=*/true, /*g=*/true);
  // 32-bit user SS at index 5 (selector 0x28), DPL 3, D/B=1.
  write_gdt_data_desc(model, gdt_base, 5, 0, 0xFFFFF, 3, /*db=*/true, /*g=*/true);
  model.zGDTR_base = gdt_base;
  model.zGDTR_limit = 0x2F;  // 6 entries * 8 - 1

  // Deliberately stale SS.B = 0 in the hidden descriptor cache. In
  // the buggy model this value survives IRETQ; the fix must overwrite
  // it from the GDT descriptor above (where D/B=1).
  model.zSegCache.data[x86::SEG_SS].zseg_db = 0;

  // Lay down the IRETQ frame at current RSP: [RIP][CS][RFLAGS][RSP][SS],
  // 8 bytes each.
  u64 rsp = model.zGPR.data[4];
  u64 target_rip = 0x100010;
  u64 target_rsp = 0x100000;
  model.phys_mem.write64(rsp + 0x00, target_rip);   // new RIP
  model.phys_mem.write64(rsp + 0x08, 0x23);         // new CS (sel 0x20, RPL 3)
  model.phys_mem.write64(rsp + 0x10, 0x00000202);   // new RFLAGS (IF=1, reserved=1)
  model.phys_mem.write64(rsp + 0x18, target_rsp);   // new RSP
  model.phys_mem.write64(rsp + 0x20, 0x2B);         // new SS (sel 0x28, RPL 3)

  // Code: IRETQ (REX.W CF = 48 CF).
  u8 code[] = { 0x48, 0xCF };
  model.phys_mem.write_bytes(0x100100, code, sizeof(code));
  model.zRIP = 0x100100;

  // One step executes the IRETQ. We don't care what the target RIP
  // would run next — only that IRETQ itself reloads SS.DescriptorCache.
  model.zstep(UNIT);

  // SS descriptor cache must now reflect the GDT entry we built:
  // D/B = 1, DPL = 3, P = 1.
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_SS].zseg_db, 1UL);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_SS].zseg_dpl, 3UL);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_SS].zseg_present, 1UL);
  // And the mode switch + CPL drop should have happened.
  ASSERT_EQ((u64)model.zcur_mode, (u64)x86::zCompatibilityMode);
  ASSERT_EQ((u64)model.zcur_cpl, 3UL);

  model.model_fini();
}

// APM Vol. 2 §6.1.2 and SDM Vol. 2B pp. 4-703–705. Keep the AMD
// long-mode check independent of KVM's emulation failure at CPL 0.
TEST(sysenter_cpl0) {
  const u8 code[] = {0x0f, 0x34};
  for (auto vendor : {x86::zVendor_Intel, x86::zVendor_AMD}) {
    x86::Model m;
    init_model(m);
    m.zvendor = vendor;
    m.zmsr_write(0x175, 0x1ff00);
    m.zmsr_write(0x176, 0x10008);
    for (unsigned cs : {0, 1, 2, 3, 8, 9, 10, 11}) {
      m.zmsr_write(0x174, cs);
      m.zGPR.data[4] = 0x20000;
      m.zIF_flag = m.zDF = 1;
      int result = run_code(m, 0x10000, code, sizeof(code), 1);
      if (vendor == x86::zVendor_AMD || cs < 4) {
        ASSERT_EQ(result, RUN_FAULTED);
        ASSERT_EQ(m.zfault_vector, vendor == x86::zVendor_AMD ? 6 : 13);
        ASSERT_EQ(m.zRIP, 0x10000);
        ASSERT_EQ(m.zGPR.data[4], 0x20000);
        ASSERT_EQ(m.zIF_flag, 1);
      } else {
        ASSERT_EQ(result, RUN_OK);
        ASSERT_EQ(m.zRIP, 0x10008);
        ASSERT_EQ(m.zGPR.data[4], 0x1ff00);
        ASSERT_EQ(m.zIF_flag, 0);
        ASSERT_EQ(m.zSegReg.data[x86::SEG_CS], 8);
        ASSERT_EQ(m.zSegReg.data[x86::SEG_SS], 16);
      }
      ASSERT_EQ(m.zDF, 1);
    }
    m.model_fini();

    x86::Model real;
    init_model_16(real);
    real.zvendor = vendor;
    real.zmsr_write(0x174, 8);
    ASSERT_EQ(run_code(real, 0x1000, code, sizeof(code), 1), RUN_FAULTED);
    ASSERT_EQ(real.zfault_vector, 13);
    ASSERT_EQ(real.zfault_error_code, 0);
    ASSERT_EQ(real.zRIP, 0x1000);
    ASSERT_EQ(real.zGPR.data[4], 0xfffe);
    real.model_fini();
  }
}

// An MSR value that is canonical for a 57-bit processor is usable as
// the entry address only when the active paging width admits it.
TEST(sysenter_paging_width) {
  for (bool la57 : {false, true}) {
    x86::Model m;
    init_model(m);
    m.zvendor = x86::zVendor_Intel;
    m.zhas_la57 = true;
    if (la57) {
      m.phys_mem.write64(0x4000, 0x1003); // PML5[0] points to PML4
      m.zCR3 = 0x4000;
      m.zCR4 |= 1UL << 12;
    }
    const u64 target = 1UL << 47;
    m.zmsr_write(0x174, 8);
    m.zmsr_write(0x175, 0x1ff00);
    m.zmsr_write(0x176, target);
    m.zIF_flag = 1;
    const u8 code[] = {0x0f, 0x34};
    ASSERT_EQ(run_code(m, 0x10000, code, sizeof(code), 1), la57 ? RUN_OK : RUN_FAULTED);
    if (!la57) ASSERT_EQ(m.zfault_vector, 13);
    ASSERT_EQ(m.zRIP, la57 ? target : 0x10000);
    ASSERT_EQ(m.zGPR.data[4], la57 ? 0x1ff00 : 0x80000);
    ASSERT_EQ(m.zIF_flag, !la57);
    m.model_fini();
  }
}

TEST(ia32e_sysenter_switches_to_long_mode) {
  // Regression: SYSENTER from compat-mode user into an IA-32e kernel must
  // switch to 64-bit mode — it loads fixed CS/SS descriptor-cache values
  // (CS.L=1, CS.D=0, SS.B=1, base=0, limit=4GB) and sets CPL=0, per SDM
  // Vol.2 SYSENTER pseudocode.
  //
  // The buggy handler only wrote the *visible* CS/SS selectors and set
  // CPL=0, leaving cur_mode at CompatibilityMode and the hidden
  // descriptor cache still reflecting the user-compat CS/SS. The first
  // PUSH in the kernel entry stub (e.g. Linux's entry_SYSENTER_compat
  // "swapgs; push %rax") then ran with stack_addr_size() returning 32
  // instead of 64, truncating RSP to the low 32 bits and faulting
  // outside the kernel stack.
  x86::Model model;
  init_model(model);  // long mode, CPL 0 — used to stage MSRs only

  // Program the SYSENTER MSRs using WRMSR:
  //   IA32_SYSENTER_CS  (0x174) = 0x00000010  (kernel code selector)
  //   IA32_SYSENTER_ESP (0x175) = 0x00200000  (kernel stack pointer)
  //   IA32_SYSENTER_EIP (0x176) = 0xffffffff81000100 (kernel entry)
  auto do_wrmsr = [&](u32 msr, u64 val) {
    // mov ecx, msr ; mov eax, val[31:0] ; mov edx, val[63:32] ; wrmsr ; hlt
    u8 code[] = {
      0xB9, (u8)msr, (u8)(msr>>8), (u8)(msr>>16), (u8)(msr>>24),
      0xB8, (u8)val, (u8)(val>>8), (u8)(val>>16), (u8)(val>>24),
      0xBA, (u8)(val>>32), (u8)(val>>40), (u8)(val>>48), (u8)(val>>56),
      0x0F, 0x30,
      0xF4,
    };
    int kind = run_code(model, 0x100000, code, sizeof(code));
    ASSERT_EQ(kind, RUN_HALTED);
    // Reset SysRunning so we can run more code below.
    model.zsystem_state = x86::zSysRunning;
  };
  do_wrmsr(0x174, 0x0000000000000010);
  do_wrmsr(0x175, 0x0000000000200000);
  do_wrmsr(0x176, 0xffffffff81000100);

  // Transition to compat-mode user: CPL=3, CS.L=0, CS.D=1, SS.B=1.
  // Place the SYSENTER instruction at a low user-space address.
  u64 user_rip = 0x00200000;
  u8 sysenter[] = { 0x0F, 0x34 };
  model.phys_mem.write_bytes(user_rip, sysenter, sizeof(sysenter));

  // Mark every 2MB PD entry user-accessible (U/S=1, bit 2 = 0x04) so
  // CPL=3 can fetch from the identity-mapped region.
  for (u64 j = 0; j < 512; j++) {
    u64 pte = model.phys_mem.read64(0x3000 + j * 8);
    if (pte != 0)
      model.phys_mem.write64(0x3000 + j * 8, pte | 0x04);
  }

  model.zRIP = user_rip;
  model.zcur_mode = x86::zCompatibilityMode;
  model.zcur_cpl = 3;
  model.zSegCache.data[x86::SEG_CS].zseg_l = 0;
  model.zSegCache.data[x86::SEG_CS].zseg_db = 1;
  model.zSegCache.data[x86::SEG_CS].zseg_dpl = 3;
  model.zSegCache.data[x86::SEG_SS].zseg_db = 1;
  model.zSegCache.data[x86::SEG_SS].zseg_dpl = 3;
  // Give the user a distinct RSP so we can see it get replaced.
  model.zGPR.data[4] = 0x00010000;
  model.zsystem_state = x86::zSysRunning;

  // Execute SYSENTER.
  model.zstep(UNIT);

  // Kernel-entry state per SDM:
  //   CPL = 0, 64-bit mode (cur_mode = LongMode)
  //   CS: base=0, limit=4GB, type=exec/read code, S=1, DPL=0, P=1,
  //       L=1, D=0, G=1
  //   SS: base=0, limit=4GB, type=R/W data, S=1, DPL=0, P=1, B=1, G=1
  //   RIP = IA32_SYSENTER_EIP, RSP = IA32_SYSENTER_ESP, IF=0
  ASSERT_EQ((u64)model.zcur_cpl, 0UL);
  ASSERT_EQ((u64)model.zcur_mode, (u64)x86::zLongMode);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_CS].zseg_l, 1UL);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_CS].zseg_db, 0UL);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_CS].zseg_dpl, 0UL);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_CS].zseg_present, 1UL);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_CS].zseg_base, 0UL);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_SS].zseg_db, 1UL);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_SS].zseg_dpl, 0UL);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_SS].zseg_present, 1UL);
  ASSERT_EQ((u64)model.zRIP, 0xffffffff81000100UL);
  ASSERT_EQ((u64)model.zGPR.data[4], 0x00200000UL);

  model.model_fini();
}

TEST(mov_gs_at_cpl3_uses_implicit_access) {
  // Regression: `MOV GS, sel` from CPL=3 performs an *implicit* supervisor
  // read of the GDT (SDM Vol.3A §4.6).  The U/S page-protection check
  // must be bypassed even though cur_cpl=3, so a user-mode segment load
  // can read a GDT entry out of a kernel-mapped (U/S=0) page.
  //
  // Without this, glibc's first TLS load after `mov $sel,%gs` in a
  // 32-bit compat-mode process spins on #PF because the preceding
  // MOV GS silently failed to update SegCache[GS].seg_base.
  x86::Model model;
  init_model(model);  // long mode, CPL 0, flat mapping with PD at 0x3000

  // Clear the U/S bit on every 2MB PD entry so the whole address space
  // is supervisor-only.  Under the buggy model this blocks MOV GS at
  // CPL=3; with the implicit-access fix the GDT read still succeeds.
  for (u64 j = 0; j < 512; j++) {
    u64 pte = model.phys_mem.read64(0x3000 + j * 8);
    if (pte != 0)
      model.phys_mem.write64(0x3000 + j * 8, pte & ~0x04ULL);
  }
  // But leave the code page (2MB page containing 0x100000 and GDT at
  // 0x200000) readable to CPL=3 for the *fetch* itself — fetch is a
  // normal explicit read and must still go through U/S.  We use two
  // pages: let 0x100000 (user code) and 0x200000 (GDT-containing page)
  // stay supervisor-only for the GDT read, but set U=1 on the page
  // containing the user-code fetch so the instruction can be decoded.
  // Page 0 (0x000000-0x200000) contains both 0x100000 (code) so set U=1.
  {
    u64 pte = model.phys_mem.read64(0x3000 + 0);
    model.phys_mem.write64(0x3000 + 0, pte | 0x04);
  }
  // Page 1 (0x200000-0x400000) contains the GDT at 0x200000 — leave U=0
  // so the test proves the implicit-access bypass is what lets it load.

  // Build a GDT at 0x200000: index 4 = 32-bit data seg (base=0, limit=4GB,
  // DPL=3, D/B=1). Selector = 4*8 | RPL=3 = 0x23.
  u64 gdt_base = 0x200000;
  model.phys_mem.write64(gdt_base, 0);  // null
  write_gdt_data_desc(model, gdt_base, 4, /*base=*/0, /*limit=*/0xFFFFF,
                      /*dpl=*/3, /*db=*/true, /*g=*/true);
  model.zGDTR_base = gdt_base;
  model.zGDTR_limit = 0x27;

  // Stage user state: CPL=3, compat mode, GS initially stale.
  // MOV GS, AX encoding: 8E E8 (reg=5=GS, rm=0=EAX).
  u64 user_rip = 0x00100000;
  u8 code[] = { 0x8E, 0xE8, 0xF4 /* HLT */ };
  model.phys_mem.write_bytes(user_rip, code, sizeof(code));

  model.zRIP = user_rip;
  model.zGPR.data[0] = 0x23;  // AX = user data selector
  model.zcur_mode = x86::zCompatibilityMode;
  model.zcur_cpl = 3;
  model.zSegCache.data[x86::SEG_CS].zseg_l = 0;
  model.zSegCache.data[x86::SEG_CS].zseg_db = 1;
  model.zSegCache.data[x86::SEG_CS].zseg_dpl = 3;
  // Stale GS state — pre-MOV; must get overwritten by the implicit GDT read.
  model.zSegCache.data[x86::SEG_GS].zseg_base = 0xdeadbeef;
  model.zSegCache.data[x86::SEG_GS].zseg_dpl = 0;
  model.zsystem_state = x86::zSysRunning;

  // Execute MOV GS, AX — must not fault even though the GDT page has U/S=0.
  model.zstep(UNIT);
  // Confirm the instruction advanced and populated the descriptor cache.
  ASSERT_EQ((u64)model.zRIP, (u64)(user_rip + 2));
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_GS].zseg_base, 0UL);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_GS].zseg_db, 1UL);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_GS].zseg_dpl, 3UL);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_GS].zseg_present, 1UL);

  model.model_fini();
}

TEST(expand_down_segment_limits) {
  // SDM Vol.3A sections 3.4.5 and 6.3: the valid range of a data
  // expand-down segment is (limit, B ? 0xFFFFFFFF : 0xFFFF].
  for (bool stack : {false, true}) {
    for (bool wide : {false, true}) {
      const u64 upper = wide ? 0xFFFFFFFFULL : 0xFFFFULL;
      for (u64 offset : {u64(0x3FFF), u64(0x4000), upper - 3, upper, upper + 1}) {
        x86::Model model;
        init_model(model);
        model.zcur_mode = x86::zProtectedMode;
        model.zCR0 = 0x31;
        model.zCR4 = model.zEFER = 0;
        model.zSegCache.data[x86::SEG_CS].zseg_l = 0;
        model.zSegCache.data[x86::SEG_CS].zseg_db = 1;
        auto &seg = model.zSegCache.data[stack ? x86::SEG_SS : x86::SEG_DS];
        seg.zseg_base = 0x10000;
        seg.zseg_limit = 0x3FFF;
        seg.zseg_type = 6; // writable expand-down data
        seg.zseg_present = 1;
        seg.zseg_s = 1;
        seg.zseg_db = wide;
        model.zGPR.data[3] = offset;
        const u8 code[] = {u8(stack ? 0x36 : 0x3E), 0x8B, 0x03}; // MOV EAX,[EBX]
        model.phys_mem.write_bytes(0x6000, code, sizeof(code));
        model.zRIP = 0x6000;
        model.zstep(UNIT);
        // Effective addresses are 32 bits; 0x100000000 becomes zero.
        bool valid = offset > 0x3FFF && offset <= upper - 3;
        ASSERT_EQ(model.zfault_pending, !valid);
        if (!valid) {
          ASSERT_EQ((u64)model.zfault_vector, stack ? 12UL : 13UL);
          ASSERT_EQ((u64)model.zfault_error_code, 0UL);
          ASSERT_EQ((u64)model.zRIP, 0x6000UL);
        }
        model.model_fini();
      }
    }
  }
}

TEST(segment_type_and_null_checks) {
  // SDM Vol.3A §6.4: outside 64-bit mode a store needs a writable data
  // segment, a load a readable one, and a null selector leaves its segment
  // unusable; the stack and the instruction fetch are limit-checked.
  struct Case { const char *name; std::vector<u8> code; u8 type; u16 null_ds; u32 vector; };
  const Case cases[] = {
    {"store, read-only data", {0x89, 0x03}, 0x1, 0, 13},             // MOV [EBX],EAX
    {"store, code", {0x89, 0x03}, 0xB, 0, 13},
    {"load, execute-only code", {0x8B, 0x03}, 0x9, 0, 13},           // MOV EAX,[EBX]
    {"load, readable code", {0x8B, 0x03}, 0xB, 0, 0},
    {"load, read-only data", {0x8B, 0x03}, 0x1, 0, 0},
    {"load after null DS", {0x8E, 0xD9, 0x8B, 0x03}, 0x3, 1, 13},   // MOV DS,CX; MOV EAX,[EBX]
  };
  for (const Case &c : cases) {
    x86::Model model;
    init_model(model);
    model.zcur_mode = x86::zProtectedMode;
    model.zCR0 = 0x31;
    model.zCR4 = model.zEFER = 0;
    model.zSegCache.data[x86::SEG_CS].zseg_l = 0;
    model.zSegCache.data[x86::SEG_CS].zseg_db = 1;
    model.zSegCache.data[x86::SEG_SS].zseg_db = 1;
    model.zSegCache.data[x86::SEG_DS].zseg_type = c.type;
    model.zGPR.data[1] = 0;  // ECX: the null selector
    model.zGPR.data[3] = 0x7000;
    model.phys_mem.write_bytes(0x6000, c.code.data(), c.code.size());
    model.zRIP = 0x6000;
    for (unsigned i = 0; i <= c.null_ds && !model.zfault_pending; i++) model.zstep(UNIT);
    if (c.vector) {
      ASSERT_EQ(model.zfault_pending, true);
      ASSERT_EQ((u64)model.zfault_vector, (u64)c.vector);
      ASSERT_EQ((u64)model.zfault_error_code, 0UL);
    } else {
      ASSERT_EQ(model.zfault_pending, false);
    }
    model.model_fini();
  }
  // PUSH below SS.limit of an expand-up stack is fine, past it #SS(0);
  // a fetch past CS.limit is #GP(0).
  for (bool fetch : {false, true}) {
    x86::Model model;
    init_model(model);
    model.zcur_mode = x86::zProtectedMode;
    model.zCR0 = 0x31;
    model.zCR4 = model.zEFER = 0;
    model.zSegCache.data[x86::SEG_CS].zseg_l = 0;
    model.zSegCache.data[x86::SEG_CS].zseg_db = 1;
    model.zSegCache.data[x86::SEG_SS].zseg_db = 1;
    model.zSegCache.data[x86::SEG_SS].zseg_g = 0;
    model.zSegCache.data[x86::SEG_SS].zseg_limit = 0x7FFF;
    model.zGPR.data[4] = 0x9000;
    const u8 code[] = {0x50, 0x90};  // PUSH EAX; NOP
    model.phys_mem.write_bytes(0x6000, code, sizeof(code));
    if (fetch) {
      model.zGPR.data[4] = 0x7000;
      model.zSegCache.data[x86::SEG_CS].zseg_g = 0;
      model.zSegCache.data[x86::SEG_CS].zseg_limit = 0x6000;
    }
    model.zRIP = 0x6000;
    model.zstep(UNIT);
    if (fetch) {
      ASSERT_EQ(model.zfault_pending, false);
      model.zstep(UNIT);
    }
    ASSERT_EQ(model.zfault_pending, true);
    ASSERT_EQ((u64)model.zfault_vector, fetch ? 13UL : 12UL);
    ASSERT_EQ((u64)model.zfault_error_code, 0UL);
    model.model_fini();
  }
}

TEST(legacy_instruction_fetch_wraps_at_32bit) {
  // SDM Vol.3A sections 3.4 and 5.1.1: legacy and compatibility-mode
  // linear addresses are 32 bits, including CS.base + EIP. OS/2's
  // loader uses a nonzero CS base with a negative 32-bit code offset.
  for (bool compat : {false, true}) {
    for (bool wide : {false, true}) {
      x86::Model model;
      init_model(model);
      if (!compat) {
        model.zCR0 = 0x31;
        model.zCR4 = 0;
        model.zEFER = 0;
      }
      model.zcur_mode = compat ? x86::zCompatibilityMode : x86::zProtectedMode;
      auto &cs = model.zSegCache.data[x86::SEG_CS];
      cs.zseg_l = 0;
      cs.zseg_db = wide;
      cs.zseg_base = wide ? 0x200000 : 0xFFFFC000;
      cs.zseg_limit = wide ? 0xFFFFFFFF : 0xFFFF;
      const u64 offset = wide ? 0xFFE06000 : 0xA000;
      const u8 code32[] = {0xB8, 0x78, 0x56, 0x34, 0x12}; // MOV EAX, imm32
      const u8 code16[] = {0xB8, 0x78, 0x56}; // MOV AX, imm16
      model.phys_mem.write_bytes(0x6000, wide ? code32 : code16,
                                 wide ? sizeof(code32) : sizeof(code16));
      model.zRIP = offset;
      model.zstep(UNIT);
      ASSERT_EQ(model.zfault_pending, false);
      ASSERT_EQ((u64)model.zGPR.data[0], wide ? 0x12345678 : 0x5678);
      ASSERT_EQ((u64)model.zRIP, offset + (wide ? 5 : 3));
      model.model_fini();
    }
  }
}

TEST(compat_seg_linear_wraps_at_32bit) {
  // Regression: in compatibility mode the linear address space is 32 bits
  // (SDM Vol.1 §3.3.3), so segment_base + effective_address must be
  // computed mod 2^32.  This matters for glibc's 32-bit TLS accesses
  // pattern `mov %gs:-44, %eax` — encoded as EDX=0xFFFFFFD4 with
  // GS.base = TCB address.  With 64-bit arithmetic (no truncation) the
  // linear address overflows past 4GB and every TLS read #PFs.
  //
  // The test simulates GS.base = 0x00200000 and EDX = 0xFFFFFFD4
  // (-44 as int32).  The target linear address must be 0x001FFFD4 —
  // which the test maps and seeds with a sentinel — not 0x1001FFFD4.
  x86::Model model;
  init_model(model);  // long mode, CPL 0, CR3 points to 4KB-page PD

  // Make pages user-accessible so CPL=3 can read them.
  for (u64 j = 0; j < 512; j++) {
    u64 pte = model.phys_mem.read64(0x3000 + j * 8);
    if (pte != 0)
      model.phys_mem.write64(0x3000 + j * 8, pte | 0x04);
  }

  // Seed the expected wrap target with a sentinel value.  EDX = -44,
  // GS.base = 0x00200000 → wrapped linear = 0x001FFFD4.
  u64 wrap_target = 0x001FFFD4ULL;
  u32 sentinel = 0xCAFEBABE;
  model.phys_mem.write32(wrap_target, sentinel);

  // User code: MOV %gs:(%edx), %eax (encoding 65 8B 02) then HLT.
  u64 user_rip = 0x00100000;
  u8 code[] = { 0x65, 0x8B, 0x02, 0xF4 };
  model.phys_mem.write_bytes(user_rip, code, sizeof(code));

  model.zRIP = user_rip;
  model.zGPR.data[2] = 0xFFFFFFD4ULL;  // EDX = -44 (low 32)
  model.zGPR.data[0] = 0;              // EAX = 0 (will receive sentinel)
  model.zcur_mode = x86::zCompatibilityMode;
  model.zcur_cpl = 3;
  model.zSegCache.data[x86::SEG_CS].zseg_l = 0;
  model.zSegCache.data[x86::SEG_CS].zseg_db = 1;
  model.zSegCache.data[x86::SEG_CS].zseg_dpl = 3;
  model.zSegCache.data[x86::SEG_GS].zseg_base = 0x00200000ULL;
  model.zSegCache.data[x86::SEG_GS].zseg_limit = 0xFFFFFFFF;
  model.zSegCache.data[x86::SEG_GS].zseg_db = 1;
  model.zSegCache.data[x86::SEG_GS].zseg_dpl = 3;
  model.zSegCache.data[x86::SEG_GS].zseg_s = 1;
  model.zSegCache.data[x86::SEG_GS].zseg_type = 3;
  model.zSegCache.data[x86::SEG_GS].zseg_present = 1;
  model.zsystem_state = x86::zSysRunning;

  // Run the MOV.  Under the buggy 64-bit-arithmetic model this #PFs
  // on the 0x1001FFFD4 access (unmapped, beyond 4GB); under the fix
  // it reads the sentinel from the 32-bit-wrapped address 0x001FFFD4.
  model.zstep(UNIT);

  ASSERT_EQ((u64)(u32)model.zGPR.data[0], (u64)sentinel);
  // RIP should have advanced past the 3-byte MOV.
  ASSERT_EQ((u64)model.zRIP, (u64)(user_rip + 3));

  model.model_fini();
}

// =========================================================================
// PUSHA/POPA tests
// =========================================================================

TEST(pushad_popad_32bit) {
  // PUSHAD pushes EAX,ECX,EDX,EBX,original_ESP,EBP,ESI,EDI (8 dwords).
  // POPAD pops them back (skipping the ESP slot).
  // Round-trip should restore all registers except ESP (which changes by push/pop).
  x86::Model model;
  init_model_32(model);

  model.zGPR.data[0] = 0x11111111; // EAX
  model.zGPR.data[1] = 0x22222222; // ECX
  model.zGPR.data[2] = 0x33333333; // EDX
  model.zGPR.data[3] = 0x44444444; // EBX
  // ESP = 0x80000 (set by init_model_32)
  model.zGPR.data[5] = 0x55555555; // EBP
  model.zGPR.data[6] = 0x66666666; // ESI
  model.zGPR.data[7] = 0x77777777; // EDI

  // PUSHAD; POPAD; HLT
  u8 code[] = { 0x60, 0x61, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);

  // All GPRs should be restored
  ASSERT_EQ((u64)(u32)model.zGPR.data[0], 0x11111111UL); // EAX
  ASSERT_EQ((u64)(u32)model.zGPR.data[1], 0x22222222UL); // ECX
  ASSERT_EQ((u64)(u32)model.zGPR.data[2], 0x33333333UL); // EDX
  ASSERT_EQ((u64)(u32)model.zGPR.data[3], 0x44444444UL); // EBX
  ASSERT_EQ((u64)(u32)model.zGPR.data[4], 0x80000UL);    // ESP restored
  ASSERT_EQ((u64)(u32)model.zGPR.data[5], 0x55555555UL); // EBP
  ASSERT_EQ((u64)(u32)model.zGPR.data[6], 0x66666666UL); // ESI
  ASSERT_EQ((u64)(u32)model.zGPR.data[7], 0x77777777UL); // EDI

  model.model_fini();
}

TEST(pushad_stack_layout_32bit) {
  // Verify PUSHAD writes registers in the correct order on the stack.
  // SDM: push order is EAX, ECX, EDX, EBX, original_ESP, EBP, ESI, EDI.
  // Stack grows downward, so EDI is at lowest address.
  x86::Model model;
  init_model_32(model);

  model.zGPR.data[0] = 0xAAAA0000; // EAX
  model.zGPR.data[1] = 0xBBBB1111; // ECX
  model.zGPR.data[2] = 0xCCCC2222; // EDX
  model.zGPR.data[3] = 0xDDDD3333; // EBX
  u64 orig_esp = model.zGPR.data[4]; // ESP = 0x80000
  model.zGPR.data[5] = 0xEEEE4444; // EBP
  model.zGPR.data[6] = 0xFFFF5555; // ESI
  model.zGPR.data[7] = 0x00006666; // EDI

  // PUSHAD; HLT
  u8 code[] = { 0x60, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);

  // ESP should have decreased by 32 (8 * 4 bytes)
  u64 new_esp = (u32)model.zGPR.data[4];
  ASSERT_EQ(new_esp, orig_esp - 32);

  // Read the stack (top to bottom = last pushed to first pushed)
  // Push order: EAX first (at highest addr), EDI last (at lowest addr)
  ASSERT_EQ((u64)model.phys_mem.read32(new_esp + 28), 0xAAAA0000UL); // EAX (pushed first)
  ASSERT_EQ((u64)model.phys_mem.read32(new_esp + 24), 0xBBBB1111UL); // ECX
  ASSERT_EQ((u64)model.phys_mem.read32(new_esp + 20), 0xCCCC2222UL); // EDX
  ASSERT_EQ((u64)model.phys_mem.read32(new_esp + 16), 0xDDDD3333UL); // EBX
  ASSERT_EQ((u64)model.phys_mem.read32(new_esp + 12), (u32)orig_esp); // original ESP
  ASSERT_EQ((u64)model.phys_mem.read32(new_esp + 8),  0xEEEE4444UL); // EBP
  ASSERT_EQ((u64)model.phys_mem.read32(new_esp + 4),  0xFFFF5555UL); // ESI
  ASSERT_EQ((u64)model.phys_mem.read32(new_esp + 0),  0x00006666UL); // EDI (pushed last)

  model.model_fini();
}

TEST(pusha_popa_16bit) {
  // PUSHA/POPA in 16-bit mode: pushes/pops AX,CX,DX,BX,SP,BP,SI,DI as words.
  x86::Model model;
  init_model_16(model);

  model.zGPR.data[0] = 0x1111; // AX
  model.zGPR.data[1] = 0x2222; // CX
  model.zGPR.data[2] = 0x3333; // DX
  model.zGPR.data[3] = 0x4444; // BX
  model.zGPR.data[4] = 0x8000; // SP
  model.zGPR.data[5] = 0x5555; // BP
  model.zGPR.data[6] = 0x6666; // SI
  model.zGPR.data[7] = 0x7777; // DI

  // PUSHA; POPA; HLT
  u8 code[] = { 0x60, 0x61, 0xF4 };
  int kind = run_code(model, 0x0000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);

  // All registers should be restored (SP restored to original)
  ASSERT_EQ((u64)(model.zGPR.data[0] & 0xFFFF), 0x1111UL); // AX
  ASSERT_EQ((u64)(model.zGPR.data[1] & 0xFFFF), 0x2222UL); // CX
  ASSERT_EQ((u64)(model.zGPR.data[2] & 0xFFFF), 0x3333UL); // DX
  ASSERT_EQ((u64)(model.zGPR.data[3] & 0xFFFF), 0x4444UL); // BX
  ASSERT_EQ((u64)(model.zGPR.data[4] & 0xFFFF), 0x8000UL); // SP
  ASSERT_EQ((u64)(model.zGPR.data[5] & 0xFFFF), 0x5555UL); // BP
  ASSERT_EQ((u64)(model.zGPR.data[6] & 0xFFFF), 0x6666UL); // SI
  ASSERT_EQ((u64)(model.zGPR.data[7] & 0xFFFF), 0x7777UL); // DI

  model.model_fini();
}

TEST(popad_skips_esp_slot) {
  // POPAD should ignore the ESP value on the stack (skip that slot).
  // Set up a stack with a different ESP value in the ESP slot and verify
  // it gets ignored.
  x86::Model model;
  init_model_32(model);

  // Manually build a POPAD frame on the stack
  u64 sp = model.zGPR.data[4]; // 0x80000
  // Push in PUSHAD order (EAX first = highest addr, EDI last = lowest addr)
  sp -= 4; model.phys_mem.write32(sp, 0xAA000000); // EAX
  sp -= 4; model.phys_mem.write32(sp, 0xBB000000); // ECX
  sp -= 4; model.phys_mem.write32(sp, 0xCC000000); // EDX
  sp -= 4; model.phys_mem.write32(sp, 0xDD000000); // EBX
  sp -= 4; model.phys_mem.write32(sp, 0xDEADBEEF); // ESP slot (should be IGNORED)
  sp -= 4; model.phys_mem.write32(sp, 0xEE000000); // EBP
  sp -= 4; model.phys_mem.write32(sp, 0xFF000000); // ESI
  sp -= 4; model.phys_mem.write32(sp, 0x11000000); // EDI
  model.zGPR.data[4] = sp;

  // POPAD; HLT
  u8 code[] = { 0x61, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);

  ASSERT_EQ((u64)(u32)model.zGPR.data[7], 0x11000000UL); // EDI
  ASSERT_EQ((u64)(u32)model.zGPR.data[6], 0xFF000000UL); // ESI
  ASSERT_EQ((u64)(u32)model.zGPR.data[5], 0xEE000000UL); // EBP
  // ESP should be sp+32 (popped past all 8 slots), NOT 0xDEADBEEF
  ASSERT_EQ((u64)(u32)model.zGPR.data[4], (u32)(sp + 32));
  ASSERT_EQ((u64)(u32)model.zGPR.data[3], 0xDD000000UL); // EBX
  ASSERT_EQ((u64)(u32)model.zGPR.data[2], 0xCC000000UL); // EDX
  ASSERT_EQ((u64)(u32)model.zGPR.data[1], 0xBB000000UL); // ECX
  ASSERT_EQ((u64)(u32)model.zGPR.data[0], 0xAA000000UL); // EAX

  model.model_fini();
}

TEST(pusha_ud_in_64bit) {
  // PUSHA/POPA are #UD in 64-bit mode
  x86::Model model;
  init_model(model);

  u8 code[] = { 0x60, 0xF4 };  // PUSHA; HLT
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_FAULTED);
  ASSERT_EQ((u64)model.zfault_vector, 6UL);  // #UD

  model.model_fini();
}

// =========================================================================
// PUSH/POP segment register tests
// =========================================================================

TEST(push_es_16bit) {
  // PUSH ES (opcode 06) in 16-bit mode pushes 2-byte selector onto stack.
  x86::Model model;
  init_model_16(model);

  model.zSegReg.data[x86::SEG_ES] = 0x1234;
  model.zGPR.data[4] = 0x8000;  // SP

  // PUSH ES; HLT
  u8 code[] = { 0x06, 0xF4 };
  int kind = run_code(model, 0x0000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  // SP should decrease by 2
  ASSERT_EQ((u64)(model.zGPR.data[4] & 0xFFFF), 0x7FFEUL);
  // Stack should contain ES selector
  ASSERT_EQ((u64)model.phys_mem.read16(0x7FFE), 0x1234UL);

  model.model_fini();
}

TEST(push_ds_pop_es_32bit) {
  // PUSH DS (1E) then POP ES (07) in 32-bit mode: transfers DS to ES.
  // SDM: PUSH seg with 32-bit operand size pushes zero-extended 32 bits.
  // POP seg pops 32 bits, loads low 16 into segment register.
  x86::Model model;
  init_model_32(model);

  model.zSegReg.data[x86::SEG_DS] = 0x0010;  // DS = 0x10 (data selector)
  model.zSegReg.data[x86::SEG_ES] = 0x0000;  // ES = 0 initially
  // POP ES validates the descriptor even when the selector was already
  // loaded in DS. Give it a present, writable, flat data segment.
  model.zGDTR_base = 0x90000;
  model.zGDTR_limit = 23;
  model.phys_mem.write64(0x90010, 0x00CF92000000FFFFULL);

  u64 orig_esp = model.zGPR.data[4];

  // PUSH DS (1E); POP ES (07); HLT
  u8 code[] = { 0x1E, 0x07, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  // ESP should be unchanged (push then pop)
  ASSERT_EQ((u64)(u32)model.zGPR.data[4], (u32)orig_esp);
  // ES should now equal DS
  ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_ES], 0x0010UL);

  model.model_fini();
}

TEST(push_cs_16bit) {
  // PUSH CS (opcode 0E) in 16-bit real mode.
  x86::Model model;
  init_model_16(model);

  model.zSegReg.data[x86::SEG_CS] = 0x9000;
  model.zGPR.data[4] = 0x8000;

  // PUSH CS; HLT
  u8 code[] = { 0x0E, 0xF4 };
  int kind = run_code(model, 0x0000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)(model.zGPR.data[4] & 0xFFFF), 0x7FFEUL);
  ASSERT_EQ((u64)model.phys_mem.read16(0x7FFE), 0x9000UL);

  model.model_fini();
}

TEST(push_ss_pop_ss_16bit) {
  // PUSH SS (16) then POP SS (17) round-trip in real mode.
  x86::Model model;
  init_model_16(model);

  model.zSegReg.data[x86::SEG_SS] = 0x5000;
  model.zSegCache.data[x86::SEG_SS].zseg_base = 0x50000;
  model.zGPR.data[4] = 0x8000;

  // PUSH SS (16); POP SS (17); HLT
  u8 code[] = { 0x16, 0x17, 0xF4 };
  int kind = run_code(model, 0x0000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  // SS should be unchanged after round-trip
  ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_SS], 0x5000UL);
  // SP should be unchanged
  ASSERT_EQ((u64)(model.zGPR.data[4] & 0xFFFF), 0x8000UL);

  model.model_fini();
}

TEST(pop_ds_real_mode) {
  // POP DS (1F) in real mode: pop 16-bit value, load into DS,
  // and set DS.base = selector << 4.
  x86::Model model;
  init_model_16(model);

  model.zGPR.data[4] = 0x8000;
  // Push 0x2000 onto stack manually
  model.phys_mem.write16(0x7FFE, 0x2000);
  model.zGPR.data[4] = 0x7FFE;

  // POP DS; HLT
  u8 code[] = { 0x1F, 0xF4 };
  int kind = run_code(model, 0x0000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_DS], 0x2000UL);
  // In real mode, base = selector << 4
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_DS].zseg_base, 0x20000UL);
  // SP should be restored
  ASSERT_EQ((u64)(model.zGPR.data[4] & 0xFFFF), 0x8000UL);

  model.model_fini();
}

TEST(push_seg_ud_in_64bit) {
  // PUSH ES (06) is #UD in 64-bit mode.
  x86::Model model;
  init_model(model);

  u8 code[] = { 0x06, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_FAULTED);
  ASSERT_EQ((u64)model.zfault_vector, 6UL);  // #UD

  model.model_fini();
}

TEST(rcl_rcr_count_multiple_of_width_plus_one) {
  // RCL/RCR AL, 9 rotate the 9-bit CF:AL by 0, but the masked count is not
  // 0, so the flags are affected: OF is undefined (0 here), not preserved.
  for (u8 ext : {0xD0, 0xD8}) {  // /2 RCL, /3 RCR
    x86::Model model;
    init_model(model);
    model.zGPR.data[0] = 0x81;
    model.zCF = 1; model.zOF = 1;
    u8 code[] = { 0xC0, ext, 9, 0xF4 };  // RCL/RCR AL, 9
    ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code)), RUN_HALTED);
    ASSERT_EQ(model.zGPR.data[0], 0x81UL);
    ASSERT_EQ((u64)model.zCF, 1UL);
    ASSERT_EQ((u64)model.zOF, 0UL);
    model.model_fini();
  }
}

TEST(cmpxchg32_register_destination) {
  // A failed compare loads EAX (zero-extended) but leaves a register
  // destination alone, upper half included (Intel and AMD hardware).
  for (bool equal : {false, true}) {
    x86::Model model;
    init_model(model);
    model.zGPR.data[0] = equal ? 0xaaaaaaaa00000002ULL : 0xaaaaaaaa00000001ULL;
    model.zGPR.data[1] = 0xbbbbbbbb00000002ULL;
    u8 code[] = { 0x0F, 0xB1, 0xC1, 0xF4 };  // CMPXCHG ECX, EAX
    ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code)), RUN_HALTED);
    ASSERT_EQ((u64)model.zZF, equal ? 1UL : 0UL);
    ASSERT_EQ(model.zGPR.data[0], equal ? 0xaaaaaaaa00000002ULL : 0x2ULL);
    ASSERT_EQ(model.zGPR.data[1], equal ? 0x2ULL : 0xbbbbbbbb00000002ULL);
    model.model_fini();
  }
}

static void set_xmm(x86::Model &model, int reg, u64 lo, u64 hi = 0) {
  u64 v[8] = {lo, hi, 0, 0, 0, 0, 0, 0};
  lbits value;
  CREATE(lbits)(&value);
  x86::bytes_to_bits(&value, reinterpret_cast<const u8 *>(v), 64, 512);
  COPY(lbits)(&model.zZMM.data[reg], value);
  KILL(lbits)(&value);
}

static u64 get_xmm_lo(x86::Model &model, int reg) {
  u64 v[8];
  x86::bits_to_bytes(model.zZMM.data[reg], reinterpret_cast<u8 *>(v), 64);
  return v[0];
}

static constexpr u64 F64_ONE = 0x3FF0000000000000ULL;
static constexpr u64 F64_THREE = 0x4008000000000000ULL;
static constexpr u64 F64_MAX = 0x7FEFFFFFFFFFFFFFULL;
static constexpr u64 F64_MIN_NORMAL = 0x0010000000000000ULL;
static constexpr u64 F64_DENORMAL = 0x0000000000000001ULL;
static constexpr u64 F64_THIRD = 0x3FD5555555555555ULL;

TEST(sse_mxcsr_exception_flags) {
  // The SSE arithmetic sets the MXCSR exception flags (shina-lab/sail-x86#2).
  struct Case { u8 op; u64 a, b; u32 mxcsr; } cases[] = {
    {0x5E, F64_ONE, 0, 0x1F84},                  // DIVSD 1/0: ZE
    {0x5E, 0, 0, 0x1F81},                        // DIVSD 0/0: IE
    {0x5E, F64_ONE, F64_THREE, 0x1FA0},          // DIVSD 1/3: PE
    {0x59, F64_MAX, F64_MAX, 0x1FA8},            // MULSD: OE|PE
    {0x59, F64_MIN_NORMAL, F64_THIRD, 0x1FB0},   // MULSD: UE|PE
    {0x58, F64_DENORMAL, 0, 0x1F82},             // ADDSD: DE
  };
  for (const Case &c : cases) {
    x86::Model model;
    init_model(model);
    set_xmm(model, 0, c.a);
    set_xmm(model, 1, c.b);
    u8 code[] = {0xF2, 0x0F, c.op, 0xC1, 0xF4};
    ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code)), RUN_HALTED);
    ASSERT_EQ(model.zMXCSR, c.mxcsr);
    model.model_fini();
  }
}

TEST(sse_unmasked_exception_xm) {
  // An unmasked exception leaves the destination unaltered and raises #XM,
  // or #UD when CR4.OSXMMEXCPT is clear.
  for (bool osxmmexcpt : {true, false}) {
    x86::Model model;
    init_model(model);
    if (osxmmexcpt) model.zCR4 |= 1UL << 10;
    model.zMXCSR = 0x1F80 & ~0x200;  // unmask ZE
    set_xmm(model, 0, F64_ONE);
    set_xmm(model, 1, 0);
    u8 code[] = {0xF2, 0x0F, 0x5E, 0xC1, 0xF4};  // DIVSD XMM0, XMM1
    ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code)), RUN_FAULTED);
    ASSERT_EQ((u64)model.zfault_vector, osxmmexcpt ? 19UL : 6UL);
    ASSERT_EQ(get_xmm_lo(model, 0), F64_ONE);
    ASSERT_EQ(model.zMXCSR, 0x1D84U);
    model.model_fini();
  }
}

TEST(sse_comis_signals_qnan) {
  // COMISS raises IE for a QNaN operand, UCOMISS only for an SNaN.
  for (bool signaling : {true, false}) {
    x86::Model model;
    init_model(model);
    set_xmm(model, 0, 0x7FC00000);  // QNaN
    set_xmm(model, 1, 0x3F800000);
    u8 code[] = {0x0F, (u8)(signaling ? 0x2F : 0x2E), 0xC1, 0xF4};
    ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code)), RUN_HALTED);
    ASSERT_EQ(model.zMXCSR, signaling ? 0x1F81U : 0x1F80U);
    model.model_fini();
  }
}

TEST(x87_exception_flags) {
  // FNINIT; FLD1; FLD1; FADDP; FLD1; FADDP; FLD1; FDIVRP: 1/3 sets PE,
  // and C1 since it rounds up.
  {
    x86::Model model;
    init_model(model);
    u8 code[] = {0xDB, 0xE3, 0xD9, 0xE8, 0xD9, 0xE8, 0xDE, 0xC1, 0xD9, 0xE8, 0xDE, 0xC1,
                 0xD9, 0xE8, 0xDE, 0xF1, 0xF4};
    ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code)), RUN_HALTED);
    ASSERT_EQ(model.zx87_sw & 0xC2FF, 0x0220U);
    model.model_fini();
  }
  // FLD1; FLDZ; FDIVP after FNINIT: 1/0 sets ZE.  Unmasked, it also sets
  // ES and B and leaves both registers and TOP as they were.
  for (bool unmasked : {false, true}) {
    x86::Model model;
    init_model(model);
    model.zx87_cw = unmasked ? 0x037B : 0x037F;
    model.zx87_sw = 0;
    model.zx87_tw = 0xFFFF;
    u8 code[] = {0xD9, 0xE8, 0xD9, 0xEE, 0xDE, 0xF9, 0xF4};
    ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code)), RUN_HALTED);
    u64 top = (model.zx87_sw >> 11) & 7;
    ASSERT_EQ(model.zx87_sw & 0x80FF, unmasked ? 0x8084U : 0x0004U);
    ASSERT_EQ(top, unmasked ? 6U : 7U);
    model.model_fini();
  }
}

TEST(x87_mf_delivery) {
  // FLD1; FLDZ; FDIVP with ZE unmasked, then a waiting instruction: #MF
  // at it with CR0.NE = 1 (FWAIT, FLD1, EMMS, PADDB MM0, MM0), none for a
  // non-waiting one (FNSTSW AX) or with CR0.NE = 0 (the C emulator lets
  // the instruction proceed).
  struct Case { std::vector<u8> insn; bool ne; bool faults; };
  const Case cases[] = {
    {{0x9B}, true, true},
    {{0xD9, 0xE8}, true, true},
    {{0x0F, 0x77}, true, true},
    {{0x0F, 0xFC, 0xC0}, true, true},
    {{0xDF, 0xE0}, true, false},
    {{0x9B}, false, false},
  };
  for (const Case &c : cases) {
    x86::Model model;
    init_model(model);
    if (!c.ne) model.zCR0 = (u64)model.zCR0 & ~(1UL << 5);
    model.zx87_cw = 0x037B;
    model.zx87_sw = 0;
    model.zx87_tw = 0xFFFF;
    std::vector<u8> code = {0xD9, 0xE8, 0xD9, 0xEE, 0xDE, 0xF9};
    code.insert(code.end(), c.insn.begin(), c.insn.end());
    code.push_back(0xF4);
    int kind = run_code(model, 0x100000, code.data(), code.size());
    ASSERT_EQ(kind, c.faults ? RUN_FAULTED : RUN_HALTED);
    if (c.faults) {
      ASSERT_EQ((u64)model.zfault_vector, 16UL);
      ASSERT_EQ((u64)model.zRIP, 0x100006UL);
    }
    ASSERT_EQ(model.zx87_sw & 0x80FF, 0x8084U);
    model.model_fini();
  }
}

static void enable_avx512(x86::Model &model) {
  model.zCR4 |= 1UL << 18;  // OSXSAVE
  model.zXCR0 = 0xE7;       // x87, SSE, AVX, opmask, ZMM_Hi256, Hi16_ZMM
}

TEST(evex_masked_lane_and_sae_suppress_flags) {
  // VDIVPS XMM0{k1}, XMM1, XMM2 with 1/0 in lane 1: a masked-off lane
  // raises nothing.
  for (u64 k : {1UL, 3UL}) {
    x86::Model model;
    init_model(model);
    enable_avx512(model);
    set_xmm(model, 1, 0x3F8000003F800000ULL);
    set_xmm(model, 2, 0x000000003F800000ULL);
    model.zKREG.data[1] = k;
    u8 code[] = {0x62, 0xF1, 0x74, 0x09, 0x5E, 0xC2, 0xF4};
    ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code)), RUN_HALTED);
    ASSERT_EQ(model.zMXCSR, k == 3 ? 0x1F84U : 0x1F80U);
    model.model_fini();
  }
  // VDIVSS XMM0, XMM1, XMM2 {rn-sae}: 1/0 raises nothing.
  x86::Model model;
  init_model(model);
  enable_avx512(model);
  set_xmm(model, 1, 0x3F800000);
  set_xmm(model, 2, 0);
  u8 code[] = {0x62, 0xF1, 0x76, 0x18, 0x5E, 0xC2, 0xF4};
  ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code)), RUN_HALTED);
  ASSERT_EQ(model.zMXCSR, 0x1F80U);
  ASSERT_EQ(get_xmm_lo(model, 0) & 0xFFFFFFFF, 0x7F800000ULL);
  model.model_fini();
}

TEST(fxrstor_fxsave_xmm8_15_in_long_mode) {
  // In 64-bit mode FXRSTOR and FXSAVE transfer XMM8-15 too. Sail's
  // --Oconstant-fold once folded the cur_mode test that decides this.
  x86::Model model;
  init_model(model);
  for (int i = 0; i < 16; i++) model.phys_mem.write64(0x200000 + 0xA0 + 16 * i, 0x1000 + i);
  model.phys_mem.write64(0x200018, 0x1F80);  // MXCSR
  model.zGPR.data[7] = 0x200000;             // RDI
  // FXRSTOR [RDI]; ADD RDI, 0x200; FXSAVE [RDI]; HLT
  u8 code[] = {0x0F, 0xAE, 0x0F, 0x48, 0x81, 0xC7, 0x00, 0x02, 0x00, 0x00,
               0x0F, 0xAE, 0x07, 0xF4};
  ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code)), RUN_HALTED);
  ASSERT_EQ(get_xmm_lo(model, 15), 0x100FULL);
  ASSERT_EQ(model.phys_mem.read64(0x200200 + 0xA0 + 16 * 15), 0x100FULL);
  model.model_fini();
}

// =========================================================================

TEST(sse_shuffle_rip_relative_immediate) {
  for (bool packed_double : {true, false}) {
    x86::Model model;
    init_model(model);
    const u64 initial[8] = {0x1111222233334444, 0x5555666677778888,
                           2, 3, 4, 5, 6, 7};
    lbits value;
    CREATE(lbits)(&value);
    x86::bytes_to_bits(&value, reinterpret_cast<const u8 *>(initial), 64, 512);
    COPY(lbits)(&model.zZMM.data[0], value);
    KILL(lbits)(&value);
    model.phys_mem.write64(0x100040, 0xAAAABBBBCCCCDDDD);
    model.phys_mem.write64(0x100048, 0xEEEEFFFF00001111);
    // The RIP base includes imm8. Omitting it makes the aligned operand
    // appear misaligned and raises #GP, as in FreeBSD init's allocator.
    const u8 pd[] = {0x66, 0x0F, 0xC6, 0x05, 0x37, 0, 0, 0, 0x02, 0xF4};
    const u8 ps[] = {0x0F, 0xC6, 0x05, 0xB8, 0xFF, 0xFF, 0xFF, 0x6C, 0xF4};
    int result = packed_double ? run_code(model, 0x100000, pd, sizeof(pd)) :
                                 run_code(model, 0x100080, ps, sizeof(ps));
    ASSERT_EQ(result, RUN_HALTED);
    u64 actual[8];
    x86::bits_to_bytes(model.zZMM.data[0], reinterpret_cast<u8 *>(actual), 64);
    ASSERT_EQ(actual[0], packed_double ? 0x1111222233334444UL : 0x5555666633334444UL);
    ASSERT_EQ(actual[1], packed_double ? 0xEEEEFFFF00001111UL : 0xAAAABBBB00001111UL);
    for (unsigned i = 2; i < 8; ++i) ASSERT_EQ(actual[i], initial[i]);
    model.model_fini();
  }
}

TEST(ide_busmaster_pci_io) {
  x86::Model model;
  init_model(model);
  model.z__port_out32(0xCF8, 0x80000920);
  model.z__port_out32(0xCFC, 0xFFFFFFFF);
  ASSERT_EQ(model.z__port_in32(0xCFC), 0xFFFFFFF1UL);
  model.z__port_out32(0xCFC, 0xC001);
  ASSERT_EQ(model.z__port_in8(0xC000), 0xFFUL); // PCI I/O decode disabled
  model.z__port_out32(0xCF8, 0x80000904);
  model.z__port_out16(0xCFC, 5);
  ASSERT_EQ(model.z__port_in16(0xC000), 0UL);
  // Both channels, through the real port dispatcher at all access widths.
  model.z__port_out32(0xC004, 0x1234567B);
  ASSERT_EQ(model.z__port_in32(0xC004), 0x12345678UL);
  ASSERT_EQ(model.z__port_in32(0xC00C), 0UL);
  model.z__port_out16(0xC008, 0xFF09);
  ASSERT_EQ(model.z__port_in16(0xC008), 9UL);
  ASSERT_EQ(model.z__port_in8(0xC00A), 1UL);
  model.z__port_out8(0xC008, 0);
  ASSERT_EQ(model.z__port_in8(0xC00A), 0UL);
  model.z__port_out32(0xCF8, 0x80000920);
  model.z__port_out32(0xCFC, 0xD001);
  ASSERT_EQ(model.z__port_in32(0xC004), 0xFFFFFFFFUL);
  ASSERT_EQ(model.z__port_in32(0xD004), 0x12345678UL);
  model.z__port_out32(0xCF8, 0x80000904);
  model.z__port_out16(0xCFC, 4);
  ASSERT_EQ(model.z__port_in8(0xD000), 0xFFUL);
  model.model_fini();
}

TEST(lmsw_preserves_cr0_and_cached_segments) {
  // SDM Vol.2A LMSW and Vol.3A 12.9.1: setting PE enters protected mode;
  // the following far jump loads CS from the GDT, retaining other caches.
  for (bool memory_operand : {false, true}) {
    x86::Model model;
    init_model_16(model);
    model.zCR0 = 0x10030; // Preserve WP, NE and ET across both LMSW writes.
    model.zGDTR_base = 0x800;
    model.zGDTR_limit = 15;
    model.phys_mem.write64(0x808, 0x00009B040000FFFFUL); // 16-bit CS at 0x40000
    model.phys_mem.write16(0x9000, 0x000F);
    const u8 reg_code[] = {
      0xB8, 0x0F, 0x00,             // mov ax, 0x000f
      0x0F, 0x01, 0xF0,             // lmsw ax
      0xEA, 0x34, 0x12, 0x08, 0x00, // jmp 0008:1234
    };
    const u8 mem_code[] = {
      0xB8, 0x0F, 0x00,
      0x0F, 0x01, 0x36, 0x00, 0x90, // lmsw word [0x9000]
      0xEA, 0x34, 0x12, 0x08, 0x00,
    };
    const u8 target[] = {
      0x31, 0xC0,                   // xor ax, ax
      0x0F, 0x01, 0xF0,             // lmsw ax: PE is sticky; MP/EM/TS clear
      0xB8, 0xEF, 0xBE,             // mov ax, 0xbeef
      0xF4,
    };
    model.phys_mem.write_bytes(0x41234, target, sizeof(target));
    ASSERT_EQ(run_code(model, 0x1000, memory_operand ? mem_code : reg_code,
                       memory_operand ? sizeof(mem_code) : sizeof(reg_code), 2), RUN_OK);
    ASSERT_EQ(model.zcur_mode, x86::zProtectedMode);
    ASSERT_EQ((u64)model.zCR0, 0x1003FUL);
    ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_CS].zseg_base, 0UL);
    model.zstep(UNIT); // Far JMP must use the descriptor, not selector << 4.
    ASSERT_EQ(model.zfault_pending, false);
    ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_CS].zseg_base, 0x40000UL);
    ASSERT_EQ((u64)model.zRIP, 0x1234UL);
    for (unsigned i = 0; i < 4; ++i) model.zstep(UNIT);
    ASSERT_EQ(model.zfault_pending, false);
    ASSERT_EQ(model.zsystem_state, x86::zSysHalted);
    ASSERT_EQ((u64)model.zCR0, 0x10031UL);
    ASSERT_EQ((u64)model.zGPR.data[0], 0xBEEFUL);
    model.model_fini();
  }
}

TEST(xlat_segmented_table_lookup) {
  // SDM Vol.2D XLAT/XLATB: use DS by default, honor a segment override,
  // index with unsigned AL, write only AL and preserve flags.
  for (unsigned mode : {16u, 32u, 64u}) {
    for (bool override_fs : {false, true}) {
      x86::Model model;
      if (mode == 16) init_model_16(model);
      else if (mode == 32) init_model_32(model);
      else init_model(model);
      model.zSegReg.data[x86::SEG_DS] = mode == 16 ? 0x2000 : 0x10;
      model.zSegReg.data[x86::SEG_FS] = mode == 16 ? 0x3000 : 0x18;
      model.zSegCache.data[x86::SEG_DS].zseg_base = 0x20000;
      model.zSegCache.data[x86::SEG_FS].zseg_base = 0x30000;
      model.zGPR.data[0] = 0x1122334455667780UL;
      model.zGPR.data[3] = 0x400;
      model.zCF = 1; model.zPF = 0; model.zAF = 1;
      model.zZF = 0; model.zSF = 1; model.zOF = 1;
      u64 flags = model.zread_rflags(UNIT);
      model.phys_mem.write8(0x480, 0x37);   // Unsegmented lookup is distinct.
      model.phys_mem.write8(0x20480, 0xA5);
      model.phys_mem.write8(0x30480, 0xB6);
      const u8 code[] = {0x64, 0xD7, 0xF4}; // FS override; or just XLAT; HLT
      ASSERT_EQ(run_code(model, 0x5000, code + !override_fs,
                         sizeof(code) - !override_fs), RUN_HALTED);
      u64 byte = override_fs ? 0xB6 : mode == 64 ? 0x37 : 0xA5;
      ASSERT_EQ((u64)model.zGPR.data[0], 0x1122334455667700UL | byte);
      ASSERT_EQ((u64)model.zGPR.data[3], 0x400UL);
      ASSERT_EQ((u64)model.zread_rflags(UNIT), flags);
      model.model_fini();
    }
  }
}

TEST(xlat_segment_limit_fault) {
  for (bool override_ss : {false, true}) {
    x86::Model model;
    init_model_32(model);
    auto seg = override_ss ? x86::SEG_SS : x86::SEG_DS;
    model.zSegReg.data[seg] = 0x10;
    model.zSegCache.data[seg].zseg_limit = 0x47F;
    model.zGPR.data[0] = 0x80;
    model.zGPR.data[3] = 0x400;
    const u8 code[] = {0x36, 0xD7, 0xF4};
    ASSERT_EQ(run_code(model, 0x5000, code + !override_ss,
                       sizeof(code) - !override_ss), RUN_FAULTED);
    ASSERT_EQ((u64)model.zfault_vector, override_ss ? 12UL : 13UL);
    ASSERT_EQ((u64)model.zGPR.data[0], 0x80UL);
    model.model_fini();
  }
}

TEST(double_shift_operand_width) {
  // SDM Vol.2B SHLD/SHRD: read and write only the operand-sized
  // destination. OS/2 places a handler-registration flag just after it.
  for (unsigned width : {16u, 32u, 64u}) {
    for (bool right : {false, true}) {
      for (bool cl_count : {false, true}) {
        for (unsigned count : {0u, 5u}) {
          for (unsigned operand = 0; operand < 3; ++operand) {
            if (width == 64 && operand == 2) continue;
            x86::Model model;
            if (width == 64) init_model(model);
            else init_model_32(model);
            const u64 original = 0x8877665512348001UL;
            const u64 source = 0xFEDCBA9876543210UL;
            const u64 mask = width == 64 ? ~0UL : (1UL << width) - 1;
            u64 expected = original & mask;
            if (count) expected = right
                ? ((expected >> count) | ((source & mask) << (width - count))) & mask
                : ((expected << count) | ((source & mask) >> (width - count))) & mask;
            model.zGPR.data[0] = original;
            model.zGPR.data[1] = count;
            model.zGPR.data[2] = source;
            model.zGPR.data[7] = 0x9000;
            model.phys_mem.write64(0x8FF8, 0x1122334455667788UL);
            model.phys_mem.write64(0x9000, original);
            model.phys_mem.write64(0x9008, 0x99AABBCCDDEEFF00UL);
            if (operand == 2)
              model.zSegCache.data[x86::SEG_DS].zseg_limit = 0x9000 + width / 8 - 1;
            model.zCF = 1; model.zZF = 1; model.zSF = 1;
            model.zOF = 1; model.zAF = 1; model.zPF = 0;
            u64 old_flags = model.zread_rflags(UNIT);
            u8 code[6]; unsigned n = 0;
            if (width == 16) code[n++] = 0x66;
            if (width == 64) code[n++] = 0x48;
            code[n++] = 0x0F;
            code[n++] = (right ? 0xAC : 0xA4) + cl_count;
            code[n++] = operand ? 0x17 : 0xD0; // [EDI]/RAX, source RDX
            if (!cl_count) code[n++] = count;
            ASSERT_EQ(run_code(model, 0x5000, code, n, 1), RUN_OK);
            u64 reg_expected = width == 16 ? (original & ~mask) | expected : expected;
            ASSERT_EQ(model.zGPR.data[0], operand ? original : reg_expected);
            ASSERT_EQ(model.phys_mem.read64(0x9000),
                      operand ? (original & ~mask) | expected : original);
            ASSERT_EQ(model.phys_mem.read64(0x8FF8), 0x1122334455667788UL);
            ASSERT_EQ(model.phys_mem.read64(0x9008), 0x99AABBCCDDEEFF00UL);
            ASSERT_EQ(model.zGPR.data[2], source);
            if (!count) ASSERT_EQ(model.zread_rflags(UNIT), old_flags);
            model.model_fini();
          }
        }
      }
    }
  }
}

TEST(legacy_opcode82_group1) {
  // SDM rev.090 Vol.3B 25.15: 82h aliases byte Group 1 (80h), except
  // in 64-bit mode where it raises #UD. Exercise all eight operations,
  // both operand forms, 66h and LOCK, including compatibility mode.
  const u8 results[] = {0x00, 0xFF, 0x01, 0x01, 0x01, 0x02, 0xFE, 0x81};
  const u16 flags[] = {0x055, 0x084, 0x011, 0x810, 0x000, 0x810, 0x080, 0x810};
  for (unsigned mode = 0; mode < 6; ++mode) {
    for (unsigned op = 0; op < 8; ++op) {
      for (bool memory : {false, true}) {
        for (u8 prefix : {0x00, 0x66, 0xF0}) {
          x86::Model model;
          if (mode == 0) init_model_16(model);
          else if (mode < 3) init_model_32(model);
          else init_model(model);
          bool code16 = mode == 0 || mode == 1 || mode == 3;
          if (mode != 5) {
            model.zSegCache.data[x86::SEG_CS].zseg_l = 0;
            model.zSegCache.data[x86::SEG_CS].zseg_db = !code16;
            if (mode >= 3) {
              model.zcur_mode = x86::zCompatibilityMode;
              for (unsigned seg : {x86::SEG_CS, x86::SEG_DS}) {
                auto &cache = model.zSegCache.data[seg];
                cache.zseg_base = 0;
                cache.zseg_limit = 0xFFFFFFFF;
                cache.zseg_present = cache.zseg_s = 1;
                cache.zseg_type = seg == x86::SEG_CS ? 0xB : 0x3;
              }
            }
          }
          model.zGPR.data[0] = 0x1234567887654381UL;
          model.zGPR.data[3] = model.zGPR.data[7] = 0x6000;
          model.phys_mem.write32(0x6000, 0xAABBCC81);
          model.zCF = 1;
          const u8 code[] = {prefix, 0x82, u8((op << 3) | (memory ? 7 : 0xC0)), 0x7F};
          bool fault = mode == 5 || (prefix == 0xF0 && (!memory || op == 7));
          unsigned skip = prefix == 0;
          ASSERT_EQ(run_code(model, 0x5000, code + skip, sizeof(code) - skip, 1),
                    fault ? RUN_FAULTED : RUN_OK);
          if (fault) {
            ASSERT_EQ(model.zfault_vector, 6u);
            ASSERT_EQ(model.zRIP, 0x5000UL);
          } else {
            // Logical operations leave AF undefined; all other arithmetic
            // status flags have explicit expected values for 81h op 7Fh.
            u64 mask = (op == 1 || op == 4 || op == 6) ? 0x8C5 : 0x8D5;
            ASSERT_EQ(model.zread_rflags(UNIT) & mask, u64(flags[op]));
            ASSERT_EQ(model.zRIP, 0x5000UL + sizeof(code) - skip);
          }
          ASSERT_EQ(model.zGPR.data[0],
                    0x1234567887654300UL | (fault || memory ? 0x81 : results[op]));
          ASSERT_EQ(model.phys_mem.read32(0x6000),
                    0xAABBCC00u | (fault || !memory ? 0x81 : results[op]));
          model.model_fini();
        }
      }
    }
  }
}

int main() {
  printf("System emulator tests:\n");

  run_test_vbe_lazy_framebuffer();
  run_test_phys_mem_read_write();
  run_test_phys_mem_bulk();
  run_test_mov_eax_imm32_hlt();
  run_test_sse_exception_status();
  run_test_reciprocal_status();
  run_test_avx512er();
  run_test_fp16_extrema_moves();
  run_test_fp16_reciprocal_status();
  run_test_fp16_reciprocal_error();
  run_test_bf16_dot_product_status();
  run_test_simd_compare_host_daz();
  run_test_packed_multiply_controls();
  run_test_vp2intersect();
  run_test_simd_unmasked_exceptions();
  run_test_fp16_conversion_status();
  run_test_vinsert_alignment();
  run_test_scatter_restart();
  run_test_scatter_prefetch();
  run_test_fp16_add_compare();
  run_test_fp16_div_complex();
  run_test_fpclass_controls();
  run_test_fp16_arithmetic_status();
  run_test_mov_rax_imm64_hlt();
  run_test_add_rax_rbx_hlt();
  run_test_mem_store_load_hlt();
  run_test_push_pop_hlt();
  run_test_jmp_forward_hlt();
  run_test_loop_counter_hlt();
  run_test_system_regs_initial_values();
  run_test_div64_unsigned_dividend_and_overflow();
  run_test_ide_busmaster_pci_io();
  run_test_sse_shuffle_rip_relative_immediate();

  printf("\nPrivileged instruction tests:\n");
  run_test_alt_mov_cr8();
  run_test_mov_cr0_read_write();
  run_test_mov_cr_operand_size();
  run_test_cr0_decode_fault_priority();
  run_test_dr6_writable_status();
  run_test_general_detect_fault();
  run_test_int1_trap();
  run_test_umonitor_wait_and_fast_return();
  run_test_amd_cache_line_and_monitor();
  run_test_umonitor_byte_access();
  run_test_fxrstor_mxcsr_without_osfxsr();
  run_test_invalidation_effects();
  run_test_real_push_stack_limit();
  run_test_real_retf_limits();
  run_test_invpcid_16bit_code();
  run_test_smap_profile_reset();
  run_test_prefixed_clac();
  run_test_amd_long_mode_sysenter_sysexit();
  run_test_sysret_compatibility_mode();
  run_test_invalid_system_register_encodings();
  run_test_mov_cr_reserved_bits();
  run_test_mov_cr0_activate_long_mode();
  run_test_mov_cr3_write();
  run_test_lgdt_sgdt();
  run_test_lidt_sidt();
  run_test_msr_features();
  run_test_msr_addresses();
  run_test_wrmsr_memory_types();
  run_test_wrmsr_mtrr_flush();
  run_test_wrmsr_controls();
  run_test_wrmsr_rdmsr_star();
  run_test_wrmsr_rdmsr_efer();
  run_test_wrmsr_efer_checks();
  run_test_swapgs();
  run_test_cli_sti();
  run_test_vptest_masks();
  run_test_packed_integer_extensions();
  run_test_cpuid_vendor_id();
  run_test_cpuid_avx_state();
  run_test_cpuid_syscall_mode();
  run_test_vex_em_configuration();
  run_test_null_selector_base_configuration();
  run_test_cpuid_fsgsbase();
  run_test_tsc_msr();
  run_test_cpuid_rdtscp();
  run_test_group9_read_features();
  run_test_cpuid_monitor_mwait_disabled();
  run_test_cpuid_leaf_ranges();
  run_test_cpuid_control_msrs();
  run_test_cpuid_profile_reset();
  run_test_cmpccxadd();
  run_test_crc32_sse42();
  run_test_wbinvd();
  run_test_cache_line_features();
  run_test_tsx_disabled_and_forced_abort();
  run_test_xbegin_fallback_status();
  run_test_serialize_feature_and_prefixes();
  run_test_clts();

  printf("\nString I/O tests:\n");
  run_test_insb_single();
  run_test_outsb_single();
  run_test_outs_ignored_ss_override();
  run_test_outs_segment_order();
  run_test_outs_reads_only_operand_width();
  run_test_rep_insb();
  run_test_mov_alignment();
  run_test_string_io_alignment();
  run_test_rep_ins_restart();
  run_test_rep_outsb();
  run_test_rep_insd();
  run_test_insb_df_backward();

  printf("\nDirect store tests:\n");
  run_test_movdiri_32();
  run_test_movdiri_64();
  run_test_movdir64b();
  run_test_movdir64b_unaligned_faults();
  run_test_enqueue_to_memory();
  run_test_x87_real_environment();

  printf("\n32-bit protected mode tests:\n");
  run_test_lgdt_sgdt_32bit();
  run_test_lidt_sidt_32bit();

  printf("\nSegment limit checking tests:\n");
  run_test_seg_limit_byte_within();
  run_test_seg_limit_dword_crosses();
  run_test_seg_limit_dword_within();
  run_test_seg_limit_ss_fault();
  run_test_expand_down_data_segment_bounds();
  run_test_conforming_code_segment_keeps_expand_up_bounds();

  printf("\nReal mode tests:\n");
  run_test_f2_string_repetition();
  run_test_real_mode_vector_prefixes();
  run_test_real_mode_descriptor_queries();
  run_test_real_mode_mov_ax_hlt();
  run_test_legacy_opcode82_group1();
  run_test_double_shift_operand_width();
  run_test_tzcnt_feature_and_bsf_fallback();
  run_test_bit_scans_and_bswap_16bit();
  run_test_compare_and_move_16();
  run_test_xlat_segmented_table();
  run_test_xlat_address_size_and_segment_limit();
  run_test_real_mode_far_jmp_ea();
  run_test_real_mode_far_call_9a();

  printf("\nProtected mode far transfer tests:\n");
  run_test_segment_descriptor_accessed_bits();
  run_test_far_pointer_load_destination_width_and_faults();
  run_test_ia32e_call_gate();
  run_test_legacy_jmp_call_gate();
  run_test_far_pointer_load_16_preserves_upper_register();
  run_test_far_pointer_load_32_zero_extends_register();
  run_test_far_pointer_load_fault_preserves_destination();
  run_test_legacy_call_gate_privilege_stacks();
  run_test_legacy_call_gate_same_privilege_and_faults();
  run_test_legacy_privilege_stack_descriptor_faults();
  run_test_legacy_retf_code_validation();
  run_test_legacy_retf_outer_parameters_and_faults();
  run_test_descriptor_query_alignment();
  run_test_ldt_cached_descriptor_lookup();
  run_test_lldt_descriptor_validation();
  run_test_iret_64bit_checks();
  run_test_retf_64bit_checks();
  run_test_protected_mode_far_jmp_ea();
  run_test_protected_mode_far_jmp_ff5();

  printf("\nMode transition tests:\n");
  run_test_real_to_protected_mode_transition();
  run_test_mov_cr0_ignores_upper_half_outside_64bit();
  run_test_lmsw_enters_protected_mode();
  run_test_lmsw_preserves_cr0_and_cached_segments();
  run_test_lmsw_preserves_pe_and_long_mode();
  run_test_xlat_segmented_table_lookup();
  run_test_xlat_segment_limit_fault();

  printf("\nIRET tests:\n");
  run_test_real_mode_iret_no_pop_sp_ss();
  run_test_x87_host_environment();
  run_test_x87_numerical_status();
  run_test_fisttp_sse3();
  run_test_x87_unmasked_precision_pointers();
  run_test_x87_pending_exception();
  run_test_x87_save_restore_large_memory_operand();
  run_test_real_mode_iret_with_nt();
  run_test_real_mode_int_limit();
  run_test_real_mode_iretd_limit();
  run_test_real_mode_int_iret_preserves_regs();
  run_test_protected_mode_iret_same_privilege();
  run_test_amd_outer_return_segment_caches();
  run_test_iret_respects_original_privilege_for_flags();
  run_test_ia32e_iretq_to_compat_loads_ss_descriptor();
  run_test_sysenter_cpl0();
  run_test_sysenter_paging_width();
  run_test_ia32e_sysenter_switches_to_long_mode();
  run_test_mov_gs_at_cpl3_uses_implicit_access();
  run_test_expand_down_segment_limits();
  run_test_segment_type_and_null_checks();
  run_test_legacy_instruction_fetch_wraps_at_32bit();
  run_test_compat_seg_linear_wraps_at_32bit();

  printf("\nPUSHA/POPA tests:\n");
  run_test_pushad_popad_32bit();
  run_test_pushad_stack_layout_32bit();
  run_test_pusha_popa_16bit();
  run_test_popad_skips_esp_slot();
  run_test_pusha_ud_in_64bit();

  printf("\nPUSH/POP segment register tests:\n");
  run_test_push_es_16bit();
  run_test_push_ds_pop_es_32bit();
  run_test_push_cs_16bit();
  run_test_push_ss_pop_ss_16bit();
  run_test_pop_ds_real_mode();
  run_test_push_seg_ud_in_64bit();
  run_test_rcl_rcr_count_multiple_of_width_plus_one();
  run_test_cmpxchg32_register_destination();
  run_test_sse_mxcsr_exception_flags();
  run_test_sse_unmasked_exception_xm();
  run_test_sse_comis_signals_qnan();
  run_test_x87_exception_flags();
  run_test_x87_mf_delivery();
  run_test_evex_masked_lane_and_sae_suppress_flags();
  run_test_fxrstor_fxsave_xmm8_15_in_long_mode();

  printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
  return tests_failed > 0 ? 1 : 0;
}
