#include "kvm-harness.h"
#include "tsx-profile.h"
#include <cpuid.h>

void add_exception_tests(std::vector<TestCase> &tests) {
  std::string cat;

  auto add_fault = [&](const std::string &name, std::vector<u8> code, ArchState init,
                       int vec) {
    TestCase tc;
    tc.name = name;
    tc.category = cat;
    tc.code = std::move(code);
    tc.initial = init;
    tc.flags_mask = FL_ALL;
    tc.expect_fault = true;
    tc.expected_vector = vec;
    tests.push_back(std::move(tc));
  };

  // =====================================================================
  // Exception/Fault tests
  // =====================================================================

  // ---- #DE (vector 0): Division error ----
  cat = "Exception #DE";

  // DIV by zero — all sizes
  add_fault("div rcx (div by zero, 64-bit)", {0x48, 0xF7, 0xF1},
            {.rax = 42, .rcx = 0, .rdx = 0}, 0);
  add_fault("div ecx (div by zero, 32-bit)", {0xF7, 0xF1},
            {.rax = 42, .rcx = 0, .rdx = 0}, 0);
  add_fault("div cx (div by zero, 16-bit)", {0x66, 0xF7, 0xF1},
            {.rax = 42, .rcx = 0, .rdx = 0}, 0);
  add_fault("div cl (div by zero, 8-bit)", {0xF6, 0xF1},
            {.rax = 42, .rcx = 0}, 0);

  // IDIV by zero — all sizes
  add_fault("idiv rcx (div by zero, 64-bit)", {0x48, 0xF7, 0xF9},
            {.rax = 42, .rcx = 0, .rdx = 0}, 0);
  add_fault("idiv ecx (div by zero, 32-bit)", {0xF7, 0xF9},
            {.rax = 42, .rcx = 0, .rdx = 0}, 0);
  add_fault("idiv cx (div by zero, 16-bit)", {0x66, 0xF7, 0xF9},
            {.rax = 42, .rcx = 0, .rdx = 0}, 0);
  add_fault("idiv cl (div by zero, 8-bit)", {0xF6, 0xF9},
            {.rax = 42, .rcx = 0}, 0);

  // DIV quotient overflow

  // 8-bit: AX=0x100, CL=1 → quotient 256 doesn't fit in AL
  add_fault("div cl (quotient overflow, 8-bit)", {0xF6, 0xF1},
            {.rax = 0x100, .rcx = 1}, 0);

  // 32-bit: EDX:EAX = 0x1_00000000, ECX=1 → quotient overflows 32 bits
  add_fault("div ecx (quotient overflow, 32-bit)", {0xF7, 0xF1},
            {.rax = 0, .rcx = 1, .rdx = 1}, 0);

  // 64-bit: RDX:RAX = 2^64, RCX=1 → quotient overflows 64 bits
  add_fault("div rcx (quotient overflow, 64-bit)", {0x48, 0xF7, 0xF1},
            {.rax = 0, .rcx = 1, .rdx = 1}, 0);

  // DIV quotient overflow — 16-bit
  // DX:AX = 0x10000, CX=1 → quotient 65536 > UINT16_MAX
  add_fault("div cx (quotient overflow, 16-bit)", {0x66, 0xF7, 0xF1},
            {.rax = 0, .rcx = 1, .rdx = 1}, 0);

  // IDIV quotient overflow

  // 8-bit: AX=0x80, CL=1 → quotient 128 > INT8_MAX (127)
  add_fault("idiv cl (quotient overflow, 8-bit)", {0xF6, 0xF9},
            {.rax = 0x80, .rcx = 1}, 0);

  // 32-bit: EDX=0, EAX=0x80000000, ECX=1 → quotient 0x80000000 > INT32_MAX
  add_fault("idiv ecx (quotient overflow, 32-bit)", {0xF7, 0xF9},
            {.rax = 0x80000000, .rcx = 1, .rdx = 0}, 0);

  // 64-bit: RDX=0, RAX=0x8000000000000000, RCX=1
  add_fault("idiv rcx (quotient overflow, 64-bit)", {0x48, 0xF7, 0xF9},
            {.rax = 0x8000000000000000ULL, .rcx = 1, .rdx = 0}, 0);

  // IDIV by -1 overflow: most negative / -1 overflows
  // 32-bit: EDX:EAX = 0xFFFFFFFF:80000000 (-2147483648), ECX=0xFFFFFFFF (-1)
  // quotient would be INT32_MIN / -1 = 2147483648 > INT32_MAX
  add_fault("idiv ecx (INT32_MIN / -1 overflow)", {0xF7, 0xF9},
            {.rax = 0x80000000, .rcx = 0xFFFFFFFF, .rdx = 0xFFFFFFFF}, 0);

  // End an instruction at the last mapped byte and at the 15-byte
  // length limit. Missing encoding bytes should give #PF and #GP,
  // respectively. A complete invalid instruction gives #UD in both.
  auto fetch_boundary = [&](const std::string &name, std::vector<u8> code, bool needs_more) {
    // MOV [RDI],RAX installs the instruction, then JMP RBX executes it.
    assert(code.size() <= sizeof(u64));
    u64 word = 0;
    memcpy((u8 *)&word + sizeof(word) - code.size(), code.data(), code.size());
    add_fault(name + " at page end", {0x48, 0x89, 0x07, 0xFF, 0xE3},
              {.rax = word, .rbx = GUEST_MEM_SIZE - code.size(), .rdi = GUEST_MEM_SIZE - 8},
              needs_more ? 14 : 6);
    tests.back().enable_paging = true;
    code.insert(code.begin(), 15 - code.size(), 0x2E);
    add_fault(name + " at byte 15", std::move(code), {}, needs_more ? 13 : 6);
  };

  const auto tsx = host_tsx_profile();
  cat = "CET and TSX";
  for (bool compat : {false, true}) {
    auto check = [&](std::string name, std::vector<u8> code, int fault = 6, u64 addr = DATA_ADDR) {
      TestCase t{std::format("{} {}", compat ? 32 : 64, name), cat, std::move(code),
                 {.rax=0x87654321, .rdi=addr}};
      t.compat_mode = compat;
      t.enable_paging = true;
      t.expect_fault = fault >= 0;
      t.expected_vector = fault;
      tests.push_back(std::move(t));
    };
    for (bool user : {false, true}) for (bool wide : {false, true}) {
      if (compat && wide) continue;
      std::string name = std::string(user ? "WRUSS" : "WRSS") + (wide ? "Q" : "D");
      std::vector<u8> code;
      if (user) code.push_back(0x66);
      if (wide) code.push_back(0x48);
      code.insert(code.end(), {0x0f, 0x38, u8(user ? 0xf5 : 0xf6), 7});
      check(name + " disabled", code);
      check(name + " unaligned", code, 6, DATA_ADDR + 1);
      check(name + " unmapped", code, 6, GUEST_MEM_SIZE);
      if (!compat) check(name + " noncanonical", code, 6, 1ULL << 60);
      code.back() = 0xc7;
      check(name + " register", code);
    }
    // An active RTM or HLE region is outside this model. On the
    // forced-abort CPU the branch must skip the following UD2.
    if (!tsx.advertised) {
      int abort = tsx.force_abort ? -1 : 6;
      check("XABORT", {0xc6,0xf8,0xa5}, abort);
      check("XBEGIN rel16", {0x66,0xc7,0xf8,2,0,0x0f,0x0b}, abort);
      check("XBEGIN rel32", {0xc7,0xf8,2,0,0,0,0x0f,0x0b}, abort);
      check("XEND", {0x0f,1,0xd5}, tsx.force_abort ? 13 : 6);
      check("XTEST", {0x0f,1,0xd6}, abort);
      check("F2 XABORT", {0xf2,0xc6,0xf8,0xa5}, abort);
      check("F3 XBEGIN", {0xf3,0xc7,0xf8,2,0,0,0,0x0f,0x0b}, abort);
    }
    int tracking = tsx.load_tracking ? -1 : 6;
    check("XSUSLDTRK", {0xf2,0x0f,1,0xe8}, tracking);
    check("XRESLDTRK", {0xf2,0x0f,1,0xe9}, tracking);
    check("66 XSUSLDTRK", {0x66,0xf2,0x0f,1,0xe8}, tracking);
    check("66 XRESLDTRK", {0x66,0xf2,0x0f,1,0xe9}, tracking);
    check("66 XTEST", {0x66,0x0f,1,0xd6});
    check("66 XEND", {0x66,0x0f,1,0xd5});
    check("LOCK XBEGIN", {0xf0,0xc7,0xf8,0,0,0,0});
    check("LOCK XABORT", {0xf0,0xc6,0xf8,0});
    check("LOCK XTEST", {0xf0,0x0f,1,0xd6});
    check("LOCK XSUSLDTRK", {0xf0,0xf2,0x0f,1,0xe8});
    check("LOCK XRESLDTRK", {0xf0,0xf2,0x0f,1,0xe9});
  }
  // SDM Vol. 2D p. 6-23. Without HLE, hints retain the underlying
  // memory operation. Only bit-test modifiers and logical operations
  // have undefined arithmetic flags among the successful cases.
  if (!tsx.advertised) for (bool compat : {false, true}) {
    cat = "HLE hints";
    for (u8 hint : {0xf2, 0xf3}) {
      auto hint_op = [&](std::string name, std::vector<u8> op, u64 flags = FL_ALL, bool lock = true) {
        std::vector<u8> code{hint};
        if (lock) code.push_back(0xf0);
        code.insert(code.end(), op.begin(), op.end());
        for (bool bad : {false, true}) {
          auto label = std::format("{} {} {}{}{}", compat ? 32 : 64,
                                   hint == 0xf2 ? "XACQUIRE" : "XRELEASE",
                                   lock ? "LOCK " : "", name, bad ? " unmapped" : "");
          TestCase t{label, cat, code, {.rax=3, .rbx=5, .rcx=9, .rdx=0,
                                     .rdi=bad ? GUEST_MEM_SIZE : DATA_ADDR}};
          t.compat_mode = compat;
          t.enable_paging = true;
          t.flags_mask = bad ? FL_ALL : flags;
          t.init_data = {3,0,0,0,0,0,0,0};
          t.expect_fault = bad;
          t.expected_vector = bad ? 14 : -1;
          tests.push_back(std::move(t));
        }
      };
      hint_op("ADD", {0x01,7});
      hint_op("ADC", {0x11,7});
      hint_op("AND", {0x21,7}, FL_NO_AF);
      hint_op("BTC", {0x0f,0xbb,7}, FL_CF_ZF | FL_DF);
      hint_op("BTR", {0x0f,0xb3,7}, FL_CF_ZF | FL_DF);
      hint_op("BTS", {0x0f,0xab,7}, FL_CF_ZF | FL_DF);
      hint_op("CMPXCHG", {0x0f,0xb1,0x0f});
      hint_op("CMPXCHG8B", {0x0f,0xc7,0x0f});
      hint_op("DEC", {0xff,0x0f});
      hint_op("INC", {0xff,7});
      hint_op("NEG", {0xf7,0x1f});
      hint_op("NOT", {0xf7,0x17});
      hint_op("OR", {0x09,7}, FL_NO_AF);
      hint_op("SBB", {0x19,7});
      hint_op("SUB", {0x29,7});
      hint_op("XOR", {0x31,7}, FL_NO_AF);
      hint_op("XADD", {0x0f,0xc1,7});
      hint_op("XCHG", {0x87,0x0f});
      hint_op("XCHG", {0x87,0x0f}, FL_ALL, false);
      // SDM p. 6-23 uses F2 F3 F0 and F3 F2 C6 as ordering examples.
      // With HLE absent both orders keep the underlying operation.
      u8 other = hint == 0xf2 ? 0xf3 : 0xf2;
      hint_op("mixed LOCK ADD", {other,0xf0,0x01,7}, FL_ALL, false);
      hint_op("mixed MOV", {other,0xc6,7,0x55}, FL_ALL, false);
      add_fault(std::format("{} {:02x} LOCK XCHG registers", compat ? 32 : 64, hint),
                {hint,0xf0,0x87,0xc1}, {}, 6);
      tests.back().compat_mode = compat;
      if (hint == 0xf3) {
        hint_op("MOV byte", {0x88,0x0f}, FL_ALL, false);
        hint_op("MOV dword", {0x89,0x0f}, FL_ALL, false);
        hint_op("MOV imm8", {0xc6,7,0x55}, FL_ALL, false);
        hint_op("MOV imm32", {0xc7,7,0x55,0x88,0x11,0xaa}, FL_ALL, false);
      }
    }
  }

  // F3 on MOV mem,reg may indicate XRELEASE. F0 remains illegal
  // with either prefix order. Fetch the whole instruction before #UD.
  cat = "HLE hints";
  for (u8 op = 0x88; op <= 0x8e; ++op)
    fetch_boundary(std::format("F3 LOCK {:02x} disp32", op), {0xf3,0xf0,op,0x84,7}, true);
  fetch_boundary("LOCK F3 MOV missing ModRM", {0xf0,0xf3,0x89}, true);
  fetch_boundary("F2 F3 LOCK MOV complete", {0xf2,0xf3,0xf0,0x89,7}, false);
  fetch_boundary("LOCK MOV moffs64", {0xf0,0xa2,0,0,0,0,0,0}, true);
  fetch_boundary("LOCK MOV moffs32", {0xf0,0x67,0xa1,0,0,0,0}, false);
  fetch_boundary("LOCK MOV imm8", {0xf0,0xb0}, true);
  fetch_boundary("LOCK MOV imm16", {0xf0,0x66,0xb8,0,0}, false);
  fetch_boundary("LOCK MOV imm32", {0xf0,0xbf,0,0,0}, true);
  fetch_boundary("LOCK MOV imm64", {0xf0,0x48,0xb8,0,0,0,0}, true);

  cat = "TSX fetch";
  fetch_boundary("LOCK XABORT", {0xf0,0xc6,0xf8}, true);
  fetch_boundary("LOCK XBEGIN", {0xf0,0xc7,0xf8}, true);
  fetch_boundary("LOCK MOV C6", {0xf0,0xc6,0xc0}, true);
  fetch_boundary("LOCK MOV C7", {0xf0,0xc7,0xc0}, true);
  fetch_boundary("LOCK WRSS", {0xf0,0x0f,0x38,0xf6,0x87}, true);
  fetch_boundary("LOCK WRUSS", {0xf0,0x66,0x0f,0x38,0xf5,0x87}, true);
  fetch_boundary("C6 /1", {0xc6,0xc8}, true);
  fetch_boundary("C7 /1", {0xc7,0xc8}, true);
  fetch_boundary("C6 /7", {0xc6,0xf9}, true);
  fetch_boundary("C7 /7", {0xc7,0xf9}, true);
  fetch_boundary("LOCK group7 before ModRM", {0xf0,0x0f,0x01}, true);
  fetch_boundary("LOCK F2 group7 before ModRM", {0xf0,0xf2,0x0f,0x01}, true);
  fetch_boundary("LOCK group7 disp32", {0xf0,0x0f,0x01,0x87}, true);
  fetch_boundary("LOCK missing escape", {0xf0,0x0f,0x38}, true);
  fetch_boundary("LOCK AESENC disp32", {0xf0,0x66,0x0f,0x38,0xdc,0x87}, true);
  fetch_boundary("LOCK ADX disp32", {0xf0,0x66,0x0f,0x38,0xf6,0x87}, true);
  fetch_boundary("LOCK bad escape disp32", {0xf0,0x0f,0x38,0xff,0x87}, true);
  fetch_boundary("XABORT", {0xc6,0xf8}, true);
  fetch_boundary("XBEGIN rel16", {0x66,0xc7,0xf8,1}, true);
  fetch_boundary("XBEGIN rel32", {0xc7,0xf8,1,0,0}, true);
  fetch_boundary("WRSS no ModRM", {0x0f,0x38,0xf6}, true);
  fetch_boundary("WRSS disp32", {0x0f,0x38,0xf6,0x87}, true);
  fetch_boundary("WRUSS no ModRM", {0x66,0x0f,0x38,0xf5}, true);
  fetch_boundary("WRUSS disp32", {0x66,0x0f,0x38,0xf5,0x87}, true);

  cat = "Direct store fetch";
  // Both hosts fetch the entire address even if the feature is absent.
  // End at the opcode, then midway through a SIB + disp32 form.
  auto direct = [&](std::string name, std::vector<u8> code) {
    fetch_boundary(name + " before ModRM", code, true);
    code.insert(code.end(), {0x04,0x25,0,0});
    fetch_boundary(name + " partial disp32", code, true);
  };
  direct("ENQCMD", {0xf2,0x0f,0x38,0xf8});
  direct("ENQCMDS", {0xf3,0x0f,0x38,0xf8});
  direct("MOVDIR64B", {0x66,0x0f,0x38,0xf8});
  direct("MOVDIRI", {0x0f,0x38,0xf9});

  cat = "UD fetch";
  // Both hosts fetch the whole 0F 38 / 0F 3A escape before #UD,
  // including a trailing immediate for 0F 3A. Leave a byte missing,
  // then check complete invalid encodings ending at the boundary.
  fetch_boundary("WRUSS missing 66 SIB", {0x0f,0x38,0xf5,0x04}, true);
  fetch_boundary("WRUSS F3 66 disp8", {0xf3,0x66,0x0f,0x38,0xf5,0x47}, true);
  fetch_boundary("WRUSS missing 66 complete", {0x0f,0x38,0xf5,0x47,0x40}, false);
  fetch_boundary("F3 MOVBE disp8", {0xf3,0x0f,0x38,0xf1,0x47}, true);
  fetch_boundary("reserved 0F 38 disp32", {0x0f,0x38,0xff,0x84,0x25,0,0,0}, true);
  fetch_boundary("reserved 0F 3A disp8", {0x0f,0x3a,0xff,0x47}, true);
  fetch_boundary("reserved 0F 3A imm8", {0x0f,0x3a,0xff,0x47,0x40}, true);
  fetch_boundary("reserved 0F 3A complete", {0x0f,0x3a,0xff,0x47,0x40,0}, false);
  fetch_boundary("LOCK PALIGNR imm8", {0xf0,0x0f,0x3a,0x0f,0xc1}, true);
  fetch_boundary("LOCK PALIGNR complete", {0xf0,0x0f,0x3a,0x0f,0xc1,0}, false);

  // Zen 4 stops after the opcode. Emerald Rapids also fetches
  // ModR/M, SIB and displacement, without reading the data operand.
  for (u8 op : {0xFF, 0xB9}) {
    std::string name = op == 0xFF ? "UD0" : "UD1";
    fetch_boundary(name + " before ModRM", {0x0F, op}, !amd_host());
    fetch_boundary(name + " before SIB", {0x0F, op, 0x04}, !amd_host());
    fetch_boundary(name + " before disp8", {0x0F, op, 0x47}, !amd_host());
    fetch_boundary(name + " partial disp32", {0x0F, op, 0x05, 1, 2, 3}, !amd_host());
    fetch_boundary(name + " SIB partial disp32", {0x0F, op, 0x04, 0x25, 1, 2, 3}, !amd_host());
    fetch_boundary("LOCK " + name + " before SIB", {0xF0, 0x0F, op, 0x04}, !amd_host());
    fetch_boundary(name + " complete register", {0x0F, op, 0xC1}, false);
    fetch_boundary(name + " complete SIB unmapped", {0x0F, op, 0x04, 0x25, 0, 0, 0x30, 0}, false);
    for (int width : {16, 32, 64}) {
      std::vector<u8> code{0x0F, op, 0x07};
      if (width != 32) code.insert(code.begin(), width == 16 ? 0x66 : 0x48);
      add_fault(std::format("{} {} non-canonical", name, width), code, {.rdi = 1ULL << 60}, 6);
      code.back() = 0xC1;
      add_fault(std::format("{} {} register", name, width), code, {}, 6);
    }
  }
  fetch_boundary("UD2", {0x0F, 0x0B}, false);
  fetch_boundary("UDB", {0xD6}, false);

  // SDM Vol. 3B §25.15. In 64-bit mode 82h faults only after
  // fetching the entire Group 1 instruction, including imm8.
  fetch_boundary("82 before ModRM", {0x82}, true);
  fetch_boundary("82 XOR before immediate", {0x82,0x34,0x25,0,0,0x30,0}, true);
  fetch_boundary("82 XOR unmapped", {0x82,0x34,0x25,0,0,0x30,0,1}, false);

  // Reserved three-byte VEX maps (SDM Vol. 2A Table 2-10).
  // Zen 4 fetches ModR/M and the address. Xeon uses the low two
  // map bits to determine how many bytes precede #UD.
  cat = "Reserved VEX fetch";
  for (u8 map : {0,4,5,6,11,31}) {
    auto name = std::format("VEX map {}", map);
    u8 b = 0xe0 | map;
    bool address = amd_host() || (map & 3) != 0;
    bool imm = !amd_host() && (map & 3) == 3;
    fetch_boundary(name + " before opcode", {0xc4,b,0x7a}, address);
    fetch_boundary(name + " LOCK before SIB", {0xf0,0xc4,b,0x7a,0xf6,4}, address);
    fetch_boundary(name + " after ModRM", {0xc4,b,0x7a,0xf6,0xc3}, imm);
    fetch_boundary(name + " complete", {0xc4,b,0x7a,0xf6,0xc3,1}, false);
  }
  // C4 04 25 has the length of LES with a SIB and disp32 on Xeon.
  fetch_boundary("map 4 LES displacement", {0xc4,4,0x25,0xf6,0xc3}, !amd_host());
  fetch_boundary("map 4 LES complete", {0xc4,4,0x25,0xf6,0xc3,0,0}, false);
  fetch_boundary("map 5 no ModRM", {0xc4,0xe5,0x7a,0x77}, amd_host());
  fetch_boundary("map 5 ignore mod", {0xc4,0xe5,0x7a,0x20,4}, amd_host());
  fetch_boundary("map 5 imm8", {0xc4,0xe5,0x7a,0x70,0xc3}, !amd_host());
  fetch_boundary("map 5 rel32", {0x66,0xc4,0xe5,0x79,0x80,0xc3,0,0}, !amd_host());
  fetch_boundary("map 5 complete rel32", {0xc4,0xe5,0x79,0x80,0xc3,0,0,0}, false);

  // An effective REX invalidates VEX (SDM Vol. 2A §2.3.4).
  // Xeon fetches the normal length of these encodings before #UD.
  // On Zen 4 E1-E3 already complete an invalid LES.
  cat = "REX before VEX fetch";
  auto rex_vex = [&](std::string name, std::vector<u8> op, bool supported) {
    if (supported) {
      auto valid = op;
      valid.insert(valid.begin(), {0x48,0x67}); // 67h cancels REX
      tests.push_back({.name = name + " canceled REX", .category = cat,
                       .code = std::move(valid), .initial = {.rcx = 3, .rdx = 0x12345678}});
    }
    op.insert(op.begin(), 0x48);
    fetch_boundary(name + " REX complete", op, false);
    auto prefixed = op;
    prefixed.insert(prefixed.begin(), 0x67); // REX still applies in this order
    fetch_boundary(name + " 67 REX complete", prefixed, false);
    op.pop_back();
    prefixed.pop_back();
    fetch_boundary(name + " REX truncated", op, !amd_host());
    fetch_boundary(name + " 67 REX truncated", prefixed, !amd_host());
  };
  rex_vex("VZEROUPPER", {0xc4,0xe1,0x78,0x77}, host_has(feature::AVX));
  rex_vex("VPXOR", {0xc4,0xe1,0x79,0xef,0xc0}, host_has(feature::AVX));
  rex_vex("VPSHUFD", {0xc4,0xe1,0x79,0x70,0xc0,1}, host_has(feature::AVX));
  rex_vex("SHLX", {0xc4,0xe2,0x71,0xf7,0xc2}, host_has(feature::BMI2));
  rex_vex("RORX", {0xc4,0xe3,0x7b,0xf0,0xc2,1}, host_has(feature::BMI2));
  fetch_boundary("REX before VEX SIB", {0x40,0xc4,0xe2,0x71,0xf7,4}, !amd_host());

  // Both CPUs finish decoding these encodings before rejecting
  // LOCK. Neither may touch the memory operand through RDI first.
  cat = "Invalid LOCK fetch";
  fetch_boundary("LOCK x87 before ModRM", {0xf0,0xdb}, true);
  fetch_boundary("LOCK x87 before displacement", {0xf0,0xd9,0x87}, true);
  fetch_boundary("LOCK FFREEP", {0xf0,0xdf,0xc1}, false);
  fetch_boundary("LOCK PREFETCHW before ModRM", {0xf0,0x0f,0x0d}, true);
  fetch_boundary("LOCK reserved NOP before SIB", {0xf0,0x0f,0x19,0x04}, true);
  fetch_boundary("LOCK NOP before displacement", {0xf0,0x0f,0x1f,0x87}, true);
  fetch_boundary("LOCK reserved NOP complete", {0xf0,0x0f,0x1d,0xf8}, false);
  fetch_boundary("LOCK TEST EAX", {0xF0, 0xA9}, true);
  fetch_boundary("LOCK TEST dword [RAX]", {0xF0, 0xF7, 0x00}, true);
  fetch_boundary("LOCK TEST missing ModRM", {0xF0, 0x85}, true);
  fetch_boundary("LOCK TEST AL", {0xF0, 0xA8}, true);
  fetch_boundary("LOCK TEST AX", {0xF0, 0x66, 0xA9, 1}, true);
  fetch_boundary("LOCK TEST RAX", {0xF0, 0x48, 0xA9, 1, 2, 3}, true);
  fetch_boundary("LOCK TEST r/m8,r8", {0xF0, 0x84}, true);
  fetch_boundary("LOCK TEST r/m32,r32", {0xF0, 0x85, 0x04}, true);
  fetch_boundary("LOCK TEST r/m8,imm8", {0xF0, 0xF6, 0x07}, true);
  fetch_boundary("LOCK TEST r/m16,imm16", {0xF0, 0x66, 0xF7, 0xC0, 1}, true);
  fetch_boundary("LOCK TEST r/m64,imm32", {0xF0, 0x48, 0xF7, 0x07, 1, 2, 3}, true);
  fetch_boundary("LOCK TEST /1", {0xF0, 0xF7, 0x0F}, true);
  fetch_boundary("LOCK BSF", {0xF0, 0x0F, 0xBC, 0x47}, true);
  fetch_boundary("LOCK BSR", {0xF0, 0x0F, 0xBD}, true);
  fetch_boundary("LOCK TZCNT", {0xF0, 0xF3, 0x0F, 0xBC}, true);
  fetch_boundary("LOCK LZCNT", {0xF0, 0xF3, 0x0F, 0xBD, 0x04}, true);
  fetch_boundary("LOCK POPCNT", {0xF0, 0xF3, 0x0F, 0xB8}, true);
  for (u8 base = 0; base < 0x40; base += 8) {
    for (u8 column : {2, 3, 4, 5}) {
      u8 op = base + column;
      fetch_boundary(std::format("LOCK ALU opcode {:02X}", op), {0xF0, op}, true);
    }
  }
  add_fault("LOCK TEST invalid data address", {0xF0, 0xF7, 0x07, 0, 0, 0, 0},
            {.rdi = 1ULL << 60}, 6);
  add_fault("LOCK TZCNT invalid data address", {0xF0, 0xF3, 0x0F, 0xBC, 0x07},
            {.rdi = 1ULL << 60}, 6);

  // Compatibility code installs up to four bytes with MOV [EDI],EAX.
  auto compat_end = [&](const std::string &name, std::vector<u8> code, bool incomplete) {
    assert(code.size() <= sizeof(u32));
    u32 word = 0;
    memcpy((u8 *)&word + sizeof(word) - code.size(), code.data(), code.size());
    add_fault("32 " + name + " at page end", {0x89,0x07,0xff,0xe3},
              {.rax = word, .rbx = GUEST_MEM_SIZE - code.size(), .rdi = GUEST_MEM_SIZE - 4},
              incomplete ? 14 : 6);
    tests.back().compat_mode = true;
    tests.back().enable_paging = true;
  };
  compat_end("LOCK TEST", {0xf0,0xf7,0x00}, true);
  compat_end("LOCK TZCNT", {0xf0,0xf3,0x0f,0xbc}, true);
  cat = "UD fetch";
  compat_end("UD0", {0x0f,0xff,0x04}, !amd_host());
  compat_end("UD1", {0x0f,0xb9,0x05,0}, !amd_host());
  compat_end("UD2", {0x0f,0x0b}, false);

  // ---- #UD (vector 6): Invalid opcode ----
  cat = "Exception #UD";

  add_fault("ud2", {0x0F, 0x0B}, {}, 6);

  // UD1 (0F B9): explicit undefined instruction with ModRM
  add_fault("ud1 (0F B9)", {0x0F, 0xB9, 0xC0}, {}, 6);

  // LOCK ADD RAX, RBX: F0 48 01 D8 — register destination, #UD
  add_fault("lock add rax,rbx (reg dest → #UD)", {0xF0, 0x48, 0x01, 0xD8},
            {}, 6);

  // LOCK CMP [RDI], RAX: F0 48 39 07 — CMP doesn't write, #UD even with mem
  add_fault("lock cmp [rdi],rax (CMP not lockable → #UD)", {0xF0, 0x48, 0x39, 0x07},
            {}, 6);

  // LOCK MOV RAX, RBX: F0 48 89 D8 — MOV is not lockable, #UD
  add_fault("lock mov rax,rbx (non-lockable → #UD)", {0xF0, 0x48, 0x89, 0xD8},
            {}, 6);

  // No scalar shift or rotate accepts LOCK, even with a memory
  // destination or a zero count. Exercise all three count encodings.
  for (bool mem : {false, true}) {
    ArchState s = {.rax = 0x81234567, .rbx = 0xABCD, .rcx = 1, .rdi = DATA_ADDR};
    u8 rm = mem ? 0x07 : 0xC0;
    for (u8 op : {0xC0, 0xC1, 0xD0, 0xD1, 0xD2, 0xD3}) {
      for (int digit = 0; digit < 8; ++digit) {
        std::vector<u8> code = {0xF0, op, u8(rm | (digit << 3))};
        if (op == 0xC0 || op == 0xC1) code.push_back(0);
        add_fault(std::format("lock {:02x} /{} {} #UD", op, digit, mem ? "mem" : "reg"),
                  std::move(code), s, 6);
      }
    }
    for (u8 op : {0xA4, 0xA5, 0xAC, 0xAD}) {
      std::vector<u8> code = {0xF0, 0x0F, op, u8(rm | (3 << 3))};
      if (op == 0xA4 || op == 0xAC) code.push_back(0);
      add_fault(std::format("lock 0f {:02x} {} #UD", op, mem ? "mem" : "reg"),
                std::move(code), s, 6);
    }
  }

  // LOCK NOP: F0 90 — NOP is not lockable, #UD
  add_fault("lock nop (non-lockable → #UD)", {0xF0, 0x90},
            {}, 6);

  // VPCLMULQDQ zmm0, zmm1, zmm2, 0 with EVEX.aaa = 001b: the instruction
  // has no opmask operand, so a mask register is #UD (SDM Vol.2A Table 2-42).
  // Hosts without VPCLMULQDQ #UD on the missing feature instead.
  add_fault("vpclmulqdq zmm {k1} (no opmask → #UD)",
            {0x62, 0xF3, 0x75, 0x49, 0x44, 0xC2, 0x00}, {}, 6);

  // VAESENC zmm0, zmm1, zmm2 with EVEX.aaa = 001b: same rule (VAES has no
  // opmask operand), same #UD on hosts without VAES.
  add_fault("vaesenc zmm {k1} (no opmask → #UD)",
            {0x62, 0xF2, 0x75, 0x49, 0xDC, 0xC2}, {}, 6);

  // Intel rejects ERETS and ERETU with CR4.FRED clear (SDM Vol.2A
  // pp.3-300, 3-304). On AMD these prefixes leave CLAC unchanged
  // (APM Vol.3 Table A-8). Start with AC set to observe the clear.
  for (u8 prefix : {0xF2, 0xF3})
  for (bool compat : {false, true})
  for (bool locked : {false, true}) {
    const bool clac = !locked && amd_host() && host_has(feature::SMAP);
    std::vector<u8> code;
    if (locked) code.push_back(0xF0);
    code.insert(code.end(), {prefix, 0x0F, 0x01, 0xCA});
    auto name = std::format("{} {}{} ({})", compat ? 32 : 64, locked ? "lock " : "",
                            prefix == 0xF2 ? "erets" : "eretu", clac ? "CLAC" : "#UD");
    tests.push_back({.name = name,
                     .category = cat, .code = std::move(code),
                     .initial = {.rflags = initial_flags() | (1ULL << 18)},
                     .expect_fault = !clac, .expected_vector = clac ? -1 : 6,
                     .compat_mode = compat});
  }

  // Prefixed forms of 0F 01, 0F AE and 0F C7 encodings that are distinct
  // instructions of features neither the model nor the guest has: #UD,
  // not the unprefixed instruction they once executed as.  In the SDM a
  // prefix that "NP" or "NFx" forbids "will either cause an invalid-opcode
  // exception (#UD) or result in the encoding for a different instruction"
  // (Vol.2A §3.1.1.1 p.3-2), here one the guest lacks.  The APM's maps
  // give F2h and F3h rows of their own where they select the opcode, and
  // leave these cells of them empty (Vol.3 Table A-8 p.538, 0F 01 /5;
  // Table A-7, Group 9); elsewhere the prefixes "affect only certain
  // string instructions" (Vol.3 §1.2.1 p.6).
  //   - UINTR: CLUI, STUI, TESTUI, UIRET (F3 0F 01 EC-EF) and SENDUIPI (F3
  //     0F C7 /6), #UD with CR4.UINTR = 0 or without the feature; RDPKRU
  //     and WRPKRU, the unprefixed 0F 01 EE and EF, are #UD with CR4.PKE =
  //     0 as well.
  //   - F2 on the NFx opcodes of RDRAND and RDSEED, empty cells of both
  //     maps.
  //   - WAITPKG: TPAUSE, UMONITOR and UMWAIT (66/F3/F2 0F AE /6 with
  //     mod=11), on hosts without the feature.
  add_fault("clui (F3 0F 01 EE → #UD, not RDPKRU)", {0xF3, 0x0F, 0x01, 0xEE}, {}, 6);
  add_fault("stui (F3 0F 01 EF → #UD, not WRPKRU)", {0xF3, 0x0F, 0x01, 0xEF}, {}, 6);
  add_fault("testui (F3 0F 01 ED → #UD)", {0xF3, 0x0F, 0x01, 0xED}, {}, 6);
  add_fault("uiret (F3 0F 01 EC → #UD)", {0xF3, 0x0F, 0x01, 0xEC}, {}, 6);
  // UIRET must fault before reading the return frame at an unmapped
  // address. TESTUI must leave the arithmetic flags untouched on #UD.
  for (bool compat : {false, true}) for (bool lock : {false, true}) {
    for (u8 op : {0xec, 0xed}) {
      std::vector<u8> code;
      if (lock) code.push_back(0xf0);
      code.insert(code.end(), {0xf3,0x0f,0x01,op});
      TestCase tc{std::format("{} {}{}", compat ? 32 : 64, lock ? "lock " : "",
                              op == 0xec ? "uiret" : "testui"), "UINTR disabled", code};
      tc.compat_mode = compat;
      tc.initial.rsp = GUEST_MEM_SIZE;
      tc.enable_paging = true;
      tc.expect_fault = true;
      tc.expected_vector = 6;
      tests.push_back(std::move(tc));
    }
  }
  add_fault("senduipi rbx (F3 0F C7 /6 → #UD, not RDRAND)", {0xF3, 0x0F, 0xC7, 0xF3}, {}, 6);
  add_fault("rdrand rbx with F2 (NFx → #UD)", {0xF2, 0x0F, 0xC7, 0xF3}, {}, 6);
  add_fault("rdseed rbx with F2 (NFx → #UD)", {0xF2, 0x0F, 0xC7, 0xFB}, {}, 6);
  if (!host_has(feature::WAITPKG)) {
    add_fault("tpause ebx (66 0F AE /6 → #UD, not MFENCE)", {0x66, 0x0F, 0xAE, 0xF3}, {}, 6);
    add_fault("umonitor rbx (F3 0F AE /6 → #UD, not MFENCE)", {0xF3, 0x0F, 0xAE, 0xF3}, {}, 6);
    add_fault("umwait ebx (F2 0F AE /6 → #UD, not MFENCE)", {0xF2, 0x0F, 0xAE, 0xF3}, {}, 6);
  }

  // VLDMXCSR/VSTMXCSR are VEX.LZ with vvvv reserved: VEX.L = 1 and
  // vvvv != 1111b are #UD (SDM LDMXCSR/STMXCSR pages).  The #UD comes
  // before the memory operand is read, but RDI still points at the data
  // page: the field variants make these encodings valid, and an RDI of 0
  // would reach the guest's PML4, which the model does not back.
  add_fault("vldmxcsr [rdi] with VEX.L=1 (#UD)", {0xC5, 0xFC, 0xAE, 0x17},
            {.rdi = DATA_ADDR}, 6);
  add_fault("vstmxcsr [rdi] with vvvv=1110b (#UD)", {0xC5, 0xF0, 0xAE, 0x1F},
            {.rdi = DATA_ADDR}, 6);

  // VBROADCASTF32X2 has only 256- and 512-bit forms: EVEX.128 (L'L=00) is #UD.
  add_fault("vbroadcastf32x2 xmm (no 128-bit form → #UD)",
            {0x62, 0xF2, 0x7D, 0x08, 0x19, 0xC1}, {}, 6);

  // ---- #DB (vector 1): Debug exception ----
  cat = "Exception #DB";

  // Successful MOV DR preserves the arithmetic flags on AMD (APM
  // Vol. 3 p. 428). Intel leaves them undefined (SDM Vol. 2B p. 4-35).
  const u64 mov_dr_flags = amd_host() ? FL_ALL : FL_DF;

  // INT1/ICEBP (F1) is a trap: the pushed RIP is past the instruction and
  // DR6 is not modified (SDM Vol.2A INT n/INTO/INT3/INT1; APM Vol.2 §8.2.2:
  // for #DB other than an instruction breakpoint or general detect, "the
  // saved instruction pointer points to the instruction after the one that
  // caused the #DB").
  add_fault("int1 (F1) trap, RIP past the instruction", {0xF1, 0xF4}, {}, 1);
  add_fault("nop; int1 through the IDT", {0x90, 0xF1, 0xF4}, {}, 1);
  tests.back().system_mode = true;

  // Single-step (RFLAGS.TF = 0x100): TF is sampled before each instruction
  // and the trap is taken after it, with the next RIP pushed and DR6.BS set
  // (SDM Vol.3B §20.3.1.4).  RIP and DR6 are compared with the host, except
  // B0-B3, which BS leaves undefined: "When the BS flag is set, any of the
  // other debug status bits also may be set" (§20.2.3 p.20-4), "Other
  // status bits within the DR6 register can be set by the processor along
  // with the BS bit" (APM Vol.2 §13.1.1.3 p.395).  add_step masks them; a
  // case whose instruction hits a data breakpoint compares that bit.
  auto add_step = [&](const std::string &name, std::vector<u8> code, ArchState init,
                      int vec) {
    add_fault(name, std::move(code), init, vec);
    tests.back().undefined.dr6 = 0xF;
  };
  add_step("single-step nop", {0x90, 0xF4}, {.rflags = initial_flags() | 0x100}, 1);
  add_step("single-step jmp (RIP = target)",
           {0xEB, 0x02, 0x90, 0x90, 0xF4}, {.rflags = initial_flags() | 0x100}, 1);
  // MOV SS suppresses its own trap; the following NOP is trapped (§7.8.3).
  add_step("single-step mov ss; nop (trap after the nop)",
           {0x8E, 0xD0, 0x90, 0xF4}, {.rax = 0x10, .rflags = initial_flags() | 0x100}, 1);
  // The instruction that sets TF is not trapped: PUSH 0x102; POPFQ; NOP; NOP.
  add_step("single-step popf setting TF (trap after the next nop)",
           {0x68, 0x02, 0x01, 0x00, 0x00, 0x9D, 0x90, 0x90, 0xF4}, {}, 1);
  // INT3 and INT1 clear TF as part of delivery: no single-step trap follows.
  add_fault("single-step int3 (vector 3, no #DB)", {0xCC, 0xF4}, {.rflags = initial_flags() | 0x100}, 3);
  add_fault("single-step int1 (one #DB, DR6.BS clear)", {0xF1, 0xF4}, {.rflags = initial_flags() | 0x100}, 1);
  // A faulting instruction gets no trap.
  add_fault("single-step ud2 (fault, no #DB)", {0x0F, 0x0B}, {.rflags = initial_flags() | 0x100}, 6);
  add_step("single-step mov dr7", {0x0F, 0x23, 0xF8, 0x90, 0xF4},
           {.rax = 0x400, .rflags = initial_flags() | 0x100}, 1);
  tests.back().flags_mask = mov_dr_flags;
  // Probes whose outcome the SDM leaves to the reader; the host decides.
  add_step("single-step sti; nop (STI shadow and the trap)",
           {0xFB, 0x90, 0xF4}, {.rflags = initial_flags() | 0x100}, -1);
  {
    ArchState s = {.rflags = initial_flags() | 0x100};
    s.dr6 = 0xFFFF0FF3;  // B0/B1 preset, undefined after the trap
    add_step("single-step with DR6.B0/B1 preset", {0x90, 0xF4}, s, -1);
  }
  {
    // POPFQ that clears TF while TF was set at its start: trap after it?
    TestCase tc;
    tc.name = "single-step popf clearing TF";
    tc.category = cat;
    tc.code = {0x9D, 0x90, 0xF4};
    tc.initial = {.rsp = DATA_ADDR + 64, .rflags = initial_flags() | 0x100};
    tc.flags_mask = FL_ALL;
    tc.expect_fault = true;
    tc.expected_vector = -1;
    tc.init_data.assign(72, 0);
    tc.init_data[64] = 0x02;  // RFLAGS image with TF clear
    tc.undefined.dr6 = 0xF;
    tests.push_back(std::move(tc));
  }

  // Instruction breakpoints (DR7 R/Wn = 00, LENn = 00): a fault before the
  // instruction whose first byte is at DRn, so the pushed RIP is that
  // instruction, DR6 reports Bn, and the pushed RF stays 0 (SDM Vol.3B
  // §20.3.1.1).  A case that must not fault is a normal state comparison.
  auto bp_state = [](int n, u64 addr, u64 dr7_bits) {
    ArchState s = {};
    s.dr[n] = addr;
    s.dr7 = dr7_bits;
    return s;
  };
  auto add_no_fault = [&](const std::string &name, std::vector<u8> code,
                          ArchState init, u64 flags_mask = FL_ALL) {
    tests.push_back({name, cat, std::move(code), init, flags_mask, 0, false});
  };
  add_fault("insn bp DR0 (L0) on the second instruction",
            {0x90, 0x90, 0xF4}, bp_state(0, CODE_ADDR + 1, 0x1), 1);
  add_fault("insn bp DR3 (G3) on the third instruction",
            {0x90, 0x90, 0x90, 0xF4}, bp_state(3, CODE_ADDR + 2, 0x80), 1);
  add_fault("insn bp on the first instruction",
            {0x90, 0xF4}, bp_state(0, CODE_ADDR, 0x1), 1);
  add_no_fault("insn bp address set but DR7 disabled",
               {0x90, 0x90, 0xF4}, bp_state(0, CODE_ADDR + 1, 0x0));
  // The address must be the instruction's first byte, prefixes included:
  // "66 90" at +1 matches at its prefix, not at its opcode byte.
  add_fault("insn bp on a prefix byte (66 90)",
            {0x90, 0x66, 0x90, 0xF4}, bp_state(0, CODE_ADDR + 1, 0x1), 1);
  add_no_fault("insn bp on the opcode byte after a prefix (no match)",
               {0x90, 0x66, 0x90, 0xF4}, bp_state(0, CODE_ADDR + 2, 0x1));
  // Intel suppresses the instruction breakpoint after MOV SS (SDM
  // Vol.3A §7.8.3). Zen 4 takes it even natively despite APM Vol.2
  // §8.1.4. Both take the breakpoint one instruction later.
  {
    ArchState s = bp_state(0, CODE_ADDR + 2, 0x1); s.rax = 0x10;
    const char *name = "insn bp on the instruction after mov ss";
    u32 a, b, c, d;
    __get_cpuid(0, &a, &b, &c, &d);
    if (b == signature_AMD_ebx)
      add_fault(name, {0x8E, 0xD0, 0x90, 0xF4}, s, 1);
    else
      add_no_fault(name, {0x8E, 0xD0, 0x90, 0xF4}, s);
    s.dr[0] = CODE_ADDR + 3;
    add_fault("insn bp two instructions after mov ss",
              {0x8E, 0xD0, 0x90, 0xF4}, s, 1);
  }
  // IRETQ transfers RF from its frame: with RF = 1 in the image the
  // breakpoint on the return target is skipped once; with RF = 0 it fires.
  // Frame: push SS(0x10), RSP, RFLAGS(rbx), CS(0x08), RIP(rax); target at +9.
  {
    std::vector<u8> code = {0x6A, 0x10, 0x54, 0x53, 0x6A, 0x08, 0x50, 0x48, 0xCF, 0x90, 0xF4};
    ArchState s = bp_state(0, CODE_ADDR + 9, 0x1);
    s.rax = CODE_ADDR + 9;
    s.rbx = 0x10002;  // RF set
    add_no_fault("insn bp skipped by IRETQ with RF in the frame", code, s);
    s.rbx = 0x2;
    add_fault("insn bp taken after IRETQ without RF", code, s, 1);
  }
  // A matching but disabled DR1 next to enabled DR0: B1 is undefined, as
  // B0-B3 "may or may not be set if the breakpoint is not enabled by the Ln
  // or the Gn flags" (SDM Vol.3B §20.2.3 p.20-4), where the APM clears it
  // (Vol.2 §13.1.1.3 p.394).  A single-step trap taken before a
  // breakpointed instruction: B0 is one of the bits BS leaves undefined.
  {
    ArchState s = bp_state(0, CODE_ADDR + 1, 0x1); s.dr[1] = CODE_ADDR + 1;
    add_fault("insn bp with a matching disabled DR1 alongside", {0x90, 0x90, 0xF4}, s, -1);
    tests.back().undefined.dr6 = 0x2;
    ArchState t = bp_state(0, CODE_ADDR + 1, 0x1); t.rflags = initial_flags() | 0x100;
    add_step("single-step trap before a breakpointed instruction", {0x90, 0x90, 0xF4}, t, -1);
  }

  // Data breakpoints (SDM Vol.3B §20.2.5, §20.3.1.2): R/Wn = 01 for writes,
  // 11 for reads and writes; LENn = 00/01/11/10 for 1/2/4/8 bytes with the
  // low address bits masked.  A trap after the instruction whose access
  // touches any byte of the range, the pushed RIP past the instruction and
  // DR6 reporting Bn.  rdi = DATA_ADDR throughout.
  auto dbp = [&](int n, u64 addr, unsigned rw, unsigned len) {
    ArchState s = {.rdi = DATA_ADDR};
    s.dr[n] = addr;
    s.dr7 = (1ull << (2 * n)) | ((u64)rw << (16 + 4 * n)) | ((u64)len << (18 + 4 * n));
    return s;
  };
  auto dbp_store = [&](int n, u64 addr, unsigned rw, unsigned len) {
    ArchState s = dbp(n, addr, rw, len);
    s.rax = 0;
    return s;
  };
  add_fault("data bp write LEN=1 hit by mov [rdi],al", {0x88, 0x07, 0x90, 0xF4}, dbp_store(0, DATA_ADDR, 1, 0), 1);
  add_fault("data bp R/W LEN=1 hit by mov al,[rdi]", {0x8A, 0x07, 0x90, 0xF4}, dbp(0, DATA_ADDR, 3, 0), 1);
  add_no_fault("data bp write-only not hit by a read", {0x8A, 0x07, 0x90, 0xF4}, dbp(0, DATA_ADDR, 1, 0));
  add_no_fault("data bp LEN=1 at +1 not hit by a byte write at +0", {0x88, 0x07, 0x90, 0xF4}, dbp_store(0, DATA_ADDR + 1, 1, 0));
  add_fault("data bp LEN=1 at +3 hit by a dword write at +0", {0x89, 0x07, 0x90, 0xF4}, dbp_store(0, DATA_ADDR + 3, 1, 0), 1);
  add_no_fault("data bp LEN=1 at +3 not hit by a word write at +0", {0x66, 0x89, 0x07, 0x90, 0xF4}, dbp_store(0, DATA_ADDR + 3, 1, 0));
  add_fault("data bp LEN=4 at +4 hit by a byte write at +7", {0x88, 0x47, 0x07, 0x90, 0xF4}, dbp_store(0, DATA_ADDR + 4, 1, 3), 1);
  add_no_fault("data bp LEN=4 at +4 not hit by a byte write at +8", {0x88, 0x47, 0x08, 0x90, 0xF4}, dbp_store(0, DATA_ADDR + 4, 1, 3));
  add_fault("data bp LEN=4 at unaligned +6 masks to +4: hit by a write at +4", {0x88, 0x47, 0x04, 0x90, 0xF4}, dbp_store(0, DATA_ADDR + 6, 1, 3), 1);
  add_fault("data bp LEN=8 at +8 hit by a byte write at +15", {0x88, 0x47, 0x0F, 0x90, 0xF4}, dbp_store(0, DATA_ADDR + 8, 1, 2), 1);
  add_no_fault("data bp LEN=8 at +8 not hit by a byte write at +16", {0x88, 0x47, 0x10, 0x90, 0xF4}, dbp_store(0, DATA_ADDR + 8, 1, 2));
  {
    ArchState s = dbp_store(0, DATA_ADDR, 1, 0);
    s.dr[1] = DATA_ADDR + 1; s.dr7 |= (1ull << 2) | (1ull << 20);
    add_fault("data bp DR0 and DR1 hit by one word write (B0 and B1)", {0x66, 0x89, 0x07, 0x90, 0xF4}, s, 1);
  }
  {
    ArchState s = bp_state(0, STACK_TOP - 8, 0x1 | (1ULL << 16) | (2ULL << 18));
    s.rax = 0;
    add_fault("data bp LEN=8 on the stack slot hit by push rax", {0x50, 0x90, 0xF4}, s, 1);
  }
  {
    ArchState s = dbp_store(0, DATA_ADDR, 1, 0); s.rflags = initial_flags() | 0x100;
    add_step("data bp with single-step: BS and B0 together", {0x88, 0x07, 0x90, 0xF4}, s, 1);
    tests.back().undefined.dr6 = 0xE;  // B0 is the hit
  }
  {
    // A faulting instruction loses its data breakpoint: divb [rdi] with
    // [rdi] = 0 reads the divisor (a hit) and then raises #DE; DR6 stays.
    TestCase tc;
    tc.name = "data bp lost when the instruction faults (divb [rdi] by zero)";
    tc.category = cat;
    tc.code = {0xF6, 0x37};
    tc.initial = dbp(0, DATA_ADDR, 3, 0);
    tc.initial.rax = 1;
    tc.flags_mask = FL_ALL;
    tc.expect_fault = true;
    tc.expected_vector = 0;
    tc.init_data.assign(16, 0);
    tests.push_back(std::move(tc));
  }
  {
    // MOV SS from memory hitting a read breakpoint: the trap is delivered
    // after the following instruction (§20.3.1.2).
    TestCase tc;
    tc.name = "data bp on mov ss,[rdi] delivered after the next instruction";
    tc.category = cat;
    tc.code = {0x8E, 0x17, 0x90, 0xF4};
    tc.initial = dbp(0, DATA_ADDR, 3, 0);
    tc.flags_mask = FL_ALL;
    tc.expect_fault = true;
    tc.expected_vector = 1;
    tc.init_data = {0x10, 0x00};  // SS selector
    tests.push_back(std::move(tc));
  }
  // Repeated string instructions.  A data breakpoint may be reported after
  // a later iteration than the one that hit, "delivery of the resulting
  // debug exception may be delayed until completion of the corresponding
  // group of iterations" (§20.3.1.2 p.20-10; APM Vol.2 §13.1.1.4 p.397),
  // so the case hits on the last one, and the trap follows the
  // instruction.  Under TF the trap follows each iteration, with RIP back
  // at the instruction if iterations remain. Intel then saves RF = 1
  // (SDM §20.3.1.1), while AMD saves RF = 0 for #DB (APM Vol.2 §8.2.2).
  {
    ArchState s = dbp(0, DATA_ADDR + 3, 1, 0); s.rcx = 4; s.rax = 0x41;
    add_fault("data bp on the last iteration of rep stosb (trap after it)", {0xF3, 0xAA, 0x90, 0xF4}, s, 1);
    ArchState t = {.rax = 0, .rcx = 3, .rdi = DATA_ADDR, .rflags = initial_flags() | 0x100};
    add_step("single-step of rep stosb (trap after the first iteration)", {0xF3, 0xAA, 0x90, 0xF4}, t, 1);
  }

  // General detect (DR7.GD, §20.3.1.3): any MOV DR raises #DB before the
  // access, a fault with DR6.BD, and the processor clears GD on the way to
  // the handler (DR7 is compared).  The SDM's rule (§20.3.1.1) puts RF = 1
  // in the pushed image of this fault, but under KVM every MOV DR is a VM
  // exit that leaves the guest's RF at 0 (Vol.3C §30.3.3) and the #DB is
  // then injected. Compare the entire saved RFLAGS image including RF.
  {
    auto add_gd = [&](const std::string &name, std::vector<u8> code, ArchState init) {
      TestCase tc;
      tc.name = name;
      tc.category = cat;
      tc.code = std::move(code);
      tc.initial = init;
      tc.flags_mask = FL_ALL;
      tc.expect_fault = true;
      tc.expected_vector = 1;
      tests.push_back(std::move(tc));
    };
    ArchState s = {}; s.dr7 = 0x2400;
    add_gd("general detect: mov rax,dr0 with DR7.GD", {0x0F, 0x21, 0xC0, 0xF4}, s);
    s.rax = 0x400;
    add_gd("general detect: mov dr7,rax with DR7.GD", {0x0F, 0x23, 0xF8, 0xF4}, s);
  }
  // A DR6 read into a GPR observes BLD and RTM as well as the
  // breakpoint status. Check each bit after writing through both
  // aliases, including full-width reads in 64-bit mode.
  for (bool compat : {false, true}) {
    for (u8 dr : {4, 6}) {
      for (u64 x : {0u, 0x800u, 0x10000u, 0x10800u, 0xFFFFFFFFu}) {
        u8 write = 0xC0 | (dr << 3);
        u8 read = 0xC1 | ((dr ^ 2) << 3);
        tests.push_back({.name = std::format("{} mov dr{},{:#x} read dr{}", compat ? 32 : 64, dr, x, dr ^ 2),
                         .category = "Move debug status", .code = {0x0F, 0x23, write, 0x0F, 0x21, read},
                         .initial = {.rax = x}, .flags_mask = mov_dr_flags, .compat_mode = compat});
      }
    }
    // DR7.RTM is bit 11, reserved on AMD. Keep GD clear and read
    // through the other alias to observe the entire control register.
    for (u8 dr : {5, 7}) {
      for (u64 x : {0x800u, 0xDC00u, 0xFFFF0000u}) {
        u8 write = 0xC0 | (dr << 3);
        u8 read = 0xC1 | ((dr ^ 2) << 3);
        tests.push_back({.name = std::format("{} mov dr{},{:#x} read dr{}", compat ? 32 : 64, dr, x, dr ^ 2),
                         .category = "Move debug control", .code = {0x0F, 0x23, write, 0x0F, 0x21, read},
                         .initial = {.rax = x}, .flags_mask = mov_dr_flags, .compat_mode = compat});
      }
    }
  }
  // Replace the vector 1 stub with MOV RCX,DR6 followed by HLT.
  // Read DR6 before delivery too. INT 1 is a software interrupt, in
  // contrast to the debug exceptions triggered by INT1, TF and GD.
  for (auto [name, trigger] : std::vector<std::pair<std::string, std::vector<u8>>>{
           {"int 1", {0xCD, 1}},
           {"int1", {0xF1}},
           {"single step", {0x68, 2, 1, 0, 0, 0x9D, 0x90}},
           {"general detect", {0x0F, 0x23, 0xFB, 0x0F, 0x21, 0xC2}}}) {
    std::vector<u8> code = {0xC7, 7, 0x0F, 0x21, 0xF1, 0xF4,
                            0x0F, 0x23, 0xF0, 0x0F, 0x21, 0xF2};
    code.insert(code.end(), trigger.begin(), trigger.end());
    ArchState s = {.rax = 0, .rdi = HANDLER_ADDR + 16};
    if (name == "general detect") s.rbx = 0x2400;
    tests.push_back({.name = "DR6 before and after " + name, .category = "Move debug delivery",
                     .code = std::move(code), .initial = s, .flags_mask = mov_dr_flags,
                     .enable_paging = true, .system_mode = true});
  }
  // MOV to DR6/DR7 in 64-bit mode: a 1 in bits 63:32 is #GP(0) (§20.2.6);
  // otherwise the reserved bits read back as fixed values (compared in the
  // final state).
  {
    ArchState s = {};
    s.rax = 0x100000400ull;
    add_fault("mov dr7,rax with bit 32 set (#GP)", {0x0F, 0x23, 0xF8, 0xF4}, s, 13);
    add_fault("mov dr6,rax with bit 32 set (#GP)", {0x0F, 0x23, 0xF0, 0xF4}, s, 13);
    s.rax = 0x1400;  // bits 10 and 12: bit 10 reads as 1 regardless, bit 12 is dropped
    add_no_fault("mov dr7,rax with reserved bits 10 and 12 (reads back 0x400)",
                 {0x0F, 0x23, 0xF8, 0xF4}, s, mov_dr_flags);
    s.rax = 0xFFFFFFFF;  // low 32 all ones: the status bits are set, the rest fixed
    add_no_fault("mov dr6,rax with all low bits set", {0x0F, 0x23, 0xF0, 0xF4},
                 s, mov_dr_flags);
    s.rax = 0;
    add_no_fault("mov dr6,rax with zero (reserved ones stay)",
                 {0x0F, 0x23, 0xF0, 0xF4}, s, mov_dr_flags);
  }

  // ---- #GP (vector 13): General protection fault ----
  cat = "Exception #GP";

  // SSE MOVAPS/MOVAPD load unaligned
  add_fault("movaps xmm0,[rdi] load (unaligned → #GP)", {0x0F, 0x28, 0x07},
            {.rdi = DATA_ADDR + 1}, 13);
  add_fault("movapd xmm0,[rdi] load (unaligned → #GP)", {0x66, 0x0F, 0x28, 0x07},
            {.rdi = DATA_ADDR + 3}, 13);

  // SSE MOVAPS/MOVAPD store unaligned
  // MOVAPS [RDI], XMM0: 0F 29 07
  add_fault("movaps [rdi],xmm0 store (unaligned → #GP)", {0x0F, 0x29, 0x07},
            {.rdi = DATA_ADDR + 1}, 13);

  // MOVAPD [RDI], XMM0: 66 0F 29 07
  add_fault("movapd [rdi],xmm0 store (unaligned → #GP)", {0x66, 0x0F, 0x29, 0x07},
            {.rdi = DATA_ADDR + 5}, 13);

  // AMD's Misaligned SSE mode: with MXCSR.MM (bit 17) set, "the #GP is
  // inhibited" for a misaligned operand of a legacy load/execute SSE
  // instruction, whereas "(V)MOVAPD, (V)MOVAPS, and (V)MOVDQA" "do not
  // support misaligned accesses" (APM Vol.1 §4.3.2 p.120-121), nor does
  // MOVNTDQA, whose page gives the #GP with no MM condition (APM Vol.4
  // p.321).  MM exists where MXCSR_MASK has bit 17 (§4.2.2 p.118);
  // elsewhere loading it is #GP, as for any reserved bit ("#GP For an
  // attempt to set reserved bits in MXCSR", SDM Vol.2A LDMXCSR 3-539).
  if (host_mxcsr_mask() >> 17 & 1) {
    ArchState s = {.rdi = DATA_ADDR + 1};
    s.mxcsr = 0x1F80 | 1u << 17;
    tests.push_back({"addps xmm0,[rdi] misaligned with MXCSR.MM", cat, {0x0F, 0x58, 0x07},
                     s, FL_ALL, 0x1});
    tests.push_back({"paddd xmm0,[rdi] misaligned with MXCSR.MM", cat, {0x66, 0x0F, 0xFE, 0x07},
                     s, FL_ALL, 0x1});
    add_fault("movaps xmm0,[rdi] misaligned with MXCSR.MM → #GP", {0x0F, 0x28, 0x07}, s, 13);
    add_fault("movdqa xmm0,[rdi] misaligned with MXCSR.MM → #GP", {0x66, 0x0F, 0x6F, 0x07}, s, 13);
    if (host_has(feature::SSE4_1))
      add_fault("movntdqa xmm0,[rdi] misaligned with MXCSR.MM → #GP",
                {0x66, 0x0F, 0x38, 0x2A, 0x07}, s, 13);
  } else {
    TestCase tc;
    tc.name = "ldmxcsr [rdi] with MXCSR.MM (reserved → #GP)";
    tc.category = cat;
    tc.code = {0x0F, 0xAE, 0x17};
    tc.initial = {.rdi = DATA_ADDR};
    tc.init_data = {0x80, 0x1F, 0x02, 0x00};
    tc.flags_mask = FL_ALL;
    tc.expect_fault = true;
    tc.expected_vector = 13;
    tests.push_back(std::move(tc));
  }

  if (host_has(feature::AVX)) {
    // VEX VMOVAPS load unaligned (128-bit)
    // VMOVAPS XMM0, [RDI]: C5 F8 28 07
    add_fault("vmovaps xmm0,[rdi] load (unaligned → #GP)", {0xC5, 0xF8, 0x28, 0x07},
              {.rdi = DATA_ADDR + 1}, 13);

    // VEX VMOVAPS store unaligned (128-bit)
    // VMOVAPS [RDI], XMM0: C5 F8 29 07
    add_fault("vmovaps [rdi],xmm0 store (unaligned → #GP)", {0xC5, 0xF8, 0x29, 0x07},
              {.rdi = DATA_ADDR + 7}, 13);

    // VEX VMOVAPD load unaligned (128-bit)
    // VMOVAPD XMM0, [RDI]: C5 F9 28 07
    add_fault("vmovapd xmm0,[rdi] load (unaligned → #GP)", {0xC5, 0xF9, 0x28, 0x07},
              {.rdi = DATA_ADDR + 2}, 13);

    // VEX VMOVAPS load unaligned (256-bit, 32-byte alignment required)
    // VMOVAPS YMM0, [RDI]: C5 FC 28 07 (VEX.256.NP)
    add_fault("vmovaps ymm0,[rdi] load (16-aligned, not 32 → #GP)", {0xC5, 0xFC, 0x28, 0x07},
              {.rdi = DATA_ADDR + 16}, 13);  // 16-byte aligned but not 32-byte aligned

    // VEX VMOVAPD store unaligned (128-bit)
    // VMOVAPD [RDI], XMM0: C5 F9 29 07
    add_fault("vmovapd [rdi],xmm0 store (unaligned → #GP)", {0xC5, 0xF9, 0x29, 0x07},
              {.rdi = DATA_ADDR + 3}, 13);

    // VEX VMOVAPD load unaligned (256-bit, 32-byte alignment required)
    // VMOVAPD YMM0, [RDI]: C5 FD 28 07
    add_fault("vmovapd ymm0,[rdi] load (16-aligned, not 32 → #GP)", {0xC5, 0xFD, 0x28, 0x07},
              {.rdi = DATA_ADDR + 16}, 13);  // 16-byte aligned but not 32-byte aligned

    // VEX VMOVAPS store unaligned (256-bit)
    // VMOVAPS [RDI], YMM0: C5 FC 29 07
    add_fault("vmovaps [rdi],ymm0 store (16-aligned, not 32 → #GP)", {0xC5, 0xFC, 0x29, 0x07},
              {.rdi = DATA_ADDR + 16}, 13);

    // VEX VMOVAPD store unaligned (256-bit)
    // VMOVAPD [RDI], YMM0: C5 FD 29 07
    add_fault("vmovapd [rdi],ymm0 store (16-aligned, not 32 → #GP)", {0xC5, 0xFD, 0x29, 0x07},
              {.rdi = DATA_ADDR + 16}, 13);

    // VEX VMOVDQA load unaligned (128-bit)
    // VMOVDQA XMM0, [RDI]: C5 F9 6F 07
    add_fault("vmovdqa xmm0,[rdi] load (unaligned → #GP)", {0xC5, 0xF9, 0x6F, 0x07},
              {.rdi = DATA_ADDR + 1}, 13);

    // VEX VMOVDQA store unaligned (128-bit)
    // VMOVDQA [RDI], XMM0: C5 F9 7F 07
    add_fault("vmovdqa [rdi],xmm0 store (unaligned → #GP)", {0xC5, 0xF9, 0x7F, 0x07},
              {.rdi = DATA_ADDR + 1}, 13);

    // VEX VMOVNTDQ store unaligned (128-bit)
    // VMOVNTDQ [RDI], XMM0: C5 F9 E7 07
    add_fault("vmovntdq [rdi],xmm0 store (unaligned → #GP)", {0xC5, 0xF9, 0xE7, 0x07},
              {.rdi = DATA_ADDR + 1}, 13);

    // VEX VMOVNTPS store unaligned (128-bit)
    // VMOVNTPS [RDI], XMM0: C5 F8 2B 07
    add_fault("vmovntps [rdi],xmm0 store (unaligned → #GP)", {0xC5, 0xF8, 0x2B, 0x07},
              {.rdi = DATA_ADDR + 1}, 13);
  }

  // Segment loads in 64-bit mode (SDM Vol.2B MOV, 64-Bit Mode Exceptions).
  // The GDT offers 0x10 (data), 0x38 (read-only data), 0x40 (execute-only
  // code), 0x48 (readable 32-bit code), 0x18 (TSS), 0x28 (gate), 0x53/0x5B
  // (DPL 3 code/data).  "mov ax,imm16; mov Sreg,ax", then "mov eax,Sreg".
  {
    auto seg_load = [](u16 sel, u8 modrm_load, u8 modrm_read) {
      return std::vector<u8>{0x66, 0xB8, u8(sel), u8(sel >> 8), 0x8E, modrm_load, 0x8C, modrm_read};
    };
    // Permitted: a null SS at CPL 0 with RPL 0; DS/ES/FS/GS with data,
    // readable code, or DPL 3 segments (RPL and CPL do not exceed DPL 3).
    tests.push_back({"mov ss,ax (null, RPL 0 at CPL 0)", cat, seg_load(0x0000, 0xD0, 0xD0), {}, FL_ALL});
    tests.push_back({"mov fs,ax (0x48 readable code); mov eax,fs", cat, seg_load(0x0048, 0xE0, 0xE0), {}, FL_ALL});
    tests.push_back({"mov gs,ax (0x5b DPL 3 data); mov eax,gs", cat, seg_load(0x005B, 0xE8, 0xE8), {}, FL_ALL});
    tests.push_back({"mov ds,ax (0x53 DPL 3 code); mov eax,ds", cat, seg_load(0x0053, 0xD8, 0xD8), {}, FL_ALL});
    tests.push_back({"mov es,ax (0x38 read-only data); mov eax,es", cat, seg_load(0x0038, 0xC0, 0xC0), {}, FL_ALL});
    tests.push_back({"mov ds,ax (null); mov eax,ds", cat, seg_load(0x0000, 0xD8, 0xD8), {}, FL_ALL});
    // At CPL 0, Intel rejects null SS selectors with a nonzero RPL.
    // AMD accepts them. Read SS back after a successful load.
    for (u16 rpl : {1, 2, 3}) {
      for (bool mem : {false, true}) {
        auto code = seg_load(rpl, 0xD0, 0xD1);
        ArchState s;
        if (mem) {
          code = {0x8E, 0x17, 0x8C, 0xD1};
          s.rdi = DATA_ADDR;
        }
        auto name = std::format("mov ss,{} null RPL {}", mem ? "[rdi]" : "ax", rpl);
        tests.push_back({.name = name, .category = cat, .code = code, .initial = s,
                         .init_data = mem ? std::vector<u8>{u8(rpl), 0} : std::vector<u8>{},
                         .expect_fault = !amd_host(), .expected_vector = amd_host() ? -1 : 13});
      }
    }
    // #GP(selector): SS must be a writable data segment with RPL = DPL = CPL
    add_fault("mov ss,ax (0x38 read-only) → #GP", seg_load(0x0038, 0xD0, 0xD0), {}, 13);
    add_fault("mov ss,ax (0x48 code) → #GP", seg_load(0x0048, 0xD0, 0xD0), {}, 13);
    add_fault("mov ss,ax (0x5b DPL 3) → #GP", seg_load(0x005B, 0xD0, 0xD0), {}, 13);
    add_fault("mov ss,ax (0x13, RPL 3) → #GP", seg_load(0x0013, 0xD0, 0xD0), {}, 13);
    add_fault("mov ss,ax (0x18 TSS) → #GP", seg_load(0x0018, 0xD0, 0xD0), {}, 13);
    // #GP(selector): DS/ES/FS/GS need a data or readable code segment whose
    // DPL is at least RPL and CPL, and an index inside the table
    add_fault("mov ds,ax (0x40 execute-only) → #GP", seg_load(0x0040, 0xD8, 0xD8), {}, 13);
    add_fault("mov es,ax (0x18 TSS) → #GP", seg_load(0x0018, 0xC0, 0xC0), {}, 13);
    add_fault("mov fs,ax (0x28 gate) → #GP", seg_load(0x0028, 0xE0, 0xE0), {}, 13);
    add_fault("mov gs,ax (0x100 beyond GDT) → #GP", seg_load(0x0100, 0xE8, 0xE8), {}, 13);
    add_fault("mov ds,ax (0x39, RPL 1 > DPL 0) → #GP", seg_load(0x0039, 0xD8, 0xD8), {}, 13);

    // LSS/LFS/LGS r32,m16:32 (0F B2/B4/B5) and POP FS/GS (0F A1/A9) run the
    // same checks.  The far pointer at [rdi] is 0x12345678 : selector.
    auto lxs = [&](const std::string &name, u8 op, u16 sel, u8 read_modrm, bool fault) {
      TestCase tc;
      tc.name = name;
      tc.category = cat;
      tc.code = {0x0F, op, 0x07, 0x8C, read_modrm};  // lXs eax,[rdi]; mov ebx,Sreg
      tc.initial = {.rdi = DATA_ADDR};
      tc.init_data = {0x78, 0x56, 0x34, 0x12, u8(sel), u8(sel >> 8)};
      tc.flags_mask = FL_ALL;
      if (fault) { tc.expect_fault = true; tc.expected_vector = 13; }
      tests.push_back(std::move(tc));
    };
    lxs("lss eax,[rdi] (0x10); mov ebx,ss", 0xB2, 0x0010, 0xD3, false);
    lxs("lss eax,[rdi] (null, RPL 0 at CPL 0); mov ebx,ss", 0xB2, 0x0000, 0xD3, false);
    lxs("lfs eax,[rdi] (0x38 read-only data); mov ebx,fs", 0xB4, 0x0038, 0xE3, false);
    lxs("lgs eax,[rdi] (0x48 readable code); mov ebx,gs", 0xB5, 0x0048, 0xEB, false);
    lxs("lss eax,[rdi] (0x38 read-only) → #GP", 0xB2, 0x0038, 0xD3, true);
    lxs("lss eax,[rdi] (0x5b DPL 3) → #GP", 0xB2, 0x005B, 0xD3, true);
    lxs("lfs eax,[rdi] (0x18 TSS) → #GP", 0xB4, 0x0018, 0xE3, true);
    lxs("lgs eax,[rdi] (0x40 execute-only) → #GP", 0xB5, 0x0040, 0xEB, true);
    lxs("lgs eax,[rdi] (0x100 beyond GDT) → #GP", 0xB5, 0x0100, 0xEB, true);
    auto pop_seg = [&](const std::string &name, u8 op, u16 sel, u8 read_modrm, bool fault) {
      TestCase tc;
      tc.name = name;
      tc.category = cat;
      tc.code = {0x68, u8(sel), u8(sel >> 8), 0x00, 0x00, 0x0F, op, 0x8C, read_modrm};  // push sel; pop Sreg; mov eax,Sreg
      tc.flags_mask = FL_ALL;
      if (fault) { tc.expect_fault = true; tc.expected_vector = 13; }
      tests.push_back(std::move(tc));
    };
    pop_seg("push 0x48; pop fs; mov eax,fs", 0xA1, 0x0048, 0xE0, false);
    pop_seg("push 0x5b; pop gs; mov eax,gs", 0xA9, 0x005B, 0xE8, false);
    pop_seg("push 0; pop fs (null); mov eax,fs", 0xA1, 0x0000, 0xE0, false);
    pop_seg("push 0x28; pop fs (gate) → #GP", 0xA1, 0x0028, 0xE0, true);
    pop_seg("push 0x100; pop gs (beyond GDT) → #GP", 0xA9, 0x0100, 0xE8, true);
    pop_seg("push 0x40; pop gs (execute-only) → #GP", 0xA9, 0x0040, 0xE8, true);
  }

  // VEX VMOVSS/VMOVSD memory forms: vvvv must be 1111b, else #UD.  RDI
  // points at the data page for the variants, as for VLDMXCSR above.
  cat = "Exception #UD";

  // VMOVSS XMM0, [RDI] with vvvv=1110 (should be 1111): C5 F2 10 07
  // Normal: C5 FA 10 07 (vvvv=1111). F2 = R=1,vvvv=1110,L=0,pp=10.
  add_fault("vmovss xmm,m32 vvvv!=1111 → #UD", {0xC5, 0xF2, 0x10, 0x07},
            {.rdi = DATA_ADDR}, 6);

  // VMOVSD XMM0, [RDI] with vvvv=1110: C5 F3 10 07
  // Normal: C5 FB 10 07 (vvvv=1111, pp=11=F2). F3 = R=1,vvvv=1110,L=0,pp=11.
  add_fault("vmovsd xmm,m64 vvvv!=1111 → #UD", {0xC5, 0xF3, 0x10, 0x07},
            {.rdi = DATA_ADDR}, 6);

  // VMOVSS [RDI], XMM0 with vvvv=1110: C5 F2 11 07
  add_fault("vmovss m32,xmm vvvv!=1111 → #UD", {0xC5, 0xF2, 0x11, 0x07},
            {.rdi = DATA_ADDR}, 6);

  // VMOVSD [RDI], XMM0 with vvvv=1110: C5 F3 11 07
  add_fault("vmovsd m64,xmm vvvv!=1111 → #UD", {0xC5, 0xF3, 0x11, 0x07},
            {.rdi = DATA_ADDR}, 6);

  // ---- More #UD tests: LOCK on 2-byte opcodes ----
  cat = "Exception #UD";

  // LOCK MOVZX EAX, BL: F0 0F B6 C3 — MOVZX not lockable, #UD
  add_fault("lock movzx eax,bl (2-byte non-lockable → #UD)", {0xF0, 0x0F, 0xB6, 0xC3},
            {}, 6);

  // LOCK BSF EAX, EBX: F0 0F BC C3 — BSF not lockable, #UD
  add_fault("lock bsf eax,ebx (2-byte non-lockable → #UD)", {0xF0, 0x0F, 0xBC, 0xC3},
            {}, 6);

  // LOCK CMPXCHG EAX, EBX: F0 0F B1 D8 — reg dest on lockable 2-byte, #UD
  // CMPXCHG r/m, r: ModRM D8 = 11 011 000 = reg, reg=EBX, rm=EAX
  add_fault("lock cmpxchg eax,ebx (reg dest → #UD)", {0xF0, 0x0F, 0xB1, 0xD8},
            {}, 6);

  // LOCK XADD EAX, EBX: F0 0F C1 D8 — reg dest on lockable 2-byte, #UD
  add_fault("lock xadd eax,ebx (reg dest → #UD)", {0xF0, 0x0F, 0xC1, 0xD8},
            {}, 6);

  // LOCK INC EAX: F0 FF C0 — INC with register dest, #UD
  // FF C0 = ModRM 11 000 000 = /0, rm=EAX (register)
  add_fault("lock inc eax (reg dest → #UD)", {0xF0, 0xFF, 0xC0},
            {}, 6);

  // LOCK NEG EAX: F0 F7 D8 — NEG with register dest, #UD
  // F7 D8 = ModRM 11 011 000 = /3, rm=EAX (register)
  add_fault("lock neg eax (reg dest → #UD)", {0xF0, 0xF7, 0xD8},
            {}, 6);

  // LOCK MUL EAX: F0 F7 E0 — MUL (/4) not lockable even as Group 3, #UD
  // F7 E0 = ModRM 11 100 000 = /4, rm=EAX
  add_fault("lock mul eax (MUL not lockable → #UD)", {0xF0, 0xF7, 0xE0},
            {}, 6);

  // LOCK DIV ECX: F0 F7 F1 — DIV (/6) not lockable, #UD
  add_fault("lock div ecx (DIV not lockable → #UD)", {0xF0, 0xF7, 0xF1},
            {}, 6);

  // LOCK PUSH RAX: F0 50 — PUSH not lockable, #UD
  add_fault("lock push rax (non-lockable → #UD)", {0xF0, 0x50},
            {}, 6);

  // ---- VEX.L=1 on 128-bit-only instructions → #UD ----
  // VEX 2-byte prefix byte2: R̃ vvvv L pp
  // L=0: F8(NP), F9(66), FA(F3), FB(F2)
  // L=1: FC(NP), FD(66), FE(F3), FF(F2)

  // VPINSRW xmm0,xmm0,ecx,0 with VEX.L=1: C5 FD C4 C1 00
  // Normal (L=0): C5 F9 C4 C1 00
  add_fault("vpinsrw L=1 (128-bit only → #UD)", {0xC5, 0xFD, 0xC4, 0xC1, 0x00},
            {}, 6);

  {
    // VPEXTRW eax,xmm1,0 with VEX.L=1: C5 FD C5 C1 00
    // Normal (L=0): C5 F9 C5 C1 00
    ArchState s = {};
    s.xmm[1] = xmm_from_u64(0x0011223344556677, 0x8899AABBCCDDEEFF);
    add_fault("vpextrw L=1 (128-bit only → #UD)", {0xC5, 0xFD, 0xC5, 0xC1, 0x00},
        with_vector_inputs(s, 0x0), 6);
  }

  // VMOVD xmm0,ecx with VEX.L=1: C5 FD 6E C1
  // Normal (L=0): C5 F9 6E C1
  add_fault("vmovd xmm,r32 L=1 (128-bit only → #UD)", {0xC5, 0xFD, 0x6E, 0xC1},
            {}, 6);

  {
    // VMOVD ecx,xmm0 with VEX.L=1: C5 FD 7E C1
    // Normal (L=0): C5 F9 7E C1
    ArchState s = {};
    s.xmm[0] = xmm_from_u64(0x12345678, 0);
    add_fault("vmovd r32,xmm L=1 (128-bit only → #UD)", {0xC5, 0xFD, 0x7E, 0xC1},
        with_vector_inputs(s, 0x0), 6);
  }

  // NOTE: Scalar instructions (VUCOMISS, VCVTSI2SS, VCVTTSS2SI, etc.)
  // do NOT #UD with VEX.L=1 on real hardware — the L bit is ignored.

  // ---- VEX.vvvv reserved (must be 1111b) → #UD ----
  // VEX byte2: R̃ vvvv L pp
  // vvvv=1111 → reserved OK (byte2 upper nibble F)
  // vvvv=1110 → register 1, not reserved (byte2 upper nibble E + R̃ bit)
  // C5 F8 = R̃=1 vvvv=1111 L=0 pp=00(NP)  → valid
  // C5 F0 = R̃=1 vvvv=1110 L=0 pp=00(NP)  → vvvv not reserved
  // C5 F1 = R̃=1 vvvv=1110 L=0 pp=01(66)  → vvvv not reserved
  // The memory forms point RDI at the data page for the variants, as for
  // VLDMXCSR above.

  // VMOVAPS xmm0,[mem] with vvvv!=1111: C5 F0 28 07 (via [rdi])
  add_fault("vmovaps load vvvv!=0 → #UD", {0xC5, 0xF0, 0x28, 0x07},
            {.rdi = DATA_ADDR}, 6);

  // VMOVAPD xmm0,[mem] with vvvv!=1111: C5 F1 28 07
  add_fault("vmovapd load vvvv!=0 → #UD", {0xC5, 0xF1, 0x28, 0x07},
            {.rdi = DATA_ADDR}, 6);

  // VMOVAPS [mem],xmm0 with vvvv!=1111: C5 F0 29 07
  add_fault("vmovaps store vvvv!=0 → #UD", {0xC5, 0xF0, 0x29, 0x07},
            {.rdi = DATA_ADDR}, 6);

  // VMOVDQA xmm0,[mem] with vvvv!=1111: C5 F1 6F 07
  add_fault("vmovdqa load vvvv!=0 → #UD", {0xC5, 0xF1, 0x6F, 0x07},
            {.rdi = DATA_ADDR}, 6);

  // VMOVDQU xmm0,[mem] with vvvv!=1111: C5 F2 6F 07 (pp=F3)
  // C5 FA = R̃=1 vvvv=1111 L=0 pp=10(F3); C5 F2 = vvvv=1110
  add_fault("vmovdqu load vvvv!=0 → #UD", {0xC5, 0xF2, 0x6F, 0x07},
            {.rdi = DATA_ADDR}, 6);

  // VMOVDQA [mem],xmm0 with vvvv!=1111: C5 F1 7F 07
  add_fault("vmovdqa store vvvv!=0 → #UD", {0xC5, 0xF1, 0x7F, 0x07},
            {.rdi = DATA_ADDR}, 6);

  // VMOVDQU [mem],xmm0 with vvvv!=1111: C5 F2 7F 07
  add_fault("vmovdqu store vvvv!=0 → #UD", {0xC5, 0xF2, 0x7F, 0x07},
            {.rdi = DATA_ADDR}, 6);

  // VUCOMISS xmm0,xmm1 with vvvv!=1111: C5 F0 2E C1
  add_fault("vucomiss vvvv!=0 → #UD", {0xC5, 0xF0, 0x2E, 0xC1},
            {}, 6);

  // VUCOMISD xmm0,xmm1 with vvvv!=1111: C5 F1 2E C1
  add_fault("vucomisd vvvv!=0 → #UD", {0xC5, 0xF1, 0x2E, 0xC1},
            {}, 6);

  // VCOMISS xmm0,xmm1 with vvvv!=1111: C5 F0 2F C1
  add_fault("vcomiss vvvv!=0 → #UD", {0xC5, 0xF0, 0x2F, 0xC1},
            {}, 6);

  // VCOMISD xmm0,xmm1 with vvvv!=1111: C5 F1 2F C1
  add_fault("vcomisd vvvv!=0 → #UD", {0xC5, 0xF1, 0x2F, 0xC1},
            {}, 6);

  // VCVTPS2PD xmm0,xmm1 with vvvv!=1111: C5 F0 5A C1
  add_fault("vcvtps2pd vvvv!=0 → #UD", {0xC5, 0xF0, 0x5A, 0xC1},
            {}, 6);

  // VCVTPD2PS xmm0,xmm1 with vvvv!=1111: C5 F1 5A C1
  add_fault("vcvtpd2ps vvvv!=0 → #UD", {0xC5, 0xF1, 0x5A, 0xC1},
            {}, 6);

  // VZEROUPPER with vvvv!=1111: C5 F0 77
  // Normal: C5 F8 77
  add_fault("vzeroupper vvvv!=0 → #UD", {0xC5, 0xF0, 0x77},
            {}, 6);

  // VBROADCASTSS xmm0,[mem] with vvvv!=1111: C4 E2 F1 18 07
  // 3-byte VEX: C4 E2 [W vvvv L pp]
  // Normal: C4 E2 79 18 07 (W=0 vvvv=1111 L=0 pp=01)
  // Bad:    C4 E2 71 18 07 (W=0 vvvv=1110 L=0 pp=01)
  add_fault("vbroadcastss vvvv!=0 → #UD", {0xC4, 0xE2, 0x71, 0x18, 0x07},
            {.rdi = DATA_ADDR}, 6);

  // VMOVUPS xmm0,[mem] with vvvv!=1111: C5 F0 10 07
  // Normal: C5 F8 10 07
  add_fault("vmovups load vvvv!=0 → #UD", {0xC5, 0xF0, 0x10, 0x07},
            {.rdi = DATA_ADDR}, 6);

  // VMOVUPS [mem],xmm0 with vvvv!=1111: C5 F0 11 07
  add_fault("vmovups store vvvv!=0 → #UD", {0xC5, 0xF0, 0x11, 0x07},
            {.rdi = DATA_ADDR}, 6);

  // VCVTDQ2PS xmm0,xmm1 with vvvv!=1111: C5 F0 5B C1
  // Normal: C5 F8 5B C1 (NP = VCVTDQ2PS)
  add_fault("vcvtdq2ps vvvv!=0 → #UD", {0xC5, 0xF0, 0x5B, 0xC1},
            {}, 6);

  // VCVTPS2DQ xmm0,xmm1 with vvvv!=1111: C5 F1 5B C1
  // Normal: C5 F9 5B C1 (66 = VCVTPS2DQ)
  add_fault("vcvtps2dq vvvv!=0 → #UD", {0xC5, 0xF1, 0x5B, 0xC1},
            {}, 6);

  // VBROADCASTSD ymm0,[mem] with vvvv!=1111: C4 E2 71 19 07
  // Normal: C4 E2 7D 19 07 (W=0 vvvv=1111 L=1 pp=01)
  // Bad:    C4 E2 75 19 07 (W=0 vvvv=1110 L=1 pp=01)
  add_fault("vbroadcastsd vvvv!=0 → #UD", {0xC4, 0xE2, 0x75, 0x19, 0x07},
            {.rdi = DATA_ADDR}, 6);

  // VPBROADCASTD xmm0,xmm1 with vvvv!=1111: C4 E2 71 58 C1
  // Normal: C4 E2 79 58 C1 (W=0 vvvv=1111 L=0 pp=01)
  add_fault("vpbroadcastd vvvv!=0 → #UD", {0xC4, 0xE2, 0x71, 0x58, 0xC1},
            {}, 6);

  // VCVTPH2PS xmm0,xmm1 with vvvv!=1111: C4 E2 71 13 C1
  // Normal: C4 E2 79 13 C1 (W=0 vvvv=1111 L=0 pp=01)
  add_fault("vcvtph2ps vvvv!=0 → #UD", {0xC4, 0xE2, 0x71, 0x13, 0xC1},
            {}, 6);

  // ---- Memory-only instructions with register form → #UD ----

  // VBROADCASTF128 ymm0,xmm0 (register form): C4 E2 7D 1A C0
  // 3-byte VEX: C4 [R̃XB=E2] [W=0 vvvv=1111 L=1 pp=01 = 7D]
  // ModRM C0 = mod=11 (reg), reg=0, rm=0
  add_fault("vbroadcastf128 reg form → #UD", {0xC4, 0xE2, 0x7D, 0x1A, 0xC0},
            {}, 6);

  // VBROADCASTSD xmm0,xmm0 (VEX.128, L=0): C4 E2 79 19 C0
  // VBROADCASTSD requires VEX.256 (L=1); L=0 → #UD
  add_fault("vbroadcastsd L=0 (256-only → #UD)", {0xC4, 0xE2, 0x79, 0x19, 0xC0},
            {}, 6);

  // VEXTRACTF128 xmm0,xmm1,0 with VEX.L=0: C4 E3 79 19 C8 00
  // 3-byte VEX: C4 [R̃XB=E3] [W=0 vvvv=1111 L=0 pp=01 = 79]
  // VEXTRACTF128 requires VEX.256 (L=1); L=0 → #UD
  add_fault("vextractf128 L=0 (256-only → #UD)", {0xC4, 0xE3, 0x79, 0x19, 0xC8, 0x00},
            {}, 6);

  // VINSERTF128 xmm0,xmm0,xmm1,0 with VEX.L=0: C4 E3 79 18 C1 00
  // VINSERTF128 requires VEX.256 (L=1); L=0 → #UD
  add_fault("vinsertf128 L=0 (256-only → #UD)", {0xC4, 0xE3, 0x79, 0x18, 0xC1, 0x00},
            {}, 6);

  // ---- Instruction length limit (>15 bytes → #GP(0)) ----
  cat = "Exception #GP";

  // 15 redundant 66 prefixes + NOP (0x90) = 16 bytes total → #GP(0)
  add_fault("16-byte insn (15x 66 + NOP) → #GP",
            {0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66,
             0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x90},
            {}, 13);

  // 14x 66 + 3-byte NOP (0F 1F 00) = 17 bytes → #GP(0)
  add_fault("17-byte insn (14x 66 + 3-byte NOP) → #GP",
            {0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66,
             0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x0F, 0x1F, 0x00},
            {}, 13);

  // Non-canonical linear addresses in 64-bit mode (SDM Vol.1 §3.3.7.1):
  // #GP(0) through DS and the other data segments, #SS(0) through SS.  The
  // first address past the canonical low half and the last one before the
  // high half, in the middle, and with the fault on a store.
  add_fault("mov rax,[rdi] non-canonical 0x0000800000000000 → #GP(0)",
            {0x48, 0x8B, 0x07}, {.rdi = 0x0000800000000000ULL}, 13);
  add_fault("mov rax,[rdi] non-canonical 0xFFFF7FFFFFFFFFFF → #GP(0)",
            {0x48, 0x8B, 0x07}, {.rdi = 0xFFFF7FFFFFFFFFFFULL}, 13);
  add_fault("mov [rdi],rax non-canonical 0x0001000000000000 → #GP(0)",
            {0x48, 0x89, 0x07}, {.rdi = 0x0001000000000000ULL}, 13);
  // The #GP belongs to the branch. Its saved RSP must still point at
  // the original stack, even if CALL wrote its return address.
  for (u64 target : {0x0000800000000000ULL, 0xFFFF7FFFFFFFFFFFULL, 0x8000000000000000ULL}) {
    auto branch = [&](const char *name, std::vector<u8> code) {
      add_fault(std::format("{} non-canonical target {:#x} → #GP(0)", name, target),
                std::move(code), {.rdx = target}, 13);
    };
    branch("jmp rdx", {0xFF, 0xE2});
    branch("call rdx", {0xFF, 0xD2});
    branch("push rdx; ret", {0x52, 0xC3});
    branch("push rdx; ret 16", {0x52, 0xC2, 0x10, 0x00});
  }
  add_fault("call rdx with non-canonical target and unmapped stack",
            {0xFF, 0xD2}, {.rdx = 0x0000800000000000ULL, .rsp = 0x301000}, 14);
  tests.back().enable_paging = true;
  // Implicit stack operands use SS just as an explicit [rsp] does.
  for (u64 addr : {0x0000800000000000ULL, 0x00007FFFFFFFFFFCULL}) {
    auto stack_fault = [&](const char *name, std::vector<u8> code, u64 rsp) {
      add_fault(std::format("{} non-canonical stack at {:#x}", name, addr),
                std::move(code), {.rsp = rsp}, 12);
      tests.back().enable_paging = true;
    };
    stack_fault("push rax", {0x50}, addr + 8);
    stack_fault("pop rax", {0x58}, addr);
    stack_fault("ret", {0xC3}, addr);
    stack_fault("call rel32", {0xE8, 0, 0, 0, 0}, addr + 8);
  }
  add_fault("retfq to non-canonical RIP", {0x6A, 0x08, 0x52, 0x48, 0xCB},
            {.rdx = 0x0000800000000000ULL}, 13);
  // Push SS, RSP, RFLAGS, CS, RIP for a return to the current segment.
  add_fault("iretq to non-canonical RIP",
            {0x6A, 0x10, 0x54, 0x9C, 0x6A, 0x08, 0x52, 0x48, 0xCF},
            {.rdx = 0x0000800000000000ULL}, 13);
  add_fault("mov rax,[rbp] non-canonical (SS default) → #SS(0)",
            {0x48, 0x8B, 0x45, 0x00}, {.rbp = 0x0000800000000000ULL}, 12);
  add_fault("mov rax,fs:[rdi] non-canonical → #GP(0)",
            {0x64, 0x48, 0x8B, 0x07}, {.rdi = 0x0000800000000000ULL}, 13);
  // SS is the default for an rSP or rBP base only (Vol.1 Table 3-5), not for
  // R12 and R13, which share their encodings with REX.B.  In 64-bit mode
  // "the CS, DS, ES, and SS segment-override prefixes have no effect"
  // (AMD64 APM Vol.3 §1.2.4), so that DS leaves [rbp] on SS and SS leaves
  // [rdi] on DS.
  add_fault("mov rax,[r12] non-canonical (DS default) → #GP(0)",
            {0x49, 0x8B, 0x04, 0x24}, {.r12 = 0x0000800000000000ULL}, 13);
  add_fault("mov rax,[r13+0] non-canonical (DS default) → #GP(0)",
            {0x49, 0x8B, 0x45, 0x00}, {.r13 = 0x0000800000000000ULL}, 13);
  add_fault("mov rax,ds:[rbp] non-canonical (no override) → #SS(0)",
            {0x3E, 0x48, 0x8B, 0x45, 0x00}, {.rbp = 0x0000800000000000ULL}, 12);
  add_fault("mov rax,ss:[rdi] non-canonical (no override) → #GP(0)",
            {0x36, 0x48, 0x8B, 0x07}, {.rdi = 0x0000800000000000ULL}, 13);
  // Nor does a DS prefix replace an FS override before it: with FS's base 1
  // MB (WRFSBASE first) and RDI 1 MB below the data page, the load reads
  // the page through FS and faults (#PF) through DS.
  for (bool fs_last : {false, true}) {
    if (!host_has(feature::FSGSBASE)) break;
    TestCase tc;
    tc.name = fs_last ? "mov rax,ds:fs:[rdi] (FS applies)" : "mov rax,fs:ds:[rdi] (DS has no effect)";
    tc.category = cat;
    tc.code = {0xF3, 0x48, 0x0F, 0xAE, 0xD6};  // wrfsbase rsi
    std::vector<u8> seg = fs_last ? std::vector<u8>{0x3E, 0x64} : std::vector<u8>{0x64, 0x3E};
    tc.code.insert(tc.code.end(), seg.begin(), seg.end());
    tc.code.insert(tc.code.end(), {0x48, 0x8B, 0x07});
    tc.initial = {.rsi = 0x100000, .rdi = DATA_ADDR - 0x100000};
    tc.init_data = {0x10, 0x32, 0x54, 0x76, 0x98, 0xBA, 0xDC, 0xFE};
    tc.flags_mask = FL_ALL;
    tc.may_fault = true;
    tc.enable_paging = true;
    tests.push_back(std::move(tc));
  }
  // CLFLUSH, CLFLUSHOPT and CLWB, which fault like a byte load (SDM Vol.2A)
  add_fault("clflush [rdi] non-canonical → #GP(0)", {0x0F, 0xAE, 0x3F},
            {.rdi = 0x0000800000000000ULL}, 13);
  if (host_has(feature::CLFLUSHOPT))
    add_fault("clflushopt [rbp] non-canonical (SS default) → #SS(0)",
              {0x66, 0x0F, 0xAE, 0x7D, 0x00}, {.rbp = 0x0000800000000000ULL}, 12);
  if (host_has(feature::CLWB))
    add_fault("clwb [rdi] non-canonical → #GP(0)", {0x66, 0x0F, 0xAE, 0x37},
              {.rdi = 0x0000800000000000ULL}, 13);
  // The last page of the canonical low half is unmapped.  An access
  // ending at its last byte takes #PF, but even one byte beyond it
  // makes the whole access fault with #GP(0) or #SS(0) before paging.
  {
    constexpr u64 boundary = 0x0000800000000000ULL;
    auto at_boundary = [&](const std::string &name, std::vector<u8> code, ArchState init, int vec) {
      add_fault(name, std::move(code), init, vec);
      tests.back().enable_paging = true;
    };
    at_boundary("mov rax,[rdi] canonical 0x00007FFFFFFFFFF8 → #PF",
                {0x48, 0x8B, 0x07}, {.rdi = boundary - 8}, 14);
    at_boundary("mov rax,[rbx] crosses canonical boundary → #GP(0)",
                {0x48, 0x8B, 0x03}, {.rbx = boundary - 4}, 13);
    at_boundary("mov [rbx],rax crosses canonical boundary by one byte → #GP(0)",
                {0x48, 0x89, 0x03}, {.rax = 1, .rbx = boundary - 7}, 13);
    at_boundary("mov rax,[rbp] crosses canonical boundary (SS default) → #SS(0)",
                {0x48, 0x8B, 0x45, 0x00}, {.rbp = boundary - 4}, 12);
    at_boundary("add [rbx],rax crosses canonical boundary → #GP(0)",
                {0x48, 0x01, 0x03}, {.rax = 1, .rbx = boundary - 4}, 13);
    at_boundary("movdqu xmm0,[rbx] crosses canonical boundary → #GP(0)",
                {0xF3, 0x0F, 0x6F, 0x03}, {.rbx = boundary - 8}, 13);
    // An alignment check at the start of the high half must not check
    // the non-canonical byte just below it.
    at_boundary("movaps xmm0,[rbx] first canonical high address → #PF",
                {0x0F, 0x28, 0x03}, {.rbx = 0xFFFF800000000000ULL}, 14);

    // Only the selected dword is accessed.  It fits at boundary - 4
    // and straddles the boundary at boundary - 2.
    for (int bytes : {4, 2}) {
      const int vec = bytes == 4 ? 14 : 13;
      const std::string suffix = std::format(" at canonical boundary -{} → #{}", bytes,
                                             bytes == 4 ? "PF" : "GP(0)");
      if (host_has(feature::AVX)) {
        ArchState v = {.rbx = boundary - bytes};
        v.xmm[1] = xmm_from_u32(0x80000000, 0, 0, 0);
        if (host_has(feature::AVX2))
          at_boundary("vpmaskmovd xmm0,xmm1,[rbx]" + suffix, {0xC4, 0xE2, 0x71, 0x8C, 0x03}, v, vec);
        v.xmm[0] = {};
        at_boundary("vmaskmovps [rbx],xmm1,xmm0" + suffix, {0xC4, 0xE2, 0x71, 0x2E, 0x03}, v, vec);
      }
      ArchState s = {.rbx = boundary - bytes};
      s.kregs[1] = 1;
      s.xmm[0] = {};
      at_boundary("vmovdqu32 zmm0{k1},[rbx]" + suffix, {0x62, 0xF1, 0x7E, 0x49, 0x6F, 0x03}, s, vec);
      at_boundary("vmovdqu32 [rbx]{k1},zmm0" + suffix, {0x62, 0xF1, 0x7E, 0x49, 0x7F, 0x03}, s, vec);
      // A high source lane still writes the first dword of the destination.
      s.kregs[1] = 0x8000;
      at_boundary("vpcompressd [rbx]{k1},zmm0" + suffix, {0x62, 0xF2, 0x7D, 0x49, 0x8B, 0x03}, s, vec);
    }

    // With both dwords enabled, the first is unmapped and the second
    // non-canonical. Require the same fault as the host, including the
    // error code and (for #PF) CR2. Emerald Rapids takes #GP and Zen 4
    // takes #PF, so compare vectors directly without a fixed expectation.
    ArchState both = {.rbx = boundary - 4};
    both.kregs[1] = 3;
    both.xmm[0] = {};
    both.xmm[1] = xmm_from_u32(0x80000000, 0x80000000, 0, 0);
    if (host_has(feature::AVX2))
      at_boundary("vpmaskmovd xmm0,xmm1,[rbx] unmapped then non-canonical",
                  {0xC4, 0xE2, 0x71, 0x8C, 0x03}, both, -1);
    if (host_has(feature::AVX))
      at_boundary("vmaskmovps [rbx],xmm1,xmm0 unmapped then non-canonical",
                  {0xC4, 0xE2, 0x71, 0x2E, 0x03}, both, -1);
    at_boundary("vmovdqu32 zmm0{k1},[rbx] unmapped then non-canonical",
                {0x62, 0xF1, 0x7E, 0x49, 0x6F, 0x03}, both, -1);
    at_boundary("vmovdqu32 [rbx]{k1},zmm0 unmapped then non-canonical",
                {0x62, 0xF1, 0x7E, 0x49, 0x7F, 0x03}, both, -1);
    both.kregs[1] = 0x8001;
    at_boundary("vpcompressd [rbx]{k1},zmm0 unmapped then non-canonical",
                {0x62, 0xF2, 0x7D, 0x49, 0x8B, 0x03}, both, -1);

    // With the same base, selecting only the second dword skips the
    // unmapped first dword and starts at a non-canonical address.
    ArchState second = {.rbx = boundary - 4};
    second.kregs[1] = 2;
    second.xmm[0] = {};
    at_boundary("vmovdqu32 [rbx]{k1},zmm0 second dword non-canonical → #GP(0)",
                {0x62, 0xF1, 0x7E, 0x49, 0x7F, 0x03}, second, 13);

    // EVEX.128 VMOVNTDQ writes 16 bytes even though ZMM0 holds 64.
    ArchState nt = {.rbx = boundary - 16};
    nt.xmm[0] = {};
    at_boundary("vmovntdq [rbx],xmm0 last canonical 16 bytes → #PF",
                {0x62, 0xF1, 0x7D, 0x08, 0xE7, 0x03}, nt, 14);
  }

  // 15x F3 + 90 = 16 bytes → #GP(0)
  add_fault("16-byte insn (15x F3 + NOP) → #GP",
            {0xF3, 0xF3, 0xF3, 0xF3, 0xF3, 0xF3, 0xF3, 0xF3,
             0xF3, 0xF3, 0xF3, 0xF3, 0xF3, 0xF3, 0xF3, 0x90},
            {}, 13);

  // ---- #PF (vector 14): page faults outside the identity-mapped 2MB ----
  //
  // The guest maps only the first 2MB, and none of it below CODE_ADDR (see
  // kvm-harness.h); any access below CODE_ADDR or at or above 0x200000
  // takes a not-present #PF.  These are the suite's first tests that
  // compare the page-fault path itself — vector, error code (R/W and
  // I/D bits), and CR2 — rather than avoiding it.  enable_paging gives
  // the Sail model the same identity mapping the KVM guest always has.
  cat = "Exception #PF";
  auto add_pf = [&](const std::string &name, std::vector<u8> code,
                    ArchState init) {
    TestCase tc;
    tc.name = name;
    tc.category = cat;
    tc.code = std::move(code);
    tc.initial = init;
    tc.flags_mask = FL_ALL;
    tc.expect_fault = true;
    tc.expected_vector = 14;
    tc.enable_paging = true;
    tests.push_back(std::move(tc));
  };

  {
    ArchState pf = {};

    // Read and write of an unmapped address: error code P=0, W per access
    pf.rbx = 0x300000;
    add_pf("pf read [0x300000]", {0x48, 0x8B, 0x03}, pf);   // mov rax,[rbx]
    ArchState store = pf; store.rax = 0;
    add_pf("pf write [0x300000]", {0x48, 0x89, 0x03}, store);  // mov [rbx],rax

    // A read-modify-write destination faults on its read.  W/R is 1 "if the
    // access causing the page-fault exception was a write" (SDM Vol.3A §5.7
    // p.5-39; the APM's R/W bit likewise, Vol.2 §8.4.2 p.264); whether that
    // read counts as a write can be checked against the host.
    add_pf("pf add [0x300000],rax (read-modify-write)", {0x48, 0x01, 0x03}, store);

    // First unmapped byte
    pf.rbx = 0x200000;
    add_pf("pf read first unmapped byte", {0x48, 0x8B, 0x03}, pf);

    // 8-byte read straddling the mapping boundary: the fault is on the
    // second page, so CR2 must point into the unmapped page
    pf.rbx = 0x1FFFFC;
    add_pf("pf read straddling 2MB boundary", {0x48, 0x8B, 0x03}, pf);

    // Below CODE_ADDR: address 0, and an 8-byte read from the last
    // unmapped page into the code page, which faults on the first page
    pf.rbx = 0;
    add_pf("pf read [0]", {0x48, 0x8B, 0x03}, pf);
    store.rbx = 0;
    add_pf("pf write [0]", {0x48, 0x89, 0x03}, store);
    pf.rbx = CODE_ADDR - 4;
    add_pf("pf read straddling up to the code page", {0x48, 0x8B, 0x03}, pf);

    // Instruction fetch from an unmapped page
    pf.rbx = 0x400000;
    add_pf("pf ifetch jmp 0x400000", {0xFF, 0xE3}, pf);     // jmp rbx
    add_pf("pf ifetch call 0x400000", {0xFF, 0xD3}, pf);
    add_pf("pf ifetch push rbx; ret to 0x400000", {0x53, 0xC3}, pf);

    // CLFLUSH, CLFLUSHOPT and CLWB fault like a byte load (SDM Vol.2A):
    // a read #PF, though they change no data
    pf.rbx = 0x300000;
    add_pf("pf clflush [0x300000]", {0x0F, 0xAE, 0x3B}, pf);
    if (host_has(feature::CLFLUSHOPT))
      add_pf("pf clflushopt [0x300000]", {0x66, 0x0F, 0xAE, 0x3B}, pf);
    if (host_has(feature::CLWB))
      add_pf("pf clwb [0x300000]", {0x66, 0x0F, 0xAE, 0x33}, pf);
  }
}
