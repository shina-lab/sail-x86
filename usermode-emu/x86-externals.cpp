// User-mode specific external function implementations.
// Shared functions are in ../emu-shared/x86-externals-common.cpp.

#include "sail_x86_model.h"
#include "x86-cpuid.h"
#include "x86-helpers.h"
#include "x86-thread.h"
#include <cstring>
#include <cmath>
#include <cfenv>
#include <unordered_map>
#include <vector>
#include <immintrin.h>
#include <x86intrin.h>

namespace x86 {
// =========================================================================
// Physical memory events (mem_interface.sail)
// =========================================================================
//
// Guest physical addresses are host addresses.  Each event the model emits
// is one host access of the same size, so that it is single-copy atomic on
// the host exactly when the model says it is atomic on x86; together with
// the host being x86-64 too, guest threads running on host threads then
// see x86-TSO.  The accesses are inline assembly rather than plain C++
// accesses so that the compiler neither splits, merges nor reorders them.
// An event of a locked instruction runs in the exclusive section that
// guest_locked_access() enters (x86-thread.cpp), which ends after the
// instruction.

static inline void host_load(u8 *buf, u64 addr, i64 nbytes) {
  switch (nbytes) {
  case 1: { u8 v; asm volatile("movb (%1), %0" : "=q"(v) : "r"(addr) : "memory"); buf[0] = v; return; }
  case 2: { u16 v; asm volatile("movw (%1), %0" : "=r"(v) : "r"(addr) : "memory"); memcpy(buf, &v, 2); return; }
  case 4: { u32 v; asm volatile("movl (%1), %0" : "=r"(v) : "r"(addr) : "memory"); memcpy(buf, &v, 4); return; }
  case 8: { u64 v; asm volatile("movq (%1), %0" : "=r"(v) : "r"(addr) : "memory"); memcpy(buf, &v, 8); return; }
  case 16: {
    __m128i v;
    asm volatile("movdqu (%1), %0" : "=x"(v) : "r"(addr) : "memory");
    memcpy(buf, &v, 16);
    return;
  }
  default:
    asm volatile("" ::: "memory");
    memcpy(buf, (const void *)addr, nbytes);
    asm volatile("" ::: "memory");
    return;
  }
}

static inline void host_store(u64 addr, const u8 *buf, i64 nbytes) {
  switch (nbytes) {
  case 1: { u8 v = buf[0]; asm volatile("movb %0, (%1)" :: "q"(v), "r"(addr) : "memory"); return; }
  case 2: { u16 v; memcpy(&v, buf, 2); asm volatile("movw %0, (%1)" :: "r"(v), "r"(addr) : "memory"); return; }
  case 4: { u32 v; memcpy(&v, buf, 4); asm volatile("movl %0, (%1)" :: "r"(v), "r"(addr) : "memory"); return; }
  case 8: { u64 v; memcpy(&v, buf, 8); asm volatile("movq %0, (%1)" :: "r"(v), "r"(addr) : "memory"); return; }
  case 16: {
    __m128i v;
    memcpy(&v, buf, 16);
    asm volatile("movdqu %0, (%1)" :: "x"(v), "r"(addr) : "memory");
    return;
  }
  default:
    asm volatile("" ::: "memory");
    memcpy((void *)addr, buf, nbytes);
    asm volatile("" ::: "memory");
    return;
  }
}

void Model::z__read_mem(lbits *rop, bool locked, u64 addr, sail_int n) {
  i64 nbits = mpz_get_si(n);
  i64 nbytes = nbits / 8;
  u8 buf[128];
  if (nbytes > 128) {
    fprintf(stderr, "z__read_mem: nbytes=%ld > 128\n", nbytes);
    abort();
  }
  if (locked)
    guest_locked_access();
  host_load(buf, addr, nbytes);
  bytes_to_bits(rop, buf, nbytes, nbits);
}

unit Model::z__write_mem(bool locked, u64 addr, sail_int n, lbits data) {
  i64 nbits = mpz_get_si(n);
  i64 nbytes = nbits / 8;
  u8 buf[128];
  if (nbytes > 128) {
    fprintf(stderr, "z__write_mem: nbytes=%ld > 128\n", nbytes);
    abort();
  }
  if (locked)
    guest_locked_access();
  bits_to_bytes(data, buf, nbytes);
  host_store(addr, buf, nbytes);
  return UNIT;
}

// LFENCE and SFENCE order nothing among write-back accesses that the host
// does not already order; MFENCE also orders earlier stores before later
// loads.
unit Model::z__mem_barrier(enum zx86_barrier b) {
  if (b == zBarrier_MFENCE)
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
  else
    asm volatile("" ::: "memory");
  return UNIT;
}

// =========================================================================
// Software TLB — no-op stubs for user mode (paging is disabled)
// =========================================================================

void Model::z__tlb_lookup(struct zoptionzIbzK *rop, u64, bool) {
  rop->kind = Kind_zNonezIbzK;
}
unit Model::z__tlb_insert(u64, u64, bool) { return UNIT; }
unit Model::z__tlb_flush(unit) { return UNIT; }

// =========================================================================
// MSRs the model keeps outside its registers: a plain store, empty at start
// (user mode has no MSR access; the KVM harness loads a test's MSRs).
// =========================================================================

static std::unordered_map<u64, u64> msr_store;

u64 Model::z__read_cr8(unit) { return zCR8; }
unit Model::z__write_cr8(u64) { return UNIT; }

void x86_externals_reset_msrs() { msr_store.clear(); }
void x86_externals_set_msr(u64 msr, u64 value) { msr_store[msr] = value; }

u64 Model::z__rdmsr(u64 msr) {
  if (msr == 0x10) return z__rdtsc(UNIT);
  auto it = msr_store.find(msr);
  if (it != msr_store.end()) return it->second;
  // Match the system emulator's initial APIC base, MTRR capabilities
  // and default memory types in the KVM differential tests.
  switch (msr) {
  case 0x1B:  return 0xFEE00900;
  case 0xFE:  return 0x508;
  case 0x277: return 0x0007040600070406ULL;
  default:    return 0;
  }
}
unit Model::z__wrmsr(u64 msr, u64 value) {
  if (msr == 0x10) {
    tsc_bias += value - z__rdtsc(UNIT);
    return UNIT;
  }
  msr_store[msr] = value;
  return UNIT;
}
bool Model::z__check_pending_smi(unit) { return false; }

// =========================================================================
// I/O ports: user mode has no devices.  The KVM harness compares the
// sequence of port accesses with the guest's, so every access is logged
// (direction in bit 63, size in bits 55:48, port in bits 47:32, value in
// bits 31:0), and IN returns a value derived from the port, which the
// harness also supplies to the guest.
// =========================================================================

static std::vector<u64> port_io_log;

u32 x86_externals_port_in_value(u16 port, unsigned size) {
  u32 value = 0xA5000000u ^ (u32(port) * 0x01010101u);
  return size == 4 ? value : value & ((1u << (8 * size)) - 1);
}
static void log_port_io(bool out, unsigned size, u64 port, u64 value) {
  port_io_log.push_back((u64(out) << 63) | (u64(size) << 48) | ((port & 0xFFFF) << 32) | (value & 0xFFFFFFFF));
}
void x86_externals_reset_port_io() { port_io_log.clear(); }
const std::vector<u64> &x86_externals_port_io() { return port_io_log; }

u64 Model::z__port_in8(u64 port) {
  u32 v = x86_externals_port_in_value(port, 1);
  log_port_io(false, 1, port, v);
  return v;
}
u64 Model::z__port_in16(u64 port) {
  u32 v = x86_externals_port_in_value(port, 2);
  log_port_io(false, 2, port, v);
  return v;
}
u64 Model::z__port_in32(u64 port) {
  u32 v = x86_externals_port_in_value(port, 4);
  log_port_io(false, 4, port, v);
  return v;
}
unit Model::z__port_out8(u64 port, u64 value) { log_port_io(true, 1, port, value & 0xFF); return UNIT; }
unit Model::z__port_out16(u64 port, u64 value) { log_port_io(true, 2, port, value & 0xFFFF); return UNIT; }
unit Model::z__port_out32(u64 port, u64 value) { log_port_io(true, 4, port, value); return UNIT; }

// External interrupt check — not used in user mode
void Model::z__check_pending_irq(sail_int *rop, unit) { mpz_set_si(*rop, -1); }

} // namespace x86
