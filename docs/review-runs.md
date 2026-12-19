# Instruction review test record

The [review order](instruction-review.md) links each group to its
manual references, forms, execution paths and limitations. These runs
use Intel SDM revision 093 and AMD APM revision 4.11. A successful
CTest run covers the cases registered on that host. An instruction
that raises #UD because a feature is absent supplies no evidence for
the enabled operation.

## Remaining partial reviews

The 45 partial entries cover 142 form keys. A key belongs to its
group even when individual encodings have passed. Rows follow the
first occurrence of each topic in the [review order](instruction-review.md).

| Topic | Entries | Keys | Open question or missing evidence |
| --- | ---: | ---: | --- |
| [CALL](review-call.md), [INT, IRET and JMP](review-control.md) | 4 | 32 | Task switches, nested faults and RF saved on an invalid gate stack |
| [CPUID](review-cpuid.md) and [MOV CR](review-l.md#mov-control-registers) | 2 | 5 | Profile differences, PCID translations and legacy PAE checks |
| [INS and REP](review-io.md#open-kvm-difference) | 2 | 39 | Port reads and restart registers after a fault |
| [PTWRITE](review-psub.md#ptwrite) | 1 | 2 | Trace packets with tracing enabled |
| [RDMSR, RDPMC](review-rd.md) and [WRMSR](review-wrmsr.md) | 3 | 4 | Platform MSRs, PMU counters and physical address widths |
| [RSM](review-system-s.md#rsm) | 1 | 1 | AMD save map, invalid state and I/O restart |
| [TPAUSE, UMONITOR and UMWAIT](review-wait.md) | 3 | 7 | Effective deadline and monitor wakeup behavior |
| [VERR and VERW](review-verr.md#second-pass) | 1 | 6 | AMD memory VERW with LOCK |
| [VGATHER and VPGATHER](review-gather.md#second-pass-on-vex-mask-dwords) | 2 | 8 | Unused mask dwords on a Xeon fault |
| [WRMSRLIST, WRMSRNS and WRPKRU](review-wrmsr.md) | 3 | 4 | Enabled writes, list restart and protection keys |
| [WRSS and WRUSS](review-wrss.md) | 2 | 4 | Writes with shadow stacks enabled |
| [RTM, HLE and load tracking](review-wrss.md#rtm-and-xtest) | 7 | 9 | Execution inside a transaction or with lock elision |
| [VMX](review-vmx-extra.md) | 13 | 17 | Nested execution, optional state and complete entry and exit checks |
| [TDX](review-extra-profiles.md#intel-extensions) | 1 | 4 | Seven KVM internal errors on Intel and no enabled SEAM transitions |

## Third pass through RSM

We revisited the first 12 partial entries in manual order, from
CALL through RSM, and the [MOV family](review-mov.md#scalar-alignment-checks)
used as a control for string I/O. All 12 retain specific gaps. The
index still has 742 reviewed groups, 45 partial groups and 94
out of scope. The 5,411 form keys divide into 4,516, 142 and 753.

* [Task descriptor checks](review-call.md#task-descriptor-checks)
  corrected 136 of 184 comparisons per host. These now all agree.
  Valid task switches remain unsupported. The
  [interrupt and return tests](review-control.md#iret-frame-fault-priority)
  cover stack access order and NMI blocking on faults.
* [Large pages](review-cpuid.md#pse-36-physical-width-and-range-boundaries)
  now retain the high physical address bits. [MOV CR](review-l.md#legacy-pae-in-kvm)
  and [RSM](review-system-s.md#rsm) exercise legacy PAE directory
  pointers. The [MSR review](review-rd.md#shared-cpuid-fields-and-msr-availability)
  found missing AMD CPUID flags and an SVM register exposed without SVM.
* Both CPUs raised #AC for ordinary unaligned MOV operands. All
  1,296 focused inputs now agree per host, including the 292 earlier
  differences. [String I/O](review-io.md#string-io-alignment) still
  differs under KVM. [PTWRITE](review-psub.md#fault-priority-with-tracing-disabled)
  passed 10,560 additional cases on each host with tracing disabled.

### Independent comparisons at b0dab785

The numbers below count differences out of all inputs. The raw
commands from the build directory returned 1 on every nonzero count.
The two standalone probes require an explicit build. The
[monitor options](../kvm/README.md) keep these results separate
from checks of the predicted behavior on each side.

| Command | AMD | Intel |
| --- | ---: | ---: |
| [`kvm/kvm_vm86 --task-limit`](review-call.md#task-descriptor-checks) | 40/40 | 0/40 |
| [`kvm/kvm_vm86 --int-target`](review-control.md#vm86-handler-checks) | 0/8 | 8/8 |
| [`kvm/kvm_vm86 --pae`](review-l.md#legacy-pae-in-kvm) | 8/24 | 6/24 |
| [`kvm/kvm_vm86 --io-ac`](review-io.md#string-io-alignment) | 128/576 | 128/576 |
| [`kvm/kvm_vm86 --gate-rf`](review-control.md#legacy-gate-stack-faults) | 40/48 | 0/48 |
| [`kvm/kvm_vm86 --verw`](review-verr.md#second-pass) | 12/16 | 0/16 |
| [`kvm/kvm_harness --gather-mask`](review-gather.md#second-pass-on-vex-mask-dwords) | 0/32 | 32/32 |
| [`kvm/kvm_rep_io_probe`](review-io.md#open-kvm-difference) | 376/2,286 | 376/2,286 |
| [`kvm/kvm_waitpkg_probe --category='WAITPKG deadline probe'`](review-wait.md#guest-deadline-discrepancy) | Unavailable, exit 77 | 4/16 |

On both hosts, the 576 model-only I/O cases passed. The five
monitor observation modes also passed with `--check-reuse` enabled
(136 cases per host). The raw comparisons at `c5a383ab` had the same
counts as above. Separately, [the RSM probe](review-system-s.md#legacy-pae-and-nmis-across-rsm)
at `54120cce` returned 1 with two differences out of six on AMD
and one out of six on Intel. The [MSR and counter probes](review-rd.md#shared-cpuid-fields-and-msr-availability)
also retain differences due to the CPU profiles and KVM.

### Full-suite checks

Before integration, both hosts passed every CTest at `6463a0ad`
and `54da75c4`. The main builds at `c5a383ab` and `b0dab785`
matched their respective staged KVM listings byte for byte. The
test names and per-test counts matched too. Repeating `ctest -j128`
at `b0dab785` passed in 21.21 s on AMD and 26.81 s on Intel.
The [runtime table](#runtime-and-differential-coverage) gives the
first run of each main build.

At `c5a383ab`, all 35,800 AMD and 35,900 Intel legacy comparisons
also matched a fresh VM before processing undefined fields. This
separate check ran all 64 slices with 14 workers in 122 s and 69 s
respectively. The model-only monitor passed 35,988 cases per host.
At `b0dab785` the 64 slices included 20 additional PTWRITE cases,
for 35,820 AMD and 35,920 Intel KVM comparisons and 36,008 model-only
cases per host. CTest samples the fresh-VM comparison.

The index gained fault markers for IRET, IRETD and IRETQ, and
32-bit sequence markers for CPUID and AND. No existing marker
disappeared. All 18 index tests passed.

## VEX instruction lengths

The [reserved map and REX tests](review-wrmsr.md#rex-immediately-before-c4)
passed 124 and 94 comparisons respectively on each machine. Both
hosts also passed 28 new 16-bit comparisons. The additional 8,064
REX cases and 26,112 opcode cases agreed on both machines, including
the 160 Intel differences left after the reserved map fix. The
changes concern C4. They leave C5 and EVEX unchanged.

Before integration the complete suite passed at `111b1821` and
`a1f15c0b`. The two main builds at `8819c5b2` and `a8d3f046` had
byte-identical KVM listings to their respective staged builds on
each host. The test names and counts matched as well. Repeating
`time ctest -j128` at `a8d3f046` took 27.98 s on AMD and 26.79 s on
Intel. Both machines passed all tests. Four of the five
[raw comparisons](#raw-differential-results-at-039cbaf7) reproduced
the same counts. The Xeon [deadline probe](review-wait.md#guest-deadline-discrepancy)
had three CF differences in 16 cases. Ten more runs gave three
differences twice and four differences eight times. All 38 were
at +150,000 ticks with guest limits 0 or 200,000. KVM set CF and
Sail cleared it. All ten runs returned 1.

All 18 index tests passed. The additional inputs caused no changes
to the form markers.

At `8819c5b2` we ran `kvm/kvm_vm86 --check-reuse --slice=N/64`
for every N from 0 through 63. Before processing undefined fields,
all 35,512 AMD and 35,612 Intel results agreed with a fresh VM,
including the saved frames, application memory, x87 and SIMD state.
This extra run took 149 s and 81 s respectively with 14 workers.
CTest runs one sample of this check. It still compares the entire
16-bit suite against the model, with 35,660 model-only checks per
host in addition to the KVM comparisons.

## Control transfers, MSRs and virtualization

At `4b9eaf5b` and `039cbaf7` the totals remained 742 reviewed,
45 partial and 94 out of scope. The second integration added
[VMX fixed-bit checks](review-cpuid.md#control-registers-capability-msrs-and-cmpccxadd),
[AMD segment-cache checks](review-control.md#data-segments-on-outer-returns)
and [VEX fetch cases](review-wrmsr.md#wrmsrns). Running the new basic
tests against the first model reproduced two failures. CR4 retained
unsupported bits (213620h instead of 10620h) and a far return lost
the DS base (zero instead of 12003h).

At `039cbaf7` both machines passed all 180 basic, 48 VMX and eight
SMM system tests. The 16-bit monitor passed 35,484 KVM cases on AMD,
35,584 on Intel and 35,632 in the model on each host. These include
[144 parameter copies](review-call.md#copying-parameters) per host.
The direct `time ctest -j128` repeat passed 698/698 in 29.10 s
on AMD and 737/737 in 25.13 s on Intel. Test names and per-test
counts matched, including the counts of the parallel child processes.

The [index](../verify/instructions/README.md) gained six MSR fault
markers per host with no lost markers. The decoder, both pinned
manual inventories and all 18 index tests passed. Z3 proved the
[WRMSR predicates](review-wrmsr.md#pat-and-mtrr-writes) over the full
input range. Removing type 5 from a temporary reference produced a
counterexample. With the machine profiles unchanged, the extra
MTRR sweep retained 208 address-width differences per host.
The [CPUID probe](review-cpuid.md#control-registers-capability-msrs-and-cmpccxadd)
also retained eight differences on the Xeon. Neither comparison
was used to change the advertised features.

### Raw differential results at 039cbaf7

These commands run from the build directory. A mismatch returns 1.
The separate CTest observation tests compare each side against a
specific expected result. They passed the 48 RF, 32 gather and
16 VERW cases per host. None of those observations counts as a
successful comparison between different results.

| Command | AMD | Intel |
| --- | --- | --- |
| [`kvm/kvm_vm86 --gate-rf`](review-control.md#legacy-gate-stack-faults) | 40/48 differed | 48/48 agreed |
| [`kvm/kvm_harness --gather-mask`](review-gather.md#second-pass-on-vex-mask-dwords) | 32/32 agreed | 32/32 differed |
| [`kvm/kvm_vm86 --verw`](review-verr.md#second-pass) | 12/16 differed | 16/16 agreed |
| [`kvm/kvm_rep_io_probe`](review-io.md#open-kvm-difference) | 376/2,286 differed | 376/2,286 differed |
| [`kvm/kvm_waitpkg_probe --category='WAITPKG deadline probe'`](review-wait.md#guest-deadline-discrepancy) | Unavailable, exit 77 | 4/16 differed |

The last two targets require an explicit build. The seven Intel
KVM internal errors for [TDX](review-extra-profiles.md#intel-extensions)
remain open. The new model-only checks cannot resolve them.

### Linux compatibility

The separate Linux 6.19.6 check used the local x86-64 bzImage
and initramfs.cpio (SHA-256 prefixes `1d16564d5830` and
`6af1c70770ba`) on the Threadripper. The test ran the system
emulator with the MOV CR, PTWRITE and MSR changes from the
second pass. It is outside the default CTest suite.

At the default virtual speed of one million instructions per
emulated second, the console banner did not appear within the
900-second diagnostic run. The last kernel line reported a
signal frame size of 11,952 bytes. A pre-change binary (SHA-256
prefix `9a0f95ed6cda`) reached the same line. Samples from
37 to 38.5 million instructions in that binary showed timer
interrupt and scheduling code. With the changes, a sample at
161,578,705 instructions was in `sysvec_apic_timer_interrupt`.
The 250 Hz kernel has only 4,000 guest instructions between
ticks at that rate. These samples suggest timer load. They do
not establish whether the default run would eventually finish.

With `-ips 4` and the same images the kernel started /init. BusyBox
then faulted at 481A48h on a write to FS:611h. The linear fault
address was 611h. After the [outer return fix](review-control.md#data-segments-on-outer-returns)
in the focused build (integrated as `b662b4c5`), the same invocation
reached the Linux console banner and shell help text. The diagnostic
stopped there after 83,152,859 guest instructions. The default-speed
boot remains unverified.

### Linux KVM guest after the VM-exit fixes

With the same Linux images at `9529283c`, the emulator built with
the official Sail compiler reached the shell, printed the result of
`uname -a` and ran `/bin/hello32`. With `-ips 4`, `/bin/kvm-test`
then stopped at 92,444,604 instructions. The host IDTR still had
the guest limit of zero. Using the paper's `noapic nolapic` command
line reproduced the failure at 139,601,000 instructions.

After [loading the host limits](review-vmx-extra.md#returning-to-the-host-on-vm-exit)
in `d96dbd2d`, the official compiler's output reached the shell in
687 s and completed the nested guest test in 754 s with `-ips 4`.
The guest wrote EFh to port 10h and exited on HLT. The test read
DEADBEEFh at guest physical address 18000h through virtual address
418000h. The same workload passed at `91f12931` with the emulator
built by sail-llvm `99da605`, both at `-ips 4` and with the paper's
command line. The separate 32-bit Linux 6.19.6 image reached an
i686 shell with both compilers.

These are software emulation tests. The standard CTest run at
`91f12931` used the official Sail compiler and ran all 50 VMX tests
on each host. Its KVM comparison counts below are the sums of the
harness results in the CTest logs. They match each host's case list.

| Host | CTest passed | KVM harness passed |
| --- | ---: | ---: |
| AMD Threadripper 7980X | 705/705 | 947,054/947,054 |
| Intel Xeon Platinum 8562Y+ | 744/744 | 1,045,631/1,045,631 |

## Second pass through partial entries

At `dd82f278`, 742 of the 881 [entries](instruction-review.md)
were reviewed, 45 partial and 94 out of scope. They accounted for
4,516, 142 and 753 [form keys](instruction-forms.tsv) respectively.
The six additional reviews cover [CMPccXADD](review-cmov.md#cmpccxadd)
with synthetic feature enablement, both [ENDBR markers and both
enqueue instructions](review-emms.md) with IBT disabled and ordinary
memory, and [SYSENTER](review-syscall.md#sysenter-and-sysexit).
The CMPccXADD-enabled path has no hardware result on these hosts.

In the first integration at `fd45c7ba` AMD passed 695/695, Intel
732/734. The two Intel failures contained four VM86 return cases.
The model incorrectly skipped the padding of the last GS slot.
The [IRETD correction](review-control.md#iret-selector-accesses) in
`84bce498` restored full dword reads on VM86 entry. The final runs
passed 344 interrupt and return comparisons and 156 IA-32e gate
comparisons per host, including the invalid-target tests in
[SDM-807](intel-sdm-issues.md#sdm-807). The [gate experiments](review-call.md#gate-fault-order)
use the guest's own exception handlers and compare memory after the
faults.

### Independent comparisons at dd82f278

The following direct comparisons run outside CTest. A nonzero result
still means a mismatch or an unavailable test. The [gate RF check](review-control.md#legacy-gate-stack-faults)
in CTest independently verifies the two expected frames, including
the different RF values. Both hosts passed those 48 checks.

| Program in the build tree | AMD | Intel |
| --- | --- | --- |
| `kvm/kvm_vm86 --gate-rf` | 40/48 differed | 48/48 agreed |
| [`kvm/kvm_rep_io_probe`](review-io.md#open-kvm-difference) | 376/2,286 differed | 376/2,286 differed |
| [`kvm/kvm_waitpkg_probe --category='WAITPKG deadline probe'`](review-wait.md#guest-deadline-discrepancy) | No WAITPKG, exit 77 | 4/16 differed in CF |

Build the latter two targets explicitly. KVM batches the REP INS
port requests and the Xeon wait limit can differ from the guest's
readable control MSR. These observations do not establish errors in
the ISA manuals. Additional experiments recorded [16 AMD SYSENTER
internal errors](review-syscall.md#sysenter-and-sysexit), differences
in [control registers and MSRs](review-rd.md#additional-profile-comparisons),
[CPUID](review-cpuid.md#additional-profile-evidence) and
[AMD VERW](review-verr.md#second-pass).

## First pass through the full index

The first pass closed at `266f1497` with evidence for all 881 entries.
Of the 5,411 keys in the [form index](instruction-forms.tsv), 4,475
belonged to the 736 reviewed entries, 183 to 51 partial entries and
753 to 94 out-of-scope entries. No entry was pending. Hardware coverage
is narrower than the index. For example, the [VMX checks](review-vmx-extra.md)
exercise the system model. They do not run a nested hardware VMM.

### Differences outside the passing suite

* On both machines the [standalone REP I/O probe](review-io.md#open-kvm-difference)
  at `fed5daf2` exited with status 1. Of 2,286 comparisons, 1,910
  passed and 376 failed on each host. The failures were 360 REP INS
  cases and 16 prefix variants. Both hosts passed the six direct
  restart checks in the system model.
* The [VEX gather tests](review-gather.md#vex-mask-writes-at-a-fault)
  now cover the AMD mask update on faults. The [unused QPS and QD
  mask dwords](review-gather.md#unused-vex-mask-dwords-on-xeon)
  still differed on Intel in 32 isolated comparisons and eight
  generated variants. See [SDM-790](intel-sdm-issues.md#sdm-790).
* The [TDX probes](review-extra-profiles.md#intel-extensions)
  encountered seven Intel KVM internal errors. These did not
  establish guest #UD behavior.

The individual reviews also describe earlier differences and
unsupported cases, including [MONITOR](review-load.md#monitor),
[TPAUSE](review-wait.md#tpause-and-umwait), [VERR and VERW](review-verr.md)
and [related alignment gaps](review-insert.md#alignment-checking).

## Method

Both hosts ran the same build. The AMD machine is a Ryzen Threadripper
7980X, the Intel machine a Xeon Platinum 8562Y+ (xeon3). On each host,
regenerate the [KVM registration](../kvm/README.md) and the case list
locally. Host feature filtering and vendor-specific inputs change both
the counts and the expected results. From a configured build directory
containing the binaries and the system test fixtures, run

```sh
KVM_CTEST="$PWD/kvm/kvm-tests-generated.cmake" kvm/kvm_harness
KVM_LIST="$PWD/listing.tsv" kvm/kvm_harness
ctest -j128 --output-on-failure
```

Sum every slice in `Testing/Temporary/LastTest.log`, including all
child summaries of each batched KVM category or template,
and check them against the KVM_LIST header for the corresponding host.
Count the separate `kvm_vm86_*` results independently. The
`system_vm86_*` tests run the model alone. The
[form index](../verify/instructions/README.md) distinguishes normal
inputs, expected faults, variants and instructions inside sequences.
It does not count the separate protected 16-bit and VM86 runner.

## Scope of the first combined run through EXTRACTPS

The code at `2e1fb2d` includes the model at `b34165b` and the
additional test templates. The binaries built from this code gave the
following results. All counts include both initial register fills
where applicable.

| Host | CTest passed / registered | KVM harness passed | Protected 16-bit and VM86 KVM passed |
| --- | ---: | ---: | ---: |
| AMD | 733 / 733 | 473,534 | 3,418 |
| Intel | 758 / 758 | 500,564 | 3,418 |

Each host also passed 3,418 model-only inputs in the 16-bit runner.
The harness reported 12 VP2INTERSECT inputs unavailable on both hosts
and 3,104 FP16 inputs unavailable on AMD. These counts do not
contribute to the table. The first 130 review entries cover 545 form
keys. Later tests in the same suite do not establish review status.

Both hosts passed the 488 addition inputs, 72 compatibility BOUND
inputs, four CMOV transition inputs, 92 CMPS and 214 CMPXCHG operands,
126 repeated comparison faults and 28 first-iteration addr32 faults.
The [independent REP INS experiment](review-io.md#open-kvm-difference)
gave 360 differences in 396 cases on each host. Those observations
are separate from this suite. The comparison of I/O logs remains
enabled.

## Integration history

* At `2d77217` the initial integration passed 620/620 CTest tests on
  AMD and 649/649 on Intel, including 431,352 and 459,207 KVM cases.
  The first Intel deployment omitted the PNG test script. Copying the
  same script and rerunning the entire suite produced the Intel result.
* After the segment access checks in `ee0ab8b`, the APIC, GS wrap
  and expand-down tests used incomplete descriptor caches. The
  fixtures now set the required access rights. A local profile test
  also ran against a build predating the CLWB and CLFLUSHOPT fix.
* With the model at `22fcc43`, 456,314 AMD and 483,564 Intel KVM
  cases passed. One system test failed on each CPU. A compatibility
  IRETD encountered #SS on the frame before reaching the intended
  #PF on the descriptor write. The fixture in `a8d1acf` gives SS a
  readable data descriptor and keeps the original #PF and state checks.
* At `6d14748`, the harness also reset and compared the entire final
  page in every test. All 485,990 AMD and 512,308 Intel inputs passed,
  including 1,944 x87 operand tests, 156 GFNI page tests, 60
  VPSHUFBITQMB page tests and 96 VPMADD page tests on each host.
  A new real-mode INVPCID test used a zero-length DS and faulted with
  #GP. The 16-bit fixture in `35c9056` sets up the segment caches.
  A compiler warning also exposed a real-mode x87 test that lacked a
  call in the test driver. It now runs in `system_basic`.
* At `210dbf3`, 488,354 AMD and 514,616 Intel inputs passed, including
  768 LAR/LSL, 444 MASKMOV, 160 x87 image, 24 m80 address and 166
  invalidation inputs per host. Two system tests failed on both hosts.
  An INVLPG variant overwrote the disabled INVPCID cases, corrected
  in `d6d17b0`. With A20 disabled the RDTSCP test executed ADD at
  zero instead of RDTSCP at 1 MiB. The fixture in `6a8f104` enables
  A20 and also checks the instruction length.
* At `6a8f104`, CTest passed 781/788 on AMD and 804/813 on Intel.
  The KVM harness passed 509,255/509,268 and 535,344/535,357.
  Twelve differences per host exposed the uninitialized IDTR during
  a partially completed SIDT. The remaining one exposed different
  CR3 values after a LOCK prefix interrupted a readback sequence.
  Commits `040fc99` and `8ec450b` initialize IDTR and synchronize
  page table roots. The 16-bit KVM runs passed 6,678 and 6,682 cases.
* At `ecbfcba`, CTest passed 920/923 on AMD and 942/946 on Intel.
  KVM passed 658,460/658,463 and 684,292/684,297, with all 15,490
  and 15,494 separate 16-bit cases passing. Both hosts rejected an
  overlong LOCK POP with #GP where the model raised #UD for each of
  two encodings. Both also took #PF on an intercepted OUTS with
  FS then CS where the model used FS. See the [KVM counter
  experiment](review-out.md#segment-prefix-order-in-64-bit-mode).
  Commits `f7139dd` and `b11e2a2` address the two causes.
  On Intel, two new CR3 tests agreed on every register except the
  flags left undefined by MOV CR. The guest kept 108D7h and Sail
  produced 10002h. Commit `873326c` defines the arithmetic flags
  with CMP before the fault, retaining the full comparison.
* At `f9a0035`, AMD passed 958/970 and Intel 993/993. The 20 AMD
  differences were all in AF on [shifts that completed](review-shift.md#faulting-and-completing-variants).
  At `05eaaf0` the harness distinguished a completing variant from
  its faulting parent. All 970 AMD and 993 Intel tests passed,
  including 700,582 and 726,332 KVM harness cases, respectively.
  The 16-bit and VM86 KVM suites passed 17,766 on AMD and 17,770 on
  Intel. Both hosts passed 17,770 model-only cases.
* At `0a867ac` the AMD run passed 1,004/1,009 tests and Intel
  1,041/1,058. All 747,264 AMD and 800,853 Intel 32/64-bit cases
  passed. The new VMX test switched CR3 to an empty page table,
  preventing the guest from fetching CPUID. Commit `17576f7` maps
  the next instruction. Both the 16-bit model and KVM suites failed
  four cases on AMD and sixteen on Intel. The shared instruction
  fetch checked the CS limit in VM86 only. A truncated TEST without
  LOCK reproduced the same problem. Commit `09a94fb` checks the
  limit outside 64-bit mode and tests complete and truncated forms.
* At `7a429ad` AMD passed 1,051/1,051 tests and Intel 1,113/1,113.
  All 801,393 AMD and 883,099 Intel KVM harness inputs passed. The
  16-bit and VM86 suites passed 26,636 cases on AMD and 26,736 on
  Intel, with 26,736 in the model-only run on each. Both machines
  passed all 1,448 [vector operand tests](review-vexpand.md#runs),
  including the 128 cases per host that failed before the extract
  destination checks. See the [TEST and UD runs](review-test.md)
  for the instruction-fetch comparisons.

The per-template variant generator can select a different starting
instruction from the whole suite. For one such divergence, see the
[MMX exception reproducer](review-minmax.md#separate-discrepancy-in-the-mmx-template).
The [MONITOR tests](review-load.md#monitor) also record a difference
between the default KVM behavior and the disabled feature in Sail.

## Runtime and differential coverage

All times below are elapsed seconds for CTest with 128 jobs. They
exclude compilation, generating the case listing and registration.
The suite grew between revisions. These are individual measurements.

| Revision | AMD CTest | Seconds | Intel CTest | Seconds | AMD / Intel 32- and 64-bit KVM comparisons |
| --- | ---: | ---: | ---: | ---: | ---: |
| `7a429ad2` | 1,051/1,051 | 233.26 | 1,113/1,113 | 119.26 | 801,393 / 883,099 |
| `3a9d2486` | 1,057/1,089 | 300.81 | 1,164/1,164 | 129.63 | 854,886 / 944,011 |
| `1f7fd3ba` | interrupted | — | 1,279/1,279 | 97.02 | — / 1,010,771 |
| `921ed118` | 686/686 | 51.37 | 724/724 | 32.37 | 943,962 / 1,042,651 |
| `a7467429` | 691/691 | 41.74 | 729/729 | 31.84 | 945,451 / 1,044,056 |
| `e3f65f27` | 693/693 | 47.08 | 732/732 | 33.92 | 945,634 / 1,044,231 |
| `fed5daf2` | 693/693 | 29.63 | 732/732 | 32.12 | 945,634 / 1,044,231 |
| `dd82f278` | 696/696 | 54.87 | 735/735 | 28.23 | 945,987 / 1,044,584 |
| `4b9eaf5b` | 698/698 | 31.60 | 737/737 | 27.81 | 946,486 / 1,045,063 |
| `039cbaf7` | 698/698 | 28.98 | 737/737 | 29.70 | 946,778 / 1,045,355 |
| `8819c5b2` | 699/699 | 27.73 | 738/738 | 28.28 | 946,902 / 1,045,479 |
| `a8d3f046` | 700/700 | 32.59 | 739/739 | 29.59 | 946,996 / 1,045,573 |
| `c5a383ab` | 704/704 | 22.48 | 743/743 | 28.19 | 947,046 / 1,045,623 |
| `b0dab785` | 705/705 | 20.74 | 744/744 | 28.86 | 947,054 / 1,045,631 |

At `3a9d2486` all 32 AMD KVM shards of the separate 16-bit runner
hit their 300-second timeout. Only 24,704 passes were recorded.
The Intel run and both model-only runs passed 30,208 cases each.
On AMD, 118 inputs took 0.28 s in the model alone and 3.26 s with KVM.
Two sample VM close calls took 61 and 32 ms. Each included guest
teardown. These samples do not measure instruction latency.

The runner now splits the work 64 ways (`ab783a34`), defers framebuffer
allocation (`36b531eb`) and reuses a guest per worker (`1f7fd3ba`).
Clearing XSAVE alone left stale x87 registers in 44 AMD comparisons
during development. The runner resets them explicitly. The
`--check-reuse` comparison with fresh guests passed 1,040 inputs per
host before masking undefined values. The AMD full run at this
revision was interrupted under heavy load.

Commits `5105e835` and `84f48d17` reuse decoded variant sources and
share input construction among slices. Each slice still runs in its
own process with its own VM. With the test inputs from `1f7fd3ba`,
the batched runner produced byte-identical listings on each host.
The AMD listing contained 921,646 comparisons and the Intel listing
1,010,771. CTest now counts several slices under one registration.
At `921ed118` the [registration checker](../kvm/check-ctest.py)
accounted for all 1,035 AMD slices in 522 categories and all 1,114
Intel slices in 541 categories. The sum of the child reports matched
each listing. Removing a registration made the checker fail. In an
independent negative control, disabling AVX512F in Sail alone in
`Variant regs kmask` made the child failures propagate to the parent.

The 16-bit KVM tests at `921ed118` passed 34,836 on AMD and 34,936 on
Intel. The model-only suite passed 34,936 cases on each machine.

At `a7467429` both listings again matched the registration and child
totals (1,040 and 1,119 slices respectively). The separate KVM suites
passed 35,012 on AMD and 35,112 on Intel. The model passed 35,112
cases on each host. A direct repeat of `time ctest -j128` from the
build directory took 28.27 s and 29.74 s wall time, respectively.
All test names and per-test case counts matched the first runs.

For a capacity experiment, the full input vector at this revision
held 391,828 AMD or 428,680 Intel template cases before generating
variants. Reserving space for 524,288 cases reduced AMD registration
time from 10.32 and 10.92 seconds to 5.89 and 7.04 in an A-B-B-A run.
Peak RSS fell from 2.44 to 1.98 GiB. The AMD listing was byte-identical.
Running the same 17 variant categories alone with 128 jobs took
25.11 seconds before and 18.27 after. All 553,623 comparisons passed
in both runs. The capacity hint does not limit the number of inputs.

At `e3f65f27` the separate 16-bit KVM and model counts stayed the
same. All 1,042 AMD and 1,122 Intel 32- and 64-bit slices were
registered once. The AMD run overlapped another build.

Using the same inputs, the next experiment avoided
rebuilding redundant second-fill sources in variant workers. CTest
registration still constructs both fills. The optimization is safe
only if both fills have identical sequences of instruction bytes
and mode flags after filtering. A changed fill in a copy of the
listing triggered the registration check. The full and optimized
variant listings matched byte for byte on AMD (553,644) and Intel
(615,393). The 17 AMD variant categories alone took 24.65, 16.79,
14.74 and 21.71 s in an A-B-B-A run, with the optimization active
in the two middle runs. Each passed 553,644 comparisons.

At `fed5daf2` both hosts used the optimization in all 17 variant
categories. Excluding the first line, which now gives actual counts
for templates and variants, both complete listings matched those of
`e3f65f27` byte for byte. Each appeared in full in the registration
and the totals from the child processes. The protected 16-bit and
VM86 KVM suites passed 35,040 inputs on AMD and 35,140 on Intel.
The model-only suite passed 35,140 inputs on each. The system tests
included 168 basic and 38 VMX checks on both hosts. Both lacked
VP2INTERSECT (12 filtered inputs) and AMD lacked AVX512_FP16
(36,120 filtered inputs).

A second run with `time ctest -j128` in the build directory took
30.81 s on AMD and 26.59 s on xeon3, including CTest startup.
Both runs passed with identical test names and per-test counts.
The [index checks](../verify/instructions/README.md) passed all 17
regressions, checked 4,227 SDM opcode rows and 1,163 APM instruction
pages, and matched both host listings and the generated decoder.

At `dd82f278` the repeated `time ctest -j128` run took 33.72 s on
AMD and 27.70 s on Intel. Both runs agreed on all names and
comparison counts. The KVM listings matched the registration and
child totals. The legacy KVM monitor passed 35,260 cases on AMD
and 35,360 on Intel. The model-only monitor passed 35,408 on each
host. Both ran 176 basic checks, 39 VMX checks and eight SMM
checks. The index check found five additional form markers per
host, no lost markers and no unmapped normal input.

## Undefined outputs

We compared the model changes since `3cf8497` with the manual rules.
An observed bit pattern alone does not justify a constant in Sail.
The C++ backend can choose a value for an undefined field. Check
the defined bits, the extent of every write and all fault outcomes.

* [SMSW](review-sldt.md#smsw) now leaves the top word of a non-64-bit
  Intel dword result undefined again (`4fcefe4`). The APM specifies
  that word on AMD. The Intel [LAR](review-descriptors.md) result
  already had a fixed value in bits 19:16 at the start of the review.
  Commit `0a6b8f1` leaves them undefined on a successful wide write.
* The [x87 environment](review-x87-b.md#stack-environment-and-state)
  changes had selected FFFFh for reserved words and concrete values
  for parts of the pointer state. Commit `c393a3a` restores the
  undefined fields. The FXSAVE address changes retain the previous
  undefined padding and reserved bits.
* [XBEGIN](review-wrss.md#xbegin) writes EAX on an abort. Outside
  64-bit mode the high half of RAX remains undefined. The
  [VMCS check](review-vmx-extra.md#vmcs-fields-and-capability-checks)
  leaves the four I/O register fields undefined for ordinary exits.
  The [ANDN prefix comparison](review-wrmsr.md#wrmsrns) retained
  AMD's observed parity differences without fixing PF in Sail.
* [Segment PUSH](review-push.md) distinguishes two permitted store
  widths. The distinction affects which addresses must be writable.
  The [system call review](review-syscall.md#undefined-values-and-mode-changes)
  accounts for the selector, RF and mode transition choices.
* [BSF and BSR](review-scan.md) preserve the destination for a zero
  source because software depends on it and the APM specifies it.
  Intel retains a choice for the high half of a dword scan. The
  pre-existing policies for unwritten GPR halves on entry to
  compatibility mode and for x87 condition codes in
  [x87_finish_cc](../model/insn_x87.sail) also predate this review.

## Independent properties

At `111b1821` nine Sail and Z3 scripts in `proofs/`
passed 68 properties. These covered arithmetic (20), BF16 rounding
(1), FP classification (3), masked memory (22), memory types (1),
permutation and expansion (13), population counts (3), VRANGE (2)
and the x87 environment (3). These checks cover the expressions
and inputs in the scripts. The instruction fetch tests run separately.

Running `sail --smt --smt-auto --smt-auto-solver z3` on the
[BCD](../proofs/prop_bcd.sail), [sign extension](../proofs/prop_cwd.sail),
[scalar compare-exchange](../proofs/prop_cmpxchg.sail) and
[pair compare-exchange](../proofs/prop_cmpxchg8b.sail) properties gave
`unsat` for all 13 counterexample queries (4, 3, 4 and 2 respectively).
Their scope is the isolated expressions described in the
[decimal](review-div.md) and [compare-exchange](review-cmpx.md) records.
They do not establish instruction decoding, memory access order or
exception behavior.

An independent run of [check-additions.py](../proofs/check-additions.py)
at `fd9cfbf` passed all 76 properties. The
[arithmetic checks](../proofs/check-alu-arithmetic.py) at `c393a3a`
passed all 20 ADD, SUB, ADC, SBB and CMP properties. See the
[addition](review-add.md#independent-arithmetic-proof) and
[subtraction](review-sub.md) records for their assumptions.
