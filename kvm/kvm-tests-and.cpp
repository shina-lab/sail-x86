#include "kvm-avx-encoder.h"

// SDM Vol.2A pp.3-60 to 3-74. The accumulator and group 1 forms use
// negative immediates so that the sign extension is visible above bit 31
// (or bit 7). AND leaves AF undefined and ANDN leaves AF and PF
// undefined. A fault preserves all arithmetic flags.
void add_and_tests(std::vector<TestCase> &tests) {
  constexpr u64 a = 0xFEDCBA989ABCDEF1;
  constexpr u64 b = 0xBC615280C93507C7;
  constexpr u64 andn_flags = FL_NO_AF & ~FL_PF;
  std::vector<u8> data(sizeof(b));
  memcpy(data.data(), &b, sizeof(b));

  for (bool compat : {false, true}) {
    std::string cat = compat ? "AND compatibility" : "AND long mode";
    auto add = [&](std::string name, std::vector<u8> code, ArchState init,
                   u64 flags = FL_ALL, std::vector<u8> mem = {}, int fault = -1) {
      tests.push_back({.name = std::move(name), .category = cat, .code = std::move(code),
                       .initial = init, .flags_mask = flags, .init_data = std::move(mem),
                       .expect_fault = fault >= 0, .expected_vector = fault,
                       .compat_mode = compat, .enable_paging = true});
    };

    for (int bits : {8, 16, 32, 64}) {
      if (compat && bits == 64) continue;
      bool byte = bits == 8;
      auto encode = [&](u8 opcode, int modrm = -1, int imm_bytes = 0) {
        std::vector<u8> code;
        if (bits == 16) code.push_back(0x66);
        if (bits == 64) code.push_back(0x48);
        code.push_back(opcode);
        if (modrm >= 0) code.push_back(modrm);
        const u8 imm[] = {0x85, 0xBA, 0x37, 0xD2};
        code.insert(code.end(), imm, imm + imm_bytes);
        return code;
      };
      int n = byte ? 1 : bits == 16 ? 2 : 4;
      add(std::format("and accumulator{} imm{}", bits, 8 * n),
          encode(byte ? 0x24 : 0x25, -1, n), {.rax = a}, FL_NO_AF);
      for (bool mem : {false, true}) {
        auto rm = std::format("{}{}", mem ? "m" : "r", bits);
        auto contents = mem ? data : std::vector<u8>{};
        ArchState dst = mem ? ArchState{.rdi = DATA_ADDR} : ArchState{.rax = a};
        int modrm = mem ? 0x27 : 0xE0; // /4, [rdi] or accumulator
        add(std::format("and {} imm{}", rm, 8 * n), encode(byte ? 0x80 : 0x81, modrm, n),
            dst, FL_NO_AF, contents);
        if (!byte)
          add("and " + rm + " imm8", encode(0x83, modrm, 1), dst, FL_NO_AF, contents);
        // ModR/M.reg is the accumulator and r/m is [rdi] or (R)CX.
        ArchState pair = mem ? ArchState{.rax = a, .rdi = DATA_ADDR} : ArchState{.rax = a, .rcx = b};
        add("and " + rm + ",acc", encode(byte ? 0x20 : 0x21, mem ? 0x07 : 0xC1),
            pair, FL_NO_AF, contents);
        add("and acc," + rm, encode(byte ? 0x22 : 0x23, mem ? 0x07 : 0xC1),
            pair, FL_NO_AF, contents);
      }
    }
    add("and dh,bh", {0x22, 0xF7}, {.rbx = b, .rdx = a}, FL_NO_AF);
    if (!compat)
      add("and sil,dil", {0x40, 0x22, 0xF7}, {.rsi = a, .rdi = b}, FL_NO_AF);
    if (compat)
      add("and ah,imm8 alias", {0x82, 0xE4, 0x39}, {.rax = a}, FL_NO_AF);
    else
      add("82 /4 in long mode", {0x82, 0xE4, 0x39}, {}, FL_ALL, {}, 6);
    add("lock and m32,eax", {0xF0, 0x21, 0x07}, {.rax = a, .rdi = DATA_ADDR}, FL_NO_AF, data);
    add("lock and m32,imm8", {0xF0, 0x83, 0x27, 0x80}, {.rdi = DATA_ADDR}, FL_NO_AF, data);
    add("lock and eax,ecx", {0xF0, 0x21, 0xC8}, {}, FL_ALL, {}, 6);
    add("lock and eax,m32", {0xF0, 0x23, 0x07}, {}, FL_ALL, {}, 6);
    add("and m32,-1 write fault", {0x83, 0x27, 0xFF}, {.rdi = GUEST_MEM_SIZE}, FL_ALL, {}, 14);
    add("and eax,m32 read fault", {0x23, 0x07}, {.rax = 0, .rdi = GUEST_MEM_SIZE}, FL_ALL, {}, 14);

    if (host_has(feature::BMI1)) {
      // Type 13 needs BMI1 but has no XCR0 dependency.
      add("andn without AVX state", {0xC4, 0xE2, 0x70, 0xF2, 0xC2},
          {.rcx = a, .rdx = b}, andn_flags);
      tests.back().xcr0_override = 3;
      for (bool w : {false, true}) {
        Vex v{.mm = 2, .W = w, .vvvv = 1, .rm = 2, .opcode = 0xF2};
        auto name = std::format("andn W{}", int(w));
        add(name + " sign", v.encode_rr(), {.rcx = ~a, .rdx = b}, andn_flags);
        add(name + " memory", v.encode_rm_mem(), {.rcx = ~a, .rdi = DATA_ADDR}, andn_flags, data);
        add(name + " zero", v.encode_rr(), {.rcx = b, .rdx = b}, andn_flags);
        add(name + " read fault", v.encode_rm_mem(), {.rcx = b, .rdi = GUEST_MEM_SIZE},
            FL_ALL, {}, 14);
        v.L = true;
        add(name + " L=1", v.encode_rr(), {}, FL_ALL, {}, 6);
      }
    }

    // Include signaling NaNs and subnormals with all SIMD exceptions
    // unmasked. These instructions process raw bits and preserve MXCSR.
    ZmmVal left{}, right{};
    for (unsigned i = 0; i < 8; ++i) {
      left.q[i] = 0x7FF000017F800001ULL + i;
      right.q[i] = 0xA53C0FF0DEADBEEFULL ^ (0x0102030405060708ULL * i);
    }
    left.q[1] = 1;
    std::vector<u8> src(64);
    memcpy(src.data(), right.q, 64);

    for (bool pd : {false, true}) {
      for (bool invert : {false, true}) {
        u8 op = invert ? 0x55 : 0x54;
        auto name = std::format("AND{}P{}", invert ? "N" : "", pd ? "D" : "S");
        for (bool mem : {false, true}) {
          ArchState init{.mxcsr = 0};
          if (mem) init.rdi = DATA_ADDR;
          else init.xmm[2] = right;
          auto contents = mem ? src : std::vector<u8>{};
          auto suffix = mem ? " memory" : " register";
          // Legacy SSE reads and updates the low 128 bits of register 1.
          init.xmm[1] = left;
          std::vector<u8> code = {0x0F, op, u8(mem ? 0x0F : 0xCA)};
          if (pd) code.insert(code.begin(), 0x66);
          add(name + suffix, code, init, FL_ALL, contents);

          if (host_has(feature::AVX)) {
            for (bool l : {false, true}) {
              // Exercise both values of VEX.W with the opposite of EVEX.W.
              Vex v{.pp = int(pd), .W = !pd, .L = l, .vvvv = 1, .rm = 2, .opcode = op};
              add(std::format("V{} VEX.{}{}", name, l ? 256 : 128, suffix),
                  mem ? v.encode_rm_mem() : v.encode_rr(), init, FL_ALL, contents);
            }
          }
          for (int ll : {0, 1, 2}) {
            Evex e{.pp = int(pd), .W = pd, .LL = ll, .vvvv = 1, .rm = 2, .opcode = op};
            auto evex = std::format("V{} EVEX.{}", name, 128 << ll);
            add(evex + suffix, mem ? e.encode_rm_mem() : e.encode_rr(), init, FL_ALL, contents);
            if (!mem) {
              e.z = true;
              add(evex + " zeroing without mask", e.encode_rr(), {}, FL_ALL, {}, 6);
              continue;
            }
            // SDM p.3-73 gives VANDPS a 64-bit broadcast result.
            // Enable even lanes and check that the next dword survives.
            e.aaa = 1;
            ArchState merge = init;
            merge.kregs[1] = 0x5555;
            merge.xmm[0] = right;
            add(evex + " broadcast merge", e.encode_rm_bcast(), merge, FL_ALL, contents);
            e.z = true;
            ArchState masked = init;
            masked.rdi = GUEST_MEM_SIZE;
            unsigned lanes = (128 << ll) / (pd ? 64 : 32);
            masked.kregs[1] = 1ULL << lanes;
            add(evex + " broadcast masked off", e.encode_rm_bcast(), masked);
            masked.kregs[1] = 1ULL << (lanes - 1);
            add(evex + " broadcast last lane fault", e.encode_rm_bcast(), masked, FL_ALL, {}, 14);
          }
        }
      }
    }
  }
}
