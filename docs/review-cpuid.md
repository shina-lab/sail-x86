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
cover feature groups in 1 and 7.0–1 for v1 through v4. The additional
profile checks below use the same CPUID instruction path.

* 0 normally reports a maximum of 16 or 1E with AMX. EBX, EDX, ECX spell
  GenuineIntel even when `vendor` selects AMD instruction semantics.
  The APM's AuthenticAMD identity and its repetition at 80000000
  are outside this virtual CPU profile. See [SDM-49](intel-sdm-issues.md#sdm-49).
* 1 has a fixed family, model and stepping, one logical processor and
  CLFLUSH line size 8 × 8 bytes ([SDM-47](intel-sdm-issues.md#sdm-47)).
  2 returns fixed descriptors and 4 terminates cache enumeration.
  7.0 reports the maximum subleaf and the feature bits. 7.1 reports
  AVX-VNNI, AVX512_BF16 and [CMPCCXADD](review-cmov.md#cmpccxadd)
  when configured.
* 5 reports 64-byte minimum and maximum line sizes, ECX = 3 and
  EDX = 11h under the AMD MONITORX profile. That profile sets
  80000001.ECX[29] independently of 1.ECX[3], which stays clear.
  Without MONITORX, 5 returns zeros. See
  [SDM-795](intel-sdm-issues.md#sdm-795).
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
* 14.0 exposes PTWRITE with 7.0.EBX[25]. Sail supplies only subleaf
  0 ([SDM-796](intel-sdm-issues.md#sdm-796)). 15 and 16 describe a 25 MHz
  crystal, a ratio of 40 and a nominal 1000 MHz. With AMX, 1D.0–1
  describe palette 1, eight 1024-byte tiles with 16 rows of 64 bytes.
  1E.0 reports TMUL limits of 16 and 64 (Tables 21-67–69).
* 80000000 reports 80000008 as maximum. 80000001 covers LAHF, LZCNT,
  optional AMD SSE extensions, MONITORX, PREFETCHW, SYSCALL, NX,
  1 GiB pages, RDTSCP and long mode. On AMD it also repeats
  [18 feature bits from leaf 1](review-rd.md#shared-cpuid-fields-and-msr-availability).
  On the Xeon, native 32-bit and 64-bit probes differ only in EDX[11].
  The Threadripper keeps that bit set in both modes. Sail always set
  the bit before this review. It now follows the vendor and execution
  mode. A system test checks both vendor settings in real, protected,
  compatibility and 64-bit code, including NX at bit 20
  ([SDM-48](intel-sdm-issues.md#sdm-48)). The Xeon KVM guest
  returned EDX = 2C100800h in both code widths. KVM supplies one
  feature entry. The guest profile now preserves bit 11 across the
  mode change. [SYSCALL](review-syscall.md) still checks the mode
  independently.
* 80000002–4 give the brand string `Sail x86-64 Emulator`. 80000007
  advertises invariant TSC and 80000008 reports 39 physical and
  48 or 57 linear address bits, plus AMD's CLZERO and RstrFpErrPtrs bits.

### Feature checks and execution

Both hosts reported CPUID.7.0.EBX[0] and 80000001.EDX[27]. Native
Linux probes read FS and GS, wrote their original values back and
read two increasing timestamps. The virtual CPU had both instructions
at every feature level but omitted both bits. The [user-mode tests](../test/cpuid-test.c)
now check the bits, write and restore GS and run RDTSCP at CPL 3 on
v1 through v4. This preserves the previous availability of the
instructions. The [KVM harness](../kvm/kvm-harness.cpp) sets each
feature according to the host and guest. INVPCID separately follows
7.0.EBX[10] and is enabled in the full profile.

* **RDFSBASE, RDGSBASE, WRFSBASE and WRGSBASE.** F3 0F AE /0–3
  require a register, 64-bit code, hardware support and CR4.FSGSBASE.
  REX.W transfers 64 bits. The default transfers 32 and clears the
  upper half of the destination in either direction. No flags change.
  See SDM Vol. 2B pp. 4-542–543, Vol. 2D pp. 6-6–7, APM Vol. 3
  pp. 306 and 367 and [SDM-147](intel-sdm-issues.md#sdm-147).
  The old code allowed all four operations in compatibility mode.
  It also accepted noncanonical writes. In [FSGSBASE](../kvm/kvm-tests-misc.cpp)
  both hosts raised #UD for those compatibility cases and #GP for
  writes of 1 shifted left by 47 or 56. The check uses the active
  paging width even on the Xeon with LA57 support (SDM Vol. 3A
  §4.5.3). The tests include mixed-width transfers, memory encodings,
  LOCK and CR4.FSGSBASE clear. A system test also checks the segment
  base after faults. The [Linux ELF loader](../usermode-emu/x86-elf.cpp)
  now reports user access in AT_HWCAP2 bit 1. It previously copied
  a fixed CPUID.1.ECX value, advertising unrelated capabilities.
* **RDTSCP.** 0F 01 F9 reads TSC into EDX:EAX and TSC_AUX into ECX
  regardless of operand size, clears the upper halves and preserves
  flags (SDM Vol. 2B pp. 4-561–562 and APM Vol. 3 pp. 445–446).
  Missing support or LOCK gives #UD. CR4.TSD gives #GP above CPL 0.
  [System TSC](../kvm/kvm-tests-system.cpp) compares TSC_AUX, all
  three upper halves and flags with and without 66 and TSD. The
  clocks differ, so the [system test](../system-emu/tests/test-basic.cpp)
  separately checks all 64 timestamp bits against the simulated clock.
  It also checks #UD before #GP. In VMX non-root mode, disabling the
  secondary RDTSCP control causes #UD on both RDTSCP and RDPID.
  Only RDTSCP exits on the primary RDTSC-exiting control. The old
  code treated the secondary enable itself as an exit request.
  The [VMX tests](../system-emu/tests/test-vmx.cpp) cover both
  instructions across the eight combinations of the activate,
  enable and exit bits (SDM Vol. 3C §§28.1 and 28.3). The
  [timestamp review](review-rd.md#rdtsc-and-rdtscp) adds offset
  tests. This profile does not support TSC scaling.

The [16-bit tests](../kvm/test-vm86.cpp) run at CPL 3 in protected mode
and VM86. With CR4.FSGSBASE set both CPUs still reported #UD for all
four register forms. With CR4.TSD set, RDTSCP raised #GP and LOCK RDTSCP
raised #UD. All 24 cases matched on both hosts after the mode fix.
The [64-bit and compatibility tests](../kvm/kvm-tests-misc.cpp) for
FSGSBASE passed all 56 cases on both hosts, including 16 mismatches
reproduced with the old model.

### Range limits and control MSRs

[SDM Vol. 1 §21.1.3](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=440)
specifies the highest **basic** leaf for Intel queries above either
maximum. Before the fix 1F.0 returned EBX = 0 even when AMX made
1E the highest basic leaf with EBX = 4010h. The decoder now
selects the leaf with bit masks before the existing dispatch and
retains the ECX input. The 40000000–4FFFFFFF software range remains
empty on the synthetic CPU. An invalid subleaf within range follows
its own table. For example, 7.2 returns zero at a maximum subleaf
of 1. The [system tests](../system-emu/tests/test-basic.cpp) cover
both maxima, disabled MONITOR, XSAVE and Intel PT, and invalid 7.2.

APM Vol. 3 §E.2 gives the two maxima. Native Threadripper reported
10h and 80000028h and returned zero for 11h and 80000029h with
ECX = 0 or 1. Leaf 10 itself returned nonzero data. Sail retains this AMD
behavior. Native Xeon reported 20 and 80000008. Leaf 20 and the
out-of-range queries were all zero, so this CPU alone could not
distinguish the old implementation. Under KVM the Xeon had a nonzero
last leaf (see below).

[Table 21-2](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=441)
ties two previously fixed results to software controls. Clearing
IA32_APIC_BASE[11] now clears 1.EDX[9] on both vendors. The user
emulator starts with the same enabled APIC base as the system
emulator. On Intel, IA32_MISC_ENABLE[22] limits the basic range to
0–2 without changing the extended maximum. CPUIDMAXVAL_LIM_RMV
(7.1.EBX[3]) is clear. The new WRMSR and CPUID sequences previously
read APIC = 1 after disabling it and MAX_LEAF = 1E after limiting
it. They also check restoration. These writes ran in Sail only.

### Additional profile evidence

Both machines passed 170 [system cases](../system-emu/tests/test-basic.cpp),
25 paging cases, the APIC CPU test and all four user profiles. New
cases check the APIC and PAGE_1GB bits at all four levels. The
[paging tests](../system-emu/tests/test-paging.cpp)
fetch CPUID through a 1 GiB mapping under both four-level and
five-level paging. Both page walks succeeded before the change
while CPUID denied support. Both now report the capability.

A temporary run of 2,994 CPUID instructions checked both vendor
settings and all five built-in levels. It covered the range endpoints,
the frequency and brand leaves, D.2–3F, AMX palette data and invalid
indices. The run also varied PTWRITE, MONITORX, CLZERO, SSE4a,
MisAlignSse, RstrFpErrPtrs and LA57 in all 128 combinations for each
vendor. It checked both halves of the results, including the zeros
above bit 31. The combinations test enumeration in isolation.

Using the existing KVM guest profile, 126 comparisons passed on
Threadripper and 152 on Xeon. They include the XSAVE cases, plus
temporary 32-bit and 64-bit probes of 5, 7, D and 14, and of 1D and
1E where AMX was available. Invalid subleaf tests included FFFFFFFFh.
Both register fills ran. KVM used the harness's MONITORX and PTWRITE
entries. The probe used the unmodified guest tables.

A separate probe recorded all four raw outputs for 13 leaves with
ECX = 0. In each code width, 7 leaves differed on Threadripper and
8 on Xeon. The guest and Sail profiles have different identities,
feature sets and last basic leaves. These differences are separate
from the comparison counts above.

| Leaves | Threadripper guest versus Sail | Xeon guest versus Sail |
|---|---|---|
| 0, 1, 7 | Basic limit 10 vs 16, vendor, signature, topology and features | Basic limit 1F vs 1E, signature, topology and features |
| 5, 14, 1E | Equal | Equal |
| 1F, 7FFFFFFF, FFFFFFFF | Equal zeros | Guest topology leaf 1F vs Sail TMUL leaf 1E, including both out-of-range queries |
| 40000000 | Guest KVM signature vs zeros | Guest KVM signature vs zeros |
| 80000000 | 80000022 and vendor vs 80000008 and zeros | Equal |
| 80000001 | AMD identity, [missing feature flags fixed in the RDMSR review](review-rd.md#shared-cpuid-fields-and-msr-availability) and unmodeled capabilities | Equal after correcting PAGE_1GB and guest SYSCALL |
| 80000008 | Physical width 52 vs 39, topology and feature bits | Physical width 52 vs 39 and feature bits |

### Control registers, capability MSRs and CMPccXADD

SDM Vol. 3A §2.5 and APM Vol. 2 §3.1.3 describe the CR4 feature
dependencies. The [profile helpers](../model/regs.sail) and MOV CR4
now share the following mask in addition to baseline bits 10–0.

| CR4 | CPUID feature |
|---|---|
| LA57, bit 12 | 7.0.ECX[16] |
| VMXE, bit 13 | 1.ECX[5] |
| FSGSBASE, bit 16 | 7.0.EBX[0] |
| OSXSAVE, bit 18 | 1.ECX[26] permits the bit and 1.ECX[27] reports its value |
| SMAP, bit 21 | 7.0.EBX[20] |

Changing to v1 on a reused model left LA57, VMXE and SMAP set even
after the CPU stopped reporting them. The [profile regression](../system-emu/tests/test-basic.cpp)
previously read 213620h instead of 10620h. It also checks v2, where
VMXE remains supported, and writes the selected CR4 back unchanged.

The same mask supplies IA32_VMX_CR4_FIXED1 (489h). With VMX as the
only optional CR4 feature, RDMSR previously returned FFFFFFFFh
instead of 27FFh. SDM Vol. 3D §§A.7–A.8 and Vol. 3C §26.8 require
consistent fixed bits. [VMXON](../model/insn_vmx.sail) checks them
before reading its operand. [VM entry](../model/vmx.sail) checks
the host before the guest, relaxing CR0.PE and CR0.PG only for an
unrestricted guest. A 64-bit host also requires CR4.PAE.

In the [VMX regression](../system-emu/tests/test-vmx.cpp), setting
unadvertised PCIDE in host CR4 and SMXE in guest CR4 originally
entered the guest. The host error now causes VMfailValid with
instruction error 8. After correcting just the host, the guest error
loads the host and records 80000021h with qualification zero
(SDM Vol. 3C §§29.2.2, 29.2.4, 29.3.1.1 and 29.8). The test checks
the guest and exit MSR store area remain intact, the host MSR load
takes effect and a misaligned VMCS link yields qualification 4.
These are Sail tests. They do not establish nested KVM behavior or
complete VM-entry validation.

Both hosts passed 176 basic and 41 VMX cases. A temporary probe on
each host ran 3,044 CPUID queries and 898 related instructions across
both vendor settings and all five levels. It tried each bit in a
MOV CR4 source, checked the VMX mask where present and exercised
RDMSR and WRMSR for 3Ah, E1h, 1C4h–1C5h, 480h, 486h–489h, D93h,
DA0h and C0000103h. The checks included the initial FEATURE_CONTROL
lock and the feature gates for WAITPKG, XFD, VMX, ENQCMD, XSAVES
and RDTSCP or RDPID. CMPccXADD with an unmapped operand raised #PF
when 7.1.EAX[7] was set and #UD otherwise. Among those five profiles,
only the all-features profile sets it.

Repeating the KVM comparisons above with the CMPccXADD cases gave
264/264 matches on Threadripper and 290/290 on Xeon. Neither guest
reported CMPccXADD. A separate full-register comparison of 7.1 and
7.2, with both fills in 32-bit and 64-bit code, matched 8/8 on
Threadripper and **0/8 on Xeon**. All eight Xeon differences remain
visible. No guest feature bits or comparison masks changed.

| Result | Xeon guest | Sail | Difference per SDM Vol. 1 Tables 21-22 and 21-27 |
|---|---|---|---|
| 7.1.EAX | 1C30h | 30h | Bits 12–10 report fast REP CMPSB/SCASB, STOSB and zero-length MOVSB. |
| 7.2.EDX | 1Fh | 0 | Bits 4–0 report BHI_CTRL, DDPD_U, RRSBA_CTRL, IPRED_CTRL and PSFD. |

The Xeon guest reports maximum subleaf 2 and the Sail profile stops
at 1. Sail does not model the REP performance hints or those
speculation controls. The platform MSR stub at 48h does not
establish support for the controls.

### PSE-36, physical width and range boundaries

CPUID.1.EDX[17] reports PSE-36 at every level. SDM Vol. 3A §5.3,
Table 5-4 and APM Vol. 2 Fig. 5-8 place bits 39–32 of the 4 MiB
frame in PDE bits 20–13. The [non-PAE walk](../model/paging.sail)
lost the entire field. For linear address 523456h and PDE 00C03083h
it returned D23456h instead of 100D23456h. With the advertised
39-bit physical width, PDE bits 21 and 20 are reserved. Setting
either in a present large-page entry now gives #PF with P and RSVD
set. With PSE clear the PDE continues to select a page table.

The analogous checks on PAE PDEs and PTEs and four- and five-level
paging entries follow SDM Vol. 3A §§5.4.2, 5.5.4 and 5.7. They cover
the physical width, low reserved bits in large frames and XD when
EFER.NXE is clear. PAE reserves bits 62–52 where IA-32e paging allows
them. The [paging regressions](../system-emu/tests/test-paging.cpp)
also check PAT, accessed and dirty bits, non-present entries and
read versus write fault codes. Before the change a 2 MiB PDE with
bit 13 set allowed the read. The tests inspect high translated
addresses directly. They only access memory within the existing
guest RAM. A temporary probe also varied all nine PDE bits 21–13,
PAT, P, read versus write and both vendor settings. All 8,192
translations per host yielded the expected 1,024 physical addresses
and 7,168 page faults.

Both hosts passed all 28 paging and 180 basic tests and all four
user profiles. A temporary probe ran 25,625 CPUID instructions per
host. It extended the previous checks across both vendor settings
and all five levels, including CPUID limiting, the software range,
extended holes, inputs beyond 80000008h and the limits of 7, D, 14
and 1D. The 3,990 related instructions included 1,536 XSETBV
and 1,536 XGETBV instructions. On v3, v4 and the full profile, these
covered all 256 combinations of XCR0 bits 0–2, 5–7 and 17–18.
The probe recomputed D.0 and D.1 sizes from component descriptors
after both accepted and rejected writes.

Native CPUID reported PSE-36 and 52 physical bits on both machines.
Threadripper reported basic and extended maxima 10h and 80000028h,
Xeon 20h and 80000008h. The sampled out-of-range queries returned
zeros on both. On Xeon the highest basic leaf also returned zeros,
so that observation cannot distinguish fallback from zero filling.

The KVM rerun reproduced the counts above, including the eight
Xeon differences at 7.1 and 7.2. A separate probe compared all
four outputs for 80000009h, 80000023h, C0000000h and FFFFFFFFh with
ECX set to 0, 1 and FFFFFFFFh, in both code widths with both fills.
Threadripper matched 48/48 and Xeon **32/48**. All 16 differences
occurred at ECX = 0. The Xeon guest fell back to topology leaf 1F
(EBX = 0, EDX = 10h in this run). Sail fell back to TMUL leaf 1E
(EBX = 4010h, EDX = 0). The full-register comparison retained both
differences. These observations describe the profiles, including
inputs for which software cannot assume a portable result.

**Limits.** SDM Vol. 2A p. 3-203 and Vol. 1 §21.1.6 reserve results
without a more specific rule. A reserved value need not be stable
across processors. For example, 1E requires ECX = 0. With ECX = 1
the native Xeon repeated EBX = 4010h and Sail returned zero. No
architectural assertion depends on that input. This review covers
the exposed virtual profiles. Exact cache descriptors, topology,
other processor identities and a complete audit of each advertised
capability against its users remain open.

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
