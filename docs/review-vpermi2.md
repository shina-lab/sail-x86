# Two-table permutations and integer expansion

Checked the 48 [indexed forms](instruction-forms.tsv) against Intel
SDM 093 Vol. 2C and AMD APM 4.11 Vol. 4. The references below use
printed pages. All rows use EVEX.66.0F38.

| SDM | Family | Opcode | Rows | APM |
|---|---|---|---:|---|
| 5-503–504 | VPERMI2B | 75 W0 | 3 | 1342–1343 |
| 5-505–510 | VPERMI2W/D/Q/PS/PD | 75 W1, 76, 77 | 15 | 1344–1353 |
| 5-533–534 | VPERMT2B | 7D W0 | 3 | 1375–1376 |
| 5-535–540 | VPERMT2W/D/Q/PS/PD | 7D W1, 7E, 7F | 15 | 1377–1386 |
| 5-541–543 | VPEXPANDB/W | 62 W0/W1 | 6 | 1389–1390, 1395–1396 |
| 5-544–545 | VPEXPANDD | 89 W0 | 3 | 1391–1392 |
| 5-546–547 | VPEXPANDQ | 89 W1 | 3 | 1393–1394 |

The [form checks](../model/insn_evex_forms.sail) require AVX512F
and AVX512VL below 512 bits. Permuting bytes additionally requires
VBMI and words require BW. Expanding bytes or words requires VBMI2.
The destination merges with its old contents or clears disabled
elements, and bits above VL are cleared. Zeroing requires an actual
writemask. These instructions preserve RFLAGS and MXCSR, including
PS/PD, which move bit patterns without FP arithmetic.

## Two-table permutations

The [decoder](../model/insn_evex_perm.sail) supplies two input tables
and indices to [packed_permute2](../model/insn_simd.sail). With
N elements per vector, the low log2(N) bits index the element and
the next bit selects table one (0) or table two (1). This works
across the entire vector. Higher index bits have no effect.

| Family | Old destination | EVEX.vvvvv | ModR/M.r/m |
|---|---|---|---|
| VPERMI2 | indices | table one | table two |
| VPERMT2 | table one | indices | table two |

Both CPUs give 50h for the low byte of VPERMI2B XMM with index EFh
and table one containing 41h through 50h. The printed operation
would give 42h ([SDM-578](intel-sdm-issues.md#sdm-578)). VPERMT2
instead looks up the old destination when the selector bit is clear
([SDM-579](intel-sdm-issues.md#sdm-579)). Tests include all offsets
of both tables, aliases, high source registers and indices with all
unused bits set.

Type E4NF requires reading the entire memory table, or the scalar
broadcast, even with no active outputs or no index requesting table
two ([SDM-580](intel-sdm-issues.md#sdm-580)). The disp8 scale is
the size of that read. B/W are E4NF.nb. APM pp. 1342, 1352, 1375
and 1385 mention 32-bit broadcasts for them, but both machines
reject these encodings. D/PS accept m32bcst and Q/PD accept m64bcst.
For their register forms with b=1, Zen 4 ignores b while Emerald
Rapids raises #UD.

## Integer expansion

VPEXPAND reserves vvvv and reads from r/m. The operand can be a
register or memory at all three lengths. See
[SDM-581](intel-sdm-issues.md#sdm-581),
[SDM-582](intel-sdm-issues.md#sdm-582) and
[SDM-583](intel-sdm-issues.md#sdm-583). The APM register descriptions
sometimes imply two explicit inputs. Only the source and old merge
destination contribute data.

The [expansion helper](../model/insn_simd.sail) takes the source
element for an active lane from the count of active lanes below it.
Memory reads use a dense mask of that many low bits for the complete
active set. The displacement scale is one element. An empty mask
suppresses the read. Each host accepted every prefix length from
one element through the complete vector with the final byte at
the page end and raised #PF when the start moved ahead one byte.
The tests use masks ending in the highest lane to distinguish a
dense prefix read from individual reads at output offsets.

## Verification

The [32/64-bit tests](../kvm/kvm-tests-avx-perm.cpp) and
[16-bit tests](../kvm/test-vm86.cpp) share a
[form list](../kvm/two-table.h). Decoding with iced-x86 1.21.0
found all 120 alternatives in each mode, comprising 48 register,
48 vector memory and 24 broadcast forms. A11 at 0a867ac9 gave
the following results.

| Category | Threadripper 7980X | Xeon Platinum 8562Y+ |
|---|---:|---:|
| Permute and expand | 5,736 passed | 5,736 passed |
| Protected 16-bit and VM86 | 768 passed | 768 passed |

The model-only 16-bit suite also passed 768 cases. Protected-mode
tests include the final legal and first excessive segment offsets.
VM86 requires #UD. Real mode, independent CPUID feature toggles,
CPL3 alignment checks and AVX10.1 hardware remain untested.

The [SMT checks](../proofs/check-permute-expand.py) compare the two
lookups and blend for one symbolic index with a single lookup in
the concatenated tables. Sail 0.20.1 narrows the dividend of a
qword remainder to signed 64 bits in SMT. The check removes bit 63
before taking the remainder because it is a multiple of every
possible modulus. The hardware tests keep that bit set. Z3 proved
all 12 combinations of vector and element width and the expansion
index calculation for every position in a 64-bit mask. The latter
uses an independent sum of the selected lower bits. These checks
start after operand decoding and exclude memory accesses.
