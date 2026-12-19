#include "kvm-harness.h"

// Reproduce the KVM string-I/O differences in docs/review-io.md and
// docs/review-out.md. Keep the ordinary frame, memory and port comparisons.
void add_rep_io_probes(std::vector<TestCase> &tests) {
  for (bool input : {true, false}) for (bool compat : {false, true})
    for (bool down : {false, true}) for (int bytes : {1, 2, 4}) {
      std::vector<u8> code = {0xf3};
      if (bytes == 2) code.push_back(0x66);
      code.push_back((input ? 0x6c : 0x6e) + (bytes != 1));
      auto add = [&](u64 addr, u64 count, int vec = 14) {
        ArchState init{.rcx = count, .rdx = 0x80};
        (input ? init.rdi : init.rsi) = addr;
        if (down) init.rflags |= FL_DF;
        tests.push_back({.name = std::format("{} {}B DF={} addr={:#x} count={}",
                                             compat ? 32 : 64, bytes, down, addr, count),
                         .category = input ? "REP INS probe" : "REP OUTS probe",
                         .code = code, .initial = init,
                         .expect_fault = true, .expected_vector = vec,
                         .compat_mode = compat, .enable_paging = true});
      };
      for (int offset : {0, 1, 2, 3, 4, 7, 16, 31, 4092, 4093, 4094, 4095})
        add(GUEST_MEM_SIZE + offset, 7);
      for (int count : {3, 1025}) add(GUEST_MEM_SIZE + 2048, count);
      if (!down) for (int n : {1, 2, 3, 5}) add(GUEST_MEM_SIZE - n * bytes, n + 2);
      if (!compat) add(0x0100000000000400, 4, 13);
    }

  for (u8 op : {0x6e, 0x6f, 0xac, 0xad, 0xa4, 0xa5, 0xa6, 0xa7}) {
    bool outs = op == 0x6e || op == 0x6f;
    for (bool ss : {false, true}) for (bool rep : {false, true}) {
      std::vector<u8> code;
      if (ss) code.push_back(0x36);
      if (rep) code.push_back(0xf3);
      code.push_back(op);
      tests.push_back({.name = std::format("ss={} rep={} op={:x}", ss, rep, op),
                       .category = "SS probe", .code = code,
                       .initial = {.rcx = 2, .rdx = 0x80,
                                   .rsi = 0x0100000000000000, .rdi = DATA_ADDR},
                       .expect_fault = true, .expected_vector = ss && outs ? 12 : 13,
                       .enable_paging = true});
    }
    if (!host_has(feature::FSGSBASE)) continue;
    for (u8 base : {0x64, 0x65}) for (u8 old : {0x26, 0x2e, 0x36, 0x3e})
      for (bool last : {false, true}) {
        u8 a = last ? old : base, b = last ? base : old;
        bool pf = outs && !last;
        tests.push_back({.name = std::format("{:x} {:x} {:x}", a, b, op),
                         .category = "Segment order probe",
                         .code = {0xf3, 0x48, 0x0f, 0xae, u8(base == 0x64 ? 0xd3 : 0xdb), a, b, op},
                         .initial = {.rbx = DATA_ADDR, .rdx = 0x80, .rsi = 3, .rdi = DATA_ADDR},
                         .expect_fault = pf, .expected_vector = pf ? 14 : -1, .enable_paging = true});
      }
  }
}
