# Packed moves, MOVDDUP and transfers between register files

The eleven SDM 093 Vol. 2B entries cover 128 indexed forms. Page
numbers in the last column refer to the printed volumes of APM 4.11.
Every opcode uses the 0F map. The two MOVQ entries have distinct
encodings even where a memory operand makes them look identical.

| SDM | Instructions | Opcodes | Forms | APM |
| --- | --- | --- | ---: | --- |
| 4-37, 4-41 | MOVAPD, MOVAPS | 28, 29 | 12 + 12 | Vol. 4 pp. 281–286 |
| 4-47 | MOVDDUP | F2 12 | 6 | Vol. 4 pp. 290–292 |
| 4-54 | MOVD/MOVQ with r/m32 or r/m64 | NP or 66 6E, 7E | 16 | Vol. 3 pp. 245–246, Vol. 4 pp. 287–289, 330–332, Vol. 5 pp. 31–33 |
| 4-58 | MOVDQ2Q | F2 D6 | 1 | Vol. 5 pp. 34–35 |
| 4-59 | MOVDQA, VMOVDQA32/64 | 66 6F, 7F | 18 | Vol. 4 pp. 293–296 |
| 4-64 | MOVDQU, VMOVDQU8/16/32/64 | F3 or EVEX.F2 6F, 7F | 30 | Vol. 4 pp. 297–301 |
| 4-99 | MOVQ with MMX or XMM r/m | NP 6F, 7F or F3 7E, 66 D6 | 8 | Vol. 4 pp. 330–332, Vol. 5 pp. 38–39 |
| 4-102 | MOVQ2DQ | F3 D6 | 1 | Vol. 5 pp. 40–41 |
| 4-122, 4-126 | MOVUPD, MOVUPS | 10, 11 | 12 + 12 | Vol. 4 pp. 345–350 |

## Decode and register effects

[Legacy dispatch](../model/insn_dispatch.sail) distinguishes MMX,
SSE (PS), SSE2 (PD, DQA, DQU and XMM integer transfers) and SSE3
(MOVDDUP). Integer moves with no mandatory prefix access MMX.
The pure MMX forms can run with CR4.OSFXSR clear. Mixed MMX/XMM
forms require OSFXSR. CR0.EM and CR0.TS checks precede execution.
The [pending exception tests](../kvm/kvm-tests-x87-avx.cpp) check
both mixed transfers with a masked or unmasked x87 divide by zero.

[VEX](../model/insn_vex_dispatch.sail) needs AVX and enabled XMM/YMM
state. [EVEX](../model/insn_evex_forms.sail) needs AVX-512 state,
AVX512F, AVX512BW for DQU8/16, and AVX512VL for shorter encodings of
instructions supporting 512 bits. The XMM-only MOVD/Q forms need no
VL extension. These moves reserve vvvv and EVEX.b. Legacy writes
preserve bits above XMM, vector writes clear bits above VL. RFLAGS
and MXCSR are unchanged, even when copying a signaling NaN with
all floating-point exceptions unmasked.

The 6E/7E pair uses ModR/M.reg for the MMX or XMM register. A dword
load clears the rest of the destination within MMX or XMM. Writing
a 32-bit GPR also clears its upper half in 64-bit mode. REX.W or
VEX/EVEX.W1 selects a qword only in 64-bit mode. Outside it, W1
in a vector prefix selects the dword operation. APM Vol. 4 p. 288
prints 6E for the non-64-bit VEX store. Both hosts use 7E.
See [SDM-143](intel-sdm-issues.md#sdm-143).

In contrast, F3 7E and 66 D6 copy one qword at every code size.
Both register directions clear XMM[127:64], even with the same
register on both sides. F2 D6 and F3 D6 require register operands.
The former takes the XMM source from r/m and the latter encodes
the XMM destination in reg. Only the XMM field extends beyond seven.
See [SDM-144](intel-sdm-issues.md#sdm-144) and
[SDM-145](intel-sdm-issues.md#sdm-145).

## Packed moves

For the FP moves NP selects PS and 66 selects PD. For EVEX, W0
and W1 distinguish dwords and qwords. EVEX.F2 6F/7F instead selects
bytes and words. Legacy and VEX use 6F for a register destination
and 7F for an r/m destination at both widths. The VEX tables on
APM Vol. 4 pp. 295 and 299 repeat 6F for both XMM directions and
7F for both YMM directions. Tests of both directions, including
register copies with the store opcode, agree with the SDM.
See also [SDM-141](intel-sdm-issues.md#sdm-141).

MOVAPD, MOVAPS and MOVDQA require alignment to the full operand
size. For EVEX an empty effective mask suppresses the alignment
check. MOVUPD, MOVUPS and MOVDQU permit unaligned addresses.
The [EVEX helpers](../model/insn_evex.sail) apply masks per element.
Register destinations support merging and zeroing even with the
store opcode. A memory store with EVEX.z raises #UD. The APM
store rows print z = 0 alongside a register alternative that
allows {z}. Both CPUs allow z = 1 with that register destination
and a nonzero mask selector. The [memory helpers](../model/insn_simd.sail)
skip inactive elements and check all active store addresses before
changing memory. Tests put just the final element across the page
boundary and select either that element or everything else.

## MOVDDUP

Each 128-bit lane gets two copies of its low qword. EVEX masking
controls each result independently. Type E5NF requires a memory
read even when all results are masked off. The memory sizes are
8, 32 and 64 bytes for VL 128, 256 and 512. See
[SDM-142](intel-sdm-issues.md#sdm-142) for the last lane.

The [VEX path](../model/insn_vex_fp.sail) previously read VL bits
in both forms. With eight bytes left on the last page, C4 E1 7B
12 0F succeeded on both hosts while Sail raised #PF. There were
four failures per host across 32-bit compatibility and 64-bit mode
and both initial fills. The same overread gave two extra #GP in
16-bit protected mode at DS:FFF8h per host. The XMM form now uses
the 64-bit scalar reader. The YMM form reads the whole 32 bytes.
Legacy and EVEX already used m64 for XMM. The related MOVSLDUP and
MOVSHDUP take full-width operands even at VL 128.

## MMX and x87 state after a fault

The [MMX tests](../kvm/kvm-tests-mmx.cpp) start with FLDPI, setting
TOP to 7 with only physical register 7 nonempty. A completed MMX
instruction sets TOP to zero and all tags valid. MMX destinations
set bits 79–64 of the physical x87 register to ones. Memory faults
require more care. The table gives TOP and the abridged tag word
after each fault.

| Faulting operation | Zen 4 | Emerald Rapids |
| --- | --- | --- |
| MOVD or MOVQ load, #PF | 7, 80h | 7, 80h |
| MOVD, MOVQ or MOVNTQ store, #PF or #GP | 7, 80h | 0, 80h |
| MASKMOVQ store, #PF or #GP | 0, FFh | 0, FFh |

KVM compared #PF with paging enabled and #GP for stores through
a read-only segment in 16-bit protected mode. A native Linux probe
also ran FNINIT, FLDPI and each operation against a PROT_NONE page.
Repeating the stores with the noncanonical address
0200000000000000h produced #GP. The signal-frame status and tag
words agreed with KVM on both machines. PADDB with a faulting
memory source preserved TOP and tags in the native probe.

Sail previously updated TOP and tags only on completion. The old
model failed 4 AMD and 18 Intel page-fault cases and 2 AMD and
8 Intel segment-fault cases. The [MMX path](../model/insn_mmx.sail)
now applies the processor-specific TOP change after operand decode
and the pending #MF check. MASKMOVQ updates TOP and tags before
checking the store address on both processors. The selection
depends on the opcode and CPU configuration. See
[SDM-146](intel-sdm-issues.md#sdm-146).

## Differential coverage

The [shared encoding table](../kvm/vector-moves.h) drives both the
[ordinary harness](../kvm/kvm-tests-avx-mov.cpp) and the
[16-bit tests](../kvm/test-vm86.cpp). Decoding the two KVM listings
with iced-x86 1.21.0 found all 128 indexed forms on each host.
For each applicable 32-bit and 64-bit mode there were successful
register cases, memory cases where allowed, and fault cases.
Successful MMX operations appear in sequences with FLDPI. The
eight forms with a 64-bit GPR operand are confined to 64-bit mode.
A separate decode of the generated 16-bit programs found register
and allowed memory cases for all remaining 120 forms in protected
mode. VM86 checks #UD for the vector prefixes.

| Test group | Successful transfers | #UD | #GP | #PF | Cases per host |
| --- | ---: | ---: | ---: | ---: | ---: |
| Vector moves | 3,132 | 548 | 168 | 632 | 4,480 |
| MMX transfers | 84 | 16 | 0 | 28 | 128 |
| Protected 16-bit | 502 | 0 | 120 | 0 | 622 |
| VM86 | 94 | 404 | 0 | 0 | 498 |

The table counts expected outcomes with both initial register fills.
See [the integrated runs](review-runs.md) for recorded suite results.
The extra MOVNTQ and MASKMOVQ cases check related store behavior
without counting them among the 128 forms. Real mode was reviewed only in the decoder.
This pass does not cover CPL3 alignment checks, AVX10-only
profiles, every effective address, memory ordering or all mask
patterns. No independent formal proof was run.
