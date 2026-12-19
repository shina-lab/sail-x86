# Packed conversions to and from FP16

These 13 headings cover 46 [indexed forms](instruction-forms.tsv).
The SDM pages are in revision 093 Vol. 2C. The APM column gives PDF
pages in revision 4.11 Vol. 4. Counts run from the shortest to the
longest supported vector. Memory widths are in bytes, before broadcast.

| SDM | Instruction | APM | Map and opcode | Lanes | Memory | Forms |
| --- | --- | ---: | --- | --- | --- | ---: |
| 5-30 | VCVTDQ2PH | 2928 | 5 W0 5B | 4/8/16 | 16/32/64 | 3 |
| 5-40 | VCVTPD2PH | 2944 | 66 5 W1 5A | 2/4/8 | 16/32/64 | 3 |
| 5-50 | VCVTPH2DQ | 2952 | 66 5 W0 5B | 4/8/16 | 8/16/32 | 3 |
| 5-52 | VCVTPH2PD | 2954 | 5 W0 5A | 2/4/8 | 4/8/16 | 3 |
| 5-54 | VCVTPH2PS | 2956 | 66 0F38 W0 13 | 4/8/16 | 8/16/32 | 5 |
| 5-54 | VCVTPH2PSX | 2956 | 66 6 W0 13 | 4/8/16 | 8/16/32 | 3 |
| 5-58 | VCVTPH2QQ | 2960 | 66 5 W0 7B | 2/4/8 | 4/8/16 | 3 |
| 5-60 | VCVTPH2UDQ | 2962 | 5 W0 79 | 4/8/16 | 8/16/32 | 3 |
| 5-62 | VCVTPH2UQQ | 2964 | 66 5 W0 79 | 2/4/8 | 4/8/16 | 3 |
| 5-64 | VCVTPH2UW | 2966 | 5 W0 7D | 8/16/32 | 16/32/64 | 3 |
| 5-66 | VCVTPH2W | 2968 | 66 5 W0 7D | 8/16/32 | 16/32/64 | 3 |
| 5-68 | VCVTPS2PH | 2970 | 66 0F3A W0 1D ib | 4/8/16 | 8/16/32 store | 5 |
| 5-72 | VCVTPS2PHX | 2970 | 66 5 W0 1D | 4/8/16 | 16/32/64 | 3 |
| 5-83 | VCVTQQ2PH | 2983 | 5 W1 5B | 2/4/8 | 16/32/64 | 3 |

## Encoding and arithmetic checks

[VCVTPH2PS](../model/insn_vex_arith.sail) and
[VCVTPS2PH](../model/insn_vex_imm.sail) each have two VEX lengths
with F16C and three EVEX lengths with AVX-512F. The remaining 36
forms use [EVEX maps 5 and 6](../model/insn_evex_fp16.sail) with
AVX-512 FP16. Short EVEX vectors also require AVX-512VL.
The [EVEX form checks](../model/insn_evex_forms.sail) distinguish
broadcast from register SAE or embedded rounding. The broadcast
size is the source element width. VCVTPS2PH reverses the usual
ModR/M direction, takes imm8 and allows a memory destination.
VCVTPS2PHX takes its source from r/m. The X forms support broadcasts.

The [conversion helpers](../emu-shared/x86-externals-common.cpp)
round to the target width and track sticky status. Masked invalid
integer conversions return the signed minimum or unsigned maximum.
The destination mask selects individual results, including the
narrowed halfwords. Inactive inputs contribute no exception, and
register bits above the packed result clear even with merging.
[VCVTPS2PH](../model/insn_evex_imm.sail) selects MXCSR.RC when
imm8 bit 2 is set, otherwise bits 1:0 supply the mode. Bits 7:3
are ignored. FTZ does not flush FP16 results. VCVTPH2PS ignores
DAZ and converts subnormals without DE. VCVTPH2PSX and VCVTPH2PD
set DE on an active subnormal, even with DAZ. On the Xeon a register
input of 0001h with DM clear raised #XM for those two forms.

Several APM descriptions conflict with the encoding tables. On p. 2928
VCVTDQ2PH takes a dword broadcast and produces 64/128/256 result bits.
The prose gives a 16-bit broadcast. On p. 2944 the longest VCVTPD2PH
converts eight doubles to eight halves in XMM. The description says
sixteen halves. On p. 2952 the 512-bit VCVTPH2DQ consumes sixteen
halves, despite the reference to 32-bit integer inputs. On p. 2960
VCVTPH2QQ produces 2/4/8 qwords, half the stated counts. On p. 2970
the claim that VCVTPS2PHX always uses MXCSR.RC misses the register
form with embedded rounding on p. 2972. The SDM operations and Xeon
results agree on each point. See [SDM-394](intel-sdm-issues.md#sdm-394),
[SDM-395](intel-sdm-issues.md#sdm-395),
[SDM-396](intel-sdm-issues.md#sdm-396) and
[SDM-397](intel-sdm-issues.md#sdm-397).

## VCVTPS2PH status and store priority

Native VEX and EVEX checks repeated the [earlier subnormal
observation](intel-sdm-issues.md#reviewed-and-set-aside) on a Ryzen
Threadripper 7980X and Xeon Platinum 8562Y+. For an input dword of 1
and initial MXCSR 1780h, both took #XM. The saved values were 1792h
on AMD and 17B2h on Intel. With initial 0F80h both saved 0FB2h.
The Xeon sets PE as specified on p. 5-68. With DAZ and all exception
masks set both left 1FC0h unchanged. The existing
[status calculation](../model/insn_simd.sail) covers the difference.

For a store starting two bytes before an inaccessible page, lane 0
held 1.0 and lane 1 held a signaling NaN. Independent Linux signal
frames confirmed the KVM results for VEX, EVEX and EVEX with k1 = 3.

| Initial MXCSR | Ryzen vector and saved MXCSR | Xeon vector and saved MXCSR |
| --- | --- | --- |
| 1F84h | #PF, 1F84h | #PF, 1F85h |
| 1F04h | #PF, 1F04h | #XM, 1F05h |

The old model reported SIMD exceptions before checking the destination
on both profiles. The [shared store check](../model/insn_vex_imm.sail)
now checks write access first on AMD. It uses the
[masked store check](../model/insn_simd.sail) when a writemask is
encoded. With k1 = 1 both the invalid conversion and the page fault
disappear. A noncanonical destination also precedes #XM on AMD.
For k1 = 3 with invalid masked, Intel reported the last enabled
byte in CR2, one byte into the new page. AMD reported the page start.
The shared masked-store address correction covers the Intel case.
The new control flow depends on the vendor profile and operand encoding.

## Test results

The [long-mode tests](../kvm/kvm-tests-avx-fp16.cpp) include
compatibility mode, aliasing, all rounding modes, SAE, masking,
disp8 scaling, exact page ends, broadcast widths and decoding faults.
The [16-bit tests](../kvm/test-vm86.cpp) exercise all 46 encodings
in protected mode and VM86 with both initial fills. The shared
[opcode list](../kvm/packed-half.h) gives each form's memory width.
AMD lacks AVX-512 FP16. The long-mode harness filters those 36 forms
there. The 16-bit tests explicitly check #UD for them. The Xeon
runs their arithmetic. VM86 rejects every VEX and EVEX encoding.

A10 (`f9a0035`) with the new cases gave these pre-fix counts.

| Test | Ryzen passed | Xeon passed |
| --- | ---: | ---: |
| Packed half conversion | 368/384 | 2,022/2,028 |
| VCVTPS2PH store faults | 68/132 | 126/132 |
| Protected 16-bit and VM86 | 542/572 | 572/572 |
| Existing F16C status and load | 50/50 | 50/50 |

Every difference involved VCVTPS2PH. The 110 AMD failures involved
early MXCSR changes or #XM taking precedence over #PF or #GP. The
12 Intel differences were the masked CR2 case. The A10 model-only
run passed all 572 vector checks. An initial 16-bit probe expected
a write to succeed through a readable code segment. Ten such cases
on each host faulted. The final tests retain these as expected #GP
and add a writable data segment.

Separate A10 priority probes varied the enabled SIMD exception,
mask and distance to the unmapped page. They gave 132 differences
in 360 on AMD and four in 360 on Intel. With noncanonical addresses
all 360 differed on AMD and all matched on Intel. These probes
reproduced the status, vector and CR2 issues above. A W1 probe of the
four PH/PS conversion instructions gave #UD in 40/40 cases on AMD
and 64/64 on Intel. The Sail type check passed with the shared
masked-store change.

## Verification after both store corrections

A11 (`0a867ac9`) passed all focused checks with the same inputs.
The differential harness compared MXCSR and CR2 without any mask
changes. The 16-bit runner used the matching A11 headers and system
library. Its model-only pass also succeeded in all 572 cases.

| Test | Ryzen passed | Xeon passed |
| --- | ---: | ---: |
| Packed half conversion | 384/384 | 2,028/2,028 |
| VCVTPS2PH store faults | 132/132 | 132/132 |
| Protected 16-bit and VM86 | 572/572 | 572/572 |
| Independent page-fault priority probe | 360/360 | 360/360 |
| Independent noncanonical address probe | 360/360 | 360/360 |
| Independent W1 probe | 40/40 | 64/64 |
