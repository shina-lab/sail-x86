#include "kvm-avx-encoder.h"

void add_avx_scalar_tests(std::vector<TestCase> &tests) {
  std::string cat = "AVX scalar";

  // Scalar FP instructions operate on the lowest element only.
  // Upper elements of dst are copied from src1 (vvvv).
  // VL is LIG (length-ignored), we test at VL=128.
  // Writemask: bit 0 only.

  // Helper: scalar test with no mask + zeroing mask + merging mask
  auto add_scalar = [&](const char *name, Evex e, ArchState s) {
    ArchState merge = s;
    s = with_vector_inputs(s, 0x6);
    e.LL = 0;
    // Arithmetic uses vvvv for the high bits. VMOVSS/SD have a
    // separate two-operand load encoding tested below.
    if (e.opcode != 0x10)
      add_evex_page_tests(tests, cat, name, e, GUEST_MEM_SIZE, 2, 1);
    // No mask
    e.aaa = 0; e.z = false;
    tests.push_back({std::string(name) + " xmm", cat, e.encode_rr(), s, FL_ALL, 0x7, false});
    // Zeroing mask (k1, bit 0 = 1)
    e.aaa = 1; e.z = true;
    tests.push_back({std::string(name) + " xmm {k1}{z} mask=1", cat,
                     concat(set_kmask(1), e.encode_rr()), s, FL_ALL, 0x7, false});
    // Zeroing mask (k1, bit 0 = 0 — element zeroed)
    e.aaa = 1; e.z = true;
    tests.push_back({std::string(name) + " xmm {k1}{z} mask=0", cat,
                     concat(set_kmask(0), e.encode_rr()), s, FL_ALL, 0x7, false});
    // Merging mask (k1, bit 0 = 0 — element preserved from dst)
    e.aaa = 1; e.z = false;
    tests.push_back({std::string(name) + " xmm {k1} mask=0", cat,
                     concat(set_kmask(0), e.encode_rr()), merge, FL_ALL, 0x7, false});
  };

  // Helper: scalar compare (sets RFLAGS, no vector result)
  auto add_scalar_cmp = [&](const char *name, Evex e, ArchState s) {
    e.LL = 0; e.aaa = 0; e.z = false;
    tests.push_back({std::string(name) + " xmm", cat, e.encode_rr(), s, FL_ALL, 0, false});
  };

  // --- Setup states with sentinels in upper lanes ---
  auto make_ss_state = [](float a, float b) {
    ArchState s;
    // dst (xmm0): sentinel in upper, scalar in low
    float dst_val = 99.0f;
    s.xmm[0].q[0] = 0xDEADBEEF00000000ULL;
    memcpy(&s.xmm[0].q[0], &dst_val, 4);
    s.xmm[0].q[1] = 0xDEADDEAD11111111;
    // src1 (xmm1/vvvv): upper lanes preserved in dst
    s.xmm[1].q[0] = 0xAAAAAAAA00000000ULL;
    memcpy(&s.xmm[1].q[0], &a, 4);
    s.xmm[1].q[1] = 0xBBBBBBBBCCCCCCCC;
    // src2 (xmm2/rm)
    memcpy(&s.xmm[2].q[0], &b, 4);
    return s;
  };

  auto make_sd_state = [](double a, double b) {
    ArchState s;
    double dst_val = 99.0;
    memcpy(&s.xmm[0].q[0], &dst_val, 8);
    s.xmm[0].q[1] = 0xDEADDEAD11111111;
    memcpy(&s.xmm[1].q[0], &a, 8);
    s.xmm[1].q[1] = 0xBBBBBBBBCCCCCCCC;
    memcpy(&s.xmm[2].q[0], &b, 8);
    return s;
  };

  // ---- Scalar SS (f32): EVEX.LIG.NP.0F.W0 ----
  // VADDSS: F3 0F 58   VSUBSS: F3 0F 5C   VMULSS: F3 0F 59   VDIVSS: F3 0F 5E
  // VMINSS: F3 0F 5D   VMAXSS: F3 0F 5F   VSQRTSS: F3 0F 51
  {
    ArchState s = make_ss_state(3.0f, 7.0f);
    Evex e; e.mm = 1; e.pp = 2; e.W = false; e.reg = 0; e.vvvv = 1; e.rm = 2;

    e.opcode = 0x58; add_scalar("VADDSS", e, s);
    e.opcode = 0x5C; add_scalar("VSUBSS", e, s);
    e.opcode = 0x59; add_scalar("VMULSS", e, s);
    e.opcode = 0x5E; add_scalar("VDIVSS", e, s);
    e.opcode = 0x5D; add_scalar("VMINSS", e, s);
    e.opcode = 0x5F; add_scalar("VMAXSS", e, s);
  }
  // VSQRTSS (unary-ish: dst = src1[127:32] : sqrt(src2[31:0]))
  {
    ArchState s = make_ss_state(0.0f, 25.0f);
    Evex e; e.mm = 1; e.pp = 2; e.W = false; e.reg = 0; e.vvvv = 1; e.rm = 2;
    e.opcode = 0x51; add_scalar("VSQRTSS", e, s);
  }

  // ---- Scalar SD (f64): EVEX.LIG.F2.0F.W1 ----
  // VADDSD: F2 0F 58   VSUBSD: F2 0F 5C   VMULSD: F2 0F 59   VDIVSD: F2 0F 5E
  // VMINSD: F2 0F 5D   VMAXSD: F2 0F 5F   VSQRTSD: F2 0F 51
  {
    ArchState s = make_sd_state(3.0, 7.0);
    Evex e; e.mm = 1; e.pp = 3; e.W = true; e.reg = 0; e.vvvv = 1; e.rm = 2;

    e.opcode = 0x58; add_scalar("VADDSD", e, s);
    e.opcode = 0x5C; add_scalar("VSUBSD", e, s);
    e.opcode = 0x59; add_scalar("VMULSD", e, s);
    e.opcode = 0x5E; add_scalar("VDIVSD", e, s);
    e.opcode = 0x5D; add_scalar("VMINSD", e, s);
    e.opcode = 0x5F; add_scalar("VMAXSD", e, s);
  }
  {
    ArchState s = make_sd_state(0.0, 25.0);
    Evex e; e.mm = 1; e.pp = 3; e.W = true; e.reg = 0; e.vvvv = 1; e.rm = 2;
    e.opcode = 0x51; add_scalar("VSQRTSD", e, s);
  }

  // ---- Scalar compare: VCOMISS/VCOMISD/VUCOMISS/VUCOMISD ----
  // VCOMISS:  NP 0F 2F, W0    VCOMISD:  66 0F 2F, W1
  // VUCOMISS: NP 0F 2E, W0    VUCOMISD: 66 0F 2E, W1
  {
    // Test: a < b, a == b, a > b
    float vals_a[] = {1.0f, 5.0f, 10.0f};
    float vals_b[] = {5.0f, 5.0f, 1.0f};
    for (int i = 0; i < 3; i++) {
      ArchState s;
      memcpy(&s.xmm[0].q[0], &vals_a[i], 4);
      memcpy(&s.xmm[1].q[0], &vals_b[i], 4);
      const char *rel[] = {"lt", "eq", "gt"};
      Evex e; e.mm = 1; e.pp = 0; e.W = false; e.reg = 0; e.vvvv = 0; e.rm = 1;
      e.opcode = 0x2F;
      add_scalar_cmp((std::string("VCOMISS ") + rel[i]).c_str(), e, s);
      e.opcode = 0x2E;
      add_scalar_cmp((std::string("VUCOMISS ") + rel[i]).c_str(), e, s);
    }
  }
  {
    double vals_a[] = {1.0, 5.0, 10.0};
    double vals_b[] = {5.0, 5.0, 1.0};
    for (int i = 0; i < 3; i++) {
      ArchState s;
      memcpy(&s.xmm[0].q[0], &vals_a[i], 8);
      memcpy(&s.xmm[1].q[0], &vals_b[i], 8);
      const char *rel[] = {"lt", "eq", "gt"};
      Evex e; e.mm = 1; e.pp = 1; e.W = true; e.reg = 0; e.vvvv = 0; e.rm = 1;
      e.opcode = 0x2F;
      add_scalar_cmp((std::string("VCOMISD ") + rel[i]).c_str(), e, s);
      e.opcode = 0x2E;
      add_scalar_cmp((std::string("VUCOMISD ") + rel[i]).c_str(), e, s);
    }
  }

  // ---- VMOVSS / VMOVSD (reg-reg form: merge low element) ----
  // VMOVSS reg,reg,reg: EVEX.LIG.F3.0F.W0 10 /r
  // VMOVSD reg,reg,reg: EVEX.LIG.F2.0F.W1 10 /r
  {
    ArchState s;
    s.xmm[0].q[0] = 0xDEADDEADDEADDEAD;
    s.xmm[0].q[1] = 0x1111111111111111;
    s.xmm[1].q[0] = 0xAAAAAAAAAAAAAAAA;
    s.xmm[1].q[1] = 0xBBBBBBBBBBBBBBBB;
    s.xmm[2].q[0] = 0xCCCCCCCCCCCCCCCC;
    s.xmm[2].q[1] = 0xDDDDDDDDDDDDDDDD;

    Evex e; e.mm = 1; e.reg = 0; e.vvvv = 1; e.rm = 2;
    // VMOVSS
    e.pp = 2; e.W = false; e.opcode = 0x10;
    add_scalar("VMOVSS", e, s);
    // VMOVSD
    e.pp = 3; e.W = true; e.opcode = 0x10;
    add_scalar("VMOVSD", e, s);

    // Only k1[0] enables a scalar load. The upper bits are always cleared.
    e.vvvv = 0;
    for (bool zero : {false, true}) {
      e.z = zero;
      e.pp = 2; e.W = false;
      add_evex_page_tests(tests, cat, zero ? "VMOVSS {z}" : "VMOVSS", e, GUEST_MEM_SIZE, 2, 1);
      e.pp = 3; e.W = true;
      add_evex_page_tests(tests, cat, zero ? "VMOVSD {z}" : "VMOVSD", e, GUEST_MEM_SIZE, 2, 1);
    }
  }

  // ---- Scalar immediate-operand instructions ----

  // VRNDSCALESS: EVEX.66.0F3A.W0 0A /r ib
  // VRNDSCALESD: EVEX.66.0F3A.W1 0B /r ib
  {
    ArchState ss = make_ss_state(3.7f, 0.0f);  // value to round
    Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = 0x0A;
    e.reg = 0; e.vvvv = 1; e.rm = 2; e.LL = 0; e.aaa = 0; e.z = false;
    tests.push_back({"VRNDSCALESS xmm", cat, e.encode_rr_imm(0), ss, FL_ALL, 0x7, false});
  }
  {
    ArchState sd = make_sd_state(3.7, 0.0);
    Evex e; e.mm = 3; e.pp = 1; e.W = true; e.opcode = 0x0B;
    e.reg = 0; e.vvvv = 1; e.rm = 2; e.LL = 0; e.aaa = 0; e.z = false;
    tests.push_back({"VRNDSCALESD xmm", cat, e.encode_rr_imm(0), sd, FL_ALL, 0x7, false});
  }

  // VGETEXPSS: EVEX.66.0F38.W0 43 /r
  // VGETEXPSD: EVEX.66.0F38.W1 43 /r
  {
    ArchState ss = make_ss_state(0.0f, 8.0f);  // getexp(8.0) = 3.0
    Evex e; e.mm = 2; e.pp = 1; e.W = false; e.opcode = 0x43;
    e.reg = 0; e.vvvv = 1; e.rm = 2; e.LL = 0; e.aaa = 0; e.z = false;
    tests.push_back({"VGETEXPSS xmm", cat, e.encode_rr(), ss, FL_ALL, 0x7, false});
  }
  {
    ArchState sd = make_sd_state(0.0, 8.0);
    Evex e; e.mm = 2; e.pp = 1; e.W = true; e.opcode = 0x43;
    e.reg = 0; e.vvvv = 1; e.rm = 2; e.LL = 0; e.aaa = 0; e.z = false;
    tests.push_back({"VGETEXPSD xmm", cat, e.encode_rr(), sd, FL_ALL, 0x7, false});
  }

  // VSCALEFSS: EVEX.66.0F38.W0 2D /r
  // VSCALEFSD: EVEX.66.0F38.W1 2D /r
  {
    ArchState ss = make_ss_state(2.0f, 3.0f);  // scalef(2.0, 3.0) = 2.0 * 2^3 = 16.0
    Evex e; e.mm = 2; e.pp = 1; e.W = false; e.opcode = 0x2D;
    e.reg = 0; e.vvvv = 1; e.rm = 2; e.LL = 0; e.aaa = 0; e.z = false;
    tests.push_back({"VSCALEFSS xmm", cat, e.encode_rr(), ss, FL_ALL, 0x7, false});
  }
  {
    ArchState sd = make_sd_state(2.0, 3.0);
    Evex e; e.mm = 2; e.pp = 1; e.W = true; e.opcode = 0x2D;
    e.reg = 0; e.vvvv = 1; e.rm = 2; e.LL = 0; e.aaa = 0; e.z = false;
    tests.push_back({"VSCALEFSD xmm", cat, e.encode_rr(), sd, FL_ALL, 0x7, false});
  }

  // VGETMANTSS: EVEX.66.0F3A.W0 27 /r ib
  // VGETMANTSD: EVEX.66.0F3A.W1 27 /r ib
  {
    ArchState ss = make_ss_state(0.0f, 8.0f);
    Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = 0x27;
    e.reg = 0; e.vvvv = 1; e.rm = 2; e.LL = 0; e.aaa = 0; e.z = false;
    tests.push_back({"VGETMANTSS xmm", cat, e.encode_rr_imm(0), ss, FL_ALL, 0x7, false});
  }
  {
    ArchState sd = make_sd_state(0.0, 8.0);
    Evex e; e.mm = 3; e.pp = 1; e.W = true; e.opcode = 0x27;
    e.reg = 0; e.vvvv = 1; e.rm = 2; e.LL = 0; e.aaa = 0; e.z = false;
    tests.push_back({"VGETMANTSD xmm", cat, e.encode_rr_imm(0), sd, FL_ALL, 0x7, false});
  }

  // VREDUCESS: EVEX.66.0F3A.W0 57 /r ib
  // VREDUCESD: EVEX.66.0F3A.W1 57 /r ib
  {
    ArchState ss = make_ss_state(0.0f, 3.14f);
    Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = 0x57;
    e.reg = 0; e.vvvv = 1; e.rm = 2; e.LL = 0; e.aaa = 0; e.z = false;
    tests.push_back({"VREDUCESS xmm", cat, e.encode_rr_imm(0x08), ss, FL_ALL, 0x7, false});
  }
  {
    ArchState sd = make_sd_state(0.0, 3.14);
    Evex e; e.mm = 3; e.pp = 1; e.W = true; e.opcode = 0x57;
    e.reg = 0; e.vvvv = 1; e.rm = 2; e.LL = 0; e.aaa = 0; e.z = false;
    tests.push_back({"VREDUCESD xmm", cat, e.encode_rr_imm(0x08), sd, FL_ALL, 0x7, false});
  }

  // VRANGESS: EVEX.66.0F3A.W0 51 /r ib
  // VRANGESD: EVEX.66.0F3A.W1 51 /r ib
  {
    ArchState ss = make_ss_state(3.0f, 5.0f);
    Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = 0x51;
    e.reg = 0; e.vvvv = 1; e.rm = 2; e.LL = 0; e.aaa = 0; e.z = false;
    tests.push_back({"VRANGESS xmm", cat, e.encode_rr_imm(0), ss, FL_ALL, 0x7, false});
  }
  {
    ArchState sd = make_sd_state(3.0, 5.0);
    Evex e; e.mm = 3; e.pp = 1; e.W = true; e.opcode = 0x51;
    e.reg = 0; e.vvvv = 1; e.rm = 2; e.LL = 0; e.aaa = 0; e.z = false;
    tests.push_back({"VRANGESD xmm", cat, e.encode_rr_imm(0), sd, FL_ALL, 0x7, false});
  }

  // =====================================================================
  // VRCP14SS/SD (EVEX.66.0F38.W0/W1 4D), VRSQRT14SS/SD (4F): the result is
  // an approximation with relative error below 2^-14. Only an active
  // low element can use a tolerance. Both operations are exact on the
  // powers of four in this input set.
  // VFIXUPIMMSS/SD (EVEX.66.0F3A.W0/W1 55): scalar fixup with the response
  // table in the low element of the second source.
  // =====================================================================
  {
    auto add_approx = [&](const std::string &name, Evex e, ArchState s, double input) {
      const bool exact = input == 1.0 || input == 0.0625;
      ArchState merge = s;
      s = with_vector_inputs(s, 0x6);
      e.LL = 0;
      auto push = [&](const std::string &n, ArchState st) {
        TestCase tc = {n, cat, e.encode_rr(), st, FL_ALL, 0x7, false};
        if (!exact && (!e.aaa || (st.kregs[e.aaa] & 1))) {
          tc.approx_rel_tol = RCP14_TOL;
          tc.approx_elem_bits = tc.approx_result_bits = e.W ? 64 : 32;
        }
        tests.push_back(std::move(tc));
      };
      e.aaa = 0; e.z = false; push(name + " xmm", s);
      e.aaa = 1; e.z = true;
      { ArchState k = s; k.kregs[1] = 1; push(name + " xmm {k1}{z} mask=1", k); }
      { ArchState k = s; k.kregs[1] = 0; push(name + " xmm {k1}{z} mask=0", k); }
      e.aaa = 1; e.z = false;
      { ArchState k = merge; k.kregs[1] = 0; push(name + " xmm {k1} mask=0", k); }
    };
    for (float b : {3.0f, 0.0625f, 1e10f, 7.5f, 1.0f}) {
      Evex e; e.mm = 2; e.pp = 1; e.W = false; e.reg = 0; e.vvvv = 1; e.rm = 2;
      e.opcode = 0x4D; add_approx(std::format("VRCP14SS ({})", b), e, make_ss_state(2.0f, b), b);
      e.opcode = 0x4F; add_approx(std::format("VRSQRT14SS ({})", b), e, make_ss_state(2.0f, b), b);
    }
    for (double b : {3.0, 0.0625, 1e10, 7.5, 1.0}) {
      Evex e; e.mm = 2; e.pp = 1; e.W = true; e.reg = 0; e.vvvv = 1; e.rm = 2;
      e.opcode = 0x4D; add_approx(std::format("VRCP14SD ({})", b), e, make_sd_state(2.0, b), b);
      e.opcode = 0x4F; add_approx(std::format("VRSQRT14SD ({})", b), e, make_sd_state(2.0, b), b);
    }
    // memory source
    {
      float b = 3.0f; double bd = 3.0;
      Evex e; e.mm = 2; e.pp = 1; e.reg = 0; e.vvvv = 1; e.LL = 0; e.aaa = 0;
      for (u8 op : {0x4D, 0x4F}) {
        e.opcode = op;
        e.W = false;
        { ArchState s = with_vector_inputs(make_ss_state(2.0f, 0.0f), 0x2); s.rdi = DATA_ADDR;
          std::vector<u8> mem(64, 0xCC); memcpy(mem.data(), &b, 4);
          TestCase tc = {std::format("{} xmm0,xmm1,[rdi]", op == 0x4D ? "VRCP14SS" : "VRSQRT14SS"),
                         cat, e.encode_rm_mem(), s, FL_ALL, 0x7, false};
          tc.init_data = mem; tc.approx_rel_tol = RCP14_TOL; tc.approx_elem_bits = 32;
          tc.approx_result_bits = 32; tc.approx_reg = 0;
          tests.push_back(std::move(tc)); }
        e.W = true;
        { ArchState s = with_vector_inputs(make_sd_state(2.0, 0.0), 0x2); s.rdi = DATA_ADDR;
          std::vector<u8> mem(64, 0xCC); memcpy(mem.data(), &bd, 8);
          TestCase tc = {std::format("{} xmm0,xmm1,[rdi]", op == 0x4D ? "VRCP14SD" : "VRSQRT14SD"),
                         cat, e.encode_rm_mem(), s, FL_ALL, 0x7, false};
          tc.init_data = mem; tc.approx_rel_tol = RCP14_TOL; tc.approx_elem_bits = 64;
          tc.approx_result_bits = 64; tc.approx_reg = 0;
          tests.push_back(std::move(tc)); }
      }
    }

    // VFIXUPIMMSS/SD.  Token order QNAN, SNAN, ZERO, POS_ONE, NEG_INF,
    // POS_INF, NEG_VALUE, POS_VALUE; the tables map them to responses F..8
    // and 7..3,1,0,2.  Response 2, QNaN(tsrc), is used only for NaN tokens:
    // the SDM does not define QNaN() of a non-NaN input.
    {
      u32 v32[] = {0x7FC00001, 0x7F800001, 0x00000000, 0x3F800000, 0xFF800000, 0x7F800000, 0xC0600000, 0x40100000, 0x80000000, 0x00000001};
      u64 v64[] = {0x7FF8000000000001ULL, 0x7FF0000000000001ULL, 0, 0x3FF0000000000000ULL, 0xFFF0000000000000ULL,
                   0x7FF0000000000000ULL, 0xC00C000000000000ULL, 0x4002000000000000ULL, 0x8000000000000000ULL, 1};
      for (u32 table : {0xFEDCBA98u, 0x76543102u}) {
        for (int vi = 0; vi < 10; vi++) {
          {
            ArchState s = make_ss_state(0.0f, 0.0f);
            s.xmm[1].set<u32>(0, v32[vi]);
            s.xmm[2].set<u32>(0, table);
            Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = 0x55; e.reg = 0; e.vvvv = 1; e.rm = 2; e.LL = 0;
            std::string name = std::format("VFIXUPIMMSS table={:#x} value#{}", table, vi);
            e.aaa = 0; e.z = false;
            tests.push_back({name, cat, e.encode_rr_imm(0), with_vector_inputs(s, 0x7), FL_ALL, 0x7, false});
            ArchState k = with_vector_inputs(s, 0x7); k.kregs[1] = 0;
            e.aaa = 1; e.z = true;
            tests.push_back({name + " {k1}{z} mask=0", cat, e.encode_rr_imm(0), k, FL_ALL, 0x7, false});
          }
          {
            ArchState s = make_sd_state(0.0, 0.0);
            s.xmm[1].q[0] = v64[vi];
            s.xmm[2].q[0] = table;
            Evex e; e.mm = 3; e.pp = 1; e.W = true; e.opcode = 0x55; e.reg = 0; e.vvvv = 1; e.rm = 2; e.LL = 0;
            std::string name = std::format("VFIXUPIMMSD table={:#x} value#{}", table, vi);
            e.aaa = 0; e.z = false;
            tests.push_back({name, cat, e.encode_rr_imm(0), with_vector_inputs(s, 0x7), FL_ALL, 0x7, false});
            ArchState k = with_vector_inputs(s, 0x7); k.kregs[1] = 0;
            e.aaa = 1; e.z = false;
            tests.push_back({name + " {k1} mask=0", cat, e.encode_rr_imm(0), k, FL_ALL, 0x7, false});
          }
        }
      }
      // table from memory
      {
        u32 table = 0xFEDCBA98u;
        std::vector<u8> mem(64, 0xCC); memcpy(mem.data(), &table, 4); memcpy(mem.data() + 8, &table, 4);
        ArchState s = make_ss_state(0.0f, 0.0f); s.xmm[1].set<u32>(0, 0xFF800000); s.rdi = DATA_ADDR;
        Evex e; e.mm = 3; e.pp = 1; e.W = false; e.opcode = 0x55; e.reg = 0; e.vvvv = 1; e.LL = 0; e.aaa = 0;
        TestCase tc = {"VFIXUPIMMSS xmm0,xmm1,[rdi],0", cat, e.encode_rm_mem_imm(0), with_vector_inputs(s, 0x3), FL_ALL, 0x7, false};
        tc.init_data = mem; tests.push_back(std::move(tc));
        ArchState d = make_sd_state(0.0, 0.0); d.xmm[1].q[0] = 0xFFF0000000000000ULL; d.rdi = DATA_ADDR;
        e.W = true;
        std::vector<u8> mem64(64, 0xCC); u64 t64 = table; memcpy(mem64.data(), &t64, 8);
        TestCase td = {"VFIXUPIMMSD xmm0,xmm1,[rdi],0", cat, e.encode_rm_mem_imm(0), with_vector_inputs(d, 0x3), FL_ALL, 0x7, false};
        td.init_data = mem64; tests.push_back(std::move(td));
      }
    }
  }
}
