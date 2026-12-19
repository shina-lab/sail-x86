# SGX, SSE4a and AMD PREFETCH

## SGX

The [ISA checklist](x86-64-completeness-checklist.md#1259-sgx-software-guard-extensions)
excludes enclave support. All three supplemental rows are out of scope
for enabled execution. The [CPUID and Group 7 decoder](../model/insn_baseline.sail)
leaves CPUID.07H.00H:EBX[2] and CPUID.12H.00H:EAX[0] clear.

* [SDM Vol. 3D pp. 41-8–12](https://cdrdv2-public.intel.com/929362/332831-093-sdm-vol-3d.pdf#page=58)
  specifies NP 0F 01 CF for ENCLS and NP 0F 01 D7 for ENCLU.
  EAX selects a supervisor or user leaf respectively. Without SGX1,
  #UD precedes the invalid-leaf #GP(0) and there are no leaf outputs.
* The ENCLV inventory row retains 0F 01 C0. Revision 093 omits
  ENCLV from both chapter 41 and [Vol. 2D Table A-6](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=176).
  See [SDM-779](intel-sdm-issues.md#sdm-779).

The three bytes CF, D7 and C0 select register forms of Group 7
extensions /1, /2 and /0. All reach the #UD case before a descriptor
load or store. The [SGX disabled tests](../kvm/kvm-tests-system.cpp)
use EAX = FFFFFFFFh in 32-bit compatibility and 64-bit modes.
With two register fills, all 12 cases matched on both the AMD
Threadripper 7980X and Intel Xeon Platinum 8562Y+. A separate
16-bit protected and virtual-8086 run also gave #UD for all three.

The open questions about [address size](intel-sdm-issues.md#sdm-780),
[paging](intel-sdm-issues.md#sdm-781), [DS](intel-sdm-issues.md#sdm-782)
and [mode descriptions](intel-sdm-issues.md#sdm-783) do not affect
the two guests without SGX.

## AMD SSE4a

[APM Vol. 4 pp. 172–173](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=2240)
and pp. 195–196 describe four register-only forms. The
[decoder](../model/insn_baseline.sail) checks CPUID.80000001H:ECX[6]
before selecting these instructions on the VMREAD and VMWRITE opcodes.
The [field operations](../model/insn_sse_int.sail) use the low six
bits of each control byte.

| Instruction | Encoding after the mandatory prefix | Destination | Length and index |
| --- | --- | --- | --- |
| EXTRQ (66) | 0F 78 /0 ib ib | r/m | First and second immediates |
| EXTRQ (66) | 0F 79 /r | reg | r/m bits 5:0 and 13:8 |
| INSERTQ (F2) | 0F 78 /r ib ib | reg | First and second immediates |
| INSERTQ (F2) | 0F 79 /r | reg | r/m bits 69:64 and 77:72 |

EXTRQ right-justifies the selected field of the old destination and
zero-fills the rest of its low quadword. INSERTQ takes the same width
from the bottom of the source and preserves unselected destination bits.
A length of zero means 64. Subtracting the encoded length from zero
modulo 64 gives the last legal index for every width. Sail blends in
`undefined` for the low quadword when the index exceeds that bound.
Bits 127:64 are always undefined on success. Higher vector bits and
RFLAGS are preserved.

[APM Vol. 4 pp. 326–329](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=2394)
assigns F3 and F2 0F 2B /r to MOVNTSS and MOVNTSD respectively.
The [form table](../model/insn_dispatch.sail) requires SSE4a and a
memory destination. The [stores](../model/insn_sse_fp.sail) write
only the low four or eight bytes, preserving registers and flags.
Unlike packed stores they have no 16-byte alignment requirement.
All six forms use the [legacy SSE checks](../model/exceptions.sail)
for CR0.EM or missing CR4.OSFXSR (#UD) and CR0.TS (#NM).

The [SSE4A tests](../kvm/kvm-tests-sse.cpp) now exercise all six
encodings in compatibility mode. The controls set unused high bits
and place fields up to bit 63. Invalid operands give #UD, including
a memory INSERTQ with an unmapped address. On AMD unaligned stores
succeed and crossing the last mapped page by one byte gives #PF.
The Intel guest lacks SSE4a and runs outside VMX operation. All six
encodings give #UD there. The new tests exclude only bits 127:64 of
successful field results. They compare the full register on faults.

## AMD PREFETCH

[APM Vol. 3 pp. 293–294](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=1620)
defines 0F 0D /0 as a read hint. The LM bit in the model's extended
CPUID suffices for support. The [decoder](../model/insn_baseline.sail)
consumes the address without reading data or changing registers or
flags. Unmapped, noncanonical and out-of-segment targets are harmless.
LOCK raises #UD on both hosts. A register operand gives #UD on AMD
and a reserved NOP on Intel. See the [related hint checks](review-shuffle.md#prefetchh-and-prefetchw)
for /1 and the reserved fields.

## KVM comparisons

All selected cases passed. Counts include both register fills and
the related instructions in the shared control and hint categories.

| Selection | Threadripper 7980X | Xeon Platinum 8562Y+ |
| --- | ---: | ---: |
| SSE4A | 52 | 24 |
| [CR0.TS, CR0.TS MP, CR0.EM](../kvm/kvm-tests-cr0.cpp) and [CR4.OSFXSR](../kvm/kvm-tests-features.cpp) | 830 | 828 |
| [Prefetch hints and PREFETCHW](../kvm/kvm-tests-hints.cpp) | 324 | 324 |
| Separate 64-bit field sweep | 16,640 | 16,640 |
| Separate 16-bit protected and virtual-8086 cases, including SGX | 60 | 60 |

The two separate runs kept the larger inputs out of CTest. The field
sweep used all 2,080 valid length/index pairs in each of the four
forms, with unused control bits set and complementary destination
data. The Intel results check only the disabled path. The 16-bit
[VM86 harness](../kvm/test-vm86.cpp) run used the host SSE4a feature,
followed field operations with MOVQ to clear the undefined upper
quadword, and checked stores ending at and crossing the segment
limit. AMD gave #GP(0) for the latter. It also ran the three SGX
encodings and the four existing /0 prefetch cases in both modes.

These comparisons omit real mode, enabled SGX, CPL3 alignment checking
(#AC), cache behavior and write combining. They do not establish a
particular value for any undefined bit.
