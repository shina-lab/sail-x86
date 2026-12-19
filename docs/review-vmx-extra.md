# VMX supplement

Reviewed the 13 entries from INVEPT through VMXON, covering 17
[indexed forms](instruction-forms.tsv). The primary reference is Intel
SDM 093 [Vol. 3C §§33.2–33.4](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=182).
The VMX table in [Vol. 2D, pp. B-112–113](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=300)
has two encoding discrepancies (SDM-764 and SDM-765). AMD APM 4.11
provides no VMX forms. Its SVM instructions have separate semantics.

## Instruction checks

The [decoder](../model/insn_baseline.sail) and [VMX handlers](../model/insn_vmx.sail)
now check illegal modes before privilege and VMX region accesses.
The VMfail operation in §33.2 selects CF when no VMCS is current.
With a current VMCS it selects ZF and writes the error from Table 33-1.
Previously several handlers unconditionally selected ZF.

| Instruction | Forms | SDM Vol. 3C | Scope and regression evidence |
| --- | ---: | --- | --- |
| INVEPT | 2 | pp. 33-3–5, §29.2.1.1 | Unsupported types skip the memory read. Both supported types read m128. Type 1 shares the EPTP checks with VM entry. Type 2 accepts an unused low half. |
| INVVPID | 2 | pp. 33-6–8 | The model advertises IA32_VMX_EPT_VPID_CAP[32] = 0. The disabled path raises #UD before descriptor access. |
| VMCALL | 1 | pp. 33-9–10 | Guest execution exits before the CPL check. Root execution without dual-monitor treatment uses VMfail(1). |
| VMCLEAR | 1 | pp. 33-11–12 | m64 physical pointer, alignment and address width, VMXON-region exclusion, current-VMCS invalidation and launch-state clearing. |
| VMFUNC | 1 | pp. 33-13–14 | The model advertises no VM functions. Checked #UD with and without VMX root operation. |
| VMLAUNCH | 1 | pp. 33-15–16 | Guest interception, MOV SS blocking before launch-state checks, invalid EPTP, successful entry and exit. |
| VMPTRLD | 1 | pp. 33-17–18 | An invalid physical address, a VMXON pointer or an unsupported revision fails without replacing the current VMCS. Bit 31 requires shadowing support, which the model lacks. |
| VMPTRST | 1 | pp. 33-19–20 | m64 store of the current pointer or all ones after clearing it. |
| VMREAD | 2 | pp. 33-21–23, §27.11.2 | Validate the entire field register before touching the destination. High access returns the upper dword, zero-extended in 64-bit mode. |
| VMRESUME | 1 | pp. 33-15–16 | Guest interception, MOV SS blocking, clear-state failure and successful resumption. |
| VMWRITE | 2 | pp. 33-24–25, §27.11.2 | Read the operand after checking the pointer and before checking field support. High access preserves the low half. Read-only fields produce error 13. |
| VMXOFF | 1 | pp. 33-26–27 | Leave root operation without clearing CR4.VMXE. Guest execution exits. |
| VMXON | 1 | pp. 33-28–29 | CR0.PE and CR4.VMXE precede CPL checks. CR0.NE and feature control still gate entry. Reject revision bit 31 and addresses above MAXPHYADDR. |

Tests use 16-bit and 32-bit protected-mode code segments to check
VMPTRST stores eight bytes, INVEPT consumes a 32-bit type, INVVPID
faults when unavailable and VMREAD and VMWRITE use 32-bit operands.
A full 32-bit write to a 64-bit field clears the upper half.
Only fields with width code 01 support high access. The operand
selection uses a bit mask and the existing [field table](../model/vmx_vmcs.sail).
The 66H and F2H SSE4a aliases retain priority when available.

## VMCS fields and capability checks

The second pass compared the field table with
[Vol. 3D Appendix B](https://cdrdv2-public.intel.com/929362/332831-093-sdm-vol-3d.pdf#page=215).
Comparing readers to writers alone had missed four shared encoding
mistakes. The VM-exit MSR-store, VM-exit MSR-load and VM-entry MSR-load
addresses occupy 2006H, 2008H and 200AH. The executive pointer occupies
200CH ([Table B-4](https://cdrdv2-public.intel.com/929362/332831-093-sdm-vol-3d.pdf#page=217)).
Guest-linear address belongs at 640AH. Encodings 6402H through 6408H
name the four I/O registers, which remain undefined for ordinary exits
([Table B-13](https://cdrdv2-public.intel.com/929362/332831-093-sdm-vol-3d.pdf#page=225)
and Vol. 3C §30.2.5).

The table now has 133 full encodings, 118 writable and 15 read-only.
All match Appendix B entries. A static comparison of the serialization
offsets found 130 stored members including launch state, no overlaps,
and matching load and store widths. Guest SMBASE, guest PDPTE0–3,
the XSS-exiting bitmap and the two PERF_GLOBAL_CTRL fields retain
writes across VMCLEAR and VMPTRLD. The compatibility fallback from
`9dc9fb59` used to discard writes and return zero for unavailable
fields. Unsupported fields now fail with error 12, including the
preemption timer. The highest supported field index is 22 (202CH),
which IA32_VMX_VMCS_ENUM reports in bits 9–1.

VM entry checks the pin and primary allowed-one masks, and the secondary
mask only when enabled. Secondary bit 5 requires a nonzero VPID, and
bit 7 requires EPT. The virtual-8086 fixture maps the guest code via
EPT and keeps both VM-exit MSR lists outside that mapping. The lists
use host physical addresses. Entry checks their alignment and final
byte when the count is nonzero (Vol. 3C §29.2.1). IA32_VMX_MISC
reports four CR3 targets. A matching active target suppresses a
CR3-load exit (§§27.6.7, 28.1.3).

Without VM functions and tertiary controls, reads of MSRs 491H and
492H raise #GP(0) ([Vol. 3D §A.11](https://cdrdv2-public.intel.com/929362/332831-093-sdm-vol-3d.pdf#page=213)
and [§A.3.4](https://cdrdv2-public.intel.com/929362/332831-093-sdm-vol-3d.pdf#page=208)).
XSAVES and XRSTORS in a guest require active secondary bit 20.
Disabling it raises #UD before the CR0.TS check. IA32_XSS has no
supported bits here, so the new XSS-exiting bitmap cannot request
a guest exit (§28.3).

The INVEPT type test guards an architecturally conditional memory
read. The EPTP and VM-entry tests guard translation invalidation and
changes of system state. High-half data selection uses no new
operand-dependent branch.

The [exit helper](../model/vmx.sail) decodes guest memory operands
before a VM exit without accessing their data. Tests check the complete
instruction length, displacement and defined register and addressing
bits for CPL 3 guests (Tables 30-9, 30-14 and 30-15). Undefined fields,
including displacement bits above the address size (§30.2.1), remain
undefined in Sail. INVPCID retains its separate privilege check.

## Returning to the host on VM exit

At `9529283c`, Linux 6.19.6 ran a guest with an empty IDT.
The first exit restored the host IDTR base but left its limit at
zero. A subsequent interrupt could no longer reach the host's
handler. The emulator reported fault 18. This happened with both
`-ips 4` and the paper's `noapic nolapic` command line.

[Vol. 3C §30.5.2](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=131)
specifies fixed limits for the host. The VMCS contains only the
bases. The [CPUID exit test](../system-emu/tests/test-vmx.cpp)
checks that the guest limits survive in the VMCS while the host
gets FFFFh for GDTR and IDTR and 67h for TR (`d96dbd2d`).

An exit from virtual-8086 mode also left the guest's FFFFh limit in
a usable host FS. A 64-bit host got CS.D/B = 1. The new
`vmexit_host_segments` test exercises both host widths and null
and non-null selectors. The [host-state loader](../model/vmx.sail)
now sets CS.L and CS.D/B from VM-exit control bit 9 and its inverse
(`91f12931`, see [SDM-858](intel-sdm-issues.md#sdm-858)).
As for other segment loads, `seg_present` tracks usability. A null
selector leaves the unspecified fields undefined, including the
limit. SS.DPL and SS.B still get their specified values. FS and GS
load their bases even with null selectors on a 64-bit host.

## Evidence and limits

In the first pass the baseline library passed 29 groups. Each of the
nine new groups exposed an error. After the fixes, all 38 groups in
[system_test_vmx](../system-emu/tests/test-vmx.cpp) passed on
the AMD Ryzen Threadripper 7980X (CTest `system_vmx`, 0.17 s) and
Intel Xeon Platinum 8562Y+ (`xeon3`, 0.24 s).

The second pass reproduced failures in all six added VMX groups with
the pre-change model. Both hosts then ran identical Release binaries.
The [basic suite](../system-emu/tests/test-basic.cpp) includes the
capability MSR tests.

| System model test | AMD 7980X | Intel 8562Y+ |
| --- | --- | --- |
| `system_vmx` | 45/45 in 0.19 s | 45/45 in 0.28 s |
| `system_basic` | 176/176 in 1.21 s | 176/176 in 1.91 s |

These tests ran inside the software model. No host entered VMX
operation for them. There is no new hardware or KVM differential result.
Removing the unknown-field fallback changes the behavior seen by
software that probes unsupported fields. The later
[Linux KVM run](review-runs.md#linux-compatibility) covers one
nested guest and its I/O, memory and halt checks.

Coverage is partial. INVVPID and VMFUNC have disabled-path coverage
only. INVEPT conservatively invalidates additional translations.
Figure 33-1 reserves the high half of the INVEPT descriptor. Operation
omits an explicit check (SDM-766). Tests supply zero there. The full
VM-entry and exit checks, the effects of all optional VMCS state
loads and saves, dual-monitor SMM, SEAM, SMX, processor tracing and
active VMCS migration remain outside this pass.
