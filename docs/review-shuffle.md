# Packed OR, prefetch hints, byte sums, shuffles and sign controls

The ten entries on SDM 093 Vol. 2B pp. 4-411–440 cover 62 forms.
Cross-checked them against APM 4.11 Vol. 3 pp. 293–296, Vol. 4
pp. 620–643 and 1543–1546, and Vol. 5 pp. 162–167. These instructions
preserve RFLAGS and MXCSR.

## POR

The ten 0F EB forms include MMX, 66h SSE2, two VEX lengths and
six EVEX forms. Legacy uses the old destination as the first input.
VEX and EVEX use vvvv. The second input is r/m. In each active
element every output bit is the OR of the corresponding input bits.
See [SDM-222](intel-sdm-issues.md#sdm-222).

[EVEX VPORD and VPORQ](../model/insn_evex_int.sail) use W to
choose dword or quadword elements, including the mask granularity
and optional memory broadcast. Both require AVX512F and, for short
vectors, AVX512VL. With one element mapped at the end of a page,
k1=1 succeeds and k1=2 faults for a vector source. A broadcast
accesses just that first element. An empty mask suppresses the
access in either case.

## PREFETCHh and PREFETCHW

The six 0F 18 rows use ModRM.reg to select NTA, T0, T1, T2,
IT1 or IT0. The last two use /6 and /7 as listed in both
manuals, including APM Vol. 3 p. 295. Neither test CPU advertises
PREFETCHI. See [SDM-223](intel-sdm-issues.md#sdm-223). The seventh
row uses 0F 0D /1 for PREFETCHW. AMD also defines /0 as PREFETCH
and treats the remaining memory forms as synonyms of /0.

The [decoder](../model/insn_baseline.sail) consumes the operand
address without issuing a data read. Both hosts completed the
memory forms even with an unmapped target, a noncanonical address
in 64-bit mode or an address beyond the segment limit in 16-bit
code. LOCK raises #UD. These checks included reserved hint fields.

Previously Sail also accepted every register form of 0F 0D.
APM Vol. 3 pp. 293–294 requires #UD for ModRM.mod=11. The
Threadripper raised #UD for all eight hint fields and the Xeon
treated them as reserved NOPs (SDM Vol. 3B §25.15). For the
related 0F 18 opcode both hosts accepted all eight register
forms. Independent native probes in 64-bit mode agreed with KVM.
The fix tests the vendor and encoding alone. The
[variant generator](../kvm/kvm-variants.cpp) now includes
register variants for 0F 0D on both vendors.

## PSADBW

The seven 0F F6 forms use MMX, 66h SSE2, VEX or EVEX with
AVX512BW. The [shared helper](../model/branchless.sail) computes
unsigned absolute differences using a widened subtraction. Each
group of eight consecutive bytes produces one zero-extended
quadword with a maximum of 2040. For zero and byte groups filled
with FFh through F8h in descending order, both CPUs return
2040, 2032, 2024, 2016, 2008, 2000, 1992 and 1984 in ascending
quadword order. This distinguishes the result from the reversed
pair of sums on APM Vol. 4 p. 622 and from the reused lower sums
in [SDM-224](intel-sdm-issues.md#sdm-224). The EVEX forms forbid
a broadcast and a writemask. A nonzero mask field raised #UD
before an unmapped memory read.

## PSHUFB

All seven 0F 38 00 forms test the high bit of each control byte
to zero its result. The [MMX operation](../model/insn_mmx.sail)
uses the low three bits as the index. The
[128-bit helper](../model/branchless.sail) uses the low four.
The remaining bits have no effect. Each group of 16 bytes in
a wider register is shuffled independently. The
[EVEX operation](../model/insn_evex_perm.sail) applies byte masks
after reading the full control vector.

## PSHUFD, PSHUFHW, PSHUFLW and PSHUFW

0F 70 ib selects the first three operations with 66h, F3h and
F2h respectively. Each has six forms. The unprefixed encoding
selects the single MMX PSHUFW form. Even with REX.R set, the
destination remains an MMX register on both hosts. See
[SDM-227](intel-sdm-issues.md#sdm-227).

[The lane helper](../model/insn_simd.sail) partitions the immediate
into four two-bit selectors from low to high. The same immediate
applies to every 128-bit lane. The tests reverse the selected
elements with 1Bh and repeat element 1 with 55h. PSHUFHW and
PSHUFLW copy the untouched half of each lane from the source.
EVEX masks every destination word, including those copied.
VPSHUFD masks dwords and can broadcast one memory dword.
See [SDM-225](intel-sdm-issues.md#sdm-225) and
[SDM-226](intel-sdm-issues.md#sdm-226).

VEX and EVEX immediate shuffles reserve vvvv. EVEX VPSHUFD
requires AVX512F and W0. The byte and word shuffles require
AVX512BW. All short EVEX forms also require AVX512VL. As
specified by E4NF and E4NF.nb, [EVEX shuffles](../model/insn_evex_int.sail)
read the memory operand even with every mask bit clear. An
unmapped vector, or scalar in the broadcast case, raised #PF
with k1=0 for every applicable length.

## PSIGNB, PSIGNW and PSIGND

The twelve forms use 0F 38 08, 09 or 0A for bytes, words or
dwords. Each has MMX and XMM forms with SSSE3 and two VEX
lengths. The [sign helper](../model/branchless.sail) masks out
zero controls and conditionally negates the data with XOR and
subtraction. A positive control preserves the data. Negation
wraps at the element width, so the signed minimum maps to itself.
The VPSIGNB row on APM Vol. 4 p. 639 repeats xmm2 for both inputs.
The tests use distinct registers for data and sign control as in
the [VEX decoder](../model/insn_vex_arith.sail).
See [SDM-228](intel-sdm-issues.md#sdm-228).

## Shared checks and evidence

[Legacy XMM](../model/insn_sse_int.sail) preserves bits above
XMM. VEX and EVEX clear above VL. VEX.128 requires AVX and
VEX.256 requires AVX2. The [MMX path](../model/insn_mmx.sail)
uses the physical MMX registers and x87 tags. The
[shared tests](../kvm/shuffle-forms.h) stage MMX inputs with
MOVDQ2Q and copy the result to XMM3 with MOVQ2DQ. In virtual-8086
mode, VEX and EVEX fault before the packed operation.

With the default MXCSR, a one-byte misalignment produced #GP(0)
for legacy XMM memory sources and succeeded for MMX, VEX and
EVEX on both CPUs. The [alignment helper](../model/insn_modrm.sail)
also allows AMD's MXCSR.MM relaxation per APM Vol. 1 pp. 120–121.
The legacy #GP entries in APM Vol. 4, for example p. 621, appear
to reverse the polarity of MM. This pass did not vary MM, test
CPL3 #AC, enumerate all control registers or measure cache policy,
timing, ordering or the optional PTE dirty update for PREFETCHW.

Decoding the normal inputs yielded all 126 register, memory
and broadcast alternatives in each of protected 16-bit,
compatibility and 64-bit modes. Virtual-8086 mode covered the
39 legacy alternatives across 23 keys. The counts below include
both register fills on the Threadripper 7980X and Xeon Platinum
8562Y+ before the 0F 0D fix.

| KVM suite | AMD passed | Intel passed |
| --- | ---: | ---: |
| [Packed shuffles](../kvm/kvm-tests-avx-int.cpp), 32/64 | 1,562 / 1,562 | 1,562 / 1,562 |
| [Packed tests](../kvm/test-vm86.cpp), 16-bit and VM86 | 476 / 476 | 476 / 476 |
| [Prefetch hints and PREFETCHW](../kvm/kvm-tests-hints.cpp), 32/64 | 292 / 324 | 324 / 324 |
| [Hints](../kvm/test-vm86.cpp), 16-bit and VM86 | 224 / 256 | 256 / 256 |

All 64 differences were AMD register forms of 0F 0D. After the
correction both hosts passed all 1,886 comparisons in 32/64-bit
code and all 732 in protected 16-bit and virtual-8086 code.
