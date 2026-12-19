# ORPD, ORPS, PABS, PACK and PADD

Checked 119 [indexed forms](instruction-forms.tsv) against Intel SDM
093 [Vol. 2B pp. 4-165–170](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=173)
and [pp. 4-177–215](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=185).
The APM references below are printed pages in [AMD APM 4.11 Vol. 4](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=2436).
[Vol. 5 pp. 42–63](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=4059)
also describes the MMX packs and additions. Opcode bytes are hexadecimal
and omit the mandatory prefix and ModR/M byte.

| SDM | Forms | APM | Operation | Map and opcode |
| --- | ---: | --- | --- | --- |
| 4-165 | 6 | 368–370 | ORPD | 0F 56, 66 prefix |
| 4-168 | 6 | 371–373 | ORPS | 0F 56, no mandatory prefix |
| 4-177 | 24 | 374–382, 1233–1234 | PABSB/W/D/Q | 0F 38 1C/1D/1E/1F |
| 4-183 | 14 | 383–388 | PACKSSWB, PACKSSDW | 0F 63/6B |
| 4-191 | 6 | 389–391 | PACKUSDW | 0F 38 2B |
| 4-196 | 7 | 392–394 | PACKUSWB | 0F 67 |
| 4-201 | 28 | 395–403, 416–418 | PADDB/W/D/Q | 0F FC/FD/FE/D4 |
| 4-208 | 14 | 404–409 | PADDSB/W | 0F EC/ED |
| 4-212 | 14 | 410–415 | PADDUSB/W | 0F DC/DD |

## Decoding and common state

* The [legacy decoder](../model/insn_dispatch.sail) selects [MMX](../model/insn_mmx.sail)
  with no mandatory prefix and [XMM](../model/insn_sse_int.sail) with
  66 for packed integer opcodes with both forms. PACKUSDW requires 66
  and SSE4.1. Legacy PABS requires SSSE3 and has no Q form. The MMX PADDQ and
  the XMM packs and adds other than PACKUSDW require SSE2. Every
  modeled profile provides MMX, SSE and SSE2. The 14 MMX forms write
  the low 64 bits of a physical x87 register, set its high 16 bits
  to ones, clear TOP and mark all tags valid. The 17 legacy XMM
  forms preserve the upper bits of the corresponding ZMM register.
* The [VEX table](../model/insn_vex_dispatch.sail) allows either W
  value for all 34 forms. AVX suffices for OR and 128-bit integer
  operations. The 256-bit integer forms require AVX2. The [profiles](../model/insn_baseline.sail)
  with YMM support provide both. The [EVEX table](../model/insn_evex_forms.sail)
  gives 54 forms, three widths per operation. These require AVX512F
  state and, below 512 bits, AVX512VL. OR uses DQ, all packs and
  byte/word arithmetic use BW, and dword/qword PABS and PADD use F.
  EVEX.W selects dwords at zero and qwords at one. The packs from
  dwords require W0. W is ignored for byte and word inputs.
* ModR/M.reg selects the destination. ModR/M.r/m selects the last
  input, a register or memory. Except for unary PABS, the first input
  is the old destination for legacy encodings and vvvv for VEX or
  EVEX, extended by V′ in 64-bit EVEX code. Both extended encodings
  clear all bits above VL. [EVEX masking](../model/insn_evex.sail)
  merges the old destination or supplies zero per output element.
  All operations leave RFLAGS and MXCSR unchanged.

## ORPD and ORPS

[Legacy SSE2 and SSE](../model/insn_sse_fp.sail), [VEX](../model/insn_vex_fp.sail)
and [EVEX](../model/insn_evex_fp.sail) use bitwise OR. Even signaling
NaNs and subnormal inputs with all SIMD exceptions unmasked leave
MXCSR unchanged. EVEX uses a 64-bit element for PD and 32 bits for PS
for both masking and broadcast. VORPD with seven readable bytes at
a page boundary faults when any active element requests a broadcast
([SDM-172](intel-sdm-issues.md#sdm-172)). APM p. 372 calls the four
ORPS inputs double precision. The description on p. 371 and the
32-bit EVEX mask and broadcast agree with the SDM.

## PABS

[VEX](../model/insn_vex_arith.sail) and [EVEX](../model/insn_evex_arith.sail)
reserve vvvv. Violating it gives #UD before the operand load.
VPABSQ is EVEX only. [PU_Abs](../model/insn_simd.sail) computes the
unsigned magnitude of each signed input by XOR and subtraction of
the sign mask. The most negative input keeps its bit pattern.
Only VPABSD and VPABSQ allow broadcasts. The two hosts agreed on
the MMX results including the forms missing from the SDM operation
([SDM-173](intel-sdm-issues.md#sdm-173)).

APM pp. 375, 378 and 381 omit 66 from the XMM encodings. Without
66, both CPUs updated MMX state. With 66, both updated XMM. Page
374 gives conflicting 32-bit and 8-bit mask granularities for
VPABSB and describes only 32 bytes for ZMM. Both CPUs applied the
mask to 64 individual bytes at VL=512. Page 377 lists AVX512BW
for VPABSD. Sail follows the SDM's AVX512F. Both hosts provide BW,
so execution alone cannot distinguish those two feature requirements.

## PACK

Each pack narrows signed inputs. [sat_s and sat_su](../model/branchless.sail)
clamp to the signed or unsigned destination range before truncation.
For a 64-bit MMX result the old destination supplies the low half and
the other input supplies the high half. [packed_pack](../model/insn_simd.sail)
uses the same ordering independently in each 128-bit lane of the
wider forms. [VPACKUSDW](../model/insn_evex_arith.sail) builds the
complete result before applying the mask. A test with 32 distinct
in-range words checks the indices on pp. 4-193–195
([SDM-174](intel-sdm-issues.md#sdm-174),
[SDM-175](intel-sdm-issues.md#sdm-175)).

The APM support tables on pp. 384, 386, 390 and 392 label the AVX2
256-bit row EVEX. The encoding tables and SDM give AVX2 to VEX.256.
Page 392 also labels the AVX512VL and BW row for 256 bits VEX.
Page 390 gives VEX.L=0 for both vector lengths of VPACKUSDW. Both
hosts used 128 bits for `C4 E2 71 2B C2` and 256 for `C4 E2 F5 2B C2`.
These cases also vary W, which the encoding tables mark as ignored.

## PADD

[PB_Add](../model/insn_simd.sail) wraps each sum independently. For
signed saturation [sat_add_s](../model/branchless.sail) forms a signed
sum one bit wider, detects overflow from the top two bits and selects
the appropriate endpoint. For unsigned saturation sat_add_u extends
the carry across all result bits. [VEX](../model/insn_vex_int.sail)
and [EVEX](../model/insn_evex_int.sail) use the same element helpers
as MMX and XMM. Only VPADDD and VPADDQ allow broadcasts. APM p. 401
gives a 215-bit VPADDQ entry where the opcode table on p. 402 gives
512 bits. All elements participate in addition, including the middle
and last elements affected by
[SDM-176](intel-sdm-issues.md#sdm-176),
[SDM-177](intel-sdm-issues.md#sdm-177) and
[SDM-178](intel-sdm-issues.md#sdm-178).

## Exceptions and evidence

[Control checks](../model/exceptions.sail) precede data access.
CR0.TS causes #NM. CR0.EM causes #UD for MMX and legacy XMM.
VEX and EVEX reached an unmapped page with EM set on both hosts.
Legacy XMM requires CR4.OSFXSR, while MMX can execute without it.
With CR0.NE set and an x87 divide by zero pending, MMX raised #MF
before a data #PF. The XMM forms raised #PF. VEX and EVEX require
CR4.OSXSAVE and XCR0 bits 2:1, with EVEX also requiring bits 7:5.
Legacy XMM loads require 16-byte alignment with MXCSR.MM clear.

SDM Vol. 2A Tables 2-51 and 2-52 distinguish element-wise E4
operations from E4NF packs. OR, PABS and PADD suppress masked
memory faults. The packs require the whole operand even if all
result elements are masked off. The same distinction applies to
broadcasts of a single dword. Both hosts agreed on these cases.

The [shared table](../kvm/packed-arithmetic.h) drives both runners.
Counts are per host for the Ryzen Threadripper 7980X and Xeon Platinum
8562Y+, including both register fills. All comparisons passed.

| Runner | Comparisons | Coverage |
| --- | ---: | --- |
| [Packed arithmetic](../kvm/kvm-tests-avx-int.cpp) | 2,872 | In each of 32-bit compatibility and 64-bit modes, iced-x86 decoded all 119 register forms, 119 memory forms and 24 broadcasts in successful cases. Additional cases check saturation, lane order, merging, zeroing, page boundaries and reserved fields. |
| [Packed controls](../kvm/kvm-tests-avx-int.cpp) | 1,056 | Each opcode at the shortest vector length of each encoding, with an unmapped operand and the state checks above. |
| [16-bit runner](../kvm/test-vm86.cpp) | 952 | Register and `[DI]` forms in 16-bit protected mode and VM86. In VM86 the legacy forms execute and VEX and EVEX raise #UD. |

A separate Sail SMT run with Z3 found no counterexample in twelve
fixed-width specializations of the current branchless helpers. These
compare absolute value at four widths, signed and unsigned saturation
of byte and word sums, and the four narrowing operations against
integer arithmetic and clipping. Sail 0.20.1 could not translate the
polymorphic helpers directly. The specializations cover individual
elements only. Neither that check nor the KVM cases exhaust address
forms, register aliases, feature profiles or exception combinations.
The model does not expose an AVX10-only configuration.
