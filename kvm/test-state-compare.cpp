#include "kvm-harness.h"
#include <limits>

static void expect(bool result, const char *name) {
  if (!result) {
    fprintf(stderr, "State comparison regression failed: %s\n", name);
    exit(1);
  }
}

int main() {
  expect(TestCase{}.flags_mask == FL_ALL, "default flag comparison");
  {
    const FaultInfo done, pf{.faulted = true, .vector = 14};
    TestCase tc;
    tc.flags_mask = shift_flags_mask(4, 32, 1);
    expect(tc.compared_flags(pf) == FL_NO_AF, "a sequence can fault after a shift");
    tc.preserve_flags_on_fault = true;
    tc.may_fault = true;
    expect(tc.compared_flags(done) == FL_NO_AF, "completed one-bit shift leaves AF undefined");
    expect(tc.compared_flags(pf) == FL_ALL, "faulting shift preserves every flag");
    tc.flags_mask = shift_flags_mask(4, 32, 32);
    expect(tc.compared_flags(done) == FL_ALL, "zero effective shift count preserves AF");
  }
  {
    const FaultInfo done, ud{.faulted = true, .vector = 6}, nm{.faulted = true, .vector = 7};
    TestCase tc;
    expect(tc.outcomes_match(done, done), "both complete");
    expect(!tc.outcomes_match(ud, ud), "both fault unexpectedly");
    tc.may_fault = true;
    expect(tc.outcomes_match(done, done), "variant completes on both");
    expect(tc.outcomes_match(ud, ud), "variant takes the same fault");
    expect(!tc.outcomes_match(ud, nm), "different exceptions always fail");
    expect(!tc.outcomes_match(done, ud), "only the model faults");
    expect(!tc.outcomes_match(ud, done), "only KVM faults");
    tc.expected_vector = 6;
    expect(!tc.outcomes_match(nm, nm), "both take the wrong fault");
    tc.may_fault = false;
    tc.expect_fault = true;
    expect(!tc.outcomes_match(done, done), "both miss a required fault");
    expect(tc.outcomes_match(ud, ud), "both take the required fault");
    expect(!tc.outcomes_match(nm, ud), "fault expected but vectors differ");
  }

  {
    TestCase tc;
    tc.name = "gather fault";
    tc.expected_vector = 14;
    tc.gather_half = {256, true};
    for (int reg : {0, 1})
      for (int i = 0; i < 8; ++i) tc.initial.xmm[reg].q[i] = i + 1;
    ArchState a = tc.initial, b = tc.initial;
    a.xmm[0].q[2] = a.xmm[0].q[3] = 0;
    b.xmm[1].q[2] = b.xmm[1].q[3] = 0;
    expect(tc.check_gather_half(a, b) && a.compare(b), "independent gather upper clears");
    a = b = tc.initial;
    a.xmm[0].q[2] = b.xmm[0].q[2] = 0;
    expect(!tc.check_gather_half(a, b), "mixed old and zero fails even on agreement");
    a = b = tc.initial;
    b.xmm[1].q[3] ^= 1;
    expect(!tc.check_gather_half(a, b), "corrupt unused mask fails");
    for (int reg : {0, 1}) for (int i : {0, 1, 4, 7}) {
      a = b = tc.initial;
      a.xmm[reg].q[i] ^= 1;
      expect(tc.check_gather_half(a, b) && !a.compare(b), "outside the optional half stays exact");
    }
    a = b = tc.initial;
    tc.gather_half.vex = false;
    a.xmm[1].q[2] = a.xmm[1].q[3] = 0;
    expect(tc.check_gather_half(a, b) && !a.compare(b), "EVEX only permits the destination clear");

    // SDM-790. The Xeon's sign-expanded mask is neither the input
    // nor a full clear. Keep reporting it in the raw differential.
    for (int vl : {128, 256}) {
      tc.gather_half = {vl, true};
      for (int q = vl / 128; q < vl / 64; ++q)
        tc.initial.xmm[1].q[q] = 0x7fffffff80000001ULL;
      a = b = tc.initial;
      for (int q = vl / 128; q < vl / 64; ++q) {
        a.xmm[1].q[q] = 0xffffffff;
        b.xmm[1].q[q] = 0;
      }
      expect(!tc.check_gather_half(a, b), "sign expansion of unused dwords stays visible");
    }
  }

  {
    ArchState expected = {.rax = 42, .rsp = 0x2000, .rip = 0x1000, .rflags = 0x10002};
    FaultInfo fault{.faulted = true, .vector = 13, .faulting_rip = expected.rip,
                    .saved_rsp = expected.rsp, .rflags_image = expected.rflags};
    ArchState state = {.rax = 42};
    fault.restore_frame(state);
    expect(expected.compare(state), "compare the saved frame, not the handler");
    for (auto reg : {&ArchState::rip, &ArchState::rsp, &ArchState::rax, &ArchState::rflags}) {
      auto changed = state;
      changed.*reg ^= 0x10000;
      expect(!expected.compare(changed, FL_NONE), "saved state after a fault");
    }
  }

  expect(lar_undefined_bits(false, false, FL_ZF, FL_ZF) == 0xF0000,
         "only LAR result bits 19:16 are undefined");
  expect(!lar_undefined_bits(true, false, FL_ZF, FL_ZF), "AMD defines all LAR result bits");
  expect(!lar_undefined_bits(false, true, FL_ZF, FL_ZF), "a fault preserves LAR destination");
  for (u64 other : {u64(0), FL_ZF}) {
    expect(!lar_undefined_bits(false, false, 0, other), "failed hardware LAR preserves destination");
    expect(!lar_undefined_bits(false, false, other, 0), "failed model LAR preserves destination");
  }

  for (u64 fill : {u64(0), ~u64(0)}) {
    initial_register_fill = fill;
    ArchState background;
    ArchState inputs = {.rax = 0, .rbx = 42};
    inputs.xmm[1] = xmm_from_u64(0, 42);
    inputs.kregs[1] = 0;
    expect(inputs.rax == 0 && inputs.rbx == 42, "explicit GPR inputs survive fill");
    expect(inputs.rcx == fill && inputs.r15 == fill, "default GPR inputs use fill");
    expect(inputs.rsp == 0 && (inputs.rflags & ~FL_ARITH) == 0x2,
           "stack and control state stay fixed");
    expect((inputs.rflags & FL_ARITH) == (fill & FL_ARITH),
           "arithmetic flags use the register background");
    ArchState carry = {.rflags = initial_flags(FL_CF, 0)};
    expect(!(carry.rflags & FL_CF) &&
           (carry.rflags & (FL_ARITH & ~FL_CF)) == (fill & (FL_ARITH & ~FL_CF)),
           "an explicit zero carry leaves other arithmetic flags at the background");
    carry.rflags = initial_flags(FL_CF, FL_CF);
    expect((carry.rflags & FL_CF) != 0, "an explicit carry survives either fill");
    ArchState selected_flags = with_flag_inputs(carry, FL_OF);
    expect(selected_flags.rflags == background.rflags,
           "unused flag inputs do not leak from a shared operand pool");
    for (int reg = 0; reg < 32; reg++)
      for (int q = 0; q < 8; q++)
        expect(background.xmm[reg].q[q] == fill, "every default SIMD bit uses fill");
    for (u64 reg : background.kregs)
      expect(reg == fill, "every default mask bit uses fill");
    expect(inputs.xmm[1].q[0] == 0 && inputs.xmm[1].q[1] == 42 &&
           inputs.xmm[1].q[7] == 0 && inputs.kregs[1] == 0,
           "explicit vector and mask inputs survive fill");

    ArchState pool = inputs;
    pool.rbx = 123;
    pool.xmm[2] = xmm_from_u64(123, 456);
    ArchState selected = with_vector_inputs(
        with_gpr_inputs(pool, {&ArchState::rax}), 1U << 1);
    expect(selected.rax == 0 && selected.rbx == fill,
           "only declared general-purpose inputs override the background");
    expect(selected.xmm[1] == inputs.xmm[1] &&
           selected.xmm[2] == background.xmm[2],
           "memory forms do not inherit an unused vector operand");

    // A missing write of zero is invisible in the zero run and must fail in
    // the ones run, even when the register was not explicitly initialized.
    ArchState correct = background;
    correct.rax = 0;
    correct.xmm[31] = {};
    correct.kregs[7] = 0;
    expect(correct.compare(background) == (fill == 0), "detect omitted zero writes");
    ArchState cleared_flags = background;
    cleared_flags.rflags &= ~FL_ARITH;
    expect(cleared_flags.compare(background) == (fill == 0),
           "detect omitted arithmetic flag clears");
  }
  initial_register_fill = 0;
  for (const auto &v : {xmm_from_u64(1, 2), xmm_from_u32(1, 2, 3, 4),
                        xmm_from_f32(1, 2, 3, 4), xmm_from_f64(1, 2)})
    for (int q = 2; q < 8; q++)
      expect(v.q[q] == 0, "initialized upper SIMD bits");

  ArchState original;
  original.rflags = 0x2 | FL_ALL;
  expect(original.compare(original), "identical states");

  // An instruction's nominal outputs must not restrict the comparison.
  for (int reg = 0; reg < 32; reg++) {
    for (int q : {0, 7}) {
      ArchState changed = original;
      changed.xmm[reg].q[q] ^= 1;
      expect(!original.compare(changed), "unrelated or upper SIMD bits");
    }
  }
  for (int reg = 0; reg < 8; reg++) {
    ArchState changed = original;
    changed.kregs[reg] ^= 1ULL << 63;
    expect(!original.compare(changed), "unrelated mask register");
  }
  for (int bit : {0, 2, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14, 16, 18, 21}) {
    ArchState changed = original;
    changed.rflags ^= 1ULL << bit;
    expect(!original.compare(changed), "changed or preserved RFLAGS bit");
  }
  ArchState changed = original;
  changed.rflags ^= FL_ARITH;
  expect(original.compare(changed, FL_NONE), "undefined arithmetic flags");
  changed.rflags ^= FL_DF;
  expect(!original.compare(changed, FL_NONE), "DIV still preserves DF");

  // A missing exception flag must fail just like a changed control bit.
  for (int bit = 0; bit < 32; bit++) {
    changed = original;
    changed.mxcsr ^= 1u << bit;
    expect(!original.compare(changed), "MXCSR bit");
  }
  for (int bit = 0; bit < 16; bit++) {
    changed = original;
    changed.fsw ^= 1u << bit;
    expect(!original.compare(changed), "x87 status bit");
    changed = original;
    changed.fcw ^= 1u << bit;
    expect(!original.compare(changed), "x87 control bit");
  }
  changed = original;
  changed.st[3][9] ^= 0x80;
  expect(original.compare(changed), "empty x87 register");
  ArchState pushed = original;
  pushed.fsw = 7 << 11;   // FLD from the initial state: TOP = 7, R7 valid
  pushed.ftw = 0x80;
  changed = pushed;
  changed.st[0][0] ^= 1;
  expect(!pushed.compare(changed), "valid x87 register");
  changed = pushed;
  changed.st[1][0] ^= 1;
  expect(pushed.compare(changed), "ST(1) is physical R0, which is empty");

  // A scalar approximate result may differ within tolerance. Everything
  // outside that result, including copied lanes and other registers, is exact.
  original.xmm[0] = xmm_from_f32(1, 2, 3, 4);
  changed = original;
  changed.xmm[0] = xmm_from_f32(1.0001f, 2, 3, 4);
  auto approximate = [&](const ArchState &other, double tol = SSE_RCP_TOL) {
    return original.compare(other, FL_ALL, tol, 32, 32, 0);
  };
  expect(approximate(changed), "approximate result within tolerance");
  changed.xmm[0].q[0] ^= 1ULL << 32;
  expect(!approximate(changed), "copied scalar lane must match exactly");
  // Both of these errors fit the old tolerances (0.0016 and 0.000062).
  changed.xmm[0] = xmm_from_f32(1.0f + 0x1p-11f, 2, 3, 4);
  expect(!approximate(changed), "RCP error exceeds the SSE bound");
  changed.xmm[0] = xmm_from_f32(1.0f + 0x1p-14f + 0x1p-20f, 2, 3, 4);
  expect(!approximate(changed, RCP14_TOL), "VRCP14 error exceeds the EVEX bound");
  changed.xmm[0] = xmm_from_f32(1.0f + 0x1p-15f, 2, 3, 4);
  expect(approximate(changed, RCP14_TOL), "VRCP14 error within bound");
  changed = original;
  changed.xmm[0].q[7] = 1;
  expect(!approximate(changed), "upper bits outside approximate result");
  changed = original;
  changed.xmm[31].q[0] = 1;
  expect(!approximate(changed), "unrelated register during approximate test");
  changed = original;
  changed.xmm[0] = xmm_from_f32(std::numeric_limits<float>::quiet_NaN(), 2, 3, 4);
  expect(!approximate(changed), "NaN must not hide a mismatch");
  original.xmm[0] = xmm_from_f32(0.0f, 2, 3, 4);
  changed = original;
  changed.xmm[0] = xmm_from_f32(-0.0f, 2, 3, 4);
  expect(!approximate(changed), "signed zero must match");

  expect(shift_flags_mask(4, 8, 0) == FL_ALL, "zero shift preserves all flags");
  expect(shift_flags_mask(4, 32, 32) == FL_ALL, "masked zero shift count");
  expect(shift_flags_mask(4, 8, 1) == FL_NO_AF, "one-bit shift defines OF");
  expect(shift_flags_mask(4, 8, 8) == (FL_NO_AF_OF & ~FL_CF), "large SHL leaves CF undefined");
  expect(shift_flags_mask(7, 8, 8) == FL_NO_AF_OF, "large SAR defines CF");
  expect(shift_flags_mask(0, 8, 1) == FL_ALL, "one-bit rotate preserves other flags");
  expect(shift_flags_mask(0, 8, 8) == (FL_ALL & ~FL_OF), "full rotate has nonzero masked count");
  expect(shift_flags_mask(2, 8, 32) == FL_ALL, "masked zero rotate-through-carry count");
  expect(shift_flags_mask(2, 8, 9) == (FL_ALL & ~FL_OF), "rotate through carry by 0 bits, masked count 9");
  expect(shift_flags_mask(2, 8, 10) == (FL_ALL & ~FL_OF), "OF uses masked count, not effective count");

  // Build the expected masks from the individual flags in Flags Affected.
  for (unsigned width : {8, 16, 32, 64}) {
    for (unsigned count = 0; count < 256; ++count) {
      unsigned n = count % (width == 64 ? 64 : 32);
      u64 common = FL_DF | FL_PF | FL_SF | FL_ZF;
      if (n <= 1) common |= FL_OF;
      if (n == 0) common |= FL_AF;
      for (int digit = 0; digit < 4; ++digit)
        expect(shift_flags_mask(digit, width, count) == (common | FL_CF | FL_AF),
               "rotate comparison mask");
      for (int digit : {4, 5, 6, 7}) {
        u64 expected = common;
        if (digit == 7 || n < width) expected |= FL_CF;
        expect(shift_flags_mask(digit, width, count) == expected, "shift comparison mask");
      }
      if (width >= 16 && n <= width)
        expect(double_shift_flags_mask(width, count) == (common | FL_CF),
               "double shift comparison mask");
    }
  }
  puts("State comparison regressions passed");
}
