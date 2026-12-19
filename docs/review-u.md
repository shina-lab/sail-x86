# Unordered scalar compares and floating-point interleaves

These six headings cover 30 indexed forms. The references use SDM
093 Vol. 2B and APM 4.11 Vol. 4, revision 3.27 (combined PDF
pp. 2859–2874). All opcodes use the 0F map.

| SDM | APM | Instruction | Prefix and opcode | Forms |
| --- | --- | --- | --- | ---: |
| 4-733 | 791–792 | UCOMISD | 66 2E | 3 |
| 4-735 | 793–794 | UCOMISS | NP 2E | 3 |
| 4-744 | 795–797 | UNPCKHPD | 66 15 | 6 |
| 4-748 | 798–800 | UNPCKHPS | NP 15 | 6 |
| 4-752 | 801–803 | UNPCKLPD | 66 14 | 6 |
| 4-756 | 804–806 | UNPCKLPS | NP 14 | 6 |

## UCOMISD and UCOMISS

The [legacy](../model/insn_sse_fp.sail), [VEX](../model/insn_vex_fp.sail)
and [EVEX](../model/insn_evex_fp.sail) paths pass the two sources
to `simd_comi`. ModR/M.reg supplies the first source. ModR/M.r/m
supplies the second. Neither is written. Only the low 64 or 32
bits participate. Although the legacy table description on APM
p. 793 says mem64, its UCOMISS row and the opening paragraph
specify a dword. Both CPUs accepted a source in the last four
mapped bytes. See [SDM-366](intel-sdm-issues.md#sdm-366).

The [flag helper](../model/insn_simd.sail) clears OF, SF and AF.
ZF, PF and CF are 111 for unordered, 000 for greater, 001 for
less and 100 for equal. Signed zeros compare equal. An SNaN
signals invalid even with a QNaN in the other operand. A QNaN
alone gives unordered without signaling invalid, unlike
[COMISD and COMISS](review-compare.md). APM p. 793 names UCOMISD
in this rule for UCOMISS. Both precisions use the same rule.

The [comparison](../model/insn_sse_fp.sail) reports denormal
operands only for an ordered comparison with MXCSR.DAZ clear.
An unmasked exception updates MXCSR before raising #XM, or #UD
with CR4.OSXMMEXCPT clear. It leaves the input flags in place.
Register SAE suppresses the report. Memory SAE and writemasks
are invalid. Both vector prefixes reserve vvvv. VEX.W is ignored.
EVEX uses W1 for SD and W0 for SS. VEX.L = 1 completed on both
CPUs. See the [warning](intel-sdm-issues.md#sdm-367).

## UNPCKHPD, UNPCKHPS, UNPCKLPD and UNPCKLPS

Each 128-bit lane selects its high or low 64 bits independently.
For input dwords A and B, low unpack gives A0, B0, A1, B1 and
high unpack gives A2, B2, A3, B3 in increasing bit order. With
qwords, the pairs are A0, B0 or A1, B1. Legacy and VEX use
[packed_unpack](../model/insn_simd.sail). The four EVEX helpers
in [insn_evex_fp.sail](../model/insn_evex_fp.sail) concatenate
the same fields. Signaling NaNs keep every payload bit without
a SIMD exception. RFLAGS and MXCSR are unchanged. See
[SDM-368](intel-sdm-issues.md#sdm-368).

Legacy SSE or SSE2 reads the first input from the destination
and preserves its bits above 127. VEX and EVEX read the first
input from vvvv and zero bits above VL. VEX supports both XMM
and YMM with AVX alone. The [EVEX forms](../model/insn_evex_forms.sail)
require AVX512F and AVX512VL below 512 bits. They select PS with
W0 and PD with W1. Each destination element merges or zeros
independently of the others.

Legacy m128 requires 16-byte alignment with default MXCSR.
The SDM allows fetching only the relevant half while retaining
normal alignment and segment checks. Sail reads the full
operand. Vector prefixes accept unaligned data. The
[EVEX source reader](../model/insn_evex.sail) reads the entire
vector or one broadcast element, even for a zero mask. This
agrees with E4NF and the APM. The Full tuple scales disp8 by
the vector size or by the broadcast element size. A native
VUNPCKLPS broadcast of 80000180h reproduced every bit in each
odd dword on both hosts. See [SDM-369](intel-sdm-issues.md#sdm-369).

## Differential evidence

A Ryzen Threadripper 7980X and a Xeon Platinum 8562Y+ each passed
2,184 new comparisons against the models from `ecbfcba`. The
[compare cases](../kvm/kvm-tests-avx-cmp.cpp) and
[unpack cases](../kvm/kvm-tests-avx-int.cpp) include both fills.
Where outcomes differ, counts are AMD / Intel.

| Group | Completed | #UD | #NM | #GP | #PF | #XM |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Unordered comparisons | 332 / 320 | 60 / 72 | 0 | 0 | 24 | 120 |
| FP unpack | 784 / 736 | 192 / 240 | 48 | 16 | 320 | 0 |
| Protected 16-bit | 144 | 0 | 0 | 0 | 0 | 0 |
| VM86 | 24 | 120 | 0 | 0 | 0 | 0 |

The first 16-bit build mixed a newer platform header with the
older library. The compiler reported a different class layout and
the runner crashed. Rebuilding with the matching platform header
gave the [16-bit results](../kvm/test-vm86.cpp) above. Decoding
the generated programs and the two case listings with iced-x86
1.21.0 found 30 completed register forms, 30 memory forms and
12 broadcasts in each of protected 16-bit, compatibility and
64-bit mode. VM86 completed all six legacy forms with register
and memory sources and rejected the vector prefixes.

A separate probe initially expected #UD for every register unpack
with EVEX.b set, as specified by APM Vol. 4 §3.2.4. On AMD, 16 of
268 cases failed that expectation with both KVM and Sail completing.
Zen 4 ignores the bit for instructions admitting broadcast on
memory when register rounding and SAE are unavailable. The final
tests compare the entire result on AMD and require #UD on Intel.
For UCOMI, Zen 4 also ignored EVEX.z and, in compatibility mode,
an encoded V' of zero. The Xeon rejected both. With the observed
expectations all 268 probes matched per host, including length
fields, SAE, extended registers and control state. No comparison
mask or Sail rule changed.

An independent native check compared all six arithmetic flags
and MXCSR for 648 input pairs and settings per precision per
host. It crossed both signs of zero, two subnormals, two normal
values, infinity, an SNaN and two QNaNs with DAZ on and off.
The reference used integer ordering of the bit patterns with a
signed-zero equality check. Every comparison matched. These
checks are finite. Real mode was reviewed in source only. They
do not cover AVX10-only profiles, CPL3 #AC or every MXCSR setting.
