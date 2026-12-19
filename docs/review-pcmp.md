# Packed integer and string comparisons

The eight headings cover 66 [indexed forms](instruction-forms.tsv).
SDM references use revision 093, Vol. 2B. APM references give PDF
pages in revision 4.11, Vol. 4 for vector instructions and Vol. 5
for MMX. Lists of pages follow the mnemonic order in each row.

| SDM | Instructions | APM vector | APM MMX | Forms | Opcode |
| --- | --- | --- | --- | ---: | --- |
| 4-245 | PCMPEQB/W/D | 2507, 2516, 2510 | 4091, 4095, 4093 | 21 | 0F 74/75/76 |
| 4-251 | PCMPEQQ | 2513 | | 6 | 0F 38 29 |
| 4-254 | PCMPESTRI | 2519 | | 4 | 0F 3A 61 ib |
| 4-256 | PCMPESTRM | 2522 | | 4 | 0F 3A 60 ib |
| 4-258 | PCMPGTB/W/D | 2525, 2534, 2528 | 4097, 4101, 4099 | 21 | 0F 64/65/66 |
| 4-264 | PCMPGTQ | 2531 | | 6 | 0F 38 37 |
| 4-267 | PCMPISTRI | 2537 | | 2 | 0F 3A 63 ib |
| 4-269 | PCMPISTRM | 2540 | | 2 | 0F 3A 62 ib |

## Packed comparisons

Each width has a legacy 66h XMM form, VEX.128 and .256, and
EVEX.128, .256 and .512. Byte, word and dword also have an
unprefixed [MMX form](../model/insn_mmx.sail) with mm/m64.
It reads the old physical MM register and writes the result with
the high 16 bits set. Normal completion sets TOP to zero and all
tags valid. The 66h forms require SSE2 for B/W/D, SSE4.1 for EQQ
and SSE4.2 for GTQ. Their second operand is xmm/m128. The first
operand supplies the left side of the comparison and receives the
result, preserving the bits above XMM. A misaligned legacy vector
load gives #GP with the default MXCSR.

The VEX forms use AVX at 128 bits and AVX2 at 256. W is ignored.
The left source is in vvvv, the right in r/m, and the destination
in ModR/M.reg. Bits above VL are cleared. These and EVEX allow
unaligned vector memory. The [element operation](../model/insn_simd.sail)
returns all ones on equality or strict signed greater-than,
respectively, and zero otherwise. This also resolves the references
to bytes and PCMPEQQ in the APM PCMPGTQ entry on PDF 2531–2532.
The signed qword rule agrees with SDM p. 4-264 and both CPUs.

[EVEX forms](../model/insn_evex_forms.sail) require AVX512BW for
B/W and AVX512F for D/Q, plus VL below 512 bits. W is ignored for
B/W, zero for D and one for Q. The [mask operation](../model/insn_evex_int.sail)
writes one bit per comparison to the selected k register, including
k0. With aaa=0 all comparisons count. Otherwise only enabled lanes
contribute. Disabled bits and bits above VL divided by element size
are cleared, even if the destination is the writemask register.
No vector register changes, despite references to clearing upper
vector bits in APM PDF 2507 and 2513. EVEX.z gives #UD. Memory
accesses use the enabled elements and permit scalar broadcasts only
for D/Q. The Xeon rejected register EVEX.b on every width. The
Ryzen ignored it for D/Q and rejected it for B/W. The existing
vendor check reproduces this split.

Packed comparisons preserve RFLAGS and MXCSR. See
[SDM-189](intel-sdm-issues.md#sdm-189) for the 16 dword lanes at
VL=512, [SDM-190](intel-sdm-issues.md#sdm-190) for the intrinsic label
and [SDM-191](intel-sdm-issues.md#sdm-191) for broadcast sizing.

## String comparisons

The four legacy SSE4.2 and VEX.128 AVX instructions use 66h,
ModR/M.reg as the first XMM source, xmm/m128 as the second and a
trailing imm8. The [legacy](../model/insn_sse_int.sail) and
[VEX](../model/insn_vex_imm.sail) handlers share `pcmpxstrx_core`.
These loads allow unaligned addresses and read all 16 bytes even
for empty strings. LOCK, VEX.L=1 and encoded VEX.vvvv other than
1111b give #UD.

For PCMPESTRI/M, the two additional 64-bit forms per instruction
use REX.W or VEX.W to select RAX and RDX in 64-bit code. All
other cases use EAX and EDX, including 16-bit code. The model takes
the magnitude of each signed length, then clamps it to 16 bytes or
8 words. The unsigned clamp also handles the most negative input.
Zeros within the valid region count as characters. The
[earlier finding](intel-sdm-issues.md#reviewed-and-set-aside) was
a truncation bug fixed in `f6fe33d`. The operand size tables already
describe the wider registers. The remaining issues concern the
[bit selecting the length limit](intel-sdm-issues.md#sdm-187) and
[register names in the flag definitions](intel-sdm-issues.md#sdm-188).
For PCMPISTRI/M, W is ignored and each input ends at its first zero
element, excluding that terminator, or at vector capacity.

SDM §4.1 and APM Vol. 4 §1.5 define the controls. Bit 0 chooses
bytes or words, bit 1 unsigned or signed. Bits 3–2 select one of
four ways to combine the comparisons, in order.

* Equal any requires a valid matching pair.
* Ranges uses complete pairs of inclusive bounds in the first source.
  Signedness matters here. A lone last bound is ignored.
* Equal each treats two invalid elements as equal and a single
  invalid element as unequal.
* Equal ordered tests each starting position in the second source.
  A valid first-source element fails against an invalid second-source
  element, but the loop ends at the physical vector boundary. APM
  pp. 17–18 would stop the search earlier for a short pattern. With
  a two-element pattern and just its first element at the end of
  a full second input, both CPUs returned 8000h for bytes and 80h
  for words, as in SDM Table 4-3.

Bit 4 enables inversion and bit 5 restricts that inversion to valid
elements of the second input. CF reports any set bit after inversion,
OF copies bit 0, SF and ZF report a short first and second input
respectively, and AF and PF clear. MXCSR and the other flags survive.

For index outputs, bit 6 selects the lowest or highest set bit.
ECX receives the index, or 16 or 8 for an empty mask. For mask
outputs it selects a zero-extended bit mask or a full XMM0 of
[expanded elements](intel-sdm-issues.md#sdm-186). Only VEX clears
bits above XMM0. APM §1.5.5 mentions clearing YMM0[127:64] on VEX.
Two empty inputs with imm8=48h gave 128 low ones and 128 high zeros
in YMM0 on both hosts. No arithmetic flag is undefined here.

## Tests and limits

The [32- and 64-bit cases](../kvm/kvm-tests-sse.cpp) ran on the
Ryzen Threadripper 7980X and Xeon Platinum 8562Y+. Both passed
1,200 `Packed comparisons` and 2,504 `String comparisons` cases
and all 342 existing `SSE4.2 str` cases, including the earlier
length regressions. The new cases cover register and memory forms,
signed limits, aliasing of k operands, masked loads across a page
boundary, broadcast widths and faults. All 128 settings of bits
6–0 run on each string opcode in both encodings in 64-bit mode.
Separate cases check lengths, ordered matches and unaligned or
faulting operands in both code sizes.

Running the entire SSE template, including generated variants, in
16 slices gave 31,295 passes on AMD and 31,153 on Intel. Each
included 20,276 cases named for these packed and string comparisons.
A separate combined run of the SSE, MMX and AVX comparison templates
reproduced the [known EMMS discrepancy](review-minmax.md#separate-discrepancy-in-the-mmx-template).
The Xeon passed 47,258 of 47,259 cases and raised #MF where Sail
completed the EMMS variant. The AMD run stopped making progress
at that same case and was terminated without a pass total.

All 248 [16-bit cases](../kvm/test-vm86.cpp) passed in the model
alone and against KVM on both hosts. They use `[DI]` in protected
and virtual-8086 mode, including #UD for VEX and EVEX in VM86.
The counts include both register fills. These checks cover the
enabled CPU profiles and selected invalid encodings. They do not
enumerate every operand, CPUID configuration or priority between
simultaneous faults. No Sail changes were needed.
