# Register reads and hardware random instructions

The 11 entries at 4-542 through 4-561 in the [form inventory](instruction-forms.tsv)
contain 21 rows. Page numbers below refer to Intel SDM Vol. 2B
revision 093 and AMD APM Vol. 3 revision 3.39. The [decoder](../model/insn_baseline.sail)
implements the baseline forms. The [profiles](../model/regs.sail)
supply the feature bits. [Prefix checks](../model/insn_prefixes.sail)
and the instruction dispatch reject LOCK. Successful reads preserve
the arithmetic flags except for RDRAND and RDSEED.

## RDFSBASE and RDGSBASE

SDM pp. 4-542–543, APM p. 306 (PDF 1633). Rows 1–2 use F3 0F AE
/0 for FS and rows 3–4 use /1 for GS. Both require a register,
64-bit mode, CPUID.7.0:EBX[0] and CR4.FSGSBASE. Failure of the
mode or enable checks raises #UD. The available instructions work
at any CPL. REX.W selects the full cached base. The dword form
drops the upper half and clears the high dword of the destination.

The new [KVM cases](../kvm/kvm-tests-system.cpp) write
FFFF800012345678h to each base and read R9D or R9. They also
clear CR4.FSGSBASE independently of CPUID. See the
[CPUID review](review-cpuid.md) for the v1–v4 policy, earlier
compatibility and 16-bit #UD tests and CPL 3 access.

## RDMSR

SDM pp. 4-544–545, APM p. 438 (PDF 1764). Row 1 reads the MSR
indexed by ECX, ignoring high RCX and operand size. 0F 32 writes
the high dword to EDX and the low dword to EAX. Both high halves
are now explicitly cleared, including outside 64-bit mode where
ordinary dword writes can leave them undefined. CPL above zero
raises #GP(0). In VMX non-root mode the privilege check precedes
the [MSR bitmap](../model/vmx.sail) and interception precedes
validation of the selected address (SDM Vol. 3C §28.1.1).

The fallback register store previously accepted arbitrary
addresses and returned zero for missing entries. RDMSR and WRMSR
now share the address and feature checks. This collects existing
fault paths and avoids introducing a separate branch per address.
The read-only VMX capability registers 480h–490h require VMX.
[VM functions and tertiary controls](review-vmx-extra.md) are
absent on this profile, so 491h and 492h give #GP(0) even when
VMX is present. TSC_AUX requires RDPID or RDTSCP. XSS, XFD, XFD_ERR,
PASID and UMWAIT_CONTROL retain their feature checks. The
[system tests](../system-emu/tests/test-basic.cpp) exercise both
ends of the VMX range and TSC_AUX on an RDPID-only profile.

A second pass found that the original low range still accepted
every otherwise unchecked address through IA32_XSS at DA0h.
RDMSR returned zero and WRMSR could populate an unimplemented
register. SDM pp. 4-544–545 require #GP(0). Both instructions now
use the same explicit set of platform registers and feature gates,
including VMX for IA32_FEATURE_CONTROL on these profiles. The
bitmap still controls interception independently. Extended addresses
cover EFER through FMASK and FS_BASE through TSC_AUX. See the
[VM_HSAVE_PA correction](#shared-cpuid-fields-and-msr-availability)
for the former stub at C0010117h.

IA32_MTRRCAP = 508h allows eight variable ranges (200h–20Fh)
and the fixed ranges (250h, 258h–259h, 268h–26Fh). The PAT at
277h and MTRR default type at 2FFh are separate (SDM Vol. 3A
§14.11). MTRRCAP and MCG_CAP are read-only. The model provides no
machine-check banks or MCG_CTL. The [direct test](../system-emu/tests/test-basic.cpp)
checks availability, fault atomicity and neighboring holes. The
[KVM tests](../kvm/kvm-tests-system.cpp) compare both directions
at 493h, 562h, 8FFh and D9Fh, plus initial APIC_BASE, MTRRCAP
and PAT. Their values in both guests matched the system emulator,
while the user-mode test backend previously returned zero.

Coverage remains partial. The modeled MSR set covers platform
state and selected stubs. The fixed MTRR ranges store values
without enforcing memory types. The review did not validate every
MSR in Vol. 4 or all WRMSR restrictions. Additional guest-visible
registers and differing initial values are listed below.

Row 2 uses VEX.128.F2.MAP7:W0.F6 with mod = 11, reg = 000,
r/m selecting a qword destination, and an imm32 MSR number.
CPUID.7.1:ECX[5] is clear. This form raises #UD. Its enabled
path is absent. See [SDM-265](intel-sdm-issues.md#sdm-265)
and [SDM-266](intel-sdm-issues.md#sdm-266).

## RDMSRLIST

SDM pp. 4-546–547, no APM row. F2 0F 01 C6 requires 64-bit
mode and CPUID.7.1:EAX[27]. No profile enables it. Both guests
and Sail raise #UD, including with RCX = 1 and an inaccessible
RSI table. There is no enabled path for the CPL check, aligned
RSI and RDI tables, MSR reads, stores and partial completion by
clearing RCX bits. See [SDM-11](intel-sdm-issues.md#sdm-11)
and [SDM-267](intel-sdm-issues.md#sdm-267).

## RDPID

SDM p. 4-548, APM p. 307 (PDF 1634). F3 0F C7 /7 with mod = 11
requires CPUID.7.0:ECX[22]. It reads TSC_AUX[31:0] into a dword
outside 64-bit mode and zero-extends to a qword in 64-bit mode.
CS.D, 66h, REX.W and CR4.TSD do not select the width or restrict
access. The v4 profile supplies this bit. Missing support or a
disabled VMX RDTSCP control raises #UD. The primary RDTSC-exiting
control does not intercept RDPID. Tests include nonzero TSC_AUX,
66h, TSD and CPL 3 with CS.D clear. See
[SDM-268](intel-sdm-issues.md#sdm-268).

## RDPKRU

SDM pp. 4-549–550, APM p. 439 (PDF 1765). 0F 01 EE requires
CR4.PKE. The old implementation returned zero despite every
profile clearing CPUID.7.0:ECX.PKU[3]. The analogous WRPKRU
(0F 01 EF) silently accepted writes. Both now raise #UD before
checking ECX or EDX. MOV to CR4 rejects PKE as reserved. The
[tests](../kvm/kvm-tests-system.cpp) vary ECX and EDX between
zero and one with PKE clear. The enabled paths, including
#GP(0) on nonzero ECX and PKRU memory enforcement, remain absent.

## RDPMC

SDM pp. 4-551–553, APM pp. 440–441 (PDF 1766–1767). 0F 33
requires CPL 0 or CR4.PCE. The model has no counters. Every
unintercepted index gives #GP(0). This is partial coverage.
The APM defines four baseline counters and virtual PMUs accept
additional indices on the tested guests. A zero architectural
PMU version alone would not establish that no counter exists.

VMX primary control bit 11 is advertised. The old code raised
#GP for an unsupported ECX before checking interception. The
[VMX tests](../system-emu/tests/test-vmx.cpp) now check exit
reason 15 and the unchanged guest RIP and destination registers
with that control set. A privilege failure still precedes an
exit (SDM Vol. 3C §§28.1.1 and 28.1.3). At CPL 3 the added VMX
cases check that an invalid index exits only with PCE set. With
PCE clear both ordinary KVM guests faulted even for counter zero.
The tests also check preservation of EDX:EAX and flags on faults.
See [SDM-810](intel-sdm-issues.md#sdm-810) for the chapter reference
and [SDM-811](intel-sdm-issues.md#sdm-811) for omitted fast-read
and metric-clearing behavior.

## RDRAND and RDSEED

SDM pp. 4-554–557, APM pp. 309–310 (PDF 1636–1637). NFx 0F C7
/6 and /7 with mod = 11 use CPUID.1:ECX[30] and
CPUID.7.0:EBX[18] respectively. The model enables RDRAND from
v3 and RDSEED from v4. Both raise #UD on v1. F3 /7 selects
RDPID. Memory encodings belong to the VMX group.

The three rows for each instruction cover 16, 32 and 64 bits.
Operand size selects the low part of the [external result](../emu-shared/x86-externals-common.cpp).
Sail masks the value with a sign extension of CF, giving zero
on failure without branching on readiness. It clears OF, SF,
ZF, AF and PF. DF is preserved ([SDM-269](intel-sdm-issues.md#sdm-269)).
The [KVM checks](../kvm/kvm-tests-system.cpp) start with DF set,
use CMOVC from zero to replace only successful random data and
then clear CF. They preserve the upper bits of a word destination
and save the high half of a dword destination before CMOVC.
A nonzero failure value remains visible. This does not establish
that a failure occurred or test the quality of the random source.

## RDSSPD and RDSSPQ

SDM p. 4-558, APM p. 442 (PDF 1768). F3 0F 1E /1 with mod = 11
is a NOP when shadow stacks are disabled. The existing reserved
NOP decoder consumes ModR/M and leaves the destination unchanged.
Tests use EAX and R8 with REX.W, plus LOCK for #UD. CET shadow
stacks are absent, so enabled dword and qword copies from SSP
are outside these results. See [SDM-270](intel-sdm-issues.md#sdm-270).

## RDTSC and RDTSCP

SDM pp. 4-559–562, APM pp. 443–446 (PDF 1769–1772). 0F 31
and 0F 01 F9 read the TSC into EDX:EAX independently of
operand size and clear both high dwords. RDTSCP additionally
zero-extends TSC_AUX into RCX. CR4.TSD restricts execution to
CPL 0. Missing RDTSCP support causes #UD ahead of the TSD
check. See the [CPUID review](review-cpuid.md) for the mode
and feature gate tests.

The user emulator's RDMSR of 10h used to return zero. The
system emulator returned a frozen value after WRMSR. The
[shared clock](../emu-shared/x86-externals-common.cpp) now
serves all three read paths. A write changes the per-machine
offset while the clock used for devices continues to advance.
The system test writes 89ABCDEFFFFFFFF0h and advances the raw
clock by 20h to check the carry into EDX.

VMX primary control bit 12 intercepts RDTSC and RDTSCP. A
non-intercepted guest read adds the VMCS offset modulo 2^64
when primary control bit 3 is set. RDMSR of 10h uses its own
interception rules and the same offset. A mask keeps the offset
out of other MSR reads. Tests exercise wraparound and an
unchanged TSC_AUX with offsetting on and off. See
[SDM-271](intel-sdm-issues.md#sdm-271). The VMX profile does
not advertise TSC scaling. Timing, out-of-order execution and
the ordering of RDTSCP relative to independent memory operations
are outside the sequential model.

## Test runs and open differences

The review started at `07281f9`. The isolated pre-fix probes
used the generated A6b model (`210dbf3f053c2dc6a4fccb69917456aafa33aadf`)
with the new tests on AMD Ryzen Threadripper 7980X and Intel Xeon
Platinum 8562Y. The [main harness](../kvm/kvm-tests-system.cpp)
used both initial fills in 64-bit and compatibility mode. The
[16-bit tests](../kvm/test-vm86.cpp) used protected mode and VM86
at CPL 3. These counts describe the old model on each machine.

| Selection | Passed | Failed | Pre-fix observations |
| --- | ---: | ---: | --- |
| Register reads | 78 | 32 | Both guests raised #GP for RDMSR and WRMSR of FFFFFFFFh, CAFEBABEh, 400000FFh and C0002000h. Sail completed them. |
| Hardware random | 32 | 0 | Both starting fills, including DF set |
| System TSC | 24 | 0 | Existing TSC, invalid RDPMC and RDPID tests |
| PKRU disabled | 0 | 32 | Both guests raised #UD while Sail returned normally or raised #GP |
| 16-bit selection | 68 | 8 | RDPKRU and WRPKRU completed in Sail instead of raising #UD |
| VMX model | 21 | 2 | Missing RDPMC exit and TSC offset |

A separate eight-case probe checked RDTSC and RDMSR of 10h
for a nonzero result. The four RDMSR cases read zero only in
the user emulator. A timestamp of zero is possible. The lasting
regression uses a known simulated value. It reproduced the
frozen post-write time on both hosts. The disabled Group 9
feature tests passed on both. The old model also failed the
new VMX capability MSR availability check.

The following independent probes used 0F 33 or 0F 32 at CPL 0
in 64-bit and compatibility mode with both initial fills and
CR4.PCE clear. Each ECX value accounts for four comparisons
per host. For RDPMC the model raised #GP for all indices.

| ECX (hex) | AMD guest RDPMC | Intel guest RDPMC |
| --- | --- | --- |
| 0–5 | Completed | Completed |
| 6–7, 40000000, 80000000 | #GP | Completed |
| 8, 12345678 | #GP | #GP |

The additional RDMSR probes used 1FFEh, 1FFFh, C0001FFEh and
C0001FFFh. All sixteen differed per host. Together these two
probes yielded 24 passes and 40 differences on AMD and eight
passes and 56 differences on Intel.

A follow-up used RDMSR and WRMSR on both sides of the supported
ranges. At DA1h, 1FFEh, 1FFFh, C000007Fh, C0000085h, C00000FFh,
C0001FFEh and C0001FFFh the guests raised #GP and A6b completed
all 64 trials per host. The [regression](../kvm/kvm-tests-system.cpp)
includes those cases. A separate probe of C0000104h showed why
the test cannot label every adjacent MSR reserved. That address
selects AMD TSC_RATIO. The AMD guest completed four reads and
four writes of zero. The first AMD read returned 100000000h
and A6b returned zero. After the first zero write the same vCPU
retained zero for the remaining trials. This gave seven matches
and one difference. The Intel guest raised #GP in all eight
cases, giving eight differences with A6b. The model does not
provide SVM or TSC ratio virtualization, so a #GP in the updated
model still differs from the AMD guest.

The KVM probes did not observe nested VM exits, actual hardware
without interception, or the enabled paths of unadvertised
extensions. There is no symbolic proof here.

All Sail modules passed `--just-check` with the changes.
These pre-fix counts do not describe the regenerated suite.

## Additional profile comparisons

Two diagnostic sweeps used both initial register fills on the
Threadripper and the Xeon. These comparisons include guest features
outside the model. The starting revision was `266f1497`. Reads
and writes of holes in the low range exposed the same missing #GP
on both hosts. The ordinary regressions above use addresses with
the same support in both profiles. The exploratory differences
below remain open.

| Probe | Cases per host | AMD differences before / after | Intel differences before / after |
| --- | ---: | ---: | ---: |
| CR4, RDMSR, RDPMC, prefixes and PTWRITE | 244 | 126 / 30 | 140 / 36 |
| Additional low MSR reads and writes | 90 | 58 / 8 | 56 / 10 |

* The [CR4 review](review-l.md#mov-control-registers) accounts for
  six differences per guest in the first sweep (UMIP, PCIDE, PKE).
* AMD completed RDMSR of 6A0h, 6A2h, 6A4h, 6A7h and 6A8h.
  Intel completed 38Dh and 390h. Both guests read 10Ah. The model
  lacks CET, the PMU controls and IA32_ARCH_CAPABILITIES and
  raises #GP(0) for these indices. The Intel VMX guest also read
  zero at 3Ah, where the model starts locked with value 5.
* AMD completed RDPMC for ECX = 0–5 despite CPUID.0AH:EAX = 0.
  Intel reported 08300802h and completed 0–7, 40000000h,
  80000000h and C0000000h. The model raises #GP(0) in each case.
  Neither guest completed 8, 9, 40000003h or FFFFFFFFh.
* The second sweep still differs on the microcode signature
  (8Bh), platform information (CEh), MCG_CAP (179h) and
  MISC_ENABLE (1A0h). Both guests returned 80000000h, 20h and
  1800h for the last three, whereas the user-mode backing store
  started at zero. Intel also repeated the 3Ah difference.
  All probed writes to reserved slots faulted on both guests
  and in Sail after the change.

Both hosts passed all 169 basic and 38 VMX direct tests, including
the address, fault and interception cases above. For the ordinary
system template, see the [CR3 and CR4 results](review-l.md#mov-control-registers).

## Shared CPUID fields and MSR availability

APM Vol. 3 pp. 438 and 515 refer to the MSR flag in both leaf 1
and leaf 80000001h. The [extended leaf](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=1976)
repeats EDX bits 24–23, 17–12 and 9–0 from leaf 1. Sail omitted
all 18 bits on AMD, including MSR (bit 5). The two leaves now share
the same calculation, so disabling the local APIC also changes
both copies of bit 9. EDX[11] remains independent. It reports SEP
in the basic leaf and SYSCALL in the extended leaf.

* Native CPUID with ECX = 0–255 gave 0183F3FFh in those positions
  on both basic leaves and on the Threadripper's extended leaf.
  The Xeon's extended leaf gave zero for all 256 inputs.
* The [KVM regression](../kvm/kvm-tests-system.cpp) extracts these
  bits in guest code. Four of eight comparisons failed on AMD
  before the change. All eight now pass per host. The [system test](../system-emu/tests/test-basic.cpp)
  also writes IA32_APIC_BASE and queries both leaves with each
  vendor selected.
* The independent, full-register comparison still differs in all
  eight AMD cases and the four Intel leaf 1 cases. The [profile
  differences](review-cpuid.md) include the signature, topology
  and other feature bits. In the AMD extended leaf, EDX is
  2FD3FBFFh in KVM and 2D93FBFFh in Sail. The remaining differences
  there are FFXSR and MmxExt.

APM Vol. 2 [Table A-7](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=1236)
assigns C0010117h to VM_HSAVE_PA for SVM.
[Table A-11](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=1238)
assigns VIRT_SPEC_CTRL to C001011Fh. The emulator confused these
addresses and permitted arbitrary reads and writes of C0010117h
on both profiles. Neither feature is modeled. Both addresses now
give #GP(0), even if a value is present in the platform store.

The following KVM comparisons used both initial fills in 64-bit
and compatibility mode. Each entry counts differences. In the MSR
and PMC probes both sides had to agree on completion or #GP as
well as on the resulting state.

| Probe | Cases | AMD before / after | Intel before / after |
| --- | ---: | ---: | ---: |
| RDMSR 17h, 34h, 48h, 49h, 122h, 140h, 600h, C0010114h–C0010118h and C001011Fh | 52 | 8 / 12 | 0 / 4 |
| WRMSR C0010117h with 0, 1, 8000h or bit 60 | 16 | 8 / 8 | 0 / 16 |
| RDPMC 0–9, 40000000h–40000003h, 80000000h, C0000000h and FFFFFFFFh | 68 | 24 / 24 | 52 / 52 |

The AMD guest advertises SVM and reads VM_CR, VM_HSAVE_PA and
VIRT_SPEC_CTRL. For VM_HSAVE_PA it accepted both aligned values
in range and rejected the other two as in
[§15.30.4](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=1072).
Sail previously accepted all four values and now rejects all four.
The Intel guest read zero at C0010117h and accepted all four
writes despite its SVM bit being clear. Linux v6.8 KVM's common
MSR handlers in `arch/x86/kvm/x86.c` return zero and ignore
writes for this address. This explains the Intel guest result
without implying SVM support on the Xeon.

RDPMC completed for 0–5 on AMD and for 0–7, 40000000h–40000002h,
80000000h and C0000000h on Intel. These counters remain absent
in Sail. The complete system KVM template passed 9,130 cases on
AMD and 8,958 on Intel. All 181 basic and 49 VMX tests passed on
each host.
