# Packed high and low interleaves and exclusive OR

Checked all 64 [indexed forms](instruction-forms.tsv) in SDM 093
Vol. 2B against the following printed pages of APM 4.11. All use
map 0F with ModR/M. The unpack opcodes are listed in byte, word,
dword and qword input order.

| SDM | Family | Forms | Opcode | APM Vol. 4 | APM Vol. 5 |
|---|---|---:|---|---|---|
| 4-502 | PUNPCKHBW, HWD, HDQ, HQDQ | 27 | 68, 69, 6A, 6D | 698–710 | 203–208 |
| 4-512 | PUNPCKLBW, LWD, LDQ, LQDQ | 27 | 60, 61, 62, 6C | 711–723 | 209–214 |
| 4-530 | PXOR, VPXOR, VPXORD, VPXORQ | 10 | EF | 724–725, 1663–1666 | 215–216 |

## Interleave and memory width

For [MMX](../model/insn_mmx.sail), take the upper or lower 32 bits
of the two 64-bit registers. For [legacy XMM](../model/insn_sse_int.sail),
[VEX](../model/insn_vex_int.sail) and [EVEX](../model/insn_evex_int.sail),
select the upper or lower 64 bits within **each** 128-bit lane.
[packed_unpack](../model/insn_simd.sail) alternates elements from
the two selected halves, starting with the first input. A zero
second input therefore zero-extends elements from the selected
half. See [SDM-241](intel-sdm-issues.md#sdm-241).

The MMX low forms 0F 60–62 accept m32. They previously used
mmx_read_rm, which reads a qword. This faulted with four to seven
bytes left on a mapped page or with DI = FFFCh and a segment
limit of FFFFh. The APM Vol. 5 diagrams on pp. 209, 211 and 213
label the source mem64. Their prose, opcode tables, the SDM and
both hosts agree on m32. The fix takes either the physical MM
register's low dword or a dword memory read. No test of operand
data was added.

Checked the other callers of the qword helper and the indexed MMX
memory operands. Only these three mm/m32 inputs need the short
read. MMX PUNPCKH reads all eight bytes. MOVD and PINSRW use
separate operand-size paths. The [VEX](../model/insn_vex.sail)
and [EVEX](../model/insn_evex.sail) helpers retain full-width
vector reads, or one scalar for embedded broadcast.

EVEX unpack uses E4NF for DQ and QDQ, permitting m32 and m64
broadcasts, and E4NF.nb for BW and WD. An all-zero mask or a
mask selecting only elements supplied by source 1 still requires
the entire memory operand. Apply one mask bit per output element
after interleaving. APM Vol. 4 pp. 709, 712, 716 and 722 give
32, 16, 64 and 32 bits respectively for HWD, LBW, LDQ and LWD.
The operations actually mask 16, 8, 32 and 16 bits respectively,
as in the SDM KL lists. Both CPUs match these granularities with
alternating masks. See [SDM-243](intel-sdm-issues.md#sdm-243)
and [SDM-244](intel-sdm-issues.md#sdm-244).

## Exclusive OR

PXOR computes the bitwise XOR of both inputs. EVEX.W selects
dword or qword elements for VPXORD or VPXORQ, including the
writemask, broadcast size and compressed displacement. These
Type E4 forms suppress memory faults on disabled elements.
In particular an unused broadcast with all mask bits clear
does not read the source. [SDM-245](intel-sdm-issues.md#sdm-245)
records the fixed low-element indices in the masking pseudocode.
[SDM-246](intel-sdm-issues.md#sdm-246) covers intrinsic signatures.

## Encoding and architectural state

* Legacy forms read the old destination as input 1. For VEX and
  EVEX, vvvv selects input 1. ModR/M.reg names the destination,
  and r/m supplies input 2. NP selects MMX, which has no qword
  interleave. Prefix 66 selects SSE2 for legacy XMM. Legacy
  vectors preserve all bits above bit 127. VEX and EVEX clear
  above VL. EVEX supports both merging and zeroing.
  See [SDM-242](intel-sdm-issues.md#sdm-242).
* Checked [VEX forms](../model/insn_vex_dispatch.sail) and
  [EVEX forms](../model/insn_evex_forms.sail). VEX.128 and
  VEX.256 require AVX and AVX2 respectively and ignore W. EVEX
  BW and WD require AVX512BW and ignore W. DQ and QDQ, like
  VPXORD and VPXORQ, use AVX512F with W0 and W1 respectively.
  Short EVEX lengths additionally require AVX512VL.
* Checked [legacy decoding](../model/insn_dispatch.sail) and
  [state guards](../model/exceptions.sail). The Type 4 legacy
  XMM reads need 16-byte alignment at default MXCSR. With an
  unmapped operand the short-form controls cover #NM for TS,
  #UD for legacy EM and missing OSFXSR on XMM, and #UD for
  missing OSXSAVE or vector state on VEX and EVEX. With CR0.NE
  set, MMX checks pending #MF first. On success MMX sets TOP to
  zero and all tags valid, and sets bits 79:64 of its destination
  to ones. RFLAGS and MXCSR are unchanged by the reviewed
  instructions. No undefined bits were excluded.

## Differential results and build identities

The review started at `07281f9`. The Sail change is `a1045cb` and
the [shared tests](../kvm/packed-arithmetic.h) are `0d8f74e`.
Sail 0.20.1 passed `--just-check --all-modules x86.sail_project`.
The independent harness used copies of the A6b libraries generated
at `210dbf3`. A second experiment changed only the low MMX memory
read in a separate copy of that build's generated C++ to 32 bits.
The latter isolates the fault cause. With the regenerated model
at `ecbfcba`, the [integrated run](review-runs.md) passed all 1,964
unpack and XOR inputs, 560 control inputs and 640 protected 16-bit
and VM86 inputs on each host. The separate sweep below was run
only with the two earlier builds.

Both the Ryzen Threadripper 7980X and xeon3 (Xeon Platinum 8562Y+)
gave these counts **per host**, with both initial register fills.

| Suite | A6b passed | 32-bit read experiment passed |
|---|---:|---:|
| [Packed unpack and XOR](../kvm/kvm-tests-avx-int.cpp) | 1,952 / 1,964 | 1,964 / 1,964 |
| [Unpack and XOR controls](../kvm/kvm-tests-avx-int.cpp) | 560 / 560 | 560 / 560 |
| [16-bit protected mode and VM86](../kvm/test-vm86.cpp) | 628 / 640 | 640 / 640 |
| Separate MMX boundary sweep | 232 / 280 | 280 / 280 |

The sweep used FLDPI followed by 0F op 3F, with MM7 as destination,
for the seven MMX opcodes at RDI = 0x200000 minus 0 through 9,
in 32- and 64-bit mode. The 48 failures were the three low unpacks
with four through seven mapped bytes. A6b raised #PF while both CPUs
completed. The new page tests reproduced that difference at four
bytes. The 16-bit tests showed #GP in A6b where hardware completed
at the segment limit. One byte farther on, both faulted.

For each 32- and 64-bit mode and fill, iced-x86 decoding of the
normal test inputs identified all 146 combinations of 64 register
forms, 64 memory forms and 18 broadcasts. The 16-bit monitor
covers these same combinations in protected mode and in VM86,
where VEX and EVEX give #UD. Also checked 14 MMX segment boundaries
per mode and fill.

The evidence is source inspection and differential tests. It does
not include an independent proof, exhaustive invalid-prefix tests,
AVX10.1 feature discovery, CPL3 alignment checking or external
x87 exception signaling.
