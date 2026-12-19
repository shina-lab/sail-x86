# VGATHER and VPGATHER

Reviewed 40 forms against Intel SDM 093 Vol. 2C pp. 5-358–371,
5-548–561, Vol. 2A Tables 2-27 and 2-63 and AMD APM 4.11 Vol. 4
§1.3 and pp. 1158–1169, 1397–1408. The two opcode pairs differ
in mnemonic and treat the loaded data as the same raw bits.

| SDM | Encoding | Mnemonics | Index bits | Data bits | Forms |
| --- | --- | --- | --- | --- | --- |
| 5-358 | VEX | VGATHERDPD/QPD | 32/64 | 64 | 4 |
| 5-362 | EVEX | VGATHERDPS/DPD | 32 | 32/64 | 6 |
| 5-365 | VEX | VGATHERDPS/QPS | 32/64 | 32 | 4 |
| 5-369 | EVEX | VGATHERQPS/QPD | 64 | 32/64 | 6 |
| 5-548 | EVEX | VPGATHERDD/DQ | 32 | 32/64 | 6 |
| 5-551 | VEX | VPGATHERDD/QD | 32/64 | 32 | 4 |
| 5-555 | VEX | VPGATHERDQ/QQ | 32/64 | 64 | 4 |
| 5-559 | EVEX | VPGATHERQD/QQ | 64 | 32/64 | 6 |

## Encoding and execution

* [VEX](../model/insn_vex_dispatch.sail) and
  [EVEX](../model/insn_evex_forms.sail) use map 0F38, pp=66.
  Opcodes 90/92 take dword indices and 91/93 take qword indices.
  W chooses dword or qword data. VEX.128/256 uses AVX2 and
  VEX.vvvv as the vector mask. Destination, mask and index must
  be distinct. EVEX.128/256/512 uses AVX512F plus AVX512VL for
  the short forms, a nonzero aaa, merging only, b=0, reserved
  vvvv and an index distinct from ModRM.reg. V' extends the
  index in 64-bit mode. Both require a memory ModRM with SIB.
* [VSIB](../model/insn_modrm.sail) rejects 16-bit addresses,
  resolves the segment using the base and override and decodes
  scale, base and displacement. EVEX disp8 scales by the data
  width in bytes. [gather_addr](../model/insn_sse4_helpers.sail)
  sign-extends each index before scaling and truncates the sum
  for 32-bit addresses.
* [VEX dispatch](../model/insn_vex_arith.sail) calls
  [vex_gather](../model/insn_sse4_helpers.sail).
  [EVEX dispatch and exec_gather](../model/insn_evex_fma.sail)
  use one k bit per element. Both process VL divided by the
  larger of the index and data widths. This includes two qword
  indices for 128-bit QPS/QD and only the low two dwords of the
  index for 128-bit DPD/DQ. A clear VEX element sign or EVEX
  mask bit preserves that destination element and skips the
  read. Completion zeros the entire mask and the destination
  above the result, including the high half on QPS/QD.
  There is no floating-point evaluation or MXCSR update.
* The helpers process active elements from low to high. They
  commit each load and clear its mask before trying the next.
  The SDM allows higher elements to have completed out of order.
  Sail chooses none. The fault probes select either just the
  first or all elements with a fault on the last, so there is
  no higher active element. Separate VSIB work covers a debug
  trap replacing a later fault and 16-bit address size with TS.

## Fault results and remaining differences

The SDM explicitly allows either register's unused half to be
cleared on an exception, even before the first load (pp. 5-365,
5-369, 5-551 and 5-559). In the first floating-point-only pass,
44 of 888 AMD cases and 24 of 888 Intel cases differed under
bitwise comparison. All were unused QPS upper bits or VEX masks
above the result. The [comparison](../kvm/kvm-harness.h)
for explicit QPS/QD #PF cases checks
each region from VL/2 through VL−1 independently against its
entire input or all zeros, and reports different choices.
It rejects even matching partial clears. The split-page cases compare the
VEX mask below VL/2, all EVEX mask bits, all data elements
and the region above VL exactly. [Negative tests](../kvm/test-state-compare.cpp)
also perturb active lanes and bits above VL. That first pass
retained the existing undefined-bit masks.

In the original run, both machines preserved the unused half of
the VEX mask in 32 observations per CPU where Sail cleared it.
After partial EVEX loads both preserved the unused destination
half in 24 observations per CPU where Sail cleared it. Intel
also preserved that half after partial VEX loads in 16 such
observations. The model retained its existing permitted choices.

### VEX mask writes at a fault

[SDM Vol. 2C p. 5-552](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=558)
writes the sign-expanded mask and clears the bits above the result
before the first load. A fault exits the loop before the faulting
element is cleared. The Intel model follows that order.

The AMD descriptions have a different level of detail.

* [APM Vol. 2 §§8.1.2–3](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=707)
  give the general rule for a precise fault. The saved instruction
  pointer identifies the interrupted instruction and uncommitted
  changes are discarded.
* [APM Vol. 4 §1.3.3](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=2079)
  requires lower-indexed elements to complete before an exception is
  delivered, and permits higher-indexed elements to complete.
* [VGATHERDPD](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=3226)
  and [VPGATHERDD](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=3465)
  describe the exception to the general rule. Gather can commit
  partial progress. Loaded elements have their mask elements cleared.
  A successful instruction clears the whole mask. The encoding
  descriptions specify clearing bits above VL but give no separate
  timing for that write on a fault.

The APM neither calls the remaining bits undefined nor prescribes
Intel's initial mask write. It does not explicitly guarantee the
value of every nonsign bit after partial completion. The AMD model
commits each completed element in order, including clearing the
mask of a skipped element, and defers the full mask clear to success.
This leaves the original mask at and beyond the faulting element,
including bits above VL. The choice agrees with Zen 4. The tests
distinguish it from preserving the entire mask on every fault.

### Reproduction and regression coverage

On `a7467429`, the two independent probes below each had 128
comparisons per host (16 VEX forms × 2 modes × 2 initial register
fills × 2 fault positions). The earlier 256 count combined the two
probes. Both passed on Xeon. All 256 differed in ZMM1 on Zen 4.

1. In the [split-page loop](../kvm/kvm-tests-compat-avx.cpp), use
   `mask(tc, f, 0x8000000100000001ULL)` for VEX. The helper uses
   80000001H for a dword. Zen 4 preserved the faulting element and
   Xeon sign-extended it.
2. Start again from the canonical masks and set
   `tc.initial.xmm[1].q[7] = ~0ULL`. Zen 4 retained the high qword,
   Xeon cleared it.

A separate probe gave every other element a clear sign and nonzero
low bits. Zen 4 retained the unprocessed elements above a fault on
element 0 but cleared those below a fault on the final element.
The original model differed in 64 of 128 cases on AMD. Both hosts
cleared completed mask elements in 40 further cases with selected
and skipped elements interleaved.

The [split-page cases](../kvm/kvm-tests-compat-avx.cpp) now combine
both discriminating inputs and give pending inactive elements
nonzero low bits. The [VEX fault cases](../kvm/kvm-tests-avx-vex.cpp)
also compare the complete mask through the faulting element and
all bits above VL. They continue to exclude later live elements
that are permitted to complete out of order. For QD and QPS the
whole-half check replaces exclusions on the unused half. The
number of generated inputs is unchanged.

With these stronger comparisons the old model differed on AMD
in all 128 VEX split-page cases and 56 additional #PF, #GP, #SS
and substituted #DB cases. Every mismatch was in ZMM1. The old
model passed both categories on Xeon.

After the mask change, both independent probes passed 128/128
each on both machines. Both also passed the 128 skipped-element
probes, 40 interleaved cases and 128 combined probes. The focused
runs with the committed inputs passed on both hosts.

| Category or isolated template | AMD | Intel |
| --- | ---: | ---: |
| VSIB gather | 1,776 | 1,776 |
| AVX VEX forms | 908 | 908 |
| Scatter, including gather breakpoints | 1,496 | 1,496 |
| kvm-tests-compat-avx.cpp variants | 2,784 | 2,784 |
| kvm-tests-avx-vex.cpp variants | 13,218 | 13,478 |

### Unused VEX mask dwords on Xeon

A separate difference remains for VEX VGATHERQPS and VPGATHERQD
(pp. 5-365 and 5-551). It affects only the unused half **within**
VL. The split-page experiment alternated
80000001H and 7FFFFFFFH in the unused mask dwords.

Zen 4 preserved them and passed 32/32. Xeon returned FFFFFFFFH and
00000000H in each pair. Sail returned two zeros following the
initial clear in the SDM. All **32/32 Intel comparisons differed**.
The sign-expanded half differs from its initial bits and from zero.
The existing check rejects it. The SDM gives no explicit permission
for this result, so we left both the Intel operation and the check
unchanged. See [SDM-790](intel-sdm-issues.md#sdm-790).

The earlier exploratory run placed *all* inactive indices outside
mapped memory. A W-bit variant can reinterpret the mask and make
one of these addresses active. In that run AMD differed in 28 of
2,784 variants and Intel in 8. Repeating with this model and the
same inactive addresses gave 2,784/2,784 on AMD and **2,776/2,784**
on Intel. All eight remaining differences were sign-expanded
unused mask dwords after W changed QQ or QPD to QD or QPS. These
two exploratory runs are separate from the passing table above.
The committed template uses in-range inactive addresses at scales
1 and 4 and a faulting inactive address at scale 8.

### Second pass on VEX mask dwords

The [fault probes](../kvm/kvm-harness.cpp) reuse the split-page
cases with 7FFFFFFF80000001h in each qword of the unused half of the
mask. Run both commands from the build directory.

```sh
kvm/kvm_harness --gather-mask
kvm/kvm_harness --check-gather-mask
```

The first uses the usual differential test, including the whole-half
check and the full register, memory and fault comparison. It reports
the 32 Intel differences above and returns status 1 on the Xeon.
The second also runs in CTest as `kvm_gather_mask_observations`.
It predicts each ZMM1 independently from the input and the position
of the fault. It checks every bit of that register, the exception
vector, error code, CR2 and saved IP. It fails when an observation
changes. Both use the four forms, two modes, two fault positions
and two register fills. The observations are counted separately
from the differential suite.

The direct run produced 32/32 matches on AMD and 0/32 on Intel.
All 32 observations passed on each host. The [comparison unit
test](../kvm/test-state-compare.cpp) rejects a sign-expanded
unused half at both widths. It passed on both CPUs, as did all
1,776 ordinary VSIB gather cases, 908 AVX VEX forms and 1,496
Scatter cases. These results use the model at `0db7b6e6`.

The pseudocode on SDM pp. 5-367 and 5-553–554 first zeros the mask
from bit 64 or 128 through MAXVL−1 and then expands the signs of all
four or eight dwords. The optional clear in the prose concerns the
whole unused part. Neither section labels individual bits undefined.
The Xeon result would follow from expanding the original signs through
VL and deferring the unused-half clear until success. That is still a
question for Intel. [SDM-790](intel-sdm-issues.md#sdm-790) remains
open. The APM (Vol. 4 pp. 1167 and 1403) specifies clearing completed
elements and the mask on success. It does not require the Xeon's
intermediate mask write. We retain the SDM operation for Intel and
the existing partial completion rule for AMD.

To separate native execution from KVM, a second experiment ran all
16 VEX forms in 64-bit user mode. It loaded YMM1 with distinct nonzero
low bits in every element, set the signs through the faulting element,
cleared signs of later live elements and enumerated every combination
of signs in the unused dwords. Each live position faulted in turn.
The signal handler checked the trap number and advanced RIP past
the six-byte instruction. After signal return, VMOVDQU saved YMM1.
The page test used a four- or eight-byte access at the last mapped
byte or the first protected byte. The noncanonical tests used bit
63 in a qword index, with RDI or RSP as the base.

| Native fault | QPS/QD cases per host | Xeon differences from SDM operation | Other VEX gather controls per host |
| --- | ---: | ---: | ---: |
| #PF | 288 | 264 | 96 |
| #GP | 144 | 132 | 12 |
| #SS | 144 | 132 | 12 |

Both hosts completed all 696 trials with the expected trap. On Zen 4
the completed mask elements cleared and all remaining input bits
survived. On the Xeon the unused half equaled the expansion of the
original dword signs in every trial. Only an all-clear sign pattern
also produced the SDM result for that half. All control masks matched
the respective models. The native run checked YMM1, while the KVM
observation checks the full guest-visible ZMM1.

## Manual cross-checks and runs

The APM's VGATHERQPS syntax on p. 1167 repeats VGATHERDPD.
The QPS and QD VEX.128 descriptions refer to doublewords in a
YMM register. Their opcode rows and both machines use two
qwords of XMM. VPGATHERDD's 512-bit form on p. 1398 also needs
a ZMM index for its 16 dwords. The SDM VPGATHERQQ operation on
p. 5-560 would clear half of each result by assigning half
the proper VL. Both machines and the Sail loop retain all
KL qwords.

The SDM excludes #AC. The APM exception tables list alignment
conditions for 128- and 256-bit memory operands, while each
VSIB element is 32 or 64 bits. In a separate native CPL3 probe
on each host, setting RFLAGS.AC, enabling every lane and using
zero indices with a base one byte past a 64-byte boundary
completed all 40 gathers. A control dword MOV from the same
unaligned base took SIGBUS on both. This tests the hardware,
independently of the CPL0 differential harness.

With model 0a867ac9, Threadripper 7980X and Xeon Platinum
8562Y+ each passed the following focused tests.

* 1,776/1,776 in `VSIB gather`, comprising 640 completions,
  320 split-element #PFs and 816 #UDs. The cases include
  negative and repeated indices, 32-bit wraparound, all four
  scales, compressed displacement, masked invalid addresses,
  signaling NaN data with invalid unmasked, operand collisions,
  missing SIB and reserved fields. The listings on each host
  decoded to all 40 inventory keys in both 64-bit and compatibility
  mode under each initial fill.
* 2,784/2,784 generated variants of the isolated template.
  The state-comparison unit test passed on each machine.
* 320/320 [16-bit cases](../kvm/test-vm86.cpp). Each form uses
  both fills in both protected mode and VM86 with and without
  67h. Protected mode with 67h selects either no lanes or
  all lanes at signed index −1. The other cases take #UD.
  Real mode and AVX10-only hardware were not exercised.
