// System Management Mode tests.  An SMI (here a write to the APM control
// port 0B2H) saves the processor state in the SMRAM state save map, whose
// fields lie at SMBASE + 8000H + offset (SDM Vol.3C §34.4.1 and Table 34-3;
// §34.3.1: "from [SMBASE + FE00H] to [SMBASE + FFFFH]"), and starts the SMI
// handler at SMBASE + 8000H; RSM restores the saved state.  A new value
// written to the SMBASE field (offset 7EF8H) by the handler relocates both
// the handler and the state save area (§34.11).

#include "sail_x86_model.h"
#include "x86-helpers.h"
#include <cassert>
#include <cstdio>
#include <cstring>

static const u64 SMBASE_DEFAULT = 0x30000;  // the reset value
static const u64 CODE_ADDR = 0x10000;       // CS 1000H, offset 0

// Real mode with 4 MiB of RAM.  The SMI handler runs in SMM's real-address
// environment. RSM restores the saved segment caches.
static void init_model(x86::Model &model) {
  model.model_init();
  model.zinitializze_registers(UNIT);
  enable_all_features(model);

  model.zsystem_mode = true;
  model.za20_enabled = true;
  model.zcur_mode = x86::zRealMode;
  model.zcur_cpl = 0;
  model.zCR0 = (1UL << 4);  // ET
  model.zCR4 = 0;
  model.zEFER = 0;
  assert(model.phys_mem.init(4 * 1024 * 1024));

  for (int i = 0; i < 16; i++)
    model.zGPR.data[i] = 0;
  model.zGPR.data[4] = 0x8000;  // SP

  for (int i = 0; i < 6; i++) {
    model.zSegReg.data[i] = 0;
    model.zSegCache.data[i].zseg_base = 0;
    model.zSegCache.data[i].zseg_limit = 0xFFFF;
    model.zSegCache.data[i].zseg_present = 1;
    model.zSegCache.data[i].zseg_s = 1;
    model.zSegCache.data[i].zseg_type = 0x3;
    model.zSegCache.data[i].zseg_dpl = 0;
    model.zSegCache.data[i].zseg_db = 0;
    model.zSegCache.data[i].zseg_l = 0;
    model.zSegCache.data[i].zseg_g = 0;
  }
  model.zSegReg.data[x86::SEG_CS] = CODE_ADDR >> 4;
  model.zSegCache.data[x86::SEG_CS].zseg_base = CODE_ADDR;
  model.zSegCache.data[x86::SEG_CS].zseg_type = 0xB;

  model.zGDTR_base = 0;
  model.zGDTR_limit = 0;
  model.zIDTR_base = 0;
  model.zIDTR_limit = 0x3FF;
  model.zsmbase = SMBASE_DEFAULT;

  // This platform gates APMC SMIs through both PIIX4 enables. Firmware
  // normally programs these before using port B2; the test has no BIOS.
  model.z__port_out32(0xCF8, 0x80000B58);
  model.z__port_out32(0xCFC, 0x02000000);  // DEVACTB.APMC_EN
  model.z__port_out8(model.pci.pm_base() + 0x28, 1);  // GLBCTL.SMI_EN
}

enum RunResult { RUN_OK = 0, RUN_HALTED = 1, RUN_FAULTED = 2 };

// Run code at CS:0 until HLT or a fault.
static int run_code(x86::Model &model, const u8 *code, size_t len, u64 max_insns = 100) {
  model.phys_mem.write_bytes(CODE_ADDR, code, len);
  model.zRIP = 0;
  for (u64 count = 0; count < max_insns; count++) {
    model.zstep(UNIT);
    if (model.zfault_pending) return RUN_FAULTED;
    if (model.zsystem_state == x86::zSysHalted) return RUN_HALTED;
  }
  return RUN_OK;
}

static int tests_passed = 0;
static int tests_failed = 0;

#define TEST(name) \
  static void test_##name(); \
  static void run_test_##name() { \
    printf("  %-50s", #name); \
    fflush(stdout); \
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
           __FILE__, __LINE__, #a, (unsigned long)_a, (unsigned long)_b); \
    tests_failed++; \
    return; \
  } \
} while(0)

// =========================================================================
// Tests
// =========================================================================

TEST(smi_saves_state_at_smbase_plus_8000h) {
  x86::Model model;
  init_model(model);

  // SMI handler at SMBASE + 8000H: RSM
  static const u8 handler[] = { 0x0F, 0xAA };
  model.phys_mem.write_bytes(SMBASE_DEFAULT + 0x8000, handler, sizeof(handler));

  static const u8 code[] = {
    0xB8, 0x34, 0x12,   // mov ax, 1234h
    0xE6, 0xB2,         // out 0B2h, al      (SMI before the next instruction)
    0xBB, 0x78, 0x56,   // mov bx, 5678h
    0xF4,               // hlt
  };
  ASSERT_EQ(run_code(model, code, sizeof(code)), RUN_HALTED);

  // The program resumed after the handler's RSM and ran to the HLT.
  ASSERT_EQ((u64)model.zGPR.data[0], 0x1234UL);
  ASSERT_EQ((u64)model.zGPR.data[3], 0x5678UL);
  ASSERT_EQ((u64)model.zin_smm, 0UL);
  ASSERT_EQ((u64)model.zsmbase, SMBASE_DEFAULT);

  // The state save map lies at SMBASE + 8000H + offset (Table 34-3): the
  // RIP of the instruction after OUT, RAX, CS, the SMM revision identifier
  // (Intel 64 format) and the SMBASE field.
  const u64 state = SMBASE_DEFAULT + 0x8000;
  ASSERT_EQ(model.phys_mem.read64(state + 0x7FD8), 5UL);
  ASSERT_EQ(model.phys_mem.read64(state + 0x7F5C), 0x1234UL);
  ASSERT_EQ(model.phys_mem.read32(state + 0x7FAC) & 0xFFFF, CODE_ADDR >> 4);
  ASSERT_EQ(model.phys_mem.read32(state + 0x7EFC) & 0xFFFF, 0x0064UL);
  ASSERT_EQ(model.phys_mem.read32(state + 0x7EF8), SMBASE_DEFAULT);

  // Nothing was written at SMBASE + offset, the 32-KByte-lower location the
  // model used to save to.
  ASSERT_EQ(model.phys_mem.read64(SMBASE_DEFAULT + 0x7FD8), 0UL);
  ASSERT_EQ(model.phys_mem.read64(SMBASE_DEFAULT + 0x7F5C), 0UL);
}

TEST(smbase_relocation_moves_handler_and_save_area) {
  x86::Model model;
  init_model(model);

  const u64 NEW_SMBASE = 0x40000;
  // First handler (at 30000H + 8000H): store 40000H in the SMBASE field at
  // CS:FEF8H (CS base is SMBASE in SMM) and RSM.  Second handler (at
  // 40000H + 8000H): RSM.
  static const u8 handler1[] = {
    0x2E, 0xC7, 0x06, 0xF8, 0xFE, 0x00, 0x00,   // mov word [cs:0FEF8h], 0000h
    0x2E, 0xC7, 0x06, 0xFA, 0xFE, 0x04, 0x00,   // mov word [cs:0FEFAh], 0004h
    0x0F, 0xAA,                                 // rsm
  };
  static const u8 handler2[] = { 0x0F, 0xAA };
  model.phys_mem.write_bytes(SMBASE_DEFAULT + 0x8000, handler1, sizeof(handler1));
  model.phys_mem.write_bytes(NEW_SMBASE + 0x8000, handler2, sizeof(handler2));

  static const u8 code[] = {
    0xB8, 0x34, 0x12,   // mov ax, 1234h
    0xE6, 0xB2,         // out 0B2h, al      (first SMI: relocates SMBASE)
    0xB8, 0xCD, 0xAB,   // mov ax, 0ABCDh
    0xE6, 0xB2,         // out 0B2h, al      (second SMI: handler at the new base)
    0xBB, 0x78, 0x56,   // mov bx, 5678h
    0xF4,               // hlt
  };
  ASSERT_EQ(run_code(model, code, sizeof(code)), RUN_HALTED);

  ASSERT_EQ((u64)model.zGPR.data[0], 0xABCDUL);
  ASSERT_EQ((u64)model.zGPR.data[3], 0x5678UL);
  ASSERT_EQ((u64)model.zin_smm, 0UL);
  ASSERT_EQ((u64)model.zsmbase, NEW_SMBASE);

  // The first SMI saved at the default base, the second at the new one.
  ASSERT_EQ(model.phys_mem.read64(SMBASE_DEFAULT + 0x8000 + 0x7F5C), 0x1234UL);
  ASSERT_EQ(model.phys_mem.read64(SMBASE_DEFAULT + 0x8000 + 0x7FD8), 5UL);
  ASSERT_EQ(model.phys_mem.read64(NEW_SMBASE + 0x8000 + 0x7F5C), 0xABCDUL);
  ASSERT_EQ(model.phys_mem.read64(NEW_SMBASE + 0x8000 + 0x7FD8), 10UL);
  ASSERT_EQ(model.phys_mem.read32(NEW_SMBASE + 0x8000 + 0x7EF8), NEW_SMBASE);
}

TEST(smi_preserves_mp_and_clears_em) {
  x86::Model model;
  init_model(model);
  model.zCR0 = 0x1e;  // ET, TS, EM, MP
  model.zdeliver_smi(UNIT);
  ASSERT_EQ(model.zCR0, 0x12UL);
  ASSERT_EQ(model.phys_mem.read64(SMBASE_DEFAULT + 0xfff8), 0x1eUL);
  model.model_fini();
}

// APM Vol. 2 §15.16.1 invalidates all translations on SMI and RSM.
// Install the page tables directly so MOV CR's own flush cannot
// accidentally satisfy either check.
static void smm_translation(x86::Model &m, u64 cr3) {
  m.zCR0 = 0x80000011;
  m.zCR3 = cr3;
  m.zCR4 = 0x20;
  m.zEFER = 0x500;
  m.zcur_mode = x86::zLongMode;
  m.zSegCache.data[x86::SEG_CS].zseg_l = 1;
  m.zSegCache.data[x86::SEG_CS].zseg_base = 0;
  m.phys_mem.write64(cr3, (cr3 + 0x1000) | 3);
  m.phys_mem.write64(cr3 + 0x1000, (cr3 + 0x2000) | 3);
  m.phys_mem.write64(cr3 + 0x2000, cr3 == 0x1000 ? 0x83 : 0x200083);
}

TEST(smi_invalidates_translations) {
  for (auto vendor : {x86::zVendor_Intel, x86::zVendor_AMD}) {
    x86::Model m;
    init_model(m);
    m.zvendor = vendor;
    smm_translation(m, 0x1000);
    ASSERT_EQ(m.ztranslate_addr(0x9123, x86::zPT_Read), 0x9123);
    m.zdeliver_smi(UNIT);
    smm_translation(m, 0x4000);
    ASSERT_EQ(m.ztranslate_addr(0x9123, x86::zPT_Read), 0x209123);
    m.model_fini();
  }
}

TEST(rsm_invalidates_translations) {
  for (auto vendor : {x86::zVendor_Intel, x86::zVendor_AMD}) {
    x86::Model m;
    init_model(m);
    m.zvendor = vendor;
    smm_translation(m, 0x1000);
    m.zdeliver_smi(UNIT);
    smm_translation(m, 0x4000);
    ASSERT_EQ(m.ztranslate_addr(0x9123, x86::zPT_Read), 0x209123);
    m.zexec_rsm(UNIT);
    ASSERT_EQ(m.zCR3, 0x1000);
    ASSERT_EQ(m.ztranslate_addr(0x9123, x86::zPT_Read), 0x9123);
    m.model_fini();
  }
}

// The handler changes PDPTE1. The interrupted program changes PDPTE2
// after RSM. INVLPG discards any translation for that address without
// reloading Intel's four PDPTE registers. A MOV to CR3 reloads them.
TEST(rsm_reloads_pae_root) {
  for (auto vendor : {x86::zVendor_Intel, x86::zVendor_AMD}) {
    x86::Model m;
    init_model(m);
    m.zvendor = vendor;
    m.zcur_mode = x86::zProtectedMode;
    m.zCR0 = 0x80000011;
    m.zCR3 = 0x1000;
    m.zCR4 = 0x20;
    auto &cs = m.zSegCache.data[x86::SEG_CS];
    cs.zseg_db = 1;
    m.zSegCache.data[x86::SEG_DS].zseg_limit = 0xffffffff;
    for (int i = 0; i < 4; i++) m.phys_mem.write64(0x1000 + 8 * i, 0x2001);
    m.phys_mem.write64(0x2000, 0x83);
    m.phys_mem.write64(0x4000, 0x200083);
    m.phys_mem.write32(0x120, 0x1111);
    m.phys_mem.write32(0x200120, 0x2222);

    static const u8 handler[] = {
      0x66,0xc7,0x06,8,0x10,1,0x40,0,0,     // mov dword [1008h],4001h
      0x0f,0xaa,                            // rsm
    };
    m.phys_mem.write_bytes(SMBASE_DEFAULT + 0x8000, handler, sizeof(handler));
    static const u8 code[] = {
      0x0f,0x20,0xd8,0x0f,0x22,0xd8,         // read and reload CR3
      0xe6,0xb2,                             // trigger SMI
      0x8b,0x1d,0x20,1,0,0x40,               // mov ebx,[40000120h]
      0xc7,0x05,0x10,0x10,0,0,1,0x40,0,0,   // mov dword [1010h],4001h
      0x0f,0x01,0x3d,0x20,1,0,0x80,          // invlpg [80000120h]
      0x8b,0x0d,0x20,1,0,0x80,               // mov ecx,[80000120h]
      0x0f,0x22,0xd8,                        // mov cr3,eax
      0x8b,0x15,0x20,1,0,0x80,               // mov edx,[80000120h]
      0xf4,
    };
    ASSERT_EQ(run_code(m, code, sizeof(code)), RUN_HALTED);
    ASSERT_EQ(m.zCR3, 0x1000);
    ASSERT_EQ((u32)m.zGPR.data[3], 0x2222);
    ASSERT_EQ((u32)m.zGPR.data[1], vendor == x86::zVendor_Intel ? 0x1111 : 0x2222);
    ASSERT_EQ((u32)m.zGPR.data[2], 0x2222);
    m.model_fini();
  }
}

// SDM Vol. 3C Tables 34-3 and 34-4. Only the live handler state
// is unspecified. Check the image and RSM without constraining it.
TEST(rsm_restores_saved_gprs_and_dr6) {
  x86::Model m;
  init_model(m);
  m.zvendor = x86::zVendor_Intel;
  constexpr u64 base = SMBASE_DEFAULT + 0x8000;
  constexpr u64 value = 0x1234567800000000;
  constexpr u64 status = 0xffff6ff3;
  for (unsigned i = 0; i < 16; i++) m.zGPR.data[i] = value + i;
  m.zDR6 = status;
  m.zdeliver_smi(UNIT);
  for (unsigned i = 0; i < 16; i++) {
    u64 offset = i < 8 ? 0x7f5c + i * 8 : 0x7f54 - (i - 8) * 8;
    ASSERT_EQ(m.phys_mem.read64(base + offset), value + i);
    m.zGPR.data[i] = 0;
  }
  ASSERT_EQ(m.phys_mem.read64(base + 0x7fd0), status);
  m.zDR6 = 0xffff0ff0;
  m.zexec_rsm(UNIT);
  for (unsigned i = 0; i < 16; i++) ASSERT_EQ(m.zGPR.data[i], value + i);
  ASSERT_EQ(m.zDR6, status);
  m.model_fini();
}

TEST(rsm_restores_mode_and_hidden_descriptors) {
  for (auto mode : {x86::zLongMode, x86::zCompatibilityMode, x86::zProtectedMode,
                    x86::zRealMode}) {
    x86::Model m;
    init_model(m);
    const bool ia32e = mode == x86::zLongMode || mode == x86::zCompatibilityMode;
    const bool real = mode == x86::zRealMode;
    m.zcur_mode = mode;
    m.zcur_cpl = real ? 0 : 3;
    m.zCR0 = real ? 0x10 : 0x80000011;
    m.zCR4 = ia32e ? 0x20 : 0;
    m.zEFER = ia32e ? 0x500 : 0;
    m.zRIP = 0x1234;
    // No descriptors in memory. RSM must restore the cached attributes,
    // including a base unrelated to the selector and the interrupted CS.L.
    m.zSegReg.data[x86::SEG_CS] = real ? 0x1000 : 0x23;
    auto &cs = m.zSegCache.data[x86::SEG_CS];
    cs.zseg_base = ia32e ? 0 : CODE_ADDR;
    cs.zseg_dpl = m.zcur_cpl;
    cs.zseg_l = mode == x86::zLongMode;
    cs.zseg_db = !real && !cs.zseg_l;
    auto &fs = m.zSegCache.data[x86::SEG_FS];
    const u64 fsbase = ia32e ? 0x123456789abcULL : 0x60000;
    fs.zseg_base = fsbase;
    fs.zseg_limit = 0x76543;
    fs.zseg_dpl = m.zcur_cpl;
    m.zGDTR_limit = 0x234;
    m.zIDTR_limit = 0x456;
    m.zLDTR = 0x58;
    m.zLDTR_base = ia32e ? 0x765432109abcULL : 0x32109abc;
    m.zLDTR_limit = 0x123;
    m.zLDTR_valid = true;
    m.zTR = 0x48;
    m.zTR_base = 0x6000;
    m.zTR_limit = 0x77;
    m.zTR_type = 0xb;
    m.zdeliver_smi(UNIT);

    // Use the handler's own tables before executing RSM.
    m.zGDTR_limit = m.zIDTR_limit = 0;
    m.zLDTR = m.zLDTR_base = m.zLDTR_limit = 0;
    m.zLDTR_valid = false;
    m.zTR = m.zTR_base = m.zTR_limit = m.zTR_type = 0;
    static const u8 rsm[] = {0x0f, 0xaa};
    m.phys_mem.write_bytes(SMBASE_DEFAULT + 0x8000, rsm, sizeof(rsm));
    m.zstep(UNIT);
    ASSERT_EQ(m.zfault_pending, false);
    ASSERT_EQ(m.zin_smm, false);
    ASSERT_EQ(m.zcur_mode, mode);
    ASSERT_EQ(m.zcur_cpl, real ? 0L : 3L);
    ASSERT_EQ(m.zRIP, 0x1234UL);
    const auto &restored_cs = m.zSegCache.data[x86::SEG_CS];
    ASSERT_EQ(restored_cs.zseg_base, ia32e ? 0UL : CODE_ADDR);
    ASSERT_EQ(restored_cs.zseg_l, u64(mode == x86::zLongMode));
    ASSERT_EQ(restored_cs.zseg_db, u64(!real && mode != x86::zLongMode));
    const auto &restored_fs = m.zSegCache.data[x86::SEG_FS];
    ASSERT_EQ(restored_fs.zseg_base, fsbase);
    ASSERT_EQ(restored_fs.zseg_limit, 0x76543UL);
    ASSERT_EQ(restored_fs.zseg_dpl, real ? 0L : 3L);
    ASSERT_EQ(m.zGDTR_limit, 0x234UL);
    ASSERT_EQ(m.zIDTR_limit, 0x456UL);
    ASSERT_EQ(m.zLDTR, 0x58UL);
    ASSERT_EQ(m.zLDTR_base, ia32e ? 0x765432109abcULL : 0x32109abcULL);
    ASSERT_EQ(m.zLDTR_limit, 0x123UL);
    ASSERT_EQ(m.zLDTR_valid, true);
    ASSERT_EQ(m.zTR, 0x48UL);
    ASSERT_EQ(m.zTR_base, 0x6000UL);
    ASSERT_EQ(m.zTR_limit, 0x77UL);
    ASSERT_EQ(m.zTR_type, 0xbUL);
    m.model_fini();
  }
}

TEST(rsm_restores_virtual_8086_context) {
  x86::Model model;
  init_model(model);
  model.zcur_mode = x86::zVirtual8086Mode;
  model.zcur_cpl = 3;
  model.zCR0 |= 1;
  model.zCR4 = 1;
  model.zRF = 1;
  model.zVIF = 1;
  model.zVIP = 1;
  model.zRIP = 0x1234;
  for (int i = 0; i < 6; i++) {
    model.zSegReg.data[i] = 0x1201 + i * 0x100;
    model.zSegCache.data[i].zseg_base = model.zSegReg.data[i] * 16;
    model.zSegCache.data[i].zseg_dpl = 3;
    model.zSegCache.data[i].zseg_type = 3;
  }
  const u64 flags = model.zread_rflags(UNIT);
  model.zdeliver_smi(UNIT);
  ASSERT_EQ(model.phys_mem.read64(SMBASE_DEFAULT + 0xffe8), flags);
  ASSERT_EQ((u64)model.zread_rflags(UNIT), 2UL);
  ASSERT_EQ(model.zcur_cpl, 0L);

  static const u8 rsm[] = {0x0f, 0xaa};
  model.phys_mem.write_bytes(SMBASE_DEFAULT + 0x8000, rsm, sizeof(rsm));
  model.zstep(UNIT);
  ASSERT_EQ(model.zfault_pending, false);
  ASSERT_EQ(model.zcur_mode, x86::zVirtual8086Mode);
  ASSERT_EQ(model.zcur_cpl, 3L);
  ASSERT_EQ((u64)model.zRIP, 0x1234UL);
  ASSERT_EQ((u64)model.zread_rflags(UNIT), flags);
  for (int i = 0; i < 6; i++) {
    const auto &seg = model.zSegCache.data[i];
    ASSERT_EQ(model.zSegReg.data[i], u64(0x1201 + i * 0x100));
    ASSERT_EQ(seg.zseg_base, u64(0x1201 + i * 0x100) * 16);
    ASSERT_EQ(seg.zseg_limit, 0xffffUL);
    ASSERT_EQ(seg.zseg_type, 3UL);
    ASSERT_EQ(seg.zseg_dpl, 3L);
    ASSERT_EQ(seg.zseg_db, 0UL);
  }
  model.model_fini();
}


TEST(rsm_restores_protected_mode_caches_and_cpl) {
  // RSM restores the hidden segment state and CPL as saved, without
  // reading the (here empty) GDT.
  x86::Model model;
  init_model(model);
  model.zcur_mode = x86::zProtectedMode;
  model.zcur_cpl = 3;
  model.zCR0 |= 1;
  model.zRIP = 0x40;
  for (int i = 0; i < 6; i++) {
    model.zSegReg.data[i] = 0x23;
    model.zSegCache.data[i].zseg_base = 0x50000;
    model.zSegCache.data[i].zseg_limit = 0xFFFFF;
    model.zSegCache.data[i].zseg_dpl = 3;
    model.zSegCache.data[i].zseg_db = 1;
  }
  model.zSegReg.data[x86::SEG_CS] = 0x1B;
  model.zSegCache.data[x86::SEG_CS].zseg_type = 0xB;
  model.zGDTR_limit = 0x2F;
  model.zIDTR_limit = 0x7FF;
  model.zTR = 0x28;
  model.zTR_base = 0x6000;
  model.zTR_limit = 0x67;
  model.zdeliver_smi(UNIT);

  static const u8 rsm[] = {0x0f, 0xaa};
  model.phys_mem.write_bytes(SMBASE_DEFAULT + 0x8000, rsm, sizeof(rsm));
  model.zstep(UNIT);
  ASSERT_EQ(model.zfault_pending, false);
  ASSERT_EQ(model.zcur_mode, x86::zProtectedMode);
  ASSERT_EQ(model.zcur_cpl, 3L);
  ASSERT_EQ((u64)model.zRIP, 0x40UL);
  ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_CS], 0x1BUL);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_CS].zseg_base, 0x50000UL);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_CS].zseg_db, 1UL);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_SS].zseg_dpl, 3UL);
  ASSERT_EQ((u64)model.zGDTR_limit, 0x2FUL);
  ASSERT_EQ((u64)model.zIDTR_limit, 0x7FFUL);
  ASSERT_EQ((u64)model.zTR, 0x28UL);
  ASSERT_EQ((u64)model.zTR_base, 0x6000UL);
}

// SDM Vol. 3C §34.8 and APM Vol. 2 §10.3.3. A pending NMI
// precedes the interrupted instruction unless it was already blocked.
TEST(rsm_pending_nmi) {
  for (auto vendor : {x86::zVendor_Intel, x86::zVendor_AMD}) {
    for (bool blocked : {false, true}) {
      x86::Model m;
      init_model(m);
      m.zvendor = vendor;
      m.znmi_blocked = blocked;
      m.zRIP = 0;
      m.phys_mem.write32(2 * 4, 0x10001234); // NMI -> 1000:1234
      m.phys_mem.write8(CODE_ADDR, 0x40); // inc ax
      m.zdeliver_smi(UNIT);
      m.znmi_pending = true;
      m.phys_mem.write16(SMBASE_DEFAULT + 0x8000, 0xaa0f);
      m.zstep(UNIT); // RSM
      ASSERT_EQ(m.zin_smm, false);
      ASSERT_EQ(m.znmi_pending, true);
      ASSERT_EQ(m.znmi_blocked, blocked);
      m.zstep(UNIT);
      ASSERT_EQ(m.znmi_pending, blocked);
      ASSERT_EQ(m.znmi_blocked, true);
      ASSERT_EQ(m.zRIP, blocked ? 1UL : 0x1234UL);
      ASSERT_EQ(m.zGPR.data[0], blocked ? 1UL : 0UL);
      m.model_fini();
    }
  }
}

TEST(rsm_restores_nmi_blocking_after_iret) {
  for (bool blocked : {false, true}) {
    x86::Model model;
    init_model(model);
    model.znmi_blocked = blocked;
    model.zdeliver_smi(UNIT);
    ASSERT_EQ(model.znmi_blocked, true);

    // Intel leaves the handler SP undefined (Table 34-4).
    model.zGPR.data[4] = 0x9000;
    // PUSHF, PUSH CS, PUSH 8006h, IRET, RSM (SDM Vol. 3C §34.8).
    static const u8 handler[] = {0x9c, 0x0e, 0x68, 6, 0x80, 0xcf, 0x0f, 0xaa};
    model.phys_mem.write_bytes(SMBASE_DEFAULT + 0x8000, handler, sizeof(handler));
    for (int i = 0; i < 4; i++) model.zstep(UNIT);
    ASSERT_EQ(model.zRIP, 0x8006UL);
    ASSERT_EQ(model.znmi_blocked, false);
    model.zstep(UNIT);
    ASSERT_EQ(model.zin_smm, false);
    ASSERT_EQ(model.znmi_blocked, blocked);
    model.model_fini();
  }
}

int main() {
  printf("SMM tests:\n");
  run_test_smi_saves_state_at_smbase_plus_8000h();
  run_test_rsm_restores_nmi_blocking_after_iret();
  run_test_rsm_pending_nmi();
  run_test_smbase_relocation_moves_handler_and_save_area();
  run_test_smi_preserves_mp_and_clears_em();
  run_test_smi_invalidates_translations();
  run_test_rsm_invalidates_translations();
  run_test_rsm_reloads_pae_root();
  run_test_rsm_restores_saved_gprs_and_dr6();
  run_test_rsm_restores_mode_and_hidden_descriptors();
  run_test_rsm_restores_virtual_8086_context();
  run_test_rsm_restores_protected_mode_caches_and_cpl();
  printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
  return tests_failed ? 1 : 0;
}
