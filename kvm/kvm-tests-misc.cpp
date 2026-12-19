#include "kvm-avx-encoder.h"
#include <cpuid.h>

// SDM Vol. 2A pp. 3-157 through 3-162. CMOVcc always reads its source,
// and even a false dword move clears bits 63:32 in 64-bit mode. CMP
// reads both operands without writing either back, including memory.
static void add_compare_tests(std::vector<TestCase> &tests) {
  constexpr u64 a = 0x800000008000807F;
  constexpr u64 b = 0x7FFFFFFFFFFF7FFF;
  std::vector<u8> data(sizeof(b));
  memcpy(data.data(), &b, sizeof(b));

  // SDM Vol. 2A p. 3-159 explicitly mentions IA-32e mode, including a
  // false dword CMOV in a compatibility code segment. Start in 64-bit
  // mode so that the result comparison includes all 64 bits of RAX.
  constexpr u32 target = CODE_ADDR + 9;
  for (bool word : {false, true}) {
    TestCase tc = {word ? "cmove ax,cx false" : "cmove eax,ecx false", "Compare transition",
                   {0x6A, 0x48, 0x68, u8(target), u8(target >> 8), u8(target >> 16),
                    u8(target >> 24), 0x48, 0xCB},  // push 48h; push target; retfq
                   {.rax = a, .rcx = b, .rsp = STACK_TOP, .rflags = initial_flags(FL_ZF, 0)}};
    if (word) tc.code.push_back(0x66);
    tc.code.insert(tc.code.end(), {0x0F, 0x44, 0xC1});
    tests.push_back(std::move(tc));
  }

  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, ArchState init,
                   int fault = -1, bool memory = false) {
      TestCase tc = {std::move(name), compat ? "Compare compatibility" : "Compare long mode",
                     std::move(code), init};
      if (memory) tc.init_data = data;
      tc.compat_mode = compat;
      tc.enable_paging = true;
      tc.expect_fault = fault >= 0;
      tc.expected_vector = fault;
      tests.push_back(std::move(tc));
    };

    for (int bits : {8, 16, 32, 64}) {
      if (compat && bits == 64) continue;
      auto encode = [&](std::initializer_list<u8> bytes, int imm_bytes = 0) {
        std::vector<u8> code;
        if (bits == 16) code.push_back(0x66);
        if (bits == 64) code.push_back(0x48);
        code.insert(code.end(), bytes);
        // Negative whether taken as an imm8, imm16 or imm32.
        constexpr u8 imm[] = {0x80, 0xAB, 0xCD, 0xF0};
        code.insert(code.end(), imm, imm + imm_bytes);
        return code;
      };

      int size = bits == 64 ? 4 : bits / 8;
      bool byte = bits == 8;
      add(std::format("cmp accumulator{} imm{}", bits, size * 8),
          encode({u8(byte ? 0x3C : 0x3D)}, size), {.rax = a});
      for (bool mem : {false, true}) {
        auto rm = std::format("{}{}", mem ? "m" : "r", bits);
        u8 modrm = mem ? 0x07 : 0xC1;  // reg = accumulator, r/m = [(E/R)DI] or (E/R)CX
        ArchState s = mem ? ArchState{.rdi = DATA_ADDR} : ArchState{.rcx = b};
        add(std::format("cmp {} imm{}", rm, size * 8),
            encode({u8(byte ? 0x80 : 0x81), u8(modrm | 0x38)}, size), s, -1, mem);
        if (!byte)
          add("cmp " + rm + " imm8", encode({0x83, u8(modrm | 0x38)}, 1), s, -1, mem);
        s.rax = a;
        add("cmp " + rm + ",acc", encode({u8(byte ? 0x38 : 0x39), modrm}), s, -1, mem);
        add("cmp acc," + rm, encode({u8(byte ? 0x3A : 0x3B), modrm}), s, -1, mem);
      }
      if (byte) continue;

      // Cover every assignment to the flags read by each condition.
      // Set only those bits and let the two fills supply unrelated flags.
      for (unsigned cc = 0; cc < 16; cc++) {
        constexpr const char *names[] = {"o", "no", "b", "ae", "e", "ne", "be", "a",
                                         "s", "ns", "p", "np", "l", "ge", "le", "g"};
        u8 op = 0x40 + cc;
        u64 mask = condition_flags_mask(cc);
        for (u64 flags = mask;; flags = (flags - 1) & mask) {
          auto name = std::format("cmov{} r{} flags={:#x}", names[cc], bits, flags);
          ArchState s = {.rcx = b, .rflags = initial_flags(mask, flags)};
          add(name + " reg", encode({0x0F, op, 0xC1}), s);
          ArchState m = {.rdi = DATA_ADDR, .rflags = s.rflags};
          add(name + " memory", encode({0x0F, op, 0x07}), m, -1, true);
          m.rdi = GUEST_MEM_SIZE - bits / 8 + 1;
          add(name + " crosses page", encode({0x0F, op, 0x07}), m, 14);
          if (!flags) break;
        }
      }
    }

    add("cmp dh,bh", {0x3A, 0xF7}, {.rbx = b, .rdx = a});
    if (compat) {
      add("cmp ah,imm8 alias", {0x82, 0xFC, 0x80}, {.rax = a});
      add("cmp [edi],imm8 alias", {0x82, 0x3F, 0x80}, {.rdi = DATA_ADDR}, -1, true);
    } else {
      add("cmp sil,dil", {0x40, 0x3A, 0xF7}, {.rsi = a, .rdi = b});
      add("cmp 82 /7 in long mode", {0x82, 0xFC, 0x80}, {}, 6);
      constexpr u64 bad = 0x0200000000000000;
      add("cmove eax,[rdi] false #GP", {0x0F, 0x44, 0x07},
          {.rdi = bad, .rflags = initial_flags(FL_ZF, 0)}, 13);
      add("cmove eax,[rbp] false #SS", {0x0F, 0x44, 0x45, 0},
          {.rbp = bad, .rflags = initial_flags(FL_ZF, 0)}, 12);
      add("cmp [rdi],eax #GP", {0x39, 0x07}, {.rax = a, .rdi = bad}, 13);
      add("cmp eax,[rbp] #SS", {0x3B, 0x45, 0}, {.rax = a, .rbp = bad}, 12);
    }
    // A write-intent translation would set W/R in the #PF error code.
    ArchState unmapped = {.rdi = GUEST_MEM_SIZE};
    add("cmp [edi],-1 read fault", {0x83, 0x3F, 0xFF}, unmapped, 14);
    unmapped.rax = a;
    add("cmp [edi],eax read fault", {0x39, 0x07}, unmapped, 14);
    add("cmp eax,[edi] read fault", {0x3B, 0x07}, unmapped, 14);
    add("lock cmp [edi],eax", {0xF0, 0x39, 0x07}, {.rdi = GUEST_MEM_SIZE}, 6);
    add("lock cmp [edi],-1", {0xF0, 0x83, 0x3F, 0xFF}, {.rdi = GUEST_MEM_SIZE}, 6);
    add("lock cmp al,1", {0xF0, 0x3C, 1}, {}, 6);
    add("lock cmove eax,[edi]", {0xF0, 0x0F, 0x44, 0x07}, {.rdi = GUEST_MEM_SIZE}, 6);
  }
}

// SDM Vol. 2A Table 2-31. Without CMPCCXADD, #UD must precede a
// memory fault. The instruction is also invalid in compatibility mode.
static void add_cmpccxadd_tests(std::vector<TestCase> &tests) {
  bool supported = host_has(feature::CMPCCXADD);
  for (bool compat : {false, true}) {
    for (unsigned cc = 0; cc < 16; cc++) {
      for (bool wide : {false, true}) {
        // VEX.128.66.0F38.W0/W1 E0+cc [rdi], (e/r)ax, (e/r)cx
        TestCase tc;
        tc.name = std::format("cmpccxadd cc={:x} m{} mode{}", cc, wide ? 64 : 32,
                              compat ? 32 : 64);
        tc.category = "CMPccXADD";
        tc.code = {0xC4, 0xE2, u8(wide ? 0xF1 : 0x71), u8(0xE0 + cc), 0x07};
        tc.compat_mode = compat;
        tc.enable_paging = true;
        if (compat || !supported) {
          tc.initial.rdi = GUEST_MEM_SIZE;
          tc.expect_fault = true;
          tc.expected_vector = 6;
        } else {
          tc.initial = {.rax = 2, .rcx = 7, .rdi = DATA_ADDR};
          tc.init_data = {1, 0, 0, 0, 0, 0, 0, 0};
        }
        tests.push_back(std::move(tc));
      }
    }
  }
  auto fault = [&](std::string name, std::vector<u8> code, ArchState init, int vector) {
    tests.push_back({.name = "cmpzxadd " + name, .category = "CMPccXADD",
                     .code = std::move(code), .initial = init, .expect_fault = true,
                     .expected_vector = vector, .enable_paging = true});
  };
  fault("register", {0xC4,0xE2,0x71,0xE4,0xC2}, {}, 6);
  fault("L=1", {0xC4,0xE2,0x75,0xE4,0x07}, {.rdi = GUEST_MEM_SIZE}, 6);
  fault("LOCK", {0xF0,0xC4,0xE2,0x71,0xE4,0x07}, {.rdi = GUEST_MEM_SIZE}, 6);
  constexpr u64 nc = 1ULL << 60;
  fault("DS noncanonical", {0xC4,0xE2,0x71,0xE4,0x07}, {.rdi = nc}, supported ? 13 : 6);
  fault("SS noncanonical", {0xC4,0xE2,0x71,0xE4,0x45,0}, {.rbp = nc}, supported ? 12 : 6);
}

// The compare is against the accumulator, even when the source field
// is itself part of the accumulator. A failed memory comparison is
// still a write (SDM Vol. 2A pp. 3-194, 3-196, APM Vol. 3 pp. 167–170).
static void add_cmpxchg_tests(std::vector<TestCase> &tests) {
  constexpr u64 lo = 0xC123456780008081, hi = 0x89ABCDEF12345678;
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, ArchState init,
                   int vector = -1, std::vector<u8> data = {}) {
      tests.push_back({.name = std::format("{} {}", compat ? 32 : 64, name),
                       .category = "CMPXCHG operands", .code = std::move(code),
                       .initial = init, .init_data = std::move(data),
                       .expect_fault = vector >= 0, .expected_vector = vector,
                       .compat_mode = compat, .enable_paging = true});
    };
    for (int bits : {8, 16, 32, 64}) {
      if (compat && bits == 64) continue;
      auto encode = [&](bool memory, bool lock) {
        std::vector<u8> code;
        if (lock) code.push_back(0xF0);
        if (bits == 16) code.push_back(0x66);
        if (bits == 64) code.push_back(0x48);
        // cmpxchg [rdi] or rbx, rcx
        code.insert(code.end(), {0x0F, u8(bits == 8 ? 0xB0 : 0xB1), u8(memory ? 0x0F : 0xCB)});
        return code;
      };
      std::vector<u8> data(8);
      memcpy(data.data(), &lo, 8);
      for (bool equal : {false, true}) {
        // With a dword destination distinguish the two possible
        // zero-extending writes, even when the low halves agree.
        u64 acc = equal ? lo : (1ULL << (bits - 1)) - 1;
        auto name = std::format("cmpxchg{} {}", bits, equal ? "equal" : "unequal");
        add(name + " register", encode(false, false), {.rax = acc, .rbx = lo, .rcx = hi});
        for (bool lock : {false, true})
          add(name + (lock ? " lock memory" : " memory"), encode(true, lock),
              {.rax = acc, .rcx = hi, .rdi = DATA_ADDR}, -1, data);
      }
      add(std::format("lock cmpxchg{} register", bits), encode(false, true), {}, 6);
      add(std::format("cmpxchg{} write fault", bits), encode(true, false),
          {.rax = lo, .rcx = hi, .rdi = GUEST_MEM_SIZE - (bits / 8 - 1)}, 14);
    }

    // Without REX the source fields 4–7 read AH, CH, DH and BH.
    // With REX they read SPL, BPL, SIL and DIL respectively.
    for (u8 r = 4; r <= 7; r++) {
      u8 modrm = 0xC3 | (r << 3);
      ArchState high = {.rax = 0x1201, .rbx = 0x3401};
      if (r == 5) high.rcx = 0x5600;
      if (r == 6) high.rdx = 0x7800;
      add(std::format("cmpxchg bl,high{}", r), {0x0F, 0xB0, modrm}, high);
      if (!compat) {
        ArchState low = {.rax = 1, .rbx = 1};
        if (r == 4) low.rsp = STACK_TOP - 8;
        if (r == 5) low.rbp = 0x41;
        if (r == 6) low.rsi = 0x42;
        if (r == 7) low.rdi = 0x43;
        add(std::format("cmpxchg bl,rex{}", r), {0x40, 0x0F, 0xB0, modrm}, low);
      }
    }

    for (bool wide : {false, true}) {
      if (wide && (compat || !host_has(feature::CX16))) continue;
      std::string op = wide ? "cmpxchg16b" : "cmpxchg8b";
      std::vector<u8> code = {0x0F, 0xC7, 0x0F};
      if (wide) code.insert(code.begin(), 0x48);
      std::vector<u8> data(16);
      memcpy(data.data(), &lo, 8);
      memcpy(data.data() + 8, &hi, 8);
      ArchState init = {.rax = lo, .rbx = 0x012345679ABCDEF0, .rcx = 0xEEDDCCBB99887766,
                        .rdx = wide ? hi : (hi << 32) | (lo >> 32), .rdi = DATA_ADDR};
      for (int mismatch : {0, 1, 2}) {
        ArchState s = init;
        if (mismatch == 1) s.rax ^= 1;
        if (mismatch == 2) s.rdx ^= wide ? 1ULL << 32 : 1;
        auto name = std::format("{} mismatch={}", op, mismatch);
        add(name, code, s, -1, data);
        for (u8 prefix : {0x66, 0xF0}) {
          auto prefixed = code;
          prefixed.insert(prefixed.begin(), prefix);
          add(name + (prefix == 0x66 ? " 66h" : " lock"), prefixed, s, -1, data);
        }
      }
      init.rdi = GUEST_MEM_SIZE;
      add(op + " write fault", code, init, 14);
      init.rdi++;
      add(op + " misaligned unmapped", code, init, wide ? 13 : 14);
      init.rdi = DATA_ADDR + 1;
      add(op + " misaligned", code, init, wide ? 13 : -1, data);
      code.back() = 0xCF;
      add(op + " register", code, {}, 6);
    }
  }
}

// CRC32 uses an ordinary GPR and memory operand even with legacy
// SIMD state disabled. Each source width must read exactly its bytes.
static void add_crc32_operands(std::vector<TestCase> &tests) {
  constexpr u64 acc = 0xA58EC734DEADBEEF;
  constexpr u64 src = 0x7F01FB3856329880;
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, ArchState s, int fault = -1) {
      tests.push_back({.name = std::format("{} mode={}", name, compat ? 32 : 64),
                       .category = "CRC32 operands", .code = std::move(code), .initial = s,
                       .expect_fault = fault >= 0, .expected_vector = fault,
                       .compat_mode = compat, .enable_paging = true});
    };
    for (int width : {8, 16, 32, 64}) {
      for (bool rex_w : {false, true}) {
        if (rex_w && compat) continue;
        if (width != 8 && rex_w != (width == 64)) continue;
        auto name = std::format("crc32 r{},rm{} ", rex_w ? 64 : 32, width);
        std::vector<u8> code{0xF2};
        if (width == 16) code.push_back(0x66);
        if (rex_w) code.push_back(0x48);
        code.insert(code.end(), {0x0F, 0x38, u8(width == 8 ? 0xF0 : 0xF1), 0xC1});
        add(name + "reg", code, {.rax = acc, .rcx = src});
        code.back() = 0xC0;
        add(name + "overlap", code, {.rax = acc});

        code.back() = 0x07;
        add(name + "data", code, {.rax = acc, .rdi = DATA_ADDR + 1});
        tests.back().init_data = {0, 0x80, 0x98, 0x32, 0x56, 0x38, 0xFB, 0x01, 0x7F};
        const u64 end = GUEST_MEM_SIZE - width / 8;
        add(name + "last bytes", code, {.rax = acc, .rdi = end});
        add(name + "last byte missing", code, {.rax = acc, .rdi = end + 1}, 14);
        code.insert(code.begin(), 0xF0);
        add(name + "lock before memory", code, {.rdi = GUEST_MEM_SIZE}, 6);
      }
    }
    // With no REX the high bytes are available. The same ModR/M
    // fields select low bytes of different source registers with REX.
    add("crc32 eax,ah", {0xF2, 0x0F, 0x38, 0xF0, 0xC4}, {.rax = acc});
    add("crc32 eax,bh", {0xF2, 0x0F, 0x38, 0xF0, 0xC7}, {.rax = acc, .rbx = src});
    if (!compat) {
      add("crc32 eax,dil", {0xF2, 0x40, 0x0F, 0x38, 0xF0, 0xC7}, {.rax = acc, .rdi = src});
      add("crc32 r8,r9b", {0xF2, 0x4D, 0x0F, 0x38, 0xF0, 0xC1}, {.r8 = acc, .r9 = src});
      constexpr u64 bad = 0x0100000000000000;
      add("crc32 eax,ds:[rdi]", {0xF2, 0x0F, 0x38, 0xF1, 0x07}, {.rax = acc, .rdi = bad}, 13);
      add("crc32 eax,ss:[rbp]", {0xF2, 0x0F, 0x38, 0xF1, 0x45, 0}, {.rax = acc, .rbp = bad}, 12);
    }
    add("crc32 eax,ecx OSFXSR=0", {0xF2, 0x0F, 0x38, 0xF1, 0xC1}, {.rax = acc, .rcx = src});
    tests.back().cr4_override = guest_cr4() & ~CR4_OSFXSR;
  }
}

static void add_cmps_tests(std::vector<TestCase> &tests) {
  const std::string category = "CMPS operands";
  for (bool compat : {false, true}) {
    for (int bytes : {1, 2, 4, 8}) {
      if (compat && bytes == 8) continue;
      for (u8 prefix : {0, 0xF2, 0xF3}) {
        for (bool down : {false, true}) {
          TestCase t;
          t.category = category;
          t.name = std::format("{} {:02x} cmps{} DF={}", compat ? 32 : 64,
                               prefix, 8 * bytes, down);
          t.compat_mode = compat;
          if (prefix) {
            t.code.push_back(prefix);
            t.initial.rcx = 3;
          }
          if (bytes == 2) t.code.push_back(0x66);
          if (bytes == 8) t.code.push_back(0x48);
          t.code.push_back(bytes == 1 ? 0xA6 : 0xA7);
          int start = down ? 2 * bytes : 0;
          if (down) t.initial.rflags |= FL_DF;
          t.initial.rsi = DATA_ADDR + start;
          t.initial.rdi = DATA_ADDR + 32 + start;
          // REPE sees equal, then unequal. REPNE sees the reverse.
          // Subtract one from the most negative signed value, with
          // the differing sign bit at the selected width.
          t.init_data.resize(64);
          int unequal = prefix == 0xF3 ? bytes : start;
          t.init_data[unequal + bytes - 1] = 0x80;
          t.init_data[32 + unequal] = 1;
          tests.push_back(std::move(t));
        }
      }
    }
    tests.push_back({.name = std::format("{} lock cmpsb", compat ? 32 : 64),
                     .category = category, .code = {0xF0, 0xA6}, .expect_fault = true,
                     .expected_vector = 6, .compat_mode = compat});
  }
  // WRFSBASE RBX changes only the SI source. Both addresses would
  // read equal bytes if the override affected neither or both.
  if (host_has(feature::FSGSBASE))
    tests.push_back({.name = "FS cmpsb", .category = category,
                     .code = {0xF3, 0x48, 0x0F, 0xAE, 0xD3, 0x64, 0xA6},
                     .initial = {.rbx = 1, .rsi = DATA_ADDR, .rdi = DATA_ADDR},
                     .init_data = {0x7F, 0x80}});
  // With a 16-bit address size CX is zero even though ECX is nonzero.
  tests.push_back({.name = "compat addr16 repe cmpsw zero", .category = category,
                   .code = {0x67, 0x66, 0xF3, 0xA7},
                   .initial = {.rcx = 0x10000, .rsi = 0x12340100, .rdi = 0x56780200},
                   .compat_mode = true, .enable_paging = true});
}

// Faults after a successful REPE/REPNE comparison leave the indices
// and count at the failing iteration. Compare the entire saved flags
// image and CR2 as well, including when both operands fault.
static void add_string_fault_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) {
    for (int bytes : {1, 2, 4, 8}) {
      if (compat && bytes == 8) continue;
      for (u8 repeat : {0, 0xF2, 0xF3}) {
        auto fault = [&](std::string name, ArchState s, bool scas = false) {
          TestCase t;
          t.name = std::format("{} {:02x} {}{} {}", compat ? 32 : 64, repeat,
                               scas ? "scas" : "cmps", 8 * bytes, name);
          t.category = "String comparison faults";
          if (repeat) {
            t.code.push_back(repeat);
            s.rcx = 3;
          }
          if (bytes == 2) t.code.push_back(0x66);
          if (bytes == 8) t.code.push_back(0x48);
          t.code.push_back(u8((scas ? 0xAE : 0xA6) + (bytes != 1)));
          t.initial = s;
          t.compat_mode = compat;
          t.enable_paging = true;
          t.expect_fault = true;
          t.expected_vector = 14;
          // The end of guest memory is zero. For REPNE choose a
          // different value on the other side so the loop continues.
          t.init_data.resize(bytes, repeat == 0xF2 ? 0x80 : 0);
          tests.push_back(std::move(t));
        };
        fault("two unmapped pages", {.rsi = GUEST_MEM_SIZE, .rdi = GUEST_MEM_SIZE + 8192});
        if (repeat) {
          fault("second source faults", {.rsi = DATA_ADDR, .rdi = GUEST_MEM_SIZE - bytes});
          fault("first source faults", {.rsi = GUEST_MEM_SIZE - bytes, .rdi = DATA_ADDR});
          fault("second scan faults", {.rax = u64(repeat == 0xF2), .rdi = GUEST_MEM_SIZE - bytes}, true);
        }
      }
    }
  }
}

// A first-iteration fault distinguishes clearing the upper halves
// before the loop from clearing them on a successful iteration.
static void add_rep_addr32_fault_tests(std::vector<TestCase> &tests) {
  constexpr u64 src = 0x2345678900000000, dst = 0x3456789A00000000;
  for (u8 prefix : {0xF2, 0xF3}) {
    for (u8 op : {0xA4, 0xA6, 0xAA, 0xAC, 0xAE, 0x6C, 0x6E}) {
      TestCase t;
      t.category = "REP addr32 first fault";
      t.name = std::format("67 {:02x} {:02x} #PF", prefix, op);
      t.code = {0x67, prefix, op};
      t.initial.rcx = 0x1234567800000001;
      switch (op) {
      case 0xA4: // MOVSB
      case 0xA6: // CMPSB
        t.initial.rsi = src | DATA_ADDR;
        t.initial.rdi = dst | GUEST_MEM_SIZE;
        break;
      case 0xAA: // STOSB
      case 0xAE: // SCASB
        t.initial.rax = 1;
        t.initial.rdi = dst | GUEST_MEM_SIZE;
        break;
      case 0xAC: // LODSB
        t.initial.rsi = src | GUEST_MEM_SIZE;
        break;
      case 0x6C: // INSB
        t.initial.rdx = 0x80;
        t.initial.rdi = dst | GUEST_MEM_SIZE;
        break;
      case 0x6E: // OUTSB
        t.initial.rdx = 0x80;
        t.initial.rsi = src | GUEST_MEM_SIZE;
        break;
      }
      t.enable_paging = true;
      t.expect_fault = true;
      t.expected_vector = 14;
      tests.push_back(std::move(t));
    }
  }
}

// Intel SDM Vol. 2A pp. 3-455, 3-464 and APM Vol. 3 pp. 188, 192.
// Check immediate zero extension, DX truncation, accumulator merging,
// index direction and the complete I/O log in both execution modes.
static void add_port_input_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, ArchState init, int vector = -1) {
      tests.push_back({.name = std::format("{} {}", compat ? 32 : 64, name),
                       .category = "Port input", .code = std::move(code),
                       .initial = init, .expect_fault = vector >= 0, .expected_vector = vector,
                       .compat_mode = compat, .enable_paging = true});
    };
    constexpr u64 dx = 0xABCDEF012345FF80;
    for (int bytes : {1, 2, 4}) {
      std::vector<u8> imm, reg, str;
      if (bytes == 2) {
        imm.push_back(0x66);
        reg.push_back(0x66);
        str.push_back(0x66);
      }
      imm.insert(imm.end(), {u8(bytes == 1 ? 0xE4 : 0xE5), 0xFF});
      reg.push_back(bytes == 1 ? 0xEC : 0xED);
      str.push_back(bytes == 1 ? 0x6C : 0x6D);
      add(std::format("in{} imm8", 8 * bytes), imm, {});
      add(std::format("in{} dx", 8 * bytes), reg, {.rdx = dx});
      add(std::format("ins{} dx", 8 * bytes), str, {.rdx = dx, .rdi = DATA_ADDR});
      add(std::format("ins{} write fault", 8 * bytes), str, {.rdx = dx, .rdi = GUEST_MEM_SIZE}, 14);

      str.insert(str.begin(), 0xF3);
      for (bool down : {false, true}) {
        ArchState init = {.rcx = 5, .rdx = dx, .rdi = DATA_ADDR + 32};
        if (down) init.rflags |= FL_DF;
        add(std::format("rep ins{} DF={}", 8 * bytes, down), str, init);
      }
      // At offset zero with DF set the KVM read-ahead buffer
      // requests one element. See docs/review-io.md for other offsets.
      add(std::format("rep ins{} descending write fault", 8 * bytes), str,
          {.rcx = 7, .rdx = dx, .rdi = GUEST_MEM_SIZE, .rflags = initial_flags() | FL_DF}, 14);
    }
    add("lock in al,imm8", {0xF0, 0xE4, 0xFF}, {}, 6);
    add("lock in eax,dx", {0xF0, 0xED}, {}, 6);
    add("lock insw", {0xF0, 0x66, 0x6D}, {}, 6);
    if (compat) {
      add("addr16 rep insb zero CX", {0x67, 0xF3, 0x6C},
          {.rcx = 0x10000, .rdx = dx, .rdi = 0x10001});
    } else {
      add("rex.w in eax,imm8", {0x48, 0xE5, 0xFF}, {});
      add("addr32 rep insw", {0x67, 0xF3, 0x66, 0x6D},
          {.rcx = 0x100000005, .rdx = dx, .rdi = 0x200000000 | DATA_ADDR});
      add("ss insb noncanonical", {0x36, 0x6C}, {.rdx = dx, .rdi = 0x0100000000000000}, 13);
      if (host_has(feature::FSGSBASE))
        add("insb ignores FS", {0xF3, 0x48, 0x0F, 0xAE, 0xD3, 0x64, 0x6C},
            {.rbx = GUEST_MEM_SIZE, .rdx = dx, .rdi = DATA_ADDR});
    }
  }
}

// SDM Vol. 2B p. 4-160 and APM Vol. 3 p. 272. Even o32 90 preserves
// the high half of RAX. A memory NOP consumes all addressing bytes
// without checking the address.
static void add_nop_forms(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, int vector = -1) {
      tests.push_back({.name = std::format("{} {}", compat ? 32 : 64, name),
                       .category = "NOP forms", .code = std::move(code),
                       .initial = {.rax = 0xFEDCBA9876543210, .rdi = GUEST_MEM_SIZE,
                                   .r8 = 0x0123456789ABCDEF},
                       .expect_fault = vector >= 0, .expected_vector = vector,
                       .compat_mode = compat, .enable_paging = true});
    };
    for (int bits : {16, 32, 64}) {
      if (compat && bits == 64) continue;
      auto emit = [&](const char *name, std::vector<u8> code) {
        if (bits == 16) code.insert(code.begin(), 0x66);
        if (bits == 64) code.insert(code.begin(), 0x48);
        add(std::format("nop{} {}", bits, name), code);
      };
      emit("short", {0x90});
      emit("register", {0x0F, 0x1F, 0xC0});
      emit("unmapped", {0x0F, 0x1F, 0x07});
      emit("SIB disp32", {0x0F, 0x1F, 0x84, 0, 0x0F, 0x0B, 0xCC, 0xCC});
    }
    add("nop disp8", {0x0F, 0x1F, 0x47, 0xCC});
    add("lock nop", {0xF0, 0x90}, 6);
    add("lock nop memory", {0xF0, 0x0F, 0x1F, 0x07}, 6);
    if (!compat) {
      add("nop noncanonical", {0x0F, 0x1F, 0x00});
      add("rex.b xchg r8d,eax", {0x41, 0x90});
      add("rex.wb xchg r8,rax", {0x49, 0x90});
    }
  }
}

// SDM Vol. 2B pp. 4-171–176. A source fault prevents an OUTS port
// write. After earlier successful iterations both the log and the
// restart state must reflect exactly those iterations.
static void add_port_output_tests(std::vector<TestCase> &tests) {
  std::vector<u8> src(64);
  for (int i = 0; i < src.size(); ++i) src[i] = 0xBD ^ (i * 17);
  constexpr u64 dx = 0xABCDEF012345FF80;
  constexpr u64 value = 0x1234567889ABCDEF;
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, ArchState init, int vector = -1) {
      tests.push_back({.name = std::format("{} {}", compat ? 32 : 64, name),
                       .category = "Port output", .code = std::move(code),
                       .initial = init, .init_data = src,
                       .expect_fault = vector >= 0, .expected_vector = vector,
                       .compat_mode = compat, .enable_paging = true});
    };
    for (int bytes : {1, 2, 4}) {
      auto encode = [&](u8 op) {
        std::vector<u8> code;
        if (bytes == 2) code.push_back(0x66);
        code.push_back(op + (bytes != 1));
        return code;
      };
      auto imm = encode(0xE6);
      imm.push_back(0xFF);
      add(std::format("out{} imm8", 8 * bytes), imm, {.rax = value, .rdx = dx});
      add(std::format("out{} dx", 8 * bytes), encode(0xEE), {.rax = value, .rdx = dx});
      auto str = encode(0x6E);
      add(std::format("outs{}", 8 * bytes), str, {.rdx = dx, .rsi = DATA_ADDR + 1});
      add(std::format("outs{} read fault", 8 * bytes), str, {.rdx = dx, .rsi = GUEST_MEM_SIZE}, 14);
      str.insert(str.begin(), 0xF3);
      for (bool down : {false, true}) {
        ArchState init = {.rcx = 5, .rdx = dx, .rsi = DATA_ADDR + 32};
        if (down) init.rflags |= FL_DF;
        add(std::format("rep outs{} DF={}", 8 * bytes, down), str, init);
      }
      add(std::format("rep outs{} third read fault", 8 * bytes), str,
          {.rcx = 5, .rdx = dx, .rsi = GUEST_MEM_SIZE - 2 * bytes}, 14);
    }
    add("lock out imm8,al", {0xF0, 0xE6, 0xFF}, {}, 6);
    add("lock out dx,eax", {0xF0, 0xEF}, {}, 6);
    add("lock outsw", {0xF0, 0x66, 0x6F}, {}, 6);
    if (compat) {
      add("addr16 rep outsb zero CX", {0x67, 0xF3, 0x6E},
          {.rcx = 0x10000, .rdx = dx, .rsi = 0x10001});
    } else {
      add("rex.w out imm8,eax", {0x48, 0xE7, 0xFF}, {.rax = value});
      add("rex.w out dx,eax", {0x48, 0xEF}, {.rax = value, .rdx = dx});
      add("rex.w outsd", {0x48, 0x6F}, {.rdx = dx, .rsi = DATA_ADDR});
      add("addr32 rep outsw", {0x67, 0xF3, 0x66, 0x6F},
          {.rcx = 0x100000005, .rdx = dx, .rsi = 0x200000000 | DATA_ADDR});
      constexpr u64 bad = 0x0100000000000000;
      add("outsb noncanonical", {0x6E}, {.rdx = dx, .rsi = bad}, 13);
      // KVM emulates string I/O with the last segment override,
      // even for prefixes ignored by ordinary 64-bit loads.
      add("ss outsb noncanonical", {0x36, 0x6E}, {.rdx = dx, .rsi = bad}, 12);
      add("ss lodsb noncanonical", {0x36, 0xAC}, {.rsi = bad}, 13);
      if (host_has(feature::FSGSBASE)) {
        for (u8 op : {0x6E, 0x6F, 0xAC, 0xAD}) {
          add(std::format("FS CS {:02x}", op), {0xF3,0x48,0x0F,0xAE,0xD3, 0x64,0x2E,op},
              {.rbx = DATA_ADDR, .rdx = dx, .rsi = 3}, op < 0xAC ? 14 : -1);
          add(std::format("CS FS {:02x}", op), {0xF3,0x48,0x0F,0xAE,0xD3, 0x2E,0x64,op},
              {.rbx = DATA_ADDR, .rdx = dx, .rsi = 3});
        }
      }
      if (host_has(feature::FSGSBASE))
        add("outsd from fs:[rsi]", {0xF3, 0x48, 0x0F, 0xAE, 0xD3, 0x64, 0x6F},
            {.rbx = DATA_ADDR, .rdx = dx, .rsi = 3});
    }
  }
}

static void add_simd_load_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) {
    auto emit = [&](TestCase tc, int fault = -1) {
      tc.compat_mode = compat;
      tc.name = std::format("{} {}", compat ? 32 : 64, tc.name);
      tc.expect_fault = fault >= 0;
      tc.expected_vector = fault;
      tests.push_back(std::move(tc));
    };

    // The destination of LDDQU is write-only. Both VEX widths
    // clear the upper bits, while legacy SSE preserves them.
    auto load = [&](std::string name, std::vector<u8> code, int bytes, bool vex) {
      TestCase tc{name + " split line", "SIMD loads", code};
      tc.initial.rdi = DATA_ADDR + 63;
      tc.init_data.resize(63 + bytes);
      for (int i = 0; i < bytes; i++) tc.init_data[63 + i] = 0xA5 ^ i;
      if (bytes == 4) {
        u32 mask = host_mxcsr_mask();
        if (!mask) mask = 0xFFBF;
        memcpy(tc.init_data.data() + 63, &mask, 4);
        emit(tc);
        tc.name = name + " reserved bit 31";
        tc.init_data.back() |= 0x80;
        emit(tc, 13);
      } else {
        emit(tc);
      }
      tc.init_data.clear();
      tc.enable_paging = true;
      tc.initial.rdi = GUEST_MEM_SIZE - bytes;
      tc.name = name + " at page end";
      emit(tc);
      tc.initial.rdi++;
      tc.name = name + " crosses page";
      emit(tc, 14);
      tc.name = name + " LOCK before page fault";
      tc.code.insert(tc.code.begin(), 0xF0);
      emit(tc, 6);
      if (vex) {
        tc.name = name + " bad vvvv before page fault";
        tc.code = code;
        tc.code[code.size() - 3] ^= 8;
        emit(tc, 6);
      }
      tc = {name + " register source", "SIMD loads", code};
      tc.code.back() |= 0xC0;
      emit(tc, 6);
    };
    if (host_has(feature::SSE3))
      load("lddqu", {0xF2, 0x0F, 0xF0, 0x07}, 16, false);
    if (host_has(feature::AVX)) {
      load("vlddqu xmm", {0xC5, 0xFB, 0xF0, 0x07}, 16, true);
      load("vlddqu ymm W=1", {0xC4, 0xE1, 0xFF, 0xF0, 0x07}, 32, true);
    }

    for (bool vex : {false, true}) {
      if (vex && !host_has(feature::AVX)) continue;
      std::string name = vex ? "vldmxcsr W=1" : "ldmxcsr";
      auto code = vex ? std::vector<u8>{0xC4, 0xE1, 0xF8, 0xAE, 0x17}
                      : std::vector<u8>{0x0F, 0xAE, 0x17};
      load(name, code, 4, vex);

      // A sticky ZE with ZM clear never traps by itself. A later
      // divide by zero must trap even with ZE already set.
      TestCase tc{name + " load sticky ZE", "SIMD loads", code, {.rdi = DATA_ADDR}};
      tc.init_data = {0x84, 0x1D, 0, 0};
      emit(tc);
      tc.initial.xmm[0].set<float>(0, 1);
      tc.code.insert(tc.code.end(), {0xF3, 0x0F, 0x58, 0xC0}); // addss xmm0,xmm0
      tc.name = name + " then exact addss";
      emit(tc);
      tc.initial.xmm[1].set<float>(0, 0);
      tc.name = name + " then divss by zero";
      tc.code.insert(tc.code.end(), {0xF3, 0x0F, 0x5E, 0xC1});
      emit(tc, 19);
      if (host_has_avx512()) {
        // The LDMXCSR description mentions only XMM and YMM.
        tc.name = name + " then vdivps zmm by zero";
        tc.code = code;
        tc.code.insert(tc.code.end(), {0x62, 0xF1, 0x74, 0x48, 0x5E, 0xC2});
        tc.initial = {.rdi = DATA_ADDR};
        for (int i = 0; i < 16; i++) {
          tc.initial.xmm[1].set<float>(i, 1);
          tc.initial.xmm[2].set<float>(i, i == 15 ? 0 : 1);
        }
        emit(tc, 19);
      }
    }

    // Exercise the disabled-feature paths on both hosts, including
    // the one without AMX. The ordinary guest has XCR0[18:17] clear.
    TestCase cfg{"ldtilecfg disabled", "SIMD loads", {0xC4, 0xE2, 0x78, 0x49, 0x07}};
    cfg.initial.rdi = GUEST_MEM_SIZE;
    cfg.enable_paging = true;
    emit(cfg, 6);
    emit({"loadiwkey KL disabled", "SIMD loads", {0xF3, 0x0F, 0x38, 0xDC, 0xCA}}, 6);

    for (int group = 5; group <= 7; group++) {
      const char *name = group == 5 ? "lfence" : group == 6 ? "mfence" : "sfence";
      for (int rm = 0; rm < 8; rm++) {
        u8 modrm = 0xC0 | group << 3 | rm;
        auto label = std::format("{} rm={}", name, rm);
        if (compat || rm) emit({label, "Fence aliases", {0x0F, 0xAE, modrm}});
        if (rm == 0 || rm == 7)
          emit({"LOCK " + label, "Fence aliases", {0xF0, 0x0F, 0xAE, modrm}}, 6);
      }
    }
  }
}

// These NP encodings read and overwrite the first XMM operand. Check
// source aliasing, reserved prefixes, and the complete m128 access.
static void add_sha_operand_tests(std::vector<TestCase> &tests) {
  if (!host_has(feature::SHA)) return;
  struct Op { const char *name; u8 map; u8 opcode; };
  constexpr Op ops[] = {
    {"sha1msg1", 0x38, 0xC9}, {"sha1msg2", 0x38, 0xCA}, {"sha1nexte", 0x38, 0xC8},
    {"sha1rnds4", 0x3A, 0xCC}, {"sha256msg1", 0x38, 0xCC}, {"sha256msg2", 0x38, 0xCD},
    {"sha256rnds2", 0x38, 0xCB},
  };
  for (auto [name, map, op] : ops) {
    for (bool compat : {false, true}) {
      auto add = [&](std::string label, u8 rm, int fault = -1, u8 prefix = 0) -> TestCase & {
        TestCase t;
        t.category = "SHA operands";
        t.name = std::format("{} {} {}", compat ? 32 : 64, name, label);
        t.compat_mode = compat;
        t.enable_paging = true;
        t.expect_fault = fault >= 0;
        t.expected_vector = fault;
        if (prefix) t.code.push_back(prefix);
        t.code.insert(t.code.end(), {0x0F, map, op, rm});
        if (map == 0x3A) t.code.push_back(0xFE);
        bool mem = rm < 0xC0;
        if (mem) t.initial.rdi = DATA_ADDR;
        if (fault != 6 && fault != 7) {
          auto init = [&](int reg, ZmmVal value) {
            memcpy(t.initial.xmm[reg].q, value.q, 16);
          };
          auto b = xmm_from_u32(0x80000000, 0xFE12AB34, 0x13579BDF, 0xCA20F315);
          int dst = ((rm >> 3) & 7) + (prefix == 0x4D ? 8 : 0);
          int src = (rm & 7) + (prefix == 0x4D ? 8 : 0);
          init(dst, xmm_from_u32(0xFFFFFFFF, 0x789ABC01, 0xAA5580FE, 0x70010001));
          if (mem) {
            t.init_data.resize(16);
            memcpy(t.init_data.data(), b.q, 16);
          } else if (dst != src) init(src, b);
          if (op == 0xCB && dst != 0 && (mem || src != 0))
            init(0, xmm_from_u32(0x4812CDEF, 0x99AA55EE, 0x7FCC0012, 0xFF808020));
        }
        return tests.emplace_back(std::move(t));
      };
      if (map == 0x3A) {
        // Only imm8[1:0] select the operation.
        for (int imm = 0; imm < 256; imm++)
          add(std::format("imm={:#04x}", imm), 0xCA).code.back() = imm;
      } else add("xmm1,xmm2", 0xCA);
      add("xmm1,xmm1", 0xC9);
      if (!compat) add("REX.WRB xmm9,xmm10", 0xCA, -1, 0x4D);
      if (op == 0xCB) {
        add("xmm1,xmm0", 0xC8);
        add("xmm0,xmm0", 0xC0);
        add("xmm0,[rdi]", 0x07);
      }
      add("aligned", 0x0F);
      add("page end", 0x0F).initial.rdi = GUEST_MEM_SIZE - 16;
      add("unmapped", 0x0F, 14).initial.rdi = GUEST_MEM_SIZE;
      add("misaligned", 0x0F, amd_host() ? -1 : 13).initial.rdi++;
      add("cross page", 0x0F, amd_host() ? 14 : 13).initial.rdi = GUEST_MEM_SIZE - 15;
      if (host_mxcsr_mask() & (1u << 17)) {
        auto &t = add("misaligned MM=1", 0x0F);
        t.initial.rdi++;
        t.initial.mxcsr |= 1u << 17;
      }
      for (u8 prefix : {0x66, 0xF2, 0xF3, 0xF0})
        add(std::format("prefix={:02x}", prefix), 0x0F, 6, prefix).initial.rdi = GUEST_MEM_SIZE;
      auto &os = add("OSFXSR clear", 0x0F, 6);
      os.initial.rdi = GUEST_MEM_SIZE;
      os.cr4_override = guest_cr4() & ~CR4_OSFXSR;
      if (!compat) {
        for (u8 bits : {4, 8}) {
          auto &t = add(bits == 4 ? "EM" : "TS", 0x0F, bits == 4 ? 6 : 7);
          t.initial.rdi = GUEST_MEM_SIZE;
          t.initial.r11 = 0x80000011 | bits;
          // MOV to CR0 leaves arithmetic flags undefined. Establish a
          // known state with CMP before testing the faulting instruction.
          t.code.insert(t.code.begin(), {0x41, 0x0F, 0x22, 0xC3,  // mov cr0,r11
                                         0x45, 0x39, 0xDB});      // cmp r11d,r11d
        }
      }
    }
  }
}

void add_misc_instruction_tests(std::vector<TestCase> &tests) {
  add_sha_operand_tests(tests);
  add_compare_tests(tests);
  add_simd_load_tests(tests);
  add_cmpccxadd_tests(tests);
  add_cmpxchg_tests(tests);
  add_cmps_tests(tests);
  add_string_fault_tests(tests);
  add_rep_addr32_fault_tests(tests);
  add_port_input_tests(tests);
  add_port_output_tests(tests);
  add_nop_forms(tests);
  // Plain MWAIT at CPL 0 has a KVM compatibility quirk. LOCK still faults.
  for (bool compat : {false, true})
    tests.push_back({.name = compat ? "32 lock mwait" : "64 lock mwait",
                     .category = "MWAIT", .code = {0xF0, 0x0F, 0x01, 0xC9},
                     .initial = {.rax = 0, .rcx = 0},
                     .expect_fault = true, .expected_vector = 6, .compat_mode = compat});
  std::string cat;

  auto add = [&](const std::string &name, std::vector<u8> code, ArchState init,
                 u64 mask = FL_ALL) {
    tests.push_back({name, cat, std::move(code), init, mask});
  };

  auto add_mem = [&](const std::string &name, std::vector<u8> code, ArchState init,
                     u64 mask, std::vector<u8> data, size_t cmp_len) {
    tests.push_back({name, cat, std::move(code), init, mask, 0, false, std::move(data), cmp_len});
  };

  auto add_xmm = [&](const std::string &name, std::vector<u8> code, ArchState init,
                      u32 xmm_cmp) {
    tests.push_back({name, cat, std::move(code), init, FL_ALL, xmm_cmp, false});
  };

  // =====================================================================
  // 26. SSE4.2 instructions
  // =====================================================================
  cat = "SSE4.2";

  if (host_has(feature::SSE4_2)) {
    ArchState s;
    s.xmm[0] = xmm_from_u64(0x0102030405060708, 0x090A0B0C0D0E0F10);
    s.xmm[1] = xmm_from_u64(0x0001020304050607, 0x08090A0B0C0D0E0F);

    // PCMPGTQ XMM0, XMM1: 66 0F 38 37 C1
    add_xmm("pcmpgtq xmm0,xmm1", {0x66, 0x0F, 0x38, 0x37, 0xC1}, s, 0x3);
  }

  // PCMPISTRI — implicit-length string compare
  if (host_has(feature::SSE4_2)) {
    ArchState s;
    // "Hello\0\0..." in xmm0
    s.xmm[0] = xmm_from_u64(0x0000006F6C6C6548, 0);
    // "Hello\0\0..." in xmm1
    s.xmm[1] = xmm_from_u64(0x0000006F6C6C6548, 0);

    // PCMPISTRI XMM0, XMM1, 0x08 (equal each, unsigned byte): 66 0F 3A 63 C1 08
    // Result in ECX (index of first mismatch/match)
    tests.push_back({"pcmpistri eq", cat, {0x66, 0x0F, 0x3A, 0x63, 0xC1, 0x08},
                      s, FL_ALL, 0x0, false});

    // Different strings
    s.xmm[1] = xmm_from_u64(0x0000006F6C6C6549, 0);  // "Iello\0..."
    tests.push_back({"pcmpistri ne", cat, {0x66, 0x0F, 0x3A, 0x63, 0xC1, 0x08},
                      s, FL_ALL, 0x0, false});
  }

  // PCMPISTRM — implicit-length string compare, result in XMM0
  if (host_has(feature::SSE4_2)) {
    ArchState s;
    s.xmm[0] = xmm_from_u64(0x0000006F6C6C6548, 0);
    s.xmm[1] = xmm_from_u64(0x0000006F6C6C6548, 0);

    // PCMPISTRM XMM0, XMM1, 0x08 (equal each): 66 0F 3A 62 C1 08
    add_xmm("pcmpistrm eq", {0x66, 0x0F, 0x3A, 0x62, 0xC1, 0x08}, s, 0x1);
  }

  // PCMPESTRI — explicit-length string compare (length in EAX/EDX)
  if (host_has(feature::SSE4_2)) {
    ArchState s;
    s.rax = 5;  // length of string in xmm0
    s.rdx = 5;  // length of string in xmm1
    s.xmm[0] = xmm_from_u64(0x0000006F6C6C6548, 0);
    s.xmm[1] = xmm_from_u64(0x0000006F6C6C6548, 0);

    // PCMPESTRI XMM0, XMM1, 0x08: 66 0F 3A 61 C1 08
    tests.push_back({"pcmpestri eq", cat, {0x66, 0x0F, 0x3A, 0x61, 0xC1, 0x08},
                      s, FL_ALL, 0x0, false});
  }

  // PCMPESTRM — explicit-length, result in XMM0
  if (host_has(feature::SSE4_2)) {
    ArchState s;
    s.rax = 5;
    s.rdx = 5;
    s.xmm[0] = xmm_from_u64(0x0000006F6C6C6548, 0);
    s.xmm[1] = xmm_from_u64(0x0000006F6C6C6548, 0);

    // PCMPESTRM XMM0, XMM1, 0x08: 66 0F 3A 60 C1 08
    add_xmm("pcmpestrm eq", {0x66, 0x0F, 0x3A, 0x60, 0xC1, 0x08}, s, 0x1);
  }

  // CRC32
  if (host_has(feature::SSE4_2)) {
    ArchState s;
    add_crc32_operands(tests);
    s.rax = 0;         // initial CRC
    s.rcx = 0x12345678;

    // CRC32 EAX, CL: F2 0F 38 F0 C1 (8-bit operand)
    tests.push_back({"crc32 eax,cl", cat, {0xF2, 0x0F, 0x38, 0xF0, 0xC1},
                      s, FL_ALL, 0x0, false});
    // CRC32 EAX, ECX: F2 0F 38 F1 C1 (32-bit operand)
    tests.push_back({"crc32 eax,ecx", cat, {0xF2, 0x0F, 0x38, 0xF1, 0xC1},
                      s, FL_ALL, 0x0, false});
  }

  // =====================================================================
  // 27. AES-NI & PCLMUL
  // =====================================================================
  cat = "AES";

  if (host_has(feature::AESNI)) {
    ArchState s;
    s.xmm[0] = xmm_from_u64(0x0102030405060708, 0x090A0B0C0D0E0F10);
    s.xmm[1] = xmm_from_u64(0x1112131415161718, 0x191A1B1C1D1E1F20);

    // AESENC XMM0, XMM1: 66 0F 38 DC C1
    add_xmm("aesenc xmm0,xmm1", {0x66, 0x0F, 0x38, 0xDC, 0xC1}, s, 0x3);
    // AESENCLAST XMM0, XMM1: 66 0F 38 DD C1
    add_xmm("aesenclast xmm0,xmm1", {0x66, 0x0F, 0x38, 0xDD, 0xC1}, s, 0x3);
    // AESDEC XMM0, XMM1: 66 0F 38 DE C1
    add_xmm("aesdec xmm0,xmm1", {0x66, 0x0F, 0x38, 0xDE, 0xC1}, s, 0x3);
    // AESDECLAST XMM0, XMM1: 66 0F 38 DF C1
    add_xmm("aesdeclast xmm0,xmm1", {0x66, 0x0F, 0x38, 0xDF, 0xC1}, s, 0x3);
    // AESIMC XMM1, XMM0: 66 0F 38 DB C8
    add_xmm("aesimc xmm1,xmm0", {0x66, 0x0F, 0x38, 0xDB, 0xC8}, with_vector_inputs(s, 0x1), 0x2);
    // AESKEYGENASSIST XMM1, XMM0, 0x01: 66 0F 3A DF C8 01
    add_xmm("aeskeygenassist xmm1,xmm0,0x01", {0x66, 0x0F, 0x3A, 0xDF, 0xC8, 0x01},
        with_vector_inputs(s, 0x1), 0x2);
  }
  if (host_has(feature::PCLMULQDQ)) {
    ArchState s;
    s.xmm[0] = xmm_from_u64(0x0102030405060708, 0x090A0B0C0D0E0F10);
    s.xmm[1] = xmm_from_u64(0x1112131415161718, 0x191A1B1C1D1E1F20);
    // PCLMULQDQ XMM0, XMM1, 0x00: 66 0F 3A 44 C1 00
    add_xmm("pclmulqdq xmm0,xmm1,0x00", {0x66, 0x0F, 0x3A, 0x44, 0xC1, 0x00}, s, 0x3);
  }

  // =====================================================================
  // 28. SETcc — all condition codes
  // =====================================================================
  cat = "SETcc";
  {
    // Test with flags: CF=0, ZF=1, SF=1, OF=0, PF=1
    ArchState s;
    s.rax = 0xFFFFFFFFFFFFFFFF;  // pre-fill so we see zero-extension
    s.rflags = 0x2 | FL_ZF | FL_SF | FL_PF;

    // SETcc AL: 0F 9x C0 (mod=11, rm=rax)
    add("seto al",   {0x0F, 0x90, 0xC0}, with_flag_inputs(with_gpr_inputs(s, {}), condition_flags_mask(0x90 & 0xF)), FL_ALL);  // OF=0 → 0
    add("setno al",  {0x0F, 0x91, 0xC0}, with_flag_inputs(with_gpr_inputs(s, {}), condition_flags_mask(0x91 & 0xF)), FL_ALL);  // !OF → 1
    add("setb al",   {0x0F, 0x92, 0xC0}, with_flag_inputs(with_gpr_inputs(s, {}), condition_flags_mask(0x92 & 0xF)), FL_ALL);  // CF=0 → 0
    add("setnb al",  {0x0F, 0x93, 0xC0}, with_flag_inputs(with_gpr_inputs(s, {}), condition_flags_mask(0x93 & 0xF)), FL_ALL);  // !CF → 1
    add("sete al",   {0x0F, 0x94, 0xC0}, with_flag_inputs(with_gpr_inputs(s, {}), condition_flags_mask(0x94 & 0xF)), FL_ALL);  // ZF=1 → 1
    add("setne al",  {0x0F, 0x95, 0xC0}, with_flag_inputs(with_gpr_inputs(s, {}), condition_flags_mask(0x95 & 0xF)), FL_ALL);  // !ZF → 0
    add("setbe al",  {0x0F, 0x96, 0xC0}, with_flag_inputs(with_gpr_inputs(s, {}), condition_flags_mask(0x96 & 0xF)), FL_ALL);  // CF|ZF → 1
    add("setnbe al", {0x0F, 0x97, 0xC0}, with_flag_inputs(with_gpr_inputs(s, {}), condition_flags_mask(0x97 & 0xF)), FL_ALL);  // !CF&!ZF → 0
    add("sets al",   {0x0F, 0x98, 0xC0}, with_flag_inputs(with_gpr_inputs(s, {}), condition_flags_mask(0x98 & 0xF)), FL_ALL);  // SF=1 → 1
    add("setns al",  {0x0F, 0x99, 0xC0}, with_flag_inputs(with_gpr_inputs(s, {}), condition_flags_mask(0x99 & 0xF)), FL_ALL);  // !SF → 0
    add("setp al",   {0x0F, 0x9A, 0xC0}, with_flag_inputs(with_gpr_inputs(s, {}), condition_flags_mask(0x9A & 0xF)), FL_ALL);  // PF=1 → 1
    add("setnp al",  {0x0F, 0x9B, 0xC0}, with_flag_inputs(with_gpr_inputs(s, {}), condition_flags_mask(0x9B & 0xF)), FL_ALL);  // !PF → 0
    add("setl al",   {0x0F, 0x9C, 0xC0}, with_flag_inputs(with_gpr_inputs(s, {}), condition_flags_mask(0x9C & 0xF)), FL_ALL);  // SF!=OF → 1
    add("setnl al",  {0x0F, 0x9D, 0xC0}, with_flag_inputs(with_gpr_inputs(s, {}), condition_flags_mask(0x9D & 0xF)), FL_ALL);  // SF==OF → 0
    add("setle al",  {0x0F, 0x9E, 0xC0}, with_flag_inputs(with_gpr_inputs(s, {}), condition_flags_mask(0x9E & 0xF)), FL_ALL);  // ZF|(SF!=OF) → 1
    add("setnle al", {0x0F, 0x9F, 0xC0}, with_flag_inputs(with_gpr_inputs(s, {}), condition_flags_mask(0x9F & 0xF)), FL_ALL);  // !ZF&(SF==OF) → 0

    // Second set with different flags: CF=1, ZF=0, SF=0, OF=1
    s.rflags = 0x2 | FL_CF | FL_OF;
    add("seto al (OF=1)",  {0x0F, 0x90, 0xC0}, with_flag_inputs(with_gpr_inputs(s, {}), condition_flags_mask(0x90 & 0xF)), FL_ALL);
    add("setb al (CF=1)",  {0x0F, 0x92, 0xC0}, with_flag_inputs(with_gpr_inputs(s, {}), condition_flags_mask(0x92 & 0xF)), FL_ALL);
    add("setl al (SF=OF)", {0x0F, 0x9C, 0xC0}, with_flag_inputs(with_gpr_inputs(s, {}), condition_flags_mask(0x9C & 0xF)), FL_ALL);  // SF=0,OF=1 → 1
  }

  // =====================================================================
  // 29. Remaining CMOVcc variants
  // =====================================================================
  cat = "CMOVcc";
  {
    ArchState s;
    s.rax = 0x1111111111111111;
    s.rbx = 0x2222222222222222;
    s.rflags = 0x2 | FL_ZF | FL_SF | FL_PF;

    // CMOVcc RAX, RBX: 48 0F 4x C3
    add("cmovnb rax,rbx",  {0x48, 0x0F, 0x43, 0xC3},
        with_flag_inputs(with_gpr_inputs(s, {&ArchState::rbx}), condition_flags_mask(0x43 & 0xF)), FL_ALL);  // !CF → taken
    add("cmovne rax,rbx",  {0x48, 0x0F, 0x45, 0xC3},
        with_flag_inputs(with_gpr_inputs(s, {&ArchState::rbx}), condition_flags_mask(0x45 & 0xF)), FL_ALL);  // !ZF → not taken
    add("cmovbe rax,rbx",  {0x48, 0x0F, 0x46, 0xC3},
        with_flag_inputs(with_gpr_inputs(s, {&ArchState::rbx}), condition_flags_mask(0x46 & 0xF)), FL_ALL);  // CF|ZF → taken
    add("cmova rax,rbx",   {0x48, 0x0F, 0x47, 0xC3},
        with_flag_inputs(with_gpr_inputs(s, {&ArchState::rbx}), condition_flags_mask(0x47 & 0xF)), FL_ALL);  // !CF&!ZF → not taken
    add("cmovs rax,rbx",   {0x48, 0x0F, 0x48, 0xC3},
        with_flag_inputs(with_gpr_inputs(s, {&ArchState::rbx}), condition_flags_mask(0x48 & 0xF)), FL_ALL);  // SF → taken
    add("cmovns rax,rbx",  {0x48, 0x0F, 0x49, 0xC3},
        with_flag_inputs(with_gpr_inputs(s, {&ArchState::rbx}), condition_flags_mask(0x49 & 0xF)), FL_ALL);  // !SF → not taken
    add("cmovp rax,rbx",   {0x48, 0x0F, 0x4A, 0xC3},
        with_flag_inputs(with_gpr_inputs(s, {&ArchState::rbx}), condition_flags_mask(0x4A & 0xF)), FL_ALL);  // PF → taken
    add("cmovnp rax,rbx",  {0x48, 0x0F, 0x4B, 0xC3},
        with_flag_inputs(with_gpr_inputs(s, {&ArchState::rbx}), condition_flags_mask(0x4B & 0xF)), FL_ALL);  // !PF → not taken
    add("cmovge rax,rbx",  {0x48, 0x0F, 0x4D, 0xC3},
        with_flag_inputs(with_gpr_inputs(s, {&ArchState::rbx}), condition_flags_mask(0x4D & 0xF)), FL_ALL);  // SF==OF → not taken
    add("cmovle rax,rbx",  {0x48, 0x0F, 0x4E, 0xC3},
        with_flag_inputs(with_gpr_inputs(s, {&ArchState::rbx}), condition_flags_mask(0x4E & 0xF)), FL_ALL);  // ZF|(SF!=OF) → taken
  }

  // =====================================================================
  // 30. POP register
  // =====================================================================
  cat = "POP";
  {
    // PUSH RAX; POP RBX — tests POP reg
    ArchState s;
    s.rax = 0xDEADBEEFCAFEBABE;
    s.rbx = 0;
    s.rsp = 0x20000;
    s.rflags = initial_flags();
    // PUSH RAX (50); POP RBX (5B)
    add("push rax; pop rbx", {0x50, 0x5B}, with_gpr_inputs(s, {&ArchState::rax}), FL_ALL);

    // PUSH imm32; POP RAX — tests POP with sign-extended immediate
    s.rax = 0;
    // PUSH 0x42 (6A 42); POP RAX (58)
    add("push 0x42; pop rax", {0x6A, 0x42, 0x58}, with_gpr_inputs(s, {}), FL_ALL);
  }

  // =====================================================================
  // 31. LEAVE
  // =====================================================================
  cat = "LEAVE";
  {
    // Set up: RSP=0x1FF00, RBP=0x1FFF0 with a value at [RBP]
    // LEAVE does: RSP = RBP; POP RBP
    ArchState s;
    s.rsp = 0x1FF00;
    s.rbp = 0x1FFF0;
    s.rflags = initial_flags();
    // Use PUSH/LEAVE sequence: PUSH saves RBP on stack, then LEAVE restores it.
    // PUSH RBP (55); MOV RBP,RSP (48 89 E5); LEAVE (C9)
    add("push rbp; mov rbp,rsp; leave", {0x55, 0x48, 0x89, 0xE5, 0xC9}, s, FL_ALL);
  }

  // =====================================================================
  // 32. LOOP/LOOPcc
  // =====================================================================
  cat = "LOOP";
  {
    // LOOP with RCX=3: loop back to add 1 to RAX three times
    // Layout: INC RAX (48 FF C0) + LOOP -5 (E2 FB)
    ArchState s;
    s.rax = 0;
    s.rcx = 3;
    s.rflags = initial_flags();
    // INC RAX; LOOP -5 (back to INC)
    add("loop rcx=3", {0x48, 0xFF, 0xC0, 0xE2, 0xFB}, s, FL_ALL);

    // LOOP with RCX=1: loop body executes once then falls through
    s.rcx = 1;
    add("loop rcx=1", {0x48, 0xFF, 0xC0, 0xE2, 0xFB}, s, FL_ALL);
  }

  // =====================================================================
  // 33. CMPXCHG8B/CMPXCHG16B
  // =====================================================================
  cat = "CMPXCHG8B";
  {
    // CMPXCHG8B [RDI]: 0F C7 0F (mod=00, reg=1, rm=rdi)
    // Compare EDX:EAX with m64. If equal, set ZF and store ECX:EBX.
    // Otherwise, load m64 into EDX:EAX.

    // Case 1: match (EDX:EAX == m64)
    ArchState s;
    s.rdi = DATA_ADDR;
    s.rax = 0x44332211;
    s.rdx = 0x88776655;
    s.rbx = 0xDDCCBBAA;
    s.rcx = 0x11223344;
    s.rflags = initial_flags();
    u8 val[] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    add_mem("cmpxchg8b match", {0x0F, 0xC7, 0x0F}, s, FL_ALL,
            {val, val + 8}, 8);

    // Case 2: no match
    s.rax = 0x00000000;
    s.rdx = 0x00000000;
    add_mem("cmpxchg8b no match", {0x0F, 0xC7, 0x0F}, s, FL_ALL,
            {val, val + 8}, 8);

    // Bits 63:32 of RAX and RDX set: EDX:EAX is loaded only when unequal,
    // which clears them, and equal they stay (SDM Vol.2A CMPXCHG8B,
    // Operation).
    s.rax = 0xA1A2A3A444332211;
    s.rdx = 0xB1B2B3B488776655;
    add_mem("cmpxchg8b match, upper halves of RAX and RDX set", {0x0F, 0xC7, 0x0F}, s, FL_ALL,
            {val, val + 8}, 8);
    s.rax = 0xA1A2A3A400000000;
    s.rdx = 0xB1B2B3B400000000;
    add_mem("cmpxchg8b no match, upper halves of RAX and RDX set", {0x0F, 0xC7, 0x0F}, s, FL_ALL,
            {val, val + 8}, 8);
  }

  // =====================================================================
  // 34. MOVNTI
  // =====================================================================
  cat = "MOVNTI";
  {
    // MOVNTI [RDI], EAX: 0F C3 07
    ArchState s;
    s.rdi = DATA_ADDR;
    s.rax = 0xDEADBEEF12345678;
    s.rflags = initial_flags();
    add_mem("movnti [rdi],eax", {0x0F, 0xC3, 0x07}, s, FL_ALL, {}, 4);

    // MOVNTI [RDI], RAX: 48 0F C3 07
    add_mem("movnti [rdi],rax", {0x48, 0x0F, 0xC3, 0x07}, s, FL_ALL, {}, 8);

    // MOVDIRI/MOVDIR64B: only where the guest has them
    // (CPUID leaf 7, ECX bit 27 = MOVDIRI, bit 28 = MOVDIR64B)
    if (host_has(feature::MOVDIRI)) {
      // MOVDIRI [RDI], EAX: NP 0F 38 F9 07
      add_mem("movdiri [rdi],eax", {0x0F, 0x38, 0xF9, 0x07}, s, FL_ALL, {}, 4);

      // MOVDIRI [RDI], RAX: NP REX.W 0F 38 F9 07
      add_mem("movdiri [rdi],rax", {0x48, 0x0F, 0x38, 0xF9, 0x07}, s, FL_ALL, {}, 8);

      // MOVDIRI [RDI], EBX: NP 0F 38 F9 1F
      s.rbx = 0xCAFEBABE;
      add_mem("movdiri [rdi],ebx", {0x0F, 0x38, 0xF9, 0x1F}, s, FL_ALL, {}, 4);

      // MOVDIRI [RDI], R8: REX.WR 0F 38 F9 07
      s.r8 = 0x0102030405060708;
      add_mem("movdiri [rdi],r8", {0x4C, 0x0F, 0x38, 0xF9, 0x07}, s, FL_ALL, {}, 8);
    }

    if (host_has(feature::MOVDIR64B)) {
      // MOVDIR64B RAX, [RDI]: 66 0F 38 F8 07
      // reg=RAX holds destination address, r/m=[RDI] is source
      ArchState s2;
      s2.rdi = DATA_ADDR;         // source
      s2.rax = DATA_ADDR + 0x80;  // destination (64-byte aligned)

      std::vector<u8> data(256, 0);
      for (int i = 0; i < 64; i++)
        data[i] = (u8)(i + 1);

      tests.push_back({"movdir64b rax,[rdi]", cat, {0x66, 0x0F, 0x38, 0xF8, 0x07},
                        s2, FL_ALL, 0, false, data, 256});
    }

    // MOVDIR64B's destination and the order of its checks.  The
    // destination is ES:rax at the address size, not the ModR/M operand,
    // so a RIP-relative source does not move it.  "MOVDIR64B first reads
    // 64-bytes from the source memory address.  It then performs a 64-byte
    // direct-store operation to the destination address" (SDM Vol.2B
    // 4-51): a #PF or #GP(0) on the source, also on its second page, comes
    // before a destination that is non-canonical or unmapped.  Where the
    // misaligned destination's #GP(0) falls (it is the register offset's
    // alignment, 4-52) the exception lists leave open. Check alignment
    // after the source read and before translating the destination.
    // The guest GDT has no data segment with an ES base or limit.
    if (host_has(feature::MOVDIR64B)) {
      cat = "MOVDIR64B";
      const std::vector<u8> MOVDIR64B = {0x66, 0x0F, 0x38, 0xF8, 0x07};
      const u64 dst = DATA_ADDR + 0x80;
      const u64 unmapped = 0x300000;  // past the guest's identity-mapped 2MB
      const u64 noncanonical = 0x0000800000000000ULL;  // with 4-level paging
      const u64 last32 = 0x200000 - 32;  // its second page unmapped
      std::vector<u8> data(256, 0);
      for (int i = 0; i < 64; i++)
        data[i] = (u8)(i + 1);

      // vec: the expected exception, or -1 for none.
      auto add_md = [&](const std::string &name, std::vector<u8> code, ArchState s, int vec,
                        bool compat = false) {
        TestCase tc;
        tc.name = name;
        tc.category = cat;
        tc.code = std::move(code);
        tc.initial = s;
        tc.flags_mask = FL_ALL;
        tc.init_data = data;
        tc.enable_paging = true;
        tc.compat_mode = compat;
        tc.expect_fault = vec >= 0;
        tc.expected_vector = vec;
        tests.push_back(std::move(tc));
      };
      add_md("movdir64b rax,[rdi]: stores at ES:rax", MOVDIR64B, {.rax = dst, .rdi = DATA_ADDR}, -1);
      // The upper halves would make both addresses non-canonical.
      add_md("movdir64b eax,[edi] (67h): 32-bit addresses", {0x67, 0x66, 0x0F, 0x38, 0xF8, 0x07},
             {.rax = 0x8000000000000000ULL | dst, .rdi = 0x8000000000000000ULL | DATA_ADDR}, -1);
      add_md("movdir64b eax,[edi] in compatibility mode: 32-bit addresses", MOVDIR64B,
             {.rax = 0x8000000000000000ULL | dst, .rdi = 0x8000000000000000ULL | DATA_ADDR}, -1,
             true);
      {
        // [rip+disp32] is DATA_ADDR, from the end of the 9-byte instruction.
        u32 disp = (u32)(DATA_ADDR - (CODE_ADDR + 9));
        std::vector<u8> code = {0x66, 0x0F, 0x38, 0xF8, 0x05};
        for (int i = 0; i < 4; i++)
          code.push_back((u8)(disp >> (8 * i)));
        add_md("movdir64b rax,[rip+disp32]: the destination stays rax", code, {.rax = dst}, -1);
      }
      add_md("movdir64b destination not 64-byte aligned → #GP(0)", MOVDIR64B,
             {.rax = dst + 8, .rdi = DATA_ADDR}, 13);
      add_md("movdir64b destination not canonical → #GP(0)", MOVDIR64B,
             {.rax = noncanonical, .rdi = DATA_ADDR}, 13);
      add_md("movdir64b destination unmapped → #PF (write)", MOVDIR64B,
             {.rax = unmapped, .rdi = DATA_ADDR}, 14);
      add_md("movdir64b destination misaligned and unmapped → #GP(0)", MOVDIR64B,
             {.rax = unmapped + 8, .rdi = DATA_ADDR}, 13);
      add_md("movdir64b source unmapped → #PF (read)", MOVDIR64B,
             {.rax = dst, .rdi = unmapped}, 14);
      add_md("movdir64b source unmapped, destination misaligned → #PF", MOVDIR64B,
             {.rax = dst + 8, .rdi = unmapped}, 14);
      add_md("movdir64b source unmapped, destination not canonical → #PF (source first)", MOVDIR64B,
             {.rax = noncanonical, .rdi = unmapped}, 14);
      add_md("movdir64b source and destination unmapped → #PF at the source", MOVDIR64B,
             {.rax = unmapped + 0x1000, .rdi = unmapped}, 14);
      add_md("movdir64b source's second page unmapped, destination unmapped → #PF at the source",
             MOVDIR64B, {.rax = unmapped, .rdi = last32}, 14);
      add_md("movdir64b source not canonical, destination unmapped → #GP(0) (source first)",
             MOVDIR64B, {.rax = unmapped, .rdi = noncanonical}, 13);
      {
        // Data breakpoints: on writes in the destination, and on reads in
        // the source.
        ArchState s = {.rax = dst, .rdi = DATA_ADDR};
        s.dr[0] = dst + 0x3C;
        s.dr7 = 0x400 | 0x1 | (1ull << 16) | (3ull << 18);  // L0, R/W0 = 01, LEN0 = 4 bytes
        add_md("movdir64b data bp on writes at the destination → #DB",
               {0x66, 0x0F, 0x38, 0xF8, 0x07, 0x90, 0xF4}, s, 1);
        s.dr[0] = DATA_ADDR + 8;
        s.dr7 = 0x400 | 0x1 | (3ull << 16) | (3ull << 18);  // L0, R/W0 = 11, LEN0 = 4 bytes
        add_md("movdir64b data bp on reads in the source → #DB",
               {0x66, 0x0F, 0x38, 0xF8, 0x07, 0x90, 0xF4}, s, 1);
      }
      add_md("movdir64b register form → #UD", {0x66, 0x0F, 0x38, 0xF8, 0xC7}, {}, 6);
    }

    // Address size selects both the source address and the register
    // holding the ES offset. The destination GPR itself is read-only.
    for (bool compat : {false, true}) {
      for (u8 prefix : {0xF2, 0xF3}) {
        const bool supervisor = prefix == 0xF3;
        const bool present = host_has(feature::ENQCMD);
        const int retry = supervisor ? -1 : 13;  // IA32_PASID.Valid = 0
        auto check = [&](const char *label, std::vector<u8> code, ArchState input, int fault) {
          TestCase tc;
          tc.name = std::format("{} mode{} {}", supervisor ? "enqcmds" : "enqcmd",
                                compat ? 32 : 64, label);
          tc.category = "ENQCMD forms";
          tc.code = std::move(code);
          tc.compat_mode = compat;
          tc.enable_paging = true;
          tc.expected_vector = present ? fault : 6;
          tc.expect_fault = tc.expected_vector >= 0;
          tc.initial = input;
          tc.initial.rflags |= FL_DF;
          tc.init_data.resize(256);
          tc.init_data[63] = 0xCD;
          tc.init_data[128] = 0xAB;  // sentinel at the destination
          tests.push_back(std::move(tc));
        };
        constexpr u64 dst = DATA_ADDR + 128;
        const std::vector<u8> enq = {prefix, 0x0F, 0x38, 0xF8, 0x07};
        check("unaligned source", enq, {.rax = dst, .rdi = DATA_ADDR + 1}, retry);
        check("last 64 bytes", enq, {.rax = dst, .rdi = GUEST_MEM_SIZE - 64}, retry);
        check("last byte unmapped", enq, {.rax = dst, .rdi = GUEST_MEM_SIZE - 63},
              supervisor ? 14 : 13);
        check("LOCK", {0xF0, prefix, 0x0F, 0x38, 0xF8, 0x07}, {.rdi = GUEST_MEM_SIZE}, 6);
        if (!compat) {
          constexpr u64 garbage = 0xFFFF000000000000;
          check("a32", {0x67, prefix, 0x0F, 0x38, 0xF8, 0x07},
                {.rax = garbage | dst, .rdi = garbage | DATA_ADDR}, retry);
          // Invalid PASID takes precedence over #SS. At CPL 0 ENQCMDS
          // reaches the stack source before checking the destination.
          check("noncanonical SS before unmapped ES", {prefix,0x0f,0x38,0xf8,0x45,0},
                {.rax = GUEST_MEM_SIZE, .rbp = 1ULL << 60}, supervisor ? 12 : 13);
          check("REX.RB", {prefix,0x45,0x0f,0x38,0xf8,0x07},
                {.rax = 1, .rdi = GUEST_MEM_SIZE, .r8 = dst, .r15 = DATA_ADDR}, retry);
          continue;
        }
        // The harness leaves 0-FFFFh unmapped. Install a writable segment
        // for a16, with DS.base = ES.base = DATA_ADDR + 1. ES:007Fh is
        // aligned even though the offset isn't. Invert that for ES:0080h.
        constexpr u64 base = DATA_ADDR + 1;
        ArchState s = {.rax = 0xFFFF007F, .rbx = GDT_ADDR + 0x38,
                       .rcx = ((base & 0xFFFF) << 16) | 0xFFFF, .rdx = 0x409300 | (base >> 16),
                       .rdi = 0xFFFF0000, .rbp = 0x38};
        const std::vector<u8> a16 = {
            0x89, 0x0B, 0x89, 0x53, 4,  // mov [ebx],ecx; mov [ebx+4],edx
            0x8E, 0xDD, 0x8E, 0xC5,     // mov ds,bp; mov es,bp
            0x67, prefix, 0x0F, 0x38, 0xF8, 0x05};
        check("a16 aligned linear address", a16, s, retry);
        s.rax++;
        check("a16 misaligned linear address", a16, s, 13);
        check("a16 unmapped source", {0x67, prefix, 0x0F, 0x38, 0xF8, 0x05},
              {.rax = dst, .rdi = DATA_ADDR}, supervisor ? 14 : 13);
      }
    }

    // ENQCMD (F2 0F 38 F8) and ENQCMDS (F3 0F 38 F8): only where the guest
    // has them (CPUID leaf 7, ECX bit 29).  The cases run at CPL 0, where
    // ENQCMDS completes: its destination is memory, so the enqueue store
    // is dropped (written neither to memory nor anywhere else) with ZF = 1
    // and the other arithmetic flags cleared, which the cases start set.
    // ENQCMD is #GP(0) throughout: the guest runs with the host thread's
    // IA32_PASID, 0 (not valid) in a process that has no PASID, and KVM
    // lets the guest neither read nor write the MSR, which the SDM checks
    // before it reads the source (Vol.2A 3-290, Operation).  The source's
    // faults come before those of the enqueue store (a write's #PF at the
    // destination), "after loading the instruction's source operand from
    // memory ... before the actual enqueue store" (SDM Vol.3C §28.3).  The
    // exception lists leave the rest open. Check source access, command
    // bits, destination alignment and translation in that order, as in
    // exec_enqcmd. The Xeon reports a write breakpoint even for a
    // dropped store. RDI is the source and RAX the destination.
    if (host_has(feature::ENQCMD)) {
      cat = "ENQCMD";
      const std::vector<u8> ENQCMDS = {0xF3, 0x0F, 0x38, 0xF8, 0x07};
      const std::vector<u8> ENQCMD = {0xF2, 0x0F, 0x38, 0xF8, 0x07};
      const u64 dst = DATA_ADDR + 0x80;
      const u64 unmapped = 0x300000;  // past the guest's identity-mapped 2MB
      // Commands at DATA_ADDR: for ENQCMDS, PASID 30201H with bit 31
      // (supervisor) set and bits 30:20 clear, and the same with bit 20
      // set; for ENQCMD, bits 31:0 clear.
      std::vector<u8> cmd(256, 0);
      for (int i = 0; i < 64; i++)
        cmd[i] = (u8)(i + 1);
      cmd[3] = 0x80;
      std::vector<u8> bad_bits = cmd;
      bad_bits[2] = 0x13;
      std::vector<u8> user_cmd = cmd;
      user_cmd[0] = user_cmd[1] = user_cmd[2] = user_cmd[3] = 0;

      // vec: the expected exception, or -1 for none.
      auto add_enq = [&](const std::string &name, std::vector<u8> code, u64 src, u64 dest,
                         const std::vector<u8> &data, int vec, ArchState s = {}) {
        TestCase tc;
        tc.name = name;
        tc.category = cat;
        tc.code = std::move(code);
        s.rdi = src;
        s.rax = dest;
        s.rflags = initial_flags(FL_ARITH, FL_ARITH & ~FL_ZF);
        tc.initial = s;
        tc.flags_mask = FL_ALL;
        tc.init_data = data;
        tc.enable_paging = true;
        tc.expect_fault = vec >= 0;
        tc.expected_vector = vec;
        tests.push_back(std::move(tc));
      };
      add_enq("enqcmds rax,[rdi] to memory: dropped, ZF=1", ENQCMDS, DATA_ADDR, dst, cmd, -1);
      add_enq("enqcmds eax,[edi] (67h): 32-bit addresses",
              {0x67, 0xF3, 0x0F, 0x38, 0xF8, 0x07}, 0xFFFFFFFF00000000ULL | DATA_ADDR,
              0xFFFFFFFF00000000ULL | dst, cmd, -1);
      add_enq("enqcmds source bits 30:20 not zero → #GP(0)", ENQCMDS, DATA_ADDR, dst, bad_bits, 13);
      add_enq("enqcmds destination not 64-byte aligned → #GP(0)", ENQCMDS, DATA_ADDR, dst + 8, cmd, 13);
      add_enq("enqcmds destination unmapped → #PF (write)", ENQCMDS, DATA_ADDR, unmapped, cmd, 14);
      add_enq("enqcmds source unmapped → #PF", ENQCMDS, unmapped, dst, cmd, 14);
      add_enq("enqcmds source unmapped, destination misaligned → #PF",
              ENQCMDS, unmapped, dst + 8, cmd, 14);
      add_enq("enqcmds source bits 30:20 not zero, destination unmapped → #GP(0)",
              ENQCMDS, DATA_ADDR, unmapped, bad_bits, 13);
      add_enq("enqcmds destination misaligned and unmapped → #GP(0)",
              ENQCMDS, DATA_ADDR, unmapped + 8, cmd, 13);
      {
        // Data breakpoints: on writes at the destination, where the store
        // is dropped, and on reads in the source.
        ArchState s;
        s.dr[0] = dst;
        s.dr7 = 0x400 | 0x1 | (1ull << 16) | (3ull << 18);  // L0, R/W0 = 01, LEN0 = 4 bytes
        add_enq("enqcmds data bp on writes at the destination → #DB",
                {0xF3, 0x0F, 0x38, 0xF8, 0x07, 0x90, 0xF4}, DATA_ADDR, dst, cmd, 1, s);
        s.dr[0] = DATA_ADDR + 8;
        s.dr7 = 0x400 | 0x1 | (3ull << 16) | (3ull << 18);  // L0, R/W0 = 11, LEN0 = 4 bytes
        add_enq("enqcmds data bp on reads in the source → #DB",
                {0xF3, 0x0F, 0x38, 0xF8, 0x07, 0x90, 0xF4}, DATA_ADDR, dst, cmd, 1, s);
      }
      add_enq("enqcmd rax,[rdi], IA32_PASID not valid → #GP(0)", ENQCMD, DATA_ADDR, dst, user_cmd, 13);
      add_enq("enqcmd source unmapped, IA32_PASID not valid → #GP(0) (before the read)",
              ENQCMD, unmapped, dst, user_cmd, 13);
      // ModRM.mod = 11 is undefined for both, unless the host has USER_MSR
      // (CPUID.(7,1):EDX[15]), where the forms are UWRMSR and URDMSR.
      u32 eax71, ebx71, ecx71, edx71;
      __cpuid_count(7, 1, eax71, ebx71, ecx71, edx71);
      if (!(edx71 & (1u << 15))) {
        add_enq("enqcmds register form → #UD", {0xF3, 0x0F, 0x38, 0xF8, 0xC7}, DATA_ADDR, dst, cmd, 6);
        add_enq("enqcmd register form → #UD", {0xF2, 0x0F, 0x38, 0xF8, 0xC7}, DATA_ADDR, dst, cmd, 6);
      }
    }
  }

  // =====================================================================
  // 35. LDMXCSR/STMXCSR
  // =====================================================================
  cat = "LDMXCSR";
  {
    // STMXCSR [RDI]: 0F AE 1F (mod=00, reg=3, rm=rdi)
    ArchState s;
    s.rdi = DATA_ADDR;
    s.rflags = initial_flags();
    add_mem("stmxcsr [rdi]", {0x0F, 0xAE, 0x1F}, s, FL_ALL, {}, 4);

    // LDMXCSR [RDI]: 0F AE 17 (mod=00, reg=2, rm=rdi)
    // Load MXCSR with default value 0x1F80
    u8 mxcsr[] = {0x80, 0x1F, 0x00, 0x00};
    add_mem("ldmxcsr [rdi]", {0x0F, 0xAE, 0x17}, s, FL_ALL,
            {mxcsr, mxcsr + 4}, 0);

    // VSTMXCSR/VLDMXCSR [RDI]: VEX.LZ.0F AE /3, /2 (C5 F8 = 2-byte VEX,
    // vvvv=1111b, L=0, no prefix).  The load sets RZ rounding with all
    // exceptions masked and MXCSR itself is compared.
    add_mem("vstmxcsr [rdi]", {0xC5, 0xF8, 0xAE, 0x1F}, s, FL_ALL, {}, 4);
    {
      u8 rz[] = {0x80, 0x7F, 0x00, 0x00};
      TestCase tc = {"vldmxcsr [rdi] (RZ)", cat, {0xC5, 0xF8, 0xAE, 0x17}, s, FL_ALL, 0, true, {rz, rz + 4}, 0};
      tests.push_back(std::move(tc));
    }
  }

  // =====================================================================
  // 36. Fences (LFENCE/MFENCE/SFENCE) — these are NOPs for our model
  // =====================================================================
  cat = "Fences";
  {
    ArchState s;
    s.rax = 42;
    s.rflags = initial_flags();
    // LFENCE: 0F AE E8
    add("lfence", {0x0F, 0xAE, 0xE8}, with_gpr_inputs(s, {}), FL_ALL);
    // MFENCE: 0F AE F0
    add("mfence", {0x0F, 0xAE, 0xF0}, with_gpr_inputs(s, {}), FL_ALL);
    // SFENCE: 0F AE F8
    add("sfence", {0x0F, 0xAE, 0xF8}, with_gpr_inputs(s, {}), FL_ALL);
  }

  // =====================================================================
  // 37. SSE3 FP — MOVSLDUP, MOVSHDUP, MOVDDUP, HADDPS/PD, HSUBPS/PD,
  //     ADDSUBPS/PD
  // =====================================================================
  cat = "SSE3";
  if (host_has(feature::SSE3)) {
    ArchState s;
    s.xmm[0] = xmm_from_f32(1.0f, 2.0f, 3.0f, 4.0f);
    s.xmm[1] = xmm_from_f32(5.0f, 6.0f, 7.0f, 8.0f);

    // MOVSLDUP XMM2, XMM0: F3 0F 12 D0 — duplicates even-indexed floats
    add_xmm("movsldup xmm2,xmm0", {0xF3, 0x0F, 0x12, 0xD0}, with_vector_inputs(s, 0x1), 0x4);

    // MOVSHDUP XMM2, XMM0: F3 0F 16 D0 — duplicates odd-indexed floats
    add_xmm("movshdup xmm2,xmm0", {0xF3, 0x0F, 0x16, 0xD0}, with_vector_inputs(s, 0x1), 0x4);

    // HADDPS XMM0, XMM1: F2 0F 7C C1
    add_xmm("haddps xmm0,xmm1", {0xF2, 0x0F, 0x7C, 0xC1}, s, 0x3);

    // HSUBPS XMM0, XMM1: F2 0F 7D C1
    add_xmm("hsubps xmm0,xmm1", {0xF2, 0x0F, 0x7D, 0xC1}, s, 0x3);

    // ADDSUBPS XMM0, XMM1: F2 0F D0 C1
    add_xmm("addsubps xmm0,xmm1", {0xF2, 0x0F, 0xD0, 0xC1}, s, 0x3);
  }
  if (host_has(feature::SSE3)) {
    ArchState s;
    s.xmm[0] = xmm_from_f64(1.5, 2.5);
    s.xmm[1] = xmm_from_f64(3.0, 4.0);

    // MOVDDUP XMM2, XMM0: F2 0F 12 D0 — duplicate low double
    add_xmm("movddup xmm2,xmm0", {0xF2, 0x0F, 0x12, 0xD0}, with_vector_inputs(s, 0x1), 0x4);

    // HADDPD XMM0, XMM1: 66 0F 7C C1
    add_xmm("haddpd xmm0,xmm1", {0x66, 0x0F, 0x7C, 0xC1}, s, 0x3);

    // HSUBPD XMM0, XMM1: 66 0F 7D C1
    add_xmm("hsubpd xmm0,xmm1", {0x66, 0x0F, 0x7D, 0xC1}, s, 0x3);

    // ADDSUBPD XMM0, XMM1: 66 0F D0 C1
    add_xmm("addsubpd xmm0,xmm1", {0x66, 0x0F, 0xD0, 0xC1}, s, 0x3);
  }

  // =====================================================================
  // 38. SSE4.1 remaining — BLENDVPS, BLENDVPD, PBLENDVB, PHMINPOSUW
  // =====================================================================
  cat = "SSE4.1v";
  if (host_has(feature::SSE4_1)) {
    ArchState s;
    s.xmm[0] = xmm_from_f32(1.0f, 2.0f, 3.0f, 4.0f);
    s.xmm[1] = xmm_from_f32(10.0f, 20.0f, 30.0f, 40.0f);
    // XMM0 is implicit mask for BLENDVPS
    // Use a mask where high bit of each dword selects from xmm1
    // Mask in xmm0: float with sign bit set = select from src2
    // We need xmm0 as both dest and mask, so we use different regs:
    // BLENDVPS XMM2, XMM1, <XMM0>: 66 0F 38 14 D1
    s.xmm[2] = xmm_from_f32(100.0f, 200.0f, 300.0f, 400.0f);
    // Set mask: element 0 and 2 have sign bit set (negative)
    s.xmm[0] = xmm_from_f32(-1.0f, 1.0f, -1.0f, 1.0f);
    add_xmm("blendvps xmm2,xmm1,xmm0", {0x66, 0x0F, 0x38, 0x14, 0xD1}, s, 0x7);

    // BLENDVPD XMM2, XMM1, <XMM0>: 66 0F 38 15 D1
    s.xmm[0] = xmm_from_f64(-1.0, 1.0);  // mask: select low from src2
    s.xmm[1] = xmm_from_f64(10.0, 20.0);
    s.xmm[2] = xmm_from_f64(100.0, 200.0);
    add_xmm("blendvpd xmm2,xmm1,xmm0", {0x66, 0x0F, 0x38, 0x15, 0xD1}, s, 0x7);

    // PBLENDVB XMM2, XMM1, <XMM0>: 66 0F 38 10 D1
    s.xmm[0] = xmm_from_u64(0xFF00FF00FF00FF00, 0x00FF00FF00FF00FF);
    s.xmm[1] = xmm_from_u64(0x1111111111111111, 0x2222222222222222);
    s.xmm[2] = xmm_from_u64(0xAAAAAAAAAAAAAAAA, 0xBBBBBBBBBBBBBBBB);
    add_xmm("pblendvb xmm2,xmm1,xmm0", {0x66, 0x0F, 0x38, 0x10, 0xD1}, s, 0x7);
  }
  if (host_has(feature::SSE4_1)) {
    // PHMINPOSUW XMM0, XMM1: 66 0F 38 41 C1
    ArchState s;
    s.xmm[1] = xmm_from_u64(0x0005000300070001, 0x0009000200040008);
    add_xmm("phminposuw xmm0,xmm1", {0x66, 0x0F, 0x38, 0x41, 0xC1}, s, 0x3);
  }

  // =====================================================================
  // 39. MOVLPS/MOVHPS memory forms
  // =====================================================================
  cat = "MOVxPS";
  {
    ArchState s;
    s.rdi = DATA_ADDR;
    s.xmm[0] = xmm_from_f32(1.0f, 2.0f, 3.0f, 4.0f);

    // MOVLPS [RDI], XMM0: 0F 13 07 — store low 64 bits to memory
    tests.push_back({"movlps [rdi],xmm0", cat, {0x0F, 0x13, 0x07},
                      with_vector_inputs(s, 0x1), FL_ALL, 0x0, false, {}, 8});

    // MOVHPS [RDI], XMM0: 0F 17 07 — store high 64 bits to memory
    tests.push_back({"movhps [rdi],xmm0", cat, {0x0F, 0x17, 0x07},
                      with_vector_inputs(s, 0x1), FL_ALL, 0x0, false, {}, 8});

    // MOVLPS XMM0, [RDI]: 0F 12 07 — load 64 bits into low half
    u8 data[] = {0x00, 0x00, 0x80, 0x41, 0x00, 0x00, 0x00, 0x42};  // 16.0f, 32.0f
    tests.push_back({"movlps xmm0,[rdi]", cat, {0x0F, 0x12, 0x07},
                      s, FL_ALL, 0x1, false, {data, data + 8}, 0});

    // MOVHPS XMM0, [RDI]: 0F 16 07 — load 64 bits into high half
    tests.push_back({"movhps xmm0,[rdi]", cat, {0x0F, 0x16, 0x07},
                      s, FL_ALL, 0x1, false, {data, data + 8}, 0});

    // MOVLPD [RDI], XMM0: 66 0F 13 07
    s.xmm[0] = xmm_from_f64(1.5, 2.5);
    tests.push_back({"movlpd [rdi],xmm0", cat, {0x66, 0x0F, 0x13, 0x07},
                      s, FL_ALL, 0x0, false, {}, 8});

    // MOVHPD [RDI], XMM0: 66 0F 17 07
    tests.push_back({"movhpd [rdi],xmm0", cat, {0x66, 0x0F, 0x17, 0x07},
                      s, FL_ALL, 0x0, false, {}, 8});
  }

  // =====================================================================
  // 40. String instructions with REP
  // =====================================================================
  cat = "String";
  {
    // REP STOSB: fill RCX bytes at [RDI] with AL
    ArchState s;  // DF=0 (forward)
    s.rdi = DATA_ADDR;
    s.rax = 0x42;
    s.rcx = 8;
    tests.push_back({"rep stosb", cat, {0xF3, 0xAA},
                      s, FL_ALL, 0, false, {}, 8});

    // REP STOSD: fill RCX dwords at [RDI] with EAX
    s.rax = 0xDEADBEEF;
    s.rcx = 2;
    tests.push_back({"rep stosd", cat, {0xF3, 0xAB},
                      s, FL_ALL, 0, false, {}, 8});

    // REP STOSQ: fill RCX qwords at [RDI] with RAX
    s.rax = 0x123456789ABCDEF0;
    s.rcx = 1;
    tests.push_back({"rep stosq", cat, {0xF3, 0x48, 0xAB},
                      s, FL_ALL, 0, false, {}, 8});

    // REP MOVSB: copy RCX bytes from [RSI] to [RDI]
    s.rsi = DATA_ADDR;
    s.rdi = DATA_ADDR + 32;
    s.rcx = 8;
    u8 src_data[] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    // We put src data at DATA_ADDR, copy to DATA_ADDR+32
    tests.push_back({"rep movsb", cat, {0xF3, 0xA4},
                      with_gpr_inputs(s, {&ArchState::rcx, &ArchState::rdi, &ArchState::rsi}), FL_ALL, 0, false, {src_data, src_data + 8}, 40});

    // LODSQ: load [RSI] into RAX
    s.rsi = DATA_ADDR;
    s.rdi = 0;
    s.rcx = 0;
    s.rax = 0;
    tests.push_back({"lodsq", cat, {0x48, 0xAD},
                      with_gpr_inputs(s, {&ArchState::rsi}), FL_ALL, 0, false, {src_data, src_data + 8}, 0});

    // SCASB: compare AL with [RDI], set flags
    s.rdi = DATA_ADDR;
    s.rax = 0x11;
    tests.push_back({"scasb (match)", cat, {0xAE},
                      with_gpr_inputs(s, {&ArchState::rax, &ArchState::rdi}), FL_ALL, 0, false, {src_data, src_data + 8}, 0});

    s.rax = 0xFF;
    tests.push_back({"scasb (no match)", cat, {0xAE},
                      with_gpr_inputs(s, {&ArchState::rax, &ArchState::rdi}), FL_ALL, 0, false, {src_data, src_data + 8}, 0});

    // CMPSB: compare [RSI] with [RDI]
    s.rsi = DATA_ADDR;
    s.rdi = DATA_ADDR;
    s.rax = 0;
    tests.push_back({"cmpsb (equal)", cat, {0xA6},
                      with_gpr_inputs(s, {&ArchState::rsi, &ArchState::rdi}), FL_ALL, 0, false, {src_data, src_data + 8}, 0});
  }

  // =====================================================================
  // 41. EMMS
  // =====================================================================
  cat = "EMMS";
  {
    ArchState s;
    // EMMS: 0F 77
    add("emms", {0x0F, 0x77}, s, FL_ALL);

    // EMMS must set x87 tag word to all empty (0xFFFF).
    // Test: MOVD MM0,EAX (marks tags valid), then EMMS, then
    // FXSAVE [RDI] to capture state. Compare the saved area —
    // the abridged tag word at offset 4 should be 0 (all empty).
    // The image includes MXCSR_MASK (bytes 28-31), which is implementation
    // specific (SDM Vol.1 §11.6.6); the harness gives the model the value
    // of the host's own FXSAVE, so the field is compared like the rest.
    {
      std::vector<u8> init_data(512, 0);
      tests.push_back({"emms clears tags", cat,
        {0x0F, 0x6E, 0xC0,        // MOVD MM0, EAX (sets tag valid)
         0x0F, 0x77,              // EMMS (should set all tags empty)
         0x0F, 0xAE, 0x07},       // FXSAVE [RDI]
        with_xsave_vector_inputs({.rax = 0x42, .rdi = DATA_ADDR}, 0x2),
        FL_ALL, 0, false, init_data, 512});
      fxsave_x87_undefined(tests.back(), 0, X87_FXSAVE_NO_ES | X87_MMX);
    }
  }

  // With IBT disabled both ENDBR opcodes are NOPs in either mode.
  // There is no Key Locker state in this profile (CR4.KL = 0).
  for (bool compat : {false, true}) {
    auto check = [&](const char *name, std::vector<u8> code, bool ud = false) {
      TestCase tc;
      tc.name = std::format("{} mode{}", name, compat ? 32 : 64);
      tc.category = "EMMS and branch markers";
      tc.code = std::move(code);
      tc.compat_mode = compat;
      tc.expect_fault = ud;
      if (ud) tc.expected_vector = 6;
      tests.push_back(std::move(tc));
    };
    // FLD1 first leaves TOP=7. Check TOP and the tags after EMMS.
    check("fld1; emms", {0xD9, 0xE8, 0x0F, 0x77});
    check("fld1; LOCK emms", {0xD9, 0xE8, 0xF0, 0x0F, 0x77}, true);
    if (compat) {
      check("emms", {0x0F, 0x77});
      check("endbr32", {0xF3, 0x0F, 0x1E, 0xFB});
      check("endbr64", {0xF3, 0x0F, 0x1E, 0xFA});
    }
    // Jump over INT3 to the matching marker in each code mode.
    check(compat ? "jmp eax to endbr32" : "jmp rax to endbr64",
          {0xFF,0xE0,0xCC, 0xF3,0x0F,0x1E,u8(compat ? 0xFB : 0xFA)});
    tests.back().initial.rax = CODE_ADDR + 3;
    check("LOCK endbr32", {0xF0, 0xF3, 0x0F, 0x1E, 0xFB}, true);
    check("LOCK endbr64", {0xF0, 0xF3, 0x0F, 0x1E, 0xFA}, true);
    check("encodekey128", {0xF3, 0x0F, 0x38, 0xFA, 0xC1}, true);
    check("encodekey256", {0xF3, 0x0F, 0x38, 0xFB, 0xC1}, true);
  }

  // =====================================================================
  // 42. MOVNTDQA (SSE4.1 streaming load)
  // =====================================================================
  cat = "SSE4.1v";
  if (host_has(feature::SSE4_1)) {
    ArchState s;
    s.rdi = DATA_ADDR;
    // 16 bytes of test data (aligned)
    u8 data[] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
                 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10};
    // MOVNTDQA XMM0, [RDI]: 66 0F 38 2A 07
    tests.push_back({"movntdqa xmm0,[rdi]", cat, {0x66, 0x0F, 0x38, 0x2A, 0x07},
                      s, FL_ALL, 0x1, false, {data, data + 16}, 0});
  }

  // =====================================================================
  // 43. GFNI (Galois Field New Instructions)
  // =====================================================================
  cat = "GFNI";

  if (host_has(feature::GFNI)) {
    ArchState s;
    // Use an 8x8 identity-like matrix in XMM1 and some data in XMM0
    s.xmm[0] = xmm_from_u64(0x0102030405060708, 0x090A0B0C0D0E0F10);
    s.xmm[1] = xmm_from_u64(0x8040201008040201, 0x8040201008040201);

    // GF2P8MULB XMM0, XMM1: 66 0F 38 CF C1
    add_xmm("gf2p8mulb xmm0,xmm1", {0x66, 0x0F, 0x38, 0xCF, 0xC1}, s, 0x3);

    // GF2P8AFFINEQB XMM0, XMM1, 0x00: 66 0F 3A CE C1 00
    add_xmm("gf2p8affineqb xmm0,xmm1,0x00", {0x66, 0x0F, 0x3A, 0xCE, 0xC1, 0x00}, s, 0x3);
    // GF2P8AFFINEQB XMM0, XMM1, 0x55: 66 0F 3A CE C1 55
    add_xmm("gf2p8affineqb xmm0,xmm1,0x55", {0x66, 0x0F, 0x3A, 0xCE, 0xC1, 0x55}, s, 0x3);

    // GF2P8AFFINEINVQB XMM0, XMM1, 0x00: 66 0F 3A CF C1 00
    add_xmm("gf2p8affineinvqb xmm0,xmm1,0x00", {0x66, 0x0F, 0x3A, 0xCF, 0xC1, 0x00}, s, 0x3);
    // GF2P8AFFINEINVQB XMM0, XMM1, 0xAA: 66 0F 3A CF C1 AA
    add_xmm("gf2p8affineinvqb xmm0,xmm1,0xAA", {0x66, 0x0F, 0x3A, 0xCF, 0xC1, 0xAA}, s, 0x3);
  }

  // =====================================================================
  // 44. SHA extensions
  // =====================================================================
  cat = "SHA";

  if (host_has(feature::SHA)) {
    ArchState s;
    s.xmm[0] = xmm_from_u64(0x6A09E667BB67AE85, 0x3C6EF372A54FF53A);
    s.xmm[1] = xmm_from_u64(0x510E527F9B05688C, 0x1F83D9AB5BE0CD19);
    s.xmm[2] = xmm_from_u64(0x428A2F9871374491, 0xB5C0FBCFE9B5DBA5);

    // SHA1RNDS4 XMM0, XMM1, 0: NP 0F 3A CC C1 00
    add_xmm("sha1rnds4 xmm0,xmm1,0", {0x0F, 0x3A, 0xCC, 0xC1, 0x00}, with_vector_inputs(s, 0x3), 0x3);
    // SHA1RNDS4 XMM0, XMM1, 1: NP 0F 3A CC C1 01
    add_xmm("sha1rnds4 xmm0,xmm1,1", {0x0F, 0x3A, 0xCC, 0xC1, 0x01}, with_vector_inputs(s, 0x3), 0x3);
    // SHA1RNDS4 XMM0, XMM1, 2: NP 0F 3A CC C1 02
    add_xmm("sha1rnds4 xmm0,xmm1,2", {0x0F, 0x3A, 0xCC, 0xC1, 0x02}, with_vector_inputs(s, 0x3), 0x3);
    // SHA1RNDS4 XMM0, XMM1, 3: NP 0F 3A CC C1 03
    add_xmm("sha1rnds4 xmm0,xmm1,3", {0x0F, 0x3A, 0xCC, 0xC1, 0x03}, with_vector_inputs(s, 0x3), 0x3);

    // SHA1NEXTE XMM0, XMM1: NP 0F 38 C8 C1
    add_xmm("sha1nexte xmm0,xmm1", {0x0F, 0x38, 0xC8, 0xC1}, with_vector_inputs(s, 0x3), 0x3);

    // SHA1MSG1 XMM0, XMM1: NP 0F 38 C9 C1
    add_xmm("sha1msg1 xmm0,xmm1", {0x0F, 0x38, 0xC9, 0xC1}, with_vector_inputs(s, 0x3), 0x3);

    // SHA1MSG2 XMM0, XMM1: NP 0F 38 CA C1
    add_xmm("sha1msg2 xmm0,xmm1", {0x0F, 0x38, 0xCA, 0xC1}, with_vector_inputs(s, 0x3), 0x3);

    // SHA256RNDS2 XMM0, XMM1, <XMM0>: NP 0F 38 CB C1
    // Implicit operand is XMM0 (low 64 bits)
    add_xmm("sha256rnds2 xmm0,xmm1", {0x0F, 0x38, 0xCB, 0xC1}, with_vector_inputs(s, 0x3), 0x3);

    // SHA256RNDS2 with different XMM0 content: use XMM2 as dest to isolate
    // SHA256RNDS2 XMM2, XMM1, <XMM0>: NP 0F 38 CB D1
    add_xmm("sha256rnds2 xmm2,xmm1,<xmm0>", {0x0F, 0x38, 0xCB, 0xD1}, s, 0x7);

    // SHA256MSG1 XMM0, XMM1: NP 0F 38 CC C1
    add_xmm("sha256msg1 xmm0,xmm1", {0x0F, 0x38, 0xCC, 0xC1}, with_vector_inputs(s, 0x3), 0x3);

    // SHA256MSG2 XMM0, XMM1: NP 0F 38 CD C1
    add_xmm("sha256msg2 xmm0,xmm1", {0x0F, 0x38, 0xCD, 0xC1}, with_vector_inputs(s, 0x3), 0x3);
  }

  // =====================================================================
  // 45. FSGSBASE — RDFSBASE/WRFSBASE/RDGSBASE/WRGSBASE
  //     Requires CR4.FSGSBASE (bit 16) = 1
  // =====================================================================
  cat = "FSGSBASE";
  if (host_has(feature::FSGSBASE)) {
    // These instructions require both 64-bit code and CR4.FSGSBASE.
    // The ModR/M memory forms are invalid even at an unmapped address.
    for (u8 op = 0; op < 4; op++) {
      u8 reg = 0xC3 | (op << 3); // rbx
      auto fault = [&](std::string why, std::vector<u8> code, int vector, u64 value = 0) {
        tests.push_back({.name = std::format("fsgsbase /{} {}", op, why), .category = cat,
                         .code = std::move(code), .initial = {.rbx = value, .rdi = GUEST_MEM_SIZE},
                         .expect_fault = true, .expected_vector = vector, .enable_paging = true});
      };
      fault("compat", {0xF3,0x0F,0xAE,reg}, 6);
      tests.back().compat_mode = true;
      fault("disabled", {0xF3,0x48,0x0F,0xAE,reg}, 6, 1ULL << 56);
      tests.back().cr4_override = guest_cr4() & ~CR4_FSGSBASE;
      fault("lock", {0xF0,0xF3,0x0F,0xAE,reg}, 6);
      fault("memory", {0xF3,0x0F,0xAE,u8(7 | (op << 3))}, 6);
      if (op < 2) continue;

      // WRFSBASE and WRGSBASE use the active paging width, even on
      // CPUs supporting LA57 (SDM Vol. 3A §4.5.3).
      for (int bit : {47, 56})
        fault(std::format("noncanonical bit {}", bit), {0xF3,0x48,0x0F,0xAE,reg}, 13, 1ULL << bit);
      const u8 read = reg - 0x10;
      add(std::format("fsgsbase /{} write dword read qword", op),
          {0xF3,0x0F,0xAE,reg, 0xF3,0x48,0x0F,0xAE,read}, {.rbx = 0x01000000DEADBEEF}, FL_ALL);
      add(std::format("fsgsbase /{} write qword read dword", op),
          {0xF3,0x48,0x0F,0xAE,reg, 0xF3,0x0F,0xAE,read}, {.rbx = 0xFFFF8000DEADBEEF}, FL_ALL);
    }

    // WRFSBASE RBX; RDFSBASE RAX — 64-bit round-trip
    // F3 REX.W 0F AE /2 = WRFSBASE r64 (F3 48 0F AE D3: mod=11, reg=010, rm=011=RBX)
    // F3 REX.W 0F AE /0 = RDFSBASE r64 (F3 48 0F AE C0: mod=11, reg=000, rm=000=RAX)
    {
      ArchState s;
      s.rbx = 0x00007F0012345678;  // canonical user-space address
      add("rdfsbase64 round-trip",
          {0xF3, 0x48, 0x0F, 0xAE, 0xD3,   // WRFSBASE RBX
           0xF3, 0x48, 0x0F, 0xAE, 0xC0},   // RDFSBASE RAX
          s, FL_ALL);
    }

    // WRFSBASE EBX; RDFSBASE EAX — 32-bit round-trip (zero-extends)
    // F3 0F AE /2 = WRFSBASE r32 (F3 0F AE D3)
    // F3 0F AE /0 = RDFSBASE r32 (F3 0F AE C0)
    {
      ArchState s;
      s.rbx = 0xDEADBEEF;  // only low 32 bits used
      add("rdfsbase32 round-trip",
          {0xF3, 0x0F, 0xAE, 0xD3,   // WRFSBASE EBX
           0xF3, 0x0F, 0xAE, 0xC0},   // RDFSBASE EAX
          s, FL_ALL);
    }

    // WRGSBASE RBX; RDGSBASE RAX — 64-bit GS round-trip
    // F3 REX.W 0F AE /3 = WRGSBASE r64 (F3 48 0F AE DB: reg=011, rm=011=RBX)
    // F3 REX.W 0F AE /1 = RDGSBASE r64 (F3 48 0F AE C8: reg=001, rm=000=RAX)
    {
      ArchState s;
      s.rbx = 0x00007FFF87654321;
      add("rdgsbase64 round-trip",
          {0xF3, 0x48, 0x0F, 0xAE, 0xDB,   // WRGSBASE RBX
           0xF3, 0x48, 0x0F, 0xAE, 0xC8},   // RDGSBASE RAX
          s, FL_ALL);
    }

    // WRGSBASE EBX; RDGSBASE EAX — 32-bit GS round-trip
    {
      ArchState s;
      s.rbx = 0xCAFEBABE;
      add("rdgsbase32 round-trip",
          {0xF3, 0x0F, 0xAE, 0xDB,   // WRGSBASE EBX
           0xF3, 0x0F, 0xAE, 0xC8},   // RDGSBASE EAX
          s, FL_ALL);
    }
  }

  // =====================================================================
  // XSAVE / XRSTOR
  //   XSAVE [RDI]: 0F AE /4 -> ModRM 00 100 111 = 0x27
  //   XRSTOR [RDI]: 0F AE /5 -> ModRM 00 101 111 = 0x2F
  //   EDX:EAX = component mask (bit 0 = x87, bit 1 = SSE)
  // =====================================================================
  if (host_has(feature::XSAVE)) {
    cat = "XSAVE/XRSTOR";

    // Round-trip: XSAVE then PXOR to clear XMMs, then XRSTOR to restore.
    // Verifies XMM0 and XMM1 survive the round-trip.
    {
      ArchState s = with_xsave_vector_inputs({}, 0x2);
      s.rax = 3;
      s.rdx = 0;
      s.rdi = DATA_ADDR;
      s.rflags = initial_flags();
      s.xmm[0].lo = 0x1234567890ABCDEF;
      s.xmm[0].hi = 0xFEDCBA0987654321;
      s.xmm[1].lo = 0xAAAABBBBCCCCDDDD;
      s.xmm[1].hi = 0xEEEEFFFF00001111;
      // FLD1 takes the x87 component out of its initial configuration:
      // whether XSAVE reports such a component in XSTATE_BV is up to the
      // implementation (SDM Vol.1 §13.6).
      std::vector<u8> code = {
        0xD9, 0xE8,                   // FLD1
        0x0F, 0xAE, 0x27,             // XSAVE [RDI]
        0x66, 0x0F, 0xEF, 0xC0,       // PXOR XMM0, XMM0
        0x66, 0x0F, 0xEF, 0xC9,       // PXOR XMM1, XMM1
        0x0F, 0xAE, 0x2F,             // XRSTOR [RDI]
      };
      TestCase tc;
      tc.name = "xsave+xrstor round-trip (mask=3)";
      tc.category = cat;
      tc.code = std::move(code);
      tc.initial = s;
      tc.flags_mask = FL_ALL;
      tc.xmm_mask = 0x3;
      tc.cmp_mxcsr = true;
      tc.init_data = std::vector<u8>(576, 0);
      fxsave_x87_undefined(tc, 0, X87_XSAVE_NO_ES);  // FSW.ES = 0 after FLD1
      tests.push_back(std::move(tc));
    }

    // Round-trip with mask=2 (SSE only): XMM regs should survive.
    {
      ArchState s = with_xsave_vector_inputs({}, 0x2);
      s.rax = 2;
      s.rdx = 0;
      s.rdi = DATA_ADDR;
      s.rflags = initial_flags();
      s.xmm[0].lo = 0xCAFEBABE12345678;
      s.xmm[0].hi = 0x9876543210FEDCBA;
      s.xmm[5].lo = 0xDEADBEEFDEADBEEF;
      s.xmm[5].hi = 0xFACEFACEFACEFACE;
      std::vector<u8> code = {
        0x0F, 0xAE, 0x27,             // XSAVE [RDI]
        0x66, 0x0F, 0xEF, 0xC0,       // PXOR XMM0, XMM0
        0x66, 0x0F, 0xEF, 0xED,       // PXOR XMM5, XMM5
        0x0F, 0xAE, 0x2F,             // XRSTOR [RDI]
      };
      TestCase tc;
      tc.name = "xsave+xrstor round-trip (mask=2, SSE only)";
      tc.category = cat;
      tc.code = std::move(code);
      tc.initial = s;
      tc.flags_mask = FL_ALL;
      tc.xmm_mask = (1 << 0) | (1 << 5);
      tc.cmp_mxcsr = true;
      tc.init_data = std::vector<u8>(576, 0);
      tests.push_back(std::move(tc));
    }

    // XRSTOR with XSTATE_BV=3: load XMM0 from pre-built XSAVE area.
    {
      ArchState s;
      s.rax = 3;
      s.rdx = 0;
      s.rdi = DATA_ADDR;
      s.rflags = initial_flags();
      std::vector<u8> init_data(576, 0);
      // FCW = 0x037F
      init_data[0] = 0x7F;
      init_data[1] = 0x03;
      // MXCSR = 0x1F80
      init_data[0x18] = 0x80;
      init_data[0x19] = 0x1F;
      // MXCSR_MASK = 0x0002FFFF
      init_data[0x1C] = 0xFF;
      init_data[0x1D] = 0xFF;
      init_data[0x1E] = 0x02;
      // XMM0 at offset 0xA0
      u64 xmm0_lo = 0xCAFEBABE12345678;
      u64 xmm0_hi = 0x9876543210FEDCBA;
      memcpy(init_data.data() + 0xA0, &xmm0_lo, 8);
      memcpy(init_data.data() + 0xA8, &xmm0_hi, 8);
      // XSTATE_BV = 3
      init_data[0x200] = 3;
      TestCase tc;
      tc.name = "xrstor restore (xstate_bv=3)";
      tc.category = cat;
      tc.code = {0x0F, 0xAE, 0x2F};
      tc.initial = s;
      tc.flags_mask = FL_ALL;
      tc.xmm_mask = 0x1;
      tc.cmp_mxcsr = true;
      tc.init_data = std::move(init_data);
      tests.push_back(std::move(tc));
    }

    // XRSTOR with XSTATE_BV=0: SSE init path should zero XMM regs.
    {
      ArchState s;
      s.rax = 3;
      s.rdx = 0;
      s.rdi = DATA_ADDR;
      s.rflags = initial_flags();
      std::vector<u8> init_data(576, 0);
      // XSTATE_BV = 0 (all init)
      TestCase tc;
      tc.name = "xrstor init (xstate_bv=0)";
      tc.category = cat;
      tc.code = {0x0F, 0xAE, 0x2F};
      tc.initial = s;
      tc.flags_mask = FL_ALL;
      tc.xmm_mask = 0x1;  // XMM0 should become zero
      tc.init_data = std::move(init_data);
      tests.push_back(std::move(tc));
    }

    // XRSTOR with XSTATE_BV=1 (x87 only): SSE init, XMMs zeroed.
    {
      ArchState s;
      s.rax = 3;
      s.rdx = 0;
      s.rdi = DATA_ADDR;
      s.rflags = initial_flags();
      std::vector<u8> init_data(576, 0);
      init_data[0] = 0x7F;
      init_data[1] = 0x03;
      init_data[0x18] = 0x80;
      init_data[0x19] = 0x1F;
      init_data[0x1C] = 0xFF;
      init_data[0x1D] = 0xFF;
      init_data[0x1E] = 0x02;
      // XSTATE_BV = 1 (x87 valid, SSE not)
      init_data[0x200] = 1;
      TestCase tc;
      tc.name = "xrstor partial (xstate_bv=1, SSE init)";
      tc.category = cat;
      tc.code = {0x0F, 0xAE, 0x2F};
      tc.initial = s;
      tc.flags_mask = FL_ALL;
      tc.xmm_mask = 0x1;  // XMM0 should become zero
      tc.init_data = std::move(init_data);
      tests.push_back(std::move(tc));
    }

    // Round-trip with high XMM registers (XMM8-XMM15, needs REX).
    {
      ArchState s = with_xsave_vector_inputs({}, 0x2);
      s.rax = 3;
      s.rdx = 0;
      s.rdi = DATA_ADDR;
      s.rflags = initial_flags();
      s.xmm[8].lo = 0x8888888888888888;
      s.xmm[8].hi = 0x9999999999999999;
      s.xmm[15].lo = 0xAAAAAAAAAAAAAAAA;
      s.xmm[15].hi = 0xBBBBBBBBBBBBBBBB;
      // PXOR XMM8,XMM8: 66 45 0F EF C0
      // PXOR XMM15,XMM15: 66 45 0F EF FF
      // FLD1 as in the mask=3 round trip above.
      std::vector<u8> code = {
        0xD9, 0xE8,                         // FLD1
        0x0F, 0xAE, 0x27,                   // XSAVE [RDI]
        0x66, 0x45, 0x0F, 0xEF, 0xC0,       // PXOR XMM8, XMM8
        0x66, 0x45, 0x0F, 0xEF, 0xFF,       // PXOR XMM15, XMM15
        0x0F, 0xAE, 0x2F,                   // XRSTOR [RDI]
      };
      TestCase tc;
      tc.name = "xsave+xrstor round-trip (high XMM regs)";
      tc.category = cat;
      tc.code = std::move(code);
      tc.initial = s;
      tc.flags_mask = FL_ALL;
      tc.xmm_mask = (1 << 8) | (1 << 15);
      tc.init_data = std::vector<u8>(576, 0);
      fxsave_x87_undefined(tc, 0, X87_XSAVE_NO_ES);  // FSW.ES = 0 after FLD1
      tests.push_back(std::move(tc));
    }
  }

  // =====================================================================
  // Tests moved from kvm-tests-vex.cpp (non-AVX)
  // =====================================================================

  // =====================================================================
  // BMI2 — bit manipulation instructions (GPR tests)
  // =====================================================================
  cat = "BMI2";
  if (host_has(feature::BMI2)) {
    // BZHI eax, ecx, edx — zero high bits in ecx starting at bit position in edx
    // VEX.NDS.LZ.0F38.W0 F5 /r — C4 E2 68 F5 C1
    // reg=0(eax dest), rm=1(ecx src), vvvv=~2=1101(edx index)
    // byte2: W=0,vvvv=1101,L=0,pp=00 → 0x68
    {
      ArchState s;
      s.rcx = 0xDEADBEEF12345678;
      s.rdx = 16;
      // 32-bit: eax = ecx[31:0] with bits above 16 cleared = 0x5678
      tests.push_back({"bzhi eax,ecx,edx bit16", cat,
                       {0xC4, 0xE2, 0x68, 0xF5, 0xC1}, s,
                       FL_ZF | FL_SF | FL_CF | FL_OF});
    }
    // BZHI with zero index → result=0, ZF=1
    {
      ArchState s;
      s.rcx = 0xFFFFFFFF;
      s.rdx = 0;
      tests.push_back({"bzhi eax,ecx,edx bit0", cat,
                       {0xC4, 0xE2, 0x68, 0xF5, 0xC1}, s,
                       FL_ZF | FL_SF | FL_CF | FL_OF});
    }
    // BZHI 64-bit: rax, rcx, rdx
    // W=1: byte2 = 0b1_1101_0_00 = 0xE8
    {
      ArchState s;
      s.rcx = 0xFFFFFFFFFFFFFFFF;
      s.rdx = 32;
      tests.push_back({"bzhi rax,rcx,rdx bit32", cat,
                       {0xC4, 0xE2, 0xE8, 0xF5, 0xC1}, s,
                       FL_ZF | FL_SF | FL_CF | FL_OF});
    }
    // BZHI with index >= operand size → CF=1, result unchanged
    {
      ArchState s;
      s.rcx = 0x12345678;
      s.rdx = 40;  // >= 32 for W0
      tests.push_back({"bzhi eax,ecx,edx overflow", cat,
                       {0xC4, 0xE2, 0x68, 0xF5, 0xC1}, s,
                       FL_ZF | FL_SF | FL_CF | FL_OF});
    }

    // PDEP eax, ecx, edx — parallel bit deposit
    // VEX.NDS.LZ.F2.0F38.W0 F5 /r — C4 E2 73 F5 C2
    // reg=0(eax dest), vvvv=~1=1110(ecx src), rm=2(edx mask)
    // byte2: W=0,vvvv=1110,L=0,pp=11(F2) → 0x73
    {
      ArchState s;
      s.rcx = 0x000000FF;  // source bits
      s.rdx = 0x55555555;  // mask: every other bit
      tests.push_back({"pdep eax,ecx,edx", cat,
                       {0xC4, 0xE2, 0x73, 0xF5, 0xC2}, s, FL_ALL});
    }
    // PDEP 64-bit
    {
      ArchState s;
      s.rcx = 0x00000000000000FF;
      s.rdx = 0x5555555555555555;
      // W=1: byte2 = 0b1_1110_0_11 = 0xF3
      tests.push_back({"pdep rax,rcx,rdx 64", cat,
                       {0xC4, 0xE2, 0xF3, 0xF5, 0xC2}, s, FL_ALL});
    }

    // PEXT eax, ecx, edx — parallel bit extract
    // VEX.NDS.LZ.F3.0F38.W0 F5 /r — C4 E2 72 F5 C2
    // byte2: W=0,vvvv=1110,L=0,pp=10(F3) → 0x72
    {
      ArchState s;
      s.rcx = 0xAAAAAAAA;  // source
      s.rdx = 0x55555555;  // mask: every other bit
      tests.push_back({"pext eax,ecx,edx", cat,
                       {0xC4, 0xE2, 0x72, 0xF5, 0xC2}, s, FL_ALL});
    }
    // PEXT 64-bit
    {
      ArchState s;
      s.rcx = 0xAAAAAAAAAAAAAAAA;
      s.rdx = 0x5555555555555555;
      // W=1: byte2 = 0b1_1110_0_10 = 0xF2
      tests.push_back({"pext rax,rcx,rdx 64", cat,
                       {0xC4, 0xE2, 0xF2, 0xF5, 0xC2}, s, FL_ALL});
    }

    // MULX ebx, eax, ecx — unsigned multiply EDX * ECX → EBX:EAX
    // VEX.NDD.LZ.F2.0F38.W0 F6 /r — C4 E2 7B F6 D9
    // reg=3(ebx hi), vvvv=~0=1111(eax lo), rm=1(ecx src)
    // byte2: W=0,vvvv=1111,L=0,pp=11(F2) → 0x7B
    // ModRM: mod=11, reg=011, rm=001 → 0xD9
    // Implicit src1 = EDX
    {
      ArchState s;
      s.rdx = 100;
      s.rcx = 200;
      tests.push_back({"mulx ebx,eax,ecx 100*200", cat,
                       {0xC4, 0xE2, 0x7B, 0xF6, 0xD9}, s, FL_ALL});
    }
    // MULX with large values to produce high part
    {
      ArchState s;
      s.rdx = 0xFFFFFFFF;
      s.rcx = 0xFFFFFFFF;
      tests.push_back({"mulx ebx,eax,ecx max32", cat,
                       {0xC4, 0xE2, 0x7B, 0xF6, 0xD9}, s, FL_ALL});
    }
    // MULX 64-bit: W=1, byte2 = 0b1_1111_0_11 = 0xFB
    {
      ArchState s;
      s.rdx = 0x100000000;
      s.rcx = 0x100000000;
      tests.push_back({"mulx rbx,rax,rcx 64", cat,
                       {0xC4, 0xE2, 0xFB, 0xF6, 0xD9}, s, FL_ALL});
    }

    // SARX eax, ecx, edx — arithmetic shift right without flags
    // VEX.NDS.LZ.F3.0F38.W0 F7 /r — C4 E2 6A F7 C1
    // reg=0(eax dest), rm=1(ecx src), vvvv=~2=1101(edx count)
    // byte2: W=0,vvvv=1101,L=0,pp=10(F3) → 0x6A
    {
      ArchState s;
      s.rcx = 0x80000000;  // negative when treated as signed 32-bit
      s.rdx = 4;
      tests.push_back({"sarx eax,ecx,edx", cat,
                       {0xC4, 0xE2, 0x6A, 0xF7, 0xC1}, s, FL_ALL});
    }

    // SHLX eax, ecx, edx — logical shift left without flags
    // VEX.NDS.LZ.66.0F38.W0 F7 /r — C4 E2 69 F7 C1
    // byte2: W=0,vvvv=1101,L=0,pp=01(66) → 0x69
    {
      ArchState s;
      s.rcx = 0x12345678;
      s.rdx = 8;
      tests.push_back({"shlx eax,ecx,edx", cat,
                       {0xC4, 0xE2, 0x69, 0xF7, 0xC1}, s, FL_ALL});
    }

    // SHRX eax, ecx, edx — logical shift right without flags
    // VEX.NDS.LZ.F2.0F38.W0 F7 /r — C4 E2 6B F7 C1
    // byte2: W=0,vvvv=1101,L=0,pp=11(F2) → 0x6B
    {
      ArchState s;
      s.rcx = 0x12345678;
      s.rdx = 8;
      tests.push_back({"shrx eax,ecx,edx", cat,
                       {0xC4, 0xE2, 0x6B, 0xF7, 0xC1}, s, FL_ALL});
    }

    // SARX 64-bit: W=1, byte2 = 0b1_1101_0_10 = 0xEA
    {
      ArchState s;
      s.rcx = 0x8000000000000000;
      s.rdx = 16;
      tests.push_back({"sarx rax,rcx,rdx 64", cat,
                       {0xC4, 0xE2, 0xEA, 0xF7, 0xC1}, s, FL_ALL});
    }

    // SHLX 64-bit: W=1, byte2 = 0b1_1101_0_01 = 0xE9
    {
      ArchState s;
      s.rcx = 0x0000000000000001;
      s.rdx = 63;
      tests.push_back({"shlx rax,rcx,rdx 64", cat,
                       {0xC4, 0xE2, 0xE9, 0xF7, 0xC1}, s, FL_ALL});
    }

    // SHRX 64-bit: W=1, byte2 = 0b1_1101_0_11 = 0xEB
    {
      ArchState s;
      s.rcx = 0x8000000000000000;
      s.rdx = 32;
      tests.push_back({"shrx rax,rcx,rdx 64", cat,
                       {0xC4, 0xE2, 0xEB, 0xF7, 0xC1}, s, FL_ALL});
    }

    // RORX eax, ecx, 4 — rotate right without flags
    // VEX.LZ.F2.0F3A.W0 F0 /r ib — C4 E3 7B F0 C1 04
    // byte1=0xE3 (mmmmm=00011=0F3A), byte2: W=0,vvvv=1111,L=0,pp=11(F2) → 0x7B
    // reg=0(eax dest), rm=1(ecx src), imm=4
    {
      ArchState s;
      s.rcx = 0x12345678;
      tests.push_back({"rorx eax,ecx,4", cat,
                       {0xC4, 0xE3, 0x7B, 0xF0, 0xC1, 0x04}, s, FL_ALL});
    }
    // RORX 64-bit: W=1, byte2 = 0b1_1111_0_11 = 0xFB
    {
      ArchState s;
      s.rcx = 0x123456789ABCDEF0;
      tests.push_back({"rorx rax,rcx,8 64", cat,
                       {0xC4, 0xE3, 0xFB, 0xF0, 0xC1, 0x08}, s, FL_ALL});
    }
  }
  // =====================================================================
  // Indirect JMP/CALL — register and memory operands
  // =====================================================================
  cat = "Indirect JMP";
  {
    // JMP rax: FF E0 — jump to rax (CODE_ADDR + 2 = right after the JMP)
    {
      TestCase tc;
      tc.name = "jmp rax";
      tc.category = cat;
      tc.code = {0xFF, 0xE0};
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.rax = CODE_ADDR + 2;  // target = after JMP
      tc.flags_mask = FL_ALL;
      tests.push_back(std::move(tc));
    }

    // JMP rax skipping bytes: FF E0 CC CC (jump over INT3s)
    {
      TestCase tc;
      tc.name = "jmp rax (skip INT3)";
      tc.category = cat;
      tc.code = {0xFF, 0xE0, 0xCC, 0xCC};  // JMP rax, INT3, INT3
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.rax = CODE_ADDR + 4;  // skip the INT3 bytes
      tc.flags_mask = FL_ALL;
      tests.push_back(std::move(tc));
    }

    // JMP [rdi]: FF 27 — indirect through memory
    {
      TestCase tc;
      tc.name = "jmp [rdi]";
      tc.category = cat;
      tc.code = {0xFF, 0x27, 0xCC, 0xCC};  // JMP [rdi], INT3, INT3
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.rdi = DATA_ADDR;
      // [DATA_ADDR] = CODE_ADDR + 4 (skip JMP and INT3s)
      u64 target = CODE_ADDR + 4;
      tc.init_data.resize(8);
      memcpy(tc.init_data.data(), &target, 8);
      tc.flags_mask = FL_ALL;
      tests.push_back(std::move(tc));
    }

    // CALL rax: FF D0 — push return addr, jump to rax
    // target = CODE_ADDR + 2 (right after CALL), so RET addr = CODE_ADDR+2
    // RSP should decrease by 8
    {
      TestCase tc;
      tc.name = "call rax";
      tc.category = cat;
      tc.code = {0xFF, 0xD0};  // CALL rax
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.rax = CODE_ADDR + 2;  // target = right after CALL (then HLT)
      tc.flags_mask = FL_ALL;
      tests.push_back(std::move(tc));
    }

    // CALL [rdi]: FF 17 — indirect call through memory
    {
      TestCase tc;
      tc.name = "call [rdi]";
      tc.category = cat;
      tc.code = {0xFF, 0x17, 0xCC, 0xCC};  // CALL [rdi], INT3, INT3
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.rdi = DATA_ADDR;
      u64 target2 = CODE_ADDR + 4;
      tc.init_data.resize(8);
      memcpy(tc.init_data.data(), &target2, 8);
      tc.flags_mask = FL_ALL;
      tests.push_back(std::move(tc));
    }

    // CALL rax + RET: call to a RET instruction, verify round-trip.
    // Layout: CALL rax; NOP; NOP; NOP; HLT; RET
    // CALL pushes CODE_ADDR+2, jumps to CODE_ADDR+6 (RET).
    // RET pops CODE_ADDR+2, jumps there. NOPs then HLT.
    {
      TestCase tc;
      tc.name = "call rax + ret";
      tc.category = cat;
      tc.code = {0xFF, 0xD0,           // 0: CALL rax (2 bytes)
                 0x90, 0x90, 0x90,     // 2: NOP NOP NOP (landing pad)
                 0xF4,                 // 5: HLT (stop after return)
                 0xC3};                // 6: RET (target of CALL)
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.rax = CODE_ADDR + 6;  // point to the RET
      tc.flags_mask = FL_ALL;
      tests.push_back(std::move(tc));
    }
  }

  // =====================================================================
  // FP conversion edge cases
  // =====================================================================
  cat = "FP conv edge";
  {
    auto add_xmm = [&](const char *name, std::vector<u8> code, ArchState init,
                        u32 xmm_cmp = 0x1) {
      tests.push_back({name, cat, std::move(code), init, FL_ALL, xmm_cmp, false});
    };

    ArchState s;
    s.mxcsr = 0x1F80;  // default MXCSR

    // CVTPS2PD xmm0, xmm1: 0F 5A C1 (convert 2 floats → 2 doubles)
    // Denormal float: 0x00000001 = smallest subnormal
    s.xmm[1] = xmm_from_u32(0x00000001, 0x80000001, 0, 0);  // +denorm, -denorm
    add_xmm("cvtps2pd denormals", {0x0F, 0x5A, 0xC1}, s);

    // CVTPS2PD with NaN: 0x7FC00000 = quiet NaN, 0x7F800001 = signaling NaN
    s.xmm[1] = xmm_from_u32(0x7FC00000, 0x7F800001, 0, 0);
    add_xmm("cvtps2pd NaN", {0x0F, 0x5A, 0xC1}, s);

    // CVTPS2PD with Inf: 0x7F800000 = +Inf, 0xFF800000 = -Inf
    s.xmm[1] = xmm_from_u32(0x7F800000, 0xFF800000, 0, 0);
    add_xmm("cvtps2pd Inf", {0x0F, 0x5A, 0xC1}, s);

    // CVTPS2PD with -0: 0x80000000
    s.xmm[1] = xmm_from_u32(0x80000000, 0x00000000, 0, 0);  // -0, +0
    add_xmm("cvtps2pd neg zero", {0x0F, 0x5A, 0xC1}, s);

    // CVTPD2PS xmm0, xmm1: 66 0F 5A C1 (convert 2 doubles → 2 floats)
    // Large double that loses precision: 1.0 + 2^-24 (just beyond float precision)
    {
      double d1 = 1.0 + ldexp(1.0, -24);  // 1.0000000596... rounds to 1.0f
      double d2 = 1.0e38;                   // large but representable as float
      u64 b1, b2;
      memcpy(&b1, &d1, 8);
      memcpy(&b2, &d2, 8);
      s.xmm[1] = xmm_from_u64(b1, b2);
    }
    add_xmm("cvtpd2ps precision loss", {0x66, 0x0F, 0x5A, 0xC1}, s);

    // CVTSD2SS xmm0, xmm1: F2 0F 5A C1 (convert scalar double → scalar float)
    // Double that's too large for float: ~3.5e38 → +Inf
    {
      double big = 3.5e38;
      u64 bbig;
      memcpy(&bbig, &big, 8);
      s.xmm[0] = xmm_from_u32(0xDEADBEEF, 0xDEADBEEF, 0xDEADBEEF, 0xDEADBEEF);
      s.xmm[1] = xmm_from_u64(bbig, 0);
    }
    add_xmm("cvtsd2ss overflow to inf", {0xF2, 0x0F, 0x5A, 0xC1}, s);

    // CVTSI2SS xmm0, eax: F3 0F 2A C0 (convert int32 → float)
    // Large integer that can't be exactly represented: 2^24 + 1 = 16777217
    s.xmm[0] = {};
    s.rax = 16777217;  // 2^24+1: rounds to 16777216.0f or 16777218.0f
    add_xmm("cvtsi2ss large int", {0xF3, 0x0F, 0x2A, 0xC0}, with_vector_inputs(s, 0x1));

    // CVTSI2SS xmm0, rax: F3 48 0F 2A C0 (convert int64 → float)
    s.rax = (1ULL << 53) + 1;  // just beyond double precision
    add_xmm("cvtsi2ss int64 rounding", {0xF3, 0x48, 0x0F, 0x2A, 0xC0}, with_vector_inputs(s, 0x1));

    // CVTSD2SS round-trip: double → float → double
    // Start with a double that's exactly representable as float
    {
      float f = 1.5f;
      double d = (double)f;
      u64 bd;
      memcpy(&bd, &d, 8);
      s.xmm[1] = xmm_from_u64(bd, 0);
    }
    // CVTSD2SS xmm0, xmm1; CVTSS2SD xmm0, xmm0
    add_xmm("cvtsd2ss+cvtss2sd round-trip",
             {0xF2, 0x0F, 0x5A, 0xC1,   // cvtsd2ss xmm0, xmm1
              0xF3, 0x0F, 0x5A, 0xC0},  // cvtss2sd xmm0, xmm0
             with_vector_inputs(with_gpr_inputs(s, {}), 0x2));
  }

  // =====================================================================
  // PUSH/POP memory operands
  // =====================================================================
  cat = "PUSH/POP mem";
  {
    // PUSH qword [rdi]: FF 37 — push value at [rdi] onto stack
    // Stack is verified by comparing RSP and the value pushed (read via POP rax)
    {
      TestCase tc;
      tc.name = "push qword [rdi]";
      tc.category = cat;
      // push qword [rdi]; pop rax (verify stack content)
      tc.code = {0xFF, 0x37,  // push qword [rdi]
                 0x58};        // pop rax
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.rdi = DATA_ADDR;
      u64 val = 0xDEADBEEFCAFEBABEULL;
      tc.init_data.resize(8);
      memcpy(tc.init_data.data(), &val, 8);
      tc.flags_mask = FL_ALL;
      tests.push_back(std::move(tc));
    }

    // POP qword [rdi]: 8F 07 — pop from stack into memory
    {
      TestCase tc;
      tc.name = "pop qword [rdi]";
      tc.category = cat;
      // push rax; pop qword [rdi]
      tc.code = {0x50,         // push rax
                 0x8F, 0x07};  // pop qword [rdi]
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.rdi = DATA_ADDR;
      tc.initial.rax = 0x123456789ABCDEF0ULL;
      tc.flags_mask = FL_ALL;
      tc.compare_data_len = 8;
      tests.push_back(std::move(tc));
    }

    // PUSH imm16: 66 68 imm16 — push 16-bit immediate
    // Verify stack content via pop
    {
      TestCase tc;
      tc.name = "push imm16 0x1234";
      tc.category = cat;
      // push 0x1234; pop rax
      tc.code = {0x66, 0x68, 0x34, 0x12,  // push 0x1234
                 0x66, 0x58};               // pop ax (16-bit)
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.flags_mask = FL_ALL;
      tests.push_back(std::move(tc));
    }

    // PUSH imm8: 6A imm8 — push sign-extended 8-bit immediate
    {
      TestCase tc;
      tc.name = "push imm8 0xFF (-1)";
      tc.category = cat;
      // push -1; pop rax
      tc.code = {0x6A, 0xFF,  // push -1 (sign-extended to 64-bit)
                 0x58};        // pop rax
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.flags_mask = FL_ALL;
      tests.push_back(std::move(tc));
    }

    // PUSH imm32: 68 imm32 — push sign-extended 32-bit immediate
    {
      TestCase tc;
      tc.name = "push imm32 0x80000000";
      tc.category = cat;
      // push 0x80000000; pop rax (sign-extends to 0xFFFFFFFF80000000)
      tc.code = {0x68, 0x00, 0x00, 0x00, 0x80,  // push 0x80000000
                 0x58};                            // pop rax
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.flags_mask = FL_ALL;
      tests.push_back(std::move(tc));
    }
  }

  // =====================================================================
  // LOCK prefix memory operations — read-modify-write on memory
  // =====================================================================
  cat = "LOCK mem";
  {
    // LOCK ADD [rdi], eax: F0 01 07  (32-bit)
    {
      TestCase tc;
      tc.name = "lock add [rdi],eax 32";
      tc.category = cat;
      tc.code = {0xF0, 0x01, 0x07};
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.rdi = DATA_ADDR;
      tc.initial.rax = 0x100;
      tc.init_data = {0x34, 0x12, 0x00, 0x00};  // [rdi] = 0x1234
      tc.flags_mask = FL_ALL;
      tc.compare_data_len = 4;
      tests.push_back(std::move(tc));
    }

    // LOCK ADD [rdi], rax: F0 48 01 07  (64-bit)
    {
      TestCase tc;
      tc.name = "lock add [rdi],rax 64";
      tc.category = cat;
      tc.code = {0xF0, 0x48, 0x01, 0x07};
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.rdi = DATA_ADDR;
      tc.initial.rax = 0x1000000000ULL;
      tc.init_data = {0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00};
      tc.flags_mask = FL_ALL;
      tc.compare_data_len = 8;
      tests.push_back(std::move(tc));
    }

    // LOCK SUB [rdi], ecx: F0 29 0F  (32-bit)
    {
      TestCase tc;
      tc.name = "lock sub [rdi],ecx 32";
      tc.category = cat;
      tc.code = {0xF0, 0x29, 0x0F};
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.rdi = DATA_ADDR;
      tc.initial.rcx = 1;
      tc.init_data = {0x00, 0x00, 0x00, 0x00};  // 0 - 1 = underflow
      tc.flags_mask = FL_ALL;
      tc.compare_data_len = 4;
      tests.push_back(std::move(tc));
    }

    // LOCK OR [rdi], eax: F0 09 07  (32-bit)
    {
      TestCase tc;
      tc.name = "lock or [rdi],eax 32";
      tc.category = cat;
      tc.code = {0xF0, 0x09, 0x07};
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.rdi = DATA_ADDR;
      tc.initial.rax = 0xFF00FF00;
      tc.init_data = {0x0F, 0x0F, 0x0F, 0x0F};
      tc.flags_mask = FL_ALL;
      tc.compare_data_len = 4;
      tests.push_back(std::move(tc));
    }

    // LOCK AND [rdi], eax: F0 21 07  (32-bit)
    {
      TestCase tc;
      tc.name = "lock and [rdi],eax 32";
      tc.category = cat;
      tc.code = {0xF0, 0x21, 0x07};
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.rdi = DATA_ADDR;
      tc.initial.rax = 0xFF00FF00;
      tc.init_data = {0xAB, 0xCD, 0xEF, 0x12};
      tc.flags_mask = FL_ALL;
      tc.compare_data_len = 4;
      tests.push_back(std::move(tc));
    }

    // LOCK XOR [rdi], eax: F0 31 07  (32-bit)
    {
      TestCase tc;
      tc.name = "lock xor [rdi],eax 32";
      tc.category = cat;
      tc.code = {0xF0, 0x31, 0x07};
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.rdi = DATA_ADDR;
      tc.initial.rax = 0xFFFFFFFF;
      tc.init_data = {0xAA, 0x55, 0xAA, 0x55};
      tc.flags_mask = FL_ALL;
      tc.compare_data_len = 4;
      tests.push_back(std::move(tc));
    }

    // LOCK INC dword [rdi]: F0 FF 07
    {
      TestCase tc;
      tc.name = "lock inc dword [rdi]";
      tc.category = cat;
      tc.code = {0xF0, 0xFF, 0x07};
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.rdi = DATA_ADDR;
      tc.init_data = {0xFF, 0xFF, 0xFF, 0x7F};  // 0x7FFFFFFF → overflow
      tc.flags_mask = FL_ALL;
      tc.compare_data_len = 4;
      tests.push_back(std::move(tc));
    }

    // LOCK DEC dword [rdi]: F0 FF 0F
    {
      TestCase tc;
      tc.name = "lock dec dword [rdi]";
      tc.category = cat;
      tc.code = {0xF0, 0xFF, 0x0F};
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.rdi = DATA_ADDR;
      tc.init_data = {0x00, 0x00, 0x00, 0x00};  // 0 → underflow
      tc.flags_mask = FL_ALL;
      tc.compare_data_len = 4;
      tests.push_back(std::move(tc));
    }

    // LOCK XADD [rdi], eax: F0 0F C1 07
    // Swaps src and dst, then adds. [rdi] += eax, eax gets old [rdi].
    {
      TestCase tc;
      tc.name = "lock xadd [rdi],eax 32";
      tc.category = cat;
      tc.code = {0xF0, 0x0F, 0xC1, 0x07};
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.rdi = DATA_ADDR;
      tc.initial.rax = 10;
      tc.init_data = {0x05, 0x00, 0x00, 0x00};  // [rdi] = 5
      tc.flags_mask = FL_ALL;
      tc.compare_data_len = 4;
      tests.push_back(std::move(tc));
    }

    // LOCK BTS [rdi], eax: F0 0F AB 07
    // Set bit eax in [rdi], CF = old bit value
    {
      TestCase tc;
      tc.name = "lock bts [rdi],eax (bit 3)";
      tc.category = cat;
      tc.code = {0xF0, 0x0F, 0xAB, 0x07};
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.rdi = DATA_ADDR;
      tc.initial.rax = 3;  // set bit 3
      tc.init_data = {0x00, 0x00, 0x00, 0x00};  // bit 3 was 0
      tc.flags_mask = FL_CF_ZF;
      tc.compare_data_len = 4;
      tests.push_back(std::move(tc));
    }

    // LOCK BTR [rdi], eax: F0 0F B3 07
    // Reset bit eax in [rdi], CF = old bit value
    {
      TestCase tc;
      tc.name = "lock btr [rdi],eax (bit 7)";
      tc.category = cat;
      tc.code = {0xF0, 0x0F, 0xB3, 0x07};
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.rdi = DATA_ADDR;
      tc.initial.rax = 7;  // reset bit 7
      tc.init_data = {0xFF, 0x00, 0x00, 0x00};  // bit 7 was 1
      tc.flags_mask = FL_CF_ZF;
      tc.compare_data_len = 4;
      tests.push_back(std::move(tc));
    }

    // LOCK BTC [rdi], eax: F0 0F BB 07
    // Complement bit eax in [rdi], CF = old bit value
    {
      TestCase tc;
      tc.name = "lock btc [rdi],eax (bit 0)";
      tc.category = cat;
      tc.code = {0xF0, 0x0F, 0xBB, 0x07};
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.rdi = DATA_ADDR;
      tc.initial.rax = 0;  // toggle bit 0
      tc.init_data = {0x01, 0x00, 0x00, 0x00};  // bit 0 was 1 → 0
      tc.flags_mask = FL_CF_ZF;
      tc.compare_data_len = 4;
      tests.push_back(std::move(tc));
    }
  }

  // =====================================================================
  // MOVQ store (66 0F D6) + VMOVQ store (VEX.128.66.0F D6)
  // =====================================================================
  cat = "MOVQ store";
  {
    auto add_xmm = [&](const char *name, std::vector<u8> code, ArchState init,
                        u32 xmm_cmp) {
      tests.push_back({name, cat, std::move(code), init, FL_ALL, xmm_cmp, false});
    };

    ArchState s;
    s.xmm[1] = xmm_from_u64(0xDEADBEEFCAFEBABE, 0x1234567890ABCDEF);

    // 66 0F D6 C8: MOVQ xmm0, xmm1 (reg-reg: store low qword of xmm1 to xmm0, zero upper)
    // ModRM: mod=11, reg=1(src), rm=0(dst) → 0xC8
    add_xmm("movq xmm0,xmm1 (66 0F D6)", {0x66, 0x0F, 0xD6, 0xC8}, s, 0x3);

    // VEX.128.66.0F D6: VMOVQ xmm0, xmm1
    // 2-byte VEX: C5 [R̄.vvvv.L.pp]
    // R̄=1, vvvv=1111, L=0, pp=01(66) → 0xF9
    // C5 F9 D6 C8: VMOVQ xmm0, xmm1
    // reg=xmm1(1), rm=xmm0(0): ModRM = mod=11, reg=001, rm=000 → 0xC8
    if (host_has(feature::AVX))
      add_xmm("vmovq xmm0,xmm1 (VEX D6)", {0xC5, 0xF9, 0xD6, 0xC8}, s, 0x3);
  }

  // SDM Vol. 2A pp. 3-513 to 3-531. Use k0 as an ordinary operand.
  // Keep distinct inputs in k1 and k2 and check the full destination
  // after a narrow write, including when the destination aliases k1.
  for (bool compat : {false, true}) {
    ArchState src;
    src.rflags |= FL_ARITH;
    src.kregs[0] = 0xFACEFEEDBEEF6789;
    src.kregs[1] = 0xF123ABCD807FF0E3;
    src.kregs[2] = 0x8F02A349C4A081B5;
    src.rdx = 0xABCDEFFF1234FEDC;
    auto emit = [&](std::string name, std::vector<u8> bytes, ArchState s,
                    u64 addr = 0, int fault = -1) {
      TestCase tc{std::format("{} {}", compat ? 32 : 64, name), "Opmask forms", bytes, s};
      tc.compat_mode = compat;
      if (addr) {
        tc.initial.rdi = addr;
        tc.enable_paging = true;
        tc.init_data = {0x11, 0x84, 0x37, 0xCB, 0xDA, 0x65, 0x44, 0xA8, 0xAA};
      }
      tc.expect_fault = fault >= 0;
      tc.expected_vector = fault;
      tests.push_back(std::move(tc));
    };

    struct Width { char suffix; int bits, pp; bool w; };
    for (Width x : {Width{'B', 8, 1, false}, {'W', 16, 0, false},
                    {'D', 32, 1, true}, {'Q', 64, 0, true}}) {
      struct Op { const char *name; u8 opcode; };
      for (Op op : {Op{"KADD", 0x4A}, {"KAND", 0x41}, {"KANDN", 0x42},
                    {"KOR", 0x45}, {"KXNOR", 0x46}, {"KXOR", 0x47}}) {
        Vex v{.pp = x.pp, .W = x.w, .L = true, .vvvv = 1, .rm = 2, .opcode = op.opcode};
        auto name = std::format("{}{}", op.name, x.suffix);
        emit(name + " k0,k1,k2", v.encode_rr(), src);
        v.reg = 1;
        emit(name + " k1,k1,k2", v.encode_rr(), src);
        emit(name + " memory #UD", v.encode_rm_mem(), src, GUEST_MEM_SIZE, 6);
      }
      Vex v{.pp = x.pp, .W = x.w, .reg = 1, .rm = 2, .opcode = 0x44};
      emit(std::format("KNOT{} k1,k2", x.suffix), v.encode_rr(), src);

      // Set and clear both flags using only low bits. Keep high bits
      // set outside the operand width so that a full-width test fails.
      u64 mask = ~0ULL >> (64 - x.bits);
      for (Op op : {Op{"KTEST", 0x99}, {"KORTEST", 0x98}}) {
        v.opcode = op.opcode;
        for (auto [a, b] : {std::pair<u64, u64>{0, 0}, {1, 1}, {1, 2},
                            {1, 3}, {3, 1}, {1, mask ^ 1}}) {
          ArchState s = src;
          s.kregs[1] = a | ~mask;
          s.kregs[2] = b | ~mask;
          emit(std::format("{}{} {:#x},{:#x}", op.name, x.suffix, a, b), v.encode_rr(), s);
        }
      }
      for (bool left : {false, true}) {
        Vex shift{.mm = 3, .pp = 1, .W = !x.pp, .reg = 1, .rm = 2,
                  .opcode = u8((left ? 0x32 : 0x30) + x.w)};
        for (int count : {0, 1, x.bits - 1, x.bits, x.bits + 1, 255})
          emit(std::format("KSHIFT{}{} {}", left ? 'L' : 'R', x.suffix, count),
               shift.encode_rr_imm(count), src);
      }

      auto move = std::format("KMOV{}", x.suffix);
      v.opcode = 0x90;
      emit(move + " k1,k2", v.encode_rr(), src);
      for (u8 opcode : {0x90, 0x91}) {
        v.opcode = opcode;
        auto name = move + (opcode == 0x90 ? " load" : " store");
        auto code = v.encode_rm_mem();
        u64 last = GUEST_MEM_SIZE - x.bits / 8;
        emit(name, code, src, DATA_ADDR + 1);
        emit(name + " page end", code, src, last);
        emit(name + " over page", code, src, last + 1, 14);
      }
      emit(move + " 91 register #UD", v.encode_rr(), src, 0, 6);
      // The F2 encodings use W for the GPR width. Compatibility
      // mode W1 on both vendors is covered in kvm-tests-compat-avx.
      if (compat && x.bits == 64) continue;
      if (x.w) v.pp = 3;
      v.W = x.bits == 64;
      v.opcode = 0x92;
      emit(move + " from GPR", v.encode_rr(), src);
      v.opcode = 0x93;
      emit(move + " to GPR", v.encode_rr(), src);
      emit(move + " 93 memory #UD", v.encode_rm_mem(), src, GUEST_MEM_SIZE, 6);
    }

    Vex unpack{.pp = 1, .L = true, .vvvv = 1, .rm = 2, .opcode = 0x4B};
    emit("KUNPCKBW", unpack.encode_rr(), src);
    unpack.pp = 0;
    emit("KUNPCKWD", unpack.encode_rr(), src);
    unpack.W = true;
    emit("KUNPCKDQ", unpack.encode_rr(), src);
    unpack.pp = 1;
    emit("KUNPCK reserved W1 66", unpack.encode_rr(), src, 0, 6);
  }

  cat = "K-register ops";
  {
    auto add_flags = [&](const char *name, std::vector<u8> code, ArchState init) {
      tests.push_back({name, cat, std::move(code), init, FL_ALL});
    };

    ArchState s;

    // Set up k1=0xAAAA, k2=0x5555 via KMOVW from GPR
    // We pre-load k-registers using KMOV r32->k then do the operation and read back with KMOV k->r32
    // Since KVM runs all code together, we encode a sequence.

    // Test KORW k3, k1, k2 then KMOVW eax, k3
    // Load k1=0xAAAA: mov eax, 0xAAAA / kmovw k1, eax
    // Load k2=0x5555: mov eax, 0x5555 / kmovw k2, eax
    // KORW k3, k1, k2: C5 EC 45 DB (VEX.256.NP.0F 45: k3=modrm.reg(011), k1=vvvv(001), k2=rm(011))
    // Actually: VEX.NDS.LZ.0F. Let me encode properly.
    // KORW uses VEX.L1.NP.0F.W0 45 /r
    // k3, k1, k2: modrm = 0xCB (mod=11, reg=001(k1), rm=011(k3)) wait...
    // Encoding: KORW k1, k2, k3: reg=dst, vvvv=src1, rm=src2
    // VEX byte1: R̄=1, vvvv=~k1, L=1, pp=00 → 1.1100.1.00 = 0xE4
    // C5 E4 45 D9 = KORW k3, k3, k1? No, need to be more careful.

    // Let me use a simpler approach: just test KORTESTW since it sets flags
    // Load k1=0x5555 via mov eax, 0x5555 / C5 F8 92 C8 (kmovw k1, eax)
    // Load k2=0xAAAA via mov eax, 0xAAAA / C5 F8 92 D0 (kmovw k2, eax)
    // KORTESTW k1, k2: C5 F8 98 CA (VEX.LZ.NP.0F.W0 98, modrm=CA: reg=k1(001), rm=k2(010))
    s.rax = 0x5555;
    s.rdx = 0xAAAA;
    // mov eax, 0x5555 already set. Use: C5 F8 92 C8 = kmovw k1, eax
    // C5 F8 92 D2 = kmovw k2, edx
    // C5 F8 98 CA = kortestw k1, k2
    add_flags("kortestw k1(5555),k2(AAAA) -> k1|k2=FFFF",
      {0xC5, 0xF8, 0x92, 0xC8,  // kmovw k1, eax (0x5555)
       0xC5, 0xF8, 0x92, 0xD2,  // kmovw k2, edx (0xAAAA)
       0xC5, 0xF8, 0x98, 0xCA}, // kortestw k1, k2
      s);

    // KORTESTW with zero result
    s.rax = 0;
    s.rdx = 0;
    add_flags("kortestw k1(0),k2(0) -> ZF=1",
      {0xC5, 0xF8, 0x92, 0xC8,
       0xC5, 0xF8, 0x92, 0xD2,
       0xC5, 0xF8, 0x98, 0xCA},
      s);

    // KTESTW: k1&k2 and ~k1&k2
    s.rax = 0xFFFF;
    s.rdx = 0x00FF;
    add_flags("ktestw k1(FFFF),k2(00FF)",
      {0xC5, 0xF8, 0x92, 0xC8,
       0xC5, 0xF8, 0x92, 0xD2,
       0xC5, 0xF8, 0x99, 0xCA},
      s);

    s.rax = 0x0000;
    s.rdx = 0xFFFF;
    add_flags("ktestw k1(0),k2(FFFF) -> ZF=1",
      {0xC5, 0xF8, 0x92, 0xC8,
       0xC5, 0xF8, 0x92, 0xD2,
       0xC5, 0xF8, 0x99, 0xCA},
      s);

    // --- K-register logical operations ---
    // All use k1, k2 as inputs (loaded via XSAVE), k3 as output (read via KMOVW eax, k3).
    // KMOVW eax, k3 = C5 F8 93 C3

    // KANDW k3, k1, k2: VEX.L1.0F.W0 41 /r
    // k3=reg(011), vvvv=~k1=1110, k2=rm(010) → C5 EC 41 DA
    {
      TestCase tc;
      tc.name = "kandw k3,k1,k2: AAAA & 5555 = 0";
      tc.category = cat;
      tc.code = {0xC5, 0xF4, 0x41, 0xDA,   // kandw k3, k1, k2
                 0xC5, 0xF8, 0x93, 0xC3};   // kmovw eax, k3
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.kregs[1] = 0xAAAA;
      tc.initial.kregs[2] = 0x5555;
      tc.flags_mask = FL_ALL;
      tests.push_back(std::move(tc));
    }

    // KANDW — overlapping bits
    {
      TestCase tc;
      tc.name = "kandw k3,k1,k2: FF00 & 0FF0 = 0F00";
      tc.category = cat;
      tc.code = {0xC5, 0xF4, 0x41, 0xDA,
                 0xC5, 0xF8, 0x93, 0xC3};
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.kregs[1] = 0xFF00;
      tc.initial.kregs[2] = 0x0FF0;
      tc.flags_mask = FL_ALL;
      tests.push_back(std::move(tc));
    }

    // KORW k3, k1, k2: VEX.L1.0F.W0 45 /r → C5 EC 45 DA
    {
      TestCase tc;
      tc.name = "korw k3,k1,k2: AAAA | 5555 = FFFF";
      tc.category = cat;
      tc.code = {0xC5, 0xF4, 0x45, 0xDA,
                 0xC5, 0xF8, 0x93, 0xC3};
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.kregs[1] = 0xAAAA;
      tc.initial.kregs[2] = 0x5555;
      tc.flags_mask = FL_ALL;
      tests.push_back(std::move(tc));
    }

    // KXORW k3, k1, k2: VEX.L1.0F.W0 47 /r → C5 EC 47 DA
    {
      TestCase tc;
      tc.name = "kxorw k3,k1,k2: FFFF ^ 00FF = FF00";
      tc.category = cat;
      tc.code = {0xC5, 0xF4, 0x47, 0xDA,
                 0xC5, 0xF8, 0x93, 0xC3};
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.kregs[1] = 0xFFFF;
      tc.initial.kregs[2] = 0x00FF;
      tc.flags_mask = FL_ALL;
      tests.push_back(std::move(tc));
    }

    // KANDNW k3, k1, k2: VEX.L1.0F.W0 42 /r → C5 EC 42 DA
    // result = ~k1 & k2
    {
      TestCase tc;
      tc.name = "kandnw k3,k1,k2: ~FF00 & 0FF0 = 00F0";
      tc.category = cat;
      tc.code = {0xC5, 0xF4, 0x42, 0xDA,
                 0xC5, 0xF8, 0x93, 0xC3};
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.kregs[1] = 0xFF00;
      tc.initial.kregs[2] = 0x0FF0;
      tc.flags_mask = FL_ALL;
      tests.push_back(std::move(tc));
    }

    // KXNORW k3, k1, k2: VEX.L1.0F.W0 46 /r → C5 EC 46 DA
    // result = ~(k1 ^ k2)
    {
      TestCase tc;
      tc.name = "kxnorw k3,k1,k2: ~(FF00^00FF) = 00FF (lower 16)";
      tc.category = cat;
      tc.code = {0xC5, 0xF4, 0x46, 0xDA,
                 0xC5, 0xF8, 0x93, 0xC3};
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.kregs[1] = 0xFF00;
      tc.initial.kregs[2] = 0x00FF;
      tc.flags_mask = FL_ALL;
      tests.push_back(std::move(tc));
    }

    // KNOTW k3, k1: VEX.L0.0F.W0 44 /r → C5 F8 44 D9
    // dst=k3(011), src=k1(001), vvvv=1111
    {
      TestCase tc;
      tc.name = "knotw k3,k1: ~AAAA = 5555";
      tc.category = cat;
      tc.code = {0xC5, 0xF8, 0x44, 0xD9,
                 0xC5, 0xF8, 0x93, 0xC3};
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.kregs[1] = 0xAAAA;
      tc.flags_mask = FL_ALL;
      tests.push_back(std::move(tc));
    }

    // KUNPCKBW k3, k1, k2: VEX.L1.0F.W0 4B /r → C5 F4 4B DA
    // result = k1[7:0] : k2[7:0] (concatenate low bytes)
    // Use KMOVW preamble to load k1, k2 (XSAVE may not load reliably for this).
    {
      TestCase tc;
      tc.name = "kunpckbw k3,k1,k2: AB:CD = ABCD";
      tc.category = cat;
      tc.code = {0xC5, 0xF8, 0x92, 0xC8,   // kmovw k1, eax (0xAB)
                 0xC5, 0xF8, 0x92, 0xD2,   // kmovw k2, edx (0xCD)
                 0xC5, 0xF5, 0x4B, 0xDA,   // kunpckbw k3, k1, k2 (VEX.L1.66.0F.W0)
                 0xC5, 0xF8, 0x93, 0xC3};  // kmovw eax, k3
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.rax = 0xAB;
      tc.initial.rdx = 0xCD;
      tc.flags_mask = FL_ALL;
      tests.push_back(std::move(tc));
    }

    // KMOVW k1, m16: VEX.L0.0F.W0 90 /r (memory load)
    // Load k1 from [DATA_ADDR] containing 0x1234
    {
      TestCase tc;
      tc.name = "kmovw k1,m16: load 1234h";
      tc.category = cat;
      // mov rdi, DATA_ADDR; kmovw k1, [rdi]; kmovw eax, k1
      tc.code = {0x48, 0xBF, 0x00, 0x10, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,  // mov rdi, 0x11000 (DATA_ADDR)
                 0xC5, 0xF8, 0x90, 0x0F,   // kmovw k1, [rdi]
                 0xC5, 0xF8, 0x93, 0xC1};  // kmovw eax, k1
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.init_data = {0x34, 0x12};  // 0x1234 in little-endian
      tc.flags_mask = FL_ALL;
      tests.push_back(std::move(tc));
    }

    // KMOVW m16, k1: VEX.L0.0F.W0 91 /r (memory store)
    {
      TestCase tc;
      tc.name = "kmovw m16,k1: store BEEF to mem";
      tc.category = cat;
      // mov rdi, DATA_ADDR; kmovw [rdi], k1
      tc.code = {0x48, 0xBF, 0x00, 0x10, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,  // mov rdi, DATA_ADDR
                 0xC5, 0xF8, 0x91, 0x0F};  // kmovw [rdi], k1
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.kregs[1] = 0xBEEF;
      tc.flags_mask = FL_ALL;
      tc.compare_data_len = 2;
      tests.push_back(std::move(tc));
    }
  }

  // Exercise each VEX extension separately. Flipping all of them in a
  // sequence may fault on an earlier KMOV, or set the reserved vvvv of
  // an instruction with only two operands.
  {
    ArchState s;
    s.kregs[1] = 0x5A5A;
    s.kregs[2] = 0x0F0F;
    auto extended = [&](const char *name, std::vector<u8> code, bool ud) {
      add(name, std::move(code), s);
      if (ud) {
        tests.back().expect_fault = true;
        tests.back().expected_vector = 6;
      }
    };
    extended("kmovw k1,k2 VEX.R", {0xC5, 0x78, 0x90, 0xCA}, !amd_host());
    extended("kandw k3,k1,k2 VEX.R", {0xC5, 0x74, 0x41, 0xDA}, !amd_host());
    extended("kandw k3,k1,k2 vvvv bit 3", {0xC5, 0xB4, 0x41, 0xDA}, !amd_host());
    extended("knotw k1,k2 VEX.R", {0xC5, 0x78, 0x44, 0xCA}, !amd_host());
    extended("knotw k1,k2 reserved vvvv bit 3", {0xC5, 0xB8, 0x44, 0xCA}, true);
    extended("kortestw k1,k2 VEX.R", {0xC5, 0x78, 0x98, 0xCA}, !amd_host());
    extended("ktestw k1,k2 VEX.R", {0xC5, 0x78, 0x99, 0xCA}, !amd_host());
    extended("kshiftrw k1,k2,3 VEX.R", {0xC4, 0x63, 0xF9, 0x30, 0xCA, 3}, !amd_host());
    extended("kshiftlw k1,k2,3 VEX.R", {0xC4, 0x63, 0xF9, 0x32, 0xCA, 3}, !amd_host());
  }

  // K-register B/D/Q width tests
  {
    // KANDD k2, k2, k2 (dword AND): VEX.L1.66.0F.W1 41 /r
    // C4 E1 ED 41 D2: L=1, pp=01(66), W=1, vvvv=~k2=1101, opcode=41, modrm=D2(k2,k2)
    {
      TestCase tc;
      tc.name = "kandd k2,k2,k2 (32-bit)";
      tc.category = cat;
      tc.code = {0xC4, 0xE1, 0xED, 0x41, 0xD2};
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.kregs[2] = 0x00000000FFFF0000;
      tc.flags_mask = FL_ALL;
      tc.kreg_mask = (1 << 2);
      tests.push_back(std::move(tc));
    }

    // KMOVD EAX, k2 (F2+W0): C5 FB 93 C2
    {
      TestCase tc;
      tc.name = "kmovd eax,k2";
      tc.category = cat;
      tc.code = {0xC5, 0xFB, 0x93, 0xC2};
      tc.initial = {};
      tc.initial.rflags = initial_flags();
      tc.initial.kregs[2] = 0x12345678;
      tc.flags_mask = FL_ALL;
      tests.push_back(std::move(tc));
    }
  }

  // =====================================================================
  // Vector memory stores — verify memory output
  // =====================================================================
  cat = "Vec stores";
  {
    ArchState s;
    s.rdi = DATA_ADDR;
    s.xmm[0] = xmm_from_u64(0x1122334455667788ULL, 0x99AABBCCDDEEFF00ULL);

    // MOVAPS [rdi], xmm0: 0F 29 07
    {
      TestCase tc;
      tc.name = "movaps [rdi],xmm0";
      tc.category = cat;
      tc.code = {0x0F, 0x29, 0x07};
      tc.initial = s;
      tc.flags_mask = FL_ALL;
      tc.xmm_mask = 0;
      tc.compare_data_len = 16;
      tests.push_back(std::move(tc));
    }

    // MOVUPS [rdi], xmm0: 0F 11 07
    {
      TestCase tc;
      tc.name = "movups [rdi],xmm0";
      tc.category = cat;
      tc.code = {0x0F, 0x11, 0x07};
      tc.initial = s;
      tc.flags_mask = FL_ALL;
      tc.xmm_mask = 0;
      tc.compare_data_len = 16;
      tests.push_back(std::move(tc));
    }

    // MOVDQU [rdi], xmm0: F3 0F 7F 07
    {
      TestCase tc;
      tc.name = "movdqu [rdi],xmm0";
      tc.category = cat;
      tc.code = {0xF3, 0x0F, 0x7F, 0x07};
      tc.initial = s;
      tc.flags_mask = FL_ALL;
      tc.xmm_mask = 0;
      tc.compare_data_len = 16;
      tests.push_back(std::move(tc));
    }

    // MOVDQA [rdi], xmm0: 66 0F 7F 07
    {
      TestCase tc;
      tc.name = "movdqa [rdi],xmm0";
      tc.category = cat;
      tc.code = {0x66, 0x0F, 0x7F, 0x07};
      tc.initial = s;
      tc.flags_mask = FL_ALL;
      tc.xmm_mask = 0;
      tc.compare_data_len = 16;
      tests.push_back(std::move(tc));
    }

    // MOVLPS [rdi], xmm0: 0F 13 07 (store low 64 bits)
    {
      TestCase tc;
      tc.name = "movlps [rdi],xmm0";
      tc.category = cat;
      tc.code = {0x0F, 0x13, 0x07};
      tc.initial = s;
      tc.flags_mask = FL_ALL;
      tc.xmm_mask = 0;
      tc.compare_data_len = 8;
      tests.push_back(std::move(tc));
    }

    // MOVHPS [rdi], xmm0: 0F 17 07 (store high 64 bits)
    {
      TestCase tc;
      tc.name = "movhps [rdi],xmm0";
      tc.category = cat;
      tc.code = {0x0F, 0x17, 0x07};
      tc.initial = s;
      tc.flags_mask = FL_ALL;
      tc.xmm_mask = 0;
      tc.compare_data_len = 8;
      tests.push_back(std::move(tc));
    }

    // MOVSS [rdi], xmm0: F3 0F 11 07 (store 32 bits)
    {
      TestCase tc;
      tc.name = "movss [rdi],xmm0";
      tc.category = cat;
      tc.code = {0xF3, 0x0F, 0x11, 0x07};
      tc.initial = s;
      tc.flags_mask = FL_ALL;
      tc.xmm_mask = 0;
      tc.compare_data_len = 4;
      tests.push_back(std::move(tc));
    }

    // MOVSD [rdi], xmm0: F2 0F 11 07 (store 64 bits)
    {
      TestCase tc;
      tc.name = "movsd [rdi],xmm0";
      tc.category = cat;
      tc.code = {0xF2, 0x0F, 0x11, 0x07};
      tc.initial = s;
      tc.flags_mask = FL_ALL;
      tc.xmm_mask = 0;
      tc.compare_data_len = 8;
      tests.push_back(std::move(tc));
    }

    // VMOVAPS [rdi], xmm0: C5 F8 29 07
    if (host_has(feature::AVX)) {
      TestCase tc;
      tc.name = "vmovaps [rdi],xmm0";
      tc.category = cat;
      tc.code = {0xC5, 0xF8, 0x29, 0x07};
      tc.initial = s;
      tc.flags_mask = FL_ALL;
      tc.xmm_mask = 0;
      tc.compare_data_len = 16;
      tests.push_back(std::move(tc));
    }

    // VMOVDQU [rdi], xmm0: C5 FA 7F 07
    if (host_has(feature::AVX)) {
      TestCase tc;
      tc.name = "vmovdqu [rdi],xmm0";
      tc.category = cat;
      tc.code = {0xC5, 0xFA, 0x7F, 0x07};
      tc.initial = s;
      tc.flags_mask = FL_ALL;
      tc.xmm_mask = 0;
      tc.compare_data_len = 16;
      tests.push_back(std::move(tc));
    }

    // The two YMM stores also read XMM1 in their VINSERTF128 preamble.
    s.xmm[1] = xmm_from_u64(0xAAAABBBBCCCCDDDDULL, 0xEEEEFFFF00001111ULL);

    // VMOVAPS [rdi], ymm0: need to set up ymm0 first
    // Use VINSERTF128 ymm0, ymm0, xmm1, 1 (C4 E3 7D 18 C1 01) to set hi half
    if (host_has(feature::AVX)) {
      TestCase tc;
      tc.name = "vmovaps [rdi],ymm0 (32 bytes)";
      tc.category = cat;
      tc.code = {0xC4, 0xE3, 0x7D, 0x18, 0xC1, 0x01,  // vinsertf128 ymm0,ymm0,xmm1,1
                 0xC5, 0xFC, 0x29, 0x07};               // vmovaps [rdi], ymm0
      tc.initial = s;
      tc.flags_mask = FL_ALL;
      tc.xmm_mask = 0;
      tc.compare_data_len = 32;
      tests.push_back(std::move(tc));
    }

    // VMOVDQU [rdi], ymm0: C5 FE 7F 07
    if (host_has(feature::AVX)) {
      TestCase tc;
      tc.name = "vmovdqu [rdi],ymm0 (32 bytes)";
      tc.category = cat;
      tc.code = {0xC4, 0xE3, 0x7D, 0x18, 0xC1, 0x01,  // vinsertf128 ymm0,ymm0,xmm1,1
                 0xC5, 0xFE, 0x7F, 0x07};               // vmovdqu [rdi], ymm0
      tc.initial = s;
      tc.flags_mask = FL_ALL;
      tc.xmm_mask = 0;
      tc.compare_data_len = 32;
      tests.push_back(std::move(tc));
    }
  }

}
