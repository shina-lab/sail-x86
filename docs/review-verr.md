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

## Alignment checking

SDM Vol. 2C p. 5-163 and APM Vol. 3 pp. 501–502 specify
#AC(0) on an odd word operand when CPL=3, CR0.AM=1 and
RFLAGS.AC=1. The same applies to [LAR and LSL](review-descriptors.md#lar-and-lsl)
(SDM Vol. 2A pp. 3-536, 3-575 and APM Vol. 3 pp. 412, 421).
The old model completed a misaligned read of a null selector.
All four queries now [check the linear address](../model/insn_baseline.sail)
after segment and canonicality checks, before paging and
selector validation. Register sources and implicit descriptor
reads bypass the check. Intel LAR bits 19–16 remain undefined.

The [regression](../system-emu/tests/test-basic.cpp) uses an
odd GDTR base and aligned and unaligned selector words. It
covers null, writable user data and out-of-bounds selectors,
a split word, an unmapped word, a noncanonical address,
supervisor mode and each enable bit cleared separately.
On #AC the test checks that RIP, ZF, CR2 and the query
destination stay intact.

A native CPL 3 probe on each CPU used the selectors 0, 1, 3,
4, 7, 2Bh (user data), 33h (user code), FFFBh and FFFFh.
For each selector it ran the four queries with AC clear and
set, using offsets 0, 1, 2, 4094, 4095, 4096 and 4097 around
a page protected with PROT_NONE, plus a noncanonical address
ending in 1. For an inaccessible word the selector value is
immaterial. For each instruction on both CPUs the 144 trials
gave 63 completions, 27 alignment faults, 36 page faults and
18 general-protection faults. In particular, an odd address
with alignment checking enabled gave #AC even if the first
or last byte was inaccessible. A noncanonical address gave
#GP(0). The LOCK controls are discussed below.

## AMD memory VERW

SDM Vol. 2C p. 5-163 specifies #UD for LOCK, real mode and
virtual-8086 mode. APM Vol. 3 §1.2.5 excludes VERW from the list
of lockable instructions. Its p. 502 specifies #UD in real and
virtual-8086 modes. The Sail decoder enforces these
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

## Second pass

The model retains the #UD rules in SDM Vol. 2C p. 5-163 and
APM Vol. 3 §1.2.5 and p. 502. The AMD behavior is reproducible
with valid and invalid selectors. Neither manual provides an
exception for the memory form, and the CPUID bit discussed
above does not identify this behavior. This entry remains
partial. No comparison or exception expectation was relaxed.

The native LOCK controls used the same 144 inputs per instruction.
LOCK VERR always gave #UD. LOCK VERW always gave #UD on Intel
and matched the ordinary VERW outcomes on AMD.

The regular KVM cases passed on each host, including 364
segment verification, 104 instruction length, 496 descriptor
breakpoint, 480 split system descriptor and 798 descriptor
query comparisons. The 46 VERR and VERW checks in the 16-bit
monitor passed on both CPUs and in both model-only runs.
The system test binary passed 169/169 on each host.

Independent differential probes used both initial fills.
The following counts are separate from CTest.

| Comparison | Zen 4 passed | Emerald Rapids passed |
|---|---:|---:|
| 32/64-bit VERR and VERW | 1,520/1,520 | 1,520/1,520 |
| Same cases with LOCK | 1,140/1,520 | 1,520/1,520 |
| Protected 16-bit and virtual-8086 memory operands | 100/160 | 160/160 |

* The 32/64-bit sweep used register and memory sources and
  every indexed operand size in each mode. The 18 selectors
  were 0–4, 7, 8, 10h, 13h, 18h, 28h, 38h, 40h, 48h, 53h,
  5Bh, FFFBh and FFFFh. Another 20 cases used GDT entry 7
  with RPL 0 and 3 for each access byte 02h, 10h, 12h, 16h,
  18h, 1Ah, 1Eh, 92h, F2h and 9Eh. This includes absent
  descriptors, read-only and writable data, system entries,
  readable conforming code and selectors rejected by privilege.
  All 380 AMD differences were LOCK VERW m16 completing where
  Sail raised #UD, 76 per mode and size pair. An independent
  KVM run with arithmetic flags initially clear gave ZF=1 in
  35 of the 190 such cases and ZF=0 in 155. Each matched the
  same case without LOCK.
* At SS:FFFEh the 16-bit sweep used 0, 3, 4, 7, 18h, 2Bh,
  30h, 33h, FFFBh and FFFFh with writable data at GDT index
  6. AMD differed on 20 protected-mode LOCK VERW cases and
  40 virtual-8086 VERW cases with or without LOCK. The VERR
  controls agreed throughout.
* A separate real-mode KVM guest tested both instructions
  with AX or memory at 3000h, both LOCK settings, 11 selectors,
  two initial flag patterns and two CPUID configurations.
  Intel gave #UD in all 352 cases. AMD gave #UD in 264 and
  completed all 88 VERW memory cases. Only 10h and 13h,
  selecting non-present writable DPL 3 data, set ZF. The
  writable descriptor in GDT entry zero did not make null
  selectors valid.

## Reproducing the 16-bit difference

Run `kvm/kvm_vm86 --verw` from the build directory for a direct
comparison. This smaller test places a null selector or a writable
DPL 3 data selector (18h) at SS:FFFEh. It varies LOCK, mode and
both initial arithmetic flag patterns. A completed VERW clears
ZF for the null selector and sets it for 18h, then reaches INT3.
A #UD saves the original IP and arithmetic flags with RF set.

| Direct comparison | Zen 4 passed | Emerald Rapids passed |
|---|---:|---:|
| Protected 16-bit VERW | 4/4 | 4/4 |
| Protected 16-bit LOCK VERW | 0/4 | 4/4 |
| Virtual-8086 VERW | 0/4 | 4/4 |
| Virtual-8086 LOCK VERW | 0/4 | 4/4 |

The command exited with status 1 on AMD and 0 on Intel. All 12
differences were completions on AMD where Sail raised #UD.
`kvm/kvm_vm86 --model-only --verw` passed 16/16 on both hosts.

CTest runs `kvm_verw_observations` via `kvm/kvm_vm86 --check-verw`.
It checks each complete saved frame, handler IP, flags, registers
and CR2 against separate expectations. Sail follows the manuals
on both hosts. The KVM expectation uses the CPU vendor to select
the observed Zen 4 behavior on AMD and the manual rules on Intel.
A Zen 2 EPYC 7V12 raised #UD for LOCK VERW and VM86 VERW as
the manuals require, so on AMD either outcome is accepted.
Both hosts passed all 16 cases.
