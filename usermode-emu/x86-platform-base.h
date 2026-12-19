#pragma once

#include "../emu-shared/integers.h"
#include "../emu-shared/x86-mxcsr.h"
#include <cmath>

class X86PlatformBase {
public:
  MXCSRState mxcsr_state;
  u16 pending_x87_status = 0;  // Numerical exception flags and rounding C1.

  bool should_exit = false;
  int exit_code = 0;

  // Guest brk (heap) state, managed by the emulated brk syscall.
  u64 brk_base = 0;
  u64 brk_current = 0;
  u64 brk_limit = 0;  // end of pre-allocated brk region

  // Simulated TSC (unused in user mode — host RDTSC is used instead).
  u64 tsc = 0;
  u64 tsc_bias = 0;  // WRMSR changes the timestamp, leaving the timer source intact.
};
