#include "kvm-avx-encoder.h"
#include "vpmov.h"

// K0 here holds ordinary mask data. A lane with only its top bit set
// must give the opposite result to a lane with every other bit set.
static void add_vpmov_masks(std::vector<TestCase> &tests) {
  for (auto op : vpmov_masks) for (int ll : {0, 1, 2}) for (bool compat : {false, true}) {
    auto label = std::format("{} {} mode{} ", op.name, 128 << ll, compat ? 32 : 64);
    int v = compat ? 3 : 27;
    Evex e;
    e.mm = 2;
    e.pp = 2;
    e.W = op.w();
    e.LL = ll;
    e.opcode = op.opcode;
    e.reg = op.to_mask() ? 0 : v;
    e.rm = op.to_mask() ? v : 0;
    ArchState s;
    u64 bits = 0x8582F0F15A5A6C39;
    if (op.to_mask()) {
      for (int i = 0; i < 64 / op.bytes; i++) {
        u64 msb = 1ULL << (8 * op.bytes - 1);
        u64 x = (bits >> i & 1) ? msb : msb - 1;
        memcpy(reinterpret_cast<u8 *>(s.xmm[v].q) + i * op.bytes, &x, op.bytes);
      }
    } else {
      s.kregs[0] = bits;
      s.kregs[7] = ~bits;
    }
    auto add = [&](const char *name, Evex form, int fault = -1, bool mem = false) {
      auto code = mem ? form.encode_rm_mem() : form.encode_rr();
      TestCase t{label + name, "VPMOV mask", std::move(code), s};
      t.compat_mode = compat;
      t.enable_paging = true;
      t.initial.rdi = GUEST_MEM_SIZE;
      t.expect_fault = fault >= 0;
      t.expected_vector = fault;
      tests.push_back(std::move(t));
    };
    add("k0", e);
    auto k7 = e;
    if (op.to_mask()) k7.reg = 7;
    else k7.rm = 7;
    add("k7", k7);
    add("memory", e, 6, true);
    auto bad = e;
    bad.aaa = 1;
    add("writemask", bad, 6);
    bad = e;
    bad.z = true;
    add("zeroing", bad, 6);
    bad = e;
    bad.vvvv = 1;
    add("reserved vvvv", bad, 6);
    if (!compat) {
      for (int high : {8, 16}) {
        auto ext = e;
        if (op.to_mask()) ext.reg = high;
        else ext.rm = high;
        add(high == 8 ? "extend k by 8" : "extend k by 16", ext, op.to_mask() ? 6 : -1);
      }
    }
  }
}

static void add_vpmov_narrowing(std::vector<TestCase> &tests) {
  for (auto op : vpmov_narrow) for (int ll : {0, 1, 2}) for (bool compat : {false, true}) {
    auto label = std::format("{} {} mode{} ", op.name, 128 << ll, compat ? 32 : 64);
    int n = op.lanes(ll), size = n * op.dst;
    Evex e;
    e.mm = 2;
    e.pp = 2;
    e.LL = ll;
    e.opcode = op.opcode;
    e.reg = compat ? 1 : 25;
    e.rm = compat ? 0 : 22;
    ArchState s;
    auto add = [&](std::string desc, std::vector<u8> code, int fault = -1, u64 mask = ~0ULL,
                   u64 addr = DATA_ADDR) -> TestCase & {
      TestCase t{label + desc, "VPMOV narrowing", std::move(code), s};
      t.compat_mode = compat;
      t.enable_paging = true;
      t.initial.kregs[1] = mask;
      t.initial.rdi = addr;
      t.expect_fault = fault >= 0;
      t.expected_vector = fault;
      return tests.emplace_back(std::move(t));
    };
    // The US forms saturate unsigned inputs, including high-bit-set
    // patterns that would be negative under signed saturation.
    u64 hi = 1ULL << (8 * op.dst - 1);
    const u64 values[] = {hi - 1, hi, -hi, -hi - 1, 2 * hi - 1, 2 * hi,
                          ~0ULL, 1ULL << (8 * op.src - 1), 0, 0x1122334455667788};
    auto fill = [&](int first) {
      auto p = reinterpret_cast<u8 *>(s.xmm[e.reg].q);
      for (int i = 0; i < n; i++)
        memcpy(p + i * op.src, &values[(first + i) % std::size(values)], op.src);
    };
    for (int first = 0; first < int(std::size(values)); first += n) {
      fill(first);
      add(std::format("limits {}", first), e.encode_rr());
    }
    fill(0);
    e.aaa = 1;
    auto alias = e;
    alias.rm = alias.reg;
    add("alias merge", alias.encode_rr(), -1, 0xA5A55A5A);
    alias.z = true;
    add("alias zero", alias.encode_rr(), -1, 0x5A5AA5A5);
    add("clear above output", e.encode_rr(), -1, 1ULL << n);

    // disp8=-1 scales by the full result size irrespective of the mask.
    auto code = e.encode_rm_mem();
    code.back() |= 0x40;
    code.push_back(0xff);
    add("disp8=-1", code, -1, 0x59A6A55A, DATA_ADDR + 1 + size).init_data.resize(66, 0xcd);
    auto page = [&](int available, u64 k, int fault = -1) {
      add(std::format("mapped={} k={:x}", available, k), e.encode_rm_mem(), fault, k,
          GUEST_MEM_SIZE - available);
    };
    page(0, 1ULL << n);
    page(op.dst, 1);
    page(op.dst - 1, 1, 14);
    page(size, 1ULL << (n - 1));
    page(size - 1, (1ULL << (n - 1)) | 1, 14);
    auto bad = e;
    bad.z = true;
    add("zeroing store", bad.encode_rm_mem(), 6, 0, GUEST_MEM_SIZE);
    bad = e;
    bad.W = true;
    add("reserved W", bad.encode_rr(), 6);
    bad = e;
    bad.vvvv = 1;
    add("reserved vvvv", bad.encode_rm_mem(), 6, 0, GUEST_MEM_SIZE);
  }
}


void add_avx_narrow_tests(std::vector<TestCase> &tests) {
  std::string cat = "AVX narrow";

  // =====================================================================
  // VPMOV narrowing (18 variants): truncation, signed sat, unsigned sat
  // These write to reg or memory. For reg: writemask applies.
  // Encoding: EVEX.F3.0F38.W0 opcode /r (src=reg field, dst=r/m)
  //
  // Trunc:   VPMOVWB=30, VPMOVDB=31, VPMOVQB=32, VPMOVDW=33, VPMOVQW=34, VPMOVQD=35
  // SatS:    VPMOVSWB=20, VPMOVSDB=21, VPMOVSQB=22, VPMOVSDW=23, VPMOVSQW=24, VPMOVSQD=25
  // SatU:    VPMOVUSWB=10, VPMOVUSDB=11, VPMOVUSQB=12, VPMOVUSDW=13, VPMOVUSQW=14, VPMOVUSQD=15
  //
  // Note: src is in modrm.reg, dst is in modrm.rm (reversed from usual).
  // =====================================================================

  add_vpmov_masks(tests);
  add_vpmov_narrowing(tests);

  auto add_narrow = [&](int src, int dst, ArchState s, u32 kmask) {
    for (auto op : vpmov_narrow) {
      if (op.src != src || op.dst != dst) continue;
      // VPMOV: src is reg field, dst is rm field (reversed)
      // EVEX.F3.0F38.W0
      Evex ev;
      ev.mm = 2; ev.pp = 2; ev.W = false; ev.opcode = op.opcode;
      ev.reg = 1;   // src = zmm1
      ev.vvvv = 0;  // unused (must be 0)
      ev.rm = 0;    // dst = zmm0

      // reg-reg: test all VLs with writemask
      add_evex_rr_tests(tests, cat, op.name, ev, s, 0x2, kmask);
    }
  };

  // Word→Byte sources: mix values to exercise saturation
  {
    ArchState s;
    for (int i = 0; i < 32; i++) s.xmm[1].set<u16>(i, i * 17);  // 0..527
    for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;
    add_narrow(2, 1, s, 0xAAAAAAAA);
  }
  // DWord→Byte
  {
    ArchState s;
    for (int i = 0; i < 16; i++) s.xmm[1].set<u32>(i, i * 37);
    for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;
    add_narrow(4, 1, s, 0xAAAA);
  }
  // QWord→Byte
  {
    ArchState s;
    for (int i = 0; i < 8; i++) s.xmm[1].q[i] = i * 47;
    for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;
    add_narrow(8, 1, s, 0x55);
  }
  // DWord→Word
  {
    ArchState s;
    for (int i = 0; i < 16; i++) s.xmm[1].set<u32>(i, i * 5000);
    for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;
    add_narrow(4, 2, s, 0xAAAA);
  }
  // QWord→Word
  {
    ArchState s;
    for (int i = 0; i < 8; i++) s.xmm[1].q[i] = i * 10000;
    for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;
    add_narrow(8, 2, s, 0x55);
  }
  // QWord→DWord
  {
    ArchState s;
    for (int i = 0; i < 8; i++) s.xmm[1].q[i] = 0x100000000ULL * (i + 1);
    for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;
    add_narrow(8, 4, s, 0x55);
  }

  // =====================================================================
  // VPMOVSXBW..DQ / VPMOVZXBW..DQ (widening)
  // EVEX.66.0F38.WIG opcode /r
  //   VPMOVSXBW=20 VPMOVSXBD=21 VPMOVSXBQ=22 VPMOVSXWD=23 VPMOVSXWQ=24 VPMOVSXDQ=25
  //   VPMOVZXBW=30 VPMOVZXBD=31 VPMOVZXBQ=32 VPMOVZXWD=33 VPMOVZXWQ=34 VPMOVZXDQ=35
  // =====================================================================
  {
    struct WidenEntry { const char *name; u8 opcode; int src_bytes; u32 kmask; };
    static const WidenEntry widen[] = {
      {"VPMOVSXBW", 0x20, 1, 0x55555555}, {"VPMOVSXBD", 0x21, 1, 0xAAAA}, {"VPMOVSXBQ", 0x22, 1, 0x55},
      {"VPMOVSXWD", 0x23, 2, 0x55555555}, {"VPMOVSXWQ", 0x24, 2, 0xAAAA}, {"VPMOVSXDQ", 0x25, 4, 0x55},
      {"VPMOVZXBW", 0x30, 1, 0x55555555}, {"VPMOVZXBD", 0x31, 1, 0xAAAA}, {"VPMOVZXBQ", 0x32, 1, 0x55},
      {"VPMOVZXWD", 0x33, 2, 0x55555555}, {"VPMOVZXWQ", 0x34, 2, 0xAAAA}, {"VPMOVZXDQ", 0x35, 4, 0x55},
    };

    ArchState s;
    // Source with mix of positive and negative values (for sign-extension tests)
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[1].q)[i] = 0x70 + i;  // wraps to negative in signed
    for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    for (const auto &w : widen) {
      Evex e;
      e.mm = 2; e.pp = 1; e.opcode = w.opcode; e.rm = 1;
      add_evex_rr_tests(tests, cat, w.name, e, s, 0x2, w.kmask);

      // Only the first narrow element fits, even for a two-byte
      // memory operand widened to two qwords.
      add_evex_page_tests(tests, cat, w.name, e, GUEST_MEM_SIZE - w.src_bytes, 1, 2);
    }
  }

  // =====================================================================
  // PACK: VPACKSSWB/VPACKUSWB/VPACKSSDW/VPACKUSDW
  // Per 128-bit lane: pack src1 and src2 with saturation
  // VPACKSSWB: 66 0F 63, WIG    VPACKUSWB: 66 0F 67, WIG
  // VPACKSSDW: 66 0F 6B, W0     VPACKUSDW: 66 0F38 2B, W0
  // =====================================================================
  {
    // VPACKSSWB / VPACKUSWB: word → byte
    ArchState s;
    for (int i = 0; i < 32; i++) s.xmm[1].set<int16_t>(i, -200 + i * 15);
    for (int i = 0; i < 32; i++) s.xmm[2].set<int16_t>(i, 50 + i * 10);
    for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    Evex e; e.mm = 1; e.pp = 1; e.W = false; e.reg = 0; e.vvvv = 1; e.rm = 2;

    e.opcode = 0x63;
    add_evex_rr_tests(tests, cat, "VPACKSSWB", e, s, 0x6, 0xAAAAAAAA);
    e.opcode = 0x67;
    add_evex_rr_tests(tests, cat, "VPACKUSWB", e, s, 0x6, 0xAAAAAAAA);
  }
  {
    // VPACKSSDW: dword → word
    ArchState s;
    for (int i = 0; i < 16; i++) s.xmm[1].set<int32_t>(i, -50000 + i * 8000);
    for (int i = 0; i < 16; i++) s.xmm[2].set<int32_t>(i, 10000 + i * 5000);
    for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    Evex e; e.mm = 1; e.pp = 1; e.W = false; e.reg = 0; e.vvvv = 1; e.rm = 2;
    e.opcode = 0x6B;
    add_evex_rr_tests(tests, cat, "VPACKSSDW", e, s, 0x6, 0x55555555);
  }
  {
    // VPACKUSDW: 66 0F38 2B, W0
    ArchState s;
    for (int i = 0; i < 16; i++) s.xmm[1].set<int32_t>(i, -1000 + i * 5000);
    for (int i = 0; i < 16; i++) s.xmm[2].set<int32_t>(i, 60000 + i * 1000);
    for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    Evex e; e.mm = 2; e.pp = 1; e.W = false; e.reg = 0; e.vvvv = 1; e.rm = 2;
    e.opcode = 0x2B;
    add_evex_rr_tests(tests, cat, "VPACKUSDW", e, s, 0x6, 0x55555555);
  }

  // =====================================================================
  // VPUNPCKL/H: interleave low/high elements
  // VPUNPCKLBW: 66 0F 60   VPUNPCKHBW: 66 0F 68
  // VPUNPCKLWD: 66 0F 61   VPUNPCKHWD: 66 0F 69
  // VPUNPCKLDQ: 66 0F 62   VPUNPCKHDQ: 66 0F 6A
  // VPUNPCKLQDQ: 66 0F 6C  VPUNPCKHQDQ: 66 0F 6D
  // =====================================================================
  {
    ArchState s;
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[1].q)[i] = i;
    for (int i = 0; i < 64; i++) ((u8 *)s.xmm[2].q)[i] = 128 + i;
    for (int i = 0; i < 8; i++) s.xmm[0].q[i] = 0xDEADDEADDEADDEAD;

    struct { const char *name; u8 opcode; bool W; u32 kmask; } unpck[] = {
      {"VPUNPCKLBW",  0x60, false, 0xAAAAAAAA},
      {"VPUNPCKHBW",  0x68, false, 0xAAAAAAAA},
      {"VPUNPCKLWD",  0x61, false, 0x55555555},
      {"VPUNPCKHWD",  0x69, false, 0x55555555},
      {"VPUNPCKLDQ",  0x62, false, 0xAAAA},
      {"VPUNPCKHDQ",  0x6A, false, 0xAAAA},
      {"VPUNPCKLQDQ", 0x6C, true,  0x55},
      {"VPUNPCKHQDQ", 0x6D, true,  0x55},
    };

    for (const auto &u : unpck) {
      Evex e; e.mm = 1; e.pp = 1; e.W = u.W; e.opcode = u.opcode;
      e.reg = 0; e.vvvv = 1; e.rm = 2;
      add_evex_rr_tests(tests, cat, u.name, e, s, 0x6, u.kmask);
    }
  }
}
