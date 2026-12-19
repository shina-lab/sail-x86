# BLENDPD, BLENDPS, BLENDVPD and BLENDVPS

The 12 indexed forms match Intel SDM 093 Vol. 2A pp. 3-78–86 and
AMD APM 4.11 Vol. 4 pp. 73–80 (PDF pp. 2141–2148). Each heading has
one legacy XMM row followed by VEX.128 and VEX.256. Each uses 66h
or pp=01, with a full-width register or memory second source.
EVEX VBLENDMPD/PS have their own entry on p. 5-9.

## Selection and state

* BLENDPD and BLENDPS use 0F 3A 0D and 0C with imm8. Bit i selects
  source two when set, source one otherwise. PD uses the low two or
  four bits and PS uses the low four or eight. VEX.W is ignored.
* BLENDVPD and BLENDVPS use the top bit of each qword or dword in
  XMM0 with 0F 38 15 and 14. The VEX forms use 0F 3A 4B and 4A with
  an explicit /is4 register. W=1 raises #UD. The APM encoding tables
  on pp. 78 and 80 show X in the W column and omit the trailing byte.
  The same pages list #UD for W=1, consistent with the SDM and both
  hosts. See [SDM-37](intel-sdm-issues.md#sdm-37) and
  [SDM-38](intel-sdm-issues.md#sdm-38).
* The [legacy path](../model/insn_sse_fp.sail) reads the old destination
  as source one and writes only bits 127:0. The [VEX path](../model/insn_vex_imm.sail)
  takes source one from vvvv and [clears bits above VL](../model/regs.sail).
  In both paths [blend](../model/branchless.sail) extends one bit to an
  element mask. No FP operation occurs, even on signaling NaNs. All
  flags and MXCSR survive. There are no undefined result bits.

## Mask register regression

The VEX decoder already truncates vvvv outside 64-bit mode. The
separately decoded /is4 operand always used four register bits.
For `C4 E3 71 4A C2 BF`, the low dword on both hosts in compatibility
mode was 0BADF00Dh, selected by XMM3. With the zero fill, Sail read
XMM11 and returned 7F800001h. The [Blend mask register tests](../kvm/kvm-tests-avx-vex.cpp)
exposed 12 mismatches in 24 cases per host, all in compatibility mode.
The shared handler now uses bits 6:4 outside 64-bit mode and 7:4 in
64-bit mode. These tests also exercise VPBLENDVB (Vol. 2B p. 4-231),
the only other implemented /is4 opcode.

## Faults and evidence

The [legacy decoder](../model/insn_dispatch.sail) checks SSE4.1,
OSFXSR and CR0.EM. The [VEX decoder](../model/insn_vex_dispatch.sail)
checks the encoding, mode, OSXSAVE and XCR0 bits 2:1. Both check TS
before accessing memory. LOCK raises #UD. The Type 4 rules in
SDM Table 2-21 require 16-byte alignment for the legacy forms.
[Legacy source reads](../model/insn_modrm.sail) also account for
MXCSR.MM on AMD. The APM exception tables on pp. 78 and 80 omit
the legacy alignment #GP listed on pp. 74 and 76. All four legacy
instructions raise #GP on both hosts at 11001h with MM clear.

The `Blend forms` tests passed 288 cases on Threadripper 7980X and
272 on Xeon Platinum 8562Y+ using the model at `2d77217`. Only the
Threadripper advertises MXCSR.MM. Both fills cover register and
memory sources for all 12 forms in 32-bit compatibility and 64-bit
mode. They check sticky ZE with unmasked exceptions, #UD before a
page fault for disabled vector state or invalid W, and a full memory
read even if the selection mask uses none of its elements. A VEX
operand ending at 1FFFFFh succeeds. Moving it by one byte gives #PF
and preserves the complete destination.

The [16-bit tests](../kvm/test-vm86.cpp) exercise all 12 forms in
protected mode and VM86 with register 2 and [DI] as alternative
sources. Legacy BLENDVPD/PS use XMM0 as both mask and destination.
VM86 rejects VEX even with AVX state enabled. On the same pre-fix
model each host showed 16 mismatches in 96 cases, all from /is4=BFh
in 16-bit protected mode. This also identifies register 3 there.

Real mode was checked in the decoder only. The model has no independent
AVX CPUID switch or CPL3 alignment checking (#AC). The cases sample
segment and page faults across the suite. They provide no formal proof
of instruction equivalence or of priority among simultaneous faults.
