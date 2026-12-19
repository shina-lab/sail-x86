# WAIT, cache write-back and segment-base writes

Reviewed seven inventory forms against Intel SDM 093 Vol. 2D
pp. 6-1–7, AMD APM Vol. 3 revision 3.39 pp. 367 and 513–514
and Vol. 5 revision 3.16 p. 321. The combined AMD PDF pages are
1694, 1839–1840 and 4338.

## 6-1 WAIT/FWAIT

Both spellings encode 9B. After the LOCK check,
[dispatch](../model/insn_dispatch.sail) tests CR0.MP and TS
together for #NM, independently of EM. The
[pending check](../model/exceptions.sail) then delivers #MF for
FSW.ES with CR0.NE set. See SDM Vol. 3A Table 2-2 and pp. 7-51–52.
The error belongs to an earlier operation and WAIT is the delivery
point. No new arithmetic exception is generated. The manuals
leave x87 C0–C3 undefined. The tests retain the full comparison
without assigning a required value to those bits. The
[external hook](../emu-shared/x86-externals-common.cpp) returns
immediately. Legacy FERR#/IGNNE# delivery with NE clear and an
outstanding x87 error remains outside the model.

The [new sequences](../kvm/kvm-tests-system.cpp) enable NE and
execute 0/0 with invalid either masked or unmasked. They then
set all eight combinations of MP, EM and TS, saving and restoring
RFLAGS around each MOV CR0. Both hosts took #UD for LOCK, #NM
for MP and TS together, then #MF for an unmasked pending invalid
operation, in that order. The same masked and unmasked divides
at CPL 3 in [16-bit code](../kvm/test-vm86.cpp) exercised #MF
and LOCK priority. The [earlier CR0 tests](../kvm/kvm-tests-cr0.cpp)
also cover WAIT with no pending exception.

## 6-2 WBINVD and 6-4 WBNOINVD

[Opcode 0F 09](../model/insn_baseline.sail) checks CPL 0 and
the [VMX exit control](../model/vmx.sail). Both plain and F3
encodings completed at CPL 0, even with a pending x87 exception
and MP, EM and TS set. Both faulted with #GP(0) at CPL 3 in
protected 16-bit code and VM86. LOCK raised #UD at both CPLs.
No register or memory change is expected in these cases.

WBINVD writes back and invalidates cache lines. WBNOINVD writes
back without requesting invalidation. Native CPUID.80000008H:EBX[9]
was set on both hosts. The model leaves it clear. The APM
explicitly specifies fallback to WBINVD on processors lacking
WBNOINVD. The model therefore handles F3 0F 09 as WBINVD. The
KVM tests observe architectural state and faults only. They
cannot establish line residency, external cache signals, timing,
serialization or AMD's optional EFER.INTWB behavior.

SDM Vol. 3C pp. 28-1, 28-5 and 30-6 put privilege faults ahead
of the VM exit, use the same secondary control and exit reason
for both instructions and distinguish them by exit qualification
0 versus 1. Sail emits qualification 0. Advertising WBNOINVD
would require the F3-specific qualification and tests for a
nested guest. These runs did not exercise nested VMX.

## 6-6 WRFSBASE and WRGSBASE

The four register forms use F3 0F AE /2 and /3 with REX.W
selecting 64 bits. The [handler](../model/insn_baseline.sail)
checks 64-bit mode, CPUID.7.0:EBX[0] and CR4.FSGSBASE. A dword
write clears the upper half. A qword write checks the
[active canonical width](../model/mem.sail) before updating the
hidden base. The prior [FSGSBASE review](review-cpuid.md) covers
invalid memory operands, LOCK, feature gates and the mixed-width
round trips. See also [SDM-147](intel-sdm-issues.md#sdm-147).

The additional cases seed both bases with distinct nonzero high
halves, write from R15 or R15D and read both bases in full.
The KVM guests use four-level paging. Values immediately beyond
the two 48-bit canonical intervals raised #GP(0) on qword writes
and succeeded on dword writes. In contrast, both native Linux
hosts allowed a writable user mapping at 2^48. A separate CPL 3
probe ran the same sequences at the four 48-bit boundaries and
at both sides of the two 57-bit boundaries. Both machines gave
the expected readbacks or SIGSEGV in all 32 cases. Only qword
writes outside the 57-bit intervals failed.

The [five-level system test](../system-emu/tests/test-paging.cpp)
uses these 32 inputs at CPL 3 and explicitly checks #GP(0), both
segment bases and the unchanged source register, including on
faults. Both hosts passed the 25-test paging binary.

## Differential runs

On model 3a9d2486, Threadripper 7980X and Xeon Platinum 8562Y+
each passed all of the following.

* 192/192 in `Wait and writeback` using both fills. These comprise
  72 completions, 72 #UDs, 16 #NMs, 24 #MFs and 8 #GPs in 64-bit
  and compatibility mode combined.
* 56/56 in the existing `FSGSBASE` category.
* 48/48 in protected 16-bit code and VM86, including 32 new
  WAIT and write-back cases and 16 existing FSGSBASE rejections.
  Real mode was reviewed in the decoder only.

The new sequences in isolation generated 152 passing variants on
AMD and 122 on Intel. A separate run generating variants from
`kvm-tests-system.cpp` alone passed 3,477/3,477 on AMD and
3,290/3,291 on Intel. The single Intel difference also reproduces
on unmodified 3a9d2486 with `KVM_FILTERS='Variant prefixes'` and
`--template=kvm-tests-system.cpp` (996/997). In
`64 mov cr3 low bits readback [prefix F0h]`, LOCK XOR after MOV
CR3 takes #UD at RIP 10013h. RFLAGS.PF is set on the Xeon and
clear in Sail. MOV CR3 leaves arithmetic flags undefined on
Intel. The complete suite chooses an earlier representative for
this prefix variant, as verified from both unmodified KVM_LIST
outputs. The variant generator and comparison are unchanged.
