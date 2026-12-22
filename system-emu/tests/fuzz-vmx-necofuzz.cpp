// Fuzz test: NecoFuzz's VMX harness (github.com/shina-lab/artifact_NecoFuzz)
// runs as guest code on the system model.  Each input is 8192 seeded random
// bytes; an input fails on a model crash, a hang, or a broken SDM invariant.
//
// Usage: system_fuzz_vmx_necofuzz <harness.bin> [--seed N] [--count N] [--budget N] [--jobs N] [-v]

#include "sail_x86_model.h"
#include "x86-helpers.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

static constexpr u64 RAM_SIZE   = 16 * 1024 * 1024;
static constexpr u64 INPUT_ADDR = 0x7000;    // input_mem in necofuzz/harness.ld
// The harness declares 2048 input bytes but reads its instruction choices past
// them; two pages keep all ten rounds random.
static constexpr u64 INPUT_SIZE = 8192;
static constexpr u64 STACK_TOP  = 0x90000;
static constexpr u64 IMAGE_ADDR = 0x100000;  // link address in necofuzz/harness.ld
// Guest instructions after a VM entry before the driver forces a VM exit; the
// harness's guest code runs a few thousand at most.
static constexpr u64 GUEST_QUANTUM = 20000;

static void init_model(x86::Model &model) {
  model.model_init();
  model.zinitializze_registers(UNIT);
  x86::enable_all_features(model);
  model.zhas_vmx = true;

  model.zsystem_mode = true;
  model.za20_enabled = true;
  model.zcur_mode = x86::zLongMode;
  model.zcur_cpl = 0;
  for (int i = 0; i < 6; i++) {
    model.zSegCache.data[i].zseg_base = 0;
    model.zSegCache.data[i].zseg_limit = 0xFFFFFFFF;
    model.zSegCache.data[i].zseg_present = 1;
    model.zSegCache.data[i].zseg_s = 1;
    model.zSegCache.data[i].zseg_g = 1;
    model.zSegCache.data[i].zseg_db = 1;
  }
  model.zSegCache.data[x86::SEG_CS].zseg_db = 0;
  model.zSegCache.data[x86::SEG_CS].zseg_l = 1;

  // CR0: PE + ET + NE + WP + PG
  model.zCR0 = (1UL << 0) | (1UL << 4) | (1UL << 5) | (1UL << 16) | (1UL << 31);
  // CR4: PAE + OSFXSR (the harness sets VMXE itself)
  model.zCR4 = (1UL << 5) | (1UL << 9);
  // EFER: SCE + LME + LMA + NXE
  model.zEFER = (1UL << 0) | (1UL << 8) | (1UL << 10) | (1UL << 11);

  if (!model.phys_mem.init(RAM_SIZE)) { fprintf(stderr, "cannot allocate guest RAM\n"); exit(1); }

  // Identity map of 0-4 GiB with 2 MiB pages: the harness touches the local APIC.
  model.phys_mem.write64(0x1000, 0x2000 | 0x03);
  for (u64 i = 0; i < 4; i++) {
    model.phys_mem.write64(0x2000 + i * 8, (0x3000 + i * 0x1000) | 0x03);
    for (u64 j = 0; j < 512; j++)
      model.phys_mem.write64(0x3000 + i * 0x1000 + j * 8, ((i * 512 + j) << 21) | 0x83);
  }
  model.zCR3 = 0x1000;

  for (int i = 0; i < 16; i++)
    model.zGPR.data[i] = 0;
  model.zGPR.data[4] = STACK_TOP - 8;  // RSP
  model.zRIP = IMAGE_ADDR;
}

// A child's exit code: an Outcome in the low three bits (1 is left to Sail's
// exit(EXIT_FAILURE) on a failed assertion), and above them one bit for each
// invariant the input broke.
enum Outcome { HALT = 0, BUDGET = 2, SHUTDOWN = 3, HOST_ENTRY = 4 };
static const char *const INVARIANTS[] = {
  "VMX non-root operation only inside VMX operation",
  "a triple fault in VMX non-root operation causes VM exit 2 (SDM Vol.3C 26.2)",
  "an event injected at VM entry never causes a VM exit directly (SDM Vol.3C 27.6.1.2)",
  "a VM exit sets DR7 to 400H (SDM Vol.3C 28.5.1)",
};
enum { NONROOT_IN_VMX = 8, TRIPLE_FAULT_EXITS = 16, INJECTION_NO_EXIT = 32, EXIT_RESETS_DR7 = 64 };

// Records a broken invariant.  The detail goes to stderr, which -v shows.
static void broke(int &broken, int invariant, const x86::Model &m) {
  if (!(broken & invariant))
    fprintf(stderr, "broken invariant at RIP=0x%lx: %s\n", m.zRIP, INVARIANTS[__builtin_ctz(invariant) - 3]);
  broken |= invariant;
}

static u64 guest_entry;  // guest RIP of the first VM entry: where the harness restarts its guest
static u64 guest_gpr[16];

// Returns an Outcome, with the broken invariants unless it is HOST_ENTRY.
static int run(x86::Model &m, u64 budget, bool stop_at_host_entry) {
  int broken = 0;
  u64 guest_steps = 0;  // since the last VM entry
  for (u64 n = 0; n < budget; n++) {
    // A hang is 65536 steps that take a minute.
    if ((n & 0xFFFF) == 0) alarm(60);
    // More than 512 MSRs in a VMX load or store area is undefined behaviour
    // (SDM Vol.3C 25.7.2, 25.8.2), and the model would walk a bit-flipped
    // count for minutes.  The harness masks the counts it writes the same way.
    m.zvmcs.zentry_msr_load_count &= 0x1ff;
    m.zvmcs.zexit_msr_load_count &= 0x1ff;
    m.zvmcs.zexit_msr_store_count &= 0x1ff;

    bool was_guest = m.zin_vmx_non_root;
    u64 injected = m.zvmcs.zentry_interruption_info;
    m.zstep(UNIT);

    // in_vmx_root stays set in non-root operation, so this is the checkable form
    // of "never root and non-root at once".
    if (m.zin_vmx_non_root && !m.zin_vmx_root) broke(broken, NONROOT_IN_VMX, m);
    // In system mode fault_pending means exception delivery failed: a triple fault.
    if (m.zfault_pending) {
      if (m.zin_vmx_non_root) broke(broken, TRIPLE_FAULT_EXITS, m);
      return SHUTDOWN | broken;
    }

    // The harness resumes its guest without the guest's general registers,
    // which host_entry has clobbered; the guest then returns into the host
    // stack.  The driver keeps them across a VM exit, as a hypervisor would.
    if (was_guest && !m.zin_vmx_non_root) memcpy(guest_gpr, m.zGPR.data, sizeof guest_gpr);
    if (!was_guest && m.zin_vmx_non_root) {
      if (!guest_entry) guest_entry = m.zRIP;
      else if (m.zRIP != guest_entry)
        for (int r = 0; r < 16; r++)
          if (r != 4) m.zGPR.data[r] = guest_gpr[r];  // RSP comes from the VMCS
    }

    // The harness counts on timer interrupts and the VMX-preemption timer to
    // end a guest that halts or spins.  The model has neither, so the driver
    // plays the timer: VM exit 52, after which the harness starts its next round.
    if (m.zin_vmx_non_root && (m.zsystem_state != x86::zSysRunning || ++guest_steps > GUEST_QUANTUM))
      m.zcomplete_vm_exit(52, 0);
    if (m.zin_vmx_non_root) continue;
    guest_steps = 0;

    // Halted, or out of VMX operation: the harness's own last step, or a fuzzed VMXOFF.
    if (m.zsystem_state != x86::zSysRunning || (!stop_at_host_entry && !m.zin_vmx_root)) return HALT | broken;
    if (!m.zvmcs.zhost_rip || m.zRIP != m.zvmcs.zhost_rip) continue;

    // A VM exit has just loaded the host state.
    if (stop_at_host_entry) return HOST_ENTRY;
    if (m.zDR7 != 0x400) broke(broken, EXIT_RESETS_DR7, m);
    // Root before the step too: the exit came out of the VM entry itself.  With
    // exit reason 0 and the injected vector, the event exited instead of being
    // delivered.  Vectors 0 and 2-7 only: delivery cannot raise those, so the
    // exit is not a nested exception's.
    u64 vector = injected & 0xFF;
    if (!was_guest && (injected >> 31 & 1) && vector < 8 && vector != 1 &&
        m.zvmcs.zexit_reason == 0 && (m.zvmcs.zexit_interruption_info & 0xFF) == vector)
      broke(broken, INJECTION_NO_EXIT, m);
    // The harness retries a failed VM entry forever.  Report the timer's exit
    // reason instead, so that it starts its next round.
    if (m.zvmcs.zexit_reason >> 31 & 1) m.zvmcs.zexit_reason = 52;
  }
  return BUDGET | broken;
}

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s <harness.bin> [--seed N] [--count N] [--budget N] [--jobs N] [-v]\n", argv[0]);
    return 1;
  }
  u64 seed = 1, count = 100, budget = 3000000, jobs = sysconf(_SC_NPROCESSORS_ONLN);
  bool verbose = false;
  for (int i = 2; i < argc; i++) {
    if (!strcmp(argv[i], "-v")) verbose = true;
    else if (i + 1 < argc && !strcmp(argv[i], "--seed")) seed = strtoull(argv[++i], nullptr, 0);
    else if (i + 1 < argc && !strcmp(argv[i], "--count")) count = strtoull(argv[++i], nullptr, 0);
    else if (i + 1 < argc && !strcmp(argv[i], "--budget")) budget = strtoull(argv[++i], nullptr, 0);
    else if (i + 1 < argc && !strcmp(argv[i], "--jobs")) jobs = strtoull(argv[++i], nullptr, 0);
    else { fprintf(stderr, "unknown argument: %s\n", argv[i]); return 1; }
  }
  if (verbose || jobs == 0) jobs = 1;  // -v: one log at a time

  FILE *f = fopen(argv[1], "rb");
  if (!f) { perror(argv[1]); return 1; }
  std::vector<u8> image;
  for (int c; (c = fgetc(f)) != EOF;) image.push_back((u8)c);
  fclose(f);
  if (image.size() > RAM_SIZE - IMAGE_ADDR) { fprintf(stderr, "%s does not fit in guest RAM\n", argv[1]); return 1; }

  x86::Model model;
  init_model(model);
  model.phys_mem.write_bytes(IMAGE_ADDR, image.data(), image.size());
  model.bios_debug = verbose;

  // Harness setup up to the first VM exit; no input byte has been read yet.
  int prefix = run(model, 50000000, true);
  alarm(0);  // run() arms it; from here on only the children step the model
  if (prefix != HOST_ENTRY || (u32)model.zvmcs.zexit_reason != 18) {
    fprintf(stderr, "harness did not reach its first VMCALL exit (outcome %d, RIP=0x%lx, exit reason %u); rerun with -v\n",
            prefix, model.zRIP, (u32)model.zvmcs.zexit_reason);
    return 1;
  }

  // Each input runs in a fork of the post-setup state: a snapshot for free,
  // isolation from Sail's exit() on assertion failure, and a clean copy of the
  // process-global MSR store so a seed replays identically.
  u64 halt = 0, out_of_budget = 0, shutdown = 0, failures = 0, broken[std::size(INVARIANTS)] = {};
  std::map<pid_t, u64> running;  // child -> seed
  for (u64 next = 0; next < count || !running.empty();) {
    if (next < count && running.size() < jobs) {
      u64 s = seed + next++;
      std::mt19937_64 rng(s);
      u8 input[INPUT_SIZE];
      for (u64 k = 0; k < INPUT_SIZE; k += 8) {
        u64 r = rng();
        memcpy(input + k, &r, 8);
      }
      fflush(nullptr);
      pid_t pid = fork();
      if (pid < 0) { perror("fork"); return 1; }
      if (pid == 0) {
        // The parent reports the outcome; the model's own warnings are noise.
        if (!verbose && !freopen("/dev/null", "w", stderr)) _exit(1);
        model.phys_mem.write_bytes(INPUT_ADDR, input, INPUT_SIZE);
        _exit(run(model, budget, false));
      }
      running[pid] = s;
      continue;
    }
    int status;
    pid_t pid = wait(&status);
    u64 s = running[pid];
    running.erase(pid);
    if (WIFSIGNALED(status)) {
      printf("seed %lu: model failure: signal %d\n", s, WTERMSIG(status));
      failures++;
      continue;
    }
    int code = WEXITSTATUS(status);
    switch (code & 7) {
      case HALT: halt++; break;
      case BUDGET: out_of_budget++; break;
      case SHUTDOWN: shutdown++; break;
      default: printf("seed %lu: model failure: exit code %d\n", s, code); failures++; continue;
    }
    for (size_t i = 0; i < std::size(INVARIANTS); i++)
      // Five seeds are enough to replay an invariant; the summary has the count.
      if ((code >> (3 + i) & 1) && broken[i]++ < 5) printf("seed %lu: broken invariant: %s\n", s, INVARIANTS[i]);
  }

  printf("%lu inputs: halt=%lu budget=%lu shutdown=%lu failures=%lu\n", count, halt, out_of_budget, shutdown, failures);
  bool failed = failures;
  for (size_t i = 0; i < std::size(INVARIANTS); i++)
    if (broken[i]) {
      printf("%lu inputs broke: %s\n", broken[i], INVARIANTS[i]);
      failed = true;
    }
  model.model_fini();
  return failed;
}
