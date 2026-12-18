#ifndef KVM_HARNESS_H
#define KVM_HARNESS_H

#include "sail_x86_model.h"
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <format>
#include <functional>
#include <linux/kvm.h>
#include <memory>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <random>
#include <string>
#include <unistd.h>
#include <asm/kvm.h>
#include <vector>

// lbits helpers for ZMM register access (full 512-bit)
inline void zmm_to_bytes(lbits val, u8 *out) {
  mpz_t tmp;
  mpz_init_set(tmp, *val.bits);
  for (int i = 0; i < 64; i++) {
    out[i] = (u8)(mpz_get_ui(tmp) & 0xFF);
    mpz_fdiv_q_2exp(tmp, tmp, 8);
  }
  mpz_clear(tmp);
}

inline void bytes_to_zmm(lbits *out, const u8 *in) {
  mpz_set_ui(*out->bits, 0);
  for (int i = 64; i > 0; i--) {
    mpz_mul_2exp(*out->bits, *out->bits, 8);
    mpz_add_ui(*out->bits, *out->bits, in[i - 1]);
  }
  out->len = 512;
}

// Legacy aliases
inline void xmm_to_bytes(lbits val, u8 *out) { zmm_to_bytes(val, out); }
inline void bytes_to_xmm(lbits *out, const u8 *in) { bytes_to_zmm(out, in); }

// Guest physical memory layout (2MB total), identity-mapped in 4KB pages
// from CODE_ADDR up.  The model reaches the same addresses in the harness
// process, which cannot map below 0x10000 (vm.mmap_min_addr), so neither
// side maps the pages below CODE_ADDR: an access there is a #PF on both.
// The structures the guest reaches through linear addresses are at the
// same addresses on both sides, with the same contents.
//   0x00000 - 0x03FFF  KVM guest page tables: PML4, PDPT, PD, PT
//                      (reached physically; not mapped)
//   0x10000 - 0x10FFF  Test code (instructions + HLT)
//   0x11000 - 0x11FFF  Test data (for memory operands)
//   0x14000 - 0x14FFF  GDT, with the TSS at 0x14800
//   0x15000 - 0x18FFF  Model page tables (enable_paging): PML4, PDPT, PD, PT
//   0x19000 - 0x19FFF  IDT
//   0x1A000 - 0x1AFFF  Exception handlers
//   0x1B000 - 0x1BFFF  Fault information the handlers record
//   0x1C000 - 0x1CFFF  The handlers' stack (IST1)
//   0x1F000 - 0x1FFFF  Stack (RSP starts at 0x20000)
static constexpr u64 GUEST_MEM_SIZE = 2 * 1024 * 1024;
static constexpr u64 PML4_ADDR      = 0x00000;
static constexpr u64 CODE_ADDR      = 0x10000;
static constexpr u64 DATA_ADDR      = 0x11000;
static constexpr u64 GDT_ADDR       = 0x14000;
static constexpr u64 TSS_ADDR       = 0x14800;  // 64-bit TSS (104 bytes, within GDT page)
static constexpr u64 SAIL_PML4_ADDR = 0x15000;
static constexpr u64 IDT_ADDR        = 0x19000;
static constexpr u64 HANDLER_ADDR    = 0x1A000;
static constexpr u64 COMMON_HANDLER  = HANDLER_ADDR + 32 * 16;  // 0x1A200
static constexpr u64 FAULT_INFO_ADDR = 0x1B000;
static constexpr u64 HANDLER_STACK_TOP = 0x1D000;
static constexpr u64 STACK_TOP      = 0x20000;

// RFLAGS bit positions
static constexpr u64 FL_CF = 0x001;
static constexpr u64 FL_PF = 0x004;
static constexpr u64 FL_AF = 0x010;
static constexpr u64 FL_ZF = 0x040;
static constexpr u64 FL_SF = 0x080;
static constexpr u64 FL_DF = 0x400;
static constexpr u64 FL_OF = 0x800;
static constexpr u64 FL_ARITH = FL_CF | FL_PF | FL_AF | FL_ZF | FL_SF | FL_OF;
static constexpr u64 FL_ALL = FL_ARITH | FL_DF;
static constexpr u64 FL_NO_AF = FL_ALL & ~FL_AF;
static constexpr u64 FL_NO_AF_OF = FL_ALL & ~(FL_AF | FL_OF);
static constexpr u64 FL_CF_OF = FL_CF | FL_OF;
static constexpr u64 FL_ZF_ONLY = FL_ZF;
static constexpr u64 FL_CF_ZF = FL_CF | FL_ZF;
static constexpr u64 FL_NONE = 0;

inline u64 condition_flags_mask(unsigned cc) {
  static constexpr u64 masks[] = {
    FL_OF, FL_CF, FL_ZF, FL_CF | FL_ZF,
    FL_SF, FL_PF, FL_SF | FL_OF, FL_ZF | FL_SF | FL_OF,
  };
  assert(cc < 16);
  return masks[cc / 2];
}

inline u64 shift_input_flags_mask(int digit, int width, unsigned count) {
  if (digit != 2 && digit != 3) return 0;
  count &= width == 64 ? 63 : 31;
  if (width < 32) count %= width + 1;
  return count ? FL_CF : 0;
}

// The arithmetic flags defined by a shift/rotate depend on the masked count,
// for RCL and RCR too where a count of 9 or 17 rotates by 0 bits.
// Other flags, including those an instruction preserves, are always checked.
inline u64 shift_flags_mask(int digit, int width, unsigned count) {
  count &= width == 64 ? 63 : 31;
  if (count == 0) return FL_ALL;
  u64 mask = count == 1 ? FL_ALL : FL_ALL & ~FL_OF;
  if (digit >= 4) {
    mask &= ~FL_AF;
    if (digit != 7 && count >= unsigned(width)) mask &= ~FL_CF;
  }
  return mask;
}

// 512-bit ZMM value stored as eight 64-bit quadwords (little-endian).
// Union provides .lo/.hi aliases for backward compatibility with XMM-only tests.
struct ZmmVal {
  union {
    u64 q[8];
    struct { u64 lo, hi; };  // aliases for q[0], q[1]
  };
  // memcpy permits element-sized writes without aliasing the u64 storage.
  template <typename T> void set(unsigned index, T value) {
    assert((index + 1) * sizeof(T) <= sizeof(q));
    memcpy(reinterpret_cast<u8 *>(q) + index * sizeof(T), &value, sizeof(T));
  }
  bool operator==(const ZmmVal &o) const { return memcmp(q, o.q, 64) == 0; }
  bool operator!=(const ZmmVal &o) const { return !(*this == o); }
  bool is_zero() const {
    for (int i = 0; i < 8; i++) if (q[i]) return false;
    return true;
  }
};
using XmmVal = ZmmVal;  // backward compat

inline ZmmVal xmm_from_f32(float a, float b, float c, float d) {
  ZmmVal v = {};
  u32 parts[4];
  memcpy(&parts[0], &a, 4);
  memcpy(&parts[1], &b, 4);
  memcpy(&parts[2], &c, 4);
  memcpy(&parts[3], &d, 4);
  v.lo = (u64)parts[0] | ((u64)parts[1] << 32);
  v.hi = (u64)parts[2] | ((u64)parts[3] << 32);
  return v;
}

inline ZmmVal xmm_from_f64(double a, double b) {
  ZmmVal v = {};
  memcpy(&v.lo, &a, 8);
  memcpy(&v.hi, &b, 8);
  return v;
}

inline ZmmVal xmm_from_u64(u64 lo, u64 hi) {
  ZmmVal v = {};
  v.lo = lo;
  v.hi = hi;
  return v;
}

inline ZmmVal xmm_from_u32(u32 a, u32 b, u32 c, u32 d) {
  ZmmVal v = {};
  v.lo = (u64)a | ((u64)b << 32);
  v.hi = (u64)c | ((u64)d << 32);
  return v;
}

// Changed only while constructing test cases. Explicit initializers (including
// zero) override this background; execution uses the resulting concrete state.
inline u64 initial_register_fill = 0;

// Only arithmetic status flags follow the register background. Control flags
// must not enable single stepping, interrupts, or a different execution mode.
// A test overrides just the status flags its instruction sequence consumes.
inline u64 initial_flags(u64 inputs = 0, u64 values = 0) {
  assert((inputs & ~FL_ARITH) == 0);
  return 0x2 | (initial_register_fill & FL_ARITH & ~inputs) | (values & inputs);
}

inline std::array<ZmmVal, 32> initial_zmm_values() {
  std::array<ZmmVal, 32> values;
  for (auto &reg : values)
    for (u64 &word : reg.q)
      word = initial_register_fill;
  return values;
}

inline std::array<u64, 8> initial_kreg_values() {
  std::array<u64, 8> values;
  values.fill(initial_register_fill);
  return values;
}

// Architectural state we compare between KVM and Sail.
struct ArchState {
  u64 rax = initial_register_fill;
  u64 rbx = initial_register_fill;
  u64 rcx = initial_register_fill;
  u64 rdx = initial_register_fill;
  u64 rsi = initial_register_fill;
  u64 rdi = initial_register_fill;
  u64 rbp = initial_register_fill;
  // RSP=0 selects STACK_TOP in the runners, so keep this sentinel unchanged.
  u64 rsp = 0;
  u64 r8 = initial_register_fill;
  u64 r9 = initial_register_fill;
  u64 r10 = initial_register_fill;
  u64 r11 = initial_register_fill;
  u64 r12 = initial_register_fill;
  u64 r13 = initial_register_fill;
  u64 r14 = initial_register_fill;
  u64 r15 = initial_register_fill;
  u64 rip = 0;
  u64 rflags = initial_flags();
  std::array<ZmmVal, 32> xmm = initial_zmm_values(); // full 512-bit ZMM registers
  u32 mxcsr = 0x1F80;   // default MXCSR
  std::array<u64, 8> kregs = initial_kreg_values(); // AVX-512 opmask registers k0-k7
  u64 dr[4] = {};        // DR0-DR3 breakpoint addresses (initial state only)
  u64 dr6 = 0xFFFF0FF0;  // DR6: reset value as initial state; compared after the run
  u64 dr7 = 0x400;       // DR7: reset value as initial state; compared after the run
  // x87 state after the run.  Every test starts from the FNINIT state, so
  // these are results only.  ST(i) is in stack order, as FXSAVE stores it;
  // the abridged tag word has bit i set when physical register Ri is valid.
  u16 fcw = 0x037F;
  u16 fsw = 0;
  u8 ftw = 0;
  std::array<std::array<u8, 10>, 8> st = {};

  void print(const char *label) const {
    fprintf(stderr, "  %s:\n", label);
    fprintf(stderr, "    RAX=%016lx RBX=%016lx RCX=%016lx RDX=%016lx\n",
            rax, rbx, rcx, rdx);
    fprintf(stderr, "    RSI=%016lx RDI=%016lx RBP=%016lx RSP=%016lx\n",
            rsi, rdi, rbp, rsp);
    fprintf(stderr, "    R8 =%016lx R9 =%016lx R10=%016lx R11=%016lx\n",
            r8, r9, r10, r11);
    fprintf(stderr, "    R12=%016lx R13=%016lx R14=%016lx R15=%016lx\n",
            r12, r13, r14, r15);
    fprintf(stderr, "    RIP=%016lx RFLAGS=%016lx MXCSR=%08x\n", rip, rflags, mxcsr);
    if (fcw != 0x037F || fsw != 0 || ftw != 0)
      fprintf(stderr, "    FCW=%04x FSW=%04x FTW=%02x\n", fcw, fsw, ftw);
    for (int i = 0; i < 32; i++) {
      if (!xmm[i].is_zero()) {
        bool upper = false;
        for (int j = 2; j < 8; j++) if (xmm[i].q[j]) upper = true;
        if (upper)
          fprintf(stderr, "    ZMM%-2d=%016lx%016lx%016lx%016lx%016lx%016lx%016lx%016lx\n",
                  i, xmm[i].q[7], xmm[i].q[6], xmm[i].q[5], xmm[i].q[4],
                  xmm[i].q[3], xmm[i].q[2], xmm[i].q[1], xmm[i].q[0]);
        else
          fprintf(stderr, "    XMM%-2d=%016lx%016lx\n", i, xmm[i].hi, xmm[i].lo);
      }
    }
  }

  bool compare(const ArchState &other, u64 flags_mask = FL_ALL,
               double approx_rel_tol = 0, int approx_elem_bits = 0,
               int approx_result_bits = 0, unsigned approx_reg = 0) const {
    // A test may exclude undefined arithmetic flags, but cannot hide changes
    // to the rest of RFLAGS (DF, IF, TF, IOPL, etc.).
    flags_mask |= ~FL_ARITH;
    if (approx_rel_tol > 0) {
      assert(approx_reg < 32);
      assert(approx_elem_bits == 16 || approx_elem_bits == 32 || approx_elem_bits == 64);
      assert(approx_result_bits > 0 && approx_result_bits <= 512);
      assert(approx_result_bits % approx_elem_bits == 0);
    }
    bool ok = true;
    auto cmp = [&](const std::string &name, u64 a, u64 b) {
      if (a != b) {
        fprintf(stderr, "  MISMATCH %s: kvm=%016lx sail=%016lx\n", name.c_str(), a, b);
        ok = false;
      }
    };
    cmp("RAX", rax, other.rax);
    cmp("RBX", rbx, other.rbx);
    cmp("RCX", rcx, other.rcx);
    cmp("RDX", rdx, other.rdx);
    cmp("RSI", rsi, other.rsi);
    cmp("RDI", rdi, other.rdi);
    cmp("RBP", rbp, other.rbp);
    cmp("RSP", rsp, other.rsp);
    cmp("R8",  r8,  other.r8);
    cmp("R9",  r9,  other.r9);
    cmp("R10", r10, other.r10);
    cmp("R11", r11, other.r11);
    cmp("R12", r12, other.r12);
    cmp("R13", r13, other.r13);
    cmp("R14", r14, other.r14);
    cmp("R15", r15, other.r15);
    cmp("RIP", rip, other.rip);
    cmp("RFLAGS", rflags & flags_mask, other.rflags & flags_mask);
    for (int i = 0; i < 32; i++) {
      bool zmm_ok = true;
      if (approx_rel_tol > 0 && unsigned(i) == approx_reg) {
        // Only computed elements get a tolerance. Copied elements, upper
        // bits, and all other registers must match exactly.
        int n_elems = approx_result_bits / approx_elem_bits;
        const u8 *a_bytes = reinterpret_cast<const u8 *>(xmm[i].q);
        const u8 *b_bytes = reinterpret_cast<const u8 *>(other.xmm[i].q);
        for (int e = 0; e < n_elems; e++) {
          int offset = e * (approx_elem_bits / 8);
          if (memcmp(a_bytes + offset, b_bytes + offset, approx_elem_bits / 8) == 0)
            continue;
          double a_val, b_val;
          if (approx_elem_bits == 16) {
            _Float16 a_h, b_h;
            memcpy(&a_h, (u8 *)xmm[i].q + e * 2, 2);
            memcpy(&b_h, (u8 *)other.xmm[i].q + e * 2, 2);
            a_val = (float)a_h; b_val = (float)b_h;
          } else if (approx_elem_bits == 32) {
            u32 a_u, b_u;
            memcpy(&a_u, (u8 *)xmm[i].q + e * 4, 4);
            memcpy(&b_u, (u8 *)other.xmm[i].q + e * 4, 4);
            float a_f, b_f;
            memcpy(&a_f, &a_u, 4); memcpy(&b_f, &b_u, 4);
            a_val = a_f; b_val = b_f;
          } else {
            memcpy(&a_val, (u8 *)xmm[i].q + e * 8, 8);
            memcpy(&b_val, (u8 *)other.xmm[i].q + e * 8, 8);
          }
          // Relative error does not justify changing signed zero, infinity,
          // or a NaN. In particular, NaN must not make a mismatch pass.
          if (!std::isfinite(a_val) || !std::isfinite(b_val) || a_val == 0 || b_val == 0) {
            zmm_ok = false;
            break;
          }
          double rel_err = fabs(a_val - b_val) / fabs(a_val);
          if (rel_err > approx_rel_tol) { zmm_ok = false; break; }
        }
        int exact_offset = approx_result_bits / 8;
        if (memcmp(a_bytes + exact_offset, b_bytes + exact_offset, 64 - exact_offset) != 0)
          zmm_ok = false;
      } else {
        zmm_ok = (xmm[i] == other.xmm[i]);
      }
      if (!zmm_ok) {
        fprintf(stderr, "  MISMATCH ZMM%d: kvm=%016lx%016lx%016lx%016lx%016lx%016lx%016lx%016lx\n"
                "                 sail=%016lx%016lx%016lx%016lx%016lx%016lx%016lx%016lx\n",
                i,
                xmm[i].q[7], xmm[i].q[6], xmm[i].q[5], xmm[i].q[4],
                xmm[i].q[3], xmm[i].q[2], xmm[i].q[1], xmm[i].q[0],
                other.xmm[i].q[7], other.xmm[i].q[6], other.xmm[i].q[5], other.xmm[i].q[4],
                other.xmm[i].q[3], other.xmm[i].q[2], other.xmm[i].q[1], other.xmm[i].q[0]);
        ok = false;
      }
    }
    // MXCSR except the exception flags (bits 5:0).  The flags are produced
    // by floating-point arithmetic, which the Sail model leaves to its
    // externs; the model itself never sets them.
    if ((mxcsr ^ other.mxcsr) & ~0x3Fu) {
      fprintf(stderr, "  MISMATCH MXCSR: kvm=%08x sail=%08x\n", mxcsr, other.mxcsr);
      ok = false;
    }
    // x87 state as far as the model defines it: the control word but for
    // its reserved bits 15:13 and 7:6 (SDM Vol.1 Figure 8-6; APM Vol.1
    // Figure 6-4), which no manual defines after a load, TOP, the tags,
    // and the contents of the valid registers.  The rest of the status
    // word holds exception flags from the externs' arithmetic and condition
    // codes that many instructions leave undefined.
    if (((fcw ^ other.fcw) & ~0xE0C0) || ((fsw ^ other.fsw) & 0x3800) || ftw != other.ftw) {
      fprintf(stderr, "  MISMATCH x87: kvm FCW=%04x FSW=%04x FTW=%02x"
              " sail FCW=%04x FSW=%04x FTW=%02x\n",
              fcw, fsw, ftw, other.fcw, other.fsw, other.ftw);
      ok = false;
    }
    for (int i = 0; i < 8; i++) {
      int phys = (((fsw >> 11) & 7) + i) & 7;
      if (!(ftw & (1 << phys)) || st[i] == other.st[i]) continue;
      fprintf(stderr, "  MISMATCH ST%d: kvm=", i);
      for (int b = 9; b >= 0; b--) fprintf(stderr, "%02x", st[i][b]);
      fprintf(stderr, " sail=");
      for (int b = 9; b >= 0; b--) fprintf(stderr, "%02x", other.st[i][b]);
      fprintf(stderr, "\n");
      ok = false;
    }
    for (int i = 0; i < 8; i++) {
      if (kregs[i] != other.kregs[i]) {
        fprintf(stderr, "  MISMATCH K%d: kvm=%016lx sail=%016lx\n",
                i, kregs[i], other.kregs[i]);
        ok = false;
      }
    }
    // Debug registers: DR6 under its status bits (B0-B3, BD, BS, BT; the
    // same mask as DR6_CMP_MASK below), DR7 in full.
    if ((dr6 ^ other.dr6) & 0xE00Full) {
      fprintf(stderr, "  MISMATCH DR6: kvm=%016lx sail=%016lx\n", dr6, other.dr6);
      ok = false;
    }
    cmp("DR7", dr7, other.dr7);
    return ok;
  }
};

// Select the inputs of one instruction form from a shared operand pool.
// Control state (including the valid stack pointer) is kept separately.
inline ArchState with_gpr_inputs(ArchState values,
                                std::initializer_list<u64 ArchState::*> inputs) {
  ArchState background;
  for (auto reg : {&ArchState::rax, &ArchState::rbx, &ArchState::rcx,
                  &ArchState::rdx, &ArchState::rsi, &ArchState::rdi,
                  &ArchState::rbp, &ArchState::r8, &ArchState::r9,
                  &ArchState::r10, &ArchState::r11, &ArchState::r12,
                  &ArchState::r13, &ArchState::r14, &ArchState::r15}) {
    bool input = false;
    for (auto selected : inputs) input |= selected == reg;
    if (!input) values.*reg = background.*reg;
  }
  return values;
}

inline ArchState with_vector_inputs(ArchState values, u32 inputs) {
  auto vectors = values.xmm;
  values.xmm = ArchState{}.xmm;
  for (unsigned i = 0; i < 32; i++)
    if (inputs & (1U << i)) values.xmm[i] = vectors[i];
  return values;
}

inline ArchState with_flag_inputs(ArchState values, u64 inputs) {
  values.rflags = (values.rflags & ~FL_ARITH) | initial_flags(inputs, values.rflags);
  return values;
}

// XSAVE reads every enabled vector/opmask component named by EDX:EAX,
// even registers not named in its encoding. Initialize precisely those bits.
inline ArchState with_xsave_vector_inputs(ArchState values, u64 mask) {
  for (unsigned reg = 0; reg < 32; reg++) {
    for (unsigned q = 0; q < 8; q++) {
      unsigned component = reg >= 16 ? 7 : q < 2 ? 1 : q < 4 ? 2 : 6;
      if (mask & (1ULL << component)) values.xmm[reg].q[q] = 0;
    }
  }
  if (mask & (1ULL << 5)) values.kregs.fill(0);
  return values;
}

// Intel AMX state, compared for a test whose XCR0 enables the tile
// components (bits 17 and 18): the TILECFG register in its 64-byte
// LDTILECFG/XSAVE image (palette, start_row, colsb[8] at 16, rows[8] at
// 48) and the eight tiles, 16 rows of 64 bytes each, in XSAVE TILEDATA
// order.  Kept out of ArchState, which every test case carries, because a
// test's initial AMX state is always the INIT state.
struct AmxState {
  u8 tilecfg[64] = {};
  u8 tiles[8][16][64] = {};

  bool compare(const AmxState &other) const {
    bool ok = true;
    if (memcmp(tilecfg, other.tilecfg, 64) != 0) {
      fprintf(stderr, "  MISMATCH TILECFG:\n    kvm= ");
      for (int i = 0; i < 64; i++) fprintf(stderr, "%02x", tilecfg[i]);
      fprintf(stderr, "\n    sail=");
      for (int i = 0; i < 64; i++) fprintf(stderr, "%02x", other.tilecfg[i]);
      fprintf(stderr, "\n");
      ok = false;
    }
    for (int t = 0; t < 8; t++) {
      for (int r = 0; r < 16; r++) {
        if (memcmp(tiles[t][r], other.tiles[t][r], 64) == 0) continue;
        fprintf(stderr, "  MISMATCH TMM%d row %d:\n    kvm= ", t, r);
        for (int i = 63; i >= 0; i--) fprintf(stderr, "%02x", tiles[t][r][i]);
        fprintf(stderr, "\n    sail=");
        for (int i = 63; i >= 0; i--) fprintf(stderr, "%02x", other.tiles[t][r][i]);
        fprintf(stderr, "\n");
        ok = false;
      }
    }
    return ok;
  }
};

// Fault information captured from exception handlers.
struct FaultInfo {
  bool faulted = false;
  int vector = -1;
  u64 error_code = 0;
  u64 faulting_rip = 0;  // RIP the CPU pushed: the instruction for a fault, the next one for a trap
  u64 saved_rsp = 0;     // RSP before the switch to the handler stack
  u64 cr2 = 0;  // CR2 after the fault (meaningful for #PF; 0 otherwise)
  u64 dr6 = 0;  // DR6 after the fault (meaningful for #DB; compared under DR6_CMP_MASK)
  u64 dr7 = 0;  // DR7 after the fault (general detect clears GD)
  u64 rflags_image = 0;  // RFLAGS as pushed for the handler (compared under RFLAGS_IMAGE_MASK)
  u64 xfd_err = 0;  // IA32_XFD_ERR after the fault (loaded by an XFD #NM; compared on hosts with AMX)
};

// DR6 bits compared between KVM and the model: B0-B3, BD, BS, BT.  Bit 11
// (BLD) and bit 16 (RTM) are vendor- and hypervisor-dependent constants.
static constexpr u64 DR6_CMP_MASK = 0xE00F;

// Pushed-RFLAGS bits compared: CF PF AF ZF SF TF IF DF OF and RF (bit 16),
// whose value in the image encodes the fault/trap distinction.
static constexpr u64 RFLAGS_IMAGE_MASK = 0x10FD5;

// Bits of the final register state that the manuals leave undefined for a
// case: the register counterpart of TestCase::data_undefined.  They are
// cleared on both sides before the comparison.
struct UndefinedState {
  std::array<u64, 16> gpr = {};                 // in encoding order: RAX, RCX, RDX, RBX,
                                                // RSP, RBP, RSI, RDI, R8-R15
  std::array<std::array<u64, 8>, 32> zmm = {};  // ZMM0-ZMM31, by quadword
  std::array<u64, 8> kregs = {};
  u16 fcw = 0;
  u32 mxcsr = 0;
  u64 dr6 = 0;                                  // also in the DR6 of a #DB
};

// Clears the bits `u` marks undefined in `s`.  In compatibility mode the
// upper halves of RAX-RDI are undefined as well: "the upper 32 bits of
// 64-bit general-purpose registers are undefined in 32-bit modes" (SDM
// Vol.1 §3.4.1.1), "undefined and not accessible to software" (APM Vol.1
// §3.4.5).  R8-R15 are preserved across the mode switch.
void clear_undefined(ArchState &s, const UndefinedState &u, bool compat_mode);

struct TestCase {
  std::string name;
  std::string category;
  std::vector<u8> code;
  ArchState initial;
  u64 flags_mask = FL_ALL;       // defined arithmetic flags; other RFLAGS bits always compared
  u32 xmm_mask = 0;              // legacy positional field; all ZMM registers are compared
  bool cmp_mxcsr = false;        // legacy positional field; MXCSR is always compared
  std::vector<u8> init_data;       // placed at DATA_ADDR
  size_t compare_data_len = 0;     // legacy field; the whole data page is always compared
  bool expect_fault = false;       // test expects an exception, not normal HLT
  int expected_vector = -1;        // expected exception vector (-1 = any)
  u8 kreg_mask = 0;              // legacy positional field; all k-registers are compared
  u64 xcr0_override = 0;          // if nonzero, override XCR0 for this test
  u64 cr4_override = 0;           // if nonzero, override CR4 for this test
  double approx_rel_tol = 0;      // tolerance for computed results of reciprocal/rsqrt instructions
  int approx_elem_bits = 0;       // element size for approximate comparison (32 or 64)
  bool compat_mode = false;       // execute test code in 32-bit compatibility mode
  bool enable_paging = false;     // give the Sail model the guest's identity
                                  // paging (the KVM guest always pages); for
                                  // tests that probe translation and #PF
  u64 rflags_image_ignore = 0;    // pushed-RFLAGS bits not compared for this
                                  // test (a hypervisor artifact, with the
                                  // reason at the test)
  int approx_result_bits = 0;    // low computed bits; remaining bits must match exactly
  unsigned approx_reg = 0;       // only this destination register gets a tolerance
  std::vector<std::pair<u32, u64>> msrs;  // MSRs loaded on both sides before the run
                                          // (IA32_EFER goes through the KVM segment state)
  bool system_mode = false;      // the model delivers exceptions through a mirror of the
                                 // guest's IDT; SYSCALL/SYSRET/SYSENTER/SYSEXIT need the
                                 // model's system-mode paths
  bool may_fault = false;        // the case does not state whether the run faults: the
                                 // model's outcome, from the manuals, is the expected
                                 // one, and the host must agree (variants, below)
  // Where the manuals leave the outcome open (which of two exceptions is
  // raised first, or whether an encoding faults at all), the outcomes they
  // allow: exception vectors, and -1 for completing.  Each side must take
  // one of them; when the two take different ones, nothing more is
  // compared.  A variant, whose encoding is another, may take any outcome,
  // the model's being the expected one; its two sides may differ only
  // within these.
  std::vector<int> allowed_outcomes;
  // Bits of the data page that the instruction sequence leaves undefined,
  // as (offset, bits of that byte): the memory counterpart of flags_mask.
  std::vector<std::pair<u16, u8>> data_undefined;
  // Bits of the exception's error code that the manuals leave open.
  u64 error_code_undefined = 0;
  UndefinedState undefined;
};

// What ran before a case saves an x87 state image, for the fields of the
// image that the manuals then leave open (x87_env_undefined and
// fxsave_x87_undefined, below).  The reserved fields that have no common
// value in the two manuals are always open.  Where a field is open only
// on a host without one of the CPUID bits of the x87 pointer rules
// (FDP_EXCPTN_ONLY, FCS_FDS_DEPRECATION, RstrFpErrPtrs; model/regs.sail),
// it is masked on such a host, whatever its vendor.
enum X87ImageOpen : unsigned {
  // The last non-control x87 instruction had no memory operand: "the
  // value in the data pointer is undefined (reserved)" (SDM Vol.1
  // §8.1.8), "implementation dependent" (APM Vol.2 §11.4.3).  FDP, and FDS
  // where CPUID.(7,0):EBX[13] FCS_FDS_DEPRECATION is 0 (with it the SDM
  // saves FCS and FDS "each as 0000H", §8.1.8).
  X87_NO_DATA = 1u << 0,
  // The image is saved in 64-bit mode after a non-control x87 instruction
  // or a load of the pointers there.  The APM keeps no selectors in 64-bit
  // mode (Vol.1 §6.2.5.1, §6.2.5.3), and the SDM saves them unless
  // FCS_FDS_DEPRECATION is 1.  FCS and FDS where that bit is 0.
  X87_LONG_MODE = 1u << 1,
  // An FXSAVE with FSW.ES = 0, or an image saved after an FXRSTOR that
  // loaded FSW.ES = 0 and before the next non-control x87 instruction:
  // the APM "does not save the x87 pointer registers" (Vol.5 FXSAVE p.26)
  // and does not restore them (FXRSTOR p.24), the SDM saves and loads
  // them (Vol.1 §8.1.8).  FOP, FIP, FCS, FDP and FDS.
  X87_FXSAVE_NO_ES = 1u << 2,
  // FCW was loaded (FLDCW, FLDENV, FRSTOR, FXRSTOR, XRSTOR) and not
  // reinitialized since: bits 15:13 and 7:6 are reserved (SDM Vol.1
  // Figure 8-6; APM Vol.1 Figure 6-4) and no manual says what a load
  // leaves in them.
  X87_CW_LOADED = 1u << 3,
  // MMX instructions ran after the last x87 instruction: "the high 16 bits
  // of the field are reserved" for each register in an FXSAVE image (SDM
  // Vol.2A FXSAVE p.3-414); the APM saves the register.  Bytes 8-9 of each
  // register.
  X87_MMX = 1u << 4,
  // The last non-control x87 instruction incurred no unmasked exception:
  // the SDM keeps "the opcode of the last x87 non-control instruction
  // executed that incurred an unmasked x87 exception" (Vol.1 §8.1.9), the
  // APM that of the last one (Vol.1 §6.2.5.2).  FOP.
  X87_NO_UNMASKED = 1u << 5,
  // FFREE, FFREEP, FINCSTP, FDECSTP or FNOP ran after the last other
  // non-control x87 instruction: control instructions in the SDM (Vol.1
  // §8.3.11), not in the APM (Vol.1 §6.4.7-6.4.9).  FOP, FIP, FCS, FDP and
  // FDS.
  X87_STACK_CONTROL = 1u << 6,
  // An XSAVE with FSW.ES = 0, or an image saved after an XRSTOR that loaded
  // FSW.ES = 0 and before the next non-control x87 instruction: where
  // CPUID Fn8000_0008_EBX[2] RstrFpErrPtrs is 0 "the x87 error pointers
  // are not saved or restored" (APM Vol.2 §11.5.10), while the SDM saves
  // and loads them (Vol.1 §8.1.8); with the bit XSAVE zeroes the fields and
  // XRSTOR loads them.  FOP, FIP, FCS, FDP and FDS where the bit is 0.
  X87_XSAVE_NO_ES = 1u << 7,
};

// Marks data_undefined the reserved bits 15:13 and 7:6 of a control word
// stored at data-page offset `off` after a load (X87_CW_LOADED).
void x87_cw_undefined(TestCase &tc, u16 off);

// Marks data_undefined the open fields, per `open`, of an FNSTENV/FNSAVE
// image in the 32-bit protected-mode format at data-page offset `off`
// (SDM Vol.1 Figure 8-9; APM Vol.2 Figure 11-4), or with `o16` in the
// 16-bit one (SDM Vol.1 Figure 8-11; APM Vol.2 Figure 11-6).
void x87_env_undefined(TestCase &tc, u16 off, unsigned open, bool o16 = false);

// The same for the x87 part of an FXSAVE or XSAVE legacy region at `off`,
// in the 64-bit format of REX.W (`w`) or the 32-bit one (SDM Vol.2A
// FXSAVE, Field Definitions; APM Vol.2 Figures 11-9 and 11-10).
void fxsave_x87_undefined(TestCase &tc, u16 off, unsigned open, bool w = false);

// A CPUID feature bit of the test host as its guest has it: set where both
// the host's CPUID and the CPUID that KVM supports for a guest
// (KVM_GET_SUPPORTED_CPUID, which the harness installs) set it.  Which
// cases run, and the features the model has, follow these bits, so that a
// case passes on any host that follows its manual.  Only for feature bits:
// the dynamic ones (OSXSAVE, OSPKE) and the value fields (sizes, offsets,
// identification) are not combined so.
enum CpuidReg { CPUID_EAX, CPUID_EBX, CPUID_ECX, CPUID_EDX };
bool host_has(u32 leaf, u32 subleaf, CpuidReg reg, unsigned bit);

struct CpuidBit {
  u32 leaf, subleaf;
  CpuidReg reg;
  unsigned bit;
};
inline bool host_has(CpuidBit b) { return host_has(b.leaf, b.subleaf, b.reg, b.bit); }

// The feature bits the model profile and the templates consult (SDM Vol.1
// Chapter 21, Tables 21-9, 21-19 to 21-22, 21-35, 21-49 and 21-86; APM
// Vol.3 Appendix E).
namespace feature {
constexpr CpuidBit SSE3{1, 0, CPUID_ECX, 0};
constexpr CpuidBit PCLMULQDQ{1, 0, CPUID_ECX, 1};
constexpr CpuidBit VMX{1, 0, CPUID_ECX, 5};
constexpr CpuidBit SSSE3{1, 0, CPUID_ECX, 9};
constexpr CpuidBit FMA{1, 0, CPUID_ECX, 12};
constexpr CpuidBit CX16{1, 0, CPUID_ECX, 13};
constexpr CpuidBit SSE4_1{1, 0, CPUID_ECX, 19};
constexpr CpuidBit SSE4_2{1, 0, CPUID_ECX, 20};  // also CRC32
constexpr CpuidBit MOVBE{1, 0, CPUID_ECX, 22};
constexpr CpuidBit POPCNT{1, 0, CPUID_ECX, 23};
constexpr CpuidBit AESNI{1, 0, CPUID_ECX, 25};
constexpr CpuidBit XSAVE{1, 0, CPUID_ECX, 26};
constexpr CpuidBit AVX{1, 0, CPUID_ECX, 28};
constexpr CpuidBit F16C{1, 0, CPUID_ECX, 29};
constexpr CpuidBit RDRAND{1, 0, CPUID_ECX, 30};
constexpr CpuidBit FSGSBASE{7, 0, CPUID_EBX, 0};
constexpr CpuidBit BMI1{7, 0, CPUID_EBX, 3};
constexpr CpuidBit AVX2{7, 0, CPUID_EBX, 5};
constexpr CpuidBit FDP_EXCPTN_ONLY{7, 0, CPUID_EBX, 6};
constexpr CpuidBit BMI2{7, 0, CPUID_EBX, 8};
constexpr CpuidBit INVPCID{7, 0, CPUID_EBX, 10};
constexpr CpuidBit FCS_FDS_DEPRECATION{7, 0, CPUID_EBX, 13};
constexpr CpuidBit AVX512F{7, 0, CPUID_EBX, 16};
constexpr CpuidBit AVX512DQ{7, 0, CPUID_EBX, 17};
constexpr CpuidBit RDSEED{7, 0, CPUID_EBX, 18};
constexpr CpuidBit ADX{7, 0, CPUID_EBX, 19};
constexpr CpuidBit SMAP{7, 0, CPUID_EBX, 20};
constexpr CpuidBit AVX512_IFMA{7, 0, CPUID_EBX, 21};
constexpr CpuidBit CLFLUSHOPT{7, 0, CPUID_EBX, 23};
constexpr CpuidBit CLWB{7, 0, CPUID_EBX, 24};
constexpr CpuidBit PT{7, 0, CPUID_EBX, 25};
constexpr CpuidBit AVX512PF{7, 0, CPUID_EBX, 26};
constexpr CpuidBit AVX512ER{7, 0, CPUID_EBX, 27};
constexpr CpuidBit AVX512CD{7, 0, CPUID_EBX, 28};
constexpr CpuidBit SHA{7, 0, CPUID_EBX, 29};
constexpr CpuidBit AVX512BW{7, 0, CPUID_EBX, 30};
constexpr CpuidBit AVX512VL{7, 0, CPUID_EBX, 31};
constexpr CpuidBit AVX512_VBMI{7, 0, CPUID_ECX, 1};
constexpr CpuidBit WAITPKG{7, 0, CPUID_ECX, 5};
constexpr CpuidBit AVX512_VBMI2{7, 0, CPUID_ECX, 6};
constexpr CpuidBit GFNI{7, 0, CPUID_ECX, 8};
constexpr CpuidBit VAES{7, 0, CPUID_ECX, 9};
constexpr CpuidBit VPCLMULQDQ{7, 0, CPUID_ECX, 10};
constexpr CpuidBit AVX512_VNNI{7, 0, CPUID_ECX, 11};
constexpr CpuidBit AVX512_BITALG{7, 0, CPUID_ECX, 12};
constexpr CpuidBit AVX512_VPOPCNTDQ{7, 0, CPUID_ECX, 14};
constexpr CpuidBit LA57{7, 0, CPUID_ECX, 16};
constexpr CpuidBit RDPID{7, 0, CPUID_ECX, 22};
constexpr CpuidBit CLDEMOTE{7, 0, CPUID_ECX, 25};
constexpr CpuidBit MOVDIRI{7, 0, CPUID_ECX, 27};
constexpr CpuidBit MOVDIR64B{7, 0, CPUID_ECX, 28};
constexpr CpuidBit ENQCMD{7, 0, CPUID_ECX, 29};
constexpr CpuidBit AVX512_VP2INTERSECT{7, 0, CPUID_EDX, 8};
constexpr CpuidBit SERIALIZE{7, 0, CPUID_EDX, 14};
constexpr CpuidBit AMX_BF16{7, 0, CPUID_EDX, 22};
constexpr CpuidBit AVX512_FP16{7, 0, CPUID_EDX, 23};
constexpr CpuidBit AMX_TILE{7, 0, CPUID_EDX, 24};
constexpr CpuidBit AMX_INT8{7, 0, CPUID_EDX, 25};
constexpr CpuidBit AVX_VNNI{7, 1, CPUID_EAX, 4};
constexpr CpuidBit AVX512_BF16{7, 1, CPUID_EAX, 5};
constexpr CpuidBit AMX_FP16{7, 1, CPUID_EAX, 21};
constexpr CpuidBit XSAVEOPT{0xD, 1, CPUID_EAX, 0};
constexpr CpuidBit XSAVEC{0xD, 1, CPUID_EAX, 1};
constexpr CpuidBit XGETBV1{0xD, 1, CPUID_EAX, 2};
constexpr CpuidBit XSAVES{0xD, 1, CPUID_EAX, 3};
constexpr CpuidBit XFD{0xD, 1, CPUID_EAX, 4};
constexpr CpuidBit PTWRITE{0x14, 0, CPUID_EBX, 4};
constexpr CpuidBit LZCNT{0x80000001, 0, CPUID_ECX, 5};
constexpr CpuidBit SSE4A{0x80000001, 0, CPUID_ECX, 6};
constexpr CpuidBit MISALIGNSSE{0x80000001, 0, CPUID_ECX, 7};
constexpr CpuidBit PREFETCHW{0x80000001, 0, CPUID_ECX, 8};
constexpr CpuidBit RDTSCP{0x80000001, 0, CPUID_EDX, 27};
constexpr CpuidBit RSTR_FP_ERR_PTRS{0x80000008, 0, CPUID_EBX, 2};
}  // namespace feature

// The guest's CPUID for a leaf and sub-leaf (EAX, EBX, ECX, EDX), for the
// value fields: KVM_GET_SUPPORTED_CPUID as the harness installs it, with
// leaf 0DH restricted to the state components of guest_xcr0_supported and
// to no supervisor component.  Zeros for a leaf the guest does not have.
std::array<u32, 4> guest_cpuid(u32 leaf, u32 subleaf);

// The XCR0 bits the guest supports, among those the harness uses: x87,
// SSE, AVX, the three AVX-512 components (5-7) and the two AMX ones (17,
// 18), each group whole or not at all.  0x3 without XSAVE.
u64 guest_xcr0_supported();

// The XCR0 and the CR4 every case starts with, unless it overrides them:
// guest_xcr0_supported() without AMX; PAE, OSFXSR and OSXMMEXCPT, with
// FSGSBASE and OSXSAVE where the guest has the features.
u64 guest_xcr0();
u64 guest_cr4();
constexpr u64 CR4_OSFXSR = 1ULL << 9;
constexpr u64 CR4_FSGSBASE = 1ULL << 16;
constexpr u64 CR4_OSXSAVE = 1ULL << 18;

// MXCSR_MASK as the host's FXSAVE stores it (SDM Vol.1 §11.6.6), which
// the model is given: 0 stands for the default 0000FFBFH.
u32 host_mxcsr_mask();

// AVX-512 in the guest: AVX512F with its three state components.
bool host_has_avx512();

// Intel AMX in the guest, as the model implements it: AMX-TILE with both
// state components, and the palette and TMUL limits of SDM Tables 21-65 to
// 21-67.
bool host_has_amx();

// A known difference between a test host and the manuals.  A case's
// expected outcome is the one the SDM (or, where the two manuals define
// different behaviour, the APM for AMD) gives, the same on every host; a
// host whose hardware does something else is listed here, with the reason,
// instead of changing the expectation.  See kvm-deviations.cpp.
static constexpr int ANY_OUTCOME = -2;
static constexpr int HOST_CANNOT_RUN = -3;

struct KnownDeviation {
  bool amd;            // the host vendor it applies to: AMD (true) or Intel
  const char *name;    // the case name; a '*' matches any characters
  const char *reason;  // what the hardware does and what the manuals say
  // Where the deviation is in the outcome, the model's and the host's as
  // far as the entry fixes them: an exception vector, or -1 for completing.
  // The entry then covers only a run whose two outcomes differ (in the
  // vector, or in the RIP of the fault) and are these; any other mismatch
  // fails as usual.  Neither fixed (ANY_OUTCOME) where the deviation is in
  // the state a run leaves.  HOST_CANNOT_RUN as the host's where KVM on the
  // host cannot run the case at all (an exit other than at HLT or in the
  // handlers); nothing is compared then.
  int model_outcome = ANY_OUTCOME;
  int host_outcome = ANY_OUTCOME;
};

// The entry for `case_name` on this host, or nullptr.
const KnownDeviation *known_deviation(const std::string &case_name);

// The data page's initial contents for a test: init_data, then zeros.
void fill_data_page(const TestCase &tc, u8 *page);

// The variants of the cases whose category `wanted` accepts, constructed
// one at a time and passed to `fn`: the same instruction sequences with
// other addressing forms, immediates, rounding modes, register numbers,
// and operand values.  See kvm-variants.cpp.
void for_each_variant(const std::vector<TestCase> &tests,
                      bool (*wanted)(const std::string &category),
                      const std::function<void(TestCase &&)> &fn);

// The features of the AVX-512 instructions: the AVX-512 extensions, each
// its own CPUID bit (SDM Vol.1 Tables 21-19 to 21-22), and GFNI, VAES and
// VPCLMULQDQ, which have EVEX forms.  The model has them as the host does
// (set_avx512_features), and a case runs only where the host has all
// those its instructions need (avx512_case_features).
enum Avx512Feature : unsigned {
  AVX512F, AVX512DQ, AVX512_IFMA, AVX512PF, AVX512ER, AVX512CD, AVX512BW, AVX512VL,
  AVX512_VBMI, AVX512_VBMI2, GFNI, VAES, VPCLMULQDQ, AVX512_VNNI, AVX512_BITALG,
  AVX512_VPOPCNTDQ, AVX512_VP2INTERSECT, AVX512_FP16, AVX512_BF16,
  AVX512_FEATURES
};
const char *avx512_feature_name(Avx512Feature f);
// host_has for the feature, less those --host-lacks names; none without
// the AVX-512 state components (host_has_avx512).
bool host_has(Avx512Feature f);

// The AVX-512 features the instructions of a case need, as a mask of
// 1 << Avx512Feature (kvm-variants.cpp).
u32 avx512_case_features(const TestCase &tc);

// The extension that the model does not implement and the host reports
// that defines one of the instructions of a case, or nullptr: the model
// raises #UD for them, and the host executes them (kvm-variants.cpp).
const char *host_unimplemented_extension(const TestCase &tc);

// Test registration functions (defined in separate kvm-tests-*.cpp files)
void add_systematic_tests(std::vector<TestCase> &tests);
void add_baseline_tests(std::vector<TestCase> &tests);
void add_sse_tests(std::vector<TestCase> &tests);
void add_misc_instruction_tests(std::vector<TestCase> &tests);
void add_x87_avx_tests(std::vector<TestCase> &tests);
void add_x87_compat_tests(std::vector<TestCase> &tests);
void add_x87_cc_tests(std::vector<TestCase> &tests);
void add_fp_edge_tests(std::vector<TestCase> &tests);
void add_encoding_tests(std::vector<TestCase> &tests);
void add_exception_tests(std::vector<TestCase> &tests);
void add_mmx_tests(std::vector<TestCase> &tests);
void add_feature_tests(std::vector<TestCase> &tests);
void add_compat_tests(std::vector<TestCase> &tests);
void add_compat_avx_tests(std::vector<TestCase> &tests);
void add_xsave_tests(std::vector<TestCase> &tests);
void add_avx_fp_tests(std::vector<TestCase> &tests);
void add_avx_int_tests(std::vector<TestCase> &tests);
void add_avx_shift_tests(std::vector<TestCase> &tests);
void add_avx_fma_tests(std::vector<TestCase> &tests);
void add_avx_scalar_tests(std::vector<TestCase> &tests);
void add_avx_narrow_tests(std::vector<TestCase> &tests);
void add_avx_cmp_tests(std::vector<TestCase> &tests);
void add_avx_perm_tests(std::vector<TestCase> &tests);
void add_avx_conv_tests(std::vector<TestCase> &tests);
void add_avx_special_tests(std::vector<TestCase> &tests);
void add_avx_mov_tests(std::vector<TestCase> &tests);
void add_avx_vex_only_tests(std::vector<TestCase> &tests);
void add_avx_hi16_tests(std::vector<TestCase> &tests);
void add_avx_fp16_tests(std::vector<TestCase> &tests);
void add_system_tests(std::vector<TestCase> &tests);
void add_hint_tests(std::vector<TestCase> &tests);
void add_waitpkg_tests(std::vector<TestCase> &tests);
void add_cr0_tests(std::vector<TestCase> &tests);
void add_amx_tests(std::vector<TestCase> &tests);

#endif // KVM_HARNESS_H
