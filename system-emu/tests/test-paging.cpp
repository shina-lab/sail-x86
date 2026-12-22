// Tests for 4-level and 5-level paging (page table walk, permission checks, A/D bits).

#include "sail_x86_model.h"
#include "x86-helpers.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

static void init_model(x86::Model &model, u64 ram_size = 16 * 1024 * 1024) {
  model.model_init();
  model.zinitializze_registers(UNIT);
  enable_all_features(model);

  // Paging tests use system_mode=false so faults are returned to C++
  // for inspection (no IDT setup needed).
  model.zsystem_mode = false;
  model.zcur_mode = x86::zLongMode;
  model.zcur_cpl = 0;
  model.zSegCache.data[x86::SEG_CS].zseg_l = 1;

  model.zCR0 = (1UL << 0) | (1UL << 4) | (1UL << 5) | (1UL << 16) | (1UL << 31);
  model.zCR4 = (1UL << 5) | (1UL << 9);
  model.zEFER = (1UL << 0) | (1UL << 8) | (1UL << 10) | (1UL << 11);

  assert(model.phys_mem.init(ram_size));

  for (int i = 0; i < 16; i++)
    model.zGPR.data[i] = 0;
  model.zGPR.data[4] = 0x80000;

  model.zGDTR_base = 0;
  model.zGDTR_limit = 0;
  model.zIDTR_base = 0;
  model.zIDTR_limit = 0;
  model.zKERNEL_GS_BASE = 0;
}

// Set up a basic identity-mapped page table covering ram_size using 4KB pages.
// PML4 at pml4_addr, allocating subsequent tables from alloc_addr.
static u64 setup_4kb_pages(PhysicalMemory &mem, u64 pml4_addr, u64 alloc_base,
                           u64 vaddr, u64 paddr, u64 flags) {
  u64 alloc = alloc_base;

  // PML4 entry
  u64 pdpt_addr = alloc; alloc += 0x1000;
  mem.write64(pml4_addr + ((vaddr >> 39) & 0x1FF) * 8,
              pdpt_addr | 0x03); // Present + R/W

  // PDPT entry
  u64 pd_addr = alloc; alloc += 0x1000;
  mem.write64(pdpt_addr + ((vaddr >> 30) & 0x1FF) * 8,
              pd_addr | 0x03);

  // PD entry
  u64 pt_addr = alloc; alloc += 0x1000;
  mem.write64(pd_addr + ((vaddr >> 21) & 0x1FF) * 8,
              pt_addr | 0x03);

  // PT entry — map vaddr to paddr with given flags
  mem.write64(pt_addr + ((vaddr >> 12) & 0x1FF) * 8,
              (paddr & 0x000FFFFFFFFFF000ULL) | flags);

  return alloc;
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

// =========================================================================
// Paging tests
// =========================================================================

TEST(identity_map_2mb) {
  // Test that identity-mapped 2MB pages work (same setup as system_sim)
  x86::Model model;
  init_model(model);

  // Set up 2MB identity mapping
  u64 pml4_addr = 0x10000;
  model.phys_mem.write64(pml4_addr, 0x11000 | 0x03);
  model.phys_mem.write64(0x11000,   0x12000 | 0x03);
  for (u64 j = 0; j < 8; j++)
    model.phys_mem.write64(0x12000 + j * 8, (j << 21) | 0x83); // 2MB, P+RW+PS
  model.zCR3 = pml4_addr;

  // mov rax, 0x42; hlt
  u8 code[] = { 0xB8, 0x42, 0x00, 0x00, 0x00, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[0], 0x42UL);

  model.model_fini();
}

TEST(non_identity_4kb_mapping) {
  // Map virtual address 0x400000 to physical address 0x200000 using 4KB pages
  x86::Model model;
  init_model(model);

  u64 pml4_addr = 0x10000;
  model.zCR3 = pml4_addr;

  // First set up identity mapping for code area (0x100000)
  u64 alloc = setup_4kb_pages(model.phys_mem, pml4_addr, 0x20000,
                              0x100000, 0x100000, 0x03); // P+RW

  // Map virtual 0x400000 to physical 0x200000
  // Need a separate PDPT/PD/PT since it's a different PML4 region
  // Actually both are in PML4[0], PDPT[0] — need different PD entry
  // 0x100000 >> 21 = 0 (PD index 0), 0x400000 >> 21 = 2 (PD index 2)
  // They share the same PML4[0] and PDPT[0], so add a PD entry
  // The PD was created by setup_4kb_pages at alloc-0x1000
  u64 pt_for_data = alloc; alloc += 0x1000;
  // Get PD address: PML4[0] -> PDPT[0] -> PD
  u64 pdpt_addr = model.phys_mem.read64(pml4_addr) & ~0xFFFULL;
  u64 pd_addr = model.phys_mem.read64(pdpt_addr) & ~0xFFFULL;
  model.phys_mem.write64(pd_addr + 2 * 8, pt_for_data | 0x03); // PD[2] -> new PT
  // PT entry: map page at 0x400000 to phys 0x200000
  model.phys_mem.write64(pt_for_data + 0 * 8, 0x200000 | 0x03); // P+RW

  // Write data at physical 0x200000
  model.phys_mem.write64(0x200000, 0xDEADBEEFCAFEBABEULL);

  // Code: mov rax, [0x400000]; hlt
  // Use RDI to hold the address
  model.zGPR.data[7] = 0x400000;
  u8 code[] = {
    0x48, 0x8B, 0x07,  // mov rax, [rdi]
    0xF4,              // hlt
  };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[0], 0xDEADBEEFCAFEBABEULL);

  model.model_fini();
}

TEST(page_fault_not_present) {
  // Access an unmapped page → should get #PF
  x86::Model model;
  init_model(model);

  u64 pml4_addr = 0x10000;
  model.zCR3 = pml4_addr;

  // Set up identity map for code at 0x100000
  setup_4kb_pages(model.phys_mem, pml4_addr, 0x20000,
                  0x100000, 0x100000, 0x03);

  // Also identity map 0x80000 for stack
  // PD[0] already exists (covers 0-2MB), just add a PT entry
  u64 pdpt_addr = model.phys_mem.read64(pml4_addr) & ~0xFFFULL;
  u64 pd_addr = model.phys_mem.read64(pdpt_addr) & ~0xFFFULL;
  u64 pt_addr = model.phys_mem.read64(pd_addr) & ~0xFFFULL;
  // 0x80000 >> 12 = 0x80, so PT[0x80]
  model.phys_mem.write64(pt_addr + 0x80 * 8, 0x80000 | 0x03);

  // Try to read from 0x500000 which has no mapping (PD[2] not present)
  model.zGPR.data[7] = 0x500000;
  u8 code[] = {
    0x48, 0x8B, 0x07,  // mov rax, [rdi]
    0xF4,              // hlt
  };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_FAULTED);
  // CR2 should contain the faulting address
  ASSERT_EQ((u64)model.zCR2, 0x500000UL);

  model.model_fini();
}

TEST(accessed_dirty_bits) {
  // Verify that A and D bits are set after read/write
  x86::Model model;
  init_model(model);

  u64 pml4_addr = 0x10000;
  model.zCR3 = pml4_addr;

  // Identity map code at 0x100000
  u64 alloc = setup_4kb_pages(model.phys_mem, pml4_addr, 0x20000,
                              0x100000, 0x100000, 0x03);

  // Map 0x300000 to itself with P+RW but no A/D bits
  u64 pdpt_addr = model.phys_mem.read64(pml4_addr) & ~0xFFFULL;
  u64 pd_addr = model.phys_mem.read64(pdpt_addr) & ~0xFFFULL;
  u64 pt_for_data = alloc;
  model.phys_mem.write64(pd_addr + 1 * 8, pt_for_data | 0x03); // PD[1] -> PT
  // Map 0x300000 page — note A=0, D=0
  u64 pte_addr = pt_for_data + ((0x300000 >> 12) & 0x1FF) * 8;
  model.phys_mem.write64(pte_addr, 0x300000 | 0x03); // P+RW, A=0, D=0

  // Write something to 0x300000
  model.zGPR.data[7] = 0x300000;
  u8 code[] = {
    0x48, 0xC7, 0x07, 0x42, 0x00, 0x00, 0x00,  // mov qword [rdi], 0x42
    0xF4,                                        // hlt
  };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);

  // Check that A (bit 5) and D (bit 6) are now set in the PTE
  u64 updated_pte = model.phys_mem.read64(pte_addr);
  ASSERT_EQ((updated_pte >> 5) & 1, 1UL); // Accessed
  ASSERT_EQ((updated_pte >> 6) & 1, 1UL); // Dirty

  model.model_fini();
}

TEST(write_protect) {
  // With CR0.WP=1, kernel write to read-only page should fault
  x86::Model model;
  init_model(model);

  u64 pml4_addr = 0x10000;
  model.zCR3 = pml4_addr;

  // Identity map code at 0x100000 (RW)
  u64 alloc = setup_4kb_pages(model.phys_mem, pml4_addr, 0x20000,
                              0x100000, 0x100000, 0x03);

  // Map 0x300000 as read-only (P, no RW bit)
  u64 pdpt_addr = model.phys_mem.read64(pml4_addr) & ~0xFFFULL;
  u64 pd_addr = model.phys_mem.read64(pdpt_addr) & ~0xFFFULL;
  u64 pt_for_data = alloc;
  model.phys_mem.write64(pd_addr + 1 * 8, pt_for_data | 0x03);
  u64 pte_addr = pt_for_data + ((0x300000 >> 12) & 0x1FF) * 8;
  model.phys_mem.write64(pte_addr, 0x300000 | 0x01); // P only, no RW

  // Try to write to read-only page
  model.zGPR.data[7] = 0x300000;
  u8 code[] = {
    0x48, 0xC7, 0x07, 0x42, 0x00, 0x00, 0x00,  // mov qword [rdi], 0x42
    0xF4,
  };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_FAULTED);
  ASSERT_EQ((u64)model.zCR2, 0x300000UL);

  model.model_fini();
}

// =========================================================================
// The software TLB must not let a cached translation bypass a permission
// check: user access to a supervisor page, execution from an XD page, and
// a supervisor write to a read-only page after setting CR0.WP.
// =========================================================================
TEST(tlb_keeps_access_rights) {
  for (int which = 0; which < 3; which++) {
    x86::Model model;
    init_model(model);
    u64 pml4_addr = 0x10000;
    model.zCR3 = pml4_addr;
    u64 alloc = setup_4kb_pages(model.phys_mem, pml4_addr, 0x20000,
                                0x100000, 0x100000, 0x07);
    u64 pdpt_addr = model.phys_mem.read64(pml4_addr) & ~0xFFFULL;
    u64 pd_addr = model.phys_mem.read64(pdpt_addr) & ~0xFFFULL;
    model.phys_mem.write64(pml4_addr, pdpt_addr | 0x07);
    model.phys_mem.write64(pdpt_addr, pd_addr | 0x07);
    model.phys_mem.write64(pd_addr, model.phys_mem.read64(pd_addr) | 0x04);
    u64 pt_for_data = alloc;
    model.phys_mem.write64(pd_addr + 1 * 8, pt_for_data | 0x07);
    u64 data_flags = which == 0 ? 0x03                       // supervisor
                   : which == 1 ? 0x03 | (1ULL << 63)        // XD
                   : 0x01;                                   // read-only
    model.phys_mem.write64(pt_for_data + ((0x300000 >> 12) & 0x1FF) * 8,
                           0x300000 | data_flags);
    model.phys_mem.write8(0x300000, 0xF4);
    if (which == 2) model.zCR0 &= ~(1ULL << 16);  // WP = 0

    // CPL 0: access the page, so its translation may be cached.
    model.zGPR.data[7] = 0x300000;
    u8 warm[] = { 0x48, 0x8B, 0x07,                          // mov rax, [rdi]
                  0x48, 0xC7, 0x07, 0xF4, 0x00, 0x00, 0x00,  // mov qword [rdi], 0xF4
                  0xF4 };
    u8 *warm_end = which == 2 ? warm + sizeof(warm) : warm + 3;
    std::vector<u8> warm_code(warm, warm_end);
    if (which != 2) warm_code.push_back(0xF4);
    ASSERT_EQ(run_code(model, 0x100000, warm_code.data(), warm_code.size()), RUN_HALTED);
    model.zsystem_state = x86::zSysRunning;

    std::vector<u8> code;
    switch (which) {
    case 0:  // user read
      model.zcur_cpl = 3;
      code = { 0x48, 0x8B, 0x07, 0xF4 };
      break;
    case 1:  // jump to the XD page
      code = { 0xFF, 0xE7 };
      break;
    case 2:  // set CR0.WP, then write
      model.zGPR.data[0] = model.zCR0 | (1ULL << 16);
      code = { 0x0F, 0x22, 0xC0, 0x48, 0xC7, 0x07, 0x42, 0x00, 0x00, 0x00, 0xF4 };
      break;
    }
    ASSERT_EQ(run_code(model, 0x100000, code.data(), code.size()), RUN_FAULTED);
    ASSERT_EQ(which * 0x100 + (u64)model.zfault_vector, which * 0x100 + 14UL);
    ASSERT_EQ((u64)model.zCR2, 0x300000UL);
    model.model_fini();
  }
}

// =========================================================================
// Access rights combine over all levels: a supervisor-only or XD
// page-directory entry restricts the user, executable page below it.
// =========================================================================
TEST(rights_combine_across_levels) {
  for (int which = 0; which < 2; which++) {
    x86::Model model;
    init_model(model);
    u64 pml4_addr = 0x10000;
    model.zCR3 = pml4_addr;
    u64 alloc = setup_4kb_pages(model.phys_mem, pml4_addr, 0x20000,
                                0x100000, 0x100000, 0x07);
    u64 pdpt_addr = model.phys_mem.read64(pml4_addr) & ~0xFFFULL;
    u64 pd_addr = model.phys_mem.read64(pdpt_addr) & ~0xFFFULL;
    model.phys_mem.write64(pml4_addr, pdpt_addr | 0x07);
    model.phys_mem.write64(pdpt_addr, pd_addr | 0x07);
    model.phys_mem.write64(pd_addr, model.phys_mem.read64(pd_addr) | 0x04);
    u64 pt_for_data = alloc;
    u64 pde_flags = which == 0 ? 0x03 : 0x07 | (1ULL << 63);
    model.phys_mem.write64(pd_addr + 1 * 8, pt_for_data | pde_flags);
    model.phys_mem.write64(pt_for_data + ((0x300000 >> 12) & 0x1FF) * 8,
                           0x300000 | 0x07);
    model.phys_mem.write8(0x300000, 0xF4);
    model.zGPR.data[7] = 0x300000;
    std::vector<u8> code;
    if (which == 0) {
      model.zcur_cpl = 3;
      code = { 0x48, 0x8B, 0x07, 0xF4 };  // mov rax, [rdi]
    } else {
      code = { 0xFF, 0xE7 };              // jmp rdi
    }
    ASSERT_EQ(run_code(model, 0x100000, code.data(), code.size()), RUN_FAULTED);
    ASSERT_EQ(which * 0x100 + (u64)model.zfault_vector, which * 0x100 + 14UL);
    ASSERT_EQ((u64)model.zCR2, 0x300000UL);
    model.model_fini();
  }
}

TEST(huge_page_1gb) {
  // Test 1GB huge pages (PS=1 at PDPT level)
  x86::Model model;
  init_model(model);

  u64 pml4_addr = 0x10000;
  u64 pdpt_addr = 0x11000;
  model.zCR3 = pml4_addr;

  // PML4[0] -> PDPT
  model.phys_mem.write64(pml4_addr, pdpt_addr | 0x03);
  // PDPT[0] = 1GB page mapping physical 0 (PS=1, P+RW)
  model.phys_mem.write64(pdpt_addr, 0x00000000 | 0x83); // PS=1, P+RW

  // Fetch CPUID through the same 1GB page it advertises
  // (SDM Vol. 1 Table 21-90, APM Vol. 3 Fn8000_0001_EDX).
  model.zGPR.data[0] = 0x80000001;
  const u8 code[] = {0x0F, 0xA2, 0xB8, 0x42, 0x00, 0x00, 0x00, 0xF4};
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[0], 0x42UL);
  ASSERT_EQ((model.zGPR.data[2] >> 26) & 1, 1UL);

  model.model_fini();
}

TEST(store_through_paging) {
  // Write through paging and verify physical memory is updated
  x86::Model model;
  init_model(model);

  u64 pml4_addr = 0x10000;
  u64 pdpt_addr = 0x11000;
  model.zCR3 = pml4_addr;

  // 1GB identity map
  model.phys_mem.write64(pml4_addr, pdpt_addr | 0x03);
  model.phys_mem.write64(pdpt_addr, 0x00000000 | 0x83);

  model.zGPR.data[7] = 0x200000;
  u8 code[] = {
    0x48, 0xC7, 0x07, 0xBE, 0xBA, 0xFE, 0xCA,  // mov qword [rdi], 0xCAFEBABE (sign-ext)
    0xF4,
  };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);

  // Verify physical memory
  u64 stored = model.phys_mem.read64(0x200000);
  // mov qword [rdi], imm32 sign-extends: 0xCAFEBABE → 0xFFFFFFFFCAFEBABE
  ASSERT_EQ(stored, 0xFFFFFFFFCAFEBABEULL);

  model.model_fini();
}

// =========================================================================
// 5-Level Paging (LA57) tests
// =========================================================================

// Set up a 5-level page table: PML5 → PML4 → PDPT → PD → PT → 4KB page.
// Returns the next free allocation address.
static u64 setup_5level_4kb(PhysicalMemory &mem, u64 pml5_addr, u64 alloc_base,
                            u64 vaddr, u64 paddr, u64 flags) {
  u64 alloc = alloc_base;

  // PML5 entry: index from bits[56:48]
  u64 pml4_addr = alloc; alloc += 0x1000;
  mem.write64(pml5_addr + ((vaddr >> 48) & 0x1FF) * 8,
              pml4_addr | 0x03); // Present + R/W

  // PML4 entry: index from bits[47:39]
  u64 pdpt_addr = alloc; alloc += 0x1000;
  mem.write64(pml4_addr + ((vaddr >> 39) & 0x1FF) * 8,
              pdpt_addr | 0x03);

  // PDPT entry: index from bits[38:30]
  u64 pd_addr = alloc; alloc += 0x1000;
  mem.write64(pdpt_addr + ((vaddr >> 30) & 0x1FF) * 8,
              pd_addr | 0x03);

  // PD entry: index from bits[29:21]
  u64 pt_addr = alloc; alloc += 0x1000;
  mem.write64(pd_addr + ((vaddr >> 21) & 0x1FF) * 8,
              pt_addr | 0x03);

  // PT entry: map vaddr to paddr with given flags
  mem.write64(pt_addr + ((vaddr >> 12) & 0x1FF) * 8,
              (paddr & 0x000FFFFFFFFFF000ULL) | flags);

  return alloc;
}

TEST(la57_identity_map_4kb) {
  // 5-level paging with CR4.LA57=1, identity-mapped 4KB page at low address
  x86::Model model;
  init_model(model);

  // Enable LA57
  model.zCR4 = model.zCR4 | (1ULL << 12);

  u64 pml5_addr = 0x10000;
  model.zCR3 = pml5_addr;

  // Identity map 0x100000 through 5-level page tables
  setup_5level_4kb(model.phys_mem, pml5_addr, 0x20000,
                   0x100000, 0x100000, 0x03);

  // Also identity map stack area 0x80000
  // Reuse existing PML5[0]→PML4[0]→PDPT[0]→PD[0] chain
  u64 pml4_addr = model.phys_mem.read64(pml5_addr) & ~0xFFFULL;
  u64 pdpt_addr = model.phys_mem.read64(pml4_addr) & ~0xFFFULL;
  u64 pd_addr = model.phys_mem.read64(pdpt_addr) & ~0xFFFULL;
  u64 pt_addr = model.phys_mem.read64(pd_addr) & ~0xFFFULL;
  // 0x80000 >> 12 = 0x80, so PT[0x80]
  model.phys_mem.write64(pt_addr + 0x80 * 8, 0x80000 | 0x03);

  // mov rax, 0x42; hlt
  u8 code[] = { 0xB8, 0x42, 0x00, 0x00, 0x00, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[0], 0x42UL);

  model.model_fini();
}

TEST(la57_write_segment_bases) {
  // With five-level paging the first addresses outside the 48-bit
  // canonical range are legal. Only the 64-bit source can cause #GP.
  for (bool gs : {false, true}) for (bool wide : {false, true}) {
    x86::Model model;
    init_model(model);
    model.zCR4 |= (1ULL << 12) | (1ULL << 16);
    model.zCR3 = 0x10000;
    model.zcur_cpl = 3;
    setup_5level_4kb(model.phys_mem, model.zCR3, 0x20000, 0x100000, 0x100000, 7);
    // All four non-leaf indices are zero for this user code page.
    u64 page = model.zCR3;
    for (int i = 0; i < 4; ++i) {
      u64 entry = model.phys_mem.read64(page);
      model.phys_mem.write64(page, entry | 4);
      page = entry & ~0xfffULL;
    }
    const u8 code[] = {0xf3, u8(wide ? 0x49 : 0x41), 0x0f, 0xae, u8(gs ? 0xdf : 0xd7)};
    for (u64 value : {0x00007fffffffffffULL, 0xffff800000000000ULL,
                      0x0000800000000000ULL, 0xffff7fffffffffffULL,
                      0x00ffffffffffffffULL, 0xff00000000000000ULL,
                      0x0100000000000000ULL, 0xfeffffffffffffffULL}) {
      model.zGPR.data[15] = value;
      model.zSegCache.data[x86::SEG_FS].zseg_base = 0x123456789abc;
      model.zSegCache.data[x86::SEG_GS].zseg_base = 0xfffffedcba987654;
      bool gp = wide && (value >> 56) != 0 && (value >> 56) != 0xff;
      ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code), 1), gp ? RUN_FAULTED : RUN_OK);
      if (gp) {
        ASSERT_EQ(model.zfault_vector, 13);
        ASSERT_EQ(model.zfault_error_code, 0);
        model.zfault_pending = false;
      }
      u64 written = wide ? value : u32(value);
      ASSERT_EQ(model.zSegCache.data[x86::SEG_FS].zseg_base, !gs && !gp ? written : 0x123456789abc);
      ASSERT_EQ(model.zSegCache.data[x86::SEG_GS].zseg_base, gs && !gp ? written : 0xfffffedcba987654);
      ASSERT_EQ(model.zGPR.data[15], value);
    }
    model.model_fini();
  }
}

TEST(la57_canonical_boundary) {
  // Under LA57, a load crossing bit 47 is still canonical.  At the
  // 57-bit boundary only the load ending exactly below it reaches paging.
  constexpr u64 boundary = 1ULL << 56;
  for (u64 addr : {(1ULL << 47) - 4, boundary - 8ULL, boundary - 4ULL}) {
    x86::Model model;
    init_model(model);
    model.zCR4 |= 1ULL << 12;
    model.zCR3 = 0x10000;
    setup_5level_4kb(model.phys_mem, model.zCR3, 0x20000, 0x100000, 0x100000, 3);
    model.zGPR.data[3] = addr;
    model.zCR2 = 0x1234;
    const u8 code[] = {0x48, 0x8B, 0x03}; // mov rax,[rbx]
    ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code), 1), RUN_FAULTED);
    bool crosses = addr == boundary - 4;
    ASSERT_EQ(model.zfault_vector, crosses ? 13 : 14);
    ASSERT_EQ(model.zfault_error_code, 0);
    ASSERT_EQ(model.zCR2, crosses ? 0x1234 : addr);
    model.model_fini();
  }
}

TEST(relative_branch_at_canonical_boundary) {
  // End each instruction one byte before the canonical boundary. A
  // displacement of +1 reaches the first non-canonical byte, while
  // fall-through is still valid. Map the stack for CALL's push.
  struct Branch {
    std::vector<u8> bytes;
    u64 rcx;
    bool taken;
  };
  const Branch cases[] = {
      {{0xEB, 1}, 0, true},               // jmp rel8
      {{0xE9, 1, 0, 0, 0}, 0, true},      // jmp rel32
      {{0xE8, 1, 0, 0, 0}, 0, true},      // call rel32
      {{0x74, 1}, 0, true},               // jz rel8
      {{0x0F, 0x84, 1, 0, 0, 0}, 0, true}, // jz rel32
      {{0x75, 1}, 0, false},              // jnz
      {{0xE3, 1}, 0, true},               // jrcxz
      {{0xE3, 1}, 1, false},
      {{0xE2, 1}, 2, true},               // loop
      {{0xE2, 1}, 1, false},
  };
  for (bool la57 : {false, true}) {
    x86::Model model;
    init_model(model);
    const u64 boundary = 1ULL << (la57 ? 56 : 47);
    model.zCR3 = 0x10000;
    if (la57) {
      model.zCR4 |= 1ULL << 12;
      u64 alloc = setup_5level_4kb(model.phys_mem, model.zCR3, 0x20000, boundary - 4096, 0x100000, 3);
      setup_5level_4kb(model.phys_mem, model.zCR3, alloc, 0x7F000, 0x7F000, 3);
    } else {
      u64 alloc = setup_4kb_pages(model.phys_mem, model.zCR3, 0x20000, boundary - 4096, 0x100000, 3);
      setup_4kb_pages(model.phys_mem, model.zCR3, alloc, 0x7F000, 0x7F000, 3);
    }
    for (const auto &[bytes, rcx, taken] : cases) {
      const u64 start = boundary - 1 - bytes.size();
      model.phys_mem.write_bytes(0x100FFF - bytes.size(), bytes.data(), bytes.size());
      model.zRIP = start;
      model.zZF = 1;
      model.zGPR.data[1] = rcx;
      model.zstep(UNIT);
      ASSERT_EQ(model.zfault_pending, taken);
      if (taken) {
        ASSERT_EQ(model.zfault_vector, 13);
        ASSERT_EQ(model.zfault_error_code, 0);
      }
      ASSERT_EQ(model.zRIP, taken ? start : boundary - 1);
      ASSERT_EQ(model.zGPR.data[1], !taken && bytes[0] == 0xE2 ? 0 : rcx);
      ASSERT_EQ(model.zGPR.data[4], 0x80000);
    }
    model.model_fini();
  }
}

TEST(la57_masked_store_at_boundary) {
  // Map the final canonical page.  The second selected dword faults,
  // leaving the first intact.  Masking off the second lets the store finish.
  x86::Model model;
  init_model(model);
  model.zCR4 |= (1ULL << 12) | (1ULL << 18); // LA57, OSXSAVE
  model.zXCR0 = 0xE7;
  model.zCR3 = 0x10000;
  constexpr u64 boundary = 1ULL << 56;
  u64 alloc = setup_5level_4kb(model.phys_mem, model.zCR3, 0x20000, 0x100000, 0x100000, 3);
  setup_5level_4kb(model.phys_mem, model.zCR3, alloc, boundary - 4096, 0x200000, 3);
  model.phys_mem.write32(0x200FFC, 0x12345678);
  model.zGPR.data[3] = boundary - 4;
  const u8 data[64] = {};
  x86::bytes_to_bits(&model.zZMM.data[0], data, sizeof(data), 512);
  model.zKREG.data[1] = 3;
  const u8 code[] = {0x62, 0xF1, 0x7E, 0x49, 0x7F, 0x03}; // vmovdqu32 [rbx]{k1},zmm0
  ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code), 1), RUN_FAULTED);
  ASSERT_EQ(model.zfault_vector, 13);
  ASSERT_EQ(model.zfault_error_code, 0);
  ASSERT_EQ(model.phys_mem.read32(0x200FFC), 0x12345678U);

  model.zKREG.data[1] = 1;
  model.zstep(UNIT);
  ASSERT_EQ(model.zfault_pending, false);
  ASSERT_EQ(model.phys_mem.read32(0x200FFC), 0U);
  model.model_fini();
}

TEST(la57_non_identity_4kb) {
  // 5-level paging: map vaddr 0x400000 to paddr 0x200000
  x86::Model model;
  init_model(model);

  model.zCR4 = model.zCR4 | (1ULL << 12);

  u64 pml5_addr = 0x10000;
  model.zCR3 = pml5_addr;

  // Identity map code at 0x100000
  u64 alloc = setup_5level_4kb(model.phys_mem, pml5_addr, 0x20000,
                               0x100000, 0x100000, 0x03);

  // Map 0x400000 → 0x200000 (shares PML5[0]→PML4[0]→PDPT[0], different PD entry)
  u64 pml4_addr = model.phys_mem.read64(pml5_addr) & ~0xFFFULL;
  u64 pdpt_addr = model.phys_mem.read64(pml4_addr) & ~0xFFFULL;
  u64 pd_addr = model.phys_mem.read64(pdpt_addr) & ~0xFFFULL;
  u64 pt_for_data = alloc; alloc += 0x1000;
  model.phys_mem.write64(pd_addr + 2 * 8, pt_for_data | 0x03); // PD[2]
  model.phys_mem.write64(pt_for_data, 0x200000 | 0x03); // PT[0]

  // Write data at physical 0x200000
  model.phys_mem.write64(0x200000, 0xDEADBEEFCAFEBABEULL);

  // mov rax, [rdi]; hlt
  model.zGPR.data[7] = 0x400000;
  u8 code[] = { 0x48, 0x8B, 0x07, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[0], 0xDEADBEEFCAFEBABEULL);

  model.model_fini();
}

TEST(la57_1gb_huge_page) {
  // 5-level paging with 1GB huge page (PS=1 at PDPT level)
  x86::Model model;
  init_model(model);

  model.zCR4 = model.zCR4 | (1ULL << 12);

  u64 pml5_addr = 0x10000;
  u64 pml4_addr = 0x11000;
  u64 pdpt_addr = 0x12000;
  model.zCR3 = pml5_addr;

  // PML5[0] → PML4
  model.phys_mem.write64(pml5_addr, pml4_addr | 0x03);
  // PML4[0] → PDPT
  model.phys_mem.write64(pml4_addr, pdpt_addr | 0x03);
  // PDPT[0] = 1GB page mapping physical 0 (PS=1, P+RW)
  model.phys_mem.write64(pdpt_addr, 0x00000000 | 0x83);

  // Fetch CPUID through the same 1GB page it advertises
  // (SDM Vol. 1 Table 21-90, APM Vol. 3 Fn8000_0001_EDX).
  model.zGPR.data[0] = 0x80000001;
  const u8 code[] = {0x0F, 0xA2, 0xB8, 0x42, 0x00, 0x00, 0x00, 0xF4};
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[0], 0x42UL);
  ASSERT_EQ((model.zGPR.data[2] >> 26) & 1, 1UL);

  model.model_fini();
}

TEST(la57_accessed_dirty) {
  // 5-level paging: verify A/D bits set through all 5 levels
  x86::Model model;
  init_model(model);

  model.zCR4 = model.zCR4 | (1ULL << 12);

  u64 pml5_addr = 0x10000;
  model.zCR3 = pml5_addr;

  // Identity map code at 0x100000
  u64 alloc = setup_5level_4kb(model.phys_mem, pml5_addr, 0x20000,
                               0x100000, 0x100000, 0x03);

  // Map 0x300000 with P+RW but A=0, D=0
  u64 pml4_addr = model.phys_mem.read64(pml5_addr) & ~0xFFFULL;
  u64 pdpt_addr = model.phys_mem.read64(pml4_addr) & ~0xFFFULL;
  u64 pd_addr = model.phys_mem.read64(pdpt_addr) & ~0xFFFULL;
  u64 pt_for_data = alloc; alloc += 0x1000;
  model.phys_mem.write64(pd_addr + 1 * 8, pt_for_data | 0x03);
  u64 pte_addr = pt_for_data + ((0x300000 >> 12) & 0x1FF) * 8;
  model.phys_mem.write64(pte_addr, 0x300000 | 0x03); // P+RW, A=0, D=0

  // Write to 0x300000
  model.zGPR.data[7] = 0x300000;
  u8 code[] = {
    0x48, 0xC7, 0x07, 0x42, 0x00, 0x00, 0x00,  // mov qword [rdi], 0x42
    0xF4,
  };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);

  // Check A and D bits on leaf PTE
  u64 updated_pte = model.phys_mem.read64(pte_addr);
  ASSERT_EQ((updated_pte >> 5) & 1, 1UL); // Accessed
  ASSERT_EQ((updated_pte >> 6) & 1, 1UL); // Dirty

  // Check Accessed bit on PML5 entry (non-leaf entries get A bit set too)
  u64 pml5e = model.phys_mem.read64(pml5_addr);
  ASSERT_EQ((pml5e >> 5) & 1, 1UL); // Accessed

  model.model_fini();
}

// =========================================================================
// 32-bit paging tests (non-PAE and PAE)
// =========================================================================

// Init for 32-bit protected mode with paging
static void init_model_32(x86::Model &model, u64 ram_size = 16 * 1024 * 1024) {
  model.model_init();
  model.zinitializze_registers(UNIT);
  enable_all_features(model);

  model.zsystem_mode = false;
  model.zcur_mode = x86::zProtectedMode;
  model.zcur_cpl = 0;

  // CR0: PE + ET + NE + WP + PG
  model.zCR0 = (1UL << 0) | (1UL << 4) | (1UL << 5) | (1UL << 16) | (1UL << 31);
  // CR4: PSE + OSFXSR (no PAE, no LA57)
  model.zCR4 = (1UL << 4) | (1UL << 9);
  // EFER: no LME, no LMA
  model.zEFER = 0;

  assert(model.phys_mem.init(ram_size));

  for (int i = 0; i < 16; i++)
    model.zGPR.data[i] = 0;
  model.zGPR.data[4] = 0x80000; // ESP

  // Flat 4GB segments: CS.D=1 (32-bit code), SS.B=1 (32-bit stack)
  for (int i = 0; i < 6; i++) {
    model.zSegCache.data[i].zseg_base = 0;
    model.zSegCache.data[i].zseg_limit = 0xFFFFFFFF;
    model.zSegCache.data[i].zseg_present = 1;
    model.zSegCache.data[i].zseg_s = 1;
    model.zSegCache.data[i].zseg_type = i == x86::SEG_CS ? 0xa : 0x2;
    model.zSegCache.data[i].zseg_g = 1;
    model.zSegCache.data[i].zseg_db = 1;
  }

  model.zGDTR_base = 0;
  model.zGDTR_limit = 0;
  model.zIDTR_base = 0;
  model.zIDTR_limit = 0;
  model.zKERNEL_GS_BASE = 0;
}

TEST(paging_32bit_identity_4kb) {
  // 32-bit non-PAE paging: identity map using 4KB pages
  x86::Model model;
  init_model_32(model);

  // Set up 2-level page table: PD at 0x10000, PT at 0x11000
  u64 pd_addr = 0x10000;
  u64 pt_addr = 0x11000;
  model.zCR3 = pd_addr;

  // PD[0] -> PT (covers 0-4MB, 1024 × 4KB entries)
  model.phys_mem.write32(pd_addr + 0 * 4, pt_addr | 0x03); // P+RW
  for (u32 i = 0; i < 1024; i++)
    model.phys_mem.write32(pt_addr + i * 4, (i << 12) | 0x03);

  model.phys_mem.write32(0x200000, 0xCAFE1234);

  // 32-bit code: mov eax, [0x200000]; hlt
  // Use [edi] since direct disp32 with mod=00 rm=5 works in 32-bit mode
  model.zGPR.data[7] = 0x200000; // EDI
  u8 code[] = {
    0x8B, 0x07,  // mov eax, [edi]
    0xF4,        // hlt
  };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[0], 0xCAFE1234UL);

  model.model_fini();
}

TEST(paging_32bit_4mb_page) {
  // 32-bit non-PAE paging with 4MB pages (CR4.PSE=1, PDE.PS=1)
  x86::Model model;
  init_model_32(model);

  u64 pd_addr = 0x10000;
  model.zCR3 = pd_addr;

  // PD[0] = 4MB page mapping physical 0 (PS=1, P+RW)
  model.phys_mem.write32(pd_addr + 0 * 4, 0x00000083); // PS=1, P+RW

  // Write known value
  model.phys_mem.write32(0x100010, 0xDEADBEEF);

  // mov eax, [edi]; hlt
  model.zGPR.data[7] = 0x100010;
  u8 code[] = { 0x8B, 0x07, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[0], 0xDEADBEEFUL);

  model.model_fini();
}

// SDM Vol.3A Table 5-4, APM Vol.2 Fig. 5-8. PSE-36 splits the frame
// number around the PAT bit. Translate the high addresses without
// allocating or accessing RAM at the returned physical addresses.
TEST(paging_pse36) {
  x86::Model m;
  init_model_32(m);
  const u64 pd = m.zCR3 = 0x10000;
  m.phys_mem.write32(pd, 0x83);
  const u8 cpuid[] = {0x0f,0xa2};
  m.zGPR.data[0] = 1;
  ASSERT_EQ(run_code(m, 0x100000, cpuid, sizeof(cpuid), 1), RUN_OK);
  ASSERT_EQ((m.zGPR.data[2] >> 17) & 1, 1);
  m.zGPR.data[0] = 0x80000008;
  ASSERT_EQ(run_code(m, 0x100000, cpuid, sizeof(cpuid), 1), RUN_OK);
  ASSERT_EQ(m.zGPR.data[0] & 255, 39);
  for (u32 high : {1, 0x40, 0x7f}) {
    u32 pde = 0x00c01083 | (high << 13);
    m.phys_mem.write32(pd + 4, pde);
    ASSERT_EQ(m.ztranslate_addr(0x523456, x86::zPT_Write),
              (u64(high) << 32) | 0xd23456);
    ASSERT_EQ(m.phys_mem.read32(pd + 4), pde | 0x60);
  }
  // With PSE clear, PS is ignored and the field points to a page table.
  m.zCR4 &= ~(1UL << 4);
  m.phys_mem.write32(pd + 4, 0x12083);
  m.phys_mem.write32(0x12004, 0x200083);
  ASSERT_EQ(m.ztranslate_addr(0x401234, x86::zPT_Read), 0x200234);
  m.model_fini();
}

TEST(paging_pse36_reserved) {
  x86::Model m;
  init_model_32(m);
  m.zCR3 = 0x10000;
  m.phys_mem.write32(0x10000, 0x83);
  m.zGPR.data[7] = 0x400000;
  // Bit 20 would describe physical bit 39. Bit 21 is always reserved.
  for (int bit : {20, 21}) for (bool present : {true, false}) {
    const u32 pde = (1U << bit) | 0x82 | present;
    m.phys_mem.write32(0x10004, pde);
    for (bool store : {false, true}) {
      const u8 mov[] = {u8(store ? 0x89 : 0x8b),0x07}; // [edi]
      ASSERT_EQ(run_code(m, 0x100000, mov, sizeof(mov), 1), RUN_FAULTED);
      ASSERT_EQ(m.zfault_vector, 14);
      ASSERT_EQ(m.zfault_error_code, (present ? 9 : 0) | (store ? 2 : 0));
      ASSERT_EQ(m.zCR2, 0x400000);
      ASSERT_EQ(m.phys_mem.read32(0x10004), pde);
    }
  }
  m.model_fini();
}

// SDM Vol.3A §§5.4.2, 5.5.4. Check both sizes of large pages and
// distinguish ignored fields in IA-32e entries from PAE reserved bits.
TEST(paging_reserved_frames) {
  for (bool pae : {false, true}) {
    x86::Model m;
    if (pae) init_model_32(m);
    else init_model(m);
    m.zCR4 |= 1UL << 5;
    m.zCR3 = pae ? 0x11000 : 0x10000;
    m.phys_mem.write64(0x10000, 0x11003);
    m.phys_mem.write64(0x11000, pae ? 0x12001 : 0x12003);
    m.phys_mem.write64(0x12000, 0x83); // code
    const u8 load[] = {0x8b,0x07};
    auto read = [&](u64 addr) {
      m.z__tlb_flush(UNIT);
      m.zGPR.data[7] = addr;
      return run_code(m, 0x100000, load, sizeof(load), 1);
    };
    for (int bit : {13, 20}) {
      m.phys_mem.write64(0x12008, 0x83 | (1UL << bit));
      ASSERT_EQ(read(0x200000), RUN_FAULTED);
      ASSERT_EQ(m.zfault_error_code, 9);
    }
    if (!pae) {
      m.phys_mem.write64(0x11008, 0x83 | (1UL << 29));
      ASSERT_EQ(read(0x40000000), RUN_FAULTED);
      ASSERT_EQ(m.zfault_error_code, 9);
    }
    m.phys_mem.write64(0x12008, 0x1083); // PAT, 2 MiB
    ASSERT_EQ(read(0x200000), RUN_OK);
    m.phys_mem.write64(0x12008, 0x13003);
    m.phys_mem.write64(0x13000, 0x83 | (1UL << 62)); // PAT, 4 KiB
    ASSERT_EQ(read(0x200000), pae ? RUN_FAULTED : RUN_OK);
    if (pae) ASSERT_EQ(m.zfault_error_code, 9);
    m.phys_mem.write64(0x13000, 3 | (1UL << 63));
    m.zEFER |= 1UL << 11;
    ASSERT_EQ(read(0x200000), RUN_OK);
    m.zEFER &= ~(1UL << 11);
    ASSERT_EQ(read(0x200000), RUN_FAULTED);
    ASSERT_EQ(m.zfault_error_code, 9);
    // Check the width limit directly without dereferencing the result.
    m.phys_mem.write64(0x13000, 3 | (1UL << 39));
    m.z__tlb_flush(UNIT);
    m.zCR2 = 0;
    m.ztranslate_addr(0x200000, x86::zPT_Read);
    ASSERT_EQ(m.have_exception, true);
    ASSERT_EQ(m.zCR2, 0x200000);
    ASSERT_EQ(m.current_exception->kind, x86::Kind_zFault);
    ASSERT_EQ(m.current_exception->variants.zFault.ztup0, 14);
    ASSERT_EQ(m.current_exception->variants.zFault.ztup1, 9);
    m.have_exception = false;
    m.model_fini();
  }
}

TEST(paging_32bit_fault_not_present) {
  // 32-bit paging: access unmapped page → #PF
  x86::Model model;
  init_model_32(model);

  u64 pd_addr = 0x10000;
  model.zCR3 = pd_addr;

  // Only map PD[0] with a 4MB page for code area
  model.phys_mem.write32(pd_addr + 0 * 4, 0x00000083);
  // PD[1] not present — accessing 0x400000 should fault

  model.zGPR.data[7] = 0x400000;
  u8 code[] = { 0x8B, 0x07, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_FAULTED);
  ASSERT_EQ((u64)model.zCR2, 0x400000UL);

  model.model_fini();
}

// 32-bit paging with PD[0] -> PT at 0x11000, identity-mapping 0-4 MB with
// 4 KB pages; the PTE of 0x200000 gets `pte`.  The model's TLB always
// caches and is always used (ptc_always).
static void init_cached_32(x86::Model &model, u32 pte) {
  init_model_32(model);
  model.zptc_always = true;
  model.zCR3 = 0x10000;
  model.phys_mem.write32(0x10000, 0x11000 | 0x03);
  for (u32 i = 0; i < 1024; i++)
    model.phys_mem.write32(0x11000 + i * 4, (i << 12) | 0x03);
  model.phys_mem.write32(0x11000 + 0x200 * 4, pte);
  model.phys_mem.write32(0x200000, 0x11111111);
  model.phys_mem.write32(0x201000, 0x22222222);
  model.zGPR.data[7] = 0x200000;              // EDI: the address
  model.zGPR.data[6] = 0x11000 + 0x200 * 4;   // ESI: its PTE
}

TEST(tlb_stale_until_invlpg) {
  // SDM Vol.3A §4.10.4: a cached translation may be used after the PTE
  // changes, until INVLPG invalidates it.
  x86::Model model;
  init_cached_32(model, 0x200003);
  model.zGPR.data[1] = 0x201003;
  u8 code[] = {
    0x8B, 0x07,        // mov eax, [edi]
    0x89, 0x0E,        // mov [esi], ecx: remap to 0x201000
    0x8B, 0x1F,        // mov ebx, [edi]
    0x0F, 0x01, 0x3F,  // invlpg [edi]
    0x8B, 0x17,        // mov edx, [edi]
    0xF4,
  };
  ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code)), RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[3], 0x11111111UL);
  ASSERT_EQ((u64)model.zGPR.data[2], 0x22222222UL);
  model.model_fini();
}

TEST(tlb_global_survives_cr3_load) {
  // MOV to CR3 invalidates the non-global translations only.
  for (u32 global : {0, 1}) {
    x86::Model model;
    init_cached_32(model, 0x200003 | (global << 8));
    model.zCR4 |= 1UL << 7;  // PGE
    model.zGPR.data[1] = 0x201003 | (global << 8);
    u8 code[] = {
      0x8B, 0x07,        // mov eax, [edi]
      0x89, 0x0E,        // mov [esi], ecx: remap to 0x201000
      0x0F, 0x20, 0xDD,  // mov ebp, cr3
      0x0F, 0x22, 0xDD,  // mov cr3, ebp
      0x8B, 0x17,        // mov edx, [edi]
      0xF4,
    };
    ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code)), RUN_HALTED);
    ASSERT_EQ(global * 0x100000000UL + model.zGPR.data[2],
              global * 0x100000000UL + (global ? 0x11111111UL : 0x22222222UL));
    model.model_fini();
  }
}

TEST(page_fault_invalidates_stale_entry) {
  // A #PF on a stale read-only entry invalidates it (SDM Vol.3A
  // §4.10.4.1), so the retry uses the writable PTE.
  x86::Model model;
  init_cached_32(model, 0x200061);  // present, read-only, accessed, dirty
  model.zGPR.data[1] = 0x200063;
  model.zGPR.data[2] = 0x33333333;
  u8 code[] = {
    0x8B, 0x07,  // mov eax, [edi]
    0x89, 0x0E,  // mov [esi], ecx: make it writable
    0x89, 0x17,  // mov [edi], edx
    0xF4,
  };
  ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code)), RUN_FAULTED);
  ASSERT_EQ((u64)model.zfault_vector, 14UL);
  ASSERT_EQ((u64)model.zfault_error_code, 3UL);
  ASSERT_EQ((u64)model.zRIP, 0x100004UL);
  for (int i = 0; i < 2; i++) model.zstep(UNIT);
  ASSERT_EQ(model.zfault_pending, false);
  ASSERT_EQ(model.zsystem_state, x86::zSysHalted);
  ASSERT_EQ((u64)model.phys_mem.read32(0x200000), 0x33333333UL);
  model.model_fini();
}

TEST(outs_page_boundary_width) {
  // SDM Vol.2B OUTS: each iteration reads only the transferred width.
  // ReactOS writes 512-byte blocks ending exactly at a page boundary.
  for (unsigned width : {1u, 2u, 4u}) {
    for (unsigned count : {1u, 128u}) {
      x86::Model model;
      init_model_32(model);
      model.zCR3 = 0x10000;
      model.phys_mem.write32(0x10000, 0x11003);
      for (unsigned i = 0; i < 1024; ++i)
        model.phys_mem.write32(0x11000 + i * 4, (i << 12) | 3);
      model.phys_mem.write32(0x11000 + 0x44 * 4, 0);
      model.zGPR.data[6] = 0x44000 - width * count;
      model.zGPR.data[1] = count;
      model.zGPR.data[2] = 0x80; // POST port, no device side effects
      u8 code[] = {0xF3, 0x66, u8(width == 1 ? 0x6E : 0x6F), 0xF4};
      if (width == 4) code[1] = 0x3E; // DS override instead of operand-size override
      int kind = run_code(model, 0x100000, code, sizeof(code));
      ASSERT_EQ(kind, RUN_HALTED);
      ASSERT_EQ(model.zfault_pending, false);
      ASSERT_EQ(model.zGPR.data[6], 0x44000UL);
      ASSERT_EQ(model.zGPR.data[1], 0UL);
      model.model_fini();
    }
  }
}

TEST(rep_outs_page_fault_restart) {
  x86::Model model;
  init_model_32(model);
  model.zCR3 = 0x10000;
  model.phys_mem.write32(0x10000, 0x11003);
  for (unsigned i = 0; i < 1024; ++i)
    model.phys_mem.write32(0x11000 + i * 4, (i << 12) | 3);
  model.phys_mem.write32(0x11000 + 0x44 * 4, 0);
  model.zGPR.data[6] = 0x43FF8;
  model.zGPR.data[1] = 3;
  model.zGPR.data[2] = 0x80;
  u8 code[] = {0xF3, 0x6F, 0xF4};
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_FAULTED);
  ASSERT_EQ(model.zfault_vector, 14);
  ASSERT_EQ(model.zCR2, 0x44000UL);
  ASSERT_EQ(model.zRIP, 0x100000UL);
  ASSERT_EQ(model.zGPR.data[6], 0x44000UL);
  ASSERT_EQ(model.zGPR.data[1], 1UL);
  // Map the missing page and retry the remaining iteration.
  model.phys_mem.write32(0x11000 + 0x44 * 4, 0x50003);
  model.z__tlb_flush(UNIT);
  model.zstep(UNIT);
  ASSERT_EQ(model.zfault_pending, false);
  ASSERT_EQ(model.zRIP, 0x100002UL);
  ASSERT_EQ(model.zGPR.data[6], 0x44004UL);
  ASSERT_EQ(model.zGPR.data[1], 0UL);
  model.model_fini();
}

TEST(paging_pae_identity_2mb) {
  // PAE paging with 2MB pages
  x86::Model model;
  init_model_32(model);

  // Enable PAE
  model.zCR4 = model.zCR4 | (1UL << 5);

  u64 pdpt_addr = 0x10000; // Must be 32-byte aligned
  u64 pd_addr   = 0x11000;
  model.zCR3 = pdpt_addr;

  // PDPTE[0] -> PD (covers 0-1GB)
  model.phys_mem.write64(pdpt_addr + 0 * 8, pd_addr | 0x01); // P only

  // PD[0] = 2MB page, identity-mapped (PS=1, P+RW)
  model.phys_mem.write64(pd_addr + 0 * 8, 0x0000000000000083ULL);
  model.zload_pae_pdptes(model.zCR3);

  model.phys_mem.write32(0x100010, 0x12345678);

  model.zGPR.data[7] = 0x100010;
  u8 code[] = { 0x8B, 0x07, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[0], 0x12345678UL);

  model.model_fini();
}

TEST(paging_pae_4kb) {
  // PAE paging with 4KB pages
  x86::Model model;
  init_model_32(model);

  model.zCR4 = model.zCR4 | (1UL << 5);

  u64 pdpt_addr = 0x10000;
  u64 pd_addr   = 0x11000;
  u64 pt_addr   = 0x12000;
  model.zCR3 = pdpt_addr;

  // PDPTE[0] -> PD
  model.phys_mem.write64(pdpt_addr + 0 * 8, pd_addr | 0x01);
  // PD[0] -> PT (covers 0-2MB)
  model.phys_mem.write64(pd_addr + 0 * 8, pt_addr | 0x03ULL);
  // PT entries: identity map first 2MB
  for (u32 i = 0; i < 512; i++)
    model.phys_mem.write64(pt_addr + i * 8, ((u64)i << 12) | 0x03ULL);
  model.zload_pae_pdptes(model.zCR3);

  model.phys_mem.write32(0x100010, 0xABCD0000);

  model.zGPR.data[7] = 0x100010;
  u8 code[] = { 0x8B, 0x07, 0xF4 };
  int kind = run_code(model, 0x100000, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[0], 0xABCD0000UL);

  model.model_fini();
}


// 4-level paging identity-mapping 0-14 MB with 2 MB pages, but PD[7]
// (0xE00000) gets `pde`.  EDI = 0xE00000.
static void init_rsvd_4level(x86::Model &model, u64 pde) {
  init_model(model);
  model.zCR3 = 0x10000;
  model.phys_mem.write64(0x10000, 0x11000 | 0x03);
  model.phys_mem.write64(0x11000, 0x12000 | 0x03);
  for (u64 j = 0; j < 7; j++)
    model.phys_mem.write64(0x12000 + j * 8, (j << 21) | 0x83);
  model.phys_mem.write64(0x12000 + 7 * 8, pde);
  model.zGPR.data[7] = 0xE00000;
}

TEST(reserved_bits_fault) {
  // A reserved bit in a present entry is a #PF with P and RSVD set (SDM
  // Vol.3A §4.7): a physical-address bit at or above MAXPHYADDR, XD
  // without IA32_EFER.NXE, bits 20:13 of a 2-MByte page, and PS in a PDPTE
  // without 1-GByte pages.
  struct { u64 pde; bool nxe; } cases[] = {
    {0xE00083, true},                   // valid
    {0xE00083 | (1ULL << 39), true},    // bit MAXPHYADDR
    {0xE00083 | (1ULL << 51), true},    // bit 51
    {0xE00083 | (1ULL << 52), true},    // bit 52: ignored
    {0xE00083 | (1ULL << 63), false},   // XD without NXE
    {0xE00083 | (1ULL << 13), true},    // bit 13 of a 2-MByte page
  };
  for (auto &c : cases) {
    x86::Model model;
    init_rsvd_4level(model, c.pde);
    if (!c.nxe) model.zEFER &= ~(1ULL << 11);
    model.phys_mem.write32(0xE00000, 0x5A5A5A5A);
    u8 code[] = { 0x8B, 0x07, 0xF4 };  // mov eax, [rdi]; hlt
    int kind = run_code(model, 0x100000, code, sizeof(code));
    bool rsvd = (c.pde & ((0x1FFFULL << 39) | (1ULL << 13))) != 0 || !c.nxe;
    if (rsvd) {
      ASSERT_EQ(kind, RUN_FAULTED);
      ASSERT_EQ((u64)model.zfault_vector, 14UL);
      ASSERT_EQ((u64)model.zfault_error_code, 0x9UL);
      ASSERT_EQ((u64)model.zCR2, 0xE00000UL);
    } else {
      ASSERT_EQ(kind, RUN_HALTED);
      ASSERT_EQ((u64)model.zGPR.data[0], 0x5A5A5A5AUL);
    }
    model.model_fini();
  }
  // PS in a PDPTE is reserved without 1-GByte pages.
  for (bool page1gb : {true, false}) {
    x86::Model model;
    init_model(model);
    model.zhas_page1gb = page1gb;
    model.zCR3 = 0x10000;
    model.phys_mem.write64(0x10000, 0x11000 | 0x03);
    model.phys_mem.write64(0x11000, 0x83);
    u8 code[] = { 0xF4 };
    int kind = run_code(model, 0x100000, code, sizeof(code));
    ASSERT_EQ(kind, page1gb ? RUN_HALTED : RUN_FAULTED);
    if (!page1gb) ASSERT_EQ((u64)model.zfault_error_code, 0x19UL);
    model.model_fini();
  }
}

TEST(paging_32bit_4mb_pse36) {
  // A 4-MByte page takes physical-address bits 39:32 from PDE bits 20:13
  // (PSE-36); bit 21, and bits at or above MAXPHYADDR, are reserved.
  x86::Model model;
  init_model_32(model);
  model.zCR3 = 0x10000;
  model.phys_mem.write32(0x10000, 0x83);                        // 0-4 MB
  model.phys_mem.write32(0x10000 + 4, 0x83 | (1u << 13));       // 4 GB
  model.phys_mem.write32(0x10000 + 8, 0x83 | (1u << 21));       // bit 21
  model.phys_mem.write32(0x10000 + 12, 0x83 | (0x80u << 13));   // PA bit 39
  // The translation of 0x400000 is 0x100000000: outside RAM, so test the
  // address directly.
  ASSERT_EQ((u64)model.ztranslate_addr(0x400123, x86::zPT_Read), 0x100000123UL);
  model.zGPR.data[7] = 0x800000;
  u8 code[] = { 0x8B, 0x07, 0xF4 };
  ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code)), RUN_FAULTED);
  ASSERT_EQ((u64)model.zfault_error_code, 0x9UL);
  model.zGPR.data[7] = 0xC00000;
  ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code)), RUN_FAULTED);
  ASSERT_EQ((u64)model.zfault_error_code, 0x9UL);
  model.model_fini();
}

// PAE paging: PDPT at 0x10000 with PDPTE[0] -> PD at 0x11000, which
// identity-maps 0-4 MB with 2 MB pages; a second PD at 0x12000 maps
// 2-4 MB onto 4-6 MB instead.
static void init_pae(x86::Model &model) {
  init_model_32(model);
  model.zCR4 |= 1UL << 5;
  model.zCR3 = 0x10000;
  model.phys_mem.write64(0x10000, 0x11000 | 0x01);
  model.phys_mem.write64(0x11000, 0x83);
  model.phys_mem.write64(0x11008, 0x200083);
  model.phys_mem.write64(0x12000, 0x83);
  model.phys_mem.write64(0x12008, 0x400083);
  model.zload_pae_pdptes(model.zCR3);
  model.phys_mem.write32(0x200800, 0x11111111);
  model.phys_mem.write32(0x400800, 0x22222222);
  model.zGPR.data[7] = 0x200800;  // EDI: the address
  model.zGPR.data[6] = 0x10000;   // ESI: PDPTE[0]
}

TEST(pae_pdptes_loaded_with_cr3) {
  // PAE paging uses the PDPTEs loaded by MOV to CR3 (SDM Vol.3A §4.4.1):
  // a change to the PDPT takes effect at the next load.
  x86::Model model;
  init_pae(model);
  model.zGPR.data[1] = 0x12001;
  u8 code[] = {
    0x89, 0x0E,        // mov [esi], ecx: PDPTE[0] -> second PD
    0x8B, 0x07,        // mov eax, [edi]
    0x0F, 0x20, 0xDD,  // mov ebp, cr3
    0x0F, 0x22, 0xDD,  // mov cr3, ebp
    0x8B, 0x1F,        // mov ebx, [edi]
    0xF4,
  };
  ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code)), RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[0], 0x11111111UL);
  ASSERT_EQ((u64)model.zGPR.data[3], 0x22222222UL);
  model.model_fini();
}

TEST(pae_pdpte_reserved_gp) {
  // A reserved bit in a present PDPTE makes MOV to CR3 #GP(0), CR3
  // unchanged.  The PDPT at 0x13000 has bit 1 set in PDPTE[3].
  x86::Model model;
  init_pae(model);
  model.phys_mem.write64(0x13000, 0x11000 | 0x01);
  model.phys_mem.write64(0x13018, 0x11000 | 0x03);
  model.zGPR.data[5] = 0x13000;
  u8 code[] = { 0x0F, 0x22, 0xDD, 0xF4 };  // mov cr3, ebp; hlt
  ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code)), RUN_FAULTED);
  ASSERT_EQ((u64)model.zfault_vector, 13UL);
  ASSERT_EQ((u64)model.zCR3, 0x10000UL);
  model.model_fini();
}

TEST(cr_write_gp_checks) {
  // #GP(0): CR3 bits above MAXPHYADDR in IA-32e mode; setting CR4.PCIDE
  // with CR3[11:0] nonzero; setting CR0.PG with EFER.LME and CR4.PAE clear.
  {
    x86::Model model;
    init_rsvd_4level(model, 0xE00083);
    model.zGPR.data[0] = 0x10000 | (1ULL << 40);
    u8 code[] = { 0x0F, 0x22, 0xD8, 0xF4 };  // mov cr3, rax
    ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code)), RUN_FAULTED);
    ASSERT_EQ((u64)model.zfault_vector, 13UL);
    model.model_fini();
  }
  for (u64 pcid : {0, 1}) {
    x86::Model model;
    init_rsvd_4level(model, 0xE00083);
    model.zCR3 |= pcid;
    model.zGPR.data[0] = model.zCR4 | (1UL << 17);
    u8 code[] = { 0x0F, 0x22, 0xE0, 0xF4 };  // mov cr4, rax
    ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code)),
              pcid ? RUN_FAULTED : RUN_HALTED);
    model.model_fini();
  }
  {
    x86::Model model;
    init_model_32(model);
    model.zCR0 &= ~(1UL << 31);
    model.zEFER = 1UL << 8;
    model.zGPR.data[0] = model.zCR0 | (1UL << 31);
    u8 code[] = { 0x0F, 0x22, 0xC0, 0xF4 };  // mov cr0, eax
    ASSERT_EQ(run_code(model, 0x100000, code, sizeof(code)), RUN_FAULTED);
    ASSERT_EQ((u64)model.zfault_vector, 13UL);
    model.model_fini();
  }
}

// Legacy PAE. Leave CR3.PWT and CR3.PCD set and use a nonzero
// 32-byte offset within the page. An unaligned load sees different data.
namespace {
constexpr u64 pae_root = 0x10060;
constexpr u64 pae_code = 0x100000;
constexpr u64 pae_data = 0x40000120; // PDPTE 1
constexpr u64 pg = 1UL << 31, pae = 1UL << 5;

void setup_pae(x86::Model &m, bool amd) {
  init_model_32(m, 4 * 1024 * 1024);
  m.zvendor = amd ? x86::zVendor_AMD : x86::zVendor_Intel;
  m.zCR0 &= ~pg;
  m.zCR4 |= pae;
  m.zCR3 = pae_root | 0x18;
  m.zEFER = 1U << 11; // NXE does not unreserve bit 63 of a legacy PDPTE.
  m.phys_mem.write64(pae_root, 0x11001);
  m.phys_mem.write64(pae_root + 8, 0x11e19); // PWT, PCD and ignored bits
  m.phys_mem.write64(0x11000, 0x83); // first 2 MiB
  m.phys_mem.write64(0x12000, 0x200083); // next 2 MiB
  m.phys_mem.write32(0x120, 0x1234);
  m.phys_mem.write32(0x200120, 0x5678);
}

int pae_mov_cr(x86::Model &m, unsigned cr, u64 value) {
  m.zGPR.data[0] = value;
  const u8 op[] = {0x0f,0x22,u8(0xc0 | (cr << 3))};
  return run_code(m, pae_code, op, sizeof(op), 1);
}

int pae_access(x86::Model &m, bool write = false) {
  m.zGPR.data[7] = pae_data;
  const u8 op[] = {u8(write ? 0x89 : 0x8b),0x0f}; // ECX and [EDI]
  return run_code(m, pae_code, op, sizeof(op), 1);
}
}

// SDM Vol.3A §5.4.1 and Table 5-8. Check all slots, including those
// irrelevant to the next fetch, before enabling paging or PAE.
TEST(pae_activation_faults) {
  x86::Model m;
  setup_pae(m, false);
  const u64 old = m.zCR0;
  m.zCR2 = 0xdead;
  for (unsigned slot = 0; slot < 4; slot++) {
    u64 addr = pae_root + slot * 8;
    u64 saved = m.phys_mem.read64(addr);
    for (int bit : {1,2,5,6,7,8,39,63}) {
      m.phys_mem.write64(addr, 1 | (1UL << bit));
      ASSERT_EQ(pae_mov_cr(m, 0, old | pg), RUN_FAULTED);
      ASSERT_EQ(m.zfault_vector, 13);
      ASSERT_EQ(m.zfault_error_code, 0);
      ASSERT_EQ(m.zRIP, pae_code);
      ASSERT_EQ(m.zCR0, old);
      ASSERT_EQ(m.zCR2, 0xdead);
      m.zfault_pending = false;
    }
    m.phys_mem.write64(addr, saved);
  }
  m.phys_mem.write64(pae_root + 24, 3);
  // Writing CR3 with paging off does not load the table.
  ASSERT_EQ(pae_mov_cr(m, 3, m.zCR3), RUN_OK);
  m.zCR4 &= ~pae;
  m.phys_mem.write32(0x10000, 0x83); // non-PAE identity mapping
  ASSERT_EQ(pae_mov_cr(m, 0, old | pg), RUN_OK);
  const u64 cr4 = m.zCR4;
  ASSERT_EQ(pae_mov_cr(m, 4, cr4 | pae), RUN_FAULTED);
  ASSERT_EQ(m.zfault_vector, 13);
  ASSERT_EQ(m.zCR4, cr4);
  m.zfault_pending = false;
  m.phys_mem.write64(pae_root + 24, (1UL << 38) | 1);
  ASSERT_EQ(pae_mov_cr(m, 4, cr4 | pae), RUN_OK);
  ASSERT_EQ(pae_access(m), RUN_OK);
  ASSERT_EQ(m.zGPR.data[1], 0x1234);
  m.model_fini();
}

// Observe the internal entries through ordinary loads. CR3 always
// reloads. CR0 and CR4 reload only on changes to the listed bits.
TEST(pae_reload_triggers) {
  x86::Model m;
  setup_pae(m, false);
  ASSERT_EQ(pae_mov_cr(m, 0, m.zCR0 | pg), RUN_OK);
  m.phys_mem.write64(pae_root + 8, 0x12001);
  ASSERT_EQ(pae_mov_cr(m, 0, m.zCR0 ^ (1UL << 16)), RUN_OK); // WP
  ASSERT_EQ(pae_mov_cr(m, 4, m.zCR4 ^ (1UL << 9)), RUN_OK);  // OSFXSR
  ASSERT_EQ(pae_access(m), RUN_OK);
  ASSERT_EQ(m.zGPR.data[1], 0x1234);
  struct Change { unsigned cr, bit; };
  bool second = true;
  for (Change c : {Change{3,0}, {0,30}, {0,29}, {4,4}, {4,7}}) {
    m.phys_mem.write64(pae_root + 8, second ? 0x12001 : 0x11001);
    u64 value = c.cr == 3 ? m.zCR3 : (c.cr == 0 ? m.zCR0 : m.zCR4) ^ (1UL << c.bit);
    ASSERT_EQ(pae_mov_cr(m, c.cr, value), RUN_OK);
    ASSERT_EQ(pae_access(m), RUN_OK);
    ASSERT_EQ(m.zGPR.data[1], second ? 0x5678 : 0x1234);
    second = !second;
  }
  m.model_fini();
}

// A bad final entry must not partially replace an earlier one.
TEST(pae_reload_rollback) {
  x86::Model m;
  setup_pae(m, false);
  ASSERT_EQ(pae_mov_cr(m, 0, m.zCR0 | pg), RUN_OK);
  u64 cr0 = m.zCR0, cr3 = m.zCR3, cr4 = m.zCR4;
  for (unsigned cr : {0,3,4}) {
    u64 root = cr == 3 ? 0x14000 : pae_root;
    m.phys_mem.write64(root, 0x11001);
    m.phys_mem.write64(root + 8, 0x12001);
    m.phys_mem.write64(root + 24, 3);
    u64 value = cr == 3 ? root : cr == 4 ? cr4 ^ 0x80 : cr0 | (1UL << 30);
    ASSERT_EQ(pae_mov_cr(m, cr, value), RUN_FAULTED);
    ASSERT_EQ(m.zfault_vector, 13);
    ASSERT_EQ(m.zCR0, cr0);
    ASSERT_EQ(m.zCR3, cr3);
    ASSERT_EQ(m.zCR4, cr4);
    m.zfault_pending = false;
    ASSERT_EQ(pae_access(m), RUN_OK);
    ASSERT_EQ(m.zGPR.data[1], 0x1234);
  }
  // Leaving legacy PAE skips the invalid table.
  ASSERT_EQ(pae_mov_cr(m, 0, cr0 & ~pg), RUN_OK);
  m.model_fini();
}

// APM Vol.2 p.163. Modern AMD checks a present entry on use.
// Both profiles report a nonpresent entry through a normal page fault.
TEST(pae_demand_faults) {
  for (bool amd : {false,true}) {
    x86::Model m;
    setup_pae(m, amd);
    for (bool present : {false,true}) {
      if (!amd && present) continue;
      m.phys_mem.write64(pae_root + 8, (1UL << 63) | present);
      ASSERT_EQ(pae_mov_cr(m, 0, m.zCR0 | pg), RUN_OK);
      ASSERT_EQ(pae_mov_cr(m, 3, m.zCR3), RUN_OK);
      for (bool write : {false,true}) {
        m.zGPR.data[1] = 0x123;
        ASSERT_EQ(pae_access(m, write), RUN_FAULTED);
        ASSERT_EQ(m.zfault_vector, 14);
        ASSERT_EQ(m.zfault_error_code, (present ? 9 : 0) | (write ? 2 : 0));
        ASSERT_EQ(m.zCR2, pae_data);
        ASSERT_EQ(m.zGPR.data[1], 0x123);
        m.zfault_pending = false;
      }
    }
    m.model_fini();
  }
}

// =========================================================================

TEST(cross_page_instruction_fetch_fault) {
  x86::Model model;
  init_model(model);
  setup_4kb_pages(model.phys_mem, 0x10000, 0x20000, 0x100000, 0x100000, 3);
  model.zCR3 = 0x10000;
  // FreeBSD init's MOVABS R12,0x100000000 straddles an absent code page.
  const u8 code[] = {0x49, 0xBC, 0, 0, 0, 0, 1, 0, 0, 0};
  model.phys_mem.write_bytes(0x100FFD, code, 3);
  model.phys_mem.write_bytes(0x300000, code + 3, 7);
  model.zGPR.data[12] = 0xDEADBEEF;
  model.zRIP = 0x100FFD;
  model.zstep(UNIT);
  ASSERT_EQ(model.zfault_pending, true);
  ASSERT_EQ(model.zfault_vector, 14);
  ASSERT_EQ(model.zfault_error_code, 16); // instruction fetch, not present
  ASSERT_EQ(model.zCR2, 0x101000UL);
  ASSERT_EQ(model.zRIP, 0x100FFDUL);
  ASSERT_EQ(model.zGPR.data[12], 0xDEADBEEFUL);
  // Fault handler supplies a non-contiguous physical page, then retries.
  model.phys_mem.write64(0x22000 + 0x101 * 8, 0x300003);
  model.z__tlb_flush(UNIT);
  model.zstep(UNIT);
  ASSERT_EQ(model.zfault_pending, false);
  ASSERT_EQ(model.zGPR.data[12], 0x100000000UL);
  ASSERT_EQ(model.zRIP, 0x101007UL);
  model.model_fini();
}

TEST(cross_page_data_faults) {
  // Read from an absent second page; write to an absent or read-only one.
  for (int variant = 0; variant < 3; ++variant) {
    x86::Model model;
    init_model(model);
    setup_4kb_pages(model.phys_mem, 0x10000, 0x20000, 0x100000, 0x100000, 3);
    model.zCR3 = 0x10000;
    bool store = variant != 0;
    if (variant == 2) model.phys_mem.write64(0x22000 + 0x101 * 8, 0x300001);
    model.phys_mem.write32(0x100FFC, 0x55667788);
    model.phys_mem.write32(0x300000, 0x11223344);
    u8 code[] = {0x48, u8(store ? 0x89 : 0x8B), 0x07}; // MOV [RDI],RAX or RAX,[RDI]
    model.phys_mem.write_bytes(0x100800, code, sizeof(code));
    model.zRIP = 0x100800;
    model.zGPR.data[7] = 0x100FFC;
    model.zGPR.data[0] = 0xFEDCBA9876543210;
    model.zstep(UNIT);
    ASSERT_EQ(model.zfault_pending, true);
    ASSERT_EQ(model.zfault_vector, 14);
    ASSERT_EQ(model.zfault_error_code, store ? (variant == 2 ? 3 : 2) : 0);
    ASSERT_EQ(model.zCR2, 0x101000UL);
    ASSERT_EQ(model.zRIP, 0x100800UL);
    ASSERT_EQ(model.zGPR.data[0], 0xFEDCBA9876543210UL);
    ASSERT_EQ(model.phys_mem.read32(0x100FFC), 0x55667788UL);
    ASSERT_EQ(model.phys_mem.read32(0x300000), 0x11223344UL);
    model.phys_mem.write64(0x22000 + 0x101 * 8, 0x300003);
    model.z__tlb_flush(UNIT);
    model.zstep(UNIT);
    ASSERT_EQ(model.zfault_pending, false);
    ASSERT_EQ(model.zRIP, 0x100803UL);
    if (store) {
      ASSERT_EQ(model.phys_mem.read32(0x100FFC), 0x76543210UL);
      ASSERT_EQ(model.phys_mem.read32(0x300000), 0xFEDCBA98UL);
    } else {
      ASSERT_EQ(model.zGPR.data[0], 0x1122334455667788UL);
    }
    model.model_fini();
  }
}

TEST(xadd_write_fault_restart) {
  // musl's fork locks live on copy-on-write pages. A faulting XADD must
  // preserve its source so the kernel can repair the PTE and retry it.
  // Intel SDM rev.090 Vol.3A 7.5 (fault restart) and Vol.2D XADD.
  for (unsigned width : {32U, 8U, 16U, 64U}) {
    x86::Model model;
    init_model(model);
    setup_4kb_pages(model.phys_mem, 0x10000, 0x20000,
                    0x100000, 0x100000, 3);
    model.zCR3 = 0x10000;
    const u64 pte = 0x22000 + 0x101 * 8;
    model.phys_mem.write64(pte, 0x300001); // Present, read-only.
    const u64 mask = ~0ULL >> (64 - width);
    const u64 old_memory = (1ULL << (width - 1)) + 1;
    const u64 addend = (1ULL << (width - 1)) - 1;
    const u64 original_rax = (0x123456789ABCDEF0ULL & ~mask) | addend;
    model.phys_mem.write64(0x300008, old_memory);
    model.zGPR.data[0] = original_rax;
    model.zGPR.data[7] = 0x101008;
    model.zCF = 0; model.zPF = 0; model.zAF = 0;
    model.zZF = 0; model.zSF = 1; model.zOF = 1;
    // LOCK XADD [RDI], AL/AX/EAX/RAX.
    std::vector<u8> code = {0xF0};
    if (width == 16) code.push_back(0x66);
    if (width == 64) code.push_back(0x48);
    code.insert(code.end(), {0x0F, u8(width == 8 ? 0xC0 : 0xC1), 0x07});
    model.phys_mem.write_bytes(0x100000, code.data(), code.size());
    model.zRIP = 0x100000;
    model.zstep(UNIT);
    ASSERT_EQ(model.zfault_pending, true);
    ASSERT_EQ(model.zfault_vector, 14);
    ASSERT_EQ(model.zfault_error_code, 3);
    ASSERT_EQ(model.zCR2, 0x101008UL);
    ASSERT_EQ(model.zRIP, 0x100000UL);
    ASSERT_EQ(model.zGPR.data[0], original_rax);
    ASSERT_EQ(model.phys_mem.read64(0x300008), old_memory);
    ASSERT_EQ(model.zCF, 0); ASSERT_EQ(model.zPF, 0); ASSERT_EQ(model.zAF, 0);
    ASSERT_EQ(model.zZF, 0); ASSERT_EQ(model.zSF, 1); ASSERT_EQ(model.zOF, 1);
    // Repair the copy-on-write protection and restart the same instruction.
    model.phys_mem.write64(pte, 0x300003);
    model.z__tlb_flush(UNIT);
    model.zstep(UNIT);
    ASSERT_EQ(model.zfault_pending, false);
    ASSERT_EQ(model.zRIP, 0x100000UL + code.size());
    const u64 expected_rax = width == 32 ? old_memory :
                            (original_rax & ~mask) | old_memory;
    ASSERT_EQ(model.zGPR.data[0], expected_rax);
    ASSERT_EQ(model.phys_mem.read64(0x300008), 0UL);
    ASSERT_EQ(model.zCF, 1); ASSERT_EQ(model.zZF, 1); ASSERT_EQ(model.zOF, 0);
    model.model_fini();
  }
}

int main() {
  printf("Paging tests:\n");

  run_test_identity_map_2mb();
  run_test_non_identity_4kb_mapping();
  run_test_page_fault_not_present();
  run_test_accessed_dirty_bits();
  run_test_write_protect();
  run_test_tlb_keeps_access_rights();
  run_test_rights_combine_across_levels();
  run_test_huge_page_1gb();
  run_test_store_through_paging();
  run_test_cross_page_instruction_fetch_fault();
  run_test_cross_page_data_faults();
  run_test_xadd_write_fault_restart();

  // 5-level paging (LA57) tests
  run_test_la57_identity_map_4kb();
  run_test_la57_write_segment_bases();
  run_test_la57_canonical_boundary();
  run_test_relative_branch_at_canonical_boundary();
  run_test_la57_masked_store_at_boundary();
  run_test_la57_non_identity_4kb();
  run_test_la57_1gb_huge_page();
  run_test_la57_accessed_dirty();

  // 32-bit paging tests
  run_test_paging_32bit_identity_4kb();
  run_test_paging_32bit_4mb_page();
  run_test_paging_pse36();
  run_test_paging_pse36_reserved();
  run_test_paging_reserved_frames();
  run_test_paging_32bit_fault_not_present();
  run_test_tlb_stale_until_invlpg();
  run_test_tlb_global_survives_cr3_load();
  run_test_page_fault_invalidates_stale_entry();
  run_test_outs_page_boundary_width();
  run_test_rep_outs_page_fault_restart();

  // PAE paging tests
  run_test_paging_pae_identity_2mb();
  run_test_paging_pae_4kb();
  run_test_reserved_bits_fault();
  run_test_paging_32bit_4mb_pse36();
  run_test_pae_pdptes_loaded_with_cr3();
  run_test_pae_pdpte_reserved_gp();
  run_test_cr_write_gp_checks();
  run_test_pae_activation_faults();
  run_test_pae_reload_triggers();
  run_test_pae_reload_rollback();
  run_test_pae_demand_faults();

  printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
  return tests_failed > 0 ? 1 : 0;
}
