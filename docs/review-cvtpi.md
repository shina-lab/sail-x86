# Packed conversions between MMX and XMM registers

Each heading has one opcode row in Intel SDM 093 Vol. 2A and one
indexed form. AMD APM 4.11 Vol. 5 pp. 3–16 covers the same six forms.
The single-precision forms require SSE, the double-precision forms
SSE2. Both are baseline features in this model.

| SDM | APM PDF | Instruction | Opcode | Destination | Source |
| --- | ---: | --- | --- | --- | --- |
| 3-218 | 4020 | CVTPD2PI | 66 0F 2D /r | mm | xmm/m128 |
| 3-223 | 4023 | CVTPI2PD | 66 0F 2A /r | xmm | mm/m64 |
| 3-224 | 4025 | CVTPI2PS | 0F 2A /r | low 64 of xmm | mm/m64 |
| 3-231 | 4027 | CVTPS2PI | 0F 2D /r | mm | xmm/m64 |
| 3-248 | 4029 | CVTTPD2PI | 66 0F 2C /r | mm | xmm/m128 |
| 3-252 | 4032 | CVTTPS2PI | 0F 2C /r | mm | xmm/m64 |

## Decoding and results

[Dispatch](../model/insn_dispatch.sail) takes 66h as a mandatory
prefix even in 16-bit code. F2h and F3h select scalar conversions to
or from a GPR. LOCK raises #UD. For 2A, [modrm_xreg](../model/operands.sail)
uses REX.R for the XMM destination. For 2C and 2D,
[modrm_xrm](../model/insn_modrm.sail) takes REX.B for the XMM source.
MMX indices always use three bits. The CVTPS2PI memory operand is eight
bytes. See [SDM-24](intel-sdm-issues.md#sdm-24) for the conflicting
descriptions and native checks.

[The conversion handlers](../model/insn_sse_fp.sail) preserve RFLAGS
and all vector bits above the result. There are no undefined result
bits. The [conversion helpers](../emu-shared/x86-externals-common.cpp)
round each of the two lanes separately.

* 2A converts signed dwords exactly to binary64. Conversion to binary32
  uses MXCSR.RC and can set PE.
* 2D rounds to signed dwords with MXCSR.RC. 2C always truncates.
  Inexact results set PE. An invalid conversion sets IE and, if
  masked, writes 80000000h to that lane. The helper checks the signed
  range after rounding. Each MMX write sets bits 79–64 of the physical
  x87 register to ones.
* The handlers check the combined SIMD exceptions before writing the
  result. An unmasked exception gives #XM or, with CR4.OSXMMEXCPT
  clear, #UD. All six instructions require CR4.OSFXSR = 1 and
  CR0.EM = 0. With OSFXSR clear, CVTPS2PI takes #UD even with
  a memory source, CR0.TS set and an unmapped page. The MMX-only
  PINSRW control takes #NM in that state.

An MMX operand triggers the pending x87 exception check and a
[transition to MMX](../model/regs.sail) that sets TOP to zero and
marks all tags valid. CVTPI2PS and CVTPI2PD with memory sources do
neither. The #MF conditions in the APM tables on pp. 7 and 9 omit
this distinction. For m128, misalignment gives #GP(0) unless the
processor supports and enables MXCSR.MM.

## Hardware checks

* The [SSE MMX conversions category](../kvm/kvm-tests-sse.cpp) passed
  352 cases on the Ryzen Threadripper 7980X and 344 on the Xeon
  Platinum 8562Y+. Both ran all six register and memory forms in
  64-bit and 32-bit compatibility modes with both register fills.
  The tests cover REX.R and REX.B, all four rounding modes, signed
  limits, unmasked precision and invalid exceptions, page boundaries
  and alignment. Only the AMD host supports MXCSR.MM. The comparison
  includes TOP, the abridged tags and all nonempty x87 registers.
* [Pending x87 exceptions](../kvm/kvm-tests-x87-avx.cpp) passed 96
  cases per host, including the register and memory distinction for
  CVTPI2PS. [Control register tests](../kvm/kvm-tests-cr0.cpp) compare
  #UD against #NM with TS set.
* [16-bit checks](../kvm/test-vm86.cpp) passed 48 conversion cases per
  host. Protected mode and VM86 each exercised all register and `[DI]`
  sources under both fills. MOVQ2DQ copied both dwords of each MMX
  result into XMM3 for comparison. This runner checks vector state and
  MXCSR but does not compare the x87 tags.

These tests sample the input domain. They do not cover real mode,
CPL3 alignment checking, every segment fault or every priority among
simultaneous exceptions. No independent formal proof was performed.
