# Single-table vector permutations and VPERM2

These nine SDM 093 Vol. 2C headings cover 44 [indexed forms](instruction-forms.tsv),
14 VEX and 30 EVEX. APM pages are from Vol. 4, revision 3.27 of
APM 4.11. Add 2,068 for the combined PDF page. All use mandatory
prefix 66. The maps are 0F3A for immediate and 0F38 for variable
control. I2 and T2 have separate headings.

| SDM | APM | Name | Immediate opcode | Variable opcode | Forms |
| --- | ---: | --- | --- | --- | ---: |
| 5-494 | 1334 | VPERM2F128 | W0 06 | | 1 |
| 5-496 | 1336 | VPERM2I128 | W0 46 | | 1 |
| 5-498 | 1338 | VPERMB | | W0 8D | 3 |
| 5-500 | 1340 | VPERMD | | W0 36 | 3 |
| 5-500 | 1387 | VPERMW | | W1 8D | 3 |
| 5-511 | 1362 | VPERMILPD | W0/W1 05 | W0/W1 0D | 10 |
| 5-517 | 1365 | VPERMILPS | W0 04 | W0 0C | 10 |
| 5-522 | 1368 | VPERMPD | W1 01 | W1 16 | 5 |
| 5-526 | 1371 | VPERMPS | | W0 16 | 3 |
| 5-529 | 1373 | VPERMQ | W1 00 | W1 36 | 5 |

## A VEX.128 memory overread

VPERMILPD and VPERMILPS take one control per output element in
the variable forms. The data come from VEX.vvvv and the controls
from r/m. With an immediate the data come from r/m and vvvv is
reserved. Both manuals specify m128 at VL = 128 and m256 at
VL = 256. See the opcode rows on pp. 5-511 and 5-517 and
APM pp. 1363 and 1366.

The original [variable operations](../model/insn_vex_arith.sail)
read a 256-bit control vector even when computing only the low
128 bits. The [immediate PD operation](../model/insn_vex_imm.sail)
did the same with its data. At the last legal address for m128
Sail raised #PF. The immediate PS operation already used VL.
A search for other constant 256-bit calls to `decode_vex_src`
found only instructions restricted to YMM or paths guarded by
VEX.L outside these three cases.

Commit `db010004` reads each operand at VL and shares the
[permutation helpers](../model/insn_simd.sail) with EVEX.
Each 128-bit lane operates independently. A variable selection
uses control bits 1 through 0 in each PS dword or bit 1 in each
PD qword. The immediate PS version reuses all four two-bit
selectors per lane. The immediate PD version uses one bit
per output qword across the full vector. See the
[short lengths](intel-sdm-issues.md#sdm-570) and
[intrinsic signatures](intel-sdm-issues.md#sdm-571).

## Other selections

The [VPERM2 selector](../model/insn_vex_imm.sail) uses immediate
bits 1 through 0 for the low half and 5 through 4 for the high.
Values 0 and 1 choose the two halves of vvvv and 2 and 3 choose
the halves of r/m. Bits 3 and 7 zero the respective results.
Bits 2 and 6 have no effect. Bits above 255 always clear. Even
when both halves are zeroed the m256 source must be accessible.
See [SDM-568](intel-sdm-issues.md#sdm-568).

Variable VPERMB, VPERMW, VPERMD, VPERMPS, VPERMQ and VPERMPD
use vvvv indices into the r/m data. [packed_permute](../model/insn_simd.sail)
reduces each index modulo the element count in the whole
vector. Multiple outputs can select the same input. In EVEX.256
VPERMPS, C6h in dword six selected dword six, demonstrating that
the [printed slice](intel-sdm-issues.md#sdm-575) loses a bit.
Immediate VPERMQ and VPERMPD use four two-bit selectors within
each 256-bit half. EVEX.512 repeats the same controls on the
upper half. See the [YMM forms](intel-sdm-issues.md#sdm-572),
[lower slice](intel-sdm-issues.md#sdm-573),
[PD intrinsics](intel-sdm-issues.md#sdm-574),
[PS indices](intel-sdm-issues.md#sdm-576) and
[VPERMQ length rule](intel-sdm-issues.md#sdm-577).

[EVEX variable](../model/insn_evex_perm.sail) and
[immediate](../model/insn_evex_imm.sail) forms merge or zero
each disabled destination and clear bits above VL. All have
type E4NF, with the no-broadcast variant for B and W. An empty
mask still reads memory. Full or Full Mem disp8 scales by VL in
bytes. Broadcast reads one element and scales by its size.
These operations move bits without changing RFLAGS or MXCSR,
including signaling NaN bit patterns.

## Encoding checks

[VEX](../model/insn_vex_dispatch.sail) VPERM2F128 and VPERMIL
require AVX. The other VEX forms require AVX2. The model
[profiles](../model/insn_baseline.sail) advertise AVX2 with
AVX. VPERM2 and the VEX whole-vector forms require L = 1.
VEX VPERMILPD uses W0 and EVEX uses W1. The existing tests for
unassigned W0 on VEX VPERMQ and VPERMPD retain the observed
vendor distinction. Zen 4 executed both and Emerald Rapids
raised #UD. Neither manual defines a portable W0 operation.

[EVEX](../model/insn_evex_forms.sail) requires AVX512VBMI for
B, AVX512BW for W and AVX512F for the other families, plus
AVX512VL below 512 bits. See [SDM-569](intel-sdm-issues.md#sdm-569).
Only B, W and VPERMIL allow 128-bit EVEX forms. The immediate
forms reserve vvvv and V'. VPERM2 is VEX only and uses vvvv
as an input alongside its immediate.

## Hardware checks

At `0a867ac9` each host passed 52 of 64 page-end tests. The
other 12 stopped at the unexpected Sail #PF before KVM comparison.
The three affected byte strings using [RDI] were
`C4 E2 71 0C 07`, `C4 E2 71 0D 07` and `C4 E3 79 05 07 39`.
With the regenerated model all 64 passed unchanged on the Ryzen
Threadripper 7980X and Xeon Platinum 8562Y+. Both CPUs accepted
the last 16 bytes and faulted one byte later.

The following totals per host include those 64 cases, another
2,168 [operand and mask tests](../kvm/kvm-tests-avx-perm.cpp)
and 720 [16-bit comparisons](../kvm/test-vm86.cpp), with both
register fills. Each host passed all 2,952 cases.

| Mode | Completed | #UD | #PF | #GP |
| --- | ---: | ---: | ---: | ---: |
| Long 64 | 804 | 68 | 244 | 0 |
| Compatibility 32 | 804 | 68 | 244 | 0 |
| Protected 16 | 224 | 0 | 0 | 136 |
| Virtual 8086 | 0 | 360 | 0 | 0 |

Decoding the emitted programs with iced-x86 1.21.0 in each
vendor mode confirmed 44 register, 44 memory and 24 broadcast
forms completing in each of protected 16, compatibility 32 and
long 64. The existing AVX perm category passed 1,542 cases per
host. A further 440 temporary comparisons per host checked
VPERM2 and VPERMIL VEX.W1, EVEX.L'L = 3, zeroing without k and
register EVEX.b. With b set, Zen 4 accepted the register
encodings that allow memory broadcast and Emerald Rapids gave
#UD. Both gave #UD on VPERMB and VPERMW.

An independent native run compared the full ZMM destination
and MXCSR with byte copies indexed by the manual formulas.
It exercised every immediate in all 18 immediate forms and
each low control byte in every element of the 26 variable
forms. Both hosts passed 11,264 comparisons. These samples do
not exhaust vector contents and writemasks. Native real mode,
CPL3 #AC, an AVX-only CPU and AVX10-only configurations were
not tested.
