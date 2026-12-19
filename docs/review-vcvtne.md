# BF16 conversions and FP16 expansion without exceptions

All 20 [indexed rows](instruction-forms.tsv) use map 0F38 and W0.
The pages below are from Intel SDM revision 093 Vol. 2C and
[AMD APM 4.11 Vol. 4](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=2883).
None of these operations changes arithmetic flags or MXCSR or reports
a SIMD floating-point exception.

| SDM | APM | Rows | Instruction | Prefix and opcode | Source |
| --- | --- | ---: | --- | --- | --- |
| [5-7](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=13) | 815–816 | 2 | VBCSTNEBF162PS | VEX F3 B1 | m16 |
| 5-8 | 817–818 | 2 | VBCSTNESH2PS | VEX 66 B1 | m16 |
| [5-32](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=38) | 862–863 | 3 | VCVTNE2PS2BF16 | EVEX F2 72 | vector and vector/memory |
| 5-34 | 866–867 | 2 | VCVTNEEBF162PS | VEX F3 B0 | m128/m256 |
| 5-35 | 868–869 | 2 | VCVTNEEPH2PS | VEX 66 B0 | m128/m256 |
| 5-36 | 870–871 | 2 | VCVTNEOBF162PS | VEX F2 B0 | m128/m256 |
| 5-37 | 872–873 | 2 | VCVTNEOPH2PS | VEX NP B0 | m128/m256 |
| [5-38](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=44) | 874–875 | 2 | VCVTNEPS2BF16 | VEX F3 72 | vector/memory |
| 5-38 | 874–875 | 3 | VCVTNEPS2BF16 | EVEX F3 72 | vector/memory |

## VEX and the AMD VCVTNEBF162PS entry

All 14 VEX forms require AVX_NE_CONVERT, CPUID.7.1:EDX[5].
Both machines and the [model](../model/insn_baseline.sail) report it
absent. The [VEX form table](../model/insn_vex_dispatch.sail) rejects
the encodings with #UD before data access. This covers the disabled
profile only. The model has no enabled path for this extension.

At 128 and 256 bits B1 broadcasts one converted word to four or eight
FP32 elements. B0 takes the low (even) or high (odd) word of each
memory dword. BF16 expansion places the bits in the high word of
FP32 and clears the low word, per `make_fp32` on p. 5-160. Finite
FP16 expansion is exact, including conversion of FP16 subnormals
to normal FP32 values. Both families clear the upper destination.
VEX 72 narrows four or eight FP32 values to words and zeros all
higher bits of the XMM destination and its containing vector.

[APM p. 864](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=2932)
calls the even BF16 operation VCVTNEBF162PS. It gives m16 in its
table but 128- and 256-bit memory in the text. Page 866 repeats the
operation as VCVTNEEBF162PS with the same opcodes and the full
widths. The even words occupy offsets 0, 4, 8 and 12 in the first
16 bytes alone. A single m16 describes B1 broadcast. Count p. 864
as a duplicate heading. Pages 870 and 872 also repeat the even BF16
pp field 10b for both odd forms. The SDM and iced-x86 distinguish
them with 11b for BF16 and 00b for FP16.

## EVEX conversion and faults

[Form checks](../model/insn_evex_forms.sail) require AVX512_BF16,
CPUID.7.1:EAX[5], and AVX-512 state. The short forms require
AVX512VL. SDM p. 5-32 and p. 5-38 require AVX512F with BF16 for
the 512-bit forms, with AVX10.1 as an alternative. The APM lists
VL for all lengths. The model accepts F or VL at 512 bits.
It has no AVX10-only profile.

[Narrowing](../model/insn_simd.sail) maps subnormal inputs and
zeros to signed zero, preserves infinities, truncates and quiets
NaNs, and rounds normal values to nearest with ties to even.
[VCVTNEPS2BF16](../model/insn_evex_arith.sail) writes 4, 8 or 16
words. Its encoded vvvv is reserved. A merging mask on the 128-bit
form still clears bits 127:64. VCVTNE2PS2BF16 fills the low half
of the entire vector from ModR/M.r/m and the high half from vvvv.
Both use one mask bit per destination word. APM pp. 862–863 say
32-bit elements for the mask and give pp=10b for the two-source
form. Both hosts used word masking and pp=11b for that form.
[SDM-386](intel-sdm-issues.md#sdm-386) concerns the intrinsic lists.

[Memory access](../model/insn_evex.sail) uses a full tuple or
broadcast of one dword, with the corresponding disp8 scale. The
one-source E4 form suppresses reads of masked input elements.
The two-source E4NF form reads the entire memory operand even with
all mask bits clear or only the register half active. A broadcast
requires all four bytes under the same rule. The register encoding
with b=1 raised #UD on Xeon. Threadripper ignored b, as modeled.

## Evidence

The source review used `80c8586`. The AMD Ryzen Threadripper 7980X
and Intel Xeon Platinum 8562Y+ ran focused comparisons against the
generated A10 model at `f9a0035`. Counts below are per host.

* [BF16 conversions](../kvm/kvm-tests-avx-special.cpp) passed 628
  comparisons across compatibility and 64-bit modes, including
  aliasing, rounding modes, sticky flags, exception masks, broadcast,
  page boundaries and disabled state. The initial expectation of
  #UD on register b=1 failed in 24 AMD cases where both Sail and KVM
  completed. The regression now requires completion on AMD and
  #UD on Intel and compares the defined results.
* The [16-bit runner](../kvm/test-vm86.cpp) passed 136 comparisons,
  including protected mode and #UD in virtual-8086 mode. A separate
  real-mode probe with XCR0=E7h and CR4=40600h observed #UD on all
  34 register, memory and broadcast inputs.
* A separate model-only run with AVX512F set varied AVX512VL and
  AVX512_BF16 independently, checking CPUID and 48 EVEX cases across
  both opcodes, all lengths and register or unmapped memory sources.
  The enabled profiles executed or raised #PF. Missing features
  gave #UD before the memory access.
* `python3 proofs/check-bf16.py` used Sail 0.20.1 and Z3 to check
  [the live conversion helper](../proofs/check-bf16.py) against an
  independent midpoint test for every FP32 bit pattern. Changing
  the rounding bias from 7FFFh to 8000h in a temporary copy produced
  a counterexample. The proof covers a single element. Operand
  access, decoding and masking were checked separately by sampling.
