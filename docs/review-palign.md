# PALIGNR through PCLMULQDQ

Intel SDM 093 Vol. 2B pp. 4-216–244 has nine headings with 55
[indexed forms](instruction-forms.tsv). AMD references use APM 4.11.

## Common rules

The packed instructions preserve RFLAGS and MXCSR. The [legacy
decoder](../model/insn_dispatch.sail) checks the prefix and extension
before touching memory. MMX, SSE and SSE2 are in every model profile.
The no-prefix MMX forms check CR0.EM (#UD), TS (#NM) and a pending
unmasked x87 exception (#MF with NE). A successful write puts ones
above the physical register's low qword, sets TOP to zero and marks
the x87 tags valid. These forms work with CR4.OSFXSR clear. The 66h
XMM forms require OSFXSR as well as EM clear and TS clear.

The [VEX decoder](../model/insn_vex_dispatch.sail) rejects real mode
and VM86. It requires AVX state enabled with OSXSAVE and XCR0 bits
1 and 2. The [EVEX decoder](../model/insn_evex_dispatch.sail) also
requires bits 5–7 and the [extension of the form](../model/insn_evex_forms.sail).
Both check TS. LOCK is invalid on all nine headings. Legacy XMM
writes preserve bits above bit 127. Vector encodings clear bits above
the selected length, including with a merge mask. The legacy 128-bit
memory operands require alignment with the default MXCSR. VEX and EVEX
allow unaligned inputs. Segment limits, rights and canonical addresses
are checked before paging for each required access. The tests do not
exercise CPL 3 alignment checking or AMD's MXCSR.MM alignment override.

The [CPUID implementation](../model/insn_baseline.sail) reports AVX
and AVX2 together from XCR0_SUPPORTED bit 2. The [profiles](../model/regs.sail)
have no AVX-only configuration. VEX.128 needs AVX, VEX.256 needs AVX2
except for VPCLMULQDQ as detailed below. All 128- and 256-bit EVEX
forms here require AVX512VL. AVX10.1 is outside these profiles.

## PALIGNR

SDM pp. 4-216–219, APM Vol. 4 pp. 419–421. The opcode is 0F 3A
0F /r ib. SSSE3 enables [MMX](../model/insn_mmx.sail) and
[legacy XMM](../model/insn_sse_int.sail). Concatenate the old
destination above the r/m source and shift right by the unsigned
immediate in bytes. Extract the low operand width. The result is
zero starting at 16 bytes for MMX and 32 for XMM. The APM table
on p. 420 lists only XMM for the legacy encoding. Both hosts also
execute the MMX form in the SDM.

[VEX](../model/insn_vex_imm.sail) and [EVEX](../model/insn_evex_imm.sail)
use vvvv as the high half of each 256-bit temporary and the matching
128-bit r/m lane as the low half. This gives two separate shifts for
YMM and four for ZMM. The APM's reference to 128-byte blocks on p. 419
conflicts with its 256-bit temporary and the encoding table. The unit
is 128 bits. EVEX requires AVX512BW. The byte mask controls destination
writes only. Even a zero mask and shift 32 fault on an unreadable
tail (E4NF.nb). EVEX.b must be clear. See [SDM-179](intel-sdm-issues.md#sdm-179).

## PAND and PANDN

SDM pp. 4-220–225, APM Vol. 4 pp. 422–425 and 1235–1242, Vol. 5
pp. 64–67. 0F DB and DF implement AND and AND with the first input
complemented. In MMX and XMM legacy forms that first input is the
old destination. In VEX and EVEX it is vvvv. The [common operation](../model/insn_simd.sail)
uses `~a & b` for PANDN. The APM mentions floating-point inputs in
the VPANDNQ description on p. 1239. The encoding and bitwise operation
apply to quadwords.

EVEX requires AVX512F. W selects dword or qword elements for masking
and memory broadcasts. A disabled element suppresses the corresponding
fault (E4). The [masked source helper](../model/insn_evex.sail) reads
one dword or qword for a broadcast when any in-range mask bit is set.
Memory tests disable then enable the first element beyond a page end
and repeat at an unmapped broadcast address.

## PAUSE

SDM p. 4-226, APM Vol. 3 pp. 280 and 370. F3 90 takes no operand,
has no feature bit and leaves architectural state intact. The model
performs the VMX PAUSE-exiting check. The [VMX tests](../system-emu/tests/test-vmx.cpp)
check the exit reason, length, guest RIP and both registers with
interception on and off in the Intel model. These are model-only
checks. The model does not simulate delay or pause-loop timing.

The [decoder](../model/insn_dispatch.sail) used to let REX.B select
XCHG before checking for F3. This caused 12 Intel KVM mismatches in
the [prefix tests](../kvm/kvm-tests-hints.cpp). On Emerald Rapids
F3 selects PAUSE even with REX.B. On Zen 4 the exchange still takes
place, consistent with the APM note on 90h. Native probes using 19
prefix and opcode combinations confirmed the difference in register
contents at widths 16, 32 and 64. F2 with REX.B selects XCHG on both,
as do F3 41 91 and F3 41 97. A legacy prefix after REX cancels the
REX extension. Only the Intel 90h path changed. See
[SDM-180](intel-sdm-issues.md#sdm-180).

## PAVGB and PAVGW

SDM pp. 4-227–230, APM Vol. 4 pp. 426–431 and Vol. 5 pp. 68–69,
72–73. 0F E0 and E3 average unsigned bytes and words. The
[average helper](../model/branchless.sail) adds both inputs and one
in 9 or 17 bits and drops the low bit. This rounds odd sums up and
preserves the maximum for two maximum inputs. The MMX encodings
require SSE or the AMD MMX extensions. The legacy XMM forms require
SSE2 per the SDM, where the APM Vol. 4 lists SSE. Both features are
always present here. EVEX requires AVX512BW and supports per-element
masking and fault suppression with no broadcast (E4.nb).
See [SDM-181](intel-sdm-issues.md#sdm-181) and
[SDM-182](intel-sdm-issues.md#sdm-182).

## PBLENDVB and PBLENDW

SDM pp. 4-231–237, APM Vol. 4 pp. 432–435. Legacy SSE4.1
PBLENDVB (66 0F 38 10) reads the high bit of each byte of XMM0
before writing the destination. The VEX form uses map 0F 3A opcode
4C, W0 and the register named by /is4. The low nibble is ignored.
BFh selects register 11 in 64-bit mode and 3 in compatibility and
16-bit protected modes. The APM table on p. 432 lists AVX for both
VEX widths. The SDM lists AVX2 for YMM. Both hosts reject W1 and
VEX on the original 0F 38 10 opcode. See
[SDM-37](intel-sdm-issues.md#sdm-37).

PBLENDW (66 0F 3A 0E) uses one immediate bit per word. VPBLENDW
repeats the same eight bits in each 128-bit lane. For either operation
a set bit selects the r/m input. Otherwise the result comes from the
old destination or the first VEX source. Both forms read the whole
memory operand even when the selection excludes it. See
[SDM-182](intel-sdm-issues.md#sdm-182).

## PBNDKB

SDM pp. 4-238–241. NP 0F 01 C7 is a 64-bit CPL 0 operation requiring
CPUID.07H.01H:EBX[1]. No model profile or test CPU advertises it.
There is no indexed AMD equivalent. The register encoding is rejected
by Group 7 and faults with #UD before any address check. Tests include
unaligned implicit pointers at CPL 0 and the invalid modes.

The enabled behavior is out of scope. It would use distinct aligned
256-byte input and output blocks at RBX and RCX, validate reserved
fields, report success or failure in ZF and RAX and clear CF, PF, AF,
OF and SF. Neither success nor enabled-state #GP and #PF paths were
tested. See [SDM-183](intel-sdm-issues.md#sdm-183).

## PCLMULQDQ

SDM pp. 4-242–244, APM Vol. 4 pp. 436–438. Map 0F 3A opcode 44
uses immediate bits 0 and 4 to select the high or low qword of the
first and second inputs respectively. The four mnemonic aliases on
p. 4-243 correspond to immediates 00h, 01h, 10h and 11h. All forms
use the [same lane helper](../model/insn_sse_int.sail). It XORs
the 64 masked partial products, so bit 127 is always zero. Each
128-bit lane obtains one independent result. EVEX has no opmask,
broadcast or fault suppression.

The legacy and VEX.128 forms require CPUID.01H:ECX[1]. VEX.256 and
EVEX require CPUID.07H.00H:ECX[10]. The 512-bit form additionally
requires AVX512F. The APM p. 437 groups the two VEX widths under
VPCLMULQDQ. The SDM distinguishes them. Both test CPUs have both
bits, so the distinction is checked by model-only feature tests.
See [SDM-184](intel-sdm-issues.md#sdm-184) and
[SDM-185](intel-sdm-issues.md#sdm-185).

## Evidence

* The [16-bit tests](../kvm/test-vm86.cpp) added 484 comparisons on
  each processor. All passed in protected mode and VM86, including
  VM86 #UD on VEX and EVEX.
* The [packed tests](../kvm/kvm-tests-avx-perm.cpp) and
  [hint tests](../kvm/kvm-tests-hints.cpp) ran 926 comparisons per
  CPU before the PAUSE fix. Zen 4 passed all 926. Emerald Rapids
  failed only the 12 PAUSE cases described above. The [integration
  record](review-runs.md) tracks the subsequent full runs.
* The [feature tests](../system-emu/tests/test-basic.cpp) checked
  CPUID and execution with each relevant bit individually cleared
  and set for 14 representative forms, plus the PBNDKB rejection.
  Those checks use synthetic CPU configurations. The hardware tests
  use the normal feature sets on both hosts. No independent formal
  equivalence proof is claimed.
