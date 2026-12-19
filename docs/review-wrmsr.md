# Register writes

The four entries on Intel SDM Vol. 2D revision 093 pp. 6-8–16 cover
five [forms](instruction-forms.tsv). AMD page numbers refer to APM
Vol. 3 revision 3.39. All four entries remain partial. The
[baseline decoder](../model/insn_baseline.sail) implements WRMSR
for a subset of MSRs and rejects unavailable extensions.

## WRMSR

SDM pp. 6-8–9, APM pp. 515–516 (PDF 1841–1842). 0F 30 takes the
index from ECX and the value from EDX:EAX even with 66h. The
[register write tests](../kvm/kvm-tests-system.cpp) set distinct
high halves in 64-bit code and follow the write with RDMSR. They
also cover compatibility mode, STAR and LOCK (#UD). Protected
16-bit code at CPL 3 and virtual-8086 mode give #GP(0) without
LOCK and #UD with LOCK. See [RDMSR](review-rd.md#rdmsr) for
index availability and [SDM-710](intel-sdm-issues.md#sdm-710)
for the canonical-address lists.

Sail used to copy the whole source to EFER (C0000080h). With
paging enabled, writing 400h over 500h cleared LME and left LMA
set. SDM Vol. 3A §5.1.1 and APM Vol. 2 pp. 57–58 and Table 14-5
require #GP(0) before any change to LME in this state. The
[direct tests](../system-emu/tests/test-basic.cpp) exercise
both vendors with and without the KVM profile and check that a
fault leaves the old value intact.

* LMA is read-only. Intel and both KVM guests ignore its input
  value. The AMD architectural profile checks that it matches the
  old bit. A write of 901h over 500h therefore gives D01h (SCE
  and NXE set, LME and LMA preserved) or #GP(0) on that AMD
  profile.
* The AMD architectural profile discards writes to read-as-zero
  bits 7–1. Intel and both guests reject 502h. The ordinary
  supported fields are SCE, LME, LMA and NXE. For KVM only, the
  [harness](../kvm/kvm-harness.cpp) also allows SVME and FFXSR
  when CPUID.80000001h:ECX[2] and EDX[25], respectively, are
  set. The AMD guest accepted 1500h and 4500h and the Intel
  guest faulted. This covers write validation and readback only.
* TSC_AUX (C0000103h) requires RDTSCP or RDPID. Sail used to
  retain all 64 bits. Intel faults on a nonzero high dword and
  AMD retains only the low dword. Both guests exercised the
  boundary FFFFFFFFh and writes with bits set above bit 31.

The [VMX bitmap test](../system-emu/tests/test-vmx.cpp) checks
exit reason 32, guest RIP, length and preservation of the old
MSR for an intercepted write. A read-only intercept bit lets
174h and C0000081h reach the following CPUID (exit reason 10)
and lets the unsupported endpoints 1FFFh and C0001FFFh fault.
Index 2000h always exits outside the bitmap ranges. These are
direct Sail tests.

### PAT and MTRR writes

WRMSR faults if the value specifies an unsupported memory type or
sets a reserved bit in these MSRs.
The old path checked only that the MSR existed, then wrote the raw
value. SDM Vol. 3A §§14.11.2 and 14.12.2 and APM Vol. 2 Tables 7-6
and 7-9 permit types 0, 1, 4, 5 and 6. Only PAT also permits 7.
The new path checks all eight type bytes together for IA32_PAT and
the fixed MTRRs. For the variable pairs, the base carries a type and
the mask carries V at bit 11. Their address fields run from bit 12
through MAXPHYADDR − 1. IA32_MTRR_DEF_TYPE permits the low type
byte and enable bits 10 and 11.

The [system regression](../system-emu/tests/test-basic.cpp) tries
each possible byte in all eight positions of PAT and a fixed MTRR.
It also tries one set bit at every position of the first and last
variable pairs and the default-type MSR. A failed write must give
#GP(0) at the original RIP and preserve the whole old register.

Run [check-memory-types.py](../proofs/check-memory-types.py) with
Sail and Z3 to check the model predicates for every 32-bit MSR
index and 64-bit value. The reference enumerates the legal type
bytes and checks each reserved field at the model's physical
address width. It also checks the set of indices requiring an MTRR
flush. The proof covers the predicates. The tests check exception
delivery, atomicity and the flush itself.

SDM Vol. 2D p. 6-8 and Vol. 3A §14.9 require a TLB flush on MTRR
writes, including global mappings. With CR4.PGE set, the old model
still mapped linear 209123h to physical 209123h after a page-table
change and a successful WRMSR. The
[flush test](../system-emu/tests/test-basic.cpp) checks that the
next lookup uses 9123h for each MTRR class. This
is a direct model test. KVM virtualizes the memory-type MSRs.

An extra KVM write/readback sweep in 32- and 64-bit code used both
register fills. Both guests raised #GP(0) on 2,332 of 4,008 inputs
that Sail had accepted. The sweep covered PAT, 200h, 201h, 20Eh,
20Fh, 250h, 258h, 259h, 268h, 26Fh and 2FFh. After the fix,
3,800 of 4,008 comparisons passed on each host. All 208 remaining
differences were writes with just one of bits 39–51 set in 200h,
201h, 20Eh or 20Fh. CPUID.80000008h:EAX[7:0] gives 52 in both
guests and 39 in [Sail](../model/core_types.sail). The guests
accepted each such address bit and Sail raised #GP(0). A separate
run changing only the guest's physical address width to 39 passed
all 4,008 comparisons on both hosts.

The [regular KVM cases](../kvm/kvm-tests-system.cpp) include
reserved types in both halves and invalid control and address
bits. With the original guest profiles, Register writes passed
208/208 on each host. The system template passed 8,806/8,806 on
AMD and 8,634/8,634 on Intel. The WAITPKG template passed 210/210
and 271/271 after moving the UMWAIT_CONTROL checks into the common
validation. Both new direct tests failed on the old model. The
basic system suite now passes 178/178 on both hosts.

Effective cache types on accesses, AMD's optional extended
fixed-range encodings, other MSR-specific rules and serialization
remain outside this pass. See [SDM-829](intel-sdm-issues.md#sdm-829)
for the list of exceptions to serialization.

## WRMSRLIST

SDM pp. 6-10–11. F3 0F 01 C6 requires 64-bit mode and
CPUID.7.1:EAX[27]. Neither guest enumerated it. Both gave #UD
with an empty selection (RCX = 0) and with bit 0 set and
inaccessible tables, including an unaligned RDI. The 16-bit
tests also check #UD outside 64-bit mode. Enabled operation,
partial progress, restart and the
[empty-list alignment question](intel-sdm-issues.md#sdm-711)
remain open.

## WRMSRNS

SDM pp. 6-12–14. Row 1 uses NP 0F 01 C6 with ECX and EDX:EAX
and requires CPUID.7.1:EAX[19]. Row 2 uses VEX.128.F3.MAP7:W0.F6
with a register source and immediate MSR number. It requires
64-bit mode and CPUID.7.1:ECX[5]. Neither guest advertised either
feature. Both forms gave #UD, including the implicit form at
CPL 3 in protected 16-bit code and in virtual-8086 mode. See
[SDM-712](intel-sdm-issues.md#sdm-712) and
[SDM-713](intel-sdm-issues.md#sdm-713). Enabled writes and
ordering remain untested.

## WRPKRU

SDM pp. 6-15–16, APM p. 517 (PDF 1843). NP 0F 01 EF requires
CR4.PKE. No Sail profile enumerates PKU. With PKE clear, #UD
precedes any check of ECX and EDX. Tests include LOCK, nonzero
upper halves, zero and invalid low halves. Enabled operation
would fault with #GP(0) for nonzero ECX or EDX and otherwise
copy EAX to PKRU without changing the arithmetic flags. The
write and its effect on memory access remain unmodeled.

## Verification

Against 3a9d2486 the 108 new Register writes comparisons had
52 mismatches on AMD and 60 on Intel. The four-profile
`wrmsr_controls` test also caught the invalid EFER change.
On each host the [16-bit tests](../kvm/test-vm86.cpp) passed
28/28 in hardware and 28/28 in Sail. The direct
`wrmsr_bitmap` test passed all 15 combinations on both hosts.

At `921ed118` the Register writes category passed 108/108 on
each host. The full suite, including the control and interception
regressions, passed on both. See the [integration record](review-runs.md).

In the second pass, each guest rejected writes of 0, 508h and
100000000h to FEh (MTRRCAP), 179h (MCG_CAP), 17Bh, 210h, 570h,
64Eh and D90h. The extra KVM probe matched all 42 outcomes per
host, including both register fills. See the [address and reset
comparisons](review-rd.md#additional-profile-comparisons) for
the guest-specific discrepancies that remain.

A separate direct VMX probe checked RDMSR and WRMSR at 174h,
C0000081h, 493h, 1FFFh, C0001FFFh and 2000h. It crossed CPL 0
and 3 with unconditional interception, an intercept for the other
direction and an intercept for this direction. All 72 trials
passed on each host. At CPL 3, #GP came first. At CPL 0, the
intercept preceded address checking, including for 493h, beyond
the VMX capability range. The probe also
checked the faulting or exiting RIP and register contents.
