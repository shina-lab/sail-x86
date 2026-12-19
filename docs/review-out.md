# MWAIT, NEG, NOP, NOT, OR, OUT and OUTS

The [form index](instruction-forms.tsv) has 43 encodings under these
seven headings. Page numbers below use Intel SDM 093 Vol. 2B and
AMD APM 4.11 Vol. 3. All host results refer to a Threadripper 7980X
and a Xeon Platinum 8562Y+.

## MWAIT

SDM pp. 4-154–157 and APM pp. 430–431 (PDF 1756–1757) specify one
encoding, 0F 01 C9, with implicit EAX hints and ECX extensions.
An enabled MWAIT can wait following MONITOR and preserves flags.
Intel also describes a monitorless option in ECX[2]. Intel requires
CPL 0. AMD allows an MSR to enable user-mode use. Unsupported
extensions can raise #GP(0). See the [extension width question](intel-sdm-issues.md#sdm-165).

[Power management is out of scope](x86-64-completeness-checklist.md).
The [model](../model/insn_baseline.sail) clears CPUID.1:ECX[3] and
CPUID.7.1:EDX[23] and returns zeros for leaf 5. C9h falls through
to a register encoding of SIDT and takes #UD. There is no enabled
path, monitored range, wake-up model or MWAIT VM exit. The
[system test](../system-emu/tests/test-basic.cpp) checks the CPUID
bits and both disabled opcodes at CPL 0.

The [MONITOR probe](review-load.md#monitor) describes the two KVM
configurations. For MWAIT we repeated 0F 01 C9 with and without
LOCK, EAX = 0 and ECX set to 0, 1, 2 or 4. Both 64-bit and 32-bit
compatibility code ran at CPL 0 with both initial fills. Sail
raised #UD throughout. The ordinary harness retains the default
KVM setting. Each column below covers 32 separate probe cases.

| Cases | AMD default | Intel default | AMD quirk disabled | Intel quirk disabled |
| --- | --- | --- | --- | --- |
| ECX = 0 or 1, 8 | complete | complete | #UD | #UD |
| ECX = 2 or 4, 8 | #GP(0) | complete | #GP(0) | #UD |
| LOCK, 16 | #UD | #UD | #UD | #UD |
| Mismatches | 16 | 16 | 8 | 0 |

Linux `arch/x86/kvm/x86.c` at `50d05c7c76c9` implements the
default no-op in `kvm_emulate_monitor_mwait`. Disabling the quirk
changes intercepted instructions. The AMD #GP cases remain open.
They do not establish bare-hardware priority with MWAIT disabled.
To reproduce, replace the MWAIT case of the [earlier probe](review-load.md#monitor)
with the following loop, still inside `if (!addr)`, and select
`KVM_FILTERS='MWAIT probe'`.

```cpp
for (bool lock : {false, true}) for (int ext : {0, 1, 2, 4}) {
  std::vector<u8> code = {0x0F, 0x01, 0xC9};
  if (lock) code.insert(code.begin(), 0xF0);
  tests.push_back({.name = std::format("mwait {} lock={} ecx={}", compat ? 32 : 64, lock, ext),
                   .category = "MWAIT probe", .code = code,
                   .initial = {.rax = 0, .rcx = u64(ext)},
                   .expect_fault = true, .expected_vector = 6, .compat_mode = compat});
}
```

## NEG and NOT

SDM pp. 4-158–159 and 4-161–162, APM pp. 270–271 and 273
(PDF 1597–1598 and 1600). Each has four rows. [Group 3](../model/insn_groups.sail)
uses F6 for a byte and F7 for 16, 32 or 64 bits. /3 computes
0 − x modulo the width. [Subtraction flags](../model/rflags.sail)
give CF for nonzero x, OF for the signed minimum and AF for a
nonzero low nibble. SF is the sign, ZF tests the full result and PF
is even parity of its low byte. /2 inverts every bit and preserves
all flags. See [REX.B selection](intel-sdm-issues.md#sdm-166).

## NOP

SDM p. 4-160 and APM p. 272 (PDF 1599). Row 1, 90 with operand
size 16, 32 or 64, preserves the full accumulator, including its
upper half with the dword default. REX.B selects XCHG with R8
instead. F3 90 selects [PAUSE](review-palign.md#pause).
Rows 2 and 3 give 0F 1F /0 with word and dword operands. The APM
also lists the REX.W qword form. The [decoder](../model/insn_baseline.sail)
consumes the ModR/M, SIB and displacement without reading an
operand or checking its address. The model reports Family ID 6.
See [the family and prefix notation](intel-sdm-issues.md#sdm-167).
All six forms preserve flags and reject LOCK with #UD.

## OR

SDM pp. 4-163–164 and APM pp. 274–276 (PDF 1601–1603) agree on
the 19 [decoder](../model/insn_dispatch.sail) forms.

| Rows | Opcodes | Operands |
| --- | --- | --- |
| 1–4 | 0C, 0D | AL, AX, EAX or RAX and an immediate |
| 5–8 | 80 /1, 81 /1 | r/m8, 16, 32 or 64 and an immediate |
| 9–11 | 83 /1 | r/m16, 32 or 64 and sign-extended imm8 |
| 12–15 | 08, 09 | r/m destination, register source |
| 16–19 | 0A, 0B | register destination, r/m source |

0D and 81 sign-extend imm32 to 64 bits with REX.W. 82 aliases
80 outside 64-bit mode. The [ALU](../model/insn_alu.sail) writes
the bitwise union, clears OF and CF and sets SF, ZF and PF as for
NEG. AF is undefined only on success.

For NEG, NOT and OR, byte and word writes preserve the remaining
register bits. A REX prefix selects low bytes in place of
AH, CH, DH and BH.
A dword write clears the high half in 64-bit mode. Qword forms
require 64-bit mode. Only memory destinations permit LOCK.
[Memory operands](../model/operands.sail) use write permission
on the initial read of a destination, including OR with zero.
Segment and canonical-address violations give #SS for stack
references or #GP for other data. Paging can give #PF and an
unaligned access at CPL 3 can give #AC. A fault preserves the
arithmetic flags, including AF.

## OUT

SDM pp. 4-171–172 and APM p. 277 (PDF 1604). Rows 1–3, E6/E7,
zero-extend imm8 as the port address. Rows 4–6, EE/EF, take DX.
[The output path](../model/insn_dispatch.sail) writes AL with E6
or EE and AX or EAX with E7 or EF. A 64-bit effective operand
size selects EAX. The accumulator and flags are preserved.
See the [address-width issue](intel-sdm-issues.md#sdm-168).

A separate check combined 66h and REX.W before E5, E7, ED, EF,
6D and 6F. Both KVM guests agreed with dword I/O on all twelve
cases per host, counting both initial fills.

## OUTS

SDM pp. 4-173–176 and APM pp. 278–279 (PDF 1605–1606). Rows
1/4, 2/5 and 3/6 are pairs of explicit and short spellings.
6E outputs a byte and 6F a word or dword, again capped at 32
bits. The source defaults to DS with SI, ESI or RSI selected by
address size. FS and GS can supply nonzero bases in 64-bit mode.
DX supplies the port. Flags stay intact. The index advances by
1, 2 or 4 for DF clear and retreats by the same amount for DF
set. See [SDM-169](intel-sdm-issues.md#sdm-169) and the
[segment-limit omissions](intel-sdm-issues.md#sdm-170).

F3 repeats by CX, ECX or RCX (SDM p. 4-563 rows 12–14). The model
also accepts F2 as a count-only repeat, an extension beyond these
rows. A source fault prevents that iteration's port write and
leaves the count and index ready to retry it. All 396 separate
fault cases on each host agreed. The probe used the [INS fault
matrix](review-io.md#open-kvm-difference) with 6E/6F and RSI in
place of 6C/6D and RDI. It compared fault frames, registers and
complete port logs, including writes before a later #PF.

### Permissions and zero counts

Both OUT and OUTS reject LOCK with #UD. They share [TSS bitmap
and VMX checks](review-io.md#permissions-and-virtualization) with
IN and INS. A denied port gives #GP(0). The string data access
follows the permission check. An inaccessible TSS map can fault.

The ordinary REP path used to check permissions only inside the
loop. With CX = 0, IOPL = 0 and port E0h denied, F3 6D and F3 6F
completed in Sail and raised #GP(0) in both guests. This gave
eight differences per host across both initial fills and both
16-bit user contexts. With permission granted, a word at offset
FFFFh must remain untouched when CX = 0.

[The shared check](../model/vmx.sail) now covers the instruction
before interception or count testing. Subsequent iterations still
check permission for each access (SDM Vol. 1 §20.5.2 and APM
Vol. 2 §12.2.4). The decision uses the decoded operation and a
loop-local first-iteration flag. There is no additional branch
on the count or the transferred data.

### SS override in 64-bit mode

**Before the KVM profile fix, eight of 64 separate comparisons failed on each host.** The
64-bit source was 0100000000000000h. For 36 6E and 36 6F with or
without F3, both KVM guests raised #SS(0) and Sail raised #GP(0).
Both initial fills gave this result. Unprefixed OUTS and all
controls with LODS, MOVS and CMPS agreed on #GP(0).

| Opcodes | Cases per host | Change in io_exits per case | Change in insn_emulation per case |
| --- | ---: | ---: | ---: |
| 6E, 6F | 16 | 1 | 1 |
| AC, AD, A4, A5, A6, A7 | 48 | 0 | 0 |

The probe read the vCPU counters through KVM_GET_STATS_FD before
and after `vm.run_test_any`. AMD ran Linux 7.2.11-4.fastload.generic
and Intel ran 6.8.0-147-generic. Linux `arch/x86/kvm` at
`50d05c7c76c9` explains this distinction. Both `svm/svm.c`
(`io_interception`) and `vmx/vmx.c` (`handle_io`) dispatch string
I/O to `kvm_emulate_instruction`. In `emulate.c`, 36h selects SS
even in 64-bit mode. OpSI takes that segment and `__linearize`
returns #SS on a noncanonical SS reference.

SDM Vol. 1 §3.3.7.1 and APM Vol. 3 §1.2.4 say to ignore 36h in
64-bit mode. The [prefix scanner](../model/insn_prefixes.sail)
keeps DS outside the KVM profile and the [system test](../system-emu/tests/test-basic.cpp)
expects #GP. Native OUTS without interception remains untested.

With the model at `a7467429` both hosts passed all 64 comparisons
in the [independent probe](../kvm/probe-rep-io.cpp), including
the eight earlier failures. An intercepted OUTS with SS and a
noncanonical source requires #SS(0) in the probe. Ordinary memory
operations still require #GP(0). The direct system-model tests
`outs_ignored_ss_override`, `outs_segment_order` and
`outs_reads_only_operand_width` also passed on both hosts.

### Segment prefix order in 64-bit mode

The A9 full runs exposed a second consequence of the KVM behavior.
`64 outsd from fs:[rsi] [prefix 2Eh]` executes F3 48 0F AE D3
(WRFSBASE RBX) followed by 64 2E 6F. With RSI = 3, FS.base set to
the mapped data page and page zero absent, both guests raised #PF
with error 0 at 10005h. Sail completed the instruction. The variant
uses a zero initial fill. It remains in the normal comparison.

A separate probe on the same two hosts used the A6b model
(`210dbf3f`). It varied the first base (64h or 65h), second
prefix (26h, 2Eh, 36h or 3Eh), prefix order, opcode and initial
fill. The WRGSBASE version starts with F3 48 0F AE DB. The counters
below are the changes in `io_exits` and `insn_emulation` per case.

| Instruction | Last override | Cases per host | Both counters | Guest vs. A6b |
| --- | --- | ---: | ---: | --- |
| 6E, 6F | ES, CS, SS or DS | 32 | +1 | #PF vs. completion |
| 6E, 6F | FS or GS | 32 | +1 | Both completed |
| AC, AD, A4, A5, A6, A7 | Either order | 192 | 0 | Both completed |

Linux `arch/x86/kvm/emulate.c` at `50d05c7c76c9` lines
4920–4942 repeatedly replaces `seg_override` during decoding.
Lines 4713–4718 use that final value for OpSI. Replacing FS with
CS changes the address from FS.base + 3 to 3. Reversing the
prefixes restores the mapped address. The counter measurements,
the reverse-order control and the unaffected ordinary loads
distinguish KVM emulation from a general prefix decoding rule.

The [prefix scanner](../model/insn_prefixes.sail) retains the
last override separately and applies it only to 6E/6F in 64-bit
mode with `kvm_guest` set. It depends solely on the instruction
bytes and execution environment. The [port output cases](../kvm/kvm-tests-misc.cpp)
compare the two orders, SS faults, and LODS controls. The
[system tests](../system-emu/tests/test-basic.cpp) also exercise
the normal model with KVM disabled. No comparison mask, fault
policy or variant generator changed.

The same model passed the 256 segment-order comparisons on each
host and all 396 REP OUTS fault comparisons. The ordinary Port
output category passed 130/130 with the regression cases added.
These commands rerun the three independent groups.

```sh
cmake --build build --target kvm_rep_io_probe
build/kvm/kvm_rep_io_probe --category='SS probe'
build/kvm/kvm_rep_io_probe --category='Segment order probe'
build/kvm/kvm_rep_io_probe --category='REP OUTS probe'
```

## Test runs

The usual 64-bit and compatibility harness passed 1,130 cases per
host with both fills before and after the zero-count correction.
It exercised CPL 0. The separate probes above keep their own
failure counts.

| Category | Passed per host |
| --- | ---: |
| [NEG and NOT](../kvm/kvm-tests-alu.cpp) | 224 |
| OR forms | 190 |
| Addition forms (shared generator) | 372 |
| [NOP forms](../kvm/kvm-tests-misc.cpp) | 58 |
| MWAIT (LOCK) | 4 |
| Port output | 112 |
| Port input | 106 |
| [System I/O](../kvm/kvm-tests-system.cpp) | 64 |

After the correction both hosts passed all 108 new
[16-bit tests](../kvm/test-vm86.cpp), including 16 zero-count
permission cases, and all 137 tests in the local
[system test binary](../system-emu/tests/test-basic.cpp). The
16-bit runner compares registers, memory and frames in protected
and virtual-8086 modes at CPL 3. Only the main harness compares
port logs.

The [VMX tests](../system-emu/tests/test-vmx.cpp) passed both
I/O exit checks on each host. An initial run included the older
INVPCID test that overwrote its own opcode. Repeating with the
test correction from `d6d17b0` gave 19 passes and zero failures
on each host. These are system-model tests. Hardware VMX exits,
real mode, alignment checking, concurrent atomicity, power-state
transitions and physical device timing were outside these runs.
There is no symbolic proof here.
