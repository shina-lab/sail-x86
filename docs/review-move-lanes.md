# Lane moves, sign masks, streaming transfers and scalar moves

Checked the 101 forms on SDM 093 Vol. 2B pp. 4-72–98 and 4-108–119
against APM 4.11 Vol. 3 pp. 253–258, Vol. 4 pp. 302–325 and 332–344,
and Vol. 5 pp. 36–37. The MOVSD here is the SSE2 instruction.
The string move has a separate review entry. All 18 instructions
preserve RFLAGS and MXCSR. Copying a signaling NaN leaves its bits
intact even when invalid is unmasked.

## MOVHLPS, MOVLHPS, MOVHPD, MOVHPS, MOVLPD and MOVLPS

The [legacy](../model/insn_dispatch.sail), [VEX](../model/insn_vex_dispatch.sail)
and [EVEX](../model/insn_evex_forms.sail) decoders distinguish register
and memory sources before accessing an operand. All forms use XMM.
EVEX requires AVX512F, W0 for PS or W1 for PD, and disallows masking.
The 30 rows consist of the following groups.

* For register sources and no mandatory prefix, 0F 12 copies the
  high quadword to the low half and 0F 16 copies the low quadword
  to the high half. Both forms have three encodings.
* For memory sources, these opcodes load a quadword into the low
  or high half respectively. Opcodes 13h and 17h store that half.
  The 66h forms operate on one double and the unprefixed forms on
  two singles. Each direction has three encodings per mnemonic.
  Both EVEX tuple types scale disp8 by eight. Stores reserve vvvv.

[Legacy SSE](../model/insn_sse_fp.sail) preserves the other half and
bits above XMM. [VEX](../model/insn_vex_fp.sail) and
[EVEX](../model/insn_evex_fp.sail) take the other half from the
register named by vvvv and clear bits above XMM. The manuals'
operations agree. See [SDM-148](intel-sdm-issues.md#sdm-148) for
two operand table errors.

## MOVMSKPD and MOVMSKPS

Opcode 0F 50 accepts only register sources. The 66h form extracts
bits 63 and 127, the unprefixed form bits 31, 63, 95 and 127.
The lowest element supplies bit zero. VEX.256 also extracts the
upper half of YMM. The VEX encoding reserves vvvv. Across the
12 indexed rows the legacy and VEX handlers write a zero-extended
mask via the dword GPR path. W does not change its bits. Six r64
rows apply only in 64-bit mode. APM Vol. 3 pp. 255–256 mentions
SSE2 for MOVMSKPS. Vol. 4 p. 316 and the SDM table give SSE.
See [SDM-149](intel-sdm-issues.md#sdm-149).

## MOVNTDQ, MOVNTDQA, MOVNTI, MOVNTPD, MOVNTPS and MOVNTQ

The 24 packed forms use an aligned memory operand the size of
the vector. Each has legacy XMM, VEX XMM/YMM and EVEX XMM/YMM/ZMM
encodings. No EVEX mask is allowed. VEX and EVEX reserve vvvv.
Short EVEX forms require AVX512VL and AVX512F. The legacy
form of 66 0F 38 2A requires SSE4.1. VEX.256 requires AVX2.
APM Vol. 4 p. 320 repeats EVEX.128 in the feature list but
p. 321 includes EVEX.256.

* MOVNTDQA is the load. The [legacy](../model/insn_sse_int.sail)
  handler preserves bits above XMM. [VEX](../model/insn_vex_arith.sail)
  and [EVEX](../model/insn_evex_perm.sail) clear above VL.
* MOVNTDQ (66 0F E7) and MOVNTPD/PS (66 or NP 0F 2B) store exactly
  VL bits. The [VEX](../model/insn_vex_int.sail) and
  [EVEX](../model/insn_evex_int.sail) integer stores and the FP
  stores check alignment before writing. Misalignment raises
  #GP(0) for both loads and stores. See [SDM-150](intel-sdm-issues.md#sdm-150)
  and [SDM-151](intel-sdm-issues.md#sdm-151).
* Removing 66h from 0F E7 selects [MOVNTQ](../model/insn_mmx.sail).
  It takes the low 64 bits of a physical MMX register, accepts
  unaligned memory, checks pending x87 exceptions and uses MMX
  tag handling. F2/F3 0F 2B select the AMD MOVNTSD and MOVNTSS
  stores where SSE4a is enabled. The [SSE4A tests](../kvm/kvm-tests-sse.cpp)
  exercised both on the Threadripper.

[MOVNTI](../model/insn_baseline.sail) has two widths. The old
handler used the normal operand size. In a 16-bit code segment it
therefore wrote only 3412h for EAX=78563412h. At DI=FFFDh the check
of the last byte also missed a #GP(0). On both processors,
`0F C3 05` writes four bytes, the store at FFFCh succeeds and the
store at FFFDh faults. Adding 66h gives #UD in either case.
Selecting 32 or 64 solely by REX.W fixes both failures. The related
MOVNTQ and packed paths already use fixed or vector widths.
See [SDM-152](intel-sdm-issues.md#sdm-152).

## MOVSD and MOVSS

The 20 forms use F2 and F3 respectively. Each has two legacy rows,
four VEX rows and four EVEX rows. Opcodes 10h and 11h exchange
the ModRM roles. With registers, the low element comes from r/m
for 10h and reg for 11h. Legacy preserves all higher bits.
VEX and EVEX take the remaining XMM bits from vvvv and clear
above XMM. Memory forms reserve vvvv. Loads clear the rest of
XMM and VEX/EVEX also clear above it. Stores access only the
low element.

[EVEX scalar writes](../model/insn_evex.sail) apply k[0] to the
low element alone. A clear bit suppresses a memory access while
still applying the register merge or zeroing and upper-bit rules.
Memory destinations reject zeroing. See
[SDM-153](intel-sdm-issues.md#sdm-153) and
[SDM-154](intel-sdm-issues.md#sdm-154).

## MOVSHDUP and MOVSLDUP

F3 0F 16 duplicates each odd dword and F3 0F 12 each even dword
within its original pair. Both have six forms. Legacy SSE3
preserves above XMM and uses the [legacy alignment check](../model/insn_modrm.sail).
VEX and EVEX allow unaligned memory, reserve vvvv and clear above
VL. EVEX masks the resulting dwords independently. The full source
is read even with k1=0, consistent with type E4NF.nb and APM
Vol. 4 pp. 336 and 339. Masking every output still gives #PF
when the source extends one byte beyond the last mapped page.

## Evidence and limits

On a Threadripper 7980X and Xeon Platinum 8562Y+, the
[32- and 64-bit tests](../kvm/kvm-tests-avx-mov.cpp) passed all
1,698 comparisons per CPU with both register fills combined.
Lane moves contributed 360, Move masks 36, Streaming moves 414,
Scalar moves 400 and Duplicate moves 488. Decoding the nonfaulting
inputs with the inventory decoder found all 101 forms in 64-bit
mode and all 94 applicable forms in compatibility mode per fill.
MOVNTQ uses a preceding MOVD to initialize MM2.

The [16-bit tests](../kvm/test-vm86.cpp) use DS:[DI] for reads,
a writable stack segment for vector stores and both ModRM
directions for register scalar moves. In virtual-8086 mode VEX
and EVEX raise #UD. The 18 instructions contributed 230 comparisons
in protected mode and 230 in virtual-8086 mode per CPU. Before
the MOVNTI fix 12 of the 24 MOVNTI cases failed per CPU. All
436 other comparisons passed. The normal inputs cover all 94
forms in protected mode and all 24 legacy forms in virtual-8086
mode. See the [combined test record](review-runs.md) for runs
with the correction.

The [CPUID model](../model/insn_baseline.sail) always advertises
MMX, SSE and SSE2. Its YMM profiles support AVX and AVX2 together.
The [SIMD checks](../model/exceptions.sail) apply OSFXSR to
legacy XMM, EM to legacy XMM and MMX, and TS to all SIMD forms.
MOVNTI is independent of those controls. The [CR0 tests](../kvm/kvm-tests-cr0.cpp)
confirm that TS allows MOVNTI and that MOVNTDQA raises #NM before
an unmapped read. VEX and EVEX also check OSXSAVE and enabled
XCR0 components. This pass sampled invalid encodings before
unmapped operands. It did not enumerate control bit combinations
or test CPL3 #AC, AVX10-only configurations, cache policy, write
combining or interprocessor ordering.
