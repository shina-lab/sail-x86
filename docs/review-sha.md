# SHA instruction review

The seven [indexed forms](instruction-forms.tsv) use legacy NP encodings
in 16-, 32- and 64-bit code. Page numbers refer to Intel SDM 093 Vol. 2B
and to PDF pages of AMD APM 4.11 Vol. 4 (printed pp. 746–759).

| SDM | APM | Instruction | Opcode | Operand check |
| --- | ---: | --- | --- | --- |
| 4-631 | 2816 | SHA1MSG1 | 0F 38 C9 /r | The upper two dwords of operand 2 contribute to the lower half of the result. |
| 4-632 | 2818 | SHA1MSG2 | 0F 38 CA /r | The low result dword uses the new high dword. |
| 4-633 | 2814 | SHA1NEXTE | 0F 38 C8 /r | Only the high dword receives the addition. The lower 96 bits come from operand 2. |
| 4-634 | 2820 | SHA1RNDS4 | 0F 3A CC /r ib | Bits 1:0 of imm8 select one function and constant for all four rounds. Operand 2 already includes E in its high dword. |
| 4-636 | 2822 | SHA256MSG1 | 0F 38 CC /r | Only the low dword of operand 2 contributes to the result. |
| 4-637 | 2824 | SHA256MSG2 | 0F 38 CD /r | The high half uses the newly computed low half. |
| 4-638 | 2826 | SHA256RNDS2 | 0F 38 CB /r | The two implicit dwords come from the original XMM0, low dword first, even when it is the destination. |

[Dispatch](../model/insn_dispatch.sail) reads the old ModR/M.reg
and XMM or m128 source before writing bits 127:0 of the destination.
The upper vector bits, RFLAGS and MXCSR are preserved. I checked the
[operations](../model/crypto.sail) against the per-instruction pseudocode
and SDM §4.2, including dword ordering, 32-bit arithmetic and the immediate
selector. The SHA1RNDS4 comment now distinguishes the input sum from
the constant supplied by the instruction. See
[SDM-309](intel-sdm-issues.md#sdm-309) and
[SDM-310](intel-sdm-issues.md#sdm-310).

On APM PDF p. 2820 the selector is i, but the first line of the operation
uses f0 and K0 and the loop uses fj. All 256 immediates agreed with the
SDM on both hosts. Two APM low-dword expressions have malformed ranges.
SHA256MSG1 on p. 2822 uses SRC1[63:62] where the SDM uses bits 63:32.
SHA256MSG2 on p. 2824 uses SRC2[95:624] where both its own Temp0 line
and the SDM use bits 95:64. The model follows the SDM in each case.

## Memory and exceptions

The [legacy SIMD checks](../model/insn_dispatch.sail) require
CPUID.7.0:EBX[29] and CR4.OSFXSR. LOCK, 66, F2, F3 and CR0.EM cause
#UD. CR0.TS causes #NM. These faults precede an operand page fault.
The APM exception rows marked A apply only to AVX or AVX2. None of
these seven encodings has a VEX prefix.

SDM Vol. 2A Table 2-21 requires 16-byte alignment for these Type 4
instructions. The APM instruction tables list segment and address
faults under #GP and omit an alignment condition there. The old path
used the general [SSE alignment check](../model/insn_modrm.sail) on
both profiles. This raised #GP on AMD with MXCSR.MM clear. The new
reader selects the unaligned m128 path on the AMD profile. The only
new branch depends on the CPU profile.

A native user-mode probe with MXCSR = 1F80h and a protected second
page gave the following results for every opcode. The KVM cases use
an unmapped second page. The CPU names are Ryzen Threadripper 7980X
and Xeon Platinum 8562Y+.

| m128 source | Ryzen | Xeon |
| --- | --- | --- |
| Aligned or ending at the page boundary | Completed | Completed |
| Offset 1 within the page | Completed | #GP |
| Last byte on the second page | #PF | #GP |
| Aligned on the second page | #PF | #PF |

As controls, legacy PXOR, PCLMULQDQ, AESDEC and GF2P8MULB all raised
#GP for both misaligned addresses on both CPUs. The change is confined
to the seven SHA instructions. CPL3 alignment checking with #AC is
[outside the model](x86-64-completeness-checklist.md). The measurements
cover the two named CPUs.

## Regression evidence

The first [KVM run](../kvm/kvm-tests-misc.cpp) against A7
(`6a8f104`) showed 28 AMD mismatches on unaligned accesses. On Intel
the EM and TS cases with the ones fill also differed 14 times in
RFLAGS alone. Both sides took the expected exception. The setup MOV
to CR0 leaves six arithmetic flags undefined (SDM p. 4-33). The test
now executes CMP after MOV to establish defined flags and compares
the full result without any change to the masks.

With the page-crossing cases added, A7 passed 1,382 of 1,438
`SHA operands` cases on AMD and all 1,410 on Intel. The 56 AMD
differences were 28 completed reads and 28 page faults where the
model raised #GP. The 28 extra AMD cases with MXCSR.MM set all
passed. Both hosts passed all 22 existing `SHA` cases. The new
32- and 64-bit tests also cover register aliasing, REX extension in
64-bit mode, the implicit XMM0 input, every SHA1RNDS4 immediate and
invalid prefixes. Both fills are included.

The [VM86 and protected 16-bit tests](../kvm/test-vm86.cpp) passed
84/84 on each host and in the model-only run against A7. They use a
register source and m128 starting at FFF0h or FFF1h. The latter exceeds
the segment limit by one byte and is also unaligned. The
[system test](../system-emu/tests/test-basic.cpp) passed on both hosts
with the same A7 libraries. It checks the CPUID bit and execution of
each opcode with the feature enabled and disabled, including #UD
when disabled.

An independent run of the same 84 cases with CR4.OSXSAVE clear,
CR4.OSFXSR set and XCR0 = 3 passed on both hosts and in the A7
model-only check. This confirms that the AVX-specific conditions
in the APM tables do not apply to these legacy instructions.

## Verification after the alignment fix

The updated Sail sources passed `sail --just-check --all-modules`.
With the regenerated A10 model, harness and matching system headers
(`f9a0035`), both hosts passed all focused checks.

| Test | Ryzen | Xeon |
| --- | ---: | ---: |
| SHA operands | 1,438/1,438 | 1,410/1,410 |
| SHA | 22/22 | 22/22 |
| VM86 and protected 16-bit SHA | 84/84 | 84/84 |
| packed_integer_extensions | Passed | Passed |

The A10 model-only run also passed all 84 segment and register cases.
The 56 AMD cases that previously differed now match KVM, including
the fault vector when the final byte lies on the unmapped page.
