# INVD, INVLPG and INVPCID

Checked all four [indexed forms](instruction-forms.tsv) in Intel SDM 093
[Vol. 2A pp. 3-483–489](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=601)
and AMD APM 4.11 Vol. 3. The AMD page numbers in parentheses are pages
in the combined PDF. These instructions preserve flags and have no
register or memory destination. Each requires CPL0 and rejects LOCK.

| SDM | APM | Encoding | Operand |
| --- | --- | --- | --- |
| 3-483 | 394 (1720) | 0F 08 | None |
| 3-485 | 395 (1721) | 0F 01 /7 | Address of the page to invalidate |
| 3-487 row 1 | 401–402 (1727) | 66 0F 38 82 /r | r32 type, m128 descriptor outside 64-bit mode |
| 3-487 row 2 | 401–402 (1727) | 66 0F 38 82 /r | r64 type, m128 descriptor in 64-bit mode |

## INVD

[INVD](../model/insn_baseline.sail) checks privilege and exits
unconditionally in VMX non-root operation. Both manuals specify
invalidation without writing dirty data back. APM p. 394 explicitly
excludes the TLB. The model has no data cache, dirty lines or bus
cycles. It preserves memory and the TLB. KVM intercepts the instruction,
so guest tests check completion and faults only. The profile excludes
PRM and SEAM protection and the post-BIOS restriction. See
[SDM-109](intel-sdm-issues.md#sdm-109) for the MSR name.

## INVLPG

The [0F 01 handler](../model/insn_baseline.sail) selects the memory
form with the raw /7 field. Mod = 11 does not supply an INVLPG operand.
Separate encodings there include SWAPGS and RDTSCP. The effective
address uses the usual [ModR/M decoder](../model/insn_modrm.sail)
including 67h, SIB and RIP-relative fixup. Segment base addition
wraps at 32 bits outside 64-bit mode.

The previous handler used a checked data address. It raised #GP for
a null DS in compatibility mode and #GP or #SS on noncanonical
addresses through RDI or RBP in 64-bit mode. Both KVM hosts completed
all three. INVLPG computes a linear address without reading memory.
Even an unusable segment can give an implementation-specific linear
address ([Vol. 3C p. 30-6](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=106)).
The corrected handler passes the address to the VM-exit check, then
leaves the TLB intact if the address is noncanonical for the active
paging mode.

## INVPCID

The [handler](../model/insn_dispatch.sail) now checks the same
[feature](../model/regs.sail) that CPUID.07H.00H:EBX[10] advertises.
The all-features profile enables it and v1–v4 clear it. KVM uses the
guest's feature. Undefined encodings including Mod = 11 give #UD
before the privilege check. The valid encoding at CPL3 gives #GP(0).

The mismatches fell into three groups.

* The type register is 32 bits outside 64-bit mode, independent of CS.D.
  In compatibility mode with RAX = 100000002h, both hosts perform
  type 2. The old model tested all 64 bits and raised #GP.
* A type above 3 raises #GP before a descriptor load. With type 4
  and the descriptor on an unmapped page the old handler raised #PF.
* The descriptor load uses normal segmentation, paging and address
  checks. Its 64-bit target uses the maximum linear-address width the
  CPU supports ([Vol. 3A §4.5.4](https://cdrdv2-public.intel.com/929359/253668-093-sdm-vol-3a.pdf#page=111)).
  Both test CPUs support 57 bits. With CR4.LA57 clear, type 0 accepts
  target 0000800000000000h. The same address used to load a descriptor
  instead gives #GP or #SS. The old target check used CR4.LA57 too.

Bits 63:12 must be zero for all types. A nonzero PCID in bits 11:0
requires CR4.PCIDE for types 0 and 1. This also holds in compatibility
mode ([SDM-110](intel-sdm-issues.md#sdm-110)). Only type 0 checks the
target address. The minimum invalidation sets are a single address
and PCID for type 0, one PCID for type 1, all mappings for type 2 and
all nonglobal mappings for type 3. Only type 2 requires global entries.
INVLPG also invalidates global entries for the selected page. Both
manuals allow additional invalidations. The [system emulator](../system-emu/x86-externals.cpp)
flushes its entire software TLB on valid requests. The user emulator
has no translation cache. Neither models the microarchitecture of
translation caches or the timing of serialization.

## VMX operation

[Vol. 3C §§28.1–28.3](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=43)
requires primary control bit 9 for INVLPG exits. INVPCID additionally
requires active secondary controls and secondary bit 12 to execute
at all. The previous INVPCID path ignored these controls. A disabled
instruction now gives #UD. If enabled, the same primary bit selects
a VM exit after decoding and checking privilege, before checking the
type or reading the descriptor. INVLPG reports the linear address.
For INVPCID, the [VMX helper](../model/vmx.sail) records the addressing
expression and displacement per [Table 30-9](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=118),
including next RIP for relative operands. See [SDM-111](intel-sdm-issues.md#sdm-111).
The [VMX tests](../system-emu/tests/test-vmx.cpp) cover INVD, INVLPG
and INVPCID intercepts, enabled execution, both disable conditions,
extended SIB registers, a negative displacement, RIP-relative and
16-bit BP+DI addressing. These are model tests without a nested VMX
hardware comparison.

## Evidence and limits

* On the Ryzen Threadripper 7980X and Xeon Platinum 8562Y+, each
  initial [KVM run](../kvm/kvm-tests-system.cpp) exposed 16 mismatches
  in 158 comparisons including both fills. Six came from INVLPG.
  INVPCID accounted for two with high bits of RAX, four for invalid
  type priority and four for CPU canonicality. After the fixes and
  eight extra PCIDE comparisons both hosts passed all 166. The cases
  include misaligned and page-crossing descriptor reads, reserved
  descriptor bits and both canonical and noncanonical targets.
* A separate real-mode KVM probe used `66 0F 38 82 06 00 0A` with a
  zero descriptor at 0A00h. Both hosts accepted EAX values 0–3 and
  delivered #GP for 4 and 65536. Both gave #GP in VM86 for the valid
  encoding. These observations differ from the #UD entries on APM
  p. 402. The [16-bit runner](../kvm/test-vm86.cpp) checks the VM86
  and protected-mode faults. Each host passed 20 comparisons.
  The [system tests](../system-emu/tests/test-basic.cpp)
  reproduce the real-mode type check and inspect CPUID, LA57 support,
  PCIDE, the feature gate and TLB state.
* Sail SMT with Z3 returned unsat on all three properties in
  [prop_invpcid](../proofs/prop_invpcid.sail) and
  [prop_invpcid_branchless](../proofs/prop_invpcid_branchless.sail).
  These check the descriptor predicate for valid types and a
  canonicality equivalence for both widths. They do not verify the
  choice of width, fault order, decoder, VMX exits or TLB effects.

The tests do not exhaust every prefix, descriptor, address form or
feature profile. KVM comparisons reflect the virtual CPUs and cannot
establish behavior of dirty physical caches or every implementation.
