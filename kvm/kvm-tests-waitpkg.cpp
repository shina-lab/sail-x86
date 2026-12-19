// WAITPKG: TPAUSE (66 0F AE /6), UMWAIT (F2 0F AE /6), UMONITOR (F3 0F AE /6),
// all with ModRM.mod = 11, and the IA32_UMWAIT_CONTROL MSR (E1H).
// Where the guest has WAITPKG (CPUID.(7,0):ECX[5]), KVM lets it
// execute the instructions natively ("enable user wait and pause").
// IA32_UMWAIT_CONTROL starts at zero. Other guests check #UD.
//
// A wait ends at its deadline: EDX:EAX, or the OS limit IA32_UMWAIT_CONTROL
// [31:2] TSC quanta from now when that is earlier, in which case CF is set,
// or earlier at another event. Restore the MSR to 0 in the same code
// sequence because it outlives a test. On the review Xeon the measured
// timeout follows the host limit even after a successful guest WRMSR.

#include "kvm-harness.h"

namespace {

// mov ecx, 0xE1; mov eax, lo; mov edx, 0; wrmsr
// Preserve the arithmetic flags through cleanup.
std::vector<u8> wrmsr_umwait_control(u32 lo) {
  return {0xB9, 0xE1, 0x00, 0x00, 0x00,
          0xB8, u8(lo), u8(lo >> 8), u8(lo >> 16), u8(lo >> 24),
          0xBA, 0, 0, 0, 0,
          0x0F, 0x30};
}
// mov eax, lo; mov edx, hi  (the deadline)
std::vector<u8> deadline(u32 lo, u32 hi) {
  return {0xB8, u8(lo), u8(lo >> 8), u8(lo >> 16), u8(lo >> 24),
          0xBA, u8(hi), u8(hi >> 8), u8(hi >> 16), u8(hi >> 24)};
}
const std::vector<u8> TPAUSE_EBX  = {0x66, 0x0F, 0xAE, 0xF3};        // tpause ebx
const std::vector<u8> UMWAIT_EBX  = {0xF2, 0x0F, 0xAE, 0xF3};        // umwait ebx
const std::vector<u8> UMONITOR_RDI = {0xF3, 0x0F, 0xAE, 0xF7};       // umonitor rdi

std::vector<u8> cat(std::initializer_list<std::vector<u8>> parts) {
  std::vector<u8> v;
  for (const auto &p : parts) v.insert(v.end(), p.begin(), p.end());
  return v;
}

}  // namespace

// Include the absent-feature paths in both modes. A deadline of zero
// keeps the control and address checks independent of wake-up timing.
static void add_wait_encoding_tests(std::vector<TestCase> &tests) {
  bool enabled = host_has(feature::WAITPKG);
  for (bool compat : {false, true}) {
    auto add = [&](std::string name, std::vector<u8> code, ArchState in, int vec) {
      tests.push_back({.name = (compat ? "32 " : "64 ") + name,
                       .category = "Wait encodings", .code = std::move(code), .initial = in,
                       .expect_fault = vec != -1, .expected_vector = vec,
                       .compat_mode = compat, .enable_paging = true});
    };
    for (bool pause : {false, true}) for (bool rex : {false, true}) {
      if (compat && rex) continue;
      std::string name = std::string(pause ? "TPAUSE" : "UMWAIT") + (rex ? " REX.W" : "");
      std::vector<u8> code{u8(pause ? 0x66 : 0xF2)};
      if (rex) code.push_back(0x48);
      code.insert(code.end(), {0x0F, 0xAE, 0xF3});
      for (u64 ctl : {0ULL, 1ULL, 2ULL, 0x80000000ULL, 1ULL << 32}) {
        if (compat && ctl >> 32) continue;
        add(std::format("{} ctl={:#x}", name, ctl), code, {.rax = 0, .rbx = ctl, .rdx = 0},
            !enabled ? 6 : (ctl & 0xFFFFFFFE) ? 13 : -1);
      }
      code.insert(code.begin(), 0xF0);
      add(name + " LOCK", code, {.rax = 0, .rbx = 2, .rdx = 0}, 6);
    }
    for (bool override_size : {false, true}) {
      int width = compat ? (override_size ? 16 : 32) : (override_size ? 32 : 64);
      std::vector<u8> code{0xF3,0x0F,0xAE,0xF7};
      if (override_size) code.insert(code.begin(), 0x67);
      add(std::format("UMONITOR a{}", width), code, {.rdi = DATA_ADDR}, enabled ? -1 : 6);
      add(std::format("UMONITOR a{} then UMWAIT", width), cat({code, UMWAIT_EBX}),
          {.rax = 0, .rbx = 0, .rdx = 0, .rdi = DATA_ADDR}, enabled ? -1 : 6);
    }

    // USER_MSR is disabled. Mod=11 distinguishes the register
    // forms from ENQCMD and ENQCMDS. MAP7 selects the immediate.
    for (bool read : {false, true}) {
      std::string name = read ? "URDMSR" : "UWRMSR";
      u8 rep = read ? 0xF2 : 0xF3;
      add(name + " register", {rep,0x0F,0x38,0xF8,0xCA}, {.rcx = 0x1B01, .rdx = 0}, 6);
      add(name + " immediate", {0xC4,0xE7,u8(read ? 0x7B : 0x7A),0xF8,0xC2,1,0x1B,0,0},
          {.rdx = 0}, 6);
    }
  }
}

void add_waitpkg_tests(std::vector<TestCase> &tests) {
  add_wait_encoding_tests(tests);
  if (!host_has(feature::WAITPKG)) return;

  const std::string cat_name = "WAITPKG";
  // rbx: the control register operand (bit 0: C0.1); rdi: the monitor
  // address; rsi: a second value the sequences leave alone.
  const ArchState regs = {.rbx = 0, .rsi = 0x5555555555555555, .rdi = DATA_ADDR};

  // init replaces regs where a case needs other register values.
  auto add = [&](const std::string &name, std::vector<u8> code, const ArchState *init = nullptr) {
    TestCase tc;
    tc.name = name;
    tc.category = cat_name;
    tc.code = std::move(code);
    tc.initial = init ? *init : regs;
    tc.flags_mask = FL_ALL;
    tests.push_back(std::move(tc));
  };
  auto add_fault = [&](const std::string &name, std::vector<u8> code, int vec,
                       const ArchState *init = nullptr) {
    TestCase tc;
    tc.name = name;
    tc.category = cat_name;
    tc.code = std::move(code);
    tc.initial = init ? *init : regs;
    tc.flags_mask = FL_ALL;
    tc.expect_fault = true;
    tc.expected_vector = vec;
    tests.push_back(std::move(tc));
  };

  // A deadline in the past: no wait, CF = 0, the other arithmetic flags cleared.
  add("tpause ebx (C0.2), deadline 0", cat({deadline(0, 0), TPAUSE_EBX}));
  {
    ArchState r = regs; r.rbx = 1;
    add("tpause ebx (C0.1), deadline 0", cat({deadline(0, 0), TPAUSE_EBX}), &r);
  }
  {
    ArchState r = regs; r.r8 = 0;
    add("tpause r8d (REX.B), deadline 0", cat({deadline(0, 0), {0x66, 0x41, 0x0F, 0xAE, 0xF0}}), &r);
  }
  add("umwait ebx without umonitor, deadline 0", cat({deadline(0, 0), UMWAIT_EBX}));
  add("umonitor rdi; umwait ebx, deadline 0", cat({deadline(0, 0), UMONITOR_RDI, UMWAIT_EBX}));
  // The zero OS limit means no bound. Set a short deadline relative
  // to each machine's own TSC and reset only the timestamp registers
  // afterwards. An earlier event and reaching the deadline both clear CF.
  const std::vector<u8> soon{0x0F,0x31,                  // rdtsc
                             0x05,0x00,0x10,0x00,0x00, // add eax,1000h
                             0x83,0xD2,0};             // adc edx,0
  add("tpause ebx with OS bound disabled", cat({soon, TPAUSE_EBX, deadline(0, 0)}));
  add("umwait ebx with OS bound disabled",
      cat({UMONITOR_RDI, soon, UMWAIT_EBX, deadline(0, 0)}));
  // A deadline that never comes with an OS limit of 0x1000 cycles: the
  // limit ends the wait with CF = 1, unless another event ends it first
  // with CF = 0 (an NMI, an SMI and the others of SDM Vol.2B TPAUSE
  // p.4-729; "Other implementation-dependent events", UMWAIT p.4-743), so
  // CF is not compared.  The MSR is restored afterwards.
  add("wrmsr UMWAIT_CONTROL=0x1000; tpause ebx, deadline -1 (OS limit); wrmsr 0",
      cat({wrmsr_umwait_control(0x1000), deadline(~0u, ~0u), TPAUSE_EBX, wrmsr_umwait_control(0)}));
  tests.back().flags_mask &= ~FL_CF;
  add("wrmsr UMWAIT_CONTROL=0x1000; umonitor rdi; umwait ebx, deadline -1 (OS limit); wrmsr 0",
      cat({wrmsr_umwait_control(0x1000), UMONITOR_RDI, deadline(~0u, ~0u), UMWAIT_EBX,
           wrmsr_umwait_control(0)}));
  tests.back().flags_mask &= ~FL_CF;
  // Without an armed monitor UMWAIT does not wait: TSC < deadline, CF = 0.
  add("wrmsr UMWAIT_CONTROL=0x1000; umwait ebx without umonitor, deadline -1 (CF=0); wrmsr 0",
      cat({wrmsr_umwait_control(0x1000), deadline(~0u, ~0u), UMWAIT_EBX, wrmsr_umwait_control(0)}));
  // The monitor is consumed by UMWAIT: a second UMWAIT does not wait.
  add("umonitor; umwait (limit) twice: second has CF=0",
      cat({wrmsr_umwait_control(0x1000), UMONITOR_RDI, deadline(~0u, ~0u), UMWAIT_EBX, UMWAIT_EBX,
           wrmsr_umwait_control(0)}));
  // A deadline before the OS limit: CF = 0 (the instruction's own deadline).
  add("wrmsr UMWAIT_CONTROL=0x1000; tpause ebx, deadline 0 (CF=0); wrmsr 0",
      cat({wrmsr_umwait_control(0x1000), deadline(0, 0), TPAUSE_EBX, wrmsr_umwait_control(0)}));
  // UMONITOR with a 67H prefix takes edi; with a segment override, that segment.
  add("umonitor edi (67H); umwait, deadline 0",
      cat({deadline(0, 0), {0x67, 0xF3, 0x0F, 0xAE, 0xF7}, UMWAIT_EBX}));
  add("fs umonitor rdi; umwait, deadline 0",
      cat({deadline(0, 0), {0x64, 0xF3, 0x0F, 0xAE, 0xF7}, UMWAIT_EBX}));
  // The MSR: reset value 0, readable and writable.
  {
    ArchState r = regs; r.rcx = 0xE1;
    add("rdmsr IA32_UMWAIT_CONTROL (0)", {0x0F, 0x32}, &r);
    add("wrmsr UMWAIT_CONTROL=0x1001; rdmsr; wrmsr 0",
        cat({wrmsr_umwait_control(0x1001), {0xB9, 0xE1, 0x00, 0x00, 0x00, 0x0F, 0x32},
             {0x50},                                        // push rax (the value read)
             wrmsr_umwait_control(0), {0x58}}),             // pop rax
        &r);
  }

  // Faults
  {
    ArchState r = regs; r.rbx = 2;
    add_fault("tpause ebx with bit 1 set #GP", cat({deadline(0, 0), TPAUSE_EBX}), 13, &r);
    add_fault("umwait ebx with bit 1 set #GP", cat({deadline(0, 0), UMWAIT_EBX}), 13, &r);
    r.rbx = 0x80000000;
    add_fault("tpause ebx with bit 31 set #GP", cat({deadline(0, 0), TPAUSE_EBX}), 13, &r);
    r.rbx = 0x100000000ULL;  // bits above 31 are not part of r32
    add("tpause ebx with rbx bit 32 set (ignored)", cat({deadline(0, 0), TPAUSE_EBX}), &r);
  }
  add_fault("lock tpause #UD", cat({deadline(0, 0), {0xF0, 0x66, 0x0F, 0xAE, 0xF3}}), 6);
  add_fault("lock umonitor #UD", {0xF0, 0xF3, 0x0F, 0xAE, 0xF7}, 6);
  // The Intel KVM guest completes UMONITOR without the byte-access
  // faults specified by the SDM. Exercise both addresses and require
  // one outcome per guest. The native profile is tested in test-basic.
  {
    auto monitor = [&](const char *name, u64 address, int vec) {
      ArchState r = regs;
      r.rdi = address;
      if (amd_host()) add_fault(name, UMONITOR_RDI, vec, &r);
      else add(name, UMONITOR_RDI, &r);
    };
    monitor("umonitor rdi (non-canonical)", 0x8000000000000000ULL, 13);
    monitor("umonitor rdi (unmapped)", 0x1000, 14);
    tests.back().enable_paging = true;
  }
  {
    ArchState r = regs; r.rcx = 0xE1; r.rax = 2; r.rdx = 0;
    add_fault("wrmsr UMWAIT_CONTROL with bit 1 #GP", {0x0F, 0x30}, 13, &r);
    r.rax = 0; r.rdx = 1;
    add_fault("wrmsr UMWAIT_CONTROL with bit 32 #GP", {0x0F, 0x30}, 13, &r);
  }
}

#ifdef KVM_WAITPKG_PROBE
// Independent of CTest. See docs/review-wait.md for the guest/host
// time-limit discrepancy. Both guest limits imply a defined CF of zero.
void add_waitpkg_deadline_probes(std::vector<TestCase> &tests) {
  if (!host_has(feature::WAITPKG)) return;
  // RDMSR on each side of the wait leaves the values in r9d:r8d
  // and r11d:r10d. Cleanup preserves the arithmetic flags.
  const std::vector<u8> before{0x0F,0x32, 0x41,0x89,0xC0, 0x41,0x89,0xD1};
  const std::vector<u8> after{0x0F,0x32, 0x41,0x89,0xC2, 0x41,0x89,0xD3};
  for (u32 limit : {0, 200000}) for (u32 delta : {65536, 150000}) {
    const std::vector<u8> relative{
        0x0F,0xAE,0xE8, 0x0F,0x31, 0x0F,0xAE,0xE8,  // lfence, rdtsc, lfence
        0x05,u8(delta),u8(delta >> 8),u8(delta >> 16),0, // add eax,delta
        0x83,0xD2,0};                                   // adc edx,0
    for (bool pause : {false, true}) {
      std::vector<u8> arm;
      if (!pause) arm = UMONITOR_RDI;
      tests.push_back({
          .name = std::format("{} limit={} delta={}", pause ? "tpause" : "umwait", limit, delta),
          .category = "WAITPKG deadline probe",
          .code = cat({wrmsr_umwait_control(limit), before, arm, relative,
                       pause ? TPAUSE_EBX : UMWAIT_EBX, after, wrmsr_umwait_control(0)}),
          .initial = {.rbx = 0, .rdi = DATA_ADDR}});
    }
  }
}
#endif
