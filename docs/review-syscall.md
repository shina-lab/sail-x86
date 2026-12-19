# SWAPGS and fast system calls

| SDM Vol. 2B | APM Vol. 3 | Indexed forms | Encoding |
| --- | --- | --- | --- |
| 4-697–698 | 485–486 | SWAPGS | 0F 01 F8 |
| 4-699–701 | 487–490 | SYSCALL | 0F 05 |
| 4-702–705 | 491–492 | SYSENTER | 0F 34 |
| 4-706–708 | 493–494 | SYSEXITD, SYSEXITQ | 0F 35, REX.W 0F 35 |
| 4-709–711 | 495–498 | SYSRETD, SYSRETQ | 0F 07, REX.W 0F 07 |

The [two-byte dispatch](../model/insn_dispatch.sail) rejects LOCK
before the [instruction handlers](../model/insn_baseline.sail).
None of these forms has an explicit memory operand. 0F 01 consumes
the ModR/M byte to select SWAPGS. On the returns, only REX.W in
64-bit code selects a 64-bit target. The other forms return to
32-bit code even from a 16-bit segment.

## SWAPGS

SWAPGS requires 64-bit code and CPL 0. The mode check precedes
the privilege check. It exchanges the hidden GS base with
C0000102h and preserves the selector, GPRs and flags. The
[system tests](../kvm/kvm-tests-system.cpp) set GS and the kernel
base to different offsets in the data page. RDMSR between swaps
recovers the original GS base. Two GS-relative loads observe the
two dwords in reverse order. Compatibility mode and legacy
execution raise #UD. A 64-bit CPL 3 attempt raises #GP(0).

## SYSCALL and SYSRET

The old model allowed SYSCALL wherever either manual defines it.
Intel requires 64-bit mode. AMD also accepts compatibility and
legacy callers. EFER.SCE must be set for both instructions on
both vendors. The same predicate controls recognition, consistent
with the mode dependence of CPUID.80000001H:EDX[11]. SYSRET checks
privilege second. With SCE set, a compatibility-mode SYSRET at
CPL 3 raises #UD on Intel and #GP(0) on AMD.

SYSCALL installs flat CPL 0 segments. Both CPUs clear the bottom
two bits of STAR[47:32] for CS and add eight to the original field
for SS. With long mode active, RCX receives the next instruction
pointer. LSTAR supplies the 64-bit entry address, CSTAR the AMD
compatibility entry. Both paths enter 64-bit code and leave RSP
alone. R11 stores the pre-mask flags with RF cleared. VIF and VIP
are masked explicitly because the shared
[flag writer](../model/rflags.sail) leaves them alone. Both masks
now use bit operations. In legacy mode AMD saves ECX, takes EIP
from STAR[31:0], enters 32-bit code and clears VM, IF and RF.

SYSRET forces CS.RPL to 3. CS comes from STAR[63:48] plus 16 for
a 64-bit target and from the same field directly for a 32-bit
target. SS always uses the field plus eight. Intel forces SS.RPL
to 3 and installs a flat stack. AMD keeps the supplied RPL and
preserves the hidden SS state. The old implementation selected
these outcomes with an undefined boolean. MOV from SS now checks
all four RPL values on both hosts. Two further SYSRETD tests put
a nonzero base in SS, then use an explicit SS load or POP after
the return. With the incoming stack set to 16 bits, Zen 4 uses
SP and the old base. Emerald Rapids uses ESP and base zero.

From 64-bit mode, R11 restores the writable flag image, including
VIF and VIP. RF and VM remain clear. From AMD compatibility or
legacy code, SYSRET sets IF and leaves the other flags alone.
Only SYSRETQ uses all of RCX. For a noncanonical target Intel
reports #GP(0) at SYSRETQ before changing the flags or CPL.
AMD commits the return and reports #GP(0) on the CPL 3 fetch.
The model previously deferred the fault on both CPUs. The tests
compare the saved RIP and flags as well as the vector and error.

## SYSENTER and SYSEXIT

APM Vol. 2 §6.1.2 confines both instructions to legacy mode.
The native AMD profile now raises #UD in both long-mode code
widths, ahead of privilege and null-selector checks. Intel permits
both widths. SYSENTER requires protected mode, including virtual
8086 mode, and a non-null SYSENTER_CS. It sets CPL to zero,
clears VM and IF and loads the instruction and stack pointers
from SYSENTER_EIP and SYSENTER_ESP. In IA-32e mode it enters
64-bit code, otherwise 32-bit protected mode. The observed legacy
entry selectors on both CPUs clear the RPL bits. SS follows CS
by eight.

SYSEXIT requires protected mode, CPL 0 and a non-null selector.
It loads CS from SYSENTER_CS plus 32 for a 64-bit target and plus
16 otherwise. Both legacy hosts force RPL 3 and set SS to CS plus
eight. The 64-bit form checks RCX and RDX for paging canonicality
before loading RSP and RIP. The other form loads ECX and EDX,
ignoring the high halves. SYSEXIT leaves flags alone.

### KVM interception

On the Threadripper running Linux 7.2.11, a native 64-bit CPL 3
SYSEXIT or SYSEXITQ raised #UD. The Xeon raised #GP(0). The AMD
KVM guest instead raised #GP(0) at CPL 3 and performed the transfer
at CPL 0 with a valid selector. Its REX.W form accepted nonzero
SYSENTER_CS values 1, 2, 3 and 10000h, while its dword form and
both Intel forms rejected all four. Only the AMD KVM profile models
this emulation. The [native profile tests](../system-emu/tests/test-basic.cpp)
separately check #UD before the other faults.

A 64-bit CPL 0 SYSENTER on the AMD host returned
`KVM_EXIT_INTERNAL_ERROR` with suberror 1 (emulation failure)
for SYSENTER_CS values 0–3 and 8–11, with EIP at the in-page
target and ESP at 1FF00h. These eight probes per fill yielded no
guest result. The differential tests run this CPL 0 combination
on Intel and retain both hosts for compatibility CPL 0 and for
64-bit and compatibility CPL 3. The native AMD model test also
covers the 64-bit CPL 0 case. No comparison mask was added.

## Address checks and related MSRs

The SWAPGS, SYSCALL and SYSENTER descriptions rely on WRMSR
validation. The implementation allowed arbitrary values. The
new checks follow SDM Vol. 2D pp. 6-8–9, Vol. 3A §§4.5.2–4.5.3
and APM Vol. 2 pp. 177–179. Both CPUs support 57-bit linear
addresses. With CR4.LA57 clear they accepted 0000800000000000h
in the FS, GS and kernel GS bases and in LSTAR and CSTAR,
then rejected 0100000000000000h with #GP(0). Intel KVM exposes
CSTAR even though Intel SYSCALL never uses it. The same checks
apply to the Xeon's SYSENTER pointers and IA32_DS_AREA. The AMD
guest rejected IA32_DS_AREA and returned the low dword of
SYSENTER_EIP, SYSENTER_ESP and SFMASK. Both guests returned the
low dword of SYSENTER_CS.

The active paging width matters again when loading RIP. With
four-level paging, a bit-47 target with zeros above it produced
#GP(0) at SYSCALL or SYSENTER. Previously the model committed
the entry and faulted on the first fetch. The checks now precede
any writes to flags, segments or GPRs. The same high bit in
SYSENTER_ESP allowed entry on Intel. The stack pointer need
only pass the paging check when used for a memory access.

## Undefined values and mode changes

SDM Vol. 2B p. 4-700 saves RFLAGS before applying FMASK and leaves
the timing of RF implicit. APM Vol. 3 p. 489 explicitly clears RF
in the saved image. The [instruction step](../model/fetch_execute.sail)
consumes RF for instruction breakpoints, then clears it before
decoding. At the SYSCALL save, `flags & ~0x10000` therefore equals
`flags`. The old `undefined : bool` chose between these equal
expressions. Saving `flags` directly preserves every result. Both
hosts confirmed that starting with 10602h and masking only DF
saved 602h in R11 and left 202h in RFLAGS.

The former undefined choice of SS.RPL on SYSRET represented
two distinct rules. SDM Vol. 2B p. 4-710 forces 3 and APM Vol. 3
p. 495 explicitly leaves the RPL from STAR. For legacy SYSENTER
and SYSEXIT, SDM pp. 4-703 and 4-707 specify the RPL adjustment.
APM pp. 491 and 493 give the selector arithmetic and privilege
levels without explicitly stating the adjustment or declaring
the bits undefined. Zen 4 followed the SDM rule for all four
input RPL values. This is the behavior of the tested AMD profile.

An existing exception to the model's undefined-value convention
affects 32-bit returns. SDM Vol. 1 §3.4.1.1 and APM Vol. 1
§§3.1.2.4 and 3.4.5 give no guarantee for bits 63:32 of RAX–RDI
on entry to compatibility mode. The APM calls them undefined.
Since adb4ae2c, [set_mode](../model/regs.sail) preserves unwritten
halves on this transition. The emulator generated zero for Sail
`undefined`, while both processors kept the original bits. Keeping
them allowed full GPR comparisons across SYSRET and IRETQ.
The SYSRETD regression starts with nonzero upper halves in RCX
and RAX and writes AL at the destination. Both hosts retain the
upper halves. This observation is specific to these processors.
This review leaves the exception unchanged. A subsequent dword
write in compatibility mode still uses `gpr32_result` with an
undefined upper half, including SYSEXIT's write to ESP.

## Evidence and limits

Before the fixes the new `System fast` tests failed 102 of 358
cases on Zen 4 and 44 of 374 on Emerald Rapids. Four more cases
per host check the hidden SS state. The corrected model passed
all 362 and 378 cases respectively. Both machines also passed
62 `System misc` cases, 90 system-call and SWAPGS cases in the
[legacy guest tests](../kvm/test-vm86.cpp) and 147 native-profile
model tests. The KVM totals include both initial fills.

These checks use four-level paging, with CET and FRED disabled.
Real-mode paths and active five-level paging received source
review only. The tests observe architectural state and faults.
They do not establish speculation or ordering properties. The
AMD CPL 0 SYSENTER interception described above remains a gap.
See [SDM-339](intel-sdm-issues.md#sdm-339) through
[SDM-345](intel-sdm-issues.md#sdm-345) for the entry, return and
WRMSR documentation questions.
