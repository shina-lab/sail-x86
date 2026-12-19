#include "kvm-avx-encoder.h"
#include "half-fma.h"
#include "packed-half.h"
#include <cmath>
#include <cstdint>
#include <cstring>

// The harness checks AVX-512 FP16 availability per encoding. The
// F16C and AVX-512F conversions also run on hosts without AVX-512 FP16.

namespace {

uint16_t h16(float f) {
  _Float16 h = (_Float16)f;
  uint16_t r;
  memcpy(&r, &h, 2);
  return r;
}

// Fill a 512-bit register with 32 halves taken cyclically from vals[0..n).
void set_ph(ZmmVal &v, const float *vals, int n) {
  uint16_t h[32];
  for (int i = 0; i < 32; i++) h[i] = h16(vals[i % n]);
  memcpy(v.q, h, 64);
}

// Fill with a generated sequence.
template <class F> void gen_ph(ZmmVal &v, F f) {
  uint16_t h[32];
  for (int i = 0; i < 32; i++) h[i] = h16(f(i));
  memcpy(v.q, h, 64);
}

std::vector<u8> zmm_bytes(const ZmmVal &v) {
  std::vector<u8> d(64);
  memcpy(d.data(), v.q, 64);
  return d;
}

std::vector<u8> half_bytes(float f) {
  std::vector<u8> d(64, 0);
  uint16_t h = h16(f);
  memcpy(d.data(), &h, 2);
  return d;
}

void sentinel(ZmmVal &v) {
  for (u64 &w : v.q) w = 0xDEADDEADDEADDEADULL;
}

// Scalar state (LIG forms, tested at VL128): dst xmm0 holds 99.0 under a
// sentinel, src1 xmm1 holds a under a different sentinel, src2 xmm2 holds b.
ArchState make_sh_state(float a, float b) {
  ArchState s;
  s.rflags = 0x2;
  s.rdi = DATA_ADDR;
  uint16_t h;
  sentinel(s.xmm[0]);
  h = h16(99.0f); memcpy(&s.xmm[0].q[0], &h, 2);
  s.xmm[1].q[0] = 0xAAAAAAAAAAAA0000ULL;
  h = h16(a); memcpy(&s.xmm[1].q[0], &h, 2);
  s.xmm[1].q[1] = 0xBBBBBBBBCCCCCCCCULL;
  s.xmm[2].q[0] = 0x1111111111110000ULL;
  h = h16(b); memcpy(&s.xmm[2].q[0], &h, 2);
  return s;
}

// A scalar instruction with no mask, zeroing mask (k1[0] = 1 and 0) and
// merging mask (k1[0] = 0).  inputs: registers whose contents are inputs
// (bit i = xmm i).
void add_scalar(std::vector<TestCase> &tests, const std::string &cat,
                const char *name, Evex e, ArchState s, u32 inputs) {
  ArchState merge = s;
  s = with_vector_inputs(s, inputs);
  e.LL = 0;
  e.aaa = 0; e.z = false;
  tests.push_back({std::string(name) + " xmm", cat, e.encode_rr(), s, FL_ALL, 0x7, false});
  e.aaa = 1; e.z = true;
  tests.push_back({std::string(name) + " xmm {k1}{z} mask=1", cat,
                   concat(set_kmask(1), e.encode_rr()), s, FL_ALL, 0x7, false});
  tests.push_back({std::string(name) + " xmm {k1}{z} mask=0", cat,
                   concat(set_kmask(0), e.encode_rr()), s, FL_ALL, 0x7, false});
  e.aaa = 1; e.z = false;
  tests.push_back({std::string(name) + " xmm {k1} mask=0", cat,
                   concat(set_kmask(0), e.encode_rr()), merge, FL_ALL, 0x7, false});
}

const char *const vl_name[] = {"xmm", "ymm", "zmm"};

// SDM Vol. 2C pp. 5-157–159 and 5-180–190. A mask bit covers
// one half for division and one whole pair for complex arithmetic.
void add_fp16_div_complex(std::vector<TestCase> &tests) {
  struct Op { const char *name; u8 op, pp; };
  const Op ops[] = {
    {"VDIVPH", 0x5E, 0}, {"VDIVSH", 0x5E, 2},
    {"VFCMADDCPH", 0x56, 3}, {"VFMADDCPH", 0x56, 2},
    {"VFCMADDCSH", 0x57, 3}, {"VFMADDCSH", 0x57, 2},
    {"VFCMULCPH", 0xD6, 3}, {"VFMULCPH", 0xD6, 2},
    {"VFCMULCSH", 0xD7, 3}, {"VFMULCSH", 0xD7, 2},
  };
  for (bool compat : {false, true}) for (auto [name, op, pp] : ops) {
    bool div = op == 0x5E, scalar = div ? pp == 2 : op & 1;
    for (int ll : {0, 1, 2}) {
      if (scalar && ll) continue;
      int unit = div ? 2 : 4;
      int bytes = scalar ? unit : 16 << ll;
      Evex e{.mm = div ? 5 : 6, .pp = pp, .LL = ll, .vvvv = 1, .rm = 2, .opcode = op};
      ArchState s;
      s.rflags = 0xCD7;
      for (int i = 0; i < 16; i++) {
        s.xmm[0].set<u32>(i, 0xC3004500 + i);
        s.xmm[1].set<u32>(i, 0x40003C00 + i);
        s.xmm[2].set<u32>(i, 0x44004200 + i * 0x10001);
      }
      auto run = [&](std::string label, std::vector<u8> code, int fault = -1,
                     u64 addr = DATA_ADDR, u64 mask = ~0ULL) -> TestCase & {
        auto desc = std::format("{} {} {} {}", compat ? 32 : 64, name, 128 << ll, label);
        TestCase t{desc, div ? "FP16 divide" : "FP16 complex", std::move(code), s};
        t.initial.rdi = addr;
        t.initial.kregs[1] = mask;
        t.compat_mode = compat;
        t.enable_paging = true;
        t.expect_fault = fault >= 0;
        t.expected_vector = fault;
        t.init_data.resize(65);
        memcpy(t.init_data.data() + (addr == DATA_ADDR + 1), s.xmm[2].q, 64);
        return tests.emplace_back(std::move(t));
      };
      auto rr = [&](std::string label, u32 a, u32 b, u32 csr = 0x1F80, int fault = -1,
                    u64 mask = ~0ULL) -> TestCase & {
        auto &t = run(label, e.encode_rr(), fault, DATA_ADDR, mask);
        t.initial.mxcsr = csr;
        t.initial.xmm[1].set<u32>(0, a);
        t.initial.xmm[2].set<u32>(0, b);
        return t;
      };
      auto mem = [&](std::string label, u64 addr, int fault = -1, u64 mask = ~0ULL) -> TestCase & {
        return run(label, e.encode_rm_mem(), fault, addr, mask);
      };
      auto disp = [&](int scale) {
        auto code = e.encode_rm_mem();
        code.back() |= 0x40; // [rdi + disp8*N]
        code.push_back(1);
        run(std::format("disp8 N={}", scale), code, -1, DATA_ADDR - scale);
      };
      if (!compat) {
        e.vvvv = 17;
        auto &t = run("V' source", e.encode_rr());
        t.initial.xmm[17].set<u32>(0, 0x46004100);
        if (!div) {
          e.reg = 17;
          run("high destination alias", e.encode_rr(), 6);
          e.reg = 0;
        }
        e.vvvv = 1;
      }
      disp(bytes);
      mem("unaligned", DATA_ADDR + 1);
      mem("last", GUEST_MEM_SIZE - bytes);
      mem("crossing", GUEST_MEM_SIZE - bytes + 1, 14);
      mem("missing ZMM state", GUEST_MEM_SIZE, 6).xcr0_override = 7;
      mem("OSXSAVE clear", GUEST_MEM_SIZE, 6).cr4_override = guest_cr4() & ~CR4_OSXSAVE;
      e.W = true;
      mem("W1", GUEST_MEM_SIZE, 6);
      e.W = false;
      if (div) {
        rr("signed zero", 0x40008000, 0xBC004000);
        rr("NaNs", 0x7C21FE34, 0xFE347C21);
        rr("invalid", 0x7C000000, 0xFC008000, 0x1F04, 19);
        rr("denormal input", 1, 0x3C00, 0x9EC0, 19);
        rr("zero divisor", 0x3C00, 0x8000, 0x1D80, 19);
        rr("infinite dividend", 0x7C00, 0, 0x1D80);
        rr("tiny dividend by zero", 1, 0x8000);
        rr("exact tiny", 0x0400, 0x4000, 0x1780, 19);
        rr("overflow", 0x7BFF, 0x0400, 0x1B80, 19);
        rr("precision", 0x3C00, 0x4200, 0x0F80, 19);
        rr("OSXMMEXCPT clear", 0x3C00, 0, 0x1D80, 6).cr4_override =
            guest_cr4() & ~(1ULL << 10);
      } else {
        run("conjugation", e.encode_rr());
        rr("intermediate denormal", 0x04000400, 0x04003800, 0x8044).initial.xmm[0].set<u32>(0, 0);
        rr("intermediate overflow", 0x7BFF7BFF, 0x40004000, 0x0004);
        rr("signed zero", 0x80000000, 0x80008000);
        rr("NaN payloads", 0x7C11FE12, 0xFE217C22).initial.xmm[0].set<u32>(0, 0x7E337C34);
        e.rm = 1;
        run("equal sources", e.encode_rr());
        e.rm = 2;
      }
      u32 a = div ? 0xBC003C00 : 0x3C013BFF;
      u32 b = div ? 0x42004200 : 0xBC023BFD;
      for (int rc = 0; rc < 4; rc++) {
        rr(std::format("MXCSR RC={}", rc), a, b, 0x1F82 | (rc << 13));
        if (scalar || ll == 2) {
          e.b = true;
          e.LL = rc;
          rr(std::format("ER={}", rc), a, b, 0x0004 | ((rc ^ 3) << 13));
          rr(std::format("SAE={}", rc), 0x7C017C00, 0, 0x0004);
          e.LL = ll;
          e.b = false;
        }
      }
      e.aaa = 1;
      mem("no active lanes", GUEST_MEM_SIZE, -1, 0);
      mem("first active", GUEST_MEM_SIZE - unit, -1, 1);
      mem("split active", GUEST_MEM_SIZE - unit + 1, 14, 1);
      if (!scalar) mem("second active", GUEST_MEM_SIZE - unit, 14, 2);
      e.b = true;
      if (scalar) {
        mem("reserved memory b", GUEST_MEM_SIZE, 6, 0);
      } else {
        disp(unit);
        mem("broadcast", DATA_ADDR, -1, 0xAAAA);
        mem("broadcast last", GUEST_MEM_SIZE - unit, -1, 2);
        mem("broadcast crossing", GUEST_MEM_SIZE - unit + 1, 14, 2);
        mem("broadcast masked", GUEST_MEM_SIZE, -1, 0);
      }
      e.b = false;
      // No contribution from an inactive signaling NaN or zero divisor.
      for (bool z : {false, true}) {
        e.z = z;
        rr(z ? "zero" : "merge", 0x7C117C11, 0, 0x1F00, -1, 0xAAAAAAA8);
      }
      if (!div) {
        e.reg = 1;
        mem("dest = src1 before fault", GUEST_MEM_SIZE, 6);
        run("dest = src1 masked", e.encode_rr(), 6, DATA_ADDR, 0);
        e.reg = 2;
        run("dest = src2 masked", e.encode_rr(), 6, DATA_ADDR, 0);
      }
    }
  }
}

// SDM Vol. 2C pp. 5-1–3 and 5-20–25. The same half inputs feed
// vector sums, predicate masks and EFLAGS. FP16 ignores DAZ and FTZ.
void add_fp16_add_compare(std::vector<TestCase> &tests) {
  struct Op { const char *name; u8 op, pp; };
  const Op ops[] = {
    {"VADDPH", 0x58, 0}, {"VADDSH", 0x58, 2},
    {"VCMPPH", 0xC2, 0}, {"VCMPSH", 0xC2, 2}, {"VCOMISH", 0x2F, 0},
  };
  for (bool compat : {false, true}) for (auto [name, op, pp] : ops) {
    bool comi = op == 0x2F, cmp = op == 0xC2, scalar = pp || comi;
    for (int ll : {0,1,2}) {
      if (scalar && ll) continue;
      int bytes = scalar ? 2 : 16 << ll;
      Evex e{.mm=cmp ? 3 : 5, .pp=pp, .LL=ll, .reg=comi ? 1 : 0,
             .vvvv=comi ? 0 : 1, .rm=2, .opcode=op};
      auto rr = [&](u8 imm = 0) { return cmp ? e.encode_rr_imm(imm) : e.encode_rr(); };
      auto mem = [&] { return cmp ? e.encode_rm_mem_imm(0x11) : e.encode_rm_mem(); };
      auto label = std::format("{} {} {} ", compat ? 32 : 64, name, 128 << ll);
      ArchState s;
      s.rflags = 0x8D7;
      s.kregs[0] = ~0ULL;
      for (int i = 0; i < 32; i++) {
        s.xmm[0].set<u16>(i, 0xCA00 + i);
        s.xmm[1].set<u16>(i, 0x3C00 + i);
        s.xmm[2].set<u16>(i, 0x3C00 + (i ^ 1));
      }
      auto add = [&](std::string desc, std::vector<u8> code, u16 a = 0x3C00, u16 b = 0x4000,
                     u32 mxcsr = 0x1F84, int fault = -1, u64 mask = ~0ULL,
                     u64 addr = DATA_ADDR) -> TestCase & {
        TestCase t{label + desc, "FP16 add compare", std::move(code), s};
        t.compat_mode = compat;
        t.enable_paging = true;
        t.initial.rdi = addr;
        t.initial.kregs[1] = mask;
        t.initial.mxcsr = mxcsr;
        t.initial.xmm[1].set<u16>(0, a);
        t.initial.xmm[2].set<u16>(0, b);
        t.init_data.resize(65);
        memcpy(t.init_data.data() + (addr == DATA_ADDR + 1), t.initial.xmm[2].q, 64);
        t.expect_fault = fault >= 0;
        t.expected_vector = fault;
        return tests.emplace_back(std::move(t));
      };
      auto load = [&](std::string desc, u64 addr, int fault = -1, u64 mask = ~0ULL) -> TestCase & {
        return add(desc, mem(), 0x3C00, 0x4000, 0x1F84, fault, mask, addr);
      };
      struct Pair { u16 a, b; };
      const Pair pairs[] = {
        {0x3C00,0x4000}, {0x4000,0x3C00}, {0x3C00,0x3C00}, {0x7E12,0x3C00},
      };
      if (cmp) {
        // The second pass sets ignored immediate bits. QNaNs
        // distinguish signaling and quiet predicates with equal truth tables.
        for (u8 pred = 0; pred < 32; pred++) for (auto [a, b] : pairs) {
          for (u8 imm : {pred, u8(pred | 0xE0)})
            add(std::format("imm={:02x} {:04x}/{:04x}", imm, a, b), rr(imm), a, b);
        }
        add("SNaN quiet predicate", rr(), 0x7C01, 0x3C00, 0x1F04, 19);
        add("QNaN signaling predicate", rr(0x10), 0x7E12, 0x3C00, 0x1F04, 19);
      } else {
        for (auto [a, b] : pairs)
          add(std::format("{:04x}/{:04x}", a, b), rr(), a, b);
      }
      add("signed zero", rr(), 0x8000, 0);
      add("opposite infinities", rr(), 0x7C00, 0xFC00);
      add("QNaN SNaN", rr(), 0xFE44, 0x7C23);
      add("SNaN QNaN", rr(), 0x7C23, 0xFE44);
      add("NaN denormal", rr(), 0x7E21, 1);
      add("DAZ FTZ", rr(), 1, 0, 0x9FC4);
      add("denormal unmasked", rr(), 1, 0, 0x9EC4, 19);
      add("invalid sticky", rr(), 0x7C01, 0, 0x1F05, 19);
      add("invalid OSXMMEXCPT clear", rr(), 0x7C01, 0, 0x1F04, 6).cr4_override =
          guest_cr4() & ~(1ULL << 10);
      if (op == 0x58) {
        for (int rc = 0; rc < 4; rc++) {
          u32 csr = 0x1F84 | (rc << 13);
          add(std::format("halfway RC={}", rc), rr(), 0x3C00, 0x1000, csr);
          add(std::format("cancellation RC={}", rc), rr(), 0x3C00, 0xBC00, csr);
          add(std::format("overflow RC={}", rc), rr(), 0x7BFF, 0x7BFF, csr);
        }
        add("precision", rr(), 0x3C00, 0x1000, 0x0F84, 19);
        add("exact tiny", rr(), 0x0401, 0x8400, 0x1784, 19);
        add("exact overflow", rr(), 0x7800, 0x7800, 0x1B84, 19);
        add("inexact overflow", rr(), 0x7BFF, 0x7800, 0x1B84, 19);
      }
      if (!compat && !comi) {
        e.vvvv = 17;
        auto &t = add("V' source", rr(), 0x3800, 0x4000);
        t.initial.xmm[17].set<u16>(0, 0x4000);
        e.vvvv = 1;
      }
      load("unaligned", DATA_ADDR + 1);
      load("last", GUEST_MEM_SIZE - bytes);
      load("crossing", GUEST_MEM_SIZE - bytes + 1, 14);
      load("OSXSAVE clear", GUEST_MEM_SIZE, 6).cr4_override = guest_cr4() & ~CR4_OSXSAVE;
      load("missing state", GUEST_MEM_SIZE, 6).xcr0_override = 7;
      if (!compat && cmp) {
        auto code = mem();
        code[5] = 5;
        u32 disp = DATA_ADDR - (CODE_ADDR + code.size() + 4);
        code.insert(code.end() - 1, {u8(disp),u8(disp >> 8),u8(disp >> 16),u8(disp >> 24)});
        add("RIP with imm8", code);
      }
      e.W = true;
      load("reserved W", GUEST_MEM_SIZE, 6);
      e.W = false;
      e.b = true;
      if (scalar) {
        load("reserved memory b", GUEST_MEM_SIZE, 6);
      } else {
        load("broadcast", DATA_ADDR);
        load("broadcast last", GUEST_MEM_SIZE - 2);
        load("broadcast crossing", GUEST_MEM_SIZE - 1, 14);
      }
      if (scalar || ll == 2) {
        for (int rc = 0; rc < 4; rc++) {
          e.LL = rc;
          add(std::format("SAE L'L={}", rc), rr(), 0x7C12, 0, 0x1F04);
          if (op == 0x58)
            add(std::format("ER={}", rc), rr(), 0x3C00, 0x1000, 0x0F84 | ((rc ^ 3) << 13));
        }
        e.LL = ll;
      }
      e.b = false;
      if (comi) {
        add("QNaN invalid", rr(), 0x7E12, 0x3C00, 0x1F04, 19);
        e.vvvv = 1;
        load("reserved vvvv", GUEST_MEM_SIZE, 6);
        e.vvvv = 0;
        e.aaa = 1;
        load("reserved mask", GUEST_MEM_SIZE, 6);
        continue;
      }
      e.aaa = 1;
      add("inactive SNaN", rr(), 0x7C01, 0x3C00, 0x1F04, -1, 0xAAAAAAAA);
      load("masked", GUEST_MEM_SIZE, -1, 0);
      load("first only", GUEST_MEM_SIZE - 2, -1, 1);
      load("first crosses", GUEST_MEM_SIZE - 1, 14, 1);
      if (!scalar) {
        load("second faults", GUEST_MEM_SIZE - 2, 14, 2);
        e.b = true;
        load("masked broadcast", GUEST_MEM_SIZE, -1, 0);
        e.b = false;
      }
      if (cmp) {
        e.reg = 1;
        add("mask alias", rr(0x0F), 0x3C00, 0x4000, 0x1F84, -1, 0x55555555);
        e.z = true;
        load("reserved z", GUEST_MEM_SIZE, 6);
      } else {
        e.z = true;
        add("zero inactive", rr(), 0x7C01, 0, 0x1F04, -1, 0xAAAAAAAA);
      }
    }
  }
}

// SDM Vol. 2C pp. 5-419–426 and 5-430–432. Exercise both operand
// orders for ties and NaNs, and distinguish SAE from embedded rounding.
void add_fp16_extrema_multiply(std::vector<TestCase> &tests) {
  struct Op { const char *name; u8 op, pp; };
  const Op ops[] = {
    {"VMAXPH", 0x5F, 0}, {"VMAXSH", 0x5F, 2},
    {"VMINPH", 0x5D, 0}, {"VMINSH", 0x5D, 2},
    {"VMULPH", 0x59, 0}, {"VMULSH", 0x59, 2},
  };
  for (bool compat : {false, true}) for (auto [name, op, pp] : ops) {
    bool mul = op == 0x59, scalar = pp == 2;
    for (int ll : {0, 1, 2}) {
      if (scalar && ll) continue;
      constexpr int unit = 2;
      int bytes = scalar ? unit : 16 << ll;
      Evex e{.mm = 5, .pp = pp, .LL = ll, .vvvv = 1, .rm = 2, .opcode = op};
      ArchState s;
      s.rflags = 0xCD7;
      for (int i = 0; i < 16; i++) {
        s.xmm[0].set<u32>(i, 0xC3004500 + i);
        s.xmm[1].set<u32>(i, 0x40003C00 + i);
        s.xmm[2].set<u32>(i, 0x44004200 + i * 0x10001);
      }
      auto run = [&](std::string label, std::vector<u8> code, int fault = -1,
                     u64 addr = DATA_ADDR, u64 mask = ~0ULL) -> TestCase & {
        auto desc = std::format("{} {} {} {}", compat ? 32 : 64, name, 128 << ll, label);
        TestCase t{desc, mul ? "FP16 multiply" : "FP16 extrema", std::move(code), s};
        t.initial.rdi = addr;
        t.initial.kregs[1] = mask;
        t.compat_mode = compat;
        t.enable_paging = true;
        t.expect_fault = fault >= 0;
        t.expected_vector = fault;
        t.init_data.resize(65);
        memcpy(t.init_data.data() + (addr == DATA_ADDR + 1), s.xmm[2].q, 64);
        return tests.emplace_back(std::move(t));
      };
      auto rr = [&](std::string label, u32 a, u32 b, u32 csr = 0x1F80, int fault = -1,
                    u64 mask = ~0ULL) -> TestCase & {
        auto &t = run(label, e.encode_rr(), fault, DATA_ADDR, mask);
        t.initial.mxcsr = csr;
        t.initial.xmm[1].set<u32>(0, a);
        t.initial.xmm[2].set<u32>(0, b);
        return t;
      };
      auto mem = [&](std::string label, u64 addr, int fault = -1, u64 mask = ~0ULL) -> TestCase & {
        return run(label, e.encode_rm_mem(), fault, addr, mask);
      };
      auto disp = [&](int scale) {
        auto code = e.encode_rm_mem();
        code.back() |= 0x40; // [rdi + disp8*N]
        code.push_back(1);
        run(std::format("disp8 N={}", scale), code, -1, DATA_ADDR - scale);
      };
      if (!compat) {
        e.vvvv = 17;
        auto &t = run("V' source", e.encode_rr());
        t.initial.xmm[17].set<u32>(0, 0x46004100);
        e.vvvv = 1;
      }
      disp(bytes);
      mem("unaligned", DATA_ADDR + 1);
      mem("last", GUEST_MEM_SIZE - bytes);
      mem("crossing", GUEST_MEM_SIZE - bytes + 1, 14);
      mem("missing ZMM state", GUEST_MEM_SIZE, 6).xcr0_override = 7;
      mem("OSXSAVE clear", GUEST_MEM_SIZE, 6).cr4_override = guest_cr4() & ~CR4_OSXSAVE;
      e.W = true;
      mem("W1", GUEST_MEM_SIZE, 6);
      e.W = false;
      e.reg = 1;
      run("dest = source 1", e.encode_rr());
      e.reg = 2;
      run("dest = source 2", e.encode_rr());
      e.reg = 0;
      rr("zero and -zero", 0x80000000, 0x00008000);
      rr("-zero and zero", 0x00008000, 0x80000000);
      rr("signed infinities", 0xFC007C00, 0x7C00FC00);
      rr("NaNs", 0x7C21FE34, 0xFE347C21);
      rr("second SNaN", 0x7E213C00, 0x3C007C22);
      rr("QNaN and denormal", 0x00017E32, 0x7E320001, 0x9EC0);
      rr("denormal input", 1, 0x3C00, 0x9EC0, 19);
      rr("OSXMMEXCPT clear", 0x7C01, 0x3C00, 0x1F00, 6).cr4_override =
          guest_cr4() & ~(1ULL << 10);
      if (mul) {
        rr("invalid", 0x7C00, 0, 0x1F04, 19);
        rr("exact tiny", 0x0400, 0x3800, 0x1780, 19);
        rr("overflow", 0x7BFF, 0x4000, 0x1B80, 19);
        rr("precision", 0x3C01, 0x3C01, 0x0F80, 19);
      } else {
        rr("QNaN invalid", 0x7E01, 0x3C00, 0x1F04, 19);
        rr("QNaN second", 0x3C00, 0x7E01, 0x1F04, 19);
        rr("opposite subnormals", 0x80010001, 0x00018001, 0x9FC0);
      }
      for (int rc = 0; rc < 4; rc++) {
        if (mul) rr(std::format("MXCSR RC={}", rc), 0xBC013C01, 0x3C013C01, 0x1F82 | (rc << 13));
        if (scalar || ll == 2) {
          e.b = true;
          e.LL = rc;
          if (mul) rr(std::format("ER={}", rc), 0xBC013C01, 0x3C013C01, 0x0004 | ((rc ^ 3) << 13));
          rr(std::format("SAE={}", rc), 0x7C017C01, 0, 0x0004);
          e.LL = ll;
          e.b = false;
        }
      }
      e.aaa = 1;
      mem("no active lanes", GUEST_MEM_SIZE, -1, 0);
      mem("first active", GUEST_MEM_SIZE - unit, -1, 1);
      mem("split active", GUEST_MEM_SIZE - unit + 1, 14, 1);
      if (!scalar) mem("second active", GUEST_MEM_SIZE - unit, 14, 2);
      e.b = true;
      if (scalar) {
        mem("reserved memory b", GUEST_MEM_SIZE, 6, 0);
      } else {
        disp(unit);
        mem("broadcast", DATA_ADDR, -1, 0xAAAA);
        mem("broadcast last", GUEST_MEM_SIZE - unit, -1, 2);
        mem("broadcast crossing", GUEST_MEM_SIZE - unit + 1, 14, 2);
        mem("broadcast masked", GUEST_MEM_SIZE, -1, 0);
      }
      e.b = false;
      // Both signaling NaNs are inactive.
      for (bool z : {false, true}) {
        e.z = z;
        rr(z ? "zero" : "merge", 0x7C117C11, 0, 0x1F00, -1, 0xAAAAAAA8);
      }
    }
  }
}

// SDM Vol. 2C pp. 5-427–429. VMOVSH reverses the two ModRM operands
// in its second register form. VMOVW always puts the GPR in r/m.
void add_fp16_moves(std::vector<TestCase> &tests) {
  for (bool compat : {false, true}) for (bool word : {false, true}) {
    for (bool store : {false, true}) for (int w = 0; w <= word; w++) {
      u8 op = word ? (store ? 0x7E : 0x6E) : (store ? 0x11 : 0x10);
      auto prefix = std::format("{} {} {:02x} W={} ", compat ? 32 : 64,
                                word ? "VMOVW" : "VMOVSH", op, w);
      Evex e{.mm = 5, .pp = word ? 1 : 2, .W = bool(w), .reg = store ? 2 : 0,
             .vvvv = word ? 0 : 1, .rm = store ? 0 : 2, .opcode = op};
      ArchState s;
      s.rflags = 0xCD7;
      s.mxcsr = 4; // Moving an SNaN does not signal invalid.
      s.rax = ~0ULL;
      s.rdx = 0x12345678DABC7C21;
      for (int i = 0; i < 16; i++) {
        s.xmm[0].set<u32>(i, 0xC3004500 + i);
        s.xmm[1].set<u32>(i, 0x40003C00 + i);
        s.xmm[2].set<u32>(i, 0x44007C23 + i);
      }
      auto run = [&](std::string label, std::vector<u8> code, int fault = -1,
                     u64 addr = DATA_ADDR, u64 mask = ~0ULL) -> TestCase & {
        TestCase t{prefix + label, "FP16 moves", std::move(code), s};
        t.initial.rdi = addr;
        t.initial.kregs[1] = mask;
        t.compat_mode = compat;
        t.enable_paging = true;
        t.expect_fault = fault >= 0;
        t.expected_vector = fault;
        t.init_data = {0x21, 0x7C, 0x7C, 0xAE};
        return tests.emplace_back(std::move(t));
      };
      auto mem = [&](std::string label, u64 addr, int fault = -1, u64 mask = ~0ULL) -> TestCase & {
        return run(label, e.encode_rm_mem(), fault, addr, mask);
      };
      run("register", e.encode_rr());
      if (!compat) {
        Evex high = e;
        if (word) {
          high.reg = 18;
          high.rm = 9;
        } else {
          high.vvvv = 17;
        }
        auto &t = run("high register", high.encode_rr());
        t.initial.xmm[17].set<u32>(0, 0x7F023C00);
        t.initial.xmm[18].set<u32>(0, 0x45677C44);
        t.initial.r9 = 0xFFFFFFFFFFFE7C22;
      }
      if (!word) {
        e.aaa = 1;
        for (bool z : {false, true}) {
          e.z = z;
          run(z ? "zero" : "merge", e.encode_rr(), -1, DATA_ADDR, 2);
        }
        e.z = false;
        e.aaa = 0;
        mem("reserved vvvv", GUEST_MEM_SIZE, 6);
        e.vvvv = 0;
      }
      auto code = e.encode_rm_mem();
      code.back() |= 0x40;
      code.push_back(1);
      run("disp8 N=2", code, -1, DATA_ADDR - 2);
      mem("unaligned", DATA_ADDR + 1);
      mem("last", GUEST_MEM_SIZE - 2);
      mem("crossing", GUEST_MEM_SIZE - 1, 14);
      mem("missing ZMM state", GUEST_MEM_SIZE, 6).xcr0_override = 7;
      mem("OSXSAVE clear", GUEST_MEM_SIZE, 6).cr4_override = guest_cr4() & ~CR4_OSXSAVE;
      e.b = true;
      mem("reserved b", GUEST_MEM_SIZE, 6);
      e.b = false;
      e.aaa = 1;
      if (word) {
        mem("reserved aaa", GUEST_MEM_SIZE, 6);
        e.aaa = 0;
        e.vvvv = 1;
        run("reserved vvvv", e.encode_rr(), 6);
        e.vvvv = 0;
        e.LL = 1;
        run("reserved LL", e.encode_rr(), 6);
      } else {
        mem("masked", GUEST_MEM_SIZE, -1, 2);
        mem("active", GUEST_MEM_SIZE - 1, 14, 1);
        e.LL = 2;
        mem("LLIG", DATA_ADDR);
        e.z = true;
        mem("masked z", GUEST_MEM_SIZE, store ? 6 : -1, 2);
        e.z = false;
        e.W = true;
        mem("reserved W", GUEST_MEM_SIZE, 6);
      }
    }
  }
}

}  // namespace

// VCVTPS2PH is the packed conversion that writes an FP result directly
// to memory. A fault there competes with SIMD exception reporting.
static void add_half_store_fault_tests(std::vector<TestCase> &tests) {
  for (bool vex : {true, false}) {
    if (vex && !host_has(feature::F16C)) continue;
    for (int ll = 0; ll <= (vex ? 1 : 2); ll++) {
      for (int mask : {0, 1, 3}) {
        if (vex && mask) continue;
        for (bool invalid : {false, true}) {
          auto check = [&](const char *label, u64 addr, int mem_fault) {
            TestCase t;
            t.category = "VCVTPS2PH store faults";
            t.name = std::format("{}{} {} k={} invalid={}", vex ? "VEX" : "EVEX",
                                 128 << ll, label, mask, invalid);
            t.enable_paging = true;
            if (vex) t.code = {0xc4, 0xe3, u8(0x79 | (ll << 2)), 0x1d, 0x17, 0};
            else {
              Evex e{.mm = 3, .pp = 1, .LL = ll, .aaa = mask ? 1 : 0, .reg = 2, .opcode = 0x1d};
              t.code = e.encode_rm_mem_imm(0);
              if (mask) t.initial.kregs[1] = mask;
            }
            // Only lane 1 contains an SNaN. k=1 removes both the SNaN
            // and the second store at the page boundary.
            t.initial.xmm[2] = {};
            t.initial.xmm[2].q[0] = 0x7f8012343f800000;
            t.initial.rdi = addr;
            t.initial.mxcsr = invalid ? 0x1f04 : 0x1f84;
            bool xm = invalid && mask != 1;
            t.expected_vector = xm && (!amd_host() || mem_fault < 0) ? 19 : mem_fault;
            t.expect_fault = t.expected_vector >= 0;
            tests.push_back(std::move(t));
          };
          check("valid", DATA_ADDR, -1);
          check("page", GUEST_MEM_SIZE - 2, mask == 1 ? -1 : 14);
          check("noncanonical", 0x0100000000000000, 13);
        }
      }
    }
  }
}

// For packed FP16 conversions VL names the wider vector. VCVTPS2PH
// reverses the usual ModR/M direction and has an immediate rounding mode.
static void add_packed_half_tests(std::vector<TestCase> &tests) {
  // Subnormal, negative tie, SNaN, overflow and finite boundaries.
  constexpr u16 halves[] = {1, 0xbe00, 0x7d15, 0x7bff, 0x4100, 0x8000, 0xfc00, 0xfe23};
  constexpr u32 singles[] = {1, 0xbf801000, 0x7f801000, 0x47800000,
                             0x33800000, 0x33000000, 0x387fe000, 0x7fc02000};
  constexpr u64 doubles[] = {1, 0xbff0020000000000, 0x7ff0010000000000, 0x40f0000000000000};
  constexpr int64_t integers[] = {-2049, 65537, 65504, -65536, 0, 2051, INT64_MAX, INT64_MIN};
  for (const auto &o : packed_half_ops) {
    bool store = o.map == 3;
    ZmmVal input;
    auto repeat = [&](const auto &a) {
      for (int i = 0; i < 64; i += o.src)
        memcpy(reinterpret_cast<u8 *>(&input) + i, &a[(i / o.src) % std::size(a)], o.src);
    };
    if (o.src == 2) repeat(halves);
    else if (o.opcode == 0x5b) repeat(integers);
    else if (o.src == 4) repeat(singles);
    else repeat(doubles);
    for (bool vex : {false, true}) {
      if (vex && (o.map > 3 || !host_has(feature::F16C))) continue;
      for (int ll = 0; ll <= (vex ? 1 : 2); ll++) {
        int elem = store ? o.dst : o.src;
        int bytes = o.memory_bytes(ll);
        auto add = [&](std::string label, bool mem = false, int fault = -1, int mask = -1,
                       bool zero = false, bool b = false, int rc = -1) -> TestCase & {
          TestCase t;
          t.name = std::format("{} {}{} {}", o.name, vex ? "VEX" : "EVEX", 128 << ll, label);
          t.category = "Packed half conversion";
          t.enable_paging = true;
          t.expect_fault = fault >= 0;
          t.expected_vector = fault;
          int reg = store ? 2 : 1, rm = store ? 1 : 2;
          if (vex) {
            t.code = {0xc4, u8(0xe0 | o.map), u8(0x79 | (ll << 2)), o.opcode,
                      u8((reg << 3) | (mem ? 7 : 0xc0 | rm))};
          } else {
            Evex e{.mm = o.map, .pp = o.pp, .W = o.w, .LL = rc < 0 ? ll : rc,
                   .aaa = mask >= 0 ? 1 : 0, .z = zero, .b = b, .reg = reg, .rm = rm, .opcode = o.opcode};
            t.code = mem ? e.encode_rm_mem() : e.encode_rr();
            if (mask >= 0) t.initial.kregs[1] = mask;
          }
          if (store) t.code.push_back(0xfc); // use MXCSR.RC with all ignored bits set
          if (mem) {
            t.initial.rdi = DATA_ADDR;
            t.init_data.resize(bytes, 0x5a);
            if (!store) memcpy(t.init_data.data(), &input, bytes);
          }
          if (!mem || store) t.initial.xmm[2] = input;
          return tests.emplace_back(std::move(t));
        };
        for (int rc = 0; rc < 4; rc++) {
          auto &t = add(std::format("RC={}", rc));
          t.initial.mxcsr |= rc << 13;
          if (rc & 1) t.initial.mxcsr |= 0x8040;  // DAZ and FTZ
          if (store) {
            auto &i = add(std::format("imm={}", rc));
            i.code.back() = 0xf8 | rc;
            i.initial.mxcsr |= (3 - rc) << 13;
          }
        }
        add("memory", true).compat_mode = true;
        auto &alias = add("alias");
        alias.code[vex ? 4 : 5] = 0xd2;
        alias.compat_mode = true;
        auto &reserved = add("vvvv", false, 6);
        reserved.code[2] ^= 8;
        add("OSXSAVE clear", true, 6).cr4_override = guest_cr4() & ~CR4_OSXSAVE;
        add("XCR0", true, 6).xcr0_override = 3;
        if (o.src == 2) {
          // VCVTPH2PSX and VCVTPH2PD raise DE for subnormal input.
          // The F16C and AVX-512F VCVTPH2PS forms do not.
          bool de = o.map == 6 || o.opcode == 0x5a;
          auto &t = add("subnormal DM=0", false, de ? 19 : -1);
          t.initial.xmm[2] = {};
          t.initial.xmm[2].q[0] = 1;
          t.initial.mxcsr = 0x1ec0;
        }
        if (store) {
          for (int bit : {11, 12}) {
            auto &t = add(bit == 11 ? "UM=0" : "PM=0", false, 19);
            t.initial.xmm[2] = {};
            t.initial.xmm[2].q[0] = 1;
            t.initial.mxcsr &= ~(1 << bit);
          }
        }
        add("last", true).initial.rdi = GUEST_MEM_SIZE - bytes;
        add("cross", true, 14).initial.rdi = GUEST_MEM_SIZE - bytes + 1;
        if (vex) continue;
        add("merge", false, -1, 1);
        add("no exceptions", false, -1, 0).initial.mxcsr = 0;
        add("zero", false, -1, 2, true);
        if (store) add("zeroing store", true, 6, 1, true);
        add("off", true, -1, 0).initial.rdi = GUEST_MEM_SIZE;
        add("one", true, -1, 1).initial.rdi = GUEST_MEM_SIZE - elem;
        add("two", true, 14, 3).initial.rdi = GUEST_MEM_SIZE - elem;
        for (bool bc : {false, true}) {
          if (bc && o.map < 5) continue;
          auto &t = add(bc ? "bc disp8" : "disp8", true, -1, 1, false, bc);
          // disp8=1 must advance by the memory tuple size.
          t.code[5] |= 0x40;
          t.code.insert(t.code.begin() + 6, 1);
          t.initial.rdi -= bc ? elem : bytes;
          if (bc) {
            add("bc last", true, -1, 2, false, true).initial.rdi = GUEST_MEM_SIZE - elem;
            add("bc off", true, -1, 0, false, true).initial.rdi = GUEST_MEM_SIZE;
          }
        }
        if (ll == 2) {
          bool sae = store || (o.src == 2 && (o.opcode == 0x13 || o.opcode == 0x5a));
          for (int rc = 0; rc < (sae ? 1 : 4); rc++)
            add(std::format("SAE rc={}", rc), false, -1, 7, false, true, rc).initial.mxcsr = 0;
        }
      }
    }
  }
}

// A single rounding follows the exact product and signed addition.
// The destination selects the addend in 231 and a factor otherwise.
static void add_half_fma_tests(std::vector<TestCase> &tests) {
  half_fma_forms([&](std::string name, u8 op, bool scalar, int ll) {
    for (bool compat : {false, true}) {
      Evex e{.mm=6, .pp=1, .LL=ll, .vvvv=1, .rm=2, .opcode=op};
      int bytes = scalar ? 2 : 16 << ll;
      u64 high = 1ULL << (bytes / 2 - 1);
      auto label = std::format("{} {}.{} ", compat ? 32 : 64, name, 128 << ll);
      ArchState s;
      s.rflags = 0x8d7;
      for (int i = 0; i < 32; ++i) {
        s.xmm[0].set<u16>(i, 0x4000 + i);
        s.xmm[1].set<u16>(i, 0x4200 - i);
        s.xmm[2].set<u16>(i, 0x4500 + i);
      }
      auto add = [&](std::string desc, bool mem, u64 mask, int fault = -1,
                     u64 addr = DATA_ADDR + 1) -> TestCase & {
        auto code = mem ? e.encode_rm_mem() : e.encode_rr();
        TestCase t{label + desc, "FP16 FMA", std::move(code), s};
        t.compat_mode = compat;
        t.expect_fault = fault >= 0;
        t.expected_vector = fault;
        t.enable_paging = true;
        t.initial.rdi = addr;
        t.initial.kregs[1] = mask;
        t.initial.mxcsr = 0x1f84;
        if (mem && addr == DATA_ADDR + 1) {
          t.init_data.resize(65);
          memcpy(t.init_data.data() + 1, s.xmm[2].q, 64);
          t.code.back() |= 0x40;
          t.code.push_back(0xff);
          t.initial.rdi += e.b ? 2 : bytes;
        }
        return tests.emplace_back(std::move(t));
      };
      auto arithmetic = [&](std::string desc, u16 d, u16 v, u16 r, u32 csr = 0x1f84,
                            int fault = -1, u64 mask = 1) -> TestCase & {
        auto &t = add(desc, false, mask, fault);
        t.initial.mxcsr = csr;
        t.initial.xmm[0].set<u16>(0, d);
        t.initial.xmm[1].set<u16>(0, v);
        t.initial.xmm[2].set<u16>(0, r);
        return t;
      };
      add("register", false, 0);
      add("memory", true, 0);
      if (!compat) {
        e.vvvv = 17;
        add("high source", false, 0).initial.xmm[17] = s.xmm[2];
        e.vvvv = 1;
      }
      e.aaa = 1;
      for (bool z : {false, true}) {
        e.z = z;
        std::string tag = z ? "zero " : "merge ";
        e.rm = 0;
        add(tag + "alias", false, high | 1);
        e.rm = 2;
        add(tag + "memory", true, high | 1);
        arithmetic(tag + "masked SNaN", 0x7c11, 0x4000, 0x4200, 0x1f04, -1, ~1ULL);
        add(tag + "empty memory", true, high << 1, -1, GUEST_MEM_SIZE);
      }
      e.z = false;
      add("last lane", true, high, -1, GUEST_MEM_SIZE - bytes);
      add("last lane split", true, high, 14, GUEST_MEM_SIZE - bytes + 1);
      if (!scalar) {
        add("only low lane", true, 1, -1, GUEST_MEM_SIZE - 2);
        e.b = true;
        add("broadcast", true, high | 1);
        add("broadcast off", true, 0, -1, GUEST_MEM_SIZE);
        add("broadcast end", true, high, -1, GUEST_MEM_SIZE - 2);
        add("broadcast split", true, high, 14, GUEST_MEM_SIZE - 1);
      } else {
        e.b = true;
        add("reserved memory b", true, 1, 6, GUEST_MEM_SIZE);
      }
      e.b = false;
      if (ll) continue;

      // k1=1 isolates the low lane even in the packed operations.
      arithmetic("NaN priority", 0x7e11, 0xfe22, 0x7c33);
      arithmetic("second NaN", 0x4000, 0xfc11, 0x7e22);
      auto ordered = [&](std::string desc, u16 a, u16 b, u16 c, u32 csr, int fault = -1) {
        switch (op >> 4) {
        case 9: arithmetic(desc, a, c, b, csr, fault); break;
        case 10: arithmetic(desc, b, a, c, csr, fault); break;
        case 11: arithmetic(desc, c, a, b, csr, fault); break;
        }
      };
      ordered("invalid product with QNaN", 0, 0x7c00, 0x7e23, 0x1f04);
      ordered("invalid product", 0, 0x7c00, 0x4000, 0x1f04, 19);
      ordered("unmasked tiny", 0x0400, 0x0400, 0, 0x1784, 19);
      ordered("unmasked precision", 0x3c00, 0x3c00, 0x0c00, 0x0f84, 19);
      auto &pf = add("page before invalid", true, 1, 14, GUEST_MEM_SIZE);
      pf.initial.xmm[0].set<u16>(0, 0x7c01);
      pf.initial.mxcsr = 0x1f04;
      arithmetic("signed zeros", 0x8000, 0, 0x8000);
      arithmetic("DAZ FTZ", 1, 0x3c00, 0x3c00, 0x9fc4);
      arithmetic("unmasked denormal", 1, 0x3c00, 0x3c00, 0x9ec4, 19);
      arithmetic("unmasked overflow", 0x7bff, 0x7bff, 0x7bff, 0x1b84, 19);
      arithmetic("unmasked invalid", 0x7c01, 0, 1, 0x1f04, 19);
      arithmetic("OSXMMEXCPT clear", 0x7c01, 0, 1, 0x1f04, 6).cr4_override =
          guest_cr4() & ~(1ULL << 10);
      for (int rc = 0; rc < 4; ++rc) {
        auto tag = std::format(" RC={}", rc);
        u32 csr = 0x1f84 | (rc << 13);
        ordered("near tie" + tag, 0x1992, 0xe559, 0x87c2, csr);
        ordered("cancel" + tag, 0x3c00, 0x3c00, 0xbc00, csr);
        ordered("tiny" + tag, 0x0400, 0x0400, 0x0001, csr);
        if (!scalar) for (bool broadcast : {false, true}) {
          e.b = broadcast;
          auto &t = add((broadcast ? "broadcast" : "memory") + tag, true, 3);
          t.initial.mxcsr = csr;
        }
        e.LL = rc;
        e.b = true;
        arithmetic("embedded" + tag, 0x1992, 0xe559, 0x87c2, 4, -1, ~0ULL);
        arithmetic("SAE" + tag, 0x7c01, 0, 1, 4);
        e.b = false;
        // LLIG reserves 11 when b does not enable embedded rounding.
        if (scalar && rc) {
          add(std::format("LL={}", rc), false, 1, rc == 3 ? 6 : -1);
          if (rc == 3) add("reserved LL memory", true, 1, 6, GUEST_MEM_SIZE);
        }
        e.LL = 0;
      }
      add("missing state", true, 1, 6, GUEST_MEM_SIZE).xcr0_override = guest_xcr0() & 7;
      e.aaa = 0;
      e.z = true;
      add("reserved z", true, 0, 6, GUEST_MEM_SIZE);
      e.z = false;
      e.W = true;
      add("reserved W", true, 0, 6, GUEST_MEM_SIZE);
    }
  });
}

// SDM pp. 5-765–770, 5-774. The packed square root reserves vvvv.
// Both scalar arithmetic forms copy bits 127:16 from the first source.
static void add_half_sqrt_sub_compare(std::vector<TestCase> &tests) {
  struct Op { const char *name; u8 opcode; bool scalar; };
  const Op ops[] = {
    {"vsqrtph", 0x51, false}, {"vsqrtsh", 0x51, true},
    {"vsubph", 0x5c, false}, {"vsubsh", 0x5c, true}, {"vucomish", 0x2e, true},
  };
  for (auto [name, op, scalar] : ops) for (bool compat : {false, true}) {
    bool cmp = op == 0x2e, root = op == 0x51;
    bool vsrc = !cmp && (!root || scalar);
    for (int ll = 0; ll <= (scalar ? 0 : 2); ++ll) {
      Evex e{.mm=5, .pp=scalar && !cmp ? 2 : 0, .LL=ll, .reg=cmp ? 1 : 0,
             .vvvv=vsrc ? 1 : 0, .rm=2, .opcode=op};
      int bytes = scalar ? 2 : 16 << ll;
      u64 last = 1ULL << (bytes / 2 - 1);
      auto label = std::format("{} {}.{} ", compat ? 32 : 64, name, 128 << ll);
      auto add = [&](std::string desc, bool mem, u16 a, u16 b, u32 csr = 0x1f84,
                     int fault = -1, u64 k = ~0ULL, u64 addr = DATA_ADDR + 1) -> TestCase & {
        TestCase t{label + desc, "FP16 sqrt sub compare", mem ? e.encode_rm_mem() : e.encode_rr()};
        t.initial.rflags = 0x8d7;
        t.initial.mxcsr = csr;
        t.initial.kregs[1] = k;
        t.initial.rdi = addr;
        t.compat_mode = compat;
        t.enable_paging = true;
        t.expect_fault = fault >= 0;
        t.expected_vector = fault;
        for (int i = 0; i < 32; ++i) {
          t.initial.xmm[0].set<u16>(i, 0xc500 + i);
          t.initial.xmm[1].set<u16>(i, 0x4500 + i);
          t.initial.xmm[2].set<u16>(i, 0x4000 + i);
        }
        t.initial.xmm[1].set<u16>(0, a);
        t.initial.xmm[2].set<u16>(0, b);
        if (mem && addr == DATA_ADDR + 1) {
          t.init_data.resize(65);
          memcpy(t.init_data.data() + 1, t.initial.xmm[2].q, 64);
          t.code.back() |= 0x40;
          t.code.push_back(0xff);
          t.initial.rdi += e.b ? 2 : bytes;
        }
        return tests.emplace_back(std::move(t));
      };
      auto page = [&](std::string desc, int left, int fault, u64 k = ~0ULL) -> TestCase & {
        return add(desc, true, 0x3c00, 0x4000, 0x1f84, fault, k, GUEST_MEM_SIZE - left);
      };
      for (u16 b : {0, 0x8000, 1, 0x8001, 0x3ff, 0x400, 0x3c00, 0x4000, 0xbc00,
                    0x7bff, 0x7c00, 0xfc00, 0x7e44, 0xfc11})
        add(std::format("rhs={:04x}", b), false, 0x3c00, b, 0x9fc4);
      add("signed zeros", false, 0, 0x8000);
      add("two NaNs", false, 0xfe33, 0x7c55);
      add("denormal", false, 0x3c00, 1, 0x9ec4, 19);
      add("QNaN", false, 0x3c00, 0xfe33, 0x1f04);
      add("SNaN", false, 0x3c00, 0xfc11, 0x1f04, 19);
      add("OSXMMEXCPT clear", false, 0, 0x7c11, 0x1f04, 6).cr4_override =
          guest_cr4() & ~(1ULL << 10);
      if (!cmp) {
        add("invalid", false, 0x7c00, root ? 0xbc00 : 0x7c00, 0x1f04, 19);
        add("precision", false, 0x3c00, root ? 0x4000 : 0x0c00, 0x0f84, 19);
        if (!root) {
          add("exact tiny", false, 0x0401, 0x0400, 0x1784, 19);
          add("overflow", false, 0x7bff, 0xfbff, 0x1b84, 19);
        }
      }
      if (!compat && vsrc) {
        e.vvvv = 17;
        auto &t = add("extended source", false, 0x4000, 0x3c00);
        t.initial.xmm[17] = t.initial.xmm[0];
        e.vvvv = 1;
      }
      for (int rc = 0; rc < 4; ++rc) {
        auto tag = std::format(" RC={}", rc);
        u32 csr = 0x1f84 | (rc << 13);
        u16 b = root ? 0x4000 : 0x0c00;
        add("memory" + tag, true, 0x3c00, b, csr);
        if (!scalar) {
          e.b = true;
          add("broadcast" + tag, true, 0x3c00, b, csr);
          e.b = false;
        }
        if (scalar || ll == 2) {
          e.b = true;
          e.LL = rc;
          add("SAE" + tag, false, 0, 0x7c11, 4);
          if (!cmp) add("embedded" + tag, false, 0x3c00, b, 4 | ((rc ^ 3) << 13));
          e.b = false;
          if (scalar) add("LLIG" + tag, false, 0x4000, b, csr, rc == 3 ? 6 : -1);
          e.LL = ll;
        }
      }
      page("last", bytes, -1);
      page("over", bytes - 1, 14);
      page("missing state", 0, 6).xcr0_override = 7;
      e.W = true;
      page("reserved W", 0, 6);
      e.W = false;
      if (!vsrc) {
        e.vvvv = 1;
        page("reserved vvvv", 0, 6);
        e.vvvv = 0;
      }
      if (scalar) {
        e.b = true;
        page("reserved b", 0, 6);
        e.b = false;
      }
      e.aaa = 1;
      if (cmp) {
        page("reserved mask", 0, 6);
        continue;
      }
      page("disabled", 0, -1, last << 1);
      page("low only", 2, -1, 1);
      page("last split", bytes - 1, 14, last);
      for (bool z : {false, true}) {
        e.z = z;
        std::string tag = z ? "zero " : "merge ";
        add(tag + "masked invalid", false, 0, 0x7c01, 0x1f04, -1, ~1ULL);
        add(tag + "memory", true, 0x3c00, 0x4000, 0x1f84, -1, last);
        if (!scalar) {
          e.b = true;
          page(tag + "broadcast off", 0, -1, 0);
          page(tag + "broadcast split", 1, 14, last);
          e.b = false;
        }
      }
      e.aaa = 0;
      page("reserved z", 0, 6);
    }
  }
}

void add_avx_fp16_tests(std::vector<TestCase> &tests) {
  add_half_sqrt_sub_compare(tests);
  add_fp16_div_complex(tests);
  add_half_fma_tests(tests);
  add_fp16_add_compare(tests);
  add_fp16_extrema_multiply(tests);
  add_fp16_moves(tests);
  add_half_store_fault_tests(tests);
  add_packed_half_tests(tests);
  std::string cat = "AVX-512 FP16";

  // @@BLOCK fp16_exceptions
  // With overflow unmasked, 65536 loses precision as an integer
  // source, but not as a floating-point source with the same value.
  for (bool wide : {false, true}) {
    for (bool scalar : {false, true}) {
      for (u32 value : {65504, 65536, 65537}) {
        auto check = [&](const char *source, u8 opcode, int pp, ArchState s) {
          s.mxcsr = 0x1B80;
          Evex e{.mm = 5, .pp = pp, .W = wide, .vvvv = scalar ? 1 : 0, .rm = 2, .opcode = opcode};
          auto name = std::format("{}{} to FP16 scalar={} input={}", source, wide ? 64 : 32,
                                  scalar, value);
          TestCase tc{name, cat, e.encode_rr(), s};
          if (value >= 65536) {
            tc.expect_fault = true;
            tc.expected_vector = 19;
          }
          tests.push_back(std::move(tc));
        };
        ArchState s;
        s.xmm[2] = {};
        if (wide) s.xmm[2].set<double>(0, value);
        else s.xmm[2].set<float>(0, value);
        check("fp", wide ? 0x5A : 0x1D, scalar ? (wide ? 3 : 0) : 1, s);
        s.rdx = value;
        s.xmm[2].q[0] = value;
        check("i", scalar ? 0x2A : 0x5B, scalar ? 2 : 0, s);
        check("u", scalar ? 0x7B : 0x7A, scalar ? 2 : 3, s);
      }
    }
  }

  // At scale 15 the rounded value can itself be subnormal. Suppressing
  // precision with imm8[3] still permits an underflow exception.
  for (bool scalar : {false, true}) {
    for (u16 value : {0x0100, 0x0101, 0x0200, 0x02FF, 0x0300}) {
      for (u8 imm : {0xE0, 0xF0, 0xF8}) {
        for (u32 csr : {0x1F80, 0x1780}) {
          ArchState s;
          s.mxcsr = csr;
          s.xmm[2].set<u16>(0, value);
          Evex e{.mm = 3, .vvvv = scalar ? 1 : 0, .rm = 2, .opcode = u8(scalar ? 0x0A : 8)};
          auto name = std::format("vrndscale{} {:04x} imm={:02x} mxcsr={:04x}",
                                  scalar ? "sh" : "ph", value, imm, csr);
          TestCase tc{name, cat, e.encode_rr_imm(imm), s};
          if (csr == 0x1780 && imm != 0xE0 && value > 0x100 && value < 0x300) {
            tc.expect_fault = true;
            tc.expected_vector = 19;
          }
          tests.push_back(std::move(tc));
        }
      }
    }
  }

  // VSCALEF checks denormals only in the multiplicand. A negative
  // subnormal exponent still rounds down to -1 when DAZ is set.
  for (bool scalar : {false, true}) {
    for (u16 exponent : {0x0001, 0x8001, 0x7E00}) {
      for (u16 value : {0x3C00, 0x0200}) {
        for (u32 csr : {0x1F80, 0x1E80, 0x9FC0}) {
          ArchState s;
          s.mxcsr = csr;
          s.xmm[1].set<u16>(0, value);
          s.xmm[2].set<u16>(0, exponent);
          Evex e{.mm = 6, .pp = 1, .vvvv = 1, .rm = 2, .opcode = u8(scalar ? 0x2D : 0x2C)};
          auto name = std::format("vscalef{} {:04x} {:04x} mxcsr={:04x}",
                                  scalar ? "sh" : "ph", value, exponent, csr);
          TestCase tc{name, cat, e.encode_rr(), s};
          if (csr == 0x1E80 && value == 0x0200 && exponent != 0x7E00) {
            tc.expect_fault = true;
            tc.expected_vector = 19;
          }
          tests.push_back(std::move(tc));
        }
      }
    }
  }

  // Unmasked underflow sets UE for exact as well as inexact tiny
  // results. PE distinguishes the two even when the significand would
  // fit in eleven bits with an unlimited exponent range.
  for (u16 value : {0x0400, 0x0401, 0x07FF}) {
    for (u8 op : {0x59, 0x5E, 0xB9, 0x2D}) {
      ArchState s;
      s.mxcsr = 0x1780;
      s.xmm[0].set<u16>(0, 0); // zero addend for VFMADD231SH
      s.xmm[1].set<u16>(0, value);
      s.xmm[2].set<u16>(0, op == 0x5E ? 0x4000 : op == 0x2D ? 0xBC00 : 0x3800);
      bool map5 = op == 0x59 || op == 0x5E;
      Evex e{.mm = map5 ? 5 : 6, .pp = map5 ? 2 : 1, .vvvv = 1, .rm = 2, .opcode = op};
      auto name = std::format("FP16 underflow op={:#x} value={:#x}", op, value);
      TestCase tc{name, cat, e.encode_rr(), s};
      tc.expect_fault = true;
      tc.expected_vector = 19;
      tests.push_back(std::move(tc));
    }
  }

  // The same packing step narrows single and double precision.
  for (bool dbl : {false, true}) {
    for (bool scalar : {false, true}) {
      for (int power : {24, 25}) {
        ArchState s;
        s.mxcsr = 0x1780;
        s.xmm[2] = {};
        if (dbl) s.xmm[2].q[0] = u64(1023 - power) << 52;
        else s.xmm[2].set<u32>(0, u32(127 - power) << 23);
        Evex e{.mm = 5, .pp = scalar ? (dbl ? 3 : 0) : 1, .W = dbl,
               .vvvv = scalar ? 1 : 0, .rm = 2, .opcode = u8(dbl ? 0x5A : 0x1D)};
        auto name = std::format("FP{} to FP16 scalar={} 2^-{}", dbl ? 64 : 32, scalar, power);
        TestCase tc{name, cat, e.encode_rr(), s};
        tc.expect_fault = true;
        tc.expected_vector = 19;
        tests.push_back(std::move(tc));
      }
    }
  }

  // The complex operations update MXCSR status even with all exceptions
  // unmasked. Embedded rounding implies SAE and suppresses those updates.
  {
    ArchState s;
    s.mxcsr = 0x0004; // retain an earlier divide-by-zero flag
    s.xmm[1].set<u32>(0, 0x3C007C00); // +inf + 1i
    s.xmm[2].set<u32>(0, 0x3C000000); //    0 + 1i
    s.xmm[1].set<u32>(1, 0x7BFF7BFF);
    s.xmm[2].set<u32>(1, 0x40004000);
    for (u8 op : {0x56, 0x57, 0xD6, 0xD7}) {
      for (int pp : {2, 3}) {
        for (bool sae : {false, true}) {
          for (u64 mask : {0, 1, 2, 3}) {
            s.kregs[1] = mask;
            Evex e{.mm = 6, .pp = pp, .aaa = 1, .b = sae, .vvvv = 1, .rm = 2, .opcode = op};
            auto name = std::format("complex FP16 op={:#x} pp={} SAE={} mask={}", op, pp, sae, mask);
            tests.push_back({name, cat, e.encode_rr(), s});
          }
        }
      }
    }
  }

  // Select 1/2 alone, 0/0 and 1/0, or tiny operands and results.
  // The FP16 subnormals must survive both DAZ and FTZ.
  {
    ArchState s;
    s.mxcsr = 0x9FC0;
    const u16 a[] = {0x3C00, 0, 0x3C00, 1, 0x0400, 0x0400, 0x7BFF, 1};
    const u16 b[] = {0x4000, 0, 0, 0x4000, 0x4000, 0x4200, 0x3800, 0};
    memcpy(s.xmm[1].q, a, sizeof(a));
    memcpy(s.xmm[2].q, b, sizeof(b));
    Evex e; e.mm = 5; e.opcode = 0x5E; e.vvvv = 1; e.rm = 2; e.aaa = 1;
    for (u32 mask : {1, 6, 8, 16, 32, 64, 128}) {
      auto name = std::format("VDIVPH exceptions mask={:#x}", mask);
      tests.push_back({name, cat, concat(set_kmask(mask), e.encode_rr()), s, FL_ALL, 0x7, false});
    }
    e.b = true; e.aaa = 0;
    tests.push_back({"VDIVPH exceptions {rn-sae}", cat, e.encode_rr(), s, FL_ALL, 0x7, false});
  }

  // Exercise the two sides of a binary16 rounding midpoint. Converting
  // through binary32 would lose the low bit and produce a tie.
  for (u32 rc = 0; rc < 4; ++rc) {
    ArchState s;
    s.mxcsr = 0x1F80 | (rc << 13);
    s.xmm[1].q[0] = 0x3FF0020000000001ULL;
    s.xmm[1].q[1] = 0xBFF005FFFFFFFFFFULL;
    Evex e; e.mm = 5; e.pp = 1; e.opcode = 0x5A; e.W = true; e.rm = 1;
    auto name = std::format("VCVTPD2PH near ties RC={}", rc);
    tests.push_back({name, cat, e.encode_rr(), s, FL_ALL, 0x3, false});

    // In the first lane, RN produces 0xC373. A binary32 FMA followed
    // by conversion to binary16 would yield 0xC372. Also check the
    // sign of zero after cancellation and a finite overflowing product.
    const u16 a[] = {0x1992, 0x3C00, 0x7BFF, 0x0400};
    const u16 b[] = {0xE559, 0x3C00, 0x4000, 0x0400};
    const u16 c[] = {0x87C2, 0xBC00, 0, 0};
    s.xmm[1] = {};
    memcpy(s.xmm[0].q, a, sizeof(a));
    memcpy(s.xmm[1].q, b, sizeof(b));
    memcpy(s.xmm[2].q, c, sizeof(c));
    e.mm = 6; e.opcode = 0xA8; e.W = false; e.vvvv = 1; e.rm = 2;
    name = std::format("VFMADD213PH single rounding RC={}", rc);
    tests.push_back({name, cat, e.encode_rr(), s, FL_ALL, 0x7, false});
  }
  // @@END

  // @@BLOCK packed_arith
  // Packed binary arithmetic, EVEX.NP.MAP5.W0: VADDPH 58, VMULPH 59,
  // VSUBPH 5C, VMINPH 5D, VDIVPH 5E, VMAXPH 5F.  src2 is a power of two so
  // that products and quotients are exact.
  {
    ArchState s;
    s.rflags = 0x2;
    s.rdi = DATA_ADDR;
    gen_ph(s.xmm[1], [](int i) {
      static const float specials[] = {-3.5f, 0.0f, 1000.0f, -0.001f};
      return (i % 8 == 7) ? specials[(i / 8) % 4] : float(i) + 1.5f;
    });
    gen_ph(s.xmm[2], [](int i) { return float(1 << ((i % 4) + 1)) * ((i % 5 == 4) ? -1.0f : 1.0f); });
    sentinel(s.xmm[0]);
    std::vector<u8> mem = zmm_bytes(s.xmm[2]);

    struct Op { const char *name, *scalar; u8 op; } ops[] = {
      {"VADDPH", "VADDSH", 0x58}, {"VMULPH", "VMULSH", 0x59},
      {"VSUBPH", "VSUBSH", 0x5C}, {"VMINPH", "VMINSH", 0x5D},
      {"VDIVPH", "VDIVSH", 0x5E}, {"VMAXPH", "VMAXSH", 0x5F},
    };
    for (auto &o : ops) {
      Evex e; e.mm = 5; e.pp = 0; e.W = false; e.opcode = o.op;
      e.reg = 0; e.vvvv = 1; e.rm = 2;
      add_evex_page_tests(tests, cat, o.name, e, GUEST_MEM_SIZE - 2, 1, 2);
      Evex scalar = e; scalar.pp = 2;
      add_evex_page_tests(tests, cat, o.scalar, scalar, GUEST_MEM_SIZE, 2, 1);
      add_evex_rr_tests(tests, cat, o.name, e, s, 0x6, 0xAAAA);
      add_evex_rm_tests(tests, cat, o.name, e, s, 0x2, mem, 0xAAAA);
      add_evex_bcast_tests(tests, cat, o.name, e, s, 0x2, half_bytes(4.0f));
    }
  }

  // MIN and MAX take the second operand for an unordered comparison
  // or equal zeros. Include a signaling NaN and both subnormal signs.
  for (bool daz : {false, true}) {
    ArchState s;
    s.mxcsr = 0x1F80 | (daz ? 0x40 : 0);
    u16 a[] = {0x3C00, 0x7E13, 0xFE05, 0x3C00, 0, 0x8000, 1, 0x8001};
    u16 b[] = {0xFFFF, 0x3C00, 0x7E02, 0x7C07, 0x8000, 0, 0, 0};
    memcpy(s.xmm[1].q, a, sizeof(a));
    memcpy(s.xmm[2].q, b, sizeof(b));
    Evex e; e.mm = 5; e.vvvv = 1; e.rm = 2;
    for (bool scalar : {false, true}) {
      e.pp = scalar ? 2 : 0;
      for (bool max : {false, true}) {
        e.opcode = max ? 0x5F : 0x5D;
        auto name = std::format("V{}{} special DAZ={}", max ? "MAX" : "MIN",
                                scalar ? "SH" : "PH", daz);
        tests.push_back({name, cat, e.encode_rr(), s, FL_ALL, 0x7, false});
      }
    }
  }

  // VSQRTPH: EVEX.NP.MAP5.W0 51 /r (unary), perfect squares.
  {
    ArchState s;
    s.rflags = 0x2;
    s.rdi = DATA_ADDR;
    gen_ph(s.xmm[1], [](int i) { float k = float(i % 16 + 1); return k * k; });
    sentinel(s.xmm[0]);
    Evex e; e.mm = 5; e.pp = 0; e.W = false; e.opcode = 0x51;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    add_evex_page_tests(tests, cat, "VSQRTPH", e, GUEST_MEM_SIZE - 2, 1, 2);
    add_evex_rr_tests(tests, cat, "VSQRTPH", e, s, 0x2, 0xAAAA);
    add_evex_rm_tests(tests, cat, "VSQRTPH", e, s, 0x0, zmm_bytes(s.xmm[1]), 0xAAAA);
  }
  // @@END

  // @@BLOCK scalar_arith
  // Scalar SH arithmetic: EVEX.LIG.F3.MAP5.W0.
  {
    Evex e; e.mm = 5; e.pp = 2; e.W = false; e.reg = 0; e.vvvv = 1; e.rm = 2;
    ArchState s = make_sh_state(3.0f, 8.0f);
    e.opcode = 0x58; add_scalar(tests, cat, "VADDSH", e, s, 0x6);
    e.opcode = 0x5C; add_scalar(tests, cat, "VSUBSH", e, s, 0x6);
    e.opcode = 0x59; add_scalar(tests, cat, "VMULSH", e, s, 0x6);
    e.opcode = 0x5E; add_scalar(tests, cat, "VDIVSH", e, s, 0x6);
    e.opcode = 0x5D; add_scalar(tests, cat, "VMINSH", e, s, 0x6);
    e.opcode = 0x5F; add_scalar(tests, cat, "VMAXSH", e, s, 0x6);
    ArchState sq = make_sh_state(0.0f, 25.0f);
    e.opcode = 0x51; add_scalar(tests, cat, "VSQRTSH", e, sq, 0x6);
    add_evex_page_tests(tests, cat, "VSQRTSH", e, GUEST_MEM_SIZE, 2, 1);
    ArchState neg = make_sh_state(-2.5f, 0.0f);
    e.opcode = 0x5E; add_scalar(tests, cat, "VDIVSH by zero", e, neg, 0x6);
  }
  // @@END

  // @@BLOCK comis
  // VCOMISH / VUCOMISH: EVEX.LIG.NP.MAP5.W0 2F / 2E, set ZF/PF/CF.
  {
    struct C { const char *name; float a, b; } cases[] = {
      {"lt", 3.0f, 7.0f}, {"gt", 7.0f, 3.0f}, {"eq", 5.0f, 5.0f},
      {"nan", NAN, 1.0f}, {"-0 vs +0", -0.0f, 0.0f},
    };
    for (auto &c : cases) {
      ArchState s;
      s.rflags = 0x2;
      s.rdi = DATA_ADDR;
      uint16_t h = h16(c.a); memcpy(&s.xmm[1].q[0], &h, 2);
      h = h16(c.b); memcpy(&s.xmm[2].q[0], &h, 2);
      Evex e; e.mm = 5; e.pp = 0; e.W = false; e.reg = 1; e.vvvv = 0; e.rm = 2; e.LL = 0;
      e.opcode = 0x2F;
      tests.push_back({std::string("VCOMISH ") + c.name, cat, e.encode_rr(), s, FL_ALL, 0, false});
      e.opcode = 0x2E;
      tests.push_back({std::string("VUCOMISH ") + c.name, cat, e.encode_rr(), s, FL_ALL, 0, false});
    }
  }
  // @@END

  // @@BLOCK vmovw
  // VMOVW: EVEX.128.66.MAP5.WIG 6E (load), 7E (store).
  {
    ArchState s;
    s.rflags = 0x2;
    s.rdi = DATA_ADDR;
    sentinel(s.xmm[0]);
    uint16_t h = h16(-1.25f);
    memcpy(&s.xmm[2].q[0], &h, 2);
    s.xmm[2].q[0] |= 0x5555666677770000ULL;
    std::vector<u8> mem = half_bytes(2.75f);
    for (int i = 2; i < 64; i++) mem[i] = u8(0x80 + i);

    Evex e; e.mm = 5; e.pp = 1; e.W = false; e.LL = 0;
    e.opcode = 0x6E; e.reg = 0; e.vvvv = 0; e.rm = 7;
    {
      TestCase tc = {"VMOVW xmm, [mem]", cat, e.encode_rm_mem(), s, FL_ALL, 0x7, false};
      tc.init_data = mem;
      tests.push_back(std::move(tc));
    }
    e.opcode = 0x7E; e.reg = 2;
    {
      TestCase tc = {"VMOVW [mem], xmm", cat, e.encode_mr_mem(), s, FL_ALL, 0x7, false};
      tc.init_data = std::vector<u8>(64, 0);
      tc.compare_data_len = 64;
      tests.push_back(std::move(tc));
    }
  }
  // @@END

  // @@BLOCK vmovsh
  // VMOVSH: EVEX.LIG.F3.MAP5.W0 10 (load / reg-reg), 11 (store), with the
  // writemask on the low element.
  {
    ArchState s;
    s.rflags = 0x2;
    s.rdi = DATA_ADDR;
    sentinel(s.xmm[0]);
    for (int i = 0; i < 8; i++) s.xmm[1].q[i] = 0x1111222233334444ULL + i;
    uint16_t h = h16(-1.25f);
    memcpy(&s.xmm[2].q[0], &h, 2);
    s.xmm[2].q[0] |= 0x5555666677770000ULL;
    std::vector<u8> mem = half_bytes(2.75f);
    for (int i = 2; i < 64; i++) mem[i] = u8(0x80 + i);

    Evex e; e.mm = 5; e.pp = 2; e.W = false; e.LL = 0;
    // VMOVSH xmm0, [rdi]: low half from memory, rest zero.
    e.opcode = 0x10; e.reg = 0; e.vvvv = 0; e.rm = 7;
    add_evex_page_tests(tests, cat, "VMOVSH", e, GUEST_MEM_SIZE, 2, 1);
    {
      TestCase tc = {"VMOVSH xmm, [mem]", cat, e.encode_rm_mem(), s, FL_ALL, 0x7, false};
      tc.init_data = mem;
      tests.push_back(std::move(tc));
      e.aaa = 1; e.z = true;
      TestCase tz = {"VMOVSH xmm, [mem] {k1}{z} mask=0", cat,
                     concat(set_kmask(0), e.encode_rm_mem()), s, FL_ALL, 0x7, false};
      tz.init_data = mem;
      tests.push_back(std::move(tz));
      e.aaa = 0; e.z = false;
    }
    // VMOVSH xmm0, xmm1, xmm2: dst = xmm1[127:16] : xmm2[15:0].
    e.opcode = 0x10; e.reg = 0; e.vvvv = 1; e.rm = 2;
    tests.push_back({"VMOVSH xmm, xmm, xmm", cat, e.encode_rr(), s, FL_ALL, 0x7, false});
    e.aaa = 1; e.z = false;
    tests.push_back({"VMOVSH xmm, xmm, xmm {k1} mask=0", cat,
                     concat(set_kmask(0), e.encode_rr()), s, FL_ALL, 0x7, false});
    e.aaa = 0;
    // VMOVSH [rdi], xmm2, and the masked store with k1[0] = 0 (no write).
    e.opcode = 0x11; e.reg = 2; e.vvvv = 0;
    {
      TestCase tc = {"VMOVSH [mem], xmm", cat, e.encode_mr_mem(), s, FL_ALL, 0x7, false};
      tc.init_data = std::vector<u8>(64, 0);
      tc.compare_data_len = 64;
      tests.push_back(std::move(tc));
      e.aaa = 1;
      TestCase tm = {"VMOVSH [mem], xmm {k1} mask=0", cat,
                     concat(set_kmask(0), e.encode_mr_mem()), s, FL_ALL, 0x7, false};
      tm.init_data = std::vector<u8>(64, 0x5A);
      tm.compare_data_len = 64;
      tests.push_back(std::move(tm));
      e.aaa = 0;
    }
  }
  // @@END

  // Both scalar conversions involving a double use MAP5 opcode 5A.
  {
    Evex e; e.mm = 5; e.opcode = 0x5A; e.vvvv = 1; e.pp = 2;
    add_evex_page_tests(tests, cat, "VCVTSH2SD", e, GUEST_MEM_SIZE, 2, 1);
    e.pp = 3; e.W = true;
    add_evex_page_tests(tests, cat, "VCVTSD2SH", e, GUEST_MEM_SIZE, 2, 1);
  }

  // @@BLOCK conv_pass
  // Conversions from FP16 to wider formats: VCVTPH2PSX (66.MAP6.W0 13),
  // VCVTPH2PD (NP.MAP5.W0 5A), VCVTPH2DQ (66.MAP5.W0 5B), VCVTTPH2DQ
  // (F3.MAP5.W0 5B).
  {
    static const float halves[] = {1.5f, -2.75f, 1000.0f, 0.1f, 65504.0f, -0.0f,
                                   0.00006f, 3.140625f, -7.0f, 0.333f, 12.0f, -1e-5f,
                                   255.0f, 256.5f, -100.25f, 2.0f};
    ArchState s;
    s.rflags = 0x2;
    s.rdi = DATA_ADDR;
    set_ph(s.xmm[1], halves, 16);
    sentinel(s.xmm[0]);
    struct Cv { const char *name; int mm; int pp; u8 op; } from_ph[] = {
      {"VCVTPH2PSX", 6, 1, 0x13}, {"VCVTPH2PD", 5, 0, 0x5A},
      {"VCVTPH2DQ", 5, 1, 0x5B}, {"VCVTTPH2DQ", 5, 2, 0x5B},
    };
    for (auto &c : from_ph) {
      Evex e; e.mm = c.mm; e.pp = c.pp; e.W = false; e.opcode = c.op;
      e.reg = 0; e.vvvv = 0; e.rm = 1;
      add_evex_page_tests(tests, cat, c.name, e, GUEST_MEM_SIZE - 2, 1, 2);
      add_evex_rr_tests(tests, cat, c.name, e, s, 0x2, 0xAAAA);
    }
  }
  // int16 -> FP16 (VCVTW2PH F3.MAP5.W0 7D), uint16 -> FP16 (VCVTUW2PH
  // F2.MAP5.W0 7D).
  {
    ArchState s;
    s.rflags = 0x2;
    s.rdi = DATA_ADDR;
    sentinel(s.xmm[0]);
    int16_t w[32];
    for (int i = 0; i < 32; i++) w[i] = int16_t((i * 977) % 4001 - 2000);
    memcpy(s.xmm[1].q, w, 64);
    Evex e; e.mm = 5; e.pp = 2; e.W = false; e.opcode = 0x7D;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    add_evex_page_tests(tests, cat, "VCVTW2PH", e, GUEST_MEM_SIZE - 2, 1, 2);
    add_evex_rr_tests(tests, cat, "VCVTW2PH", e, s, 0x2, 0xAAAA);
    e.pp = 3;
    add_evex_page_tests(tests, cat, "VCVTUW2PH", e, GUEST_MEM_SIZE - 2, 1, 2);
    add_evex_rr_tests(tests, cat, "VCVTUW2PH", e, s, 0x2, 0xAAAA);
  }
  // VCVTSS2SH NP.MAP5.W0 1D: dst = src1[127:16] : f16(src2 float).
  {
    ArchState s = make_sh_state(3.0f, -2.75f);
    float f = 100.9f;
    memcpy(&s.xmm[2].q[0], &f, 4);
    Evex e; e.mm = 5; e.pp = 0; e.W = false; e.opcode = 0x1D;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    add_evex_page_tests(tests, cat, "VCVTSS2SH", e, GUEST_MEM_SIZE, 2, 1);
    add_scalar(tests, cat, "VCVTSS2SH", e, s, 0x6);
  }
  // @@END

  // @@BLOCK conv_ph2w
  // FP16 -> int16 (VCVTPH2W 66.MAP5.W0 7D, VCVTTPH2W 66.MAP5.W0 7C) and
  // FP16 -> uint16 (VCVTPH2UW NP.MAP5.W0 7D, VCVTTPH2UW NP.MAP5.W0 7C).
  // The input set has 65504 (does not fit int16) and negative values (do
  // not fit uint16), which must give the integer indefinite values.
  {
    static const float halves[] = {1.5f, -2.75f, 1000.0f, 0.1f, 65504.0f, -0.0f,
                                   0.00006f, 3.140625f, -7.0f, 0.333f, 12.0f, -1e-5f,
                                   255.0f, 256.5f, -100.25f, 2.0f};
    ArchState s;
    s.rflags = 0x2;
    s.rdi = DATA_ADDR;
    set_ph(s.xmm[1], halves, 16);
    sentinel(s.xmm[0]);
    struct Cv { const char *name; int pp; u8 op; } to_int[] = {
      {"VCVTPH2W", 1, 0x7D}, {"VCVTTPH2W", 1, 0x7C},
      {"VCVTPH2UW", 0, 0x7D}, {"VCVTTPH2UW", 0, 0x7C},
    };
    for (auto &c : to_int) {
      Evex e; e.mm = 5; e.pp = c.pp; e.W = false; e.opcode = c.op;
      e.reg = 0; e.vvvv = 0; e.rm = 1;
      add_evex_page_tests(tests, cat, c.name, e, GUEST_MEM_SIZE - 2, 1, 2);
      add_evex_rr_tests(tests, cat, c.name, e, s, 0x2, 0xAAAA);
    }
    // Non-negative inputs for the unsigned conversions, so that no lane is
    // out of range.
    ArchState su = s;
    gen_ph(su.xmm[1], [](int i) { return float(i * 37 % 300) + 0.5f * float(i % 3); });
    {
      Evex e; e.mm = 5; e.pp = 0; e.W = false; e.reg = 0; e.vvvv = 0; e.rm = 1;
      e.opcode = 0x7D; add_evex_rr_tests(tests, cat, "VCVTPH2UW in range", e, su, 0x2, 0xAAAA);
      e.opcode = 0x7C; add_evex_rr_tests(tests, cat, "VCVTTPH2UW in range", e, su, 0x2, 0xAAAA);
    }
  }
  // @@END

  // @@BLOCK conv_narrow
  // Conversions to FP16 whose result is narrower than the source vector:
  // FP32 -> FP16 (VCVTPS2PHX 66.MAP5.W0 1D), FP64 -> FP16 (VCVTPD2PH
  // 66.MAP5.W1 5A), int32 -> FP16 (VCVTDQ2PH NP.MAP5.W0 5B).  The merging
  // variants check that the bits above the result are zeroed.
  {
    ArchState s;
    s.rflags = 0x2;
    s.rdi = DATA_ADDR;
    float f[16] = {1.5f, -2.7f, 3.0f, 100.9f, -0.5f, 255.1f, 0.0f, -1.0f,
                   70000.0f, 1e-8f, 0.1f, 65519.0f, 65520.0f, 3.14159f, -1e30f, 2.0f};
    memcpy(s.xmm[1].q, f, 64);
    sentinel(s.xmm[0]);
    Evex e; e.mm = 5; e.pp = 1; e.W = false; e.opcode = 0x1D;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    add_evex_page_tests(tests, cat, "VCVTPS2PHX", e, GUEST_MEM_SIZE - 4, 1, 2);
    add_evex_rr_tests(tests, cat, "VCVTPS2PHX", e, s, 0x2, 0xAAAA);
  }
  {
    ArchState s;
    s.rflags = 0x2;
    s.rdi = DATA_ADDR;
    double d[8] = {1.5, -2.7, 3.0, 100.9, -0.5, 255.1, 1e-9, 70000.0};
    memcpy(s.xmm[1].q, d, 64);
    sentinel(s.xmm[0]);
    Evex e; e.mm = 5; e.pp = 1; e.W = true; e.opcode = 0x5A;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    add_evex_page_tests(tests, cat, "VCVTPD2PH", e, GUEST_MEM_SIZE - 8, 1, 2);
    add_evex_rr_tests(tests, cat, "VCVTPD2PH", e, s, 0x2, 0xAAAA);
  }
  {
    ArchState s;
    s.rflags = 0x2;
    s.rdi = DATA_ADDR;
    int32_t d[16] = {0, 1, -1, 7, -1000, 2048, 2049, 65504, 70000, -70000, 100000, 12345, 3, -3, 4096, 4097};
    memcpy(s.xmm[1].q, d, 64);
    sentinel(s.xmm[0]);
    Evex e; e.mm = 5; e.pp = 0; e.W = false; e.opcode = 0x5B;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    add_evex_page_tests(tests, cat, "VCVTDQ2PH", e, GUEST_MEM_SIZE - 4, 1, 2);
    add_evex_rr_tests(tests, cat, "VCVTDQ2PH", e, s, 0x2, 0xAAAA);
    e.W = true;
    add_evex_page_tests(tests, cat, "VCVTQQ2PH", e, GUEST_MEM_SIZE - 8, 1, 2);
  }
  // @@END

  // @@BLOCK cvtsh2ss
  // VCVTSH2SS NP.MAP6.W0 13: dst = src1[127:32] : f32(src2 half), under
  // the writemask.
  {
    ArchState s = make_sh_state(3.0f, -2.75f);
    Evex e; e.mm = 6; e.pp = 0; e.W = false; e.opcode = 0x13;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    add_evex_page_tests(tests, cat, "VCVTSH2SS", e, GUEST_MEM_SIZE, 2, 1);
    add_scalar(tests, cat, "VCVTSH2SS", e, s, 0x6);
  }
  // @@END

  // @@BLOCK fma_packed
  // FMA, EVEX.66.MAP6.W0: dst is an input.  Small integers keep every
  // intermediate exact.
  {
    ArchState s;
    s.rflags = 0x2;
    s.rdi = DATA_ADDR;
    gen_ph(s.xmm[0], [](int i) { return float(i % 8 + 1) * ((i % 3 == 2) ? -1.0f : 1.0f); });
    gen_ph(s.xmm[1], [](int i) { return 0.5f * float(i % 16 + 1); });
    gen_ph(s.xmm[2], [](int i) { return float(i % 6 + 2); });
    std::vector<u8> mem = zmm_bytes(s.xmm[2]);
    struct Op { const char *name; u8 op; } ops[] = {
      {"VFMADD132PH", 0x98}, {"VFMADD213PH", 0xA8}, {"VFMADD231PH", 0xB8},
      {"VFMSUB213PH", 0xAA}, {"VFNMADD213PH", 0xAC}, {"VFNMSUB213PH", 0xAE},
      {"VFMADDSUB213PH", 0xA6}, {"VFMSUBADD213PH", 0xA7},
      {"VFMADDSUB132PH", 0x96}, {"VFMSUBADD231PH", 0xB7},
    };
    for (auto &o : ops) {
      Evex e; e.mm = 6; e.pp = 1; e.W = false; e.opcode = o.op;
      e.reg = 0; e.vvvv = 1; e.rm = 2;
      add_evex_page_tests(tests, cat, o.name, e, GUEST_MEM_SIZE - 2, 1, 2);
      add_evex_rr_tests(tests, cat, o.name, e, s, 0x7, 0xAAAA);
    }
    Evex e; e.mm = 6; e.pp = 1; e.W = false; e.opcode = 0xA8;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    add_evex_rm_tests(tests, cat, "VFMADD213PH", e, s, 0x3, mem, 0xAAAA);
    add_evex_bcast_tests(tests, cat, "VFMADD213PH", e, s, 0x3, half_bytes(3.0f));
  }
  // @@END

  // @@BLOCK fma_scalar
  // Scalar FMA: VFMADD213SH 66.MAP6.W0 A9, VFNMADD213SH AD, VFMSUB231SH BB.
  // DEST[127:16] must stay as it was (not src1's).
  {
    ArchState s = make_sh_state(3.0f, 8.0f);
    uint16_t h = h16(1.5f);
    memcpy(&s.xmm[0].q[0], &h, 2);
    Evex e; e.mm = 6; e.pp = 1; e.W = false; e.reg = 0; e.vvvv = 1; e.rm = 2;
    e.opcode = 0xA9; add_scalar(tests, cat, "VFMADD213SH", e, s, 0x7);
    add_evex_page_tests(tests, cat, "VFMADD213SH", e, GUEST_MEM_SIZE, 2, 1);
    e.opcode = 0xAD; add_scalar(tests, cat, "VFNMADD213SH", e, s, 0x7);
    add_evex_page_tests(tests, cat, "VFNMADD213SH", e, GUEST_MEM_SIZE, 2, 1);
    e.opcode = 0xBB; add_scalar(tests, cat, "VFMSUB231SH", e, s, 0x7);
    add_evex_page_tests(tests, cat, "VFMSUB231SH", e, GUEST_MEM_SIZE, 2, 1);
  }
  // @@END

  // MAP6 arithmetic reads one half per enabled result.
  {
    Evex e; e.mm = 6; e.pp = 1;
    auto check = [&](const char *ph, const char *sh, u8 opcode, int src1) {
      e.opcode = opcode; e.vvvv = src1;
      add_evex_page_tests(tests, cat, ph, e, GUEST_MEM_SIZE - 2, 1, 2);
      e.opcode = opcode + 1; e.vvvv = 1;
      add_evex_page_tests(tests, cat, sh, e, GUEST_MEM_SIZE, 2, 1);
    };
    check("VSCALEFPH", "VSCALEFSH", 0x2C, 1);
    check("VGETEXPPH", "VGETEXPSH", 0x42, 0);
    check("VRCPPH",    "VRCPSH",    0x4C, 0);
    check("VRSQRTPH",  "VRSQRTSH",  0x4E, 0);
  }

  // @@BLOCK getexp
  // VGETEXPPH EVEX.66.MAP6.W0 42 (unary).
  {
    ArchState s;
    s.rflags = 0x2;
    s.rdi = DATA_ADDR;
    static const float v1[] = {1.5f, 8.0f, 0.25f, 1000.0f, -2.0f, 0.001f, 3.0f, 65504.0f};
    set_ph(s.xmm[1], v1, 8);
    sentinel(s.xmm[0]);
    Evex e; e.mm = 6; e.pp = 1; e.W = false;
    e.opcode = 0x42; e.reg = 0; e.vvvv = 0; e.rm = 1;
    add_evex_rr_tests(tests, cat, "VGETEXPPH", e, s, 0x2, 0xAAAA);
  }
  // @@END

  // @@BLOCK scalef
  // VSCALEFPH EVEX.66.MAP6.W0 2C (binary): src1 * 2^floor(src2), with a
  // negative non-integer scale among the inputs.
  {
    ArchState s;
    s.rflags = 0x2;
    s.rdi = DATA_ADDR;
    static const float v1[] = {1.5f, 8.0f, 0.25f, 1000.0f, -2.0f, 0.001f, 3.0f, 65504.0f};
    static const float v2[] = {1.0f, 2.0f, -1.0f, 0.5f, 3.0f, -2.5f, 0.0f, 4.0f};
    set_ph(s.xmm[1], v1, 8);
    set_ph(s.xmm[2], v2, 8);
    sentinel(s.xmm[0]);
    Evex e; e.mm = 6; e.pp = 1; e.W = false;
    e.opcode = 0x2C; e.reg = 0; e.vvvv = 1; e.rm = 2;
    add_evex_rr_tests(tests, cat, "VSCALEFPH", e, s, 0x6, 0xAAAA);
  }
  // @@END

  // Map 3 (0F3A) FP16 forms with an immediate, EVEX.NP.MAP3.W0, share
  // these inputs (with NaN, zero, -0 and the largest finite value).
  static const float map3_v1[] = {1.5f, -2.5f, 2.25f, -0.75f, 100.7f, 0.0f, 7.0f, -7.0f,
                                  NAN, 0.001f, 65504.0f, -0.0f, 1.0f, 2.0f, 3.0f, 4.0f};
  static const float map3_v2[] = {1.5f, 2.5f, 2.0f, -0.75f, 100.0f, -0.0f, 8.0f, -7.0f,
                                  1.0f, NAN, 65504.0f, 0.0f, 1.0f, 2.0f, 3.0f, 4.0f};
  auto map3_state = []() {
    ArchState s;
    s.rflags = 0x2;
    s.rdi = DATA_ADDR;
    set_ph(s.xmm[1], map3_v1, 16);
    set_ph(s.xmm[2], map3_v2, 16);
    sentinel(s.xmm[0]);
    return s;
  };

  // The immediate is present even when no source element is read.
  {
    Evex e; e.mm = 3;
    auto check = [&](const char *name, u8 opcode, int vvvv, bool scalar, int imm) {
      e.opcode = opcode; e.vvvv = vvvv;
      if (scalar)
        add_evex_page_tests(tests, cat, name, e, GUEST_MEM_SIZE, 2, 1, imm);
      else
        add_evex_page_tests(tests, cat, name, e, GUEST_MEM_SIZE - 2, 1, 2, imm);
    };
    check("VRNDSCALEPH", 0x08, 0, false, 0);
    check("VRNDSCALESH", 0x0A, 1, true,  0);
    check("VGETMANTPH",  0x26, 0, false, 0);
    check("VGETMANTSH",  0x27, 1, true,  0);
    check("VREDUCEPH",   0x56, 0, false, 0);
    check("VREDUCESH",   0x57, 1, true,  0);
    check("VFPCLASSPH",  0x66, 0, false, 2);
    check("VFPCLASSSH",  0x67, 0, true,  2);
    check("VCMPPH",      0xC2, 1, false, 0);
    e.pp = 2;
    check("VCMPSH",      0xC2, 1, true,  0);
  }

  // @@BLOCK vcmpph
  // VCMPPH k1, xmm1, xmm2, imm (C2): predicates EQ_OQ 0, LT_OS 1, UNORD_Q 3,
  // NEQ_UQ 4, NLT_US 5, GT_OQ 0x1E; the NaN lanes exercise the ordered
  // and unordered variants.
  {
    ArchState s = map3_state();
    struct P { const char *name; u8 imm; } preds[] = {
      {"eq", 0x00}, {"lt", 0x01}, {"unord", 0x03}, {"neq", 0x04}, {"nlt", 0x05}, {"gt", 0x1E},
    };
    for (auto &p : preds) {
      Evex e; e.mm = 3; e.pp = 0; e.W = false; e.opcode = 0xC2;
      e.reg = 1; e.vvvv = 1; e.rm = 2;
      for (int ll = 0; ll <= 2; ll++) {
        e.LL = ll;
        tests.push_back({std::string("VCMPPH k1 ") + p.name + " " + vl_name[ll], cat,
                         e.encode_rr_imm(p.imm), s, FL_ALL, 0, false});
      }
    }
  }
  // @@END

  // @@BLOCK rndscale
  // VRNDSCALEPH (08) with the four rounding modes and a scale of 2^2.
  {
    ArchState s = map3_state();
    struct R { const char *name; u8 imm; } rnd[] = {
      {"nearest", 0x00}, {"down", 0x01}, {"up", 0x02}, {"trunc", 0x03}, {"nearest/4", 0x20},
    };
    for (auto &r : rnd) {
      Evex e; e.mm = 3; e.pp = 0; e.W = false; e.opcode = 0x08;
      e.reg = 0; e.vvvv = 0; e.rm = 1;
      for (int ll = 0; ll <= 2; ll++) {
        e.LL = ll;
        tests.push_back({std::string("VRNDSCALEPH ") + r.name + " " + vl_name[ll], cat,
                         e.encode_rr_imm(r.imm), s, FL_ALL, 0, false});
      }
    }
  }
  // @@END

  // @@BLOCK reduce
  // VREDUCEPH (56) imm 0 (fraction) and 0x10 (fraction at scale 2).
  {
    ArchState s = map3_state();
    for (u8 imm : {u8(0x00), u8(0x10)}) {
      Evex e; e.mm = 3; e.pp = 0; e.W = false; e.opcode = 0x56;
      e.reg = 0; e.vvvv = 0; e.rm = 1;
      for (int ll = 0; ll <= 2; ll++) {
        e.LL = ll;
        tests.push_back({std::string("VREDUCEPH imm=") + std::to_string(imm) + " " + vl_name[ll], cat,
                         e.encode_rr_imm(imm), s, FL_ALL, 0, false});
      }
    }
  }
  // @@END

  // @@BLOCK getmant
  // VGETMANTPH (26) imm 0 (interval [1,2)) and 1 ([1/2,2)); the inputs
  // include zero and NaN.
  {
    ArchState s = map3_state();
    for (u8 imm : {u8(0x00), u8(0x01)}) {
      Evex e; e.mm = 3; e.pp = 0; e.W = false; e.opcode = 0x26;
      e.reg = 0; e.vvvv = 0; e.rm = 1;
      for (int ll = 0; ll <= 2; ll++) {
        e.LL = ll;
        tests.push_back({std::string("VGETMANTPH imm=") + std::to_string(imm) + " " + vl_name[ll], cat,
                         e.encode_rr_imm(imm), s, FL_ALL, 0, false});
      }
    }
  }
  // @@END

  // @@BLOCK fpclass
  // VFPCLASSPH k1, xmm1, imm (66). 0x81 selects QNaN or SNaN.
  // 0x66 selects either zero, a denormal or a finite negative value.
  {
    ArchState s = map3_state();
    for (u8 imm : {u8(0x81), u8(0x66)}) {
      Evex e; e.mm = 3; e.pp = 0; e.W = false; e.opcode = 0x66;
      e.reg = 1; e.vvvv = 0; e.rm = 1;
      for (int ll = 0; ll <= 2; ll++) {
        e.LL = ll;
        tests.push_back({std::string("VFPCLASSPH imm=") + std::to_string(imm) + " " + vl_name[ll], cat,
                         e.encode_rr_imm(imm), s, FL_ALL, 0, false});
      }
      // VFPCLASSSH k1, xmm1, imm (67): the low element only, from a
      // register and from m16.
      Evex sh; sh.mm = 3; sh.pp = 0; sh.W = false; sh.opcode = 0x67; sh.LL = 0;
      sh.reg = 1; sh.vvvv = 0; sh.rm = 1;
      tests.push_back({std::string("VFPCLASSSH imm=") + std::to_string(imm), cat,
                       sh.encode_rr_imm(imm), with_vector_inputs(s, 0x2), FL_ALL, 0, false});
      sh.rm = 7;
      TestCase tm = {std::string("VFPCLASSSH imm=") + std::to_string(imm) + " [m16]", cat,
                     sh.encode_rm_mem_imm(imm), with_vector_inputs(s, 0), FL_ALL, 0, false};
      tm.init_data = half_bytes(0.0f);
      tests.push_back(std::move(tm));
    }
  }
  // @@END

  // @@BLOCK complex_packed
  // Complex FP16: VFMADDCPH F3.MAP6.W0 56, VFCMADDCPH F2.MAP6.W0 56 (packed).
  // dst is an input.
  {
    ArchState s;
    s.rflags = 0x2;
    s.rdi = DATA_ADDR;
    gen_ph(s.xmm[0], [](int i) { return 0.5f * float(i % 4); });
    gen_ph(s.xmm[1], [](int i) { return float(i % 8 + 1); });
    gen_ph(s.xmm[2], [](int i) { return float((i * 3) % 5) - 2.0f; });
    Evex e; e.mm = 6; e.W = false; e.opcode = 0x56;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    e.pp = 2; add_evex_rr_tests(tests, cat, "VFMADDCPH", e, s, 0x7, 0xAAAA);
    add_evex_page_tests(tests, cat, "VFMADDCPH", e, GUEST_MEM_SIZE - 4, 1, 2);
    e.pp = 3; add_evex_rr_tests(tests, cat, "VFCMADDCPH", e, s, 0x7, 0xAAAA);
    add_evex_page_tests(tests, cat, "VFCMADDCPH", e, GUEST_MEM_SIZE - 4, 1, 2);
  }
  // @@END

  // @@BLOCK complex_scalar
  // Scalar complex FP16: VFMADDCSH F3.MAP6.W0 57, VFCMADDCSH F2.MAP6.W0 57.
  // The 32-bit pair is under the writemask.
  {
    ArchState s;
    s.rflags = 0x2;
    s.rdi = DATA_ADDR;
    gen_ph(s.xmm[0], [](int i) { return 0.5f * float(i % 4); });
    gen_ph(s.xmm[1], [](int i) { return float(i % 8 + 1); });
    gen_ph(s.xmm[2], [](int i) { return float((i * 3) % 5) - 2.0f; });
    s.xmm[1].q[1] = 0xBBBBBBBBCCCCCCCCULL;
    Evex e; e.mm = 6; e.W = false; e.opcode = 0x57;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    e.pp = 2; add_scalar(tests, cat, "VFMADDCSH", e, s, 0x7);
    add_evex_page_tests(tests, cat, "VFMADDCSH", e, GUEST_MEM_SIZE, 2, 1);
    e.pp = 3; add_scalar(tests, cat, "VFCMADDCSH", e, s, 0x7);
    add_evex_page_tests(tests, cat, "VFCMADDCSH", e, GUEST_MEM_SIZE, 2, 1);
  }
  // @@END

  // @@BLOCK cvt_gpr_to_sh
  // Integer GPR to scalar FP16: VCVTSI2SH F3.MAP5 2A (signed) and VCVTUSI2SH
  // F3.MAP5 7B (unsigned); W0 reads a 32-bit source, W1 a 64-bit one, from
  // EBX/RBX or [rdi].  DEST[127:16] comes from src1.  Integers below 2^24
  // are exact in the model's float intermediate, so it rounds once; larger
  // ones overflow binary16 to infinity either way.  2051 lies halfway
  // between 2050 and 2052, so {rd-sae}, {ru-sae} and {rz-sae} on the
  // register form distinguish the embedded rounding control from MXCSR.
  {
    struct In { const char *name; u64 v; bool is_signed; } ins[] = {
      {"100", 100, true}, {"-7", u64(-7), true}, {"2051", 2051, true},
      {"65519", 65519, true}, {"65520", 65520, true}, {"-70000", u64(-70000), true},
      {"0", 0, true}, {"-2^40", u64(-(1LL << 40)), true},
      {"100", 100, false}, {"4294967295", 0xFFFFFFFFULL, false}, {"65504", 65504, false},
      {"3000000000", 3000000000ULL, false}, {"2^40", 1ULL << 40, false}, {"7", 7, false},
    };
    for (auto &in : ins) {
      for (bool w : {false, true}) {
        ArchState s = with_vector_inputs(make_sh_state(3.0f, 0.0f), 0x2);
        // A 32-bit source reads EBX only; its upper half follows the background.
        s.rbx = w ? in.v : (initial_register_fill & ~0xFFFFFFFFULL) | (in.v & 0xFFFFFFFF);
        Evex e; e.mm = 5; e.pp = 2; e.W = w; e.LL = 0;
        e.opcode = in.is_signed ? 0x2A : 0x7B;
        e.reg = 0; e.vvvv = 1; e.rm = 3;  // rbx
        std::string mn = in.is_signed ? "VCVTSI2SH" : "VCVTUSI2SH";
        std::string src = w ? " rbx=" : " ebx=";
        tests.push_back({mn + src + in.name, cat, e.encode_rr(),
                         with_gpr_inputs(s, {&ArchState::rbx}), FL_ALL, 0x3, false});
        // Memory source: the same integer at [rdi].
        ArchState m = with_gpr_inputs(s, {&ArchState::rdi});
        std::vector<u8> mem(64, 0xEE);
        memcpy(mem.data(), &in.v, w ? 8 : 4);
        TestCase tc = {mn + (w ? " [m64]=" : " [m32]=") + in.name, cat, e.encode_rm_mem(), m, FL_ALL, 0x3, false};
        tc.init_data = mem;
        tests.push_back(std::move(tc));
      }
    }
    struct Rc { const char *name; int ll; u64 v; } rcs[] = {
      {"{rn-sae}", 0, 2051}, {"{rd-sae}", 1, 2051}, {"{ru-sae}", 2, 2051}, {"{rz-sae}", 3, u64(-2051)},
    };
    for (auto &rc : rcs) {
      ArchState s = with_vector_inputs(make_sh_state(3.0f, 0.0f), 0x2);
      s.rbx = (initial_register_fill & ~0xFFFFFFFFULL) | (rc.v & 0xFFFFFFFF);
      Evex e; e.mm = 5; e.pp = 2; e.W = false; e.b = true; e.LL = rc.ll;
      e.reg = 0; e.vvvv = 1; e.rm = 3;
      s = with_gpr_inputs(s, {&ArchState::rbx});
      e.opcode = 0x2A;
      tests.push_back({std::string("VCVTSI2SH ") + rc.name + " ebx=" + std::to_string(int64_t(int32_t(rc.v))),
                       cat, e.encode_rr(), s, FL_ALL, 0x3, false});
      e.opcode = 0x7B;
      tests.push_back({std::string("VCVTUSI2SH ") + rc.name + " ebx=" + std::to_string(uint32_t(rc.v)),
                       cat, e.encode_rr(), s, FL_ALL, 0x3, false});
    }
  }
  // @@END

  // @@BLOCK cvt_sh_to_gpr
  // Scalar FP16 to integer GPR, F3.MAP5: VCVTSH2SI 2D and VCVTTSH2SI 2C
  // (signed), VCVTSH2USI 79 and VCVTTSH2USI 78 (unsigned); W0 writes a
  // zero-extended 32-bit result, W1 a 64-bit one.  Out-of-range values and
  // NaN give the integer indefinite.  2.5 and 3.5 are ties for the rounding
  // forms; {rd-sae} and {ru-sae} on 2.75 check the embedded rounding
  // control.
  {
    struct In { const char *name; float v; } ins[] = {
      {"2.75", 2.75f}, {"-2.5", -2.5f}, {"3.5", 3.5f}, {"0.5", 0.5f}, {"-0.0", -0.0f},
      {"65504", 65504.0f}, {"-7", -7.0f}, {"nan", NAN}, {"-inf", -INFINITY}, {"0.001", 0.001f},
    };
    struct Op { const char *name; u8 op; } ops[] = {
      {"VCVTSH2SI", 0x2D}, {"VCVTTSH2SI", 0x2C}, {"VCVTSH2USI", 0x79}, {"VCVTTSH2USI", 0x78},
    };
    for (auto &o : ops) {
      for (auto &in : ins) {
        for (bool w : {false, true}) {
          ArchState s;
          s.rflags = 0x2;
          s.rdi = DATA_ADDR;
          s.xmm[1].q[0] = 0xAAAAAAAAAAAA0000ULL;
          uint16_t h = h16(in.v); memcpy(&s.xmm[1].q[0], &h, 2);
          s.xmm[1].q[1] = 0xBBBBBBBBCCCCCCCCULL;
          Evex e; e.mm = 5; e.pp = 2; e.W = w; e.LL = 0; e.opcode = o.op;
          e.reg = 3; e.vvvv = 0; e.rm = 1;  // rbx <- xmm1
          std::string dst = w ? " rbx, " : " ebx, ";
          tests.push_back({std::string(o.name) + dst + in.name, cat, e.encode_rr(),
                           with_gpr_inputs(s, {}), FL_ALL, 0, false});
        }
      }
      // Memory source [rdi] (m16), 32-bit destination.
      ArchState m;
      m.rflags = 0x2;
      m.rdi = DATA_ADDR;
      Evex e; e.mm = 5; e.pp = 2; e.W = false; e.LL = 0; e.opcode = o.op;
      e.reg = 3; e.vvvv = 0; e.rm = 7;
      TestCase tc = {std::string(o.name) + " ebx, [m16]=2.75", cat, e.encode_rm_mem(), m, FL_ALL, 0, false};
      tc.init_data = half_bytes(2.75f);
      tests.push_back(std::move(tc));
      // EVEX.R'̄ = 0, which would name a GPR above R15: #UD in 64-bit mode
      // (SDM Vol.2A Table 2-41, "ModRM.reg encodes k-reg or GPR | If 0").
      e.reg = 16 | 3; e.rm = 1;
      TestCase ud = {std::string(o.name) + " ebx, xmm1 EVEX.R'̄=0 #UD", cat, e.encode_rr(), m, FL_ALL, 0, false};
      ud.expect_fault = true; ud.expected_vector = 6;
      tests.push_back(std::move(ud));
    }
    struct Rc { const char *name; int ll; } rcs[] = {
      {"{rn-sae}", 0}, {"{rd-sae}", 1}, {"{ru-sae}", 2}, {"{rz-sae}", 3},
    };
    for (auto &rc : rcs) {
      for (float v : {2.75f, -2.75f}) {
        ArchState s;
        s.rflags = 0x2;
        s.rdi = DATA_ADDR;
        uint16_t h = h16(v); memcpy(&s.xmm[1].q[0], &h, 2);
        Evex e; e.mm = 5; e.pp = 2; e.W = false; e.b = true; e.LL = rc.ll;
        e.reg = 3; e.vvvv = 0; e.rm = 1;
        e.opcode = 0x2D;
        tests.push_back({std::string("VCVTSH2SI ") + rc.name + " ebx, " + std::to_string(v), cat,
                         e.encode_rr(), with_gpr_inputs(s, {}), FL_ALL, 0, false});
        if (v > 0) {
          e.opcode = 0x79;
          tests.push_back({std::string("VCVTSH2USI ") + rc.name + " ebx, " + std::to_string(v), cat,
                           e.encode_rr(), with_gpr_inputs(s, {}), FL_ALL, 0, false});
        }
      }
    }
  }
  // @@END

  // @@BLOCK cvt_ph_unsigned_quad
  // Packed FP16 to 32/64-bit integers, MAP5: VCVTTPH2UDQ NP 78, VCVTPH2UDQ
  // NP 79, VCVTTPH2UQQ 66 78, VCVTPH2UQQ 66 79, VCVTTPH2QQ 66 7A, VCVTPH2QQ
  // 66 7B.  The source is half (dword results) or a quarter (qword results)
  // of the destination width.  The inputs hold a negative value and a NaN
  // in the low lanes so every vector length sees an indefinite result, and
  // ties (2.5, 3.5) for the rounding forms.
  {
    static const float halves[] = {2.75f, -7.0f, NAN, 3.5f, 1000.0f, 2.5f, 65504.0f, -0.0f,
                                   0.5f, 255.0f, 256.5f, 0.001f, 12.0f, 100.25f, 4096.0f, 7.0f};
    ArchState s;
    s.rflags = 0x2;
    s.rdi = DATA_ADDR;
    set_ph(s.xmm[1], halves, 16);
    sentinel(s.xmm[0]);
    struct Cv { const char *name; int pp; u8 op; bool er; } to_int[] = {
      {"VCVTTPH2UDQ", 0, 0x78, false}, {"VCVTPH2UDQ", 0, 0x79, true},
      {"VCVTTPH2UQQ", 1, 0x78, false}, {"VCVTPH2UQQ", 1, 0x79, true},
      {"VCVTTPH2QQ", 1, 0x7A, false}, {"VCVTPH2QQ", 1, 0x7B, true},
    };
    for (auto &c : to_int) {
      Evex e; e.mm = 5; e.pp = c.pp; e.W = false; e.opcode = c.op;
      e.reg = 0; e.vvvv = 0; e.rm = 1;
      add_evex_page_tests(tests, cat, c.name, e, GUEST_MEM_SIZE - 2, 1, 2);
      add_evex_rr_tests(tests, cat, c.name, e, s, 0x2, 0xAAAA);
      add_evex_rm_tests(tests, cat, c.name, e, s, 0x0, zmm_bytes(s.xmm[1]));
      if (c.er) {
        // {rd-sae} and {ru-sae}: EVEX.b with a register source selects the
        // rounding and the 512-bit length.
        e.b = true;
        e.LL = 1;
        tests.push_back({std::string(c.name) + " zmm {rd-sae}", cat, e.encode_rr(),
                         with_vector_inputs(s, 0x2), FL_ALL, 0, false});
        e.LL = 2;
        tests.push_back({std::string(c.name) + " zmm {ru-sae}", cat, e.encode_rr(),
                         with_vector_inputs(s, 0x2), FL_ALL, 0, false});
      }
    }
  }
  // Unsigned 32/64-bit integers to packed FP16: VCVTUDQ2PH F2.MAP5.W0 7A
  // and VCVTUQQ2PH F2.MAP5.W1 7A.  The result is half or a quarter of the
  // source width; the merging variants check the zeroed upper bits.  2049
  // and 4097 are ties in binary16; values above 65520 overflow.
  {
    ArchState s;
    s.rflags = 0x2;
    s.rdi = DATA_ADDR;
    uint32_t d[16] = {0, 1, 7, 1000, 2048, 2049, 65504, 65520, 70000, 0xFFFFFFFFu,
                      12345, 3, 4096, 4097, 100000, 2};
    memcpy(s.xmm[1].q, d, 64);
    sentinel(s.xmm[0]);
    Evex e; e.mm = 5; e.pp = 3; e.W = false; e.opcode = 0x7A;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    add_evex_page_tests(tests, cat, "VCVTUDQ2PH", e, GUEST_MEM_SIZE - 4, 1, 2);
    add_evex_rr_tests(tests, cat, "VCVTUDQ2PH", e, s, 0x2, 0xAAAA);
    add_evex_rm_tests(tests, cat, "VCVTUDQ2PH", e, s, 0x0, zmm_bytes(s.xmm[1]));
    e.b = true; e.LL = 1;
    tests.push_back({"VCVTUDQ2PH zmm {rd-sae}", cat, e.encode_rr(), with_vector_inputs(s, 0x2), FL_ALL, 0, false});
    e.LL = 2;
    tests.push_back({"VCVTUDQ2PH zmm {ru-sae}", cat, e.encode_rr(), with_vector_inputs(s, 0x2), FL_ALL, 0, false});
  }
  {
    ArchState s;
    s.rflags = 0x2;
    s.rdi = DATA_ADDR;
    uint64_t q[8] = {0, 1, 7, 65504, 1ULL << 40, ~0ULL, 2049, 3};
    memcpy(s.xmm[1].q, q, 64);
    sentinel(s.xmm[0]);
    Evex e; e.mm = 5; e.pp = 3; e.W = true; e.opcode = 0x7A;
    e.reg = 0; e.vvvv = 0; e.rm = 1;
    add_evex_page_tests(tests, cat, "VCVTUQQ2PH", e, GUEST_MEM_SIZE - 8, 1, 2);
    add_evex_rr_tests(tests, cat, "VCVTUQQ2PH", e, s, 0x2, 0xAAAA);
    add_evex_rm_tests(tests, cat, "VCVTUQQ2PH", e, s, 0x0, zmm_bytes(s.xmm[1]));
    e.b = true; e.LL = 1;
    tests.push_back({"VCVTUQQ2PH zmm {rd-sae}", cat, e.encode_rr(), with_vector_inputs(s, 0x2), FL_ALL, 0, false});
  }
  // @@END

  // @@BLOCK fma_packed_rest
  // The remaining packed FMA forms, EVEX.66.MAP6.W0: VFMSUB132PH 9A,
  // VFMSUB231PH BA, VFNMADD132PH 9C, VFNMADD231PH BC, VFNMSUB132PH 9E,
  // VFNMSUB231PH BE, VFMSUBADD132PH 97, VFMADDSUB231PH B6.  Same inputs as
  // the first FMA block: small integers and halves, every intermediate
  // exact.
  {
    ArchState s;
    s.rflags = 0x2;
    s.rdi = DATA_ADDR;
    gen_ph(s.xmm[0], [](int i) { return float(i % 8 + 1) * ((i % 3 == 2) ? -1.0f : 1.0f); });
    gen_ph(s.xmm[1], [](int i) { return 0.5f * float(i % 16 + 1); });
    gen_ph(s.xmm[2], [](int i) { return float(i % 6 + 2); });
    std::vector<u8> mem = zmm_bytes(s.xmm[2]);
    struct Op { const char *name; u8 op; } ops[] = {
      {"VFMSUB132PH", 0x9A}, {"VFMSUB231PH", 0xBA},
      {"VFNMADD132PH", 0x9C}, {"VFNMADD231PH", 0xBC},
      {"VFNMSUB132PH", 0x9E}, {"VFNMSUB231PH", 0xBE},
      {"VFMSUBADD132PH", 0x97}, {"VFMADDSUB231PH", 0xB6},
    };
    for (auto &o : ops) {
      Evex e; e.mm = 6; e.pp = 1; e.W = false; e.opcode = o.op;
      e.reg = 0; e.vvvv = 1; e.rm = 2;
      add_evex_page_tests(tests, cat, o.name, e, GUEST_MEM_SIZE - 2, 1, 2);
      add_evex_rr_tests(tests, cat, o.name, e, s, 0x7, 0xAAAA);
      add_evex_rm_tests(tests, cat, o.name, e, s, 0x3, mem);
    }
  }
  // @@END

  // @@BLOCK fma_scalar_rest
  // The remaining scalar FMA forms, EVEX.LIG.66.MAP6.W0: VFMADD132SH 99,
  // VFMSUB132SH 9B, VFNMADD132SH 9D, VFNMSUB132SH 9F, VFMSUB213SH AB,
  // VFNMSUB213SH AF, VFMADD231SH B9, VFNMADD231SH BD, VFNMSUB231SH BF.
  // dst = 1.5 under its sentinel, src1 = 3.0, src2 = 8.0; DEST[127:16]
  // must stay as it was.
  {
    ArchState s = make_sh_state(3.0f, 8.0f);
    uint16_t h = h16(1.5f);
    memcpy(&s.xmm[0].q[0], &h, 2);
    struct Op { const char *name; u8 op; } ops[] = {
      {"VFMADD132SH", 0x99}, {"VFMSUB132SH", 0x9B}, {"VFNMADD132SH", 0x9D},
      {"VFNMSUB132SH", 0x9F}, {"VFMSUB213SH", 0xAB}, {"VFNMSUB213SH", 0xAF},
      {"VFMADD231SH", 0xB9}, {"VFNMADD231SH", 0xBD}, {"VFNMSUB231SH", 0xBF},
    };
    for (auto &o : ops) {
      Evex e; e.mm = 6; e.pp = 1; e.W = false; e.reg = 0; e.vvvv = 1; e.rm = 2;
      e.opcode = o.op;
      add_evex_page_tests(tests, cat, o.name, e, GUEST_MEM_SIZE, 2, 1);
      add_scalar(tests, cat, o.name, e, s, 0x7);
    }
    // Memory source for one 132 form and one 231 form (m16 at [rdi]).
    ArchState m = with_vector_inputs(s, 0x3);
    for (auto &o : {Op{"VFMADD132SH", 0x99}, Op{"VFNMSUB231SH", 0xBF}}) {
      Evex e; e.mm = 6; e.pp = 1; e.W = false; e.LL = 0; e.reg = 0; e.vvvv = 1; e.rm = 7;
      e.opcode = o.op;
      TestCase tc = {std::string(o.name) + " xmm, xmm, [m16]", cat, e.encode_rm_mem(), m, FL_ALL, 0x7, false};
      tc.init_data = half_bytes(8.0f);
      tests.push_back(std::move(tc));
    }
  }
  // @@END

  // @@BLOCK scalef_getexp_sh
  // VSCALEFSH 66.MAP6.W0 2D: src1 * 2^floor(src2), with a negative
  // non-integer scale; VGETEXPSH 66.MAP6.W0 43: floor(log2 |src2|), with
  // zero (-inf) and a denormal-range input.  DEST[127:16] comes from src1.
  {
    Evex e; e.mm = 6; e.pp = 1; e.W = false; e.reg = 0; e.vvvv = 1; e.rm = 2;
    e.opcode = 0x2D;
    add_scalar(tests, cat, "VSCALEFSH 3*2^2", e, make_sh_state(3.0f, 2.0f), 0x6);
    add_scalar(tests, cat, "VSCALEFSH 3*2^floor(-2.5)", e, make_sh_state(3.0f, -2.5f), 0x6);
    add_scalar(tests, cat, "VSCALEFSH 65504*2^1", e, make_sh_state(65504.0f, 1.0f), 0x6);
    e.opcode = 0x43;
    add_scalar(tests, cat, "VGETEXPSH 8", e, make_sh_state(3.0f, 8.0f), 0x6);
    add_scalar(tests, cat, "VGETEXPSH 0.001", e, make_sh_state(3.0f, 0.001f), 0x6);
    add_scalar(tests, cat, "VGETEXPSH 0", e, make_sh_state(3.0f, 0.0f), 0x6);
    add_scalar(tests, cat, "VGETEXPSH -1.5", e, make_sh_state(3.0f, -1.5f), 0x6);
    add_scalar(tests, cat, "VGETEXPSH 6e-5 (denormal)", e, make_sh_state(3.0f, 0.00003f), 0x6);
  }
  // @@END

  // @@BLOCK rcp_rsqrt
  // VRCPPH 66.MAP6.W0 4C, VRSQRTPH 4E (packed) and VRCPSH 4D, VRSQRTSH 4F
  // (scalar; DEST[127:16] from src1).  The SDM bounds the relative error
  // by 2^-11 + 2^-14, so computed elements are compared under that
  // tolerance; elements that are exact by definition (zero, infinity) or
  // copied must match exactly.  The reciprocal inputs include negative
  // values; the reciprocal square root inputs are positive.
  {
    static const float rcp_in[] = {1.0f, 3.0f, -0.75f, 1000.0f, 0.125f, -7.0f, 65504.0f, 0.001f,
                                   2.0f, -1.5f, 100.0f, 0.3f, 12.0f, -256.0f, 5.0f, 9.0f};
    static const float rsq_in[] = {1.0f, 3.0f, 0.75f, 1000.0f, 0.125f, 7.0f, 65504.0f, 0.001f,
                                   4.0f, 1.5f, 100.0f, 0.3f, 12.0f, 256.0f, 5.0f, 9.0f};
    const double tol = 6.2e-4;  // 2^-11 + 2^-14 = 5.5e-4, with slack
    struct Op { const char *name; u8 op; const float *in; } ops[] = {
      {"VRCPPH", 0x4C, rcp_in}, {"VRSQRTPH", 0x4E, rsq_in},
    };
    for (auto &o : ops) {
      ArchState s;
      s.rflags = 0x2;
      s.rdi = DATA_ADDR;
      set_ph(s.xmm[1], o.in, 16);
      sentinel(s.xmm[0]);
      s = with_vector_inputs(s, 0x2);
      for (int ll = 0; ll <= 2; ll++) {
        Evex e; e.mm = 6; e.pp = 1; e.W = false; e.opcode = o.op; e.LL = ll;
        e.reg = 0; e.vvvv = 0; e.rm = 1;
        TestCase tc = {std::string(o.name) + " " + vl_name[ll], cat, e.encode_rr(), s, FL_ALL, 0, false};
        tc.approx_rel_tol = tol;
        tc.approx_elem_bits = 16;
        tc.approx_result_bits = 128 << ll;
        tc.approx_reg = 0;
        tests.push_back(std::move(tc));
        e.rm = 7;
        TestCase tm = {std::string(o.name) + " " + vl_name[ll] + " [mem]", cat, e.encode_rm_mem(),
                       with_vector_inputs(s, 0), FL_ALL, 0, false};
        tm.init_data = zmm_bytes(s.xmm[1]);
        tm.approx_rel_tol = tol;
        tm.approx_elem_bits = 16;
        tm.approx_result_bits = 128 << ll;
        tm.approx_reg = 0;
        tests.push_back(std::move(tm));
      }
    }
    // Half-precision reciprocals ignore DAZ and FTZ. Check exact signed
    // powers of two, overflow and invalid inputs with exceptions unmasked.
    {
      ArchState s;
      s.mxcsr = 0x8048;
      Evex e{.mm = 6, .pp = 1, .rm = 1};
      auto check = [&](const char *name, u8 opcode) {
        e.opcode = opcode;
        tests.push_back({name, cat, e.encode_rr(), s});
      };
      s.xmm[1] = xmm_from_u64(0xF800780082000200, 0x8000000081000100);
      check("VRCPPH subnormals", 0x4C);
      check("VRCPSH subnormal", 0x4D);
      s.xmm[1] = xmm_from_u64(0x8001000181000100, 0x80000000FC007C00);
      check("VRSQRTPH subnormals", 0x4E);
      check("VRSQRTSH subnormal", 0x4F);
    }
    // Exact cases: reciprocal of zero and infinity, reciprocal square root
    // of zero and of a negative (QNaN indefinite).
    {
      static const float specials[] = {0.0f, -0.0f, INFINITY, -INFINITY, 0.0f, -0.0f, INFINITY, -4.0f};
      ArchState s;
      s.rflags = 0x2;
      s.rdi = DATA_ADDR;
      set_ph(s.xmm[1], specials, 8);
      sentinel(s.xmm[0]);
      s = with_vector_inputs(s, 0x2);
      Evex e; e.mm = 6; e.pp = 1; e.W = false; e.LL = 0; e.reg = 0; e.vvvv = 0; e.rm = 1;
      e.opcode = 0x4C;
      tests.push_back({"VRCPPH xmm specials", cat, e.encode_rr(), s, FL_ALL, 0, false});
      e.opcode = 0x4E;
      tests.push_back({"VRSQRTPH xmm specials", cat, e.encode_rr(), s, FL_ALL, 0, false});
    }
    struct Sc { const char *name; u8 op; float v; } scalars[] = {
      {"VRCPSH 3", 0x4D, 3.0f}, {"VRCPSH -0.75", 0x4D, -0.75f}, {"VRCPSH 1000", 0x4D, 1000.0f},
      {"VRSQRTSH 3", 0x4F, 3.0f}, {"VRSQRTSH 0.125", 0x4F, 0.125f}, {"VRSQRTSH 1000", 0x4F, 1000.0f},
    };
    for (auto &sc : scalars) {
      ArchState s = with_vector_inputs(make_sh_state(3.0f, sc.v), 0x6);
      Evex e; e.mm = 6; e.pp = 1; e.W = false; e.LL = 0; e.opcode = sc.op;
      e.reg = 0; e.vvvv = 1; e.rm = 2;
      TestCase tc = {sc.name, cat, e.encode_rr(), s, FL_ALL, 0, false};
      tc.approx_rel_tol = tol;
      tc.approx_elem_bits = 16;
      tc.approx_result_bits = 16;
      tc.approx_reg = 0;
      tests.push_back(std::move(tc));
    }
    // Exact scalar cases: reciprocal of +0 (+inf) and of infinity (+0).
    {
      Evex e; e.mm = 6; e.pp = 1; e.W = false; e.LL = 0; e.opcode = 0x4D;
      e.reg = 0; e.vvvv = 1; e.rm = 2;
      tests.push_back({"VRCPSH 0", cat, e.encode_rr(), with_vector_inputs(make_sh_state(3.0f, 0.0f), 0x6), FL_ALL, 0, false});
      tests.push_back({"VRCPSH inf", cat, e.encode_rr(), with_vector_inputs(make_sh_state(3.0f, INFINITY), 0x6), FL_ALL, 0, false});
      e.opcode = 0x4F;
      tests.push_back({"VRSQRTSH -4", cat, e.encode_rr(), with_vector_inputs(make_sh_state(3.0f, -4.0f), 0x6), FL_ALL, 0, false});
    }
  }
  // @@END

  // @@BLOCK complex_mul
  // Complex FP16 multiply: VFMULCPH F3.MAP6.W0 D6, VFCMULCPH F2.MAP6.W0 D6
  // (packed; dst is not an input) and VFMULCSH F3 D7, VFCMULCSH F2 D7
  // (scalar; the 32-bit pair under the writemask, DEST[127:32] from
  // src1).  Small integer parts keep every product and sum exact.
  {
    ArchState s;
    s.rflags = 0x2;
    s.rdi = DATA_ADDR;
    gen_ph(s.xmm[1], [](int i) { return float(i % 8 + 1) * ((i % 5 == 3) ? -1.0f : 1.0f); });
    gen_ph(s.xmm[2], [](int i) { return float((i * 3) % 5) - 2.0f; });
    sentinel(s.xmm[0]);
    std::vector<u8> mem = zmm_bytes(s.xmm[2]);
    Evex e; e.mm = 6; e.W = false; e.opcode = 0xD6;
    e.reg = 0; e.vvvv = 1; e.rm = 2;
    e.pp = 2;
    add_evex_rr_tests(tests, cat, "VFMULCPH", e, s, 0x6, 0xAAAA);
    add_evex_page_tests(tests, cat, "VFMULCPH", e, GUEST_MEM_SIZE - 4, 1, 2);
    add_evex_rm_tests(tests, cat, "VFMULCPH", e, s, 0x2, mem);
    e.pp = 3;
    add_evex_rr_tests(tests, cat, "VFCMULCPH", e, s, 0x6, 0xAAAA);
    add_evex_page_tests(tests, cat, "VFCMULCPH", e, GUEST_MEM_SIZE - 4, 1, 2);
    add_evex_rm_tests(tests, cat, "VFCMULCPH", e, s, 0x2, mem);
    e.opcode = 0xD7;
    ArchState sc = s;
    sc.xmm[1].q[1] = 0xBBBBBBBBCCCCCCCCULL;
    e.pp = 2; add_scalar(tests, cat, "VFMULCSH", e, sc, 0x6);
    add_evex_page_tests(tests, cat, "VFMULCSH", e, GUEST_MEM_SIZE, 2, 1);
    e.pp = 3; add_scalar(tests, cat, "VFCMULCSH", e, sc, 0x6);
    add_evex_page_tests(tests, cat, "VFCMULCSH", e, GUEST_MEM_SIZE, 2, 1);
  }
  // @@END
}
