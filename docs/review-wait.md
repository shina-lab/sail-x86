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

Repeating the strict comparison at `266f1497` gave two TPAUSE
CF differences in the current 52 WAITPKG cases.

### Guest deadline discrepancy

The Xeon host reported 100,000 TSC ticks in
`/sys/devices/system/cpu/umwait_control/max_time` and allowed
C0.2. With native CPL3 TPAUSE and a deadline relative to a fenced
RDTSC, CF stayed clear in all 1,536 trials with deltas of 0, 256,
4,096, 16,384, 65,536 and 100,000. At deltas of 100,256, 150,000
and 500,000, CF was set in 740 of 768 trials. This included 128
trials per control value and delta. External events can end a
wait early.

In the KVM guest on Linux 6.8.0-147-generic, RDMSR returned the
requested IA32_UMWAIT_CONTROL both before and after the wait in
all 4,224 instrumented trials. The **effective TPAUSE limit tracked
the host value**. Here are the measurements with EBX=0. Elapsed
ticks include the measurement instructions. Each pair of columns
uses 64 trials per cell.

| Guest MSR (decimal) | CF set at +65,536 | Median ticks | CF set at +150,000 | Median ticks |
| ---: | ---: | ---: | ---: | ---: |
| 0 | 0 | 66,007 | 61 | 100,482 |
| 1 | 0 | 66,006 | 61 | 100,502 |
| 4,096 | 0 | 65,997 | 62 | 100,506 |
| 65,536 | 0 | 66,003 | 61 | 100,487 |
| 100,000 | 0 | 66,008 | 61 | 100,483 |
| 200,000 | 0 | 65,999 | 59 | 100,484 |

A guest limit of 0 or 200,000 requires CF=0 at both deltas, even
with an early wake. A second, [standalone comparison](../kvm/kvm-tests-waitpkg.cpp)
uses those two limits, reads the MSR into R9D:R8D and R11D:R10D
around the wait, restores the MSR and compares all flags. The
Xeon failed **23 of 96 comparisons** over six runs (3, 4, 4, 4,
4 and 4 failures). All were TPAUSE at +150,000 with CF=1 in KVM
and CF=0 in Sail. The AMD host lacks WAITPKG and returned 77.
Reproduce from a configured build directory with

```sh
cmake --build . --target kvm_waitpkg_probe
kvm/kvm_waitpkg_probe --category='WAITPKG deadline probe'
```

This target is outside CTest. Unlike the earlier all-ones deadline
experiment, its discrepancy concerns **defined CF**. The short
+4,096 cases in the regular suite cannot distinguish an unlimited
wait from a 100,000-tick limit. The architectural model retains
the guest MSR's specified semantics. The measurements do not
establish whether another host kernel behaves the same way.

### VMX controls

[Vol. 3C Table 27-7](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=19)
assigns secondary control 26 to user wait and pause.
[Pages 28-12–13](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=54)
require #UD ahead of any other WAITPKG exception when that control
is clear. They also confirm that zero means no OS limit if the
control is enabled. The model's IA32_VMX_PROCBASED_CTLS2 omits
bit 26. Previously the three instructions ran in VMX non-root
operation whenever the CPU offered WAITPKG. Invalid control bits
could cause #GP first.

The [VM entry check](../model/vmx.sail) now takes its permitted
secondary bits from the same mask as the capability MSR. Active
reserved bits give VMfailValid with error 7. When primary bit 31
is clear, secondary controls are ignored per
[§29.2.1.1](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=73).
Thus every reachable non-root configuration in this model requires
#UD. The [VMX regression](../system-emu/tests/test-vmx.cpp) covers
valid and faulting operands, RDTSC exiting and reserved bits 26
and 31. It failed on both hosts at `266f1497` and passed after the
fix. These tests execute the system model. The KVM comparisons
above run the host's virtual CPU with WAITPKG enabled and compare
it with an ordinary, non-nested Sail execution.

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

The second native probe compared UMONITOR to a byte load at each
address. The load took #PF on the protected and unmapped pages and
#GP on the noncanonical address. The Xeon completed UMONITOR for
all three with both DS and an explicit SS prefix. The 7980X took
#UD in each case. Unlike [MONITORX on Zen 4](review-extra-amd.md#monitorx-and-mwaitx),
the Xeon's missing address faults also occur outside KVM.

Even a readable UMONITOR target did not establish that the Xeon
would wait. Across both controls, all 13,824 native UMWAIT samples
had CF=0. The median was 220 ticks both with no UMONITOR and after
UMONITOR of an initialized, mapped page. Additional trials included
a local store to the same or next line and monitoring invalid
addresses. In the guest MSR experiment the corresponding medians
were 244 ticks and CF stayed clear in all 2,816 UMWAIT trials.
These observations cannot distinguish a monitor that failed to arm
from an immediate implementation-dependent wake. They do not
justify fixing CF at zero for an armed wait in the model.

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
fetches the address bytes for [map 7](intel-sdm-issues.md#sdm-832)
before rejecting the unavailable instructions. Enabled operations
are unimplemented. The four register and immediate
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
The second pass repeated the 100 and 152 KVM cases and ran
system_basic (168 passes) and system_vmx (39 passes) on both
hosts. The independent carry and address differences above are
separate from these counts.
