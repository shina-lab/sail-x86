# Packed integer maxima, minima, byte masks and widening moves

Reviewed all 168 [indexed forms](instruction-forms.tsv) under these
headings. Pages are printed pages in SDM 093 Vol. 2B and APM 4.11
Vol. 4, with separate APM Vol. 5 references for MMX. The opcode
column omits 0F, ModR/M and the mandatory prefix. D and Q share
the indicated opcode with W selecting the EVEX element size.

| SDM | Family | Forms | Opcode | APM Vol. 4 | APM Vol. 5 |
|---|---|---:|---|---|---|
| 4-316 | PMAXSB, SW, SD, SQ | 22 | 38 3C, EE, 38 3D | 521–529, 1475–1476 | 142–143 |
| 4-323 | PMAXUB, UW | 13 | DE, 38 3E | 530–532, 538–540 | 144–145 |
| 4-328 | PMAXUD, UQ | 9 | 38 3F | 533–537 | |
| 4-332 | PMINSB, SW | 13 | 38 38, EA | 541–543, 547–549 | 146–147 |
| 4-337 | PMINSD, SQ | 9 | 38 39 | 544–546, 1477–1478 | |
| 4-341 | PMINUB, UW | 13 | DA, 38 3A | 550–552, 558–560 | 148–149 |
| 4-346 | PMINUD, UQ | 9 | 38 3B | 553–557 | |
| 4-350 | PMOVMSKB | 8 | D7 | 561–562 | 150–151 |
| 4-352 | PMOVSX | 36 | 38 20–25 | 563–580 | |
| 4-362 | PMOVZX | 36 | 38 30–35 | 581–598 | |

## Packed min and max

Checked [MMX](../model/insn_mmx.sail), [legacy XMM](../model/insn_sse_int.sail),
[VEX 0F](../model/insn_vex_int.sail) and [0F38](../model/insn_vex_arith.sail),
[EVEX 0F](../model/insn_evex_int.sail) and
[0F38](../model/insn_evex_arith.sail), including
[VPMINUW](../model/insn_evex_perm.sail). All use the
[packed element operations](../model/insn_simd.sail) and
[branchless comparisons](../model/branchless.sail).

* For each byte, word, dword or qword, select the greater (MAX) or
  lesser (MIN) signed or unsigned value. Equal inputs have identical
  bits. The first input is the old destination for legacy encodings
  and vvvv for VEX and EVEX. ModR/M.reg names the destination and
  r/m the second source.
* Signed word and unsigned byte forms have MMX (NP, SSE or AMD MMX
  extension) and legacy XMM (66, SSE2) versions. Other legacy forms
  require 66 and SSE4.1. Qwords are EVEX only. VEX.128 uses AVX and
  VEX.256 uses AVX2. The model groups these in its
  [v3 profile](../model/regs.sail). EVEX uses AVX512BW for byte and
  word results and AVX512F for dwords (W0) and qwords (W1). The
  shorter EVEX lengths additionally require AVX512VL.
* Type 4 memory operands are the full width. Legacy XMM needs
  16-byte alignment unless the AMD MXCSR.MM mode is available and
  enabled. EVEX Type E4 supports m32/m64 broadcast for D/Q, with
  disp8 scaled to one element for a broadcast. B/W are
  E4.nb. The [EVEX helpers](../model/insn_evex.sail) suppress
  memory faults for inactive lanes, including all lanes masked off
  on a broadcast. The tests keep out-of-range mask bits set.

The SDM has inconsistencies in [byte slices](intel-sdm-issues.md#sdm-204),
[VEX.256 upper halves](intel-sdm-issues.md#sdm-205) and
[legacy dword loop bounds](intel-sdm-issues.md#sdm-206).

## PMOVMSKB

The SSE, SSE2, AVX and AVX2 forms use MM, XMM, XMM and YMM
respectively. All have a register-only source (Type 7). Output bit
i is input bit 8i+7. The mask occupies the low 8, 16 or 32 bits
of the destination GPR, with all higher bits zero. The
[ModR/M table](../model/insn_dispatch.sail) rejects memory even
for the MMX path. REX.R extends the destination and REX.B can extend
the XMM source. Checked the r32 and 64-bit-mode r64 index keys.
W does not change the result, and VEX.vvvv is reserved.

See [SDM-207](intel-sdm-issues.md#sdm-207). APM Vol. 4 p. 561
mentions clearing ZMM bits above 255 in the YMM case. There is
no vector destination. Both hosts preserve all vector registers.

## PMOVSX and PMOVZX

The last opcode digit 0 through 5 selects BW, BD, BQ, WD, WQ and
DQ respectively. Sign- or zero-extend the low VL / destination-width
source elements in order. Legacy XMM requires SSE4.1. The longer
forms use the same features as min/max by result width. EVEX DQ
requires W0. Other widening forms ignore W. VEX and EVEX reserve
vvvv. There is no broadcast.

The [legacy short reads](../model/insn_modrm.sail),
VEX narrow source and EVEX masked source paths use the widths
below, in bytes. These are also the EVEX disp8 scale factors.
The memory classes are 5 and E5. Mask bit i gates the read of
narrow input i and the write of wider output i.

| Form | VL 128 | VL 256 | VL 512 | EVEX tuple |
|---|---:|---:|---:|---|
| BW, WD, DQ | 8 | 16 | 32 | Half Mem |
| BD, WQ | 4 | 8 | 16 | Quarter Mem |
| BQ | 2 | 4 | 8 | Eighth Mem |

See [SDM-208](intel-sdm-issues.md#sdm-208) for the WD upper source
bit and [SDM-209](intel-sdm-issues.md#sdm-209) for temporary names
and opcode notation.

## Preserved state and exceptions

Legacy XMM writes preserve bits above 127. VEX and EVEX clear
above VL. EVEX merges masked lanes from the old destination or
zeros them. RFLAGS and MXCSR are unchanged throughout. No undefined
bits were excluded from comparison.

Checked [legacy and TS guards](../model/exceptions.sail),
[VEX dispatch](../model/insn_vex_dispatch.sail) and
[EVEX validation](../model/insn_evex_forms.sail) for feature and
state requirements, reserved encodings and register extensions.
Legacy CR0.EM and missing OSFXSR for legacy XMM give #UD. VEX and
EVEX require the corresponding enabled extended state. TS gives
#NM. MMX checks pending native x87 exceptions and on completion
sets TOP to zero and all tags valid. The memory-source MMX min/max
tests start with FLDPI to expose any premature change to TOP or
the tags on a page fault. Both hosts preserve them on those faults.
See [SDM-146](intel-sdm-issues.md#sdm-146) for stores.

## Differential results

Ran independent KVM builds on the Ryzen Threadripper 7980X and
xeon3 (Xeon Platinum 8562Y+). Counts include two initial register
fills. Both hosts passed these [32- and 64-bit tests](../kvm/kvm-tests-avx-int.cpp).

| Category | Normal | #UD | #GP | #PF | Total |
|---|---:|---:|---:|---:|---:|
| Packed minmax forms | 2,304 | 96 | 48 | 656 | 3,104 |
| PMOVMSKB forms | 34 | 36 | 0 | 0 | 70 |
| PMOV extension forms | 1,584 | 384 | 0 | 432 | 2,400 |

Decoded normal cases with iced-x86, using the last instruction for
MMX setup sequences. For each fill, the 64-bit cases cover 352
combinations, comprising 168 register forms, 160 memory forms and
24 broadcasts. Compatibility mode covers 348 combinations, excluding
only the four r64 keys. The [shared opcode table](../kvm/packed-select.h)
also supplies all 348 to the [16-bit monitor](../kvm/test-vm86.cpp).
Protected mode and VM86 passed 1,392 cases per CPU. Widening loads
end exactly at the segment limit. VM86 expects #UD for VEX and EVEX.
The AVX integer template with generated variants passed 57,221 cases
on AMD and 57,215 on Intel.

An additional field probe first expected #UD for every register
EVEX.b and reserved V' encoding. On AMD, 168 cases failed that
expectation with **both KVM and Sail completing**. Register EVEX.b
was ignored for the eight D/Q min/max operations at all three vector
lengths in 32- and 64-bit mode (96 cases). In 32-bit mode the 12
widening operations also ignored an encoded V' of zero at all lengths
(72 cases). Intel raised #UD in all 168. This is the existing vendor
behavior in the EVEX decoder, differing from the general APM Vol. 4
§3.2.4 rules. Requiring completion for those AMD cases and #UD on
Intel allowed full result comparison. All 1,632 AMD and 1,584 Intel
probes matched, including WIG, reserved W1 for DQ extensions, LL=3,
zeroing without a mask and 48 AMD misaligned reads with MXCSR.MM set.

Coverage is differential and by source inspection. There is no
independent arithmetic proof here. The model excludes CPL3 #AC
and external x87 signaling with NE clear. The two machines do not
exercise separate AVX10.1 feature discovery or a CPU with AVX
and no AVX2. Invalid prefix combinations were sampled.
