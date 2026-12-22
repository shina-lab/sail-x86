// Tests for IDT-based exception delivery in system mode.
// Verifies that faults are delivered through the IDT with correct
// interrupt frame layout, flag clearing, and SS handling.

#include "sail_x86_model.h"
#include "x86-helpers.h"
#include <cassert>
#include <cstdio>
#include <cstring>

// =========================================================================
// IDT gate descriptor builder
//
// Layout (SDM Vol.3 Figure 7-8, 64-bit IDT gate):
//   Byte 0-1:  Offset[15:0]
//   Byte 2-3:  Segment Selector
//   Byte 4:    IST[2:0] (bits 2:0), reserved (bits 7:3)
//   Byte 5:    Type[3:0] (bits 3:0), 0 (bit 4), DPL[1:0] (bits 6:5), P (bit 7)
//   Byte 6-7:  Offset[31:16]
//   Byte 8-11: Offset[63:32]
//   Byte 12-15: Reserved
// =========================================================================

static void write_idt_gate(PhysicalMemory &mem, u64 idt_base, int vector,
                           u64 handler_offset, u16 selector, u8 ist,
                           u8 type, u8 dpl, bool present) {
  u64 addr = idt_base + vector * 16;

  u64 lo = 0;
  lo |= (handler_offset & 0xFFFF);              // Offset[15:0] in bits 15:0
  lo |= ((u64)selector << 16);                  // Selector in bits 31:16
  lo |= ((u64)(ist & 0x7) << 32);               // IST in bits 34:32
  lo |= ((u64)(type & 0xF) << 40);              // Type in bits 43:40
  lo |= ((u64)(dpl & 0x3) << 45);               // DPL in bits 46:45
  lo |= (present ? (1ULL << 47) : 0);           // P in bit 47
  lo |= ((handler_offset >> 16) & 0xFFFF) << 48;// Offset[31:16] in bits 63:48

  u64 hi = (handler_offset >> 32) & 0xFFFFFFFF; // Offset[63:32]

  mem.write64(addr, lo);
  mem.write64(addr + 8, hi);
}

// =========================================================================
// Model initialization with IDT + TSS for exception delivery
// =========================================================================

static const u64 IDT_BASE   = 0x4000;   // IDT at 0x4000
static const u64 TSS_BASE   = 0x5000;   // TSS at 0x5000
static const u64 GDT_BASE   = 0x6000;   // GDT at 0x6000
static const u64 STACK_ADDR = 0x80000;   // Stack top
static const u64 CODE_ADDR  = 0x100000;  // Code address

static void init_model(x86::Model &model, u64 ram_size = 4 * 1024 * 1024) {
  model.model_init();
  model.zinitializze_registers(UNIT);
  enable_all_features(model);

  model.zsystem_mode = true;
  model.za20_enabled = true;
  model.zcur_mode = x86::zLongMode;
  model.zcur_cpl = 0;
  model.zSegCache.data[x86::SEG_CS].zseg_l = 1;

  // CR0: PE + ET + NE + WP + PG
  model.zCR0 = (1UL << 0) | (1UL << 4) | (1UL << 5) | (1UL << 16) | (1UL << 31);
  // CR4: PAE + OSFXSR
  model.zCR4 = (1UL << 5) | (1UL << 9);
  // EFER: SCE + LME + LMA + NXE
  model.zEFER = (1UL << 0) | (1UL << 8) | (1UL << 10) | (1UL << 11);

  assert(model.phys_mem.init(ram_size));

  // Set up identity-mapped page tables using 2MB pages
  // PML4 at 0x1000, PDPT at 0x2000, PD at 0x3000
  model.phys_mem.write64(0x1000, 0x2000 | 0x03);
  model.phys_mem.write64(0x2000, 0x3000 | 0x03);
  for (int i = 0; i < 512; i++)
    model.phys_mem.write64(0x3000 + i * 8, (i * 0x200000ULL) | 0x83);
  model.zCR3 = 0x1000;

  for (int i = 0; i < 16; i++)
    model.zGPR.data[i] = 0;
  model.zGPR.data[4] = STACK_ADDR;  // RSP

  // Set up IDTR
  model.zIDTR_base = IDT_BASE;
  model.zIDTR_limit = 256 * 16 - 1;

  // Set up TSS
  model.zTR_base = TSS_BASE;
  model.zTR_limit = 0x67;  // Minimum 64-bit TSS size

  // TSS RSP0 at offset 4
  model.phys_mem.write64(TSS_BASE + 4, STACK_ADDR);

  // GDT: null, 64-bit ring-0 code (0x08), data (0x10), 64-bit ring-3 code
  // (0x18), conforming 64-bit code of DPL 3 (0x20), 32-bit code (0x28).
  model.phys_mem.write64(GDT_BASE + 0x00, 0);
  model.phys_mem.write64(GDT_BASE + 0x08, 0x00209B0000000000ULL);
  model.phys_mem.write64(GDT_BASE + 0x10, 0x0000930000000000ULL);
  model.phys_mem.write64(GDT_BASE + 0x18, 0x0020FB0000000000ULL);
  model.phys_mem.write64(GDT_BASE + 0x20, 0x0020FF0000000000ULL);
  model.phys_mem.write64(GDT_BASE + 0x28, 0x00CF9B000000FFFFULL);
  model.zGDTR_base = GDT_BASE;
  model.zGDTR_limit = 0x2F;
  model.zKERNEL_GS_BASE = 0;

  // Clear flags
  model.zNT = 0;
  model.zRF = 0;
}

enum RunResult { RUN_OK = 0, RUN_HALTED = 1, RUN_FAULTED = 2 };

static int run_code(x86::Model &model, const u8 *code, size_t len,
                    u64 max_insns = 1000, u64 code_addr = CODE_ADDR) {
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

// =========================================================================
// Test framework
// =========================================================================

static int tests_passed = 0;
static int tests_failed = 0;

#define TEST(name) \
  static void test_##name(); \
  static void run_test_##name() { \
    printf("  %-50s", #name); \
    fflush(stdout); \
    int failures_before = tests_failed; \
    test_##name(); \
    if (tests_failed == failures_before) { \
      printf("PASS\n"); \
      tests_passed++; \
    } \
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

TEST(divide_error_delivery) {
  // DIV by zero should trigger #DE (vector 0) through the IDT.
  // Handler is a HLT at a known address.
  x86::Model model;
  init_model(model);

  u64 handler_addr = 0x200000;
  // Handler: just HLT
  u8 handler_code[] = { 0xF4 };  // hlt
  model.phys_mem.write_bytes(handler_addr, handler_code, sizeof(handler_code));

  // Set up IDT gate for #DE (vector 0): interrupt gate (0xE), DPL 0, present
  write_idt_gate(model.phys_mem, IDT_BASE, 0, handler_addr, 0x08, 0, 0x0E, 0, true);

  // DIV RCX with RCX=0: RAX / RCX
  model.zGPR.data[0] = 42;  // RAX = dividend
  model.zGPR.data[2] = 0;   // RDX = 0 (high half of dividend)
  model.zGPR.data[1] = 0;   // RCX = 0 (divisor → #DE)

  u8 code[] = {
    0x48, 0xF7, 0xF1,  // div rcx
    0xF4,              // hlt (should not reach)
  };

  int kind = run_code(model, code, sizeof(code));

  // Should halt at the handler
  ASSERT_EQ(kind, RUN_HALTED);
  // The handler is a single HLT; HLT commits the post-HLT RIP.
  ASSERT_EQ((u64)model.zRIP, handler_addr + 1);  // halted after the handler HLT

  // Verify interrupt frame on stack: SS, RSP, RFLAGS, CS, RIP
  // #DE has no error code
  u64 rsp = model.zGPR.data[4];
  u64 frame_rip = model.phys_mem.read64(rsp);         // RIP
  u64 frame_rsp = model.phys_mem.read64(rsp + 24);    // RSP

  // Faulting RIP should point at the DIV instruction
  ASSERT_EQ(frame_rip, CODE_ADDR);
  // Old RSP
  ASSERT_EQ(frame_rsp, STACK_ADDR);

  model.model_fini();
}

TEST(gp_fault_delivery_with_error_code) {
  // Trigger #GP (vector 13) and verify error code is pushed.
  // Use an invalid MSR read (RDMSR with invalid MSR number).
  x86::Model model;
  init_model(model);

  u64 handler_addr = 0x200000;
  u8 handler_code[] = { 0xF4 };  // hlt
  model.phys_mem.write_bytes(handler_addr, handler_code, sizeof(handler_code));

  // Set up IDT gate for #GP (vector 13)
  write_idt_gate(model.phys_mem, IDT_BASE, 13, handler_addr, 0x08, 0, 0x0E, 0, true);

  // A zero gate fails the type check before its present bit is tested.
  u8 code[] = {
    0xCD, 0x80,  // int 0x80
    0xF4,        // hlt (should not reach)
  };

  int kind = run_code(model, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zRIP, handler_addr + 1);  // halted after the handler HLT

  // #GP has error code. Stack: error_code, RIP, CS, RFLAGS, RSP, SS
  u64 rsp = model.zGPR.data[4];
  u64 err_code  = model.phys_mem.read64(rsp);          // error code
  u64 frame_rip = model.phys_mem.read64(rsp + 8);      // RIP

  // Error code for #GP from INT with invalid gate: vector*8 + 2
  // Vector 0x80 = 128, so error code = 128*8 + 2 = 1026
  ASSERT_EQ(err_code, 128UL * 8 + 2);
  // Faulting RIP should be the INT instruction
  ASSERT_EQ(frame_rip, CODE_ADDR);

  model.model_fini();
}

TEST(interrupt_gate_clears_if) {
  // Interrupt gate (type 0xE) should clear IF.
  // Trap gate (type 0xF) should NOT clear IF.
  x86::Model model;
  init_model(model);

  // Set IF before the fault
  model.zIF_flag = 1;

  u64 handler_addr = 0x200000;
  u8 handler_code[] = { 0xF4 };
  model.phys_mem.write_bytes(handler_addr, handler_code, sizeof(handler_code));

  // #DE gate as interrupt gate (0xE)
  write_idt_gate(model.phys_mem, IDT_BASE, 0, handler_addr, 0x08, 0, 0x0E, 0, true);

  model.zGPR.data[0] = 1;
  model.zGPR.data[2] = 0;
  model.zGPR.data[1] = 0;  // DIV by zero → #DE
  u8 code[] = { 0x48, 0xF7, 0xF1, 0xF4 };

  int kind = run_code(model, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);

  // IF should be cleared by interrupt gate
  ASSERT_EQ((u64)model.zIF_flag, 0UL);

  // RFLAGS on stack should have IF=1 (saved before clearing)
  u64 rsp = model.zGPR.data[4];
  u64 frame_rfl = model.phys_mem.read64(rsp + 16);
  ASSERT_EQ((frame_rfl >> 9) & 1, 1UL);  // IF was 1 when saved

  model.model_fini();
}

TEST(trap_gate_preserves_if) {
  // Trap gate (type 0xF) should NOT clear IF.
  x86::Model model;
  init_model(model);

  model.zIF_flag = 1;

  u64 handler_addr = 0x200000;
  u8 handler_code[] = { 0xF4 };
  model.phys_mem.write_bytes(handler_addr, handler_code, sizeof(handler_code));

  // #DE gate as trap gate (0xF)
  write_idt_gate(model.phys_mem, IDT_BASE, 0, handler_addr, 0x08, 0, 0x0F, 0, true);

  model.zGPR.data[0] = 1;
  model.zGPR.data[2] = 0;
  model.zGPR.data[1] = 0;
  u8 code[] = { 0x48, 0xF7, 0xF1, 0xF4 };

  int kind = run_code(model, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);

  // IF should be preserved (trap gate doesn't clear it)
  ASSERT_EQ((u64)model.zIF_flag, 1UL);

  model.model_fini();
}

TEST(tf_nt_rf_cleared_on_delivery) {
  // SDM Vol.3 §7.12.1.3: TF, NT, RF are cleared after saving RFLAGS.
  x86::Model model;
  init_model(model);

  // Set TF, NT, RF before the fault
  model.zTF = 1;
  model.zNT = 1;
  model.zRF = 1;

  u64 handler_addr = 0x200000;
  u8 handler_code[] = { 0xF4 };
  model.phys_mem.write_bytes(handler_addr, handler_code, sizeof(handler_code));

  write_idt_gate(model.phys_mem, IDT_BASE, 0, handler_addr, 0x08, 0, 0x0E, 0, true);

  model.zGPR.data[0] = 1;
  model.zGPR.data[2] = 0;
  model.zGPR.data[1] = 0;
  u8 code[] = { 0x48, 0xF7, 0xF1, 0xF4 };

  int kind = run_code(model, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);

  // TF, NT, RF should all be cleared
  ASSERT_EQ((u64)model.zTF, 0UL);
  ASSERT_EQ((u64)model.zNT, 0UL);
  ASSERT_EQ((u64)model.zRF, 0UL);

  // But they should be set in the saved RFLAGS on stack
  u64 rsp = model.zGPR.data[4];
  u64 frame_rfl = model.phys_mem.read64(rsp + 16);
  ASSERT_EQ((frame_rfl >> 8) & 1, 1UL);   // TF was 1
  ASSERT_EQ((frame_rfl >> 14) & 1, 1UL);  // NT was 1
  ASSERT_EQ((frame_rfl >> 16) & 1, 1UL);  // RF was 1

  model.model_fini();
}

TEST(stack_alignment_16byte) {
  // SDM Vol.3 §7.14.2: RSP is aligned to 16-byte boundary before pushing.
  x86::Model model;
  init_model(model);

  // Set RSP to a non-16-byte-aligned value
  model.zGPR.data[4] = 0x80008;  // Not 16-byte aligned

  u64 handler_addr = 0x200000;
  u8 handler_code[] = { 0xF4 };
  model.phys_mem.write_bytes(handler_addr, handler_code, sizeof(handler_code));

  write_idt_gate(model.phys_mem, IDT_BASE, 0, handler_addr, 0x08, 0, 0x0E, 0, true);

  model.zGPR.data[0] = 1;
  model.zGPR.data[2] = 0;
  model.zGPR.data[1] = 0;
  u8 code[] = { 0x48, 0xF7, 0xF1, 0xF4 };

  int kind = run_code(model, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);

  // RSP should be 16-byte aligned (minus the frame pushes)
  // Frame is 5 * 8 = 40 bytes. Aligned base = 0x80000.
  // RSP = 0x80000 - 40 = 0x7FFD8
  u64 rsp = model.zGPR.data[4];
  // The frame starts at the aligned RSP (0x80000), pushed 5 qwords
  // so new RSP = 0x80000 - 40 = 0x7FFD8
  // Verify the saved RSP is the original unaligned one
  u64 frame_rsp = model.phys_mem.read64(rsp + 24);
  ASSERT_EQ(frame_rsp, 0x80008UL);

  model.model_fini();
}

TEST(int3_software_interrupt) {
  // INT3 (CC) is a software interrupt (trap).
  // - Saved RIP points PAST the INT3 byte (trap, not fault).
  // - No error code is pushed, even though vector 3 normally has none.
  x86::Model model;
  init_model(model);

  u64 handler_addr = 0x200000;
  u8 handler_code[] = { 0xF4 };  // hlt
  model.phys_mem.write_bytes(handler_addr, handler_code, sizeof(handler_code));

  // Set up IDT gate for #BP (vector 3): trap gate (0xF), DPL 0, present
  write_idt_gate(model.phys_mem, IDT_BASE, 3, handler_addr, 0x08, 0, 0x0F, 0, true);

  u8 code[] = {
    0xCC,        // int3
    0xF4,        // hlt (should not reach)
  };

  int kind = run_code(model, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zRIP, handler_addr + 1);  // halted after the handler HLT

  // Stack frame: RIP, CS, RFLAGS, RSP, SS (no error code for software interrupt)
  u64 rsp = model.zGPR.data[4];
  u64 frame_rip = model.phys_mem.read64(rsp);         // RIP
  u64 frame_rsp = model.phys_mem.read64(rsp + 24);    // RSP

  // Saved RIP should point PAST INT3 (CODE_ADDR + 1)
  ASSERT_EQ(frame_rip, CODE_ADDR + 1);
  // Old RSP
  ASSERT_EQ(frame_rsp, STACK_ADDR);

  model.model_fini();
}

TEST(int_n_no_error_code_for_gp_vector) {
  // INT 13 (CD 0D) — software interrupt to vector 13 (#GP).
  // SDM Vol.3 §6.13: software interrupts do NOT push error codes,
  // even when the vector normally has one.
  x86::Model model;
  init_model(model);

  u64 handler_addr = 0x200000;
  u8 handler_code[] = { 0xF4 };  // hlt
  model.phys_mem.write_bytes(handler_addr, handler_code, sizeof(handler_code));

  // Set up IDT gate for #GP (vector 13): interrupt gate (0xE), DPL 0, present
  write_idt_gate(model.phys_mem, IDT_BASE, 13, handler_addr, 0x08, 0, 0x0E, 0, true);

  u8 code[] = {
    0xCD, 0x0D,  // int 13
    0xF4,        // hlt (should not reach)
  };

  int kind = run_code(model, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zRIP, handler_addr + 1);  // halted after the handler HLT

  // Stack frame: RIP, CS, RFLAGS, RSP, SS — NO error code
  // (Unlike a real #GP fault which would push error code)
  u64 rsp = model.zGPR.data[4];
  u64 frame_rip = model.phys_mem.read64(rsp);         // RIP (not error code!)
  u64 frame_rsp = model.phys_mem.read64(rsp + 24);    // RSP

  // Saved RIP should point PAST "INT 13" (CODE_ADDR + 2)
  ASSERT_EQ(frame_rip, CODE_ADDR + 2);
  ASSERT_EQ(frame_rsp, STACK_ADDR);

  model.model_fini();
}

TEST(int_n_saved_rip) {
  // INT n (CD imm8) is a trap: saved RIP points past the 2-byte instruction.
  x86::Model model;
  init_model(model);

  u64 handler_addr = 0x200000;
  u8 handler_code[] = { 0xF4 };
  model.phys_mem.write_bytes(handler_addr, handler_code, sizeof(handler_code));

  // Use vector 0x80 (typical Linux syscall vector)
  write_idt_gate(model.phys_mem, IDT_BASE, 0x80, handler_addr, 0x08, 0, 0x0E, 0, true);

  u8 code[] = {
    0xCD, 0x80,  // int 0x80
    0xF4,        // hlt (should not reach)
  };

  int kind = run_code(model, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);

  u64 rsp = model.zGPR.data[4];
  u64 frame_rip = model.phys_mem.read64(rsp);

  // Saved RIP should be past the 2-byte INT instruction
  ASSERT_EQ(frame_rip, CODE_ADDR + 2);

  model.model_fini();
}

TEST(long_int_conforming_target) {
  // A conforming ring-0 code segment need not switch away from CPL 3.
  x86::Model model;
  init_model(model);
  model.phys_mem.write64(0x1000, 0x2007);
  model.phys_mem.write64(0x2000, 0x3007);
  model.phys_mem.write64(0x3000, 0x87);
  model.phys_mem.write64(0x6008, 0x00af9e000000ffff);
  model.zcur_cpl = 3;
  model.zSegReg.data[x86::SEG_CS] = 0x23;
  model.zSegReg.data[x86::SEG_SS] = 0x2b;
  model.zGPR.data[4] = STACK_ADDR - 0x100;
  write_idt_gate(model.phys_mem, IDT_BASE, 3, 0x7000, 8, 0, 0xe, 3, true);
  const u8 code[] = {0xcc};
  ASSERT_EQ(run_code(model, code, sizeof(code), 1), RUN_OK);
  ASSERT_EQ(model.zRIP, 0x7000UL);
  ASSERT_EQ(model.zcur_cpl, 3);
  ASSERT_EQ(model.zSegReg.data[x86::SEG_CS], 0xbUL);
  ASSERT_EQ(model.zSegReg.data[x86::SEG_SS], 0x2bUL);
  ASSERT_EQ(model.zGPR.data[4], STACK_ADDR - 0x100 - 40);
  ASSERT_EQ(model.phys_mem.read8(0x600d), 0x9fU);  // accessed bit
  model.model_fini();
}

TEST(long_int_short_tss) {
  x86::Model model;
  init_model(model);
  model.zTR = 0x18;
  model.zTR_limit = 0x2a;  // IST1 spans bytes 24h to 2Bh
  write_idt_gate(model.phys_mem, IDT_BASE, 3, 0x7000, 8, 1, 0xe, 0, true);
  write_idt_gate(model.phys_mem, IDT_BASE, 10, 0x7200, 8, 0, 0xe, 0, true);
  const u8 code[] = {0xcc};
  ASSERT_EQ(run_code(model, code, sizeof(code), 1), RUN_OK);
  ASSERT_EQ(model.zRIP, 0x7200UL);
  ASSERT_EQ(model.phys_mem.read64(STACK_ADDR - 48), 0x18UL);
  ASSERT_EQ(model.phys_mem.read64(STACK_ADDR - 40), CODE_ADDR);
  model.model_fini();
}

TEST(triple_fault) {
  // No valid gates. #DE and then #GP are contributory, so delivery
  // escalates to #DF. Its own failure is reported as a terminal #MC.
  x86::Model model;
  init_model(model);
  model.zGPR.data[1] = 0;
  const u8 code[] = {0xf7,0xf1};  // div ecx
  ASSERT_EQ(run_code(model, code, sizeof(code), 1), RUN_FAULTED);
  ASSERT_EQ(model.zfault_vector, model.zEXN_MC);
  ASSERT_EQ(model.zexception_depth, 0);
  ASSERT_EQ(model.zGPR.data[4], STACK_ADDR);
  model.model_fini();
}

// =========================================================================
// Protected mode (32-bit) exception delivery tests
// =========================================================================

// Write an 8-byte protected mode IDT gate descriptor.
static void write_idt_gate_32(PhysicalMemory &mem, u64 idt_base, int vector,
                               u32 handler_offset, u16 selector,
                               u8 type, u8 dpl, bool present) {
  u64 addr = idt_base + vector * 8;

  u32 lo = 0;
  lo |= (handler_offset & 0xFFFF);              // Offset[15:0]
  lo |= ((u32)selector << 16);                  // Selector

  u32 hi = 0;
  hi |= ((handler_offset >> 16) & 0xFFFF) << 16;// Offset[31:16]
  hi |= ((u32)(type & 0xF) << 8);               // Type in bits 11:8
  hi |= ((u32)(dpl & 0x3) << 13);               // DPL in bits 14:13
  hi |= (present ? (1U << 15) : 0);             // P in bit 15

  mem.write32(addr, lo);
  mem.write32(addr + 4, hi);
}

static const u64 IDT32_BASE = 0x4000;
static const u64 TSS32_BASE = 0x5000;

static void init_model_32(x86::Model &model, u64 ram_size = 4 * 1024 * 1024) {
  model.model_init();
  model.zinitializze_registers(UNIT);
  enable_all_features(model);

  model.zsystem_mode = true;
  model.za20_enabled = true;
  model.zcur_mode = x86::zProtectedMode;
  model.zcur_cpl = 0;

  // CR0: PE + ET + NE + WP + PG
  model.zCR0 = (1UL << 0) | (1UL << 4) | (1UL << 5) | (1UL << 16) | (1UL << 31);
  // CR4: PSE + OSFXSR (no PAE)
  model.zCR4 = (1UL << 4) | (1UL << 9);
  // EFER: no LME, no LMA
  model.zEFER = 0;

  assert(model.phys_mem.init(ram_size));

  // Set up identity-mapped 4MB pages
  u64 pd_addr = 0x10000;
  model.zCR3 = pd_addr;
  model.phys_mem.write32(pd_addr + 0 * 4, 0x00000083); // PD[0] = 4MB, P+RW
  model.phys_mem.write32(pd_addr + 1 * 4, 0x00400083); // PD[1] = 4MB at 4MB

  for (int i = 0; i < 16; i++)
    model.zGPR.data[i] = 0;
  model.zGPR.data[4] = STACK_ADDR; // ESP

  // Flat 4GB segments
  for (int i = 0; i < 6; i++) {
    model.zSegCache.data[i].zseg_base = 0;
    model.zSegCache.data[i].zseg_limit = 0xFFFFFFFF;
    model.zSegCache.data[i].zseg_present = 1;
    model.zSegCache.data[i].zseg_s = 1;
    model.zSegCache.data[i].zseg_type = i == x86::SEG_CS ? 0xa : 0x2;
    model.zSegCache.data[i].zseg_g = 1;
    model.zSegCache.data[i].zseg_db = 1;
  }

  // IDTR: 8-byte gates, 256 entries
  model.zIDTR_base = IDT32_BASE;
  model.zIDTR_limit = 256 * 8 - 1;

  // TSS (32-bit): ESP0 at offset 4, SS0 at offset 8
  model.zTR_base = TSS32_BASE;
  model.zTR_limit = 0x67;
  model.phys_mem.write32(TSS32_BASE + 4, STACK_ADDR);  // ESP0
  model.phys_mem.write16(TSS32_BASE + 8, 0x10);        // SS0

  model.zGDTR_base = 0x6000;
  model.zGDTR_limit = 0x17;
  model.phys_mem.write64(0x6008, 0x00cf9b000000ffffULL);
  model.phys_mem.write64(0x6010, 0x00cf93000000ffffULL);
  model.zKERNEL_GS_BASE = 0;

  model.zNT = 0;
  model.zRF = 0;
}

static u64 legacy_desc(u32 base, u16 limit, u8 access) {
  return limit | ((u64)(base & 0xffff) << 16)
      | ((u64)((base >> 16) & 0xff) << 32) | ((u64)access << 40)
      | ((u64)(base >> 24) << 56);
}

TEST(legacy_interrupt_segmented_stacks) {
  for (bool gate32 : {false, true}) for (bool inward : {false, true}) {
    x86::Model model;
    init_model_32(model);
    model.zCR0 = 1; // Segmentation without paging for this fixture.
    model.zCR4 = 0;
    model.zGDTR_limit = 0x27;
    const unsigned level = inward ? 1 : 3;
    model.phys_mem.write64(0x6008, legacy_desc(0x10000, 0xffff, 0xfb));
    model.phys_mem.write64(0x6010, legacy_desc(0x20000, 0xffff, 0x9b | (level << 5)));
    model.phys_mem.write64(0x6018, legacy_desc(0x30000, 0xffff, 0xf3));
    model.phys_mem.write64(0x6020, legacy_desc(0x40000, 0xffff, 0x93 | (level << 5)));
    model.zload_segment_register(x86::SEG_CS, 0xb);
    model.zload_segment_register(x86::SEG_SS, 0x1b);
    model.zcur_cpl = 3;
    model.zGPR.data[4] = 0x11220800;
    model.zIF_flag = 1;
    // Exercise a 16-bit TSS with a 32-bit gate and vice versa.
    model.zTR = 0x28;
    model.zTR_type = gate32 ? 3 : 0xb;
    const unsigned off = gate32 ? level * 4 + 2 : level * 8 + 4;
    if (gate32) model.phys_mem.write16(TSS32_BASE + off, 0x900);
    else model.phys_mem.write32(TSS32_BASE + off, 0x900);
    model.phys_mem.write16(TSS32_BASE + off + (gate32 ? 2 : 4), 0x20 | level);
    // INT 13 uses an exception vector but must not push an error code.
    write_idt_gate_32(model.phys_mem, IDT32_BASE, 13, 0x300, 0x10,
                      gate32 ? 0xf : 6, 3, true);
    const u8 code[] = {0xcd, 13};
    model.phys_mem.write_bytes(0x10100, code, sizeof(code));
    model.zRIP = 0x100;
    model.zstep(UNIT);
    ASSERT_EQ(model.zfault_pending, false);
    ASSERT_EQ((u64)model.zRIP, 0x300UL);
    ASSERT_EQ((u64)model.zcur_cpl, level);
    ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_CS], 0x10UL | level);
    ASSERT_EQ((u64)model.zIF_flag, gate32 ? 1UL : 0UL);
    const unsigned slot = gate32 ? 4 : 2;
    const unsigned count = inward ? 5 : 3;
    const u64 sp = (inward ? 0x900 : 0x800) - count * slot;
    const u64 base = inward ? 0x40000 : 0x30000;
    ASSERT_EQ((u64)model.zGPR.data[4], 0x11220000 | sp);
    ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_SS].zseg_base, base);
    ASSERT_EQ(model.phys_mem.read16(base + sp), 0x102);
    ASSERT_EQ(model.phys_mem.read16(base + sp + slot), 0xb);
    ASSERT_EQ(model.phys_mem.read16(base + sp + slot * 2) & 0x202, 0x202);
    if (inward) {
      ASSERT_EQ(model.phys_mem.read16(base + sp + slot * 3), 0x800);
      ASSERT_EQ(model.phys_mem.read16(base + sp + slot * 4), 0x1b);
      if (gate32) ASSERT_EQ(model.phys_mem.read32(base + sp + slot * 3), 0x11220800U);
    }
    ASSERT_EQ(model.phys_mem.read16(sp), 0); // No erroneous flat stack write.
    // Give the handler's ESP high half a distinct value before IRET.
    model.zGPR.data[4] = 0x33440000 | sp;
    model.zload_segment_register(x86::SEG_DS, 0x20 | level);
    model.zload_segment_register(x86::SEG_ES, 0x1b);
    const u8 iret[] = {0x66, 0xcf};
    model.phys_mem.write_bytes(0x20300, gate32 ? iret : iret + 1, gate32 ? 2 : 1);
    model.zstep(UNIT);
    ASSERT_EQ(model.zfault_pending, false);
    ASSERT_EQ((u64)model.zRIP, 0x102UL);
    ASSERT_EQ((u64)model.zcur_cpl, 3UL);
    ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_SS], 0x1bUL);
    ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_SS].zseg_base, 0x30000UL);
    ASSERT_EQ((u64)model.zGPR.data[4], 0x33440800UL);
    ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_DS], inward ? 0UL : 0x23UL);
    ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_ES], 0x1bUL);
    if (inward) ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_DS].zseg_present, 0UL);
    model.model_fini();
  }
}

TEST(pm32_divide_error_delivery) {
  // 32-bit protected mode: DIV by zero triggers #DE through 8-byte IDT gate
  x86::Model model;
  init_model_32(model);

  u64 handler_addr = 0x200000;
  u8 handler_code[] = { 0xF4 };  // hlt
  model.phys_mem.write_bytes(handler_addr, handler_code, sizeof(handler_code));

  // 32-bit interrupt gate (type 0x0E), DPL 0, present
  write_idt_gate_32(model.phys_mem, IDT32_BASE, 0, handler_addr, 0x08, 0x0E, 0, true);

  // DIV ECX with ECX=0
  model.zGPR.data[0] = 42;  // EAX
  model.zGPR.data[2] = 0;   // EDX = 0
  model.zGPR.data[1] = 0;   // ECX = 0 → #DE

  // div ecx (32-bit, no REX prefix)
  u8 code[] = { 0xF7, 0xF1, 0xF4 };
  int kind = run_code(model, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zRIP, handler_addr + 1);  // halted after the handler HLT

  // Verify 32-bit interrupt frame: EFLAGS, CS, EIP (no error code for #DE)
  u32 esp = (u32)model.zGPR.data[4];
  u32 frame_eip    = model.phys_mem.read32(esp);
  u32 frame_cs     = model.phys_mem.read32(esp + 4);
  u32 frame_eflags = model.phys_mem.read32(esp + 8);

  ASSERT_EQ((u64)frame_eip, CODE_ADDR);
  ASSERT_EQ((u64)(frame_cs & 0xFFFF), 0UL);  // Old CS (flat model, selector 0)
  // EFLAGS should have some reasonable value (at least bit 1 = reserved = 1)
  ASSERT_EQ((u64)(frame_eflags & 0x2), 0x2UL);

  model.model_fini();
}

TEST(pm32_interrupt_gate_clears_if) {
  // 32-bit interrupt gate should clear IF
  x86::Model model;
  init_model_32(model);
  model.zIF_flag = 0b1;  // Start with IF=1

  u64 handler_addr = 0x200000;
  u8 handler_code[] = { 0xF4 };
  model.phys_mem.write_bytes(handler_addr, handler_code, sizeof(handler_code));

  write_idt_gate_32(model.phys_mem, IDT32_BASE, 0, handler_addr, 0x08, 0x0E, 0, true);

  model.zGPR.data[0] = 42;
  model.zGPR.data[2] = 0;
  model.zGPR.data[1] = 0;

  u8 code[] = { 0xF7, 0xF1, 0xF4 };
  int kind = run_code(model, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  // IF should be cleared by interrupt gate
  ASSERT_EQ((u64)model.zIF_flag, 0UL);

  model.model_fini();
}

TEST(pm32_trap_gate_preserves_if) {
  // 32-bit trap gate should NOT clear IF
  x86::Model model;
  init_model_32(model);
  model.zIF_flag = 0b1;

  u64 handler_addr = 0x200000;
  u8 handler_code[] = { 0xF4 };
  model.phys_mem.write_bytes(handler_addr, handler_code, sizeof(handler_code));

  // Trap gate (type 0x0F)
  write_idt_gate_32(model.phys_mem, IDT32_BASE, 0, handler_addr, 0x08, 0x0F, 0, true);

  model.zGPR.data[0] = 42;
  model.zGPR.data[2] = 0;
  model.zGPR.data[1] = 0;

  u8 code[] = { 0xF7, 0xF1, 0xF4 };
  int kind = run_code(model, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  // IF should still be set (trap gate doesn't clear it)
  ASSERT_EQ((u64)model.zIF_flag, 1UL);

  model.model_fini();
}

TEST(pm32_interrupt_reloads_ss_cache) {
  // SDM Vol.3A §§3.4.3, 7.12.1: an interprivilege INT loads both the
  // selector and descriptor cache of the TSS's stack segment. FreeBSD
  // BTX enters from a client whose SS base is 0xA000 into a flat stack.
  x86::Model model;
  init_model_32(model);
  model.zCR0 &= ~(1ULL << 31);  // No paging: isolate segmentation.
  model.zGDTR_base = 0x6000;
  model.zGDTR_limit = 0x27;
  model.phys_mem.write64(0x6008, 0x00CF9A000000FFFFULL); // kernel CS
  model.phys_mem.write64(0x6010, 0x004092000000FFFFULL); // kernel SS, base 0
  model.phys_mem.write64(0x6018, 0x00CFFA000000FFFFULL); // user CS
  model.phys_mem.write64(0x6020, 0x00CFF200A000FFFFULL); // user SS, base 0xA000
  model.zload_segment_register(x86::SEG_CS, 0x1B);
  model.zload_segment_register(x86::SEG_SS, 0x23);
  model.zcur_cpl = 3;
  model.zIF_flag = 0;
  constexpr u32 user_esp = 0x94BE0;
  constexpr u32 kernel_esp = 0x1800;
  model.zGPR.data[4] = user_esp;
  model.phys_mem.write32(TSS32_BASE + 4, kernel_esp);
  model.phys_mem.write16(TSS32_BASE + 8, 0x10);
  write_idt_gate_32(model.phys_mem, IDT32_BASE, 0x30, 0x200000,
                    0x08, 0x0E, 3, true);

  // Read the saved ESP through SS, use the handler stack, and return.
  const u8 handler[] = {0x8B, 0x44, 0x24, 0x0C, // mov eax,[esp+12]
                        0x16, 0x5B,             // push ss; pop ebx
                        0xCF};                  // iretd
  model.phys_mem.write_bytes(0x200000, handler, sizeof(handler));
  const u8 code[] = {0xCD, 0x30, 0x90};
  model.phys_mem.write_bytes(CODE_ADDR, code, sizeof(code));
  model.zRIP = CODE_ADDR;
  model.zstep(UNIT);
  ASSERT_EQ(model.zfault_pending, false);
  ASSERT_EQ((u64)model.zRIP, 0x200000UL);
  ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_SS], 0x10UL);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_SS].zseg_base, 0UL);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_SS].zseg_limit, 0xFFFFUL);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_SS].zseg_dpl, 0UL);
  ASSERT_EQ((u64)model.zGPR.data[4], kernel_esp - 20UL);
  ASSERT_EQ(model.phys_mem.read32(kernel_esp - 8), user_esp);
  for (int i = 0; i < 4; ++i) model.zstep(UNIT);
  ASSERT_EQ(model.zfault_pending, false);
  ASSERT_EQ((u64)model.zGPR.data[0], user_esp);
  ASSERT_EQ((u64)model.zGPR.data[3], 0x10UL);
  ASSERT_EQ((u64)model.zRIP, CODE_ADDR + 2);
  ASSERT_EQ((u64)model.zcur_cpl, 3UL);
  ASSERT_EQ((u64)model.zGPR.data[4], user_esp);
  ASSERT_EQ((u64)model.zSegCache.data[x86::SEG_SS].zseg_base, 0xA000UL);
  model.model_fini();
}

// =========================================================================
// Real mode IVT tests
// =========================================================================

static void init_model_real(x86::Model &model, u64 ram_size = 1024 * 1024) {
  model.model_init();
  model.zinitializze_registers(UNIT);

  model.zsystem_mode = true;
  model.zcur_mode = x86::zRealMode;
  model.zcur_cpl = 0;
  model.zIDTR_base = 0;
  model.zIDTR_limit = 0x3ff;

  // CR0: no PE, no PG
  model.zCR0 = 0;
  model.zCR4 = 0;
  model.zEFER = 0;

  assert(model.phys_mem.init(ram_size));

  for (int i = 0; i < 16; i++)
    model.zGPR.data[i] = 0;
  model.zGPR.data[4] = 0xFFFE;  // SP

  // Real mode segments: base = selector << 4, limit = 0xFFFF
  for (int i = 0; i < 6; i++) {
    model.zSegCache.data[i].zseg_base = 0;
    model.zSegCache.data[i].zseg_limit = 0xFFFF;
    model.zSegCache.data[i].zseg_present = 1;
    model.zSegCache.data[i].zseg_s = 1;
    model.zSegCache.data[i].zseg_type = i == x86::SEG_CS ? 0xa : 0x2;
    model.zSegCache.data[i].zseg_db = 0;  // 16-bit default
  }

  // SS at segment 0x9000 → base = 0x90000
  model.zSegReg.data[x86::SEG_SS] = 0x9000;
  model.zSegCache.data[x86::SEG_SS].zseg_base = 0x90000;

  model.zKERNEL_GS_BASE = 0;
  model.zNT = 0;
  model.zRF = 0;
}

TEST(real_mode_ivt_delivery) {
  // Real mode: DIV by zero triggers interrupt via IVT at physical address 0
  x86::Model model;
  init_model_real(model);

  // Set up IVT entry for vector 0 (#DE): IP=0x0100, CS=0x1000
  // At physical address 0: IP (2 bytes), CS (2 bytes)
  u16 handler_ip = 0x0100;
  u16 handler_cs = 0x1000;
  model.phys_mem.write16(0, handler_ip);
  model.phys_mem.write16(2, handler_cs);

  // Handler at CS:IP = 0x1000:0x0100 = physical 0x10100
  // hlt
  model.phys_mem.write_bytes(0x10100, (const u8[]){0xF4}, 1);

  // Code at CS=0x0000, IP=0x7C00 (typical boot location)
  // div cx with cx=0 → #DE
  model.zSegReg.data[x86::SEG_CS] = 0x0000;
  model.zSegCache.data[x86::SEG_CS].zseg_base = 0;
  model.zGPR.data[0] = 42;   // AX
  model.zGPR.data[2] = 0;    // DX = 0
  model.zGPR.data[1] = 0;    // CX = 0 → #DE

  // div cx (16-bit: F7 F1)
  u8 code[] = { 0xF7, 0xF1, 0xF4 };
  model.phys_mem.write_bytes(0x7C00, code, sizeof(code));
  model.zRIP = 0x7C00;

  u64 count = 0;
  while (count < 100) {
    model.zstep(UNIT);
    if (model.zfault_pending) break;
    if (model.zsystem_state == x86::zSysHalted) break;
    count++;
  }

  // Should halt at the handler
  ASSERT_EQ(model.zsystem_state, x86::zSysHalted);
  ASSERT_EQ((u64)model.zRIP, (u64)(handler_ip + 1));  // halted after the handler HLT
  ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_CS], (u64)handler_cs);

  // Verify 16-bit interrupt frame on stack: FLAGS, CS, IP
  // Stack was at SS:SP = 0x9000:0xFFFE = 0x9FFFE
  // After 3 pushes of 2 bytes each: SP = 0xFFFE - 6 = 0xFFF8
  u16 sp = (u16)model.zGPR.data[4];
  ASSERT_EQ((u64)sp, 0xFFF8UL);

  u64 stack_base = 0x90000;
  u16 frame_ip    = model.phys_mem.read16(stack_base + sp);
  u16 frame_cs    = model.phys_mem.read16(stack_base + sp + 2);
  ASSERT_EQ((u64)frame_ip, 0x7C00UL);  // Faulting IP
  ASSERT_EQ((u64)frame_cs, 0x0000UL);  // Old CS

  // IF should be cleared
  ASSERT_EQ((u64)model.zIF_flag, 0UL);

  model.model_fini();
}

// =========================================================================

// =========================================================================
// External interrupts
// =========================================================================

// Program the master 8259 the way the BIOS leaves it: vectors 8-15, slave
// on IRQ2, 8086 mode; then unmask IRQ0 only.
static void program_pic_base8(x86::Model &model) {
  model.pic_master.write(0x20, 0x11);  // ICW1: edge-triggered, cascade, ICW4 follows
  model.pic_master.write(0x21, 0x08);  // ICW2: vector base 8
  model.pic_master.write(0x21, 0x04);  // ICW3: slave on IRQ2
  model.pic_master.write(0x21, 0x01);  // ICW4: 8086 mode
  model.pic_master.write(0x21, 0xFE);  // OCW1: unmask IRQ0
}

TEST(pm32_external_interrupt_vector8_no_error_code) {
  // IRQ0 through the 8259's default base arrives as vector 8.  It is an
  // interrupt, not #DF, so it carries no error code (SDM Vol.3A Table 7-1,
  // §7.13): the 32-bit frame is EIP, CS, EFLAGS and the handler's IRET
  // returns to the interrupted instruction.  syslinux's protected-mode core
  // runs with IF=1 under a BIOS-programmed PIC and depends on this.
  x86::Model model;
  init_model_32(model);
  program_pic_base8(model);

  u64 handler_addr = 0x200000;
  u8 handler_code[] = { 0xF4 };  // hlt
  model.phys_mem.write_bytes(handler_addr, handler_code, sizeof(handler_code));
  write_idt_gate_32(model.phys_mem, IDT32_BASE, 8, handler_addr, 0x08, 0x0E, 0, true);

  u16 old_cs = model.zSegReg.data[x86::SEG_CS];
  model.zIF_flag = 1;
  model.pic_master.raise_irq(0);

  // The interrupt is taken before the first instruction executes.
  u8 code[] = { 0x90, 0xF4 };  // nop; hlt
  int kind = run_code(model, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zRIP, handler_addr + 1);

  // Frame: EIP, CS, EFLAGS — 12 bytes, no error code.
  u64 esp = model.zGPR.data[4];
  ASSERT_EQ(esp, STACK_ADDR - 12);
  ASSERT_EQ((u64)model.phys_mem.read32(esp), CODE_ADDR);          // EIP of the nop
  ASSERT_EQ((u64)model.phys_mem.read32(esp + 4), (u64)old_cs);    // CS
  ASSERT_EQ((model.phys_mem.read32(esp + 8) >> 9) & 1, 1UL);      // IF was 1
  ASSERT_EQ((u64)model.zIF_flag, 0UL);                             // interrupt gate

  model.model_fini();
}

TEST(sti_delays_pending_interrupt_one_instruction) {
  x86::Model model;
  init_model_32(model);
  program_pic_base8(model);
  const u64 handler = 0x200000;
  model.phys_mem.write8(handler, 0xf4);
  write_idt_gate_32(model.phys_mem, IDT32_BASE, 8, handler, 8, 0xe, 0, true);
  model.zIF_flag = 0;
  model.pic_master.raise_irq(0);
  const u8 code[] = {0xfb, 0xb8,0x78,0x56,0x34,0x12, 0xf4};
  ASSERT_EQ(run_code(model, code, sizeof(code)), RUN_HALTED);
  ASSERT_EQ((u64)model.zGPR.data[0], 0x12345678UL);
  ASSERT_EQ(model.phys_mem.read32(model.zGPR.data[4]), CODE_ADDR + 6);
  model.model_fini();
}

TEST(external_interrupt_vector8_no_error_code) {
  // The same interrupt through a 64-bit gate: SS, RSP, RFLAGS, CS, RIP and
  // no error code.
  x86::Model model;
  init_model(model);
  program_pic_base8(model);

  u64 handler_addr = 0x200000;
  u8 handler_code[] = { 0xF4 };  // hlt
  model.phys_mem.write_bytes(handler_addr, handler_code, sizeof(handler_code));
  write_idt_gate(model.phys_mem, IDT_BASE, 8, handler_addr, 0x08, 0, 0x0E, 0, true);

  model.zIF_flag = 1;
  model.pic_master.raise_irq(0);

  u8 code[] = { 0x90, 0xF4 };  // nop; hlt
  int kind = run_code(model, code, sizeof(code));
  ASSERT_EQ(kind, RUN_HALTED);
  ASSERT_EQ((u64)model.zRIP, handler_addr + 1);

  u64 rsp = model.zGPR.data[4];
  ASSERT_EQ(rsp, STACK_ADDR - 40);
  ASSERT_EQ(model.phys_mem.read64(rsp), CODE_ADDR);        // RIP of the nop
  ASSERT_EQ(model.phys_mem.read64(rsp + 24), STACK_ADDR);  // RSP
  ASSERT_EQ((model.phys_mem.read64(rsp + 16) >> 9) & 1, 1UL);

  model.model_fini();
}

TEST(sti_defers_pending_irq_one_instruction) {
  // SDM Vol.2B STI (4-673), Vol.3A 7.8.1: IF changes immediately, but
  // an IF=0 -> IF=1 STI inhibits maskable interrupts for one instruction.
  for (unsigned mode = 0; mode < 3; ++mode) {
    x86::Model m;
    if (mode == 0) init_model_real(m);
    else if (mode == 1) init_model_32(m);
    else init_model(m);
    program_pic_base8(m);
    const u64 code = mode == 0 ? 0x7C00 : CODE_ADDR;
    const u64 handler = mode == 0 ? 0x6000 : 0x200000;
    if (mode == 0) {
      m.zSegReg.data[x86::SEG_CS] = 0;
      m.zSegCache.data[x86::SEG_CS].zseg_base = 0;
      m.phys_mem.write32(8 * 4, handler);
    } else if (mode == 1) {
      write_idt_gate_32(m.phys_mem, IDT32_BASE, 8, handler, 8, 0xE, 0, true);
    } else {
      write_idt_gate(m.phys_mem, IDT_BASE, 8, handler, 8, 0, 0xE, 0, true);
    }
    const u8 insns[] = {0xFB, 0x90, 0x90}; // sti; nop; nop
    m.phys_mem.write_bytes(code, insns, sizeof(insns));
    m.zRIP = code;
    m.zIF_flag = 0;
    m.pic_master.raise_irq(0);
    m.zstep(UNIT);
    ASSERT_EQ((u64)m.zIF_flag, 1u);
    ASSERT_EQ((u64)m.zRIP, code + 1);
    m.zstep(UNIT);
    ASSERT_EQ((u64)m.zRIP, code + 2);
    ASSERT_EQ(m.pic_master.get_irr(), 1u);
    ASSERT_EQ(m.pic_master.get_isr(), 0u);
    m.zstep(UNIT);
    ASSERT_EQ((u64)m.zRIP, handler);
    ASSERT_EQ(m.pic_master.get_isr(), 1u);
    m.model_fini();
  }
}

TEST(sti_with_if_set_does_not_inhibit_irq) {
  x86::Model m;
  init_model_32(m);
  program_pic_base8(m);
  write_idt_gate_32(m.phys_mem, IDT32_BASE, 8, 0x200000, 8, 0xE, 0, true);
  m.phys_mem.write8(CODE_ADDR, 0xFB);
  m.zRIP = CODE_ADDR;
  m.zIF_flag = 1;
  m.zstep(UNIT);
  m.pic_master.raise_irq(0);
  m.zstep(UNIT);
  ASSERT_EQ((u64)m.zRIP, 0x200000u);
  m.model_fini();
}

TEST(repeated_sti_does_not_extend_inhibition) {
  x86::Model m;
  init_model_32(m);
  program_pic_base8(m);
  write_idt_gate_32(m.phys_mem, IDT32_BASE, 8, 0x200000, 8, 0xE, 0, true);
  const u8 code[] = {0xFB, 0xFB, 0x90};
  m.phys_mem.write_bytes(CODE_ADDR, code, sizeof(code));
  m.zRIP = CODE_ADDR;
  m.zIF_flag = 0;
  m.pic_master.raise_irq(0);
  m.zstep(UNIT);
  m.zstep(UNIT);
  ASSERT_EQ((u64)m.zRIP, CODE_ADDR + 2);
  m.zstep(UNIT);
  ASSERT_EQ((u64)m.zRIP, 0x200000u);
  m.model_fini();
}

TEST(sti_cli_keeps_irq_pending) {
  x86::Model m;
  init_model_32(m);
  program_pic_base8(m);
  const u8 code[] = {0xFB, 0xFA, 0x90};
  m.phys_mem.write_bytes(CODE_ADDR, code, sizeof(code));
  m.zRIP = CODE_ADDR;
  m.zIF_flag = 0;
  m.pic_master.raise_irq(0);
  for (int i = 0; i < 3; ++i) m.zstep(UNIT);
  ASSERT_EQ((u64)m.zRIP, CODE_ADDR + 3);
  ASSERT_EQ((u64)m.zIF_flag, 0u);
  ASSERT_EQ(m.pic_master.get_irr(), 1u);
  ASSERT_EQ(m.pic_master.get_isr(), 0u);
  m.model_fini();
}

TEST(sti_does_not_block_fault_and_event_ends_inhibition) {
  x86::Model m;
  init_model_32(m);
  program_pic_base8(m);
  // A trap gate preserves IF, letting IRQ0 preempt the #UD handler.
  write_idt_gate_32(m.phys_mem, IDT32_BASE, 6, 0x210000, 8, 0xF, 0, true);
  write_idt_gate_32(m.phys_mem, IDT32_BASE, 8, 0x200000, 8, 0xE, 0, true);
  const u8 code[] = {0xFB, 0x0F, 0x0B}; // sti; ud2
  m.phys_mem.write_bytes(CODE_ADDR, code, sizeof(code));
  m.zRIP = CODE_ADDR;
  m.zIF_flag = 0;
  m.pic_master.raise_irq(0);
  m.zstep(UNIT);
  m.zstep(UNIT);
  ASSERT_EQ((u64)m.zRIP, 0x210000u);
  ASSERT_EQ((u64)m.zIF_flag, 1u);
  m.zstep(UNIT);
  ASSERT_EQ((u64)m.zRIP, 0x200000u);
  m.model_fini();
}

TEST(sti_does_not_suppress_single_step) {
  x86::Model m;
  init_model_32(m);
  write_idt_gate_32(m.phys_mem, IDT32_BASE, 1, 0x200000, 8, 0xE, 0, true);
  m.phys_mem.write8(CODE_ADDR, 0xFB);
  m.zRIP = CODE_ADDR;
  m.zIF_flag = 0;
  m.zTF = 1;
  m.zstep(UNIT);
  ASSERT_EQ((u64)m.zRIP, 0x200000u);
  ASSERT_EQ(m.phys_mem.read32(m.zGPR.data[4]), CODE_ADDR + 1);
  m.model_fini();
}

TEST(sti_sysexit_delivers_irq_in_user_context) {
  // The fast system-call return used by ReactOS: STI must protect SYSEXIT.
  x86::Model m;
  init_model_32(m);
  program_pic_base8(m);
  m.zGDTR_base = 0x6000;
  m.zGDTR_limit = 0x27;
  m.phys_mem.write64(0x6008, 0x00CF9B000000FFFFULL);
  m.phys_mem.write64(0x6010, 0x00CF93000000FFFFULL);
  m.phys_mem.write64(0x6018, 0x00CFFB000000FFFFULL);
  m.phys_mem.write64(0x6020, 0x00CFF3000000FFFFULL);
  m.zSegReg.data[x86::SEG_CS] = 8;
  m.zSegReg.data[x86::SEG_SS] = 0x10;
  write_idt_gate_32(m.phys_mem, IDT32_BASE, 8, 0x200000, 8, 0xE, 0, true);
  m.zIA32_SYSENTER_CS = 8;
  const u8 code[] = {0xFB, 0x0F, 0x35};
  m.phys_mem.write_bytes(CODE_ADDR, code, sizeof(code));
  m.zRIP = CODE_ADDR;
  m.zGPR.data[2] = 0x120000; // EDX: user EIP
  m.zGPR.data[1] = 0x70000;  // ECX: user ESP
  m.zIF_flag = 0;
  m.pic_master.raise_irq(0);
  m.zstep(UNIT);
  m.zstep(UNIT);
  ASSERT_EQ((u64)m.zRIP, 0x120000u);
  ASSERT_EQ((u64)m.zcur_cpl, 3u);
  m.zstep(UNIT);
  ASSERT_EQ((u64)m.zRIP, 0x200000u);
  u64 esp = m.zGPR.data[4];
  ASSERT_EQ(esp, STACK_ADDR - 20);
  ASSERT_EQ(m.phys_mem.read32(esp), 0x120000u);
  ASSERT_EQ(m.phys_mem.read32(esp + 4), 0x1Bu);
  ASSERT_EQ(m.phys_mem.read32(esp + 12), 0x70000u);
  ASSERT_EQ(m.phys_mem.read32(esp + 16), 0x23u);
  m.model_fini();
}


// =========================================================================
// IA-32e delivery: target code segment, CPL and stack selection
// =========================================================================

// Make the identity map user-accessible and enter CPL 3 with CS = 0x1B,
// SS = 0x23 and RSP = 0x70000.
static void enter_user_mode(x86::Model &model) {
  model.phys_mem.write64(0x1000, 0x2000 | 0x07);
  model.phys_mem.write64(0x2000, 0x3000 | 0x07);
  for (int i = 0; i < 512; i++)
    model.phys_mem.write64(0x3000 + i * 8, (i * 0x200000ULL) | 0x87);
  model.zcur_cpl = 3;
  model.zSegReg.data[x86::SEG_CS] = 0x1B;
  model.zSegReg.data[x86::SEG_SS] = 0x23;
  model.zSegCache.data[x86::SEG_CS].zseg_dpl = 3;
  model.zSegCache.data[x86::SEG_SS].zseg_dpl = 3;
  model.zGPR.data[4] = 0x70000;
}

TEST(ia32e_user_fault_switches_to_rsp0) {
  // #DE at CPL 3 through a gate to the ring-0 code segment: CPL 0, RSP
  // from the TSS's RSP0, SS a null selector, the user SS:RSP in the frame.
  x86::Model model;
  init_model(model);
  enter_user_mode(model);
  u64 handler_addr = 0x200000;
  model.phys_mem.write8(handler_addr, 0xF4);
  write_idt_gate(model.phys_mem, IDT_BASE, 0, handler_addr, 0x08, 0, 0x0E, 0, true);
  u8 code[] = { 0x48, 0xF7, 0xF1 };  // div rcx (rcx = 0)
  ASSERT_EQ(run_code(model, code, sizeof(code)), RUN_HALTED);
  ASSERT_EQ((u64)model.zcur_cpl, 0u);
  ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_CS], 0x08u);
  ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_SS], 0u);
  u64 rsp = model.zGPR.data[4];
  ASSERT_EQ(rsp, STACK_ADDR - 40);
  ASSERT_EQ(model.phys_mem.read64(rsp), CODE_ADDR);
  ASSERT_EQ(model.phys_mem.read64(rsp + 8), 0x1Bu);
  ASSERT_EQ(model.phys_mem.read64(rsp + 24), 0x70000u);
  ASSERT_EQ(model.phys_mem.read64(rsp + 32), 0x23u);
  model.model_fini();
}

TEST(ia32e_conforming_handler_keeps_cpl) {
  // A conforming code segment runs the handler at the interrupted CPL, on
  // the interrupted stack, with SS unchanged.
  x86::Model model;
  init_model(model);
  enter_user_mode(model);
  u64 handler_addr = 0x200000;
  write_idt_gate(model.phys_mem, IDT_BASE, 0, handler_addr, 0x20, 0, 0x0E, 0, true);
  u8 code[] = { 0x48, 0xF7, 0xF1 };  // div rcx (rcx = 0)
  run_code(model, code, sizeof(code), 1);
  ASSERT_EQ((u64)model.zRIP, handler_addr);
  ASSERT_EQ((u64)model.zcur_cpl, 3u);
  ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_CS], 0x23u);
  ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_SS], 0x23u);
  u64 rsp = model.zGPR.data[4];
  ASSERT_EQ(rsp, 0x70000u - 40);
  ASSERT_EQ(model.phys_mem.read64(rsp + 8), 0x1Bu);
  model.model_fini();
}

TEST(ia32e_bad_handler_cs_faults_in_interrupted_context) {
  // A gate to a 32-bit code segment is #GP(selector + EXT).  The #GP is
  // delivered from the interrupted CPL 3 context: stack switch to RSP0 and
  // the user CS in the frame.
  x86::Model model;
  init_model(model);
  enter_user_mode(model);
  u64 handler_addr = 0x200000;
  model.phys_mem.write8(handler_addr, 0xF4);
  // #UD is benign, so the #GP is not promoted to #DF.
  write_idt_gate(model.phys_mem, IDT_BASE, 6, 0x210000, 0x28, 0, 0x0E, 0, true);
  write_idt_gate(model.phys_mem, IDT_BASE, 13, handler_addr, 0x08, 0, 0x0E, 0, true);
  u8 code[] = { 0x0F, 0x0B };  // ud2
  ASSERT_EQ(run_code(model, code, sizeof(code)), RUN_HALTED);
  ASSERT_EQ((u64)model.zcur_cpl, 0u);
  u64 rsp = model.zGPR.data[4];
  ASSERT_EQ(rsp, STACK_ADDR - 48);
  ASSERT_EQ(model.phys_mem.read64(rsp), 0x29u);
  ASSERT_EQ(model.phys_mem.read64(rsp + 8), CODE_ADDR);
  ASSERT_EQ(model.phys_mem.read64(rsp + 16), 0x1Bu);
  ASSERT_EQ(model.phys_mem.read64(rsp + 32), 0x70000u);
  model.model_fini();
}

TEST(ia32e_ist_without_privilege_change_keeps_ss) {
  // At CPL 0 a gate with IST 1 switches to the IST stack but keeps SS.
  x86::Model model;
  init_model(model);
  model.zSegReg.data[x86::SEG_SS] = 0x10;
  u64 handler_addr = 0x200000;
  model.phys_mem.write8(handler_addr, 0xF4);
  model.phys_mem.write64(TSS_BASE + 36, 0x60008);
  write_idt_gate(model.phys_mem, IDT_BASE, 0, handler_addr, 0x08, 1, 0x0E, 0, true);
  u8 code[] = { 0x48, 0xF7, 0xF1 };  // div rcx (rcx = 0)
  ASSERT_EQ(run_code(model, code, sizeof(code)), RUN_HALTED);
  ASSERT_EQ((u64)model.zSegReg.data[x86::SEG_SS], 0x10u);
  ASSERT_EQ(model.zGPR.data[4], 0x60000u - 40);
  model.model_fini();
}

// =========================================================================

int main() {
  run_test_legacy_interrupt_segmented_stacks();
  printf("Exception delivery tests:\n");

  run_test_divide_error_delivery();
  run_test_gp_fault_delivery_with_error_code();
  run_test_interrupt_gate_clears_if();
  run_test_trap_gate_preserves_if();
  run_test_tf_nt_rf_cleared_on_delivery();
  run_test_stack_alignment_16byte();
  run_test_int3_software_interrupt();
  run_test_int_n_no_error_code_for_gp_vector();
  run_test_int_n_saved_rip();
  run_test_long_int_conforming_target();
  run_test_long_int_short_tss();
  run_test_triple_fault();
  run_test_ia32e_user_fault_switches_to_rsp0();
  run_test_ia32e_conforming_handler_keeps_cpl();
  run_test_ia32e_bad_handler_cs_faults_in_interrupted_context();
  run_test_ia32e_ist_without_privilege_change_keeps_ss();

  // Protected mode (32-bit) exception delivery
  run_test_pm32_divide_error_delivery();
  run_test_pm32_interrupt_gate_clears_if();
  run_test_pm32_trap_gate_preserves_if();
  run_test_pm32_interrupt_reloads_ss_cache();

  // Real mode IVT delivery
  run_test_real_mode_ivt_delivery();

  // External interrupts at exception vectors
  run_test_pm32_external_interrupt_vector8_no_error_code();
  run_test_sti_delays_pending_interrupt_one_instruction();
  run_test_external_interrupt_vector8_no_error_code();
  run_test_sti_defers_pending_irq_one_instruction();
  run_test_sti_with_if_set_does_not_inhibit_irq();
  run_test_repeated_sti_does_not_extend_inhibition();
  run_test_sti_cli_keeps_irq_pending();
  run_test_sti_does_not_block_fault_and_event_ends_inhibition();
  run_test_sti_does_not_suppress_single_step();
  run_test_sti_sysexit_delivers_irq_in_user_context();

  printf("\n  %d passed, %d failed\n", tests_passed, tests_failed);
  return tests_failed ? 1 : 0;
}
