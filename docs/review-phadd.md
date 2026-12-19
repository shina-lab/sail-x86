# Horizontal integer arithmetic, minimum position and multiply-adds

Reviewed 40 indexed forms against Intel SDM 093 Vol. 2B pp. 4-292–304
and 4-310–315 and AMD APM 4.11 Vol. 4 pp. 487–504 and 515–520
(combined PDF pp. 2555–2572 and 2583–2588). APM Vol. 5 pp. 140–141
covers MMX PMADDWD. For the other seven MMX forms the APM Vol. 4
entries start at XMM. The SDM supplies their MMX rows.

| Instruction | Opcode | Forms per mnemonic |
| --- | --- | --- |
| PHADDW, PHADDD, PHADDSW | 0F 38 01, 02, 03 | MMX, XMM, VEX.128, VEX.256 |
| PHMINPOSUW | 0F 38 41 | XMM, VEX.128 |
| PHSUBW, PHSUBD, PHSUBSW | 0F 38 05, 06, 07 | MMX, XMM, VEX.128, VEX.256 |
| PMADDUBSW | 0F 38 04 | MMX, XMM, VEX.128/256, EVEX.128/256/512 |
| PMADDWD | 0F F5 | MMX, XMM, VEX.128/256, EVEX.128/256/512 |

[Legacy decoding](../model/insn_dispatch.sail) selects MMX without
a prefix and XMM with 66. PHMINPOSUW requires SSE4.1 and 66. PMADDWD
requires MMX or SSE2. Other legacy rows require SSSE3. [VEX](../model/insn_vex_dispatch.sail)
uses pp=01 and ignores W. AVX permits XMM and AVX2 adds YMM.
[EVEX](../model/insn_evex_forms.sail) also ignores W and requires
AVX512BW plus AVX512VL below 512 bits on the tested profiles.
Legacy XMM writes preserve the upper bits and VEX/EVEX zero above
VL. All forms preserve RFLAGS and MXCSR.

## Arithmetic

* [MMX](../model/insn_mmx.sail) concatenates the second input above
  the old destination before calling [packed_horiz](../model/insn_simd.sail).
  [XMM](../model/insn_sse_int.sail) and [VEX](../model/insn_vex_arith.sail)
  form the low half of each 128-bit lane from the first source and
  the high half from the second. Addition and subtraction combine
  adjacent elements. Subtraction takes even minus odd. W and D wrap
  at 16 and 32 bits. SW [saturates](../model/branchless.sail) to
  −32768 through 32767. See [SDM-198](intel-sdm-issues.md#sdm-198)
  for VEX.L and [SDM-199](intel-sdm-issues.md#sdm-199) and
  [SDM-200](intel-sdm-issues.md#sdm-200) for upper-lane pairing.
* PHMINPOSUW compares eight unsigned words. The sign of a 17-bit
  difference selects a new minimum and index only on a strict
  decrease. This retains the first position on ties. Bits 15:0 hold
  the value, 18:16 its index and 127:19 zero. VPHMINPOSUW requires
  L=0 and encoded vvvv=1111. Both violations raised #UD before #PF.
* PMADDUBSW multiplies unsigned bytes from the first input by signed
  bytes from the second. Adjacent products sum to at least −65280
  and at most 64770. The 17-bit sum in `pmaddubsw_pair` covers this
  range before signed word saturation. PMADDWD uses signed words
  throughout and keeps 32 bits per pair. Overflow requires all four
  words to be 8000h, giving 80000000h. See [SDM-201](intel-sdm-issues.md#sdm-201)
  for operand roles.
* EVEX selects merging or zeroing per 16-bit or 32-bit sum. See
  [SDM-203](intel-sdm-issues.md#sdm-203). Both instructions disallow
  broadcast and require a full-width memory read even with an empty
  mask (E4NF.nb, SDM Vol. 2A Table 2-52 and APM Vol. 4 pp. 516, 518).
  Before `38add34`, [evex_exec_binop](../model/insn_evex.sail) skipped
  masked pairs and missed 72 page faults per host. The corrected
  path chooses a full read by opcode and applies the mask on write.

## Faults and evidence

With CR0.TS set, #NM preceded a missing page. CR0.EM gave #UD for
both legacy encodings and allowed VEX/EVEX to reach #PF. Legacy
XMM needs CR4.OSFXSR while MMX works with it clear. VEX and EVEX
need CR4.OSXSAVE and enabled extended state. Only legacy XMM
requires aligned m128 with MXCSR.MM clear. See [SDM-202](intel-sdm-issues.md#sdm-202)
and SDM Vol. 2A Table 2-21. MMX waits for a pending x87 exception
before reading memory. Starting with TOP=7 and one live register,
both processors preserved TOP and tags on a load fault. A successful
MMX operation reset TOP and marked all registers valid.

The [Horizontal integer tests](../kvm/kvm-tests-avx-int.cpp) passed
1,332 cases on Threadripper 7980X and 1,296 on Xeon Platinum 8562Y+.
AMD added 36 unaligned accesses with MXCSR.MM set. For each register
fill, iced-x86 decoded all 40 register and 40 memory forms among
successful cases in both 32-bit compatibility and 64-bit modes.
Inputs cover both saturation limits, each first minimum position,
PMADDWD overflow and the first and last mask bits. The existing
VPMADD pages category passed another 96 cases per CPU including all
72 faults. Separate native runs confirmed the six YMM operations
and the VPMADDWD mask widths.

The [16-bit tests](../kvm/test-vm86.cpp) passed 320 cases per CPU
with registers and [DI] in protected mode and VM86. The latter
rejects all VEX and EVEX forms. No further model mismatch surfaced.
The tests omit real mode, CPL3 #AC and AVX10. The model lacks #AC
and independent MMX, SSE2, AVX and AVX2 feature switches.
