# VFIXUPIMM

Reviewed all eight indexed forms against Intel SDM 093 Vol. 2C
pp. 5-191–206 and AMD APM 4.11 Vol. 4 pp. 1024–1032.

| SDM | APM | Instruction | EVEX.66.0F3A | Lanes | Memory bytes | Broadcast bytes |
| --- | --- | --- | --- | --- | --- | --- |
| 5-191 | 1024–1026 | VFIXUPIMMPD | W1 54 | 2, 4, 8 | 16, 32, 64 | 8 |
| 5-195 | 1027–1028 | VFIXUPIMMPS | W0 54 | 4, 8, 16 | 16, 32, 64 | 4 |
| 5-199 | 1029–1030 | VFIXUPIMMSD | W1 55 | 1 | 8 | None |
| 5-203 | 1031–1032 | VFIXUPIMMSS | W0 55 | 1 | 4 | None |

## Operands

All forms require AVX512F. The 128- and 256-bit packed forms
also need AVX512VL. The [EVEX checks](../model/insn_evex_forms.sail)
allow scalar L'L values 0, 1 and 2 with EVEX.b clear. L'L=3
is reserved even for LLIG (APM Vol. 4 §3.2.4). Register EVEX.b
selects SAE and implies 512 bits for packed operations. Memory
EVEX.b selects a broadcast on packed forms and gives #UD on
scalar forms. The memory width above scales disp8.

The [immediate handler](../model/insn_evex_imm.sail) reads the
old destination from ModRM.reg, data from EVEX.vvvv/V' and a
response table from ModRM.r/m. Only the low dword of each table
element selects responses, even though the double-precision
forms read a complete qword. For scalar forms only mask bit 0
matters. The rest of XMM comes from the data source. Each
inactive result element merges or zeroes and all bits above the
vector width clear. No arithmetic flags change.

## Classification, responses and exceptions

After DAZ, class j selects table bits 4j through 4j+3.
The [single and double helpers](../emu-shared/x86-externals-common.cpp)
classify raw encodings without quieting a signaling NaN or raising
a denormal exception. The immediate selects reports independently
of the table.

| j | Class | imm8 bit for IE | imm8 bit for ZE |
| ---: | --- | ---: | ---: |
| 0 | Quiet NaN | — | — |
| 1 | Signaling NaN | 4 | — |
| 2 | Either zero | 1 | 0 |
| 3 | +1 | 3 | 2 |
| 4 | Negative infinity | 5 | — |
| 5 | Positive infinity | 7 | — |
| 6 | Other negative | 6 | — |
| 7 | Other positive | — | — |

Responses 0 and 1 select the old destination and the processed
data respectively. Response 2 constructs a quiet NaN from the
data. For the tested patterns both hosts preserved the sign and
fraction while setting the exponent and quiet bit. The exact
payload for a finite source is an observation. Response 3 returns
the indefinite quiet NaN. Responses 4 through 6 select negative,
positive or input-signed infinity. Responses 7 through 15 give
−0, +0, −1, +1, ½, 90, π/2, maximum finite and its negative.

DAZ converts a negative subnormal to negative zero. With DAZ clear
it selects class 6 and imm8 bit 6 can request invalid. Zero and
+1 can each request IE and ZE together. On both CPUs unmasking
either reported exception gives #XM, or #UD if CR4.OSXMMEXCPT
is clear. A trap leaves the destination intact even if the sticky
flag was already set. [The EVEX write path](../model/insn_evex.sail)
drops flags from inactive elements. SAE also suppresses status
updates. For the discrepancies in the SDM see
[SDM-456](intel-sdm-issues.md#sdm-456),
[SDM-457](intel-sdm-issues.md#sdm-457),
[SDM-458](intel-sdm-issues.md#sdm-458),
[SDM-459](intel-sdm-issues.md#sdm-459),
[SDM-460](intel-sdm-issues.md#sdm-460) and
[SDM-461](intel-sdm-issues.md#sdm-461).

## Regression results

On Threadripper 7980X and Xeon Platinum 8562Y+ the
[VFIXUPIMM category](../kvm/kvm-tests-avx-special.cpp) passed
1,192 cases per host against the generated model at `0a867ac9`.
There were 736 completions, 272 #XM, 112 #UD and 72 #PF.
Both hosts also passed 2,690 variants generated from these cases.
The first test draft expected scalar L'L=3 to execute without
SAE. Both processors and Sail rejected it, consistent with the
APM. The final tests require #UD before an operand fault.

For each fill and each of 32- and 64-bit execution, iced-x86
decoded register and memory examples of all eight keys, six
broadcasts and four SAE forms. The packed cases exercise all
128 class/response combinations at both precisions. Other probes
include aliases, each immediate bit, old sticky flags, unaligned
disp8 loads, masked page crossings and a table #PF before an
unmasked floating-point exception. The [16-bit suite](../kvm/test-vm86.cpp)
passed 216 cases per host, checking register forms, the segment
limit and VM86 #UD. No model change was needed. AVX10-only
profiles and exhaustive NaN payloads were outside this run.
