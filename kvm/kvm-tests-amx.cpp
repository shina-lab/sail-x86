// Intel AMX (AMX-TILE, AMX-INT8, AMX-BF16): LDTILECFG, STTILECFG,
// TILERELEASE, TILEZERO, TILELOADD/TILELOADDT1, TILESTORED, the TDPB*D
// byte dot products and TDPBF16PS.
// All guests check the disabled encodings. Enabled cases require
// host_has_amx() and the relevant AMX-INT8 or AMX-BF16 feature.
//
// Enabled tests set XCR0 bits 17 and 18 through
// xcr0_override, which also makes the harness compare the TILECFG image and
// all eight tiles after the run.  Tests start in the INIT tile state, load a
// configuration from DATA_ADDR and tile data from the rest of the page:
//   0x000  tile configuration (64 bytes)          [rdi]
//   0x040  STTILECFG output, or a second configuration  [rax]
//   0x100  tile A source (16 rows x 64 bytes)        [rsi + rcx]
//   0x500  tile B source                             [rdx + rcx]
//   0x900  tile C source, and TILESTORED destination  [rbx + rcx]
// with rcx the row stride.  The whole page is compared where a test stores.

#include "kvm-harness.h"
#include <array>

namespace {

// The guest's XCR0 with TILECFG and TILEDATA.
u64 amx_xcr0() { return guest_xcr0() | 3ULL << 17; }
constexpr size_t PAGE = 0x1000;
constexpr size_t CFG_OFF = 0x000, CFG2_OFF = 0x040, A_OFF = 0x100, B_OFF = 0x500, C_OFF = 0x900;
enum Gpr { RAX = 0, RCX = 1, RDX = 2, RBX = 3, RSP = 4, RBP = 5, RSI = 6, RDI = 7 };

// A three-byte VEX prefix for map 0F38 with the AMX fields: pp selects the
// instruction, vvvv the third tile operand of the TMUL instructions.  R, X
// and B extend modrm.reg, SIB.index and the base; L and W are 0 for every
// AMX encoding (the tests below try 1 to see what the hardware does).
struct AmxEnc {
  int pp = 0;
  int vvvv = 0;
  bool R = false, X = false, B = false, W = false, L = false;
  u8 opcode = 0;
  std::vector<u8> bytes(u8 modrm, std::initializer_list<u8> tail = {}) const {
    std::vector<u8> v = {0xC4,
                         u8((R ? 0 : 0x80) | (X ? 0 : 0x40) | (B ? 0 : 0x20) | 0x02),
                         u8((W ? 0x80 : 0) | ((~vvvv & 0xF) << 3) | (L ? 0x04 : 0) | (pp & 3)),
                         opcode, modrm};
    v.insert(v.end(), tail);
    return v;
  }
};

// LDTILECFG [rdi]: VEX.128.NP.0F38.W0 49 /0 with mod = 00, rm = rdi.
std::vector<u8> ldtilecfg_rdi() { return AmxEnc{.pp = 0, .opcode = 0x49}.bytes(0x07); }
// LDTILECFG [rax]
std::vector<u8> ldtilecfg_rax() { return AmxEnc{.pp = 0, .opcode = 0x49}.bytes(0x00); }
// STTILECFG [rax]: VEX.128.66.0F38.W0 49 /0
std::vector<u8> sttilecfg_rax() { return AmxEnc{.pp = 1, .opcode = 0x49}.bytes(0x00); }
// TILERELEASE: VEX.128.NP.0F38.W0 49 C0
std::vector<u8> tilerelease() { return AmxEnc{.pp = 0, .opcode = 0x49}.bytes(0xC0); }
// TILEZERO tmm: VEX.128.F2.0F38.W0 49 11:rrr:000
std::vector<u8> tilezero(int t) { return AmxEnc{.pp = 3, .opcode = 0x49}.bytes(u8(0xC0 | (t << 3))); }

u8 sib(int scale, int index, int base) {
  int ss = scale == 8 ? 3 : scale == 4 ? 2 : scale == 2 ? 1 : 0;
  return u8((ss << 6) | (index << 3) | base);
}

// TILELOADD tmm, [base + index * scale]: VEX.128.F2.0F38.W0 4B !(11):rrr:100;
// TILELOADDT1 is the 66 form.  index = RSP encodes no index (stride 0).
std::vector<u8> tileloadd(int t, int base, int index, int scale = 1, bool t1 = false) {
  return AmxEnc{.pp = t1 ? 1 : 3, .opcode = 0x4B}.bytes(u8(0x04 | (t << 3)), {sib(scale, index, base)});
}
// TILESTORED [base + index * scale], tmm: VEX.128.F3.0F38.W0 4B
std::vector<u8> tilestored(int t, int base, int index, int scale = 1) {
  return AmxEnc{.pp = 2, .opcode = 0x4B}.bytes(u8(0x04 | (t << 3)), {sib(scale, index, base)});
}
// TDPBSSD (F2) / TDPBSUD (F3) / TDPBUSD (66) / TDPBUUD (NP) tmm_d, tmm_a, tmm_b:
// VEX.128.pp.0F38.W0 5E 11:ddd:aaa with vvvv = b.  The letters give the
// signedness of A (ModRM:r/m) and B (VEX.vvvv).
enum Dpb { SSD, SUD, USD, UUD };
std::vector<u8> tdpb(Dpb kind, int d, int a, int b) {
  static const int pp[] = {3, 2, 1, 0};
  return AmxEnc{.pp = pp[kind], .vvvv = b, .opcode = 0x5E}.bytes(u8(0xC0 | (d << 3) | a));
}
// TDPBF16PS tmm_d, tmm_a, tmm_b: VEX.128.F3.0F38.W0 5C 11:ddd:aaa, vvvv = b
std::vector<u8> tdpbf16ps(int d, int a, int b) {
  return AmxEnc{.pp = 2, .vvvv = b, .opcode = 0x5C}.bytes(u8(0xC0 | (d << 3) | a));
}

std::vector<u8> cat(std::initializer_list<std::vector<u8>> parts) {
  std::vector<u8> v;
  for (const auto &p : parts) v.insert(v.end(), p.begin(), p.end());
  return v;
}

// The 64-byte LDTILECFG image (SDM Table 1-50).
std::vector<u8> tilecfg(u8 palette, u8 start_row, std::array<u16, 8> colsb, std::array<u8, 8> rows) {
  std::vector<u8> c(64, 0);
  c[0] = palette;
  c[1] = start_row;
  for (int n = 0; n < 8; n++) {
    memcpy(c.data() + 16 + 2 * n, &colsb[n], 2);
    c[48 + n] = rows[n];
  }
  return c;
}

// All eight tiles at their largest shape, 16 rows by 64 bytes.
std::vector<u8> cfg_full() {
  return tilecfg(1, 0, {64, 64, 64, 64, 64, 64, 64, 64}, {16, 16, 16, 16, 16, 16, 16, 16});
}

// Byte patterns for the tile sources; every row and every column differ.
void fill_bytes(std::vector<u8> &data, size_t off, int rows, int colsb, u8 (*f)(int r, int c)) {
  for (int r = 0; r < rows; r++)
    for (int c = 0; c < colsb; c++)
      data[off + r * 64 + c] = f(r, c);
}
void fill_words(std::vector<u8> &data, size_t off, int rows, int cols, u16 (*f)(int r, int c)) {
  for (int r = 0; r < rows; r++)
    for (int c = 0; c < cols; c++) {
      u16 v = f(r, c);
      memcpy(data.data() + off + r * 64 + 2 * c, &v, 2);
    }
}
void fill_dwords(std::vector<u8> &data, size_t off, int rows, int cols, u32 (*f)(int r, int c)) {
  for (int r = 0; r < rows; r++)
    for (int c = 0; c < cols; c++) {
      u32 v = f(r, c);
      memcpy(data.data() + off + r * 64 + 4 * c, &v, 4);
    }
}

u8 pat_a(int r, int c) { return u8(r * 13 + c * 7 + 0x71); }
u8 pat_b(int r, int c) { return u8(c * 29 + r * 3 + 0x90); }
u32 pat_c(int r, int c) { return u32(0x10000 * r - 1000 * c + 5); }

// BF16 values with short mantissas: the dot products below stay exact.
u16 bf16_a(int r, int c) {
  static const u16 t[] = {0x3F80, 0x4000, 0xBFC0, 0x3F00, 0x4040, 0xBE80, 0x4080, 0xBF80};
  return t[(r + c) & 7];   // 1, 2, -1.5, 0.5, 3, -0.25, 4, -1
}
u16 bf16_b(int r, int c) {
  static const u16 t[] = {0x3F00, 0xBF80, 0x4000, 0x3F80, 0xBFC0, 0x4040, 0xBE80, 0x3E80};
  return t[(2 * r + c) & 7]; // 0.5, -1, 2, 1, -1.5, 3, -0.25, 0.25
}
u32 f32_c(int r, int c) {
  float f = float(r - 3 * c) * 0.5f;
  u32 u; memcpy(&u, &f, 4); return u;
}

// Data page: configuration at 0, A/B/C sources of the given shapes.
struct Page {
  std::vector<u8> data = std::vector<u8>(PAGE, 0);
  void cfg(const std::vector<u8> &c, size_t off = CFG_OFF) { memcpy(data.data() + off, c.data(), 64); }
};

}  // namespace

void add_amx_tests(std::vector<TestCase> &tests) {
  // With XCR0[18:17] clear every AMX opcode must raise #UD, including
  // on guests without AMX. Point memory operands at a missing page.
  auto disabled = [&](const char *name, std::vector<u8> code) {
    auto fault = [&](std::string why, bool compat, u64 xcr0, u64 cr4 = 0) {
      TestCase tc{std::format("{} {}", name, why), "AMX disabled", code};
      tc.initial.rsi = GUEST_MEM_SIZE;
      tc.initial.rcx = 64;
      tc.compat_mode = compat;
      tc.enable_paging = true;
      tc.xcr0_override = xcr0;
      tc.cr4_override = cr4;
      tc.expect_fault = true;
      tc.expected_vector = 6;
      tests.push_back(std::move(tc));
    };
    fault("XCR0 tiles clear", false, guest_xcr0());
    fault("compatibility", true, host_has_amx() ? amx_xcr0() : guest_xcr0());
    if (host_has_amx())
      fault("OSXSAVE clear", false, amx_xcr0(), guest_cr4() & ~CR4_OSXSAVE);
  };
  const auto imag = AmxEnc{.pp = 1, .vvvv = 2, .opcode = 0x6c}.bytes(0xc1);
  const auto real = AmxEnc{.pp = 0, .vvvv = 2, .opcode = 0x6c}.bytes(0xc1);
  const auto fp16 = AmxEnc{.pp = 3, .vvvv = 2, .opcode = 0x5c}.bytes(0xc1);
  disabled("tcmmimfp16ps", imag);
  disabled("tcmmrlfp16ps", real);
  disabled("tdpbf16ps", tdpbf16ps(0, 1, 2));
  disabled("tdpbssd", tdpb(SSD, 0, 1, 2));
  disabled("tdpbsud", tdpb(SUD, 0, 1, 2));
  disabled("tdpbusd", tdpb(USD, 0, 1, 2));
  disabled("tdpbuud", tdpb(UUD, 0, 1, 2));
  disabled("tdpfp16ps", fp16);
  disabled("tileloadd", tileloadd(0, RSI, RCX));
  disabled("tileloaddt1", tileloadd(0, RSI, RCX, 1, true));
  disabled("tilerelease", tilerelease());
  disabled("tilestored", tilestored(0, RSI, RCX));
  disabled("tilezero", tilezero(0));

  if (!host_has_amx()) return;
  const bool has_int8 = host_has(feature::AMX_INT8);
  const bool has_bf16 = host_has(feature::AMX_BF16);

  std::string category;
  const ArchState base_regs = {
    .rax = DATA_ADDR + CFG2_OFF, .rbx = DATA_ADDR + C_OFF, .rcx = 64,
    .rdx = DATA_ADDR + B_OFF, .rsi = DATA_ADDR + A_OFF, .rdi = DATA_ADDR + CFG_OFF,
  };

  // regs replaces base_regs where a test needs other register values.
  auto add = [&](const std::string &name, std::vector<u8> code, const Page &page,
                 size_t compare_len = 0, const ArchState *regs = nullptr, u64 xcr0 = amx_xcr0()) {
    TestCase tc;
    tc.name = name;
    tc.category = category;
    tc.code = std::move(code);
    tc.initial = regs ? *regs : base_regs;
    tc.flags_mask = FL_ALL;
    tc.xcr0_override = xcr0;
    tc.init_data = page.data;
    tc.compare_data_len = compare_len;
    tests.push_back(std::move(tc));
  };
  auto add_fault = [&](const std::string &name, std::vector<u8> code, const Page &page, int vec,
                       u64 xcr0 = amx_xcr0(), const ArchState *regs = nullptr) {
    TestCase tc;
    tc.name = name;
    tc.category = category;
    tc.code = std::move(code);
    tc.initial = regs ? *regs : base_regs;
    tc.flags_mask = FL_ALL;
    tc.expect_fault = true;
    tc.expected_vector = vec;
    tc.xcr0_override = xcr0;
    tc.init_data = page.data;
    tests.push_back(std::move(tc));
  };

  // AMX-E2. Use nonzero guard bytes before and after a split-line
  // destination. A fault must preserve the configuration and tile data.
  category = "AMX STTILECFG";
  {
    Page p;
    std::fill(p.data.begin(), p.data.end(), 0xa5);
    auto cfg = tilecfg(1, 255, {64, 1, 3, 0, 5, 7, 9, 11}, {16, 1, 2, 0, 4, 5, 6, 7});
    p.cfg(cfg);
    ArchState r = base_regs;
    r.rax = DATA_ADDR + 127;
    add("sttilecfg unconfigured split line", sttilecfg_rax(), p, 192, &r);
    add("sttilecfg configured split line", cat({ldtilecfg_rdi(), sttilecfg_rax()}), p, 192, &r);
    cfg[1] = 0;
    p.cfg(cfg);
    auto store = cat({ldtilecfg_rdi(), tileloadd(0, RSI, RCX), sttilecfg_rax()});
    add("sttilecfg preserves tile 0", store, p, 192, &r);
    r.rax = GUEST_MEM_SIZE - 64;
    add("sttilecfg last 64 bytes", store, p, 0, &r);
    tests.back().enable_paging = true;
    for (int avail : {1, 16, 32, 48, 63}) {
      r.rax = GUEST_MEM_SIZE - avail;
      add_fault("sttilecfg split " + std::to_string(avail), store, p, 14, amx_xcr0(), &r);
      tests.back().enable_paging = true;
    }
    r.rax = r.rbp = 0x0100000000000000;
    add_fault("sttilecfg noncanonical DS", sttilecfg_rax(), p, 13, amx_xcr0(), &r);
    add_fault("sttilecfg noncanonical SS", AmxEnc{.pp = 1, .opcode = 0x49}.bytes(0x45, {0}),
              p, 12, amx_xcr0(), &r);
    auto invalid = [&](std::string name, std::vector<u8> bytes) {
      add_fault("sttilecfg " + name, bytes, p, 6, amx_xcr0(), &r);
    };
    invalid("compatibility", sttilecfg_rax());
    tests.back().compat_mode = true;
    invalid("reg=1", AmxEnc{.pp = 1, .opcode = 0x49}.bytes(8));
    invalid("vvvv", AmxEnc{.pp = 1, .vvvv = 1, .opcode = 0x49}.bytes(0));
    invalid("W", AmxEnc{.pp = 1, .W = true, .opcode = 0x49}.bytes(0));
    invalid("L", AmxEnc{.pp = 1, .L = true, .opcode = 0x49}.bytes(0));
    for (u8 prefix : {0xf0, 0x66, 0xf2, 0xf3, 0x48})
      invalid("prefix " + std::to_string(prefix), cat({{prefix}, sttilecfg_rax()}));
  }

  category = "AMX operand checks";
  {
    Page p; p.cfg(cfg_full());
    fill_bytes(p.data, A_OFF, 16, 64, pat_a);
    // Check unsupported extensions in isolation with all three tiles
    // configured to valid matrix shapes and the AMX state enabled.
    if (!host_has(7, 1, CPUID_EDX, 8)) {
      add_fault("tcmmimfp16ps without AMX-COMPLEX", cat({ldtilecfg_rdi(), imag}), p, 6);
      add_fault("tcmmrlfp16ps without AMX-COMPLEX", cat({ldtilecfg_rdi(), real}), p, 6);
    }
    if (!host_has(feature::AMX_FP16))
      add_fault("tdpfp16ps without AMX-FP16", cat({ldtilecfg_rdi(), fp16}), p, 6);

    // CR0.TS and EM do not disable AMX. Set them after LDTILECFG,
    // then CMP to define the arithmetic flags before the operation.
    for (u32 control : {4, 8}) {
      ArchState r = base_regs;
      r.rax = 0x80000011 | control;
      auto enabled = [&](const char *name, std::vector<u8> code) {
        add(std::format("{} CR0.{}", name, control == 4 ? "EM" : "TS"),
            cat({ldtilecfg_rdi(), tileloadd(1, RSI, RCX), tileloadd(2, RSI, RCX),
                 {0x0f,0x22,0xc0, 0x39,0xc9}, code}), p, PAGE, &r);
        tests.back().enable_paging = true;
      };
      enabled("tileloadd", tileloadd(0, RSI, RCX));
      enabled("tileloaddt1", tileloadd(0, RSI, RCX, 1, true));
      enabled("tilestored", tilestored(1, RBX, RCX));
      enabled("tilezero", tilezero(1));
      enabled("tilerelease", tilerelease());
      if (has_bf16) enabled("tdpbf16ps", tdpbf16ps(0, 1, 2));
      if (has_int8) enabled("tdpbssd", tdpb(SSD, 0, 1, 2));
    }
  }

  // =====================================================================
  // LDTILECFG, STTILECFG, TILERELEASE, TILEZERO
  // =====================================================================
  category = "AMX config";
  // LDTILECFG reads all 64 bytes before checking the palette. A bad
  // replacement must leave the existing configuration and data intact.
  {
    TestCase tc{"ldtilecfg at page end", category, ldtilecfg_rdi()};
    tc.xcr0_override = amx_xcr0();
    tc.initial.rdi = GUEST_MEM_SIZE - 64;
    tc.enable_paging = true;
    tests.push_back(tc);
    tc.initial.rdi++;
    tc.name = "ldtilecfg crosses page";
    tc.expect_fault = true;
    tc.expected_vector = 14;
    tests.push_back(tc);

    auto cfg = cfg_full();
    cfg[1] = 0xFF;
    Page p;
    p.cfg(cfg, 63);
    ArchState r = {.rdi = DATA_ADDR + 63};
    add("ldtilecfg split line, start_row=255", ldtilecfg_rdi(), p, 0, &r);

    cfg.assign(64, 0xFF);
    cfg[0] = 0;
    p.cfg(cfg);
    r.rdi = DATA_ADDR;
    add("ldtilecfg palette zero with reserved bytes set", ldtilecfg_rdi(), p, 0, &r);

    p.cfg(cfg_full());
    fill_bytes(p.data, A_OFF, 16, 64, [](int i, int j) { return u8(i + 3 * j + 1); });
    cfg = cfg_full();
    cfg[55] = 0; // tile 7 has columns but no rows
    p.cfg(cfg, CFG2_OFF);
    r = {.rax = DATA_ADDR + CFG2_OFF, .rcx = 64, .rsi = DATA_ADDR + A_OFF, .rdi = DATA_ADDR};
    add_fault("ldtilecfg preserves tiles after bad replacement",
              cat({ldtilecfg_rdi(), tileloadd(0, RSI, RCX), ldtilecfg_rax()}), p, 13, amx_xcr0(), &r);
  }
  {
    Page p; p.cfg(cfg_full());
    add("ldtilecfg full; sttilecfg", cat({ldtilecfg_rdi(), sttilecfg_rax()}), p, 0x80);
  }
  {
    // Mixed shapes, including an invalid tile (3) and a colsb that is not a
    // multiple of 4 (tile 7), which LDTILECFG accepts.
    Page p; p.cfg(tilecfg(1, 0, {64, 12, 4, 0, 32, 64, 8, 6}, {16, 3, 1, 0, 8, 2, 16, 1}));
    add("ldtilecfg mixed shapes; sttilecfg", cat({ldtilecfg_rdi(), sttilecfg_rax()}), p, 0x80);
  }
  {
    // start_row is loaded as given.
    Page p; p.cfg(tilecfg(1, 5, {64, 64, 64, 64, 64, 64, 64, 64}, {16, 16, 16, 16, 16, 16, 16, 16}));
    add("ldtilecfg start_row=5; sttilecfg", cat({ldtilecfg_rdi(), sttilecfg_rax()}), p, 0x80);
  }
  {
    // Only the palette-1 tiles that are configured need be described; a
    // configuration with every tile invalid is legal (TILES_CONFIGURED = 1).
    Page p; p.cfg(tilecfg(1, 0, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}));
    add("ldtilecfg palette 1 with no valid tile; sttilecfg", cat({ldtilecfg_rdi(), sttilecfg_rax()}), p, 0x80);
  }
  {
    // Palette 0 returns configured tiles to INIT; STTILECFG then writes zeros.
    Page p; p.cfg(cfg_full()); p.cfg(tilecfg(0, 0, {}, {}), CFG2_OFF);
    add("ldtilecfg full; ldtilecfg palette 0; sttilecfg",
        cat({ldtilecfg_rdi(), ldtilecfg_rax(), sttilecfg_rax()}), p, 0x80);
  }
  {
    // Palette 0 with nonzero configuration bytes: whether LDTILECFG checks
    // them for the INIT palette (the SDM pseudocode's indentation is
    // ambiguous).  The model does not, following the outer "if palette != 0".
    Page p; p.cfg(tilecfg(0, 0, {64, 64, 0, 0, 0, 0, 0, 0}, {16, 16, 0, 0, 0, 0, 0, 0}));
    add("ldtilecfg palette 0 with nonzero shapes", ldtilecfg_rdi(), p);
  }
  {
    Page p; p.cfg(cfg_full());
    add("ldtilecfg; tilerelease; sttilecfg", cat({ldtilecfg_rdi(), tilerelease(), sttilecfg_rax()}), p, 0x80);
  }
  {
    Page p;
    add("sttilecfg unconfigured", sttilecfg_rax(), p, 0x80);
    add("tilerelease unconfigured", tilerelease(), p);
  }
  {
    // Loading a second configuration zeroes the tiles.
    Page p; p.cfg(cfg_full());
    p.cfg(tilecfg(1, 0, {16, 16, 0, 0, 0, 0, 0, 0}, {2, 2, 0, 0, 0, 0, 0, 0}), CFG2_OFF);
    fill_bytes(p.data, A_OFF, 16, 64, pat_a);
    add("ldtilecfg; tileloadd tmm0; ldtilecfg (new shapes)",
        cat({ldtilecfg_rdi(), tileloadd(0, RSI, RCX), ldtilecfg_rax()}), p);
  }
  {
    Page p; p.cfg(cfg_full());
    fill_bytes(p.data, A_OFF, 16, 64, pat_a);
    add("tileloadd tmm0, tmm1; tilezero tmm0",
        cat({ldtilecfg_rdi(), tileloadd(0, RSI, RCX), tileloadd(1, RSI, RCX), tilezero(0)}), p);
    add("tileloadd tmm7; tilezero tmm7", cat({ldtilecfg_rdi(), tileloadd(7, RSI, RCX), tilezero(7)}), p);
  }

  // =====================================================================
  // TILELOADD, TILELOADDT1, TILESTORED
  // =====================================================================
  category = "AMX tile load/store";
  {
    Page p; p.cfg(cfg_full());
    fill_bytes(p.data, A_OFF, 16, 64, pat_a);
    fill_bytes(p.data, B_OFF, 16, 64, pat_b);
    add("tileloadd tmm0 full (stride 64)", cat({ldtilecfg_rdi(), tileloadd(0, RSI, RCX)}), p);
    add("tileloaddt1 tmm3 full", cat({ldtilecfg_rdi(), tileloadd(3, RDX, RCX, 1, true)}), p);
    add("tileloadd all eight tiles",
        cat({ldtilecfg_rdi(), tileloadd(0, RSI, RCX), tileloadd(1, RDX, RCX), tileloadd(2, RSI, RCX),
             tileloadd(3, RDX, RCX), tileloadd(4, RSI, RCX), tileloadd(5, RDX, RCX),
             tileloadd(6, RSI, RCX), tileloadd(7, RDX, RCX)}), p);
    // rcx = 32 with scale 2: the same 64-byte stride through the SIB scale.
    ArchState r = base_regs; r.rcx = 32;
    add("tileloadd tmm1 stride via scale 2", cat({ldtilecfg_rdi(), tileloadd(1, RSI, RCX, 2)}), p, 0, &r);
    // Stride 128: every other source row.
    r = base_regs; r.rcx = 128;
    add("tileloadd tmm2 stride 128", cat({ldtilecfg_rdi(), tileloadd(2, RSI, RCX)}), p, 0, &r);
    // No index register: stride 0, every row is row 0.
    add("tileloadd tmm4 no index (stride 0)", cat({ldtilecfg_rdi(), tileloadd(4, RSI, RSP)}), p);
    // Stride 16 with 64-byte rows: overlapping source rows.
    r = base_regs; r.rcx = 16;
    add("tileloadd tmm5 stride 16 (overlapping rows)", cat({ldtilecfg_rdi(), tileloadd(5, RSI, RCX)}), p, 0, &r);
    // Store the loaded tile back over the C region.
    add("tileloadd tmm0; tilestored full", cat({ldtilecfg_rdi(), tileloadd(0, RSI, RCX), tilestored(0, RBX, RCX)}), p, PAGE);
    // Loaded with stride 64 from A, stored with stride 128 over A and B
    // (the last row ends at 0x100 + 15 * 128 + 64, inside the page).
    r = base_regs; r.rdx = 128;
    add("tileloadd tmm0; tilestored stride 128",
        cat({ldtilecfg_rdi(), tileloadd(0, RSI, RCX), tilestored(0, RSI, RDX)}), p, PAGE, &r);
  }
  {
    // Small shapes: bytes beyond colsb and rows beyond rows are zero in the
    // tile; TILESTORED writes only colsb bytes of rows rows.
    Page p; p.cfg(tilecfg(1, 0, {12, 4, 60, 64, 8, 32, 20, 16}, {3, 1, 16, 1, 16, 5, 2, 16}));
    fill_bytes(p.data, A_OFF, 16, 64, pat_a);
    fill_bytes(p.data, C_OFF, 16, 64, pat_b);
    add("tileloadd small shapes (all tiles)",
        cat({ldtilecfg_rdi(), tileloadd(0, RSI, RCX), tileloadd(1, RSI, RCX), tileloadd(2, RSI, RCX),
             tileloadd(3, RSI, RCX), tileloadd(4, RSI, RCX), tileloadd(5, RSI, RCX),
             tileloadd(6, RSI, RCX), tileloadd(7, RSI, RCX)}), p);
    add("tileloadd 3x12; tilestored into a filled area",
        cat({ldtilecfg_rdi(), tileloadd(0, RSI, RCX), tilestored(0, RBX, RCX)}), p, PAGE);
    add("tileloadd 5x32; tilestored into a filled area",
        cat({ldtilecfg_rdi(), tileloadd(5, RSI, RCX), tilestored(5, RBX, RCX)}), p, PAGE);
    add("tileloadd 16x60; tilestored", cat({ldtilecfg_rdi(), tileloadd(2, RSI, RCX), tilestored(2, RBX, RCX)}), p, PAGE);
  }
  {
    // TILECFG.start_row = 4: the load fills rows 4-15 and leaves rows 0-3
    // as they were, then clears start_row, so the next load takes every
    // row.
    Page p; p.cfg(tilecfg(1, 4, {64, 64, 64, 64, 64, 64, 64, 64}, {16, 16, 16, 16, 16, 16, 16, 16}));
    fill_bytes(p.data, A_OFF, 16, 64, pat_a);
    add("ldtilecfg start_row=4; tileloadd tmm0; tileloadd tmm1",
        cat({ldtilecfg_rdi(), tileloadd(0, RSI, RCX), tileloadd(1, RSI, RCX)}), p);
    // With start_row = 4, TILESTORED writes rows 4-15 only.
    fill_bytes(p.data, C_OFF, 16, 64, pat_b);
    add("ldtilecfg start_row=4; tilestored tmm0 (zero tile) rows 4-15",
        cat({ldtilecfg_rdi(), tilestored(0, RBX, RCX)}), p, PAGE);
  }
  // Use a real displacement with a stack or data base, a32 address
  // truncation and a negative stride. Check #SS(0) vs #GP(0) when
  // the high address bits are retained.
  {
    Page p; p.cfg(tilecfg(1, 0, {12}, {3}));
    fill_bytes(p.data, A_OFF, 3, 12, pat_a);
    fill_bytes(p.data, C_OFF, 3, 12, pat_b);
    ArchState r = base_regs;
    r.rbp = r.rbx = (1ULL << 60) + DATA_ADDR + C_OFF + 136;
    r.rdx = -16;
    for (int base : {RBX, RBP}) {
      auto check = [&](const char *name, int pp) {
        auto op = AmxEnc{.pp = pp, .opcode = 0x4b}.bytes(0x44, {sib(4, RDX, base), 0xf8});
        const char *seg = base == RBP ? "ss" : "ds";
        add(std::format("{} a32 {} negative stride", name, seg),
            cat({ldtilecfg_rdi(), tileloadd(0, RSI, RCX), {0x67}, op}), p, PAGE, &r);
        add_fault(std::format("{} noncanonical {}", name, seg),
                  cat({ldtilecfg_rdi(), tileloadd(0, RSI, RCX), op}), p,
                  base == RBP ? 12 : 13, amx_xcr0(), &r);
      };
      check("tileloadd", 3);
      check("tileloaddt1", 1);
      check("tilestored", 2);
    }
  }
  // Check the whole row before paging. An unmapped first dword
  // cannot hide a noncanonical last byte. With a32 and FS, a row
  // spanning offset FFFFFFFFh is still one contiguous linear range.
  {
    Page p; p.cfg(tilecfg(1, 0, {64}, {1}));
    fill_bytes(p.data, A_OFF, 1, 64, pat_a);
    fill_bytes(p.data, C_OFF, 1, 64, pat_b);
    auto check = [&](const char *name, int pp) {
      for (int left : {1, 8, 60, 63, 64}) {
        for (int base : {RBX, RBP}) {
          ArchState r = base_regs;
          r.rbp = r.rbx = (1ULL << 47) - left;
          auto op = AmxEnc{.pp = pp, .opcode = 0x4b}.bytes(0x44, {sib(1, RCX, base), 0});
          int vec = left == 64 ? 14 : (base == RBP ? 12 : 13);
          add_fault(std::format("{} {} canonical bytes {}", name, base == RBP ? "ss" : "ds", left),
                    cat({ldtilecfg_rdi(), tileloadd(0, RSI, RCX), op}), p, vec, amx_xcr0(), &r);
          tests.back().enable_paging = true;
        }
        if (host_has(feature::FSGSBASE)) {
          ArchState r = base_regs;
          r.rbx = (1ULL << 32) - left;
          r.rax = DATA_ADDR + C_OFF - r.rbx;
          auto op = AmxEnc{.pp = pp, .opcode = 0x4b}.bytes(0x04, {sib(1, RCX, RBX)});
          add(std::format("{} fs a32 bytes below 4GB {}", name, left),
              cat({ldtilecfg_rdi(), tileloadd(0, RSI, RCX),
                   {0xf3,0x48,0x0f,0xae,0xd0, 0x64,0x67}, op}), p, PAGE, &r); // wrfsbase rax
          tests.back().enable_paging = true;
        }
      }
    };
    check("tileloadd", 3);
    check("tileloaddt1", 1);
    check("tilestored", 2);
  }
  // Preserve complete rows on #PF. A fault within a row commits none of
  // its stores. Compare the last mapped page, TILECFG.start_row and TMM
  // for faults in the first, second and third row.
  for (u8 cols : {12, 64}) {
    Page p; p.cfg(tilecfg(1, 0, {cols}, {3}));
    fill_bytes(p.data, A_OFF, 3, cols, pat_a);
    for (int mapped : {0, 7, 64, 72, 127, 128}) {
      ArchState r = base_regs;
      r.rbx = GUEST_MEM_SIZE - mapped;
      auto restart = [&](const char *name, std::vector<u8> op) {
        add_fault(std::format("{} colsb={} mapped={} #PF", name, cols, mapped),
                  cat({ldtilecfg_rdi(), tileloadd(0, RSI, RCX), op}), p, 14, amx_xcr0(), &r);
        tests.back().enable_paging = true;
      };
      restart("tileloadd", tileloadd(0, RBX, RCX));
      restart("tileloaddt1", tileloadd(0, RBX, RCX, 1, true));
      restart("tilestored", tilestored(0, RBX, RCX));
    }
  }
  {
    // A tile load that faults on its third row: rows 0 and 1 are kept and
    // TILECFG.start_row records row 2 for the restart.  The rows sit just
    // below the 2 MB identity mapping (the guest's memory), written by the
    // test itself; row 2 is unmapped, so its read is #PF.
    Page p; p.cfg(cfg_full());
    ArchState r = base_regs;
    r.rsi = 0x1FFF80;   // rows at 0x1FFF80 and 0x1FFFC0; row 2 at 0x200000
    r.rdi = 0x1FFF80;
    r.rcx = 16;         // 16 qwords of the pattern
    r.rax = 0x0123456789ABCDEFULL;
    r.rdx = 64;         // stride
    TestCase tc;
    tc.name = "tileloadd faulting on row 2 (#PF): rows 0-1 kept, start_row = 2";
    tc.category = category;
    // LDTILECFG needs the configuration: it is at rdi in the other tests;
    // here r8 points at it and the pattern store uses rdi.
    r.r8 = DATA_ADDR + CFG_OFF;
    tc.code = cat({AmxEnc{.pp = 0, .B = true, .opcode = 0x49}.bytes(0x00),  // LDTILECFG [r8]
                   {0xF3, 0x48, 0xAB},                                        // rep stosq
                   tileloadd(0, RSI, RDX)});
    tc.initial = r;
    tc.flags_mask = FL_ALL;
    tc.expect_fault = true;
    tc.expected_vector = 14;
    tc.xcr0_override = amx_xcr0();
    tc.enable_paging = true;
    tc.init_data = p.data;
    tests.push_back(std::move(tc));
  }

  // =====================================================================
  // TDPBSSD / TDPBSUD / TDPBUSD / TDPBUUD
  // =====================================================================
  if (has_int8) {
    category = "AMX INT8";
    struct { Dpb kind; const char *name; } kinds[] = {
      {SSD, "tdpbssd"}, {SUD, "tdpbsud"}, {USD, "tdpbusd"}, {UUD, "tdpbuud"},
    };
    {
      // C[16][16] += A[16][16 dwords of 4 bytes] * B[16][16]: the full TMUL.
      Page p; p.cfg(cfg_full());
      fill_dwords(p.data, C_OFF, 16, 16, pat_c);
      fill_bytes(p.data, A_OFF, 16, 64, pat_a);
      fill_bytes(p.data, B_OFF, 16, 64, pat_b);
      for (auto k : kinds) {
        add(std::string(k.name) + " tmm0, tmm1, tmm2 (16x16x16)",
            cat({ldtilecfg_rdi(), tileloadd(0, RBX, RCX), tileloadd(1, RSI, RCX), tileloadd(2, RDX, RCX),
                 tdpb(k.kind, 0, 1, 2), tilestored(0, RBX, RCX)}), p, PAGE);
      }
      // Accumulate twice, and into tile 7 from tiles 3 and 5.
      add("tdpbssd twice (accumulation)",
          cat({ldtilecfg_rdi(), tileloadd(7, RBX, RCX), tileloadd(3, RSI, RCX), tileloadd(5, RDX, RCX),
               tdpb(SSD, 7, 3, 5), tdpb(SSD, 7, 3, 5)}), p);
      add("tdpbuud tmm7, tmm3, tmm5 then tdpbusd tmm7, tmm5, tmm3",
          cat({ldtilecfg_rdi(), tileloadd(7, RBX, RCX), tileloadd(3, RSI, RCX), tileloadd(5, RDX, RCX),
               tdpb(UUD, 7, 3, 5), tdpb(USD, 7, 5, 3)}), p);
    }
    {
      // Small shapes: C 2x5 dwords (colsb 20), A 2x3 dwords (colsb 12),
      // B 3x5 dwords (rows 3, colsb 20); C's bytes beyond 20 and rows beyond 2
      // are zero afterwards.
      Page p; p.cfg(tilecfg(1, 0, {20, 12, 20, 0, 0, 0, 0, 0}, {2, 2, 3, 0, 0, 0, 0, 0}));
      fill_dwords(p.data, C_OFF, 16, 16, pat_c);
      fill_bytes(p.data, A_OFF, 16, 64, pat_a);
      fill_bytes(p.data, B_OFF, 16, 64, pat_b);
      for (auto k : kinds) {
        add(std::string(k.name) + " tmm0, tmm1, tmm2 (M=2 K=3 N=5)",
            cat({ldtilecfg_rdi(), tileloadd(0, RBX, RCX), tileloadd(1, RSI, RCX), tileloadd(2, RDX, RCX),
                 tdpb(k.kind, 0, 1, 2), tilestored(0, RBX, RCX)}), p, PAGE);
      }
    }
    {
      // K = 1 with extreme bytes: 0x80 * 0x80 and 0xFF * 0xFF under each
      // signedness; C starts at the wrap boundaries.
      Page p; p.cfg(tilecfg(1, 0, {8, 4, 8, 0, 0, 0, 0, 0}, {2, 2, 1, 0, 0, 0, 0, 0}));
      static const u32 c_init[2][2] = {{0x7FFFFFFF, 0x80000000}, {0xFFFFFFFF, 0x00000001}};
      for (int r = 0; r < 2; r++) for (int c = 0; c < 2; c++)
        memcpy(p.data.data() + C_OFF + r * 64 + 4 * c, &c_init[r][c], 4);
      static const u8 a_init[2][4] = {{0x80, 0x7F, 0xFF, 0x01}, {0x80, 0x80, 0x80, 0x80}};
      memcpy(p.data.data() + A_OFF, a_init[0], 4);
      memcpy(p.data.data() + A_OFF + 64, a_init[1], 4);
      static const u8 b_init[8] = {0x80, 0x7F, 0xFF, 0x01, 0xFF, 0xFF, 0xFF, 0xFF};
      memcpy(p.data.data() + B_OFF, b_init, 8);
      for (auto k : kinds) {
        add(std::string(k.name) + " extreme bytes (M=2 K=1 N=2)",
            cat({ldtilecfg_rdi(), tileloadd(0, RBX, RCX), tileloadd(1, RSI, RCX), tileloadd(2, RDX, RCX),
                 tdpb(k.kind, 0, 1, 2)}), p);
      }
    }
  }

  // =====================================================================
  // TDPBF16PS
  // =====================================================================
  if (has_bf16) {
    category = "AMX BF16";
    {
      Page p; p.cfg(cfg_full());
      fill_dwords(p.data, C_OFF, 16, 16, f32_c);
      fill_words(p.data, A_OFF, 16, 32, bf16_a);
      fill_words(p.data, B_OFF, 16, 32, bf16_b);
      add("tdpbf16ps tmm0, tmm1, tmm2 (16x16x16 pairs, exact values)",
          cat({ldtilecfg_rdi(), tileloadd(0, RBX, RCX), tileloadd(1, RSI, RCX), tileloadd(2, RDX, RCX),
               tdpbf16ps(0, 1, 2), tilestored(0, RBX, RCX)}), p, PAGE);
      add("tdpbf16ps twice (accumulation)",
          cat({ldtilecfg_rdi(), tileloadd(6, RBX, RCX), tileloadd(4, RSI, RCX), tileloadd(2, RDX, RCX),
               tdpbf16ps(6, 4, 2), tdpbf16ps(6, 4, 2)}), p);
    }
    {
      // Small shapes: C 3x4 (colsb 16), A 3x2 pairs (colsb 8), B 2x4 (rows 2, colsb 16).
      Page p; p.cfg(tilecfg(1, 0, {16, 8, 16, 0, 0, 0, 0, 0}, {3, 3, 2, 0, 0, 0, 0, 0}));
      fill_dwords(p.data, C_OFF, 16, 16, f32_c);
      fill_words(p.data, A_OFF, 16, 32, bf16_a);
      fill_words(p.data, B_OFF, 16, 32, bf16_b);
      add("tdpbf16ps (M=3 K=2 N=4)",
          cat({ldtilecfg_rdi(), tileloadd(0, RBX, RCX), tileloadd(1, RSI, RCX), tileloadd(2, RDX, RCX),
               tdpbf16ps(0, 1, 2), tilestored(0, RBX, RCX)}), p, PAGE);
    }
    {
      // Special values: a BF16 denormal (treated as zero), quiet and
      // signaling NaNs, infinities of both signs and -0, against ones.
      Page p; p.cfg(tilecfg(1, 0, {16, 16, 16, 0, 0, 0, 0, 0}, {2, 2, 4, 0, 0, 0, 0, 0}));
      static const u16 a_sp[2][8] = {
        {0x0001, 0x3F80, 0x7FC0, 0x3F80, 0x7F80, 0x3F80, 0xFF80, 0x3F80},
        {0x8000, 0x3F80, 0x7F81, 0x0000, 0x7F80, 0xFF80, 0x0080, 0x3F80},
      };
      for (int r = 0; r < 2; r++) memcpy(p.data.data() + A_OFF + 64 * r, a_sp[r], 16);
      for (int r = 0; r < 4; r++) for (int c = 0; c < 8; c++) {
        u16 one = 0x3F80;
        memcpy(p.data.data() + B_OFF + 64 * r + 2 * c, &one, 2);
      }
      add("tdpbf16ps special values (denormal, NaN, inf, -0)",
          cat({ldtilecfg_rdi(), tileloadd(0, RBX, RCX), tileloadd(1, RSI, RCX), tileloadd(2, RDX, RCX),
               tdpbf16ps(0, 1, 2)}), p);
    }
    {
      // DAZ, FTZ and rounding are fixed. Leave all exceptions
      // unmasked and pre-set PE to detect MXCSR changes.
      Page p; p.cfg(tilecfg(1, 0, {16, 4, 16}, {1, 1, 1}));
      const u16 a[] = {0x0080, 0x3f80};
      const u16 b[] = {0x3f00, 0, 0x7f81, 0, 0x3f80, 1, 0, 0x3f80};
      const u32 c[] = {0, 0, 0, 0x4b800000};
      memcpy(p.data.data() + A_OFF, a, sizeof(a));
      memcpy(p.data.data() + B_OFF, b, sizeof(b));
      memcpy(p.data.data() + C_OFF, c, sizeof(c));
      ArchState r = base_regs;
      r.mxcsr = 0x4020; // round up
      add("tdpbf16ps fixed DAZ FTZ RNE and no SIMD exceptions",
          cat({ldtilecfg_rdi(), tileloadd(0, RBX, RCX), tileloadd(1, RSI, RCX), tileloadd(2, RDX, RCX),
               tdpbf16ps(0, 1, 2)}), p, 0, &r);
    }
    {
      // Rounding order: even and odd products are summed separately, the two
      // sums added, then added to C (SDM pseudocode).  A = (2^24, 1), B =
      // (1, 1), C = -2^24: the pseudocode gives 2^24 + 1 -> 2^24 (RNE), then
      // -2^24 + 2^24 = 0; an exact accumulation would give 1.
      Page p; p.cfg(tilecfg(1, 0, {4, 4, 4, 0, 0, 0, 0, 0}, {1, 1, 1, 0, 0, 0, 0, 0}));
      static const u16 a_pair[2] = {0x4B80, 0x3F80};   // 2^24, 1.0
      static const u16 b_pair[2] = {0x3F80, 0x3F80};   // 1.0, 1.0
      const u32 c_val = 0xCB800000;                    // -2^24
      memcpy(p.data.data() + A_OFF, a_pair, 4);
      memcpy(p.data.data() + B_OFF, b_pair, 4);
      memcpy(p.data.data() + C_OFF, &c_val, 4);
      add("tdpbf16ps rounding order (2^24 + 1 - 2^24)",
          cat({ldtilecfg_rdi(), tileloadd(0, RBX, RCX), tileloadd(1, RSI, RCX), tileloadd(2, RDX, RCX),
               tdpbf16ps(0, 1, 2)}), p);
      // Two K steps: (2^24, 0) then (1, 0) with C = -2^24: the even sum is
      // 2^24 + 1 -> 2^24 before C is added, so 0 again, unless the products
      // are accumulated into C one at a time (then 1).
      Page q; q.cfg(tilecfg(1, 0, {4, 8, 4, 0, 0, 0, 0, 0}, {1, 1, 2, 0, 0, 0, 0, 0}));
      static const u16 a_two[4] = {0x4B80, 0x0000, 0x3F80, 0x0000};
      memcpy(q.data.data() + A_OFF, a_two, 8);
      memcpy(q.data.data() + B_OFF, b_pair, 4);
      memcpy(q.data.data() + B_OFF + 64, b_pair, 4);
      memcpy(q.data.data() + C_OFF, &c_val, 4);
      add("tdpbf16ps rounding order over K (2^24, then 1, C = -2^24)",
          cat({ldtilecfg_rdi(), tileloadd(0, RBX, RCX), tileloadd(1, RSI, RCX), tileloadd(2, RDX, RCX),
               tdpbf16ps(0, 1, 2)}), q);
    }
  }

  // =====================================================================
  // Faults: the AMX exception classes (SDM Vol.2 Table 2-67)
  // =====================================================================
  category = "AMX faults";
  {
    Page p;
    // LDTILECFG configuration checks: #GP(0).  A palette_id above
    // max_palette, CPUID.(1DH,0):EAX, is one (SDM Vol.2A LDTILECFG p.3-545),
    // which palette 2 is where the highest palette is 1, the model's.
    if (guest_cpuid(0x1D, 0)[CPUID_EAX] == 1) {
      p.cfg(tilecfg(2, 0, {64, 64, 64, 64, 64, 64, 64, 64}, {16, 16, 16, 16, 16, 16, 16, 16}));
      add_fault("ldtilecfg palette 2 #GP", ldtilecfg_rdi(), p, 13);
    }
    p.cfg(tilecfg(1, 0, {68, 0, 0, 0, 0, 0, 0, 0}, {16, 0, 0, 0, 0, 0, 0, 0}));
    add_fault("ldtilecfg colsb 68 #GP", ldtilecfg_rdi(), p, 13);
    p.cfg(tilecfg(1, 0, {64, 0, 0, 0, 0, 0, 0, 0}, {17, 0, 0, 0, 0, 0, 0, 0}));
    add_fault("ldtilecfg rows 17 #GP", ldtilecfg_rdi(), p, 13);
    p.cfg(tilecfg(1, 0, {64, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}));
    add_fault("ldtilecfg rows 0 with colsb 64 #GP", ldtilecfg_rdi(), p, 13);
    p.cfg(tilecfg(1, 0, {0, 0, 0, 0, 0, 0, 0, 0}, {16, 0, 0, 0, 0, 0, 0, 0}));
    add_fault("ldtilecfg colsb 0 with rows 16 #GP", ldtilecfg_rdi(), p, 13);
    p.cfg(cfg_full()); p.data[CFG_OFF + 2] = 1;
    add_fault("ldtilecfg reserved byte 2 #GP", ldtilecfg_rdi(), p, 13);
    p.cfg(cfg_full()); p.data[CFG_OFF + 40] = 1;
    add_fault("ldtilecfg reserved byte 40 #GP", ldtilecfg_rdi(), p, 13);
    p.cfg(cfg_full()); p.data[CFG_OFF + 63] = 0x80;
    add_fault("ldtilecfg reserved byte 63 #GP", ldtilecfg_rdi(), p, 13);
  }
  {
    // #UD: unconfigured tiles, invalid tiles, tile numbers >= 8, shapes
    Page p; p.cfg(tilecfg(1, 0, {64, 64, 6, 0, 20, 12, 16, 16}, {16, 8, 1, 0, 2, 2, 3, 3}));
    fill_bytes(p.data, A_OFF, 16, 64, pat_a);
    add_fault("tilezero unconfigured #UD", tilezero(0), p, 6);
    add_fault("tileloadd unconfigured #UD", tileloadd(0, RSI, RCX), p, 6);
    add_fault("tilestored unconfigured #UD", tilestored(0, RBX, RCX), p, 6);
    add_fault("tilezero invalid tile 3 #UD", cat({ldtilecfg_rdi(), tilezero(3)}), p, 6);
    add_fault("tileloadd invalid tile 3 #UD", cat({ldtilecfg_rdi(), tileloadd(3, RSI, RCX)}), p, 6);
    add_fault("tileloadd colsb 6 (not a multiple of 4) #UD", cat({ldtilecfg_rdi(), tileloadd(2, RSI, RCX)}), p, 6);
    add_fault("tilestored colsb 6 #UD", cat({ldtilecfg_rdi(), tilestored(2, RBX, RCX)}), p, 6);
    // VEX.R names tmm8
    add_fault("tilezero tmm8 (VEX.R) #UD",
              cat({ldtilecfg_rdi(), AmxEnc{.pp = 3, .R = true, .opcode = 0x49}.bytes(0xC0)}), p, 6);
    add_fault("tileloadd tmm8 (VEX.R) #UD",
              cat({ldtilecfg_rdi(), AmxEnc{.pp = 3, .R = true, .opcode = 0x4B}.bytes(0x04, {sib(1, RCX, RSI)})}), p, 6);
    // TILELOADD without SIB (rm = rdi) and with a register operand
    add_fault("tileloadd without SIB #UD", cat({ldtilecfg_rdi(), AmxEnc{.pp = 3, .opcode = 0x4B}.bytes(0x07)}), p, 6);
    add_fault("tileloadd mod=11 #UD", cat({ldtilecfg_rdi(), AmxEnc{.pp = 3, .opcode = 0x4B}.bytes(0xC1)}), p, 6);
    // LDTILECFG/STTILECFG with a register operand, TILERELEASE with rm != 0,
    // TILEZERO with rm != 0, the NP form of 4B
    add_fault("ldtilecfg mod=11 rm=1 #UD", AmxEnc{.pp = 0, .opcode = 0x49}.bytes(0xC1), p, 6);
    add_fault("sttilecfg mod=11 #UD", AmxEnc{.pp = 1, .opcode = 0x49}.bytes(0xC0), p, 6);
    add_fault("tilezero rm=1 #UD", cat({ldtilecfg_rdi(), AmxEnc{.pp = 3, .opcode = 0x49}.bytes(0xC1)}), p, 6);
    add_fault("0F38 4B NP #UD", cat({ldtilecfg_rdi(), AmxEnc{.pp = 0, .opcode = 0x4B}.bytes(0x04, {sib(1, RCX, RSI)})}), p, 6);
    add_fault("ldtilecfg reg=1 #UD", AmxEnc{.pp = 0, .opcode = 0x49}.bytes(0x0F), p, 6);
    // VEX.vvvv must be 1111b where there is no third operand
    add_fault("ldtilecfg vvvv=1 #UD", AmxEnc{.pp = 0, .vvvv = 1, .opcode = 0x49}.bytes(0x07), p, 6);
    add_fault("tilezero vvvv=2 #UD", cat({ldtilecfg_rdi(), AmxEnc{.pp = 3, .vvvv = 2, .opcode = 0x49}.bytes(0xC0)}), p, 6);
    add_fault("tilerelease vvvv=3 #UD", AmxEnc{.pp = 0, .vvvv = 3, .opcode = 0x49}.bytes(0xC0), p, 6);
    // VEX.L = 1 and VEX.W = 1 on VEX.128.W0-only encodings
    add_fault("tilezero VEX.L=1 #UD", cat({ldtilecfg_rdi(), AmxEnc{.pp = 3, .L = true, .opcode = 0x49}.bytes(0xC0)}), p, 6);
    add_fault("tilezero VEX.W=1 #UD", cat({ldtilecfg_rdi(), AmxEnc{.pp = 3, .W = true, .opcode = 0x49}.bytes(0xC0)}), p, 6);
    add_fault("tilerelease VEX.L=1 #UD", AmxEnc{.pp = 0, .L = true, .opcode = 0x49}.bytes(0xC0), p, 6);
    add_fault("ldtilecfg VEX.W=1 #UD", AmxEnc{.pp = 0, .W = true, .opcode = 0x49}.bytes(0x07), p, 6);
    // start_row beyond the tile: rows 3 configured, start_row 3 (tile 6 has
    // rows 3, tile 7 too)
    Page s; s.cfg(tilecfg(1, 3, {16, 16, 0, 0, 0, 0, 0, 0}, {3, 4, 0, 0, 0, 0, 0, 0}));
    add_fault("tileloadd with start_row = rows #UD", cat({ldtilecfg_rdi(), tileloadd(0, RSI, RCX)}), s, 6);
    add_fault("tilestored with start_row = rows #UD", cat({ldtilecfg_rdi(), tilestored(0, RBX, RCX)}), s, 6);
    // Not in 64-bit mode: TILERELEASE and LDTILECFG in compatibility mode
    {
      TestCase tc;
      tc.name = "tilerelease in compatibility mode #UD";
      tc.category = category;
      tc.code = tilerelease();
      tc.initial = base_regs;
      tc.flags_mask = FL_ALL;
      tc.expect_fault = true;
      tc.expected_vector = 6;
      tc.xcr0_override = amx_xcr0();
      tc.compat_mode = true;
      tests.push_back(tc);
      tc.name = "ldtilecfg in compatibility mode #UD";
      tc.code = ldtilecfg_rdi();
      tc.init_data = p.data;
      tests.push_back(tc);
    }
  }
  {
    // XCR0 without the tile components (the guest's default XCR0)
    Page p; p.cfg(cfg_full());
    add_fault("ldtilecfg with XCR0[18:17] = 0 #UD", ldtilecfg_rdi(), p, 6, guest_xcr0());
    add_fault("tilerelease with XCR0[18:17] = 0 #UD", tilerelease(), p, 6, guest_xcr0());
    add_fault("tilezero with XCR0[18:17] = 0 #UD", tilezero(0), p, 6, guest_xcr0());
    // CR4.OSXSAVE clear
    {
      TestCase tc;
      tc.name = "tilerelease with OSXSAVE = 0 #UD";
      tc.category = category;
      tc.code = tilerelease();
      tc.initial = base_regs;
      tc.flags_mask = FL_ALL;
      tc.expect_fault = true;
      tc.expected_vector = 6;
      tc.xcr0_override = amx_xcr0();
      tc.cr4_override = guest_cr4() & ~CR4_OSXSAVE;
      tests.push_back(std::move(tc));
    }
  }
  if (has_int8) {
    // TMUL shape checks (AMX-E4)
    Page p; p.cfg(tilecfg(1, 0, {64, 64, 64, 32, 64, 6, 0, 64}, {16, 16, 16, 16, 8, 1, 0, 16}));
    add_fault("tdpbssd unconfigured #UD", tdpb(SSD, 0, 1, 2), p, 6);
    add_fault("tdpbssd srcdest == src1 #UD", cat({ldtilecfg_rdi(), tdpb(SSD, 0, 0, 2)}), p, 6);
    add_fault("tdpbssd src1 == src2 #UD", cat({ldtilecfg_rdi(), tdpb(SSD, 0, 1, 1)}), p, 6);
    add_fault("tdpbssd srcdest == src2 #UD", cat({ldtilecfg_rdi(), tdpb(SSD, 2, 1, 2)}), p, 6);
    add_fault("tdpbssd C.colsb != B.colsb #UD", cat({ldtilecfg_rdi(), tdpb(SSD, 0, 1, 3)}), p, 6);
    add_fault("tdpbssd C.rows != A.rows #UD", cat({ldtilecfg_rdi(), tdpb(SSD, 0, 4, 2)}), p, 6);
    add_fault("tdpbssd A.colsb/4 != B.rows #UD", cat({ldtilecfg_rdi(), tdpb(SSD, 0, 3, 2)}), p, 6);
    add_fault("tdpbssd invalid tile 6 #UD", cat({ldtilecfg_rdi(), tdpb(SSD, 0, 1, 6)}), p, 6);
    add_fault("tdpbssd colsb 6 #UD", cat({ldtilecfg_rdi(), tdpb(SSD, 5, 1, 2)}), p, 6);
    add_fault("tdpbssd tmm8 as src2 (vvvv) #UD", cat({ldtilecfg_rdi(), AmxEnc{.pp = 3, .vvvv = 8, .opcode = 0x5E}.bytes(0xC1)}), p, 6);
    add_fault("tdpbssd tmm8 as src1 (VEX.B) #UD", cat({ldtilecfg_rdi(), AmxEnc{.pp = 3, .vvvv = 2, .B = true, .opcode = 0x5E}.bytes(0xC1)}), p, 6);
    add_fault("tdpbssd memory operand #UD", cat({ldtilecfg_rdi(), AmxEnc{.pp = 3, .vvvv = 2, .opcode = 0x5E}.bytes(0x07)}), p, 6);
    add_fault("tdpbssd VEX.L=1 #UD", cat({ldtilecfg_rdi(), AmxEnc{.pp = 3, .vvvv = 2, .L = true, .opcode = 0x5E}.bytes(0xC1)}), p, 6);
    add_fault("tdpbssd VEX.W=1 #UD", cat({ldtilecfg_rdi(), AmxEnc{.pp = 3, .vvvv = 2, .W = true, .opcode = 0x5E}.bytes(0xC1)}), p, 6);
  }
  if (has_bf16) {
    Page p; p.cfg(tilecfg(1, 0, {64, 64, 64, 32, 0, 0, 0, 0}, {16, 16, 16, 16, 0, 0, 0, 0}));
    add_fault("tdpbf16ps unconfigured #UD", tdpbf16ps(0, 1, 2), p, 6);
    add_fault("tdpbf16ps C.colsb != B.colsb #UD", cat({ldtilecfg_rdi(), tdpbf16ps(0, 1, 3)}), p, 6);
    add_fault("tdpbf16ps srcdest == src1 #UD", cat({ldtilecfg_rdi(), tdpbf16ps(1, 1, 2)}), p, 6);
  }

  // =====================================================================
  // XFD (SDM Vol.1 §13.14): IA32_XFD (1C4H) and IA32_XFD_ERR (1C5H), the
  // #NM of an instruction touching XFD-disabled TILEDATA, the exemptions,
  // and the XSAVE/XRSTOR rules.  The harness zeroes both MSRs before every
  // test (a faulting case leaves IA32_XFD set) and compares IA32_XFD_ERR
  // after a fault.  Also XSAVE/XRSTOR of the AMX components and the CPUID
  // enumeration of XFD.
  // =====================================================================
  category = "AMX XFD";
  // push rax/rcx/rdx; mov ecx, msr; mov eax, lo; xor edx, edx; wrmsr; pop:
  // the registers the tests use as stride (rcx) and XSAVE mask (edx:eax)
  // survive the write.
  auto wrmsr = [](u32 msr, u32 lo) {
    return std::vector<u8>{0x50, 0x51, 0x52,
                           0xB9, u8(msr), u8(msr >> 8), 0, 0, 0xB8, u8(lo), u8(lo >> 8), u8(lo >> 16), u8(lo >> 24),
                           0x31, 0xD2, 0x0F, 0x30,
                           0x5A, 0x59, 0x58};
  };
  // mov ecx, msr; rdmsr
  auto rdmsr = [](u32 msr) { return std::vector<u8>{0xB9, u8(msr), u8(msr >> 8), 0, 0, 0x0F, 0x32}; };
  const std::vector<u8> xfd_on = wrmsr(0x1C4, 1u << 18);
  const std::vector<u8> xfd_off = wrmsr(0x1C4, 0);
  // The MSRs exist with CPUID.(0DH,1):EAX[4] (SDM Vol.1 §13.14 p.13-27).
  const bool xfd = host_has(feature::XFD);
  if (xfd) {
    Page p; p.cfg(cfg_full());
    fill_bytes(p.data, A_OFF, 16, 64, pat_a);
    // The MSRs: reset value 0, writable, read back.
    add("rdmsr IA32_XFD (0)", rdmsr(0x1C4), p);
    add("rdmsr IA32_XFD_ERR (0)", rdmsr(0x1C5), p);
    add("wrmsr IA32_XFD bit 18; rdmsr; wrmsr 0", cat({xfd_on, rdmsr(0x1C4), {0x50}, xfd_off, {0x58}}), p);
    add("wrmsr IA32_XFD_ERR bit 18; rdmsr; wrmsr 0",
        cat({wrmsr(0x1C5, 1u << 18), rdmsr(0x1C5), {0x50}, wrmsr(0x1C5, 0), {0x58}}), p);
    add_fault("wrmsr IA32_XFD bit 17 (TILECFG, no XFD) #GP", wrmsr(0x1C4, 1u << 17), p, 13);
    add_fault("wrmsr IA32_XFD bit 0 #GP", wrmsr(0x1C4, 1), p, 13);
    add_fault("wrmsr IA32_XFD_ERR bit 17 #GP", wrmsr(0x1C5, 1u << 17), p, 13);
    // Unconfigured tiles and invalid TMUL operands give #UD even
    // with TILEDATA disabled.
    add_fault("xfd: unconfigured tileloadd", cat({xfd_on, tileloadd(0, RSI, RCX)}), p, 6);
    add_fault("xfd: unconfigured tilezero", cat({xfd_on, tilezero(0)}), p, 6);
    if (has_int8) {
      add_fault("xfd: unconfigured tdpbssd", cat({xfd_on, tdpb(SSD, 0, 1, 2)}), p, 6);
      add_fault("xfd: tdpbssd alias", cat({ldtilecfg_rdi(), xfd_on, tdpb(SSD, 0, 0, 2)}), p, 6);
      auto tmm8 = AmxEnc{.pp = 3, .vvvv = 2, .R = true, .opcode = 0x5e}.bytes(0xc1);
      add_fault("xfd: tdpbssd tmm8", cat({ldtilecfg_rdi(), xfd_on, tmm8}), p, 6);
    }
    // #NM on TILEDATA accesses; IA32_XFD_ERR gets bit 18.
    ArchState unmapped = base_regs;
    unmapped.rsi = GUEST_MEM_SIZE;
    add_fault("xfd: tileloaddt1 #NM before #PF",
              cat({ldtilecfg_rdi(), xfd_on, tileloadd(0, RSI, RCX, 1, true)}), p, 7, amx_xcr0(), &unmapped);
    tests.back().enable_paging = true;
    if (has_int8) {
      add_fault("xfd: tdpbsud #NM", cat({ldtilecfg_rdi(), xfd_on, tdpb(SUD, 0, 1, 2)}), p, 7);
      add_fault("xfd: tdpbusd #NM", cat({ldtilecfg_rdi(), xfd_on, tdpb(USD, 0, 1, 2)}), p, 7);
      add_fault("xfd: tdpbuud #NM", cat({ldtilecfg_rdi(), xfd_on, tdpb(UUD, 0, 1, 2)}), p, 7);
    }
    add_fault("xfd: tileloadd #NM", cat({ldtilecfg_rdi(), xfd_on, tileloadd(0, RSI, RCX)}), p, 7);
    add_fault("xfd: tilestored #NM", cat({ldtilecfg_rdi(), xfd_on, tilestored(0, RBX, RCX)}), p, 7);
    add_fault("xfd: tilezero #NM", cat({ldtilecfg_rdi(), xfd_on, tilezero(0)}), p, 7);
    if (has_int8) add_fault("xfd: tdpbssd #NM", cat({ldtilecfg_rdi(), xfd_on, tdpb(SSD, 0, 1, 2)}), p, 7);
    if (has_bf16) add_fault("xfd: tdpbf16ps #NM", cat({ldtilecfg_rdi(), xfd_on, tdpbf16ps(0, 1, 2)}), p, 7);
    // XFD is set after a tile was loaded: the data stays; clearing XFD
    // makes it accessible again (rows compared).
    add("tileloadd; xfd on; xfd off; tileloadd tmm1",
        cat({ldtilecfg_rdi(), tileloadd(0, RSI, RCX), xfd_on, xfd_off, tileloadd(1, RSI, RCX)}), p);
    // Exempt: LDTILECFG, STTILECFG, TILERELEASE under XFD.
    add("xfd: ldtilecfg; sttilecfg; tilerelease (no #NM); xfd off",
        cat({xfd_on, ldtilecfg_rdi(), sttilecfg_rax(), tilerelease(), xfd_off}), p, 0x80);
    add("xfd: tileloadd; xfd on; ldtilecfg zeroes tiles; xfd off",
        cat({ldtilecfg_rdi(), tileloadd(0, RSI, RCX), xfd_on, ldtilecfg_rdi(), xfd_off}), p);
    // Without XCR0[18] the MSR bit has no effect on the #UD (AMX disabled).
    add_fault("xfd with XCR0[18:17]=0: tilezero #UD", cat({xfd_on, tilezero(0)}), p, 6, guest_xcr0());
  }
  {
    // XSAVE of TILECFG (component 17) at its standard offset,
    // CPUID.(0DH,11H):EBX (SDM Vol.1 §13.4.3), and XSTATE_BV bit 17, where
    // the image fits the data page below the configuration; TILEDATA (8 KB)
    // does not fit.
    const u32 tilecfg_off = guest_cpuid(0xD, 17)[CPUID_EBX];
    const bool tilecfg_fits = tilecfg_off + 64 <= 0xF00;
    const bool xsavec = host_has(feature::XSAVEC);
    Page p; p.cfg(cfg_full(), 0xF00);  // the configuration high in the page
    ArchState r = base_regs;
    r.rdi = DATA_ADDR + 0xF00;  // LDTILECFG source
    r.rax = 1u << 17;           // XSAVE mask EDX:EAX
    r.rdx = 0;
    r.rbx = DATA_ADDR;          // XSAVE area
    if (tilecfg_fits)
      add("ldtilecfg; xsave [rbx] mask TILECFG", cat({ldtilecfg_rdi(), {0x0F, 0xAE, 0x23}}), p, 0xF00, &r);
    if (xsavec)
      add("ldtilecfg; xsavec [rbx] mask TILECFG", cat({ldtilecfg_rdi(), {0x0F, 0xC7, 0x23}}), p, 0xF00, &r);
    // XSAVEC of TILEDATA under XFD writes nothing but a header with
    // XSTATE_BV[18] = 0 (XCOMP_BV keeps bit 18).
    if (xsavec && xfd) {
      r.rax = 1u << 18;
      add("ldtilecfg; xfd on; xsavec [rbx] mask TILEDATA (init under XFD); xfd off",
          cat({ldtilecfg_rdi(), xfd_on, {0x0F, 0xC7, 0x23}, xfd_off}), p, 0xF00, &r);
      r.rax = (1u << 17) | (1u << 18);
      add("ldtilecfg; xfd on; xsavec [rbx] mask TILECFG+TILEDATA; xfd off",
          cat({ldtilecfg_rdi(), xfd_on, {0x0F, 0xC7, 0x23}, xfd_off}), p, 0xF00, &r);
    }
    // XRSTOR of a TILECFG image (standard format): the configuration is
    // loaded; one LDTILECFG would reject (colsb 68) initializes instead.
    ArchState s = base_regs;
    s.rax = 1u << 17; s.rdx = 0; s.rbx = DATA_ADDR;
    if (tilecfg_fits) {
      Page q;
      std::vector<u8> img = cfg_full();
      memcpy(q.data.data() + tilecfg_off, img.data(), 64);
      u64 bv = 1ULL << 17;
      memcpy(q.data.data() + 512, &bv, 8);
      // STTILECFG [rdi] (rdi = DATA_ADDR, the page's first 64 bytes; RAX
      // holds the XRSTOR mask): VEX.128.66.0F38.W0 49 /0 with rm = rdi.
      const std::vector<u8> sttilecfg_rdi = AmxEnc{.pp = 1, .opcode = 0x49}.bytes(0x07);
      add("xrstor [rbx] TILECFG image; sttilecfg [rdi]", cat({{0x0F, 0xAE, 0x2B}, sttilecfg_rdi}), q, 0x40, &s);
      std::vector<u8> bad = tilecfg(1, 0, {68, 0, 0, 0, 0, 0, 0, 0}, {16, 0, 0, 0, 0, 0, 0, 0});
      memcpy(q.data.data() + tilecfg_off, bad.data(), 64);
      add("xrstor [rbx] invalid TILECFG image (initializes); sttilecfg [rdi]",
          cat({{0x0F, 0xAE, 0x2B}, sttilecfg_rdi}), q, 0x40, &s);
    }
    // XRSTOR loading TILEDATA (XSTATE_BV[18] = 1) under XFD: #NM; with
    // XSTATE_BV[18] = 0 it initializes the tiles instead.
    if (xfd) {
      Page t;
      u64 bv = 1ULL << 18;
      memcpy(t.data.data() + 512, &bv, 8);
      s.rax = 1u << 18;
      add_fault("xfd: xrstor [rbx] with XSTATE_BV[18] #NM", cat({xfd_on, {0x0F, 0xAE, 0x2B}}), t, 7, amx_xcr0(), &s);
      Page u;
      add("xfd: xrstor [rbx] with XSTATE_BV[18] = 0 (initializes); xfd off",
          cat({xfd_on, {0x0F, 0xAE, 0x2B}, xfd_off}), u, 0, &s);
    }
  }
  {
    // CPUID enumeration: 0DH sub-leaf 1 EAX[4] (XFD), sub-leaves 17 and 18.
    Page p;
    ArchState r = base_regs; r.rax = 0xD; r.rcx = 1;
    // EAX in full (XSAVEOPT, XSAVEC, XGETBV1, XSAVES, XFD); EBX depends on
    // XCR0, which the override sets to the AMX-enabled value on both sides.
    add("cpuid 0xD.1 (XFD bit)", {0x0F, 0xA2}, p, 0, &r);
    r.rcx = 17;
    add("cpuid 0xD.17 (TILECFG)", {0x0F, 0xA2}, p, 0, &r);
    r.rcx = 18;
    add("cpuid 0xD.18 (TILEDATA, XFD-capable)", {0x0F, 0xA2}, p, 0, &r);
  }
}
