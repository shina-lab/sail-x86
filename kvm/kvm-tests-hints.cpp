// Cache operations, hints and serialization. The hint tests check
// unchanged registers, flags and data. CLZERO writes one cache line.

#include "kvm-harness.h"
#include <cpuid.h>

// AMD APM Vol. 3 pp. 156, 236–239 and 268–269. Exercise the same
// encodings on hosts with the feature absent, including #UD priority.
static void add_amd_cache_tests(std::vector<TestCase> &tests) {
  bool clzero = host_has(feature::CLZERO);
  bool monitor = host_has(feature::MONITORX);
  for (bool compat : {false, true}) {
    auto check = [&](std::string name, std::vector<u8> code, ArchState in, int vec) {
      tests.push_back({.name = (compat ? "32 " : "64 ") + name,
                       .category = "CLZERO and MONITORX", .code = std::move(code), .initial = in,
                       .init_data = std::vector<u8>(192, 0xA5), .expect_fault = vec >= 0,
                       .expected_vector = vec, .compat_mode = compat, .enable_paging = true});
    };
    for (bool narrow : {false, true}) {
      int width = (compat ? 32 : 64) >> narrow;
      std::vector<u8> code{0x0F,0x01,0xFC};
      if (narrow) code.insert(code.begin(), 0x67);
      // A16 truncates to the unmapped low page. A32 discards a
      // noncanonical high half. Surround the chosen line with guards.
      u64 base = DATA_ADDR + 64;
      if (narrow && !compat) base |= 1ULL << 63;
      for (int off : {0, 63})
        check(std::format("clzero a{} +{}", width, off), code, {.rax = base + off},
              !clzero ? 6 : width == 16 ? 14 : -1);
      code.back() = 0xFA;
      check(std::format("monitorx a{}", width), code, {.rax = base, .rcx = 0}, monitor ? -1 : 6);
    }
    check("clzero unmapped", {0x0F,0x01,0xFC}, {.rax = 0x20000000}, clzero ? 14 : 6);
    if (!compat)
      check("clzero noncanonical", {0x0F,0x01,0xFC}, {.rax = 1ULL << 63}, clzero ? 13 : 6);
    if (monitor)
      check("monitorx cpuid", {0x0F,0xA2}, {.rax = 5, .rcx = 0}, -1);
    if (!compat)
      check("monitorx noncanonical in KVM", {0x0F,0x01,0xFA}, {.rax = 1ULL << 63, .rcx = 0},
            monitor ? -1 : 6);
    check("monitorx bad extension", {0x0F,0x01,0xFA}, {.rax = DATA_ADDR, .rcx = 1},
          monitor ? 13 : 6);
    check("mcommit disabled", {0xF3,0x0F,0x01,0xFA}, {.rax = DATA_ADDR, .rcx = 0}, 6);
    check("mwaitx zero timer", {0x0F,0x01,0xFB}, {.rax = 0, .rbx = 0, .rcx = 2},
          monitor ? -1 : 6);
    for (unsigned ctl : {0, 1, 2, 3, 4})
      check(std::format("mwaitx ecx={}", ctl), {0x0F,0x01,0xFB},
            {.rax = 0, .rbx = 32, .rcx = ctl}, !monitor ? 6 : ctl == 4 ? 13 : -1);
  }
}

void add_hint_tests(std::vector<TestCase> &tests) {
  add_amd_cache_tests(tests);
  std::string cat;

  // Distinct register values so an unintended write would show.
  const ArchState regs = {
    .rax = 0x1111111111111111, .rbx = 0x2222222222222222, .rcx = 0x3333333333333333,
    .rdx = 0x4444444444444444, .rsi = DATA_ADDR + 0x10, .rdi = DATA_ADDR,
    .rbp = 0x5555555555555555, .r8 = DATA_ADDR + 0x20,
    .r9 = 0x0000700000000000,  // canonical, unmapped
  };
  std::vector<u8> data(64);
  for (int i = 0; i < 64; i++) data[i] = u8(0xA0 + i);

  auto add = [&](const std::string &name, std::vector<u8> code) {
    TestCase tc;
    tc.name = name;
    tc.category = cat;
    tc.code = std::move(code);
    tc.initial = regs;
    tc.flags_mask = FL_ALL;
    tc.init_data = data;
    tc.compare_data_len = 64;
    tests.push_back(std::move(tc));
  };
  auto add_ud = [&](const std::string &name, std::vector<u8> code) {
    TestCase tc;
    tc.name = name;
    tc.category = cat;
    tc.code = std::move(code);
    tc.initial = regs;
    tc.flags_mask = FL_ALL;
    tc.expect_fault = true;
    tc.expected_vector = 6;
    tests.push_back(std::move(tc));
  };

  cat = "PAUSE and PBNDKB";
  for (bool compat : {false, true}) {
    auto check = [&](std::string name, std::vector<u8> code, bool ud = false) {
      auto title = std::format("{} {}", compat ? 32 : 64, name);
      if (ud) add_ud(title, code);
      else add(title, code);
      tests.back().compat_mode = compat;
    };
    check("pause", {0xf3,0x90});
    check("66 pause", {0x66,0xf3,0x90});
    check("lock pause", {0xf0,0xf3,0x90}, true);
    if (!compat) {
      check("pause with REX.W", {0xf3,0x48,0x90});
      // F3 and REX.B together select PAUSE on Emerald Rapids
      // and XCHG on Zen 4. Cover all widths and both prefix orders.
      check("F3 41 90", {0xf3,0x41,0x90});
      check("F3 49 90", {0xf3,0x49,0x90});
      check("F3 4F 90", {0xf3,0x4f,0x90});
      check("66 F3 41 90", {0x66,0xf3,0x41,0x90});
      check("F3 66 41 90", {0xf3,0x66,0x41,0x90});
      check("F2 41 90", {0xf2,0x41,0x90});
      check("F2 49 90", {0xf2,0x49,0x90});
      check("F2 F3 41 90", {0xf2,0xf3,0x41,0x90});
      check("F3 F2 41 90", {0xf3,0xf2,0x41,0x90});
      check("41 F3 90", {0x41,0xf3,0x90});
      check("F3 41 91", {0xf3,0x41,0x91});
      check("F3 49 91", {0xf3,0x49,0x91});
      check("F3 41 97", {0xf3,0x41,0x97});
      check("F3 66 41 91", {0xf3,0x66,0x41,0x91});
    }
    // PBNDKB requires CPUID.07H.01H:EBX[1] and 64-bit mode.
    // Unaligned implicit addresses must not take priority over #UD.
    if (compat || !host_has(7, 1, CPUID_EBX, 1))
      check("pbndkb unavailable", {0x0f,0x01,0xc7}, true);
    check("lock pbndkb", {0xf0,0x0f,0x01,0xc7}, true);
  }

  // Without MPX, each form consumes its whole encoding as a NOP.
  // A data access would fault on the unmapped base even after adding
  // the SIB index and displacement. LOCK remains invalid.
  cat = "MPX disabled";
  for (bool compat : {false, true}) {
    auto check = [&](const char *name, std::vector<u8> code, ArchState input = {}) {
      std::string label = std::format("{} {}", compat ? 32 : 64, name);
      tests.push_back({.name = label, .category = cat, .code = code, .initial = input,
                       .compat_mode = compat, .enable_paging = true});
      code.insert(code.begin(), 0xF0);
      tests.push_back({.name = "lock " + label, .category = cat, .code = std::move(code),
                       .expect_fault = true, .expected_vector = 6,
                       .compat_mode = compat, .enable_paging = true});
    };
    ArchState mem = {.rdi = GUEST_MEM_SIZE};
    ArchState mib = {.rcx = 7, .rdi = GUEST_MEM_SIZE};
    check("bndcl bnd1,reg", {0xF3, 0x0F, 0x1A, 0xC8});
    check("bndcl bnd1,[mem]", {0xF3, 0x0F, 0x1A, 0x0F}, mem);
    check("bndcu bnd1,reg", {0xF2, 0x0F, 0x1A, 0xC8});
    check("bndcu bnd1,[mem]", {0xF2, 0x0F, 0x1A, 0x0F}, mem);
    check("bndcn bnd1,reg", {0xF2, 0x0F, 0x1B, 0xC8});
    check("bndcn bnd1,[mem]", {0xF2, 0x0F, 0x1B, 0x0F}, mem);
    check("bndldx bnd1,mib", {0x0F, 0x1A, 0x4C, 0x0F, 0x10}, mib);
    check("bndmk bnd1,[mem]", {0xF3, 0x0F, 0x1B, 0x0F}, mem);
    check("bndmov bnd1,bnd2", {0x66, 0x0F, 0x1A, 0xCA});
    check("bndmov bnd1,[mem]", {0x66, 0x0F, 0x1A, 0x0F}, mem);
    check("bndmov bnd2,bnd1", {0x66, 0x0F, 0x1B, 0xCA});
    check("bndmov [mem],bnd1", {0x66, 0x0F, 0x1B, 0x0F}, mem);
    check("bndstx mib,bnd1", {0x0F, 0x1B, 0x4C, 0x0F, 0x10}, mib);
  }

  // SDM Vol. 2B pp. 4-414–417, APM Vol. 3 pp. 293–296. Test all
  // locality fields, including reserved slots and the RIP-relative
  // instruction hints. No operand fault may escape a prefetch.
  for (bool compat : {false, true})
  for (u8 op : {0x0D, 0x18})
  for (int hint = 0; hint < 8; hint++) {
    auto check = [&](std::string what, std::vector<u8> code, ArchState state = {},
                     bool ud = false) {
      tests.push_back({.name = std::format("{} 0F {:02X} /{} {}", compat ? 32 : 64, op, hint, what),
                       .category = "Prefetch hints", .code = std::move(code), .initial = state,
                       .expect_fault = ud, .expected_vector = ud ? 6 : -1,
                       .compat_mode = compat, .enable_paging = true});
    };
    u8 field = hint << 3;
    check("unmapped", {0x0F, op, u8(field | 7)}, {.rdi = GUEST_MEM_SIZE});
    check("disp32", {0x0F, op, u8(field | 5), 0x01, 0x23, 0x45, 0x67});
    if (!compat)
      check("noncanonical", {0x0F, op, u8(field | 7)}, {.rdi = 0x1111111111111111});
    check("lock", {0xF0, 0x0F, op, u8(field | 7)}, {}, true);
    // Only AMD rejects the mod=11 form of 0F 0D.
    check("register", {0x0F, op, u8(field | 0xC0)}, {}, op == 0x0D && amd_host());
  }

  // =====================================================================
  // PREFETCHW m8 — 0F 0D /1 (SDM Vol.2B).  The other /r forms of 0F 0D
  // are reserved NOPs (SDM Vol.3B, "Reserved NOP"); the SDM lists no
  // fault but #UD for LOCK, and no CPUID condition.
  // =====================================================================
  cat = "PREFETCHW";
  add("prefetchw [rdi]", {0x0F, 0x0D, 0x0F});
  add("prefetchw [rsi]", {0x0F, 0x0D, 0x0E});
  add("prefetchw [r8] (REX.B)", {0x41, 0x0F, 0x0D, 0x08});
  add("prefetchw [rdi+0x20]", {0x0F, 0x0D, 0x4F, 0x20});
  add("prefetchw [rdi+rcx*8+disp32]", {0x0F, 0x0D, 0x8C, 0xCF, 0x00, 0x10, 0x00, 0x00});
  add("prefetchw [rip+disp32]", {0x0F, 0x0D, 0x0D, 0x00, 0x00, 0x00, 0x00});
  // An unmapped address (r9) and a non-canonical one (rax): hints take
  // no fault.
  add("prefetchw [r9] (unmapped)", {0x41, 0x0F, 0x0D, 0x09});
  add("prefetchw [rax] (non-canonical)", {0x0F, 0x0D, 0x08});
  // Intel reserves /0 as a NOP. AMD defines it as PREFETCH and aliases
  // the reserved hint values to it (APM Vol. 3 p. 293).
  add("0F 0D /0 [rdi] (PREFETCH, reserved NOP)", {0x0F, 0x0D, 0x07});
  add("0F 0D /2 [rdi] (PREFETCHWT1 slot, reserved NOP)", {0x0F, 0x0D, 0x17});
  add("0F 0D /3 [rdi] (reserved NOP)", {0x0F, 0x0D, 0x1F});
  add("0F 0D /7 [rdi] (reserved NOP)", {0x0F, 0x0D, 0x3F});
  // 66/F2/F3 and REX.W prefixes are accepted like on any ModR/M NOP.
  add("66 prefetchw [rdi]", {0x66, 0x0F, 0x0D, 0x0F});
  add("f3 prefetchw [rdi]", {0xF3, 0x0F, 0x0D, 0x0F});
  add("f2 prefetchw [rdi]", {0xF2, 0x0F, 0x0D, 0x0F});
  add("rex.w prefetchw [rdi]", {0x48, 0x0F, 0x0D, 0x0F});
  add_ud("lock prefetchw [rdi] #UD", {0xF0, 0x0F, 0x0D, 0x0F});
  add_ud("lock 0F 0D /0 [rdi] #UD", {0xF0, 0x0F, 0x0D, 0x07});

  // =====================================================================
  // CLDEMOTE m8 — 0F 1C /0.  A hint; on a processor without it (CPUID.7.0:
  // ECX[25] = 0) the encoding is a NOP as well, so it runs on both hosts.
  // =====================================================================
  cat = "CLDEMOTE";
  add("cldemote [rdi]", {0x0F, 0x1C, 0x07});
  add("cldemote [rsi+0x10]", {0x0F, 0x1C, 0x46, 0x10});
  add("cldemote [r8] (REX.B)", {0x41, 0x0F, 0x1C, 0x00});
  add("cldemote [r9] (unmapped)", {0x41, 0x0F, 0x1C, 0x01});
  add("cldemote [rax] (non-canonical)", {0x0F, 0x1C, 0x00});
  add("0F 1C /0 mod=11 (reserved)", {0x0F, 0x1C, 0xC7});
  add("0F 1C /3 [rdi] (reserved NOP)", {0x0F, 0x1C, 0x1F});
  add("66 cldemote [rdi]", {0x66, 0x0F, 0x1C, 0x07});
  add_ud("lock cldemote [rdi] #UD", {0xF0, 0x0F, 0x1C, 0x07});

  // =====================================================================
  // PTWRITE r/m32, r/m64 — F3 (REX.W) 0F AE /4.  It reads its operand for
  // a PTW packet, which the guest's processor trace (off) never makes.
  // "#UD If CPUID.14H.00H:EBX.PTWRITE[4] = 0.  If LOCK prefix is used.  If
  // 66H prefix is used" (SDM Vol.2B PTWRITE, 4-501); leaf 14H exists with
  // CPUID.07H:EBX[25].
  // =====================================================================
  cat = "PTWRITE";
  {
    if (host_has(feature::PT) && host_has(feature::PTWRITE)) {
      add("ptwrite eax", {0xF3, 0x0F, 0xAE, 0xE0});
      add("ptwrite rax (REX.W)", {0xF3, 0x48, 0x0F, 0xAE, 0xE0});
      add("ptwrite dword [rdi]", {0xF3, 0x0F, 0xAE, 0x27});
      add("ptwrite qword [rdi] (REX.W)", {0xF3, 0x48, 0x0F, 0xAE, 0x27});
    } else {
      add_ud("ptwrite eax #UD (no PTWRITE)", {0xF3, 0x0F, 0xAE, 0xE0});
      add_ud("ptwrite dword [rdi] #UD (no PTWRITE)", {0xF3, 0x0F, 0xAE, 0x27});
    }
    add_ud("66 ptwrite eax #UD", {0x66, 0xF3, 0x0F, 0xAE, 0xE0});
    add_ud("lock ptwrite dword [rdi] #UD", {0xF0, 0xF3, 0x0F, 0xAE, 0x27});
  }

  // PTWRITE accesses memory even with tracing off. Distinguish the
  // dword and qword reads at the last mapped page and watch their
  // final byte. Only the CPUID feature permits a data access.
  for (bool compat : {false, true}) for (bool wide : {false, true}) {
    if (compat && wide) continue;
    bool enabled = host_has(feature::PT) && host_has(feature::PTWRITE);
    int bytes = wide ? 8 : 4;
    auto check = [&](std::string name, u64 addr, int fault = -1) -> TestCase & {
      TestCase t{std::format("{} ptwrite{} {}", compat ? 32 : 64, bytes * 8, name),
                 "PTWRITE operand", {0xF3}};
      if (wide) t.code.push_back(0x48);
      t.code.insert(t.code.end(), {0x0F,0xAE,u8(addr ? 0x27 : 0xE0)});
      t.initial = regs;
      t.initial.rdi = addr;
      t.init_data = data;
      t.compat_mode = compat;
      t.enable_paging = true;
      t.expect_fault = !enabled || fault >= 0;
      t.expected_vector = enabled ? fault : 6;
      return tests.emplace_back(std::move(t));
    };
    check("reg", 0);
    check("unaligned", DATA_ADDR + 1);
    check("last", GUEST_MEM_SIZE - bytes);
    check("split", GUEST_MEM_SIZE - bytes + 1, 14);
    if (!compat) check("noncanonical", 0x0100000000000000, 13);
    for (bool last : {false, true}) {
      auto &t = check(last ? "watch last" : "watch next", DATA_ADDR, last ? 1 : -1);
      t.initial.dr[0] = DATA_ADDR + bytes - last;
      t.initial.dr7 = 0x30401;
    }
    for (u8 prefix : {0x66, 0xF0}) {
      auto &code = check(std::format("prefix {:x}", prefix), GUEST_MEM_SIZE, 6).code;
      code.insert(code.begin(), prefix);
    }
  }

  // =====================================================================
  // SERIALIZE — NP 0F 01 E8: no effect on registers, flags or memory.
  // #UD with 66 or LOCK, or where CPUID.7.0:EDX[14] = 0.
  // =====================================================================
  cat = "SERIALIZE";
  if (host_has(feature::SERIALIZE)) {
    add("serialize", {0x0F, 0x01, 0xE8});
    add("serialize; serialize", {0x0F, 0x01, 0xE8, 0x0F, 0x01, 0xE8});
    add("67 64 serialize", {0x67, 0x64, 0x0F, 0x01, 0xE8});
  } else {
    add_ud("serialize without CPUID support #UD", {0x0F, 0x01, 0xE8});
  }
  add_ud("lock serialize #UD", {0xF0, 0x0F, 0x01, 0xE8});
  add_ud("66 serialize #UD", {0x66, 0x0F, 0x01, 0xE8});
  add_ud("67 64 66 serialize #UD", {0x67, 0x64, 0x66, 0x0F, 0x01, 0xE8});
}
