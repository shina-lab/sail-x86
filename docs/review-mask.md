# INSERTPS and the opmask instructions

Reviewed all 66 [indexed forms](instruction-forms.tsv) in the following
entries. Pages are printed pages in SDM 093 Vol. 2A and APM 4.11 Vol. 4.
The opcode column omits 0F, ModR/M and the prefix. The opmask sources
are a then b, each restricted to the selected input width.

| SDM | APM | Family | Rows | Opcode | Operation |
|---|---|---|---:|---|---|
| 3-461 | 192–194 | INSERTPS | 3 | 3A 21 ib | Insert a dword, then clear selected lanes |
| 3-513 | 197–200 | KADD | 4 | 4A | a + b truncated to the width |
| 3-515 | 203–206 | KANDN | 4 | 42 | (~a) AND b |
| 3-516 | 201–202, 207–208 | KAND | 4 | 41 | a AND b |
| 3-517 | 209–212 | KMOV | 16 | 90–93 | Transfer and zero-extend to register width |
| 3-519 | 213–216 | KNOT | 4 | 44 | Complement |
| 3-520 | 220–223 | KORTEST | 4 | 98 | Test for all zeros and all ones in a OR b |
| 3-522 | 217–219, 224 | KOR | 4 | 45 | a OR b |
| 3-523 | 225–228 | KSHIFTL | 4 | 3A 32/33 ib | Logical left shift |
| 3-525 | 229–232 | KSHIFTR | 4 | 3A 30/31 ib | Logical right shift |
| 3-527 | 233–236 | KTEST | 4 | 99 | Test a AND b and (~a) AND b for zero |
| 3-529 | 237–239 | KUNPCK | 3 | 4B | Concatenate low halves, a above b |
| 3-530 | 240–243 | KXNOR | 4 | 46 | Complement of a XOR b |
| 3-531 | 244–247 | KXOR | 4 | 47 | a XOR b |

## INSERTPS

Checked [legacy SSE4.1](../model/insn_sse_fp.sail),
[VEX.128](../model/insn_vex_imm.sail) and
[EVEX.128](../model/insn_evex_imm.sail). All use 66. VEX requires
AVX and ignores W. EVEX requires AVX512F, W0, no mask or broadcast,
and Tuple1 Scalar with disp8 scaled by four. The SDM exception classes
are 5 and E9NF. Legacy copies the old destination XMM and preserves
the upper vector bits. VEX and EVEX copy the vvvv source and clear
bits above the XMM. Immediate bits 7:6 select the register source
lane. Memory reads exactly four bytes regardless of those bits.
Bits 5:4 select the destination and bits 3:0 independently zero lanes
after insertion. Even an all-zero result still requires the load.
An SNaN is copied as bits, with no MXCSR or RFLAGS effects.

[SDM-100](intel-sdm-issues.md#sdm-100) records the reversed VEX.L
exception. The APM VEX operand column on p. 193 says mem128. Page 192,
the SDM, and the successful load of the last four bytes before an
unmapped page on both CPUs agree on mem32.

## Opmask registers

Checked [VEX form validation and features](../model/insn_vex_dispatch.sail),
[register selection](../model/insn_vex.sail),
[execution](../model/insn_vex_int.sail) and
[immediate shifts](../model/insn_vex_imm.sail). The 63 encodings use
VEX with AVX-512 state enabled. A mask result always clears bits above
the result width, even at a zero shift count. k0 is an ordinary
register. The operations leave MXCSR unchanged. RFLAGS are preserved
except for the two tests, whose ZF and CF respectively give the two
conditions in the table and whose OF, SF, AF and PF clear. No
undefined result bits were excluded.

* Most B/W/D/Q forms select 66.W0, NP.W0, 66.W1 and NP.W1. The byte
  forms require AVX512DQ, the word forms AVX512F except KADDW and
  KTESTW (DQ), and the larger forms AVX512BW. Three-register forms
  require L1 and take their first input from vvvv. The others require
  L0 and reserved vvvv = 1111b.
* KUNPCKBW, WD and DQ use 66.W0, NP.W0 and NP.W1 for 8, 16 and
  32 input bits. BW needs AVX512F, WD and DQ need AVX512BW. Shifts
  use 66 with the even opcode for B/W and odd for D/Q. W selects the
  larger of each pair. The full unsigned immediate counts, so a
  shift by the width or more produces zero.
* KMOV 90 reads a k register or memory. Opcode 91 writes only memory.
  Opcodes 92 and 93 require register ModR/M and move from and to a GPR.
  Their D/Q forms use F2.W0 and F2.W1. The GPR forms use 32-bit
  registers except for the two indexed 64-bit-only KMOVQ rows. All
  memory forms transfer exactly 1, 2, 4 or 8 bytes. A 32-bit GPR
  result clears the upper half in 64-bit mode.
* SDM Tables 2-65 and 2-66 assign K20 to register operations and K21
  to the KMOV RM and MR encodings. Form and state failures give #UD
  before operand access. TS gives #NM on enabled valid instructions,
  including an unmapped KMOV source. The [CR0 tests](../kvm/kvm-tests-cr0.cpp)
  and [compatibility cases](../kvm/kvm-tests-compat-avx.cpp) also
  cover vendor differences. Zen 4 accepts an extended k register in
  ModR/M.reg or an active vvvv and uses the low three bits where the
  Xeon raises #UD in 64-bit mode. For F2.W1 KMOV with a GPR in
  compatibility mode the Xeon uses 32 bits. Zen 4 transfers 64 bits,
  observable in a round trip despite APM p. 211 footnote 1. Sail
  explicitly distinguishes the vendors in both cases.

See [SDM-101](intel-sdm-issues.md#sdm-101) for KANDNB inputs,
[SDM-102](intel-sdm-issues.md#sdm-102) for the shift immediates and
[SDM-103](intel-sdm-issues.md#sdm-103) for KTEST flags.

## Evidence and limits

The [insertion cases](../kvm/kvm-tests-avx-perm.cpp) include every
pair of lane indices, each zero mask, page edges and VEX.L=1.
The [opmask cases](../kvm/kvm-tests-misc.cpp) include distinct and
aliased operands, carry out of the selected width, high bits set
outside the tested width, non-sign-bit flag inputs, counts 0, 1,
width−1, width, width+1 and 255, KMOV page boundaries and #UD ahead
of #PF for forbidden memory operands.

With separately linked KVM templates and the 2d77217 model, both
register fills gave 604 `Insertion forms` and 874 `Opmask forms`
passes on each CPU. The table includes generated variants and other
instructions in those templates. All passed.

| KVM template | Threadripper 7980X | Xeon Platinum 8562Y+ |
|---|---:|---:|
| avx-perm | 31,379 | 31,377 |
| misc | 6,896 | 7,063 |
| compat-avx | 398 | 422 |
| cr0 | 3,040 | 3,054 |

Successful inputs decoded with iced-x86 1.21.0 cover all 73 combinations
of Code and register or memory source/destination in 64-bit mode and
71 in compatibility mode per fill. The two KMOVQ GPR rows account
for the difference.

A separate copy of the SIMD monitor from `b1d90f8` tested the same
71 combinations with 16-bit addressing and checked #UD for VEX and
EVEX in VM86. The first run required successful stores through DS
loaded from CS. That expectation failed 16 times per host. The code
segment was read-only and Sail agreed with KVM. The repeat checked
both #GP(0) through that segment and successful writes through DS
loaded from SS. The final 1,296 cases per host passed, including both
fills and both modes. These inputs used [DI] at offset 400h, outside
the committed 32/64-bit tests.

The checks do not constitute an independent proof. Real mode,
AVX10, every possible immediate and register alias, and all competing
fault combinations were outside these hardware runs.
