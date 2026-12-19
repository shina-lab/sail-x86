# Packed integer compares, compression and conflict detection

Each entry covers 128, 256 and 512 bits. The 42 indexed forms
include 48 SDM rows because the byte and word compression entries
list memory and register destinations separately.

| SDM Vol. 2C | APM Vol. 4 | Forms | EVEX.66 opcode | Required AVX-512 subset |
| --- | --- | ---: | --- | --- |
| 5-456 VPCMPB, VPCMPUB | 1270–1271, 1276–1277 | 6 | 0F3A.W0 3F, 3E /r ib | BW |
| 5-459 VPCMPD, VPCMPUD | 1272–1273, 1278–1279 | 6 | 0F3A.W0 1F, 1E /r ib | F |
| 5-462 VPCMPQ, VPCMPUQ | 1274–1275, 1280–1281 | 6 | 0F3A.W1 1F, 1E /r ib | F |
| 5-465 VPCMPW, VPCMPUW | 1284–1285, 1282–1283 | 6 | 0F3A.W1 3F, 3E /r ib | BW |
| 5-468 VPCOMPRESSB, VPCOMPRESSW | 1290–1291, 1296–1297 | 6 | 0F38.W0/W1 63 /r | VBMI2 |
| 5-471 VPCOMPRESSD | 1292–1293 | 3 | 0F38.W0 8B /r | F |
| 5-473 VPCOMPRESSQ | 1294–1295 | 3 | 0F38.W1 8B /r | F |
| 5-475 VPCONFLICTD, VPCONFLICTQ | 1310–1313 | 6 | 0F38.W0/W1 C4 /r | CD |

The [EVEX decoder](../model/insn_evex_dispatch.sail) checks mode
and AVX-512 state, then [the encoding and subset](../model/insn_evex_forms.sail)
before testing CR0.TS. All short forms require VL in the AVX-512
profile. Invalid encodings raise #UD before #NM or a data fault.
The unused vvvv and V' fields for compression and conflict must
be all ones on the wire. The forms reject LL = 3, zeroing with
aaa = 0 and register-source EVEX.b. These integer operations
leave flags and MXCSR unchanged. Neither manual requires any
result bit to be undefined.

## Compare predicates

[The comparison handlers](../model/insn_evex_imm.sail) read the
first vector from EVEX.vvvvv and the second from ModR/M.r/m. The
[immediate](intel-sdm-issues.md#sdm-550) selects equality, less
than, less than or equal, false, unequal, [greater than or equal](intel-sdm-issues.md#sdm-551),
greater than or true, in that order. Each lane uses the selected
signed or unsigned order. Both manuals reserve bits 7:3. Both
tested processors ignored them. The SDM [signed word operation](intel-sdm-issues.md#sdm-553)
has an inconsistent variable name. See also the [intrinsic signatures](intel-sdm-issues.md#sdm-557).

The old value of the writemask is applied even when it is also
the destination. The result replaces the whole k register. Inactive
lanes and unused high bits become zero. EVEX.z and destination
extensions above k7 are invalid. Disabled memory lanes suppress
faults. Even the constant predicates must read enabled lanes.
Dwords and qwords permit a [single-element broadcast](intel-sdm-issues.md#sdm-552).
Compressed disp8 scales by the vector size or the broadcast width.

## Compression

[The handlers](../model/insn_evex_perm.sail) read ModR/M.reg
and write ModR/M.r/m. Each selected lane moves to the position
given by the number of selected lower lanes. The [shared helper](../model/insn_simd.sail)
packs the source before writing the destination. Register writes
use a contiguous mask of that population count. Elements above
the packed prefix but within VL merge or zero. Bits above VL
always clear. A memory operand receives just the packed prefix.
Its disp8 scale is one element. An empty mask suppresses the
store, while [z on a store](intel-sdm-issues.md#sdm-555) raises
#UD even for that mask.

The SDM heading drops the P in [VPCOMPRESSW](intel-sdm-issues.md#sdm-554).
APM pp. 1291, 1293, 1295 and 1297 show a fixed zero for EVEX.z
in the encoding column despite allowing zeroing in the register
syntax and prose. Both processors accepted register zeroing.
The example on p. 1290 names lane 63 but its printed mask has
only 15 hex digits. The five listed lanes require 80000000_00001061h.

## Conflict detection

[The conflict helper](../model/insn_evex_arith.sail) compares lane
i with every lower lane j across the whole vector. Bit j of the
result element records equality. Higher bits clear. The mask only
controls [destination writeback](intel-sdm-issues.md#sdm-556).
An inactive earlier lane can still match an active later one.
Both the vector and scalar broadcast sources must be read even
with an empty mask, as in SDM Table 2-52 (E4NF) and APM pp. 1310
and 1312. The last readable byte and an unmapped page distinguish
this from the fault suppression in VPCMP.

## Comparisons and limits

The A11 model passed the following cases on both hosts, including
both initial fills. The prefix and field totals use only the AVX
compare, permute, special and exception templates.

| Cases | Zen 4 | Emerald Rapids |
| --- | ---: | ---: |
| [VPCMP predicates](../kvm/kvm-tests-avx-cmp.cpp) | 1,296 | 1,296 |
| [VPCOMPRESS and VPCONFLICT](../kvm/kvm-tests-avx-special.cpp) | 480 | 480 |
| [16-bit protected and virtual-8086 modes](../kvm/test-vm86.cpp) | 336 | 336 |
| AVX cmp | 460 | 460 |
| AVX special | 2,808 | 2,936 |
| Masked store CR2 | 116 | 116 |
| Variant prefixes | 15,957 | 15,588 |
| Variant fields | 26,842 | 26,856 |

The tests exercise all sizes, sign-bit differences, in-place
writes, sparse masks, packed displacements, fault suppression,
faulting broadcasts and reserved encodings. The 16-bit tests
use [DI] and registers for every form. Virtual-8086 mode rejects
EVEX. Real-mode and missing-subset behavior received source
review. Neither host offers an AVX10-only profile. No comparison
mask or Sail change was needed for the indexed operations.

## Compatibility-mode limit at 4 GiB

An additional sweep of 15,864 encodings per host included invalid
EVEX fields and compatibility-mode aliases. AMD matched throughout.
Intel had 18 mismatches, all from the same three-byte instruction.
For example, `62 72 FD 09 63 CA` in compatibility mode decodes as
[BOUND](review-arpl.md#bound) with ModR/M 72h and displacement −3.
EDX = 0 puts the first dword at DS:FFFFFFFDh. Sail raised #GP(0)
and Emerald Rapids raised #PF.

A second sweep used 11 offsets near the end of the 32-bit address
space, DS and SS, and altered descriptor bases and limits. All
1,144 cases matched on AMD. Intel differed in 252 cases spanning
MOV, BOUND, MOVDQU, VERR, VPCMPD, VPCONFLICTD and VPCOMPRESSD.
With base zero and limit FFFFFFFFh Intel reached paging where
[the model](../model/mem.sail) checked the limit first. A nonzero
base or a smaller limit restored agreement.

To reproduce the distinction with one dword read, set EDI to
FFFFFFFEh, use a flat data segment in compatibility mode and run
`8B 07`. Map the last page below 4 GiB and page zero independently.
Put 12345678h at FFFFFFFCh and 9ABCDEF0h at zero. Separate KVM
guests gave the following outcomes.

| Mapped pages | Zen 4 | Emerald Rapids |
| --- | --- | --- |
| Neither | #GP(0) | #PF at FFFFFFFEh |
| Last page only | #GP(0) | #PF at zero |
| Last page and 100000000h, page zero absent | #GP(0) | #PF at zero |
| Last page and page zero | #GP(0) | EAX = DEF01234h |

SS override gave #SS(0) on AMD and the same wrap on Intel. A
flat FS and read-only DS also wrapped on Intel. A base of 11002h
or a limit of FFFFEFFFh restored #GP(0). SDM Vol. 3A §6.3 p. 6-5
explicitly permits implementation-dependent behavior at a limit
of FFFFFFFFh. APM Vol. 2 §2.3 p. 28 requires limit checks in
compatibility mode. The model retains the permitted limit fault.
Matching the Xeon would also require wrapping the second page in
the common memory access and translation helpers. The two sweeps
above remain recorded differences from that processor.
