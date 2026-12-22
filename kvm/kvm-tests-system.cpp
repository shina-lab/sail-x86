#include "kvm-harness.h"
#include <cpuid.h>

// SLDT, STR and SMSW always store a word to memory. A register
// destination uses the selected operand size, including REX.W.
static void add_selector_store_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) {
    for (int op : {0, 1, 4}) {
      const char *mnemonic = op == 0 ? "sldt" : op == 1 ? "str" : "smsw";
      for (int bits : {16, 32, 64}) {
        if (compat && bits == 64) continue;
        auto add = [&](std::string name, u8 rm, u64 addr = DATA_ADDR, int fault = -1, u8 rex = 0) {
          TestCase t{std::format("{} {}{} {}", compat ? 32 : 64, mnemonic, bits, name), "System store"};
          if (bits == 16) t.code.push_back(0x66);
          if (bits == 64) rex |= 0x48;
          if (rex) t.code.push_back(rex);
          t.code.insert(t.code.end(), {0x0f, u8(op == 4), u8(rm | (op << 3))});
          if (rm == 0x45) t.code.push_back(0);
          t.initial.rax = 0x89abcdef12345678;
          t.initial.r8 = 0x7654321089abcdef;
          t.initial.rdi = t.initial.rbp = addr;
          t.init_data.assign(16, 0xa5);
          t.compat_mode = compat;
          t.enable_paging = true;
          t.expect_fault = fault >= 0;
          t.expected_vector = fault;
          // SDM Vol. 2B p. 4-659 leaves just the upper word of a
          // completed non-64-bit SMSW r32 undefined. APM Vol. 3
          // p. 479 specifies all 32 bits.
          if (compat && op == 4 && bits == 32 && rm >= 0xc0 && fault < 0 && !amd_host())
            t.undefined.gpr[rm & 7] = 0xffff0000U;
          tests.push_back(std::move(t));
        };
        add("reg", 0xc0);
        if (op == 4 && bits == 32) {
          add("ecx", 0xc1);
          add("lock ecx", 0xc1, DATA_ADDR, 6);
          auto &code = tests.back().code;
          code.insert(code.begin(), 0xf0);
        }
        if (!compat) {
          add("REX.B", 0xc0, DATA_ADDR, -1, 0x41);
          add("REX.R", 0xc0, DATA_ADDR, -1, 0x44);
          add("noncanonical DS", 7, 0x0100000000000000, 13);
          add("noncanonical SS", 0x45, 0x0100000000000000, 12);
        }
        add("mem", 7, DATA_ADDR + 1);
        add("last word", 7, GUEST_MEM_SIZE - 2);
        add("split", 7, GUEST_MEM_SIZE - 1, 14);
        add("locked", 7, GUEST_MEM_SIZE, 6);
        auto &code = tests.back().code;
        code.insert(code.begin(), 0xf0);
        if (op != 4) {
          add("RPL=3", 0xc0);
          auto &t = tests.back();
          t.initial.rbx = op == 0 ? 3 : 0x1b;
          t.code.insert(t.code.begin(), {0x0f, 0, u8(op == 0 ? 0xd3 : 0xdb)});
        }
      }
    }
    // The default XCR0 has neither tile component enabled on any host.
    tests.push_back({.name = compat ? "32 sttilecfg" : "64 sttilecfg",
                     .category = "STTILECFG disabled", .code = {0xc4,0xe2,0x79,0x49,7},
                     .initial = {.rdi = GUEST_MEM_SIZE}, .expect_fault = true, .expected_vector = 6,
                     .compat_mode = compat, .enable_paging = true});
    for (bool lock : {false, true}) {
      TestCase t{std::string(compat ? "32 " : "64 ") + (lock ? "lock stui" : "stui"),
                 "System store", {0xf3,0x0f,1,0xef}};
      if (lock) t.code.insert(t.code.begin(), 0xf0);
      t.compat_mode = compat;
      t.expect_fault = true;
      t.expected_vector = 6;
      tests.push_back(std::move(t));
    }
  }
}

static void add_invalidate_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, ArchState input, int fault = -1) {
      tests.push_back({.name = (compat ? "32 " : "64 ") + name,
                       .category = "System invalidate", .code = std::move(code), .initial = input,
                       .expect_fault = fault >= 0, .expected_vector = fault,
                       .compat_mode = compat, .enable_paging = true});
    };
    add("INVD", {0x0F,0x08}, {});
    add("LOCK INVD", {0xF0,0x0F,0x08}, {}, 6);
    // INVLPG computes the address without reading the addressed byte
    // (SDM Vol. 2A p. 3-485, Vol. 3A §4.5.4 and Vol. 3C p. 30-6).
    add("INVLPG unmapped", {0x0F,0x01,0x3F}, {.rdi = GUEST_MEM_SIZE});
    add("INVLPG address override", {0x67,0x0F,0x01,0x3F},
        compat ? ArchState{.rbx = 0xFFFE} : ArchState{.rdi = 0x0000800000000000});
    add("LOCK INVLPG", {0xF0,0x0F,0x01,0x3F}, {.rdi = GUEST_MEM_SIZE}, 6);
    if (compat) {
      add("INVLPG null DS", {0x8E,0xD8, 0x0F,0x01,0x3F}, {.rax = 0, .rdi = DATA_ADDR});
    } else {
      add("INVLPG noncanonical DS", {0x0F,0x01,0x3F}, {.rdi = 0x0000800000000000});
      add("INVLPG noncanonical SS", {0x0F,0x01,0x7D,0}, {.rbp = 0x0100000000000000});
    }
    // SDM Vol. 2A pp. 3-487–489 and APM Vol. 3 pp. 401–402.
    const std::vector<u8> opcode{0x66,0x0F,0x38,0x82,0x07};
    add("INVPCID register", {0x66,0x0F,0x38,0x82,0xC7}, {}, 6);
    add("LOCK INVPCID", {0xF0,0x66,0x0F,0x38,0x82,0x07}, {.rax = 2, .rdi = GUEST_MEM_SIZE}, 6);
    if (!host_has(feature::INVPCID)) {
      add("INVPCID disabled", opcode, {.rax = 2, .rdi = GUEST_MEM_SIZE}, 6);
      continue;
    }

    auto descriptor = [&](u64 type, u64 low, u64 high, int vec = -1) {
      add(std::format("INVPCID type={:#x} low={:#x} high={:#x}", type, low, high),
          opcode, {.rax = type, .rdi = DATA_ADDR + 1}, vec);
      auto &data = tests.back().init_data;
      data.resize(17);
      memcpy(&data[1], &low, 8);
      memcpy(&data[9], &high, 8);
    };
    // The descriptor can be unaligned. Type 0 checks its target
    // against the CPU width even on the four-level guest page tables.
    for (u64 type : {0, 1, 2, 3}) {
      descriptor(type, 0, 0xFFFF800000000000);
      descriptor(type, 0xFFF, 0, type < 2 ? 13 : -1);
      descriptor(type, 0x1000, 0, 13);
      descriptor(type, 0x8000000000000000, 0, 13);
      descriptor(type, 0, 0x0000800000000000, type == 0 && !host_has(feature::LA57) ? 13 : -1);
      descriptor(type, 0, 0x0100000000000000, type == 0 ? 13 : -1);
    }
    // SDM Vol. 3A §5.10.1. PCIDE may be set in compatibility mode.
    if (host_has(1, 0, CPUID_ECX, 17)) {
      for (u64 type : {0, 1}) {
        descriptor(type, 0xABC, 0);
        tests.back().cr4_override = guest_cr4() | (1ULL << 17);
      }
    }
    descriptor(4, 0, 0, 13);
    descriptor(0x10000, 0, 0, 13);
    descriptor(0x100000002, 0, 0, compat ? -1 : 13);
    add("INVPCID last descriptor", opcode, {.rax = 2, .rdi = GUEST_MEM_SIZE - 16});
    add("INVPCID descriptor crossing page", opcode, {.rax = 2, .rdi = GUEST_MEM_SIZE - 15}, 14);
    // Invalid types fault before the memory access on both hosts.
    add("INVPCID invalid type and unmapped", opcode, {.rax = 4, .rdi = GUEST_MEM_SIZE}, 13);
    if (!compat) {
      // Here the address of the descriptor is noncanonical for paging.
      add("INVPCID noncanonical DS", opcode, {.rax = 2, .rdi = 0x0000800000000000}, 13);
      add("INVPCID noncanonical SS", {0x66,0x0F,0x38,0x82,0x45,0},
          {.rax = 2, .rbp = 0x0000800000000000}, 12);
    }
  }
}

// RDMSR and RDTSC clear EAX and EDX's upper halves. Keep the halves
// with BSWAP and MOV so all flags can be compared despite the two clocks.
static void add_register_read_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, ArchState init = {},
                   int vector = -1) -> TestCase & {
      tests.push_back({.name = std::format("{} {}", compat ? 32 : 64, name),
                       .category = "Register reads", .code = std::move(code),
                       .initial = init, .expect_fault = vector >= 0, .expected_vector = vector,
                       .compat_mode = compat, .enable_paging = true});
      return tests.back();
    };

    // APM Vol. 3 pp. 652–653. Check the shared CPUID feature bits,
    // including MSR, independently of the guest's family and model.
    for (u32 leaf : {1u, 0x80000001u})
      add(std::format("cpuid {:x} shared EDX bits", leaf),
          {0x0F,0xA2, 0x31,0xC0, 0x31,0xC9, 0x31,0xDB, 0x81,0xE2,0xFF,0xF3,0x83,0x01},
          {.rax = leaf});
    for (u8 op : {0x31, 0x32, 0x33})
      add(std::format("lock 0f {:02x}", op), {0xF0,0x0F,op}, {}, 6);
    add("rdpmc bad counter PCE=1", {0x0F,0x33}, {.rcx = 0x12345678}, 13).cr4_override =
        guest_cr4() | (1ULL << 8);
    // Include holes inside the VMX bitmap ranges. C0000104h is
    // AMD's TSC_RATIO MSR and is available in the AMD guest.
    for (u32 msr : {0x493u, 0x562u, 0x8FFu, 0xD9Fu,
                    0xFFFFFFFFu, 0xCAFEBABEu, 0x400000FFu, 0xC0002000u,
                    0xDA1u, 0x1FFEu, 0x1FFFu, 0xC000007Fu, 0xC0000085u,
                    0xC00000FFu, 0xC0001FFEu, 0xC0001FFFu}) {
      for (bool wr : {false, true})
        add(std::format("{} reserved MSR {:x}", wr ? "write" : "read", msr),
            {0x0F,u8(wr ? 0x30 : 0x32)}, {.rax = 0, .rcx = msr, .rdx = 0}, 13);
    }
    for (u32 msr : {0x1Bu, 0xFEu, 0x277u})
      add(std::format("rdmsr reset value {:x}", msr), {0x0F,0x32}, {.rcx = msr});
    add("rdmsr EFER high RCX", {0x0F,0x32}, {.rcx = 0x12345678C0000080});
    add("rdmsr STAR", {0x66,0x0F,0x32}, {.rcx = 0xC0000081}).msrs =
        {{0xC0000081, 0x0043001000001234ULL}};
    add("rdmsrlist unavailable", {0xF2,0x0F,0x01,0xC6},
        {.rcx = 1, .rsi = GUEST_MEM_SIZE, .rdi = DATA_ADDR}, 6);
    add("rdssp disabled", {0xF3,0x0F,0x1E,0xC8}, {.rax = 0xFEDCBA9876543210});
    add("lock rdssp", {0xF0,0xF3,0x0F,0x1E,0xC8}, {}, 6);
    if (host_has(feature::RDPID)) {
      for (bool prefix : {false, true}) {
        std::vector<u8> code = {0xF3,0x0F,0xC7,0xFB};
        if (prefix) code.insert(code.begin(), 0x66);
        auto &t = add(prefix ? "rdpid 66 TSD" : "rdpid TSD", code);
        t.cr4_override = guest_cr4() | 4;
        t.msrs = {{0xC0000103, 0xFEDCBA98}};
      }
      add("lock rdpid", {0xF0,0xF3,0x0F,0xC7,0xFB}, {}, 6);
    }
    if (!compat) {
      add("rdmsr immediate unavailable", {0xC4,0xE7,0x7B,0xF6,0xC3,0x10,0,0,0}, {}, 6);
      add("rdsspq disabled", {0xF3,0x49,0x0F,0x1E,0xC8}, {.r8 = 0xFEDCBA9876543210});
      add("rdtsc upper halves and flags",
          {0x66,0x0F,0x31, 0x48,0x0F,0xC8, 0x89,0xC0, 0x48,0x0F,0xCA, 0x89,0xD2});
      if (host_has(feature::FSGSBASE)) {
        for (bool gs : {false, true}) for (bool wide : {false, true}) {
          const u8 ext = gs ? 8 : 0;
          const auto name = std::format("rd{}base r9{}", gs ? "gs" : "fs", wide ? "" : "d");
          // Set a high canonical address in the base, then read it to R9.
          add(name, {0xF3,0x48,0x0F,0xAE,u8(0xD0 + ext),
                     0xF3,u8(wide ? 0x49 : 0x41),0x0F,0xAE,u8(0xC1 + ext)},
              {.rax = 0xFFFF800012345678});
          add(name + " disabled", {0xF3,u8(wide ? 0x49 : 0x41),0x0F,0xAE,u8(0xC1 + ext)},
              {}, 6).cr4_override = guest_cr4() & ~CR4_FSGSBASE;
        }
      }
    }

    // On success discard only the nondeterministic value. On failure
    // compare the entire destination against the required zero. Preserve
    // high bits for word writes and save the high dword before CMOVC.
    for (bool seed : {false, true}) {
      if (!host_has(seed ? feature::RDSEED : feature::RDRAND)) continue;
      for (int bits : {16, 32, 64}) {
        if (compat && bits == 64) continue;
        for (bool ext : {false, true}) {
          if (compat && ext) continue;
          std::vector<u8> code;
          if (bits == 16) code.push_back(0x66);
          if (bits == 64 || ext) code.push_back(0x40 | (bits == 64 ? 8 : 0) | ext);
          code.insert(code.end(), {0x0F,0xC7,u8(seed ? 0xFB : 0xF3)});
          if (bits == 32 && !compat)
            code.insert(code.end(), {u8(ext ? 0x4C : 0x48),0x89,0xDA, 0x48,0x0F,0xCA, 0x89,0xD2});
          if (bits == 16) code.push_back(0x66);
          if (bits == 64 || ext) code.push_back(0x40 | (bits == 64 ? 8 : 0) | (ext ? 4 : 0));
          code.insert(code.end(), {0x0F,0x42,0xD9, 0xF8}); // CMOVC (R)BX or R11, (R)CX; CLC
          auto &t = add(std::format("{} {} ext={}", seed ? "rdseed" : "rdrand", bits, ext),
                        code, {.rbx = 0x1020304050607080, .rcx = 0, .r11 = 0x8070605040302010});
          t.initial.rflags |= FL_DF; // Only the five non-carry arithmetic flags are cleared.
          t.category = "Hardware random";
        }
      }
      add(seed ? "lock rdseed" : "lock rdrand", {0xF0,0x0F,0xC7,u8(seed ? 0xFB : 0xF3)}, {}, 6);
    }
  }
}

// System and privileged instructions that the differential suite can observe
// from CPL 0 in the guest: control-register moves and CLTS, RDTSC's zero
// extension, RDPMC's #GP, SYSCALL and SYSRET and what CPL 3 reaches by
// them, VMREAD/VMWRITE outside VMX operation, CLI, INT n, RSM outside SMM,
// CLAC, STAC and SWAPGS, and the cache instructions KVM intercepts.
//
// For an intercepted instruction the reference behavior includes KVM's
// implementation: INVD and WBINVD are emulated as no-ops, MOV to CR0/CR4/CR8
// is validated by KVM's own checks (which agree with the SDM for every case
// below), and RDPMC is answered by the virtual PMU.
// SDM Vol. 2B pp. 4-592, 4-598, 4-611, 4-620, 4-622, 4-626,
// 4-629 and 4-655. The guest runs outside SMM with CET, UINTR and
// UMIP disabled. A missing feature must win over any operand fault.
static void add_system_store_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, ArchState input = {}, int fault = -1) {
      tests.push_back({.name = (compat ? "32 " : "64 ") + name,
                       .category = "System stores and controls", .code = std::move(code),
                       .initial = input, .expect_fault = fault >= 0, .expected_vector = fault,
                       .compat_mode = compat, .enable_paging = true});
    };
    add("RSM outside SMM", {0x0F,0xAA}, {}, 6);
    add("LOCK RSM", {0xF0,0x0F,0xAA}, {}, 6);
    add("RSTORSSP aligned", {0xF3,0x0F,1,0x2F}, {.rdi = DATA_ADDR}, 6);
    add("RSTORSSP unmapped unaligned", {0xF3,0x0F,1,0x2F}, {.rdi = GUEST_MEM_SIZE + 1}, 6);
    add("SAVEPREVSSP", {0xF3,0x0F,1,0xEA}, {}, 6);
    add("SETSSBSY", {0xF3,0x0F,1,0xE8}, {}, 6);
    add("SENDUIPI", {0xF3,0x0F,0xC7,0xF0}, {.rax = 1}, 6);
    add("66 SENDUIPI", {0x66,0xF3,0x0F,0xC7,0xF7}, {.rdi = 2}, 6);
    if (!compat) add("SENDUIPI r15", {0xF3,0x41,0x0F,0xC7,0xF7}, {.r15 = 3}, 6);
    if (compat)
      add("SERIALIZE", {0x0F,1,0xE8}, {}, host_has(feature::SERIALIZE) ? -1 : 6);

    for (bool idt : {false, true}) for (bool prefix : {false, true}) {
      std::string tag = std::string(idt ? "SIDT " : "SGDT ") + (prefix ? "66h " : "");
      u8 store = idt ? 0x0F : 0x07;
      std::vector<u8> code{0x0F,1,store};
      if (prefix) code.insert(code.begin(), 0x66);
      u64 last = GUEST_MEM_SIZE - (compat ? 6 : 10);
      add(tag + "unaligned", code, {.rdi = DATA_ADDR + 1});
      add(tag + "last byte", code, {.rdi = last});
      add(tag + "split base", code, {.rdi = last + 1}, 14);
      add(tag + "only limit", code, {.rdi = GUEST_MEM_SIZE - 2}, 14);
      add(tag + "split limit", code, {.rdi = GUEST_MEM_SIZE - 1}, 14);
      auto locked = code;
      locked.insert(locked.begin(), 0xF0);
      add(tag + "LOCK", locked, {.rdi = GUEST_MEM_SIZE}, 6);

      // Load with the default width. A 66h store still writes the
      // top byte of a dword in compatibility mode and all ten bytes
      // in long mode. Keep the load and store destinations disjoint.
      std::vector<u8> seq{0x0F,1,u8(store | 0x10), 0x83,0xC7,0x10};
      seq.insert(seq.end(), code.begin(), code.end());
      add(tag + "full base", seq, {.rdi = DATA_ADDR});
      tests.back().init_data = {0xEF,0x01,0x76,0x54,0x32,0xA1,0xCD,0x12,0,0};
    }
  }
}

// SDM Vol. 2D pp. 6-8–16. Supply nonzero high halves of all three
// implicit inputs. Read each successful write back with the same ECX.
static void add_register_write_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, ArchState init = {},
                   int fault = -1) {
      tests.push_back({.name = std::format("{} {}", compat ? 32 : 64, name),
                       .category = "Register writes", .code = std::move(code),
                       .initial = init, .expect_fault = fault >= 0, .expected_vector = fault,
                       .compat_mode = compat, .enable_paging = true});
    };
    auto write = [&](u32 msr, u64 value, int fault = -1) {
      add(std::format("wrmsr {:x} value {:x}", msr, value), {0x0F,0x30,0x0F,0x32},
          {.rax = 0xBBBBCCCC00000000ULL | u32(value), .rcx = 0xAAAA555500000000ULL | msr,
           .rdx = 0xDDDD111100000000ULL | (value >> 32), .rflags = 0x8D7}, fault);
    };
    // Reserved type bytes and field boundaries (SDM Vol. 3A §14.11,
    // Table 14-10). Use legal writes that leave the guest defaults intact.
    write(0x277, 0x0007040600070406ULL);
    for (u32 msr : {0x250, 0x277}) {
      write(msr, 0x0000000000000002ULL, 13);
      write(msr, 0x0300000000000000ULL, 13);
      write(msr, 0x0000000800000000ULL, 13);
    }
    for (u32 msr : {0x200, 0x20e, 0x250, 0x258, 0x259, 0x268, 0x26f, 0x2ff})
      write(msr, 7, 13);
    for (u32 msr : {0x200, 0x201, 0x20e, 0x20f, 0x2ff}) {
      write(msr, 1ULL << 8, 13);
      write(msr, 1ULL << 63, 13);
    }
    // The initial EFER is 500h. LMA is preserved and LME is fixed
    // while paging is enabled. The guest may have SVM or FFXSR.
    for (u64 value : {0x500, 0x100, 0xD01, 0x901}) write(0xC0000080, value);
    for (u64 value : {0ULL, 0x400ULL, 0x502ULL, 0x700ULL, 0x8500ULL,
                      0x10500ULL, 0x8000000000000500ULL, 0x100000500ULL})
      write(0xC0000080, value, 13);
    write(0xC0000080, 0x1500, host_has(0x80000001, 0, CPUID_ECX, 2) ? -1 : 13);
    // KVM with nested SVM accepts LMSLE even where the processor has
    // made it must-be-zero, so that combination is not tested.
    if (efer_lmsle_writable() || !host_has(0x80000001, 0, CPUID_ECX, 2))
      write(0xC0000080, 0x2500, efer_lmsle_writable() ? -1 : 13);
    write(0xC0000080, 0x4500, host_has(0x80000001, 0, CPUID_EDX, 25) ? -1 : 13);
    if (host_has(feature::RDTSCP) || host_has(feature::RDPID)) {
      write(0xC0000103, 0xFFFFFFFF);
      for (u64 value : {0x100000001ULL, 0xFFFFFFFFFFFFFFFFULL})
        write(0xC0000103, value, amd_host() ? -1 : 13);
    }
    write(0xC0000081, 0x0123456789ABCDEF);
    add("wrmsr 66 STAR", {0x66,0x0F,0x30,0x0F,0x32},
        {.rax = 0x98765432, .rcx = 0xC0000081, .rdx = 0x76543210});
    add("lock wrmsr", {0xF0,0x0F,0x30}, {.rcx = 0xC0000081}, 6);
    if (!host_has(7, 1, CPUID_EAX, 19))
      add("wrmsrns implicit", {0x0F,0x01,0xC6}, {.rcx = 0xC0000081}, 6);
    if (compat || !host_has(7, 1, CPUID_ECX, 5))
      add("wrmsrns immediate", {0xC4,0xE7,0x7A,0xF6,0xC3,0x81,0,0,0xC0}, {}, 6);
    // Immediate WRMSRNS and RDMSR on hosts without MSR_IMM. Put
    // the next byte past the page or the 15-byte instruction limit.
    if (!host_has(7, 1, CPUID_ECX, 5)) {
      auto check_map7 = [&](u8 map, u8 pp, u8 prefix, unsigned need) {
        for (unsigned n = 1; n <= 6; ++n) {
          if (n < 4 && !prefix) continue;
          std::vector<u8> op{0xc4,map,pp,0xf6,0xc3,0xff,0xff,0xff,0xff};
          if (prefix) op.insert(op.begin(), prefix);
          auto name = std::format("{} C4 {:02x} prefix={:02x} bytes={}",
                                  pp == 0x7a ? "wrmsrns" : "rdmsr", map, prefix, n);
          unsigned count = n + (prefix != 0);
          // Write the fragment to the last eight bytes and jump to it.
          u64 word = 0;
          memcpy((u8 *)&word + 8 - count, op.data(), count);
          add(name + " page", {0x89,0x07,0x89,0x57,4,0xff,0xe3},
              {.rax = u32(word), .rbx = GUEST_MEM_SIZE - count, .rdx = word >> 32,
               .rdi = GUEST_MEM_SIZE - 8}, n < need ? 14 : 6);
          op.insert(op.begin(), 15 - count, 0x2e);
          add(name + " length", op, {}, n < need ? 13 : 6);
        }
      };
      for (u8 pp : {0x7a, 0x7b}) {
        check_map7(0xe7, pp, 0, amd_host() ? 5 : 6);
        check_map7(0xe7, pp, 0xf0, amd_host() ? 5 : 6);
        if (!compat) {
          // REX + C4 on Zen 4 consumes the addressing bytes of LES.
          // ModR/M E7, 47 and 87 take zero, one and four more bytes.
          check_map7(0xe7, pp, 0x48, amd_host() ? 2 : 6);
          check_map7(0x47, pp, 0x48, amd_host() ? 3 : 6);
          check_map7(0x87, pp, 0x48, 6);
        }
      }
      // A reserved memory form. The SIB and disp32 end at byte 15,
      // so Intel faults fetching the next byte before #UD.
      add("wrmsrns memory encoding",
          {0x2e,0x2e,0x2e,0x2e,0x2e,0xc4,0xe7,0x7a,0xf6,0x04,0x25,0xff,0xff,0xff,0xff},
          {}, amd_host() ? 6 : 13);
    }
    if (compat || !host_has(7, 1, CPUID_EAX, 27)) {
      add("wrmsrlist empty", {0xF3,0x0F,0x01,0xC6}, {.rcx = 0}, 6);
      add("wrmsrlist inaccessible", {0xF3,0x0F,0x01,0xC6},
          {.rcx = 1, .rsi = GUEST_MEM_SIZE, .rdi = GUEST_MEM_SIZE + 1}, 6);
    }
    add("lock wrpkru", {0xF0,0x0F,0x01,0xEF}, {}, 6);
    add("wrpkru high inputs", {0x0F,0x01,0xEF},
        {.rax = 1, .rcx = 1ULL << 32, .rdx = 1ULL << 32}, 6);
  }
}

// SDM Vol. 2D pp. 6-1–7. A pending x87 exception is delivered at
// WAIT, while the cache instructions leave it for a later waiter.
static void add_wait_writeback_tests(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, int vec = -1) -> TestCase & {
      return tests.emplace_back(TestCase{
          .name = (compat ? "32 " : "64 ") + name, .category = "Wait and writeback",
          .code = std::move(code), .initial = {.rflags = initial_flags()},
          .expect_fault = vec >= 0, .expected_vector = vec, .compat_mode = compat,
          .enable_paging = true});
    };
    for (bool pending : {false, true}) {
      auto after_div = [&](std::string name, std::vector<u8> insn, u8 bits, int vec) {
        // Enable CR0.NE, then set MP, EM and TS only after the divide.
        // Save and restore flags across MOV CR0 for exact comparison.
        std::vector<u8> code{
            0x9c,0x0f,0x22,0xc3,0x9d,  // pushf; mov cr0,rbx; popf
            0xd9,0x2f, 0xd9,0xee, 0xd8,0xf0, // fldcw [rdi]; fldz; fdiv st,st
            0x9c,0x0f,0x22,0xc1,0x9d};
        code.insert(code.end(), insn.begin(), insn.end());
        auto &t = add(std::format("{} IM={} CR0={:x}", name, !pending, 0x80000031U | bits),
                      std::move(code), vec);
        t.initial.rbx = 0x80000031;
        t.initial.rcx = 0x80000031 | bits;
        t.initial.rdi = DATA_ADDR;
        t.init_data = {u8(pending ? 0x7e : 0x7f), 3};
      };
      for (u8 bits = 0; bits < 16; bits += 2) {
        int vec = (bits & 10) == 10 ? 7 : pending ? 16 : -1;
        after_div("fwait", {0x9b}, bits, vec);
        after_div("lock fwait", {0xf0,0x9b}, bits, 6);
      }
      after_div("wbinvd", {0x0f,9}, 14, -1);
      after_div("wbnoinvd", {0xf3,0x0f,9}, 14, -1);
    }
    add("wbinvd", {0x0f,9});
    add("wbnoinvd", {0xf3,0x0f,9});
    add("lock wbinvd", {0xf0,0x0f,9}, 6);
    add("lock wbnoinvd", {0xf0,0xf3,0x0f,9}, 6);
    if (compat || !host_has(feature::FSGSBASE)) continue;
    // Seed both hidden bases. After writing R15 or R15D, expose the
    // selected base and its untouched neighbor with full-width reads.
    for (bool gs : {false, true}) for (bool wide : {false, true}) {
      for (u64 base : {0x00007fffffffffffULL, 0xffff800000000000ULL,
                       0x0000800000000000ULL, 0xffff7fffffffffffULL}) {
        bool gp = wide && ((base >> 47) != 0 && (base >> 47) != 0x1ffff);
        auto &t = add(std::format("wr{}base r15{} {:#x}", gs ? "gs" : "fs", wide ? "" : "d", base),
                      {0xf3,0x48,0x0f,0xae,0xd3, 0xf3,0x48,0x0f,0xae,0xde,
                       0xf3,u8(wide ? 0x49 : 0x41),0x0f,0xae,u8(gs ? 0xdf : 0xd7),
                       0xf3,0x48,0x0f,0xae,0xc0, 0xf3,0x48,0x0f,0xae,0xca}, gp ? 13 : -1);
        t.initial.rbx = 0x123456789abc;
        t.initial.rsi = 0xfffffedcba987654;
        t.initial.r15 = base;
      }
    }
  }
}

void add_system_tests(std::vector<TestCase> &tests) {
  add_wait_writeback_tests(tests);
  // SDM Vol. 2B p. 4-549. With CR4.PKE clear even invalid input
  // registers give #UD. The same rule applies to WRPKRU.
  for (bool compat : {false, true}) for (bool write : {false, true})
    for (u64 ecx : {0, 1}) for (u64 edx : {0, 1})
      tests.push_back({.name = std::format("{} {} ECX={} EDX={}", compat ? 32 : 64,
                                           write ? "wrpkru" : "rdpkru", ecx, edx),
                       .category = "PKRU disabled", .code = {0x0F,0x01,u8(write ? 0xEF : 0xEE)},
                       .initial = {.rax = 0, .rcx = ecx, .rdx = edx},
                       .expect_fault = true, .expected_vector = 6, .compat_mode = compat});
  add_system_store_tests(tests);
  add_register_read_tests(tests);
  add_register_write_tests(tests);
  add_selector_store_tests(tests);
  std::string cat;

  // SDM Vol. 3D pp. 41-8–12. Without SGX1, ENCLS and ENCLU
  // fault before leaf dispatch. Also check the old ENCLV slot.
  if (!(guest_cpuid(0x12, 0)[CPUID_EAX] & 1)) {
    for (bool compat : {false, true}) {
      auto check = [&](const char *name, u8 modrm) {
        tests.push_back({.name = std::format("{} {}", compat ? 32 : 64, name),
                         .category = "SGX disabled", .code = {0x0f, 0x01, modrm},
                         .initial = {.rax = 0xffffffff}, .expect_fault = true,
                         .expected_vector = 6, .compat_mode = compat});
      };
      check("ENCLS", 0xcf);
      check("ENCLU", 0xd7);
      check("ENCLV", 0xc0);
    }
  }

  // SDM Vol. 2B pp. 4-271, 4-280–281. With PCONFIG absent from
  // guest CPUID, #UD takes priority over the unsupported leaf's #GP.
  if (!(guest_cpuid(7, 0)[CPUID_EDX] & (1u << 18))) {
    for (bool compat : {false, true}) {
      tests.push_back({.name = compat ? "PCONFIG 32" : "PCONFIG 64",
                       .category = "PCONFIG", .code = {0x0f, 0x01, 0xc5},
                       .initial = {.rax = 0xffffffff, .rbx = GUEST_MEM_SIZE},
                       .expect_fault = true, .expected_vector = 6, .compat_mode = compat});
    }
  }

  // MOV to/from CR leaves the arithmetic flags undefined: "The OF, SF, ZF,
  // AF, PF, and CF flags are undefined" (SDM Vol.2B MOV—Move to/from
  // Control Registers, 4-33), where the APM's "rFLAGS Affected: None"
  // (Vol.3 MOV CRn, p.427) is one of the values the SDM allows.
  const u64 mov_cr_flags = amd_host() ? FL_ALL : FL_DF;

  // The model's CR0 and EFER equal the guest's (0x80000011, 0x500) only
  // when a test asks for the guest's identity paging, so every test that
  // reads or writes CR0, or depends on EFER, does.
  auto add_paged = [&](const std::string &name, std::vector<u8> code, ArchState init,
                       u64 mask = FL_ALL) {
    TestCase tc;
    tc.name = name;
    tc.category = cat;
    tc.code = std::move(code);
    tc.initial = init;
    tc.flags_mask = mask;
    tc.enable_paging = true;
    tests.push_back(std::move(tc));
  };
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
    tc.enable_paging = true;
    tests.push_back(std::move(tc));
  };
  auto add = [&](const std::string &name, std::vector<u8> code, ArchState init,
                 u64 mask = FL_ALL) {
    tests.push_back({name, cat, std::move(code), init, mask});
  };

  const u64 CR0_GUEST = 0x80000011;  // PG + ET + PE, as the harness sets it
  const u64 CR4_GUEST = guest_cr4();  // as the harness sets it

  cat = "System flag controls";
  for (bool compat : {false, true}) {
    const size_t first = tests.size();
    std::string mode = compat ? "32 " : "64 ";
    // Opposite signs on the two sides of each boundary distinguish
    // AL, AX and EAX. Check partial writes and 32-bit zero extension.
    for (u64 value : {0xABCD123480007F80ULL, 0xDCBA43217FFF807FULL}) {
      ArchState s = {.rax = value};
      auto name = std::format("{}rax={:#x} ", mode, value);
      add(name + "cbw", {0x66, 0x98}, s);
      add(name + "cwde", {0x98}, s);
      if (!compat) {
        add(name + "cdqe", {0x48, 0x98}, s);
        add(name + "cdqe with 66", {0x66, 0x48, 0x98}, s);
      }
    }
    add(mode + "clc", {0xF8}, {});
    add(mode + "cld", {0xFC}, {.rflags = initial_flags() | FL_DF});
    add(mode + "cmc CF=0", {0xF5}, {.rflags = initial_flags(FL_CF, 0)});
    add(mode + "cmc CF=1", {0xF5}, {.rflags = initial_flags(FL_CF, FL_CF)});
    add(mode + "cli IF=1", {0xFA}, {.rflags = initial_flags() | 0x200});
    add(mode + "clts", {0x0F, 0x06}, {});
    for (u8 op : {0x98, 0xF5, 0xF8, 0xFA, 0xFC})
      add_fault(std::format("{}lock {:02x}", mode, op), {0xF0, op}, {}, 6);
    add_fault(mode + "lock clac", {0xF0, 0x0F, 0x01, 0xCA}, {}, 6);
    add_fault(mode + "lock clts", {0xF0, 0x0F, 0x06}, {}, 6);
    if (compat) add_fault(mode + "clui", {0xF3, 0x0F, 0x01, 0xEE}, {}, 6);
    for (size_t i = first; i < tests.size(); i++) tests[i].compat_mode = compat;
  }

  // SDM Vol. 2B, pp. 4-671–675. Exercise idempotence as well as
  // changing the flag. The two register fills supply both CF values.
  cat = "Set flags";
  for (bool compat : {false, true}) {
    const size_t first = tests.size();
    std::string mode = compat ? "32 " : "64 ";
    add(mode + "stc", {0xF9}, {.rflags = initial_flags() | FL_DF});
    for (bool set : {false, true}) {
      auto name = mode + (set ? "set " : "clear ");
      add(name + "std", {0xFD}, {.rflags = initial_flags() | (u64(set) << 10)});
      add(name + "sti", {0xFB}, {.rflags = initial_flags() | (u64(set) << 9)});
      if (host_has(feature::SMAP))
        add(name + "stac", {0x0F, 0x01, 0xCB}, {.rflags = initial_flags() | (u64(set) << 18)});
    }
    for (u8 op : {0xF9, 0xFB, 0xFD})
      add_fault(std::format("{}lock {:02x}", mode, op), {0xF0, op}, {}, 6);
    add_fault(mode + "lock stac", {0xF0, 0x0F, 0x01, 0xCB}, {}, 6);
    if (host_has(feature::SMAP)) for (u8 prefix : {0x66, 0xF2, 0xF3})
    for (u8 op : {0xCA, 0xCB}) {
      if (op == 0xCA && prefix != 0x66) continue; // ERETS and ERETU tests
      auto name = std::format("{}{:02x} {}", mode, prefix, op == 0xCA ? "clac" : "stac");
      ArchState s = {.rflags = initial_flags() | (op == 0xCA ? 1U << 18 : 0)};
      if (amd_host()) add(name, {prefix, 0x0F, 0x01, op}, s);
      else add_fault(name, {prefix, 0x0F, 0x01, op}, s, 6);
    }
    for (size_t i = first; i < tests.size(); i++) tests[i].compat_mode = compat;
  }

  // SDM Vol. 2B, p. 4-676. A store preserves MXCSR, including sticky
  // status bits with their masks clear. W never widens the store.
  cat = "Store MXCSR";
  for (bool compat : {false, true}) for (int encoding : {0, 1, 2, 3}) {
    if (encoding && !host_has(feature::AVX)) continue;
    const std::vector<u8> prefixes[] = {{0x0F}, {0xC5,0xF8}, {0xC4,0xE1,0x78}, {0xC4,0xE1,0xF8}};
    auto store = [&](std::string name, ArchState s, int fault = -1,
                     std::vector<u8> setup = {}, u8 rm = 0x1F) {
      auto &prefix = prefixes[encoding];
      setup.insert(setup.end(), prefix.begin(), prefix.end());
      setup.insert(setup.end(), {0xAE, rm});
      if (rm == 0x5D) setup.push_back(0); // [rbp+0]
      tests.push_back({.name = std::format("{} {} {}", compat ? 32 : 64, encoding, name),
                       .category = cat, .code = std::move(setup), .initial = s,
                       .init_data = std::vector<u8>(12, 0xCC),
                       .expect_fault = fault >= 0, .expected_vector = fault,
                       .compat_mode = compat, .enable_paging = true});
    };
    for (u32 v : {0U, 0x1D84U, 0xFFBFU, host_mxcsr_mask()})
      store(std::format("unaligned mxcsr={:#x}", v), {.rdi = DATA_ADDR + 1, .mxcsr = v});
    store("page end", {.rdi = GUEST_MEM_SIZE - 4});
    store("crosses page", {.rdi = GUEST_MEM_SIZE - 3}, 14);
    store("register", {}, 6, {}, 0xD8);
    for (u8 prefix : {0xF0, 0x66, 0xF2, 0xF3})
      store(std::format("prefix {:02x}", prefix), {.rdi = GUEST_MEM_SIZE}, 6, {prefix});
    if (compat) {
      for (int ds : {0, 0x38})
        store(std::format("DS={:#x}", ds), {.rax = u64(ds), .rdi = DATA_ADDR}, 13, {0x8E,0xD8});
    } else {
      store("noncanonical DS", {.rdi = 1ULL << 60}, 13);
      store("noncanonical SS", {.rbp = 1ULL << 60}, 12, {}, 0x5D);
      if (!encoding) store("REX.W", {.rdi = DATA_ADDR}, -1, {0x48});
    }
    store("OSFXSR clear", {.rdi = DATA_ADDR}, encoding ? -1 : 6);
    tests.back().cr4_override = guest_cr4() & ~CR4_OSFXSR;
    if (encoding) {
      store("OSXSAVE clear", {.rdi = GUEST_MEM_SIZE}, 6);
      tests.back().cr4_override = guest_cr4() & ~CR4_OSXSAVE;
      for (int xcr0 : {1, 3}) {
        bool enabled = amd_host();
        auto name = std::format("XCR0={}", xcr0);
        store(name + " mapped", {.rdi = DATA_ADDR}, enabled ? -1 : 6);
        tests.back().xcr0_override = xcr0;
        store(name + " unmapped", {.rdi = GUEST_MEM_SIZE}, enabled ? 14 : 6);
        tests.back().xcr0_override = xcr0;
        if (encoding == 1) {
          const std::vector<u8> load = {0xC5, 0xF8, 0xAE, 0x17};
          add_fault(std::format("{} vldmxcsr {}", compat ? 32 : 64, name),
                    load, {.rdi = GUEST_MEM_SIZE}, enabled ? 14 : 6);
          tests.back().xcr0_override = xcr0;
          tests.back().compat_mode = compat;
        }
      }
    }
  }

  cat = "System halt and disabled extensions";
  for (bool compat : {false, true}) {
    const size_t first = tests.size();
    std::string mode = compat ? "32 " : "64 ";
    // Check that HLT commits RIP and leaves the following UD2 unexecuted.
    add_paged(mode + "hlt", {0xF4}, {});
    add_paged(mode + "66 hlt before ud2", {0x66, 0xF4, 0x0F, 0x0B}, {});
    add_fault(mode + "lock hlt", {0xF0, 0xF4}, {}, 6);
    // GETSEC checks CR4.SMXE before acting on any leaf (SDM Vol. 2D
    // pp. 7-1, 7-3). KVM leaves this bit clear on both vendors.
    for (u64 leaf : {0, 2, 3, 4, 5, 6, 7, 8})
      add_fault(std::format("{}getsec leaf {}", mode, leaf), {0x0F, 0x37}, {.rax = leaf}, 6);
    // The guest has CR4.CET clear, even on a host with CET_SS.
    for (u64 count : {0ULL, 0x1FFULL}) {
      auto name = std::format("{}count={:#x} ", mode, count);
      add_fault(name + "incsspd ecx", {0xF3, 0x0F, 0xAE, 0xE9}, {.rcx = count}, 6);
      if (!compat)
        add_fault(name + "incsspq r9", {0xF3, 0x49, 0x0F, 0xAE, 0xE9}, {.r9 = count}, 6);
    }
    add_fault(mode + "lock incsspd", {0xF0, 0xF3, 0x0F, 0xAE, 0xE9}, {}, 6);
    // HRESET is absent from the model. Exercise its #UD path only on
    // processors lacking CPUID.(7,1):EAX[22] (SDM Vol. 2A p. 3-440).
    if (!host_has(7, 1, CPUID_EAX, 22)) {
      for (u8 imm : {0, 0xFF}) {
        auto name = std::format("{}hreset {:#x}", mode, imm);
        add_fault(name, {0xF3, 0x0F, 0x3A, 0xF0, 0xC0, imm}, {}, 6);
      }
    }
    for (size_t i = first; i < tests.size(); i++) tests[i].compat_mode = compat;
  }

  add_invalidate_tests(tests);
  cat = "System cache operands";
  for (bool compat : {false, true}) {
    const size_t first = tests.size();
    std::string mode = compat ? "32 " : "64 ";
    // All four encodings refer to m8. CLDEMOTE remains a nonfaulting
    // hint, including on hosts that treat it as a reserved NOP.
    auto check = [&](std::string name, std::vector<u8> code, bool hint, bool enabled) {
      if (enabled) {
        add_paged(mode + name + " last byte", code, {.rdi = GUEST_MEM_SIZE - 1});
        if (hint)
          add_paged(mode + name + " unmapped", code, {.rdi = GUEST_MEM_SIZE});
        else
          add_fault(mode + name + " unmapped", code, {.rdi = GUEST_MEM_SIZE}, 14);
      } else {
        add_fault(mode + name + " disabled", code, {.rdi = GUEST_MEM_SIZE}, 6);
      }
      code.insert(code.begin(), 0xF0);
      add_fault(mode + "lock " + name, code, {.rdi = GUEST_MEM_SIZE}, 6);
    };
    check("cldemote", {0x0F, 0x1C, 0x07}, true, true);
    check("clflush", {0x0F, 0xAE, 0x3F}, false, true);
    check("clflushopt", {0x66, 0x0F, 0xAE, 0x3F}, false, host_has(feature::CLFLUSHOPT));
    check("clwb", {0x66, 0x0F, 0xAE, 0x37}, false, host_has(feature::CLWB));
    // SDM Vol.2A p.3-147 excludes F2 and F3. On /6 F3 selects
    // CLRSSBSY, which cannot access a token with CR4.CET clear.
    for (u8 p : {0xF2, 0xF3})
      add_fault(std::format("{}{:02x} clflushopt", mode, p),
                {p, 0x66, 0x0F, 0xAE, 0x3F}, {.rdi = GUEST_MEM_SIZE}, 6);
    add_fault(mode + "clrssbsy disabled", {0xF3, 0x0F, 0xAE, 0x37},
              {.rdi = GUEST_MEM_SIZE}, 6);
    if (compat) {
      // Turn the execute-only GDT entry into 32-bit code (D=1, L=0).
      // A far jump loads the descriptor into CS. Check the saved RIP
      // at the final UD2 or at the CS-relative byte access itself.
      auto execute_only = [&](const char *name, std::vector<u8> op, int vector) {
        constexpr u32 target = CODE_ADDR + 10;
        std::vector<u8> code = {
          0xC6, 0x01, 0xCF,  // mov byte ptr [ecx],0xcf
          0xEA, u8(target), u8(target >> 8), u8(target >> 16), u8(target >> 24), 0x40, 0,
          0x2E,               // cs:
        };
        code.insert(code.end(), op.begin(), op.end());
        code.insert(code.end(), {0x0F, 0x0B});
        add_fault(mode + name + " through execute-only CS", code,
                  {.rcx = GDT_ADDR + 0x46, .rdi = DATA_ADDR}, vector);
      };
      execute_only("mov al,[edi]", {0x8A, 0x07}, 13);
      execute_only("clflush", {0x0F, 0xAE, 0x3F}, 6);
      if (host_has(feature::CLFLUSHOPT))
        execute_only("clflushopt", {0x66, 0x0F, 0xAE, 0x3F}, 6);
      if (host_has(feature::CLWB))
        execute_only("clwb", {0x66, 0x0F, 0xAE, 0x37}, 6);
    }
    for (size_t i = first; i < tests.size(); i++) tests[i].compat_mode = compat;
  }

  // =====================================================================
  // MOV r64, CRn / MOV CRn, r64 (0F 20 /r, 0F 22 /r) and CLTS (0F 06)
  // =====================================================================
  cat = "System CR";
  {
    // Reads. Compare only the low bits of CR3 below, as the two sides
    // page from different tables.
    add_paged("mov rax,cr0", {0x0F, 0x20, 0xC0}, {}, mov_cr_flags);
    add_paged("mov r15,cr0 (REX.B)", {0x41, 0x0F, 0x20, 0xC7}, {}, mov_cr_flags);
    add_paged("mov rax,cr2", {0x0F, 0x20, 0xD0}, {}, mov_cr_flags);
    add_paged("mov rax,cr4", {0x0F, 0x20, 0xE0}, {}, mov_cr_flags);
    add_paged("mov rax,cr8 (REX.R)", {0x44, 0x0F, 0x20, 0xC0}, {}, mov_cr_flags);

    // Writes, each read back through a second register.
    auto write_read = [&](const std::string &name, u64 value,
                          std::vector<u8> write, std::vector<u8> read) {
      std::vector<u8> code = write;
      code.insert(code.end(), read.begin(), read.end());
      add_paged(name, code, {.rax = value}, mov_cr_flags);
    };
    const std::vector<u8> mov_cr0_rax = {0x0F, 0x22, 0xC0}, mov_rbx_cr0 = {0x0F, 0x20, 0xC3};
    const std::vector<u8> mov_cr4_rax = {0x0F, 0x22, 0xE0}, mov_rbx_cr4 = {0x0F, 0x20, 0xE3};
    const std::vector<u8> mov_cr2_rax = {0x0F, 0x22, 0xD0}, mov_rbx_cr2 = {0x0F, 0x20, 0xD3};
    const std::vector<u8> mov_cr8_rax = {0x44, 0x0F, 0x22, 0xC0}, mov_rbx_cr8 = {0x44, 0x0F, 0x20, 0xC3};

    // Bit 40 would cause #GP for CR0 and CR4 in 64-bit mode. In
    // compatibility mode the source is EAX, even with a 66h prefix.
    // Read the value back to check that all 32 bits were transferred.
    for (bool prefix : {false, true}) {
      for (int cr : {0, 4}) {
        u8 reg = cr << 3;
        std::vector<u8> code;
        if (prefix) code.push_back(0x66);
        code.insert(code.end(), {0x0F, 0x22, u8(0xC0 | reg)});
        if (prefix) code.push_back(0x66);
        code.insert(code.end(), {0x0F, 0x20, u8(0xC3 | reg)});
        u64 value = cr == 0 ? CR0_GUEST : CR4_GUEST;
        add_paged(std::format("compat mov cr{},eax with bit 40 set{}", cr, prefix ? " (66h)" : ""),
                  code, {.rax = value | (1ULL << 40)}, mov_cr_flags);
        tests.back().compat_mode = true;
      }
    }

    for (bool compat : {false, true}) {
      std::string mode = compat ? "32 " : "64 ";
      write_read(mode + "mov cr0 ET stays set", CR0_GUEST & ~0x10ULL, mov_cr0_rax, mov_rbx_cr0);
      tests.back().compat_mode = compat;

      // Observe the full CR3 value at a fault, before any masking.
      // CMP defines the arithmetic flags left undefined by MOV CR on
      // Intel, without changing either copy of the page table root.
      add_fault(mode + "mov rdx,cr3 before invalid LOCK OR",
                {0x0F,0x20,0xDA, 0x89,0xD0, 0x39,0xD0, 0xF0,0x83,0xC8,7}, {}, 6);
      tests.back().compat_mode = compat;

      // Preserve the guest's page table base and restore CR3 before
      // comparing bits 11:5 and 2:0, ignored by address translation.
      // Define the flags left undefined by MOV CR on Intel before
      // the prefix variant can fault on LOCK XOR.
      add_paged(mode + "mov cr3 low bits readback",
                {0x0F,0x20,0xDA,             // mov rdx,cr3
                 0x89,0xD0,                  // mov eax,edx
                 0x0D,0xE7,0x0F,0,0,         // or eax,0xfe7
                 0x0F,0x22,0xD8,             // mov cr3,rax
                 0x0F,0x20,0xD8,             // mov rax,cr3
                 0x0F,0x22,0xDA,             // mov cr3,rdx
                 0x39,0xD0,                  // cmp eax,edx
                 0x31,0xD2,                  // xor edx,edx
                 0x25,0xFF,0x0F,0,0},        // and eax,0xfff
                {}, FL_NO_AF);
      tests.back().compat_mode = compat;
    }

    write_read("mov cr0,rax (unchanged); mov rbx,cr0", CR0_GUEST, mov_cr0_rax, mov_rbx_cr0);
    write_read("mov cr0,rax sets TS; mov rbx,cr0", CR0_GUEST | 0x8, mov_cr0_rax, mov_rbx_cr0);
    write_read("mov cr0,rax sets NE, WP, AM; mov rbx,cr0",
               CR0_GUEST | 0x20 | 0x10000 | 0x40000, mov_cr0_rax, mov_rbx_cr0);
    write_read("mov cr0,rax sets CD and NW; mov rbx,cr0",
               CR0_GUEST | 0x60000000, mov_cr0_rax, mov_rbx_cr0);
    // SDM: setting a reserved bit in CR0[31:0] is ignored.
    write_read("mov cr0,rax with reserved bits 8 and 20 (ignored); mov rbx,cr0",
               CR0_GUEST | 0x100 | 0x100000, mov_cr0_rax, mov_rbx_cr0);
    write_read("mov cr4,rax sets TSD; mov rbx,cr4", CR4_GUEST | 0x4, mov_cr4_rax, mov_rbx_cr4);
    write_read("mov cr4,rax sets PCE; mov rbx,cr4", CR4_GUEST | 0x100, mov_cr4_rax, mov_rbx_cr4);
    write_read("mov cr2,rax; mov rbx,cr2", 0x123456789ABCDEF0, mov_cr2_rax, mov_rbx_cr2);
    // The TPR is restored to 0 at the end: KVM on AMD keeps a guest's CR8
    // write in the VMCB, where the harness's per-test reset does not reach.
    {
      std::vector<u8> code = mov_cr8_rax;
      code.insert(code.end(), mov_rbx_cr8.begin(), mov_rbx_cr8.end());
      code.insert(code.end(), {0x44, 0x0F, 0x22, 0xC1});  // mov cr8,rcx
      add_paged("mov cr8,rax; mov rbx,cr8; mov cr8,rcx (0)", code, {.rax = 0x9, .rcx = 0}, mov_cr_flags);
    }

    // APM Vol. 3 p. 426. F0 in place of REX.R means CR8 when
    // AltMovCr8 is present, even in compatibility mode. Both prefixes
    // together fault. Nonzero reg fields select reserved CR numbers.
    bool alt = host_has(feature::ALTMOVCR8);
    for (bool compat : {false, true}) {
      auto cr8 = [&](std::string name, std::vector<u8> code, ArchState s, int fault = -1) {
        if (!alt) fault = 6;
        std::string mode = compat ? "32 " : "64 ";
        if (fault >= 0) add_fault(mode + name, code, s, fault);
        else add_paged(mode + name, code, s);
        tests.back().compat_mode = compat;
      };
      for (u8 mod : {0, 0x40, 0x80, 0xC0})
        cr8(std::format("F0 mov from cr8 mod={}", mod >> 6), {0xF0, 0x0F, 0x20, mod}, {});
      cr8("F0 mov to cr8 zero", {0xF0, 0x0F, 0x22, 0xC0}, {.rax = 0});
      // Restore the TPR before leaving the guest.
      cr8("F0 mov to and from cr8", {0xF0,0x0F,0x22,0xC0, 0xF0,0x0F,0x20,0xC3,
                                     0xF0,0x0F,0x22,0xC1}, {.rax = 9, .rcx = 0});
      cr8("F0 mov to cr8 bit 4", {0xF0,0x0F,0x22,0xC0}, {.rax = 16}, 13);
      cr8("F0 mov from cr9", {0xF0,0x0F,0x20,0xC8}, {}, 6);
      if (!compat) {
        cr8("F0 REX.B mov r8,cr8", {0xF0,0x41,0x0F,0x20,0xC0}, {});
        cr8("F0 REX.R mov from cr8", {0xF0,0x44,0x0F,0x20,0xC0}, {}, 6);
        cr8("F0 REX.R mov to cr8", {0xF0,0x44,0x0F,0x22,0xC0}, {.rax = 0}, 6);
      }
    }

    // CLTS: clear a TS set through CR0, and a TS already clear.
    {
      std::vector<u8> code = mov_cr0_rax;
      code.insert(code.end(), {0x0F, 0x06});
      code.insert(code.end(), mov_rbx_cr0.begin(), mov_rbx_cr0.end());
      add_paged("mov cr0,rax sets TS; clts; mov rbx,cr0", code, {.rax = CR0_GUEST | 0x8}, mov_cr_flags);
    }
    {
      std::vector<u8> code = {0x0F, 0x06};
      code.insert(code.end(), mov_rbx_cr0.begin(), mov_rbx_cr0.end());
      add_paged("clts with TS clear; mov rbx,cr0", code, {}, mov_cr_flags);
    }

    // #GP(0) cases from the SDM's 64-bit mode exception list.
    add_fault("mov cr0,rax with bit 40 set (#GP: CR0[63:32] reserved)",
              mov_cr0_rax, {.rax = CR0_GUEST | (1ULL << 40)}, 13);
    add_fault("mov cr0,rax with NW=1, CD=0 (#GP)", mov_cr0_rax, {.rax = CR0_GUEST | 0x20000000}, 13);
    add_fault("mov cr0,rax with PG=1, PE=0 (#GP)", mov_cr0_rax, {.rax = CR0_GUEST & ~1ULL}, 13);
    for (int bit : {62, 63})
      add_fault(std::format("mov cr3 bit {} without PCIDE (#GP)", bit),
                {0x0F,0x22,0xD8}, {.rax = 1ULL << bit}, 13);
    // The guest has no KL, PKS, UINTR, LASS, LAM or FRED. CET also
    // requires CR0.WP, which is clear in this guest.
    for (int bit : {19, 23, 24, 25, 27, 28, 32, 63})
      add_fault(std::format("mov cr4,rax bit {} (#GP)", bit),
                mov_cr4_rax, {.rax = CR4_GUEST | (1ULL << bit)}, 13);
    for (bool compat : {false, true}) {
      add_fault(compat ? "mov cr4,eax sets SMXE (#GP)" : "mov cr4,rax sets SMXE (#GP)",
                mov_cr4_rax, {.rax = CR4_GUEST | 0x4000}, 13);
      tests.back().compat_mode = compat;
      add_fault(compat ? "mov cr4,eax with bit 15 set (#GP)" : "mov cr4,rax with bit 15 set (#GP)",
                mov_cr4_rax, {.rax = CR4_GUEST | 0x8000}, 13);
      tests.back().compat_mode = compat;
    }
    add_fault("mov cr4,rax clearing PAE in IA-32e mode (#GP)", mov_cr4_rax, {.rax = CR4_GUEST & ~0x20ULL}, 13);
    add_fault("mov cr8,rax with bit 4 set (#GP: reserved)", mov_cr8_rax, {.rax = 0x10}, 13);
    // #UD: CR1, CR5, and REX.R naming a register other than CR8.
    add_fault("mov rax,cr1 (#UD)", {0x0F, 0x20, 0xC8}, {}, 6);
    add_fault("mov cr5,rax (#UD)", {0x0F, 0x22, 0xE8}, {}, 6);
    add_fault("mov rax,cr9 via REX.R (#UD)", {0x44, 0x0F, 0x20, 0xC8}, {}, 6);
  }

  // =====================================================================
  // RDTSC (0F 31), RDPMC (0F 33)
  // =====================================================================
  cat = "System TSC";
  {
    // The counter value is not comparable; the zero extension of EAX and
    // EDX into RAX and RDX is.  The shifts' flags depend on the value.
    std::vector<u8> rdtsc_zx = {0x0F, 0x31,
                                0x48, 0xC1, 0xE8, 0x20,   // shr rax,32
                                0x48, 0xC1, 0xEA, 0x20};  // shr rdx,32
    add("rdtsc; shr rax,32; shr rdx,32 (zero extension)", rdtsc_zx, {}, FL_DF);
    {
      TestCase tc = {"rdtsc with CR4.TSD set at CPL 0", cat, rdtsc_zx, {}, FL_DF};
      tc.cr4_override = CR4_GUEST | 0x4;
      tests.push_back(std::move(tc));
    }
    // An index that is not a counter on any processor: #GP(0).  Valid
    // indices are answered by KVM's virtual PMU, which the model does not
    // have, so they are not compared.
    add_fault("rdpmc with an invalid counter index (#GP)", {0x0F, 0x33}, {.rcx = 0x12345678}, 13);

    // Compare TSC_AUX, flags and all three zero extensions. The actual
    // clocks differ, so move just the upper halves of RAX/RDX into the
    // low halves with flag-preserving BSWAP and MOV instructions.
    if (host_has(feature::RDTSCP)) {
      for (bool tsd : {false, true}) for (bool prefix : {false, true}) {
        TestCase tc;
        tc.name = std::format("rdtscp TSD={} 66h={}", tsd, prefix);
        tc.category = cat;
        tc.code = {0x0F,0x01,0xF9, 0x48,0x0F,0xC8, 0x89,0xC0, 0x48,0x0F,0xCA, 0x89,0xD2};
        if (prefix) tc.code.insert(tc.code.begin(), 0x66);
        tc.cr4_override = CR4_GUEST | (tsd ? 4 : 0);
        tc.msrs = {{0xC0000103, tsd ? 0x89ABCDEFu : 0x12345678u}};
        tests.push_back(std::move(tc));
      }
    }
    add_fault("lock rdtscp", {0xF0,0x0F,0x01,0xF9}, {}, 6);

    // RDPID (F3 0F C7 /7): IA32_TSC_AUX into the destination, the full
    // 64-bit register in 64-bit mode whatever the 66 prefix says.
    if (host_has(feature::RDPID)) {
      const u32 MSR_TSC_AUX = 0xC0000103;
      auto rdpid = [&](const std::string &name, std::vector<u8> code, u64 aux) {
        TestCase tc = {name, cat, std::move(code), {}, FL_ALL};
        tc.msrs = {{MSR_TSC_AUX, aux}};
        tests.push_back(std::move(tc));
      };
      rdpid("rdpid rbx", {0xF3, 0x0F, 0xC7, 0xFB}, 0x00C0FFEE);
      rdpid("rdpid rbx (TSC_AUX = 0)", {0xF3, 0x0F, 0xC7, 0xFB}, 0);
      rdpid("rdpid rbx (66 prefix: still the full register)", {0x66, 0xF3, 0x0F, 0xC7, 0xFB}, 0x89ABCDEF);
      rdpid("rdpid r11 (REX.B)", {0xF3, 0x41, 0x0F, 0xC7, 0xFB}, 0x12345678);
    }
  }

  // =====================================================================
  // SYSCALL/SYSRET without EFER.SCE
  // =====================================================================
  cat = "System fast-call faults";
  {
    // The guest's EFER is LME+LMA with SCE clear.
    add_fault("syscall with EFER.SCE=0 (#UD)", {0x0F, 0x05}, {}, 6);
    add_fault("sysret with EFER.SCE=0 (#UD)", {0x0F, 0x07}, {}, 6);
    add_fault("sysretq with EFER.SCE=0 (#UD)", {0x48, 0x0F, 0x07}, {}, 6);
  }

  // =====================================================================
  // VMREAD/VMWRITE (0F 78, 0F 79) outside VMX operation: #UD
  // =====================================================================
  cat = "System VMX";
  {
    add_fault("vmread rax,rbx outside VMX operation (#UD)", {0x0F, 0x78, 0xD8}, {}, 6);
    add_fault("vmread [rdi],rbx outside VMX operation (#UD)", {0x0F, 0x78, 0x1F}, {.rdi = DATA_ADDR}, 6);
    add_fault("vmwrite rbx,rax outside VMX operation (#UD)", {0x0F, 0x79, 0xD8}, {}, 6);
    add_fault("vmwrite rbx,[rdi] outside VMX operation (#UD)", {0x0F, 0x79, 0x1F}, {.rdi = DATA_ADDR}, 6);
  }

  // =====================================================================
  // CLI (FA), INVD (0F 08), WBINVD (0F 09), RSM (0F AA), INT n (CD ib),
  // CLAC (0F 01 CA), STAC (0F 01 CB), SWAPGS (0F 01 F8)
  // =====================================================================
  cat = "System misc";
  {
    // IF is part of the compared RFLAGS.
    add("sti; cli", {0xFB, 0xFA}, {});
    add("cli with IF clear", {0xFA}, {});
    add("sti; cli; sti (IF set at HLT)", {0xFB, 0xFA, 0xFB}, {});
    // KVM emulates both as no-ops; no architectural state changes.
    add("invd", {0x0F, 0x08}, {});
    add("wbinvd", {0x0F, 0x09}, {});
    add_fault("rsm outside SMM (#UD)", {0x0F, 0xAA}, {}, 6);

    // INT n to a gate of the harness's IDT: recorded like a fault with the
    // vector, no error code, and the next instruction as the return RIP.
    // Vectors whose handler stub expects a CPU-pushed error code (8, 10-14,
    // 17, 21, 30) are left out.  The fault-class vectors 0, 5, 6, 7, 16, 19
    // and 20 check that the pushed RFLAGS image carries RF = 0 for a
    // software interrupt (SDM Vol.3B §20.3.1.1), not the 1 of a fault.
    for (int vec : {0, 1, 2, 3, 4, 5, 6, 7, 9, 15, 16, 18, 19, 20, 22, 27, 31}) {
      add_fault("int " + std::to_string(vec), {0xCD, u8(vec), 0x90}, {}, vec);
    }
    add_fault("int 3 after mov rax,imm", {0x48, 0xC7, 0xC0, 0x78, 0x56, 0x34, 0x12, 0xCD, 0x03, 0x90}, {}, 3);

    // CLAC and STAC at CPL 0 clear and set AC, "This instruction's
    // operation is the same in non-64-bit modes and 64-bit mode", and are
    // #UD "If CPUID.07H.00H:EBX.SMAP[20] = 0" (SDM Vol.2A CLAC 3-139,
    // Vol.2B STAC 4-670; APM Vol.3 CLAC p.381, STAC p.477); CR4.SMAP does
    // not enter.  SWAPGS is #UD outside 64-bit mode: "IF CS.L ≠ 1 (* Not in
    // 64-Bit Mode *) ... THEN #UD" (SDM Vol.2B SWAPGS 4-697), "Invalid in
    // legacy and compatibility modes" (APM Vol.3 SWAPGS p.485).  CPL 3 is
    // in "System fast call".
    const std::vector<u8> clac = {0x0F, 0x01, 0xCA}, stac = {0x0F, 0x01, 0xCB};
    const bool smap = host_has(7, 0, CPUID_EBX, 20);
    for (bool compat : {false, true}) {
      const std::string mode = compat ? " in compatibility mode" : "";
      const size_t first = tests.size();
      if (smap) {
        add("stac" + mode, stac, {});
        add("stac; clac" + mode, {0x0F, 0x01, 0xCB, 0x0F, 0x01, 0xCA}, {});
        add("clac with AC clear" + mode, clac, {});
      } else {
        add_fault("stac without SMAP (#UD)" + mode, stac, {}, 6);
        add_fault("clac without SMAP (#UD)" + mode, clac, {}, 6);
      }
      if (compat) add_fault("swapgs in compatibility mode (#UD)", {0x0F, 0x01, 0xF8}, {}, 6);
      for (size_t i = first; i < tests.size(); i++) tests[i].compat_mode = compat;
    }
  }

  // SDM Vol. 2A Tables 3-55, 3-59 and APM Vol. 3 pp. 411, 420.
  // Both queries read a selector word even for wider destinations.
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, ArchState in,
                   int fault = -1, std::vector<u8> data = {}) {
      tests.push_back({.name = (compat ? "32 " : "64 ") + name,
                       .category = "Descriptor queries", .code = std::move(code),
                       .initial = in, .init_data = std::move(data),
                       .expect_fault = fault >= 0, .expected_vector = fault,
                       .compat_mode = compat, .enable_paging = true});
    };
    for (u8 op : {2, 3}) {
      std::string name = op == 2 ? "lar" : "lsl";
      for (int bits : {16, 32, 64}) {
        if (compat && bits == 64) continue;
        auto query = [&](bool mem) {
          std::vector<u8> code;
          if (bits == 16) code.push_back(0x66);
          if (bits == 64) code.push_back(0x48);
          code.insert(code.end(), {0x0F, op, u8(mem ? 0x07 : 0xC3)});
          return code;
        };
        for (u8 sel : {0, 4, 8, 0x13, 0x5B, 0x60}) {
          auto label = std::format("{}{} sel={:x}", name, bits, sel);
          add(label + " reg", query(false), {.rbx = 0x12345678ABCD0000ULL | sel});
          add(label + " mem", query(true), {.rdi = DATA_ADDR}, -1, {sel, 0});
        }
        add(std::format("{}{} last word", name, bits), query(true), {.rdi = GUEST_MEM_SIZE - 2});
        add(std::format("{}{} split word", name, bits), query(true), {.rdi = GUEST_MEM_SIZE - 1}, 14);
      }

      // Replace the guest's TSS descriptor type. Its upper half is
      // normally zero. The GDT ends after the low half at selector 58h.
      for (u8 type = 0; type < 32; type++) {
        auto check = [&](u8 sel, u8 ext, u8 rpl) {
          std::vector<u8> code = {0xC6,0x46,5,u8(0x80 | type), 0xC6,0x46,13,ext, 0x0F,op,0xC3};
          add(std::format("{} type={:x} sel={:x} ext={:x} rpl={}", name, type, sel, ext, rpl),
              code, {.rbx = u64(sel | rpl), .rsi = GDT_ADDR + sel});
        };
        check(0x18, 0, 0);
        if (type == 2 || type == 9 || type == 11 || type == 12) {
          check(0x18, 1, 0);
          check(0x18, 0xE0, 0);
          check(0x58, 0, 0);
        }
        if (type >= 16) check(0x18, 0, 3);
      }
      add("lock " + name, {0xF0,0x0F,op,0xC3}, {}, 6);
    }

    // Test the actual destination after decoding SIB, disp32 and
    // address-size override. REX.W overrides 66h. A failed query
    // and a page fault with ZF already set must preserve every bit.
    for (int bits : {16, 32, 64}) {
      if (compat && bits == 64) continue;
      std::vector<u8> code;
      if (!compat) code.push_back(0x67);
      if (bits != 32) code.push_back(0x66);
      if (!compat) code.push_back(bits == 64 ? 0x4C : 0x44);
      // Destination EBX or R11. Source [edi + ecx*4 + 8].
      code.insert(code.end(), {0x0F, 2, 0x9C, 0x8F, 8, 0, 0, 0});
      constexpr u64 sentinel = 0x56789ABCDEF51234;
      ArchState s = {.rbx = sentinel, .rcx = 2, .rdi = DATA_ADDR - 16, .r11 = sentinel,
                     .rflags = 2 | FL_ZF};
      auto label = std::format("lar{} indexed ", bits);
      add(label + "success", code, s, -1, {8, 0});
      assert(wide_lar_destination(tests.back()) == (bits == 16 ? -1 : compat ? 3 : 11));
      add(label + "failure", code, s, -1, {0, 0});
      s.rdi = GUEST_MEM_SIZE - 17;
      add(label + "fault", code, s, 14);
    }
  }

  // LLDT and LTR use 16-bit selectors independent of operand size.
  // Test the cached selector and, for LTR, read back the busy bit.
  for (bool compat : {false, true}) for (bool task : {false, true}) {
    const std::string op = task ? "ltr" : "lldt";
    auto load = [&](std::string name, int bits, bool mem, u8 sel, u8 access,
                    u32 base_hi, u8 reserved, int fault = -1) {
      TestCase t;
      t.category = "System descriptor loads";
      t.name = std::format("{} {}{} {} {}", compat ? 32 : 64, op, bits,
                           mem ? "memory" : "register", name);
      t.compat_mode = compat;
      t.enable_paging = true;
      t.expect_fault = fault >= 0;
      t.expected_vector = fault;
      t.initial.rsi = GDT_ADDR + (sel & 0xF8);
      t.code = {0xC6,0x46,5,access, 0xC7,0x46,8,u8(base_hi),u8(base_hi >> 8),
                u8(base_hi >> 16),u8(base_hi >> 24), 0xC6,0x46,13,reserved};
      if (bits == 16) t.code.push_back(0x66);
      if (bits == 64) t.code.push_back(0x48);
      u8 modrm = (task ? 0x18 : 0x10) | (mem ? 0x07 : 0xC3);
      t.code.insert(t.code.end(), {0x0F,0x00,modrm});
      if (mem) t.init_data = {sel, 0};
      else t.initial.rbx = 0xFEDCAB9800000000ULL | sel;
      if (mem || !t.expect_fault) t.initial.rdi = DATA_ADDR;
      if (!t.expect_fault)
        t.code.insert(t.code.end(), {0x0F,0x00,u8(task ? 0x4F : 0x47),2, 0x8B,0x46,4});
      tests.push_back(std::move(t));
    };
    const u8 access = task ? 0x89 : 0x82;
    for (int bits : {16, 32, 64}) {
      if (compat && bits == 64) continue;
      for (bool mem : {false, true}) {
        load("present", bits, mem, 0x18, access, 0, 0);
        load("not present", bits, mem, 0x18, access & 0x7F, 0, 0, 11);
        load("bad type", bits, mem, 0x18, 0x8B, 0, 0, 13);
      }
    }
    load("reserved type", 32, false, 0x18, access, 0, 1, compat ? -1 : 13);
    load("ignored bits", 32, false, 0x18, access, 0, 0xE0);
    load("noncanonical", 32, false, 0x18, access, 0x01000000, 0, compat ? -1 : 13);
    if (!compat && host_has(feature::LA57))
      load("57-bit base", 32, false, 0x18, access, 0x00010000, 0);
    load("last entry", 32, false, 0x58, access, 0, 0, compat ? -1 : 13);
    load("last entry absent", 32, false, 0x58, access & 0x7F, 0, 0,
         !compat && task && !amd_host() ? 13 : 11);
  }

  // Read GDTR and IDTR back with SGDT and SIDT. The store checks
  // both fields even when 66h limits the loaded base to 24 bits.
  for (bool compat : {false, true}) for (bool idt : {false, true}) {
    for (bool o16 : {false, true}) {
      auto add = [&](std::string name, std::vector<u8> code, ArchState in,
                     int fault = -1, std::vector<u8> data = {}) {
        tests.push_back({.name = std::format("{} {} {} {}", compat ? 32 : 64,
                             idt ? "IDT" : "GDT", o16 ? "66h" : "default", name),
                         .category = "Descriptor tables", .code = std::move(code),
                         .initial = in, .init_data = std::move(data),
                         .expect_fault = fault >= 0, .expected_vector = fault,
                         .compat_mode = compat, .enable_paging = true});
      };
      u8 load = idt ? 0x1F : 0x17;
      u8 store = idt ? 0x0F : 0x07;
      std::vector<u8> roundtrip;
      if (o16) roundtrip.push_back(0x66);
      roundtrip.insert(roundtrip.end(), {0x0F,1,load, 0x0F,1,u8(store | 0x40),16});
      std::vector<u8> data = {0x5F,0,0x76,0x54,0x32,0x10,0xCD,0x12,0,0};
      add("round trip", roundtrip, {.rdi = DATA_ADDR}, -1, data);
      add("last base byte missing", roundtrip, {.rdi = GUEST_MEM_SIZE - (compat ? 5 : 9)}, 14);
      if (compat) continue;
      data[9] = 1;
      add("noncanonical base", roundtrip, {.rdi = DATA_ADDR}, 13, data);
      if (host_has(feature::LA57)) {
        data[9] = 0;
        data[8] = 1;
        add("57-bit base", roundtrip, {.rdi = DATA_ADDR}, -1, data);
      }
      if (!host_has(feature::FSGSBASE)) continue;
      for (u8 modrm : {load, store}) {
        // WRFSBASE RSI. FS:FFFFFFFEh maps the limit to DATA_ADDR,
        // and FS:0 maps the base outside the guest's identity map.
        std::vector<u8> code = {0xF3,0x48,0x0F,0xAE,0xD6, 0x64,0x67};
        if (o16) code.push_back(0x66);
        code.insert(code.end(), {0x0F,1,modrm});
        add(modrm == load ? "load wrap" : "store wrap", code,
            {.rsi = DATA_ADDR - 0xFFFFFFFEULL, .rdi = 0xFFFFFFFE}, 14);
      }
    }
  }

  // Load the same selector from each far pointer layout. Read the
  // visible selector back after a successful load.
  for (bool compat : {false, true}) {
    auto add = [&](std::string category, std::string name, std::vector<u8> code,
                   ArchState in, int fault = -1, std::vector<u8> data = {}) {
      tests.push_back({.name = (compat ? "32 " : "64 ") + name,
                       .category = category, .code = std::move(code),
                       .initial = in, .init_data = std::move(data),
                       .expect_fault = fault >= 0, .expected_vector = fault,
                       .compat_mode = compat, .enable_paging = true});
    };
    for (int bits : {16, 32, 64}) {
      if (bits == 64 && compat) continue;
      auto size_prefix = [&](std::vector<u8> &code) {
        if (bits == 16) code.push_back(0x66);
        if (bits == 64) code.push_back(0x48);
      };
      struct Form { const char *name; u8 op, seg; };
      for (auto f : {Form{"les",0xC4,0}, {"lds",0xC5,3}, {"lss",0xB2,2},
                     {"lfs",0xB4,4}, {"lgs",0xB5,5}}) {
        bool legacy = f.op >= 0xC4;
        if (legacy && !compat) continue;
        for (u8 sel : {0x10, 1, 2, 3}) {
          if (sel != 0x10 && f.seg != 2) continue;
          std::vector<u8> code;
          size_prefix(code);
          if (!legacy) code.push_back(0x0F);
          code.insert(code.end(), {f.op,0x07, 0x8C,u8(0xC3 | (f.seg << 3))});
          // REX.W selects a dword offset on Zen 4, a qword on
          // Emerald Rapids. Put the same selector at both positions.
          std::vector<u8> data = {0x34,0x12,0xAB,0xCD,sel,0,0xEF,0x98,sel,0};
          if (bits == 16) { data[2] = sel; data[3] = 0; }
          bool fault = sel != 0x10 && (compat || !amd_host());
          add("Far pointer loads", std::format("{}{} sel={:x}", f.name, bits, sel),
              code, {.rdi = DATA_ADDR}, fault ? 13 : -1, data);
        }
        if (!legacy) {
          std::vector<u8> code;
          size_prefix(code);
          code.insert(code.end(), {0x0F,f.op,0xC7});
          add("Far pointer loads", std::format("{}{} register", f.name, bits), code, {}, 6);
        }
      }
      for (bool mem : {false, true}) {
        auto label = std::format("{} {}", bits, mem ? "memory" : "register");
        if (compat || !host_has(7, 1, CPUID_EAX, 18)) {
          std::vector<u8> code = {0xF2};
          size_prefix(code);
          code.insert(code.end(), {0x0F,0,u8(mem ? 0x37 : 0xF3)});
          add("System selector inputs", "lkgs disabled " + label, code,
              mem ? ArchState{.rdi = GUEST_MEM_SIZE} : ArchState{}, 6);
        }
        // SMSW to memory observes all low CR0 bits without changing
        // flags. PE stays set even when the source is even.
        for (u8 value : {0, 2, 4, 8, 15}) {
          std::vector<u8> code;
          size_prefix(code);
          code.insert(code.end(), {0x0F,1,u8(mem ? 0x37 : 0xF3), 0x0F,1,0x67,8});
          ArchState in{.rdi = DATA_ADDR};
          if (!mem) in.rbx = 0xABCD0000ULL | value;
          add("System selector inputs", std::format("lmsw {} value={}", label, value), code,
              in, -1, mem ? std::vector<u8>{value,0xFF} : std::vector<u8>{});
        }
      }
    }
    add("System selector inputs", "lmsw split", {0x0F,1,0x37}, {.rdi = GUEST_MEM_SIZE - 1}, 14);
    add("System selector inputs", "lock lmsw", {0xF0,0x0F,1,0x37}, {}, 6);
  }

  // A null FS or GS invalidates its descriptor cache. GDT[0] may
  // contain unrelated data, including a nonzero base field.
  if (host_has(feature::FSGSBASE)) {
    for (bool gs : {false, true}) for (bool mov : {false, true}) {
      for (u8 sel : {0, 1, 2, 3, 16}) {
        u8 ext = gs ? 8 : 0;
        std::vector<u8> code = {
          0xC7,6,0,0,0x34,0x12,                       // GDT[0] base = 1234h
          0xF3,0x48,0x0F,0xAE,u8(0xD0 + ext)};       // WRFSBASE or WRGSBASE RAX
        if (mov) code.insert(code.end(), {0x8E,u8(0xE3 + ext)});
        else code.insert(code.end(), {0x0F,u8(gs ? 0xB5 : 0xB4),7});
        code.insert(code.end(), {0xF3,0x48,0x0F,0xAE,u8(0xC1 + ext)}); // read base into RCX
        tests.push_back({.name = std::format("64 {} {} base sel={:x}", mov ? "mov" : "load far",
                                             gs ? "gs" : "fs", sel),
                         .category = "Segment base loads", .code = std::move(code),
                         .initial = {.rax = 0x132451234, .rbx = sel, .rsi = GDT_ADDR, .rdi = DATA_ADDR},
                         .init_data = {1,2,3,4,sel,0}, .enable_paging = true});
      }
    }
  }
  // RPL alone suffices for #GP on a DPL 0 data segment at CPL 0.
  for (bool compat : {false, true}) for (u8 op : {0xB4, 0xB5}) {
    tests.push_back({.name = std::format("{} {} RPL 3", compat ? 32 : 64, op == 0xB4 ? "lfs" : "lgs"),
                     .category = "Segment base loads", .code = {0x0F,op,7},
                     .initial = {.rdi = DATA_ADDR}, .init_data = {1,2,3,4,0x13,0},
                     .expect_fault = true, .expected_vector = 13,
                     .compat_mode = compat, .enable_paging = true});
  }

  // Data breakpoints see the descriptor behind the selector, including
  // the second entry of a 16-byte system descriptor. Set DR0 and DR7
  // directly so the setup does not change flags or touch the entry.
  for (bool compat : {false, true}) {
    struct Op { const char *name; std::vector<u8> bytes; u8 selector; bool writes; bool query = false; };
    for (auto op : {Op{"lar", {0x0F,2,0xD8}, 0x18, false, true},
                    {"lsl", {0x0F,3,0xD8}, 0x18, false, true},
                    {"lldt", {0xC6,0x46,5,0x82, 0x0F,0,0xD0}, 0x18, false},
                    {"ltr", {0x0F,0,0xD8}, 0x18, true},
                    {"lfs", {0x0F,0xB4,7}, 0x10, true},
                    {"verr", {0x0F,0,0xE0}, 0x10, false},
                    {"verw", {0x0F,0,0xE8}, 0x10, false},
                    {"mov fs", {0x8E,0xE0}, 0x10, true},
                    {"lar RPL", {0x0F,2,0xD8}, 0x1B, false}}) {
      bool pair = op.selector == 0x18 && (!compat || (amd_host() && op.query));
      u64 addr = GDT_ADDR + (op.selector & 0xF8);
      for (int off : {0, 4, 5, 7, 8, 12, 15}) for (bool write : {false, true}) {
        // LLDT starts with a store that changes the type to LDT.
        if (op.bytes[0] == 0xC6 && off == 5) continue;
        bool hit = write ? op.writes && off < 8 && (!amd_host() || off == 5)
                         : off < 8 || pair;
        tests.push_back({.name = std::format("{} {} descriptor +{} {}", compat ? 32 : 64,
                                            op.name, off, write ? "write" : "read/write"),
                         .category = "Descriptor breakpoints", .code = op.bytes,
                         .initial = {.rax = op.selector, .rsi = addr, .rdi = DATA_ADDR,
                                     .dr = {addr + off}, .dr7 = write ? 0x10401U : 0x30401U},
                         .init_data = {1,2,3,4,op.selector,0},
                         .expect_fault = hit, .expected_vector = hit ? 1 : -1,
                         .compat_mode = compat, .enable_paging = true});
      }
    }
  }

  // Group 6, LAR and LSL must fetch the entire address before a
  // bad mode, opcode digit or LOCK can raise #UD. Keep the operand
  // unmapped to distinguish an instruction fault from a data fault.
  for (bool compat : {false, true}) {
    auto check = [&](u8 op, u8 digit, u8 rm, int length, bool lock) {
      bool sib = rm == 4;
      std::vector<u8> code(length - 3 - lock - sib, 0x36);
      if (lock) code.push_back(0xF0);
      code.insert(code.end(), {0x0F,op,u8((digit << 3) | rm)});
      if (sib) code.push_back(0x24);
      tests.push_back({.name = std::format("{} {}0f {:02x} /{} rm={:x} length={}", compat ? 32 : 64,
                                          lock ? "lock " : "", op, digit, rm, length),
                       .category = "Descriptor instruction length", .code = std::move(code),
                       .initial = {.rsp = GUEST_MEM_SIZE}, .expect_fault = true,
                       .expected_vector = length > 15 ? 13 : 6, .compat_mode = compat,
                       .enable_paging = true});
    };
    for (u8 digit = 0; digit < 8; digit++) {
      check(0, digit, 0xC0, 15, true);
      check(0, digit, 4, 16, true);
      if (digit >= 6) check(0, digit, 4, 16, false);
    }
    for (u8 op : {0, 2, 3}) {
      check(op, 4, 4, 15, true);
      check(op, 4, 0xC0, 16, true);
      if (op != 0) check(op, 4, 4, 16, true);
    }
  }

  // VERR and VERW have a fixed word source. The o32 and o64
  // spellings ignore all high register bits and read no extra bytes.
  for (bool compat : {false, true}) for (bool write : {false, true}) {
    const std::string op = write ? "verw" : "verr";
    const u8 group = write ? 0x28 : 0x20;
    auto add = [&](std::string name, std::vector<u8> code, ArchState in,
                   int fault = -1, std::vector<u8> data = {}) {
      tests.push_back({.name = std::format("{} {} {}", compat ? 32 : 64, op, name),
                       .category = "Segment verification operands", .code = std::move(code),
                       .initial = in, .init_data = std::move(data),
                       .expect_fault = fault >= 0, .expected_vector = fault,
                       .compat_mode = compat, .enable_paging = true});
    };
    for (int bits : {16, 32, 64}) {
      if (compat && bits == 64) continue;
      auto code = [&](u8 rm) {
        std::vector<u8> bytes;
        if (bits == 16) bytes.push_back(0x66);
        if (bits == 64) bytes.push_back(0x48);
        bytes.insert(bytes.end(), {0x0F,0,u8(group | rm)});
        return bytes;
      };
      std::string size = std::format("o{} ", bits);
      add(size + "register", code(0xC3), {.rbx = 0xFEDCBA9876540010});
      add(size + "memory", code(7), {.rdi = DATA_ADDR}, -1, {0x10,0});
      add(size + "last word", code(7), {.rdi = GUEST_MEM_SIZE - 2});
      add(size + "split word", code(7), {.rdi = GUEST_MEM_SIZE - 1}, 14);
    }
    u8 reg = group | 0xC3, mem = group | 7;
    if (!compat) {
      add("REX.RB r11w", {0x45,0x0F,0,reg}, {.rbx = 0, .r11 = 0xFFFF0010});
      add("noncanonical DS", {0x0F,0,mem}, {.rdi = 1ULL << 56}, 13);
      add("noncanonical SS", {0x0F,0,u8(group | 4),0x24}, {.rsp = 1ULL << 56}, 12);
    }
    // A null GDT selector fails even if entry zero looks writable.
    add("null index", {0xC6,0x46,5,0xF2, 0x0F,0,reg}, {.rbx = 3, .rsi = GDT_ADDR});
    add("invalid LDT", {0x0F,0,reg}, {.rbx = 4});
    // LLDT loads a table at DATA_ADDR. Selector 7 names its first
    // entry with RPL 3. All eight bytes must lie within the limit.
    for (u8 limit : {6, 7}) {
      add(std::format("LDT limit {}", limit),
          {0xC7,6,limit,0,u8(DATA_ADDR),u8(DATA_ADDR >> 8),
           0xC7,0x46,4,u8(DATA_ADDR >> 16),0x82,0,0, 0x0F,0,0xD0, 0x0F,0,reg},
          {.rax = 0x18, .rbx = 7, .rsi = GDT_ADDR + 0x18}, -1, {0,0,0,0,0,0xF2,0,0});
    }
    // Move the GDT so entry 18h starts on an unmapped page.
    // A short limit suppresses the implicit read. Otherwise #PF
    // must restore the initial flags even when ZF was set.
    for (u8 limit : {30, 31}) {
      const u64 base = GUEST_MEM_SIZE - 24;
      std::vector<u8> table(10);
      table[0] = limit;
      memcpy(table.data() + 2, &base, sizeof(base));
      add(std::format("GDT limit {}", limit),
          {0xC7,0x46,8,0xFF,0xFF,0,0, 0xC7,0x46,12,0,0x9B,0xAF,0,
           0x0F,1,0x17, 0x0F,0,reg}, {.rbx = 0x18, .rsi = base, .rdi = DATA_ADDR},
          limit == 31 ? 14 : -1, std::move(table));
    }
  }

  // Verify permissions without loading the segment. Changing P
  // alone must not change ZF (APM Vol. 3 VERR and VERW).
  for (bool compat : {false, true}) for (bool write : {false, true}) {
    for (u8 access : {0x02,0x10,0x12,0x16,0x18,0x1A,0x1E}) for (u8 p : {0, 0x80}) {
      for (u8 rpl : {0, 3}) {
        tests.push_back({.name = std::format("{} {} access={:x} RPL={}", compat ? 32 : 64,
                                              write ? "verw" : "verr", access | p, rpl),
                         .category = "Segment verification",
                         .code = {0xC6,0x46,5,u8(access | p), 0x0F,0,u8(write ? 0xE8 : 0xE0)},
                         .initial = {.rax = 0x10ULL | rpl, .rsi = GDT_ADDR + 0x10},
                         .compat_mode = compat, .enable_paging = true});
      }
    }
  }

  // Put selector 18h in the last mapped eight bytes. The upper
  // entry is inside the GDT limit but on a missing page. Entry 8
  // is a valid accessed code segment for the exception handlers.
  for (bool compat : {false, true}) for (u8 type : {2, 9, 11, 12, 18}) {
    for (bool present : {false, true}) for (u8 sel : {0x18, 0x1B}) {
      auto check = [&](const char *name, u8 opcode, u8 modrm, int fault) {
        const u64 base = GUEST_MEM_SIZE - 32;
        std::vector<u8> data(10);
        data[0] = 39;
        memcpy(data.data() + 2, &base, sizeof(base));
        tests.push_back({.name = std::format("{} {} split type={:x} P={} RPL={}",
                                             compat ? 32 : 64, name, type, present, sel & 3),
                         .category = "Split system descriptors",
                         .code = {0xC7,0x46,8,0xFF,0xFF,0,0, 0xC7,0x46,12,0,0x9B,0xAF,0,
                                  0xC7,0x46,24,0x67,0,0,0, 0xC7,0x46,28,0,u8(type | (present << 7)),0,0,
                                  0x0F,1,0x17, 0x0F,opcode,modrm},
                         .initial = {.rbx = sel, .rsi = base, .rdi = DATA_ADDR},
                         .init_data = std::move(data), .expect_fault = fault >= 0,
                         .expected_vector = fault, .compat_mode = compat, .enable_paging = true});
      };
      bool pair = sel == 0x18 && (type == 2 || type == 9 || type == 11) && (!compat || amd_host());
      // VERR and VERW reject system descriptors from the first
      // eight bytes. Neither reads the missing second entry.
      check("verr", 0, 0xE3, -1);
      check("verw", 0, 0xEB, -1);
      check("lar", 2, 0xC3, pair || (sel == 0x18 && type == 12) ? 14 : -1);
      check("lsl", 3, 0xC3, pair ? 14 : -1);
      int valid = !present ? 11 : compat ? -1 : 14;
      check("lldt", 0, 0xD3, type == 2 ? valid : 13);
      check("ltr", 0, 0xDB, !compat && !amd_host() ? 14 : type == 9 ? valid : 13);
    }
  }

  // =====================================================================
  // LTR r/m16 (0F 00 /3) and STR (0F 00 /1)
  // =====================================================================
  cat = "System LTR";
  {
    // The GDT's TSS descriptor (selector 0x18) is an available 64-bit TSS
    // in memory although TR already holds it as busy, so a first LTR
    // succeeds and marks it busy; STR to memory reads the selector back.
    // The checks of the SDM's Operation section, in order: a null selector
    // #GP(0); an LDT selector or one beyond the GDT limit #GP(selector);
    // a descriptor that is not an available TSS #GP(selector).
    auto ltr = [&](const std::string &name, std::vector<u8> code, ArchState init,
                   std::vector<u8> data, size_t cmp_len) {
      TestCase tc;
      tc.name = name;
      tc.category = cat;
      tc.code = std::move(code);
      tc.initial = init;
      tc.flags_mask = FL_ALL;
      tc.init_data = std::move(data);
      tc.compare_data_len = cmp_len;
      tests.push_back(std::move(tc));
    };
    const std::vector<u8> ltr_ax = {0x0F, 0x00, 0xD8};   // ltr ax
    const std::vector<u8> str_mem = {0x0F, 0x00, 0x0F};  // str word [rdi]
    auto then_str = [&](std::vector<u8> code) {
      code.insert(code.end(), str_mem.begin(), str_mem.end());
      return code;
    };
    const std::vector<u8> zero2(2, 0);
    ltr("ltr ax (0x18, available TSS); str [rdi]", then_str(ltr_ax), {.rax = 0x18, .rdi = DATA_ADDR}, zero2, 2);
    ltr("ltr ax (0x1B, RPL kept); str [rdi]", then_str(ltr_ax), {.rax = 0x1B, .rdi = DATA_ADDR}, zero2, 2);
    // ltr word [rdi]; str word [rdi+8]
    ltr("ltr word [rdi] (0x18); str [rdi+8]", {0x0F, 0x00, 0x1F, 0x0F, 0x00, 0x4F, 0x08},
        {.rdi = DATA_ADDR}, {0x18, 0x00, 0, 0, 0, 0, 0, 0, 0, 0}, 10);
    add_fault("ltr ax twice (busy TSS → #GP(0x18))", {0x0F, 0x00, 0xD8, 0x0F, 0x00, 0xD8}, {.rax = 0x18}, 13);
    add_fault("ltr ax (null selector → #GP(0))", ltr_ax, {.rax = 0}, 13);
    add_fault("ltr ax (0x3, null with RPL → #GP(0))", ltr_ax, {.rax = 0x3}, 13);
    add_fault("ltr ax (0x1C, LDT selector → #GP(0x1C))", ltr_ax, {.rax = 0x1C}, 13);
    add_fault("ltr ax (0x100, beyond the GDT limit → #GP(0x100))", ltr_ax, {.rax = 0x100}, 13);
    add_fault("ltr ax (0x8000, far beyond the GDT → #GP(0x8000))", ltr_ax, {.rax = 0x8000}, 13);
    add_fault("ltr ax (0x10, data segment → #GP(0x10))", ltr_ax, {.rax = 0x10}, 13);
    add_fault("ltr ax (0x08, code segment → #GP(0x08))", ltr_ax, {.rax = 0x08}, 13);
    add_fault("ltr ax (0x28, gate descriptor → #GP(0x28))", ltr_ax, {.rax = 0x28}, 13);
  }

  // =====================================================================
  // SYSCALL and SYSRET with their MSRs, and what CPL 3 reaches by them
  // =====================================================================
  cat = "System fast call";
  {
    // The model runs in system mode here, delivering exceptions through a
    // mirror of the guest's IDT, so a return to CPL 3 can end in a fault
    // there whose vector, RIP and pushed RFLAGS are the observed outcome.
    const u32 MSR_EFER = 0xC0000080, MSR_STAR = 0xC0000081, MSR_LSTAR = 0xC0000082,
              MSR_CSTAR = 0xC0000083, MSR_FMASK = 0xC0000084;
    const u64 EFER_SCE = 0x501;                      // LME + LMA + SCE
    const u64 STAR = (0x43ULL << 48) | (0x08ULL << 32);  // SYSRET: CS 0x53/0x43, SS 0x4B; SYSCALL: CS 0x08, SS 0x10
    auto sys = [&](const std::string &name, std::vector<u8> code, ArchState init,
                   std::vector<std::pair<u32, u64>> msrs, int vec = -2, bool compat = false) {
      TestCase tc;
      tc.name = name;
      tc.category = cat;
      tc.code = std::move(code);
      tc.initial = init;
      tc.flags_mask = FL_ALL;
      tc.enable_paging = true;
      tc.system_mode = true;
      tc.compat_mode = compat;
      tc.msrs = std::move(msrs);
      if (vec != -2) {
        tc.expect_fault = true;
        tc.expected_vector = vec;
      }
      tests.push_back(std::move(tc));
    };
    // Layout: the instruction at offset 0, a UD2 behind it that only a
    // missing transfer would reach, NOPs, and the transfer target at
    // offset 8: nothing (the harness's HLT) for an entry to CPL 0, the
    // instruction under test for a return to CPL 3.
    auto layout = [](std::vector<u8> insn, std::vector<u8> target) {
      std::vector<u8> code = std::move(insn);
      code.insert(code.end(), {0x0F, 0x0B});
      while (code.size() < 8) code.push_back(0x90);
      code.insert(code.end(), target.begin(), target.end());
      return code;
    };
    const std::vector<u8> ud2 = {0x0F, 0x0B}, sysretq = {0x48, 0x0F, 0x07};
    const u64 TARGET = CODE_ADDR + 8;
    const std::vector<std::pair<u32, u64>> to_cpl3 = {{MSR_EFER, EFER_SCE}, {MSR_STAR, STAR}};
    // Counter zero is valid on both guests. With PCE clear, CPL 3
    // still faults before reading the PMU. MOV preserves all flags.
    sys("rdpmc CPL3 PCE=0", layout(sysretq, {0xB9,0,0,0,0, 0x0F,0x33, 0x0F,0x0B}),
        {.rcx = TARGET, .r11 = 0xAD7}, to_cpl3, 13);
    // Set CR0.AM, then return with RFLAGS.AC set. A dword at +4
    // reaches UD2, but a qword there raises #AC. On Emerald Rapids
    // #AC also wins over a missing page. Check the saved fault RIP.
    for (bool wide : {false, true}) {
      for (u64 addr : {u64(DATA_ADDR + 2), u64(DATA_ADDR + 4), u64(DATA_ADDR + 8),
                       u64(GUEST_MEM_SIZE - 1)}) {
        std::vector<u8> op = {0xF3};
        if (wide) op.push_back(0x48);
        op.insert(op.end(), {0x0F,0xAE,0x27, 0x0F,0x0B});
        bool enabled = host_has(feature::PT) && host_has(feature::PTWRITE);
        bool aligned = addr % (wide ? 8 : 4) == 0;
        sys(std::format("ptwrite{} CPL3 AC at {:#x}", wide ? 64 : 32, addr),
            layout({0x0F,0x22,0xC0, 0x48,0x0F,0x07}, op),
            {.rax = CR0_GUEST | (1ULL << 18), .rcx = TARGET, .rdi = addr, .r11 = 0x40202},
            to_cpl3, enabled && !aligned ? 17 : 6);
      }
    }
    // Read the selectors and the full RSP on entry. The 48h byte
    // also distinguishes 64-bit code from a compatibility-mode DEC.
    const std::vector<u8> entry = {0x8C,0xC8, 0x8C,0xD3, 0x48,0x89,0xE7};
    const std::vector<u8> user = {0x8C,0xC8, 0x8C,0xD3, 0x89,0xE7, 0x0F,0x0B};
    const std::vector<u8> sysretd = {0x0F,0x07};
    for (bool compat : {false, true}) {
      const char *mode = compat ? "compat" : "64";
      for (u64 low : {0, 1, 2, 3}) {
        // R11 saves RF clear. Leave IF set and mask DF. Set only
        // the expected entry point so the wrong MSR cannot pass.
        sys(std::format("syscall {} STAR[33:32]={}", mode, low),
            layout({0x0F,0x05}, entry), {.rflags = initial_flags() | 0x10600},
            {{MSR_EFER, EFER_SCE}, {MSR_STAR, STAR | (low << 32)},
             {compat ? MSR_CSTAR : MSR_LSTAR, TARGET}, {MSR_FMASK, 0x400}},
            compat && !amd_host() ? 6 : -2, compat);
        // Observe SS via MOV at CPL 3. AMD preserves the RPL bits
        // (APM Vol. 3 p. 495), Intel sets them (SDM Vol. 2B p. 4-710).
        for (bool wide : {false, true}) {
          if (wide && compat) continue;
          sys(std::format("sysret{} {} STAR[49:48]={}", wide ? "q" : "d", mode, low),
              layout(wide ? sysretq : sysretd, user), {.rcx = TARGET, .r11 = 0x403},
              {{MSR_EFER, EFER_SCE}, {MSR_STAR, (0x40 + low) << 48}}, 6, compat);
        }
      }
    }
    for (u8 op : {0x05, 0x07})
      sys(std::format("lock 0f {:02x}", op), {0xF0,0x0F,op}, {}, to_cpl3, 6);
    sys("lock swapgs", {0xF0,0x0F,0x01,0xF8}, {}, {}, 6);

    // Install a nonflat SS before SYSRETD. AMD retains its base
    // and B bit. Intel installs a flat stack. With ESP = ESI =
    // CODE_ADDR, AMD reads the data pattern and Intel the code bytes.
    for (bool pop : {false, true}) {
      u64 base = pop ? DATA_ADDR : DATA_ADDR - CODE_ADDR;
      u64 desc = 0x008F93000000FFFFULL | (base << 16) | (pop ? 0 : 1ULL << 54);
      std::vector<u8> code = {0x48,0x89,0x17, 0x8E,0xD0, 0x0F,0x07, 0x90};
      if (pop) code.push_back(0x5B); // pop ebx with incoming SS.B = 0
      else code.insert(code.end(), {0x36,0x8B,0x1E}); // mov ebx,ss:[esi]
      code.insert(code.end(), ud2.begin(), ud2.end());
      sys(pop ? "sysretd stack width" : "sysretd stack base", code,
          {.rax = 0x10, .rcx = TARGET, .rdx = desc, .rsi = CODE_ADDR,
           .rdi = GDT_ADDR + 16, .rsp = CODE_ADDR, .r11 = 0x202}, to_cpl3, 6);
      tests.back().init_data = {1,2,3,4};
    }

    // A return to ring 3 can clear the FS or GS selector. Its MSR
    // base still participates in a user load. Cancel the entire
    // 64-bit base with R8 so a truncated or lost base misses DATA_ADDR.
    for (bool iret : {false, true}) for (bool gs : {false, true}) {
      for (u64 selector : {0, 0x10, 0x5B}) {
        const u64 base = 0x123400ABCDDC;
        std::vector<u8> code = {
          0x8E,u8(gs ? 0xEE : 0xE6), 0x0F,0x30,  // mov gs/fs,si; wrmsr
          0x6A,0x5B, 0x57};                      // user SS, RSP
        if (iret) code.insert(code.end(), {0x6A,2});
        code.insert(code.end(), {0x6A,0x53, 0x53, 0x48,u8(iret ? 0xCF : 0xCB)});
        code.resize(16, 0xF4);
        code.insert(code.end(), {
          0x8C,u8(gs ? 0xEB : 0xE3),             // mov ebx,gs/fs
          u8(gs ? 0x65 : 0x64),0x41,0x8B,0,      // mov eax,gs/fs:[r8]
          0x0F,0x0B});
        sys(std::format("{} {} base with selector {:#x}", iret ? "iretq" : "retfq",
                        gs ? "gs" : "fs", selector), code,
            {.rax = u32(base), .rbx = CODE_ADDR + 16, .rcx = 0xC0000100U + gs,
             .rdx = base >> 32, .rsi = selector, .rdi = STACK_TOP - 0x120,
             .r8 = DATA_ADDR - base}, {}, 6);
        tests.back().init_data = {1,2,3,4};
      }
    }

    // Give GS and KERNEL_GS_BASE distinct bases. Read the swapped
    // MSR and access the same GS offset before and after restoring GS.
    sys("swapgs twice with GS loads and kernel base readback",
        {0x0F,0x30, 0xFF,0xC1, 0x83,0xC0,4, 0x0F,0x30,  // wrmsr twice
         0x0F,0x01,0xF8, 0x65,0x8B,0x1E, 0x0F,0x32,    // mov ebx,gs:[rsi], rdmsr
         0x0F,0x01,0xF8, 0x65,0x8B,0x3E},               // mov edi,gs:[rsi]
        {.rax = DATA_ADDR, .rcx = 0xC0000101, .rdx = 0, .rsi = 0}, {});
    tests.back().init_data = {1,2,3,4,5,6,7,8};

    // SYSENTER and SYSEXIT (SDM Vol. 2B pp. 4-702–708,
    // APM Vol. 3 pp. 491–494). AMD KVM emulates SYSEXIT on #UD.
    // Its REX.W path checks the whole MSR for zero. Intel checks
    // SYSENTER_CS[15:2] for both operand sizes.
    const u32 MSR_CS = 0x174, MSR_ESP = 0x175, MSR_EIP = 0x176;
    const u64 stack = STACK_TOP - 0x100;
    const std::vector<u8> sysexitd = {0x0F,0x35}, sysexitq = {0x48,0x0F,0x35};
    for (bool compat : {false, true}) {
      const char *mode = compat ? "compat" : "64";
      // Execute from both user modes. A valid SYSENTER always
      // reaches a 64-bit entry point on Intel. On AMD a 64-bit
      // CPL 0 SYSENTER produces KVM_EXIT_INTERNAL_ERROR instead
      // of a guest result. test-basic covers that native case.
      auto ret = compat ? sysretd : sysretq;
      auto code = layout(ret, {0x0F,0x34, 0x0F,0x0B});
      code.insert(code.end(), entry.begin(), entry.end());
      sys(std::format("sysenter {} CPL 3", mode), code, {.rcx = TARGET, .r11 = 0x602},
          {{MSR_EFER, EFER_SCE}, {MSR_STAR, STAR}, {MSR_CS, 9},
           {MSR_ESP, stack}, {MSR_EIP, TARGET + 4}}, amd_host() ? 6 : -2);
      sys(std::format("sysexit {} CPL 3", mode), layout(ret, sysexitd),
          {.rcx = TARGET, .rdx = TARGET + 2, .r11 = 0x202},
          {{MSR_EFER, EFER_SCE}, {MSR_STAR, STAR}, {MSR_CS, 8}}, 13);

      for (u64 cs : {0, 1, 2, 3, 4, 8, 11, 0x10000}) {
        bool null = !(cs & 0xFFFC);
        if (compat || !amd_host())
          sys(std::format("sysenter {} CS={:#x}", mode, cs), layout({0x0F,0x34}, entry),
              {.rflags = initial_flags() | 0x600}, {{MSR_CS, cs}, {MSR_ESP, stack}, {MSR_EIP, TARGET}},
              amd_host() ? 6 : null ? 13 : -2, compat);
        for (bool wide : {false, true}) {
          if (wide && compat) continue;
          bool fault = wide && amd_host() ? cs == 0 : null;
          sys(std::format("sysexit{} {} CS={:#x}", wide ? "q" : "d", mode, cs),
              layout(wide ? sysexitq : sysexitd, user), {.rcx = stack, .rdx = TARGET},
              {{MSR_CS, cs}}, fault ? 13 : 6, compat);
        }
      }
    }
    // Only a 64-bit return checks the full register values.
    for (bool wide : {false, true}) {
      for (bool sp : {false, true}) {
        for (u64 bad : {1ULL << 47, 1ULL << 56}) {
          sys(std::format("sysexit{} {} bit {:#x}", wide ? "q" : "d", sp ? "rcx" : "rdx", bad),
              layout(wide ? sysexitq : sysexitd, user),
              {.rcx = stack | (sp ? bad : 0), .rdx = TARGET | (sp ? 0 : bad)},
              {{MSR_CS, 8}}, wide ? 13 : 6);
        }
      }
    }
    for (u8 op : {0x34, 0x35})
      sys(std::format("lock 0f {:02x}", op), {0xF0,0x0F,op}, {}, {}, 6);

    // SDM Vol. 2D p. 6-9, APM Vol. 2 pp. 177–178. Check the
    // CPU's maximum width with four-level paging, and read back
    // the high dword when the MSR accepts the write. KVM also
    // exposes CSTAR on Intel. AMD uses 32-bit SYSENTER_EIP/ESP.
    for (u32 msr : {0xC0000100u, 0xC0000101u, 0xC0000102u, MSR_LSTAR, MSR_CSTAR,
                    MSR_FMASK, MSR_CS, MSR_ESP, MSR_EIP, 0x600u}) {
      for (u64 value : {0x123456789ABULL, 1ULL << 47, 1ULL << 56, 0xFFFF800000000000ULL}) {
        bool pointer = msr != MSR_CS && msr != MSR_FMASK &&
                       !(amd_host() && (msr == MSR_ESP || msr == MSR_EIP));
        bool bad = value == (1ULL << 56) || (value == (1ULL << 47) && !host_has(feature::LA57));
        bool fault = (pointer && bad) || (amd_host() && msr == 0x600);
        sys(std::format("wrmsr {:#x} value {:#x}", msr, value),
            {0x0F,0x30, 0x0F,0x32}, {.rax = u32(value), .rcx = msr, .rdx = value >> 32},
            {}, fault ? 13 : -2);
      }
    }

    // SDM Vol. 3A §4.5.2. A 57-bit CPU accepts the MSR write
    // but a four-level guest rejects this RIP at the instruction.
    // A SYSENTER stack pointer is checked only when used.
    if (host_has(feature::LA57)) {
      const u64 high = 1ULL << 47;
      for (bool compat : {false, true}) {
        const char *mode = compat ? "compat" : "64";
        auto ret = compat ? sysretd : sysretq;
        ArchState state = {.rcx = TARGET, .r11 = 0x602};
        sys(std::format("syscall {} noncanonical entry", mode), layout(ret, {0x0F,0x05}),
            state, {{MSR_EFER, EFER_SCE}, {MSR_STAR, STAR}, {MSR_FMASK, 0x600},
                    {compat ? MSR_CSTAR : MSR_LSTAR, high | TARGET}},
            compat && !amd_host() ? 6 : 13);
        for (bool sp : {false, true}) {
          sys(std::format("sysenter {} high {}", mode, sp ? "ESP" : "EIP"),
              layout(ret, {0x0F,0x34}), state,
              {{MSR_EFER, EFER_SCE}, {MSR_STAR, STAR}, {MSR_CS, 8},
               {MSR_ESP, stack | (sp ? high : 0)}, {MSR_EIP, (TARGET + 2) | (sp ? 0 : high)}},
              amd_host() ? 6 : sp ? -2 : 13);
        }
      }
    }

    // SYSCALL: RCX := next RIP, R11 := RFLAGS, RFLAGS &= ~FMASK, RIP := LSTAR,
    // CPL stays 0.  IF and DF are set at the call so FMASK's effect shows.
    for (u64 fmask : {0ULL, 0x600ULL}) {
      ArchState s = {.rflags = initial_flags() | 0x600};
      sys(std::format("syscall (FMASK={:#x})", fmask), layout({0x0F, 0x05}, {}), s,
          {{MSR_EFER, EFER_SCE}, {MSR_STAR, STAR}, {MSR_LSTAR, TARGET}, {MSR_FMASK, fmask}});
    }

    // SYSRET: RIP := RCX, RFLAGS := (R11 & 3C7FD7H) | 2, CS/SS from STAR[63:48],
    // CPL 3.  The UD2 at the target reports the loaded RIP and RFLAGS.
    {
      ArchState s = {.rcx = TARGET, .r11 = 0x202};
      sys("sysretq to CPL 3 (ud2 there)", layout(sysretq, ud2), s, to_cpl3, 6);
      ArchState f = {.rcx = TARGET, .r11 = 0x2 | FL_ARITH | (1ULL << 16) | (1ULL << 17)};
      sys("sysretq with RF and VM in R11 (masked)", layout(sysretq, ud2), f, to_cpl3, 6);
      sys("sysret to compatibility mode CPL 3 (ud2 there)", layout({0x0F, 0x07}, ud2), s, to_cpl3, 6);
      // Only ECX supplies EIP. Check the full RCX and the untouched
      // bits of RAX after a byte write in compatibility mode.
      ArchState high = {.rax = 0xFEDCBA9876543210ULL, .rcx = (0x1234ULL << 32) | TARGET, .r11 = 0x202};
      sys("sysret to compatibility mode, mov al,1; ud2", layout({0x0F, 0x07}, {0xB0, 1, 0x0F, 0x0B}),
          high, to_cpl3, 6);
      // Intel faults at SYSRETQ. AMD saves the attempted fetch RIP
      // and the new flags at CPL 3. SYSRETD uses ECX on both. AMD
      // sign-extends RIP from one bit above the linear-address width:
      // on hosts without LA57, bit 48 reaches bits 63:49 and bit 56 is
      // dropped.
      for (u64 bad : {1ULL << 47, 1ULL << 48, 1ULL << 56}) {
        ArchState target = {.rcx = TARGET | bad, .r11 = 0x202};
        bool dropped = bad == 1ULL << 56 && amd_host() && !host_has(feature::LA57);
        sys(std::format("sysretq noncanonical RCX {:#x}", bad),
            layout(sysretq, user), target, to_cpl3, dropped ? 6 : 13);
        sys(std::format("sysretd ignored high RCX {:#x}", bad),
            layout(sysretd, user), target, to_cpl3, 6);
      }

      // At CPL 3 after the return: INT3 through a DPL 0 gate is #GP with
      // error code 3*8+2; SYSRET is #GP(0) at CPL > 0 in 64-bit mode, "IF
      // (CPL ≠ 0) THEN #GP(0)" (SDM Vol.2B SYSRET 4-710), "IF
      // ((!PROTECTED_MODE) || (CPL != 0)) EXCEPTION [#GP(0)]" (APM Vol.3
      // SYSRET p.496); so is SWAPGS, "IF CPL ≠ 0 THEN #GP(0)" (SDM Vol.2B
      // SWAPGS 4-697), "CPL was not 0" (APM Vol.3 SWAPGS p.486); CLAC and
      // STAC are #UD "If the CPL > 0" (SDM Vol.2A CLAC 3-139, Vol.2B STAC
      // 4-670; APM Vol.3 CLAC p.381, STAC p.477), with SMAP or without it.
      sys("sysretq then int3 at CPL 3 (#GP, error 0x1a)", layout(sysretq, {0xCC}), s, to_cpl3, 13);
      sys("sysretq then sysretq at CPL 3 (#GP)", layout(sysretq, sysretq), s, to_cpl3, 13);
      sys("sysretq then swapgs at CPL 3 (#GP)", layout(sysretq, {0x0F, 0x01, 0xF8}), s, to_cpl3, 13);
      sys("sysretq then clac at CPL 3 (#UD)", layout(sysretq, {0x0F, 0x01, 0xCA}), s, to_cpl3, 6);
      sys("sysretq then stac at CPL 3 (#UD)", layout(sysretq, {0x0F, 0x01, 0xCB}), s, to_cpl3, 6);

      sys("sysretq then hlt at CPL 3", layout(sysretq, {0xF4}), s, to_cpl3, 13);
      sys("sysret then hlt at CPL 3", layout({0x0F, 0x07}, {0xF4}), s, to_cpl3, 13);
      sys("sysretq then lock hlt at CPL 3", layout(sysretq, {0xF0, 0xF4}), s, to_cpl3, 6);
      sys("sysretq then incsspd at CPL 3", layout(sysretq, {0xF3, 0x0F, 0xAE, 0xE9}), s, to_cpl3, 6);
      sys("sysretq then incsspq at CPL 3", layout(sysretq, {0xF3, 0x48, 0x0F, 0xAE, 0xE9}), s, to_cpl3, 6);

      // CLI at CPL 3 clears IF at IOPL 3, otherwise clears VIF with
      // CR4.PVI set or raises #GP. A following UD2 captures both bits
      // after success. VIP by itself must never prevent CLI.
      for (bool compat : {false, true}) {
        std::vector<u8> ret = compat ? std::vector<u8>{0x0F, 0x07} : sysretq;
        auto mode = compat ? "32" : "64";
        for (u64 iopl : {0, 3}) {
          sys(std::format("sysret to {} then clts IOPL={}", mode, iopl),
              layout(ret, {0x0F, 0x06}), {.rcx = TARGET, .r11 = 0x202 | (iopl << 12)},
              to_cpl3, 13);
          for (bool pvi : {false, true}) {
            // Table 4-22 and the operation on p. 4-675 allow setting
            // VIF only with VIP clear. UD2 captures the flags after STI.
            for (bool vip : {false, true}) {
              auto name = std::format("sysret to {} then sti IOPL={} PVI={} VIP={}",
                                      mode, iopl, pvi, vip);
              sys(name, layout(ret, {0xFB, 0x0F, 0x0B}),
                  {.rcx = TARGET, .r11 = initial_flags() | (iopl << 12) | (u64(vip) << 20)},
                  to_cpl3, iopl == 3 || (pvi && !vip) ? 6 : 13);
              if (pvi) tests.back().cr4_override = CR4_GUEST | 2;
              tests.back().category = "Set flags";
            }
            for (u64 flag : {1ULL << 19, 1ULL << 20}) {
              auto name = std::format("sysret to {} then cli IOPL={} PVI={} {}",
                                      mode, iopl, pvi, flag == (1ULL << 19) ? "VIF" : "VIP");
              sys(name, layout(ret, {0xFA, 0x0F, 0x0B}),
                  {.rcx = TARGET, .r11 = 0x202 | (iopl << 12) | flag},
                  to_cpl3, iopl == 3 || pvi ? 6 : 13);
              if (pvi) tests.back().cr4_override = CR4_GUEST | 2;
            }
          }
        }
      }

      // At CPL 3 an invalid encoding still raises #UD. A valid encoding
      // of a privileged instruction reaches the privilege check instead.
      auto user_fault = [&](const char *name, std::vector<u8> code, int vec) {
        sys(std::format("sysretq then {} at CPL 3", name), layout(sysretq, code), s, to_cpl3, vec);
      };
      user_fault("mov rax,cr1", {0x0F, 0x20, 0xC8}, 6);
      user_fault("mov cr1,rax", {0x0F, 0x22, 0xC8}, 6);
      user_fault("mov rax,cr5", {0x0F, 0x20, 0xE8}, 6);
      user_fault("mov cr9,rax", {0x44, 0x0F, 0x22, 0xC8}, 6);
      user_fault("mov rax,cr0", {0x0F, 0x20, 0xC0}, 13);
      user_fault("mov cr8,rax", {0x44, 0x0F, 0x22, 0xC0}, 13);
      user_fault("mov rax,dr0 with REX.R", {0x44, 0x0F, 0x21, 0xC0}, 6);
      user_fault("mov dr0,rax with REX.R", {0x44, 0x0F, 0x23, 0xC0}, 6);
      user_fault("mov r8,dr0 with REX.B", {0x41, 0x0F, 0x21, 0xC0}, 13);
      user_fault("0f 01 d2", {0x0F, 0x01, 0xD2}, 6);
      user_fault("f2 0f 01 d3", {0xF2, 0x0F, 0x01, 0xD3}, 6);
      user_fault("lgdt [rax]", {0x0F, 0x01, 0x10}, 13);
      user_fault("lidt [rax]", {0x0F, 0x01, 0x18}, 13);
      user_fault("invd", {0x0F, 0x08}, 13);
      user_fault("invlpg [rax]", {0x0F, 0x01, 0x38}, 13);
      user_fault("invpcid eax,edi", {0x66, 0x0F, 0x38, 0x82, 0xC7}, 6);
      user_fault("invpcid rax,[rax]", {0x66, 0x0F, 0x38, 0x82, 0x00},
                 host_has(feature::INVPCID) ? 13 : 6);

      // SYSRET in compatibility mode at CPL 3, where the manuals give
      // different vectors: "#UD The SYSRET instruction is not recognized in
      // compatibility mode" (SDM Vol.2B SYSRET 4-711); the APM's #GP(0) for
      // CPL ≠ 0 (p.496).
      const bool amd = amd_host();
      sys(std::format("sysret then sysret at compatibility-mode CPL 3 ({})", amd ? "#GP" : "#UD"),
          layout({0x0F, 0x07}, {0x0F, 0x07}), s, to_cpl3, amd ? 13 : 6);
    }

    // SYSCALL from CPL 3 after a SYSRET there: R11 := the RFLAGS SYSRET
    // loaded, here with IOPL 3, NT, AC, VIF, VIP and ID set, and LSTAR the
    // instruction after it, the HLT.  FMASK clears IF, DF, NT, AC, VIF and
    // VIP: "RFLAGS := RFLAGS AND NOT(IA32_FMASK)" (SDM Vol.2B SYSCALL
    // 4-700), "RFLAGS = RFLAGS AND ~MSR_SFMASK" (APM Vol.3 SYSCALL p.489).
    for (u64 fmask : {0ULL, 0x1C4600ULL}) {
      ArchState s = {.rcx = TARGET, .r11 = 0x3C7ED7};
      sys(std::format("sysretq then syscall at CPL 3 (FMASK={:#x})", fmask), layout(sysretq, {0x0F, 0x05}), s,
          {{MSR_EFER, EFER_SCE}, {MSR_STAR, STAR}, {MSR_LSTAR, TARGET + 2}, {MSR_FMASK, fmask}});
    }
  }

  // =====================================================================
  // IN, OUT, INS, OUTS (E4-E7, EC-EF, 6C-6F)
  // =====================================================================
  cat = "System I/O";
  {
    // Every port access leaves the guest (KVM_EXIT_IO) and the model
    // (__port_in/__port_out externals); the harness compares the two
    // sequences of (direction, size, port, value), supplying the same
    // port-derived value to an IN on both sides.
    auto io = [&](const std::string &name, std::vector<u8> code, ArchState init,
                  std::vector<u8> data = {}, size_t cmp_len = 0) {
      TestCase tc;
      tc.name = name;
      tc.category = cat;
      tc.code = std::move(code);
      tc.initial = init;
      tc.flags_mask = FL_ALL;
      tc.init_data = std::move(data);
      tc.compare_data_len = cmp_len;
      tests.push_back(std::move(tc));
    };
    const u64 PORT = 0x3F8;
    // IN: AL and AX merge into RAX, EAX zero-extends.
    io("in al,0x60", {0xE4, 0x60}, {});
    io("in ax,0x60", {0x66, 0xE5, 0x60}, {});
    io("in eax,0x60", {0xE5, 0x60}, {});
    io("in al,dx", {0xEC}, {.rdx = PORT});
    io("in ax,dx", {0x66, 0xED}, {.rdx = PORT});
    io("in eax,dx", {0xED}, {.rdx = PORT});
    io("in eax,dx (REX.W ignored)", {0x48, 0xED}, {.rdx = PORT});
    // OUT: the logged value is the low 8, 16 or 32 bits of RAX.
    ArchState o = {.rax = 0x1122334455667788};
    io("out 0x60,al", {0xE6, 0x60}, o);
    io("out 0x60,ax", {0x66, 0xE7, 0x60}, o);
    io("out 0x60,eax", {0xE7, 0x60}, o);
    o.rdx = PORT;
    io("out dx,al", {0xEE}, o);
    io("out dx,ax", {0x66, 0xEF}, o);
    io("out dx,eax", {0xEF}, o);
    io("out dx,al; in al,dx; out 0x61,al", {0xEE, 0xEC, 0xE6, 0x61}, o);

    // INS: ES:[RDI] gets the value, RDI moves by the size in DF's direction.
    std::vector<u8> zeros(16, 0);
    ArchState ins = {.rdx = PORT, .rdi = DATA_ADDR};
    io("insb", {0x6C}, ins, zeros, 16);
    io("insw", {0x66, 0x6D}, ins, zeros, 16);
    io("insd", {0x6D}, ins, zeros, 16);
    io("insd (REX.W ignored)", {0x48, 0x6D}, ins, zeros, 16);
    ArchState ins_down = {.rdx = PORT, .rdi = DATA_ADDR + 8, .rflags = initial_flags() | FL_DF};
    io("insd with DF set", {0x6D}, ins_down, zeros, 16);
    ArchState ins32 = {.rdx = PORT, .rdi = DATA_ADDR};
    io("insb with a 32-bit address size", {0x67, 0x6C}, ins32, zeros, 16);
    ArchState rep = {.rcx = 3, .rdx = PORT, .rdi = DATA_ADDR};
    io("rep insb (RCX=3)", {0xF3, 0x6C}, rep, zeros, 16);
    io("rep insw (RCX=3)", {0xF3, 0x66, 0x6D}, rep, zeros, 16);
    io("rep insd (RCX=3)", {0xF3, 0x6D}, rep, zeros, 16);
    ArchState rep0 = {.rcx = 0, .rdx = PORT, .rdi = DATA_ADDR};
    io("rep insb (RCX=0: nothing)", {0xF3, 0x6C}, rep0, zeros, 16);

    // OUTS: DS:[RSI] is written to the port, RSI moves.
    std::vector<u8> src = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
                           0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00};
    ArchState outs = {.rdx = PORT, .rsi = DATA_ADDR};
    io("outsb", {0x6E}, outs, src);
    io("outsw", {0x66, 0x6F}, outs, src);
    io("outsd", {0x6F}, outs, src);
    ArchState outs_down = {.rdx = PORT, .rsi = DATA_ADDR + 8, .rflags = initial_flags() | FL_DF};
    io("outsw with DF set", {0x66, 0x6F}, outs_down, src);
    ArchState reps = {.rcx = 3, .rdx = PORT, .rsi = DATA_ADDR};
    io("rep outsb (RCX=3)", {0xF3, 0x6E}, reps, src);
    io("rep outsw (RCX=3)", {0xF3, 0x66, 0x6F}, reps, src);
    io("rep outsd (RCX=3)", {0xF3, 0x6F}, reps, src);
    io("outsb with a segment override (FS)", {0x64, 0x6E}, outs, src);
  }
}
