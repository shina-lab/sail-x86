# FP16 square root, subtraction and comparison, VTEST and VZERO

Checked 15 [indexed forms](instruction-forms.tsv) against Intel
SDM 093 Vol. 2C and AMD APM 4.11 Vol. 4. These are printed pages.

| SDM | Family | Rows | APM | Encoding |
|---|---|---:|---|---|
| 5-765–766 | VSQRTPH | 3 | 1747–1748 | EVEX.NP.MAP5.W0 51 |
| 5-767 | VSQRTSH | 1 | 1749–1750 | EVEX.F3.MAP5.W0 51 |
| 5-768–769 | VSUBPH | 3 | 1751–1752 | EVEX.NP.MAP5.W0 5C |
| 5-770 | VSUBSH | 1 | 1753–1754 | EVEX.F3.MAP5.W0 5C |
| 5-771–773 | VTESTPD/PS | 4 | 1755–1758 | VEX.66.0F38.W0 0F/0E |
| 5-774 | VUCOMISH | 1 | 1759–1760 | EVEX.NP.MAP5.W0 2E |
| 5-775 | VZEROALL | 1 | 1761 | VEX.256.0F.WIG 77 |
| 5-776 | VZEROUPPER | 1 | 1762 | VEX.128.0F.WIG 77 |

## Half-precision arithmetic

The [MAP5 decoder](../model/insn_evex_fp16.sail) requires AVX512_FP16
and, for short packed forms, AVX512VL. VSQRTPH reserves vvvv.
VSQRTSH takes the root of the low word from r/m. VSUB subtracts
r/m from the vvvvv operand. Both scalar forms copy bits 127:16
from vvvvv and use only k[0] to merge or zero the low word. All
four clear bits above the destination width and preserve RFLAGS.

The [binary16 helpers](../emu-shared/x86-externals-common.cpp)
compute the root with integer arithmetic and a sticky remainder.
Subtraction uses an exact multiply by one and signed addition with
a single final rounding. FP16 inputs ignore DAZ and outputs ignore
FTZ. Register b=1 selects embedded rounding with suppressed
exceptions on ZMM or SH. With b=0 the scalar forms accept L'L=0,
1 or 2 and reject 3. The E2 packed memory forms support a single
m16 broadcast or individually selected words. The scalar E3
forms read one word when active. Compressed displacement scales
by two for scalar and broadcast, otherwise by VL in bytes.
See [SDM-692](intel-sdm-issues.md#sdm-692),
[SDM-693](intel-sdm-issues.md#sdm-693) and
[SDM-694](intel-sdm-issues.md#sdm-694).

On APM p. 1749 the example says VSQRTSS and mem64. Page 1753
describes a 32-bit VSUBSH source and copying bits 127:32. The
opcode rows, SDM and Xeon agree on m16 and copying bits 127:16.

## VTEST

[VTESTPS and VTESTPD](../model/insn_vex_arith.sail) examine bit
31 or 63 of each dword or qword across 128 or 256 bits. ZF is set
if the two sign masks are disjoint. CF is set if every set sign
bit in the second operand is also set in the first. OF, AF, PF
and SF clear. Both registers and MXCSR remain unchanged. Despite
the YMM paragraphs on APM pp. 1755 and 1757, bits 511:256 also
remain unchanged on both hosts. Memory is a full unaligned read
under type 4. VEX.vvvv is reserved. W1 raises #UD.

[The sign-bit tests](../kvm/kvm-tests-avx-vex.cpp) check every
sign position and its successor with common and distinct bits,
including positions 159, 160, 223 and 224. See
[SDM-695](intel-sdm-issues.md#sdm-695),
[SDM-696](intel-sdm-issues.md#sdm-696) and
[SDM-697](intel-sdm-issues.md#sdm-697).

## VUCOMISH

The [comparison helper](../model/insn_sse_fp.sail) reads two low
words and reports exceptions before writing flags. The E3NF form
reserves vvvv, rejects masks and permits SAE only with a register.
Quiet NaNs give unordered without invalid. Signaling NaNs raise
invalid unless suppressed. An unmasked exception leaves EFLAGS
unchanged. On completion ZF/PF/CF are 111 for unordered, 000 for
greater, 001 for less and 100 for equal. OF/AF/SF clear. APM
p. 1759 describes 32-bit sources and mentions UCOMISD. The Xeon
reads two bytes and leaves both vector operands intact
([SDM-698](intel-sdm-issues.md#sdm-698)).

## VZEROALL and VZEROUPPER

Both AVX instructions reserve VEX.vvvv, ignore W and have no
ModR/M byte. They preserve MXCSR and flags. VZEROALL clears
each affected register in full. VZEROUPPER clears bits 511:128,
preserving the low 128 bits. Both leave ZMM16–31 unchanged.

The [Sail loops](../model/insn_vex_int.sail) previously ran over
registers 0–15 in every mode. With distinct sentinels in all 32
registers, both hosts preserved ZMM8–15 in 32-bit compatibility
mode for the two-byte VEX form and for W0 and W1 in the three-byte
form. Each host disagreed with A13 in 12 of 40 tests. The fix
uses [legacy_xmm_count](../model/insn_xsave.sail), already used by
legacy XMM state transfers. Only 64-bit code reaches register 15.
The extended XSAVE components have their own state layout and
were left unchanged. The new loop bound depends only on CPU mode.

## Verification

A13 used 3a9d2486. The [FP16 tests](../kvm/kvm-tests-avx-fp16.cpp),
[VEX tests](../kvm/kvm-tests-avx-vex.cpp) and
[16-bit tests](../kvm/test-vm86.cpp) decode to all 34 alternatives
in each of 16-bit protected, 32-bit compatibility and 64-bit code
with iced-x86 1.21.0. These include 13 register, 13 ordinary memory,
six broadcast and two operandless instructions.

| Category | Threadripper 7980X | Xeon Platinum 8562Y+ |
|---|---:|---:|
| FP16 sqrt sub compare | 1,786 #UD checks passed | 1,786 passed |
| VTEST signs | 384 passed | 384 passed |
| VZERO modes before fix | 28 passed, 12 failed | 28 passed, 12 failed |
| Protected 16-bit and VM86 | 188 passed | 188 passed |

The AMD host lacks FP16. Its normal 32/64-bit harness skips that
category. A private harness retained the cases with #UD required
on both sides. The 16-bit tests check segment limits and VM86 #UD.
Their model-only run with FP16 enabled also passed 188 cases.
The 16-bit harness observes the low eight vector registers, so the
32-bit compatibility tests establish preservation of ZMM8–15.

A native Xeon sweep compared the arithmetic helpers against VSQRTSH
for every binary16 input, each rounding mode and all combinations of
DAZ and FTZ. A second sweep compared VSUBSH using the same minuends
with random and boundary subtrahends. Results and all six exception
flags agreed in 1,048,576 cases per operation with exceptions masked.

Sail type-checking passed. Changing just the two VZERO loop bounds
in a private copy of the generated A13 C++ produced 40 matches on
each CPU. Regenerated Sail results belong to the integration run.
Real mode, AMD FP16 execution, CPL3 alignment checks and AVX10.1
hardware remain untested.
