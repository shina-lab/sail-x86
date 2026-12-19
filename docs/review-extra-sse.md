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
