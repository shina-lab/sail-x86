# CPUID and CRC32

Compare [SDM 093 Vol. 2A pp. 3-203–207](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=321),
[SDM 093 Vol. 1 chapter 21](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=439)
and [APM 4.11 Vol. 3 pp. 171–175](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=1498)
and its Appendices D and E.

## CPUID

The one indexed form, 0F A2, reads EAX and for some leaves ECX. No
ModR/M or memory operand follows. The [decoder](../model/insn_dispatch.sail)
rejects LOCK with #UD. All profiles support CPUID, allow changes to
RFLAGS.ID and leave flags alone on CPUID. The [execution path](../model/insn_baseline.sail)
first takes an unconditional [VM exit](../model/vmx.sail) in VMX non-root
mode (reason 10, tested by `vmlaunch_cpuid_exit`). The sequential model
already finishes one instruction before the next. It has no speculative
execution or serialization latency. The APM's HWCR.CpuidUserDis and its
CPL check require an unadvertised extension. No microcode update is
installed, so IA32_BIOS_SIGN_ID stays unchanged (SDM Vol. 3A §12.11.7).

SDM p. 3-203 note 1 specifies zero upper halves in all modes. The APM
requires this in 64-bit mode. Ordinary 32-bit writes left those bits
undefined outside 64-bit mode, which happened to give zero in C++.
CPUID now explicitly zero-extends EAX, EBX, ECX and EDX. A far jump
from 64-bit to compatibility code in [CPUID XSAVE](../kvm/kvm-tests-xsave.cpp)
keeps all 64 bits in the comparison. Both KVM hosts agreed.

### Leaf coverage

Leaf numbers are hexadecimal. The [profile tests](../test/cpuid-test.c)
cover feature groups in 1 and 7.0–1 for v1 through v4. For other leaves
the checks below are source comparisons unless a test is named.

* 0 reports a maximum of 16 or 1E with AMX. EBX, EDX, ECX spell
  GenuineIntel even when `vendor` selects AMD instruction semantics.
  The APM's AuthenticAMD identity and its repetition at 80000000
  are outside this virtual CPU profile. See [SDM-49](intel-sdm-issues.md#sdm-49).
* 1 has a fixed family, model and stepping, one logical processor and
  CLFLUSH line size 8 × 8 bytes ([SDM-47](intel-sdm-issues.md#sdm-47)).
  2 returns fixed descriptors and 4 terminates cache enumeration.
  7.0 reports the maximum subleaf and the feature bits. 7.1 reports
  AVX-VNNI and AVX512_BF16 when configured.
* The AVX bit in 1.ECX and AVX2 bit in 7.0.EBX incorrectly tracked
  XCR0.YMM. Both now follow hardware support for YMM. All current
  YMM profiles support both features. Only 1.ECX.OSXSAVE follows
  CR4.OSXSAVE. Reloading v1 or v2 now clears a stale OSXSAVE bit.
  [System tests](../system-emu/tests/test-basic.cpp) execute XSETBV
  with 7, 3 and 7 on v3. They check that both features stay visible,
  VADDPS requires enabled AVX state and D.0.EBX goes from 832 to 576
  and back. Clearing CR4.OSXSAVE separately also prevents VADDPS.
* D.0 reports the supported XCR0 mask and current and maximum standard
  sizes. D.1 reports XSAVE extensions and compacted size with no
  supervisor components. The KVM tests compare all four results for
  D.0, D.2 and D.5–7 with the guest's component layout. Added cases
  set XCR0 to 3, exercise ignored 66 and REX.W prefixes and check LOCK.
  [AMX tests](../kvm/kvm-tests-amx.cpp) cover D.1, D.11 and D.12
  (decimal 17 and 18) where tile state is available.
* 14.0 exposes PTWRITE conditionally. 15 and 16 describe a 25 MHz
  crystal, a ratio of 40 and a nominal 1000 MHz. With AMX, 1D.0–1
  describe palette 1, eight 1024-byte tiles with 16 rows of 64 bytes.
  1E.0 reports TMUL limits of 16 and 64 (Tables 21-67–69).
* 80000000 reports 80000008 as maximum. 80000001 covers LAHF, LZCNT,
  optional AMD SSE extensions, PREFETCHW, SYSCALL, NX and long mode.
  On the Xeon, native 32-bit and 64-bit probes differ only in EDX[11].
  The Threadripper keeps that bit set in both modes. Sail always set
  the bit before this review. It now follows the vendor and execution
  mode. A system test checks both vendor settings in real, protected,
  compatibility and 64-bit code, including NX at bit 20
  ([SDM-48](intel-sdm-issues.md#sdm-48)).
* 80000002–4 give the brand string `Sail x86-64 Emulator`. 80000007
  advertises invariant TSC and 80000008 reports 39 physical and
  48 or 57 linear address bits, plus AMD's optional RstrFpErrPtrs bit.

**Remaining work.** The feature audit is partial. FSGSBASE, INVPCID
and RDTSCP have execution paths despite clear 7.0.EBX[0,10] and
80000001.EDX[27]. Check them with their instruction reviews. APIC
and maximum-leaf values do not track the control MSRs in Table 21-2.
Unimplemented leaves return zero, including out-of-range inputs for
which §21.1.3 describes the highest basic leaf. Cache and topology
data are synthetic. The tests make no claim of exact CPU identity or
full coverage of every CPUID field and reserved input.

## CRC32

The [decoder](../model/insn_dispatch.sail) selects CRC32 with F2 on
the opcodes shared with MOVBE. Rows 1 and 4 use 0F 38 F0 for a byte.
Rows 2, 3 and 5 use 0F 38 F1 with CS.D, 66 and REX.W selecting 16,
32 or 64 bits. REX.W selects a 64-bit destination in rows 4 and 5,
which exist only in 64-bit mode. The other rows always write 32 bits.
The ModR/M.reg input is the low dword of the accumulator. The r/m
source is read before writeback, including when it aliases the
destination. REX changes high-byte register selection. Both destination
sizes clear bits 63–32 in 64-bit mode. All flags are preserved.

[The helper](../model/insn_sse_int.sail) processes low bytes first and
uses the reflected polynomial 82F63B78h for the SDM's 11EDC6F41h.
It reflects bit order without complementing data or result. For example,
an initial zero with byte 01 gives F26B8303h. APM p. 174 calls this
inversion and omits the 64-bit source in the prose. Its opcode table,
the SDM and both hosts agree on that form. The non-writable destination
segment in the APM's #GP list cannot apply to a GPR destination.

CRC32 previously used a separate feature switch. With SSE4.2 disabled
but that switch still on, an unmapped source gave #PF instead of #UD.
The instruction and CPUID.01H:ECX[20] now use the same feature. The
[system regression](../system-emu/tests/test-basic.cpp) checks both
settings with CR4.OSFXSR clear. [CR0 tests](../kvm/kvm-tests-cr0.cpp)
also cover EM and TS. No SIMD floating-point exception applies.

[CRC32 operands](../kvm/kvm-tests-misc.cpp) covers register and memory
sources at each legal width in 32-bit compatibility and 64-bit code,
overlap, AH/BH and REX byte registers, unaligned reads, the last valid
bytes of a page, #PF when one byte is absent, noncanonical #GP and #SS
and LOCK #UD before memory access. The two KVM hosts each passed 116
cases in this category with both fills and all arithmetic flags compared.
The [16-bit tests](../kvm/test-vm86.cpp) include protected mode and
VM86, 8-, 16- and 32-bit register and memory sources, a word crossing
the SS limit, CPUID D.2 and LOCK on both instructions. These 40 cases
also matched on both hosts. Real-mode hardware, general CPL 3 #AC
and an independent proof of the polynomial operation remain untested.
