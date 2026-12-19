# STAC, STC, STD, STI and STMXCSR

The six [indexed forms](instruction-forms.tsv) have defined flags.
The five headings span Intel SDM revision 093, Vol. 2B, [pp. 4-671–676](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=679).
The [AMD APM 4.11](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf)
references below use printed pages.

| SDM | APM | Encoding | Effect |
| --- | --- | --- | --- |
| 4-671 | 3 p. 480 | NP 0F 01 CB | Set AC |
| 4-672 | 3 p. 352 | F9 | Set CF |
| 4-673 | 3 p. 353 | FD | Set DF |
| 4-674–675 | 3 pp. 481–482 | FB | Set IF or VIF when permitted |
| 4-676 | 4 pp. 779–780 | NP 0F AE /3 | Store MXCSR to m32 |
| 4-676 | 4 pp. 779–780 | VEX.LZ.0F.WIG AE /3 | Store MXCSR to m32 |

## Setting flags

[Dispatch](../model/insn_dispatch.sail) writes CF for STC and DF for
STD in every mode. Operand and address size do not change the effect.
Each preserves all other flags. LOCK gives #UD on all six forms.
The individual APM STC and STD entries list no exceptions. Both hosts
rejected LOCK, including in real and virtual-8086 modes.

[STAC and CLAC](../model/insn_baseline.sail) require
CPUID.7.0:EBX[20] and CPL 0. They give #UD in virtual-8086 mode.
CR4.SMAP does not gate the instructions. With SMAP advertised,
`0F 01 CB` sets AC even in real mode. The original decoder allowed
66, F2 and F3 on STAC and 66 on CLAC regardless of vendor. Both in
32-bit compatibility and in 64-bit mode, the Xeon raised #UD and the
Threadripper ignored those prefixes. The shared decoder now applies
the Intel NP rule to both opcodes. F2 and F3 on CA select the
[disabled FRED returns](review-enter.md) on Intel.

## Interrupt enable

The [CLI/STI helper](../model/vm86.sail) sets IF for STI in real mode
or when CPL ≤ IOPL. At insufficient IOPL, CPL 3 may set VIF instead
with VIP clear and CR4.PVI set, or CR4.VME set for virtual-8086 mode.
Otherwise STI raises #GP(0). Both machines followed Table 4-22 and
the operation on p. 4-675. The [description reverses VIP](intel-sdm-issues.md#sdm-327).
With VME active, VIF=VIP=1 can already [fault before decode](virtual-8086.md),
including at IOPL 3.

Only an IF transition from zero to one delays a maskable interrupt
through the next instruction. A second STI leaves the original delay
unchanged. [The instruction loop](../model/fetch_execute.sail) counts
down the delay, and [event delivery](../model/interrupts.sail) cancels
it. A fault or a single-step trap can intervene. [System tests](../system-emu/tests/test-exceptions.cpp)
exercise pending interrupts in real, 32-bit protected and 64-bit
modes, including STI followed by CLI, STI, SYSEXIT or UD2.

## MXCSR stores and their controls

[Group 15](../model/insn_baseline.sail) and the [VEX decoder](../model/insn_vex_dispatch.sail)
use the same four-byte store. The ModR/M must select memory.
REX.W and VEX.W leave the width unchanged. VEX.L must be zero and
encoded vvvv must be 1111b. Real and virtual-8086 modes reject
VEX. The store preserves RFLAGS and MXCSR, including unmasked sticky
flags. APM p. 779 marks the MXCSR fields as modifiable. Neither
host changed them. Reserved bits are clear in the source because
[architectural loads](../model/insn_xsave.sail) check MXCSR_MASK.

Legacy STMXCSR requires CR4.OSFXSR and rejects CR0.EM. VSTMXCSR
requires AVX and CR4.OSXSAVE. The Xeon also checks XCR0[2:1]=11b.
The Threadripper completed both VSTMXCSR and VLDMXCSR with XCR0=1
and 3, even with OSFXSR clear, despite APM Vol. 4 p. 780 listing
an XCR0 check. An unmapped address gave #PF with write intent for
the store and read intent for the load. Clearing OSXSAVE gave #UD.
Zen 4 checks EM for both VEX forms, while the Xeon ignores it.
CR0.TS gives #NM after the [enable checks](../model/exceptions.sail).
The original shared AVX check raised #UD before examining memory on
both vendors. The AMD exception now applies only to VEX.0F AE.

## Evidence and limits

Sources were reviewed at `f88b4ac`. The first comparisons used
the A7 model at `6a8f104` on AMD Ryzen Threadripper 7980X and Intel
Xeon Platinum 8562Y+. They exposed twelve unexpected STAC completions
in Sail on Intel and twelve premature VSTMXCSR faults in Sail on AMD.
Checking the paired operations also exposed the CLAC and VLDMXCSR
cases above. The [regressions](../kvm/kvm-tests-system.cpp) are in
the Set flags and Store MXCSR categories. A separate KVM probe
confirmed all 108 cases per host in 32-bit compatibility and 64-bit
modes. It checked six prefix/opcode pairs per mode and crossed
VLDMXCSR and VSTMXCSR with XCR0=1, 3 and 7, both OSXSAVE and OSFXSR
values and mapped and unmapped operands.

* The [16-bit runner](../kvm/test-vm86.cpp) passed 102 new comparisons
  per host in protected and virtual-8086 modes, covering IOPL 0–3,
  VIP, PVI versus VME, LOCK priority and the last dword of SS.
  A separate real-mode probe passed ten cases per host with matching
  SMAP support. Initially the probe had omitted SMAP from the model
  and observed #UD on STAC.
* All 786 [CR0 cases](../kvm/kvm-tests-cr0.cpp) passed per host.
  The [#UD suite](../kvm/kvm-tests-exception.cpp) passed 352 cases on
  AMD and 346 on Intel. All 28 system exception tests passed per host.
* A separate A7 model check stepped STI and CLI for all 14 legal
  mode/CPL pairs across five modes, four IOPL values, four PVI/VME
  combinations and eight IF/VIF/VIP inputs. All 3,584 results matched
  IF, VIF, VIP, #GP(0) and the one-instruction delay after including
  the pre-decode VME check in the reference.
* After both fixes, the regenerated A10 model at `f9a0035` passed
  all 92 Set flags and 294 Store MXCSR comparisons on each host.
  These include the original differences and the paired instructions.
  The register, flag and memory comparison rules are unchanged.

Hardware checks sample CPL 0 and 3. They do not cover all access
fault combinations, VMX intercepts, NMI or SMI timing. SMAP page
enforcement and alignment checking (#AC) are outside the model.
