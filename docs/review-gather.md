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
above the result. The [new comparison](../kvm/kvm-harness.h)
applies only to the new explicit QPS/QD #PF cases. It checks
each region from VL/2 through VL−1 independently against its
entire input or all zeros, and reports different choices.
It rejects even matching partial clears. The VEX mask below
VL/2, all EVEX mask bits, all data elements and the region
above VL remain exact. [Negative tests](../kvm/test-state-compare.cpp)
also perturb active lanes and bits above VL. No existing test
or undefined-bit mask changed.

In the final run, both machines preserved the unused half of
the VEX mask in 32 observations per CPU where Sail cleared it.
After partial EVEX loads both preserved the unused destination
half in 24 observations per CPU where Sail cleared it. Intel
also preserved that half after partial VEX loads in 16 such
observations. The model retained its existing permitted choices.

**Open VEX mask difference.** The VEX operations sign-extend
all mask elements and clear the upper bits before loading.
The descriptions require the mask elements of completed loads
to clear. The APM describes partial updates but does not assign
all nonsign bits of unprocessed elements at the fault. In an
exploratory run, flipping W on masked-off invalid addresses
caused faults with noncanonical pending masks. Across 2,784
variants of the isolated template, AMD differed in 28 and Intel
in 8. The final tests use in-range inactive indices at scales
1 and 4, a faulting inactive address at scale 8, and canonical
VEX elements at the explicit faults. They leave the two
following discrepancies outside the passing count.

To reproduce, use the [VSIB gather cases](../kvm/kvm-tests-compat-avx.cpp)
on model 0a867ac9, just after filling the index and mask in the
#PF loop. Run each of these two changes independently for VEX
only, keeping the same exception and register comparison.

1. Replace the faulting mask element with
   `mask(tc, f, 0x8000000100000001ULL)`. The dword helper
   selects 80000001h. Zen 4 preserves the original faulting
   element. Sail and Xeon sign-extend it to all ones.
2. Set `tc.initial.xmm[1].q[7] = ~0ULL`. Zen 4 preserves these
   64 bits above VL. Sail and Xeon clear them.

Each probe covers 16 forms, two modes, two fills and both fault
positions. Xeon passed 256/256. Zen 4 differed in **256/256**
and every mismatch was in ZMM1. No change was made to the
model or comparator for these two outcomes.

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
