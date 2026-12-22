// INIT and startup IPIs (model/mp.sail): the state INIT leaves, the
// wait-for-SIPI state of an AP, and its start at the SIPI vector.
#include "x86-reset.h"
#include <cstdio>

#define CHECK(cond)                                                        \
  do {                                                                     \
    if (!(cond)) {                                                         \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);               \
      return 1;                                                            \
    }                                                                      \
  } while (0)

// Leave the reset state behind: long-mode-like registers and pending
// instruction-stream state that INIT must clear.
static void dirty(x86::Model &m) {
  for (int i = 0; i < 16; i++) m.zGPR.data[i] = 0x1111 * (i + 1);
  m.zCR0 = 0x80050033 | (1ull << 30);
  m.zCR3 = 0x123000;
  m.zCR4 = 0x6A0;
  m.zEFER = 0xD01;
  m.zDR7 = 0x4FF;
  m.zSegReg.data[x86::SEG_DS] = 0x18;
  m.zSegCache.data[x86::SEG_DS].zseg_base = 0x5000;
  m.zGDTR_base = 0x9000;
  m.zsti_shadow = 1;
  m.zx87_cw = 0x027F;
}

int main() {
  x86::Model m;
  if (!m.phys_mem.init(4 * 1024 * 1024)) return 1;
  init_cpu_state_bios(m);

  // INIT on an AP: Table 12-1 state, then wait-for-SIPI.
  m.lapic.base_msr &= ~0x100ull;
  dirty(m);
  CHECK(m.zx86_init_signal(UNIT));
  CHECK(m.zsystem_state == x86::zSysWaitForSIPI);
  CHECK(m.zcur_mode == x86::zRealMode && m.zcur_cpl == 0);
  CHECK(m.zGPR.data[0] == 0 && m.zGPR.data[15] == 0);
  CHECK(m.zGPR.data[2] == 0x000506E3); // EDX: processor signature
  CHECK(m.zCR0 == ((1ull << 30) | 0x10)); // CD kept, ET set
  CHECK(m.zCR3 == 0 && m.zCR4 == 0 && m.zEFER == 0);
  CHECK(m.zDR6 == 0xFFFF0FF0 && m.zDR7 == 0x400);
  CHECK(m.zSegReg.data[x86::SEG_DS] == 0 &&
        m.zSegCache.data[x86::SEG_DS].zseg_base == 0 &&
        m.zSegCache.data[x86::SEG_DS].zseg_limit == 0xFFFF);
  CHECK(m.zGDTR_base == 0 && m.zGDTR_limit == 0xFFFF && m.zIDTR_limit == 0xFFFF);
  CHECK(m.zsti_shadow == 0);
  CHECK(m.zx87_cw == 0x027F); // x87 state survives INIT

  // An AP in wait-for-SIPI executes nothing.
  u64 rip = m.zRIP;
  m.zstep(UNIT);
  CHECK(m.zsystem_state == x86::zSysWaitForSIPI && m.zRIP == rip);

  // SIPI vector 9Ah: real mode at 9A00:0000.  MOV AX,CS; HLT.
  const u8 code[] = {0x8C, 0xC8, 0xF4};
  m.phys_mem.write_bytes(0x9A000, code, sizeof(code));
  CHECK(m.zx86_startup_ipi(0x9A));
  CHECK(m.zsystem_state == x86::zSysRunning);
  CHECK(m.zSegReg.data[x86::SEG_CS] == 0x9A00 &&
        m.zSegCache.data[x86::SEG_CS].zseg_base == 0x9A000 && m.zRIP == 0);
  m.zstep(UNIT);
  m.zstep(UNIT);
  CHECK(!m.zfault_pending);
  CHECK((m.zGPR.data[0] & 0xFFFF) == 0x9A00 && m.zsystem_state == x86::zSysHalted);

  // A processor that is not waiting for SIPI ignores it.
  CHECK(!m.zx86_startup_ipi(0x10));
  CHECK(m.zsystem_state == x86::zSysHalted);

  // INIT on the BSP restarts it at the reset vector.
  m.lapic.base_msr |= 0x100;
  dirty(m);
  CHECK(m.zx86_init_signal(UNIT));
  CHECK(m.zsystem_state == x86::zSysRunning);
  CHECK(m.zSegReg.data[x86::SEG_CS] == 0xF000 &&
        m.zSegCache.data[x86::SEG_CS].zseg_base == 0xFFFF0000 && m.zRIP == 0xFFF0);

  // INIT is blocked in SMM: nothing changes and the platform keeps it.
  dirty(m);
  m.zin_smm = true;
  CHECK(!m.zx86_init_signal(UNIT));
  CHECK(m.zEFER == 0xD01 && m.zCR3 == 0x123000);
  m.zin_smm = false;

  puts("PASS");
  return 0;
}
