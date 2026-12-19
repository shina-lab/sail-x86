# VERR and VERW

SDM Vol. 2C pp. 5-162–163 and APM Vol. 3 pp. 500–502 specify
0F 00 /4 and /5 with a word selector. Each has three indexed
spellings, o16, o32 and o64. The operand-size prefixes do not
change the source width. Only the low word of a register or
two bytes of memory supply the selector. The address size and
segment override apply to memory. Only ZF changes on success.
Neither manual marks a result bit undefined.

## Selection and validation

The [0F decoder](../model/insn_dispatch.sail) dispatches Group 6.
[The group handler](../model/insn_baseline.sail) takes the raw
ModR/M.reg digit, ignoring REX.R, and honors REX.B for the
source. Both CPUs fetch the addressing bytes before rejecting
a bad digit, mode or prefix. The old decoder could raise #UD
instead of #GP(0) on a 16-byte encoding. The same early exit
affected SLDT, STR, LLDT, LTR, LAR and LSL. The fix decodes the
whole address first and still defers the operand read until
after checking the encoding and mode.

[Table lookup](../model/mem.sail) uses TI and the full eight-byte
entry. The [null and limit tests](intel-sdm-issues.md#sdm-452)
clear ZF without reading a descriptor for selectors 0–3, an
unavailable LDT or an entry extending past the limit. Selector
7 can identify the first LDT entry. A valid lookup reads just
one entry with supervisor privilege. VERR and VERW neither set
the accessed bit nor read the upper eight bytes of a long system
descriptor. See the [descriptor breakpoint tests](review-descriptors.md#descriptor-breakpoints).

System descriptors fail both checks. VERR accepts data segments
and readable code. VERW requires writable data. For ordinary
segments, CPL and RPL must each be at most DPL. A readable
[conforming code segment](intel-sdm-issues.md#sdm-453) passes
VERR regardless of both privilege levels. The [presence bit](intel-sdm-issues.md#sdm-454)
has no effect on ZF. Neither instruction loads the segment.

The source read can raise #GP(0) or #SS(0) for a segment limit
or noncanonical address. Paging can fault on the source or
[the implicit descriptor read](intel-sdm-issues.md#sdm-455).
A fault after the handler has provisionally cleared ZF restores
the prior flags in [the instruction step](../model/fetch_execute.sail).
CPL 3 alignment checking remains a shared gap.

## AMD memory VERW

SDM Vol. 2C p. 5-163 specifies #UD for LOCK, real mode and
virtual-8086 mode. APM Vol. 3 §1.2.5 excludes VERW from the list
of lockable instructions. Its p. 502 specifies #UD in real and
virtual-8086 modes. The original Sail decoder enforces these
rules before reading the selector. The Threadripper 7980X
deviates in the memory form of VERW.

| Probe | Zen 4 | Emerald Rapids |
| --- | --- | --- |
| Native CPL 3, F0 0F 00 2F, selectors 0 and 2Bh (SS) | ZF = 0, 1 | SIGILL for both |
| KVM 64-bit and compatibility code, same bytes, 0, 10h and 38h | ZF = 0, 1, 0 | #UD |
| Same with unmapped source | #PF, read | #UD |
| Noncanonical source, 64-bit mode, DS or SS default | #GP(0) or #SS(0) | #UD |
| Real and virtual-8086 modes, VERW m16, with and without LOCK | Reads the word and tests write permission | #UD |
| Real and virtual-8086 modes, VERW AX | #UD | #UD |
| LOCK VERW AX or LOCK VERR m16 | #UD | #UD |

The native test pointed RDI at a word, ran the four bytes and
saved ZF with SETZ. The KVM tests initialized arithmetic flags
both clear and set. On Zen 4 only ZF changed. A real-mode guest
set GDTR.base to 2000h, GDTR.limit to 1Fh and placed writable
data at index 2. With DS.base zero, 0F 00 2E 00 30 read the word
at 3000h. Selectors 0 and 10h gave ZF = 0 and 1. Offset FFFFh
gave #GP(0). A virtual-8086 guest used a writable DPL 3 entry
at 18h and SS offsets FFFEh and FFFFh. The first gave ZF = 1,
the second #SS(0). Both tests gave the same results with LOCK.

APM Vol. 3 describes CPUID.80000021H:EAX[5] (VERW_CLEAR) in
terms of the memory form's microarchitectural effect. It gives
no alternative decoding rules. The native AMD host returned
00062FCFh (bit 5 clear) and KVM_GET_SUPPORTED_CPUID returned
18020367h (bit 5 set). Clearing bit 5 in the real-mode guest
left the outcomes unchanged. This evidence supports the
observed behavior on this processor only. These tests establish
no buffer-clearing or timing properties.

Two independent sweeps exposed the discrepancy before any
changes. The first tried LOCK with all Group 6 digits and
15–17 byte encodings. Of 288 cases, 160 failed per host on
instruction length and eight more failed on AMD on VERW m16.
The second varied the mode, LOCK, opcode, address and length.
It found 458 mismatches in 2,064 cases on AMD and 428 on Intel.
The 30 extra AMD failures concerned LOCK VERW m16. No compared
state was masked.

## Checks of the manual rules

A separate [KVM test](../kvm/kvm-tests-system.cpp) sweep on A10b
varied all 256 descriptor access bytes, all four RPLs, both
instructions, compatibility and 64-bit code and both initial
fills. All 8,192 cases passed on each host. The permanent tests
also exercise REX.RB, GDT and LDT limits, a word ending at the
page boundary, a split word, noncanonical addresses and a limit
that prevents a descriptor page fault. The [16-bit monitor](../kvm/test-vm86.cpp)
separates CPL from RPL and checks a word crossing the SS limit.

Before the length fix, both hosts disagreed with Sail in 60 of
104 length cases and six of 58 selected 16-bit cases. Automatic
prefix variants added 30 mismatches on Zen 4 and 22 on Emerald
Rapids. The regenerated model passed all of the following checks
on each host. These totals describe the manual rules and exclude
the independent AMD memory VERW probes documented above.

| Selected tests | Zen 4 | Emerald Rapids |
| --- | ---: | ---: |
| Segment verification, including operands | 364 | 364 |
| Descriptor instruction length | 104 | 104 |
| Descriptor breakpoints | 496 | 496 |
| Split system descriptors | 480 | 480 |
| Descriptor queries | 768 | 768 |
| System descriptor loads | 164 | 164 |
| System store | 406 | 406 |
| Prefix variants from the baseline and system templates | 4,734 | 3,899 |
| 16-bit protected and virtual-8086 modes | 58 | 58 |
| System model basic tests | 152 | 152 |
