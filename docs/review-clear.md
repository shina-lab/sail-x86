# CBW through CMC

The 13 headings in Intel SDM revision 093, Vol. 2A, pp. 3-138–156
cover 15 [indexed forms](instruction-forms.tsv). The AMD references
below use APM 4.11, Vol. 3. The [one-byte and two-byte LOCK checks](../model/insn_dispatch.sail)
reject LOCK on every form here. No successful in-scope operation leaves
arithmetic flags undefined.

## Accumulator and flags

* **CBW, CWDE, CDQE** (3-138, APM p. 146). The three rows of 98h
  sign-extend AL to AX, AX to EAX or EAX to RAX. The [operand size](../model/operands.sail)
  uses CS.D outside 64-bit mode. In 64-bit mode the default is 32,
  66h selects 16, and REX.W selects 64 even with 66h.
  [Register writeback](../model/regs.sail) preserves bits above AX
  and clears the high dword for a 64-bit-mode EAX write. No flag changes.
* **CLC, CLD, CMC** (3-140, 3-141, 3-156, APM pp. 148–149, 157).
  F8h clears CF, FCh clears DF and F5h complements CF. These assignments
  preserve every other flag. No operand-size dependence or ModR/M byte.
* **CLAC** (3-139, APM p. 381). [0F 01 CA](../model/insn_baseline.sail)
  clears only AC. Absent CPUID.7.0:EBX[20], virtual-8086 mode and CPL
  above zero give #UD independently of CR4.SMAP. The guest enables SMAP
  according to CPUID. Reloading a built-in profile used to retain the
  guest setting. The v1 initializer, shared by every profile, now clears
  it. The system test checks CPUID and both CLAC and STAC after reset.
  Intel rejects 66h. F2 and F3 select disabled FRED instructions on
  Intel. Zen 4 ignores all three prefixes on [CLAC and STAC](review-st.md).
  Supervisor page-access enforcement by CR4.SMAP is outside the model.
* **CLI** (3-148–149, APM pp. 383–384). [FAh](../model/vm86.sail)
  clears IF in real mode or when CPL ≤ IOPL. Otherwise, at CPL 3 it
  clears VIF under CR4.PVI, or CR4.VME in virtual-8086 mode. VIP does
  not prevent a clear. Other cases give #GP(0). CPL 3 tests return
  through SYSRET with IF set and either VIP or VIF set. The frame saved
  by UD2 after CLI distinguishes a change to IF from a change to VIF.
* **CLTS** (3-152, APM p. 385). 0F 06 clears CR0.TS and preserves
  RFLAGS. CPL above zero gives #GP(0), including virtual-8086 mode.
  Separate MOV CR0 sequences make TS observable before and after CLTS.
  Standalone CLTS cases compare every arithmetic flag.

## Cache operations

* **CLDEMOTE** (3-142–143) is a nonfaulting hint. 0F 1C /0 consumes
  the m8 addressing bytes and leaves flags and memory alone. Ignoring
  the hint is permitted with or without CPUID.7.0:ECX[25]. The APM
  has no separate entry. The model omits the optional accessed-bit
  update and does no data translation.
* **CLFLUSH, CLFLUSHOPT, CLWB** (3-144–147, 3-154–155, APM pp. 150–155)
  use 0F AE /7, 66 0F AE /7 and 66 0F AE /6 respectively. Only memory
  selects these instructions. With the same prefixes, register forms
  select fences, TPAUSE or #UD according to the digit. F2 and F3
  cannot select CLFLUSHOPT. [Group 15](../model/insn_baseline.sail) checks these
  combinations before any data translation. CPUID.1:EDX[19] always
  advertises CLFLUSH. CLFLUSHOPT and CLWB formerly executed with
  CPUID.7.0:EBX[23] and [24] both clear. Independent bits now control
  CPUID and decoding. Both are on in the model's extended v4 and all
  profiles, off in v1–v3, and selected from the host in KVM.
* These three operations preserve flags and check exactly one byte,
  including segment limits, canonicality (#SS or #GP) and page permissions
  (#PF on an unmapped page). The [page walk](../model/paging.sail) uses
  a read translation, setting A and preserving D. All three can address
  execute-only CS. Both test hosts completed them there, while MOV from
  the same byte gave #GP(0). The earlier Sail segment check allowed
  MOV too. The [shared access check](../model/mem.sail) now uses
  Seg_Address for cache operations and Seg_Read for MOV.
  See [SDM-35](intel-sdm-issues.md#sdm-35).

## Disabled extensions

**CLRSSBSY** (3-150–151, APM pp. 386–387) and **CLUI** (3-153, no
APM entry) are outside the model's [shadow-stack and user-interrupt
scope](x86-64-completeness-checklist.md) (§§1.21.2 and 1.25.10).
F3 0F AE /6 with memory raises #UD before touching m64. F3 0F 01 EE
raises #UD in the RDPKRU dispatch. These tests exercise disabled
features only. They cannot resolve [SDM-36](intel-sdm-issues.md#sdm-36)
on the invalid-token path.

## Evidence and limits

[System flag controls, System cache operands and System fast call](../kvm/kvm-tests-system.cpp)
cover the long and 32-bit compatibility cases on the Threadripper 7980X
and Xeon Platinum 8562Y+. In the focused run against the earlier model,
240 of 242 cases passed on each host. Both failures were the execute-only
MOV control, one per register fill. [System tests](../system-emu/tests/test-basic.cpp)
exercise the four independent cache-feature combinations, a read-only
page's final byte, #UD before #PF and SMAP reset. [CPUID tests](../test/cpuid-test.c)
check the four built-in levels.

The [16-bit monitor](../kvm/test-vm86.cpp) checks the accumulator and
flag forms and SS:FFFFh cache operands in protected and virtual-8086
modes. It also covers PVI and VME, and privilege faults on CLAC and CLTS.
All 42 additional cases passed on both hosts. The compatibility-mode
comparisons exclude inaccessible high register halves. This review
does not cover independent proofs, exhaustive real-mode or CPL 1–2
runs, VMX intercepts, transactional execution, cache coherence or
ordering.
