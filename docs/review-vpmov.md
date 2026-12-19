# VPMOV mask transfers and narrowing moves

All 78 [indexed forms](instruction-forms.tsv) in these eight headings
use EVEX.F3.0F38 and reserve vvvv. Each mnemonic has 128-, 256-
and 512-bit forms. The table lists the first page in
[Intel SDM 093, Vol. 2C](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=580)
and in [AMD APM 4.11, Vol. 4](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=3547).
For the six narrowing groups, entries in each row are in truncating,
signed-saturating and unsigned-saturating order.

| SDM | APM | VPMOV suffixes | Opcodes (hex) | Memory size | Rows |
| --- | --- | --- | --- | --- | ---: |
| 5-574 | 1479, 1527, 1481, 1495 | B2M, W2M, D2M, Q2M | 29, 29, 39, 39 | none | 12 |
| 5-577 | 1483, 1503, 1515 | DB, SDB, USDB | 31, 21, 11 | VL/4 | 9 |
| 5-581 | 1485, 1505, 1517 | DW, SDW, USDW | 33, 23, 13 | VL/2 | 9 |
| 5-585 | 1487, 1493, 1489, 1491 | M2B, M2W, M2D, M2Q | 28, 28, 38, 38 | none | 12 |
| 5-588 | 1497, 1507, 1519 | QB, SQB, USQB | 32, 22, 12 | VL/8 | 9 |
| 5-592 | 1499, 1509, 1521 | QD, SQD, USQD | 35, 25, 15 | VL/2 | 9 |
| 5-596 | 1501, 1511, 1523 | QW, SQW, USQW | 34, 24, 14 | VL/4 | 9 |
| 5-600 | 1529, 1513, 1525 | WB, SWB, USWB | 30, 20, 10 | VL/2 | 9 |

## Mask transfers

The [form table](../model/insn_evex_forms.sail) and
[arithmetic dispatch](../model/insn_evex_arith.sail) select B/W
with AVX512BW and D/Q with AVX512DQ. W selects the wider member
of each pair. Every short form here and below needs AVX512VL.
Both mask transfers are register-only (E7NM). EVEX.aaa, z and b
must all be zero. K0 is a data operand. ModR/M.reg can name a
mask destination up to K7. Extending that index raises #UD.
Both hosts ignore B and X extensions of a mask source in r/m.

`avx_vpmov2m` puts each lane's top bit at the corresponding mask
index and clears all higher bits. `avx_vpmovm2` replicates each
low mask bit across a whole lane. Vector bits above VL clear.
The SDM has issues in the [mnemonics](intel-sdm-issues.md#sdm-600)
and [intrinsic mask widths](intel-sdm-issues.md#sdm-601).

## Narrowing

All eighteen moves require W=0, b=0 and AVX512F for dword and
qword inputs or AVX512BW for word inputs. The
[store helper](../model/insn_evex.sail) takes a vector from
ModR/M.reg before modifying r/m. The
[lane operation](../model/insn_simd.sail) preserves lane order
across 128-bit boundaries. Truncation retains the low bits.
[Signed saturation](../model/branchless.sail) clamps a signed
source to the signed destination range. Unsigned saturation clamps
an unsigned source to the unsigned maximum, even for a set high bit.

The reduced width determines both the disp8 multiplier in bytes
and the first cleared bit of a register destination. The low lanes
merge or zero under one mask bit per input. This includes byte
results for VPMOVUSQB despite the 32-bit mask wording in APM
p. 1519. Register zeroing works on both hosts even where APM
encoding tables show z=0. Memory destinations reject z=1.
Inactive lanes suppress stores and their faults (E6). The masked
store checks active addresses before committing any writes.
See also the SDM [short QB forms](intel-sdm-issues.md#sdm-602)
and [QD names](intel-sdm-issues.md#sdm-603).

Both groups leave flags and MXCSR intact. No output is specified
as undefined. No observed value substitutes for an undefined
value in the reviewed model paths.

## Evidence

Against model `7a429ad2`, Threadripper 7980X and Xeon 8562Y+
each passed all 3,816 [mask and narrowing tests](../kvm/kvm-tests-avx-narrow.cpp)
and 804 existing AVX narrow tests. The new 32- and 64-bit tests
exercise extreme values and adjacent limits, aliasing, reserved
encodings, unaligned compressed displacements and masked stores
on a page boundary. The [protected 16-bit and VM86 tests](../kvm/test-vm86.cpp)
passed all 744 comparisons on each host. A separate real-mode
probe confirmed #UD for 132 encodings per host. Model-only
probes checked 2,112 cases per host over all combinations of
CPUID.(7,0):EBX[16,17,30,31], including #UD before a missing page
on a disabled narrowing store. No AVX10-only profile was exercised.

Z3 returned unsat for all eight existing 128-bit properties in
[prop_vpmov2m](../proofs/prop_vpmov2m.sail) and
[prop_vpmovm2](../proofs/prop_vpmovm2.sail). Those compare
standalone expressions. A separate attempt to translate the
generic model helpers to SMT failed on symbolic widths, so these
results do not establish equivalence for the full implementation.
