# Packed subtraction, PTEST and PTWRITE

Reviewed the 61 indexed forms in Intel SDM 093 Vol. 2B pp. 4-479–501.
AMD APM 4.11 Vol. 4 pp. 672–697 covers XMM and wider operations.
Vol. 5 pp. 185–200 covers MMX. PTWRITE is Intel-specific.

## Packed subtraction

Each mnemonic has seven rows. [MMX](../model/insn_mmx.sail) takes
no mandatory prefix and [SSE2](../model/insn_sse_int.sail) takes
66h. The first operand is also the destination. The second is a
register or m64 or m128 respectively. MMX PSUBQ requires SSE2.
[VEX](../model/insn_vex_int.sail) and [EVEX](../model/insn_evex_int.sail)
use 66h, vvvv for source one, ModR/M.r/m for source two and
ModR/M.reg for the result. VEX ignores W. AVX allows 128 bits and
AVX2 adds 256. EVEX adds 512, with AVX512VL required below 512.

| SDM page | Mnemonics in opcode order | 0F opcodes | EVEX |
| --- | --- | --- | --- |
| 4-479 | PSUBB, PSUBW, PSUBD | F8, F9, FA | BW WIG, BW WIG, F W0 |
| 4-487 | PSUBQ | FB | F W1 |
| 4-490 | PSUBSB, PSUBSW | E8, E9 | BW WIG |
| 4-494 | PSUBUSB, PSUBUSW | D8, D9 | BW WIG |

[Packed arithmetic](../model/insn_simd.sail) subtracts the second
element from the first independently at each position. PSUBB/W/D/Q
discard any borrow beyond 8, 16, 32 or 64 bits. See
[SDM-236](intel-sdm-issues.md#sdm-236) on PSUBQ operand order.
The [saturating helpers](../model/branchless.sail) subtract in one
extra bit. For signed inputs, unequal top bits indicate overflow.
The wide sign selects the minimum or maximum before blending. For
unsigned inputs, the borrow masks the result to zero. This covers
all the byte and word positions discussed in
[SDM-237](intel-sdm-issues.md#sdm-237) and
[SDM-238](intel-sdm-issues.md#sdm-238) without branching on data.

MMX success resets TOP and marks all tags valid. A fault after
FLDPI leaves the prior x87 state intact. Legacy XMM preserves high
bits. VEX and EVEX clear bits above VL. RFLAGS and MXCSR are
unchanged. EVEX masks each result, preserving or zeroing inactive
elements and suppressing their memory faults. With a nonzero mask
EVEX.b broadcasts one dword for VPSUBD or one qword for VPSUBQ.
The other forms reject broadcast. See
[SDM-235](intel-sdm-issues.md#sdm-235).

## PTEST

[Legacy SSE4.1](../model/insn_sse_int.sail) uses 66 0F 38 17.
[AVX](../model/insn_vex_arith.sail) accepts 128 and 256 bits with
either W and requires encoded vvvv=1111b. All three forms leave
both sources intact. For ModR/M.reg A and register or memory B,
ZF tests whether `A & B` is zero and CF tests whether `~A & B`
is zero. OF, SF, AF and PF clear. The reductions include every bit,
including a low bit in the final qword in the four flag combinations
tested. See [SDM-239](intel-sdm-issues.md#sdm-239). Invalid vvvv and
legacy LOCK gave #UD before a missing page could fault.

## PTWRITE

[Group 0F AE](../model/insn_baseline.sail) selects /4 with F3.
REX.W selects r/m64 in 64-bit mode. The other form reads r/m32
even in 16-bit code. LOCK, 66h or a missing CPUID.14H.0:EBX[4]
feature give #UD before the data access. The [KVM harness](../kvm/kvm-harness.cpp)
uses native PT and PTWRITE bits since KVM can omit them for an
instruction that executes directly.

On the Xeon, neither the source nor flags changed. A watchpoint on
the final byte triggered #DB and one just beyond did not. A missing
final byte gave #PF. A noncanonical address gave #GP. In 16-bit
code, SS:FFFC worked and SS:FFFD gave #SS. On AMD the instruction
gave #UD. These checks cover tracing disabled. Sail has no Intel
PT packet output, so PTW and optional FUP packets with tracing on
remain untested. See [SDM-240](intel-sdm-issues.md#sdm-240).

The [CPL 3 cases](../kvm/kvm-tests-system.cpp) set CR0.AM and
return through SYSRETQ with RFLAGS.AC. A dword at a four-byte
offset succeeds, while a qword there raises #AC(0) on the Xeon.
A misaligned operand crossing into an unmapped page also gave #AC.
Sail previously reached the next instruction or faulted on the
page walk (18 differences in 96 Xeon cases). The decoder now
checks alignment on the linear address after segment checks and
before paging. This priority follows the observed processor.
SDM Vol. 3A §7.9 leaves the relative priority of these execution
faults outside Table 7-2.

Repeating the probe with both AM and AC settings, both widths
and both fills passed 96/96 on each host. The noncanonical-address
probe passed 48/48. AMD raised #UD before any memory check. With
the feature enabled, noncanonical addresses gave #GP before #AC.
The complete hints template passed 1,789 cases on the Threadripper
and 1,726 on the Xeon.

### Fault priority with tracing disabled

The [16-bit monitor](../kvm/test-vm86.cpp) now tests PTWRITE at
CS:FFFDh and SS:FFFDh with AM and AC set. On the Xeon the segment
violations give #GP and #SS respectively. At SS:0FFDh with a missing
second page, the same dword access gives #AC with AM set and #PF(4)
with AM clear. Moving the SS base by one byte in protected mode
moves the aligned offset from 100h to 103h, confirming that the
linear address determines alignment. AMD gives #UD in all of these
cases. Both hosts agreed with Sail on all 36 PTWRITE comparisons,
including 20 new ones.

Additional sweeps ran both register fills. All counts are per host.
An absent feature on AMD tests rejection. The disabled-tracing path
executes only on the Xeon.

| Inputs | Agreed on AMD and Intel |
| --- | ---: |
| Protected 16-bit and VM86, CS or SS, 16- or 32-bit offsets, AM and AC, segment and page boundaries | 1,984 |
| Protected 16-bit, execute-only or readable CS, low two bits of SS base, limits, alignment and paging | 2,048 |
| All 16 REX values, 15 legacy prefix sequences, register and page-edge memory operands | 5,760 |
| Lengths 13–18 in compatibility and 64-bit modes, four ModR/M forms with and without 66h | 192 |
| All combinations of CR0.EM, TS and MP, both widths, register and memory operands, LOCK and 66h | 576 |

In the length sweep, once the instruction exceeded 15 bytes, #GP
took precedence over #UD and operand faults. Repeated or conflicting
prefixes in these probes describe the tested CPUs only. PTW and FUP
packet emission with tracing enabled remains open.

## Checks and limits

In the initial pass, the [packed tests](../kvm/kvm-tests-avx-int.cpp) and
[PTWRITE tests](../kvm/kvm-tests-hints.cpp) passed on Threadripper
7980X and Xeon Platinum 8562Y+ in 32-bit compatibility and 64-bit
mode with both register fills.

| Selected cases | AMD | Intel |
| --- | ---: | ---: |
| Packed arithmetic, PSUB names only | 1,448 | 1,448 |
| Packed bit tests | 164 | 164 |
| PTWRITE and PTWRITE operand | 60 | 64 |
| [Protected 16-bit and VM86](../kvm/test-vm86.cpp), all three families | 488 | 488 |

For each fill, iced-x86 decoded successful register and memory
inputs for all 59 SIMD keys plus six broadcasts in both modes.
Intel also executed both PTWRITE widths in 64-bit mode and the
dword form in 32-bit mode. Tests include opposite signed extremes,
a destination aliasing source two, unaligned legacy m128 with
MXCSR.MM clear (#GP), and mapped, partially mapped and inactive
EVEX reads. Separately, an EVEX.512 run used each pair of bytes
as inputs to VPSUBB, VPSUBSB and VPSUBUSB. Packing 64 consecutive
pairs per vector gave 6,144 passing cases per host across both fills.

The [legacy](../model/insn_dispatch.sail), [VEX](../model/insn_vex_dispatch.sail)
and [EVEX](../model/insn_evex_forms.sail) paths share state checks
including TS, EM for legacy, OSFXSR for XMM, and OSXSAVE and XCR0
for VEX and EVEX. MMX waits for pending x87 exceptions. VM86 rejects
VEX and EVEX. These runs omit real mode, CPL3 #AC, AVX10 and CPU
profiles separating AVX from AVX2. Sail omits #AC for
these packed SIMD paths.
