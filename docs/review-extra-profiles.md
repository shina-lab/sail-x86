# Supplementary CPU profiles

These 14 [supplement entries](instruction-forms.tsv) account for 431
forms. The review checks what the Intel and AMD profiles decode with
each extension absent. Enabled execution on other processors or in a
different guest environment is outside the model. Some of the byte
strings have a current meaning. The historical name in the index does
not decide the result.

## AMD system instructions

The 32 forms below share 0F 01. In [Group 7](../model/insn_baseline.sail)
their final bytes select mod=11 in /1, /3 or /7. The corresponding
descriptor and INVLPG paths require memory. Sail raises #UD before
consulting CPL or accessing data. This covers the disabled profiles,
including the prefixed encodings. Page numbers refer to the
[combined APM 4.11 PDF](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=1722).

* **INVLPGB and TLBSYNC** (3 + 1 forms, pp. 1723–1725 and 1825).
  NP FE invalidates translations on multiple processors. The address
  size selects AX, EAX or RAX. The other inputs are EDX and ECX.
  Prefix 67h selects EAX in 64-bit code, AX in 32-bit code and EAX
  in 16-bit code. NP FF synchronizes earlier invalidations from the
  issuing processor. Both require CPUID.80000008h:EBX[3], clear even
  with every implemented feature enabled. Neither changes flags.
  No broadcast or synchronization effects were tested.
* **SVM** (16 forms, pp. 1708, 1722, 1801, 1809 and 1829–1838).
  D8–DF select VMRUN, VMMCALL, VMLOAD, VMSAVE, STGI, CLGI, SKINIT
  and INVLPGA. The VMCB addresses for D8, DA and DB and the linear
  address for DF follow address size. SKINIT takes EAX. CPUID.80000001h:ECX
  has both SVM (bit 2) and SKINIT (bit 12) clear.
  SKINIT and STGI can also run with the separate SKINIT capability
  when EFER.SVME is clear (APM Vol. 2, Enabling SVM). Native profiles
  reject setting SVME. The [KVM harness](../kvm/kvm-harness.cpp)
  allows the guest EFER bit on the AMD test host, whose guest
  advertises SVM. This does not enable SVM execution in Sail.
* **SEV** (12 forms, pp. 1758–1763, 1773–1789 and 1831).
  F2 and F3 D9 fall back to VMMCALL outside an SEV-ES guest.
  A non-intercepted VMMCALL raises #UD. The other ten forms operate
  on the reverse map table (RMP). PVALIDATE, like INVLPGB, selects
  the address register by address size. The others require 64-bit
  mode. Sail's highest extended CPUID leaf is 80000008h. The SEV-ES
  and SNP capabilities on 8000001Fh and 80000025h are unavailable.

| 0F 01 suffix | F2 | F3 |
|---|---|---|
| FC | RMPOPT | RMPCHKD |
| FD | RMPREAD | RMPQUERY |
| FE | RMPUPDATE | RMPADJUST |
| FF | PVALIDATE | PSMASH |

The disabled paths produce no successful result flags. In particular,
RMPCHKD's undefined OF, SF, AF and PF on completion (p. 1778) do not
apply to a #UD. No comparison masks were added for these instructions.

## AMD bit operations

[APM pp. 2887–2888 and 2893–2896](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=2887)
assign seven forms to AVX512_BMM, CPUID.80000021h:EAX[23].
All use EVEX map 6, pp=00, b=0, with a register or full-width
memory source. The [form tables](../model/insn_evex_forms.sail)
have no matching entry. Even a zero mask cannot make them execute.

* W0 81 VBITREV reverses the bits of each byte at 128, 256 or
  512 bits, with optional merging or zeroing and reserved vvvv.
* W0 80 VBMACOR16X16X16 and W1 80 VBMACXOR16X16X16 accumulate
  one or two 16×16 bit matrix products at 256 or 512 bits.
  The destination supplies the accumulator and vvvv names one
  input. Masking is unavailable. Both descriptions give the upper
  matrix as [511:255], which overlaps the lower matrix by one bit.
  Two independent 256-bit matrices imply [511:256].

## Intel extensions

* **GETSEC** (2 forms). SDM Vol. 2D §§7.2–7.3 use EAX to select the
  [eight leaves](review-phi.md#smx-disabled). CPUID.1:ECX[6] is
  clear. Both 0F 37 and 48 0F 37 raise #UD with CR4.SMXE clear.
  The supplemental probes included selectors 0–9 and FFFFFFFFh to
  cover the reserved index 1 and indices above the last leaf.
* **TDX** (4 forms). [SDM Vol. 2D Table A-6](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=176)
  assigns 66 0F 01 CC–CF to TDCALL, SEAMRET, SEAMOPS and SEAMCALL.
  [The direct model checks](#tdx-without-seam) cover all four
  encodings without SEAM. The earlier Intel KVM runs left seven
  outcomes unresolved, as detailed below.
* **RAO-INT** (8 forms). The index assigns 0F 38 FC with NP, 66,
  F3 or F2 to AADD, AAND, AXOR or AOR, with a dword or REX.W qword
  memory destination. [SDM revision 093 Table A-4](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=172)
  leaves FC blank. CPUID.7.1:EAX[3] is clear. The
  [0F 38 dispatcher](../model/insn_dispatch.sail) rejects these
  bytes for both memory and register ModR/M, including an unmapped
  destination. No remote atomic operation was exercised.

### TDX without SEAM

[SDM Vol. 3C §35.5, p. 35-6](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=250)
requires #UD for all four instructions on processors without SEAM.
Section 35.4.1 on the [preceding page](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=249)
requires IA32_MTRRCAP[15] on processors supporting SEAM. The
[system](../system-emu/x86-externals.cpp) and
[user-mode](../usermode-emu/x86-externals.cpp) models both return
508h at MSR FEh, leaving this bit clear.

* TDCALL (CC) is listed for 16-, 32- and 64-bit code. SEAMCALL (CF)
  requires 64-bit mode. On a processor with SEAM these can cause
  VM exits 77 and 76 respectively in VMX non-root operation at
  CPL 0 ([pp. 35-7–9](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=251)).
  The absence of SEAM takes precedence over those exits and over
  the CPL check. SEAMRET (CD) and SEAMOPS (CE) require SEAM root
  operation, which the model cannot enter.
* All four bytes select mod=11 and /1 in [Group 7](../model/insn_baseline.sail).
  The SIDT fallback requires memory and rejects these register forms
  before touching the IDT limit or base. No new opcode dispatch was
  needed.

The [SEAM test](../system-emu/tests/test-vmx.cpp) checks the capability
bit and steps all four encodings at CPL 0 and 3 in both VMX root and
non-root state. It checks #UD, the original RIP and RAX, saved flags
with RF set and unchanged VMX state. All 16 cases passed on both hosts.

A separate [one-step probe](../system-emu/tests/test-basic.cpp) ran
outside VMX with both vendor settings. It covered real mode, virtual
8086 mode, 16- and 32-bit protected and compatibility code and
64-bit code. The probe selected CPL 0 and 3 where applicable, both
values of RAX[63], and zero, one, eleven or twelve extra address-size
prefixes. The 16-byte cases gave #GP(0) and the shorter cases gave
#UD. Checks of the fault vector, RIP, all GPRs, flags and CPL passed
768/768 times on each host.

Both runs used only the Sail model at `0db7b6e6`. The earlier Intel
KVM exits remain unresolved. Enabled SEAM transitions and module
operations are outside the profile.

## Historical and vendor encodings

The assignments below use SDM Vol. 2D Tables A-2–A-22 and the
[form index](instruction-forms.tsv). Sail has no selectable historical,
Knights Corner, Cyrix or Centaur/VIA processor. These names describe
collisions with modern decoding only.

* **Historical** (32 forms). The 0F escape consumes a second byte
  in place of the original POP CS. LOADALL's 05 and 07 now select
  [SYSCALL and SYSRET](review-syscall.md). UMOV's 10–13 map to
  SSE moves. The JMPE, STOREALL, CL1INVMB, test-register MOV,
  XBTS, IBTS and early CMPXCHG assignments have no execution path.
  POPCNT takes F3 0F B8. The unprefixed B8 form is rejected.
  The withdrawn PCOMMIT has 66 on a register form of 0F AE /7,
  which excludes both SFENCE and memory CLFLUSHOPT. DB E5 and
  DF E1/E2 are invalid [x87 encodings](../model/insn_x87.sail).
  A preceding WAIT is separate. The debug encodings 0F 0E/0F
  overlap the unsupported FEMMS and 3DNow! space.
* **Knights Corner** (255 forms). All 207 MVEX entries have P1[2]
  clear. The [EVEX decoder](../model/insn_evex_dispatch.sail)
  requires it set. Of the other 48 VEX entries, the tested L=0,
  W=0, NP, 0F encodings of 44, 90, 92, 93 and 98 with encoded
  vvvv=1111 execute [KNOTW, KMOVW and KORTESTW](review-mask.md).
  Modern KANDW and other binary logical operations require L=1.
  The remaining L=0 samples, including branches, prefetches and
  bit counts, raised #UD. [VEX form checks](../model/insn_vex_dispatch.sail)
  are independent of MVEX decoding.
* **Cyrix** (42 forms). 0F 37 is GETSEC and 38/3A are escapes.
  The multimedia opcodes in 50–5E select SSE operations, and
  7E requires a ModR/M byte for MOVD or MOVQ. NP 78/79 select
  VMREAD/VMWRITE. The other system encodings, two 3DNow! selectors
  and twelve reserved x87 pairs have no Cyrix semantics.
* **Centaur/VIA** (49 forms). The 16 address-sized families use
  0F A6/A7 with fixed register ModR/M, including PadLock, XSTORE,
  the CCS operations and undocumented variants. All three address
  sizes and the separate ALTINST encoding 0F 3F reach #UD.
  There is no enabled vendor profile.

## Evidence and limits

The first pass used the generated model at `921ed118`. The counts
below refer to its temporary inputs. The later TDX check above adds
a direct model regression to the existing VMX test. Neither pass
changes KVM filtering.

* The [system fixture](../system-emu/tests/test-basic.cpp) passed
  1,384 one-step cases and 42 CPUID checks. Both vendor settings ran
  16-bit and 32-bit compatibility code and 64-bit code. INVLPGB,
  TLBSYNC, SVM and SEV were model-only, including 67h where the
  address size selects the implicit operand.
* A temporary [KVM harness](../kvm/kvm-harness.cpp) template with
  both register fills and generated variants passed 8,516 of 8,516
  comparisons on the Ryzen Threadripper 7980X and 9,377 of 9,384 on
  the Xeon Platinum 8562Y+. All seven Xeon failures returned
  `KVM_EXIT_INTERNAL_ERROR` (17), suberror 4
  (`KVM_INTERNAL_ERROR_UNEXPECTED_EXIT_REASON`). These were TDCALL
  in 32-bit and 64-bit code and SEAMCALL in 64-bit code under both
  fills, plus one SEAMCALL register-number variant. They remain
  unresolved. No guest exception can be inferred from those exits.
* Ordinary feature selection classified some invalid MVEX and map 6
  inputs as requiring AVX512PF, AVX512ER or FP16. A separate run
  submitted all 207 MVEX prefix samples and 52 map 6 inputs directly,
  preserving the expected #UD. Each machine passed 518 comparisons
  across both fills. The MVEX samples check prefix rejection, without
  validating the operands against a Knights Corner CPU.
* Another 76 comparisons per machine passed in 32-bit compatibility
  code. They checked the 10–13, 50–5E and 7E overlaps with register
  and memory ModR/M, both three-byte escapes and WAIT before DF E1/E2.
  These samples give no evidence for the original vendor operations.
