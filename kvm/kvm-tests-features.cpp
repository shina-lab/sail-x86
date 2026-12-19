// Feature-gating tests: verify that disabling XCR0/CR4 bits causes #UD
// on both KVM hardware and the Sail model.
//
// These tests change XCR0 or CR4 per-test to disable specific features,
// then run an instruction that requires that feature and expect #UD (vector 6).

#include "kvm-harness.h"

void add_feature_tests(std::vector<TestCase> &tests) {
  std::string cat;

  auto add_ud = [&](const std::string &name, std::vector<u8> code,
                    ArchState init, u64 xcr0, u64 cr4 = 0) {
    TestCase tc;
    tc.name = name;
    tc.category = cat;
    tc.code = std::move(code);
    tc.initial = init;
    tc.flags_mask = FL_ALL;
    tc.expect_fault = true;
    tc.expected_vector = 6;  // #UD
    tc.xcr0_override = xcr0;
    tc.cr4_override = cr4;
    tests.push_back(std::move(tc));
  };

  cat = "Feature gating";

  // CR4.OSFXSR controls legacy XMM instructions, including those with
  // an MMX operand. Pure MMX forms and VEX/EVEX arithmetic still work.
  {
    auto osfxsr = [&](const char *name, std::vector<u8> code, bool ud,
                      ArchState init = {}) {
      TestCase tc = {name, "CR4.OSFXSR", std::move(code), init};
      tc.cr4_override = guest_cr4() & ~CR4_OSFXSR;
      tc.enable_paging = true;
      tc.expect_fault = ud;
      if (ud) tc.expected_vector = 6;
      tests.push_back(std::move(tc));
    };
    ArchState unmapped = {.rdi = GUEST_MEM_SIZE};
    osfxsr("addps xmm0,xmm1", {0x0F, 0x58, 0xC1}, true);
    osfxsr("addsd xmm0,xmm1", {0xF2, 0x0F, 0x58, 0xC1}, true);
    osfxsr("paddb xmm0,xmm1", {0x66, 0x0F, 0xFC, 0xC1}, true);
    osfxsr("cvtpi2ps xmm0,mm1", {0x0F, 0x2A, 0xC1}, true);
    osfxsr("cvttps2pi mm0,xmm1", {0x0F, 0x2C, 0xC1}, true);
    osfxsr("movdq2q mm0,xmm1", {0xF2, 0x0F, 0xD6, 0xC1}, true);
    osfxsr("ldmxcsr [rdi] unmapped", {0x0F, 0xAE, 0x17}, true, unmapped);
    osfxsr("stmxcsr [rdi] unmapped", {0x0F, 0xAE, 0x1F}, true, unmapped);
    if (host_has(feature::AESNI)) {
      osfxsr("aesdec xmm0,[rdi] unmapped", {0x66, 0x0F, 0x38, 0xDE, 0x07}, true, unmapped);
      osfxsr("aeskeygenassist xmm0,xmm1,0x80", {0x66, 0x0F, 0x3A, 0xDF, 0xC1, 0x80}, true);
    }
    if (host_has(feature::SHA)) {
      osfxsr("sha1nexte xmm0,xmm1", {0x0F, 0x38, 0xC8, 0xC1}, true);
      osfxsr("sha1rnds4 xmm0,xmm1,0", {0x0F, 0x3A, 0xCC, 0xC1, 0}, true);
    }
    if (host_has(feature::SSE4A))
      osfxsr("extrq xmm0,xmm1", {0x66, 0x0F, 0x79, 0xC1}, true);

    // Load and read back MM0 around each operation. EMMS frees the tags.
    auto mmx = [&](const char *name, std::vector<u8> op) {
      std::vector<u8> code = {0x48, 0x0F, 0x6E, 0xC0};
      code.insert(code.end(), op.begin(), op.end());
      code.insert(code.end(), {0x48, 0x0F, 0x7E, 0xC0, 0x0F, 0x77});
      osfxsr(name, std::move(code), false, {.rax = 0x0706050403020100});
    };
    mmx("paddb mm0,mm0", {0x0F, 0xFC, 0xC0});
    if (host_has(feature::SSSE3)) {
      mmx("pshufb mm0,mm0", {0x0F, 0x38, 0x00, 0xC0});
      mmx("palignr mm0,mm0,3", {0x0F, 0x3A, 0x0F, 0xC0, 3});
      osfxsr("pshufb xmm0,xmm1", {0x66, 0x0F, 0x38, 0x00, 0xC1}, true);
      osfxsr("palignr xmm0,xmm1,3", {0x66, 0x0F, 0x3A, 0x0F, 0xC1, 3}, true);
    }
    ArchState v;
    v.xmm[1] = xmm_from_u64(1, 2);
    v.xmm[2] = xmm_from_u64(3, 4);
    if (host_has(feature::AVX)) {
      osfxsr("vpaddb xmm0,xmm1,xmm2", {0xC5, 0xF1, 0xFC, 0xC2}, false, v);
      osfxsr("vldmxcsr [rdi]", {0xC5, 0xF8, 0xAE, 0x17}, false, {.rdi = DATA_ADDR});
      osfxsr("vstmxcsr [rdi]", {0xC5, 0xF8, 0xAE, 0x1F}, false, {.rdi = DATA_ADDR});
    }
    osfxsr("vpaddd zmm0,zmm1,zmm2", {0x62, 0xF1, 0x75, 0x48, 0xFE, 0xC2}, false, v);
  }

  // --- AVX disabled (XCR0=0x03: x87+SSE only, no AVX) ---
  add_ud("VADDPS with AVX disabled", {0xC5, 0xF0, 0x58, 0xC2}, {}, 0x03);
  add_ud("VPXOR with AVX disabled", {0xC5, 0xF1, 0xEF, 0xC2}, {}, 0x03);
  add_ud("VMOVDQA with AVX disabled", {0xC5, 0xF9, 0x6F, 0xC1}, {}, 0x03);

  // --- AVX-512 disabled (XCR0 = x87+SSE+AVX where the guest has AVX, no
  // opmask/ZMM) ---
  const u64 no_avx512 = guest_xcr0() & 0x07;
  // VPADDD zmm0, zmm1, zmm2  (62 F1 75 48 FE C2)
  add_ud("VPADDD zmm with AVX-512 disabled",
         {0x62, 0xF1, 0x75, 0x48, 0xFE, 0xC2}, {}, no_avx512);
  // VPXORD zmm0, zmm1, zmm2  (62 F1 75 48 EF C2)
  add_ud("VPXORD zmm with AVX-512 disabled",
         {0x62, 0xF1, 0x75, 0x48, 0xEF, 0xC2}, {}, no_avx512);

  // --- CR4.OSXSAVE disabled (the guest's CR4 without bit 18) ---
  add_ud("VADDPS with OSXSAVE disabled", {0xC5, 0xF0, 0x58, 0xC2},
         {}, guest_xcr0(), guest_cr4() & ~CR4_OSXSAVE);

  // --- GPR instructions unaffected by AVX being disabled ---
  {
    TestCase tc;
    tc.name = "ADD eax,ebx with AVX disabled";
    tc.category = cat;
    tc.code = {0x01, 0xD8};
    tc.initial = {.rax = 10, .rbx = 20};
    tc.flags_mask = FL_ALL;
    tc.xcr0_override = 0x03;
    tests.push_back(std::move(tc));
  }

  // --- EVEX masked memory store (vmovdqu8 with k1 mask) ---
  // Verifies that masked stores only write bytes where mask bit = 1.
  // This is the pattern glibc's EVEX+BMI2 memset uses for partial writes.
  {
    TestCase tc;
    tc.name = "vmovdqu8 masked store (24 of 32 bytes)";
    tc.category = cat;
    // Fill data area with 0x41 pattern, then do masked zero-fill of 24 bytes.
    // vpbroadcastb esi, ymm16    (esi=0, broadcast zero)
    // mov ecx, 0xFFFFFFFF
    // bzhi edx, ecx, ecx         (ecx = (1<<24)-1 = 0x00FFFFFF)
    // kmovd ecx, k1
    // vmovdqu8 ymm16, [rdi]{k1}  (write 24 zero bytes at DATA_ADDR)
    tc.code = {
      0x62, 0xe2, 0x7d, 0x28, 0x7a, 0xc6,  // vpbroadcastb %esi,%ymm16
      0xb9, 0xff, 0xff, 0xff, 0xff,          // mov $0xffffffff,%ecx
      0xc4, 0xe2, 0x68, 0xf5, 0xc9,          // bzhi %edx,%ecx,%ecx
      0xc5, 0xfb, 0x92, 0xc9,                // kmovd %ecx,%k1
      0x62, 0xe1, 0x7f, 0x29, 0x7f, 0x07,    // vmovdqu8 %ymm16,(%rdi){%k1}
    };
    tc.initial = {.rdx = 24, .rsi = 0, .rdi = DATA_ADDR};
    // Init data: 32 bytes of 0x41
    tc.init_data.assign(32, 0x41);
    // Compare first 32 bytes: 24 zeros + 8 unchanged (0x41)
    tc.compare_data_len = 32;
    // BZHI leaves AF and PF undefined; the following instructions preserve flags.
    tc.flags_mask = FL_ALL & ~(FL_AF | FL_PF);
    tests.push_back(std::move(tc));
  }

  // --- EVEX masked memory store: VMOVUPS xmm with k1 ---
  // VMOVUPS uses dword (4-byte) granularity. Mask k1=0x07 means write
  // 3 of 4 dwords (12 bytes written, 4 bytes unchanged).
  {
    TestCase tc;
    tc.name = "vmovups masked store (3 of 4 dwords)";
    tc.category = cat;
    // vxorps xmm0, xmm0, xmm0        (zero xmm0)
    // mov ecx, 0x07                   (mask = 3 low dwords)
    // kmovd ecx, k1
    // vmovups [rdi]{k1}, xmm0         (EVEX.128.NP.0F 11 /r)
    tc.code = {
      0xc5, 0xf8, 0x57, 0xc0,                // vxorps %xmm0,%xmm0,%xmm0
      0xb9, 0x07, 0x00, 0x00, 0x00,          // mov $0x7,%ecx
      0xc5, 0xfb, 0x92, 0xc9,                // kmovd %ecx,%k1
      0x62, 0xf1, 0x7c, 0x09, 0x11, 0x07,    // vmovups %xmm0,(%rdi){%k1}
    };
    tc.initial = {.rdi = DATA_ADDR};
    tc.init_data.assign(16, 0x42);
    tc.compare_data_len = 16;
    tc.flags_mask = FL_ALL;
    tests.push_back(std::move(tc));
  }

  // --- EVEX masked memory store: VMOVAPS xmm with k1 ---
  // VMOVAPS uses dword (4-byte) granularity. Mask k1=0x05 means write
  // dwords 0 and 2 (8 bytes written), dwords 1 and 3 unchanged.
  {
    TestCase tc;
    tc.name = "vmovaps masked store (2 of 4 dwords)";
    tc.category = cat;
    // vxorps xmm0, xmm0, xmm0
    // mov ecx, 0x05                   (mask = dwords 0,2)
    // kmovd ecx, k1
    // vmovaps [rdi]{k1}, xmm0         (EVEX.128.66.0F 29 /r — actually NP for VMOVAPS)
    tc.code = {
      0xc5, 0xf8, 0x57, 0xc0,                // vxorps %xmm0,%xmm0,%xmm0
      0xb9, 0x05, 0x00, 0x00, 0x00,          // mov $0x5,%ecx
      0xc5, 0xfb, 0x92, 0xc9,                // kmovd %ecx,%k1
      0x62, 0xf1, 0x7c, 0x09, 0x29, 0x07,    // vmovaps %xmm0,(%rdi){%k1}
    };
    tc.initial = {.rdi = DATA_ADDR};
    tc.init_data.assign(16, 0x42);
    tc.compare_data_len = 16;
    tc.flags_mask = FL_ALL;
    tests.push_back(std::move(tc));
  }

  // --- EVEX masked memory store: VPMOVDB with k1 ---
  // VPMOVDB truncates dwords to bytes. Output element = 1 byte.
  // XMM source (4 dwords) → 4 output bytes. Mask k1=0x03 writes 2 of 4 bytes.
  {
    TestCase tc;
    tc.name = "vpmovdb masked store (2 of 4 bytes)";
    tc.category = cat;
    // vpbroadcastd 0x12345678, xmm0    (set up source)
    // mov ecx, 0x03                     (mask = 2 low elements)
    // kmovd ecx, k1
    // vpmovdb [rdi]{k1}, xmm0          (EVEX.128.F3.0F38 31 /r)
    tc.code = {
      0xb8, 0x78, 0x56, 0x34, 0x12,          // mov $0x12345678,%eax
      0xc5, 0xf9, 0x6e, 0xc0,                // vmovd %eax,%xmm0
      0x62, 0xf2, 0x7d, 0x08, 0x58, 0xc0,    // vpbroadcastd %xmm0,%xmm0
      0xb9, 0x03, 0x00, 0x00, 0x00,          // mov $0x3,%ecx
      0xc5, 0xfb, 0x92, 0xc9,                // kmovd %ecx,%k1
      0x62, 0xf2, 0x7e, 0x09, 0x31, 0x07,    // vpmovdb %xmm0,(%rdi){%k1}
    };
    tc.initial = {.rdi = DATA_ADDR};
    tc.init_data.assign(8, 0x42);
    tc.compare_data_len = 8;
    tc.flags_mask = FL_ALL;
    tests.push_back(std::move(tc));
  }
}
