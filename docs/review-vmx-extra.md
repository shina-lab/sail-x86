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

A static check paired all 121 explicitly modeled VMCS field encodings.
The 110 writable cases use the same member as their readers. The other
11, including guest physical address, reject writes. The compatibility
fallback from `9dc9fb59` still accepts unmodeled control and state
fields with structurally valid encodings, returning zero on reads and
discarding writes. Restricting it to these cases allows errors 12 and
13 to reach callers without removing the workaround for Linux KVM.
This fallback can still accept nonexistent fields.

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

## Evidence and limits

With the baseline library the 29 existing groups passed and each of
the nine new groups exposed an error. Rebuilt
[system_test_vmx](../system-emu/tests/test-vmx.cpp) in Release mode
and ran the same executable on both hosts. All 38 groups passed on
the AMD Ryzen Threadripper 7980X (CTest `system_vmx`, 0.17 s) and
Intel Xeon Platinum 8562Y+ (`xeon3`, 0.24 s). These are software
model tests. No host entered VMX operation for them. There is no
new hardware or KVM differential result.

Coverage is partial. INVVPID and VMFUNC have disabled-path coverage
only. INVEPT conservatively invalidates additional translations.
Figure 33-1 reserves the high half of the INVEPT descriptor. Operation
omits an explicit check (SDM-766). Tests supply zero there. The full
VM-entry and exit checks, unimplemented VMCS fields, dual-monitor SMM,
SEAM, SMX, processor tracing, active VMCS migration and nested
hypervisor workloads remain outside this pass.
