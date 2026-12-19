# Vector insertion and conditional SIMD memory access

Compared 22 [indexed keys](instruction-forms.tsv) against SDM 093
Vol. 2C and APM 4.11 Vol. 4. The table uses printed page numbers.

| SDM | APM | Family | Keys | Map and opcode |
|---|---|---|---:|---|
| 5-406–410 | 1200–1205 | VINSERTF | 7 | 66 0F3A 18, 1A /r ib |
| 5-411–415 | 1206–1211 | VINSERTI | 7 | 66 0F3A 38, 3A /r ib |
| 5-416–418 | 1212–1215 | VMASKMOVPS/PD | 8 | 66 0F38 2C–2F /r |

All three groups move bits without floating-point exceptions. They
preserve RFLAGS and MXCSR. The [register writes](../model/regs.sail)
clear everything above VL, including with an empty mask.

## VINSERTF and VINSERTI

The [VEX forms](../model/insn_vex_dispatch.sail) require W0 and
L=1. Opcode 18 needs AVX and 38 needs AVX2. Their
[handler](../model/insn_vex_imm.sail) copies the YMM source from
vvvv and replaces the half selected by imm8[0] with the low
128 bits of the r/m source. ModRM.reg names the destination.

The [EVEX form checks](../model/insn_evex_forms.sail) enforce the
following widths and reject broadcast, a reserved vector length
and zeroing with aaa=0. The AVX-512 forms use the listed subset
and additionally AVX512VL for VL=256.

| Opcode | W | Suffix | VL | Subset | Source bytes and disp8 scale |
|---|---:|---|---|---|---:|
| 18, 38 | 0 | 32X4 | 256, 512 | F | 16 |
| 18, 38 | 1 | 64X2 | 256, 512 | DQ | 16 |
| 1A, 3A | 0 | 32X8 | 512 | DQ | 32 |
| 1A, 3A | 1 | 64X4 | 512 | F | 32 |

[The EVEX handlers](../model/insn_evex_imm.sail) select the
replacement block with imm8[1:0] for a quarter and imm8[0] for
a half. They initialize the other blocks from vvvvv and then
[merge or zero](../model/insn_evex.sail) each dword or qword
according to the mask. See [SDM-524](intel-sdm-issues.md#sdm-524)
and [SDM-525](intel-sdm-issues.md#sdm-525).

Type E6NF in SDM Table 2-56 requires the entire source even if
every element in the inserted block is disabled. The shared
[VINSERT read](../model/insn_vex_imm.sail) checks the address
and reads all 16 or 32 bytes before masking. The
[page checks](../model/mem.sail) therefore already cover a
disabled tail. Both CPUs faulted on a missing last byte when
only the first element of the untouched block was selected.
The tests also exercise a fully disabled input and a split
operand with only the first inserted element enabled.

APM p. 1202 gives only the ZMM description of VINSERTF32X4
although both widths have opcode rows. Page 1203 gives an
extra YMM destination for VINSERTF32X8. Its encoding requires
VL=512. On pp. 1203, 1205, 1209 and 1211 the register source
of a 256-bit block is YMM, as in the tables, despite the XMM
references in the prose.

## VMASKMOVPS and VMASKMOVPD

[VEX opcodes 2C–2F](../model/insn_vex_arith.sail) require AVX,
W0 and a memory r/m operand. Bit 0 of the opcode selects dwords
or qwords, bit 1 selects load or store and L selects 128 or 256
bits. ModRM.reg names the data register. Each element's sign bit
in vvvv selects its own access. The [masked helpers](../model/insn_simd.sail)
zero disabled load elements and preserve disabled store bytes.
[SDM-526](intel-sdm-issues.md#sdm-526),
[SDM-527](intel-sdm-issues.md#sdm-527) and
[SDM-528](intel-sdm-issues.md#sdm-528) address the load ranges,
offset and upper bits. [SDM-529](intel-sdm-issues.md#sdm-529)
covers the intrinsic. APM pp. 1212 and 1214 give a 128-bit
destination in the YMM store prose. The tables, both CPUs and
Sail use a 256-bit operand.

Intel specifies fault suppression for disabled elements. AMD
leaves exceptions and traps on those elements implementation
dependent. On both hosts an empty mask suppressed unmapped and
noncanonical references. With both end elements selected and
the first at 2^47 minus one element, the first access is
unmapped and the last is noncanonical. The Threadripper gave
#PF and the Xeon gave #GP, matching the shared address checks.
The [store checks](review-valign.md#vcompress) probe the whole
set of active pages before committing writes.

A separate native CPL3 test on each host placed a guard page
after a writable page. For all eight forms it swept every sign
mask, leaving zero through VL/8 bytes before the guard. Set
elements had only the sign bit set and clear elements had all
other bits set. It checked the full ZMM result and the last
64 mapped bytes, including unchanged memory after a fault.
All 18,632 trials per CPU agreed with the per-element rule.
3,032 completed and 15,600 raised SIGSEGV.

## Alignment checking

A native 64-bit probe set RFLAGS.AC at CPL3 with offsets 1, 2,
4, 8, 16 and 32 from a 64-byte boundary. A SIGBUS handler read
trap number 17 from the signal context. A dword MOV gave #AC
at offsets 1 and 2 on both hosts. All eight VMASKMOV forms
completed with full masks, as did the sampled empty masks.

SDM Vol. 2A Tables 2-23 and 2-56 give #AC only for 2-, 4- or
8-byte accesses. The Xeon completed all 14 unaligned VINSERT
forms. APM Vol. 4 pp. 1201 and 1207 give a 16-byte boundary
for VEX. APM Vol. 2 Table 8-7 specifies that same boundary for
both 128- and 256-bit media operands. Vol. 4 §3.2.2 allows a
choice of alignment unit for masked accesses. The Threadripper
raised #AC at offsets 1, 2, 4 and 8 and completed at 16 and
32, even with an empty writemask.

A second native test checked all 14 forms unmasked and all
12 EVEX forms with k1=0 and zeroing. It covered those six
offsets, a split operand starting one byte before a protected
page, the first two addresses of that page, and a noncanonical
address ending in 1. With AC both clear and set, this gave
520 checks on each host. Initially we expected a page fault
to take precedence in every case. On AMD, 52 accesses gave
#AC instead. Both a split operand and an unaligned first byte
in the protected page gave #AC when enabled. A 16-byte-aligned
inaccessible operand gave #PF. A noncanonical address gave
#GP on both machines. APM Vol. 2 §8.5 and Table 8-9 place
these faults in priority group 7 and leave their relative
priority implementation dependent.

Previously Sail completed all 14 misaligned mapped reads with
alignment checking enabled. [The shared source read](../model/insn_vex_imm.sail)
now checks segmentation and the full canonical range, raises
#AC(0) on AMD when CPL=3, CR0.AM=1, RFLAGS.AC=1 and the linear
address is misaligned, then proceeds to the ordinary paged
read on success. The [regression](../system-emu/tests/test-basic.cpp)
covers both vendors, individual enable bits, supervisor mode,
empty and active masks, the contribution of FS.base, register
sources and fault priority. It checks that #AC leaves RIP,
CR2 and the destination unchanged. The system test binary
passed 166/166 on both hosts.

### Related alignment gaps

At the same six offsets, a separate native probe on AMD found
the same 16-byte alignment behavior for VEXTRACTF128,
VEXTRACTI128, VEXTRACTF32X4 and VEXTRACTI64X4 stores, VPERM2F128,
VPERM2I128, VBROADCASTF128, VBROADCASTI128 and the VEX VMOVDQU
YMM load. The Xeon completed all of them. Neither CPU faulted
on the full-mask VMASKMOVPS YMM load. A qword MOV control
raised #AC for offsets 1, 2 and 4 on both hosts. These checks
show why applying a single rule to all memory operands would
be incorrect. The model change is local to VINSERT. The
observed #AC cases for those other instructions remain open.

## Differential runs

The [Vector insert and VMASKMOV cases](../kvm/kvm-tests-avx-perm.cpp)
passed 680/680 and 432/432 respectively on each host across
32- and 64-bit mode. Cases include aliasing, nonzero high
immediate bits, invalid forms and missing XCR0 state with an
unmapped source or destination. The [16-bit cases](../kvm/test-vm86.cpp)
passed 280/280 per host under KVM and 280/280 per host with
the model alone. They cover protected-mode segment limits,
read-only and writable destinations and VM86 #UD. Eight tests
in the first run expected success when DS selected readable
code. Both CPUs and Sail gave #GP. Those cases now require #GP
and separate cases load DS from the writable stack selector.

Counts include both initial fills. Decoding successful cases
with iced-x86 1.21.0 found all 22 keys in each of 16-, 32- and
64-bit code, covering 36 register and memory alternatives per
mode. The model assumes AVX and AVX2. Real mode, AVX10.1,
MMIO ordering, disabled-element data breakpoints and the
implementation-dependent paging A/D bits were outside these
checks.
