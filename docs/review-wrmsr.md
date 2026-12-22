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
  guest faulted. KVM with nested SVM also accepts LMSLE (bit 13)
  unless CPUID.80000008h:EBX[20] marks it must-be-zero, so a
  Zen 2 guest accepted 2500h. This covers write validation and readback only.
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
tests also check #UD outside 64-bit mode. The second pass
checked the C6 encodings together. F2 selects RDMSRLIST, F3
selects WRMSRLIST and the unprefixed form selects WRMSRNS.
Both guests rejected all three complete instructions. No table
access fault preceded #UD.

Enabled operation, partial progress, restart and the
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
[SDM-713](intel-sdm-issues.md#sdm-713). The general VEX map
table still marks the assigned MAP7 as reserved
([SDM-832](intel-sdm-issues.md#sdm-832)). Enabled writes and
ordering remain untested.

The nine bytes `C4 E7 7A F6 C3 81 00 00 C0` encode a write
from RBX to MSR C0000081h. Changing 7A to 7B selects RDMSR.
Sail formerly raised #UD after the opcode or earlier for an
invalid prefix or VM86. We put successive bytes beyond a page
boundary (#PF) or the 15-byte limit (#GP). Counts below start
at C4 and give the shortest available fragment that still
raised #UD on these guests.

| Prefix | Bytes from C4 | Threadripper 7980X | Xeon 8562Y+ |
| --- | --- | ---: | ---: |
| None or LOCK | C4 E7 7A/7B F6 C3 imm32 | 5 | 6 |
| REX.W | C4 E7 7A/7B F6 C3 imm32 | 2 | 6 |
| REX.W | C4 47 7A/7B F6 C3 imm32 | 3 | 6 |
| REX.W | C4 87 7A/7B F6 C3 imm32 | 6 | 6 |

The [VEX decoder](../model/insn_vex_dispatch.sail) now consumes
ModR/M, any SIB and displacement, and on Intel one additional
byte before #UD. A malformed memory form ending in `04 25`
and a disp32 at byte 15 gives #GP on Intel and #UD on AMD.
No data fault occurred. These cutoffs characterize the
observed profiles. The instruction descriptions do not specify
the exact number of bytes fetched before rejecting a form.

On Zen 4, a REX immediately before C4 gives the invalid
instruction the length of LES. The map byte acts as a ModR/M,
so E7, 47 and 87 require zero, one and four more bytes. A sweep
over all 256 second bytes, including SIB, displacement and
address-size variations, confirmed this rule in 8,064 AMD
comparisons.

We checked REX on an available instruction as a control
([SDM-833](intel-sdm-issues.md#sdm-833)). Both guests executed
SHLX (`C4 E2 71 F7 C2`) and faulted with #UD when 48h immediately
preceded C4. Inserting 67h between 48h and C4 canceled REX.
Each guest matched all 12 SHLX trials. ANDN showed the same
prefix behavior. An unmasked comparison of that control passed
12/12 on Intel and 6/12 on AMD. Only PF differed on the six
completed AMD cases (hardware 1, Sail 0). Both manuals leave
[ANDN](review-a.md#logical-and) PF undefined (SDM Vol. 2A
p. 3-62, APM p. 96), as does Sail.

The first [register write regressions](../kvm/kvm-tests-system.cpp)
caught 88 AMD and 152 Intel mismatches. The
[16-bit tests](../kvm/test-vm86.cpp) caught 14 and 22 at the CS
limit in protected and virtual-8086 modes. The first fix passed
these but missed 40 further AMD comparisons with 47 and 87.
The final focused runs passed 400/400 register write comparisons
and 64/64 related 16-bit comparisons per host. The same 64 cases
passed in model-only mode on each host.

A separate 32/64-bit survey varied LOCK, 66, F2, F3, segment,
address-size and REX prefixes, split instructions at every
internal boundary and tested complete encodings of 15 bytes.
It covered both WRMSRNS forms, immediate RDMSR, the two MSR list
operations and both PKRU operations. All 600 AMD and 872 Intel
differences involved MAP7. All 4,648 now match on each guest.

### Reserved VEX maps

Additional probes varied the fields of `C4 E7 7A F6 C3` followed
by four FF bytes. One swept all 256 opcode bytes and left room
for two through six bytes starting at C4 before the 15-byte
limit. All MAP7 comparisons matched. Elsewhere the same probes
exposed fetch faults versus #UD. For example, after `C4 E0`
Xeon rejects the encoding immediately while Sail used to fetch
the third byte.

The follow-up covered VEX maps 0 and 4–31 excluding MAP7.
Zen 4 fetches the opcode and addressing bytes, except for the
REX case above. On Xeon the two low bits of the map determine
the length rule. The table describes observed fetches before
#UD. The decoder never executes an instruction from these maps.

| Low bits | Xeon fetch behavior |
| --- | --- |
| 00 | Treat the map byte as an LES ModR/M and consume any SIB and displacement. |
| 01 | Use the opcode to determine the remaining bytes as in the 0F map. |
| 10 | Fetch the opcode, ModR/M and address bytes. |
| 11 | Also fetch one byte after the addressing bytes. |

On maps ending in 01, opcode 77 stops after the opcode and
20–23 fetch one ModR/M byte even for a memory encoding. Opcodes
80–8F take two bytes in 16-bit code and four in 32/64-bit code
regardless of 66h or VEX.pp. Opcode 70 takes an imm8 after the
addressing bytes. The [boundary tests](../kvm/kvm-tests-exception.cpp)
caught 32 AMD and 44 Intel differences before the fix. Both
guests now pass 124/124, plus 28/28 in the 16-bit regressions
that originally caught 10 and 14 differences respectively.

| Reserved map fix | Trials per guest | AMD differences before → after | Intel differences before → after |
| --- | ---: | ---: | ---: |
| REX before C4, varying second byte | 8,064 | 0 → 0 | 3,728 → 160 |
| F6 on maps 0 and 4–31, including extension bits on MAP7 | 6,648 | 896 → 0 | 1,128 → 0 |
| Prefixes, ModR/M and opcodes with six reserved maps for comparison | 9,404 | 360 → 0 | 456 → 0 |
| All opcodes on maps 0, 5, 6 and 7 at the length limit | 10,240 | 1,536 → 0 | 2,042 → 0 |
| Addressing, prefix and branch-width variations in 32/64-bit code | 10,920 | 3,572 → 0 | 2,950 → 0 |
| SIB and disp32 on all 256 map 5 opcodes | 5,120 | 3,072 → 0 | 2,438 → 0 |

The extra CS limit comparisons matched 3,840/3,840 in protected
16-bit and VM86 code on each guest. Those and the 28 regression
cases also passed in model-only mode.

### REX immediately before C4

The 160 Intel differences left by the reserved map fix all
involved REX immediately before C4 on assigned maps 1, 2 and 3
(48, 48 and 64 comparisons). Sail raised #UD after the map byte.
Xeon fetched more bytes and reached the length limit (#GP).

The same length rules apply to these rejected encodings. We
tested `48 C4 mm 7A op` with mm = E1, E2 or E3 and all 256
opcodes, followed by C3 or by 04 25 and a disp32. The number
of bytes available from C4 through byte 15 ranged from 2 to
8 for the register case and 2 to 11 for the SIB case. This
exposed 5,024, 5,632 and 6,656 differences respectively on
Xeon. The repeated sweep matched 26,112/26,112 on each guest.
The REX sweep above now matches all 8,064 cases per guest.

The [regressions](../kvm/kvm-tests-exception.cpp) cover
VZEROUPPER, VPXOR, VPSHUFD, SHLX and RORX. Both guests execute
each complete instruction after `48 67` because the address-size
prefix cancels REX. Both reject it after `48` or `67 48`.
With the final byte missing, Xeon first raises #PF or #GP at
the page or length boundary. Zen 4 still raises #UD on these
encodings. Sail formerly raised #UD in 22 Intel page faults
and 22 Intel length faults. Each guest now passes 94/94, plus
124/124 reserved map regressions.

This change applies only to an effective REX before C4. It leaves
the C5 and EVEX paths and other causes of invalid prefixes unchanged.

## WRPKRU

SDM pp. 6-15–16, APM p. 517 (PDF 1843). NP 0F 01 EF requires
CR4.PKE. No Sail profile enumerates PKU. With PKE clear, #UD
precedes any check of ECX and EDX. Tests include LOCK, nonzero
upper halves, zero and invalid low halves. The prefix survey
above includes 66h and REX.W. F3 0F 01 EF selects STUI, also
unavailable. The APM specifies that WRPKRU ignores operand-size
overrides and the high halves of RCX and RDX. Enabled operation
would fault with #GP(0) for nonzero ECX or EDX and otherwise
copy EAX to PKRU without changing flags. The write, its ordering
and its effect on memory access remain unmodeled.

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
