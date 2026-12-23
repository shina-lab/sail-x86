// VMX (VT-x) tests for the Sail x86 model.
//
// Tests the VMX instruction lifecycle: VMXON, VMCLEAR, VMPTRLD,
// VMWRITE, VMREAD, VMLAUNCH/VMRESUME, VM exits.
// Runs entirely within the Sail model (no KVM).

#include <vector>
#include "sail_x86_model.h"
#include "x86-helpers.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <utility>

// Memory layout
static constexpr u64 CODE_ADDR     = 0x100000;  // 1MB
static constexpr u64 VMXON_REGION  = 0x200000;  // 2MB — VMXON region (4KB aligned)
static constexpr u64 VMCS_REGION   = 0x201000;  // VMCS region (4KB aligned)
static constexpr u64 DATA_ADDR     = 0x202000;  // scratch data
static constexpr u64 STACK_TOP     = 0x280000;
static constexpr u64 GUEST_CODE    = 0x300000;  // guest code runs here
static constexpr u64 GUEST_STACK   = 0x380000;

// The default1 bits of the VMX TRUE control MSRs (SDM Appendix A.3-A.5),
// which VM entry requires set.  The exit controls include "acknowledge
// interrupt on exit", which the model requires.
static constexpr u32 PIN_DEFAULT1   = 0x16;
static constexpr u32 PROC_DEFAULT1  = 0x04006172;
static constexpr u32 EXIT_DEFAULT1  = 0x3EDFB;
static constexpr u32 ENTRY_DEFAULT1 = 0x11FB;

static void init_vmx_model(x86::Model &model) {
  model.model_init();
  model.zinitializze_registers(UNIT);
  x86::enable_all_features(model);

  model.zsystem_mode = false;
  model.zcur_mode = x86::zLongMode;
  model.zcur_cpl = 0;
  model.zSegCache.data[x86::SEG_CS].zseg_l = 1;
  model.zSegCache.data[x86::SEG_CS].zseg_db = 0;
  for (int i = 0; i < 6; i++) {
    model.zSegCache.data[i].zseg_base = 0;
    model.zSegCache.data[i].zseg_limit = 0xFFFFFFFF;
    model.zSegCache.data[i].zseg_present = 1;
    model.zSegCache.data[i].zseg_s = 1;
    model.zSegCache.data[i].zseg_type = i == x86::SEG_CS ? 0xa : 0x2;
    model.zSegCache.data[i].zseg_g = 1;
    model.zSegCache.data[i].zseg_db = 1;
  }
  model.zSegCache.data[x86::SEG_CS].zseg_db = 0;
  model.zSegCache.data[x86::SEG_CS].zseg_l = 1;

  // CR0: PE + ET + NE + WP + PG
  model.zCR0 = (1UL << 0) | (1UL << 4) | (1UL << 5) | (1UL << 16) | (1UL << 31);
  // CR4: PAE + OSFXSR + VMXE
  model.zCR4 = (1UL << 5) | (1UL << 9) | (1UL << 13);
  // EFER: SCE + LME + LMA + NXE
  model.zEFER = (1UL << 0) | (1UL << 8) | (1UL << 10) | (1UL << 11);

  // Enable VMX
  model.zhas_vmx = true;

  assert(model.phys_mem.init(8 * 1024 * 1024));  // 8MB RAM

  // Identity-map first 8MB with 2MB pages
  model.phys_mem.write64(0x1000, 0x2000 | 0x03);  // PML4[0] -> PDPT
  model.phys_mem.write64(0x2000, 0x3000 | 0x03);  // PDPT[0] -> PD
  for (u64 j = 0; j < 4; j++)
    model.phys_mem.write64(0x3000 + j * 8, (j << 21) | 0x83);  // 2MB pages
  model.zCR3 = 0x1000;

  for (int i = 0; i < 16; i++)
    model.zGPR.data[i] = 0;
  model.zGPR.data[4] = STACK_TOP; // RSP

  // Write VMCS revision ID at the start of VMXON and VMCS regions
  model.phys_mem.write32(VMXON_REGION, 1);  // VMCS_REVISION_ID = 1
  model.phys_mem.write32(VMCS_REGION, 1);
}

enum RunResult { RUN_OK = 0, RUN_HALTED = 1, RUN_FAULTED = 2 };

static int run_code(x86::Model &model, u64 code_addr, const u8 *code, size_t len,
                    u64 max_insns = 1000) {
  model.phys_mem.write_bytes(code_addr, code, len);
  model.zRIP = code_addr;

  u64 count = 0;
  while (count < max_insns) {
    model.zstep(UNIT);
    if (model.zfault_pending) return RUN_FAULTED;
    if (model.zsystem_state == x86::zSysHalted) return RUN_HALTED;
    count++;
  }
  return RUN_OK;
}

static int tests_passed = 0;
static int tests_failed = 0;

#define TEST(name) \
  static void test_##name(); \
  static void run_test_##name() { \
    printf("  %-50s", #name); \
    auto before = tests_failed; \
    test_##name(); \
    if (tests_failed != before) return; \
    printf("PASS\n"); \
    tests_passed++; \
  } \
  static void test_##name()

#define ASSERT_EQ(a, b) do { \
  auto _a = (a); auto _b = (b); \
  if (_a != _b) { \
    printf("FAIL\n    %s:%d: %s == 0x%lx, expected 0x%lx\n", \
           __FILE__, __LINE__, #a, (u64)_a, (u64)_b); \
    tests_failed++; \
    return; \
  } \
} while(0)

#define ASSERT_TRUE(a) do { \
  if (!(a)) { \
    printf("FAIL\n    %s:%d: %s is false\n", __FILE__, __LINE__, #a); \
    tests_failed++; \
    return; \
  } \
} while(0)

// =========================================================================
// Test: VMXON succeeds with valid setup
// =========================================================================
TEST(vmxon_basic) {
  x86::Model model;
  init_vmx_model(model);

  // Write the VMXON region address at DATA_ADDR (operand for VMXON)
  model.phys_mem.write64(DATA_ADDR, VMXON_REGION);

  // F3 0F C7 /6 mem: VMXON [DATA_ADDR]
  // ModR/M: mod=00, reg=6, rm=100 (SIB) -> 0x34
  // SIB: scale=0, index=4(none), base=5(disp32) -> 0x25
  // disp32 = DATA_ADDR (little-endian)
  u8 code[] = {
    0xF3, 0x0F, 0xC7, 0x34, 0x25,
    (u8)(DATA_ADDR), (u8)(DATA_ADDR >> 8),
    (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24),
    0xF4,  // HLT
  };

  int result = run_code(model, CODE_ADDR, code, sizeof(code));
  ASSERT_EQ(result, RUN_HALTED);
  ASSERT_TRUE(model.zin_vmx_root);
  // CF=0, ZF=0 (VMsucceed)
  ASSERT_EQ(model.zCF, 0UL);
  ASSERT_EQ(model.zZF, 0UL);

  model.model_fini();
}

// =========================================================================
// Test: VMXON fails without CR4.VMXE
// =========================================================================
TEST(vmxon_no_vmxe) {
  x86::Model model;
  init_vmx_model(model);
  model.zCR4 &= ~(1UL << 13);  // Clear VMXE

  model.phys_mem.write64(DATA_ADDR, VMXON_REGION);

  u8 code[] = {
    0xF3, 0x0F, 0xC7, 0x34, 0x25,
    (u8)(DATA_ADDR), (u8)(DATA_ADDR >> 8),
    (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24),
    0xF4,
  };

  // Should #UD because CR4.VMXE=0
  int result = run_code(model, CODE_ADDR, code, sizeof(code));
  ASSERT_EQ(result, RUN_FAULTED);
  ASSERT_EQ(model.zfault_vector, 6L);  // #UD

  model.model_fini();
}

// =========================================================================
// Test: VMCLEAR + VMPTRLD + VMWRITE + VMREAD round-trip
// =========================================================================
TEST(vmcs_write_read) {
  x86::Model model;
  init_vmx_model(model);

  // VMXON first
  model.phys_mem.write64(DATA_ADDR, VMXON_REGION);
  u8 vmxon[] = {
    0xF3, 0x0F, 0xC7, 0x34, 0x25,
    (u8)(DATA_ADDR), (u8)(DATA_ADDR >> 8),
    (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24),
    0xF4,
  };
  run_code(model, CODE_ADDR, vmxon, sizeof(vmxon));
  ASSERT_TRUE(model.zin_vmx_root);

  // VMCLEAR the VMCS region
  model.phys_mem.write64(DATA_ADDR, VMCS_REGION);
  u8 vmclear[] = {
    0x66, 0x0F, 0xC7, 0x34, 0x25,
    (u8)(DATA_ADDR), (u8)(DATA_ADDR >> 8),
    (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24),
    0xF4,
  };
  run_code(model, CODE_ADDR, vmclear, sizeof(vmclear));
  ASSERT_EQ(model.zCF, 0UL);
  ASSERT_EQ(model.zZF, 0UL);

  // VMPTRLD the VMCS region
  u8 vmptrld[] = {
    0x0F, 0xC7, 0x34, 0x25,
    (u8)(DATA_ADDR), (u8)(DATA_ADDR >> 8),
    (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24),
    0xF4,
  };
  run_code(model, CODE_ADDR, vmptrld, sizeof(vmptrld));
  ASSERT_EQ(model.zCF, 0UL);
  ASSERT_EQ(model.zZF, 0UL);

  // VMWRITE: write 0xDEAD to guest RIP field (encoding 0x681E)
  // 0F 79 /r: VMWRITE r64, r/m64
  // reg = field encoding (in RAX), src = value (in RCX)
  // Actually: VMWRITE reg(encoding), r/m(value)
  // ModR/M: mod=11, reg=RAX(0), rm=RCX(1) -> 0xC1
  model.zGPR.data[0] = 0x681E;       // RAX = guest RIP encoding
  model.zGPR.data[1] = 0xDEADUL;     // RCX = value to write
  u8 vmwrite[] = {
    0x0F, 0x79, 0xC1,  // VMWRITE RAX, RCX
    0xF4,
  };
  run_code(model, CODE_ADDR, vmwrite, sizeof(vmwrite));
  ASSERT_EQ(model.zCF, 0UL);
  ASSERT_EQ(model.zZF, 0UL);

  // VMREAD: read back guest RIP field
  // 0F 78 /r: VMREAD r/m64, r64
  // ModR/M: mod=11, reg=RAX(0), rm=RCX(1) -> 0xC1
  // Reads field (in RAX) to dest (RCX)
  model.zGPR.data[0] = 0x681E;  // RAX = field encoding
  model.zGPR.data[1] = 0;       // Clear RCX
  u8 vmread[] = {
    0x0F, 0x78, 0xC1,  // VMREAD RCX, RAX
    0xF4,
  };
  run_code(model, CODE_ADDR, vmread, sizeof(vmread));
  ASSERT_EQ(model.zCF, 0UL);
  ASSERT_EQ(model.zZF, 0UL);
  ASSERT_EQ(model.zGPR.data[1], 0xDEADUL);  // RCX = read-back value

  // VMCLEAR the current VMCS: it is written back and no VMCS is current
  run_code(model, CODE_ADDR, vmclear, sizeof(vmclear));
  ASSERT_EQ(model.zCF, 0UL);
  ASSERT_EQ(model.zZF, 0UL);
  u8 vmptrst[] = {
    0x0F, 0xC7, 0x3C, 0x25,  // VMPTRST [DATA_ADDR + 8]
    (u8)(DATA_ADDR + 8), (u8)((DATA_ADDR + 8) >> 8),
    (u8)((DATA_ADDR + 8) >> 16), (u8)((DATA_ADDR + 8) >> 24),
    0xF4,
  };
  run_code(model, CODE_ADDR, vmptrst, sizeof(vmptrst));
  ASSERT_EQ(model.phys_mem.read64(DATA_ADDR + 8), ~0ULL);

  // Reloading it restores the field
  run_code(model, CODE_ADDR, vmptrld, sizeof(vmptrld));
  ASSERT_EQ(model.zZF, 0UL);
  model.zGPR.data[1] = 0;
  run_code(model, CODE_ADDR, vmread, sizeof(vmread));
  ASSERT_EQ(model.zGPR.data[1], 0xDEADUL);

  model.model_fini();
}

// =========================================================================
// Test: active VMCSs stay on the processor; the memory image is masked
// =========================================================================
TEST(vmcs_active_slots) {
  static constexpr u64 VMCS_B = 0x208000;
  static constexpr u64 RIP_OFF = 8 + 186 + 40;
  x86::Model model;
  init_vmx_model(model);
  model.phys_mem.write32(VMCS_B, 1);
  for (size_t i = 0; i < model.zvmcs_format_key.len; i++)
    model.zvmcs_format_key.data[i] = (i * 7 + 1) & 0xFF;

  auto mem_insn = [&](std::vector<u8> op, u64 pa) {
    model.phys_mem.write64(DATA_ADDR, pa);
    op.insert(op.end(), { 0x34, 0x25, (u8)DATA_ADDR, (u8)(DATA_ADDR >> 8),
                          (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24), 0xF4 });
    run_code(model, CODE_ADDR, op.data(), op.size());
  };
  const std::vector<u8> VMXON = { 0xF3, 0x0F, 0xC7 };
  const std::vector<u8> VMCLEAR = { 0x66, 0x0F, 0xC7 };
  const std::vector<u8> VMPTRLD = { 0x0F, 0xC7 };
  auto guest_rip = [&]() -> u64 {
    model.zGPR.data[0] = 0x681E;
    model.zGPR.data[1] = 0;
    u8 vmread[] = { 0x0F, 0x78, 0xC1, 0xF4 };
    run_code(model, CODE_ADDR, vmread, sizeof(vmread));
    return model.zGPR.data[1];
  };
  u64 key = 0;
  for (int i = 0; i < 8; i++)
    key |= (u64)((((RIP_OFF + i) * 7) + 1) & 0xFF) << (8 * i);

  mem_insn(VMXON, VMXON_REGION);
  mem_insn(VMCLEAR, VMCS_REGION);
  mem_insn(VMCLEAR, VMCS_B);
  mem_insn(VMPTRLD, VMCS_REGION);
  model.zGPR.data[0] = 0x681E;
  model.zGPR.data[1] = 0xDEAD;
  u8 vmwrite[] = { 0x0F, 0x79, 0xC1, 0xF4 };
  run_code(model, CODE_ADDR, vmwrite, sizeof(vmwrite));

  // Switching to B keeps A on the processor: writes to A's region while
  // it is active do not reach its data.
  mem_insn(VMPTRLD, VMCS_B);
  ASSERT_EQ(model.zZF, 0UL);
  model.phys_mem.write64(VMCS_REGION + RIP_OFF, 0x1234);
  mem_insn(VMPTRLD, VMCS_REGION);
  ASSERT_EQ(guest_rip(), 0xDEADUL);

  // VMCLEAR writes A back in the masked format, leaving the revision ID.
  mem_insn(VMCLEAR, VMCS_REGION);
  ASSERT_EQ(model.zZF, 0UL);
  ASSERT_EQ(model.phys_mem.read64(VMCS_REGION + RIP_OFF), 0xDEADUL ^ key);
  ASSERT_EQ(model.phys_mem.read32(VMCS_REGION), 1U);
  mem_insn(VMPTRLD, VMCS_REGION);
  ASSERT_EQ(guest_rip(), 0xDEADUL);

  // VMCLEAR of the active, non-current B frees its slot.
  mem_insn(VMCLEAR, VMCS_B);
  ASSERT_EQ(model.zZF, 0UL);
  for (size_t i = 0; i < model.zvmcs_slot_pa.len; i++)
    ASSERT_EQ(model.zvmcs_slot_pa.data[i].kind, x86::Kind_zNonezIbzK);

  model.model_fini();
}

// =========================================================================
// Test: VMLAUNCH -> guest CPUID -> VM exit with reason 0xA
// =========================================================================
TEST(vmlaunch_cpuid_exit) {
  x86::Model model;
  init_vmx_model(model);

  // --- VMXON ---
  model.phys_mem.write64(DATA_ADDR, VMXON_REGION);
  u8 vmxon[] = {
    0xF3, 0x0F, 0xC7, 0x34, 0x25,
    (u8)(DATA_ADDR), (u8)(DATA_ADDR >> 8),
    (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24),
    0xF4,
  };
  run_code(model, CODE_ADDR, vmxon, sizeof(vmxon));
  ASSERT_TRUE(model.zin_vmx_root);

  // --- VMCLEAR ---
  model.phys_mem.write64(DATA_ADDR, VMCS_REGION);
  u8 vmclear[] = {
    0x66, 0x0F, 0xC7, 0x34, 0x25,
    (u8)(DATA_ADDR), (u8)(DATA_ADDR >> 8),
    (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24),
    0xF4,
  };
  run_code(model, CODE_ADDR, vmclear, sizeof(vmclear));

  // --- VMPTRLD ---
  u8 vmptrld[] = {
    0x0F, 0xC7, 0x34, 0x25,
    (u8)(DATA_ADDR), (u8)(DATA_ADDR >> 8),
    (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24),
    0xF4,
  };
  run_code(model, CODE_ADDR, vmptrld, sizeof(vmptrld));

  // --- Set up VMCS via direct struct access (much simpler than VMWRITE) ---
  // Guest state
  model.zvmcs.zguest_cr0 = model.zCR0;
  model.zvmcs.zguest_cr3 = model.zCR3;
  model.zvmcs.zguest_cr4 = model.zCR4;
  model.zvmcs.zguest_dr7 = 0x400;
  model.zvmcs.zguest_rip = GUEST_CODE;
  model.zvmcs.zguest_rsp = GUEST_STACK;
  model.zvmcs.zguest_rflags = 0x2;  // reserved bit 1
  model.zvmcs.zguest_efer = model.zEFER;

  // Guest segments: flat 64-bit
  model.zvmcs.zguest_cs_selector = 0x08;
  model.zvmcs.zguest_cs_base = 0;
  model.zvmcs.zguest_cs_limit = 0xFFFFFFFF;
  model.zvmcs.zguest_cs_access = 0xA09B;  // L=1, D=0, P=1, S=1, type=0xB (exec/read)

  model.zvmcs.zguest_ss_selector = 0x10;
  model.zvmcs.zguest_ss_base = 0;
  model.zvmcs.zguest_ss_limit = 0xFFFFFFFF;
  model.zvmcs.zguest_ss_access = 0xC093;  // D=1, P=1, S=1, type=0x3 (data r/w)

  model.zvmcs.zguest_ds_selector = 0x10;
  model.zvmcs.zguest_ds_base = 0;
  model.zvmcs.zguest_ds_limit = 0xFFFFFFFF;
  model.zvmcs.zguest_ds_access = 0xC093;

  model.zvmcs.zguest_es_selector = 0x10;
  model.zvmcs.zguest_es_base = 0;
  model.zvmcs.zguest_es_limit = 0xFFFFFFFF;
  model.zvmcs.zguest_es_access = 0xC093;

  model.zvmcs.zguest_fs_selector = 0;
  model.zvmcs.zguest_fs_base = 0;
  model.zvmcs.zguest_fs_limit = 0xFFFFFFFF;
  model.zvmcs.zguest_fs_access = 0x8093;

  model.zvmcs.zguest_gs_selector = 0;
  model.zvmcs.zguest_gs_base = 0;
  model.zvmcs.zguest_gs_limit = 0xFFFFFFFF;
  model.zvmcs.zguest_gs_access = 0x8093;

  model.zvmcs.zguest_tr_selector = 0;
  model.zvmcs.zguest_tr_base = 0;
  model.zvmcs.zguest_tr_limit = 0xFF;
  model.zvmcs.zguest_tr_access = 0x008B;  // busy TSS

  model.zvmcs.zguest_ldtr_selector = 0;
  model.zvmcs.zguest_ldtr_base = 0;
  model.zvmcs.zguest_ldtr_limit = 0;
  model.zvmcs.zguest_ldtr_access = 0x0082;

  model.zvmcs.zguest_gdtr_base = 0;
  model.zvmcs.zguest_gdtr_limit = 0;
  model.zvmcs.zguest_idtr_base = 0;
  model.zvmcs.zguest_idtr_limit = 0;

  model.zvmcs.zguest_vmcs_link_pointer = 0xFFFFFFFFFFFFFFFFULL;
  model.zvmcs.zguest_activity_state = 0;

  // Host state: return to CODE_ADDR + 3 (after VMLAUNCH instruction)
  model.zvmcs.zhost_cr0 = model.zCR0;
  model.zvmcs.zhost_cr3 = model.zCR3;
  model.zvmcs.zhost_cr4 = model.zCR4;
  model.zvmcs.zhost_efer = model.zEFER;
  model.zvmcs.zhost_rip = CODE_ADDR + 3;  // resume after VMLAUNCH
  model.zvmcs.zhost_rsp = STACK_TOP;
  model.zvmcs.zhost_cs_selector = 0x08;
  model.zvmcs.zhost_ss_selector = 0x10;
  model.zvmcs.zhost_ds_selector = 0x10;
  model.zvmcs.zhost_es_selector = 0x10;
  model.zvmcs.zhost_fs_selector = 0;
  model.zvmcs.zhost_gs_selector = 0;
  model.zvmcs.zhost_tr_selector = 0x18;
  model.zvmcs.zhost_gdtr_base = 0;
  model.zvmcs.zhost_idtr_base = 0;

  // VM-exit controls: host address-space size = 64-bit (bit 9)
  model.zvmcs.zpin_based_controls = PIN_DEFAULT1;
  model.zvmcs.zprimary_proc_controls = PROC_DEFAULT1;
  model.zvmcs.zexit_controls = EXIT_DEFAULT1 | (1U << 9);

  // VM-entry controls: IA-32e mode guest (bit 9)
  model.zvmcs.zentry_controls = ENTRY_DEFAULT1 | (1U << 9);

  // Write guest code: CPUID (causes unconditional VM exit)
  u8 guest_code[] = {
    0x0F, 0xA2,  // CPUID
  };
  model.phys_mem.write_bytes(GUEST_CODE, guest_code, sizeof(guest_code));

  // --- VMLAUNCH ---
  // After VM exit, host resumes at host_rip (CODE_ADDR + 3).
  // We put HLT there.
  u8 launch_code[] = {
    0x0F, 0x01, 0xC2,  // VMLAUNCH
    0xF4,              // HLT (host resumes here after VM exit)
  };
  int result = run_code(model, CODE_ADDR, launch_code, sizeof(launch_code));
  ASSERT_EQ(result, RUN_HALTED);

  // After VM exit: we should be back in VMX root, not non-root
  ASSERT_TRUE(model.zin_vmx_root);
  ASSERT_TRUE(!model.zin_vmx_non_root);

  // Check exit reason: CPUID = 0x0A
  ASSERT_EQ(model.zvmcs.zexit_reason, 0x0AU);

  // Check that guest RIP was saved (should be at CPUID instruction)
  ASSERT_EQ(model.zvmcs.zguest_rip, (u64)GUEST_CODE);

  // VM exit saves the guest limits and installs fixed host limits.
  ASSERT_EQ(model.zvmcs.zguest_idtr_limit, 0U);
  ASSERT_EQ(model.zvmcs.zguest_gdtr_limit, 0U);
  ASSERT_EQ(model.zvmcs.zguest_tr_limit, 0xFFU);
  ASSERT_EQ(model.zIDTR_limit, 0xFFFFU);
  ASSERT_EQ(model.zGDTR_limit, 0xFFFFU);
  ASSERT_EQ(model.zTR_limit, 0x67U);

  model.model_fini();
}

// =========================================================================
// Test: VMCALL from non-root causes VM exit
// =========================================================================
TEST(vmcall_exit) {
  x86::Model model;
  init_vmx_model(model);

  // --- VMXON ---
  model.phys_mem.write64(DATA_ADDR, VMXON_REGION);
  u8 vmxon[] = {
    0xF3, 0x0F, 0xC7, 0x34, 0x25,
    (u8)(DATA_ADDR), (u8)(DATA_ADDR >> 8),
    (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24),
    0xF4,
  };
  run_code(model, CODE_ADDR, vmxon, sizeof(vmxon));

  // --- VMCLEAR + VMPTRLD ---
  model.phys_mem.write64(DATA_ADDR, VMCS_REGION);
  u8 vmclear[] = {
    0x66, 0x0F, 0xC7, 0x34, 0x25,
    (u8)(DATA_ADDR), (u8)(DATA_ADDR >> 8),
    (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24),
    0xF4,
  };
  run_code(model, CODE_ADDR, vmclear, sizeof(vmclear));

  u8 vmptrld[] = {
    0x0F, 0xC7, 0x34, 0x25,
    (u8)(DATA_ADDR), (u8)(DATA_ADDR >> 8),
    (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24),
    0xF4,
  };
  run_code(model, CODE_ADDR, vmptrld, sizeof(vmptrld));

  // --- Set up VMCS (same as vmlaunch test but guest runs VMCALL) ---
  model.zvmcs.zguest_cr0 = model.zCR0;
  model.zvmcs.zguest_cr3 = model.zCR3;
  model.zvmcs.zguest_cr4 = model.zCR4;
  model.zvmcs.zguest_dr7 = 0x400;
  model.zvmcs.zguest_rip = GUEST_CODE;
  model.zvmcs.zguest_rsp = GUEST_STACK;
  model.zvmcs.zguest_rflags = 0x2;
  model.zvmcs.zguest_efer = model.zEFER;

  model.zvmcs.zguest_cs_selector = 0x08;
  model.zvmcs.zguest_cs_base = 0;
  model.zvmcs.zguest_cs_limit = 0xFFFFFFFF;
  model.zvmcs.zguest_cs_access = 0xA09B;

  model.zvmcs.zguest_ss_selector = 0x10;
  model.zvmcs.zguest_ss_base = 0;
  model.zvmcs.zguest_ss_limit = 0xFFFFFFFF;
  model.zvmcs.zguest_ss_access = 0xC093;

  model.zvmcs.zguest_ds_selector = 0x10;
  model.zvmcs.zguest_ds_base = 0;
  model.zvmcs.zguest_ds_limit = 0xFFFFFFFF;
  model.zvmcs.zguest_ds_access = 0xC093;

  model.zvmcs.zguest_es_selector = 0x10;
  model.zvmcs.zguest_es_base = 0;
  model.zvmcs.zguest_es_limit = 0xFFFFFFFF;
  model.zvmcs.zguest_es_access = 0xC093;

  model.zvmcs.zguest_fs_selector = 0;
  model.zvmcs.zguest_fs_base = 0;
  model.zvmcs.zguest_fs_limit = 0xFFFFFFFF;
  model.zvmcs.zguest_fs_access = 0x8093;

  model.zvmcs.zguest_gs_selector = 0;
  model.zvmcs.zguest_gs_base = 0;
  model.zvmcs.zguest_gs_limit = 0xFFFFFFFF;
  model.zvmcs.zguest_gs_access = 0x8093;

  model.zvmcs.zguest_tr_selector = 0;
  model.zvmcs.zguest_tr_base = 0;
  model.zvmcs.zguest_tr_limit = 0xFF;
  model.zvmcs.zguest_tr_access = 0x008B;

  model.zvmcs.zguest_ldtr_selector = 0;
  model.zvmcs.zguest_ldtr_base = 0;
  model.zvmcs.zguest_ldtr_limit = 0;
  model.zvmcs.zguest_ldtr_access = 0x0082;

  model.zvmcs.zguest_gdtr_base = 0;
  model.zvmcs.zguest_gdtr_limit = 0;
  model.zvmcs.zguest_idtr_base = 0;
  model.zvmcs.zguest_idtr_limit = 0;
  model.zvmcs.zguest_vmcs_link_pointer = 0xFFFFFFFFFFFFFFFFULL;
  model.zvmcs.zguest_activity_state = 0;

  model.zvmcs.zhost_cr0 = model.zCR0;
  model.zvmcs.zhost_cr3 = model.zCR3;
  model.zvmcs.zhost_cr4 = model.zCR4;
  model.zvmcs.zhost_efer = model.zEFER;
  model.zvmcs.zhost_rip = CODE_ADDR + 3;
  model.zvmcs.zhost_rsp = STACK_TOP;
  model.zvmcs.zhost_cs_selector = 0x08;
  model.zvmcs.zhost_ss_selector = 0x10;
  model.zvmcs.zhost_ds_selector = 0x10;
  model.zvmcs.zhost_es_selector = 0x10;
  model.zvmcs.zhost_fs_selector = 0;
  model.zvmcs.zhost_gs_selector = 0;
  model.zvmcs.zhost_tr_selector = 0x18;
  model.zvmcs.zhost_gdtr_base = 0;
  model.zvmcs.zhost_idtr_base = 0;

  model.zvmcs.zpin_based_controls = PIN_DEFAULT1;
  model.zvmcs.zprimary_proc_controls = PROC_DEFAULT1;
  model.zvmcs.zexit_controls = EXIT_DEFAULT1 | (1U << 9);
  model.zvmcs.zentry_controls = ENTRY_DEFAULT1 | (1U << 9);

  // Guest code: VMCALL
  u8 guest_code[] = {
    0x0F, 0x01, 0xC1,  // VMCALL
  };
  model.phys_mem.write_bytes(GUEST_CODE, guest_code, sizeof(guest_code));

  u8 launch_code[] = {
    0x0F, 0x01, 0xC2,  // VMLAUNCH
    0xF4,              // HLT
  };
  int result = run_code(model, CODE_ADDR, launch_code, sizeof(launch_code));
  ASSERT_EQ(result, RUN_HALTED);
  ASSERT_TRUE(model.zin_vmx_root);
  ASSERT_TRUE(!model.zin_vmx_non_root);

  // VMCALL exit reason = 0x12
  ASSERT_EQ(model.zvmcs.zexit_reason, 0x12U);

  model.model_fini();
}

// =========================================================================
// Test: VMCALL from root mode gives VMfailValid
// =========================================================================
TEST(vmcall_in_root) {
  x86::Model model;
  init_vmx_model(model);

  // VMXON
  model.phys_mem.write64(DATA_ADDR, VMXON_REGION);
  u8 vmxon[] = {
    0xF3, 0x0F, 0xC7, 0x34, 0x25,
    (u8)(DATA_ADDR), (u8)(DATA_ADDR >> 8),
    (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24),
    0xF4,
  };
  run_code(model, CODE_ADDR, vmxon, sizeof(vmxon));
  ASSERT_TRUE(model.zin_vmx_root);

  // VMCALL in root mode: should set ZF=1 (VMfailValid), error=1
  u8 vmcall[] = {
    0x0F, 0x01, 0xC1,  // VMCALL
    0xF4,
  };
  // Need a current VMCS for VMfailValid to write error
  model.phys_mem.write64(DATA_ADDR, VMCS_REGION);
  u8 vmclear[] = {
    0x66, 0x0F, 0xC7, 0x34, 0x25,
    (u8)(DATA_ADDR), (u8)(DATA_ADDR >> 8),
    (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24),
    0xF4,
  };
  run_code(model, CODE_ADDR, vmclear, sizeof(vmclear));
  u8 vmptrld[] = {
    0x0F, 0xC7, 0x34, 0x25,
    (u8)(DATA_ADDR), (u8)(DATA_ADDR >> 8),
    (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24),
    0xF4,
  };
  run_code(model, CODE_ADDR, vmptrld, sizeof(vmptrld));

  int result = run_code(model, CODE_ADDR, vmcall, sizeof(vmcall));
  ASSERT_EQ(result, RUN_HALTED);
  ASSERT_EQ(model.zZF, 1UL);  // VMfailValid
  ASSERT_EQ(model.zvmcs.zvm_instruction_error, 1U);  // VMCALL in root

  model.model_fini();
}

// =========================================================================
// Test: VMXOFF
// =========================================================================
TEST(vmxoff) {
  x86::Model model;
  init_vmx_model(model);

  // VMXON
  model.phys_mem.write64(DATA_ADDR, VMXON_REGION);
  u8 vmxon[] = {
    0xF3, 0x0F, 0xC7, 0x34, 0x25,
    (u8)(DATA_ADDR), (u8)(DATA_ADDR >> 8),
    (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24),
    0xF4,
  };
  run_code(model, CODE_ADDR, vmxon, sizeof(vmxon));
  ASSERT_TRUE(model.zin_vmx_root);

  // VMXOFF
  u8 vmxoff[] = {
    0x0F, 0x01, 0xC4,  // VMXOFF
    0xF4,
  };
  int result = run_code(model, CODE_ADDR, vmxoff, sizeof(vmxoff));
  ASSERT_EQ(result, RUN_HALTED);
  ASSERT_TRUE(!model.zin_vmx_root);
  ASSERT_TRUE(!model.zin_vmx_non_root);

  model.model_fini();
}

// =========================================================================
// Helper: set up a complete VMCS for guest launch
// =========================================================================
static void setup_guest_vmcs(x86::Model &model, const u8 *guest_code_bytes, size_t len) {
  // VMXON
  model.phys_mem.write64(DATA_ADDR, VMXON_REGION);
  u8 vmxon[] = {
    0xF3, 0x0F, 0xC7, 0x34, 0x25,
    (u8)(DATA_ADDR), (u8)(DATA_ADDR >> 8),
    (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24),
    0xF4,
  };
  run_code(model, CODE_ADDR, vmxon, sizeof(vmxon));

  // VMCLEAR + VMPTRLD
  model.phys_mem.write64(DATA_ADDR, VMCS_REGION);
  u8 vmclear[] = {
    0x66, 0x0F, 0xC7, 0x34, 0x25,
    (u8)(DATA_ADDR), (u8)(DATA_ADDR >> 8),
    (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24),
    0xF4,
  };
  run_code(model, CODE_ADDR, vmclear, sizeof(vmclear));
  u8 vmptrld[] = {
    0x0F, 0xC7, 0x34, 0x25,
    (u8)(DATA_ADDR), (u8)(DATA_ADDR >> 8),
    (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24),
    0xF4,
  };
  run_code(model, CODE_ADDR, vmptrld, sizeof(vmptrld));

  // Guest state
  model.zvmcs.zguest_cr0 = model.zCR0;
  model.zvmcs.zguest_cr3 = model.zCR3;
  model.zvmcs.zguest_cr4 = model.zCR4;
  model.zvmcs.zguest_dr7 = 0x400;
  model.zvmcs.zguest_rip = GUEST_CODE;
  model.zvmcs.zguest_rsp = GUEST_STACK;
  model.zvmcs.zguest_rflags = 0x2;
  model.zvmcs.zguest_efer = model.zEFER;

  model.zvmcs.zguest_cs_selector = 0x08;
  model.zvmcs.zguest_cs_base = 0;
  model.zvmcs.zguest_cs_limit = 0xFFFFFFFF;
  model.zvmcs.zguest_cs_access = 0xA09B;

  model.zvmcs.zguest_ss_selector = 0x10;
  model.zvmcs.zguest_ss_base = 0;
  model.zvmcs.zguest_ss_limit = 0xFFFFFFFF;
  model.zvmcs.zguest_ss_access = 0xC093;

  model.zvmcs.zguest_ds_selector = 0x10;
  model.zvmcs.zguest_ds_base = 0;
  model.zvmcs.zguest_ds_limit = 0xFFFFFFFF;
  model.zvmcs.zguest_ds_access = 0xC093;

  model.zvmcs.zguest_es_selector = 0x10;
  model.zvmcs.zguest_es_base = 0;
  model.zvmcs.zguest_es_limit = 0xFFFFFFFF;
  model.zvmcs.zguest_es_access = 0xC093;

  model.zvmcs.zguest_fs_selector = 0;
  model.zvmcs.zguest_fs_base = 0;
  model.zvmcs.zguest_fs_limit = 0xFFFFFFFF;
  model.zvmcs.zguest_fs_access = 0x8093;

  model.zvmcs.zguest_gs_selector = 0;
  model.zvmcs.zguest_gs_base = 0;
  model.zvmcs.zguest_gs_limit = 0xFFFFFFFF;
  model.zvmcs.zguest_gs_access = 0x8093;

  model.zvmcs.zguest_tr_selector = 0;
  model.zvmcs.zguest_tr_base = 0;
  model.zvmcs.zguest_tr_limit = 0xFF;
  model.zvmcs.zguest_tr_access = 0x008B;

  model.zvmcs.zguest_ldtr_selector = 0;
  model.zvmcs.zguest_ldtr_base = 0;
  model.zvmcs.zguest_ldtr_limit = 0;
  model.zvmcs.zguest_ldtr_access = 0x0082;

  model.zvmcs.zguest_gdtr_base = 0;
  model.zvmcs.zguest_gdtr_limit = 0;
  model.zvmcs.zguest_idtr_base = 0;
  model.zvmcs.zguest_idtr_limit = 0;
  model.zvmcs.zguest_vmcs_link_pointer = 0xFFFFFFFFFFFFFFFFULL;
  model.zvmcs.zguest_activity_state = 0;

  // Host state
  model.zvmcs.zhost_cr0 = model.zCR0;
  model.zvmcs.zhost_cr3 = model.zCR3;
  model.zvmcs.zhost_cr4 = model.zCR4;
  model.zvmcs.zhost_efer = model.zEFER;
  model.zvmcs.zhost_rip = CODE_ADDR + 3;
  model.zvmcs.zhost_rsp = STACK_TOP;
  model.zvmcs.zhost_cs_selector = 0x08;
  model.zvmcs.zhost_ss_selector = 0x10;
  model.zvmcs.zhost_ds_selector = 0x10;
  model.zvmcs.zhost_es_selector = 0x10;
  model.zvmcs.zhost_fs_selector = 0;
  model.zvmcs.zhost_gs_selector = 0;
  model.zvmcs.zhost_tr_selector = 0x18;
  model.zvmcs.zhost_gdtr_base = 0;
  model.zvmcs.zhost_idtr_base = 0;

  model.zvmcs.zpin_based_controls = PIN_DEFAULT1;
  model.zvmcs.zprimary_proc_controls = PROC_DEFAULT1;
  model.zvmcs.zexit_controls = EXIT_DEFAULT1 | (1U << 9);
  model.zvmcs.zentry_controls = ENTRY_DEFAULT1 | (1U << 9);

  // Write guest code
  model.phys_mem.write_bytes(GUEST_CODE, guest_code_bytes, len);
}

// =========================================================================
// Test: VM entry and VM exit without VPID flush the TLB
// =========================================================================
TEST(vm_entry_exit_flush_tlb) {
  x86::Model model;
  init_vmx_model(model);
  // The guest maps linear 0x600000 to physical 0x400000.
  static constexpr u64 G_PML4 = 0x209000, G_PDPT = 0x20A000, G_PD = 0x20B000;
  model.phys_mem.write64(G_PML4, G_PDPT | 0x03);
  model.phys_mem.write64(G_PDPT, G_PD | 0x03);
  for (u64 j = 0; j < 4; j++)
    model.phys_mem.write64(G_PD + j * 8, (j << 21) | 0x83);
  model.phys_mem.write64(G_PD + 3 * 8, 0x400000 | 0x83);
  model.phys_mem.write64(0x600010, 0x1111);
  model.phys_mem.write64(0x400010, 0x2222);

  u8 guest_code[] = { 0x48, 0x8B, 0x1C, 0x25, 0x10, 0x00, 0x60, 0x00,  // mov rbx, [0x600010]
                      0x0F, 0xA2 };                                    // cpuid
  setup_guest_vmcs(model, guest_code, sizeof(guest_code));
  model.zvmcs.zguest_cr3 = G_PML4;
  // The host reads the address before VMLAUNCH and after the exit.
  u8 code[] = { 0x48, 0x8B, 0x0C, 0x25, 0x10, 0x00, 0x60, 0x00,  // mov rcx, [0x600010]
                0x0F, 0x01, 0xC2,                                  // vmlaunch
                0xF4 };
  model.zvmcs.zhost_rip = CODE_ADDR + 11;
  model.zsystem_state = x86::zSysRunning;
  run_code(model, CODE_ADDR, code, sizeof(code));
  ASSERT_EQ(model.zvmcs.zexit_reason, 0x0AU);
  ASSERT_EQ(model.zGPR.data[1], 0x1111UL);
  ASSERT_EQ(model.zGPR.data[3], 0x2222UL);
  model.zsystem_state = x86::zSysRunning;
  u8 after[] = { 0x48, 0x8B, 0x0C, 0x25, 0x10, 0x00, 0x60, 0x00, 0xF4 };
  run_code(model, CODE_ADDR, after, sizeof(after));
  ASSERT_EQ(model.zGPR.data[1], 0x1111UL);
  model.model_fini();
}

// =========================================================================
// Test: RDMSR 0x480 returns VMX_BASIC value
// =========================================================================
TEST(msr_vmx_basic) {
  x86::Model model;
  init_vmx_model(model);

  // RDMSR with ECX = 0x480
  model.zGPR.data[1] = 0x480;  // RCX
  u8 code[] = {
    0x0F, 0x32,  // RDMSR
    0xF4,
  };
  int result = run_code(model, CODE_ADDR, code, sizeof(code));
  ASSERT_EQ(result, RUN_HALTED);
  // VMX_BASIC = 0x0098040000000001 (rev=1, size=1024, WB, TRUE controls)
  u64 msr_val = (model.zGPR.data[2] << 32) | (model.zGPR.data[0] & 0xFFFFFFFF);
  ASSERT_EQ(msr_val, 0x0098040000000001UL);

  model.model_fini();
}

// =========================================================================
// Test: VMXON fails (#GP) when IA32_FEATURE_CONTROL lock bit not set
// =========================================================================
TEST(vmxon_feature_control_locked) {
  x86::Model model;
  init_vmx_model(model);
  model.zia32_feature_control = 0x0;  // Clear lock bit

  model.phys_mem.write64(DATA_ADDR, VMXON_REGION);
  u8 code[] = {
    0xF3, 0x0F, 0xC7, 0x34, 0x25,
    (u8)(DATA_ADDR), (u8)(DATA_ADDR >> 8),
    (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24),
    0xF4,
  };
  int result = run_code(model, CODE_ADDR, code, sizeof(code));
  ASSERT_EQ(result, RUN_FAULTED);
  ASSERT_EQ(model.zfault_vector, 13L);  // #GP

  model.model_fini();
}

// =========================================================================
// Test: VMXON fails (#GP) when CR0 misses NE (bit 5)
// =========================================================================
TEST(vmxon_cr0_fixed_bits) {
  x86::Model model;
  init_vmx_model(model);
  model.zCR0 &= ~(1UL << 5);  // Clear NE

  model.phys_mem.write64(DATA_ADDR, VMXON_REGION);
  u8 code[] = {
    0xF3, 0x0F, 0xC7, 0x34, 0x25,
    (u8)(DATA_ADDR), (u8)(DATA_ADDR >> 8),
    (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24),
    0xF4,
  };
  int result = run_code(model, CODE_ADDR, code, sizeof(code));
  ASSERT_EQ(result, RUN_FAULTED);
  ASSERT_EQ(model.zfault_vector, 13L);  // #GP

  model.model_fini();
}

// SDM Vol. 3C §§28.1.3, 28.3 and Table 30-3. The real TS bit
// starts set. A host-owned bit can match the requested value in
// the read shadow without matching it in CR0.
TEST(machine_status_exits) {
  struct Case {
    u8 mask, shadow;
    u16 value;
    bool exiting;
    u8 low;
  };
  const Case lmsw[] = {
    {0, 0, 0, false, 1},            // PE stays set
    {8, 0, 2, false, 11},           // TS preserved, MP set
    {1, 1, 0, false, 1},            // PE clear request ignored
    {1, 0, 0x5a01, true, 9},        // setting host-owned PE
    {8, 0, 0x5a08, true, 9},        // setting host-owned TS
    {4, 4, 0x5a00, true, 9},        // clearing host-owned EM
  };
  const u8 launch[] = {0x0f,1,0xc2, 0xf4};
  for (const auto &c : lmsw) for (bool mem : {false, true}) {
    x86::Model model;
    init_vmx_model(model);
    const u8 guest[] = {0x0f,1,u8(mem ? 0x37 : 0xf0), 0x0f,0xa2};
    setup_guest_vmcs(model, guest, sizeof(guest));
    auto &vmcs = model.zvmcs;
    vmcs.zguest_cr0 |= 8;
    vmcs.zcr0_guest_host_mask = c.mask;
    vmcs.zcr0_read_shadow = c.shadow;
    model.zGPR.data[0] = c.value;
    model.zGPR.data[7] = DATA_ADDR;
    model.phys_mem.write16(DATA_ADDR, c.value);
    ASSERT_EQ(run_code(model, CODE_ADDR, launch, sizeof(launch)), RUN_HALTED);
    ASSERT_EQ(vmcs.zexit_reason, c.exiting ? 28U : 10U);
    ASSERT_EQ(vmcs.zguest_rip, GUEST_CODE + (c.exiting ? 0 : 3));
    ASSERT_EQ(vmcs.zguest_cr0 & 15, c.low);
    if (c.exiting) {
      ASSERT_EQ(vmcs.zexit_instr_length, 3U);
      ASSERT_EQ(vmcs.zexit_qualification, (u64(c.value) << 16) | (mem ? 0x70 : 0x30));
      if (mem) ASSERT_EQ(vmcs.zguest_linear_address, DATA_ADDR);
    }
    model.model_fini();
  }
  {
    // An invalid source address faults before an operand-based exit.
    x86::Model model;
    init_vmx_model(model);
    const u8 guest[] = {0x0f,1,0x37, 0x0f,0xa2};
    setup_guest_vmcs(model, guest, sizeof(guest));
    model.zvmcs.zcr0_guest_host_mask = 15;
    model.zGPR.data[7] = 0x0100000000000000;
    ASSERT_EQ(run_code(model, CODE_ADDR, launch, sizeof(launch)), RUN_FAULTED);
    ASSERT_EQ(model.zfault_vector, 13L);
    ASSERT_EQ(model.zRIP, GUEST_CODE);
    model.model_fini();
  }
}

TEST(clts_exits) {
  const u8 launch[] = {0x0f,1,0xc2, 0xf4};
  for (bool masked : {false, true}) for (bool shadow : {false, true}) {
    x86::Model model;
    init_vmx_model(model);
    const u8 guest[] = {0x0f,6, 0x0f,0xa2}; // CLTS, CPUID
    setup_guest_vmcs(model, guest, sizeof(guest));
    auto &vmcs = model.zvmcs;
    vmcs.zguest_cr0 |= 8;
    vmcs.zcr0_guest_host_mask = masked ? 8 : 0;
    vmcs.zcr0_read_shadow = shadow ? 8 : 0;
    bool exiting = masked && shadow;
    ASSERT_EQ(run_code(model, CODE_ADDR, launch, sizeof(launch)), RUN_HALTED);
    ASSERT_EQ(vmcs.zexit_reason, exiting ? 28U : 10U);
    ASSERT_EQ(vmcs.zguest_rip, GUEST_CODE + (exiting ? 0 : 2));
    ASSERT_EQ(vmcs.zguest_cr0 & 8, masked ? 8U : 0U);
    if (exiting) {
      ASSERT_EQ(vmcs.zexit_instr_length, 2U);
      ASSERT_EQ(vmcs.zexit_qualification, 0x20U);
    }
    model.model_fini();
  }
}

// A MOV to CR0 or CR4 compares host-owned bits to the shadow.
// Both tests change an unmasked bit and retain a masked one.
TEST(mov_cr_shadow) {
  const u8 launch[] = {0x0f,1,0xc2, 0xf4};
  for (bool cr4 : {false, true}) for (bool exiting : {false, true}) {
    x86::Model model;
    init_vmx_model(model);
    const u8 guest[] = {0x41,0x0f,0x22,u8(cr4 ? 0xe1 : 0xc1), 0x0f,0xa2}; // MOV CRn,R9
    setup_guest_vmcs(model, guest, sizeof(guest));
    auto &vmcs = model.zvmcs;
    const u64 original = cr4 ? vmcs.zguest_cr4 : vmcs.zguest_cr0;
    // A guest sees a reserved high bit and cannot see VMXE or NE.
    const u64 mask = (1ULL << 63) | (cr4 ? 0x2000 : 0x20);
    const u64 shadow = 1ULL << 63;
    (cr4 ? vmcs.zcr4_guest_host_mask : vmcs.zcr0_guest_host_mask) = mask;
    (cr4 ? vmcs.zcr4_read_shadow : vmcs.zcr0_read_shadow) = shadow;
    const u64 change = cr4 ? 8 : 2;
    model.zGPR.data[9] = (original | change) ^ (exiting ? 0 : mask);
    ASSERT_EQ(run_code(model, CODE_ADDR, launch, sizeof(launch)), RUN_HALTED);
    ASSERT_EQ(vmcs.zexit_reason, exiting ? 28U : 10U);
    ASSERT_EQ(vmcs.zguest_rip, GUEST_CODE + (exiting ? 0 : 4));
    ASSERT_EQ(cr4 ? vmcs.zguest_cr4 : vmcs.zguest_cr0, original | (exiting ? 0 : change));
    if (exiting) {
      ASSERT_EQ(vmcs.zexit_instr_length, 4U);
      ASSERT_EQ(vmcs.zexit_qualification, cr4 ? 0x904U : 0x900U);
    }
    model.model_fini();
  }
  // Attempts to clear unmasked VMXE or NE must fault.
  for (bool cr4 : {false, true}) {
    x86::Model model;
    init_vmx_model(model);
    const u8 guest[] = {0x0f,0x22,u8(cr4 ? 0xe0 : 0xc0), 0x0f,0xa2};
    setup_guest_vmcs(model, guest, sizeof(guest));
    model.zGPR.data[0] = cr4 ? model.zvmcs.zguest_cr4 & ~0x2000ULL
                             : model.zvmcs.zguest_cr0 & ~0x20ULL;
    ASSERT_EQ(run_code(model, CODE_ADDR, launch, sizeof(launch)), RUN_FAULTED);
    ASSERT_EQ(model.zfault_vector, 13L);
    ASSERT_EQ(model.zRIP, GUEST_CODE);
    model.model_fini();
  }
}

// CR3-load and CR3-store exiting are independent. A taken exit
// identifies the general register and precedes a register write.
TEST(mov_cr3_exits) {
  const u8 launch[] = {0x0f,1,0xc2, 0xf4};
  for (bool read : {true, false}) for (bool exiting : {true, false}) {
    x86::Model model;
    init_vmx_model(model);
    const u8 guest[] = {0x41,0x0f,u8(read ? 0x20 : 0x22),0xda, 0x0f,0xa2}; // R10, CR3
    setup_guest_vmcs(model, guest, sizeof(guest));
    auto &vmcs = model.zvmcs;
    vmcs.zprimary_proc_controls = PROC_DEFAULT1 | (1U << (read == exiting ? 16 : 15));
    const u64 original = vmcs.zguest_cr3;
    // A successful CR3 load must still map the following CPUID.
    const u64 other = 0x4000;
    model.phys_mem.write64(other, model.phys_mem.read64(original));
    model.zGPR.data[10] = other;
    ASSERT_EQ(run_code(model, CODE_ADDR, launch, sizeof(launch)), RUN_HALTED);
    ASSERT_EQ(vmcs.zexit_reason, exiting ? 28U : 10U);
    ASSERT_EQ(vmcs.zguest_rip, GUEST_CODE + (exiting ? 0 : 4));
    ASSERT_EQ(vmcs.zguest_cr3, read || exiting ? original : other);
    ASSERT_EQ(model.zGPR.data[10], read && !exiting ? original : other);
    if (exiting) {
      ASSERT_EQ(vmcs.zexit_instr_length, 4U);
      ASSERT_EQ(vmcs.zexit_qualification, read ? 0xa13U : 0xa03U);
    }
    model.model_fini();
  }
}

// The VMCS owns only the masked bits of a guest read. Exercise
// every SMSW width, including a bit that CR0 itself cannot hold.
TEST(smsw_read_shadow) {
  x86::Model model;
  init_vmx_model(model);
  model.zvendor = x86::zVendor_Intel;
  const u8 guest[] = {
    0x66,0x0f,1,0xe0, // smsw ax
    0x0f,1,0xe3,      // smsw ebx
    0x48,0x0f,1,0xe1, // smsw rcx
    0x48,0x0f,1,0x27, // smsw word [rdi]
    0x0f,0xa2,         // cpuid
  };
  setup_guest_vmcs(model, guest, sizeof(guest));
  const u64 mask = 0x800000008004000a;
  const u64 shadow = 0xaaaaaaaa0007ff02;
  const u64 cr0 = model.zvmcs.zguest_cr0;
  const u64 visible = (cr0 & ~mask) | (shadow & mask);
  model.zvmcs.zcr0_guest_host_mask = mask;
  model.zvmcs.zcr0_read_shadow = shadow;
  model.zGPR.data[0] = model.zGPR.data[3] = ~0ULL;
  model.zGPR.data[7] = DATA_ADDR;
  model.phys_mem.write64(DATA_ADDR, ~0ULL);
  const u8 launch[] = {0x0f,0x01,0xc2, 0xf4};
  ASSERT_EQ(run_code(model, CODE_ADDR, launch, sizeof(launch)), RUN_HALTED);
  ASSERT_EQ(model.zvmcs.zexit_reason, 10U);
  ASSERT_EQ(model.zvmcs.zguest_rip, GUEST_CODE + sizeof(guest) - 2);
  ASSERT_EQ(model.zvmcs.zguest_cr0, cr0);
  ASSERT_EQ(model.zGPR.data[0], visible | ~0xffffULL);
  ASSERT_EQ(model.zGPR.data[3], u32(visible));
  ASSERT_EQ(model.zGPR.data[1], visible);
  ASSERT_EQ(model.phys_mem.read64(DATA_ADDR), visible | ~0xffffULL);
  model.model_fini();
}

// In compatibility mode the read shadow still supplies the low
// word of SMSW r32. The SDM leaves bits 31:16 undefined.
TEST(smsw_compat_shadow) {
  x86::Model model;
  init_vmx_model(model);
  model.zvendor = x86::zVendor_Intel;
  const u8 guest[] = {
    0x66,0x0f,1,0xe0, // smsw ax
    0x0f,1,0xe3,      // smsw ebx
    0x0f,0xa2,        // cpuid
  };
  setup_guest_vmcs(model, guest, sizeof(guest));
  model.zvmcs.zguest_cs_access = 0xc09b;
  model.zvmcs.zcr0_guest_host_mask = 0x8000000a;
  model.zvmcs.zcr0_read_shadow = 2;
  const u16 visible = (model.zvmcs.zguest_cr0 & ~0xaULL) | 2;
  model.zGPR.data[0] = model.zGPR.data[3] = ~0ULL;
  const u8 launch[] = {0x0f,0x01,0xc2, 0xf4};
  ASSERT_EQ(run_code(model, CODE_ADDR, launch, sizeof(launch)), RUN_HALTED);
  ASSERT_EQ(model.zvmcs.zexit_reason, 10U);
  ASSERT_EQ(model.zvmcs.zguest_rip, GUEST_CODE + sizeof(guest) - 2);
  ASSERT_EQ(u32(model.zGPR.data[0]), visible | 0xffff0000U);
  ASSERT_EQ(u16(model.zGPR.data[3]), visible);
  model.model_fini();
}

// REX.B leaves F3 90 intercepted as PAUSE on the Intel model.
// F2 instead exchanges the registers. CPUID then forces a VM exit.
TEST(pause_exiting) {
  for (bool exiting : {false, true}) {
    for (unsigned form = 0; form < 3; form++) {
      x86::Model model;
      init_vmx_model(model);
      model.zvendor = x86::zVendor_Intel;
      const u8 plain[] = {0xf3,0x90, 0x0f,0xa2};
      const u8 rex[] = {u8(form == 1 ? 0xf3 : 0xf2),0x49,0x90, 0x0f,0xa2};
      setup_guest_vmcs(model, form ? rex : plain, form ? sizeof(rex) : sizeof(plain));
      model.zvmcs.zprimary_proc_controls = PROC_DEFAULT1 | (u32(exiting) << 30);
      model.zGPR.data[0] = 1;
      model.zGPR.data[8] = 2;
      const u8 launch[] = {0x0f,0x01,0xc2, 0xf4};
      ASSERT_EQ(run_code(model, CODE_ADDR, launch, sizeof(launch)), RUN_HALTED);
      bool xchg = form == 2;
      bool intercept = exiting && !xchg;
      ASSERT_EQ(model.zvmcs.zexit_reason, intercept ? 40U : 10U);
      ASSERT_EQ(model.zvmcs.zguest_rip, GUEST_CODE + (intercept ? 0 : form ? 3 : 2));
      ASSERT_EQ(model.zvmcs.zexit_instr_length, intercept && form ? 3U : 2U);
      ASSERT_EQ(model.zGPR.data[0], xchg ? 2UL : 1UL);
      ASSERT_EQ(model.zGPR.data[8], xchg ? 1UL : 2UL);
      model.model_fini();
    }
  }
}

// With no performance counters an unintercepted read raises #GP.
// SDM Vol. 3C §§28.1.1 and 28.1.3. Check privilege before the
// intercept, and the counter index only if execution continues.
TEST(rdpmc_controls) {
  for (int mode = 0; mode < 4; mode++) {
    bool intercept = mode != 0, user = mode >= 2, pce = mode == 3;
    x86::Model model;
    init_vmx_model(model);
    const u8 guest[] = {0x0F,0x33};
    setup_guest_vmcs(model, guest, sizeof(guest));
    model.zvmcs.zprimary_proc_controls = PROC_DEFAULT1 | (u32(intercept) << 11);
    if (user) {
      model.zvmcs.zguest_cs_selector = 0x1B;
      model.zvmcs.zguest_ss_selector = 0x23;
      model.zvmcs.zguest_cs_access |= 0x60;
      model.zvmcs.zguest_ss_access |= 0x60;
      model.zvmcs.zguest_cr4 |= u64(pce) << 8;
      for (int p : {0x1000, 0x2000, 0x3008})
        model.phys_mem.write64(p, model.phys_mem.read64(p) | 4);
    }
    model.zGPR.data[1] = 0x12345678;
    model.zGPR.data[0] = model.zGPR.data[2] = ~0ULL;
    const u8 launch[] = {0x0F,0x01,0xC2, 0xF4};
    int result = run_code(model, CODE_ADDR, launch, sizeof(launch));
    if (intercept && (!user || pce)) {
      ASSERT_EQ(result, RUN_HALTED);
      ASSERT_EQ(model.zvmcs.zexit_reason, 15U);
      ASSERT_EQ(model.zvmcs.zexit_instr_length, 2);
      ASSERT_EQ(model.zvmcs.zguest_rip, GUEST_CODE);
    } else {
      ASSERT_EQ(result, RUN_FAULTED);
      ASSERT_EQ(model.zfault_vector, 13);
      ASSERT_EQ(model.zRIP, GUEST_CODE);
    }
    ASSERT_EQ(model.zGPR.data[0], ~0ULL);
    ASSERT_EQ(model.zGPR.data[2], ~0ULL);
    model.model_fini();
  }
}

// SDM Vol. 3C pp. 28-12–13 and §29.2.1.1. This VMX profile
// disallows secondary control 26. The resulting #UD precedes
// reserved control bits and address faults, even with RDTSC exiting.
TEST(waitpkg_controls) {
  const u8 launch[] = {0x0F,0x01,0xC2, 0xF4};
  for (u8 prefix : {0x66, 0xF2, 0xF3}) {
    for (unsigned flags = 0; flags < 4; flags++) {
      bool active = flags & 1, invalid = flags & 2;
      x86::Model m;
      init_vmx_model(m);
      const u8 guest[] = {prefix,0x0F,0xAE,0xF3, 0x0F,0xA2}; // ebx or rbx, then cpuid
      setup_guest_vmcs(m, guest, sizeof(guest));
      m.zsystem_state = x86::zSysRunning;
      m.zvmcs.zprimary_proc_controls = PROC_DEFAULT1 | (u32(active) << 31) | (1U << 12);
      m.zvmcs.zsecondary_proc_controls = active ? 0 : 1U << 26;
      u64 valid = prefix == 0xF3 ? DATA_ADDR : 0;
      m.zGPR.data[3] = invalid ? (1ULL << 63) | 2 : valid;
      ASSERT_EQ(run_code(m, CODE_ADDR, launch, sizeof(launch)), RUN_FAULTED);
      ASSERT_EQ(m.zfault_vector, 6);
      ASSERT_EQ(m.zRIP, GUEST_CODE);
      ASSERT_EQ(m.zumonitor_armed, false);
      m.model_fini();
    }
  }

  // The VMX capability MSR and VM-entry validation must agree.
  for (unsigned bit : {26, 31}) {
    x86::Model m;
    init_vmx_model(m);
    const u8 guest[] = {0x0F,0xA2};
    setup_guest_vmcs(m, guest, sizeof(guest));
    m.zsystem_state = x86::zSysRunning;
    const u8 read[] = {0x0F,0x32}; // rdmsr
    m.zGPR.data[1] = 0x48B;
    ASSERT_EQ(run_code(m, CODE_ADDR, read, sizeof(read), 1), RUN_OK);
    ASSERT_EQ((m.zGPR.data[2] >> bit) & 1, 0);
    m.zvmcs.zprimary_proc_controls = PROC_DEFAULT1 | 1U << 31;
    m.zvmcs.zsecondary_proc_controls = 1U << bit;
    ASSERT_EQ(run_code(m, CODE_ADDR, launch, sizeof(launch)), RUN_HALTED);
    ASSERT_EQ(m.zvmcs.zvm_instruction_error, 7);
    ASSERT_EQ(m.zZF, 1);
    ASSERT_EQ(m.zin_vmx_non_root, false);
    m.model_fini();
  }
}

// The secondary enable applies to both instructions. Only RDTSCP
// can exit on the primary RDTSC-exiting control. CPUID after the
// instruction distinguishes normal execution from an immediate exit.
TEST(rdtscp_controls) {
  for (unsigned flags = 0; flags < 16; flags++) {
    bool active = flags & 1, enabled = flags & 2, exiting = flags & 4, rdpid = flags & 8;
    x86::Model model;
    init_vmx_model(model);
    const u8 rdtscp_guest[] = {0x0F,0x01,0xF9, 0x0F,0xA2};
    const u8 rdpid_guest[] = {0xF3,0x0F,0xC7,0xF9, 0x0F,0xA2}; // rdpid rcx
    setup_guest_vmcs(model, rdpid ? rdpid_guest : rdtscp_guest,
                     rdpid ? sizeof(rdpid_guest) : sizeof(rdtscp_guest));
    model.zvmcs.zprimary_proc_controls = PROC_DEFAULT1 | (u32(active) << 31) | (u32(exiting) << 12);
    model.zvmcs.zsecondary_proc_controls = u32(enabled) << 3;
    model.zGPR.data[1] = ~0ULL;
    model.zmsr_write(0xC0000103, 0x89ABCDEF);
    const u8 launch[] = {0x0F,0x01,0xC2, 0xF4};
    int result = run_code(model, CODE_ADDR, launch, sizeof(launch));
    if (!active || !enabled) {
      ASSERT_EQ(result, RUN_FAULTED);
      ASSERT_EQ(model.zfault_vector, 6);
      ASSERT_EQ(model.zRIP, GUEST_CODE);
      ASSERT_EQ(model.zGPR.data[1], ~0ULL);
    } else {
      ASSERT_EQ(result, RUN_HALTED);
      bool intercept = exiting && !rdpid;
      ASSERT_EQ(model.zvmcs.zexit_reason, intercept ? 51U : 10U);
      ASSERT_EQ(model.zvmcs.zguest_rip, GUEST_CODE + (intercept ? 0 : rdpid ? 4 : 3));
      ASSERT_EQ(model.zGPR.data[1], intercept ? ~0ULL : 0x89ABCDEF);
    }
    model.model_fini();
  }
}

// =========================================================================
// Test: Guest HLT with proc_controls[7]=1 causes VM exit with reason 0xC
// =========================================================================
TEST(hlt_exit) {
  x86::Model model;
  init_vmx_model(model);

  u8 guest_code[] = { 0xF4 };  // HLT
  setup_guest_vmcs(model, guest_code, sizeof(guest_code));
  model.zvmcs.zprimary_proc_controls = PROC_DEFAULT1 | (1U << 7);  // HLT exiting

  u8 launch_code[] = {
    0x0F, 0x01, 0xC2,  // VMLAUNCH
    0xF4,              // HLT (host resumes here)
  };
  int result = run_code(model, CODE_ADDR, launch_code, sizeof(launch_code));
  ASSERT_EQ(result, RUN_HALTED);
  ASSERT_TRUE(model.zin_vmx_root);
  ASSERT_TRUE(!model.zin_vmx_non_root);
  ASSERT_EQ(model.zvmcs.zexit_reason, 0x0CU);  // VMEXIT_HLT

  model.model_fini();
}

// SDM Vol. 3C §§28.1–28.3, pp. 30-5–6 and Table 30-9.
TEST(invalidation_exits) {
  const u8 launch[] = {0x0F,0x01,0xC2, 0xF4}; // VMLAUNCH, HLT on VM exit
  constexpr u32 secondary = 1U << 31, intercept = 1U << 9, invpcid = 1U << 12;
  for (int variant = 0; variant < 9; variant++) {
    x86::Model model;
    init_vmx_model(model);
    const u8 guest[] = {0x66,0x0F,0x38,0x82,0x07, 0x0F,0xA2}; // INVPCID, CPUID
    setup_guest_vmcs(model, guest, sizeof(guest));
    auto &vmcs = model.zvmcs;
    vmcs.zprimary_proc_controls = PROC_DEFAULT1 | ((variant == 0 ? 0 : secondary) | (variant == 2 ? 0 : intercept));
    vmcs.zsecondary_proc_controls = variant == 1 ? 0 : invpcid;
    model.zGPR.data[0] = 2;
    model.zGPR.data[7] = DATA_ADDR + 0x100;
    model.phys_mem.write64(DATA_ADDR + 0x100, 0);
    model.phys_mem.write64(DATA_ADDR + 0x108, 0);

    u32 reason = 58, length = 0, info = 0;
    u64 qual = 0;
    if (variant == 2) {
      // Enabled without interception, normal execution reaches CPUID.
      reason = 10;
      length = 2;
    } else if (variant == 3) {
      // INVPCID r9,fs:[r12+r13*4-8]. A VM exit precedes checking
      // the type register or reading the invalid descriptor address.
      const u8 sib[] = {0x64,0x66,0x47,0x0F,0x38,0x82,0x4C,0xAC,0xF8};
      model.phys_mem.write_bytes(GUEST_CODE, sib, sizeof(sib));
      model.zGPR.data[9] = 4;
      model.zGPR.data[12] = 0x0200000000000000;
      length = sizeof(sib);
      qual = u64(-8);
      info = (9U << 28) | (12U << 23) | (13U << 18) | (4U << 15) | (2U << 7) | 2;
    } else if (variant == 4) {
      // RIP-relative INVPCID rcx,[rip-32] has no base or index.
      const u8 rel[] = {0x66,0x0F,0x38,0x82,0x0D,0xE0,0xFF,0xFF,0xFF};
      model.phys_mem.write_bytes(GUEST_CODE, rel, sizeof(rel));
      length = sizeof(rel);
      qual = GUEST_CODE + length - 32;
      info = (1U << 28) | (1U << 27) | (1U << 22) | (3U << 15) | (2U << 7);
    } else if (variant == 5) {
      // Compatibility mode, INVPCID ecx,[bp+di+7] with 16-bit addresses.
      vmcs.zguest_cs_access = 0xC09B;
      const u8 narrow[] = {0x67,0x66,0x0F,0x38,0x82,0x4B,7};
      model.phys_mem.write_bytes(GUEST_CODE, narrow, sizeof(narrow));
      length = sizeof(narrow);
      qual = 7;
      info = (1U << 28) | (5U << 23) | (7U << 18) | (2U << 15);
    } else if (variant == 6) {
      const u8 invd[] = {0x0F,0x08};
      model.phys_mem.write_bytes(GUEST_CODE, invd, sizeof(invd));
      vmcs.zprimary_proc_controls = PROC_DEFAULT1;
      length = sizeof(invd);
      reason = 13;
    } else if (variant == 7 || variant == 8) {
      // INVLPG reports the linear address, even for a noncanonical
      // operand. With 67h the address truncates before segment addition.
      const u8 invlpg[] = {0x67,0x0F,0x01,0x3F};
      unsigned skip = variant == 7;
      model.phys_mem.write_bytes(GUEST_CODE, invlpg + skip, sizeof(invlpg) - skip);
      model.zGPR.data[7] = 0x0000800000001234;
      length = sizeof(invlpg) - skip;
      qual = skip ? model.zGPR.data[7] : 0x1234;
      reason = 14;
    }

    int result = run_code(model, CODE_ADDR, launch, sizeof(launch));
    if (variant < 2) {
      ASSERT_EQ(result, RUN_FAULTED);
      ASSERT_EQ(model.zfault_vector, 6);
      ASSERT_EQ(model.zRIP, GUEST_CODE);
    } else {
      ASSERT_EQ(result, RUN_HALTED);
      ASSERT_EQ(vmcs.zexit_reason, reason);
      ASSERT_EQ(vmcs.zguest_rip, GUEST_CODE + (variant == 2 ? 5 : 0));
      ASSERT_EQ(vmcs.zexit_instr_length, length);
      // SDM §30.2.1 leaves bits above the address size undefined.
      if (variant == 5) ASSERT_EQ(u16(vmcs.zexit_qualification), qual);
      else if (reason == 58 || reason == 14) ASSERT_EQ(vmcs.zexit_qualification, qual);
      if (reason == 58) {
        // Ignore only Table 30-9's undefined fields.
        u32 defined = 0xFFFF8783;
        if (variant == 4) defined &= ~((15U << 23) | (15U << 18) | 3);
        ASSERT_EQ(vmcs.zexit_instr_info & defined, info);
      }
    }
    model.model_fini();
  }
}

// =========================================================================
// Test: SDM Vol. 3C Table 30-5, I/O exit qualification and length
// =========================================================================
TEST(io_exit) {
  struct Case {
    u8 code[4];
    unsigned len;
    u16 port;
    unsigned qual;
    bool bitmap;
  };
  const Case cases[] = {
    {{0xE4, 0x71}, 2, 0x71, 0x48, false},       // in al,0x71
    {{0x66, 0xE7, 0xFF}, 3, 0xFF, 0x41, false}, // out 0xff,ax
    {{0x48, 0xED}, 2, 0x3F8, 0x0B, false},      // in eax,dx
    {{0xEE}, 1, 0x3F8, 0x00, false},            // out dx,al
    {{0x6C}, 1, 0x3F8, 0x18, false},            // insb
    {{0xF3, 0x66, 0x6D}, 3, 0x3F8, 0x39, false}, // rep insw
    {{0xF3, 0x6F}, 2, 0x3F8, 0x33, false},      // rep outsd
    {{0x6E}, 1, 0x3F8, 0x10, false},            // outsb
    // With clear bitmaps an access wrapping past port FFFFh still
    // exits (SDM Vol. 3C §28.1.3).
    {{0x66, 0xED}, 2, 0xFFFF, 0x09, true},      // in ax,dx
    {{0x6F}, 1, 0xFFFD, 0x13, true},            // outsd
  };
  for (const Case &t : cases) {
    x86::Model model;
    init_vmx_model(model);
    setup_guest_vmcs(model, t.code, t.len);
    model.zvmcs.zprimary_proc_controls = PROC_DEFAULT1 | (1U << (t.bitmap ? 25 : 24));
    model.zvmcs.zio_bitmap_a = 0x203000;
    model.zvmcs.zio_bitmap_b = 0x204000;
    model.zGPR.data[1] = 3;
    model.zGPR.data[2] = t.port;
    // An I/O exit has priority over a string operand fault.
    model.zGPR.data[6] = model.zGPR.data[7] = 0x0100000000000000;
    const u8 launch[] = {0x0F, 0x01, 0xC2, 0xF4};
    ASSERT_EQ(run_code(model, CODE_ADDR, launch, sizeof(launch)), RUN_HALTED);
    ASSERT_TRUE(model.zin_vmx_root);
    ASSERT_EQ(model.zvmcs.zexit_reason, 0x1EU);
    ASSERT_EQ(model.zvmcs.zexit_qualification, (u64(t.port) << 16) | t.qual);
    ASSERT_EQ(model.zvmcs.zexit_instr_length, t.len);
    ASSERT_EQ(model.zvmcs.zguest_rip, GUEST_CODE);
    ASSERT_EQ(model.zGPR.data[1], 3UL);
    model.model_fini();
  }
}

// TSS I/O permission failures precede VM exits (SDM Vol. 3C §28.1.1).
TEST(io_exit_permission) {
  for (u8 opcode : {0xEC, 0xED, 0x6C, 0x6D, 0xEE, 0xEF, 0x6E, 0x6F}) {
    x86::Model model;
    init_vmx_model(model);
    model.zin_vmx_non_root = true;
    model.zvmcs.zprimary_proc_controls = PROC_DEFAULT1 | 1U << 24;
    model.zcur_cpl = 3;
    model.zIOPL = 0;
    model.zTR_limit = 0x67;
    model.zTR_base = DATA_ADDR;
    model.phys_mem.write16(DATA_ADDR + 102, 0x68);
    // Allow a ring-3 fetch. The TSS is read as supervisor data.
    model.phys_mem.write64(0x1000, 0x2007);
    model.phys_mem.write64(0x2000, 0x3007);
    model.phys_mem.write64(0x3000, 0x87);
    model.zGPR.data[2] = 0x80;
    ASSERT_EQ(run_code(model, CODE_ADDR, &opcode, 1), RUN_FAULTED);
    ASSERT_EQ(model.zfault_vector, 13);
    ASSERT_EQ(model.zfault_error_code, 0);
    ASSERT_TRUE(model.zin_vmx_non_root);
    model.model_fini();
  }
}

// =========================================================================
// Test: VMLAUNCH then VMRESUME works correctly
// =========================================================================
TEST(vmresume) {
  x86::Model model;
  init_vmx_model(model);

  // First: launch with CPUID to get an exit
  u8 guest_cpuid[] = { 0x0F, 0xA2 };  // CPUID
  setup_guest_vmcs(model, guest_cpuid, sizeof(guest_cpuid));

  u8 launch_code[] = {
    0x0F, 0x01, 0xC2,  // VMLAUNCH
    0xF4,
  };
  int result = run_code(model, CODE_ADDR, launch_code, sizeof(launch_code));
  ASSERT_EQ(result, RUN_HALTED);
  ASSERT_TRUE(model.zin_vmx_root);
  ASSERT_EQ(model.zvmcs.zexit_reason, 0x0AU);  // CPUID exit

  // Now: VMRESUME — guest executes CPUID again (set guest RIP back)
  model.zvmcs.zguest_rip = GUEST_CODE;

  u8 resume_code[] = {
    0x0F, 0x01, 0xC3,  // VMRESUME
    0xF4,
  };
  result = run_code(model, CODE_ADDR, resume_code, sizeof(resume_code));
  ASSERT_EQ(result, RUN_HALTED);
  ASSERT_TRUE(model.zin_vmx_root);
  ASSERT_EQ(model.zvmcs.zexit_reason, 0x0AU);  // CPUID exit again

  model.model_fini();
}

static constexpr u64 MSR_BITMAP_ADDR = 0x204000;  // 4KB aligned

// Offset all three ways to read the TSC. Leave TSC_AUX unchanged
// and keep the non-guest clock independent of the VMCS.
TEST(tsc_offset) {
  for (bool offset : {false, true}) for (int op = 0; op < 4; op++) {
    x86::Model model;
    init_vmx_model(model);
    const u8 rdmsr[] = {0x0F,0x32};
    const u8 rdtsc[] = {0x0F,0x31};
    const u8 rdtscp[] = {0x0F,0x01,0xF9};
    setup_guest_vmcs(model, op == 0 ? rdtsc : op == 1 ? rdtscp : rdmsr, op == 1 ? 3 : 2);
    model.zsystem_mode = model.za20_enabled = true;
    model.tsc = 0xFFFFFFFFFEDCBA98;
    model.zvmcs.ztsc_offset = 0x123456789;
    model.zvmcs.zprimary_proc_controls = PROC_DEFAULT1 | (1U << 31) | (1U << 28) | (u32(offset) << 3);
    model.zvmcs.zsecondary_proc_controls = 1U << 3;
    memset(model.phys_mem.ram_ptr() + MSR_BITMAP_ADDR, 0, 4096);
    model.zvmcs.zmsr_bitmap = MSR_BITMAP_ADDR;
    model.zGPR.data[0] = model.zGPR.data[2] = ~0ULL;
    model.zGPR.data[1] = op == 3 ? 0xC0000103 : 0x10;
    model.zmsr_write(0xC0000103, 0x89ABCDEF);
    const u8 launch[] = {0x0F,0x01,0xC2};
    ASSERT_EQ(run_code(model, CODE_ADDR, launch, sizeof(launch), 2), RUN_OK);
    ASSERT_EQ(model.zRIP, GUEST_CODE + (op == 1 ? 3 : 2));
    const u64 tsc = model.tsc + (offset ? 0x123456789 : 0);
    const u64 expected = op == 3 ? 0x89ABCDEF : tsc;
    ASSERT_EQ(model.zGPR.data[0], u32(expected));
    ASSERT_EQ(model.zGPR.data[2], expected >> 32);
    if (op == 1) ASSERT_EQ(model.zGPR.data[1], 0x89ABCDEF);
    ASSERT_EQ(model.z__rdtsc(UNIT), model.tsc);
    model.model_fini();
  }
}

// =========================================================================
// Test: MSR bitmap — RDMSR with bit=1 exits, bit=0 doesn't
// =========================================================================
TEST(msr_bitmap) {
  x86::Model model;
  init_vmx_model(model);

  // Set up MSR bitmap: bit for MSR 0x10 (RDMSR, low range) = 1
  // MSR 0x10 is byte 2, bit 0 (0x10 / 8 = 2, 0x10 % 8 = 0)
  memset(model.phys_mem.ram_ptr() + MSR_BITMAP_ADDR, 0, 4096);
  model.phys_mem.write8(MSR_BITMAP_ADDR + 2, 0x01);  // Set bit for MSR 0x10

  // Guest code: MOV ECX, 0x10; RDMSR
  u8 guest_code[] = {
    0xB9, 0x10, 0x00, 0x00, 0x00,  // MOV ECX, 0x10
    0x0F, 0x32,                      // RDMSR
  };
  setup_guest_vmcs(model, guest_code, sizeof(guest_code));
  model.zvmcs.zprimary_proc_controls = PROC_DEFAULT1 | (1U << 28);  // Use MSR bitmaps
  model.zvmcs.zmsr_bitmap = MSR_BITMAP_ADDR;

  u8 launch_code[] = {
    0x0F, 0x01, 0xC2,
    0xF4,
  };
  int result = run_code(model, CODE_ADDR, launch_code, sizeof(launch_code));
  ASSERT_EQ(result, RUN_HALTED);
  ASSERT_TRUE(model.zin_vmx_root);
  ASSERT_EQ(model.zvmcs.zexit_reason, 0x1FU);  // VMEXIT_RDMSR

  model.model_fini();
}

// WRMSR uses the last two quarters of the bitmap. A read intercept
// alone must allow the write. Address validation comes after VM exit.
TEST(wrmsr_bitmap) {
  for (u32 msr : {0x174u, 0xC0000081u, 0x1FFFu, 0xC0001FFFu, 0x2000u}) {
    for (int mode : {0, 1, 2}) {
      x86::Model m;
      init_vmx_model(m);
      const u8 code[] = {0x66,0x0F,0x30, 0x0F,0xA2}; // WRMSR then CPUID
      setup_guest_vmcs(m, code, sizeof(code));
      m.zvmcs.zprimary_proc_controls = PROC_DEFAULT1 | (mode ? 1U << 28 : 0);
      m.zvmcs.zmsr_bitmap = MSR_BITMAP_ADDR;
      auto *bitmap = m.phys_mem.ram_ptr() + MSR_BITMAP_ADDR;
      memset(bitmap, 0, 4096);
      u32 base = (mode == 2 ? 2048 : 0) + (msr >> 31 ? 1024 : 0);
      if (mode) bitmap[base + ((msr & 0x1fff) >> 3)] |= 1 << (msr & 7);
      m.zmsr_write(msr, 0xABCD);
      // VM entry loads IA32_SYSENTER_CS and VM exit saves it.
      m.zvmcs.zguest_sysenter_cs = 0xABCD;
      m.zGPR.data[0] = 0x1234;
      m.zGPR.data[1] = 0x1234567800000000 | msr;
      m.zGPR.data[2] = 0;
      const u8 launch[] = {0x0F,0x01,0xC2, 0xF4};
      int result = run_code(m, CODE_ADDR, launch, sizeof(launch));
      bool intercept = mode != 1 || msr == 0x2000;
      bool fault = !intercept && (msr == 0x1fff || msr == 0xc0001fff);
      if (fault) {
        ASSERT_EQ(result, RUN_FAULTED);
        ASSERT_EQ(m.zfault_vector, 13);
        ASSERT_EQ(m.zRIP, GUEST_CODE);
      } else {
        ASSERT_EQ(result, RUN_HALTED);
        ASSERT_EQ(m.zvmcs.zexit_reason, intercept ? 32 : 10);
        ASSERT_EQ(m.zvmcs.zexit_instr_length, intercept ? 3 : 2);
        ASSERT_EQ(m.zvmcs.zguest_rip, GUEST_CODE + (intercept ? 0 : 3));
      }
      u64 value = msr == 0x174 ? m.zvmcs.zguest_sysenter_cs : m.zmsr_read(msr);
      ASSERT_EQ(value, intercept || fault ? 0xABCD : 0x1234);
      m.model_fini();
    }
  }
}

// =========================================================================
// MOV to/from CR exits and the TPR shadow
// =========================================================================
static void launch_guest(x86::Model &model) {
  u8 launch_code[] = {
    0x0F, 0x01, 0xC2,  // VMLAUNCH
    0xF4,              // HLT (host resumes here)
  };
  run_code(model, CODE_ADDR, launch_code, sizeof(launch_code));
}

TEST(cr8_load_exit) {
  x86::Model model;
  init_vmx_model(model);
  u8 guest_code[] = { 0x44, 0x0F, 0x22, 0xC1 };  // MOV CR8, RCX
  setup_guest_vmcs(model, guest_code, sizeof(guest_code));
  model.zvmcs.zprimary_proc_controls = PROC_DEFAULT1 | (1U << 19);  // CR8-load exiting
  model.zGPR.data[1] = 5;
  launch_guest(model);
  ASSERT_TRUE(model.zin_vmx_root && !model.zin_vmx_non_root);
  ASSERT_EQ(model.zvmcs.zexit_reason, 0x1CU);
  ASSERT_EQ(model.zvmcs.zexit_qualification, 0x108UL);  // CR8, MOV to, RCX
  ASSERT_EQ(model.zvmcs.zexit_instr_length, 4U);
  ASSERT_EQ(model.zvmcs.zguest_rip, GUEST_CODE);
  ASSERT_EQ(model.zCR8, 0U);
  model.model_fini();
}

TEST(cr8_store_exit) {
  x86::Model model;
  init_vmx_model(model);
  u8 guest_code[] = { 0x44, 0x0F, 0x20, 0xC2 };  // MOV RDX, CR8
  setup_guest_vmcs(model, guest_code, sizeof(guest_code));
  model.zvmcs.zprimary_proc_controls = PROC_DEFAULT1 | (1U << 20);  // CR8-store exiting
  launch_guest(model);
  ASSERT_EQ(model.zvmcs.zexit_reason, 0x1CU);
  ASSERT_EQ(model.zvmcs.zexit_qualification, 0x218UL);  // CR8, MOV from, RDX
  model.model_fini();
}

TEST(cr3_store_exit) {
  x86::Model model;
  init_vmx_model(model);
  u8 guest_code[] = { 0x0F, 0x20, 0xD8 };  // MOV RAX, CR3
  setup_guest_vmcs(model, guest_code, sizeof(guest_code));
  model.zvmcs.zprimary_proc_controls = PROC_DEFAULT1 | (1U << 16);  // CR3-store exiting
  launch_guest(model);
  ASSERT_EQ(model.zvmcs.zexit_reason, 0x1CU);
  ASSERT_EQ(model.zvmcs.zexit_qualification, 0x13UL);  // CR3, MOV from, RAX
  model.model_fini();
}

TEST(cr3_load_targets) {
  x86::Model model;
  init_vmx_model(model);
  u8 guest_code[] = {
    0x0F, 0x20, 0xD8,  // MOV RAX, CR3
    0x0F, 0x22, 0xD8,  // MOV CR3, RAX
    0x0F, 0xA2,        // CPUID
  };
  setup_guest_vmcs(model, guest_code, sizeof(guest_code));
  model.zvmcs.zprimary_proc_controls = PROC_DEFAULT1 | (1U << 15);  // CR3-load exiting
  model.zvmcs.zcr3_target_count = 2;
  model.zvmcs.zcr3_target_1 = model.zCR3;
  launch_guest(model);
  ASSERT_EQ(model.zvmcs.zexit_reason, 0x0AU);  // CR3 matched a target
  model.model_fini();

  x86::Model model2;
  init_vmx_model(model2);
  setup_guest_vmcs(model2, guest_code, sizeof(guest_code));
  model2.zvmcs.zprimary_proc_controls = PROC_DEFAULT1 | (1U << 15);
  model2.zvmcs.zcr3_target_count = 1;  // target 1 is not considered
  model2.zvmcs.zcr3_target_1 = model2.zCR3;
  launch_guest(model2);
  ASSERT_EQ(model2.zvmcs.zexit_reason, 0x1CU);
  ASSERT_EQ(model2.zvmcs.zexit_qualification, 0x3UL);  // CR3, MOV to, RAX
  ASSERT_EQ(model2.zvmcs.zguest_rip, GUEST_CODE + 3);
  model2.model_fini();
}

static constexpr u64 VAPIC_ADDR = 0x205000;  // 4KB aligned
TEST(tpr_shadow) {
  x86::Model model;
  init_vmx_model(model);
  u8 guest_code[] = {
    0x44, 0x0F, 0x20, 0xC0,        // MOV RAX, CR8
    0xB9, 0x04, 0x00, 0x00, 0x00,  // MOV ECX, 4
    0x44, 0x0F, 0x22, 0xC1,        // MOV CR8, RCX (4 >= threshold: no exit)
    0x44, 0x0F, 0x20, 0xC2,        // MOV RDX, CR8
    0xB9, 0x02, 0x00, 0x00, 0x00,  // MOV ECX, 2
    0x44, 0x0F, 0x22, 0xC1,        // MOV CR8, RCX (2 < 3: TPR below threshold)
    0x0F, 0xA2,                    // CPUID
  };
  setup_guest_vmcs(model, guest_code, sizeof(guest_code));
  model.zvmcs.zprimary_proc_controls = PROC_DEFAULT1 | (1U << 21);  // Use TPR shadow
  model.zvmcs.zvirtual_apic_page_addr = VAPIC_ADDR;
  model.zvmcs.ztpr_threshold = 3;
  model.phys_mem.write32(VAPIC_ADDR + 0x80, 0x0000AB57);
  launch_guest(model);
  ASSERT_TRUE(model.zin_vmx_root && !model.zin_vmx_non_root);
  ASSERT_EQ(model.zGPR.data[0], 5UL);  // VTPR[7:4]
  ASSERT_EQ(model.zGPR.data[2], 4UL);
  ASSERT_EQ(model.phys_mem.read32(VAPIC_ADDR + 0x80), 0x20U);
  ASSERT_EQ(model.zvmcs.zexit_reason, 0x2BU);  // TPR below threshold
  ASSERT_EQ(model.zvmcs.zexit_qualification, 0UL);
  ASSERT_EQ(model.zvmcs.zguest_rip, GUEST_CODE + 26);  // trap-like
  ASSERT_EQ(model.zCR8, 0U);  // the APIC TPR is untouched
  model.model_fini();
}

TEST(tpr_shadow_entry_checks) {
  x86::Model model;
  init_vmx_model(model);
  u8 guest_code[] = { 0x0F, 0xA2 };
  setup_guest_vmcs(model, guest_code, sizeof(guest_code));
  model.zvmcs.zprimary_proc_controls = PROC_DEFAULT1 | (1U << 21);
  model.zvmcs.zvirtual_apic_page_addr = VAPIC_ADDR;
  model.phys_mem.write32(VAPIC_ADDR + 0x80, 0x50);
  model.zvmcs.ztpr_threshold = 6;  // above VTPR[7:4]
  launch_guest(model);
  ASSERT_TRUE(!model.zin_vmx_non_root);
  ASSERT_EQ(model.zvmcs.zvm_instruction_error, 7U);

  model.zvmcs.ztpr_threshold = 5;
  model.zvmcs.zvirtual_apic_page_addr = VAPIC_ADDR + 0x80;  // misaligned
  launch_guest(model);
  ASSERT_TRUE(!model.zin_vmx_non_root);

  model.zvmcs.zvirtual_apic_page_addr = VAPIC_ADDR;
  launch_guest(model);
  ASSERT_EQ(model.zvmcs.zexit_reason, 0x0AU);  // entered and exited on CPUID
  model.model_fini();
}

// Invalid guest control registers are a VM-entry failure (SDM §27.3.1.1,
// §27.8): exit reason 33 with bit 31 set, not VMfailValid.
TEST(guest_cr_entry_failure) {
  for (int which = 0; which < 4; which++) {
    x86::Model model;
    init_vmx_model(model);
    u8 guest_code[] = { 0x0F, 0xA2 };
    setup_guest_vmcs(model, guest_code, sizeof(guest_code));
    model.zvmcs.zvm_instruction_error = 0;
    switch (which) {
    case 0: model.zvmcs.zguest_cr0 &= ~1ULL; break;           // PE without unrestricted guest
    case 1: model.zvmcs.zguest_cr0 |= 1ULL << 32; break;      // reserved CR0 bit
    case 2: model.zvmcs.zguest_cr4 &= ~(1ULL << 5); break;    // IA-32e guest without PAE
    case 3: model.zvmcs.zguest_cr4 |= 1ULL << 40; break;      // reserved CR4 bit
    }
    launch_guest(model);
    ASSERT_TRUE(model.zin_vmx_root && !model.zin_vmx_non_root);
    ASSERT_EQ(model.zvmcs.zexit_reason, 0x80000021U);
    ASSERT_EQ(model.zvmcs.zvm_instruction_error, 0U);
    ASSERT_EQ(model.zvmcs.zlaunch_state, 0U);
    model.model_fini();
  }
}

// =========================================================================
// Test: a guest fault intercepted by the exception bitmap exits to the host
// =========================================================================
TEST(exception_bitmap_exit) {
  x86::Model model;
  init_vmx_model(model);
  u8 guest_code[] = { 0x0F, 0x0B };  // UD2
  setup_guest_vmcs(model, guest_code, sizeof(guest_code));
  model.zvmcs.zexception_bitmap = (1U << 6);  // #UD
  model.zsystem_state = x86::zSysRunning;  // setup_guest_vmcs ends in HLT
  u8 launch[] = { 0x0F, 0x01, 0xC2 };  // VMLAUNCH
  run_code(model, CODE_ADDR, launch, sizeof(launch), 1);
  ASSERT_TRUE(model.zin_vmx_non_root);
  // Deliver the guest's #UD (system mode) so the exception bitmap applies.
  model.zsystem_mode = true;
  model.za20_enabled = true;
  model.zstep(UNIT);
  ASSERT_TRUE(model.zin_vmx_root && !model.zin_vmx_non_root);
  ASSERT_EQ(model.zvmcs.zexit_reason, 0x0U);  // exception or NMI
  ASSERT_EQ(model.zvmcs.zexit_interruption_info, 0x80000306U);
  ASSERT_EQ(model.zvmcs.zguest_rip, GUEST_CODE);  // fault: at the UD2
  ASSERT_EQ(model.zexception_depth, 0L);
  model.model_fini();
}

// =========================================================================
// Test: a VM exit saves the guest's DR7 and sets DR7 to 400H (SDM §28.5.1)
// =========================================================================
TEST(vm_exit_resets_dr7) {
  x86::Model model;
  init_vmx_model(model);
  u8 guest_code[] = { 0x0F, 0xA2 };  // CPUID
  setup_guest_vmcs(model, guest_code, sizeof(guest_code));
  model.zvmcs.zguest_dr7 = 0x700;  // LE and GE: no breakpoint enabled
  launch_guest(model);
  ASSERT_EQ(model.zvmcs.zexit_reason, 0x0AU);  // CPUID
  ASSERT_EQ(model.zvmcs.zguest_dr7, 0x700UL);
  ASSERT_EQ(model.zDR7, 0x400UL);
  model.model_fini();
}

// =========================================================================
// Test: a triple fault in the guest causes VM exit 2, with no IDT-vectoring
// information (SDM §26.2, §28.2.4)
// =========================================================================
TEST(guest_triple_fault_exit) {
  x86::Model model;
  init_vmx_model(model);
  u8 guest_code[] = { 0x0F, 0x0B };  // UD2; the guest's IDT is empty
  setup_guest_vmcs(model, guest_code, sizeof(guest_code));
  model.zsystem_state = x86::zSysRunning;  // setup_guest_vmcs ends in HLT
  u8 launch[] = { 0x0F, 0x01, 0xC2 };  // VMLAUNCH
  run_code(model, CODE_ADDR, launch, sizeof(launch), 1);
  ASSERT_TRUE(model.zin_vmx_non_root);
  // Deliver the guest's #UD (system mode): #UD, #GP, #DF, then a triple fault.
  model.zsystem_mode = true;
  model.za20_enabled = true;
  model.zstep(UNIT);
  ASSERT_TRUE(!model.zfault_pending);
  ASSERT_TRUE(model.zin_vmx_root && !model.zin_vmx_non_root);
  ASSERT_EQ(model.zvmcs.zexit_reason, 0x2U);  // triple fault
  ASSERT_EQ(model.zvmcs.zexit_qualification, 0UL);
  ASSERT_EQ(model.zvmcs.zidt_vectoring_info, 0U);
  ASSERT_EQ(model.zvmcs.zguest_rip, GUEST_CODE);
  model.model_fini();
}

// =========================================================================
// Test: VM entry delivers an injected event whatever the exception bitmap
// says; an exception that the delivery raises is subject to it (SDM §27.6.1.2)
// =========================================================================
static constexpr u64 GUEST_IDT     = 0x206000;  // 4KB aligned
static constexpr u64 GUEST_GDT     = 0x206800;  // same page as the IDT
static constexpr u64 GUEST_HANDLER = 0x301000;

TEST(injected_event_ignores_exception_bitmap) {
  x86::Model model;
  init_vmx_model(model);
  u8 guest_code[] = { 0x90 };  // NOP
  setup_guest_vmcs(model, guest_code, sizeof(guest_code));
  // Guest GDT: selector 08H is a 64-bit code segment; guest IDT: vector 6
  // is a 64-bit interrupt gate to GUEST_HANDLER through it.
  model.phys_mem.write64(GUEST_GDT + 0x08, 0x00AF9B000000FFFFUL);
  model.phys_mem.write64(GUEST_IDT + 6 * 16,
                         (GUEST_HANDLER & 0xFFFF) | 0x08UL << 16 | 0x8E00UL << 32 | (GUEST_HANDLER >> 16) << 48);
  model.zvmcs.zguest_gdtr_base = GUEST_GDT;
  model.zvmcs.zguest_gdtr_limit = 0x17;
  model.zvmcs.zguest_idtr_base = GUEST_IDT;
  model.zvmcs.zguest_idtr_limit = 0xFFF;
  model.zvmcs.zexception_bitmap = (1U << 6);          // intercept #UD
  model.zvmcs.zentry_interruption_info = 0x80000306;  // inject #UD
  model.zsystem_state = x86::zSysRunning;  // setup_guest_vmcs ends in HLT
  model.zsystem_mode = true;
  model.za20_enabled = true;
  u8 launch[] = { 0x0F, 0x01, 0xC2 };  // VMLAUNCH
  run_code(model, CODE_ADDR, launch, sizeof(launch), 1);
  ASSERT_TRUE(model.zin_vmx_non_root);
  ASSERT_EQ(model.zRIP, GUEST_HANDLER);
  ASSERT_EQ(model.zvmcs.zentry_interruption_info, 0x00000306U);
  model.model_fini();
}

TEST(injected_event_delivery_fault_exits) {
  x86::Model model;
  init_vmx_model(model);
  u8 guest_code[] = { 0x90 };  // NOP; the guest's IDT is empty
  setup_guest_vmcs(model, guest_code, sizeof(guest_code));
  model.zvmcs.zexception_bitmap = (1U << 13);         // intercept #GP
  model.zvmcs.zentry_interruption_info = 0x80000306;  // inject #UD
  model.zsystem_state = x86::zSysRunning;  // setup_guest_vmcs ends in HLT
  model.zsystem_mode = true;
  model.za20_enabled = true;
  u8 launch[] = { 0x0F, 0x01, 0xC2 };  // VMLAUNCH
  run_code(model, CODE_ADDR, launch, sizeof(launch), 1);
  // Delivering the #UD raises #GP (no gate), which the bitmap intercepts.
  ASSERT_TRUE(model.zin_vmx_root && !model.zin_vmx_non_root);
  ASSERT_EQ(model.zvmcs.zexit_reason, 0x0U);  // exception or NMI
  ASSERT_EQ(model.zvmcs.zexit_interruption_info, 0x80000B0DU);
  model.model_fini();
}

// =========================================================================
// Test: VM entry checks the controls against the capability MSRs and the
// host state (SDM Vol.3C §27.2)
// =========================================================================
TEST(vmentry_control_and_host_checks) {
  for (int which = 0; which < 4; which++) {
    x86::Model model;
    init_vmx_model(model);
    u8 guest_code[] = { 0x0F, 0xA2 };
    setup_guest_vmcs(model, guest_code, sizeof(guest_code));
    u64 expected = 7;  // invalid control field(s)
    switch (which) {
    case 0: model.zvmcs.zpin_based_controls &= ~0x10U; break;   // default1 bit clear
    case 1: model.zvmcs.zexit_controls &= ~(1U << 15); break;   // no ack on exit
    case 2: model.zvmcs.zhost_rip = 1ULL << 63; expected = 8; break;  // non-canonical
    case 3: model.zvmcs.zhost_tr_selector = 0; expected = 8; break;   // null TR
    }
    launch_guest(model);
    ASSERT_TRUE(model.zin_vmx_root && !model.zin_vmx_non_root);
    ASSERT_EQ((u64)model.zvmcs.zvm_instruction_error, expected);
    model.model_fini();
  }
}

// Launch the guest, then run one guest step in system mode.
static void launch_and_step_guest(x86::Model &model) {
  model.zsystem_state = x86::zSysRunning;  // setup_guest_vmcs ends in HLT
  u8 launch[] = { 0x0F, 0x01, 0xC2 };  // VMLAUNCH
  run_code(model, CODE_ADDR, launch, sizeof(launch), 1);
  ASSERT_TRUE(model.zin_vmx_non_root);
  model.zsystem_mode = true;
  model.za20_enabled = true;
  model.zstep(UNIT);
  ASSERT_TRUE(model.zin_vmx_root && !model.zin_vmx_non_root);
}

// =========================================================================
// Test: the exception bitmap applies to INT3 (a software exception) but
// not to INT n; a fault in the delivery of INT n reports it as IDT-vectoring
// information (SDM Vol.3C §26.2, §28.2.4)
// =========================================================================
TEST(exception_bitmap_event_types) {
  for (int int_n = 0; int_n < 2; int_n++) {
    x86::Model model;
    init_vmx_model(model);
    u8 int3[] = { 0xCC };
    u8 intn3[] = { 0xCD, 0x03 };
    if (int_n) setup_guest_vmcs(model, intn3, sizeof(intn3));
    else setup_guest_vmcs(model, int3, sizeof(int3));
    // The IDT limit is 0: the delivery of vector 3 raises #GP.
    model.zvmcs.zexception_bitmap = (1U << 3) | (1U << 13);
    launch_and_step_guest(model);
    ASSERT_EQ(model.zvmcs.zexit_reason, 0x0U);
    ASSERT_EQ(model.zvmcs.zguest_rip, GUEST_CODE);
    if (int_n) {
      ASSERT_EQ(model.zvmcs.zexit_interruption_info, 0x80000B0DU);  // #GP
      ASSERT_EQ(model.zvmcs.zexit_interruption_errcode, 0x1AU);     // IDT, vector 3
      ASSERT_EQ(model.zvmcs.zidt_vectoring_info, 0x80000403U);      // INT 3
      ASSERT_EQ(model.zvmcs.zexit_instr_length, 2U);
    } else {
      ASSERT_EQ(model.zvmcs.zexit_interruption_info, 0x80000603U);  // INT3
      ASSERT_EQ(model.zvmcs.zidt_vectoring_info, 0U);
      ASSERT_EQ(model.zvmcs.zexit_instr_length, 1U);
    }
    model.model_fini();
  }
}

// =========================================================================
// Test: a #PF VM exit reports the address in the exit qualification and
// leaves CR2 unchanged (SDM Vol.3C §28.2.1)
// =========================================================================
TEST(page_fault_exit_keeps_cr2) {
  x86::Model model;
  init_vmx_model(model);
  u8 guest_code[] = { 0x48, 0x8B, 0x04, 0x25, 0x00, 0x00, 0x80, 0x00 };  // mov rax, [0x800000]
  setup_guest_vmcs(model, guest_code, sizeof(guest_code));
  model.zvmcs.zexception_bitmap = 1U << 14;
  model.zCR2 = 0x1234;
  launch_and_step_guest(model);
  ASSERT_EQ(model.zvmcs.zexit_reason, 0x0U);
  ASSERT_EQ(model.zvmcs.zexit_interruption_info, 0x80000B0EU);
  ASSERT_EQ(model.zvmcs.zexit_interruption_errcode, 0U);  // not present, read
  ASSERT_EQ(model.zvmcs.zexit_qualification, 0x800000UL);
  ASSERT_EQ(model.zCR2, 0x1234UL);
  model.model_fini();
}

// =========================================================================
// Test: interrupt-window exiting exits once IF=1 (SDM Vol.3C §26.7.5)
// =========================================================================
TEST(interrupt_window_exit) {
  x86::Model model;
  init_vmx_model(model);
  u8 guest_code[] = { 0x90 };
  setup_guest_vmcs(model, guest_code, sizeof(guest_code));
  model.zvmcs.zprimary_proc_controls |= 1U << 2;
  model.zvmcs.zguest_rflags = 0x202;
  launch_and_step_guest(model);
  ASSERT_EQ(model.zvmcs.zexit_reason, 0x7U);
  ASSERT_EQ(model.zvmcs.zguest_rip, GUEST_CODE);
  model.model_fini();
}

// =========================================================================
// Test: CR0 bits owned by the host (guest/host mask) read from the read
// shadow, and writes, CLTS and LMSW exit when they would change the shadow
// value; writes that do not exit leave the host-owned bits (SDM Vol.3C
// §26.1.3, §26.3)
// =========================================================================
TEST(cr0_guest_host_mask) {
  for (int which = 0; which < 5; which++) {
    x86::Model model;
    init_vmx_model(model);
    std::vector<u8> code;
    switch (which) {
    case 0: code = { 0x0F, 0x20, 0xC0, 0x0F, 0xA2 }; break;   // mov rax, cr0; cpuid
    case 1: code = { 0x0F, 0x06 }; break;                     // clts
    case 2: code = { 0x0F, 0x20, 0xC0, 0x48, 0x83, 0xC8, 0x08,
                     0x0F, 0x22, 0xC0 }; break;               // set TS via mov cr0
    case 3: code = { 0x0F, 0x20, 0xC0, 0x0F, 0x22, 0xC0,
                     0x0F, 0xA2 }; break;                     // mov cr0, (shadowed) cr0; cpuid
    case 4: code = { 0xB8, 0x08, 0x00, 0x00, 0x00,
                     0x0F, 0x01, 0xF0 }; break;               // lmsw ax (TS)
    }
    setup_guest_vmcs(model, code.data(), code.size());
    model.zvmcs.zcr0_guest_host_mask = 8;                     // TS
    model.zvmcs.zcr0_read_shadow = (which == 2 || which == 4) ? 0 : 8;
    launch_guest(model);
    ASSERT_TRUE(model.zin_vmx_root && !model.zin_vmx_non_root);
    switch (which) {
    case 0:
      ASSERT_EQ(model.zvmcs.zexit_reason, 0xAU);
      ASSERT_EQ(model.zGPR.data[0] & 8, 8UL);
      break;
    case 1:
      ASSERT_EQ(model.zvmcs.zexit_reason, 0x1CU);
      ASSERT_EQ(model.zvmcs.zexit_qualification, 0x20UL);  // CLTS
      break;
    case 2:
      ASSERT_EQ(model.zvmcs.zexit_reason, 0x1CU);
      ASSERT_EQ(model.zvmcs.zexit_qualification, 0UL);     // CR0, MOV to, RAX
      ASSERT_EQ(model.zvmcs.zguest_rip, GUEST_CODE + 7);
      break;
    case 3:
      ASSERT_EQ(model.zvmcs.zexit_reason, 0xAU);
      ASSERT_EQ(model.zvmcs.zguest_cr0 & 8, 0UL);          // TS left as it was
      break;
    case 4:
      ASSERT_EQ(model.zvmcs.zexit_reason, 0x1CU);
      ASSERT_EQ(model.zvmcs.zexit_qualification, 0x80030UL);  // LMSW, source 8
      break;
    }
    model.model_fini();
  }
}

// =========================================================================

static constexpr u64 EPT_PML4 = 0x206000;
static constexpr u64 EPT_PDPT = 0x207000;

static void setup_vm86_guest(x86::Model &model) {
  static const u8 cpuid[] = {0x0f, 0xa2};
  setup_guest_vmcs(model, cpuid, sizeof(cpuid));
  auto &v = model.zvmcs;
  v.zguest_cr0 = 0x21; // PE, NE; unrestricted guest without paging
  v.zguest_cr4 = 0x2000;
  v.zguest_efer = 0;
  v.zentry_controls = ENTRY_DEFAULT1;
  v.zprimary_proc_controls = PROC_DEFAULT1 | (1U << 31);
  // Unrestricted guest, which requires EPT: identity-map the first 1GB.
  v.zsecondary_proc_controls = (1U << 7) | (1U << 1);
  model.phys_mem.write64(EPT_PML4, EPT_PDPT | 7);
  model.phys_mem.write64(EPT_PDPT, (6 << 3) | 0x80 | 7);
  v.zept_pointer = EPT_PML4 | (3 << 3) | 6;
  v.zguest_rip = 0x100;
  v.zguest_rsp = 0x8000;
  v.zguest_rflags = 2 | (1U << 17) | (1U << 19) | (1U << 20);
  v.zguest_cs_selector = 0x2000;
  v.zguest_cs_base = 0x20000;
  v.zguest_cs_limit = 0xffff;
  v.zguest_cs_access = 0xf3;
  v.zguest_ss_selector = v.zguest_ds_selector = v.zguest_es_selector = 0;
  v.zguest_fs_selector = v.zguest_gs_selector = 0;
  v.zguest_ss_base = v.zguest_ds_base = v.zguest_es_base = 0;
  v.zguest_fs_base = v.zguest_gs_base = 0;
  v.zguest_ss_limit = v.zguest_ds_limit = v.zguest_es_limit = 0xffff;
  v.zguest_fs_limit = v.zguest_gs_limit = 0xffff;
  v.zguest_ss_access = v.zguest_ds_access = v.zguest_es_access = 0xf3;
  v.zguest_fs_access = v.zguest_gs_access = 0xf3;
  model.phys_mem.write_bytes(0x20100, cpuid, sizeof(cpuid));
}

TEST(vm86_guest_entry_and_exit) {
  x86::Model model;
  init_vmx_model(model);
  setup_vm86_guest(model);
  // The VM-exit MSR lists are outside the guest EPT mapping.
  constexpr u64 store = DATA_ADDR + 16, load = DATA_ADDR + 32;
  model.zvmcs.zexit_msr_store_addr = store;
  model.zvmcs.zexit_msr_load_addr = load;
  model.zvmcs.zexit_msr_store_count = model.zvmcs.zexit_msr_load_count = 1;
  model.zKERNEL_GS_BASE = 0x1234;
  model.phys_mem.write64(store, 0xc0000102);
  model.phys_mem.write64(load, 0xc0000102);
  model.phys_mem.write64(load + 8, 0x5678);
  const u64 flags = model.zvmcs.zguest_rflags;
  static const u8 launch[] = {0x0f, 0x01, 0xc2};
  model.phys_mem.write_bytes(CODE_ADDR, launch, sizeof(launch));
  model.zRIP = CODE_ADDR;
  model.zsystem_state = x86::zSysRunning;
  model.zstep(UNIT);
  ASSERT_EQ(model.zfault_pending, false);
  ASSERT_EQ(model.zin_vmx_non_root, true);
  ASSERT_EQ(model.zcur_mode, x86::zVirtual8086Mode);
  ASSERT_EQ(model.zcur_cpl, 3L);
  ASSERT_EQ((u64)model.zRIP, 0x100UL);
  ASSERT_EQ((u64)model.zread_rflags(UNIT), flags);
  // Without "load IA32_EFER", the "IA-32e mode guest" control (0) gives LMA,
  // but LME stays set when the guest's CR0.PG is 0 (SDM Vol.3C §27.3.2.1).
  ASSERT_EQ((u64)model.zEFER & 0x500, 0x100UL);

  model.zstep(UNIT); // CPUID exits to the 64-bit host.
  ASSERT_EQ(model.zfault_pending, false);
  ASSERT_EQ(model.zin_vmx_non_root, false);
  ASSERT_EQ(model.zcur_mode, x86::zLongMode);
  ASSERT_EQ(model.zcur_cpl, 0L);
  ASSERT_EQ((u64)model.zvmcs.zexit_reason, 0xaUL);
  ASSERT_EQ((u64)model.zvmcs.zguest_rflags, flags);
  ASSERT_EQ(model.phys_mem.read64(store + 8), 0x1234);
  ASSERT_EQ(model.zKERNEL_GS_BASE, 0x5678);
  ASSERT_EQ((u64)model.zvmcs.zguest_cs_access, 0xf3UL);
  ASSERT_EQ((u64)model.zread_rflags(UNIT), 2UL);
  ASSERT_EQ((u64)model.zRIP, CODE_ADDR + 3);
  model.model_fini();
}

TEST(vm86_guest_segment_checks) {
  x86::Model model;
  init_vmx_model(model);
  setup_vm86_guest(model);
  ASSERT_EQ(model.zcheck_vmentry_guest_state(UNIT), true);
  model.zvmcs.zguest_cs_base = 0;
  ASSERT_EQ(model.zcheck_vmentry_guest_state(UNIT), false);
  model.zvmcs.zguest_cs_base = 0x20000;
  model.zvmcs.zguest_ss_limit = 0xffffffff;
  ASSERT_EQ(model.zcheck_vmentry_guest_state(UNIT), false);
  model.zvmcs.zguest_ss_limit = 0xffff;
  model.zvmcs.zguest_ds_access = 0x40f3; // 32-bit default is invalid.
  ASSERT_EQ(model.zcheck_vmentry_guest_state(UNIT), false);
  model.zvmcs.zguest_ds_access = 0xf3;
  ASSERT_EQ(model.zcheck_vmentry_guest_state(UNIT), true);
  model.model_fini();
}


TEST(ept_misconfig_exit) {
  // An EPT leaf with memory type 2 is a misconfiguration (SDM Vol.3C
  // §29.3.3.1): the guest's first fetch exits with reason 49.
  x86::Model model;
  init_vmx_model(model);
  setup_vm86_guest(model);
  model.phys_mem.write64(EPT_PDPT, (2 << 3) | 0x80 | 7);
  static const u8 launch[] = {0x0f, 0x01, 0xc2};
  model.phys_mem.write_bytes(CODE_ADDR, launch, sizeof(launch));
  model.zRIP = CODE_ADDR;
  model.zsystem_state = x86::zSysRunning;
  model.zstep(UNIT);
  ASSERT_EQ(model.zin_vmx_non_root, true);
  model.zstep(UNIT);
  ASSERT_EQ(model.zin_vmx_non_root, false);
  ASSERT_EQ((u64)model.zvmcs.zexit_reason, 49UL);
  ASSERT_EQ((u64)model.zvmcs.zguest_physical_address, 0x20100UL);
  model.model_fini();
}

// A guest with a 64-bit #UD gate to
// GUEST_HANDLER; the VMLAUNCH has run, in system mode.
static void launch_mtf_guest(x86::Model &model, const u8 *code, size_t len,
                             u32 inject = 0, bool mtf = true) {
  init_vmx_model(model);
  setup_guest_vmcs(model, code, len);
  model.phys_mem.write64(GUEST_GDT + 0x08, 0x00AF9B000000FFFFUL);
  model.phys_mem.write64(GUEST_IDT + 6 * 16,
                         (GUEST_HANDLER & 0xFFFF) | 0x08UL << 16 | 0x8E00UL << 32 | (GUEST_HANDLER >> 16) << 48);
  model.zvmcs.zguest_gdtr_base = GUEST_GDT;
  model.zvmcs.zguest_gdtr_limit = 0x17;
  model.zvmcs.zguest_idtr_base = GUEST_IDT;
  model.zvmcs.zguest_idtr_limit = 0xFFF;
  if (mtf) model.zvmcs.zprimary_proc_controls |= 1U << 27;
  model.zvmcs.zentry_interruption_info = inject;
  model.zsystem_state = x86::zSysRunning;  // setup_guest_vmcs ends in HLT
  model.zsystem_mode = true;
  model.za20_enabled = true;
  u8 launch[] = { 0x0F, 0x01, 0xC2 };  // VMLAUNCH
  run_code(model, CODE_ADDR, launch, sizeof(launch), 1);
}

// =========================================================================
// Test: the monitor trap flag (SDM Vol.3C §26.5.2): an MTF VM exit after
// one guest instruction, the delivery of its fault, one REP iteration, or
// HLT; before the first instruction after an injection.
// =========================================================================
TEST(monitor_trap_flag) {
  {  // One instruction; the VM entry itself is not followed by an MTF exit.
    x86::Model model;
    u8 code[] = { 0x90, 0x90 };  // NOP; NOP
    launch_mtf_guest(model, code, sizeof(code));
    ASSERT_TRUE(model.zin_vmx_non_root);
    model.zstep(UNIT);
    ASSERT_TRUE(model.zin_vmx_root && !model.zin_vmx_non_root);
    ASSERT_EQ(model.zvmcs.zexit_reason, 0x25U);
    ASSERT_EQ(model.zvmcs.zguest_rip, GUEST_CODE + 1);
    model.model_fini();
  }
  {  // A fault: after its delivery.
    x86::Model model;
    u8 code[] = { 0x0F, 0x0B };  // UD2
    launch_mtf_guest(model, code, sizeof(code));
    model.zstep(UNIT);
    ASSERT_TRUE(!model.zin_vmx_non_root);
    ASSERT_EQ(model.zvmcs.zexit_reason, 0x25U);
    ASSERT_EQ(model.zvmcs.zguest_rip, GUEST_HANDLER);
    ASSERT_EQ(model.zvmcs.zidt_vectoring_info, 0U);
    model.model_fini();
  }
  {  // REP STOSB: after the first iteration.
    x86::Model model;
    u8 code[] = { 0xF3, 0xAA };
    launch_mtf_guest(model, code, sizeof(code));
    model.zGPR.data[1] = 3;
    model.zGPR.data[7] = DATA_ADDR;
    model.zstep(UNIT);
    ASSERT_TRUE(!model.zin_vmx_non_root);
    ASSERT_EQ(model.zvmcs.zexit_reason, 0x25U);
    ASSERT_EQ(model.zvmcs.zguest_rip, GUEST_CODE);
    ASSERT_EQ(model.zGPR.data[1], 2UL);
    model.model_fini();
  }
  {  // HLT: from the HLT activity state.
    x86::Model model;
    u8 code[] = { 0xF4 };
    launch_mtf_guest(model, code, sizeof(code));
    model.zstep(UNIT);
    ASSERT_TRUE(!model.zin_vmx_non_root);
    ASSERT_EQ(model.zvmcs.zexit_reason, 0x25U);
    ASSERT_EQ(model.zvmcs.zguest_rip, GUEST_CODE + 1);
    ASSERT_EQ(model.zvmcs.zguest_activity_state, 1U);
    model.model_fini();
  }
  {  // An injected #UD: before the first instruction of its handler.
    x86::Model model;
    u8 code[] = { 0x90 };
    launch_mtf_guest(model, code, sizeof(code), 0x80000306);
    ASSERT_TRUE(!model.zin_vmx_non_root);
    ASSERT_EQ(model.zvmcs.zexit_reason, 0x25U);
    ASSERT_EQ(model.zvmcs.zguest_rip, GUEST_HANDLER);
    model.model_fini();
  }
  // A pending MTF exit is injected independently of the MTF control.
  for (bool mtf : {false, true}) {
    x86::Model model;
    u8 code[] = { 0x90 };
    launch_mtf_guest(model, code, sizeof(code), 0x80000700, mtf);
    ASSERT_TRUE(!model.zin_vmx_non_root);
    ASSERT_EQ(model.zvmcs.zexit_reason, 0x25U);
    ASSERT_EQ(model.zvmcs.zguest_rip, GUEST_CODE);
    model.model_fini();
  }
}

TEST(vmx_structures_bypass_ept) {
  // The I/O bitmaps and the VM-exit MSR-store area are at host-physical
  // addresses (SDM Vol.3C §25.6.4, §25.7.2): EPT, which here maps the
  // guest-physical 2-4MB to host-physical 4-6MB, does not apply to them.
  static constexpr u64 EPT_PD = 0x20C000, IO_BITMAP_A = 0x208000, IO_BITMAP_B = 0x209000,
                       MSR_STORE = 0x20A000, EPT_SHIFT = 0x200000;
  x86::Model model;
  init_vmx_model(model);
  setup_vm86_guest(model);
  static const u8 out_e9[] = {0xe6, 0xe9};  // OUT 0E9H, AL
  model.phys_mem.write_bytes(0x20100, out_e9, sizeof(out_e9));
  model.phys_mem.write64(EPT_PDPT, EPT_PD | 7);
  model.phys_mem.write64(EPT_PD, (6 << 3) | 0x80 | 7);
  model.phys_mem.write64(EPT_PD + 8, (0x200000 + EPT_SHIFT) | (6 << 3) | 0x80 | 7);
  memset(model.phys_mem.ram_ptr() + IO_BITMAP_A, 0, 0x2000);
  memset(model.phys_mem.ram_ptr() + IO_BITMAP_A + EPT_SHIFT, 0, 0x2000);
  model.phys_mem.write8(IO_BITMAP_A + 0xe9 / 8, 1 << (0xe9 % 8));
  model.zvmcs.zprimary_proc_controls |= 1U << 25;  // use I/O bitmaps
  model.zvmcs.zio_bitmap_a = IO_BITMAP_A;
  model.zvmcs.zio_bitmap_b = IO_BITMAP_B;
  model.phys_mem.write32(MSR_STORE, 0xC0000102);  // IA32_KERNEL_GS_BASE
  model.phys_mem.write64(MSR_STORE + 8, 0);
  model.phys_mem.write32(MSR_STORE + EPT_SHIFT, 0xC0000102);
  model.phys_mem.write64(MSR_STORE + EPT_SHIFT + 8, 0);
  model.zvmcs.zexit_msr_store_addr = MSR_STORE;
  model.zvmcs.zexit_msr_store_count = 1;
  model.zKERNEL_GS_BASE = 0x1234;
  static const u8 launch[] = {0x0f, 0x01, 0xc2};
  model.phys_mem.write_bytes(CODE_ADDR, launch, sizeof(launch));
  model.zRIP = CODE_ADDR;
  model.zsystem_state = x86::zSysRunning;
  model.zstep(UNIT);
  ASSERT_EQ(model.zin_vmx_non_root, true);
  model.zstep(UNIT);
  ASSERT_EQ(model.zin_vmx_non_root, false);
  ASSERT_EQ((u64)model.zvmcs.zexit_reason, 0x1EUL);  // I/O instruction
  ASSERT_EQ(model.phys_mem.read64(MSR_STORE + 8), 0x1234UL);
  ASSERT_EQ(model.phys_mem.read64(MSR_STORE + EPT_SHIFT + 8), 0UL);
  model.model_fini();
}

TEST(entry_msr_load_invalid_header) {
  // VM entry must fail before writing an invalid MSR-list entry.
  for (u64 header : {0xC0000100ULL, 0xC0000101ULL, 0x808ULL, 0x1C0000102ULL}) {
    x86::Model model;
    init_vmx_model(model);
    setup_vm86_guest(model);
    model.phys_mem.write64(DATA_ADDR, header);
    model.phys_mem.write64(DATA_ADDR + 8, 0x1234);
    model.zvmcs.zentry_msr_load_addr = DATA_ADDR;
    model.zvmcs.zentry_msr_load_count = 1;
    const u8 launch[] = {0x0F, 0x01, 0xC2};
    model.zsystem_state = x86::zSysRunning;
    run_code(model, CODE_ADDR, launch, sizeof(launch), 1);
    ASSERT_EQ(model.zin_vmx_non_root, false);
    ASSERT_EQ(model.zvmcs.zexit_reason, 0x80000022U);
    ASSERT_EQ(model.zvmcs.zexit_qualification, 1UL);
    ASSERT_EQ(model.zKERNEL_GS_BASE, 0UL);
    model.model_fini();
  }
}

TEST(entry_msr_load_efer_fails) {
  // A VM-entry MSR-load entry that WRMSR would #GP on fails VM entry with
  // exit reason 34 and its 1-based index as qualification (SDM Vol.3C
  // §27.4, §27.8); the entries before it are loaded.
  x86::Model model;
  init_vmx_model(model);
  setup_vm86_guest(model);
  model.phys_mem.write32(DATA_ADDR, 0xC0000102);
  model.phys_mem.write64(DATA_ADDR + 8, 0x1234);
  model.phys_mem.write32(DATA_ADDR + 16, 0xC0000080);
  model.phys_mem.write64(DATA_ADDR + 24, 0x1000);  // SVME: reserved
  model.zvmcs.zentry_msr_load_addr = DATA_ADDR;
  model.zvmcs.zentry_msr_load_count = 2;
  u64 efer = model.zEFER;
  static const u8 launch[] = {0x0f, 0x01, 0xc2};
  model.phys_mem.write_bytes(CODE_ADDR, launch, sizeof(launch));
  model.zRIP = CODE_ADDR;
  model.zsystem_state = x86::zSysRunning;
  model.zstep(UNIT);
  ASSERT_EQ(model.zin_vmx_non_root, false);
  ASSERT_EQ((u64)model.zvmcs.zexit_reason, 0x80000022UL);
  ASSERT_EQ((u64)model.zvmcs.zexit_qualification, 2UL);
  ASSERT_EQ((u64)model.zKERNEL_GS_BASE, 0x1234UL);
  ASSERT_EQ((u64)model.zEFER, efer);
  model.model_fini();
}

TEST(pae_guest_pdptes_from_vmcs) {
  // With EPT, VM entry of a guest using PAE paging loads the PDPTEs from
  // the guest-PDPTE fields; a reserved bit fails it with exit
  // qualification 2 (SDM Vol.3C §27.3.1.6, §27.8).
  for (u64 pdpte : {0x1003ULL, 0x1001ULL}) {
    x86::Model model;
    init_vmx_model(model);
    setup_vm86_guest(model);
    model.zvmcs.zguest_cr0 = 0x80000021;
    model.zvmcs.zguest_cr4 = 0x2020;
    model.zvmcs.zguest_pdpte.data[0] = pdpte;
    static const u8 launch[] = {0x0f, 0x01, 0xc2};
    model.phys_mem.write_bytes(CODE_ADDR, launch, sizeof(launch));
    model.zRIP = CODE_ADDR;
    model.zsystem_state = x86::zSysRunning;
    model.zstep(UNIT);
    if (pdpte & 2) {
      ASSERT_EQ(model.zin_vmx_non_root, false);
      ASSERT_EQ((u64)model.zvmcs.zexit_reason, 0x80000021UL);
      ASSERT_EQ((u64)model.zvmcs.zexit_qualification, 2UL);
    } else {
      ASSERT_EQ(model.zin_vmx_non_root, true);
      ASSERT_TRUE(model.zpae_pdptes.kind == x86::Kind_zSomezIbzK);
      ASSERT_EQ((u64)CONVERT_OF(fbits, lbits)(model.zpae_pdptes.variants.zSomezIbzK, true), pdpte);
    }
    model.model_fini();
  }
}

// =========================================================================
// Test: outside 64-bit mode VMREAD/VMWRITE use 32-bit operands
// =========================================================================
TEST(vmread_vmwrite_32bit) {
  x86::Model model;
  init_vmx_model(model);

  model.phys_mem.write64(DATA_ADDR, VMXON_REGION);
  u8 vmxon[] = {
    0xF3, 0x0F, 0xC7, 0x34, 0x25,
    (u8)(DATA_ADDR), (u8)(DATA_ADDR >> 8),
    (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24),
    0xF4,
  };
  run_code(model, CODE_ADDR, vmxon, sizeof(vmxon));
  ASSERT_TRUE(model.zin_vmx_root);
  model.phys_mem.write64(DATA_ADDR, VMCS_REGION);
  u8 vmclear[] = {
    0x66, 0x0F, 0xC7, 0x34, 0x25,
    (u8)(DATA_ADDR), (u8)(DATA_ADDR >> 8),
    (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24),
    0xF4,
  };
  run_code(model, CODE_ADDR, vmclear, sizeof(vmclear));
  u8 vmptrld[] = {
    0x0F, 0xC7, 0x34, 0x25,
    (u8)(DATA_ADDR), (u8)(DATA_ADDR >> 8),
    (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24),
    0xF4,
  };
  run_code(model, CODE_ADDR, vmptrld, sizeof(vmptrld));
  ASSERT_EQ(model.zZF, 0UL);

  // 32-bit protected mode, paging off
  model.zcur_mode = x86::zProtectedMode;
  model.zCR0 &= ~(1UL << 31);
  model.zEFER &= ~((1UL << 8) | (1UL << 10));
  model.zSegCache.data[x86::SEG_CS].zseg_l = 0;
  model.zSegCache.data[x86::SEG_CS].zseg_db = 1;

  // VMWRITE EAX, EBX: only EBX[31:0] is written
  model.zGPR.data[0] = 0x681E;                 // RAX = guest RIP encoding
  model.zGPR.data[3] = 0xFFFFFFFF00000002ULL;  // RBX
  u8 vmwrite[] = { 0x0F, 0x79, 0xC3, 0xF4 };
  run_code(model, CODE_ADDR, vmwrite, sizeof(vmwrite));
  ASSERT_EQ(model.zZF, 0UL);
  ASSERT_EQ((u64)model.zvmcs.zguest_rip, 0x2UL);

  // VMREAD [disp32], EAX: only 4 bytes of the field are stored
  model.phys_mem.write64(DATA_ADDR, ~0ULL);
  model.zvmcs.zguest_rip = 0x100000005ULL;
  model.zGPR.data[0] = 0x681E;
  u8 vmread[] = {
    0x0F, 0x78, 0x05,
    (u8)(DATA_ADDR), (u8)(DATA_ADDR >> 8),
    (u8)(DATA_ADDR >> 16), (u8)(DATA_ADDR >> 24),
    0xF4,
  };
  run_code(model, CODE_ADDR, vmread, sizeof(vmread));
  ASSERT_EQ(model.zZF, 0UL);
  ASSERT_EQ(model.phys_mem.read64(DATA_ADDR), 0xFFFFFFFF00000005ULL);

  model.model_fini();
}

// Use one step so a following HLT cannot obscure faults or privilege checks.
static int run_one(x86::Model &m, std::initializer_list<u8> op) {
  m.zsystem_state = x86::zSysRunning;
  return run_code(m, CODE_ADDR, op.begin(), op.size(), 1);
}

// SDM Vol. 3C §30.5.2. The VM86 guest leaves 64 KiB segments with
// DPL 3 in the caches. VM exit replaces them with host descriptors.
TEST(vmexit_host_segments) {
  for (auto [host64, nulls] : {std::pair{false, false}, {false, true},
                               {true, false}, {true, true}}) {
    x86::Model m;
    init_vmx_model(m);
    setup_vm86_guest(m);
    auto &v = m.zvmcs;
    if (!host64) {
      m.zcur_mode = x86::zProtectedMode;
      m.zSegCache.data[x86::SEG_CS].zseg_l = 0;
      m.zSegCache.data[x86::SEG_CS].zseg_db = 1;
      m.zEFER = v.zhost_efer = 0;
      m.zCR4 = v.zhost_cr4 = 0x2010; // VMXE and PSE
      m.phys_mem.write32(0x1000, 0x83); // Map the first 4 MiB.
      v.zexit_controls = EXIT_DEFAULT1;
    }
    v.zhost_fs_selector = nulls ? 0 : 0x20;
    v.zhost_gs_selector = nulls ? 0 : 0x28;
    v.zhost_ss_selector = host64 && nulls ? 0 : 0x10;
    v.zhost_fs_base = 0x12345000;
    v.zhost_gs_base = 0xffffffff80001000UL;
    ASSERT_EQ(run_one(m, {0x0f,0x01,0xc2}), RUN_OK);
    ASSERT_TRUE(m.zin_vmx_non_root);
    m.zstep(UNIT); // CPUID
    ASSERT_EQ(m.zfault_pending, false);
    ASSERT_EQ(v.zexit_reason, 10U);
    ASSERT_EQ(m.zencode_seg_access(x86::SEG_CS), host64 ? 0xa09bU : 0xc09bU);
    ASSERT_EQ(m.zSegCache.data[x86::SEG_SS].zseg_db, 1U);
    ASSERT_EQ(m.zSegCache.data[x86::SEG_SS].zseg_dpl, 0U);
    if (host64 || !nulls) {
      ASSERT_EQ(m.zSegCache.data[x86::SEG_FS].zseg_base, v.zhost_fs_base);
      ASSERT_EQ(m.zSegCache.data[x86::SEG_GS].zseg_base, v.zhost_gs_base);
    }
    if (!nulls) {
      for (int seg : {x86::SEG_FS, x86::SEG_GS, x86::SEG_SS}) {
        ASSERT_EQ(m.zSegCache.data[seg].zseg_limit, 0xffffffffU);
        ASSERT_EQ(m.zencode_seg_access(seg), 0xc093U);
      }
    } else if (!host64) {
      // A null FS is unusable when the host is in protected mode.
      ASSERT_EQ(run_one(m, {0x64,0x8b,0x00}), RUN_FAULTED);
      ASSERT_EQ(m.zfault_vector, 13);
    }
    m.model_fini();
  }
}

// SDM Vol.3D §A.8. The optional CR4 bits in FIXED1 track CPUID.
TEST(vmx_cr4_fixed_bits) {
  x86::Model m;
  init_vmx_model(m);
  for (bool enabled : {false, true}) {
    m.zhas_la57 = m.zhas_smap = m.zhas_fsgsbase = m.zhas_xsave = m.zhas_pcid = enabled;
    m.zGPR.data[0] = 1;
    m.zGPR.data[1] = 0;
    ASSERT_EQ(run_one(m, {0x0f,0xa2}), RUN_OK);
    u64 ecx = m.zGPR.data[1];
    m.zGPR.data[0] = 7;
    m.zGPR.data[1] = 0;
    ASSERT_EQ(run_one(m, {0x0f,0xa2}), RUN_OK);
    u64 supported = 0x7ff | ((ecx >> 5 & 1) << 13) | ((ecx >> 17 & 1) << 17)
                  | ((ecx >> 26 & 1) << 18) | ((m.zGPR.data[3] & 1) << 16) | ((m.zGPR.data[3] >> 20 & 1) << 21)
                  | ((m.zGPR.data[1] >> 16 & 1) << 12);
    ASSERT_EQ(supported, enabled ? 0x2737ffUL : 0x27ffUL);
    m.zGPR.data[1] = 0x489;
    ASSERT_EQ(run_one(m, {0x0f,0x32}), RUN_OK);
    ASSERT_EQ(m.zGPR.data[0], supported);
    ASSERT_EQ(m.zGPR.data[2], 0);
  }
  // A stale PCIDE bit must fault before reading an unmapped operand.
  m.zhas_pcid = false;
  m.zCR4 |= 1UL << 17;
  m.zGPR.data[7] = 0x800000;
  ASSERT_EQ(run_one(m, {0xf3,0x0f,0xc7,0x37}), RUN_FAULTED);
  ASSERT_EQ(m.zfault_vector, 13);
  ASSERT_EQ(m.zin_vmx_root, false);
  m.model_fini();
}

// SDM Vol.3C §§29.2–29.3, 29.8. Bad host state causes VMfailValid.
// Bad guest state loads the host without saving over the rejected state.
TEST(vmentry_fixed_bits) {
  x86::Model m;
  init_vmx_model(m);
  const u8 cpuid[] = {0x0f,0xa2};
  setup_guest_vmcs(m, cpuid, sizeof(cpuid));
  auto &v = m.zvmcs;
  const u64 cr4 = m.zCR4;
  v.zhost_cr4 &= ~(1UL << 5); // Missing PAE in a 64-bit host.
  ASSERT_EQ(m.zcheck_vmentry_host_state(UNIT), false);
  v.zhost_cr4 = cr4;
  v.zhost_cr0 &= ~(1UL << 5); // Missing NE.
  ASSERT_EQ(m.zcheck_vmentry_host_state(UNIT), false);
  v.zhost_cr0 = m.zCR0;
  v.zhost_rip = CODE_ADDR + 0x80;
  m.zhas_pcid = false;
  v.zhost_cr4 |= 1UL << 17; // PCIDE is absent.
  v.zguest_cr4 |= 1UL << 14; // SMXE is absent.
  ASSERT_EQ(run_one(m, {0x0f,0x01,0xc2}), RUN_OK);
  ASSERT_EQ(m.zRIP, CODE_ADDR + 3);
  ASSERT_EQ(m.zZF, 1);
  ASSERT_EQ(v.zvm_instruction_error, 8);
  v.zhost_cr4 = cr4 | (1UL << 16); // FSGSBASE is present.
  v.zexit_qualification = ~0UL;
  v.zexit_instr_length = 7;
  v.zexit_msr_store_count = 1;
  v.zexit_msr_store_addr = DATA_ADDR;
  m.phys_mem.write64(DATA_ADDR, 0xc0000080); // EFER
  m.phys_mem.write64(DATA_ADDR + 8, ~0UL);
  v.zexit_msr_load_count = 1;
  v.zexit_msr_load_addr = DATA_ADDR + 16;
  m.phys_mem.write64(DATA_ADDR + 16, 0xc0000102); // KERNEL_GS_BASE
  m.phys_mem.write64(DATA_ADDR + 24, 0x1357);
  ASSERT_EQ(run_one(m, {0x0f,0x01,0xc2}), RUN_OK);
  ASSERT_EQ(m.zRIP, v.zhost_rip);
  ASSERT_EQ(m.zCR4, v.zhost_cr4);
  ASSERT_EQ(m.zKERNEL_GS_BASE, 0x1357);
  ASSERT_EQ(m.zZF, 0);
  ASSERT_EQ(v.zexit_reason, 0x80000021U);
  ASSERT_EQ(v.zexit_qualification, 0);
  ASSERT_EQ(v.zexit_instr_length, 7);
  ASSERT_EQ(v.zvm_instruction_error, 8);
  ASSERT_EQ(v.zlaunch_state, 0);
  ASSERT_EQ(v.zguest_cr4, cr4 | (1UL << 14));
  ASSERT_EQ(m.phys_mem.read64(DATA_ADDR + 8), ~0UL);
  v.zguest_cr4 = cr4;
  v.zguest_vmcs_link_pointer = 1;
  ASSERT_EQ(run_one(m, {0x0f,0x01,0xc2}), RUN_OK);
  ASSERT_EQ(v.zexit_reason, 0x80000021U);
  ASSERT_EQ(v.zexit_qualification, 4);
  m.model_fini();
}

// SDM Vol.3C §§33.2–33.3. A VMfail result needs a current VMCS
// before it can set ZF and record an instruction error.
TEST(vmx_region_errors) {
  x86::Model m;
  init_vmx_model(m);
  m.zGPR.data[7] = DATA_ADDR;
  auto vmxon = [&] { return run_one(m, {0xf3,0x0f,0xc7,0x37}); }; // [rdi]
  auto load = [&] { return run_one(m, {0x0f,0xc7,0x37}); };
  auto clear = [&] { return run_one(m, {0x66,0x0f,0xc7,0x37}); };
  auto store = [&] { return run_one(m, {0x0f,0xc7,0x3f}); };
  m.phys_mem.write64(DATA_ADDR, VMXON_REGION);
  m.phys_mem.write32(VMXON_REGION, 0x80000001);
  ASSERT_EQ(vmxon(), RUN_OK);
  ASSERT_TRUE(!m.zin_vmx_root && m.zCF && !m.zZF);
  m.phys_mem.write32(VMXON_REGION, 1);
  ASSERT_EQ(vmxon(), RUN_OK);
  ASSERT_TRUE(m.zin_vmx_root && !m.zCF && !m.zZF);
  m.zvmcs.zvm_instruction_error = 99;
  ASSERT_EQ(vmxon(), RUN_OK);
  ASSERT_TRUE(m.zCF && !m.zZF);
  ASSERT_EQ(load(), RUN_OK); // VMXON region
  ASSERT_TRUE(m.zCF && !m.zZF);
  ASSERT_EQ(clear(), RUN_OK);
  ASSERT_TRUE(m.zCF && !m.zZF);
  ASSERT_EQ(run_one(m, {0x0f,0x01,0xc1}), RUN_OK); // VMCALL
  ASSERT_TRUE(m.zCF && !m.zZF);
  ASSERT_EQ(m.zvmcs.zvm_instruction_error, 99);
  ASSERT_EQ(store(), RUN_OK);
  ASSERT_EQ(m.phys_mem.read64(DATA_ADDR), ~0UL);

  m.phys_mem.write64(DATA_ADDR, VMCS_REGION);
  ASSERT_EQ(clear(), RUN_OK);
  ASSERT_EQ(load(), RUN_OK);
  ASSERT_TRUE(!m.zCF && !m.zZF);
  ASSERT_EQ(vmxon(), RUN_OK);
  ASSERT_TRUE(!m.zCF && m.zZF);
  ASSERT_EQ(m.zvmcs.zvm_instruction_error, 15);
  m.phys_mem.write64(DATA_ADDR, 1UL << 39); // MAXPHYADDR
  ASSERT_EQ(clear(), RUN_OK);
  ASSERT_EQ(m.zvmcs.zvm_instruction_error, 2);
  ASSERT_EQ(load(), RUN_OK);
  ASSERT_EQ(m.zvmcs.zvm_instruction_error, 9);
  m.phys_mem.write64(DATA_ADDR, VMCS_REGION + 0x3000);
  m.phys_mem.write32(VMCS_REGION + 0x3000, 0x80000001);
  ASSERT_EQ(load(), RUN_OK);
  ASSERT_EQ(m.zvmcs.zvm_instruction_error, 11);
  ASSERT_EQ(store(), RUN_OK);
  ASSERT_EQ(m.phys_mem.read64(DATA_ADDR), VMCS_REGION);
  ASSERT_EQ(clear(), RUN_OK);
  ASSERT_EQ(store(), RUN_OK);
  ASSERT_EQ(m.phys_mem.read64(DATA_ADDR), ~0UL);
  m.model_fini();
}

TEST(vmx_precedence) {
  for (int i = 0; i < 6; i++) {
    x86::Model m;
    init_vmx_model(m);
    m.zcur_cpl = 3;
    for (int p : {0x1000,0x2000,0x3000})
      m.phys_mem.write64(p, m.phys_mem.read64(p) | 4);
    m.zGPR.data[7] = 1UL << 60;
    if (i == 0) m.zCR0 &= ~1UL;
    if (i == 1) m.zCR4 &= ~(1UL << 13);
    if (i == 2) m.zcur_mode = x86::zCompatibilityMode;
    if (i == 3) m.zhas_vmx = false;
    int result = i < 4 ? run_one(m, {0xf3,0x0f,0xc7,0x37}) : // VMXON
                 i == 4 ? run_one(m, {0x0f,0xc7,0x3f}) :      // VMPTRST
                          run_one(m, {0x0f,0x01,0xd4});       // VMFUNC
    ASSERT_EQ(result, RUN_FAULTED);
    ASSERT_EQ(m.zfault_vector, 6);
    m.model_fini();
  }
}

TEST(vmentry_blocking) {
  x86::Model m;
  init_vmx_model(m);
  const u8 cpuid[] = {0x0f,0xa2};
  setup_guest_vmcs(m, cpuid, sizeof(cpuid));
  m.zss_shadow = 1;
  ASSERT_EQ(run_one(m, {0x0f,0x01,0xc3}), RUN_OK); // VMRESUME
  ASSERT_EQ(m.zvmcs.zvm_instruction_error, 26);
  ASSERT_EQ(run_one(m, {0x0f,0x01,0xc3}), RUN_OK);
  ASSERT_EQ(m.zvmcs.zvm_instruction_error, 5);
  m.zvmcs.zlaunch_state = 1;
  m.zss_shadow = 1;
  ASSERT_EQ(run_one(m, {0x0f,0x01,0xc2}), RUN_OK); // VMLAUNCH
  ASSERT_EQ(m.zvmcs.zvm_instruction_error, 26);
  ASSERT_EQ(run_one(m, {0x0f,0x01,0xc2}), RUN_OK);
  ASSERT_EQ(m.zvmcs.zvm_instruction_error, 4);
  m.model_fini();
}

// SDM Vol.3C §27.11.2. Full and high encodings, read-only fields,
// unsupported upper bits and memory-fault priority.
TEST(vmcs_field_access) {
  x86::Model m;
  init_vmx_model(m);
  const u8 cpuid[] = {0x0f,0xa2};
  setup_guest_vmcs(m, cpuid, sizeof(cpuid));
  auto &offset = m.zvmcs.ztsc_offset;
  m.zGPR.data[0] = 0x2011; // high half of TSC offset
  m.zGPR.data[1] = 0x12345678abcdef01;
  offset = 0x76543210;
  ASSERT_EQ(run_one(m, {0x0f,0x79,0xc1}), RUN_OK);
  ASSERT_EQ(offset, 0xabcdef0176543210);
  ASSERT_EQ(run_one(m, {0x0f,0x78,0xc1}), RUN_OK);
  ASSERT_EQ(m.zGPR.data[1], 0xabcdef01);
  m.zGPR.data[7] = 1UL << 60;
  // Reserved bits 63:15 and 12, and high access to a natural-width field.
  for (u64 invalid : {0x100002010UL, 0xa010UL, 0x3010UL, 0x681fUL}) {
    m.zGPR.data[0] = invalid;
    m.zvmcs.zvm_instruction_error = 0;
    ASSERT_EQ(run_one(m, {0x0f,0x79,0xc1}), RUN_OK);
    ASSERT_EQ(m.zvmcs.zvm_instruction_error, 12);
    ASSERT_EQ(offset, 0xabcdef0176543210);
    ASSERT_EQ(run_one(m, {0x0f,0x78,0x07}), RUN_OK); // unsupported before store
    ASSERT_TRUE(m.zZF && !m.zCF);
  }
  m.zGPR.data[0] = 0x2401; // high half of guest physical address
  ASSERT_EQ(run_one(m, {0x0f,0x79,0xc1}), RUN_OK);
  ASSERT_EQ(m.zvmcs.zvm_instruction_error, 13);
  m.zGPR.data[0] = 0x681f; // guest RIP has no high-half encoding
  ASSERT_EQ(run_one(m, {0x0f,0x79,0x07}), RUN_FAULTED);
  ASSERT_EQ(m.zfault_vector, 13);
  m.model_fini();
}

TEST(vmcs_operand_size) {
  for (bool db : {false, true}) {
    x86::Model m;
    init_vmx_model(m);
    const u8 cpuid[] = {0x0f,0xa2};
    setup_guest_vmcs(m, cpuid, sizeof(cpuid));
    m.zcur_mode = x86::zProtectedMode;
    m.zEFER = 0;
    m.zCR4 = (m.zCR4 & ~(1UL << 5)) | (1UL << 4); // PSE without PAE
    m.phys_mem.write32(0x1000, 0x83); // 4 MiB identity mapping
    m.zSegCache.data[x86::SEG_CS].zseg_l = 0;
    m.zSegCache.data[x86::SEG_CS].zseg_db = db;
    m.zSegCache.data[x86::SEG_DS].zseg_base = DATA_ADDR;
    m.zGPR.data[7] = 0;
    m.zGPR.data[0] = 0x2010;
    m.phys_mem.write64(DATA_ADDR, 0xaabbccdd12345678);
    auto &offset = m.zvmcs.ztsc_offset;
    offset = ~0UL;
    u8 rm = db ? 7 : 5; // [edi] or [di]
    ASSERT_EQ(run_one(m, {0x0f,0x79,rm}), RUN_OK);
    ASSERT_EQ(offset, 0x12345678);
    m.zGPR.data[0] = 0x2011;
    m.zGPR.data[1] = 0x76543210;
    ASSERT_EQ(run_one(m, {0x0f,0x79,0xc1}), RUN_OK);
    ASSERT_EQ(offset, 0x7654321012345678);
    ASSERT_EQ(run_one(m, {0x0f,0x78,rm}), RUN_OK);
    ASSERT_EQ(m.phys_mem.read64(DATA_ADDR), 0xaabbccdd76543210);

    // The pointer is always m64, and INVEPT uses the entire 32-bit
    // type register even when a 16-bit code segment selects [di].
    ASSERT_EQ(run_one(m, {0x0f,0xc7,u8(0x38 | rm)}), RUN_OK); // VMPTRST
    ASSERT_EQ(m.phys_mem.read64(DATA_ADDR), VMCS_REGION);
    m.phys_mem.write64(DATA_ADDR, 0x18);
    m.phys_mem.write64(DATA_ADDR + 8, 0);
    m.zGPR.data[0] = 1;
    ASSERT_EQ(run_one(m, {0x66,0x0f,0x38,0x80,rm}), RUN_OK);
    ASSERT_TRUE(!m.zCF && !m.zZF);
    m.zGPR.data[0] = 0x10001;
    ASSERT_EQ(run_one(m, {0x66,0x0f,0x38,0x80,rm}), RUN_OK);
    ASSERT_EQ(m.zvmcs.zvm_instruction_error, 28);
    m.zvmcs.zvm_instruction_error = 0;
    ASSERT_EQ(run_one(m, {0x66,0x0f,0x38,0x81,rm}), RUN_OK); // INVVPID
    ASSERT_TRUE(!m.zCF && m.zZF);
    ASSERT_EQ(m.zvmcs.zvm_instruction_error, 28);
    m.model_fini();
  }
}

TEST(vmcs_np_prefix) {
  for (u8 prefix : {0x66,0xf2,0xf3}) {
    for (u8 op : {0x78,0x79}) {
      x86::Model m;
      init_vmx_model(m);
      m.zhas_sse4a = false;
      m.zin_vmx_root = true;
      ASSERT_EQ(run_one(m, {prefix,0x0f,op,0xc1}), RUN_FAULTED);
      ASSERT_EQ(m.zfault_vector, 6);
      m.model_fini();
    }
  }
}

TEST(nmi_exit_with_if_clear) {
  x86::Model model;
  init_vmx_model(model);
  const u8 guest[] = {0x90};
  setup_guest_vmcs(model, guest, sizeof(guest));
  auto &v = model.zvmcs;
  v.zpin_based_controls = PIN_DEFAULT1 | 1U << 3; // NMI exiting alone
  v.zguest_rflags = 2;
  const u8 launch[] = {0x0f, 0x01, 0xc2};
  ASSERT_EQ(run_code(model, CODE_ADDR, launch, sizeof(launch), 1), RUN_OK);
  ASSERT_TRUE(model.zin_vmx_non_root);
  model.zsystem_mode = true;
  model.znmi_pending = true;
  model.zstep(UNIT);
  ASSERT_TRUE(!model.zin_vmx_non_root);
  ASSERT_TRUE(!model.znmi_pending && model.znmi_blocked);
  ASSERT_EQ(v.zexit_reason, 0U);
  ASSERT_EQ(v.zexit_interruption_info, 0x80000202U);
  ASSERT_EQ(v.zguest_rip, GUEST_CODE);
  model.model_fini();
}

// SDM Vol.3C §§28.1, 30.2.1, Tables 30-9, 30-14, 30-15.
// Interception precedes a privilege fault and the [rdi-8] access.
// Compare only defined bits, including the register numbers on 0F 78/79.
TEST(vmx_guest_intercepts) {
  constexpr u32 mem = (7U << 23) | (1U << 22) | (3U << 15) | (2U << 7);
  constexpr u32 reg = (8U << 28) | (1U << 10) | (9U << 3);
  struct Case {
    std::initializer_list<u8> bytes;
    u32 reason, mask = 0, info = 0;
    u64 disp = 0;
  };
  const Case cases[] = {
    {{0x0f,0x01,0xc1}, 18}, // VMCALL
    {{0x0f,0x01,0xc2}, 20}, // VMLAUNCH
    {{0x0f,0x01,0xc3}, 24}, // VMRESUME
    {{0x0f,0x01,0xc4}, 26}, // VMXOFF
    {{0x66,0x0f,0xc7,0x77,0xf8}, 19, 0x0fc38780, mem, u64(-8)}, // VMCLEAR
    {{0x0f,0xc7,0x77,0xf8}, 21, 0x0fc38780, mem, u64(-8)},      // VMPTRLD
    {{0x0f,0xc7,0x7f,0xf8}, 22, 0x0fc38780, mem, u64(-8)},      // VMPTRST
    {{0xf3,0x0f,0xc7,0x77,0xf8}, 27, 0x0fc38780, mem, u64(-8)}, // VMXON
    {{0x45,0x0f,0x78,0xc1}, 23, 0xf0000478, reg}, // VMREAD r9,r8
    {{0x45,0x0f,0x79,0xc1}, 25, 0xf0000478, reg}, // VMWRITE r8,r9
    {{0x0f,0x78,0x4f,0xf8}, 23, 0xffc38780, mem | (1U << 28), u64(-8)},
    {{0x0f,0x79,0x4f,0xf8}, 25, 0xffc38780, mem | (1U << 28), u64(-8)},
    {{0x66,0x0f,0x38,0x80,0x4f,0xf8}, 50, 0xffc38780, mem | (1U << 28), u64(-8)},
  };
  for (const auto &t : cases) {
    x86::Model m;
    init_vmx_model(m);
    setup_guest_vmcs(m, t.bytes.begin(), t.bytes.size());
    auto &v = m.zvmcs;
    v.zguest_cs_selector |= 3;
    v.zguest_ss_selector |= 3;
    v.zguest_cs_access |= 0x60;
    v.zguest_ss_access |= 0x60;
    for (int p : {0x1000,0x2000,0x3008})
      m.phys_mem.write64(p, m.phys_mem.read64(p) | 4);
    m.zGPR.data[7] = 1UL << 60;
    const u8 launch[] = {0x0f,0x01,0xc2,0xf4};
    ASSERT_EQ(run_code(m, CODE_ADDR, launch, sizeof(launch), 3), RUN_HALTED);
    ASSERT_EQ(v.zexit_reason, t.reason);
    ASSERT_EQ(v.zguest_rip, GUEST_CODE);
    ASSERT_EQ(v.zexit_instr_length, t.bytes.size());
    ASSERT_EQ(v.zexit_qualification, t.disp);
    ASSERT_EQ(v.zexit_instr_info & t.mask, t.info);
    m.model_fini();
  }
}

// INVEPT checks type before memory and validates EPTP only for type 1.
TEST(invept_operands) {
  x86::Model m;
  init_vmx_model(m);
  const u8 cpuid[] = {0x0f,0xa2};
  setup_guest_vmcs(m, cpuid, sizeof(cpuid));
  auto invept = [&] { return run_one(m, {0x66,0x0f,0x38,0x80,0x07}); };
  m.zGPR.data[0] = (1UL << 32) | 2;
  m.zGPR.data[7] = 1UL << 60;
  ASSERT_EQ(invept(), RUN_OK);
  ASSERT_TRUE(m.zZF && !m.zCF);
  ASSERT_EQ(m.zvmcs.zvm_instruction_error, 28);
  m.zGPR.data[7] = DATA_ADDR;
  m.phys_mem.write64(DATA_ADDR + 8, 0);
  for (u64 eptp : {0x18UL, 0x401eUL, 0x19UL, 0x26UL, 0x5eUL, 0x9eUL, (1UL << 39) | 0x1e}) {
    m.phys_mem.write64(DATA_ADDR, eptp);
    m.zGPR.data[0] = 1;
    ASSERT_EQ(invept(), RUN_OK);
    ASSERT_EQ(m.zCF, 0);
    ASSERT_EQ(m.zZF, eptp != 0x18 && eptp != 0x401e);
    m.zGPR.data[0] = 2;
    ASSERT_EQ(invept(), RUN_OK);
    ASSERT_TRUE(!m.zCF && !m.zZF);
  }
  m.zvmcs.zprimary_proc_controls = PROC_DEFAULT1 | 1U << 31;
  m.zvmcs.zsecondary_proc_controls = 2;
  m.zvmcs.zept_pointer = 0x5e;
  ASSERT_EQ(run_one(m, {0x0f,0x01,0xc2}), RUN_OK);
  ASSERT_EQ(m.zvmcs.zvm_instruction_error, 7);
  m.zGPR.data[7] = 1UL << 60;
  ASSERT_EQ(invept(), RUN_FAULTED); // type 2 still reads m128
  ASSERT_EQ(m.zfault_vector, 13);
  m.model_fini();
}

// SDM Vol. 3C §§35.4.1 and 35.5. With no SEAM support, even
// TDCALL and SEAMCALL in VMX non-root operation give #UD.
TEST(seam_unavailable) {
  x86::Model m;
  init_vmx_model(m);
  m.zGPR.data[1] = 0xfe;  // IA32_MTRRCAP.SEAMRR
  ASSERT_EQ(run_one(m, {0x0f,0x32}), RUN_OK);
  ASSERT_EQ(m.zGPR.data[0] & (1UL << 15), 0UL);
  for (int p : {0x1000,0x2000,0x3000})
    m.phys_mem.write64(p, m.phys_mem.read64(p) | 4);  // allow CPL 3 fetches
  for (bool guest : {false, true}) for (int cpl : {0, 3}) {
    m.zin_vmx_root = !guest;
    m.zin_vmx_non_root = guest;
    m.zcur_cpl = cpl;
    for (u8 op : {0xcc,0xcd,0xce,0xcf}) {  // TDCALL, SEAMRET, SEAMOPS, SEAMCALL
      m.zGPR.data[0] = 0x80000000000000abUL;
      m.zwrite_rflags(0xcd7);
      ASSERT_EQ(run_one(m, {0x66,0x0f,0x01,op}), RUN_FAULTED);
      ASSERT_EQ(m.zfault_vector, 6);
      ASSERT_EQ(m.zRIP, CODE_ADDR);
      ASSERT_EQ(m.zread_rflags(UNIT), 0x10cd7UL);  // RF set on fault
      ASSERT_EQ(m.zGPR.data[0], 0x80000000000000abUL);
      ASSERT_EQ(m.zin_vmx_root, !guest);
      ASSERT_EQ(m.zin_vmx_non_root, guest);
    }
  }
  m.model_fini();
}

TEST(vmx_unsupported_forms) {
  for (int i = 0; i < 4; i++) {
    x86::Model m;
    init_vmx_model(m);
    m.zin_vmx_root = true;
    if (i == 0) m.zin_vmx_root = false;
    m.zcur_cpl = i == 0 ? 3 : 0;
    for (int p : {0x1000,0x2000,0x3000})
      m.phys_mem.write64(p, m.phys_mem.read64(p) | 4);
    m.zGPR.data[7] = 1UL << 60;
    int result = i == 0 ? run_one(m, {0x66,0x0f,0x38,0x80,0x07}) : // outside VMX
                 i == 1 ? run_one(m, {0x66,0x0f,0x38,0x80,0xc0}) : // register
                 i == 2 ? run_one(m, {0x66,0x0f,0x38,0x81,0xc0}) : // INVVPID register
                          run_one(m, {0x0f,0x01,0xd4});            // VMFUNC in root
    ASSERT_EQ(result, RUN_FAULTED);
    ASSERT_EQ(m.zfault_vector, 6);
    m.model_fini();
  }
}

// SDM Vol.3D Tables B-4, B-6, B-7, B-10 and B-13. Exercise adjacent
// fields together so aliases and lost state across VMCLEAR are visible.
TEST(vmcs_profile_fields) {
  x86::Model m;
  init_vmx_model(m);
  const u8 cpuid[] = {0x0f,0xa2};
  setup_guest_vmcs(m, cpuid, sizeof(cpuid));
  const u16 fields[] = {0x2006, 0x2008, 0x200a, 0x200c, 0x202c, 0x2808,
                        0x280a, 0x280c, 0x280e, 0x2810, 0x2c04, 0x4828};
  for (u64 f : fields) {
    m.zGPR.data[0] = f;
    m.zGPR.data[1] = (f << 32) | f;
    ASSERT_EQ(run_one(m, {0x0f,0x79,0xc1}), RUN_OK);
    ASSERT_TRUE(!m.zCF && !m.zZF);
  }
  ASSERT_EQ(m.zvmcs.zexit_msr_store_addr, 0x200600002006UL);
  ASSERT_EQ(m.zvmcs.zexit_msr_load_addr, 0x200800002008UL);
  ASSERT_EQ(m.zvmcs.zentry_msr_load_addr, 0x200a0000200aUL);
  m.zGPR.data[7] = DATA_ADDR;
  m.phys_mem.write64(DATA_ADDR, VMCS_REGION);
  ASSERT_EQ(run_one(m, {0x66,0x0f,0xc7,0x37}), RUN_OK);
  ASSERT_TRUE(!m.zCF && !m.zZF);
  ASSERT_EQ(run_one(m, {0x0f,0xc7,0x37}), RUN_OK);
  ASSERT_TRUE(!m.zCF && !m.zZF);
  for (u64 f : fields) {
    m.zGPR.data[0] = f;
    m.zGPR.data[1] = ~0UL;
    ASSERT_EQ(run_one(m, {0x0f,0x78,0xc1}), RUN_OK);
    ASSERT_TRUE(!m.zCF && !m.zZF);
    ASSERT_EQ(m.zGPR.data[1], f == 0x4828 ? f : (f << 32) | f);
  }
  m.zvmcs.zguest_linear_address = 0x1234567;
  for (u64 f = 0x6402; f <= 0x640a; f += 2) {
    m.zGPR.data[0] = f;
    ASSERT_EQ(run_one(m, {0x0f,0x78,0xc1}), RUN_OK);
    ASSERT_TRUE(!m.zCF && !m.zZF);
    // I/O RCX through RIP are undefined on ordinary exits.
    if (f == 0x640a) ASSERT_EQ(m.zGPR.data[1], 0x1234567);
    ASSERT_EQ(run_one(m, {0x0f,0x79,0xc1}), RUN_OK);
    ASSERT_EQ(m.zvmcs.zvm_instruction_error, 13);
  }
  m.zGPR.data[1] = 0x48a; // IA32_VMX_VMCS_ENUM[9:1]
  ASSERT_EQ(run_one(m, {0x0f,0x32}), RUN_OK);
  ASSERT_EQ(m.zGPR.data[0], 0x2c);
  m.model_fini();
}

// Structurally well-formed encodings of absent fields still fail.
// Include virtual-interrupt delivery, shadowing, the preemption timer,
// CET, PML and an index above IA32_VMX_VMCS_ENUM.
TEST(vmcs_unsupported_fields) {
  x86::Model m;
  init_vmx_model(m);
  const u8 cpuid[] = {0x0f,0xa2};
  setup_guest_vmcs(m, cpuid, sizeof(cpuid));
  for (u64 f : {0x0002,0x0812,0x200e,0x201c,0x201d,0x2026,0x2034,
                0x2820,0x4020,0x482e,0x4830,0x6828,0x6c18}) {
    m.zGPR.data[0] = f;
    m.zGPR.data[1] = 0xabcdef;
    ASSERT_EQ(run_one(m, {0x0f,0x78,0xc1}), RUN_OK);
    ASSERT_TRUE(m.zZF && !m.zCF);
    ASSERT_EQ(m.zvmcs.zvm_instruction_error, 12);
    ASSERT_EQ(m.zGPR.data[1], 0xabcdef);
    ASSERT_EQ(run_one(m, {0x0f,0x79,0xc1}), RUN_OK);
    ASSERT_TRUE(m.zZF && !m.zCF);
    ASSERT_EQ(m.zvmcs.zvm_instruction_error, 12);
  }
  m.model_fini();
}

// Vol.3C §29.2.1.1. Presence of the secondary control MSR does not
// enable every bit. An inactive field is ignored even when nonzero.
TEST(vmentry_control_dependencies) {
  x86::Model m;
  init_vmx_model(m);
  const u8 cpuid[] = {0x0f,0xa2};
  setup_guest_vmcs(m, cpuid, sizeof(cpuid));
  auto &v = m.zvmcs;
  for (int i = 0; i < 6; i++) {
    v.zpin_based_controls = PIN_DEFAULT1 | (i == 0 ? 1U << 6 : 0); // preemption timer
    v.zprimary_proc_controls = PROC_DEFAULT1 | (i == 1 ? 1U << 17 : 1U << 31); // tertiary
    v.zvm_function_controls = i == 2 ? 2 : 0; // VM function 1
    v.zsecondary_proc_controls = i == 2 ? 1U << 13 : // VM functions
                                 i == 3 ? 1U << 14 : // shadowing
                                 i == 4 ? 1U << 5 :  // VPID = 0
                                 i == 5 ? 1U << 7 : 0; // unrestricted without EPT
    v.zvm_instruction_error = 0;
    ASSERT_EQ(run_one(m, {0x0f,0x01,0xc2}), RUN_OK);
    ASSERT_EQ(v.zvm_instruction_error, 7);
    ASSERT_TRUE(m.zZF && !m.zCF && !m.zin_vmx_non_root);
  }
  v.zprimary_proc_controls = PROC_DEFAULT1;
  v.zsecondary_proc_controls = ~0U;
  ASSERT_TRUE(m.zcheck_vmentry_controls(UNIT));
  v.zprimary_proc_controls = PROC_DEFAULT1 | 1U << 31;
  v.zsecondary_proc_controls = 1U << 5;
  v.zvpid = 1;
  ASSERT_TRUE(m.zcheck_vmentry_controls(UNIT));
  m.model_fini();
}

// SDM Vol.3C §29.2.1. Check both ends of active physical ranges.
TEST(vmentry_physical_ranges) {
  x86::Model m;
  init_vmx_model(m);
  const u8 cpuid[] = {0x0f,0xa2};
  setup_guest_vmcs(m, cpuid, sizeof(cpuid));
  auto &v = m.zvmcs;
  constexpr u64 limit = 1UL << 39;
  v.zio_bitmap_a = v.zmsr_bitmap = limit;
  ASSERT_TRUE(m.zcheck_vmentry_controls(UNIT));
  v.zprimary_proc_controls = PROC_DEFAULT1 | 1U << 25;
  ASSERT_TRUE(!m.zcheck_vmentry_controls(UNIT));
  v.zprimary_proc_controls = PROC_DEFAULT1 | 1U << 28;
  ASSERT_TRUE(!m.zcheck_vmentry_controls(UNIT));
  v.zprimary_proc_controls = PROC_DEFAULT1;
  for (auto [addr, count] : {
         std::pair{&v.zentry_msr_load_addr, &v.zentry_msr_load_count},
         std::pair{&v.zexit_msr_load_addr, &v.zexit_msr_load_count},
         std::pair{&v.zexit_msr_store_addr, &v.zexit_msr_store_count}}) {
    *addr = limit + 1;
    ASSERT_TRUE(m.zcheck_vmentry_controls(UNIT)); // count zero
    *count = 1;
    for (auto invalid : {limit, 8UL, ~15UL}) {
      *addr = invalid;
      ASSERT_TRUE(!m.zcheck_vmentry_controls(UNIT));
    }
    *addr = limit - 16;
    ASSERT_TRUE(m.zcheck_vmentry_controls(UNIT));
    *count = 2;
    ASSERT_TRUE(!m.zcheck_vmentry_controls(UNIT));
    *count = 0;
  }
  m.model_fini();
}

// A CR3 match just outside the active range still exits (§27.6.7).
TEST(cr3_target_count) {
  for (u32 count : {3,4}) {
    x86::Model m;
    init_vmx_model(m);
    const u8 guest[] = {0x0f,0x22,0xd8,0x0f,0xa2}; // mov cr3,rax; cpuid
    setup_guest_vmcs(m, guest, sizeof(guest));
    m.zGPR.data[1] = 0x485; // IA32_VMX_MISC
    ASSERT_EQ(run_one(m, {0x0f,0x32}), RUN_OK);
    ASSERT_EQ((m.zGPR.data[0] >> 16) & 511, 4);
    m.zvmcs.zprimary_proc_controls = PROC_DEFAULT1 | 1U << 15;
    m.zvmcs.zcr3_target_count = count;
    m.zGPR.data[0] = m.zvmcs.zcr3_target_3 = m.zvmcs.zguest_cr3;
    const u8 launch[] = {0x0f,0x01,0xc2,0xf4};
    ASSERT_EQ(run_code(m, CODE_ADDR, launch, sizeof(launch)), RUN_HALTED);
    ASSERT_EQ(m.zvmcs.zexit_reason, count == 4 ? 10 : 28);
    ASSERT_EQ(m.zvmcs.zguest_rip, GUEST_CODE + (count == 4 ? 3 : 0));
    m.model_fini();
  }
}

// Disabled XSAVES and XRSTORS raise #UD before CR0.TS can raise #NM.
// The secondary bit is ignored when the primary enable is clear.
TEST(xsaves_guest_controls) {
  for (u8 op : {0x1f,0x2f}) for (unsigned setting = 0; setting < 3; setting++) {
    x86::Model m;
    init_vmx_model(m);
    const u8 guest[] = {0x0f,0xc7,op}; // [rdi]
    setup_guest_vmcs(m, guest, sizeof(guest));
    m.zvmcs.zguest_cr4 |= 1U << 18;
    m.zvmcs.zguest_cr0 |= 8;
    m.zvmcs.zprimary_proc_controls = PROC_DEFAULT1 | (setting ? 1U << 31 : 0);
    m.zvmcs.zsecondary_proc_controls = setting == 1 ? 0 : 1U << 20;
    const u8 launch[] = {0x0f,0x01,0xc2,0xf4};
    ASSERT_EQ(run_code(m, CODE_ADDR, launch, sizeof(launch), 2), RUN_FAULTED);
    ASSERT_EQ(m.zRIP, GUEST_CODE);
    ASSERT_EQ(m.zfault_vector, setting == 2 ? 7 : 6);
    m.model_fini();
  }
}

int main() {
  printf("VMX tests:\n");
  run_test_vmxon_basic();
  run_test_vmx_cr4_fixed_bits();
  run_test_vmentry_fixed_bits();
  run_test_vmx_region_errors();
  run_test_vmx_precedence();
  run_test_vmentry_blocking();
  run_test_vmxon_no_vmxe();
  run_test_vmcs_write_read();
  run_test_vmlaunch_cpuid_exit();
  run_test_vmcall_exit();
  run_test_vmcall_in_root();
  run_test_vmxoff();
  run_test_vmcs_field_access();
  run_test_vmcs_operand_size();
  run_test_vmcs_np_prefix();
  run_test_vmx_guest_intercepts();
  run_test_nmi_exit_with_if_clear();
  run_test_invept_operands();
  run_test_seam_unavailable();
  run_test_vmx_unsupported_forms();
  run_test_vmcs_profile_fields();
  run_test_vmcs_unsupported_fields();
  run_test_vmentry_control_dependencies();
  run_test_vmentry_physical_ranges();
  run_test_cr3_target_count();
  run_test_xsaves_guest_controls();
  run_test_msr_vmx_basic();
  run_test_vmxon_feature_control_locked();
  run_test_vmxon_cr0_fixed_bits();
  run_test_rdpmc_controls();
  run_test_waitpkg_controls();
  run_test_rdtscp_controls();
  run_test_hlt_exit();
  run_test_machine_status_exits();
  run_test_clts_exits();
  run_test_mov_cr_shadow();
  run_test_mov_cr3_exits();
  run_test_smsw_read_shadow();
  run_test_smsw_compat_shadow();
  run_test_pause_exiting();
  run_test_invalidation_exits();
  run_test_io_exit();
  run_test_io_exit_permission();
  run_test_vmresume();
  run_test_tsc_offset();
  run_test_msr_bitmap();
  run_test_cr8_load_exit();
  run_test_cr8_store_exit();
  run_test_cr3_store_exit();
  run_test_cr3_load_targets();
  run_test_tpr_shadow();
  run_test_tpr_shadow_entry_checks();
  run_test_guest_cr_entry_failure();
  run_test_exception_bitmap_exit();
  run_test_vm_exit_resets_dr7();
  run_test_guest_triple_fault_exit();
  run_test_injected_event_ignores_exception_bitmap();
  run_test_injected_event_delivery_fault_exits();
  run_test_vmentry_control_and_host_checks();
  run_test_exception_bitmap_event_types();
  run_test_page_fault_exit_keeps_cr2();
  run_test_interrupt_window_exit();
  run_test_cr0_guest_host_mask();
  run_test_vmcs_active_slots();
  run_test_vm_entry_exit_flush_tlb();
  run_test_wrmsr_bitmap();
  run_test_vm86_guest_entry_and_exit();
  run_test_vmexit_host_segments();
  run_test_vm86_guest_segment_checks();
  run_test_ept_misconfig_exit();
  run_test_vmx_structures_bypass_ept();
  run_test_monitor_trap_flag();
  run_test_pae_guest_pdptes_from_vmcs();
  run_test_entry_msr_load_invalid_header();
  run_test_entry_msr_load_efer_fails();
  run_test_vmread_vmwrite_32bit();
  printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
  return tests_failed > 0 ? 1 : 0;
}
