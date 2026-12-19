# SMM return, shadow stack controls, user interrupts, serialization and descriptor stores

Checked 13 form keys across nine entries in SDM 093 Vol. 2B
pp. 4-592–593, 4-598–600, 4-611–612, 4-620–622, 4-626–630
and 4-655–656. APM 4.11 Vol. 3 pp. 338 and 465–474 covers
all except SENDUIPI and SERIALIZE.

## RSM

0F AA outside SMM raises #UD. The [decoder](../model/insn_baseline.sail)
rejects LOCK and dispatches to [exec_rsm](../model/smm.sail).
Both KVM guests raised #UD outside SMM, including at CPL3 in
protected 16-bit and virtual-8086 modes.

An SMI saves the interrupted context before the handler starts at
SMBASE + 8000h. The [Intel 64 layout](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=219)
defines offsets relative to that entry point. These include RIP at
7FD8h, RFLAGS at 7FE8h, IA32_EFER at 7FE0h and the next SMBASE
at 7EF8h. The model reloads the old map before switching SMBASE.
See [SDM-289](intel-sdm-issues.md#sdm-289).

Two defects affected even a handler consisting only of RSM.

* The SMI mask cleared CR0.MP and preserved EM. Per SDM Vol. 3C
  Table 34-4, it must clear PE, EM, TS and PG, preserving MP.
  The old model took 1Eh to 14h. The corrected mask gives 12h.
* RSM used ordinary segment loads while the handler was still in
  real mode. These reconstructed bases from selectors and left
  the handler's CS.L=0 in place. A 64-bit program resumed in
  compatibility mode. The model also forced CPL0 outside VM86.
  SDM Vol. 3C §34.4.1 specifies that hidden descriptor information
  survives SMM. The fix saves all six caches, CPL, table limits
  and hidden LDTR and TR state across the handler. It saves the
  LDT base halves at 7E9Ch and 7DD4h. RSM now restores the caches
  and selectors independently of the handler's tables before
  using CS.L to distinguish 64-bit from compatibility mode.

The [system tests](../system-emu/tests/test-smm.cpp) exercise
real, protected, virtual-8086, compatibility and 64-bit returns,
including changed handler tables and a nonzero FS base. Before
the fix both hosts reproduced the two failures above. The test
wrapper also used to count a failed assertion as a pass in its
summary. It now counts only tests with no new failures.

An independent KVM probe mapped memory in both the normal and
SMM address spaces, used KVM_SMI at an OUT exit and resumed at
HLT after RSM. On both hosts the handler observed CR0=50032h
from an initial 8005003Fh. After return CR0 was 8005003Fh,
CS.L=1, FS.base=123456789ABCh and FS.limit=76543h. The probe
checks KVM's emulated SMI and RSM. Its save map had revision
20064h, with zero at the Intel SMBASE offset. It cannot validate
the model's Intel 30064h layout or physical firmware behavior.

### Translations and live handler registers

APM Vol. 2 §15.16.1 p. 552 explicitly flushes translations for
all ASIDs on SMI and RSM. SDM Vol. 3A §5.10.4.1 permits extra
invalidations. The [software TLB](../system-emu/x86-externals.cpp)
looks up a linear page and checks write access. Its key does not
include CR3. A handler can enable paging under its own root and
then use RSM to return directly to the interrupted address space
(SDM Vol. 3C §34.5.2). Both transitions now flush the TLB.

Two [direct tests](../system-emu/tests/test-smm.cpp) install
different roots for the program and handler. They assign the
control registers directly to isolate each transition from the
flush performed by MOV CR. With the model at `266f1497`, both
hosts reproduced stale translations in both directions.

| First lookup after | Linear | Expected physical | Before fix |
| --- | ---: | ---: | ---: |
| SMI and handler paging setup | 9123h | 209123h | 9123h |
| RSM to interrupted CR3 | 9123h | 9123h | 209123h |

[Table 34-4](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=222)
leaves the handler's GPRs and DR6 undefined. Sail previously
carried the interrupted values into the Intel handler. After
saving the image, the Intel profile now uses `undefined` for all
16 live GPRs and for DR6 status. Reserved DR6 bits use the same
rule as MOV DR6. APM Vol. 2 Table 10-3 omits these registers from
its initialization list. The AMD profile is unchanged here.
The direct test checks the saved GPRs and DR6, overwrites the live
registers and verifies their recovery on RSM. It asserts no
particular value for the undefined handler inputs.

Both hosts passed all eight system SMM tests and 148 KVM
`System stores and controls` comparisons. The two independent
SMI injections again returned to HLT and reported KVM revision
20064h. See [SDM-819](intel-sdm-issues.md#sdm-819) for the
visibility of the saved CR4.

### Legacy PAE and NMIs across RSM

[Section 34.5.2](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=223)
allows the handler to change modes. [Section 5.4.1](https://cdrdv2-public.intel.com/929359/253668-093-sdm-vol-3a.pdf#page=126)
requires four internal PDPTE registers for Intel legacy PAE.
Leaving them empty after RSM made a later store to the table
immediately visible in Sail. The [system test](../system-emu/tests/test-smm.cpp)
failed on both machines with the Intel profile. The [RSM path](../model/smm.sail)
now reads all four entries at the restored CR3 for Intel PAE.
The AMD profile still reads entries on demand. See
[SDM-857](intel-sdm-issues.md#sdm-857) for the unspecified reload
source and invalid-table handling.

The [standalone probe](../kvm/kvm-test-smm.cpp) runs six fresh guests
per host. Both memory views map the same RAM. Use the following
commands from the repository root.

```sh
c++ -std=c++20 -O2 kvm/kvm-test-smm.cpp -o build/kvm_test_smm
build/kvm_test_smm --rsm
```

The first two guests start with all four PDPTEs pointing at the same
directory. The handler replaces PDPTE1, then the interrupted program
replaces PDPTE2 after RSM. The old and new mappings read 1111h and
2222h respectively.

| Guest read | AMD | Intel |
| --- | --- | --- |
| 40000120h after the handler store | 2222h | 2222h |
| 80000120h after the program store, no invalidation | 1111h | 1111h |
| 80000120h after the program store and INVLPG | 2222h | 1111h |
| 80000120h after MOV CR3 in either case | 2222h | 2222h |

Sail reads 2222h on AMD even without INVLPG. The APM permits
translation caching. The guest can see an old mapping until software
invalidates it. KVM emulates RSM, including setting the incoming CR3,
CR4 and CR0 in sequence. These checks cannot establish a hardware
reload rule for a physical SMI.

[SDM Vol. 3C §34.8](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=225)
and [APM Vol. 2 §10.3.3](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=799)
describe NMI latching and local unblocking by IRET. With IF clear,
both guests and Sail delivered an NMI queued during SMM before
the resumed instruction if NMIs were initially unblocked. An
initial block kept the request pending through the resumed HLT.

The last two guests execute a dummy IRET in SMM and request an NMI
after RSM. Both guests enter the NMI handler at 12000h even with
an initial block. Sail restores the initial block per §34.8. Linux
v7.2 [KVM SMM emulation](https://github.com/torvalds/linux/blob/v7.2/arch/x86/kvm/smm.c#L587-L590)
clears the mask if it was clear at entry and leaves it alone otherwise.
Thus an IRET inside SMM can leave the guest unblocked on return.
Both the original and eight repeat runs returned 1, with 4/6 matches
on AMD and 5/6 on Intel.

Both hosts passed the 11 SMM, 32 paging, 182 basic and 49 VMX system
tests at `b0dab785`. The IRET test initializes SP explicitly because
the Intel handler starts with undefined GPRs.

### Remaining limits

The model uses the Intel map for both profiles. APM Vol. 2
§§10.2–10.4 has a distinct layout and AMD-specific restore
rules, including EFER.SVME preservation. These, shutdown on
an invalid state image, I/O restart, the optional CPL0-only
restriction and VMX interactions remain outside this check.

## RSTORSSP, SAVEPREVSSP and SETSSBSY

All three require enabled shadow stacks at the relevant privilege
level. The [Group 7 decoder](../model/insn_baseline.sail) rejects
the following encodings in the model's profile with CET disabled.

* F3 0F 01 /5 with a memory operand selects RSTORSSP. Both hosts
  raised #UD even for an unmapped, misaligned or out-of-segment
  operand. With CET enabled the instruction would validate and
  replace a token atomically, change SSP, set CF from the alignment
  hole and clear OF, SF, ZF, AF and PF. See [SDM-290](intel-sdm-issues.md#sdm-290).
* F3 0F 01 EA selects SAVEPREVSSP. Its enabled operation pops the
  previous SSP token and any alignment hole, then writes a restore
  token on the previous stack. APM Vol. 3 p. 469 compares a value
  masked with 02h to 1, which cannot succeed. Its comment and the
  SDM require bit 1 to be set. See [SDM-291](intel-sdm-issues.md#sdm-291).
* F3 0F 01 E8 selects SETSSBSY even on the SERIALIZE-capable
  Xeon. With CR4.CET clear the #UD precedes the CPL check.
  The enabled operation at CPL0 checks an aligned supervisor token
  at IA32_PL0_SSP, marks it busy and installs SSP. See
  [SDM-293](intel-sdm-issues.md#sdm-293).

SAVEPREVSSP and SETSSBSY leave flags unchanged. Enabled token
processing, shadow-stack page permissions and #CP are unimplemented.

## SENDUIPI

F3 0F C7 /6 with mod=11 names a 64-bit register in the r/m
field. A memory operand would select VMXON. [Group 9](../model/insn_baseline.sail)
rejects the register form before the RDRAND path. Both hosts
raised #UD with CR4.UINTR clear, including with 66h and with
REX.B selecting R15. Non-64-bit modes also raised #UD. The
enabled lookup through the user-interrupt target table, atomic
posting, notification and operand exceptions in SDM Vol. 3A
§9.8 are unimplemented. See [SDM-292](intel-sdm-issues.md#sdm-292).

## SERIALIZE and SFENCE

NP 0F 01 E8 requires CPUID.07H.00H:EDX[14]. The Xeon completed
it and the Threadripper raised #UD. Both rejected 66h and LOCK.
The [16-bit runner](../kvm/test-vm86.cpp) uses the guest bit for
this comparison. The model-only profile enables SERIALIZE.

NP 0F AE F8 through FF encode SFENCE. The [fence tests](review-load.md#lfence-mfence-and-fence-aliases)
cover all eight values, including in 16-bit code. The model
advertises SSE. APM Vol. 3 p. 338 additionally permits SFENCE with
AMD MMX extensions. SFENCE orders preceding against following
stores. SERIALIZE also waits for previous instructions to complete
before the next instruction fetch. Neither changes architectural
registers, flags or memory. The sequential model cannot test
microarchitectural ordering or visibility to another processor.

## SGDT and SIDT

0F 01 /0 and /1 store a two-byte limit, then a base. Each has
three keys. In 16-bit and compatibility code the base is always
four bytes. In 64-bit code it is always eight. Neither instruction
changes flags. After a 32-bit load of base A1325476h, both hosts
stored A1h in byte 5 even with a 16-bit operand size.
See [SDM-294](intel-sdm-issues.md#sdm-294).

The [two field accesses](../model/insn_baseline.sail) use the
effective address size independently. With 16-bit addressing at
SS:FFFEh the limit fits and the base starts at offset zero. At
SS:FFFBh the limit is stored and the base faults with #SS(0).
The [earlier descriptor review](review-descriptors.md#lgdt-and-lidt)
checked 32-bit wrap via FS. Tests also split the limit or base
at the last mapped page. The KVM harness initializes both GDTR
and IDTR so the partial stores expose the same starting values.

Sail previously let a CPL3 store proceed regardless of CR4.UMIP.
At CPL3 with UMIP set the first access must raise #GP(0), even
when the second would exceed the SS limit. Both hosts confirmed
this in protected 16-bit code and VM86. The privilege check now
covers both stores before any memory write. The CPUID profile
does not advertise UMIP. Tests set CR4 directly. CPL3 #AC and
VMX descriptor-table exits were outside this pass.

## Runs

The [32/64-bit system cases](../kvm/kvm-tests-system.cpp), SERIALIZE,
Fences and Fence aliases passed 276/276 comparisons on the
Threadripper 7980X and 280/280 on the Xeon Platinum 8562Y+.
These runs used the IDTR initialization fix. The
[16-bit cases](../kvm/test-vm86.cpp) without UMIP passed 112/112
per host. Before the privilege fix the 16 additional UMIP cases
failed on each CPU. With both fixes, each host passed all 128
comparisons and all five SMM system tests. The 32/64-bit totals
were unchanged. Both register fills are included for KVM.
