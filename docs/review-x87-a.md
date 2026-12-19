# F2XM1 through FICOM and FICOMP

Checked SDM 093 Vol. 2A pp. 3-307–341 and APM 4.11 Vol. 5
pp. 218–251 and 319–320 (combined PDF pp. 4235–4268 and 4336–4337).
The 16 entries have 59 opcode rows and 54 [indexed forms](instruction-forms.tsv).
Five no-operand spellings select the same encodings as ST(1).
All use the [D8–DF dispatchers](../model/insn_x87.sail) except the
separate WAIT in FCLEX.

## F2XM1, FABS, FCHS and FCOS

* D9 F0 computes `2^ST(0) − 1`. The defined input
  interval includes both −1 and +1. The tests also cover signed
  zeros, +0.5 and both signs of the smallest extended subnormal.
* D9 E1 clears the sign and D9 E0 flips it. Neither operation needs
  to classify the input. The tests include signaling NaNs, unsupported
  encodings and subnormals with invalid and denormal exceptions unmasked.
* D9 FF replaces ST(0) with its cosine. For a finite normal operand
  with magnitude at least 2^63, `x87_trig_source` sets C2 and leaves
  ST(0) alone. An infinity or an unsupported encoding takes the invalid
  path. The existing `x87 trig range` cases include the boundary and
  both adjacent extended values, with condition codes initially set
  and clear.

## Addition and division

D8 and DC select binary32 and binary64 memory operands. DA and DE
select signed dwords and words. In each group /0 adds, /6 divides
ST(0) by the source and /7 divides the source by ST(0). Integer zero
widens to positive zero. For floating-point sources, `x87_mem_op`
undoes the quieting of a signaling NaN during widening. It
accounts for invalid operands and reverse division by zero before
reporting a denormal memory operand.

| Operation | Write ST(0) | Write ST(i) | Write ST(i) and pop |
| --- | --- | --- | --- |
| Add | D8 C0+i | DC C0+i | DE C0+i |
| Destination divided by other operand | D8 F0+i | DC F8+i | DE F8+i |
| Other operand divided by destination | D8 F8+i | DC F0+i | DE F0+i |

The pop follows a successful write. With invalid or zero divide
unmasked, no result is written and TOP stays put. Both hosts distinguish
0/0, 1/0, infinity/0 and NaN/0 in the popping forms. See
[SDM-72](intel-sdm-issues.md#sdm-72) for the measured status words.

The [host helpers](../emu-shared/x86-externals-common.cpp) save the host
x87 environment, use guest precision and rounding controls, collect
exception flags and C1 with FNSTSW, then restore the host environment.
Register arithmetic uses the guest denormal, overflow and underflow
masks so that an interrupted operation or an adjusted exponent is
visible to Sail. The existing range tests include unmasked division
underflow and denormal divisors.

## FBLD and FBSTP

DF /4 pushes an exact 18-digit packed BCD value including the sign
of zero. DF /6 rounds according to FCW.RC, stores and pops. Tests cover
the negative 18-digit limit, ties in every rounding direction, a carry
into a nineteenth digit, a quiet NaN, an empty source and a full stack.
Masked invalid stores produce the BCD indefinite. An unmasked invalid
operation suppresses the store and pop. The address check on Zen 4
can fault first. See `x87 store faults` and
[SDM-69](intel-sdm-issues.md#sdm-69) for store permissions.

Two defects surfaced in the memory path shared with FLD and FSTP m80.

* At a page boundary, a single ten-byte store incorrectly left all
  bytes untouched on Emerald Rapids. With eight or nine writable bytes,
  KVM and direct execution both committed the low eight before #PF.
  Zen 4 left the destination unchanged. For one through seven writable
  bytes neither CPU committed a byte. Both retained TOP on a fault.
  The [harness](../kvm/kvm-harness.cpp) now resets and compares the
  last mapped page for every case. Previously a partially written
  FBSTP result first surfaced in a later FBLD on the same page.
* Both CPUs compute the high word's offset separately. In a 16-bit
  segment ending at FFFFh, DI = FFF8h places the word at 0000h.
  DI = FFF7h puts it at FFFFh and the word crosses the limit.
  On this #GP, only the Intel CPU commits the low qword. Address size
  32 also wraps at 4 GiB before applying the segment base. Native
  runs with GS and 67h distinguished the two possible words by sign.
  All four instructions used the word at GS:0 on both hosts.
  Sail now applies the [field offset](../model/mem.sail) after
  resolving EIP/RIP-relative addressing once. AMD checks both store
  fields in advance.

## FCLEX and FNCLEX

DB E2 clears FSW bits 7–0 and 15, preserving TOP, the condition codes,
data, tags, FCW and MXCSR. The 9B in FCLEX is a separate
[WAIT](../model/insn_dispatch.sail). It checks CR0.MP together with TS,
then the [pending x87 exception](../model/exceptions.sail). DB E2
checks EM or TS and skips the pending exception check. With CR0.NE
set and an outstanding invalid operation, both hosts took #MF on
WAIT and completed FNCLEX. The pending cases also check #MF before
a memory fault for other waiting instructions. See
[SDM-68](intel-sdm-issues.md#sdm-68).

## FCMOVcc

DA C0+i, C8+i, D0+i and D8+i use CF, ZF, CF OR ZF and PF respectively.
DB with the same ModR/M bytes inverts each predicate. The model blends
ST(0) with ST(i) and preserves the destination tag on an untaken move.
Both CPUs check both tags even when the move is untaken. A masked
stack fault writes the indefinite. The tests exercise every ST(i)
and every combination of the relevant input flags.
[SDM-70](intel-sdm-issues.md#sdm-70) concerns the CPUID reference.

## Comparisons

* D8 D0+i and D8 D8+i compare ST(0) with ST(i). The corresponding
  /2 and /3 memory forms use binary32 and binary64 for D8 and DC. DA and
  DE select FICOM and FICOMP for signed dwords and words. The results
  greater, less, equal and unordered give C3:C2:C0 = 000, 001, 100
  and 111. FCOMP and FICOMP pop once. DE D9 compares ST(0) with
  ST(1) and pops twice. The decoder normalizes the older DC D0+i,
  DC D8+i and DE D0+i register aliases.
* DB F0+i and DB E8+i write ZF:PF:CF in the same order and clear
  OF, SF and AF. DF in place of DB adds a pop. The E8+i forms allow
  a quiet NaN without raising invalid. Signaling NaNs and unsupported
  formats still raise invalid. See [SDM-71](intel-sdm-issues.md#sdm-71).
* With nonempty operands, the integer-flag forms preserve C1 on
  both hosts. An unmasked invalid comparison can report unordered
  while suppressing the pop. The model follows those observations.
  See [SDM-01](intel-sdm-issues.md#sdm-01) and
  [SDM-02](intel-sdm-issues.md#sdm-02).

## FDECSTP and FFREE

D9 F6 decrements TOP modulo eight, leaving the physical registers
and tags intact. DD C0+i marks just the selected register empty,
leaving TOP unchanged. The tests cross TOP = 0 and free every logical
register at TOP = 3. The model records the last instruction for
these stack controls on AMD and leaves the saved pointers and opcode
undefined on Intel. Compare SDM Vol. 1 §§8.1.8 and 8.3.11 with APM
Vol. 1 §§6.2.5 and 6.4.7–9.

## Evidence and limits

* Decoding the [x87 operands](../kvm/kvm-tests-x87-cc.cpp) listing
  with iced-x86 found all 54 keys in both 64-bit and 32-bit
  compatibility mode, counting 9B DB E2 as FCLEX. Each mode contributes
  870 completions, 78 expected #PFs and 24 expected #MFs across both
  fills, including the related FSTP m80 boundary checks. Before the
  store fix the 1,944 cases passed on AMD. Exactly 16 Intel cases
  differed on the final page, all at the eight- or nine-byte split.
  The separate `x87 m80 addressing` category adds eight ordinary
  RIP-relative cases and sixteen FS wrap faults on FSGSBASE hosts.
* The [16-bit runner](../kvm/test-vm86.cpp) compares FCW, FSW, the
  abridged physical tag word and all 80 bits of every occupied ST(i).
  The initial 216 cases covering all 54 forms in protected mode and
  VM86 passed on each CPU. The segment probes add 140 cases including
  both address sizes, code-segment permissions and illegal LOCK prefixes.
  See the [integrated runs](review-runs.md) for suite results.
* The KVM tests exercise the host x87 helpers on the same CPUs as
  the hardware reference. They do not independently establish the
  numerical accuracy of the transcendental functions. Real mode,
  alignment checks at CPL 3, external FERR#/IGNNE# signaling with
  CR0.NE clear and CPUs without FPU or CMOV are outside these tests.
  The probes compare occupied registers and status directly. The
  saved pointer fields and full two-bit tags require separate
  environment-save tests.
