# AMD extensions from 3DNow! through RDPRU

These ten groups cover 209 [form keys](instruction-forms.tsv).
Page numbers refer to the combined [AMD APM 4.11](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf).
The feature bits below use extended CPUID leaf 80000001h unless
otherwise indicated.

## Disabled extensions

The [model](../model/insn_baseline.sail) leaves the following
extensions disabled in every profile. Both KVM guests lack them.
The checks cover #UD before any operand access, with all arithmetic
flags compared. Execution with the feature enabled is out of scope.

| Group | Keys | APM pages | Gate | Encodings checked |
| --- | ---: | --- | --- | --- |
| 3DNow! | 25 | 4035, 4087, 4105–4153, 4169, 4218 | EDX[31:30] | FEMMS (0F 0E) and 24 suffixes following 0F 0F /r with mm or m64 |
| FMA4 | 64 | 3105–3206 | ECX[16] | 20 mnemonics, VEX.66.0F3A opcodes 5C–5F, 68–6F and 78–7F |
| XOP | 83 | 3218–3675 | ECX[11] | 75 forms with 8F and eight VEX VPERMIL2PS/PD forms |
| TBM | 20 | 1426–1443, 1685, 1691 | ECX[21] | Nine bit operations on map 09h and immediate BEXTR on map 0Ah, each at 32 and 64 bits |
| LWP | 8 | 1549–1551, 1556–1559, 1677–1678 | ECX[15] | LLWPCB, SLWPCB, LWPINS and LWPVAL, each with W0 and W1 |

The 3DNow! extensions include PI2FW, PF2IW, PFNACC, PFPNACC and
PSWAPD. Neither the base nor extended operations follow from support
for PREFETCHW. The [legacy decoder](../model/insn_dispatch.sail)
also keeps 8F /0 for POP. With XOP map 08h, 09h or 0Ah the low five
bits of the next byte always make ModR/M.reg nonzero. Rejection
precedes any stack update. The [VEX table](../model/insn_vex_dispatch.sail)
rejects FMA4 and opcodes 48h and 49h for VPERMIL2. In both sets W
selects which of the last two vector inputs can be memory. The high
nibble of the immediate selects the other register. VPERMIL2 uses
two more bits for match and zero control. The FMA4 keys include
scalar single and double precision and both packed widths.
The APM opcode table on p. 3533 drops the leading V of VPMADCSWD.
Its heading and map 08h opcode B6 identify the indexed instruction.

Immediate [BEXTR](review-bmi.md) takes start and length in imm32
bits 7:0 and 15:8. With TBM enabled SF, AF and PF would be undefined.
The other TBM operations leave AF and PF undefined. LLWPCB and
SLWPCB require register operands. The other two LWP operations take
r/m32 and imm32 even with W1. Lack of LWP support causes #UD,
distinct from a supported processor with profiling switched off.

## CLZERO

APM p. 1483 specifies a store of zeros to the cache line containing
the implicit address. CPUID.80000008h:EBX[0] gates 0F 01 FC.
[Group 7](../model/insn_baseline.sail) now selects AX, EAX or RAX
by address size, adds the selected segment base and rounds the
linear address down to the 64-byte line reported by CPUID.1:EBX.
It checks the entire store for segment access, canonicality and page
permissions. An offset of 63 therefore clears the same line as zero.
Flags are unchanged. On the native 7980X, GS.base=1 and RAX
pointing to the last byte of a line cleared the next line and
preserved both neighbors. The sequential model has no cache
pollution or write-combining timing.

## MONITORX and MWAITX

APM pp. 1565–1566 and 1595–1596 assign NP 0F 01 FA and FB to
ECX[29]. MONITORX checks ECX for zero before the one-byte read
through DS or a segment override, with the same three address sizes
as CLZERO. EDX hints are ignored. MWAITX allows the interrupt-break
extension in ECX[0] and a timer in ECX[1]. A zero EBX disables
the timer even when bit 1 is set. Other ECX bits cause #GP(0).
EAX hints and the reason for waking have no effect on architectural
outputs. Neither instruction changes flags. The model allows an
immediate wake and does not simulate concurrent stores, elapsed
clocks or power states.

The 7980X advertises both instructions. KVM omitted ECX[29] from
its supported CPUID list but executed both, including the #GP checks.
The [harness](../kvm/kvm-harness.cpp) now reports that bit from
the host together with leaf 5, which supplies the monitor range
and interrupt-break capability. Native MONITORX with ECX zero
raised #PF on null and unmapped addresses and #GP on
8000000000000000h. The AMD KVM guest completed all three.
The model retains the APM checks outside the AMD KVM profile.
The [system tests](../system-emu/tests/test-basic.cpp) exercise
the native faults, the address-size override, feature enumeration
and CLZERO with an unaligned FS base.

## MCOMMIT and RDPRU

F3 0F 01 FA selects MCOMMIT independently of MONITORX (APM
pp. 1563–1564). CPUID.80000008h:EBX[8] and EFER[17] must both
be set. Neither guest nor the model offers this feature. Success
would report delayed store errors by clearing CF, setting it when
there are no errors. The model has no such error log.

RDPRU (0F 01 FD, APM p. 1635) requires CPUID.80000008h:EBX[4]
and faults with #UD at nonzero CPL if CR4.TSD is set. ECX selects
MPERF (0) or APERF (1) in EDX:EAX, with zero returned for
unsupported selectors. CPUID.80000008h:EDX[31:16] was 1 on
the native 7980X. A direct probe observed nonzero counts for 0
and 1 and zero for 2. The APM flag table shows CF modified and
OF, SF, ZF, AF and PF cleared. All six flags were preserved on
this CPU with input arithmetic flags 94h and 45h. This discrepancy
is confined to the enabled path. Both guests and all model
profiles lack RDPRU. Enabled MCOMMIT and RDPRU are out of scope.

## Differential checks

An independent probe at `921ed118` encoded every key, using low
registers and, where available, a separate memory form. Each encoding
round-tripped through iced-x86 1.21.0 in every indexed mode.
Only iced-x86 ran in 16-bit mode. In 32-bit compatibility
and 64-bit mode the probe used both harness fills. For the five
disabled families, memory forms used an unmapped base. Both the
7980X and the Xeon Platinum 8562Y+ passed all 1,528 #UD comparisons.
Each also passed four MCOMMIT and twelve RDPRU cases (ECX 0–2).

The Xeon passed the other 28 #UD comparisons. On the 7980X all 28
differed because Sail always raised #UD. Of eight CLZERO cases,
six completed and two with AX truncated into an unmapped page took
a write #PF. MONITORX completed eight cases and raised #GP in
eight with nonzero ECX. Four MWAITX cases with ECX=2 and EBX=32
completed. The [regressions](../kvm/kvm-tests-hints.cpp) exercise
these paths with paging, adjacent lines, invalid controls and the
independent F3 opcode.

After the implementation change the probe enabled the guest page
tables on the Sail side and required the corresponding completions,
#PF or #GP on the 7980X. All 1,572 comparisons passed on each host.
The system test binary passed 165 tests on each host.
The final `CLZERO and MONITORX` category passed 68 tests on AMD
and 64 on Intel. The four extra comparisons read leaf 5 on a CPU
with MONITORX. Including all cases and variants from
`--template=kvm-tests-hints.cpp` gave 1,789 and 1,726 passes,
respectively.
