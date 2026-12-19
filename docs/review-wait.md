# Timed pause, user monitoring and user MSR access

Checked the eleven keys on SDM 093 Vol. 2B pp. 4-729–730,
4-740–743 and 4-760–763. APM 4.11 has no corresponding instruction
entries. The Xeon Platinum 8562Y+ advertises WAITPKG. The
Threadripper 7980X does not. Neither advertises USER_MSR.

## TPAUSE and UMWAIT

[Group 15](../model/insn_baseline.sail) distinguishes 66 and F2
with 0F AE /6 and mod=11. Both require CPUID.07H.00H:ECX[5].
Absence and LOCK give #UD. With WAITPKG enabled, CR4.TSD=1 and
CPL>0 give #GP(0). In 16-bit code the controls still occupy a
dword. The two REX.W rows in the index also use the low dword.
The Xeon ignored RBX bit 32 but gave #GP(0) for bits 1 and 31
with and without REX.W. Bit 0 requests C0.2 when clear and C0.1
when set.

EDX:EAX supplies the absolute TSC deadline. IA32_UMWAIT_CONTROL
(E1h) supplies the maximum delay in bits 31:2 with the low two
bits taken as zero. Zero disables the bound. Bit 0 disables C0.2
and bit 1 and the upper dword are reserved. The model compares the
deadline against the sum of the offset-adjusted TSC and that
delay. It models the flags without simulating the passage of time
or the power state. See [SDM-360](intel-sdm-issues.md#sdm-360)
and [SDM-361](intel-sdm-issues.md#sdm-361). With the OS limit
zero, both Xeon waits cleared CF for a deadline set 1000h ticks
after RDTSC. The test overwrites EDX:EAX with zero afterwards
so the compared flags remain those of the wait.

Both waits clear AF, OF, PF, SF and ZF. CF records an operating
system timeout. It is zero for a past deadline or an unarmed
UMWAIT. Earlier wakeup is allowed by both instruction pages. If
the OS bound is nonzero and earlier than the instruction deadline
and the processor may wait, Sail allows either CF value. The
handler now selects the bit with a blend.

### Carry observation

The [KVM tests](../kvm/kvm-tests-waitpkg.cpp) previously reset
EDX with XOR while restoring the control MSR, overwriting the
arithmetic flags they meant to check. MOV now preserves all
six. Two existing tests exclude only CF for waits that can end
either at the OS bound or at an earlier event. No other wait
test excludes that flag.

For an independent comparison, remove the two CF exclusions in
a private copy and run the WAITPKG category on the Xeon. With
the bound set to 1000h and EDX:EAX all ones, TPAUSE returned
RFLAGS=3. The generated model chose 2 for this execution of its
undefined bit. **Each of eight runs had two CF differences in
48 comparisons**, one per initial fill. These probes preceded
the four RDTSC-based comparisons. The UMONITOR and UMWAIT
sequence with the same deadline had no difference. The regular
suite counts below retain the two pre-existing exclusions.

## UMONITOR

F3 0F AE /6 with mod=11 selects a 16-, 32- or 64-bit address
register by effective address size. Segment selection defaults
to DS and accepts an override. UMONITOR preserves the flags.
It checks WAITPKG and LOCK but CR4.TSD does not restrict it.
The architectural profile checks one byte and arms the monitor
after success. No memory range or subsequent stores are tracked.

[SDM-362](intel-sdm-issues.md#sdm-362) records a discrepancy.
On the Xeon, F3 0F AE F7 completed at native CPL3 with a readable
page, PROT_NONE, the same address after munmap and a noncanonical
address. The Threadripper reported SIGILL in all four cases.
The Intel KVM guest also completed with unmapped and noncanonical
addresses. A separate 16-bit probe used an offset of 10000h
and a segment limit of FFFFh. Comparing the architectural model
directly to that guest yielded eight differences across DS and
SS, protected and virtual-8086 modes and both fills. The model
gave #GP or #SS and the Xeon completed every case.

The [16-bit runner](../kvm/test-vm86.cpp) now selects the
existing KVM guest profile when comparing with KVM. Its
model-only cases still require #GP and #SS per the SDM. In
64-bit mode the [system tests](../system-emu/tests/test-basic.cpp)
exercise both address policies.

### Returning after UMONITOR

UMWAIT consumes the monitor and TPAUSE leaves it armed. Sail
previously kept it armed after IRET, SYSEXIT, SYSRET and a far
return that changes CPL. This could permit an OS timeout after
a return even though the SDM on p. 4-743 requires immediate
completion. [The return handlers](../model/insn_dispatch.sail)
and [fast returns](../model/insn_baseline.sail) now clear the
armed state once the return succeeds. The tests also check
preservation on same-level and faulting far returns. On both
hosts the previous model failed three system tests for the
fast return, outer far return and IRET paths. After the fix,
all five targeted system tests passed on both hosts. Legacy
MONITOR remains unavailable in the model. TSX behavior,
concurrent stores and the timing of wake events are untested.

## URDMSR and UWRMSR

[Legacy F2 and F3 0F 38 F8](../model/insn_dispatch.sail)
with mod=11 encode a register MSR number in ModRM.reg. The
read writes ModRM.r/m and the write reads it. Memory forms
are [ENQCMD and ENQCMDS](review-emms.md#enqcmd-and-enqcmds).
The immediate forms use VEX.128.F2 or F3 with map 7, W0,
opcode F8 and a zero ModRM.reg. The [VEX dispatcher](../model/insn_vex_dispatch.sail)
does not implement this map. The four register and immediate
cases disassemble as URDMSR or UWRMSR with GNU objdump in
64-bit mode. Both guests gave #UD for all four and all other
tested modes rejected them as required.

Enabled execution requires 64-bit mode, CPUID.07H.01H:EDX[15]
and IA32_USER_MSR_CTL.ENABLE. The 4-KByte permission bitmap
uses its lower half for reads and upper half for writes.
Each half covers 0–3FFFh. UWRMSR additionally restricts writes
to IA32_UARCH_MISC_CTL (1B01h). Neither instruction changes
flags. These enabled paths, including bitmap accesses and #GP
conditions, are unimplemented. See [SDM-363](intel-sdm-issues.md#sdm-363)
and [SDM-364](intel-sdm-issues.md#sdm-364).

## Differential runs

The Wait encodings and WAITPKG categories together passed
100/100 on AMD and 152/152 on Intel across 32- and 64-bit code.
The 16-bit cases passed 104/104 on each host in KVM and 104/104
per host with the model alone. Counts include both initial fills.
The carry and address differences above were recorded separately.
