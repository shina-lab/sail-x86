# Packed FP16 truncation and integer-to-floating conversions

Reviewed the 42 indexed forms below against Intel SDM 093 Vol. 2C
and AMD APM 4.11 Vol. 4. Each row has three vector lengths, 128,
256 and 512 bits. The memory widths in the table are bytes. The
broadcast width is also the compressed displacement scale for
broadcasts. Other loads scale disp8 by the full source size.

| SDM | APM | Instruction | EVEX map, pp, W, opcode | Source bytes | Broadcast |
| --- | --- | --- | --- | --- | --- |
| 5-107 | 941–942 | VCVTTPH2DQ | 5 F3 W0 5B | 8, 16, 32 | 2 |
| 5-109 | 943–944 | VCVTTPH2QQ | 5 66 W0 7A | 4, 8, 16 | 2 |
| 5-111 | 945–946 | VCVTTPH2UDQ | 5 NP W0 78 | 8, 16, 32 | 2 |
| 5-113 | 947–948 | VCVTTPH2UQQ | 5 66 W0 78 | 4, 8, 16 | 2 |
| 5-115 | 949–950 | VCVTTPH2UW | 5 NP W0 7C | 16, 32, 64 | 2 |
| 5-117 | 951–952 | VCVTTPH2W | 5 66 W0 7C | 16, 32, 64 | 2 |
| 5-131 | 967–968 | VCVTUDQ2PD | 0F F3 W0 7A | 8, 16, 32 | 4 |
| 5-133 | 969–970 | VCVTUDQ2PH | 5 F2 W0 7A | 16, 32, 64 | 4 |
| 5-135 | 971–972 | VCVTUDQ2PS | 0F F2 W0 7A | 16, 32, 64 | 4 |
| 5-138 | 973–974 | VCVTUQQ2PD | 0F F3 W1 7A | 16, 32, 64 | 8 |
| 5-140 | 975–976 | VCVTUQQ2PH | 5 F2 W1 7A | 16, 32, 64 | 8 |
| 5-142 | 977–978 | VCVTUQQ2PS | 0F F2 W1 7A | 16, 32, 64 | 8 |
| 5-150 | 985–986 | VCVTUW2PH | 5 F2 W0 7D | 16, 32, 64 | 2 |
| 5-152 | 987–988 | VCVTW2PH | 5 F3 W0 7D | 16, 32, 64 | 2 |

## Forms and masks

The [EVEX tables](../model/insn_evex_forms.sail) reserve vvvv
and V', permit merging and zeroing with a nonzero mask register
and reject zeroing with k0. Map 5 requires AVX512_FP16. The four
0F forms require AVX512F and the two W1 forms additionally need
AVX512DQ. Short vectors need AVX512VL. Register EVEX.b implies
512 bits for all four L'L values. It suppresses exceptions and
selects embedded rounding where applicable. Memory EVEX.b selects
the broadcast in the table.

The lane count is VL divided by the wider element size. In the
[FP16 handlers](../model/insn_evex_fp16.sail) and
[other packed conversions](../model/insn_evex_fp.sail), masking
the input prevents exceptions from inactive elements. Only active
lanes need accessible memory. Merging retains inactive destination
elements within the result. All bits above that result clear,
including bits 127:32 of an EVEX.128 VCVTUQQ2PH destination.
Arithmetic flags are unchanged.

## FP16 truncation

The [integer conversion helper](../emu-shared/x86-externals-common.cpp)
truncates toward zero before checking range. Negative one-half
therefore fits every unsigned destination, while minus one raises
invalid for all three. The signed word interval includes −32768
and excludes +32768. Every finite binary16 value fits a signed
dword. NaNs and infinities raise invalid. Masked invalid produces
the signed minimum or unsigned maximum. Valid fractional results
set PE, including a subnormal with DAZ and FTZ enabled. No denormal
exception applies. See [SDM-424](intel-sdm-issues.md#sdm-424).

Some APM prose disagrees with its encoding tables. Page 941 calls
the ZMM results doubles. Pages 943, 945 and 947 overstate source
sizes and element counts. Page 948 labels the 128-bit source of
the ZMM VCVTTPH2UQQ as YMM. The SDM lane counts and memory widths
above agree with the APM memory encodings and the Xeon tests.

## Integer sources

VCVTUDQ2PD is exact and uses exception class E5. It accepts
register EVEX.b even though the rounding direction is immaterial
([SDM-425](intel-sdm-issues.md#sdm-425)). The other instructions
in this review use E2. The conversion to single or double rounds
the integer significand once. For example, converting
2^63 + 2^39 + 1 to single under nearest-even rounds upward.
Rounding through double would lose the low bit and round down.
See [SDM-426](intel-sdm-issues.md#sdm-426) and
[SDM-427](intel-sdm-issues.md#sdm-427).

Conversion to half uses the same rounding controls. For unsigned
inputs, 65504 is exactly representable, 65519 rounds down under
nearest-even and 65520 overflows. Overflow raises both OE and PE
even when OM is clear. A signed word cannot overflow. The YMM and
ZMM prose on APM p. 969 calls the broadcast 16 bits. The table on
p. 970, the SDM and Xeon agree on a dword. See also
[SDM-428](intel-sdm-issues.md#sdm-428).

## Regression results

The [shared table](../kvm/packed-conversions.h) feeds
[Packed conversions](../kvm/kvm-tests-avx-conv.cpp) and the
[16-bit tests](../kvm/test-vm86.cpp). Using generated model
`f9a0035`, all 5,112 comparisons in the first group passed on
Threadripper 7980X and all 7,768 passed on Xeon Platinum 8562Y+.
The new rows account for the following outcomes across 32- and
64-bit modes and both register fills.

| CPU | Completed | #XM | #PF | #UD | Total |
| --- | ---: | ---: | ---: | ---: | ---: |
| AMD | 744 | 108 | 96 | 60 | 1,008 |
| Intel | 2,544 | 564 | 336 | 220 | 3,664 |

For each fill and mode, iced-x86 decoded register, ordinary memory
and broadcast examples for all 42 forms on Intel and the 12
available forms on AMD. Tests include aliases, unaligned disp8
loads, active and inactive page crossings, invalid vvvv before a
page fault, all rounding modes, masked and unmasked exceptions,
SAE and CR4.OSXMMEXCPT clear. No Sail change was needed.

Both hosts passed 1,680 protected 16-bit and VM86 comparisons in
the shared group, including 840 for these rows. Memory operands
end at the segment limit or one byte past it. VM86 rejects EVEX.
The AMD CPU lacks AVX512_FP16, so in protected mode its map 5
cases check #UD priority over #GP. The 32- and 64-bit suite
reports 2,656 unavailable FP16 cases on AMD. Only the Xeon tested
enabled FP16. AVX10-only profiles and exhaustive input enumeration
were outside this run.
