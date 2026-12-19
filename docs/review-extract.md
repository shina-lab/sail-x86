# PCONFIG, bit deposit and extraction, and element transfers

Checked all 51 [form keys](instruction-forms.tsv) against Intel SDM
093 Vol. 2B and AMD APM 4.11. Page numbers below are printed pages.

| SDM | Heading | Keys | APM | Selected operands |
| --- | --- | ---: | --- | --- |
| 4-271–281 | PCONFIG | 1 | No entry | NP 0F 01 C5, EAX selects the leaf |
| 4-282–283 | PDEP | 2 | Vol. 3 pp. 281–282 | VEX.F2.0F38 F5, scatter into mask positions |
| 4-284–285 | PEXT | 2 | Vol. 3 pp. 283–284 | VEX.F3.0F38 F5, gather from mask positions |
| 4-286–288 | PEXTRB/D/Q | 12 | Vol. 4 pp. 475–483 | 0F 3A 14 or 16, XMM to r/m |
| 4-289–291 | PEXTRW | 14 | Vol. 4 pp. 484–486, Vol. 5 pp. 86–87 | 0F C5, MMX/XMM to GPR, or 0F 3A 15, XMM to r/m |
| 4-305–307 | PINSRB/D/Q | 12 | Vol. 4 pp. 505–512 | 0F 3A 20 or 22, r/m to XMM |
| 4-308–309 | PINSRW | 8 | Vol. 4 pp. 513–514, Vol. 5 pp. 138–139 | 0F C4, r/m to MMX/XMM |

## PCONFIG

The [project scope](x86-64-completeness-checklist.md#12512-pconfig)
excludes platform key management. Neither guest exposes CPUID.7.0
EDX[18]. The [Group 7 decoder](../model/insn_baseline.sail) rejects
C5 as a register operand of /0. An unsupported leaf at CPL0 raises
#UD before the leaf's #GP in [both 32-bit compatibility and 64-bit
mode](../kvm/kvm-tests-system.cpp). Protected 16-bit code at CPL3
and VM86 also raise #UD. This checks rejection only.

## PDEP and PEXT

[Form checks](../model/insn_vex_dispatch.sail) require L=0. These
Type 13 instructions require BMI2 and no AVX state. The
[F5 handler](../model/insn_vex_arith.sail) reads vvvv as data, r/m as
the mask and writes ModR/M.reg. W1 selects 64 bits in 64-bit mode.
All other cases use 32 bits, including 16-bit code.

Before iteration i, k counts the set mask bits below i. PDEP writes
source bit k AND mask bit i into bit i. PEXT writes source bit i
AND mask bit i into the next free bit k. A zero mask bit leaves that
position free for the next iteration. The only possible wrap at 64
occurs after the last iteration with an all-ones mask. Inputs are
read before writeback and all flags survive. See
[SDM-192](intel-sdm-issues.md#sdm-192) for the intrinsic mask width.

## PEXTR and PINSR

* The [legacy decoder](../model/insn_dispatch.sail) maps unprefixed
  C4/C5 to [MMX](../model/insn_mmx.sail) and 66 to SSE2. The 0F 3A
  forms need 66 and SSE4.1. C5 names the destination GPR in reg and
  rejects memory. The [other word extraction](../model/insn_sse_fp.sail)
  and all byte, dword and qword extractions name the destination in
  r/m. Extraction clears all higher GPR bits and writes only the
  selected width to memory. See [SDM-193](intel-sdm-issues.md#sdm-193)
  and [SDM-194](intel-sdm-issues.md#sdm-194).
* MMX uses two low selector bits for words. XMM uses 4, 3, 2 or 1
  for bytes, words, dwords or qwords. [Legacy insertion](../model/insn_sse_int.sail)
  preserves the other destination elements and upper vector bits.
  [VEX](../model/insn_vex_imm.sail) and [EVEX](../model/insn_evex_imm.sail)
  take the other elements from vvvv and clear bits above 127. The
  [VEX word](../model/insn_vex_int.sail) and
  [EVEX word](../model/insn_evex_int.sail) forms follow the same rule.
  Flags and MXCSR are unchanged.
* VEX requires AVX. [EVEX](../model/insn_evex_forms.sail) requires
  AVX512BW for bytes and words, AVX512DQ for dwords and qwords, with
  no VL extension requirement. All forms have 128-bit vector length,
  except the MMX forms. Extracts reserve vvvv. EVEX has no writemask
  and scales disp8 by the scalar width. W is ignored for byte and word
  transfers, including the W1 aliases without separate SDM rows.
* For 16h and 22h, W1 selects a qword in 64-bit mode. In 32-bit
  compatibility mode Zen 4 raises #UD on VEX.W1 while the Xeon
  transfers a dword. Both execute EVEX.W1 as a dword transfer.
  APM Vol. 4 pp. 479 and 509 list x for VEX.W outside 64-bit mode.
  The VPINSR VEX tables on pp. 506, 509, 512 and 514 also print
  1111 for vvvv. Both hosts accept an explicit merge register.
  See [SDM-195](intel-sdm-issues.md#sdm-195),
  [SDM-196](intel-sdm-issues.md#sdm-196) and
  [SDM-197](intel-sdm-issues.md#sdm-197).

## VPINSRB regression

The VEX implementation read its r32/m8 source as r/m8.
[16-bit ModR/M decoding](../model/insn_modrm.sail) records no REX
prefix, so the [byte-register reader](../model/regs.sail) mapped
indices 4–7 to AH–BH. In protected 16-bit code both hosts ran
`C4 E3 71 20 C6 FF` with ESI = CDAB7856h and put 56h in byte 15 of
XMM0. Sail used DH, giving 00h or FFh. In 32-bit compatibility mode,
`67 C4 E3 69 20 CE FF` inserted 8Fh in XMM1 on both hosts and 34h
in Sail. W1 had the same discrepancy.

The shared `pinsrb_result` reads the low byte of a 32-bit GPR or
exactly one byte of memory. The choice depends only on the encoding.
Legacy and EVEX already read this operand correctly. PINSRW takes
the low word and KMOVB and VPBROADCASTB already read the low byte
of a GPR separately from memory.

## Evidence and limits

The [BMI tests](../kvm/kvm-tests-alu.cpp) cover every single-bit
mask, zero and full masks, aliases, disabled AVX state, L=1 and page
boundaries. [Element tests](../kvm/kvm-tests-avx-mov.cpp) exercise
every lane, ignored immediate bits, extended registers, misaligned
memory, exact page ends, crossing faults, negative compressed
displacements and reserved fields. The [16-bit runner](../kvm/test-vm86.cpp)
checks 32-bit BMI operands at the SS limit, MMX and XMM register
transfers and VM86 rejection of VEX and EVEX.

The Ryzen Threadripper 7980X and Xeon Platinum 8562Y+ each passed
2,144 element cases, 2,424 BMI boundary cases (800 for PDEP/PEXT)
and four PCONFIG cases with the integrated model at `ecbfcba`.
Decoding the inputs with iced-x86 1.21.0 confirmed all 140 combinations
of indexed form, mode and register or memory per fill. PCONFIG accounts
for two combinations with expected #UD. The rest have successful cases.
The tests omit real-address mode, #AC and AVX10-only configurations.

An earlier 16-bit run used an older generated model and failed 28
cases on AMD and 46 on Intel. Two per host were the protected-mode
VPINSRB regression. The others covered FXSAVE/FXRSTOR, x87 and MMX
state, IRET, MOVNTI, MOVDIR64B and MOVDDUP with tests newer than
the generated code. We reran all 12 slices at `ecbfcba`. All 15,490
AMD and 15,494 Intel cases passed, including all earlier failures by
name and 128 cases per host for these seven headings.
