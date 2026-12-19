#include "kvm-harness.h"

// SDM Vol. 2A Table 3-2. A register offset selects a whole word,
// dword or qword in the string before selecting a bit in that unit.
static void add_bit_string_tests(std::vector<TestCase> &tests) {
  struct Op { const char *name; u8 opcode; u8 digit; };
  constexpr Op ops[] = {{"bt", 0xA3, 4}, {"btc", 0xBB, 7}, {"btr", 0xB3, 6}, {"bts", 0xAB, 5}};

  for (auto op : ops) {
    for (bool compat : {false, true}) {
      auto add = [&](std::string suffix, std::vector<u8> code, ArchState input,
                     int fault = -1, std::vector<u8> data = {}) {
        tests.push_back({.name = std::format("{} {} {}", compat ? 32 : 64, op.name, suffix),
                         .category = "BT addressing", .code = std::move(code), .initial = input,
                         .flags_mask = fault < 0 ? FL_CF_ZF : FL_ALL, .init_data = std::move(data),
                         .expect_fault = fault >= 0, .expected_vector = fault,
                         .compat_mode = compat, .enable_paging = true});
      };
      for (int bits : {16, 32, 64}) {
        if (compat && bits == 64) continue;
        std::vector<u8> prefix;
        if (bits == 16) prefix.push_back(0x66);
        if (bits == 64) prefix.push_back(0x48);

        int n = bits / 8;
        auto label = std::format("{}-bit ", bits);
        constexpr u64 value = 0xA512346789AB8100;
        for (bool imm : {false, true}) {
          auto form = label + (imm ? "imm8" : "index");
          // F8h selects bit 8, 24 or 56. In particular BT m16, F8h
          // reads bit 8 despite the three-bit description on SDM p. 3-112.
          auto encode = [&](u8 rm, int index = 0xF8) {
            auto code = prefix;
            code.insert(code.end(), {0x0F, u8(imm ? 0xBA : op.opcode),
                                     u8(rm | ((imm ? op.digit : 1) << 3))});
            if (imm) code.push_back(index);
            return code;
          };
          ArchState reg = {.rax = value};
          if (!imm) reg.rcx = 0xF8;
          add(form + " register", encode(0xC0), reg);

          std::vector<u8> data(3 * n);
          data[n - 1] = 0x80;
          data[n + 1] = 1;
          ArchState mem = {.rdi = DATA_ADDR + u64(n)};
          if (!imm) mem.rcx = 8;
          add(form + " memory", encode(7), mem, -1, data);

          // Even bit 0 requires the whole operand to fit. Faults compare
          // every flag, the page fault access type and the fault address.
          ArchState page = {.rdi = GUEST_MEM_SIZE - n};
          if (!imm) page.rcx = 0;
          add(form + " page end", encode(7, 0), page);
          ++page.rdi;
          add(form + " crosses page", encode(7, 0), page, 14);

          auto locked = encode(0xC0);
          locked.insert(locked.begin(), 0xF0);
          add(form + " lock register", locked, {}, 6);
          locked = encode(7);
          locked.insert(locked.begin(), 0xF0);
          if (op.digit == 4)
            add(form + " lock BT before paging", locked, {.rdi = GUEST_MEM_SIZE}, 6);
          else
            add(form + " lock memory", locked, mem, -1, data);

          if (!imm) {
            // Bit -1 lies in the preceding unit and -width-1 in
            // the unit before that. Only the latter has its MSB set.
            for (int i : {-1, -bits - 1})
              add(form + std::format(" memory {}", i), encode(7),
                  {.rcx = u64(i), .rdi = DATA_ADDR + 2 * u64(n)}, -1, data);
            add(form + " aliased registers", encode(0xC1), {.rcx = value | 1});
          }
        }

        // Crossing either end of the address space wraps before the
        // segment check. Check CR2 even where both addresses fault.
        for (bool override_size : {false, true}) {
          int addr = (compat ? 32 : 64) / (override_size ? 2 : 1);
          auto code = prefix;
          if (override_size) code.insert(code.begin(), 0x67);
          // [DI] uses r/m=5, [EDI] and [RDI] use r/m=7. Index in (E)CX or RCX.
          code.insert(code.end(), {0x0F, op.opcode, u8(addr == 16 ? 0x0D : 0x0F)});
          u64 mask = ~u64(0) >> (64 - addr);
          auto where = std::format("m{} addr{}", bits, addr);
          add(where + " previous", code, {.rcx = u64(-bits), .rdi = 0}, 14);
          add(where + " next", code, {.rcx = u64(bits), .rdi = mask - bits / 8 + 1}, 14);
        }
      }
      if (!compat) {
        // EIP + disp32 gives FFFFFFFCh. Adding ECX / 8 gives zero.
        std::vector<u8> code = {0x67, 0x0F, op.opcode, 0x0D};
        u32 disp = 0xFFFFFFFC - (CODE_ADDR + 8);
        for (int i = 0; i < 4; ++i) code.push_back(disp >> (8 * i));
        add("m32 [eip+disp32] next", code, {.rcx = 32}, 14);
        // REX.R selects the register offset, REX.B the bit base.
        add("r9,r10", {0x4D, 0x0F, op.opcode, 0xD1}, {.r9 = 1ULL << 40, .r10 = 104});
        add("r9,imm8", {0x49, 0x0F, 0xBA, u8(0xC1 | (op.digit << 3)), 104},
            {.r9 = 1ULL << 40});
        // The signed 64-bit index moves a canonical base outside
        // the canonical range. RBP selects SS and RDI selects DS.
        add("noncanonical DS", {0x48, 0x0F, op.opcode, 0x0F},
            {.rcx = 1ULL << 63, .rdi = DATA_ADDR}, 13);
        add("noncanonical SS", {0x48, 0x0F, op.opcode, 0x4D, 0},
            {.rcx = 1ULL << 63, .rbp = DATA_ADDR}, 12);
      } else {
        // A read-only data segment permits BT. The other three
        // instructions need write permission before checking paging.
        add("read-only DS", {0x8E, 0xD8, 0x0F, op.opcode, 0x0F},
            {.rax = 0x38, .rcx = 32, .rdi = GUEST_MEM_SIZE - 4},
            op.digit == 4 ? 14 : 13);
      }
    }
  }

  for (u8 digit = 0; digit < 4; ++digit) {
    tests.push_back({.name = std::format("reserved 0F BA /{}", digit),
                     .category = "BT addressing", .code = {0x0F, 0xBA, u8(digit << 3 | 7), 0},
                     .initial = {.rdi = GUEST_MEM_SIZE}, .expect_fault = true,
                     .expected_vector = 6, .enable_paging = true});
  }
}

// A taken 16-bit near branch truncates the target to the unmapped low
// 64 KiB. Distinguish that fetch fault from a fault on the branch itself.
// In wider forms a taken branch skips MOV AL,5Ah without touching flags.
static void add_jump_tests(std::vector<TestCase> &tests) {
  using Bytes = std::vector<u8>;
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, Bytes code, int fault = -1, ArchState state = {}, Bytes data = {}) {
      tests.push_back({.name = (compat ? "compat " : "long ") + name, .category = "Jump forms",
                       .code = std::move(code), .initial = state, .init_data = std::move(data),
                       .expect_fault = fault >= 0, .expected_vector = fault,
                       .compat_mode = compat, .enable_paging = true});
    };
    for (Bytes prefix : {Bytes{}, Bytes{0x66}, Bytes{0x66,0x48}}) {
      if (compat && prefix.size() == 2) continue;
      bool word = prefix.size() == 1 && (compat || amd_host());
      int n = word ? 2 : compat ? 4 : 8;
      std::string tag = prefix.empty() ? "" : prefix.size() == 1 ? "66 " : "66 48 ";
      for (u8 cc = 0; cc < 16; ++cc) {
        // Exercise all assignments to exactly the flags this cc reads.
        u64 mask = condition_flags_mask(cc);
        for (u64 f = mask;; f = (f - 1) & mask) {
          bool cf = f & FL_CF, zf = f & FL_ZF, sf = f & FL_SF, of = f & FL_OF;
          bool even[] = {of, cf, zf, cf || zf, sf, bool(f & FL_PF), sf != of, zf || sf != of};
          bool taken = even[cc / 2] != bool(cc & 1);
          for (bool near : {false, true}) {
            Bytes code = prefix;
            if (near) code.push_back(0x0F);
            code.push_back((near ? 0x80 : 0x70) + cc);
            code.push_back(2);
            if (near) code.resize(code.size() + (word ? 1 : 3));
            code.insert(code.end(), {0xB0,0x5A});
            add(tag + std::format("jcc {:x} {} flags={:x}", cc, near ? "near" : "short", f),
                code, word && taken ? 14 : -1, {.rflags = initial_flags(mask, f)});
          }
          if (f == 0) break;
        }
      }
      for (bool a67 : {false, true}) {
        int address = compat ? (a67 ? 16 : 32) : (a67 ? 32 : 64);
        for (u64 count : {0ULL, 1ULL, 1ULL << 16, 1ULL << 32}) {
          Bytes code = prefix;
          if (a67) code.insert(code.begin(), 0x67);
          code.insert(code.end(), {0xE3, 2, 0xB0, 0x5A});
          bool zero = (count & (~0ULL >> (64 - address))) == 0;
          add(tag + std::format("e3 a{} count={:x}", address, count), code,
              word && zero ? 14 : -1, {.rcx = count});
        }
      }
      for (u8 op : {0xEB, 0xE9}) {
        Bytes code = prefix;
        code.insert(code.end(), {op, 2});
        if (op == 0xE9) code.resize(code.size() + (word ? 1 : 3));
        code.insert(code.end(), {0xB0,0x5A});
        add(tag + std::format("jmp {:x}", op), code, word ? 14 : -1);
      }
      for (bool mem : {false, true}) {
        Bytes code = prefix;
        code.insert(code.end(), {0xFF, u8(mem ? 0x27 : 0xE0), 0xB0, 0x5A});
        u64 dest = CODE_ADDR + code.size();
        Bytes data(n);
        memcpy(data.data(), &dest, n);
        ArchState s{};
        if (mem) s.rdi = DATA_ADDR;
        else s.rax = dest;
        add(tag + (mem ? "jmp [di]" : "jmp ax"), code, word ? 14 : -1, s, data);
        if (mem)
          add(tag + "jmp target crosses page", code, 14, {.rdi = GUEST_MEM_SIZE - n + 1});
      }
    }
    // FF /5 has its own operand-size rules. With REX.W Intel reads
    // m16:64, while AMD reads m16:32 as for the far CALL form.
    for (u8 prefix : {0, 0x66, 0x48}) {
      if (compat && prefix == 0x48) continue;
      int n = prefix == 0x66 ? 2 : prefix == 0x48 && !amd_host() ? 8 : 4;
      for (bool imm : {false, true}) {
        Bytes code, data(n + 2);
        if (prefix) code.push_back(prefix);
        if (imm) code.push_back(0xEA);
        else code.insert(code.end(), {0xFF, 0x2F});
        u64 dest = CODE_ADDR + code.size() + (imm ? n + 2 : 0) + 2;
        memcpy(data.data(), &dest, n);
        data[n] = compat ? 0x48 : 8;
        if (imm) code.insert(code.end(), data.begin(), data.end());
        code.insert(code.end(), {0xB0, 0x5A});
        std::string name = std::format("jmp far {:x} {}", prefix, imm ? "imm" : "mem");
        add(name, code, imm && !compat ? 6 : n == 2 ? 14 : -1, {.rdi = DATA_ADDR}, data);
        if (imm) continue;
        add(name + " crosses page", code, 14, {.rdi = GUEST_MEM_SIZE - n - 1});
        data[n] = 0;
        add(name + " null", code, 13, {.rdi = DATA_ADDR}, data);
        if (n == 8) {
          data[n] = 0x48;
          data[7] = 0x40;
          add(name + " non-canonical to compat", code, -1, {.rdi = DATA_ADDR}, data);
        }
      }
    }
    // The negative displacement crosses zero. A truncated 32-bit
    // sum would fault at a different address in 64-bit mode.
    add("je rel32 across zero", {0x0F,0x84,0,0,0,0x80}, 14,
        {.rflags = initial_flags(FL_ZF, FL_ZF)});
    add("jmp far register", {0xFF,0xE8}, 6);
    add("lock jcc short", {0xF0,0x74,0}, 6);
    add("lock jcc near", {0xF0,0x0F,0x84,0,0,0,0}, 6);
    add("lock e3", {0xF0,0xE3,0}, 6);
    add("lock jmp short", {0xF0,0xEB,0}, 6);
    add("lock jmp near", {0xF0,0xE9,0,0,0,0}, 6);
    add("lock jmp indirect", {0xF0,0xFF,0x27}, 6, {.rdi = GUEST_MEM_SIZE});
    add("lock jmp far", {0xF0,0xFF,0x2F}, 6, {.rdi = GUEST_MEM_SIZE});
  }
}

// Use the actual guest IDT and its handler to compare the saved frame.
static void add_interrupt_tests(std::vector<TestCase> &tests) {
  using Bytes = std::vector<u8>;
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, Bytes code, int fault, ArchState s = {}, Bytes data = {}) {
      tests.push_back({.name = (compat ? "compat " : "long ") + name, .category = "Interrupt transfers",
                       .code = code, .initial = s, .init_data = data, .expect_fault = fault >= 0,
                       .expected_vector = fault, .compat_mode = compat, .enable_paging = true,
                       .system_mode = true});
    };
    // A20 must be enabled when the harness switches to system mode.
    // Check the last page against KVM even after exception delivery.
    add("int3 after high store", {0xc6, 0x07, 0x5a, 0xcc}, 3, {.rdi = GUEST_MEM_SIZE - 1});
    add("int3", {0xcc}, 3);
    add("int 3", {0xcd, 3}, 3);
    add("int1", {0xf1}, 1);
    add("int 1", {0xcd, 1}, 1);
    add("into OF=0", {0xce}, compat ? -1 : 6, {.rflags = initial_flags(FL_OF, 0)});
    add("into OF=1", {0xce}, compat ? 4 : 6, {.rflags = initial_flags(FL_OF, FL_OF)});
    for (u8 op : {0xcc, 0xcd, 0xce, 0xcf, 0xf1})
      add(std::format("lock {:x}", op), {0xf0, op, 3}, 6);

    add("int past IDT", {0xcd, 0x80}, 13);
    // Leave the last byte of IDT[31] outside an otherwise valid table.
    add("int 31 past IDTR limit", {0x0f,0x01,0x1f, 0xcd,31}, 13, {.rdi = DATA_ADDR},
        {0xfe,1, 0,0x90,1,0,0,0,0,0});
    // Change a single field in IDT[3]. Its handler and each handler
    // for the resulting fault use the common IST stack.
    auto gate = [&](std::string name, u8 field, u8 value, int fault) {
      add("int3 " + name, {0xc6, 0x47, field, value, 0xcc}, fault,
          {.rdi = IDT_ADDR + 3 * 16});
    };
    gate("absent gate", 5, 0x0e, 11);
    gate("invalid gate", 5, 0x86, 13);
    gate("S=1", 5, 0x9e, 13);
    gate("reserved low byte", 12, 1, 3);
    // The entire high dword is ignored (APM Vol.2 Figure 4-24).
    gate("reserved upper byte", 13, 1, 3);
    add("int1 absent gate", {0xc6, 0x47, 5, 0x0e, 0xf1}, 11, {.rdi = IDT_ADDR + 16});
    add("int 0 invalid gate", {0xc6, 0x47, 5, 0x86, 0xcd, 0}, 13, {.rdi = IDT_ADDR});
    gate("CS null", 2, 0, 13);
    gate("CS data", 2, 0x10, 13);
    gate("CS compat", 2, 0x48, 13);
    gate("CS user", 2, 0x53, 13);
    gate("CS outside GDT", 2, 0x60, 13);
    gate("CS high index", 3, 1, 13);  // 0108h, preserve the high byte in #GP
    gate("non-canonical RIP", 11, 0x40, 13);

    // End the frame inside the padded SS slot. Its high bytes cross
    // the page boundary even when the selector itself is mapped.
    if (!compat) for (int slot : {4, 8}) for (int bytes : {1, 2, 3, 4, 7, 8}) {
      if (bytes > slot) continue;
      Bytes code;
      auto store = [&](int offset, unsigned value, bool word) {
        if (word) code.push_back(0x66);
        else if (slot == 8) code.push_back(0x48);
        code.insert(code.end(), {0xc7, 0x44, 0x24, u8(offset), u8(value), u8(value >> 8)});
        if (!word) code.insert(code.end(), {u8(value >> 16), u8(value >> 24)});
      };
      store(0, CODE_ADDR + 64, false);
      store(slot, 8, false);
      store(2 * slot, 2, false);
      store(3 * slot, STACK_TOP, false);
      if (bytes >= 2) store(4 * slot, 0x10, true);
      if (slot == 8) code.push_back(0x48);
      code.push_back(0xcf);
      code.resize(65, 0xf4);
      add(std::format("iret{} last {} SS bytes", 8 * slot, bytes), code,
          bytes < (amd_host() ? slot : 2) ? 14 : -1, {.rsp = GUEST_MEM_SIZE - 4 * slot - bytes});
    }

    // The slot width follows the operand size. A return that starts
    // in 64-bit mode also pops SP and SS at the same privilege.
    for (int width : {16, 32, 64}) {
      if (width == 64 && compat) continue;
      auto iret = [&](std::string test, u16 cs, u16 ss, int fault, u64 ip = CODE_ADDR + 16, u32 flags = 0x8d7,
                      u64 desc = 0) {
        Bytes frame, code;
        if (desc)
          code = {0x89, 0x07, 0x89, 0x57, 4};
        for (u64 value : {ip, u64(cs), u64(flags), u64(STACK_TOP - 0x120), u64(ss)})
          for (int i = 0; i < width; i += 8)
            frame.push_back(value >> i);
        if (width != 32) code.push_back(width == 16 ? 0x66 : 0x48);
        code.push_back(0xcf);
        code.resize(16, 0xf4);
        code.insert(code.end(), {0x8c, 0xd0, 0xf4}); // mov eax,ss

        add(std::format("iret{} {}", width, test), code, fault,
            {.rax = u32(desc), .rdx = desc >> 32, .rdi = GDT_ADDR + 0x38, .rsp = DATA_ADDR}, frame);
      };
      int ok = width == 16 ? 14 : -1; // low target is unmapped
      // In IA-32e mode NT in the running flags faults before any pop.
      // Use an unmapped frame to distinguish #GP(0) from #PF.
      Bytes op;
      if (width != 32) op.push_back(width == 16 ? 0x66 : 0x48);
      op.push_back(0xcf);
      add(std::format("iret{} NT and unmapped stack", width), op, 13,
          {.rsp = GUEST_MEM_SIZE, .rflags = 0x4002});
      add(std::format("iret{} unmapped stack", width), op, 14,
          {.rsp = GUEST_MEM_SIZE, .rflags = 2});
      iret("restore NT", 8, 0x10, ok, CODE_ADDR + 16, 0x4002);
      // Map only IP, CS and FLAGS. A stack switch always reads SS:SP
      // for a valid user CS. With a data selector Intel checks CS first.
      for (u8 cs : {0x53, 0x13}) {
        int slot = width / 8;
        Bytes code;
        for (int i = 0; i < 3; ++i) {
          if (width != 32) code.push_back(op[0]);
          u32 val = i == 0 ? CODE_ADDR + 64 : i == 1 ? cs : 2;
          code.insert(code.end(), {0xc7, 0x44, 0x24, u8(i * slot), u8(val), u8(val >> 8)});
          if (width != 16) code.insert(code.end(), {u8(val >> 16), u8(val >> 24)});
        }
        code.insert(code.end(), op.begin(), op.end());
        add(std::format("iret{} CS={:x} missing SS:SP", width, cs), code,
            cs == 0x53 || amd_host() ? 14 : 13, {.rsp = GUEST_MEM_SIZE - 3 * slot});
      }
      for (u16 cs : {8, 0x48})
        iret(std::format("CS={:#x}", cs), cs, 0x10, ok);
      for (u16 cs : {0, 3, 0x10, 0x18, 0x50, 0x60, 0x0b})
        iret(std::format("invalid CS={:#x}", cs), cs, 0x10, 13);
      iret("absent CS", 0x38, 0x10, 11, CODE_ADDR + 16, 2, 0x00cf1b000000ffff);
      iret("invalid CS.D=L=1", 0x38, 0x10, 13, CODE_ADDR + 16, 2, 0x00ef9b000000ffff);
      iret("IP beyond CS", 0x38, 0x10, 13, CODE_ADDR + 16, 2, 0x00409b000000000f);
      if (!compat) {
        iret("SS null", 8, 0, ok);
        iret("compat SS null", 0x48, 0, 13);
        iret("user SS null", 0x53, 0, 13);
        for (u16 ss : {1, 2, 3})
          iret(std::format("SS null RPL={}", ss), 8, ss, amd_host() ? ok : 13);
        for (u16 ss : {8, 0x13, 0x18, 0x38, 0x58, 0x60})
          iret(std::format("invalid SS={:#x}", ss), 8, ss, 13);
        iret("absent SS", 8, 0x38, 12, CODE_ADDR + 16, 2, 0x00cf13000000ffff);
      }
      if (width >= 32)
        iret("VM flag", 8, 0x10, ok, CODE_ADDR + 16, 0x20002);
      if (width == 64) {
        iret("non-canonical RIP", 8, 0x10, 13, 0x4000000000010010);
        iret("non-canonical compat RIP", 0x48, 0x10, amd_host() ? 13 : ok, 0x4000000000010010);
        iret("high compat RIP", 0x48, 0x10, amd_host() ? 13 : ok, 0x100010010);
        iret("negative compat RIP", 0x48, 0x10, amd_host() ? 13 : ok, 0xffffffff00010010);
      }
    }
  }
}

// A CALL saves the address after the whole instruction. When the target
// is unmapped the fetch faults there, after the return address is saved.
static void add_call_tests(std::vector<TestCase> &tests) {
  using Bytes = std::vector<u8>;
  auto check = [&](bool compat, std::string name, Bytes code, ArchState input = {},
                   int fault = -1, Bytes data = {}) {
    tests.push_back({.name = (compat ? "compat " : "long ") + name, .category = "CALL transfers",
                     .code = std::move(code), .initial = input, .init_data = std::move(data),
                     .expect_fault = fault >= 0, .expected_vector = fault,
                     .compat_mode = compat, .enable_paging = true});
  };

  for (bool compat : {true, false}) {
    check(compat, "call rel32", {0xE8, 0, 0, 0, 0});
    check(compat, "call register", {0xFF, 0xD0}, {.rax = CODE_ADDR + 2});
    check(compat, "call [rDI]", {0xFF, 0x17}, {.rdi = DATA_ADDR}, -1, {2, 0, 1, 0});
    check(compat, "call [rSP] before push", {0x68, 8, 0, 1, 0, 0xFF, 0x14, 0x24});
    check(compat, "call [unmapped] before push", {0xFF, 0x17},
          {.rdi = GUEST_MEM_SIZE, .rsp = 8}, 14);
    check(compat, "call far [unmapped]", {0xFF, 0x1F}, {.rdi = GUEST_MEM_SIZE}, 14);
    check(compat, "call far with mod=11", {0xFF, 0xD8}, {}, 6);
    check(compat, "lock call rel32", {0xF0, 0xE8, 0, 0, 0, 0}, {}, 6);
    check(compat, "lock call [rDI]", {0xF0, 0xFF, 0x17}, {}, 6);
    check(compat, "lock call far [rDI]", {0xF0, 0xFF, 0x1F}, {}, 6);
    for (u8 cs : {8, 0x48})
      check(compat, std::format("call m16:32 to {:#x}", cs), {0xFF, 0x1F},
            {.rdi = DATA_ADDR}, -1, {2, 0, 1, 0, cs, 0});

    // In 64-bit mode Intel ignores 66 on near branches. AMD uses a
    // 16-bit target, which is below the first mapped page.
    int fault = compat || amd_host() ? 14 : -1;
    check(compat, "66 call register", {0x66, 0xFF, 0xD0}, {.rax = CODE_ADDR + 3}, fault);
    check(compat, "66 call [rDI]", {0x66, 0xFF, 0x17}, {.rdi = DATA_ADDR}, fault, {3, 0, 1, 0});
    check(compat, "66 call rel", {0x66, 0xE8, 0, 0, 0, 0}, {}, fault);
    check(compat, "call m16:16", {0x66, 0xFF, 0x1F}, {.rdi = DATA_ADDR}, 14, {3, 0, 8, 0});
  }
  check(false, "66 rex.w call register", {0x66, 0x48, 0xFF, 0xD0}, {.rax = CODE_ADDR + 4});
  check(true, "call ptr16:16", {0x66, 0x9A, 6, 0, 0x48, 0}, {}, 14);
  check(true, "lock call ptr16:32", {0xF0, 0x9A, 8, 0, 1, 0, 0x48, 0}, {}, 6);
  check(false, "call ptr16:32", {0x9A, 7, 0, 1, 0, 0x48, 0}, {}, 6);
  check(false, "rex.w call far [rdi]", {0x48, 0xFF, 0x1F}, {.rdi = DATA_ADDR},
        -1, amd_host() ? Bytes{3, 0, 1, 0, 8, 0} : Bytes{3, 0, 1, 0, 0, 0, 0, 0, 8, 0});
  check(false, "rex.w call far into compat", {0x48, 0xFF, 0x1F}, {.rdi = DATA_ADDR},
        -1, {3, 0, 1, 0, 0x48, 0, 0, 0, 0x48, 0});

  // A 64-bit gate occupies two GDT entries even in compatibility mode.
  // Write it with dword MOVs so both callers install the same descriptor.
  for (bool compat : {false, true}) for (bool call : {false, true}) {
    auto gate = [&](std::string name, u16 target, int fault, u8 attr = 0xec,
                    u64 upper = 0, u16 sel = 0x28, u8 low = 0, bool short_op = false,
                    bool touch_stack = false) {
      u64 dest = CODE_ADDR + 0x40;
      u64 entry = (dest & 0xffff) | (u64(target) << 16) | (u64(low) << 32) |
                  (u64(attr) << 40) | ((dest >> 16) << 48);
      Bytes code;
      for (u64 q : {entry, upper}) {
        for (int i : {0, 32}) {
          u8 disp = code.size() / 7 * 4;
          code.insert(code.end(), {0xc7, 0x47, disp, u8(q >> i), u8(q >> (i + 8)),
                                   u8(q >> (i + 16)), u8(q >> (i + 24))});
        }
      }
      // Dirty both slots before entry to rule out a first access
      // during the gate transfer. The handler runs on a separate IST.
      if (touch_stack) {
        for (u8 disp : {0xf0, 0xf8})
          code.insert(code.end(), {0xc7, 0x44, 0x24, disp, 0x55, 0x55, 0x55, 0x55});
      }
      if (short_op) code.push_back(0x66);
      code.insert(code.end(), {0xff, u8(call ? 0x1e : 0x2e)}); // far [rSI]
      code.resize(0x40, 0xcc);
      code.insert(code.end(), {0x48, 0x89, 0xe0}); // mov rax,rsp in 64-bit code
      Bytes data(short_op ? 2 : 4, 0xff); // ignored offset
      data.insert(data.end(), {u8(sel), u8(sel >> 8)});
      tests.push_back({
          .name = std::format("{} {} gate {}", compat ? 32 : 64, call ? "call" : "jmp", name),
          .category = "IA32e call gates", .code = std::move(code),
          .initial = {.rsi = DATA_ADDR, .rdi = GDT_ADDR + (sel & ~7u),
                      .rsp = STACK_TOP - (touch_stack ? 0x31 : 3)},
          .init_data = std::move(data), .expect_fault = fault >= 0, .expected_vector = fault,
          .compat_mode = compat, .enable_paging = true, .system_mode = true});
    };
    gate("same CPL", 8, -1);
    gate("target RPL", 11, -1);
    gate("66", 8, -1, 0xec, 0, 0x28, 0, true);
    gate("ignored parameter count", 8, -1, 0xec, 0, 0x28, 31);
    gate("absent", 8, 11, 0x6c);
    gate("not accessible", 8, 13, 0x8c, 0, 0x2b);
    gate("16-bit gate", 8, 13, 0xe4);
    gate("truncated", 8, 13, 0xec, 0, 0x58);
    gate("upper type", 8, 13, 0xec, 1ULL << 40);
    gate("upper S", 8, 13, 0xec, 1ULL << 44);
    gate("reserved upper bits", 8, -1, 0xec, 1ULL << 63);
    gate("noncanonical target", 8, 13, 0xec, 0x40000000);
    gate("noncanonical target on dirty stack", 8, 13, 0xec, 0x40000000, 0x28, 0, false, true);
    gate("null target", 0, 13);
    gate("data target", 0x10, 13);
    gate("compat target", 0x48, 13);
    gate("outer target", 0x53, 13);
    gate("out of bounds target", 0x60, 13);
  }

  // IRETQ to CPL3, then call or jump through the DPL3 gate to CPL0.
  // Offset 0x60 executes in the new CS and observes the new SS and RSP.
  for (bool call : {false, true}) for (bool compat : {false, true})
      for (bool null_ds : {false, true}) {
    if (null_ds && !compat) continue;
    Bytes code = {
        0x48, 0xb8, 0x60, 0, 8, 0, 31, 0xec, 1, 0, // gate to 8:10060h
        0x48, 0x89, 0x07,                          // mov [rdi],rax
        0x48, 0xc7, 0x47, 8, 0, 0, 0, 0,          // clear upper qword
        0x48, 0x89, 0x0b,                          // unaligned RSP0
    };
    if (compat) {
      // Give the compatibility descriptor at 48h DPL 3.
      code.insert(code.end(), {0xc6, 0x47, 0x25, 0xfb});
    }
    u8 next = code.size() + 17;
    code.insert(code.end(), {
        0x6a, 0x5b, 0x68, 0x01, 0xf8, 1, 0, 0x9c,  // SS, RSP, RFLAGS
        0x6a, u8(compat ? 0x4b : 0x53), 0x68, next, 0, 1, 0, 0x48, 0xcf});
    // IRETQ clears DS on the return to CPL3. Use the new SS to read
    // the far pointer, and exercise null DS separately.
    if (!null_ds) code.push_back(0x36);
    code.insert(code.end(), {0xff, u8(call ? 0x1e : 0x2e)});
    code.resize(0x60, 0xcc);
    code.insert(code.end(), {0x8c, 0xd0, 0x48, 0x89, 0xe2}); // mov eax,ss; mov rdx,rsp
    tests.push_back({
        .name = std::format("{} {} gate from CPL3 via {}", compat ? 32 : 64, call ? "call" : "jmp", null_ds ? "DS" : "SS"),
        .category = "IA32e call gates", .code = std::move(code),
        .initial = {.rbx = TSS_ADDR + 4, .rcx = STACK_TOP - 0x83,
                    .rsi = DATA_ADDR, .rdi = GDT_ADDR + 0x28},
        .init_data = {0, 0, 0, 0, 0x2b, 0}, .expect_fault = !call || null_ds,
        .expected_vector = call && !null_ds ? -1 : 13, .enable_paging = true, .system_mode = true});
  }

  // Replace GDT entry 7 with a descriptor for just this case. Code at
  // CODE_ADDR+0x20 and +0x21 is mapped, so only segmentation can reject it.
  auto segment = [&](std::string name, u64 desc, Bytes insn, int fault, ArchState s = {}) {
    s.rax = u32(desc);
    s.rdx = desc >> 32;
    s.rdi = GDT_ADDR + 0x38;
    Bytes code = {0x89, 0x07, 0x89, 0x57, 4}; // mov [edi],eax and mov [edi+4],edx
    code.insert(code.end(), insn.begin(), insn.end());
    code.resize(0x22, 0xF4);
    check(true, std::move(name), code, s, fault);
  };
  constexpr u64 cs = 0x00419B0000000020; // 32-bit code, limit 0x10020
  for (bool beyond : {false, true}) {
    u8 offset = beyond ? 0x21 : 0x20;
    int gp = beyond ? 13 : -1;
    for (u8 op : {0x9A, 0xEA}) {
      segment(std::format("{:x} far offset {:#x}", op, offset), cs, {op, offset, 0, 1, 0, 0x38, 0}, gp);
      if (!beyond)
        segment(std::format("{:x} D=L=1", op), 0x00EF9B000000FFFF, {op, 0x20, 0, 1, 0, 0x38, 0}, 13);
    }
    for (Bytes op : {Bytes{0xE8, u8(offset - 17), 0, 0, 0}, Bytes{0xFF, 0xD1}, Bytes{0xFF, 0xE1}}) {
      Bytes code = {0xEA, 12, 0, 1, 0, 0x38, 0};
      code.insert(code.end(), op.begin(), op.end());
      ArchState s;
      if (op[0] == 0xFF) s.rcx = CODE_ADDR + offset;
      segment(std::format("near {:x}{:x} offset {:#x}", op[0], op[1], offset), cs, code, gp, s);
    }
    // Install a writable data segment as SS. A push must fit completely.
    u64 ss = 0x004193000000FFFF - beyond; // limit 0x1FFFF or 0x1FFFE
    segment(std::format("near SS limit {:#x}", ss & 0xFFFF), ss,
            {0x8E, 0xD1, 0xE8, 0, 0, 0, 0}, beyond ? 12 : -1, {.rcx = 0x38});
    segment(std::format("far SS limit {:#x}", ss & 0xFFFF), ss,
            {0x8E, 0xD1, 0x9A, 0x20, 0, 1, 0, 0x48, 0}, beyond ? 12 : -1, {.rcx = 0x38});
  }
  segment("near invalid target and unmapped stack", cs,
          {0xEA, 12, 0, 1, 0, 0x38, 0, 0xE8, 0x10, 0, 0, 0}, 14, {.rsp = 8});
  segment("far invalid target and unmapped stack", cs,
          {0x9A, 0x21, 0, 1, 0, 0x38, 0}, 14, {.rsp = 8});
  segment("near stack segment wraps to 32 bits", 0xFFCF93FFF000FFFF,
          {0x8E, 0xD1, 0xE8, 0, 0, 0, 0}, -1, {.rcx = 0x38, .rsp = STACK_TOP + 0x1000});
  // An expand-down SS admits the selector write at 0x1FFFC but
  // excludes the return address at 0x1FFF8.
  segment("far second push #SS", 0x004197000000FFFB,
          {0x8E, 0xD1, 0x9A, 0x20, 0, 1, 0, 0x48, 0}, 12, {.rcx = 0x38});
  // Both slots unmapped. CR2 distinguishes a single combined write
  // at address zero from a fault on the CS slot at address 8, 4 or 2.
  check(false, "far push 64-bit unmapped", {0x48, 0xFF, 0x1F}, {.rdi = DATA_ADDR, .rsp = 16}, 14,
        amd_host() ? Bytes{3, 0, 1, 0, 8, 0} : Bytes{3, 0, 1, 0, 0, 0, 0, 0, 8, 0});
  check(false, "far push 32-bit unmapped", {0xFF, 0x1F},
        {.rdi = DATA_ADDR, .rsp = 8}, 14, {2, 0, 1, 0, 8, 0});
  check(false, "far push 16-bit unmapped", {0x66, 0xFF, 0x1F},
        {.rdi = DATA_ADDR, .rsp = 4}, 14, {3, 0, 8, 0});
  // Intel reads the high dword of the pointer but must discard it
  // before checking the compatibility target. AMD reads only m16:32.
  for (u8 op : {0x1F, 0x2F})
    check(false, std::format("noncanonical compat target {:x}", op), {0x48, 0xFF, op},
          {.rdi = DATA_ADDR}, -1, {3, 0, 1, 0, 0x48, 0, 1, 0, 0x48, 0});

  // Switch to a 16-bit code segment based at CODE_ADDR. A small
  // offset now reaches mapped memory even after 16-bit truncation.
  auto test16 = [&](std::string name, Bytes insn, ArchState s = {}) {
    Bytes code = {0xEA, 12, 0, 0, 0, 0x38, 0};
    code.insert(code.end(), insn.begin(), insn.end());
    segment("16-bit CS " + name, 0x00009B010000FFFF, code, -1, s);
  };
  test16("call rel16", {0xE8, 0x11, 0});
  test16("call cx", {0xFF, 0xD1}, {.rcx = 0x12340020});
  test16("call ptr16:16", {0x9A, 0x20, 0, 0x38, 0});
  test16("call rel32", {0x66, 0xE8, 0x0E, 0, 0, 0});
  test16("call ecx", {0x66, 0xFF, 0xD1}, {.rcx = 0x20});
  test16("call ptr16:32", {0x66, 0x9A, 0x20, 0, 0, 0, 0x38, 0});
}

// Pair each exact-width read with one that reaches the unmapped page.
// For 63 /r in 64-bit mode the word form copies only the low 16 bits.
static void add_extension_tests(std::vector<TestCase> &tests) {
  struct Op { const char *name; u8 opcode; int bytes; };
  constexpr Op ops[] = {{"movsx", 0xBE, 1}, {"movsx", 0xBF, 2},
                        {"movzx", 0xB6, 1}, {"movzx", 0xB7, 2},
                        {"movsxd", 0x63, 4}};
  for (auto op : ops) {
    for (bool compat : {false, true}) {
      if (compat && op.opcode == 0x63) continue; // ARPL
      for (int bits : {16, 32, 64}) {
        if (compat && bits == 64) continue;
        auto add = [&](std::string name, std::vector<u8> code, ArchState input,
                       int fault = -1, std::vector<u8> data = {}) {
          tests.push_back({.name = std::format("{} {:02x} {} {} {}", op.name, op.opcode,
                                              compat ? 32 : 64, bits, name),
                           .category = "Extend moves", .code = std::move(code), .initial = input,
                           .init_data = std::move(data), .expect_fault = fault >= 0,
                           .expected_vector = fault, .compat_mode = compat, .enable_paging = true});
        };
        auto encode = [&](u8 rm, u8 rex = 0) {
          std::vector<u8> code;
          if (bits == 16) code.push_back(0x66);
          if (bits == 64) rex |= 0x48;
          if (rex) code.push_back(rex);
          if (op.opcode != 0x63) code.push_back(0x0F);
          code.insert(code.end(), {op.opcode, rm});
          return code;
        };
        // Exercise sign boundaries, self-aliasing and a destination used
        // as its own memory base. Include 66 0F BF/B7 (word to word).
        int bytes = std::min(op.bytes, bits / 8);
        u64 sign = 1ULL << (8 * bytes - 1);
        add("positive", encode(0xC3), {.rbx = sign - 1});
        add("alias", encode(0xC0), {.rax = 0x1234567800000000 | sign});
        std::vector<u8> data(bytes);
        data.back() = 0x80;
        add("memory", encode(0x3F), {.rdi = DATA_ADDR}, -1, data);
        if (op.opcode == 0x63 && bits == 16) {
          // On Zen 4 the word destination still requires a dword read.
          for (int left : {2, 3, 4})
            add(std::format("{} bytes left", left), encode(0x07),
                {.rdi = GUEST_MEM_SIZE - left}, amd_host() && left < 4 ? 14 : -1);
        } else {
          add("page end", encode(0x07), {.rdi = GUEST_MEM_SIZE - bytes});
        }
        add("page fault", encode(0x07), {.rdi = GUEST_MEM_SIZE - bytes + 1}, 14);
        auto locked = encode(0x07);
        locked.insert(locked.begin(), 0xF0);
        add("lock", locked, {.rdi = GUEST_MEM_SIZE}, 6);
        if (op.bytes != 1) continue;
        if (bits != 64)
          add("ah", encode(0xC4), {.rax = 0x8001});
        if (!compat) {
          add("spl", encode(0xC4, 0x40), {.rsp = STACK_TOP - 0x70});
          add("r8 from r9b", encode(0xC1, 0x45), {.r9 = 0x80});
        }
      }
    }
  }
}

// A4/A5 select both implicit addresses and update both indices. A fault
// leaves the current element pending even when the read already succeeded.
static void add_string_move_tests(std::vector<TestCase> &tests) {
  std::vector<u8> data(128);
  for (size_t i = 0; i < data.size(); ++i) data[i] = i + 0x80;
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, ArchState input, int fault = -1) {
      tests.push_back({.name = std::format("{} {}", compat ? 32 : 64, name),
                       .category = "MOVS index", .code = std::move(code), .initial = input,
                       .init_data = data, .expect_fault = fault >= 0, .expected_vector = fault,
                       .compat_mode = compat, .enable_paging = true});
    };
    for (int n : {1, 2, 4, 8}) {
      if (compat && n == 8) continue;
      for (bool addr : {false, true}) for (bool df : {false, true}) {
        std::vector<u8> code;
        if (addr) code.push_back(0x67);
        if (n == 2) code.push_back(0x66);
        if (n == 8) code.push_back(0x48);
        code.push_back(n == 1 ? 0xA4 : 0xA5);
        auto name = std::format("movs{} 67={} DF={} ", n * 8, addr, df);
        u64 hi = !addr ? 0 : compat ? 0xCDEF0000 : 0x1234567800000000;
        ArchState s = {.rsi = hi | (DATA_ADDR + 32), .rdi = hi | (DATA_ADDR + 96),
                       .rflags = initial_flags() | (df ? FL_DF : 0)};
        // The flat guest does not map the low 64 KiB.
        add(name + "single", code, s, compat && addr ? 14 : -1);
        if (compat && addr) continue;
        ArchState bad = s;
        bad.rdi = hi | (GUEST_MEM_SIZE - n + 1);
        add(name + "write fault", code, bad, 14);
        bad = s;
        bad.rsi = hi | (GUEST_MEM_SIZE - n + 1);
        add(name + "read fault", code, bad, 14);

        code.insert(code.begin(), 0xF3);
        s.rcx = hi | 3;
        s.rdi = df ? s.rsi - n : s.rsi + n;
        add(name + "overlap", code, s);
        s.rdi = hi | (DATA_ADDR + 96);
        s.rsi = hi | (df ? CODE_ADDR : GUEST_MEM_SIZE - n);
        add(name + "fault after first copy", code, s, 14);
      }
    }
    add("lock movsb", {0xF0,0xA4}, {.rsi = GUEST_MEM_SIZE, .rdi = DATA_ADDR}, 6);
    if (!compat) {
      constexpr u64 bad = 0x0100000000000000;
      add("movsb #PF before #GP", {0xA4}, {.rsi = GUEST_MEM_SIZE, .rdi = bad}, 14);
      // In 64-bit mode the SS override is ignored on this implicit address.
      add("ss movsb #GP before #PF", {0x36,0xA4}, {.rsi = bad, .rdi = GUEST_MEM_SIZE}, 13);
      add("movsq #GP on store", {0x48,0xA5}, {.rsi = DATA_ADDR, .rdi = bad}, 13);
      if (host_has(feature::FSGSBASE))
        add("wrfsbase rbx; fs movsd", {0xF3,0x48,0x0F,0xAE,0xD3, 0x64,0xA5},
            {.rbx = DATA_ADDR, .rsi = 4, .rdi = DATA_ADDR + 8});
    }
  }
}

static void add_unsigned_product_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) {
    for (int n : {1, 2, 4, 8}) {
      if (compat && n == 8) continue;
      auto add = [&](std::string name, u8 rm, ArchState input, int fault = -1,
                     std::vector<u8> data = {}, u8 prefix = 0) {
        std::vector<u8> code;
        if (prefix) code.push_back(prefix);
        if (n == 2) code.push_back(0x66);
        if (n == 8) code.push_back(0x48);
        code.insert(code.end(), {u8(n == 1 ? 0xF6 : 0xF7), u8(0x20 | rm)});
        tests.push_back({.name = std::format("{} mul{} {}", compat ? 32 : 64, n * 8, name),
                         .category = "MUL and MULX", .code = std::move(code), .initial = input,
                         .flags_mask = fault < 0 ? FL_CF_OF : FL_ALL, .init_data = std::move(data),
                         .expect_fault = fault >= 0, .expected_vector = fault,
                         .compat_mode = compat, .enable_paging = true});
      };
      // The two products straddle the first carry out of the low half.
      u64 high = 1ULL << (n * 8 - 1);
      add("below carry", 0xC2, {.rax = high - 1, .rdx = 2});
      add("first carry", 0xC2, {.rax = high, .rdx = 2});
      add("max squared", 0xC0, {.rax = ~0ULL});
      add("memory", 0x07, {.rax = high, .rdi = DATA_ADDR}, -1, std::vector<u8>(n, 0xFF));
      add("page end", 0x07, {.rax = high, .rdi = GUEST_MEM_SIZE - n});
      add("fault", 0x07, {.rax = high, .rdi = GUEST_MEM_SIZE - n + 1}, 14);
      add("lock", 0x07, {.rax = high, .rdi = GUEST_MEM_SIZE}, 6, {}, 0xF0);
      if (!compat && n == 4) {
        // REX.B extends r/m. REX.R has no effect on the /4 digit.
        add("rex.b r9d", 0xC1, {.rax = high, .r9 = 5}, -1, {}, 0x41);
        add("rex.r ecx", 0xC1, {.rax = high, .rcx = 3}, -1, {}, 0x44);
      }
      if (n == 1) {
        add("ah", 0xC4, {.rax = 0xABCD81FE});
        if (!compat) add("spl", 0xC4, {.rax = 0xFE, .rsp = STACK_TOP - 0x70}, -1, {}, 0x40);
      }
    }

    if (!host_has(feature::BMI2)) continue;
    for (bool w : {false, true}) {
      int n = w && !compat ? 8 : 4;
      auto add = [&](std::string name, u8 hi, u8 lo, u8 src, ArchState input, int fault = -1,
                     std::vector<u8> data = {}, bool l = false) {
        u8 vex = (w << 7) | ((15 - lo) << 3) | (l << 2) | 3;
        tests.push_back({.name = std::format("{} mulx W={} {}", compat ? 32 : 64, w, name),
                         .category = "MUL and MULX",
                         .code = {0xC4,0xE2,vex,0xF6,u8((hi << 3) | src)}, .initial = input,
                         .init_data = std::move(data), .expect_fault = fault >= 0,
                         .expected_vector = fault, .compat_mode = compat, .enable_paging = true});
      };
      // RDX is both the implicit multiplicand and a legal destination.
      // With a shared destination the high half wins.
      constexpr u64 x = 0xFEED1234BEEFFEDC;
      ArchState s = {.rcx = 0xA5A55A5AFF007F81, .rdx = x};
      add("same destination", 3, 3, 0xC1, s);
      add("both sources overwritten", 2, 1, 0xC1, s);
      add("both sources overwritten reversed", 1, 2, 0xC1, s);
      add("all rdx", 2, 2, 0xC2, {.rdx = x});
      add("base overwritten", 0, 7, 0x07, {.rdx = x, .rdi = DATA_ADDR}, -1,
          std::vector<u8>(n, 0xFF));
      add("page end", 3, 0, 0x07, {.rdx = x, .rdi = GUEST_MEM_SIZE - n});
      add("fault", 3, 0, 0x07, {.rdx = x, .rdi = GUEST_MEM_SIZE - n + 1}, 14);
      add("L=1", 3, 0, 0x07, {.rdx = x, .rdi = GUEST_MEM_SIZE}, 6, {}, true);
    }
  }
}

// Adjacent windows advance by one byte only in the first source. Use
// different patterns in the two lanes and cover every selector pair.
static void add_sad_window_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) {
    for (int form : {0, 1, 2}) {
      if (!host_has(form == 0 ? feature::SSE4_1 : form == 1 ? feature::AVX : feature::AVX2))
        continue;
      bool legacy = form == 0;
      bool ymm = form == 2;
      int n = ymm ? 32 : 16;
      auto add = [&](std::string name, u8 imm, u8 rm, bool w, u64 address = 0, int fault = -1) {
        std::vector<u8> code = legacy ? std::vector<u8>{0x66,0x0F,0x3A}
                                     : std::vector<u8>{0xC4,0xE3,u8(0x71 | (ymm << 2) | (w << 7))};
        code.insert(code.end(), {0x42, rm, imm});
        ArchState s;
        std::vector<u8> data;
        for (int i = 0; i < n; i++) {
          u8 a = i * 29 + 7;
          u8 b = i * 67 + 203;
          reinterpret_cast<u8 *>(s.xmm[legacy ? 0 : 1].q)[i] = a;
          if (address) data.push_back(b);
          else reinterpret_cast<u8 *>(s.xmm[2].q)[i] = b;
        }
        if (address) s.rdi = address;
        if (address == DATA_ADDR + 1) data.insert(data.begin(), 0);
        tests.push_back({.name = std::format("{} {}mpsadbw{} {:02x} {}", compat ? 32 : 64,
                                            legacy ? "" : "v", 8 * n, imm, name),
                         .category = "MPSADBW windows", .code = std::move(code), .initial = s,
                         .init_data = std::move(data), .expect_fault = fault >= 0,
                         .expected_vector = fault, .compat_mode = compat, .enable_paging = true});
      };
      for (int i = 0; i < (ymm ? 64 : 8); ++i)
        add("selectors", i, 0xC2, false);
      add("ignored bits", 0xFF, 0xC2, !legacy);
      if (!legacy) {
        add("overwrite sliding", 0x2A, 0xCA, true);
        add("overwrite fixed", 0x15, 0xD2, true);
      }
      add("aligned", 0x31, 0x07, false, DATA_ADDR);
      add("misaligned", 0x31, 0x07, false, DATA_ADDR + 1, legacy ? 13 : -1);
      // The selected dwords fit, but the full VEX memory source crosses.
      if (!legacy)
        add("last byte missing", 0, 0x07, false, GUEST_MEM_SIZE - n + 1, 14);
      add("unmapped", 0, 0x07, false, GUEST_MEM_SIZE, 14);
    }
  }
}

void add_encoding_tests(std::vector<TestCase> &tests) {
  add_jump_tests(tests);
  add_interrupt_tests(tests);
  add_sad_window_tests(tests);
  add_unsigned_product_tests(tests);
  add_string_move_tests(tests);
  add_extension_tests(tests);
  add_call_tests(tests);
  std::string cat;
  add_bit_string_tests(tests);

  // =====================================================================
  // REX R/B/X bit interactions
  // Tests that REX.R, REX.B, and REX.X correctly select extended registers.
  // =====================================================================
  {
    cat = "REX R/B/X";

    // REX.B selects R8 as rm: ADD R8, RAX
    // 49 01 C0: REX.W+B(49), ADD r/m64,r64(01), ModRM C0(mod=11,reg=rax=0,rm=0+B=r8)
    tests.push_back({"add r8,rax (REX.B)", cat, {0x49, 0x01, 0xC0},
                      {.rax = 0x100, .r8 = 0x200}, FL_ALL});

    // REX.R selects R8 as reg: ADD RAX, R8
    // 4C 01 C0: REX.W+R(4C), ADD r/m64,r64(01), ModRM C0(mod=11,reg=0+R=r8,rm=rax=0)
    tests.push_back({"add rax,r8 (REX.R)", cat, {0x4C, 0x01, 0xC0},
                      {.rax = 0x100, .r8 = 0x200}, FL_ALL});

    // REX.R+B: ADD R9, R10
    // 4D 01 D1: REX.W+R+B(4D), ADD r/m64,r64(01), ModRM D1(mod=11,reg=2+R=r10,rm=1+B=r9)
    tests.push_back({"add r9,r10 (REX.R+B)", cat, {0x4D, 0x01, 0xD1},
                      {.r9 = 0xAAAAAAAAAAAAAAAA, .r10 = 0x5555555555555555}, FL_ALL});

    // REX.B with 32-bit op: ADD R8D, EAX (should zero-extend into R8)
    // 41 01 C0: REX.B(41), ADD r/m32,r32(01), ModRM C0
    {
      ArchState s = {.rax = 1, .r8 = 0xFFFFFFFF00000001};
      tests.push_back({"add r8d,eax (32b REX.B)", cat, {0x41, 0x01, 0xC0}, s, FL_ALL});
    }

    // REX.R with 32-bit op: ADD EAX, R8D (should zero-extend into RAX)
    // 44 01 C0: REX.R(44), ADD r/m32,r32(01), ModRM C0(reg=0+R=r8d,rm=eax=0)
    tests.push_back({"add eax,r8d (32b REX.R)", cat, {0x44, 0x01, 0xC0},
                      {.rax = 0xFFFFFFFF00000001, .r8 = 1}, FL_ALL});

    // REX.B with memory base: MOV RAX, [R8]
    // 49 8B 00: REX.W+B(49), MOV r64,r/m64(8B), ModRM 00(mod=00,reg=rax=0,rm=0+B=r8)
    {
      std::vector<u8> data = {0x78, 0x56, 0x34, 0x12, 0xAA, 0xBB, 0xCC, 0xDD};
      tests.push_back({"mov rax,[r8] (REX.B base)", cat, {0x49, 0x8B, 0x00},
                        {.r8 = DATA_ADDR},
                        FL_ALL, 0, false, data, 0});
    }

    // REX.X with SIB index: MOV RAX, [RDI + R8*2]
    // 4A 8B 04 47: REX.W+X(4A), MOV(8B), ModRM 04(mod=00,reg=rax,rm=100=SIB),
    //              SIB 47(scale=01=*2,index=0+X=r8,base=rdi=7)
    {
      std::vector<u8> data(16, 0);
      data[8]  = 0x11;
      data[9]  = 0x22;
      data[10] = 0x33;
      data[11] = 0x44;
      data[12] = 0x55;
      data[13] = 0x66;
      data[14] = 0x77;
      data[15] = 0x88;
      tests.push_back({"mov rax,[rdi+r8*2] (REX.X)", cat, {0x4A, 0x8B, 0x04, 0x47},
                        {.rdi = DATA_ADDR, .r8 = 4},
                        FL_ALL, 0, false, data, 0});
    }

    // REX.B with SIB base: MOV RAX, [R13 + RCX*1]
    // 49 8B 44 0D 00: REX.W+B(49), MOV(8B), ModRM 44(mod=01,reg=rax,rm=100=SIB),
    //                 SIB 0D(scale=00,index=rcx=1,base=5+B=r13), disp8=0
    // Note: R13 as SIB base requires mod!=00, using mod=01 with disp8=0
    {
      std::vector<u8> data(16, 0);
      data[8]  = 0xAA;
      data[9]  = 0xBB;
      data[10] = 0xCC;
      data[11] = 0xDD;
      data[12] = 0xEE;
      data[13] = 0xFF;
      data[14] = 0x11;
      data[15] = 0x22;
      tests.push_back({"mov rax,[r13+rcx] (REX.B SIB base)", cat,
                        {0x49, 0x8B, 0x44, 0x0D, 0x00},
                        {.rcx = 8, .r13 = DATA_ADDR},
                        FL_ALL, 0, false, data, 0});
    }

    // REX.X+B with SIB: MOV RAX, [R13 + R8*4]
    // 4B 8B 44 85 00: REX.W+X+B(4B), MOV(8B), ModRM 44(mod=01,reg=rax,rm=100=SIB),
    //                 SIB 85(scale=10=*4,index=0+X=r8,base=5+B=r13), disp8=0
    {
      std::vector<u8> data(16, 0);
      data[8]  = 0x12;
      data[9]  = 0x34;
      data[10] = 0x56;
      data[11] = 0x78;
      data[12] = 0x9A;
      data[13] = 0xBC;
      data[14] = 0xDE;
      data[15] = 0xF0;
      tests.push_back({"mov rax,[r13+r8*4] (REX.X+B)", cat,
                        {0x4B, 0x8B, 0x44, 0x85, 0x00},
                        {.r8 = 2, .r13 = DATA_ADDR},
                        FL_ALL, 0, false, data, 0});
    }

    // REX.R+X+B: ADD [R13 + R8*1], R9
    // 4F 01 4C 05 00: REX.W+R+X+B(4F), ADD(01), ModRM 4C(mod=01,reg=1+R=r9,rm=100=SIB),
    //                 SIB 05(scale=00,index=0+X=r8,base=5+B=r13), disp8=0
    {
      std::vector<u8> data(16, 0);
      data[8] = 0x42;
      tests.push_back({"add [r13+r8],r9 (REX.R+X+B)", cat,
                        {0x4F, 0x01, 0x4C, 0x05, 0x00},
                        {.r8 = 8, .r9 = 0x100, .r13 = DATA_ADDR},
                        FL_ALL, 0, false, data, 16});
    }

    // REX prefix 0x40 (no R/W/B/X) — should not change operand size
    // 40 01 D8: REX(40), ADD r/m32,r32(01), ModRM D8(reg=ebx,rm=eax)
    // This is a 32-bit ADD, not 64-bit
    tests.push_back({"add eax,ebx (bare REX 0x40)", cat, {0x40, 0x01, 0xD8},
                      {.rax = 0xFFFFFFFF00000001, .rbx = 1}, FL_ALL});

    // REX.B with opcode-register: MOV R8, imm64
    // 49 B8 ...: REX.W+B(49), MOV r64,imm64 (B8+0=B8, but B extends to R8)
    tests.push_back({"mov r8,imm64 (REX.B opcode reg)", cat,
                      {0x49, 0xB8, 0xEF, 0xCD, 0xAB, 0x89, 0x67, 0x45, 0x23, 0x01},
                      {}, FL_ALL});

    // REX.B with PUSH/POP opcode-register: PUSH R8; POP R9
    // 41 50: REX.B(41), PUSH r64 (50+0, B extends to R8)
    // 41 59: REX.B(41), POP r64 (58+1, B extends to R9)
    tests.push_back({"push r8; pop r9 (REX.B)", cat,
                      {0x41, 0x50, 0x41, 0x59},
                      {.r8 = 0x123456789ABCDEF0}, FL_ALL});

    // MOV R12, [RIP+disp32] — REX.R with RIP-relative addressing
    // 4C 8B 25 00 00 00 00: REX.W+R(4C), MOV(8B), ModRM 25(mod=00,reg=4+R=r12,rm=101=RIP)
    // disp32=0 means address is RIP+0, which points to byte after this instruction
    // Instead use [RDI] to keep it simple
  }

  // =====================================================================
  // Multi-byte NOP — verify all lengths leave state unchanged
  // =====================================================================
  {
    cat = "NOP";

    ArchState s = {
      .rax = 0x123456789ABCDEF0,
      .rbx = 0xFEDCBA9876543210,
      .rcx = 0xAAAAAAAABBBBBBBB,
      .rdx = 0xCCCCCCCCDDDDDDDD,
      .rdi = DATA_ADDR,  // safe base for SIB addressing in NOP
      .r8  = 0x1111111122222222,
      .r9  = 0x3333333344444444,
    };

    // 1-byte NOP: 90
    tests.push_back({"nop (1B)", cat, {0x90}, with_gpr_inputs(s, {}), FL_ALL});

    // 2-byte NOP: 66 90
    tests.push_back({"nop (2B)", cat, {0x66, 0x90}, with_gpr_inputs(s, {}), FL_ALL});

    // 3-byte NOP: 0F 1F 00
    tests.push_back({"nop (3B)", cat, {0x0F, 0x1F, 0x00}, with_gpr_inputs(s, {}), FL_ALL});

    // 4-byte NOP: 0F 1F 40 00
    tests.push_back({"nop (4B)", cat, {0x0F, 0x1F, 0x40, 0x00}, with_gpr_inputs(s, {}), FL_ALL});

    // 5-byte NOP: 0F 1F 44 00 00
    tests.push_back({"nop (5B)", cat, {0x0F, 0x1F, 0x44, 0x00, 0x00}, with_gpr_inputs(s, {}), FL_ALL});

    // 6-byte NOP: 66 0F 1F 44 00 00
    tests.push_back({"nop (6B)", cat, {0x66, 0x0F, 0x1F, 0x44, 0x00, 0x00},
        with_gpr_inputs(s, {}), FL_ALL});

    // 7-byte NOP: 0F 1F 80 00 00 00 00
    tests.push_back({"nop (7B)", cat, {0x0F, 0x1F, 0x80, 0x00, 0x00, 0x00, 0x00},
        with_gpr_inputs(s, {}), FL_ALL});

    // 8-byte NOP: 0F 1F 84 00 00 00 00 00
    tests.push_back({"nop (8B)", cat, {0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00},
        with_gpr_inputs(s, {}), FL_ALL});

    // 9-byte NOP: 66 0F 1F 84 00 00 00 00 00
    tests.push_back({"nop (9B)", cat, {0x66, 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00},
        with_gpr_inputs(s, {}), FL_ALL});

    // Chained: 3B + 5B + 1B NOPs in sequence
    tests.push_back({"nop chain (3+5+1)", cat,
                      {0x0F, 0x1F, 0x00,
                       0x0F, 0x1F, 0x44, 0x00, 0x00,
                       0x90}, with_gpr_inputs(s, {}), FL_ALL});
  }

  // =====================================================================
  // Redundant prefix stacking
  // Tests interactions of multiple/redundant prefixes.
  // =====================================================================
  {
    cat = "Prefix";

    // 66 + REX.W: REX.W overrides the 66 operand-size prefix for non-mandatory-prefix insns
    // 66 48 01 D8: 66, REX.W(48), ADD r/m64,r64(01), ModRM D8(reg=rbx,rm=rax)
    // Should be 64-bit ADD (REX.W wins over 66)
    tests.push_back({"add rax,rbx (66+REX.W)", cat, {0x66, 0x48, 0x01, 0xD8},
                      {.rax = 0x100000000, .rbx = 0x200000000}, FL_ALL});

    // Double 66 prefix: 66 66 01 D8 = ADD AX, BX (redundant 66 should behave same as single)
    tests.push_back({"add ax,bx (double 66)", cat, {0x66, 0x66, 0x01, 0xD8},
                      {.rax = 0xDEAD0000BEEF7FFF, .rbx = 0x1234567800000001},
                      FL_ALL});

    // Address-size override (67) with memory operand: MOV EAX, [EDI]
    // 67 8B 07: 67 prefix, MOV r32,r/m32(8B), ModRM 07(mod=00,reg=eax,rm=edi)
    // Uses 32-bit address (truncates RDI to EDI)
    {
      std::vector<u8> data = {0x42, 0x43, 0x44, 0x45, 0, 0, 0, 0};
      tests.push_back({"mov eax,[edi] (67 prefix)", cat, {0x67, 0x8B, 0x07},
                        {.rdi = DATA_ADDR},
                        FL_ALL, 0, false, data, 0});
    }

    // 67 + REX.W: 64-bit operand with 32-bit address
    // 67 48 8B 07: 67, REX.W(48), MOV r64,r/m64(8B), ModRM 07
    {
      std::vector<u8> data = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
      tests.push_back({"mov rax,[edi] (67+REX.W)", cat, {0x67, 0x48, 0x8B, 0x07},
                        {.rdi = DATA_ADDR},
                        FL_ALL, 0, false, data, 0});
    }

    // REX prefix (no bits set) with byte register encoding:
    // 40 88 E0: REX(40), MOV r/m8,r8(88), ModRM E0(reg=ah->spl, rm=al->al)
    // Without REX: reg=4 means AH. With REX: reg=4 means SPL.
    // This tests that bare REX changes byte register mapping.
    // MOV AL, SPL -- copies low byte of RSP into AL
    // RSP is set by the harness, but we need a known value.
    // Instead, test with MOV to a register we control.
    // Use: 40 0F B6 C4 = REX MOVZX EAX, SPL
    // Actually, MOVZX is better: 40 0F B6 C4 (REX, MOVZX r32,r/m8, ModRM C4=reg=eax,rm=4=spl)
    // Hmm, SPL value depends on stack setup. Let's use BPL instead.
    // 40 0F B6 C5: REX MOVZX EAX, BPL (rm=5=bpl with REX)
    tests.push_back({"movzx eax,bpl (REX byte reg)", cat,
                      {0x40, 0x0F, 0xB6, 0xC5},
                      {.rbp = 0xABCDEF0123456789},
                      FL_ALL});

    // Without REX, same ModRM accesses CH:
    // 0F B6 C5: MOVZX EAX, CH (rm=5=ch without REX)
    tests.push_back({"movzx eax,ch (no REX byte reg)", cat,
                      {0x0F, 0xB6, 0xC5},
                      {.rcx = 0x123456789ABC00DE},
                      FL_ALL});
  }

  // =====================================================================
  // The encodings whose meaning the manuals give differently, where
  // the model follows the host's vendor (vendor, model/regs.sail): 66h on
  // a near branch in 64-bit mode, ignored in the SDM, a 16-bit operand
  // size in the APM (opsize_forced64 and opsize_rel, model/operands.sail),
  // and far CALL, JMP, LSS, LFS and LGS with REX.W, an m16:64 pointer on
  // Intel and m16:32 on AMD (far_pointer_offset_size, model/mem.sail).
  // Each case runs to an outcome that tells them apart: the one manual's
  // target is at CODE_ADDR, the other's below it, where the guest maps
  // nothing, or above, in an unmapped page.  The run's outcome is the
  // model's (may_fault).
  // =====================================================================
  {
    cat = "Vendor encodings";
    auto add = [&](const std::string &name, std::vector<u8> code, ArchState init,
                   std::vector<u8> data = {}) {
      TestCase tc;
      tc.name = name;
      tc.category = cat;
      tc.code = std::move(code);
      tc.initial = init;
      tc.flags_mask = FL_ALL;
      tc.init_data = std::move(data);
      tc.enable_paging = true;
      tc.may_fault = true;
      tests.push_back(std::move(tc));
    };
    // JZ not taken: rel32 in the SDM (7 bytes), rel16 in the APM (5 bytes,
    // then INC EAX).
    add("jz rel with 66h, not taken", {0x66, 0x0F, 0x84, 0x00, 0x00, 0xFF, 0xC0, 0xF4},
        {.rax = 0, .rflags = initial_flags(FL_ZF, 0)});
    // JMP and CALL to the next instruction: offset 6 with rel32, 4 with
    // rel16 and the target truncated to 16 bits; CALL pushes 8 or 2 bytes.
    add("jmp rel with 66h", {0x66, 0xE9, 0x00, 0x00, 0x00, 0x00, 0xF4}, {});
    add("call rel with 66h", {0x66, 0xE8, 0x00, 0x00, 0x00, 0x00, 0xF4}, {});
    // RET pops 8 or 2 bytes of the pushed CODE_ADDR + 7.
    add("push CODE_ADDR+7; ret with 66h", {0x68, 0x07, 0x00, 0x01, 0x00, 0x66, 0xC3, 0xF4}, {});
    // The far pointer at [rdi]: the dword CODE_ADDR + 3 (the HLT) and the
    // selector 08h after it for m16:32; as a qword, 8_0001_0003h, and the
    // selector 08h after that, for m16:64.
    const std::vector<u8> far_ptr = {0x03, 0x00, 0x01, 0x00, 0x08, 0x00, 0x00, 0x00, 0x08, 0x00};
    add("jmp far [rdi] with REX.W", {0x48, 0xFF, 0x2F, 0xF4}, {.rdi = DATA_ADDR}, far_ptr);
    add("call far [rdi] with REX.W", {0x48, 0xFF, 0x1F, 0xF4}, {.rdi = DATA_ADDR}, far_ptr);
    // Setting bit 48 makes the m16:64 offset non-canonical. The m16:32
    // pointer still names the HLT, with selector 08h in either layout.
    auto high_ptr = far_ptr;
    high_ptr[6] = 1;
    add("jmp far [rdi] with non-canonical m16:64 offset", {0x48, 0xFF, 0x2F, 0xF4},
        {.rdi = DATA_ADDR}, high_ptr);
    add("call far [rdi] with non-canonical m16:64 offset", {0x48, 0xFF, 0x1F, 0xF4},
        {.rdi = DATA_ADDR}, high_ptr);

    // 38h at +4 is a read-only data selector. 10h at +8 permits
    // writes. LSS raises #GP(38h) only on AMD. Read FS or GS back
    // to check both the selector and the offset after a transfer.
    const std::vector<u8> ptr = {0x78, 0x56, 0x34, 0x12, 0x38, 0, 0x78, 0x12, 0x10, 0};
    add("lss with REX.W", {0x48, 0x0f, 0xb2, 0x07, 0x8c, 0xd3}, {.rdi = DATA_ADDR}, ptr);
    add("lfs with REX.W", {0x48, 0x0f, 0xb4, 0x07, 0x8c, 0xe3}, {.rdi = DATA_ADDR}, ptr);
    add("lgs with REX.W", {0x48, 0x0f, 0xb5, 0x07, 0x8c, 0xeb}, {.rdi = DATA_ADDR}, ptr);
  }

  // In 64-bit mode with 67h, the second field of a far pointer
  // wraps at 4 GiB before adding FS.base. The offset lands at DATA_ADDR.
  // The selector at FS:0 faults. A contiguous read would get selector 0.
  if (host_has(feature::FSGSBASE)) {
    struct Form {
      const char *name;
      u8 opcode;
      u8 group;
    };
    const Form forms[] = {
      {"lss", 0xb2, 0}, {"lfs", 0xb4, 0}, {"lgs", 0xb5, 0},
      {"call", 0xff, 3}, {"jmp", 0xff, 5},
    };
    for (const Form &f : forms) {
      for (int width : {16, 32, 64}) {
        int bytes = width == 64 && amd_host() ? 4 : width / 8;
        u64 offset = (1ULL << 32) - bytes;
        for (bool relative : {false, true}) {
          TestCase tc;
          tc.category = "Far pointer wrap";
          tc.name = std::format("{} {} fs:[{}] selector #PF", f.name, width,
                                relative ? "eip+disp" : "edi");
          tc.code = {0xf3, 0x48, 0x0f, 0xae, 0xd6, 0x64, 0x67}; // wrfsbase rsi; fs: 67h
          if (width == 16) tc.code.push_back(0x66);
          if (width == 64) tc.code.push_back(0x48);
          if (!f.group) tc.code.push_back(0x0f);
          tc.code.insert(tc.code.end(), {f.opcode, u8((f.group << 3) | (relative ? 5 : 7))});
          tc.initial = {.rsi = DATA_ADDR - offset};
          if (relative) {
            u32 disp = offset - CODE_ADDR - tc.code.size() - 4;
            for (int i = 0; i < 4; i++) tc.code.push_back(u8(disp >> (8 * i)));
          } else {
            tc.initial.rdi = offset;
          }
          tc.init_data.resize(10);
          tc.flags_mask = FL_ALL;
          tc.enable_paging = true;
          tc.expect_fault = true;
          tc.expected_vector = 14;
          tests.push_back(std::move(tc));
        }
      }
    }
  }

  // =====================================================================
  // LZCNT / TZCNT — F3 mandatory prefix, all operand sizes, flag semantics
  // =====================================================================
  {
    cat = "LZCNT/TZCNT";
    // Without LZCNT (CPUID.80000001H:ECX[5]) or BMI1 (TZCNT, CPUID.07H:
    // EBX[3]) the encodings execute as BSR and BSF (SDM Vol.2A LZCNT
    // 3-578, Vol.2B TZCNT 4-731), whose cases are under "BSF/BSR".
    auto lzcnt = [&](TestCase tc) { if (host_has(feature::LZCNT)) tests.push_back(std::move(tc)); };
    auto tzcnt = [&](TestCase tc) { if (host_has(feature::BMI1)) tests.push_back(std::move(tc)); };

    // LZCNT: F3 0F BD /r
    // CF=1 if source is zero, ZF=1 if result is zero (i.e., MSB is set)

    // LZCNT 32-bit: value with MSB set -> result=0, ZF=1
    // F3 0F BD C0: LZCNT EAX, EAX
    lzcnt({"lzcnt eax,eax msb", cat, {0xF3, 0x0F, 0xBD, 0xC0},
            {.rax = 0x80000000}, FL_CF | FL_ZF});

    // LZCNT 32-bit: zero -> result=32, CF=1
    lzcnt({"lzcnt eax,eax zero", cat, {0xF3, 0x0F, 0xBD, 0xC0},
            {.rax = 0}, FL_CF | FL_ZF});

    // LZCNT 32-bit: 1 -> result=31
    lzcnt({"lzcnt eax,eax one", cat, {0xF3, 0x0F, 0xBD, 0xC0},
            {.rax = 1}, FL_CF | FL_ZF});

    // LZCNT 64-bit: F3 REX.W 0F BD C0
    // bit 32 set -> lzcnt=31
    lzcnt({"lzcnt rax,rax bit32", cat, {0xF3, 0x48, 0x0F, 0xBD, 0xC0},
            {.rax = 0x0000000100000000}, FL_CF | FL_ZF});

    // LZCNT 64-bit: zero -> result=64, CF=1
    lzcnt({"lzcnt rax,rax zero", cat, {0xF3, 0x48, 0x0F, 0xBD, 0xC0},
            {.rax = 0}, FL_CF | FL_ZF});

    // LZCNT 16-bit: 66 F3 0F BD C0
    // AX=0x0001, lzcnt16=15
    lzcnt({"lzcnt ax,ax one", cat, {0x66, 0xF3, 0x0F, 0xBD, 0xC0},
            {.rax = 0xDEAD000000000001}, FL_CF | FL_ZF});

    // LZCNT 16-bit: zero -> result=16, CF=1
    // AX=0x0000
    lzcnt({"lzcnt ax,ax zero", cat, {0x66, 0xF3, 0x0F, 0xBD, 0xC0},
            {.rax = 0xDEAD000000000000}, FL_CF | FL_ZF});

    // TZCNT: F3 0F BC /r
    // CF=1 if source is zero, ZF=1 if result is zero (i.e., LSB is set)

    // TZCNT 32-bit: LSB set -> result=0, ZF=1
    tzcnt({"tzcnt eax,eax lsb", cat, {0xF3, 0x0F, 0xBC, 0xC0},
            {.rax = 1}, FL_CF | FL_ZF});

    // TZCNT 32-bit: zero -> result=32, CF=1
    tzcnt({"tzcnt eax,eax zero", cat, {0xF3, 0x0F, 0xBC, 0xC0},
            {.rax = 0}, FL_CF | FL_ZF});

    // TZCNT 32-bit: 0x80000000 -> result=31
    tzcnt({"tzcnt eax,eax msb", cat, {0xF3, 0x0F, 0xBC, 0xC0},
            {.rax = 0x80000000}, FL_CF | FL_ZF});

    // TZCNT 64-bit: bit 63 only -> result=63
    tzcnt({"tzcnt rax,rax bit63", cat, {0xF3, 0x48, 0x0F, 0xBC, 0xC0},
            {.rax = 0x8000000000000000}, FL_CF | FL_ZF});

    // TZCNT 16-bit: AX=0x8000 -> result=15
    tzcnt({"tzcnt ax,ax msb16", cat, {0x66, 0xF3, 0x0F, 0xBC, 0xC0},
            {.rax = 0xDEAD000000008000}, FL_CF | FL_ZF});

    // TZCNT with different src/dst regs: TZCNT EAX, EBX
    // F3 0F BC C3: TZCNT EAX, EBX (reg=eax, rm=ebx)
    // tzcnt=8
    tzcnt({"tzcnt eax,ebx 0x100", cat, {0xF3, 0x0F, 0xBC, 0xC3},
            {.rbx = 0x100}, FL_CF | FL_ZF});

    // --- Memory operand tests ---

    // LZCNT EAX, [RDI]: F3 0F BD 07
    // Memory contains 0x00010000 -> lzcnt32 = 15
    lzcnt({"lzcnt eax,[rdi]", cat, {0xF3, 0x0F, 0xBD, 0x07},
            {.rdi = DATA_ADDR},
            FL_CF | FL_ZF, 0, false,
            {0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00}, 0});

    // LZCNT RAX, [RDI]: F3 48 0F BD 07
    // Memory contains 0x0000000100000000 -> lzcnt64 = 31
    lzcnt({"lzcnt rax,[rdi]", cat, {0xF3, 0x48, 0x0F, 0xBD, 0x07},
            {.rdi = DATA_ADDR},
            FL_CF | FL_ZF, 0, false,
            {0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}, 0});

    // TZCNT EAX, [RDI]: F3 0F BC 07
    // Memory contains 0x00000100 -> tzcnt32 = 8
    tzcnt({"tzcnt eax,[rdi]", cat, {0xF3, 0x0F, 0xBC, 0x07},
            {.rdi = DATA_ADDR},
            FL_CF | FL_ZF, 0, false,
            {0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 0});

    // TZCNT RAX, [RDI]: F3 48 0F BC 07
    // Memory contains 0x8000000000000000 -> tzcnt64 = 63
    tzcnt({"tzcnt rax,[rdi]", cat, {0xF3, 0x48, 0x0F, 0xBC, 0x07},
            {.rdi = DATA_ADDR},
            FL_CF | FL_ZF, 0, false,
            {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80}, 0});
  }

  // =====================================================================
  // POPCNT — F3 mandatory prefix, all operand sizes, flag semantics
  // =====================================================================
  if (host_has(feature::POPCNT)) {
    cat = "POPCNT";

    // POPCNT clears OF, SF, AF, CF, PF and sets ZF=1 if count==0
    // F3 0F B8 C0: POPCNT EAX, EAX

    // Zero input -> count=0, ZF=1
    tests.push_back({"popcnt eax,eax zero", cat, {0xF3, 0x0F, 0xB8, 0xC0},
                      {.rax = 0}, FL_ALL});

    // All bits set (32-bit) -> count=32
    tests.push_back({"popcnt eax,eax allones", cat, {0xF3, 0x0F, 0xB8, 0xC0},
                      {.rax = 0xFFFFFFFF}, FL_ALL});

    // Single bit -> count=1
    tests.push_back({"popcnt eax,eax msb", cat, {0xF3, 0x0F, 0xB8, 0xC0},
                      {.rax = 0x80000000}, FL_ALL});

    // Alternating bits (32-bit) -> count=16
    tests.push_back({"popcnt eax,eax alt", cat, {0xF3, 0x0F, 0xB8, 0xC0},
                      {.rax = 0x55555555}, FL_ALL});

    // 64-bit: F3 REX.W 0F B8 C0, count=64
    tests.push_back({"popcnt rax,rax allones64", cat, {0xF3, 0x48, 0x0F, 0xB8, 0xC0},
                      {.rax = 0xFFFFFFFFFFFFFFFF}, FL_ALL});

    // 16-bit: 66 F3 0F B8 C0, AX=0xFFFF, count=16
    tests.push_back({"popcnt ax,ax allones16", cat, {0x66, 0xF3, 0x0F, 0xB8, 0xC0},
                      {.rax = 0xDEAD00000000FFFF}, FL_ALL});

    // Different src/dst: POPCNT EAX, EBX, 3 bits set -> count=3
    tests.push_back({"popcnt eax,ebx 0x7", cat, {0xF3, 0x0F, 0xB8, 0xC3},
                      {.rbx = 0x7}, FL_ALL});
  }

  // =====================================================================
  // BSF / BSR — zero input, flag semantics, all operand sizes
  // =====================================================================
  {
    cat = "BSF/BSR";

    // BSF (0F BC /r) scans from the LSB, BSR (0F BD /r) from the MSB.  ZF
    // is set for a zero source; CF, OF, SF, AF and PF are undefined: the SDM
    // sets PF from the source's parity and clears the others, but "On some
    // older processors, the CF, OF, SF, AF, and PF flags are unmodified"
    // (Vol.2A BSF p.3-107 and BSR p.3-109, footnote 2), and the APM marks
    // all five U (Vol.3 BSF p.123, BSR p.124). Both test CPUs keep the
    // entire destination for a zero source, including the upper half in
    // the 32-bit form. Check that behavior on both fills.
    auto add = [&](const std::string &name, std::vector<u8> code, u64 rbx) {
      tests.push_back({name, cat, std::move(code), {.rbx = rbx}, FL_ZF});
    };
    add("bsf eax,ebx lsb", {0x0F, 0xBC, 0xC3}, 1);
    add("bsf eax,ebx msb", {0x0F, 0xBC, 0xC3}, 0x80000000);
    add("bsf eax,ebx zero", {0x0F, 0xBC, 0xC3}, 0);
    add("bsf rax,rbx zero", {0x48, 0x0F, 0xBC, 0xC3}, 0);
    add("bsf ax,bx zero", {0x66, 0x0F, 0xBC, 0xC3}, 0xDEAD000000000000);
    add("bsf rax,rbx bit32", {0x48, 0x0F, 0xBC, 0xC3}, 0x0000000100000000);
    add("bsf ax,bx 0x100", {0x66, 0x0F, 0xBC, 0xC3}, 0xDEAD000000000100);

    add("bsr eax,ebx lsb", {0x0F, 0xBD, 0xC3}, 1);
    add("bsr eax,ebx msb", {0x0F, 0xBD, 0xC3}, 0x80000000);
    add("bsr eax,ebx zero", {0x0F, 0xBD, 0xC3}, 0);
    add("bsr rax,rbx zero", {0x48, 0x0F, 0xBD, 0xC3}, 0);
    add("bsr rax,rbx bit63", {0x48, 0x0F, 0xBD, 0xC3}, 0x8000000000000000);
    add("bsr eax,ebx 0xFF", {0x0F, 0xBD, 0xC3}, 0xFF);

    for (bool compat : {false, true}) {
      for (u8 op : {0xBC, 0xBD}) {
        for (int bits : {16, 32, 64}) {
          if (compat && bits == 64) continue;
          auto scan = [&](std::string label, std::vector<u8> code, ArchState s,
                          int fault = -1, std::vector<u8> data = {}) {
            if (bits == 16) code.insert(code.begin(), 0x66);
            if (bits == 64) code.insert(code.begin(), 0x48);
            if (fault == 6) code.insert(code.begin(), 0xF0);
            auto name = std::format("{} {} mode{} {}", op == 0xBC ? "bsf" : "bsr",
                                    bits, compat ? 32 : 64, label);
            tests.push_back({.name = name, .category = cat, .code = std::move(code),
                             .initial = s, .flags_mask = fault >= 0 ? FL_ALL : FL_ZF,
                             .init_data = std::move(data), .expect_fault = fault >= 0,
                             .expected_vector = fault, .compat_mode = compat, .enable_paging = true});
          };
          // Every possible index. Aliasing the inputs tests both the
          // source read and the part of the old register that survives.
          for (int i = 0; i < bits; i++)
            scan(std::format("bit {}", i), {0x0F, op, 0xC0}, {.rax = 1ULL << i});
          scan("zero", {0x0F, op, 0xC3}, {.rbx = 0});
          scan("zero alias", {0x0F, op, 0xC0}, {.rax = bits == 64 ? 0 : ~0ULL << bits});

          // The low and high set bits are in different bytes. Crossing
          // the end of the mapping by just one byte must fault before
          // either the destination or the flags change.
          std::vector<u8> data(bits / 8 + 1);
          data[1] = 4;
          data.back() = 0x40;
          std::vector<u8> mem = {0x0F, op, 0x07};
          scan("misaligned", mem, {.rdi = DATA_ADDR + 1}, -1, data);
          scan("zero memory", mem, {.rdi = DATA_ADDR});
          u64 last = GUEST_MEM_SIZE - bits / 8;
          scan("at page end", mem, {.rdi = last});
          scan("crosses page", mem, {.rdi = last + 1}, 14);
          scan("lock unmapped", mem, {.rdi = GUEST_MEM_SIZE}, 6);
          if (!compat) {
            constexpr u64 noncanonical = 1ULL << 56;
            scan("noncanonical DS", mem, {.rdi = noncanonical}, 13);
            scan("noncanonical SS", {0x0F, op, 0x45, 0}, {.rbp = noncanonical}, 12);
          }
        }
      }
    }
  }

  // =====================================================================
  // BSWAP — 32-bit vs 64-bit, zero-extension
  // =====================================================================
  {
    cat = "BSWAP";

    // BSWAP EAX: 0F C8
    // 32-bit BSWAP: 12345678 -> 78563412, zero-extended to 64-bit
    tests.push_back({"bswap eax", cat, {0x0F, 0xC8},
                      {.rax = 0xDEADDEAD12345678}, FL_ALL});

    // BSWAP RAX: 48 0F C8
    tests.push_back({"bswap rax", cat, {0x48, 0x0F, 0xC8},
                      {.rax = 0x0102030405060708}, FL_ALL});

    // BSWAP with extended register R8: 49 0F C8 (REX.W+B, 0F C8+0=R8)
    tests.push_back({"bswap r8", cat, {0x49, 0x0F, 0xC8},
                      {.r8 = 0xAABBCCDDEEFF0011}, FL_ALL});

    // BSWAP R15D: 41 0F CF (REX.B, 0F C8+7)
    // 32-bit swap AABBCCDD -> DDCCBBAA, zero-extended
    tests.push_back({"bswap r15d", cat, {0x41, 0x0F, 0xCF},
                      {.r15 = 0xDEADDEADAABBCCDD}, FL_ALL});

    // BSWAP EAX where value is 0 -> stays 0
    tests.push_back({"bswap eax zero", cat, {0x0F, 0xC8},
                      {.rax = 0xDEADDEAD00000000}, FL_ALL});

    // BSWAP with value 0x01000000 -> 0x00000001
    tests.push_back({"bswap eax endian", cat, {0x0F, 0xC8},
                      {.rax = 0x01000000}, FL_ALL});

    // BSWAP AX (16-bit, 66h prefix): 66 0F C8
    // The result is undefined. Clear it before comparison, keeping all
    // unrelated register bits and flags observable.
    tests.push_back({"bswap ax (r16 undefined)", cat, {0x66, 0x0F, 0xC8},
                      {.rax = 0x0123456789ABCDEF}, FL_ALL});
    tests.back().code.insert(tests.back().code.end(), {0x66, 0xB8, 0, 0}); // mov ax,0

    // BSWAP R8W (16-bit, 66 REX.B): 66 41 0F C8
    tests.push_back({"bswap r8w (r16 undefined)", cat, {0x66, 0x41, 0x0F, 0xC8},
                      {.r8 = 0xFEDCBA9876543210}, FL_ALL});
    tests.back().code.insert(tests.back().code.end(), {0x66, 0x41, 0xB8, 0, 0}); // mov r8w,0

    // REX.R has no effect on the register embedded in the opcode.
    tests.push_back({"bswap edi REX.R", cat, {0x44, 0x0F, 0xCF}, {.rdi = 0x0123456789ABCDEF}});
    tests.push_back({"bswap r9 REX.W overrides 66", cat, {0x66, 0x49, 0x0F, 0xC9},
                     {.r9 = 0x0123456789ABCDEF}});
    for (bool compat : {false, true}) {
      tests.push_back({.name = compat ? "lock bswap compat" : "lock bswap long",
                       .category = cat, .code = {0xF0, 0x0F, 0xC8},
                       .expect_fault = true, .expected_vector = 6, .compat_mode = compat});
      // Check the additional iced-x86 form BSWAP_R16 directly. The
      // manuals leave only the low 16 bits of the result undefined.
      tests.push_back({.name = compat ? "bswap ax compat" : "bswap ax long",
                       .category = cat, .code = {0x66, 0x0F, 0xC8},
                       .initial = {.rax = 0x0123456789ABCDEF}, .compat_mode = compat});
      tests.back().undefined.gpr[0] = 0xFFFF;
    }
  }

  // =====================================================================
  // XCHG — register sizes, implicit RAX forms, extended registers
  // =====================================================================
  {
    cat = "XCHG";

    // XCHG EAX, EBX: 93 (opcode 90+3)
    // 32-bit: swaps and zero-extends both
    tests.push_back({"xchg eax,ebx", cat, {0x93},
                      {.rax = 0xDEAD000011111111, .rbx = 0xBEEF000022222222}, FL_ALL});

    // XCHG RAX, RBX: 48 93 (REX.W + 90+3)
    tests.push_back({"xchg rax,rbx", cat, {0x48, 0x93},
                      {.rax = 0x1111111111111111, .rbx = 0x2222222222222222}, FL_ALL});

    // XCHG AX, BX: 66 93
    // 16-bit: only swaps low 16 bits
    tests.push_back({"xchg ax,bx", cat, {0x66, 0x93},
                      {.rax = 0xDEAD0000BEEF1111, .rbx = 0x1234567800002222}, FL_ALL});

    // XCHG R8D, EAX: 41 90 (REX.B extends opcode register)
    tests.push_back({"xchg r8d,eax", cat, {0x41, 0x90},
                      {.rax = 0xDEAD000011111111, .r8 = 0xBEEF000022222222}, FL_ALL});

    // XCHG RAX, R8: 49 90 (REX.W+B)
    tests.push_back({"xchg rax,r8", cat, {0x49, 0x90},
                      {.rax = 0xAAAAAAAAAAAAAAAA, .r8 = 0xBBBBBBBBBBBBBBBB}, FL_ALL});

    // XCHG r/m form: 87 C3 = XCHG EBX, EAX (ModRM)
    tests.push_back({"xchg ebx,eax modrm", cat, {0x87, 0xC3},
                      {.rax = 0x11111111, .rbx = 0x22222222}, FL_ALL});

    // XCHG r/m8: 86 D8 = XCHG AL, BL
    tests.push_back({"xchg al,bl", cat, {0x86, 0xD8},
                      {.rax = 0xDEAD0000BEEF00AA, .rbx = 0x1234567800000055}, FL_ALL});
  }

  // =====================================================================
  // MOVSX / MOVSXD — sign-extension edge cases
  // =====================================================================
  {
    cat = "MOVSX/MOVSXD";

    // MOVSX EAX, BL: 0F BE C3 (sign-extend byte to dword)
    // BL=0x80 -> EAX=0xFFFFFF80, zero-extended to 64-bit
    tests.push_back({"movsx eax,bl neg", cat, {0x0F, 0xBE, 0xC3},
                      {.rbx = 0x0000000000000080}, FL_ALL});

    // MOVSX EAX, BL: BL=0x7F -> EAX=0x0000007F
    tests.push_back({"movsx eax,bl pos", cat, {0x0F, 0xBE, 0xC3},
                      {.rbx = 0x000000000000007F}, FL_ALL});

    // MOVSX RAX, BL: 48 0F BE C3 (sign-extend byte to qword)
    // -1 signed byte
    tests.push_back({"movsx rax,bl neg", cat, {0x48, 0x0F, 0xBE, 0xC3},
                      {.rbx = 0x00000000000000FF}, FL_ALL});

    // MOVSX EAX, BX: 0F BF C3 (sign-extend word to dword)
    // -32768 signed word
    tests.push_back({"movsx eax,bx neg", cat, {0x0F, 0xBF, 0xC3},
                      {.rbx = 0x0000000000008000}, FL_ALL});

    // MOVSX RAX, BX: 48 0F BF C3 (sign-extend word to qword)
    tests.push_back({"movsx rax,bx neg", cat, {0x48, 0x0F, 0xBF, 0xC3},
                      {.rbx = 0x0000000000008000}, FL_ALL});

    // MOVSXD RAX, EBX: 48 63 C3 (sign-extend dword to qword)
    // -2147483648 signed dword
    tests.push_back({"movsxd rax,ebx neg", cat, {0x48, 0x63, 0xC3},
                      {.rbx = 0x0000000080000000}, FL_ALL});

    // MOVSXD RAX, EBX: positive value
    tests.push_back({"movsxd rax,ebx pos", cat, {0x48, 0x63, 0xC3},
                      {.rbx = 0x000000007FFFFFFF}, FL_ALL});

    // MOVSXD without REX.W (63 C3): acts as MOV EAX, EBX
    tests.push_back({"movsxd eax,ebx no-rex.w", cat, {0x63, 0xC3},
                      {.rbx = 0x0000000080000000}, FL_ALL});

    // MOVSX with R8-R15: 41 0F BE C0 = MOVSX EAX, R8B
    // -2 signed byte
    // Actually: 41 0F BE C0: REX.B, MOVSX EAX, r/m8 where rm=0+B=R8B
    tests.push_back({"movsx eax,r8b neg", cat, {0x41, 0x0F, 0xBE, 0xC0},
                      {.r8 = 0x00000000000000FE}, FL_ALL});
  }

  // =====================================================================
  // BT/BTS/BTR/BTC — register and immediate forms
  // =====================================================================
  {
    cat = "BT/BTC";

    // BT r64, r64: 48 0F A3 D8 = BT RAX, RBX (test bit RBX in RAX)
    // Sets CF = bit at position (RBX mod 64)
    tests.push_back({"bt rax,rbx bit0 set", cat, {0x48, 0x0F, 0xA3, 0xD8},
                      {.rax = 0x0000000000000001, .rbx = 0}, FL_CF_ZF});

    // test bit 1 (not set)
    tests.push_back({"bt rax,rbx bit1 clear", cat, {0x48, 0x0F, 0xA3, 0xD8},
                      {.rax = 0x0000000000000001, .rbx = 1}, FL_CF_ZF});

    // BT r32, r32: 0F A3 D8 = BT EAX, EBX (bit index mod 32)
    tests.push_back({"bt eax,ebx bit31 set", cat, {0x0F, 0xA3, 0xD8},
                      {.rax = 0x80000000, .rbx = 31}, FL_CF_ZF});

    // BTS r64, r64: 48 0F AB D8 = BTS RAX, RBX (set bit)
    tests.push_back({"bts rax,rbx bit5", cat, {0x48, 0x0F, 0xAB, 0xD8},
                      {.rax = 0, .rbx = 5}, FL_CF_ZF});

    // BTR r64, r64: 48 0F B3 D8 = BTR RAX, RBX (reset bit)
    tests.push_back({"btr rax,rbx bit63", cat, {0x48, 0x0F, 0xB3, 0xD8},
                      {.rax = 0xFFFFFFFFFFFFFFFF, .rbx = 63}, FL_CF_ZF});

    // BTC r64, r64: 48 0F BB D8 = BTC RAX, RBX (complement bit)
    tests.push_back({"btc rax,rbx bit10", cat, {0x48, 0x0F, 0xBB, 0xD8},
                      {.rax = 0, .rbx = 10}, FL_CF_ZF});

    // BT r/m, imm8 (Group 8): 0F BA /4 ib
    // 48 0F BA E0 3F: BT RAX, 63
    tests.push_back({"bt rax,63 imm", cat, {0x48, 0x0F, 0xBA, 0xE0, 0x3F},
                      {.rax = 0x8000000000000000}, FL_CF_ZF});

    // BTS r/m, imm8: 48 0F BA E8 00 = BTS RAX, 0
    tests.push_back({"bts rax,0 imm", cat, {0x48, 0x0F, 0xBA, 0xE8, 0x00},
                      {.rax = 0}, FL_CF_ZF});

    // BTR r/m, imm8: 48 0F BA F0 1F = BTR RAX, 31
    tests.push_back({"btr rax,31 imm", cat, {0x48, 0x0F, 0xBA, 0xF0, 0x1F},
                      {.rax = 0xFFFFFFFFFFFFFFFF}, FL_CF_ZF});

    // BTC r/m, imm8: 0F BA F8 07 = BTC EAX, 7
    tests.push_back({"btc eax,7 imm", cat, {0x0F, 0xBA, 0xF8, 0x07},
                      {.rax = 0x80}, FL_CF_ZF});

    // BT with bit index >= operand size (wraps via mod): BT EAX, EBX where EBX=32
    // Should test bit 32 mod 32 = bit 0
    tests.push_back({"bt eax,ebx wrap32", cat, {0x0F, 0xA3, 0xD8},
                      {.rax = 0x00000001, .rbx = 32}, FL_CF_ZF});
  }

  // =====================================================================
  // MOVBE — byte-swap load/store (0F 38 F0/F1)
  // =====================================================================
  if (host_has(feature::MOVBE)) {
    cat = "MOVBE";

    // MOVBE EAX, [RDI]: 0F 38 F0 07 (load 32-bit, byte-swap)
    // Memory: 01 02 03 04 -> EAX = 0x01020304 (big-endian to little-endian)
    {
      std::vector<u8> data = {0x01, 0x02, 0x03, 0x04, 0, 0, 0, 0};
      tests.push_back({"movbe eax,[rdi]", cat, {0x0F, 0x38, 0xF0, 0x07},
                        {.rdi = DATA_ADDR},
                        FL_ALL, 0, false, data, 0});
    }

    // MOVBE RAX, [RDI]: 48 0F 38 F0 07 (load 64-bit, byte-swap)
    {
      std::vector<u8> data = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
      tests.push_back({"movbe rax,[rdi]", cat, {0x48, 0x0F, 0x38, 0xF0, 0x07},
                        {.rdi = DATA_ADDR},
                        FL_ALL, 0, false, data, 0});
    }

    // MOVBE AX, [RDI]: 66 0F 38 F0 07 (load 16-bit, byte-swap)
    {
      std::vector<u8> data = {0xAB, 0xCD, 0, 0, 0, 0, 0, 0};
      tests.push_back({"movbe ax,[rdi]", cat, {0x66, 0x0F, 0x38, 0xF0, 0x07},
                        {.rdi = DATA_ADDR},
                        FL_ALL, 0, false, data, 0});
    }

    // MOVBE [RDI], EAX: 0F 38 F1 07 (store 32-bit, byte-swap)
    // Should store 04 03 02 01
    tests.push_back({"movbe [rdi],eax", cat, {0x0F, 0x38, 0xF1, 0x07},
                      {.rax = 0x01020304, .rdi = DATA_ADDR},
                      FL_ALL, 0, false, {}, 4});

    // MOVBE [RDI], RAX: 48 0F 38 F1 07 (store 64-bit, byte-swap)
    tests.push_back({"movbe [rdi],rax", cat, {0x48, 0x0F, 0x38, 0xF1, 0x07},
                      {.rax = 0x0102030405060708, .rdi = DATA_ADDR},
                      FL_ALL, 0, false, {}, 8});

    // MOVBE [RDI], AX: 66 0F 38 F1 07 (store 16-bit, byte-swap)
    tests.push_back({"movbe [rdi],ax", cat, {0x66, 0x0F, 0x38, 0xF1, 0x07},
                      {.rax = 0xDEADDEAD0000ABCD, .rdi = DATA_ADDR},
                      FL_ALL, 0, false, {}, 2});
  }

  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, ArchState state,
                   int vector = -1, u64 flags = FL_ALL) -> TestCase & {
      tests.push_back({.name = std::format("{} {}", compat ? 32 : 64, name), .category = cat,
                       .code = std::move(code), .initial = state, .flags_mask = flags,
                       .expect_fault = vector >= 0, .expected_vector = vector,
                       .compat_mode = compat, .enable_paging = true});
      return tests.back();
    };
    constexpr u64 bad = 0x0200000000000000; // noncanonical even with LA57

    // The model's extended CPUID profile includes LAHF/SAHF. Vary
    // reserved AH bits as well as all five inputs. OF follows the fill.
    cat = "SAHF and SALC";
    if (compat || host_has(0x80000001, 0, CPUID_ECX, 0)) {
      for (u64 ah = 0; ah < 256; ++ah)
        add(std::format("sahf ah={:02x}", ah), {0x9e},
            {.rax = 0x12345678876500a5 | (ah << 8)});
      if (!compat) add("sahf with REX", {0x4f, 0x9e}, {.rax = 0x9137});
    }
    add("lock sahf", {0xf0, 0x9e}, {}, 6);
    // The two fills set CF to 0 and 1 and vary all preserved flags.
    add("salc or udb", {0xd6}, {.rax = 0x1234567887654321}, compat ? -1 : 6);
    add("lock salc", {0xf0, 0xd6}, {}, 6);

    // SETcc ignores ModR/M.reg. Cover the five input flags, varying
    // AF separately with the register fill. Memory writes change the
    // middle byte of a three-byte pattern even when the result is zero.
    cat = "SETcc flags";
    constexpr u64 inputs = FL_ARITH & ~FL_AF;
    for (u8 op = 0x90; op <= 0x9f; ++op) {
      for (u64 f = inputs;; f = (f - 1) & inputs) {
        std::string name = std::format("{:02x} flags={:#x}", op, f);
        u8 digit = ((f & FL_CF) | ((f & FL_PF) >> 1) | ((f & FL_ZF) >> 4)) << 3;
        u64 flags = initial_flags(inputs, f);
        add(name + " high byte", {0x0f, op, u8(0xc4 | digit | (op & 3))},
            {.rax = 0x5a00, .rbx = 0x6900, .rcx = 0x9600, .rdx = 0xa500, .rflags = flags});
        add(name + " m8", {0x0f, op, u8(digit | 7)},
            {.rdi = DATA_ADDR + 1, .rflags = flags}).init_data = {0x71, 0xa5, 0x8e};
        if (!f) break;
      }
      if (!compat) {
        add(std::format("{:02x} low byte with REX", op), {0x40, 0x0f, op, u8(0xc4 | (op & 3))},
            {.rsi = 0x91, .rdi = 0x92, .rbp = 0x93, .rsp = STACK_TOP - 128});
        add(std::format("{:02x} r15b", op), {0x4f, 0x0f, op, 0xff}, {.r15 = 0x87654321});
      }
      add(std::format("{:02x} unmapped", op), {0x0f, op, 7}, {.rdi = GUEST_MEM_SIZE}, 14);
      add(std::format("{:02x} lock", op), {0xf0, 0x0f, op, 7}, {.rdi = GUEST_MEM_SIZE}, 6);
    }
    if (compat) {
      add("setc through read-only CS", {0x2e, 0x0f, 0x92, 7}, {.rdi = DATA_ADDR}, 13);
    } else {
      add("setc noncanonical DS", {0x0f, 0x92, 7}, {.rdi = bad}, 13);
      add("setc noncanonical SS", {0x0f, 0x92, 0x45, 0}, {.rbp = bad}, 12);
    }

    cat = "LAHF bits";
    // All 32 assignments to SF, ZF, AF, PF and CF. The two fills vary OF.
    constexpr u64 mask = FL_ARITH & ~FL_OF;
    for (u64 f = mask;; f = (f - 1) & mask) {
      add(std::format("lahf flags={:#x}", f), {0x9F}, {.rflags = initial_flags(mask, f)});
      if (!f) break;
    }
    if (!compat) add("lahf with REX", {0x4F, 0x9F}, {.rax = 0x9182736455463728});
    add("lock lahf", {0xF0, 0x9F}, {}, 6);

    // SDM Tables 3-57 and 3-58. Compute offsets without applying
    // segment bases, checking canonicality or accessing a data page.
    cat = "LEA sizes";
    for (int os : {16, 32, 64}) {
      if (compat && os == 64) continue;
      for (bool addr : {false, true}) {
        int as = compat ? (addr ? 16 : 32) : (addr ? 32 : 64);
        auto lea = [&](std::string name, std::initializer_list<u8> bytes, ArchState s) {
          std::vector<u8> code;
          if (addr) code.push_back(0x67);
          if (os == 16) code.push_back(0x66);
          if (os == 64) code.push_back(0x48);
          code.push_back(0x8D);
          code.insert(code.end(), bytes);
          add(std::format("lea o{} a{} {}", os, as, name), std::move(code), s);
        };
        if (as == 16) {
          for (u8 rm = 0; rm < 8; rm++)
            lea(std::format("rm{} disp8", rm), {u8(0x40 | rm), 0xF0},
                {.rbx = 0xFFFF8000, .rsi = 0x8802, .rdi = 3, .rbp = 0x7FFF});
          lea("disp16", {0x06, 0xFA, 0xFF}, {});
        } else {
          lea("scaled", {0x44, 0x8B, 0xF0}, {.rbx = bad | 0xFFFFFFF0, .rcx = 0x1234});
          lea("disp32", {0x05, 0x34, 0x12, 0xF0, 0xFF}, {});
        }
      }
    }
    if (!compat && host_has(feature::FSGSBASE))
      add("wrfsbase rbx; lea rax,fs:[rdi]",
          {0xF3, 0x48, 0x0F, 0xAE, 0xD3, 0x64, 0x48, 0x8D, 0x07},
          {.rbx = DATA_ADDR, .rdi = 0x123});
    add("lea register", {0x8D, 0xC1}, {}, 6);
    add("lock lea", {0xF0, 0x8D, 0x07}, {.rdi = GUEST_MEM_SIZE}, 6);

    cat = "LEAVE stack";
    for (bool word : {false, true}) for (bool addr : {false, true}) {
      std::vector<u8> code;
      if (addr) code.push_back(0x67);
      if (word) code.push_back(0x66);
      code.push_back(0xC9);
      int os = word ? 16 : compat ? 32 : 64;
      auto label = std::format("leave o{} addr override={}", os, addr);
      add(label, code, {.rbp = DATA_ADDR + 1}).init_data = {0,1,2,3,4,5,6,7,8};
      add(label + " #PF", code, {.rbp = GUEST_MEM_SIZE - os / 8 + 1}, 14);
      if (!compat) add(label + " #SS", code, {.rbp = bad}, 12);
    }
    add("lock leave", {0xF0, 0xC9}, {.rbp = GUEST_MEM_SIZE}, 6);

    // SDM p. 3-565 and APM Vol. 3 §1.2.5. Check every listed
    // instruction, the corresponding register encoding and a write
    // fault. Keep each unaligned access within one cache line.
    cat = "LOCK legality";
    auto lock = [&](std::string name, std::vector<u8> opcode, int reg,
                    u64 flags = FL_ALL, int imm = -1) {
      auto encode = [&](u8 rm) {
        std::vector<u8> code = {0xF0};
        code.insert(code.end(), opcode.begin(), opcode.end());
        code.push_back(u8((reg << 3) | rm));
        if (imm >= 0) code.push_back(imm);
        return code;
      };
      bool pair = opcode.back() == 0xC7;
      ArchState s = {.rax = 3, .rbx = 9, .rcx = 5, .rdx = 4,
                     .rdi = DATA_ADDR + (pair ? 0 : 1)};
      add(name + " memory", encode(7), s, -1, flags).init_data =
          {3,0xBB,0x66,0x77,0x88,0x99,0xAA,0xBB};
      add(name + " register", encode(0xC7), s, 6);
      s.rdi = GUEST_MEM_SIZE;
      add(name + " write #PF", encode(7), s, 14);
    };
    constexpr const char *alu[] = {"add", "or", "adc", "sbb", "and", "sub", "xor"};
    for (int i = 0; i < 7; i++) {
      u64 flags = i == 1 || i == 4 || i == 6 ? FL_NO_AF : FL_ALL;
      lock(alu[i], {u8(i * 8 + 1)}, 1, flags);
      lock(std::string(alu[i]) + " imm8", {0x83}, i, flags, 0x80);
      add(std::string(alu[i]) + " memory source", {0xF0, u8(i * 8 + 3), 0x0F},
          {.rdi = GUEST_MEM_SIZE}, 6);
    }
    lock("inc", {0xFE}, 0);
    lock("dec", {0xFF}, 1);
    lock("not", {0xF6}, 2);
    lock("neg", {0xF7}, 3);
    lock("xchg", {0x87}, 1);
    lock("xadd", {0x0F, 0xC0}, 1);
    lock("cmpxchg", {0x0F, 0xB1}, 1);
    lock("cmpxchg8b", {0x0F, 0xC7}, 1);
    if (!compat && host_has(feature::CX16)) lock("cmpxchg16b", {0x48, 0x0F, 0xC7}, 1);
    lock("bts", {0x0F, 0xAB}, 1, FL_CF_ZF);
    lock("btr", {0x0F, 0xB3}, 1, FL_CF_ZF);
    lock("btc", {0x0F, 0xBB}, 1, FL_CF_ZF);
    for (int i = 5; i <= 7; i++)
      lock(std::format("group8 /{}", i), {0x0F, 0xBA}, i, FL_CF_ZF, 5);
    add("lock bt", {0xF0, 0x0F, 0xBA, 0x27, 5}, {.rdi = GUEST_MEM_SIZE}, 6);
    add("lock test", {0xF0, 0xF6, 0x07, 1}, {.rdi = GUEST_MEM_SIZE}, 6);
    add("lock call", {0xF0, 0xFF, 0x17}, {.rdi = GUEST_MEM_SIZE}, 6);
    add("lock nop", {0xF0, 0x90}, {}, 6);

    // LODS leaves flags unchanged. The last completed load and
    // updates to the count and index must survive a later #PF.
    cat = "LODS index";
    std::vector<u8> data(64);
    for (int i = 0; i < 64; i++) data[i] = 0x80 + i;
    for (int n : {1, 2, 4, 8}) {
      if (compat && n == 8) continue;
      for (bool addr : {false, true}) for (bool df : {false, true}) {
        auto encode = [&](bool rep) {
          std::vector<u8> code;
          if (rep) code.push_back(0xF3);
          if (addr) code.push_back(0x67);
          if (n == 2) code.push_back(0x66);
          if (n == 8) code.push_back(0x48);
          code.push_back(n == 1 ? 0xAC : 0xAD);
          return code;
        };
        auto name = std::format("lods{} 67={} DF={}", 8 * n, addr, df);
        u64 hi = !addr ? 0 : compat ? 0xCDEF0000 : 0x1234567800000000;
        ArchState s = {.rcx = hi | 3, .rsi = hi | (DATA_ADDR + 24),
                       .rflags = initial_flags() | (df ? FL_DF : 0)};
        if (compat && addr) {
          // The flat guest has no mappings below 10000h.
          add(name + " #PF", encode(false), s, 14);
        } else {
          add(name, encode(false), s).init_data = data;
          add(name + " rep", encode(true), s).init_data = data;
          s.rsi = hi | (df ? CODE_ADDR : GUEST_MEM_SIZE - n);
          add(name + " rep #PF second", encode(true), s, 14);
        }
        s.rcx = hi;
        s.rsi = hi | GUEST_MEM_SIZE;
        add(name + " rep zero", encode(true), s);
      }
    }
    add("lock lodsb", {0xF0, 0xAC}, {.rsi = GUEST_MEM_SIZE}, 6);
    if (!compat) {
      add("lodsw #GP", {0x66, 0xAD}, {.rsi = bad}, 13);
      if (host_has(feature::FSGSBASE))
        add("wrfsbase rbx; fs lodsd", {0xF3,0x48,0x0F,0xAE,0xD3, 0x64,0xAD},
            {.rbx = DATA_ADDR, .rsi = 4}).init_data = data;
    }

    // E0–E2. A taken branch skips MOV AL,55h. The first code page
    // starts at 10000h, so a 16-bit target faults on the next fetch.
    cat = "LOOP sizes";
    for (u8 op : {0xE0, 0xE1, 0xE2}) {
      for (bool addr : {false, true}) for (bool word : {false, true})
      for (bool rex : {false, true}) {
        if (compat && rex) continue;
        std::vector<u8> code;
        if (addr) code.push_back(0x67);
        if (word) code.push_back(0x66);
        if (rex) code.push_back(0x48);
        code.insert(code.end(), {op, 2, 0xB0, 0x55});
        u64 mask = compat ? (addr ? 0xFFFF : 0xFFFFFFFF) : (addr ? 0xFFFFFFFF : ~0ULL);
        for (u64 count : {0ULL, 1ULL, 2ULL, 0x10001ULL, 0x100000001ULL}) {
          ArchState s = {.rcx = count};
          bool zf = s.rflags & FL_ZF;
          bool take = (count & mask) != 1 && (op == 0xE2 || zf == (op == 0xE1));
          bool wrap = word && (compat || (amd_host() && !rex));
          add(std::format("loop {:02x} 67={} 66={} W={} count={:#x}", op, addr, word, rex, count),
              code, s, take && wrap ? 14 : -1);
        }
      }
      add(std::format("loop {:02x} backward", op), {op, 0xFE}, {.rcx = 2});
      add(std::format("lock loop {:02x}", op), {0xF0, op, 0}, {.rcx = 2}, 6);
    }

    cat = "LZCNT inputs";
    if (host_has(feature::LZCNT)) for (int os : {16, 32, 64}) {
      if (compat && os == 64) continue;
      auto encode = [&](u8 rm) {
        std::vector<u8> code = {0xF3};
        if (os == 16) code.push_back(0x66);
        if (os == 64) code.push_back(0x48);
        code.insert(code.end(), {0x0F, 0xBD, rm});
        return code;
      };
      for (int bit = -1; bit < os; bit++) {
        u64 src = bit < 0 ? 0 : 1ULL << bit;
        auto name = std::format("lzcnt{} bit={}", os, bit);
        add(name + " reg", encode(0xC1), {.rcx = src}, -1, FL_CF_ZF);
        auto &m = add(name + " memory", encode(7), {.rdi = DATA_ADDR + 1}, -1, FL_CF_ZF);
        m.init_data.resize(9);
        memcpy(m.init_data.data() + 1, &src, sizeof(src));
      }
      add(std::format("lzcnt{} #PF", os), encode(7), {.rdi = GUEST_MEM_SIZE - os / 8 + 1}, 14);
      add(std::format("lzcnt{} alias", os), encode(0xC0), {.rax = 0xDEADBEEF00000080},
          -1, FL_CF_ZF);
    }
    add("lock lzcnt", {0xF0, 0xF3, 0x0F, 0xBD, 0x07}, {.rdi = GUEST_MEM_SIZE}, 6);
  }
}
