// Stand-in for the UEFI firmware NecoFuzz's harness expects: a flat GDT, an
// IDT whose every vector abandons the function that faulted, and a console on
// port 0x402.
#include <stdint.h>
#include "uefi.h"  // NecoFuzz src/common

EFI_STATUS EfiMain(EFI_HANDLE image, EFI_SYSTEM_TABLE *systab);

struct __attribute__((packed)) table_ptr { uint16_t limit; uint64_t base; };

// null, 64-bit code (selector 0x08), flat data (selector 0x10)
static uint64_t gdt[] = {0, 0x00AF9B000000FFFF, 0x00CF93000000FFFF};
static uint64_t idt[256][2];

// The driver ends an input when the processor halts.
__attribute__((naked)) static void stop(void) { asm("1: cli; hlt; jmp 1b"); }

// Every exception and interrupt lands here and returns from the function that
// faulted: the harness is -O0 code with frame pointers, and one faulting fuzz
// instruction should not end the input, in L1 or in the L2 guest.
__attribute__((naked)) static void recover(void) { asm("mov %rbp, %rsp; pop %rbp; ret"); }

static EFI_STATUS output_string(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *self, CHAR16 *s) {
  for (; *s; s++) asm volatile("outb %%al, %%dx" : : "a"(*s), "d"(0x402));
  return EFI_SUCCESS;
}

// The harness asks for a key only once it has finished.
static EFI_STATUS read_key(EFI_SIMPLE_TEXT_INPUT_PROTOCOL *self, EFI_INPUT_KEY *key) {
  stop();
  return EFI_SUCCESS;
}

static EFI_SIMPLE_TEXT_INPUT_PROTOCOL con_in = {0, read_key};
static EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL con_out = {0, output_string};
static EFI_SYSTEM_TABLE systab = {.ConIn = &con_in, .ConOut = &con_out};

__attribute__((section(".text.start"))) void _start(void) {
  struct table_ptr gdtr = {sizeof gdt - 1, (uint64_t)gdt}, idtr = {sizeof idt - 1, (uint64_t)idt};
  uint64_t handler = (uint64_t)recover;
  for (int v = 0; v < 256; v++) {
    // 64-bit interrupt gate: selector 0x08, type 0xE, present
    idt[v][0] = (handler & 0xFFFF) | 0x08 << 16 | 0x8E00ULL << 32 | (handler >> 16 & 0xFFFF) << 48;
    idt[v][1] = handler >> 32;
  }
  asm volatile("lgdt %0\n lidt %1\n"
               "mov %2, %%ds\n mov %2, %%es\n mov %2, %%ss\n mov %2, %%fs\n mov %2, %%gs\n"
               "pushq $0x08\n lea 1f(%%rip), %%rax\n pushq %%rax\n lretq\n 1:"
               : : "m"(gdtr), "m"(idtr), "r"((uint16_t)0x10) : "rax", "memory");
  EfiMain(0, &systab);
  stop();
}
