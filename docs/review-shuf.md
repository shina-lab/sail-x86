# Floating-point shuffles and square roots

These six entries cover 30 [indexed forms](instruction-forms.tsv).
Page references use Intel SDM revision 093 Vol. 2B and AMD APM 4.11
Vol. 4 (26568 revision 3.27). All rows use the 0F map and ModR/M.
C6 takes a trailing immediate byte.

| Entry | SDM pages | APM pages | Prefix and opcode | Forms | Exceptions |
| --- | --- | --- | --- | ---: | --- |
| SHUFPD | 4-646–650 | 760–762 | 66 C6 | 6 | 4, E4NF |
| SHUFPS | 4-651–654 | 763–766 | NP C6 | 6 | 4, E4NF |
| SQRTPD | 4-661–663 | 767–769 | 66 51 | 6 | 2, E2 |
| SQRTPS | 4-664–666 | 770–772 | NP 51 | 6 | 2, E2 |
| SQRTSD | 4-667–668 | 773–775 | F2 51 | 3 | 3, E3 |
| SQRTSS | 4-669–670 | 776–778 | F3 51 | 3 | 3, E3 |

The packed instructions have legacy XMM, VEX.128/256 and EVEX.128/256/512
forms. Scalar instructions have one XMM form per encoding family. The
[legacy decoder](../model/insn_dispatch.sail) accepts NP and 66 for C6
and all four mandatory prefix choices for 51. The single-precision
legacy instructions require SSE and the double-precision ones require
SSE2. APM p. 764 lists SHUFPS as SSE2 and omits ZMM from the extended
forms in the prose. The SDM specifies SSE, and the APM opcode table
on p. 765 includes ZMM. Both machines implement SSE and SSE2, so this
test cannot distinguish the legacy feature requirements.

[VEX](../model/insn_vex_dispatch.sail) requires AVX and ignores W.
[EVEX](../model/insn_evex_forms.sail) uses W0 for singles and W1
for doubles. AVX-512F suffices for scalar and 512-bit forms. Packed
128- and 256-bit forms also require VL. Both vector prefixes clear
the destination above the result width. Legacy writes preserve the
high bits. The AVX10.1 alternative in the SDM falls outside the
current CPU profiles.

## Interleaving within a 128-bit lane

The [SSE](../model/insn_sse_fp.sail), [VEX](../model/insn_vex_fp.sail)
and [EVEX](../model/insn_evex_fp.sail) handlers fetch the immediate
before resolving a RIP-relative memory source. In the legacy form
ModR/M.reg supplies both the first input and the destination. VEX
and EVEX take the first input from vvvv, including V' for EVEX.
The other input always comes from r/m.

* SHUFPD consumes a pair of immediate bits per lane, in order from
  the low end. The first bit selects one qword of the first input.
  The next selects one qword of the second. Excess high bits of the
  immediate have no effect. See [SDM-315](intel-sdm-issues.md#sdm-315)
  for a VEX.256 writeback discrepancy.
* SHUFPS repeats four two-bit selectors in each lane. The low two
  select dwords from the first input and the high two select dwords
  from the second. See [SDM-316](intel-sdm-issues.md#sdm-316).

Neither operation interprets floating-point values. SNaNs and
subnormals leave MXCSR unchanged even with exceptions unmasked.
The EVEX handlers call `evex_bcast_src` before masking the output.
E4NF requires a full load or a single broadcast element even with
an empty mask. A mask selecting only a result from the first input
also leaves the memory access intact. For register r/m with EVEX.b
set, the Xeon raises #UD and Zen 4 ignores b for these broadcastable
forms. The existing vendor-specific form check matches both.

## Square root and floating-point state

Packed SQRT uses one input and requires all encoded vvvv bits set,
including V' for EVEX. Each result uses its own element, except for
EVEX scalar broadcasts. See [SDM-317](intel-sdm-issues.md#sdm-317)
and [SDM-319](intel-sdm-issues.md#sdm-319). Scalar SQRT uses the
low 32 or 64 bits of r/m. The rest of XMM stays unchanged for
legacy ([SDM-320](intel-sdm-issues.md#sdm-320)) and comes from
vvvv for VEX and EVEX. This copy still occurs when the low element
is masked. Both machines accept VEX.L=1 here. Intel recommends L=0
for portability. APM pp. 776–777 print mem64 for VEX VSQRTSS while
the prose and SDM say 32 bits. Both hosts successfully read the
last four bytes of a mapped page with the following page absent.

[EVEX helpers](../model/insn_evex.sail) skip inactive memory
elements and accumulate flags only from active lanes. A broadcast
access occurs only if some lane is active. For a register input,
EVEX.b gives embedded rounding with SAE on scalar and 512-bit square
root. Short packed forms use MXCSR rounding
([SDM-318](intel-sdm-issues.md#sdm-318)). A scalar memory input
with EVEX.b set faults with #UD.

The [runtime](../emu-shared/x86-externals-common.cpp) uses host
SQRTSS and SQRTSD for each operation. With DAZ clear, a nonzero
subnormal input can signal denormal. Negative nonzero inputs and
signaling NaNs can signal invalid. A nonrepresentable result can
signal precision. Signed zeros retain their sign. An unmasked
exception produces #XM or #UD if CR4.OSXMMEXCPT is clear. Tests
exercise an already-set invalid flag, simultaneous lane exceptions,
DAZ, FTZ and all four rounding directions. No Sail change was needed.

## Evidence and limits

Focused KVM runs used the model generated at `6a8f104` on a Ryzen
Threadripper 7980X and a Xeon Platinum 8562Y+. The first three
categories are in [kvm-tests-avx-fp.cpp](../kvm/kvm-tests-avx-fp.cpp).
Counts include both initial register fills. Each category was run
in isolation, so automatic variants in a combined suite may differ.

| Category | AMD | Intel | AMD with variants | Intel with variants |
| --- | ---: | ---: | ---: | ---: |
| SHUF controls | 6,628 | 6,628 | 18,166 | 18,166 |
| SQRT status | 2,472 | 2,472 | 5,186 | 5,186 |
| SHUF SQRT state | 352 | 336 | 1,390 | 1,372 |
| [VM86 and protected 16-bit](../kvm/test-vm86.cpp) | 240 | 240 | — | — |

All comparisons passed. In both 32-bit compatibility and 64-bit
mode, the inventory decoder found 30 register, 30 memory and 12
broadcast combinations in the successful cases for each vendor.
Each EVEX shuffle length exercises all 256 immediates. Page-edge
cases distinguish masked loads, broadcast widths and full operands.
In 16-bit code each form uses a register and DS:[DI]. Virtual-8086
mode raises #UD for VEX and EVEX.

The state tests establish #PF for an unmapped source before trying
CR0.TS (#NM), CR0.EM (#UD for legacy and #PF for VEX/EVEX), missing
OSFXSR for legacy and missing OSXSAVE or XCR0 components for VEX
and EVEX (#UD). Legacy packed operations normally require 16-byte
alignment. The AMD host supports MXCSR.MM, which allowed the
unaligned cases. The Intel host lacks this bit. Scalar and vector
prefix forms accepted unaligned data with alignment checking off.

An independent native check sampled positive finite values for each
binary32 and binary64 exponent field, including subnormals. For a
normalized significand of `p+1` bits and unbiased exponent `e`, it
formed the integer `N = significand << (p + (e & 1))`. With
`r = floor(sqrt(N))`, nearest rounding increments r if
`N - r*r > r`, and upward rounding increments it for any nonzero
remainder. All 322,272 result and MXCSR comparisons per machine
passed across the four rounding modes. This checks a sample of the
host arithmetic used by the model. CPL3 alignment checking, real-mode
hardware and a separate software implementation of all NaN cases
remain outside these checks.
