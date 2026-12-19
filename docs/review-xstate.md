# Extended state and control register instructions

Reviewed the 14 forms on SDM 093 Vol. 2D pp. 6-36–37 and
6-49–71 against Vol. 1 chapter 13 and APM 4.11 Vol. 4 pp. 1763–64
and 1770–83. The APM index starts these entries on PDF pages
3831, 3838, 3840, 3842, 3844, 3846, 3848 and 3850. Each memory
instruction has a REX.W form selecting the 64-bit x87 pointer
layout. All eight instructions preserve flags.

## XGETBV and XSETBV

[The decoder](../model/insn_baseline.sail) checks XSAVE and
CR4.OSXSAVE. Both 0F 01 D0 and D1 require NP. With 66, F2 or
F3, both KVM hosts raised #UD before validating the XCR0 write.
A valid XSETBV still checks for a VM exit before the CPL test.
ECX selects the register and EDX:EAX carries the value. Only
XCR0 is writable. Clearing bit 0, setting unsupported bits,
enabling AVX without SSE, partial AVX-512 or AMX groups and
AVX-512 without AVX all give #GP(0). See
[SDM-745](intel-sdm-issues.md#sdm-745).

XGETBV with ECX = 0 reads the full XCR0. The conditional
undefined result for a narrower XCR in Vol. 2D p. 6-36 does
not apply here. Vol. 1 §13.3 specifies a 64-bit XCR0, the
reserved bits reset clear and writes setting them fault.
With ECX = 1, CPUID.0DH.01H:EAX[2] gates the XINUSE query.
The result also accounts for non-reset MXCSR when SSE is
enabled. See [SDM-740](intel-sdm-issues.md#sdm-740).

## XSAVE, XSAVEOPT, XSAVEC and XSAVES

The six memory operations check CR0.TS and 64-byte linear
alignment even when EDX:EAX is zero. XSAVES and XRSTORS also
require CPL 0. Both use IA32_XSS with XCR0 in the request
mask. This model advertises no supervisor components, so
IA32_XSS can only be zero. XFD covers TILEDATA. The review
covers the implemented component set and ordinary instruction
execution. Nested VMX interception and supervisor components
absent from the profiles were outside the hardware comparison.

[The model](../model/insn_xsave.sail) uses the CPUID offsets
for XSAVE and XSAVEOPT. They merge the requested XINUSE bits
into XSTATE_BV and preserve the rest of the header. XSAVEOPT
can omit initial components. For both instructions, requesting
SSE or AVX stores MXCSR and MXCSR_MASK. XSAVEC and XSAVES
write XCOMP_BV with bit 63 and all requested components set,
including the slots skipped by the initial-state optimization.
They replace XSTATE_BV and leave header bytes 63:16 untouched.
Non-reset MXCSR forces the requested SSE component into that
image. The optional modified-state optimization is omitted,
as permitted by Vol. 1 §13.6. See
[SDM-742](intel-sdm-issues.md#sdm-742),
[SDM-744](intel-sdm-issues.md#sdm-744) and
[SDM-746](intel-sdm-issues.md#sdm-746).

The x87 save path retains Sail undefined values for reserved
fields, including the unused bytes in ST slots and the upper
five bits of the opcode field. With no pending exception,
the pointer fields remain undefined except for the XSAVE
zeroing specified with RstrFpErrPtrs in APM Vol. 2 §11.5.10.
The area reserved for software at bytes 511:464 is untouched.

## XRSTOR and XRSTORS

A standard XRSTOR rejects nonzero header bytes 23:8 even for
a zero request. Both hosts accepted a nonzero byte 24 and
rejected a nonzero byte 23. The APM p. 1771 lists bytes 63:16
without a format qualifier. The observed boundary agrees
with SDM Vol. 1 §13.8.1. Compacted XRSTOR and XRSTORS check
the entire range 63:16. They reject an XSTATE_BV bit outside
the component layout, including bit 63. See
[SDM-741](intel-sdm-issues.md#sdm-741).

Requested components absent from XSTATE_BV are initialized.
The standard path loads MXCSR whenever SSE or AVX is requested.
The compacted path restores or initializes it with SSE. Both
validate its reserved bits before loading. XRSTORS requires
the compacted format. The component offset advances for each
slot in XCOMP_BV even if that slot is absent from XSTATE_BV.

## Mode boundaries and comparison

Outside 64-bit mode, the image still has the full layout.
Only vector registers 0–7 transfer or initialize. The other
registers and their image bytes remain unchanged. The
Threadripper 7980X included nonzero hidden vectors in XINUSE.
The Xeon Platinum 8562Y+ reported bit 7 clear even immediately
after a restore requesting Hi16_ZMM with XSTATE_BV[7] set.
See [SDM-743](intel-sdm-issues.md#sdm-743) and
[SDM-747](intel-sdm-issues.md#sdm-747).

The [KVM tests](../kvm/kvm-tests-xsave.cpp) check the
alignment, prefix, XCR0 and header boundaries with 44 cases
including the two background fills. Before the fixes 26
failed on each machine. All 18 new compatibility-mode cases
also failed before correcting the hidden vector handling.
The [16-bit tests](../kvm/test-vm86.cpp) use a writable data
segment in protected and virtual-8086 modes. A base of FE00h
places the header at offset zero. At FD80h the AVX component
crosses FFFFh halfway through the eight visible fields.
Both machines wrapped the effective offset before adding the
segment base. The test initializes the model with the host
MXCSR_MASK so it checks all four saved bytes on both CPUs.

With 32-bit addressing and a 64 KiB segment, both hosts raised
#GP before the first SSE update if the requested AVX region
crossed the limit. For a compacted image, an unrequested final
AVX slot did not fault. Requesting AVX with XSTATE_BV[2] clear
faulted on the Xeon and initialized AVX on the Threadripper.
Vol. 1 §13.13 allows an access during initialization. Both paths
check their expected vector and the resulting state.

With the harness from 1f7fd3ba and these tests, the XSAVE
template including generated variants passed 781 comparisons
on AMD and 775 on Intel. The CR0 template passed 3,143 and
3,157 respectively. The Xeon also passed 72 AMX XFD cases.
Separate development probes covered both sides of the header
boundary, reserved masks, hidden vector state, prefix variants
and segment limits. The regressions keep the small set of
cases that distinguish these behaviors.
