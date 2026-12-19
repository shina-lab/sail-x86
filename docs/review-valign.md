# Alignment, blending, broadcasting and compression

Compared 38 [indexed forms](instruction-forms.tsv) with Intel SDM
093 Vol. 2C and AMD APM 4.11 Vol. 4. The table uses printed pages.

| SDM | Family | Rows | APM | Map and opcode |
|---|---|---:|---|---|
| 5-4–6 | VALIGND/Q | 6 | 811–814 | 66 0F3A 03 /r ib |
| 5-9–11 | VBLENDMPD/PS | 6 | 821–824 | 66 0F38 65 /r |
| 5-12–19 | VBROADCAST | 20 | 829, 831–835, 844–847 | 66 0F38 18–1B /r |
| 5-26–27 | VCOMPRESSPD | 3 | 856–857 | 66 0F38 8A /r W1 |
| 5-28–29 | VCOMPRESSPS | 3 | 858–859 | 66 0F38 8A /r W0 |

All five groups move bit patterns, including signaling NaNs. They
preserve RFLAGS and MXCSR and clear register destination bits above VL.
EVEX forms require AVX512F and, below 512 bits, AVX512VL. Additional
DQ requirements appear below. The [EVEX form checks](../model/insn_evex_forms.sail)
reject zeroing without a writemask. The KVM tests check invalid
encodings and disabled vector state with an unmapped operand to
distinguish #UD from a memory fault.

## VALIGN and VBLENDM

[VALIGN](../model/insn_evex_imm.sail) concatenates the vvvvv source
above the r/m source. For N dwords (W0) or qwords (W1), output lane i
takes lane i + (imm8 mod N) across the whole concatenation. The
writemask controls the subsequent merge with the old destination or
zero. Type E4NF requires a full vector read, or one element with
broadcast, even with an empty mask. The immediate is missing from the
operand table ([SDM-379](intel-sdm-issues.md#sdm-379)).

[VBLENDM](../model/insn_evex_perm.sail) uses the mask to choose r/m
when set and the vvvvv source or zero when clear. With aaa=0 all lanes
take r/m. Type E4 reads only selected elements, or one broadcast
element if any lane takes it. PS reads four bytes and PD reads eight
([SDM-380](intel-sdm-issues.md#sdm-380)). On APM p. 823 the YMM
description gives the wrong element and source widths. Some ZMM
descriptions omit the broadcast alternative for VALIGN or VBLENDM.
Both hosts support the opcode tables' broadcast forms. On register
forms with b=1, Zen 4 ignores b and Emerald Rapids raises #UD.

## VBROADCAST

[VEX](../model/insn_vex_arith.sail) W0 opcodes 18, 19 and 1A repeat
m32, m64 and m128 respectively. SS permits XMM and YMM destinations.
SD and F128 require YMM. AVX2 adds XMM register sources for SS and SD.
F128 remains memory-only. See [SDM-381](intel-sdm-issues.md#sdm-381)
and [SDM-382](intel-sdm-issues.md#sdm-382).

[EVEX](../model/insn_evex_perm.sail) repeats the indicated input
tuple, scales disp8 by its size in bytes and applies the writemask
at dword (W0) or qword (W1) granularity. Both VEX and EVEX reserve
the encoded vvvv field.

| Opcode | W0 | W1 | Destination | Source |
|---|---|---|---|---|
| 18 | SS | reserved | XMM/YMM/ZMM | XMM or m32 |
| 19 | F32X2 | SD | YMM/ZMM | XMM or m64 |
| 1A | F32X4 | F64X2 | YMM/ZMM | m128 |
| 1B | F32X8 | F64X4 | ZMM | m256 |

F32X2, F64X2 and F32X8 require AVX512DQ. Check the SDM opcode rows
against the feature labels on APM pp. 831–832, the extra YMM F64X4
on p. 835 and the AVX/AVX2 distinction on p. 846. The YMM F64X2
operation also clears the upper half of ZMM on both hosts
([SDM-383](intel-sdm-issues.md#sdm-383)).

The old EVEX decoder fetched the entire tuple before masking. In
type E6, a memory element is required only when at least one copy
is selected. With four bytes mapped at the end of a page,
VBROADCASTF32X4 to ZMM succeeds with k=0x1000 and faults with
k=0x2000. With the base unmapped and only the last output selected,
F32X2 reports base+4 in CR2. The same bug affected the corresponding
integer broadcasts and scalar VPBROADCASTB/W/D/Q.

The new `evex_broadcast_input` folds each copy's mask into the low
tuple mask with shifts and OR. The existing [masked load](../model/insn_simd.sail)
then performs the selected reads. A native guard-page test on each
host checked 16 floating-point and integer broadcasts to ZMM at
every tuple element boundary with zero and each single bit 0–16.
Both hosts gave identical results across the 1,116 trials.

## VCOMPRESS

[Opcode 8A](../model/insn_evex_perm.sail) takes input from ModR/M.reg
and writes r/m. The vvvvv field is reserved and type E4.nb excludes
broadcast. Memory destinations forbid zeroing. In the
[packing helpers](../model/insn_simd.sail), each selected source
lane moves to the position given by the population count of lower
mask bits. With k=0x8a, VCOMPRESSPD takes bits 127:64, 255:192
and 511:448 of ZMM, correcting the ranges in the example on APM
p. 856. The remaining register lanes merge or clear. A memory
destination receives only the compact prefix, with length in bytes
equal to the effective mask population times the element size.
The disp8 scale is one element. An empty mask suppresses the store.

The old masked store checked selected elements in ascending order
on both vendors. For two dwords compressed at 0x1ffffc with the page
at 0x200000 absent, Zen 4 reports 0x200000 in CR2 and Emerald Rapids
reports 0x200003. If the first selected byte faults, both report that
byte. Native probes of dense stores, sparse VMOVDQU, VPMOVDB/DW,
VMASKMOVPS and VPMASKMOVD reproduced the vendor difference. A sparse
store may leave a hole over the page boundary. Loads still reported
the first failing access.

The shared store helper now checks the first and last selected bytes
on Intel before writing anything. It derives one-hot masks from the
lowest set bit and the leading zero count after truncating to the
lane count. Both masks vanish for an empty store. AMD retains the
per-element checks. The pass selection depends on the vendor and
operation. No new control flow depends on the data or mask.

## Mask properties

[The Sail SMT checks](../proofs/check-masked-memory.py) extract the
mask calculations from both fixes. For every 64-bit mask, each
broadcast input must be read exactly when a selected destination
lane has that index modulo the tuple length. The store probes must
select the first and last lanes found by scanning the truncated
mask, and the write pass must visit the full truncated set. Z3
proved all 21 broadcast shapes and the variable-length store
property. These properties cover the masks alone. KVM exercises
address generation, paging and fault ordering.

## Differential tests

The [32-bit compatibility and 64-bit tests](../kvm/kvm-tests-avx-perm.cpp)
cover every effective align count plus wraparound, aliases, merging,
zeroing, excess mask bits, unaligned accesses, compressed displacements,
state checks and faults at the final guest page. The harness compares
CR2 and memory after a fault. The [16-bit tests](../kvm/test-vm86.cpp)
exercise protected mode, including #GP on compress stores to a
read-only data segment and successful writes using SS. VM86 rejects
these encodings. Decoding the emitted bytes with iced-x86 1.21.0
identified 75 distinct legal alternatives per mode, comprising 28
register, 35 memory and 12 broadcast forms.

Baseline KVM comparisons used matching A9 generated code, headers and
libraries from ecbfcba. Counts are passes over total cases.

| Test category | Zen 4 | Emerald Rapids |
|---|---:|---:|
| Broadcast forms | 880/880 | 880/880 |
| Broadcast masks | 232/600 | 232/600 |
| Align blend compress | 1,776/1,776 | 1,728/1,776 |
| Masked store CR2 | 116/116 | 82/116 |
| 16-bit protected and VM86 | 324/324 | 324/324 |

On each host 300 broadcast cases raised an extra #PF and 68 gave
the wrong CR2. Intel also had 48 compress and 34 related store CR2
differences. Sail type-checking succeeded. An independent experiment
applying the mask fold and vendor probes in a private copy of the
generated A9 C++ passed all 3,372 cases in the first four categories
on each host. Regenerated Sail results belong to the integration
run. Coverage remains partial for real mode, CPL3 alignment checks,
independent feature disabling and AVX10.1 hardware.
