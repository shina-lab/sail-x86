#include "kvm-harness.h"

// SDM Vol. 2A pp. 3-295–297 and APM Vol. 3 pp. 182–183.
static void add_enter_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true})
  for (bool word : {false, true}) {
    const unsigned width = word ? 2 : compat ? 4 : 8;
    auto add = [&](std::string name, u16 alloc, u8 nesting, u64 bp, u64 sp, int fault = -1) {
      std::vector<u8> code{0x67};
      if (word) code.push_back(0x66);
      code.insert(code.end(), {0xC8, u8(alloc), u8(alloc >> 8), nesting});
      std::vector<u8> data(256);
      for (unsigned i = 0; i < data.size(); i++) data[i] = i;
      tests.push_back({.name = std::format("{} ENTER{} {}", compat ? 32 : 64, width * 8, name),
                       .category = "ENTER", .code = std::move(code),
                       .initial = {.rbp = bp, .rsp = sp}, .init_data = std::move(data),
                       .expect_fault = fault >= 0, .expected_vector = fault,
                       .compat_mode = compat, .enable_paging = true});
    };

    // The old display and the new frame occupy different pages. Force
    // an odd frame pointer and supply nonzero high bits for BP writes.
    for (u8 level : {0, 1, 2, 31, 32, 33, 34, 255})
      add(std::format("level {}", level), 23, level, DATA_ADDR + 256, STACK_TOP - 1);

    if (word)
      add("preserve high bits of BP", 0, 1, compat ? 0x9876FF07 : 0xFEDCBA987654FF07,
          STACK_TOP - 1);
    add("display overlaps new frame", 0, 3, STACK_TOP, STACK_TOP);

    // Allocation uses the stack address size even with 66 and 67.
    // An SP-only subtraction here would wrap to 1FFFFh and avoid #PF.
    add("allocation below 10000h", 0x1002, 0, 0x55551234, DATA_ADDR + width + 1, 14);
    add("unmapped display", 0, 2, GUEST_MEM_SIZE + width, STACK_TOP, 14);
    add("unmapped allocation after display copies", 0x1100, 3, DATA_ADDR + 256,
        DATA_ADDR + 128, 14);
    if (!compat)
      add("noncanonical display", 0, 2, 0x0100000000000000ULL + width, STACK_TOP, 12);

    add("LOCK before stack access", 0, 0, 0, 1, 6);
    auto &code = tests.back().code;
    code.insert(code.begin(), 0xF0);
  }
}

// SDM Vol. 2B pp. 4-28–31 and 4-45–46. The data width, address
// width and number of bytes encoding the immediate vary independently.
static void add_move_tests(std::vector<TestCase> &tests) {
  constexpr u64 x = 0x12345678FEDC81AB;
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, ArchState s, int fault = -1,
                   std::vector<u8> data = {}) {
      tests.push_back({.name = std::format("{} {}", compat ? 32 : 64, name),
                       .category = "Move operands", .code = std::move(code),
                       .initial = s, .init_data = std::move(data),
                       .expect_fault = fault >= 0, .expected_vector = fault,
                       .compat_mode = compat, .enable_paging = true});
    };
    auto append = [](std::vector<u8> code, u64 n, int bytes) {
      for (int i = 0; i < bytes; i++) code.push_back(n >> (8 * i));
      return code;
    };
    for (int bits : {8, 16, 32, 64}) {
      if (compat && bits == 64) continue;
      auto name = std::format("mov{} ", bits);
      auto encode = [&](std::initializer_list<u8> op) {
        std::vector<u8> code;
        if (bits == 16) code.push_back(0x66);
        if (bits == 64) code.push_back(0x48);
        code.insert(code.end(), op);
        return code;
      };
      int n = bits / 8;
      u8 load = bits == 8 ? 0x8A : 0x8B;
      u8 store = bits == 8 ? 0x88 : 0x89;
      u8 imm = bits == 8 ? 0xC6 : 0xC7;
      auto data = append({}, x, 8);
      ArchState crossing = {.rdi = GUEST_MEM_SIZE - n + 1};
      add(name + "load reg", encode({load, 0xC1}), {.rcx = x});
      add(name + "store reg", encode({store, 0xC1}), {.rax = x});
      add(name + "load mem", encode({load, 7}), {.rdi = DATA_ADDR}, -1, data);
      add(name + "store mem", encode({store, 7}), {.rax = x, .rdi = DATA_ADDR});
      add(name + "load fault", encode({load, 7}), crossing, 14);
      add(name + "store fault", encode({store, 7}), {.rax = x, .rdi = crossing.rdi}, 14);
      add(name + "opcode reg", append(encode({u8(n == 1 ? 0xB1 : 0xB9)}), x, n), {});
      add(name + "imm reg", append(encode({imm, 0xC1}), x, std::min(n, 4)), {});
      add(name + "imm mem", append(encode({imm, 7}), x, std::min(n, 4)), {.rdi = DATA_ADDR});
      if (!compat) {
        // IP-relative addressing includes the trailing immediate.
        auto code = encode({imm, 5});
        u64 disp = DATA_ADDR - CODE_ADDR - code.size() - 4 - std::min(n, 4);
        add(name + "imm rip-relative", append(append(code, disp, 4), x, std::min(n, 4)), {});
      }
      for (bool addr : {false, true}) {
        int size = (compat ? 4 : 8) >> addr;
        auto moffs = [&](u8 op) {
          auto code = encode({op});
          if (addr) code.insert(code.begin(), 0x67);
          return append(code, DATA_ADDR, size);
        };
        // With a flat segment, a 16-bit offset is below the mapped pages.
        int fault = size == 2 ? 14 : -1;
        auto label = name + std::format("moffs a{} ", 8 * size);
        add(label + "load", moffs(n == 1 ? 0xA0 : 0xA1), {}, fault, data);
        add(label + "store", moffs(n == 1 ? 0xA2 : 0xA3), {.rax = x}, fault);
      }
      if (n == 1) continue;
      // A selector access is always two bytes in memory. A register
      // destination follows the operand size, including zero extension.
      add(name + "from ss", encode({0x8C, 0xD1}), {});
      add(name + "from ss to mem", encode({0x8C, 0x17}), {.rdi = DATA_ADDR}, -1, data);
      add(name + "to ds", encode({0x8E, 0xD9}), {.rcx = 0xBAD5EED000000038});
      add(name + "mem to ds", encode({0x8E, 0x1F}), {.rdi = DATA_ADDR}, -1, {0x38, 0, 0xFF, 0xFF});
      for (u8 op : {0x8C, 0x8E}) {
        auto label = name + std::format("{:02x} ds ", op);
        for (int left : {1, 2}) {
          auto code = encode({op, 0x1F});
          // Use a known selector at the last two bytes of a mapped page.
          if (left == 2 && op == 0x8E)
            code.insert(code.begin(), {0x66, 0xC7, 7, 0x38, 0});
          add(label + std::to_string(left), code, {.rdi = GUEST_MEM_SIZE - left}, left == 1 ? 14 : -1);
        }
      }
      for (u8 op : {0xF0, 0xF1}) {
        auto label = std::format("movbe{} {:02x} ", bits, op);
        auto mem = encode({0x0F, 0x38, op, 7});
        ArchState s = {.rdi = DATA_ADDR + 1};
        if (op == 0xF1) s.rax = x;
        int fault = host_has(feature::MOVBE) ? -1 : 6;
        add(label + "unaligned", mem, s, fault, append({0}, x, 8));
        s.rdi = crossing.rdi;
        add(label + "crossing", mem, s, fault < 0 ? 14 : fault);
        add(label + "register", encode({0x0F, 0x38, op, 0xC1}), {}, 6);
        mem.insert(mem.begin(), 0xF0);
        add(label + "lock", mem, s, 6);
      }
    }
    add("ah to cl", {0x88, 0xE1}, {.rax = x});
    add("imm to bh", {0xB7, 0x8F}, {});
    add("load cs before access", {0x8E, 0x0F}, {.rdi = GUEST_MEM_SIZE}, 6);
    add("invalid sreg load", {0x8E, 0x37}, {.rdi = GUEST_MEM_SIZE}, 6);
    add("invalid sreg store", {0x8C, 0x3F}, {.rdi = GUEST_MEM_SIZE}, 6);
    add("RPL exceeds DPL", {0x8E, 0xD8}, {.rax = 0x13}, 13);
    // Descriptor 38h is data. Clear P and choose a writable type to
    // reach #NP on DS and #SS on SS, after the access checks.
    add("non-present ds", {0xC6, 0x47, 5, 0x12, 0x8E, 0xD8}, {.rax = 0x38, .rdi = GDT_ADDR + 0x38}, 11);
    add("non-present ss", {0xC6, 0x47, 5, 0x12, 0x8E, 0xD0}, {.rax = 0x38, .rdi = GDT_ADDR + 0x38}, 12);
    add("lock store", {0xF0, 0x89, 7}, {.rdi = GUEST_MEM_SIZE}, 6);
    if (!compat) {
      add("mov dil,r9b", {0x44, 0x88, 0xCF}, {.r9 = x});
      add("imm to r12b", {0x41, 0xB4, 0x8F}, {});
      add("mov al,moffs rex.w", append({0x48, 0xA0}, DATA_ADDR, 8), {}, -1, {0xAB});
      add("mov moffs,al rex.w", append({0x48, 0xA2}, DATA_ADDR, 8), {.rax = x});
    }
  }
}

// SDM Vol. 2B pp. 4-50–53. AMD lacks both direct stores on the
// test host. Require #UD in that configuration, including before #PF.
static void add_direct_store_tests(std::vector<TestCase> &tests) {
  const bool block = host_has(feature::MOVDIR64B);
  const bool integer = host_has(feature::MOVDIRI);
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, ArchState s, int fault) {
      std::vector<u8> data(128);
      for (unsigned i = 0; i < data.size(); i++) data[i] = 3 * i + 1;
      tests.push_back({.name = std::format("{} {}", compat ? 32 : 64, name),
                       .category = "Move direct stores", .code = std::move(code),
                       .initial = s, .init_data = std::move(data),
                       .expect_fault = fault >= 0, .expected_vector = fault,
                       .compat_mode = compat, .enable_paging = true});
    };
    const std::vector<u8> copy = {0x66, 0x0F, 0x38, 0xF8, 7};
    add("movdir64b unaligned overlapping source", copy,
        {.rax = DATA_ADDR, .rdi = DATA_ADDR + 1}, block ? -1 : 6);
    add("movdir64b source crosses page", copy,
        {.rax = DATA_ADDR, .rdi = GUEST_MEM_SIZE - 63}, block ? 14 : 6);
    add("movdir64b misaligned", copy, {.rax = DATA_ADDR + 1, .rdi = DATA_ADDR}, block ? 13 : 6);
    add("movdir64b register", {0x66, 0x0F, 0x38, 0xF8, 0xC1}, {}, 6);
    add("lock movdir64b", {0xF0, 0x66, 0x0F, 0x38, 0xF8, 7}, {}, 6);
    if (compat) {
      // A 16-bit offset cannot reach the data page in a flat segment.
      // Give ES and DS base 10000h in descriptor 38h. BX and AX
      // supply offsets 1000h and 1040h, ignoring the high halves.
      add("movdir64b ax,[bx]", {
          0xC7, 0x47, 4, 1, 0x92, 0xCF, 0,  // mov dword [edi+4],00CF9201h
          0x8E, 0xD9, 0x8E, 0xC1,           // mov ds,cx; mov es,cx
          0x67, 0x66, 0x0F, 0x38, 0xF8, 7},
          {.rax = 0xAAAA1040, .rbx = 0xBBBB1000, .rcx = 0x38, .rdi = GDT_ADDR + 0x38},
          block ? -1 : 6);
      add("movdir64b ax,[bx] flat", {0x67, 0x66, 0x0F, 0x38, 0xF8, 7},
          {.rax = 0x1040, .rbx = 0x1000}, block ? 14 : 6);
    }
    for (bool wide : {false, true}) {
      if (wide && compat) continue;
      std::vector<u8> code = {0x0F, 0x38, 0xF9, 7};
      if (wide) code.insert(code.begin(), 0x48);
      auto name = std::format("movdiri{} ", wide ? 64 : 32);
      for (u64 offset : {0u, 1u, 63u})
        add(name + std::to_string(offset), code,
            {.rax = 0x89ABCDEF12345678, .rdi = DATA_ADDR + offset}, integer ? -1 : 6);
      add(name + "write fault", code, {.rax = 1, .rdi = GUEST_MEM_SIZE}, integer ? 14 : 6);
      code.insert(code.begin(), 0xF0);
      add(name + "lock", code, {}, 6);
    }
    add("movdiri register", {0x0F, 0x38, 0xF9, 0xC1}, {}, 6);
    add("movdiri 66", {0x66, 0x0F, 0x38, 0xF9, 7}, {.rdi = GUEST_MEM_SIZE}, 6);
  }
}

// MOV DR ignores ModR/M.mod and operand size overrides. Read address
// registers back into a GPR so that writes are observable too.
static void add_debug_move_tests(std::vector<TestCase> &tests) {
  const u64 mov_dr_flags = amd_host() ? FL_ALL : FL_DF;
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, ArchState s, int fault = -1, bool de = false) {
      tests.push_back({.name = std::format("{} {}", compat ? 32 : 64, name),
                       .category = "Move debug registers", .code = std::move(code),
                       .initial = s, .flags_mask = fault < 0 ? mov_dr_flags : FL_ALL,
                       .expect_fault = fault >= 0, .expected_vector = fault,
                       .cr4_override = de ? guest_cr4() | 8 : 0,
                       .compat_mode = compat, .enable_paging = true});
    };
    for (u8 dr = 0; dr < 8; dr++) {
      u8 field = dr << 3;
      ArchState s;
      if (dr < 4) s.dr[dr] = 0x456712345678;
      if (dr == 4 || dr == 6) s.dr6 = 0xFFFF0FF7;
      if (dr == 5 || dr == 7) s.dr7 = 0x700;
      auto name = std::format("dr{} ", dr);
      for (u8 mod : {0, 1, 2, 3}) {
        u8 m = (mod << 6) | field;
        add(name + std::format("read mod={}", mod), {0x0F, 0x21, m}, s);
        if (dr < 4) {
          add(name + std::format("write mod={}", mod),
              {0x0F, 0x23, m, 0x0F, 0x21, u8(m | 1)}, {.rax = 0x6789ABCDEF01});
        }
      }
      add(name + "write 66", {0x66, 0x0F, 0x23, u8(0xC0 | field)}, {.rax = 0x400});
      if (dr == 4 || dr == 5) {
        add(name + "read DE", {0x0F, 0x21, u8(0xC0 | field)}, {}, 6, true);
        add(name + "write DE", {0x0F, 0x23, u8(0xC0 | field)}, {}, 6, true);
      }
    }
    for (u8 op : {0x21, 0x23}) {
      add(std::format("lock {:02x}", op), {0xF0, 0x0F, op, 0xC0}, {}, 6);
      if (!compat)
        add(std::format("rex.r {:02x}", op), {0x44, 0x0F, op, 0xC0}, {}, 6);
    }
    if (!compat) {
      add("r9 through dr1 to r10", {0x41, 0x0F, 0x23, 0xC9, 0x49, 0x0F, 0x21, 0xCA},
          {.r9 = 0x123456789ABC});
      for (u8 dr = 4; dr < 8; dr++)
        add(std::format("high dr{}", dr), {0x0F, 0x23, u8(0xC0 | (dr << 3))}, {.rax = 1ULL << 32}, 13);
    }
  }
}

// Distinguish operand width, effective address width and stack width.
// Save the result in DATA_ADDR so both the value and untouched bytes
// are compared. A failed store must leave the initial RSP intact.
static void add_push_width_tests(std::vector<TestCase> &tests) {
  using Bytes = std::vector<u8>;
  for (bool compat : {false, true}) {
    constexpr u64 sp = DATA_ADDR + 128;
    constexpr u64 nc = 0x0200000000000000;
    for (bool word : {false, true}) {
      unsigned slot = word ? 2 : compat ? 4 : 8;
      auto add = [&](std::string op, Bytes code, int fault = -1, u64 rsp = DATA_ADDR + 128) -> TestCase & {
        if (word) code.insert(code.begin(), 0x66);
        auto name = std::format("push {} {} {}", compat ? 32 : 64, word ? "66" : "default", op);
        TestCase t{.name = name, .category = "Push widths", .code = std::move(code),
                   .initial = {.rax = 0x8123456789abcdefULL, .rsp = rsp,
                               .r12 = 0x76543210fe123456ULL},
                   .init_data = Bytes(160, 0xa5),
                   .expect_fault = fault >= 0, .expected_vector = fault,
                   .compat_mode = compat, .enable_paging = true};
        for (int i = 0; i < 8; i++) t.init_data[128 + i] = 0x90 + i;
        return tests.emplace_back(std::move(t));
      };
      add("accumulator", {0x50});
      add("stack pointer", {0x54});
      add("ModRM stack pointer", {0xff,0xf4});
      add("old stack top", {0xff,0x34,0x24});
      add("imm8 positive", {0x6a,0x7f});
      add("imm8 negative", {0x6a,0x80});
      add("immediate", word ? Bytes{0x68,0x01,0x80} : Bytes{0x68,0x01,0x02,0x03,0x80});
      add("flags", {0x9c}).initial.rflags |= (1u << 16) | (1u << 21); // RF, ID
      add("push all", {0x60}, compat ? -1 : 6);
      add("LOCK memory", {0xf0,0xff,0x30}, 6);
      add("LOCK flags", {0xf0,0x9c}, 6);
      add("LOCK push all", {0xf0,0x60}, 6);
      add("unmapped source", {0xff,0x30}, 14, CODE_ADDR).initial.rax = 0;
      for (unsigned left = 1; left <= slot; left++)
        add(std::format("stack left {}", left), {0x50}, left == slot ? -1 : 14,
            GUEST_MEM_SIZE + slot - left);
      if (compat) {
        add("address16 [bx]", {0x67,0xff,0x37}, 14).initial.rbx = sp;
        continue;
      }
      add("r12", {0x41,0x54});
      add("ModRM r12", {0x41,0xff,0xf4});
      add("address32 [eax]", {0x67,0xff,0x30}).initial.rax = nc + sp;
      u32 disp = sp - (CODE_ADDR + word + 6);
      add("RIP relative", {0xff,0x35,u8(disp),u8(disp >> 8),0,0});
      add("noncanonical source", {0xff,0x30}, 13, nc + 64).initial.rax = nc;
      add("noncanonical stack", {0x9c}, 12, nc + 64);
      add("REX.W register", {0x48,0x50});
      add("REX.W ModRM", {0x48,0xff,0xf4});
      add("REX.W imm8", {0x48,0x6a,0x80});
      add("REX.W imm32", {0x48,0x68,0x12,0x89,0x90,0x90});
      add("REX.W flags", {0x48,0x9c});
      add("REX.W FS", {0x48,0x0f,0xa0});
    }
  }
}

// The slot size and the number of bytes accessed by a segment move
// can differ (SDM Vol. 2B pp. 4-398–402, 4-522). Test an unmapped
// page after the selector and mark the high bytes of a mapped slot.
static void add_segment_stack_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) for (bool word : {false, true})
  for (bool store : {false, true}) for (u8 seg = 0; seg < 6; seg++) {
    if (!store && seg == 1) continue; // no POP CS
    unsigned slot = word ? 2 : compat ? 4 : 8;
    bool valid = compat || seg >= 4;
    unsigned width = amd_host() || (store && slot == 8) ? slot : 2;
    u8 push = seg < 4 ? 6 + 8 * seg : 0xA0 + 8 * (seg - 4);
    for (unsigned left : {0u, 1u, 2u, 4u, 8u}) {
      if (left > slot || (!valid && left != 1)) continue;
      u64 addr = left ? GUEST_MEM_SIZE - left : DATA_ADDR;
      std::vector<u8> code;
      if (!store && left >= 2) {
        // Put a valid selector in the low word, even for POP SS.
        code = {0x66, 0xC7, 7, 0x10, 0};
      }
      if (word) code.push_back(0x66);
      if (seg >= 4) code.push_back(0x0F);
      code.push_back(push + !store);
      if (!store) code.insert(code.end(), {0x8C, u8(0xC1 | seg << 3)});
      int fault = !valid ? 6 : left && left < width ? 14 : -1;
      tests.push_back({.name = std::format("{} {}{} sreg{} left {}", compat ? 32 : 64,
                                          store ? "push" : "pop", 8 * slot, seg, left),
                       .category = "Pop segment", .code = std::move(code),
                       .initial = {.rdi = addr, .rsp = addr + (store ? slot : 0)},
                       .init_data = {0x10, 0, 0xA5, 0xA5, 0x5A, 0x5A, 0x5A, 0x5A},
                       .expect_fault = fault >= 0, .expected_vector = fault,
                       .compat_mode = compat, .enable_paging = true});
    }
  }
}

// SDM Vol. 2B pp. 4-398–410. Give the implicit stack a data page
// with distinct bytes. A fault uses IST1 so that even an inaccessible
// stack is observable through the saved exception frame.
static void add_pop_tests(std::vector<TestCase> &tests) {
  using Bytes = std::vector<u8>;
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, Bytes code, ArchState s, int vector = -1, Bytes data = {}) {
      if (data.empty()) {
        data.resize(64);
        for (unsigned i = 0; i < data.size(); i++) data[i] = 3 * i + 5;
      }
      tests.push_back({.name = std::format("{} {}", compat ? 32 : 64, name),
                       .category = "Pop operands", .code = std::move(code), .initial = s,
                       .init_data = std::move(data), .expect_fault = vector >= 0,
                       .expected_vector = vector, .compat_mode = compat, .enable_paging = true});
    };
    for (bool word : {false, true}) {
      unsigned n = word ? 2 : compat ? 4 : 8;
      auto label = std::format("pop{} ", n * 8);
      auto encode = [&](Bytes op) {
        if (word) op.insert(op.begin(), 0x66);
        return op;
      };
      ArchState s = {.rdi = DATA_ADDR + 32, .rsp = DATA_ADDR};
      ArchState bad = {.rsp = GUEST_MEM_SIZE - n + 1};
      add(label + "opcode reg", encode({0x58}), s);
      add(label + "opcode sp", encode({0x5C}), s);
      add(label + "rm reg", encode({0x8F, 0xC1}), s);
      add(label + "rm sp", encode({0x8F, 0xC4}), s);
      add(label + "mem", encode({0x8F, 7}), s);
      add(label + "post-increment", encode({0x8F, 4, 0x24}), s);
      add(label + "post-increment disp8", encode({0x8F, 0x44, 0x24, 5}), s);
      add(label + "unmapped source", encode({0x58}), bad, 14);
      add(label + "unmapped destination", encode({0x8F, 7}), {.rdi = GUEST_MEM_SIZE, .rsp = DATA_ADDR}, 14);
      add(label + "lock", encode({0xF0, 0x8F, 7}), bad, 6);
      if (!compat) {
        for (u8 rex : {0x41, 0x44}) {
          add(label + std::format("rex {:02x} opcode", rex), encode({rex, 0x58}), s);
          add(label + std::format("rex {:02x} modrm", rex), encode({rex, 0x8F, 0xC0}), s);
        }
        add(label + "67h esp", encode({0x67, 0x8F, 4, 0x24}), s);
        add(label + "r12 base", encode({0x41, 0x8F, 4, 0x24}),
            {.rsp = DATA_ADDR, .r12 = DATA_ADDR + 32});
        add(label + "noncanonical stack", encode({0x58}), {.rsp = 1ULL << 60}, 12);
        add(label + "noncanonical dest", encode({0x8F, 7}), {.rdi = 1ULL << 60, .rsp = DATA_ADDR}, 13);
      }
      add(label + "popa", encode({0x61}), s, compat ? -1 : 6);
      if (compat) {
        // Move the page boundary across each slot, including the SP image.
        for (unsigned i = 0; i < 8; i++) {
          add(label + std::format("popa slot {}", i), encode({0x61}), {.rsp = GUEST_MEM_SIZE - n * i}, 14);
          // A read breakpoint observes the discarded SP slot too.
          ArchState trap = {.rsp = DATA_ADDR};
          trap.dr[0] = DATA_ADDR + n * i;
          trap.dr7 = 0x30401;
          add(label + std::format("popa breakpoint {}", i), encode({0x61, 0x90}), trap, 1);
        }
      }
      add(label + "lock popa", encode({0xF0, 0x61}), bad, 6);
      for (u64 value : {0ULL, 0xFFFFFFFFFFFFFEFFULL, 0x240200ULL}) {
        Bytes flags(8);
        for (unsigned i = 0; i < 8; i++) flags[i] = value >> (8 * i);
        add(label + std::format("popf {:#x}", value), encode({0x9D}),
            {.rsp = DATA_ADDR, .rflags = initial_flags() | 0x240000}, -1, flags);
      }
      add(label + "fs RPL exceeds DPL", encode({0x0F, 0xA1}), s, 13, {0x13, 0});
      add(label + "popf source fault", encode({0x9D}), bad, 14);
      add(label + "lock popf", encode({0xF0, 0x9D}), bad, 6);
    }
    if (!compat) {
      add("66 REX.W pop", {0x66, 0x48, 0x58}, {.rsp = DATA_ADDR});
      add("66 REX.W popf", {0x66, 0x48, 0x9D}, {.rsp = DATA_ADDR}, -1, {2, 0, 0x24, 0});
    }
    Bytes long_pop(13, 0x36);
    long_pop.insert(long_pop.end(), {0x8F, 4, 0x24});
    add("overlong pop sib before stack fault", long_pop, {.rsp = GUEST_MEM_SIZE}, 13);
    long_pop[14] = 0x47;
    add("overlong pop disp8 before stack fault", long_pop, {.rsp = GUEST_MEM_SIZE}, 13);
    // Both hosts fetch every byte of the POP destination before
    // rejecting LOCK. Place ModR/M, SIB or disp8 just beyond byte 15.
    for (u8 rm : {0xC1, 0x04, 0x47}) {
      for (int len : {15, 16, 17}) {
        Bytes code(len - (rm == 0xC1 ? 3 : 4), 0x36);
        code.insert(code.end(), {0xF0, 0x8F, rm});
        if (rm != 0xC1) code.push_back(0x24);
        add(std::format("lock pop modrm={:02x} length={}", rm, len), code,
            {.rsp = GUEST_MEM_SIZE}, len == 15 ? 6 : 13);
      }
    }

    for (unsigned bits : {16, 32, 64}) {
      if (compat && bits == 64) continue;
      auto label = std::format("popcnt{} ", bits);
      auto count = [&](u8 modrm) {
        Bytes code{0xF3};
        if (bits == 16) code.push_back(0x66);
        if (bits == 64) code.push_back(0x48);
        code.insert(code.end(), {0x0F, 0xB8, modrm});
        return code;
      };
      int vector = host_has(feature::POPCNT) ? -1 : 6;
      for (u64 x : {0ULL, ~0ULL, 0x55555555AAAAAAAAULL, 1ULL << (bits - 1)})
        add(label + std::format("alias {:#x}", x), count(0xC0), {.rax = x}, vector);
      add(label + "unaligned memory", count(7), {.rdi = DATA_ADDR + 1}, vector);
      add(label + "zero memory", count(7), {.rdi = DATA_ADDR}, vector, Bytes(8));
      add(label + "page fault", count(7), {.rdi = GUEST_MEM_SIZE - bits / 8 + 1}, vector == 6 ? 6 : 14);
      Bytes lock = count(7);
      lock.insert(lock.begin(), 0xF0);
      add(label + "lock", lock, {.rdi = GUEST_MEM_SIZE}, 6);
    }
  }
}

// SCAS always subtracts ES:[DI] from the accumulator. STOS writes
// that same accumulator and neither instruction accepts an override.
static void add_scan_store_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) {
    for (int bytes : {1, 2, 4, 8}) {
      if (compat && bytes == 8) continue;
      for (bool scan : {false, true}) {
        for (u8 prefix : {0, 0xF3, 0xF2}) {
          u64 sign = 1ULL << (8 * bytes - 1);
          auto add = [&](std::string label, u64 addr, int fault = -1) -> TestCase & {
            TestCase t;
            t.name = std::format("{} {:02x} {}{} {}", compat ? 32 : 64, prefix,
                                 scan ? "scas" : "stos", 8 * bytes, label);
            t.category = "Scan and store";
            t.compat_mode = compat;
            t.enable_paging = true;
            t.expect_fault = fault >= 0;
            t.expected_vector = fault;
            if (prefix) {
              t.code.push_back(prefix);
              t.initial.rcx = 3;
            }
            if (bytes == 2) t.code.push_back(0x66);
            if (bytes == 8) t.code.push_back(0x48);
            t.code.push_back(u8((scan ? 0xAE : 0xAA) + (bytes != 1)));
            t.initial.rax = scan ? sign : 0x123456789ABCDEF0;
            t.initial.rdi = addr;
            return tests.emplace_back(std::move(t));
          };
          for (bool down : {false, true}) {
            auto &t = add(down ? "backward" : "forward", DATA_ADDR + 1 + (down ? 2 * bytes : 0));
            if (down) t.initial.rflags |= FL_DF;
            t.init_data.resize(2 + 3 * bytes, 0x55);
            if (scan) {
              // REPE finds a difference on comparison two. REPNE finds
              // equality there. Plain SCAS computes signed minimum - 1.
              for (int i = 0; i < 3; i++) {
                bool equal = prefix && ((i == 1) == (prefix == 0xF2));
                u64 value = equal ? sign : 1;
                memcpy(t.init_data.data() + 1 + i * bytes, &value, bytes);
              }
            }
          }
          auto &lock = add("LOCK", DATA_ADDR, 6);
          lock.code.insert(lock.code.begin(), 0xF0);
          add("first fault", GUEST_MEM_SIZE - bytes + 1, 14);
          if (!compat) add("noncanonical", 0x0100000000000000, 13);
          if (!prefix) continue;
          auto &zero = add("empty", GUEST_MEM_SIZE);
          zero.initial.rcx = 0;
          // Only the first two elements fit. REPE scans zeroes here.
          auto &end = add("third fault", GUEST_MEM_SIZE - 2 * bytes, 14);
          if (scan && prefix == 0xF3) end.initial.rax = 0;
          if (scan) {
            add("stop at page end", GUEST_MEM_SIZE - bytes).initial.rax = prefix == 0xF3;
            // On the final element, both termination conditions can hold.
            auto &last = add("both conditions", GUEST_MEM_SIZE - bytes);
            last.initial.rcx = 1;
            last.initial.rax = prefix == 0xF3;
            if (!compat) {
              auto &wide = add("ECX zero with RCX remaining", DATA_ADDR);
              wide.initial.rcx = 0x100000001;
              wide.initial.rax = prefix == 0xF3;
            }
          }
        }
      }
    }
  }
}

// F2 has no specified conditional-repeat meaning on these opcodes.
// Compare its count-only behavior with F3, including the I/O log.
static void add_count_repeat_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true})
  for (u8 op : {0x6C, 0x6E, 0xA4, 0xAC})
  for (u8 prefix : {0xF2, 0xF3})
  for (int bytes : {1, 2, 4, 8}) {
    bool io = op < 0xA0;
    if (bytes == 8 && (io || compat)) continue;
    for (bool down : {false, true}) {
      TestCase t;
      t.name = std::format("{} {:02x} {:02x} width={} DF={}", compat ? 32 : 64,
                           prefix, op, bytes * 8, down);
      t.category = "Count-only repeat";
      t.compat_mode = compat;
      t.code.push_back(prefix);
      if (bytes == 2) t.code.push_back(0x66);
      if (bytes == 8) t.code.push_back(0x48);
      t.code.push_back(op + (bytes != 1));
      t.initial.rcx = 3;
      if (down) t.initial.rflags |= FL_DF;
      if (io) t.initial.rdx = 0x80;
      int start = down ? 2 * bytes : 0;
      if (op != 0x6C) t.initial.rsi = DATA_ADDR + start;
      if (op == 0x6C || op == 0xA4) t.initial.rdi = DATA_ADDR + 32 + start;
      t.init_data.resize(64);
      for (int i = 0; i < 64; i++) t.init_data[i] = 0x20 + i;
      tests.push_back(std::move(t));
    }
  }
}

// C2/C3 use the near-branch size. CA/CB pop an offset and a CS
// selector in two operand-sized slots, with an optional outer stack.
static void add_return_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, u64 rsp, std::vector<u8> frame,
                   int fault = -1) {
      tests.push_back({.name = std::format("{} {}", compat ? 32 : 64, name),
                       .category = "RET frames", .code = std::move(code),
                       .initial = {.rsp = rsp}, .init_data = std::move(frame),
                       .expect_fault = fault >= 0, .expected_vector = fault,
                       .compat_mode = compat, .enable_paging = true});
    };
    for (bool far : {false, true}) for (bool imm : {false, true}) {
      const u8 op = (far ? 0xca : 0xc2) + !imm;
      auto name = std::format("{}{}", far ? "retf" : "ret", imm ? " imm" : "");
      auto encode = [&](int width) {
        std::vector<u8> code;
        if (width == 2) code.push_back(0x66);
        if (width == 8 && far) code.push_back(0x48);
        code.push_back(op);
        if (imm) code.insert(code.end(), {0xff,0xff});
        return code;
      };
      for (int n : {2, 4, 8}) {
        if ((compat && n == 8) || (!compat && !far && n == 4)) continue;
        auto code = encode(n);
        int slot = !far && !compat && !amd_host() ? 8 : n;
        auto label = std::format("{} {} ", name, n * 8);
        auto run = [&](std::string suffix, u64 target, u16 cs, int fault) {
          std::vector<u8> frame(far ? 2 * slot : slot, 0xa5);
          memcpy(frame.data(), &target, slot);
          if (far) memcpy(frame.data() + slot, &cs, 2);
          add(label + suffix, code, DATA_ADDR, frame, fault);
        };
        // The low 64 KiB are unmapped. A word target faults on the
        // next fetch with the post-RET stack, even for an empty callee.
        run("current segment", CODE_ADDR + code.size(), compat ? 0x48 : 8, slot == 2 ? 14 : -1);
        if (!compat) add(label + "noncanonical stack", code, 0x0100000000000000, {}, 12);
        if (far) {
          run("null CS", CODE_ADDR, 0, 13);
          run("data CS", CODE_ADDR, 0x10, 13);
          run("TSS as CS", CODE_ADDR, 0x18, 13);
          run("CPL mismatch", CODE_ADDR, 0x50, 13);
          run("past GDT", CODE_ADDR, 0xfff8, 13);
          if (slot != 2) run("change mode", CODE_ADDR + code.size(), compat ? 8 : 0x48, -1);
          if (slot == 8)
            run("compat high EIP", (1ULL << 32) + CODE_ADDR + code.size(), 0x48,
                amd_host() ? 13 : -1);
        }
        if (slot == 8) run("noncanonical", 0x0100000000000000, 8, 13);
        add(label + "missing offset", code, GUEST_MEM_SIZE - slot + 1, {}, 14);
        if (far) add(label + "missing selector", code, GUEST_MEM_SIZE - slot - 1, {}, 14);
      }
      auto code = encode(compat ? 4 : 8);
      code.insert(code.begin(), 15 - code.size(), 0x67);
      add(name + " 15 bytes", code, GUEST_MEM_SIZE, {}, 14);
      code.insert(code.begin(), 0x67);
      add(name + " 16 bytes", code, GUEST_MEM_SIZE, {}, 13);
      auto lock = encode(compat ? 4 : 8);
      lock.insert(lock.begin(), 0xf0);
      add(name + " LOCK", lock, GUEST_MEM_SIZE, {}, 6);
      if (!far) continue;
      for (int n : {4, 8}) {
        if (compat && n == 8) continue;
        // Select a ring-3 code segment. HLT at the target takes #GP
        // after the transfer, exposing the final user stack pointer.
        auto transfer = encode(n);
        const int adjustment = imm ? 8 : 0;
        if (imm) {
          transfer[transfer.size() - 2] = adjustment;
          transfer.back() = 0;
        }
        auto outer = [&](u16 ss, u16 absent = 0, bool high_sp = false) {
          std::vector<u8> op;
          auto label = std::format("outer SS={:x}", ss);
          int fault = 13;
          if (absent) {
            // Clear the present bit of the selected user descriptor.
            // #NP reports the code selector and #SS the stack selector.
            u32 addr = GDT_ADDR + absent + 5;
            op = {0xb8,u8(addr),u8(addr >> 8),u8(addr >> 16),0,
                  0xc6,0,u8(absent == 0x50 ? 0x7a : 0x72)};
            label = absent == 0x50 ? "absent CS" : "absent SS";
            fault = absent == 0x50 ? 11 : 12;
          }
          op.insert(op.end(), transfer.begin(), transfer.end());
          std::vector<u8> frame(4 * n + adjustment, 0xa5);
          u64 target = CODE_ADDR + op.size();
          u64 sp = DATA_ADDR + 0x200;
          if (high_sp) {
            sp += 1ULL << 32;
            label = "high RSP";
          }
          u16 cs = 0x53;
          memcpy(frame.data(), &target, n);
          memcpy(frame.data() + n, &cs, 2);
          memcpy(frame.data() + 2 * n + adjustment, &sp, n);
          memcpy(frame.data() + 3 * n + adjustment, &ss, 2);
          add(std::format("{} {} {}", name, n * 8, label), op, DATA_ADDR, frame, fault);
        };
        outer(0x5b);
        outer(0);
        outer(0x10);
        outer(0x53);
        outer(0x5b, 0x50);
        outer(0x5b, 0x58);
        if (n == 8) outer(0x5b, 0, true);

        // At the outer SS slot, leave one or two selector bytes
        // mapped. A successful return reaches HLT in user mode.
        for (int left : {1, 2}) {
          std::vector<u8> op;
          if (n == 8) op.push_back(0x48);
          op.insert(op.end(), {0xc7,0x04,0x24,0,0,1,0,
                               0x66,0xc7,0x44,0x24,u8(n),0x53,0});
          if (n == 8) op.push_back(0x48);
          op.insert(op.end(), {0xc7,0x44,0x24,u8(2 * n + adjustment),0,0x12,1,0});
          if (left == 2) op.push_back(0x66);
          op.insert(op.end(), {u8(left == 2 ? 0xc7 : 0xc6),0x44,0x24,u8(3 * n + adjustment),0x5b});
          if (left == 2) op.push_back(0);
          op.insert(op.end(), transfer.begin(), transfer.end());
          op[3 + (n == 8)] = op.size();
          add(std::format("{} {} outer SS bytes={}", name, n * 8, left), op,
              GUEST_MEM_SIZE - 3 * n - adjustment - left, {},
              left == 2 && !amd_host() ? 13 : 14);
        }

        // Leave only the two selector bytes mapped in the last slot.
        int size = 7 + 7 + transfer.size();
        std::vector<u8> short_cs = {0xc7,0x04,0x24,u8(size),0,1,0,
                                    0x66,0xc7,0x44,0x24,u8(n),u8(compat ? 0x48 : 8),0};
        short_cs.insert(short_cs.end(), transfer.begin(), transfer.end());
        add(std::format("{} {} selector ends at page", name, 8 * n),
            short_cs, GUEST_MEM_SIZE - n - 2, {}, amd_host() ? 14 : -1);
      }
    }
  }
}

// Compare TEST results with the input registers and memory intact.
// TZCNT sizes, source/destination overlap and zero input exercise
// both defined flags. On a fault all flags must survive.
static void add_test_and_count_tests(std::vector<TestCase> &tests) {
  using Bytes = std::vector<u8>;
  for (bool compat : {true, false}) for (int bytes : {1, 2, 4, 8}) {
    if (compat && bytes == 8) continue;
    bool byte = bytes == 1;
    auto add = [&](std::string name, Bytes op, u64 x, u64 mask, int fault = -1,
                   u64 ptr = DATA_ADDR) -> TestCase & {
      if (bytes == 2) op.insert(op.begin(), 0x66);
      if (bytes == 8) {
        // REX follows all legacy prefixes.
        op.insert(op.begin() + (op.front() == 0xf3), 0x48);
      }
      TestCase t{.name = std::format("{} {} {} x={:x}", compat ? 32 : 64, name, bytes * 8, x),
                 .category = "TEST and TZCNT", .code = std::move(op),
                 .initial = {.rax = x, .rcx = 0xfedcba9876543281ULL, .rdi = ptr},
                 .flags_mask = fault >= 0 ? FL_ALL : mask,
                 .expect_fault = fault >= 0, .expected_vector = fault,
                 .compat_mode = compat, .enable_paging = true};
      t.init_data.resize(8);
      memcpy(t.init_data.data(), &x, 8);
      return tests.emplace_back(std::move(t));
    };
    if (byte) {
      // AH = 01h and SPL = 80h. REX selects the latter for byte code 4.
      add("test ah,al", {0x84,0xc4}, 0x0180, FL_NO_AF).initial.rsp = DATA_ADDR + 0x80;
      add("test al,ah", {0x84,0xe0}, 0x0180, FL_NO_AF).initial.rsp = DATA_ADDR + 0x80;
      if (!compat) {
        add("test spl,al", {0x40,0x84,0xc4}, 0x0180, FL_NO_AF).initial.rsp = DATA_ADDR + 0x80;
        add("test al,spl", {0x40,0x84,0xe0}, 0x0180, FL_NO_AF).initial.rsp = DATA_ADDR + 0x80;
      }
    }
    u8 test = byte ? 0x84 : 0x85;
    u8 group = byte ? 0xf6 : 0xf7;
    Bytes imm(bytes == 8 ? 4 : bytes);
    imm.back() = 0x80;
    auto immediate = [&](Bytes code) {
      code.insert(code.end(), imm.begin(), imm.end());
      return code;
    };
    for (u64 x : {0ULL, 1ULL, 0x81ULL, 1ULL << (8 * bytes - 1)}) {
      add("test accumulator", immediate({u8(byte ? 0xa8 : 0xa9)}), x, FL_NO_AF);
      for (bool mem : {false, true}) {
        u8 rm = mem ? 0x07 : 0xc0;
        std::string form = mem ? " memory" : " register";
        add("test reg" + form, {test, u8(rm | 8)}, x, FL_NO_AF);
        add("test imm" + form, immediate({group, rm}), x, FL_NO_AF);
        if (!byte && host_has(feature::BMI1)) {
          add("tzcnt" + form, {0xf3,0x0f,0xbc,u8(rm | 8)}, x, FL_CF | FL_ZF);
          if (!mem) add("tzcnt self", {0xf3,0x0f,0xbc,0xc0}, x, FL_CF | FL_ZF);
        }
      }
    }
    // Both vendors also decode /1 as TEST. A final immediate must
    // contribute to the next RIP for RIP-relative addressing.
    add("test /1", immediate({group,0x0f}), ~0ULL, FL_NO_AF);
    if (!compat) {
      u32 disp = DATA_ADDR - (CODE_ADDR + 6 + imm.size() + (bytes == 2 || bytes == 8));
      add("test RIP relative", immediate({group,5,u8(disp),u8(disp >> 8),0,0}),
          ~0ULL, FL_NO_AF);
    }
    for (int fault : {13, 14}) {
      if (compat && fault == 13) continue;
      u64 ptr = fault == 14 ? GUEST_MEM_SIZE - bytes + 1 : 1ULL << 60;
      auto name = std::format(" #{}", fault);
      add("test reg" + name, {test,0x0f}, 0, FL_ALL, fault, ptr);
      add("test imm" + name, immediate({group,0x07}), 0, FL_ALL, fault, ptr);
      if (!byte && host_has(feature::BMI1))
        add("tzcnt" + name, {0xf3,0x0f,0xbc,0x0f}, 0, FL_ALL, fault, ptr);
    }
  }
}

// SDM Vol. 2D pp. 6-27 to 6-41. Exercise the destination and source
// aliases as well as a fault before either output can be committed.
static void add_exchange_and_xor_tests(std::vector<TestCase> &tests) {
  constexpr u64 a = 0x913500008000807F;
  constexpr u64 b = 0x7FFFFFFFFFFF7FFF;
  std::vector<u8> data(sizeof(b));
  memcpy(data.data(), &b, sizeof(b));
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, ArchState init,
                   std::vector<u8> mem = {}, int fault = -1) -> TestCase & {
      tests.push_back({.name = std::move(name),
                       .category = compat ? "Exchange and XOR compatibility" : "Exchange and XOR long mode",
                       .code = std::move(code), .initial = init, .init_data = std::move(mem),
                       .expect_fault = fault >= 0, .expected_vector = fault,
                       .compat_mode = compat, .enable_paging = true});
      return tests.back();
    };
    add("xadd al,ah", {0x0F,0xC0,0xE0}, {.rax = a});
    add("xadd eax,eax", {0x0F,0xC1,0xC0}, {.rax = a});
    add("xchg al,ah", {0x86,0xE0}, {.rax = a});
    add("xchg ax,cx ModRM", {0x66,0x87,0xC8}, {.rax = a, .rcx = b});
    if (compat) {
      add("xchg ax,cx short", {0x66,0x91}, {.rax = a, .rcx = b});
      add("xadd m8,ah", {0x0F,0xC0,0x27}, {.rax = a, .rdi = DATA_ADDR}, data);
    } else {
      add("xchg eax,eax short NOP", {0x90}, {.rax = a});
    }
    add("xchg eax,eax ModRM", {0x87,0xC0}, {.rax = a});
    add("lock xchg eax,ecx", {0xF0,0x87,0xC8}, {}, {}, 6);
    for (int bits : {8, 16, 32, 64}) {
      if (compat && bits == 64) continue;
      auto encode = [&](std::initializer_list<u8> op, int immediate = 0) {
        std::vector<u8> code;
        if (bits == 16) code.push_back(0x66);
        if (bits == 64) code.push_back(0x48);
        code.insert(code.end(), op);
        constexpr u8 imm[] = {0x80,0xAB,0xCD,0xF0};
        code.insert(code.end(), imm, imm + immediate);
        return code;
      };
      bool byte = bits == 8;
      auto m = std::format("m{}", bits);
      ArchState pair{.rax = a, .rdi = DATA_ADDR};
      add("xchg " + m + ",acc", encode({u8(byte ? 0x86 : 0x87),0x07}), pair, data);
      if (!byte) {
        add("xadd " + m + ",acc", encode({0x0F,0xC1,0x07}), pair, data);
        add(std::format("xadd r{},r{}", bits, bits), encode({0x0F,0xC1,0xC8}),
            {.rax = a, .rcx = b});
      }
      // The ALU boundary matrix covers 30/31 reg-reg in long mode.
      // Use a negative immediate at each width to expose sign extension.
      int n = bits == 64 ? 4 : bits / 8;
      add(std::format("xor acc{} imm{}", bits, n * 8),
          encode({u8(byte ? 0x34 : 0x35)}, n), {.rax = a}).flags_mask = FL_NO_AF;
      for (bool mem : {false, true}) {
        auto rm = std::format("{}{}", mem ? "m" : "r", bits);
        u8 modrm = mem ? 0x07 : 0xC1; // [rdi] or rcx
        u8 group = modrm | 0x30; // /6
        auto x = [&](std::string name, std::vector<u8> code, bool acc = false) {
          ArchState s = mem ? ArchState{.rdi = DATA_ADDR} : ArchState{.rcx = b};
          if (acc) s.rax = a;
          add("xor " + name, std::move(code), s, mem ? data : std::vector<u8>{})
              .flags_mask = FL_NO_AF;
        };
        x(rm + ",imm" + std::to_string(n * 8), encode({u8(byte ? 0x80 : 0x81),group}, n));
        if (!byte && (mem || bits != 64))
          x(rm + ",imm8", encode({0x83,group}, 1));
        if (mem || compat)
          x(rm + ",acc", encode({u8(byte ? 0x30 : 0x31),modrm}), true);
        x("acc," + rm, encode({u8(byte ? 0x32 : 0x33),modrm}), true);
      }
    }
    add("lock xor m32,imm8", {0xF0,0x83,0x37,0x80}, {.rdi = DATA_ADDR}, data)
        .flags_mask = FL_NO_AF;
    add("lock xor eax,m32", {0xF0,0x33,0x07}, {}, {}, 6);
    add("xor m32,0 write fault", {0x83,0x37,0}, {.rdi = GUEST_MEM_SIZE}, {}, 14);
    // The memory address must use the original value of the exchanged register.
    add("lock xchg address alias", {0xF0,0x66,0x87,0x3F}, {.rdi = DATA_ADDR}, data);
    add("lock xadd address alias", {0xF0,0x66,0x0F,0xC1,0x3F}, {.rdi = DATA_ADDR}, data);
    ArchState end{.rax = a, .rdi = GUEST_MEM_SIZE - 1};
    add("xadd split page", {0x0F,0xC1,0x07}, end, {}, 14);
    add("xchg write fault", {0x87,0x07}, {.rax = a, .rdi = GUEST_MEM_SIZE}, {}, 14);

    // A 32-bit address discards the high half of RBX even with REX.W.
    ArchState table{.rax = a | 0xff, .rbx = (1ULL << 60) + DATA_ADDR - 255};
    if (compat) {
      add("xlat ebx", {0xD7}, table, {0x5A});
    } else {
      add("xlat rbx noncanonical", {0xD7}, table, {}, 13);
      add("xlat ebx REX.W", {0x67,0x48,0xD7}, table, {0x5A});
    }
    add("lock xlat", {0xF0,0xD7}, {}, {}, 6);
  }
}

void add_baseline_tests(std::vector<TestCase> &tests) {
  add_exchange_and_xor_tests(tests);
  add_test_and_count_tests(tests);
  add_return_tests(tests);
  add_pop_tests(tests);
  add_push_width_tests(tests);
  add_segment_stack_tests(tests);
  add_scan_store_tests(tests);
  add_count_repeat_tests(tests);
  add_move_tests(tests);
  add_direct_store_tests(tests);
  add_debug_move_tests(tests);
  std::string cat;

  auto add = [&](const std::string &name, std::vector<u8> code, ArchState init,
                 u64 mask = FL_ALL) {
    tests.push_back({name, cat, std::move(code), init, mask});
  };

  auto add_mem = [&](const std::string &name, std::vector<u8> code, ArchState init,
                     u64 mask, std::vector<u8> data, size_t cmp_len) {
    tests.push_back({name, cat, std::move(code), init, mask, 0, false, std::move(data), cmp_len});
  };

  // The common background supplies preserved GPR, vector, and mask state.
  // Also vary control flags, initializing only each instruction's inputs.
  cat = "Baseline/State preservation";
  for (bool set_flags : {false, true}) {
    ArchState flags = {};
    if (set_flags)
      flags.rflags |= FL_DF | (1ULL << 9) | (3ULL << 12) | (1ULL << 14)
                             | (1ULL << 18) | (1ULL << 21); // IF, IOPL, NT, AC, ID
    std::string suffix = set_flags ? " control flags set" : " control flags clear";
    add("nop preserves state" + suffix, {0x90}, flags);
    ArchState simd = flags;
    simd.xmm[1] = xmm_from_u64(0x0123456789ABCDEF, 0xFEDCBA9876543210);
    add("movdqa preserves other state" + suffix, {0x66, 0x0F, 0x6F, 0xC1}, simd);
    simd.xmm[2] = xmm_from_u64(0xA5A5A5A5A5A5A5A5, 0x5A5A5A5A5A5A5A5A);
    add("vpxor preserves other state" + suffix, {0xC5, 0xF5, 0xEF, 0xC2}, simd);
    ArchState shift = flags;
    shift.rax = 0x0123456789ABCDEF;
    add("shl al,0 preserves flags" + suffix, {0xC0, 0xE0, 0x00}, shift);
  }

  // =====================================================================
  // 1. ALU reg,reg — all 8 operations at 64-bit
  //    Exercises: exec_add_reg_reg, exec_or, exec_adc_reg_reg, exec_sbb_reg_reg,
  //    exec_and, exec_sub, exec_xor, exec_cmp through decode_alu.sail
  // =====================================================================
  cat = "Baseline/ALU reg,reg";
  ArchState alu = {};
  alu.rax = 0x0000000000000037;  // 55
  alu.rbx = 0x000000000000001E;  // 30
  alu.rflags = initial_flags();

  // op RAX, RBX (64-bit): REX.W=48, opcode, ModRM=D8 (mod=11,reg=rbx,rm=rax)
  add("add rax,rbx",  {0x48, 0x01, 0xD8}, alu);
  add("or rax,rbx",   {0x48, 0x09, 0xD8}, alu);
  add("and rax,rbx",  {0x48, 0x21, 0xD8}, alu);
  add("sub rax,rbx",  {0x48, 0x29, 0xD8}, alu);
  add("xor rax,rbx",  {0x48, 0x31, 0xD8}, alu);
  add("cmp rax,rbx",  {0x48, 0x39, 0xD8}, alu);

  // ADC/SBB need CF set to exercise the carry-in path
  ArchState alu_cf = alu;
  alu_cf.rflags = initial_flags(FL_CF, FL_CF);  // CF=1
  add("adc rax,rbx cf=1",  {0x48, 0x11, 0xD8}, alu_cf);
  add("sbb rax,rbx cf=1",  {0x48, 0x19, 0xD8}, alu_cf);

  // ADC/SBB with CF=0
  alu_cf.rflags = initial_flags(FL_CF, 0);
  add("adc rax,rbx cf=0",  {0x48, 0x11, 0xD8}, alu_cf);
  add("sbb rax,rbx cf=0",  {0x48, 0x19, 0xD8}, alu_cf);

  // =====================================================================
  // 2. ALU operand sizes — exercises all 4 OperandSize branches
  //    32-bit should zero-extend upper 32 bits of dest.
  //    16-bit and 8-bit should preserve upper bits.
  // =====================================================================
  cat = "Baseline/ALU operand sizes";
  ArchState sz = {};
  sz.rax = 0xFFFFFFFF00000005;
  sz.rbx = 0xFFFFFFFF00000003;
  sz.rflags = initial_flags();

  // ADD EAX, EBX (32-bit, no REX.W): zeroes upper 32 bits
  add("add eax,ebx (32)",  {0x01, 0xD8}, sz);
  // ADD AX, BX (16-bit, 66h prefix): preserves upper 48 bits
  add("add ax,bx (16)",    {0x66, 0x01, 0xD8}, sz);
  // ADD AL, BL (8-bit): preserves upper 56 bits
  add("add al,bl (8)",     {0x00, 0xD8}, sz);

  // SUB in different sizes
  add("sub eax,ebx (32)",  {0x29, 0xD8}, sz);
  add("sub ax,bx (16)",    {0x66, 0x29, 0xD8}, sz);
  add("sub al,bl (8)",     {0x28, 0xD8}, sz);

  // AND/OR/XOR at 32-bit (test zero-extension)
  add("and eax,ebx (32)",  {0x21, 0xD8}, sz);
  add("or eax,ebx (32)",   {0x09, 0xD8}, sz);
  add("xor eax,ebx (32)",  {0x31, 0xD8}, sz);

  // =====================================================================
  // 3. ALU reg,imm — exercises immediate operand fetch paths
  //    Group 1: 83 /op imm8 (sign-extended), 81 /op imm32
  // =====================================================================
  cat = "Baseline/ALU reg,imm";
  ArchState imm = {};
  imm.rax = 100;
  imm.rflags = initial_flags();

  // ADD RAX, imm8:  48 83 C0 imm8 (ModRM=C0: /0=ADD, rm=rax)
  add("add rax,imm8",   {0x48, 0x83, 0xC0, 0x2A}, imm);  // +42
  // SUB RAX, imm8:  48 83 E8 imm8 (ModRM=E8: /5=SUB, rm=rax)
  add("sub rax,imm8",   {0x48, 0x83, 0xE8, 0x0A}, imm);  // -10
  // AND RAX, imm8:  48 83 E0 imm8 (ModRM=E0: /4=AND, rm=rax)
  add("and rax,imm8",   {0x48, 0x83, 0xE0, 0x0F}, imm);  // & 0xF
  // XOR RAX, imm8:  48 83 F0 imm8 (ModRM=F0: /6=XOR, rm=rax)
  add("xor rax,imm8",   {0x48, 0x83, 0xF0, 0xFF}, imm);  // ^ (-1)
  // CMP RAX, imm8:  48 83 F8 imm8 (ModRM=F8: /7=CMP, rm=rax)
  add("cmp rax,imm8",   {0x48, 0x83, 0xF8, 0x64}, imm);  // cmp 100
  // ADC RAX, imm8 with CF=1:
  ArchState imm_cf = imm;
  imm_cf.rflags = initial_flags(FL_CF, FL_CF);
  add("adc rax,imm8 cf=1", {0x48, 0x83, 0xD0, 0x05}, imm_cf);  // +5+CF
  // SBB RAX, imm8 with CF=1:
  add("sbb rax,imm8 cf=1", {0x48, 0x83, 0xD8, 0x05}, imm_cf);  // -5-CF

  // ADD RAX, imm32:  48 81 C0 imm32 (sign-extended to 64)
  add("add rax,imm32",  {0x48, 0x81, 0xC0, 0x00, 0x01, 0x00, 0x00}, imm);  // +256

  // Negative imm8 (sign extension): ADD RAX, -1
  add("add rax,-1 (imm8)", {0x48, 0x83, 0xC0, 0xFF}, imm);  // +(-1)

  // =====================================================================
  // 4. ALU corner cases — overflow, zero, MAX/MIN
  // =====================================================================
  cat = "Baseline/ALU corner cases";
  ArchState ov = {};

  // Signed overflow: MAX + 1
  ov.rax = 0x7FFFFFFFFFFFFFFF;
  ov.rbx = 1;
  add("add signed overflow", {0x48, 0x01, 0xD8}, ov);

  // Unsigned carry: MAX + 1
  ov.rax = 0xFFFFFFFFFFFFFFFF;
  ov.rbx = 1;
  add("add unsigned carry", {0x48, 0x01, 0xD8}, ov);

  // SUB underflow
  ov.rax = 0;
  ov.rbx = 1;
  add("sub underflow", {0x48, 0x29, 0xD8}, ov);

  // XOR self = 0
  ov.rax = 0xDEADBEEFCAFEBABE;
  add("xor rax,rax", {0x48, 0x31, 0xC0}, with_gpr_inputs(ov, {}));

  // CMP equal
  ov.rax = 42;
  ov.rbx = 42;
  add("cmp equal", {0x48, 0x39, 0xD8}, ov);

  // CMP less (unsigned)
  ov.rax = 1;
  ov.rbx = 0xFFFFFFFFFFFFFFFF;
  add("cmp less unsigned", {0x48, 0x39, 0xD8}, ov);

  // TEST RAX, RAX (AND without writing result)
  ov.rax = 0;
  add("test zero", {0x48, 0x85, 0xC0}, with_gpr_inputs(ov, {&ArchState::rax}));
  ov.rax = 0x8000000000000000;
  add("test negative", {0x48, 0x85, 0xC0}, with_gpr_inputs(ov, {&ArchState::rax}));
  ov.rax = 1;
  add("test positive", {0x48, 0x85, 0xC0}, with_gpr_inputs(ov, {&ArchState::rax}));

  // =====================================================================
  // 5. Shift operations — exercises all ShiftOp branches
  //    Group 2: D1 /op (by 1), D3 /op (by CL), C1 /op imm8
  //    ModRM reg field: 0=ROL,1=ROR,2=RCL,3=RCR,4=SHL,5=SHR,7=SAR
  // =====================================================================
  cat = "Baseline/Shift operations";
  ArchState sh = {};
  sh.rax = 0x123456789ABCDEF0;
  sh.rcx = 7;
  ArchState sh_carry = sh;
  sh_carry.rflags = initial_flags(FL_CF, FL_CF);

  // --- By CL (count=7 > 1): AF undefined, OF undefined ---
  // REX.W D3 /op: shift RAX by CL
  add("shl rax,cl",  {0x48, 0xD3, 0xE0}, sh, FL_NO_AF_OF);  // /4
  add("shr rax,cl",  {0x48, 0xD3, 0xE8}, sh, FL_NO_AF_OF);  // /5
  add("sar rax,cl",  {0x48, 0xD3, 0xF8}, sh, FL_NO_AF_OF);  // /7
  add("rol rax,cl",  {0x48, 0xD3, 0xC0}, sh, FL_ALL & ~FL_OF);         // /0, only OF undefined
  add("ror rax,cl",  {0x48, 0xD3, 0xC8}, sh, FL_ALL & ~FL_OF);         // /1
  add("rcl rax,cl",  {0x48, 0xD3, 0xD0}, sh_carry, FL_ALL & ~FL_OF);         // /2
  add("rcr rax,cl",  {0x48, 0xD3, 0xD8}, sh_carry, FL_ALL & ~FL_OF);         // /3

  // --- By 1: OF is defined ---
  // REX.W D1 /op
  add("shl rax,1",  {0x48, 0xD1, 0xE0}, with_gpr_inputs(sh, {&ArchState::rax}), FL_NO_AF);
  add("shr rax,1",  {0x48, 0xD1, 0xE8}, with_gpr_inputs(sh, {&ArchState::rax}), FL_NO_AF);
  add("sar rax,1",  {0x48, 0xD1, 0xF8}, with_gpr_inputs(sh, {&ArchState::rax}), FL_NO_AF);
  add("rol rax,1",  {0x48, 0xD1, 0xC0}, with_gpr_inputs(sh, {&ArchState::rax}), FL_ALL);
  add("ror rax,1",  {0x48, 0xD1, 0xC8}, with_gpr_inputs(sh, {&ArchState::rax}), FL_ALL);
  add("rcl rax,1",  {0x48, 0xD1, 0xD0}, with_gpr_inputs(sh_carry, {&ArchState::rax}), FL_ALL);
  add("rcr rax,1",  {0x48, 0xD1, 0xD8}, with_gpr_inputs(sh_carry, {&ArchState::rax}), FL_ALL);

  // --- By imm8: SHL RAX, 4
  add("shl rax,imm4", {0x48, 0xC1, 0xE0, 0x04}, with_gpr_inputs(sh, {&ArchState::rax}), FL_NO_AF_OF);

  // --- Count = 0: no flags modified (all flags should match initial) ---
  ArchState sh0 = sh;
  sh0.rcx = 0;
  add("shl rax,cl=0", {0x48, 0xD3, 0xE0}, sh0, FL_ALL);
  add("rol rax,cl=0", {0x48, 0xD3, 0xC0}, sh0, FL_ALL);

  // --- Different sizes for shifts ---
  ArchState sh32 = {};
  sh32.rax = 0xFFFFFFFF80000001;
  sh32.rcx = 1;
  sh32.rflags = initial_flags();
  // SHL EAX, CL (32-bit, no REX.W): should zero-extend upper 32 bits
  add("shl eax,cl (32)", {0xD3, 0xE0}, sh32, FL_NO_AF);
  // SHR EAX, CL (32-bit)
  add("shr eax,cl (32)", {0xD3, 0xE8}, sh32, FL_NO_AF);
  // SAR EAX, CL (32-bit): sign extends within 32 bits, then zero-extends to 64
  add("sar eax,cl (32)", {0xD3, 0xF8}, sh32, FL_NO_AF);

  // 8-bit shift
  ArchState sh8 = {};
  sh8.rax = 0xFF;
  sh8.rcx = 4;
  sh8.rflags = initial_flags();
  add("shl al,cl (8)", {0xD2, 0xE0}, sh8, FL_NO_AF_OF);
  add("shr al,cl (8)", {0xD2, 0xE8}, sh8, FL_NO_AF_OF);

  // =====================================================================
  // 6. Multiply — MUL, IMUL (1/2/3-operand forms)
  //    MUL/IMUL 1-op: SF, ZF, AF, PF undefined; only CF, OF defined
  //    IMUL 2/3-op: SF, ZF, AF, PF undefined; only CF, OF defined
  // =====================================================================
  cat = "Baseline/Multiply";
  ArchState mul = {};

  // MUL RBX (64-bit): RAX * RBX -> RDX:RAX
  // F7 /4, rm=3(rbx)
  mul.rax = 7;
  mul.rbx = 6;
  add("mul rbx (small)",  {0x48, 0xF7, 0xE3}, mul, FL_CF_OF);

  // MUL with overflow into RDX
  mul.rax = 0xFFFFFFFFFFFFFFFF;
  mul.rbx = 2;
  add("mul rbx (overflow)", {0x48, 0xF7, 0xE3}, mul, FL_CF_OF);

  // MUL 32-bit: EAX * EBX -> EDX:EAX (F7 /4 without REX.W)
  mul.rax = 100000;
  mul.rbx = 100000;
  add("mul ebx (32)", {0xF7, 0xE3}, mul, FL_CF_OF);

  // MUL 8-bit: AL * BL -> AX (F6 /4, rm=3)
  mul.rax = 200;
  mul.rbx = 200;
  add("mul bl (8)", {0xF6, 0xE3}, mul, FL_CF_OF);

  // IMUL 1-operand (signed): RAX * RBX -> RDX:RAX
  // F7 /5
  mul.rax = (u64)(i64)(-7);
  mul.rbx = 6;
  add("imul1 rbx (neg)", {0x48, 0xF7, 0xEB}, mul, FL_CF_OF);

  // IMUL 2-operand: RAX := RAX * RBX (truncated)
  // 0F AF /r (ModRM: mod=11, reg=rax=0, rm=rbx=3 = C3)
  mul.rax = 42;
  mul.rbx = 100;
  add("imul2 rax,rbx", {0x48, 0x0F, 0xAF, 0xC3}, mul, FL_CF_OF);

  // IMUL 3-operand: RAX := RBX * imm8
  // 6B /r imm8 (ModRM: mod=11, reg=rax=0, rm=rbx=3 = C3)
  mul.rbx = 42;
  add("imul3 rax,rbx,imm8", {0x48, 0x6B, 0xC3, 0x0A},
      with_gpr_inputs(mul, {&ArchState::rbx}), FL_CF_OF);  // *10

  // IMUL 3-operand with imm32: 69 /r imm32
  add("imul3 rax,rbx,imm32", {0x48, 0x69, 0xC3, 0xE8, 0x03, 0x00, 0x00},
      with_gpr_inputs(mul, {&ArchState::rbx}), FL_CF_OF);  // *1000

  // =====================================================================
  // 7. Divide — DIV, IDIV (all flags undefined)
  // =====================================================================
  cat = "Baseline/Divide";
  ArchState dv = {};

  // DIV RBX (64-bit): RDX:RAX / RBX -> RAX=quot, RDX=rem
  dv.rax = 100;
  dv.rdx = 0;
  dv.rbx = 7;
  add("div rbx (64)",  {0x48, 0xF7, 0xF3}, dv, FL_NONE);

  // DIV with nonzero RDX
  dv.rax = 0;
  dv.rdx = 1;  // dividend = 0x10000000000000000 = 2^64
  dv.rbx = 3;
  add("div rbx (large)", {0x48, 0xF7, 0xF3}, dv, FL_NONE);

  // DIV 32-bit: EDX:EAX / EBX -> EAX=quot, EDX=rem
  dv.rax = 1000;
  dv.rdx = 0;
  dv.rbx = 7;
  add("div ebx (32)", {0xF7, 0xF3}, dv, FL_NONE);

  // IDIV RBX (signed)
  dv.rax = (u64)(i64)(-100);
  dv.rdx = 0xFFFFFFFFFFFFFFFF;  // sign extension of negative dividend
  dv.rbx = 7;
  add("idiv rbx (neg)", {0x48, 0xF7, 0xFB}, dv, FL_NONE);

  // IDIV positive
  dv.rax = 100;
  dv.rdx = 0;
  dv.rbx = 7;
  add("idiv rbx (pos)", {0x48, 0xF7, 0xFB}, dv, FL_NONE);

  // IDIV 8-bit: AX / src8 -> AL=quot, AH=rem
  // F6 /7
  dv.rax = 100;  // dividend in AX (low 16 bits)
  dv.rbx = 7;
  add("idiv bl (8)", {0xF6, 0xFB}, with_gpr_inputs(dv, {&ArchState::rbx, &ArchState::rax}), FL_NONE);

  // =====================================================================
  // 8. INC/DEC/NEG/NOT — unary operations
  //    INC/DEC: all flags except CF. NEG: all flags. NOT: no flags.
  // =====================================================================
  cat = "Baseline/INC/DEC/NEG/NOT";
  ArchState un = {};

  un.rax = 42;
  add("inc rax", {0x48, 0xFF, 0xC0}, un);  // FF /0
  add("dec rax", {0x48, 0xFF, 0xC8}, un);  // FF /1
  add("neg rax", {0x48, 0xF7, 0xD8}, un);  // F7 /3
  add("not rax", {0x48, 0xF7, 0xD0}, un, FL_ALL);  // F7 /2, no flag changes

  // INC/DEC corner cases
  un.rax = 0xFFFFFFFFFFFFFFFF;
  add("inc -1", {0x48, 0xFF, 0xC0}, un);  // -1 -> 0
  un.rax = 0;
  add("dec 0", {0x48, 0xFF, 0xC8}, un);   // 0 -> -1
  un.rax = 0x7FFFFFFFFFFFFFFF;
  add("inc max_signed", {0x48, 0xFF, 0xC0}, un);  // overflow

  // NEG 0 (CF should be 0) and NEG MIN (overflow)
  un.rax = 0;
  add("neg 0", {0x48, 0xF7, 0xD8}, un);
  un.rax = 0x8000000000000000;
  add("neg min_signed", {0x48, 0xF7, 0xD8}, un);

  // 32-bit INC (zero-extends)
  un.rax = 0xFFFFFFFF;
  add("inc eax (32)", {0xFF, 0xC0}, un);

  // =====================================================================
  // 9. Conditional operations — SETcc, CMOVcc
  //    Tests all 16 condition codes via eval_cc
  // =====================================================================
  cat = "Baseline/SETcc/CMOVcc";

  // Set up flags to create interesting condition states.
  // State A: CF=1, ZF=0, SF=0, OF=0, PF=0 (carry set, positive nonzero)
  ArchState ccA = {};
  ccA.rbx = 42;
  ccA.rflags = 0x2 | FL_CF;  // CF=1 only

  // State B: CF=0, ZF=1, SF=0, OF=0, PF=1 (zero result)
  ArchState ccB = {};
  ccB.rbx = 42;
  ccB.rflags = 0x2 | FL_ZF | FL_PF;

  // State C: CF=0, ZF=0, SF=1, OF=0 (negative, no overflow)
  ArchState ccC = {};
  ccC.rbx = 42;
  ccC.rflags = 0x2 | FL_SF;

  // State D: CF=0, ZF=0, SF=1, OF=1 (SF!=OF, so L=true but GE=false)
  ArchState ccD = {};
  ccD.rbx = 42;
  ccD.rflags = 0x2 | FL_SF | FL_OF;

  // SETcc AL: 0F 9x C0 (ModRM=C0: /0, rm=rax)
  // Test all 16 condition codes with state A (CF=1)
  static const char *cc_names[] = {"o","no","b","ae","e","ne","be","a",
                                   "s","ns","p","np","l","ge","le","g"};
  std::string ccbuf;

  for (int cc = 0; cc < 16; cc++) {
    ccbuf = std::format("set{} al (cf=1)", cc_names[cc]);
    add(ccbuf, {0x0F, (u8)(0x90 + cc), 0xC0}, with_flag_inputs(with_gpr_inputs(ccA, {}), condition_flags_mask(cc)), FL_ALL);
  }

  // Test SETcc with state B (ZF=1)
  for (int cc : {4, 5, 6, 7}) {  // E, NE, BE, A — all involve ZF
    ccbuf = std::format("set{} al (zf=1)", cc_names[cc]);
    add(ccbuf, {0x0F, (u8)(0x90 + cc), 0xC0}, with_flag_inputs(with_gpr_inputs(ccB, {}), condition_flags_mask(cc)), FL_ALL);
  }

  // Test SETcc with state D (SF=1, OF=1 — GE should be true since SF==OF)
  for (int cc : {12, 13, 14, 15}) {  // L, GE, LE, G
    ccbuf = std::format("set{} al (sf=of=1)", cc_names[cc]);
    add(ccbuf, {0x0F, (u8)(0x90 + cc), 0xC0}, with_flag_inputs(with_gpr_inputs(ccD, {}), condition_flags_mask(cc)), FL_ALL);
  }

  // CMOVcc RAX, RBX (64-bit): 48 0F 4x C3 (ModRM=C3: reg=rax, rm=rbx)
  // Test taken (condition true) and not-taken
  add("cmove rax,rbx (taken)",     {0x48, 0x0F, 0x44, 0xC3}, with_flag_inputs(ccB, condition_flags_mask(0x44 & 0xF)), FL_ALL);  // ZF=1 → taken
  add("cmove rax,rbx (not taken)", {0x48, 0x0F, 0x44, 0xC3}, with_flag_inputs(ccA, condition_flags_mask(0x44 & 0xF)), FL_ALL);  // ZF=0 → not taken
  add("cmovb rax,rbx (taken)",     {0x48, 0x0F, 0x42, 0xC3}, with_flag_inputs(ccA, condition_flags_mask(0x42 & 0xF)), FL_ALL);  // CF=1 → taken
  add("cmovb rax,rbx (not taken)", {0x48, 0x0F, 0x42, 0xC3}, with_flag_inputs(ccB, condition_flags_mask(0x42 & 0xF)), FL_ALL);  // CF=0 → not taken
  add("cmovl rax,rbx (taken)",     {0x48, 0x0F, 0x4C, 0xC3}, with_flag_inputs(ccC, condition_flags_mask(0x4C & 0xF)), FL_ALL);  // SF!=OF → taken
  add("cmovl rax,rbx (not taken)", {0x48, 0x0F, 0x4C, 0xC3}, with_flag_inputs(ccD, condition_flags_mask(0x4C & 0xF)), FL_ALL);  // SF==OF → not taken
  add("cmovg rax,rbx (taken)",     {0x48, 0x0F, 0x4F, 0xC3}, with_flag_inputs(ccA, condition_flags_mask(0x4F & 0xF)), FL_ALL);  // ZF=0 & SF==OF → taken
  add("cmovg rax,rbx (not taken)", {0x48, 0x0F, 0x4F, 0xC3}, with_flag_inputs(ccB, condition_flags_mask(0x4F & 0xF)), FL_ALL);  // ZF=1 → not taken

  // =====================================================================
  // 10. Branch — Jcc (tests decode_pos + offset calculation)
  // =====================================================================
  cat = "Baseline/Branch";

  // JE rel8: 74 xx. If taken, skip a MOV instruction.
  // Layout: JE +3 (skip 3 bytes) | MOV EAX,1 (B8 01 00 00 00 = 5 bytes, but
  // we use a 3-byte: XOR EAX,EAX = 31 C0 ... no, let's be precise)
  // JE +2 skips 2 bytes: the next 2-byte instruction (XOR EAX,EAX) is skipped.
  //
  // Code: 74 02 | 48 FF C0 (INC RAX) | [HLT auto-appended]
  // If ZF=1: jump over INC RAX, RAX stays 0.
  // If ZF=0: execute INC RAX, RAX becomes 1.
  ArchState br = {};
  br.rax = 0;
  br.rflags = initial_flags(FL_ZF, FL_ZF);  // ZF=1
  add("je taken (skip inc)",     {0x74, 0x03, 0x48, 0xFF, 0xC0}, br, FL_ALL);

  br.rflags = initial_flags(FL_ZF, 0);  // ZF=0
  add("je not taken (exec inc)", {0x74, 0x03, 0x48, 0xFF, 0xC0}, br, FL_ALL);

  // JL rel8: 7C xx
  br.rflags = initial_flags(FL_SF | FL_OF, FL_SF);  // SF=1, OF=0 → SF!=OF → L is true
  add("jl taken",     {0x7C, 0x03, 0x48, 0xFF, 0xC0}, br, FL_ALL);
  br.rflags = initial_flags(FL_SF | FL_OF, 0);  // SF=0, OF=0 → SF==OF → L is false
  add("jl not taken", {0x7C, 0x03, 0x48, 0xFF, 0xC0}, br, FL_ALL);

  // JMP rel8: EB xx (unconditional short jump)
  br.rflags = initial_flags();
  add("jmp rel8",     {0xEB, 0x03, 0x48, 0xFF, 0xC0}, br, FL_ALL);

  // =====================================================================
  // 11. Data movement — MOVSX, MOVZX, MOVSXD, BSWAP, CBW, CWD, XCHG
  // =====================================================================
  cat = "Baseline/Data movement";
  ArchState mv = {};

  // MOVSX RAX, BL: sign-extend byte to 64
  mv.rbx = 0xFF;  // -1 as byte
  add("movsx rax,bl",  {0x48, 0x0F, 0xBE, 0xC3}, mv, FL_ALL);
  mv.rbx = 0x7F;  // +127
  add("movsx rax,bl pos", {0x48, 0x0F, 0xBE, 0xC3}, mv, FL_ALL);

  // MOVSX RAX, BX: sign-extend word to 64
  mv.rbx = 0x8000;  // -32768 as word
  add("movsx rax,bx",  {0x48, 0x0F, 0xBF, 0xC3}, mv, FL_ALL);

  // MOVSXD RAX, EBX: sign-extend dword to 64 (REX.W 63 /r)
  mv.rbx = 0x80000000;  // -2^31 as dword
  add("movsxd rax,ebx", {0x48, 0x63, 0xC3}, mv, FL_ALL);
  mv.rbx = 0x7FFFFFFF;
  add("movsxd rax,ebx pos", {0x48, 0x63, 0xC3}, with_gpr_inputs(mv, {&ArchState::rbx}), FL_ALL);

  // MOVZX RAX, BL: zero-extend byte to 64
  mv.rbx = 0xFF;
  add("movzx rax,bl",  {0x48, 0x0F, 0xB6, 0xC3}, mv, FL_ALL);

  // MOVZX RAX, BX: zero-extend word to 64
  mv.rbx = 0xFFFF;
  add("movzx rax,bx",  {0x48, 0x0F, 0xB7, 0xC3}, mv, FL_ALL);

  // BSWAP RAX: 48 0F C8
  mv.rax = 0x0102030405060708;
  add("bswap rax",  {0x48, 0x0F, 0xC8}, with_gpr_inputs(mv, {&ArchState::rax}), FL_ALL);

  // BSWAP EAX (32-bit): 0F C8
  mv.rax = 0xFFFFFFFF01020304;
  add("bswap eax (32)", {0x0F, 0xC8},
      with_gpr_inputs(mv, {&ArchState::rax}), FL_ALL);  // upper 32 bits zeroed

  // CBW: 66 98 (sign-extend AL -> AX)
  mv.rax = 0x123456789ABCDE80;  // AL = 0x80
  add("cbw", {0x66, 0x98}, with_gpr_inputs(mv, {&ArchState::rax}), FL_ALL);

  // CWDE: 98 (sign-extend AX -> EAX)
  mv.rax = 0x123456789ABC8000;  // AX = 0x8000
  add("cwde", {0x98}, with_gpr_inputs(mv, {&ArchState::rax}), FL_ALL);

  // CDQE: 48 98 (sign-extend EAX -> RAX)
  mv.rax = 0x1234567880000000;  // EAX = 0x80000000
  add("cdqe", {0x48, 0x98}, with_gpr_inputs(mv, {&ArchState::rax}), FL_ALL);

  // CWD: 66 99 (sign-extend AX -> DX:AX)
  mv.rax = 0x8000;  // AX = 0x8000 (negative)
  mv.rdx = 0;
  add("cwd", {0x66, 0x99}, with_gpr_inputs(mv, {&ArchState::rax}), FL_ALL);

  // CDQ: 99 (sign-extend EAX -> EDX:EAX)
  mv.rax = 0x80000000;
  mv.rdx = 0;
  add("cdq", {0x99}, with_gpr_inputs(mv, {&ArchState::rax}), FL_ALL);

  // CQO: 48 99 (sign-extend RAX -> RDX:RAX)
  mv.rax = 0x8000000000000000;
  mv.rdx = 0;
  add("cqo neg", {0x48, 0x99}, with_gpr_inputs(mv, {&ArchState::rax}), FL_ALL);
  mv.rax = 0x7FFFFFFFFFFFFFFF;
  add("cqo pos", {0x48, 0x99}, with_gpr_inputs(mv, {&ArchState::rax}), FL_ALL);

  // XCHG RAX, RBX: 48 93
  mv.rax = 0xAAAAAAAAAAAAAAAA;
  mv.rbx = 0xBBBBBBBBBBBBBBBB;
  add("xchg rax,rbx", {0x48, 0x93}, with_gpr_inputs(mv, {&ArchState::rbx, &ArchState::rax}), FL_ALL);

  // XCHG RCX, RDX: 48 87 CA (ModRM=CA: mod=11, reg=rcx=1, rm=rdx=2)
  mv.rcx = 0xCCCCCCCCCCCCCCCC;
  mv.rdx = 0xDDDDDDDDDDDDDDDD;
  add("xchg rcx,rdx", {0x48, 0x87, 0xCA},
      with_gpr_inputs(mv, {&ArchState::rdx, &ArchState::rcx}), FL_ALL);

  // =====================================================================
  // 12. Bit operations — BT, BTS, BTR, BTC, BSF, BSR, POPCNT, LZCNT, TZCNT
  // =====================================================================
  cat = "Baseline/Bit operations";
  ArchState bt = {};

  // BT RAX, RBX: test bit RBX of RAX. CF = selected bit.
  // 0F A3 /r (ModRM: reg=rbx=3, rm=rax=0 = D8)
  bt.rax = 0x80;  // bit 7 set
  bt.rbx = 7;
  add("bt rax,rbx (set)",   {0x48, 0x0F, 0xA3, 0xD8}, bt, FL_CF_ZF);
  bt.rbx = 6;
  add("bt rax,rbx (clear)", {0x48, 0x0F, 0xA3, 0xD8}, bt, FL_CF_ZF);

  // BTS RAX, RBX: CF = old bit, then set bit. 0F AB /r
  bt.rax = 0;
  bt.rbx = 5;
  add("bts rax,rbx", {0x48, 0x0F, 0xAB, 0xD8}, bt, FL_CF_ZF);

  // BTR RAX, RBX: CF = old bit, then clear bit. 0F B3 /r
  bt.rax = 0xFF;
  bt.rbx = 3;
  add("btr rax,rbx", {0x48, 0x0F, 0xB3, 0xD8}, bt, FL_CF_ZF);

  // BTC RAX, RBX: CF = old bit, then complement bit. 0F BB /r
  bt.rax = 0xFF;
  bt.rbx = 0;
  add("btc rax,rbx", {0x48, 0x0F, 0xBB, 0xD8}, bt, FL_CF_ZF);

  // BT reg, imm8: 0F BA /4 imm8
  bt.rax = 0x100;  // bit 8 set
  add("bt rax,imm8", {0x48, 0x0F, 0xBA, 0xE0, 0x08}, with_gpr_inputs(bt, {&ArchState::rax}), FL_CF_ZF);

  // BSF RAX, RBX: find lowest set bit. ZF=1 if source=0.
  // 0F BC /r (ModRM: reg=rax=0, rm=rbx=3 = C3)
  bt.rbx = 0x100;  // bit 8 set → result = 8
  add("bsf rax,rbx", {0x48, 0x0F, 0xBC, 0xC3}, with_gpr_inputs(bt, {&ArchState::rbx}), FL_ZF_ONLY);
  bt.rbx = 0;  // ZF=1
  add("bsf rax,rbx zero", {0x48, 0x0F, 0xBC, 0xC3}, with_gpr_inputs(bt, {&ArchState::rbx}), FL_ZF_ONLY);

  // BSR RAX, RBX: find highest set bit.
  // 0F BD /r
  bt.rbx = 0x100;  // bit 8 = highest → result = 8
  add("bsr rax,rbx", {0x48, 0x0F, 0xBD, 0xC3}, with_gpr_inputs(bt, {&ArchState::rbx}), FL_ZF_ONLY);
  bt.rbx = 0;
  add("bsr rax,rbx zero", {0x48, 0x0F, 0xBD, 0xC3}, with_gpr_inputs(bt, {&ArchState::rbx}), FL_ZF_ONLY);

  // POPCNT RAX, RBX: F3 48 0F B8 C3
  bt.rbx = 0xFF00FF00FF00FF00;  // 32 bits set
  add("popcnt rax,rbx", {0xF3, 0x48, 0x0F, 0xB8, 0xC3}, with_gpr_inputs(bt, {&ArchState::rbx}), FL_ALL);
  bt.rbx = 0;
  add("popcnt rax,rbx zero", {0xF3, 0x48, 0x0F, 0xB8, 0xC3},
      with_gpr_inputs(bt, {&ArchState::rbx}), FL_ALL);

  // LZCNT RAX, RBX: F3 48 0F BD C3
  bt.rbx = 0x0000000100000000;  // bit 32 set → lzcnt = 31
  add("lzcnt rax,rbx", {0xF3, 0x48, 0x0F, 0xBD, 0xC3}, with_gpr_inputs(bt, {&ArchState::rbx}), FL_CF_ZF);
  bt.rbx = 0;
  add("lzcnt rax,rbx zero", {0xF3, 0x48, 0x0F, 0xBD, 0xC3},
      with_gpr_inputs(bt, {&ArchState::rbx}), FL_CF_ZF);
  bt.rbx = 0x8000000000000000;  // highest bit → lzcnt = 0, ZF=1
  add("lzcnt rax,rbx msb", {0xF3, 0x48, 0x0F, 0xBD, 0xC3},
      with_gpr_inputs(bt, {&ArchState::rbx}), FL_CF_ZF);

  // TZCNT RAX, RBX: F3 48 0F BC C3
  bt.rbx = 0x100;  // bit 8 → tzcnt = 8
  add("tzcnt rax,rbx", {0xF3, 0x48, 0x0F, 0xBC, 0xC3}, with_gpr_inputs(bt, {&ArchState::rbx}), FL_CF_ZF);
  bt.rbx = 0;
  add("tzcnt rax,rbx zero", {0xF3, 0x48, 0x0F, 0xBC, 0xC3},
      with_gpr_inputs(bt, {&ArchState::rbx}), FL_CF_ZF);
  bt.rbx = 1;  // tzcnt = 0, ZF=1
  add("tzcnt rax,rbx lsb", {0xF3, 0x48, 0x0F, 0xBC, 0xC3},
      with_gpr_inputs(bt, {&ArchState::rbx}), FL_CF_ZF);

  // =====================================================================
  // 12b. BT-family memory operands with far bit offsets
  //
  // With a memory operand, BT/BTS/BTR/BTC address an unbounded bit
  // string: the register bit offset is signed and is NOT masked to the
  // operand width (SDM Vol.2, BT "Bit(BitBase, BitOffset)").  The B23
  // boot defect (offsets masked modulo the operand size) evaded the
  // whole suite because every old memory-operand case used an in-word
  // offset; these cases reach bytes far from the base in both
  // directions, and the write forms compare the whole data page so a
  // wrong effective address on either side is visible.
  // =====================================================================
  cat = "Baseline/BT mem far";
  {
    std::vector<u8> page(0x1000);
    for (size_t i = 0; i < page.size(); i++)
      page[i] = (u8)(0x35 + i * 7);
    ArchState btm = {};
    btm.rdi = DATA_ADDR + 0x800;  // mid-page base: room in both directions

    // 64-bit reads: bt [rdi], rax  (48 0F A3 /r, rm=rdi)
    auto bt64 = [&](const std::string &name, u64 off) {
      btm.rax = off;
      add_mem(name, {0x48, 0x0F, 0xA3, 0x07}, btm, FL_CF_ZF, page, 0x1000);
    };
    bt64("bt [rdi],rax (+5000)", 5000);
    bt64("bt [rdi],rax (+16381)", 16381);
    bt64("bt [rdi],rax (-5000)", (u64)-5000);
    bt64("bt [rdi],rax (-1)", (u64)-1);

    // 64-bit writes: BTS/BTR/BTC must modify the far byte
    auto btw64 = [&](const std::string &name, u8 op, u64 off) {
      btm.rax = off;
      add_mem(name, {0x48, 0x0F, op, 0x07}, btm, FL_CF_ZF, page, 0x1000);
    };
    btw64("bts [rdi],rax (+5000)", 0xAB, 5000);
    btw64("btr [rdi],rax (+5001)", 0xB3, 5001);
    btw64("btc [rdi],rax (+5002)", 0xBB, 5002);
    btw64("bts [rdi],rax (-5000)", 0xAB, (u64)-5000);
    btw64("btr [rdi],rax (-5001)", 0xB3, (u64)-5001);
    btw64("btc [rdi],rax (-5002)", 0xBB, (u64)-5002);

    // 32- and 16-bit operand sizes scale the offset in their own units
    btm.rax = 9000;
    add_mem("bt [rdi],eax (+9000)", {0x0F, 0xA3, 0x07}, btm, FL_CF_ZF,
            page, 0x1000);
    btm.rax = (u64)(u32)-9000;
    add_mem("bts [rdi],eax (-9000)", {0x0F, 0xAB, 0x07}, btm, FL_CF_ZF,
            page, 0x1000);
    btm.rax = 15000;
    add_mem("bt [rdi],ax (+15000)", {0x66, 0x0F, 0xA3, 0x07}, btm, FL_CF_ZF,
            page, 0x1000);
    btm.rax = (u64)(u16)-2000;
    add_mem("btc [rdi],ax (-2000)", {0x66, 0x0F, 0xBB, 0x07}, btm, FL_CF_ZF,
            page, 0x1000);
  }

  // =====================================================================
  // 13. Stack operations — PUSH, POP, CALL+RET
  // =====================================================================
  cat = "Baseline/Stack operations";

  // PUSH RBX (53) + POP RAX (58): RAX should get RBX's value
  ArchState stk = {};
  stk.rbx = 0xDEADBEEFCAFEBABE;
  stk.rflags = initial_flags();
  add("push rbx; pop rax", {0x53, 0x58}, stk, FL_ALL);

  // PUSH imm8 (6A imm8) + POP RAX: test sign-extension
  stk.rax = 0;
  add("push imm8(-1); pop rax", {0x6A, 0xFF, 0x58}, with_gpr_inputs(stk, {}), FL_ALL);

  // PUSH imm32 (68 imm32) + POP RAX
  add("push imm32; pop rax", {0x68, 0x78, 0x56, 0x34, 0x12, 0x58}, with_gpr_inputs(stk, {}), FL_ALL);

  // CALL rel32 + RET: tests stack push/pop of return address
  // Layout: E8 01 00 00 00 | F4 | C3
  //   offset 0: CALL +1 → target = offset 6
  //   offset 5: HLT (return point)
  //   offset 6: RET
  stk.rax = 0;
  add("call+ret", {0xE8, 0x01, 0x00, 0x00, 0x00, 0xF4, 0xC3}, with_gpr_inputs(stk, {}), FL_ALL);

  // CALL + RET with operations in callee
  // E8 02 00 00 00 | F4 | 48 FF C0 | C3
  //   offset 0: CALL +2 → target = offset 7
  //   offset 5: HLT (return point, after RET pops here... wait)
  // Actually: CALL pushes return address = offset 5, jumps to offset 7.
  // Wait, the CALL is 5 bytes (E8 + 4-byte offset). Return addr = CODE_ADDR + 5.
  // Target = CODE_ADDR + 5 + 2 = CODE_ADDR + 7.
  // Offset 5: F4 = HLT (this is where RET returns to)
  // Offset 6: padding (need 1 byte before target at offset 7)
  // Let me redo: CALL offset = 2 means skip 2 bytes after the CALL.
  // Return addr = CODE_ADDR + 5. Target = CODE_ADDR + 5 + 2 = CODE_ADDR + 7.
  // So bytes 5,6 = F4, 90 (HLT, NOP as padding). Byte 7+ = INC RAX + RET.
  // After RET, execution continues at offset 5 = HLT.
  stk.rax = 0;
  add("call+inc+ret", {0xE8, 0x02, 0x00, 0x00, 0x00, 0xF4, 0x90,
                        0x48, 0xFF, 0xC0, 0xC3}, with_gpr_inputs(stk, {&ArchState::rax}), FL_ALL);

  // =====================================================================
  // 14. LEA — exercises addressing mode computation without memory access
  // =====================================================================
  cat = "Baseline/LEA";
  ArchState lea = {};
  lea.rbx = 100;
  lea.rcx = 7;
  lea.rsi = 0x1000;
  lea.rflags = initial_flags();

  // LEA RAX, [RBX + RCX*2]: 48 8D 04 4B
  add("lea [rbx+rcx*2]", {0x48, 0x8D, 0x04, 0x4B},
      with_gpr_inputs(lea, {&ArchState::rbx, &ArchState::rcx}), FL_ALL);

  // LEA RAX, [RBX + RCX*8 + 0x10]: 48 8D 44 CB 10
  add("lea [rbx+rcx*8+disp8]", {0x48, 0x8D, 0x44, 0xCB, 0x10},
      with_gpr_inputs(lea, {&ArchState::rbx, &ArchState::rcx}), FL_ALL);

  // LEA RAX, [RSI + 0x100]: 48 8D 86 00 01 00 00
  add("lea [rsi+disp32]", {0x48, 0x8D, 0x86, 0x00, 0x01, 0x00, 0x00},
      with_gpr_inputs(lea, {&ArchState::rsi}), FL_ALL);

  // LEA EAX, [EBX + ECX*4] (32-bit, with 67h prefix): zero-extends to 64
  // 67 8D 04 8B
  add("lea eax,[ebx+ecx*4] (32)", {0x67, 0x8D, 0x04, 0x8B},
      with_gpr_inputs(lea, {&ArchState::rbx, &ArchState::rcx}), FL_ALL);

  // =====================================================================
  // 15. Memory operands — exercises RM_mem paths in rm(read)/rm(write)
  //     RDI = DATA_ADDR, initial data placed there
  // =====================================================================
  cat = "Baseline/Memory operands";

  // MOV RAX, [RDI]: 48 8B 07 (load 8 bytes)
  {
    ArchState mem = {};
    mem.rdi = DATA_ADDR;
    mem.rflags = initial_flags();
    std::vector<u8> data = {0x78, 0x56, 0x34, 0x12, 0xEF, 0xCD, 0xAB, 0x90};
    add_mem("mov rax,[rdi]", {0x48, 0x8B, 0x07}, mem, FL_ALL, data, 0);
  }

  // MOV EAX, [RDI]: 8B 07 (load 4 bytes, zero-extends)
  {
    ArchState mem = {};
    mem.rax = 0xFFFFFFFFFFFFFFFF;
    mem.rdi = DATA_ADDR;
    mem.rflags = initial_flags();
    std::vector<u8> data = {0x78, 0x56, 0x34, 0x12, 0, 0, 0, 0};
    add_mem("mov eax,[rdi] (32)", {0x8B, 0x07},
        with_gpr_inputs(mem, {&ArchState::rdi}), FL_ALL, data, 0);
  }

  // MOV [RDI], RAX: 48 89 07 (store 8 bytes)
  {
    ArchState mem = {};
    mem.rax = 0x123456789ABCDEF0;
    mem.rdi = DATA_ADDR;
    mem.rflags = initial_flags();
    add_mem("mov [rdi],rax", {0x48, 0x89, 0x07}, mem, FL_ALL, {}, 8);
  }

  // ADD RAX, [RDI]: 48 03 07
  {
    ArchState mem = {};
    mem.rax = 100;
    mem.rdi = DATA_ADDR;
    mem.rflags = initial_flags();
    u8 val[] = {42, 0, 0, 0, 0, 0, 0, 0};
    add_mem("add rax,[rdi]", {0x48, 0x03, 0x07}, mem, FL_ALL,
            {val, val + 8}, 0);
  }

  // ADD [RDI], RAX: 48 01 07 (read-modify-write to memory)
  {
    ArchState mem = {};
    mem.rax = 100;
    mem.rdi = DATA_ADDR;
    mem.rflags = initial_flags();
    u8 val[] = {42, 0, 0, 0, 0, 0, 0, 0};
    add_mem("add [rdi],rax", {0x48, 0x01, 0x07}, mem, FL_ALL,
            {val, val + 8}, 8);
  }

  // CMP RAX, [RDI]: 48 3B 07 (compare reg with memory)
  {
    ArchState mem = {};
    mem.rax = 42;
    mem.rdi = DATA_ADDR;
    mem.rflags = initial_flags();
    u8 val[] = {42, 0, 0, 0, 0, 0, 0, 0};
    add_mem("cmp rax,[rdi] equal", {0x48, 0x3B, 0x07}, mem, FL_ALL,
            {val, val + 8}, 0);
  }

  // MOV [RDI+8], RBX using displacement: 48 89 5F 08
  {
    ArchState mem = {};
    mem.rbx = 0xCAFEBABE;
    mem.rdi = DATA_ADDR;
    mem.rflags = initial_flags();
    add_mem("mov [rdi+8],rbx", {0x48, 0x89, 0x5F, 0x08}, mem, FL_ALL, {}, 16);
  }

  // SHL QWORD [RDI], CL: 48 D3 27 (shift memory operand)
  {
    ArchState mem = {};
    mem.rcx = 4;
    mem.rdi = DATA_ADDR;
    mem.rflags = initial_flags();
    u8 val[] = {0xFF, 0, 0, 0, 0, 0, 0, 0};
    add_mem("shl [rdi],cl", {0x48, 0xD3, 0x27}, mem, FL_NO_AF_OF,
            {val, val + 8}, 8);
  }

  // INC QWORD [RDI]: 48 FF 07
  {
    ArchState mem = {};
    mem.rdi = DATA_ADDR;
    mem.rflags = initial_flags();
    u8 val[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x7F};
    add_mem("inc [rdi]", {0x48, 0xFF, 0x07}, mem, FL_ALL, {val, val + 8}, 8);
  }

  // =====================================================================
  // 16. Double-precision shifts — SHLD, SHRD
  // =====================================================================
  cat = "Baseline/SHLD/SHRD";
  ArchState ds = {};
  ds.rax = 0x123456789ABCDEF0;
  ds.rbx = 0xFEDCBA9876543210;
  ds.rcx = 8;
  ds.rflags = initial_flags();

  // SHLD RAX, RBX, CL: 48 0F A5 D8 (reg=rbx, rm=rax)
  add("shld rax,rbx,cl", {0x48, 0x0F, 0xA5, 0xD8}, ds, FL_NO_AF_OF);

  // SHRD RAX, RBX, CL: 48 0F AD D8
  add("shrd rax,rbx,cl", {0x48, 0x0F, 0xAD, 0xD8}, ds, FL_NO_AF_OF);

  // SHLD with count=1 (OF defined)
  ds.rcx = 1;
  add("shld rax,rbx,1", {0x48, 0x0F, 0xA5, 0xD8}, ds, FL_NO_AF);

  // SHRD with count=1
  add("shrd rax,rbx,1", {0x48, 0x0F, 0xAD, 0xD8}, ds, FL_NO_AF);

  // SHLD with imm8: 48 0F A4 D8 imm8
  ds.rcx = 0;  // CL unused, imm8 used
  add("shld rax,rbx,imm4", {0x48, 0x0F, 0xA4, 0xD8, 0x04}, with_gpr_inputs(ds, {&ArchState::rax, &ArchState::rbx}), FL_NO_AF_OF);
  add("shrd rax,rbx,imm4", {0x48, 0x0F, 0xAC, 0xD8, 0x04}, with_gpr_inputs(ds, {&ArchState::rax, &ArchState::rbx}), FL_NO_AF_OF);

  // =====================================================================
  // 17. MOV reg,imm — tests fetch_imm_v paths
  // =====================================================================
  cat = "Baseline/MOV reg,imm";
  ArchState mi = {};

  // MOV RAX, imm64: 48 B8 imm64 (REX.W + B8+rd)
  add("mov rax,imm64", {0x48, 0xB8, 0x01, 0x02, 0x03, 0x04,
                         0x05, 0x06, 0x07, 0x08}, mi, FL_ALL);

  // MOV EAX, imm32: B8 imm32 (zero-extends to 64)
  mi.rax = 0xFFFFFFFFFFFFFFFF;
  add("mov eax,imm32", {0xB8, 0x78, 0x56, 0x34, 0x12}, with_gpr_inputs(mi, {}), FL_ALL);

  // MOV AX, imm16: 66 B8 imm16 (preserves upper bits)
  mi.rax = 0xFFFFFFFFFFFF0000;
  add("mov ax,imm16", {0x66, 0xB8, 0xAB, 0xCD}, with_gpr_inputs(mi, {}), FL_ALL);

  // =====================================================================
  // 18. XADD — exchange and add
  // =====================================================================
  cat = "Baseline/XADD";
  ArchState xa = {};
  xa.rax = 10;
  xa.rbx = 20;
  xa.rflags = initial_flags();
  // XADD RAX, RBX: 48 0F C1 D8 (reg=rbx, rm=rax)
  // RAX := RAX + RBX, RBX := old RAX
  add("xadd rax,rbx", {0x48, 0x0F, 0xC1, 0xD8}, xa);

  // =====================================================================
  // 19. CMPXCHG — compare and exchange
  // =====================================================================
  cat = "Baseline/CMPXCHG";
  // CMPXCHG RBX, RCX: 48 0F B1 CB (reg=rcx, rm=rbx)
  // If RAX == RBX: ZF=1, RBX := RCX
  // If RAX != RBX: ZF=0, RAX := RBX

  // Case 1: equal
  ArchState cx = {};
  cx.rax = 42;
  cx.rbx = 42;
  cx.rcx = 99;
  cx.rflags = initial_flags();
  add("cmpxchg equal", {0x48, 0x0F, 0xB1, 0xCB}, cx);

  // Case 2: not equal
  cx.rax = 42;
  cx.rbx = 100;
  cx.rcx = 99;
  add("cmpxchg not equal", {0x48, 0x0F, 0xB1, 0xCB}, cx);

  // The 16-, 32- and 64-bit forms on registers whose bits above the operand
  // are set: a 32-bit CMPXCHG clears bits 63:32 of the one register it
  // writes, EBX if equal and EAX if unequal (see the model's 0F B0).
  {
    struct Form {
      const char *operands;
      std::vector<u8> code;
      int bits;
    };
    const Form forms[] = {
        {"bx,cx", {0x66, 0x0F, 0xB1, 0xCB}, 16},
        {"ebx,ecx", {0x0F, 0xB1, 0xCB}, 32},
        {"rbx,rcx", {0x48, 0x0F, 0xB1, 0xCB}, 64},
    };
    for (const Form &f : forms) {
      u64 operand = f.bits == 64 ? ~0ULL : (1ULL << f.bits) - 1;
      for (bool equal : {true, false}) {
        ArchState s;
        s.rax = 0xA1A2A3A4A5A6A7A8;
        s.rbx = (0xB1B2B3B4B5B6B7B8 & ~operand) | ((equal ? s.rax : 0x0102030405060708) & operand);
        s.rcx = 0xC1C2C3C4C5C6C7C8;
        add(std::format("cmpxchg {} {}, bits above the operand set", f.operands, equal ? "equal" : "unequal"),
            f.code, s);
      }
    }
  }

  // CMPXCHG ECX, EAX: 0F B1 C1.  A failed compare leaves the register
  // destination's upper half alone; EAX is loaded zero-extended.
  cx.rcx = 0xbbbbbbbb00000002ULL;
  cx.rax = 0xaaaaaaaa00000001ULL;
  add("cmpxchg ecx,eax not equal", {0x0F, 0xB1, 0xC1}, cx);
  cx.rax = 0xaaaaaaaa00000002ULL;
  add("cmpxchg ecx,eax equal", {0x0F, 0xB1, 0xC1}, cx);

  // =====================================================================
  // 20. Multi-instruction sequences — tests instruction interaction
  // =====================================================================
  cat = "Baseline/Multi-instruction";

  // ADD + ADC chain (tests carry propagation across instructions)
  // ADD RAX, RBX; ADC RDX, RCX
  ArchState chain = {};
  chain.rax = 0xFFFFFFFFFFFFFFFF;
  chain.rbx = 2;
  chain.rcx = 0;
  chain.rdx = 0;
  chain.rflags = initial_flags();
  add("add+adc chain", {0x48, 0x01, 0xD8,   // ADD RAX, RBX
                         0x48, 0x11, 0xCA}, chain);  // ADC RDX, RCX

  // CMP + CMOVL (conditional based on previous comparison)
  ArchState cmpseq = {};
  cmpseq.rax = 10;
  cmpseq.rbx = 20;
  cmpseq.rcx = 99;
  cmpseq.rflags = initial_flags();
  // CMP RAX, RBX; CMOVL RAX, RCX (if RAX < RBX, RAX := RCX)
  add("cmp+cmovl taken", {0x48, 0x39, 0xD8,               // CMP RAX, RBX
                           0x48, 0x0F, 0x4C, 0xC1}, cmpseq, FL_ALL);  // CMOVL RAX, RCX

  cmpseq.rax = 30;
  add("cmp+cmovl not taken", {0x48, 0x39, 0xD8,
                               0x48, 0x0F, 0x4C, 0xC1}, cmpseq, FL_ALL);

  // SHL + OR (construct value through shifts)
  ArchState shift_or = {};
  shift_or.rax = 0xFF;
  shift_or.rbx = 0x01;
  shift_or.rcx = 8;
  shift_or.rflags = initial_flags();
  // SHL RAX, CL; OR RAX, RBX → RAX = 0xFF01 (if CL=8)
  add("shl+or construct", {0x48, 0xD3, 0xE0,        // SHL RAX, CL
                            0x48, 0x09, 0xD8}, shift_or, FL_ALL);

  // =====================================================================
  // 21. REX prefix variations — tests REX.R, REX.B for upper registers
  // =====================================================================
  cat = "Baseline/REX prefix";
  ArchState rex = {};
  rex.r8  = 0x1111111111111111;
  rex.r9  = 0x2222222222222222;
  rex.r12 = 0x3333333333333333;
  rex.r15 = 0x4444444444444444;
  rex.rflags = initial_flags();

  // ADD R8, R9: 4D 01 C8 (REX.W+R+B=4D, 01, ModRM=C8: reg=r9=1, rm=r8=0)
  add("add r8,r9", {0x4D, 0x01, 0xC8}, with_gpr_inputs(rex, {&ArchState::r8, &ArchState::r9}));

  // MOV R12, R15: 4D 89 FC (REX.W+R+B, 89, ModRM=FC: reg=r15=7, rm=r12=4)
  add("mov r12,r15", {0x4D, 0x89, 0xFC}, with_gpr_inputs(rex, {&ArchState::r15}), FL_ALL);

  // INC R8: 49 FF C0
  add("inc r8", {0x49, 0xFF, 0xC0}, with_gpr_inputs(rex, {&ArchState::r8}));

  // =====================================================================
  // 22. Flag manipulation — CLC, STC, CLD, STD, CMC, LAHF, SAHF
  // =====================================================================
  cat = "Baseline/Flag manipulation";

  // CLC: F8
  ArchState fl = {};
  fl.rflags = initial_flags();
  add("clc", {0xF8}, fl, FL_ALL);

  // STC: F9
  fl.rflags = initial_flags();
  add("stc", {0xF9}, fl, FL_ALL);

  // CMC (complement CF): F5
  fl.rflags = initial_flags(FL_CF, 0);
  add("cmc cf=0", {0xF5}, fl, FL_ALL);
  fl.rflags = initial_flags(FL_CF, FL_CF);
  add("cmc cf=1", {0xF5}, fl, FL_ALL);

  // CLD: FC
  fl.rflags = initial_flags() | FL_DF;
  add("cld", {0xFC}, fl, FL_ALL);

  // STD: FD
  fl.rflags = initial_flags();
  add("std", {0xFD}, fl, FL_ALL);

  // LAHF: load AH from flags (9F). AH = SF:ZF:0:AF:0:PF:1:CF
  // Test all individual flags to catch bit-ordering bugs
  fl.rflags = initial_flags(FL_ARITH & ~FL_OF, FL_CF | FL_ZF | FL_SF);
  fl.rax = 0;
  add("lahf all", {0x9F}, with_gpr_inputs(fl, {}), FL_ALL);

  // LAHF with only CF set — distinguishes CF (bit 0) from SF (bit 7)
  fl.rflags = initial_flags(FL_ARITH & ~FL_OF, FL_CF);
  fl.rax = 0;
  add("lahf cf", {0x9F}, with_gpr_inputs(fl, {}), FL_ALL);

  // LAHF with only SF set
  fl.rflags = initial_flags(FL_ARITH & ~FL_OF, FL_SF);
  fl.rax = 0;
  add("lahf sf", {0x9F}, with_gpr_inputs(fl, {}), FL_ALL);

  // LAHF with only PF set — distinguishes PF (bit 2) from ZF (bit 6)
  fl.rflags = initial_flags(FL_ARITH & ~FL_OF, FL_PF);
  fl.rax = 0;
  add("lahf pf", {0x9F}, with_gpr_inputs(fl, {}), FL_ALL);

  // LAHF with only ZF set
  fl.rflags = initial_flags(FL_ARITH & ~FL_OF, FL_ZF);
  fl.rax = 0;
  add("lahf zf", {0x9F}, with_gpr_inputs(fl, {}), FL_ALL);

  // LAHF with only AF set
  fl.rflags = initial_flags(FL_ARITH & ~FL_OF, FL_AF);
  fl.rax = 0;
  add("lahf af", {0x9F}, with_gpr_inputs(fl, {}), FL_ALL);

  // LAHF with no flags set (reserved bit 1 should be 1 in AH)
  fl.rflags = initial_flags(FL_ARITH & ~FL_OF, 0);
  fl.rax = 0;
  add("lahf none", {0x9F}, with_gpr_inputs(fl, {}), FL_ALL);

  // LAHF with all status flags set
  fl.rflags = initial_flags(FL_ARITH & ~FL_OF, FL_CF | FL_PF | FL_AF | FL_ZF | FL_SF);
  fl.rax = 0xDEADBEEF00000000;  // non-zero rax to verify only AH changes
  add("lahf all2", {0x9F}, with_gpr_inputs(fl, {}), FL_ALL);

  // SAHF: store AH into flags (9E). Test with various AH values.
  // AH = 0xD5 = 1101_0101 → SF=1 ZF=1 AF=1 PF=1 CF=1
  fl.rflags = initial_flags();
  fl.rax = 0x000000000000D500;
  add("sahf d5", {0x9E}, fl, FL_ALL);

  // AH = 0x00 → SF=0 ZF=0 AF=0 PF=0 CF=0
  fl.rflags = initial_flags();
  fl.rax = 0x0000000000000000;
  add("sahf 00", {0x9E}, fl, FL_ALL);

  // AH = 0x01 → only CF=1
  fl.rflags = initial_flags();
  fl.rax = 0x0000000000000100;
  add("sahf 01", {0x9E}, fl, FL_ALL);

  // AH = 0x80 → only SF=1
  fl.rflags = initial_flags();
  fl.rax = 0x0000000000008000;
  add("sahf 80", {0x9E}, fl, FL_ALL);

  // LAHF then SAHF round-trip: LAHF (9F) then SAHF (9E) — flags preserved
  fl.rflags = initial_flags(FL_ARITH & ~FL_OF, FL_CF | FL_PF | FL_SF);
  fl.rax = 0;
  add("lahf+sahf", {0x9F, 0x9E}, with_gpr_inputs(fl, {}), FL_ALL);

  // =====================================================================
  // LEA — basic and address-size override (67h prefix)
  // =====================================================================
  cat = "LEA";

  // LEA RAX, [RBX + RCX]  =>  48 8D 04 0B
  {
    ArchState s = {};
    s.rbx = 0x1000;
    s.rcx = 0x200;
    add("lea rax,[rbx+rcx]", {0x48, 0x8D, 0x04, 0x0B}, s, FL_ALL);
    // expect RAX = 0x1200
  }

  // LEA EAX, [RBX + RCX]  =>  8D 04 0B  (32-bit operand size, 64-bit address)
  {
    ArchState s = {};
    s.rbx = 0x100000000;
    s.rcx = 0x200000000;
    add("lea eax,[rbx+rcx]", {0x8D, 0x04, 0x0B}, s, FL_ALL);
    // expect RAX = low32(0x300000000) = 0x00000000, zero-extended
  }

  // LEA RAX, [EBX + ECX]  =>  67 48 8D 04 0B  (64-bit operand, 32-bit address)
  // Address computed using 32-bit registers, truncated to 32 bits, zero-extended
  {
    ArchState s = {};
    s.rbx = 0x0000000100001000;  // EBX = 0x00001000
    s.rcx = 0x0000000200000200;  // ECX = 0x00000200
    add("lea rax,[ebx+ecx] 67h", {0x67, 0x48, 0x8D, 0x04, 0x0B}, s, FL_ALL);
    // expect RAX = zero_extend(EBX + ECX) = 0x00001200
    // NOT 0x0000000300001200 (which would happen without truncation)
  }

  // LEA EAX, [EBX + ECX]  =>  67 8D 04 0B  (32-bit operand, 32-bit address)
  {
    ArchState s = {};
    s.rbx = 0xFFFFFFFF00001000;
    s.rcx = 0xFFFFFFFF00000200;
    add("lea eax,[ebx+ecx] 67h", {0x67, 0x8D, 0x04, 0x0B}, s, FL_ALL);
    // expect RAX = zero_extend(0x00001200) = 0x00001200
  }

  // LEA RAX, [EBX + ECX] with overflow in 32-bit address calculation
  // EBX=0xFFFFFF00, ECX=0x00000200 => 32-bit sum wraps to 0x00000100
  {
    ArchState s = {};
    s.rbx = 0xFFFFFF00;
    s.rcx = 0x00000200;
    add("lea rax,[ebx+ecx] 67h wrap", {0x67, 0x48, 0x8D, 0x04, 0x0B}, s, FL_ALL);
    // expect RAX = 0x00000100 (wrapped at 32 bits)
  }

  // LEA RAX, [EBX + ECX*4 + 0x10]  =>  67 48 8D 44 8B 10
  {
    ArchState s = {};
    s.rbx = 0x0000000100000100;  // EBX = 0x00000100
    s.rcx = 0x0000000200000008;  // ECX = 0x00000008
    add("lea rax,[ebx+ecx*4+0x10] 67h", {0x67, 0x48, 0x8D, 0x44, 0x8B, 0x10}, s, FL_ALL);
    // expect RAX = zero_extend(0x100 + 0x008*4 + 0x10) = 0x130
  }

  // =====================================================================
  // LOOP / LOOPcc — counter decrement + conditional branch
  // =====================================================================
  cat = "LOOP";

  // LOOP with RCX=2: decrements to 1, branches back (but we just execute 1 iteration
  // by jumping to the HLT). Use rel8=-2 to jump back to the LOOP itself for one iteration.
  // Actually, simpler: LOOP with RCX=1 → decrement to 0, no branch taken (fall through to HLT)
  {
    ArchState s = {};
    s.rcx = 1;
    // E2 00 = LOOP +0 (rel8=0, points to next insn = HLT; loop falls through)
    add("loop rcx=1 fallthru", {0xE2, 0x00}, s, FL_ALL);
    // expect RCX = 0
  }

  // LOOP with RCX=2, rel8=0 means branch target is the HLT right after
  // Decrements to 1, count!=0, but branch target is next insn anyway
  {
    ArchState s = {};
    s.rcx = 2;
    add("loop rcx=2 branch to hlt", {0xE2, 0x00}, s, FL_ALL);
    // expect RCX = 1
  }

  // LOOPE (E1) with RCX=2, ZF=1: decrement to 1, count!=0 and ZF=1 → branch
  {
    ArchState s = {};
    s.rcx = 2;
    s.rflags = initial_flags(FL_ZF, FL_ZF);  // ZF=1
    add("loope rcx=2 zf=1", {0xE1, 0x00}, s, FL_ALL);
    // expect RCX = 1
  }

  // LOOPE (E1) with RCX=2, ZF=0: decrement to 1, count!=0 but ZF=0 → no branch
  {
    ArchState s = {};
    s.rcx = 2;
    s.rflags = initial_flags(FL_ZF, 0);  // ZF=0
    add("loope rcx=2 zf=0", {0xE1, 0x00}, s, FL_ALL);
    // expect RCX = 1 (decremented regardless of branch)
  }

  // LOOPNE (E0) with RCX=2, ZF=0: decrement to 1, count!=0 and ZF=0 → branch
  {
    ArchState s = {};
    s.rcx = 2;
    s.rflags = initial_flags(FL_ZF, 0);  // ZF=0
    add("loopne rcx=2 zf=0", {0xE0, 0x00}, s, FL_ALL);
    // expect RCX = 1
  }

  // LOOPNE (E0) with RCX=2, ZF=1: decrement to 1, count!=0 but ZF=1 → no branch
  {
    ArchState s = {};
    s.rcx = 2;
    s.rflags = initial_flags(FL_ZF, FL_ZF);  // ZF=1
    add("loopne rcx=2 zf=1", {0xE0, 0x00}, s, FL_ALL);
    // expect RCX = 1
  }

  // LOOP with 67h prefix: uses ECX instead of RCX
  // RCX=0x100000001, 67h LOOP: ECX=1, decrement to 0, no branch
  {
    ArchState s = {};
    s.rcx = 0x100000001;
    // 67 E2 00 = LOOP with 32-bit address size
    add("loop 67h ecx=1", {0x67, 0xE2, 0x00}, s, FL_ALL);
    // expect RCX = 0x100000000 (ECX becomes 0, upper 32 bits preserved? No — write_gpr32 zeroes upper)
    // Actually write_gpr32 zero-extends, so RCX = 0x00000000
  }

  // =====================================================================
  // XLAT/XLATB — table lookup: AL := [RBX + ZeroExtend(AL)]
  // =====================================================================
  cat = "XLAT";

  // XLATB: read byte at [RBX + AL] into AL
  // Set up RBX = DATA_ADDR, AL = 5, DATA[5] = 0x42
  {
    ArchState s = {};
    s.rbx = DATA_ADDR;
    s.rax = 5;  // AL = 5
    std::vector<u8> data(256, 0);
    data[5] = 0x42;
    tests.push_back({"xlatb basic", cat,
      {0xD7},  // XLATB
      s, FL_ALL, 0, false, std::move(data), 0});
    // expect AL = 0x42, upper RAX bits preserved (RAX was 5, so RAX becomes 0x42)
  }

  // XLATB: AL = 0xFF (max index), DATA[255] = 0xAB
  {
    ArchState s = {};
    s.rbx = DATA_ADDR;
    s.rax = 0xFF00000000FF;  // AL = 0xFF, upper bits should be preserved
    std::vector<u8> data(256, 0);
    data[255] = 0xAB;
    tests.push_back({"xlatb al=0xff", cat,
      {0xD7},
      s, FL_ALL, 0, false, std::move(data), 0});
    // expect RAX = 0xFF000000AB (only AL changed)
  }

  // =====================================================================
  // ENTER — create stack frame
  // =====================================================================
  cat = "ENTER";

  // ENTER 0, 0: push RBP, mov RBP,RSP (no allocation)
  // C8 0000 00
  {
    ArchState s = {};
    s.rbp = 0xDEADBEEF;
    s.rsp = STACK_TOP;
    add("enter 0,0", {0xC8, 0x00, 0x00, 0x00}, s, FL_ALL);
    // expect RSP = STACK_TOP - 8, RBP = STACK_TOP - 8
  }

  // ENTER 16, 0: push RBP, mov RBP,RSP, sub RSP,16
  {
    ArchState s = {};
    s.rbp = 0xDEADBEEF;
    s.rsp = STACK_TOP;
    add("enter 16,0", {0xC8, 0x10, 0x00, 0x00}, s, FL_ALL);
    // expect RSP = STACK_TOP - 8 - 16 = STACK_TOP - 24, RBP = STACK_TOP - 8
  }

  // ENTER 0, 1: push RBP, frame_temp=RSP, push frame_temp, RBP=frame_temp
  {
    ArchState s = {};
    s.rbp = 0xDEADBEEF;
    s.rsp = STACK_TOP;
    add("enter 0,1", {0xC8, 0x00, 0x00, 0x01}, s, FL_ALL);
    // push RBP: RSP = STACK_TOP - 8
    // frame_temp = STACK_TOP - 8
    // push frame_temp: RSP = STACK_TOP - 16
    // RBP = frame_temp = STACK_TOP - 8
    // expect RSP = STACK_TOP - 16, RBP = STACK_TOP - 8
  }

  // 66h ENTER 0, 0: 16-bit operand size in 64-bit mode
  // Pushes BP (16-bit), frame_temp is 16-bit, but StackAddrSize is still 64.
  {
    ArchState s = {};
    s.rbp = 0xAABBCCDDEEFF1122;
    s.rsp = STACK_TOP;
    add("enter 0,0 (66h)", {0x66, 0xC8, 0x00, 0x00, 0x00}, s, FL_ALL);
  }

  // 66h ENTER 8, 0: 16-bit push + allocation
  {
    ArchState s = {};
    s.rbp = 0xAABBCCDDEEFF1122;
    s.rsp = STACK_TOP;
    add("enter 8,0 (66h)", {0x66, 0xC8, 0x08, 0x00, 0x00}, s, FL_ALL);
  }

  // 66h ENTER 0, 1: 16-bit with nesting level 1
  {
    ArchState s = {};
    s.rbp = STACK_TOP - 64;
    s.rsp = STACK_TOP;
    add("enter 0,1 (66h)", {0x66, 0xC8, 0x00, 0x00, 0x01}, s, FL_ALL);
  }

  // =====================================================================
  // LEAVE — destroy stack frame (RSP := RBP, POP RBP)
  // =====================================================================
  cat = "LEAVE";

  // LEAVE: RSP = RBP, then POP RBP
  // We need [RBP] to contain the old RBP value we want to restore
  // Set RBP = DATA_ADDR, put 0x1234 at DATA_ADDR as the saved RBP
  {
    ArchState s = {};
    s.rbp = DATA_ADDR;
    s.rsp = 0x1000;  // will be overwritten by LEAVE
    std::vector<u8> data(16, 0);
    // Store 0x0000000000001234 at DATA_ADDR (little-endian)
    data[0] = 0x34; data[1] = 0x12;
    tests.push_back({"leave basic", cat,
      {0xC9},  // LEAVE
      s, FL_ALL, 0, false, std::move(data), 0});
    // RSP = RBP = DATA_ADDR, then POP RBP reads [DATA_ADDR] = 0x1234
    // expect RSP = DATA_ADDR + 8, RBP = 0x1234
  }

  // 66h LEAVE: operand-size prefix makes POP write BP (16-bit),
  // but StackAddrSize is always 64 in long mode, so RSP := RBP must
  // use the full 64-bit RBP, not just the low 16 bits.
  {
    ArchState s = {};
    s.rbp = DATA_ADDR;
    s.rsp = 0x1000;         // will be overwritten by LEAVE
    std::vector<u8> data(16, 0);
    data[0] = 0x78; data[1] = 0x56;  // saved BP = 0x5678
    tests.push_back({"leave 66h prefix", cat,
      {0x66, 0xC9},  // 66h LEAVE
      s, FL_ALL, 0, false, std::move(data), 0});
    // RSP = RBP = DATA_ADDR (full 64-bit), POP BP reads 16-bit
    // expect RSP = DATA_ADDR + 2, RBP low 16 = 0x5678
  }

  // ENTER/LEAVE round-trip (64-bit): should restore RSP and RBP
  {
    ArchState s = {};
    s.rbp = 0xDEADBEEFCAFEBABE;
    s.rsp = STACK_TOP;
    // ENTER 0,0 (C8 00 00 00) + LEAVE (C9)
    add("enter 0,0; leave", {0xC8, 0x00, 0x00, 0x00, 0xC9}, s, FL_ALL);
  }

  // ENTER/LEAVE round-trip (16-bit): 66h prefix
  // RBP must have high bits clear so that after 66h ENTER writes BP (16-bit),
  // 66h LEAVE's RSP := RBP still points to mapped stack memory.
  {
    ArchState s = {};
    s.rbp = STACK_TOP - 128;
    s.rsp = STACK_TOP;
    // 66h ENTER 0,0 + 66h LEAVE
    add("enter 0,0; leave (66h)", {0x66, 0xC8, 0x00, 0x00, 0x00, 0x66, 0xC9}, s, FL_ALL);
  }

  // =====================================================================
  // PUSH/POP FS/GS (0F A0/A1/A8/A9)
  // In 64-bit mode, PUSH pushes 64-bit (zero-extended selector),
  // POP pops 64-bit and loads low 16 bits into segment register.
  // =====================================================================
  cat = "PUSH/POP mem";
  {
    // PUSH FS; POP FS — round-trip, RSP should return to original
    // 0F A0 = PUSH FS, 0F A1 = POP FS
    tests.push_back({"push fs; pop fs", cat, {0x0F, 0xA0, 0x0F, 0xA1},
                      {}, FL_ALL});

    // PUSH GS; POP GS — round-trip
    // 0F A8 = PUSH GS, 0F A9 = POP GS
    tests.push_back({"push gs; pop gs", cat, {0x0F, 0xA8, 0x0F, 0xA9},
                      {}, FL_ALL});

    // PUSH FS; PUSH GS; POP GS; POP FS — verify both round-trip
    tests.push_back({"push fs; push gs; pop gs; pop fs", cat,
                      {0x0F, 0xA0, 0x0F, 0xA8, 0x0F, 0xA9, 0x0F, 0xA1},
                      {}, FL_ALL});
  }

  // =====================================================================
  // CLFLUSH / ENDBR64 — should execute without faulting
  // =====================================================================
  {
    cat = "Baseline/Data movement";

    // CLFLUSH [RDI]: 0F AE 3F (ModRM /7 mod=00, rm=111=RDI)
    {
      std::vector<u8> data(64, 0);
      tests.push_back({"clflush [rdi]", cat, {0x0F, 0xAE, 0x3F},
                        {.rdi = DATA_ADDR},
                        FL_ALL, 0, false, data, 0});
    }

    // ENDBR64: F3 0F 1E FA — NOP in our model
    tests.push_back({"endbr64", cat, {0xF3, 0x0F, 0x1E, 0xFA},
                      {}, FL_ALL});

    // CLFLUSHOPT [RDI]: 66 0F AE 3F — NOP for architectural state
    if (host_has(feature::CLFLUSHOPT)) {
      std::vector<u8> data(64, 0);
      tests.push_back({"clflushopt [rdi]", cat, {0x66, 0x0F, 0xAE, 0x3F},
                        {.rdi = DATA_ADDR},
                        FL_ALL, 0, false, data, 0});
    }

    // ENDBR32: F3 0F 1E FB — NOP
    tests.push_back({"endbr32", cat, {0xF3, 0x0F, 0x1E, 0xFB},
                      {}, FL_ALL});

    // CLDEMOTE [RDI]: NP 0F 1C 07 (/0 mem) — hint, NOP
    {
      std::vector<u8> data(64, 0);
      tests.push_back({"cldemote [rdi]", cat, {0x0F, 0x1C, 0x07},
                        {.rdi = DATA_ADDR},
                        FL_ALL, 0, false, data, 0});
    }

    // CLWB [RDI]: 66 0F AE 37 (/6 mem) — NOP for architectural state
    if (host_has(feature::CLWB)) {
      std::vector<u8> data(64, 0);
      tests.push_back({"clwb [rdi]", cat, {0x66, 0x0F, 0xAE, 0x37},
                        {.rdi = DATA_ADDR},
                        FL_ALL, 0, false, data, 0});
    }
  }

  // =====================================================================
  // LAR/LSL — load access rights / segment limit from descriptor
  // =====================================================================
  {
    cat = "Baseline/Data movement";

    // LAR EAX, EBX: 0F 02 C3 — load access rights for CS selector (0x08)
    // Should set ZF=1 and load access rights into EAX
    tests.push_back({"lar eax,bx (cs=0x08)", cat, {0x0F, 0x02, 0xC3},
                      {.rbx = 0x08}, FL_ALL});

    // LAR with null selector (0x0000) should set ZF=0
    tests.push_back({"lar eax,bx (null)", cat, {0x0F, 0x02, 0xC3},
                      {.rbx = 0}, FL_ALL});

    // LSL EAX, EBX: 0F 03 C3 — load segment limit for CS selector
    tests.push_back({"lsl eax,bx (cs=0x08)", cat, {0x0F, 0x03, 0xC3},
                      {.rbx = 0x08}, FL_ALL});

    // LAR with 64-bit TSS descriptor (type=9, S=0) — valid for LAR in IA-32e
    tests.push_back({"lar eax,bx (tss=0x18)", cat, {0x0F, 0x02, 0xC3},
                      {.rbx = 0x18}, FL_ALL});

    // LAR with interrupt gate type (type=0xE, S=0) — INVALID for LAR in IA-32e
    tests.push_back({"lar eax,bx (igate=0x28)", cat, {0x0F, 0x02, 0xC3},
                      {.rbx = 0x28}, FL_ALL});

    // LAR with RPL=3 on DPL=0 non-conforming code — RPL > DPL → ZF=0
    tests.push_back({"lar eax,bx (rpl=3)", cat, {0x0F, 0x02, 0xC3},
                      {.rbx = 0x0B}, FL_ALL});

    // LSL with 64-bit TSS descriptor (type=9, S=0) — valid for LSL in IA-32e
    tests.push_back({"lsl eax,bx (tss=0x18)", cat, {0x0F, 0x03, 0xC3},
                      {.rbx = 0x18}, FL_ALL});

    // LSL with interrupt gate type (type=0xE, S=0) — INVALID for LSL in IA-32e
    tests.push_back({"lsl eax,bx (igate=0x28)", cat, {0x0F, 0x03, 0xC3},
                      {.rbx = 0x28}, FL_ALL});

    // VERR with execute-only code (type=8, S=1, no R bit) — ZF=0
    // VERR BX: 0F 00 /4 → 0F 00 E3 (mod=11, reg=4, rm=BX)
    tests.push_back({"verr bx (exec-only=0x40)", cat, {0x0F, 0x00, 0xE3},
                      {.rbx = 0x40}, FL_ALL});

    // VERR with readable code (type=0xA, S=1, R bit set) — ZF=1
    tests.push_back({"verr bx (code=0x08)", cat, {0x0F, 0x00, 0xE3},
                      {.rbx = 0x08}, FL_ALL});

    // VERW with read-only data (type=0, S=1, no W bit) — ZF=0
    // VERW BX: 0F 00 /5 → 0F 00 EB (mod=11, reg=5, rm=BX)
    tests.push_back({"verw bx (ro-data=0x38)", cat, {0x0F, 0x00, 0xEB},
                      {.rbx = 0x38}, FL_ALL});

    // VERW with writable data (type=2, S=1, W bit set) — ZF=1
    tests.push_back({"verw bx (rw-data=0x10)", cat, {0x0F, 0x00, 0xEB},
                      {.rbx = 0x10}, FL_ALL});

    // VERR with RPL=3 on DPL=0 code — RPL > DPL → ZF=0
    tests.push_back({"verr bx (rpl=3)", cat, {0x0F, 0x00, 0xE3},
                      {.rbx = 0x0B}, FL_ALL});
  }

  // =====================================================================
  // INVPCID — invalidate TLB by PCID (66 0F 38 82 /r)
  // =====================================================================
  if (host_has(feature::INVPCID)) {
    cat = "Baseline/Data movement";

    // INVPCID RAX, [RDI] with type=2 (all-context): 66 0F 38 82 07
    // Descriptor: all zeros (PCID=0, addr=0) — valid for type 2
    {
      std::vector<u8> desc(16, 0);
      tests.push_back({"invpcid type=2 (all-ctx)", cat,
                        {0x66, 0x0F, 0x38, 0x82, 0x07},
                        {.rax = 2, .rdi = DATA_ADDR},
                        FL_ALL, 0, false, desc, 0});
    }

    // INVPCID type=0 (individual address): descriptor PCID=0, addr=0x1000
    {
      std::vector<u8> desc(16, 0);
      // Linear address at offset 8 (little-endian): 0x1000
      desc[8] = 0x00; desc[9] = 0x10;
      tests.push_back({"invpcid type=0 (addr)", cat,
                        {0x66, 0x0F, 0x38, 0x82, 0x07},
                        {.rax = 0, .rdi = DATA_ADDR},
                        FL_ALL, 0, false, desc, 0});
    }
  }

  // =====================================================================
  // LFS/LGS — load far pointer (offset + selector from memory)
  // =====================================================================
  {
    cat = "Baseline/Data movement";

    // LFS EAX, [RDI]: 0F B4 07
    // Memory layout: [offset32=0x12345678][selector16=0x0000]
    // Loads EAX=0x12345678, FS selector=0x0000
    {
      std::vector<u8> data = {0x78, 0x56, 0x34, 0x12, 0x00, 0x00, 0, 0};
      tests.push_back({"lfs eax,[rdi]", cat, {0x0F, 0xB4, 0x07},
                        {.rdi = DATA_ADDR},
                        FL_ALL, 0, false, data, 0});
    }

    // LGS EAX, [RDI]: 0F B5 07
    {
      std::vector<u8> data = {0xEF, 0xBE, 0xAD, 0xDE, 0x00, 0x00, 0, 0};
      tests.push_back({"lgs eax,[rdi]", cat, {0x0F, 0xB5, 0x07},
                        {.rdi = DATA_ADDR},
                        FL_ALL, 0, false, data, 0});
    }
  }

  // =====================================================================
  // CALL/RET — verify near call/return in 64-bit mode
  // =====================================================================
  cat = "CALL/RET";

  // CALL rel32 then RET: CALL pushes return addr, jumps forward, RET pops and returns
  // Code: CALL +2 (skip 2 bytes after the 5-byte CALL), NOP, NOP, RET, <fall through to HLT>
  // Actually simpler: CALL +0 means target = next_insn. So CALL +1 skips 1 byte.
  // E8 01000000 = CALL +1, then CC (int3, skipped), C3 = RET
  // After CALL: pushes addr of CC (CODE_ADDR+5), RIP = CODE_ADDR+6 (the C3)
  // RET: pops CODE_ADDR+5, executes CC... that's not great.
  // Better: CALL forward to RET, which returns back past the CALL.
  // E8 00000000 = CALL rel32=0 → target = next_insn (CODE_ADDR+5)
  // At CODE_ADDR+5: C3 (RET) → pops return addr = CODE_ADDR+5, goes there again...infinite loop
  // Let me use a different approach: just test that CALL pushes return address correctly
  // by examining RSP after CALL+RET.
  //
  // CALL rel32=+1, INT3 (skipped), RET
  // E8 01 00 00 00  CC  C3
  // CALL target = CODE_ADDR+5+1 = CODE_ADDR+6 = the C3 byte
  // Pushes return addr = CODE_ADDR+5 (addr of CC)
  // RET pops CODE_ADDR+5, executes CC=INT3... hmm.
  //
  // Simplest: CALL +2, followed by 2 bytes of HLT, then RET. RET returns to the first HLT.
  // E8 02 00 00 00  F4  F4  C3
  // CALL target = CODE_ADDR+5+2 = CODE_ADDR+7 = the C3 byte
  // Pushes return addr = CODE_ADDR+5 (first HLT)
  // RET pops CODE_ADDR+5, executes HLT. Done!
  {
    ArchState s = {};
    s.rsp = STACK_TOP;
    // E8 02000000 F4 F4 C3
    add("call rel32 + ret", {0xE8, 0x02, 0x00, 0x00, 0x00, 0xF4, 0xF4, 0xC3}, s, FL_ALL);
    // After: RSP = STACK_TOP (pushed then popped 8 bytes), RIP at first HLT
  }

  // CALL indirect: FF /2 via register
  // Load target address into RAX, then CALL RAX (FF D0), target code does RET
  // Sequence: MOV RAX, target_addr; CALL RAX; HLT; <target>: RET
  // But we can't easily compute target_addr as an immediate since CODE_ADDR is fixed.
  // Simpler: use LEA to compute target, then CALL.
  // Actually, let's just use CALL rel32 which we know works, and verify RSP is restored.

  // CALL indirect via register: FF D0 = CALL RAX
  // RAX = address of a RET (C3) instruction we place after the HLT
  // Sequence: FF D0 (CALL RAX), F4 (HLT, return here), C3 (RET, the target)
  // RAX must point to CODE_ADDR+3 (the C3)
  // CALL pushes return addr CODE_ADDR+2 (the F4), jumps to CODE_ADDR+3
  // RET pops CODE_ADDR+2, executes F4 (HLT). Done.
  {
    ArchState s = {};
    s.rsp = STACK_TOP;
    s.rax = CODE_ADDR + 3;  // address of the C3 (RET) byte
    add("call rax indirect + ret", {0xFF, 0xD0, 0xF4, 0xC3}, s, FL_ALL);
    // After: RSP = STACK_TOP (pushed then popped), halts at CODE_ADDR+2
  }

  // =====================================================================
  // RETF — Far return (same-privilege, ring 0 → ring 0)
  // =====================================================================
  cat = "RETF";

  // Strategy: use inline code to build the far return frame on the stack,
  // then execute RETF. The return address points to a HLT after the RETF.
  //
  // For 64-bit operand size (REX.W), we push 64-bit CS and 64-bit RIP:
  //   push 0x08          ; CS selector (6A 08 = push imm8, sign-extended to 64-bit)
  //   push <ret_addr>    ; return RIP (use LEA + PUSH)
  //   rex.w retf         ; 48 CB
  //
  // Since we can't easily push arbitrary 64-bit immediates, we use:
  //   LEA RAX, [RIP+offset]   to compute the return address,
  //   then PUSH RAX.

  // REX.W RETF (48 CB) — 64-bit operand size
  // Code: 6A 08                     push 0x08 (CS)
  //       48 8D 05 03 00 00 00      lea rax, [rip+3] = addr of HLT
  //       50                        push rax (return RIP)
  //       48 CB                     retf
  //       F4                        HLT (return target)
  // LEA RIP-relative: at CODE_ADDR+9, RIP = CODE_ADDR+9, +3 = CODE_ADDR+12 = HLT location
  // retf is at CODE_ADDR+10 (48 CB), HLT at CODE_ADDR+12
  // Wait: 6A 08 (2) + 48 8D 05 03 00 00 00 (7) + 50 (1) = 10 bytes
  // retf at offset 10 (48 CB = 2 bytes), HLT at offset 12
  // LEA executes at offset 2, next insn at offset 9, rip+3 = offset 12. Correct.
  {
    ArchState s = {};
    s.rsp = STACK_TOP;
    s.rflags = initial_flags();
    tests.push_back({"retf (64-bit opsize, REX.W)", cat,
                      {0x6A, 0x08,                         // push 0x08
                       0x48, 0x8D, 0x05, 0x03, 0x00, 0x00, 0x00,  // lea rax, [rip+3]
                       0x50,                                // push rax
                       0x48, 0xCB,                          // retf (64-bit)
                       0xF4},                               // HLT (target)
                      s, FL_ALL, 0, false, {}, 0});
  }

  // RETF (CB) — 32-bit operand size (default in 64-bit mode)
  // For 32-bit opsize, RETF pops 32-bit EIP and 32-bit CS (total 8 bytes).
  // We need to push 32-bit values. In 64-bit mode, PUSH always pushes 8 bytes,
  // so we manually build the frame using MOV to [RSP].
  // sub rsp, 8          ; 48 83 EC 08
  // mov dword [rsp+4], 0x08   ; CS  (C7 44 24 04 08 00 00 00)
  // mov dword [rsp], <eip>    ; EIP (C7 04 24 xx xx xx xx)
  // retf                ; CB
  // HLT                 ; F4
  // Return EIP = CODE_ADDR + 4 + 8 + 7 + 1 = CODE_ADDR + 20
  {
    u32 ret_eip = CODE_ADDR + 20;
    ArchState s = {};
    s.rsp = STACK_TOP;
    s.rflags = initial_flags();
    tests.push_back({"retf (32-bit opsize)", cat,
                      {0x48, 0x83, 0xEC, 0x08,             // sub rsp, 8
                       0xC7, 0x44, 0x24, 0x04,             // mov dword [rsp+4], 0x08
                         0x08, 0x00, 0x00, 0x00,
                       0xC7, 0x04, 0x24,                    // mov dword [rsp], ret_eip
                         (u8)(ret_eip), (u8)(ret_eip>>8),
                         (u8)(ret_eip>>16), (u8)(ret_eip>>24),
                       0xCB,                                // retf
                       0xF4},                               // HLT (target)
                      s, FL_ALL, 0, false, {}, 0});
  }

  // REX.W RETF imm16 (48 CA 08 00) — 64-bit opsize, skip 8 extra bytes
  // Stack layout for RETF imm16 (same-privilege):
  //   [RSP+0]  = RIP (8 bytes)
  //   [RSP+8]  = CS  (8 bytes)
  //   [RSP+16] = padding (imm16=8 bytes, skipped by RETF)
  // So push order: padding first, then CS, then RIP.
  //
  // sub rsp, 8: 48 83 EC 08 (4)  — padding for imm16
  // push 0x08: 6A 08 (2) — CS
  // lea rax, [rip+5]: 48 8D 05 05 00 00 00 (7)
  // push rax: 50 (1) — RIP
  // retf 0x08: 48 CA 08 00 (4) — at offset 14
  // HLT: F4 (1) — at offset 18
  // LEA at offset 6, next insn at offset 13, rip+5 = offset 18 = HLT. Correct.
  // After retf: pops RIP+CS (16 bytes), then RSP += 8.
  // RSP starts at STACK_TOP. sub rsp,8 → -8. push CS → -16. push rax → -24.
  // RETF pops 16 → RSP = -8. Then +8 (imm16) → RSP = STACK_TOP.
  {
    ArchState s = {};
    s.rsp = STACK_TOP;
    s.rflags = initial_flags();
    tests.push_back({"retf imm16=0x08 (64-bit opsize, REX.W)", cat,
                      {0x48, 0x83, 0xEC, 0x08,             // sub rsp, 8 (padding)
                       0x6A, 0x08,                         // push 0x08 (CS)
                       0x48, 0x8D, 0x05, 0x05, 0x00, 0x00, 0x00,  // lea rax,[rip+5]
                       0x50,                                // push rax (RIP)
                       0x48, 0xCA, 0x08, 0x00,             // retf 0x0008
                       0xF4},                               // HLT
                      s, FL_ALL, 0, false, {}, 0});
  }

  // RETF imm16 (CA 10 00) — 32-bit opsize, skip 0x10 extra bytes
  // Stack layout for 32-bit RETF imm16 (same-privilege):
  //   [RSP+0] = EIP (4 bytes)
  //   [RSP+4] = CS  (4 bytes)
  //   [RSP+8 .. RSP+0x17] = padding (imm16=0x10 bytes, skipped)
  // Total stack frame: 8 + 0x10 = 0x18 bytes.
  // sub rsp, 0x18       ; 48 83 EC 18  — allocate entire frame
  // mov dword [rsp+4], 0x08    ; CS
  // mov dword [rsp], ret_eip   ; EIP
  // retf 0x0010         ; CA 10 00
  // HLT
  // Offsets: sub(4) + mov(8) + mov(7) + retf(3) = 22. HLT at offset 22.
  // ret_eip = CODE_ADDR + 22
  // After: RSP = STACK_TOP - 0x18 + 8 (pop) + 0x10 (imm16) = STACK_TOP
  {
    u32 ret_eip = CODE_ADDR + 22;
    ArchState s = {};
    s.rsp = STACK_TOP;
    s.rflags = initial_flags();
    tests.push_back({"retf imm16=0x10 (32-bit opsize)", cat,
                      {0x48, 0x83, 0xEC, 0x18,             // sub rsp, 0x18
                       0xC7, 0x44, 0x24, 0x04,             // mov dword [rsp+4], 0x08
                         0x08, 0x00, 0x00, 0x00,
                       0xC7, 0x04, 0x24,                    // mov dword [rsp], ret_eip
                         (u8)(ret_eip), (u8)(ret_eip>>8),
                         (u8)(ret_eip>>16), (u8)(ret_eip>>24),
                       0xCA, 0x10, 0x00,                    // retf 0x0010
                       0xF4},                               // HLT
                      s, FL_ALL, 0, false, {}, 0});
  }

  // RETF imm16=0 (48 CA 00 00) — should behave like plain RETF
  // Same stack layout as REX.W RETF, just with imm16=0.
  {
    ArchState s = {};
    s.rsp = STACK_TOP;
    s.rflags = initial_flags();
    tests.push_back({"retf imm16=0 (64-bit opsize, REX.W)", cat,
                      {0x6A, 0x08,                          // push 0x08 (CS)
                       0x48, 0x8D, 0x05, 0x05, 0x00, 0x00, 0x00,  // lea rax,[rip+5]
                       0x50,                                 // push rax (RIP)
                       0x48, 0xCA, 0x00, 0x00,              // retf 0x0000
                       0xF4},                                // HLT
                      s, FL_ALL, 0, false, {}, 0});
  }

  // RETF imm16 (CA 08 00) — 32-bit opsize, skip 8 extra bytes
  // Stack: [EIP (4)] [CS (4)] [padding (8)]
  // Total frame = 8 + 8 = 16 = 0x10 bytes.
  // sub rsp, 0x10       ; 48 83 EC 10
  // mov dword [rsp+4], 0x08  ; CS
  // mov dword [rsp], <eip>   ; EIP
  // retf 0x0008         ; CA 08 00
  // HLT
  // Offsets: sub(4) + mov(8) + mov(7) + retf(3) = 22. HLT at offset 22.
  {
    u32 ret_eip = CODE_ADDR + 22;
    ArchState s = {};
    s.rsp = STACK_TOP;
    s.rflags = initial_flags();
    tests.push_back({"retf imm16=0x08 (32-bit opsize)", cat,
                      {0x48, 0x83, 0xEC, 0x10,             // sub rsp, 0x10
                       0xC7, 0x44, 0x24, 0x04,             // mov dword [rsp+4], 0x08
                         0x08, 0x00, 0x00, 0x00,
                       0xC7, 0x04, 0x24,                    // mov dword [rsp], ret_eip
                         (u8)(ret_eip), (u8)(ret_eip>>8),
                         (u8)(ret_eip>>16), (u8)(ret_eip>>24),
                       0xCA, 0x08, 0x00,                    // retf 0x0008
                       0xF4},                               // HLT
                      s, FL_ALL, 0, false, {}, 0});
  }

  // RETF with RAX preserved — verify only RSP changes, not other regs
  // Uses REX.W RETF so we can check 64-bit RSP precisely.
  // LEA supplies RAX; all other GPRs retain the common background.
  {
    ArchState s = {};
    s.rsp = STACK_TOP;
    s.rflags = initial_flags();
    tests.push_back({"retf preserves gprs", cat,
                      {0x6A, 0x08,                         // push 0x08 (CS)
                       0x48, 0x8D, 0x05, 0x03, 0x00, 0x00, 0x00,  // lea rax,[rip+3]
                       0x50,                                // push rax (RIP)
                       0x48, 0xCB,                          // retf (64-bit)
                       0xF4},                               // HLT
                      s, FL_ALL, 0, false, {}, 0});
  }

  // =====================================================================
  // CRC32 — SSE4.2 CRC-32C (Castagnoli) accumulation
  // Encoding: F2 0F 38 F0 /r = CRC32 r32, r/m8
  //           F2 0F 38 F1 /r = CRC32 r32, r/m16/32/64
  // =====================================================================
  cat = "CRC32";
  if (host_has(feature::SSE4_2)) {
    // CRC32 eax, cl (8-bit source): F2 0F 38 F0 C1
    // CRC32(0, 0x01) — basic test
    ArchState s = {};
    s.rax = 0;
    s.rcx = 0x01;
    add("crc32 eax,cl init=0", {0xF2, 0x0F, 0x38, 0xF0, 0xC1}, s, FL_ALL);
  }
  if (host_has(feature::SSE4_2)) {
    // CRC32 eax, cl with non-zero accumulator
    ArchState s = {};
    s.rax = 0xDEADBEEF;
    s.rcx = 0x42;
    add("crc32 eax,cl accum", {0xF2, 0x0F, 0x38, 0xF0, 0xC1}, s, FL_ALL);
  }
  if (host_has(feature::SSE4_2)) {
    // CRC32 eax, cx (16-bit source): 66 F2 0F 38 F1 C1
    ArchState s = {};
    s.rax = 0;
    s.rcx = 0x1234;
    add("crc32 eax,cx", {0x66, 0xF2, 0x0F, 0x38, 0xF1, 0xC1}, s, FL_ALL);
  }
  if (host_has(feature::SSE4_2)) {
    // CRC32 eax, ecx (32-bit source): F2 0F 38 F1 C1
    ArchState s = {};
    s.rax = 0;
    s.rcx = 0xDEADBEEF;
    add("crc32 eax,ecx", {0xF2, 0x0F, 0x38, 0xF1, 0xC1}, s, FL_ALL);
  }
  if (host_has(feature::SSE4_2)) {
    // CRC32 rax, rcx (64-bit source): F2 48 0F 38 F1 C1
    ArchState s = {};
    s.rax = 0;
    s.rcx = 0x123456789ABCDEF0ULL;
    add("crc32 rax,rcx 64-bit", {0xF2, 0x48, 0x0F, 0x38, 0xF1, 0xC1}, s, FL_ALL);
  }
  if (host_has(feature::SSE4_2)) {
    // CRC32 rax, cl (8-bit source, 64-bit dest): F2 48 0F 38 F0 C1
    // REX.W + 8-bit source — upper 32 bits of RAX should be zeroed
    ArchState s = {};
    s.rax = 0xFFFFFFFF00000000ULL;
    s.rcx = 0x55;
    add("crc32 rax,cl zero-ext", {0xF2, 0x48, 0x0F, 0x38, 0xF0, 0xC1}, s, FL_ALL);
  }
  if (host_has(feature::SSE4_2)) {
    // CRC32 with known test vector: CRC32C("123456789") = 0xE3069283
    // Feed bytes one at a time: '1' = 0x31, etc.
    // CRC32 eax, cl eight times, then CRC32 eax, cl one more
    ArchState s = {};
    s.rax = 0;
    s.rcx = 0x34333231;  // "1234" in little-endian
    s.rdx = 0x38373635;  // "5678" in little-endian
    // CRC32 eax, ecx; CRC32 eax, edx; CRC32 eax, bl
    s.rbx = 0x39;  // '9'
    add("crc32 known vector",
        {0xF2, 0x0F, 0x38, 0xF1, 0xC1,        // CRC32 eax, ecx (32-bit)
         0xF2, 0x0F, 0x38, 0xF1, 0xC2,        // CRC32 eax, edx (32-bit)
         0xF2, 0x0F, 0x38, 0xF0, 0xC3},       // CRC32 eax, bl (8-bit)
        s, FL_ALL);
  }

  // =====================================================================
  // String ops — REP MOVS/STOS/SCAS/CMPS/LODS with DF, zero-length
  // =====================================================================
  {
    cat = "String ops";

    // With ECX zero, addr32 REP exposes which registers are written
    // even when no element is processed. Seed all the high halves so
    // both a missing and a spurious zero extension are observable.
    struct StringOp { const char *name; u8 opcode; };
    for (StringOp op : {StringOp{"movs", 0xA4}, {"cmps", 0xA6}, {"stos", 0xAA},
                        {"lods", 0xAC}, {"scas", 0xAE}, {"ins", 0x6C}, {"outs", 0x6E}}) {
      const bool io = op.opcode < 0xA0;
      for (int size : {8, 16, 32, 64}) {
        if (io && size == 64) continue;
        for (int count : {0, 1}) {
          if (io && count) continue;
          ArchState s;
          s.rax = 0x123456789ABCDEF0;
          s.rcx = 0x1234567800000000 | count;
          s.rdx = 0x3F8;
          s.rsi = 0x234500000000 | DATA_ADDR;
          s.rdi = 0x345600000000 | (DATA_ADDR + 64);
          std::vector<u8> code = {0x67, 0xF3};
          if (size == 16) code.push_back(0x66);
          if (size == 64) code.push_back(0x48);
          code.push_back(op.opcode + (size != 8));
          add(std::format("addr32 rep {}{} count={}", op.name, size, count), code, s);
          if (op.opcode == 0xA6 || op.opcode == 0xAE) {
            code[1] = 0xF2;
            add(std::format("addr32 repne {}{} count={}", op.name, size, count), code, s);
          }
        }
      }
    }

    // REP MOVSB: F3 A4 -- copy RCX bytes from [RSI] to [RDI]
    // Forward (DF=0), 8 bytes
    {
      std::vector<u8> data(512, 0);
      for (int i = 0; i < 8; i++)
        data[i] = 0x10 + i;
      tests.push_back({"rep movsb fwd 8", cat, {0xF3, 0xA4},
                        {.rcx = 8, .rsi = DATA_ADDR, .rdi = DATA_ADDR + 256},
                        FL_ALL, 0, false, data, 512});
    }

    // REP MOVSB: backward (DF=1), 4 bytes -- start pointers at end
    {
      std::vector<u8> data(512, 0);
      data[0] = 0xAA;
      data[1] = 0xBB;
      data[2] = 0xCC;
      data[3] = 0xDD;
      tests.push_back({"rep movsb bwd 4", cat, {0xF3, 0xA4},
                        {.rcx = 4, .rsi = DATA_ADDR + 3, .rdi = DATA_ADDR + 256 + 3,
                         .rflags = initial_flags() | FL_DF},
                        FL_ALL, 0, false, data, 512});
    }

    // REP MOVSB: zero count -- no-op
    {
      std::vector<u8> data(512, 0);
      data[0] = 0xFF;  // should not be copied
      tests.push_back({"rep movsb zero", cat, {0xF3, 0xA4},
                        {.rcx = 0, .rsi = DATA_ADDR, .rdi = DATA_ADDR + 256},
                        FL_ALL, 0, false, data, 512});
    }

    // REP MOVSQ: F3 48 A5 -- copy 2 qwords
    {
      std::vector<u8> data(512, 0);
      for (int i = 0; i < 16; i++)
        data[i] = 0x10 + i;
      tests.push_back({"rep movsq fwd 2", cat, {0xF3, 0x48, 0xA5},
                        {.rcx = 2, .rsi = DATA_ADDR, .rdi = DATA_ADDR + 256},
                        FL_ALL, 0, false, data, 512});
    }

    // REP STOSB: F3 AA -- fill RCX bytes at [RDI] with AL
    tests.push_back({"rep stosb 8", cat, {0xF3, 0xAA},
                      {.rax = 0x42, .rcx = 8, .rdi = DATA_ADDR},
                      FL_ALL, 0, false, {}, 8});

    // REP STOSD: F3 AB -- fill with EAX
    tests.push_back({"rep stosd 2", cat, {0xF3, 0xAB},
                      {.rax = 0xDEADBEEF, .rcx = 2, .rdi = DATA_ADDR},
                      FL_ALL, 0, false, {}, 8});

    // REP STOSQ: F3 48 AB
    tests.push_back({"rep stosq 1", cat, {0xF3, 0x48, 0xAB},
                      {.rax = 0x0102030405060708, .rcx = 1, .rdi = DATA_ADDR},
                      FL_ALL, 0, false, {}, 8});

    // LODSB: AC -- load byte from [RSI] into AL
    {
      std::vector<u8> data = {0x42};
      tests.push_back({"lodsb", cat, {0xAC},
                        {.rsi = DATA_ADDR},
                        FL_ALL, 0, false, data, 0});
    }

    // LODSQ: 48 AD -- load qword from [RSI] into RAX
    {
      std::vector<u8> data = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
      tests.push_back({"lodsq", cat, {0x48, 0xAD},
                        {.rsi = DATA_ADDR},
                        FL_ALL, 0, false, data, 0});
    }

    // REPE CMPSB: F3 A6 -- compare while equal
    // Equal strings of length 4
    {
      std::vector<u8> data(512, 0);
      data[0]   = 0x11;
      data[1]   = 0x22;
      data[2]   = 0x33;
      data[3]   = 0x44;
      data[256] = 0x11;
      data[257] = 0x22;
      data[258] = 0x33;
      data[259] = 0x44;
      tests.push_back({"repe cmpsb equal", cat, {0xF3, 0xA6},
                        {.rcx = 4, .rsi = DATA_ADDR, .rdi = DATA_ADDR + 256},
                        FL_ALL, 0, false, data, 0});
    }

    // REPE CMPSB: differ at byte 2
    {
      std::vector<u8> data(512, 0);
      data[0]   = 0x11;
      data[1]   = 0x22;
      data[2]   = 0x33;
      data[3]   = 0x44;
      data[256] = 0x11;
      data[257] = 0x22;
      data[258] = 0xFF;
      data[259] = 0x44;
      tests.push_back({"repe cmpsb diff@2", cat, {0xF3, 0xA6},
                        {.rcx = 4, .rsi = DATA_ADDR, .rdi = DATA_ADDR + 256},
                        FL_ALL, 0, false, data, 0});
    }

    // REPNE SCASB: F2 AE -- scan for AL in [RDI]
    {
      std::vector<u8> data = {0x00, 0x01, 0x02, 0x42, 0x04, 0x05, 0x06, 0x07};
      tests.push_back({"repne scasb found", cat, {0xF2, 0xAE},
                        {.rax = 0x42, .rcx = 8, .rdi = DATA_ADDR},
                        FL_ALL, 0, false, data, 0});
    }

    // REPNE SCASB: not found
    {
      std::vector<u8> data = {0x00, 0x01, 0x02, 0x03};
      tests.push_back({"repne scasb notfound", cat, {0xF2, 0xAE},
                        {.rax = 0xFF, .rcx = 4, .rdi = DATA_ADDR},
                        FL_ALL, 0, false, data, 0});
    }
  }

  // =====================================================================
  // ENTER with nesting levels
  // =====================================================================
  {
    add_enter_tests(tests);
    cat = "ENTER";

    // ENTER 0, 0: just push RBP and set RBP=RSP (like push rbp; mov rbp,rsp)
    // C8 00 00 00
    tests.push_back({"enter 0,0", cat, {0xC8, 0x00, 0x00, 0x00},
                      {.rbp = 0xAAAAAAAAAAAAAAAA}, FL_ALL});

    // ENTER 16, 0: allocate 16 bytes of local space
    tests.push_back({"enter 16,0", cat, {0xC8, 0x10, 0x00, 0x00},
                      {.rbp = 0xBBBBBBBBBBBBBBBB}, FL_ALL});

    // ENTER 0, 1: nesting level 1 -- pushes old RBP, then pushes frame_temp
    // RBP must point to valid stack memory since nesting copies prior frames
    tests.push_back({"enter 0,1", cat, {0xC8, 0x00, 0x00, 0x01},
                      {.rbp = STACK_TOP - 64}, FL_ALL});

    // ENTER 8, 2: nesting level 2 -- pushes old RBP, copies 1 prior frame ptr, pushes frame_temp
    tests.push_back({"enter 8,2", cat, {0xC8, 0x08, 0x00, 0x02},
                      {.rbp = STACK_TOP - 64}, FL_ALL});

    // "The ENTER instruction causes a page fault whenever a write using
    // the final value of the stack pointer (within the current stack
    // segment) would do so" (SDM Vol.2A ENTER p.3-295; APM Vol.3 ENTER
    // p.183).  The push of RBP goes to the data page and only the final
    // RSP, 0xFFF8, is below the mapped memory. Compare the pushed bytes
    // to see whether the store survives the fault on this host.
    {
      TestCase tc = {"enter 0x1010,0 with the final RSP unmapped → #PF", cat,
                     {0xC8, 0x10, 0x10, 0x00},
                     {.rbp = 0xBBBBBBBBBBBBBBBB, .rsp = DATA_ADDR + 0x10}, FL_ALL};
      tc.expect_fault = true;
      tc.expected_vector = 14;
      tc.enable_paging = true;
      tests.push_back(std::move(tc));
    }
  }

  // The remaining templates cover one-byte and two-byte GPR opcodes that the
  // suite had never decoded.  A byte register input replaces only the low
  // byte (or AH's byte) of its register; the rest keeps the background.
  auto add_fault = [&](const std::string &name, std::vector<u8> code, ArchState init,
                       int vec) {
    TestCase tc;
    tc.name = name;
    tc.category = cat;
    tc.code = std::move(code);
    tc.initial = init;
    tc.expect_fault = true;
    tc.expected_vector = vec;
    tests.push_back(std::move(tc));
  };
  auto low_byte = [](u64 &reg, u8 val) { reg = (reg & ~0xFFULL) | val; };
  auto high_byte = [](u64 &reg, u8 val) { reg = (reg & ~0xFF00ULL) | (u64(val) << 8); };
  std::vector<u8> cc8(8, 0xCC);

  // =====================================================================
  // 80 /digit: Group 1 ALU r/m8, imm8 (81/83 were covered; 80 was not)
  // =====================================================================
  cat = "Baseline/ALU r/m8,imm8";
  {
    struct Op { const char *name; u8 digit; u64 mask; bool reads_cf; };
    static const Op ops[] = {
      {"add", 0, FL_ALL, false},   {"or",  1, FL_NO_AF, false},
      {"adc", 2, FL_ALL, true},    {"sbb", 3, FL_ALL, true},
      {"and", 4, FL_NO_AF, false}, {"sub", 5, FL_ALL, false},
      {"xor", 6, FL_NO_AF, false}, {"cmp", 7, FL_ALL, false},
    };
    static const u8 vals[] = {0x00, 0x01, 0x7F, 0x80, 0xFF, 0x55};
    static const u8 imms[] = {0x01, 0x7F, 0x80, 0xFF};
    for (const Op &op : ops) {
      for (u8 a : vals) {
        for (u8 imm : imms) {
          for (int cf = 0; cf <= (op.reads_cf ? 1 : 0); cf++) {
            std::string sfx = op.reads_cf ? std::format(" CF={}", cf) : "";
            u64 flags = op.reads_cf ? initial_flags(FL_CF, cf ? FL_CF : 0) : initial_flags();
            // BL (no REX)
            ArchState s;
            low_byte(s.rbx, a);
            s.rflags = flags;
            add(std::format("{} bl,{:#04x} bl={:#04x}{}", op.name, imm, a, sfx),
                {0x80, u8(0xC3 | (op.digit << 3)), imm}, s, op.mask);
          }
        }
        // AH (rm=4 without REX), SIL (rm=6 with REX), R8B (REX.B), and memory
        u64 cf0 = op.reads_cf ? initial_flags(FL_CF, 0) : initial_flags();
        u64 cf1 = op.reads_cf ? initial_flags(FL_CF, FL_CF) : initial_flags();
        ArchState h;
        high_byte(h.rax, a);
        h.rflags = cf0;
        add(std::format("{} ah,0x0f ah={:#04x}", op.name, a),
            {0x80, u8(0xC4 | (op.digit << 3)), 0x0F}, h, op.mask);
        ArchState r;
        low_byte(r.rsi, a);
        r.rflags = cf1;
        add(std::format("{} sil,0x81 sil={:#04x}", op.name, a),
            {0x40, 0x80, u8(0xC6 | (op.digit << 3)), 0x81}, r, op.mask);
        ArchState x;
        low_byte(x.r8, a);
        x.rflags = cf0;
        add(std::format("{} r8b,0xff r8b={:#04x}", op.name, a),
            {0x41, 0x80, u8(0xC0 | (op.digit << 3)), 0xFF}, x, op.mask);
        ArchState m;
        m.rdi = DATA_ADDR;
        m.rflags = cf1;
        std::vector<u8> data = cc8;
        data[0] = a;
        add_mem(std::format("{} byte [rdi],0x7f [rdi]={:#04x}", op.name, a),
                {0x80, u8(0x07 | (op.digit << 3)), 0x7F}, m, op.mask, data, 8);
      }
    }
  }

  // =====================================================================
  // 8C: MOV r/m16, Sreg.  A 32- or 64-bit register destination is
  // zero-extended (SDM MOV: "the two high-order bytes are filled with
  // zeros" on current processors; REX.W zero-extends to 64); a memory
  // destination is always 16 bits.  The guest runs with CS=0x08 and the flat
  // data segment 0x10 in every other segment register.
  // =====================================================================
  cat = "Baseline/MOV r/m,Sreg";
  {
    static const char *segs[] = {"es", "cs", "ss", "ds", "fs", "gs"};
    for (int sr = 0; sr < 6; sr++) {
      u8 rr = u8(0xC0 | (sr << 3));  // destination rax/eax/ax
      add(std::format("mov eax,{}", segs[sr]), {0x8C, rr}, ArchState{});
      add(std::format("mov rax,{} (REX.W)", segs[sr]), {0x48, 0x8C, rr}, ArchState{});
      add(std::format("mov ax,{} (66h)", segs[sr]), {0x66, 0x8C, rr}, ArchState{});
      add(std::format("mov r9d,{} (REX.B)", segs[sr]), {0x41, 0x8C, u8(0xC1 | (sr << 3))}, ArchState{});
      ArchState m;
      m.rdi = DATA_ADDR;
      add_mem(std::format("mov [rdi],{}", segs[sr]), {0x8C, u8(0x07 | (sr << 3))}, m, FL_ALL, cc8, 8);
      add_mem(std::format("mov [rdi],{} (REX.W: still 16 bits)", segs[sr]),
              {0x48, 0x8C, u8(0x07 | (sr << 3))}, m, FL_ALL, cc8, 8);
    }
    // reg field 6 and 7 name no segment register
    add_fault("mov eax,sreg6 (8C /6) #UD", {0x8C, 0xF0}, ArchState{}, 6);
    add_fault("mov eax,sreg7 (8C /7) #UD", {0x8C, 0xF8}, ArchState{}, 6);
  }

  // =====================================================================
  // 9B: FWAIT — no pending x87 exception, so no visible effect
  // =====================================================================
  cat = "Baseline/FWAIT";
  {
    add("fwait", {0x9B}, ArchState{});
    ArchState s;
    s.rdi = DATA_ADDR;
    // FLD1; FWAIT; FSTP m64 [rdi]
    add_mem("fld1; fwait; fstp [rdi]", {0xD9, 0xE8, 0x9B, 0xDD, 0x1F}, s, FL_ALL, cc8, 8);
  }

  // =====================================================================
  // A0-A3: MOV with a direct memory offset (moffs).  In 64-bit mode the
  // offset is 8 bytes; the 67h prefix shortens it to 4.  A segment override
  // applies its base (zero here).
  // =====================================================================
  cat = "Baseline/MOV moffs";
  {
    auto code = [](std::vector<u8> pre, u64 addr, int bytes) {
      for (int i = 0; i < bytes; i++) pre.push_back(u8(addr >> (8 * i)));
      return pre;
    };
    std::vector<u8> data = {0x78, 0x56, 0x34, 0x12, 0xEF, 0xCD, 0xAB, 0x90};
    // Loads: AL/AX merge into RAX, EAX and RAX replace it; RAX itself is
    // therefore an input only through the background.
    add_mem("mov al,[moffs64]", code({0xA0}, DATA_ADDR, 8), ArchState{}, FL_ALL, data, 0);
    add_mem("mov eax,[moffs64]", code({0xA1}, DATA_ADDR, 8), ArchState{}, FL_ALL, data, 0);
    add_mem("mov rax,[moffs64] (REX.W)", code({0x48, 0xA1}, DATA_ADDR, 8), ArchState{}, FL_ALL, data, 0);
    add_mem("mov ax,[moffs64] (66h)", code({0x66, 0xA1}, DATA_ADDR, 8), ArchState{}, FL_ALL, data, 0);
    add_mem("mov al,[moffs32] (67h)", code({0x67, 0xA0}, DATA_ADDR, 4), ArchState{}, FL_ALL, data, 0);
    add_mem("mov eax,[moffs32] (67h)", code({0x67, 0xA1}, DATA_ADDR, 4), ArchState{}, FL_ALL, data, 0);
    add_mem("mov rax,[moffs32] (67h REX.W)", code({0x67, 0x48, 0xA1}, DATA_ADDR, 4), ArchState{}, FL_ALL, data, 0);
    add_mem("mov al,fs:[moffs64]", code({0x64, 0xA0}, DATA_ADDR, 8), ArchState{}, FL_ALL, data, 0);
    add_mem("mov eax,[moffs64+4]", code({0xA1}, DATA_ADDR + 4, 8), ArchState{}, FL_ALL, data, 0);
    // Stores
    ArchState s;
    s.rax = 0x0123456789ABCDEF;
    add_mem("mov [moffs64],al", code({0xA2}, DATA_ADDR, 8), s, FL_ALL, cc8, 8);
    add_mem("mov [moffs64],eax", code({0xA3}, DATA_ADDR, 8), s, FL_ALL, cc8, 8);
    add_mem("mov [moffs64],rax (REX.W)", code({0x48, 0xA3}, DATA_ADDR, 8), s, FL_ALL, cc8, 8);
    add_mem("mov [moffs64],ax (66h)", code({0x66, 0xA3}, DATA_ADDR, 8), s, FL_ALL, cc8, 8);
    add_mem("mov [moffs32],al (67h)", code({0x67, 0xA2}, DATA_ADDR, 4), s, FL_ALL, cc8, 8);
    add_mem("mov [moffs32],eax (67h)", code({0x67, 0xA3}, DATA_ADDR, 4), s, FL_ALL, cc8, 8);
    add_mem("mov [moffs32],rax (67h REX.W)", code({0x67, 0x48, 0xA3}, DATA_ADDR, 4), s, FL_ALL, cc8, 8);
    add_mem("mov gs:[moffs64+2],ax", code({0x65, 0x66, 0xA3}, DATA_ADDR + 2, 8), s, FL_ALL, cc8, 8);
  }

  // =====================================================================
  // A8/A9: TEST AL,imm8 and TEST rAX,imm (AF undefined)
  // =====================================================================
  cat = "Baseline/TEST imm";
  {
    static const u8 vals8[] = {0x00, 0x0F, 0x80, 0xFF, 0x55};
    static const u8 imms8[] = {0x00, 0x0F, 0x80, 0xFF, 0xAA};
    for (u8 a : vals8) {
      for (u8 imm : imms8) {
        ArchState s;
        low_byte(s.rax, a);
        add(std::format("test al,{:#04x} al={:#04x}", imm, a), {0xA8, imm}, s, FL_NO_AF);
      }
    }
    static const u64 vals[] = {0, 0x80000000, 0xFFFFFFFF, 0x0123456789ABCDEF, 0x8000000000000000, 0xFFFFFFFF00000000};
    for (u64 a : vals) {
      ArchState s;
      s.rax = a;
      add(std::format("test eax,0x80000000 rax={:#x}", a), {0xA9, 0x00, 0x00, 0x00, 0x80}, s, FL_NO_AF);
      add(std::format("test eax,0x0000ffff rax={:#x}", a), {0xA9, 0xFF, 0xFF, 0x00, 0x00}, s, FL_NO_AF);
      add(std::format("test ax,0x8000 rax={:#x}", a), {0x66, 0xA9, 0x00, 0x80}, s, FL_NO_AF);
      add(std::format("test ax,0x00ff rax={:#x}", a), {0x66, 0xA9, 0xFF, 0x00}, s, FL_NO_AF);
      // imm32 sign-extended to 64 bits
      add(std::format("test rax,0xffffffff80000000 rax={:#x}", a), {0x48, 0xA9, 0x00, 0x00, 0x00, 0x80}, s, FL_NO_AF);
      add(std::format("test rax,0x7fffffff rax={:#x}", a), {0x48, 0xA9, 0xFF, 0xFF, 0xFF, 0x7F}, s, FL_NO_AF);
    }
  }

  // =====================================================================
  // C2 iw: RET imm16 — pop the return address, then add imm16 to RSP
  // =====================================================================
  cat = "Baseline/RET imm16";
  {
    // call +2 (to the RET); jmp +3 (over the RET, to the HLT); ret 8
    add("call; ret 8", {0xE8, 0x02, 0x00, 0x00, 0x00, 0xEB, 0x03, 0xC2, 0x08, 0x00}, ArchState{});
    // push the address of the appended HLT (CODE_ADDR + 8), then ret imm16
    for (u16 imm : {u16(0), u16(8), u16(16), u16(0x1000), u16(0xFFF8)}) {
      add(std::format("push hlt; ret {:#x}", imm),
          {0x68, 0x08, 0x00, 0x01, 0x00, 0xC2, u8(imm), u8(imm >> 8)}, ArchState{});
    }
  }

  // =====================================================================
  // C6 /0 ib: MOV r/m8, imm8
  // =====================================================================
  cat = "Baseline/MOV r/m8,imm8";
  {
    add("mov bl,0x5a", {0xC6, 0xC3, 0x5A}, ArchState{});
    add("mov ah,0xa5", {0xC6, 0xC4, 0xA5}, ArchState{});
    add("mov sil,0x80 (REX)", {0x40, 0xC6, 0xC6, 0x80}, ArchState{});
    add("mov r8b,0x7f (REX.B)", {0x41, 0xC6, 0xC0, 0x7F}, ArchState{});
    add("mov r15b,0x00 (REX.B)", {0x41, 0xC6, 0xC7, 0x00}, ArchState{});
    ArchState m;
    m.rdi = DATA_ADDR;
    add_mem("mov byte [rdi],0x5a", {0xC6, 0x07, 0x5A}, m, FL_ALL, cc8, 8);
    add_mem("mov byte [rdi+3],0xff", {0xC6, 0x47, 0x03, 0xFF}, m, FL_ALL, cc8, 8);
    add_fault("mov r/m8,imm8 with /1 (C6 /1) #UD", {0xC6, 0xC8, 0x00}, ArchState{}, 6);
    add_fault("mov r/m8,imm8 with /4 memory (C6 /4) #UD", {0xC6, 0x27, 0x00}, m, 6);
  }

  // =====================================================================
  // D0 /digit: Group 2 shift/rotate r/m8 by 1.  /6 is the SAL alias of SHL.
  // =====================================================================
  cat = "Baseline/Shift r/m8 by 1";
  {
    static const char *names[] = {"rol", "ror", "rcl", "rcr", "shl", "shr", "sal(/6)", "sar"};
    static const u8 vals[] = {0x00, 0x01, 0x7F, 0x80, 0xFF, 0x55, 0xC3};
    for (int d = 0; d < 8; d++) {
      bool reads_cf = d == 2 || d == 3;
      u64 mask = shift_flags_mask(d, 8, 1);
      for (u8 a : vals) {
        for (int cf = 0; cf <= (reads_cf ? 1 : 0); cf++) {
          std::string sfx = reads_cf ? std::format(" CF={}", cf) : "";
          u64 flags = reads_cf ? initial_flags(FL_CF, cf ? FL_CF : 0) : initial_flags();
          ArchState s;
          low_byte(s.rbx, a);
          s.rflags = flags;
          add(std::format("{} bl,1 bl={:#04x}{}", names[d], a, sfx),
              {0xD0, u8(0xC3 | (d << 3))}, s, mask);
          ArchState m;
          m.rdi = DATA_ADDR;
          m.rflags = flags;
          std::vector<u8> data = cc8;
          data[0] = a;
          add_mem(std::format("{} byte [rdi],1 [rdi]={:#04x}{}", names[d], a, sfx),
                  {0xD0, u8(0x07 | (d << 3))}, m, mask, data, 8);
        }
      }
      ArchState h;
      high_byte(h.rcx, 0x81);
      h.rflags = initial_flags(FL_CF, FL_CF);
      add(std::format("{} ch,1 ch=0x81 CF=1", names[d]), {0xD0, u8(0xC5 | (d << 3))}, h, mask);
      ArchState r;
      low_byte(r.r10, 0x81);
      r.rflags = initial_flags(FL_CF, 0);
      add(std::format("{} r10b,1 r10b=0x81 CF=0", names[d]), {0x41, 0xD0, u8(0xC2 | (d << 3))}, r, mask);
    }
  }

  // =====================================================================
  // E3 cb: JRCXZ, and JECXZ with the 67h address-size prefix.  The fall
  // through path increments AL so a wrong decision is visible.
  // =====================================================================
  cat = "Baseline/JRCXZ";
  {
    static const u64 counts[] = {0, 1, 0x100000000ULL, 0xFFFFFFFF00000000ULL, 0xFFFFFFFFFFFFFFFFULL};
    for (u64 c : counts) {
      ArchState s;
      s.rcx = c;
      low_byte(s.rax, 0x7F);
      add(std::format("jrcxz +2; inc al rcx={:#x}", c), {0xE3, 0x02, 0xFE, 0xC0}, s);
      add(std::format("jecxz +2 (67h); inc al rcx={:#x}", c), {0x67, 0xE3, 0x02, 0xFE, 0xC0}, s);
    }
  }

  // =====================================================================
  // 0F B0: CMPXCHG r/m8, r8 (the wider forms were covered)
  // =====================================================================
  cat = "Baseline/CMPXCHG r/m8";
  {
    for (bool equal : {true, false}) {
      const char *sfx = equal ? "equal" : "unequal";
      u8 dest = equal ? 0x42 : 0x99;
      // cmpxchg bl,cl: AL compared with BL, CL is the replacement
      ArchState s;
      low_byte(s.rax, 0x42);
      low_byte(s.rbx, dest);
      low_byte(s.rcx, 0x77);
      add(std::format("cmpxchg bl,cl {}", sfx), {0x0F, 0xB0, 0xCB}, s);
      // cmpxchg ch,dh (high-byte registers)
      ArchState h;
      low_byte(h.rax, 0x42);
      high_byte(h.rcx, dest);
      high_byte(h.rdx, 0x77);
      add(std::format("cmpxchg ch,dh {}", sfx), {0x0F, 0xB0, 0xF5}, h);
      // cmpxchg r8b,r9b
      ArchState r;
      low_byte(r.rax, 0x42);
      low_byte(r.r8, dest);
      low_byte(r.r9, 0x77);
      add(std::format("cmpxchg r8b,r9b {}", sfx), {0x45, 0x0F, 0xB0, 0xC8}, r);
      // cmpxchg [rdi],cl and its LOCK form
      ArchState m;
      low_byte(m.rax, 0x42);
      low_byte(m.rcx, 0x77);
      m.rdi = DATA_ADDR;
      std::vector<u8> data = cc8;
      data[0] = dest;
      add_mem(std::format("cmpxchg byte [rdi],cl {}", sfx), {0x0F, 0xB0, 0x0F}, m, FL_ALL, data, 8);
      add_mem(std::format("lock cmpxchg byte [rdi],cl {}", sfx), {0xF0, 0x0F, 0xB0, 0x0F}, m, FL_ALL, data, 8);
    }
    ArchState a;
    low_byte(a.rax, 0x42);
    low_byte(a.rcx, 0x77);
    add_fault("lock cmpxchg bl,cl (register) #UD", {0xF0, 0x0F, 0xB0, 0xCB}, a, 6);
    // The accumulator as the destination always compares equal, so the
    // destination takes the source and the accumulator is not rewritten
    // with its old value (SDM Vol.2A CMPXCHG, Operation).
    add("cmpxchg al,cl (accumulator is the destination)", {0x0F, 0xB0, 0xC8}, a);
    for (bool equal : {false, true}) {
      a.rax = equal ? 0xFEDCBA9876544242ULL : 0xFEDCBA9876545542ULL;
      add(std::format("cmpxchg ah,cl (shares AX, {})", equal ? "equal" : "unequal"),
          {0x0F, 0xB0, 0xCC}, a);
    }
    ArchState w;
    w.rax = 0xFEDCBA9800000042ULL;
    w.rcx = 0x0000000077777777;
    add("cmpxchg eax,ecx (accumulator is the destination)", {0x0F, 0xB1, 0xC8}, w);
    add("cmpxchg rax,rcx (accumulator is the destination)", {0x48, 0x0F, 0xB1, 0xC8}, w);
    add("cmpxchg ax,cx (accumulator is the destination)", {0x66, 0x0F, 0xB1, 0xC8}, w);
  }

  // =====================================================================
  // 0F C0: XADD r/m8, r8
  // =====================================================================
  cat = "Baseline/XADD r/m8";
  {
    static const u8 pairs[][2] = {{0x01, 0x02}, {0x7F, 0x01}, {0xFF, 0x01}, {0x80, 0x80}, {0x00, 0x00}, {0x55, 0xAA}};
    for (auto &p : pairs) {
      ArchState s;
      low_byte(s.rbx, p[0]);
      low_byte(s.rcx, p[1]);
      add(std::format("xadd bl,cl bl={:#04x} cl={:#04x}", p[0], p[1]), {0x0F, 0xC0, 0xCB}, s);
      ArchState h;
      high_byte(h.rcx, p[0]);
      high_byte(h.rdx, p[1]);
      add(std::format("xadd ch,dh ch={:#04x} dh={:#04x}", p[0], p[1]), {0x0F, 0xC0, 0xF5}, h);
      ArchState r;
      low_byte(r.r8, p[0]);
      low_byte(r.r9, p[1]);
      add(std::format("xadd r8b,r9b r8b={:#04x} r9b={:#04x}", p[0], p[1]), {0x45, 0x0F, 0xC0, 0xC8}, r);
      ArchState m;
      low_byte(m.rcx, p[1]);
      m.rdi = DATA_ADDR;
      std::vector<u8> data = cc8;
      data[0] = p[0];
      add_mem(std::format("xadd byte [rdi],cl [rdi]={:#04x} cl={:#04x}", p[0], p[1]), {0x0F, 0xC0, 0x0F}, m, FL_ALL, data, 8);
      add_mem(std::format("lock xadd byte [rdi],cl [rdi]={:#04x} cl={:#04x}", p[0], p[1]), {0xF0, 0x0F, 0xC0, 0x0F}, m, FL_ALL, data, 8);
    }
    // same register for both operands: DEST := DEST + DEST wins over SRC := DEST
    ArchState a;
    low_byte(a.rax, 0x81);
    add("xadd al,al al=0x81", {0x0F, 0xC0, 0xC0}, a);
    add_fault("lock xadd bl,cl (register) #UD", {0xF0, 0x0F, 0xC0, 0xCB}, a, 6);
  }

  // =====================================================================
  // Opcodes that are invalid in 64-bit mode (their compatibility-mode
  // behavior is in kvm-tests-compat.cpp)
  // =====================================================================
  cat = "Baseline/Invalid in 64-bit mode";
  {
    struct { const char *name; std::vector<u8> code; } ud[] = {
      {"push es", {0x06}}, {"pop es", {0x07}}, {"push cs", {0x0E}},
      {"push ss", {0x16}}, {"pop ss", {0x17}}, {"push ds", {0x1E}}, {"pop ds", {0x1F}},
      {"pusha", {0x60}}, {"popa", {0x61}},
      {"call far ptr16:32", {0x9A, 0x07, 0x00, 0x01, 0x00, 0x48, 0x00}},
      {"into", {0xCE}}, {"salc", {0xD6}},
      {"jmp far ptr16:32", {0xEA, 0x07, 0x00, 0x01, 0x00, 0x48, 0x00}},
    };
    for (auto &u : ud)
      add_fault(std::format("{} #UD in 64-bit mode", u.name), u.code, ArchState{}, 6);
  }
}
