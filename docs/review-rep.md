# Repetition, scans and stores

The [index](instruction-forms.tsv) assigns 47 forms to five headings
in Intel SDM 093 Vol. 2B. AMD APM 4.11 Vol. 3 §1.2.6, Tables 1-6
through 1-8 (pp. 12–14, PDF 1341–1343), covers the prefixes even
where the APM column in the index is blank.

| SDM | Rows | Encoding | Widths in bytes | Forms |
| --- | --- | --- | --- | ---: |
| 4-563 | 1–3 | F3 6C/6D [INS](review-io.md#ins) | 1, 2, 4 | 3 |
| 4-563 | 4–7 | F3 AC/AD [LODS](review-l.md#lods) | 1, 2, 4, 8 | 4 |
| 4-563 | 8–11 | F3 A4/A5 [MOVS](review-extend.md#movs) | 1, 2, 4, 8 | 4 |
| 4-563 | 12–14 | F3 6E/6F [OUTS](review-out.md#outs) | 1, 2, 4 | 3 |
| 4-563 | 15–18 | F3 AA/AB STOS | 1, 2, 4, 8 | 4 |
| 4-563 | no rows | F2 6C/AC/A4/6E/AA | 1 | 5 |
| 4-565 | 1–4, 5–8 | F3 A6/A7 [CMPS](review-cmpx.md#cmps), AE/AF SCAS | 1, 2, 4, 8 each | 8 |
| 4-567 | 1–4, 5–8 | F2 A6/A7 CMPS, AE/AF SCAS | 1, 2, 4, 8 each | 8 |
| 4-616 | 1–4, 5–8 | AE/AF SCAS | 1, 2, 4, 8 | 4 |
| 4-677 | 1–4, 5–8 | AA/AB STOS | 1, 2, 4, 8 | 4 |

## REP

[Prefix decoding](../model/insn_prefixes.sail) records the last F2 or
F3. [String dispatch](../model/insn_dispatch.sail) selects repetition
by count alone for INS, LODS, MOVS, OUTS and STOS. The manuals list
F3 for these. On both KVM hosts F2 also repeats them, even with ZF
initially set. This covers the five additional indexed bytes and the
wider counterparts as an observed extension. See
[SDM-275](intel-sdm-issues.md#sdm-275).

Address size selects CX, ECX or RCX and the same width of the source
and destination indices. Only the relevant indices change. The source
uses DS by default and accepts a segment override. The destination
always uses ES. DF selects an increment or decrement by the operand
size. The width is one byte for the even opcode in each pair. The
odd opcode selects word or dword, or qword with REX.W in 64-bit code.
Port data is capped at a dword. REX.W leaves the count width alone.
The five operations preserve the arithmetic flags.

Zero count skips the data access. The [I/O check](../model/vmx.sail)
in the reviewed source precedes this test. Further iterations
recheck permission. The [OUTS review](review-out.md#permissions-and-zero-counts)
records the earlier zero-count permission defect. For 67h in 64-bit
code, zero count can still clear high halves on the Xeon. The same
is true for a first fault on the non-I/O forms. See
[SDM-04](intel-sdm-issues.md#sdm-04) and
[SDM-44](intel-sdm-issues.md#sdm-44).

**REP remains partial for two guest I/O differences.** Repeating
the two [REP INS probes](review-io.md#open-kvm-difference) on each
host gave four failures in four cases including both fills. Both
paths took #PF(2) at 200000h. F3 6C logged seven KVM reads versus
one Sail read. With F3 66 6D starting two bytes before that page,
KVM saved RCX = 3 and RDI = 1FFFFEh. Sail had completed one store
and saved RCX = 2 and RDI = 200000h. SDM p. 4-564 allows an input
before a faulting write. The KVM batching behavior remains distinct
from the per-element loop. The [SS override probe](review-out.md#ss-override-in-64-bit-mode)
had eight failures in 64 cases on each CPU, four with REP. For 36h
and a noncanonical OUTS source KVM took #SS(0) and Sail #GP(0).
Unprefixed segment controls and ordinary string sources agreed.
Neither probe establishes native port behavior.

## REPE and REPNE

REPE and REPZ are aliases, as are REPNE and REPNZ. The operation
tables in both manuals include qwords, which the prose before APM
Tables 1-7 and 1-8 omits. Each completed iteration decrements the
count. F3 stops on a difference and F2 on equality. The first
comparison does not consume the incoming ZF. An empty repeat leaves
all six arithmetic flags unchanged. The count and comparison can
both terminate on the final element. With RCX initially 100000001h,
an early stop after one byte leaves ECX zero but RCX nonzero.
See [SDM-276](intel-sdm-issues.md#sdm-276) and
[SDM-277](intel-sdm-issues.md#sdm-277).

A fault saves the instruction's starting IP. The indices and count
reflect completed elements. The [fault path](../model/fetch_execute.sail)
restores the incoming flags on the Xeon. On the Ryzen the last
completed comparison supplies them. The first fault therefore
preserves the original flags on both hosts. The [CMPS record](review-cmpx.md#cmps)
also covers the vendor-specific order of the two reads. The loop
can return between iterations for single-step and data breakpoint
traps. This review did not measure fast-string grouping or inject
asynchronous interrupts.

## SCAS and STOS

APM Vol. 3 pp. 334–335 and 354–355 (PDF 1661–1662 and 1681–1682)
agree with the SDM opcode tables. Each explicit spelling and its
B/W/D/Q alias encode the same implicit memory operand with no
ModR/M. The accumulator is AL, AX, EAX or RAX. SCAS subtracts the
memory value from it and sets CF, PF, AF, ZF, SF and OF as for SUB.
STOS writes exactly that many bytes from the accumulator. Both
preserve RAX. Only a successful access advances the DI index, with
wrap at the selected address size. See [SDM-278](intel-sdm-issues.md#sdm-278)
and [SDM-280](intel-sdm-issues.md#sdm-280).

LOCK gives #UD. A null ES in protected mode or a reference beyond
its limit gives #GP(0), even with a 36h prefix. A readable code
segment in ES permits a scan and rejects a store. A noncanonical
address gives #GP(0) in 64-bit mode. Translation can fault with
#PF, including across the last byte of a page. See
[SDM-279](intel-sdm-issues.md#sdm-279). CPL 3 alignment checking
remains [outside the model](x86-64-completeness-checklist.md).

## Evidence and scope

The source review starts at `07281f9`. Targeted runs used the
existing `210dbf3` (A6b) model libraries. They predate the I/O
permission change, so these counts do not validate the new denied
zero-count path. The independent failure counts above are separate
from the following passing cases. Each row gives results per host
for the Ryzen Threadripper 7980X and Xeon Platinum 8562Y+.

| Test group | Passed |
| --- | ---: |
| [Scan and store](../kvm/kvm-tests-baseline.cpp) | 568 |
| Count-only repeat | 208 |
| String ops | 150 |
| [CMPS operands](../kvm/kvm-tests-misc.cpp) | 92 |
| String comparison faults | 126 |
| REP addr32 first fault | 28 |
| [Protected 16-bit and VM86](../kvm/test-vm86.cpp) | 184 |

Both fills run with full comparison of the defined flags. The first
two groups use both directions in 32- and 64-bit code. The scan
and store cases include failed first and third accesses, stopping
before a fault, and simultaneous termination. The 16-bit tests
contrast wrapping DI with an out-of-range EDI after the first
iteration. They also cover the extra F2 byte forms. All 184 passed
the model-only exception checks. Native probes on both CPUs confirmed
the remaining-count examples and the eight-byte step of REP STOSQ.
