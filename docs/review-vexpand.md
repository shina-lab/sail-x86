# VDBPSADBW, VDPBF16PS, VEXPAND and VEXTRACT

Checked 26 [indexed forms](instruction-forms.tsv) against Intel
SDM 093 Vol. 2C pp. 5-154–156, 5-160–161, 5-164–179 and Vol. 2A
Tables 2-23, 2-51, 2-52 and 2-56. AMD APM 4.11 Vol. 4 covers
VDBPSADBW from p. 989, VDPBF16PS on pp. 994–995, VEXPAND on
pp. 996–999 and VEXTRACT on pp. 1000–1015. All preserve RFLAGS
and MXCSR. EVEX register results clear bits above the result
width. The [form table](../model/insn_evex_forms.sail) requires
AVX512VL for 128- and 256-bit EVEX input vectors in this group.

## VDBPSADBW and VDPBF16PS

* **5-154 VDBPSADBW** uses EVEX.66.0F3A.W0 42 and AVX512BW.
  [avx_vdbpsadbw_128](../model/insn_evex_imm.sail) selects four
  dwords of source 2 in each 128-bit lane by successive two-bit
  immediate fields. In each 64-bit block, windows beginning at
  bytes 0, 1, 2 and 3 of the shuffled bytes compare with source 1
  dwords 0, 0, 1 and 1. Four unsigned absolute byte differences
  sum to at most 1020 per word. Masking applies to those words.
  E4NF.nb requires the full memory read even with an empty mask.
  Tests include all 256 immediate values for ZMM in 64-bit mode,
  smaller vectors, masked page splits and a reserved broadcast.
  See [SDM-435](intel-sdm-issues.md#sdm-435).
* **5-160 VDPBF16PS** uses EVEX.F3.0F38.W0 52 and AVX512_BF16.
  [Execution](../model/insn_evex_arith.sail) applies a dword mask
  and supports m32 broadcast. The
  [element helper](../emu-shared/x86-externals-common.cpp)
  uses the old FP32 destination in two ordered FMAs, high pair
  then low pair, with private nearest-even, DAZ and FTZ control.
  The tests distinguish operand order by cancellation at 2^24
  and competing NaN payloads. The low source 1 NaN has priority,
  followed by low source 2, high source 1, high source 2 and the
  old destination. They exercise MXCSR 4004h, register and memory
  inputs, and masked broadcast across pages. In the extra register
  b=1 probe, Zen 4 executed the existing register alias and Xeon
  took #UD. See [SDM-436](intel-sdm-issues.md#sdm-436).

## VEXPANDPD and VEXPANDPS

**5-164 and 5-166** use EVEX.66.0F38 88, W1 for PD and W0 for
PS, with AVX512F and reserved vvvv. [The decoder](../model/insn_evex_perm.sail)
scales disp8 by one element and compresses the mask for a
contiguous memory read. [packed_expand](../model/insn_simd.sail)
consumes one input per active output from low to high.
Inactive outputs merge or zero. E4.nb suppresses faults for the
unread suffix. With one element available the top mask bit alone
succeeds and selecting the first and last bits faults. A bit past
the vector does not trigger a read. These are bit transfers even
for exceptional FP patterns. See [SDM-437](intel-sdm-issues.md#sdm-437).

## VEXTRACT

**5-168 and 5-174** extract a lane from ModRM.reg into ModRM.r/m.
The [VEX path](../model/insn_vex_imm.sail) requires VEX.256.66.0F3A.W0,
reserved vvvv and AVX for F128 (19h) or AVX2 for I128 (39h).
The [EVEX path](../model/insn_evex_imm.sail) also reserves vvvv.

| EVEX opcodes | Suffix | Source → result bits | Mask width per element | Feature |
| --- | --- | --- | --- | --- |
| 19 / 39 W0 | 32X4 | 256 or 512 → 128 | 32 | AVX512F |
| 19 / 39 W1 | 64X2 | 256 or 512 → 128 | 64 | AVX512DQ |
| 1B / 3B W0 | 32X8 | 512 → 256 | 32 | AVX512DQ |
| 1B / 3B W1 | 64X4 | 512 → 256 | 64 | AVX512F |

The 512-to-128 forms use imm8[1:0]. Other forms use imm8[0].
Compressed disp8 scales by 16 or 32 bytes. A register permits
zero masking, while a masked store preserves inactive bytes and
rejects EVEX.z. See [SDM-438](intel-sdm-issues.md#sdm-438) and
[SDM-439](intel-sdm-issues.md#sdm-439).

**Fault suppression bug.** The six EVEX handlers used ordinary
masked stores, which checked just the selected elements. E6NF
requires a full operand check. Both CPUs reported #PF even with
no active elements or just one mapped element selected. On a
split sparse store, CR2 identified the first missing byte even
when it belonged to an inactive element. The fix preflights all
16 or 32 destination bytes and then writes only active elements.
The comparison includes CR2 and the entire last mapped page.
The related VINSERT forms already read the full source and the
VEX extracts already issue a single 16-byte store.

## Runs

The [Vector operands tests](../kvm/kvm-tests-avx-special.cpp)
use both fills and 64-bit and compatibility mode. In listings
from Threadripper 7980X and Xeon Platinum 8562Y+, iced-x86 found
each of the 26 keys with register and memory operands per mode
and fill, plus all three BF16 broadcasts. On the pre-fix model
05eaaf09 each CPU passed 1,320/1,448. All 128 discrepancies
per machine were the E6NF cases above. The
[16-bit tests](../kvm/test-vm86.cpp) passed 312/312 per CPU,
covering all forms on registers, at the last complete operand
and a byte over the segment limit in protected mode and VM86.
VM86 rejected all VEX and EVEX prefixes with #UD. Real mode
was checked in the decoder only.

The integrated model at 7a429ad2 passed 1,448/1,448 on each
CPU with the same comparison and test selection. This includes
all 128 former failures per machine.
