# Scatter stores and scatter prefetch

Reviewed the 32 EVEX forms in [the index](instruction-forms.tsv)
against Intel SDM 093 Vol. 2A §§2.7–2.8, Tables 2-63 and 2-64,
Vol. 2C pp. 5-618–621 and 5-740–743, Vol. 2D pp. 8-36–39 and
AMD APM 4.11 Vol. 4 §§1.3 and 3.2 and pp. 1573–1580 and
1731–1738. The APM has no corresponding AVX512PF entries.

| SDM | Instructions | 0F38 opcode | Index bits | Data bits | Forms |
| --- | --- | --- | --- | --- | --- |
| 5-618 | VPSCATTERDD/DQ | A0 | 32 | 32/64 | 6 |
| 5-618 | VPSCATTERQD/QQ | A1 | 64 | 32/64 | 6 |
| 5-740 | VSCATTERDPS/DPD | A2 | 32 | 32/64 | 6 |
| 5-740 | VSCATTERQPS/QPD | A3 | 64 | 32/64 | 6 |
| 8-36 | VSCATTERPF0DPS/QPS/DPD/QPD | C6/C7 /5 | 32/64 | 32/64 | 4 |
| 8-38 | VSCATTERPF1DPS/QPS/DPD/QPD | C6/C7 /6 | 32/64 | 32/64 | 4 |

## Encoding and effects

* [EVEX checks](../model/insn_evex_forms.sail) require the 66
  prefix field, encoded vvvv=1111, z=b=0, aaa≠0, a memory
  ModR/M with r/m=4 and the enabled AVX-512 state. W selects
  the data width. The stores use AVX512F, plus AVX512VL for
  VL=128 or 256. The prefetches require AVX512PF and VL=512.
  Only gathers prohibit the destination and index alias.
* [VSIB decoding](../model/insn_modrm.sail) uses V' and X for
  the index extensions and B for the base in 64-bit mode.
  Disp8 scales by 4 or 8 according to W. Disp32, including
  the no-base case, is unscaled.
  [gather_addr](../model/insn_sse4_helpers.sail) sign-extends
  the index, multiplies by 1, 2, 4 or 8, adds the base and
  displacement, and truncates to the address size before
  segment and paging checks. A 16-bit address size raises #UD.
* [exec_scatter](../model/insn_evex_fma.sail) snapshots both
  vectors and stores raw bits for selected elements. The lane
  count is VL divided by the larger element width. For example,
  VSCATTERQPS at VL=128 uses two qword indices and the low two
  dwords of the source. Each completed store clears its mask bit.
  Completion clears the entire mask, including bits above KL.
  The source, indices, flags and MXCSR are preserved. There is
  no floating-point evaluation or alignment check.
* Overlapping writes follow increasing element number. The SDM
  permits skipping earlier writes to identical addresses.
  Sail retains them. Lower active elements must have completed
  before a fault. Sail leaves higher elements unprocessed,
  one of the permitted choices. The tests put the fault on
  the last selected element so that every mask bit and stored
  byte can be compared. The comparison policy is unchanged.
* The PF0 and PF1 hints request ownership at T0 and T1.
  [The prefetch handlers](../model/insn_evex_fma.sail) consume
  the full VSIB encoding and choose to skip all cache requests.
  They leave the mask and fault address intact even for an
  unmapped target. No cache state is modeled.

## Two VSIB fixes

**Priority with CR0.TS.** In compatibility mode a 67h prefix
selects the invalid 16-bit VSIB address size. With TS set,
both CPUs reported #UD on VEX and EVEX gathers. On EVEX scatters
Threadripper reported #UD and Xeon #NM. Both reported #NM
for the valid address size. The priority within this decode
class is implementation dependent (SDM Vol. 3A §7.9 Table 7-2
and APM Vol. 2 §8.5 Table 8-9). The
[VEX](../model/insn_vex_dispatch.sail) and
[EVEX](../model/insn_evex_forms.sail) checks now reject the
16-bit address before testing TS where required. The choice
uses the encoding and vendor profile.

**CR2 on a substituted debug trap.** Set DR0 to 113E0h and
DR7 to 10001h to watch the first store. Select only that lane
and the last lane, which addresses the unmapped page at 200000h.
Both hosts delivered #DB at the scatter instruction with the
first mask bit cleared and CR2 unchanged. The
[page walker](../model/paging.sail) had set CR2 to 200000h
before [the VSIB helper](../model/insn_sse4_helpers.sail)
replaced #PF with #DB. Both reads and writes now save CR2
and restore it on the existing trap path. VEX and EVEX
VPGATHERDD tests with DR7=30001h and CR2 preset to 12345678h
distinguish restoration from clearing. The saved RF remains
one on Xeon and zero on Threadripper as before. Only sequences
with a control register write exclude its undefined arithmetic
flags.

## Measurements

The [32- and 64-bit template](../kvm/kvm-tests-avx-special.cpp)
uses categories `Scatter` and `VSIB address size`. Before the
fixes, 152 of 1,592 cases failed on AMD Ryzen Threadripper 7980X
and 136 on Intel Xeon Platinum 8562Y+. Both had 96 scatter and
8 gather CR2 differences. The remaining 48 and 32 differences
were the decode priority above. In a separate run of variants
generated from just these two categories, each CPU differed in
8 of 2,919 cases, all VPGATHERDD with the same CR2 discrepancy.

With the model generated from c0550799 and a standalone harness
limited to the two categories, each host passed 1,592/1,592
direct comparisons and 2,919/2,919 variants. The model also
passed the Sail type check.

* The 1,496 cases in `Scatter` include 672 completions, 432
  #UDs, 288 #PFs and 104 #DBs. They exercise signed indices,
  all scales, negative compressed displacement, address-size
  truncation, full and partial overlap, source/index aliasing,
  high-only masks, invalid encodings, disabled state and
  split-page faults. The other 96 cases pair each TS test
  with a valid-address control. The AMD counts were 48 #UDs
  and 48 #NMs. Intel reported 32 #UDs and 64 #NMs. Decoding
  each host's nonfaulting listing with iced-x86 found all
  24 store keys in both modes with each fill.
* On each CPU the [16-bit runner](../kvm/test-vm86.cpp)
  passed 272/272 KVM comparisons and 272/272 model-only checks.
  Stores use protected mode and VM86 with and without 67h.
  Protected mode with 67h tests the last byte at the writable
  DS limit and one byte beyond it (#GP). VM86 raises #UD.
  The eight PF forms include 67h and take #UD on these hosts.
  In model-only protected mode they complete with a base beyond
  the DS limit. The successful model-only sequences decode to
  all 32 indexed keys.
* Both [system tests](../system-emu/tests/test-basic.cpp)
  passed on each machine. For all 24 stores, `scatter_restart`
  maps the missing page after #PF, changes the earlier memory
  destination and retries. Only the remaining lane writes.
  `scatter_prefetch` tests all eight hints with AVX512PF off
  and on, an unmapped target, k0, a missing SIB and VL=256.
* In an independent native CPL3 probe, RFLAGS.AC was set and
  the base pointed one byte beyond a 64-byte boundary. A dword
  MOV from the base raised #AC. With all mask bits set and
  zero indices all 24 stores completed on each CPU. This
  agrees with SDM §2.8.11 despite the general alignment entry
  in APM Vol. 4 §3.2.2. All eight prefetches raised #UD.

Neither CPU advertises AVX512PF. Enabled prefetch behavior was
checked in Sail only. Real mode, an AVX10-only implementation,
asynchronous interrupts, self-overwriting code and distinct
virtual addresses that alias one physical byte were not tested.

## Manual discrepancies

The SDM record covers [partial stores](intel-sdm-issues.md#sdm-622),
[VPSCATTERQQ](intel-sdm-issues.md#sdm-623),
[mixed operand widths](intel-sdm-issues.md#sdm-624),
[QPS lane counts](intel-sdm-issues.md#sdm-625),
[intrinsic types](intel-sdm-issues.md#sdm-626),
[prefetch operands](intel-sdm-issues.md#sdm-627),
[prefetch VL](intel-sdm-issues.md#sdm-628) and the
[required mask](intel-sdm-issues.md#sdm-629).

The APM opcode tables resolve several conflicting descriptions.
Page 1573 labels the VPSCATTERDD example VSCATTERDPS and counts
only four YMM indices instead of eight. Page 1575 titles
VPSCATTERDQ a rotate. Page 1735 needs qword indices for
VSCATTERQPD, and p. 1737 gives the QPD mnemonic for QPS.
The VEX mask prose on the store pages has no corresponding
opcode. All indexed stores use an EVEX opmask.
