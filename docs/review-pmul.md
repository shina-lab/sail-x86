# Packed integer multiplies

The seven entries on SDM revision 093 Vol. 2B pp. 4-372–397 cover
50 [indexed forms](instruction-forms.tsv). The table gives APM 4.11
Vol. 4 page numbers and, for MMX, Vol. 5 page numbers. The opcodes
use a 66h prefix or equivalent prefix field except in the MMX rows.

| Instruction | SDM pages | APM Vol. 4 | APM Vol. 5 | Map and opcode | Forms |
| --- | --- | --- | --- | --- | ---: |
| PMULDQ | 4-372–374 | 599–601 | — | 0F 38 28 | 6 |
| PMULHRSW | 4-375–378 | 602–604 | See below | 0F 38 0B | 7 |
| PMULHUW | 4-379–382 | 605–607 | 154–155 | 0F E4 | 7 |
| PMULHW | 4-383–386 | 608–610 | 156–157 | 0F E5 | 7 |
| PMULLD | 4-387–390 | 611–613 | — | 0F 38 40 | 6 |
| VPMULLQ | 4-387–390 | 1531–1532 | — | 0F 38 40 | 3 |
| PMULLW | 4-391–394 | 614–616 | 158–159 | 0F D5 | 7 |
| PMULUDQ | 4-395–397 | 617–619 | 160–161 | 0F F4 | 7 |

## Products and writeback

[packed_binop](../model/insn_simd.sail) applies the same arithmetic
to each output element at every vector length. The result has no
effect on RFLAGS or MXCSR.

* PMULDQ and PMULUDQ take the low dword of each qword input. The signed
  and unsigned products respectively occupy the full output qword.
  Odd dwords play no role in arithmetic. Both halves of each active
  memory qword must be readable, also for a qword broadcast. The largest
  unsigned product fits exactly in 64 bits. See
  [SDM-210](intel-sdm-issues.md#sdm-210) and
  [SDM-215](intel-sdm-issues.md#sdm-215).
* PMULHW and PMULHUW take the upper 16 bits of a signed and unsigned
  word product respectively. PMULLW, PMULLD and VPMULLQ keep the
  low 16, 32 or 64 bits. The low half is independent of signedness.
  See [SDM-213](intel-sdm-issues.md#sdm-213) for VEX.L and
  [SDM-214](intel-sdm-issues.md#sdm-214) for VPMULLW widths.
* PMULHRSW uses [mulhrs](../model/branchless.sail). For a signed word
  product `p`, it shifts right 14, adds one and takes bits 16 through
  1. This gives `floor((p + 16384) / 32768)` modulo 65536. Half-way
  cases round toward positive infinity. Negative and positive halves
  produce 0 and 1 respectively. Squaring −32768 produces 8000h with
  no saturation. See [SDM-212](intel-sdm-issues.md#sdm-212).

[MMX](../model/insn_mmx.sail) and [legacy XMM](../model/insn_sse_int.sail)
use ModR/M.reg for both the first input and destination. MMX enters
MMX state and updates the aliased x87 register. Legacy XMM preserves
the vector above bit 127. [VEX](../model/insn_vex_dispatch.sail)
and [EVEX](../model/insn_evex_forms.sail) use vvvv or V' plus vvvv
for the first input, r/m for the second and reg for the output.
They clear bits above the active vector length.

## Encoding and exceptions

The no-prefix MMX forms require MMX for PMULLW and PMULHW, SSE for
PMULHUW, SSE2 for PMULUDQ and SSSE3 for PMULHRSW. APM Vol. 4 lists
the XMM and extended PMULHRSW forms. I found no MMX opcode row in
Vol. 5. The SDM row and both hosts support `0F 38 0B /r`.
Legacy XMM needs SSSE3 for PMULHRSW, SSE4.1 for PMULDQ and PMULLD,
and SSE2 for the other four. There is no legacy PMULLQ.

Each of the seven XMM operations also has VEX.128 (AVX) and VEX.256
(AVX2) forms with W ignored. The model profiles expose AVX and AVX2
together. EVEX uses W1 for the two widening products, W0 and W1 for
VPMULLD and VPMULLQ respectively, and ignores W for word results.
The three lengths are 128, 256 and 512 bits. An AVX-512 guest needs
BW for word results, DQ for VPMULLQ and F for VPMULLD and both
widening operations. Short forms also need VL. The SDM's alternate
AVX10.1 feature path is outside the current profiles.

Legacy XMM memory requires 16-byte alignment. Both VEX and EVEX
accept unaligned sources under the Type 4 and E4 rules, including
VPMULHRSW ([SDM-211](intel-sdm-issues.md#sdm-211)). Word forms are
E4.nb and have no broadcast. For dword and qword results the broadcast
width equals the result element size. [evex_exec_binop](../model/insn_evex.sail)
uses `evex_masked_src` and an element mask. Disabled elements merge or
zero without loading their source. A fully masked broadcast skips the
load. An unmasked broadcast reads one scalar. Compressed displacements
scale by the scalar size for broadcasts and the vector size otherwise.

The first probe required #UD for EVEX.b set on a register, following
APM Vol. 4 §3.2.4. On Zen 4 both the guest and Sail completed 48 of
these cases, giving 48 failed expectations out of 1,880. All involved
a corresponding memory form with broadcast. The existing AMD path
in `insn_evex_forms.sail` ignores this bit for those operations. Intel
faulted as expected. The regression requires AMD completion with the
result compared and Intel #UD. Both vendors require #UD on word
forms. No differential comparison or Sail rule was changed.

## Evidence and limits

The runs used an AMD Ryzen Threadripper 7980X and an Intel Xeon
Platinum 8562Y+.

* The [PMUL forms](../kvm/kvm-tests-avx-int.cpp) category passed
  1,880 cases per host after the expectation correction. In each of
  32-bit compatibility and 64-bit mode, the inventory decoder found
  50 register forms, 50 full memory forms and 12 broadcasts among
  the successful encodings. The tests cover distinct odd dwords,
  aliasing, both W values where ignored, scaled disp8, merging and
  zeroing, #UD, legacy alignment and page faults. Page-boundary
  cases distinguish an inaccessible inactive element from a single
  inaccessible byte in an active one.
* The [16-bit tests](../kvm/test-vm86.cpp) passed 400 cases per
  host. All 50 forms ran with registers and DS:DI memory under both
  initial fills. Protected code runs all forms. Virtual-8086 code runs
  the legacy instructions and raises #UD for VEX and EVEX.
* [System emulator tests](../system-emu/tests/test-basic.cpp) checked
  nine encodings against an unmapped page. An initial #PF establishes
  that the instruction can reach its operand. CR0.TS then gives #NM.
  The tests separately exercise unavailable extensions, CR0.EM,
  CR4.OSFXSR and insufficient XCR0 state for #UD. MMX-only operations
  remain independent of OSFXSR.
* A native XMM check compared PMULHW, PMULHUW, PMULLW and PMULHRSW
  to scalar products and floor division for all 65,536 first words
  and second words 0, ±1, ±16383, ±16384, ±16385, −32768 and 32767.
  All 2,883,584 element checks passed on each host. This covers the
  arithmetic of the CPUs independently of Sail. It is a sample of
  operand pairs and supplies no formal proof.

CPL3 alignment checking, real-mode hardware, AVX10 and CPU profiles
with AVX but no AVX2 were not exercised.
