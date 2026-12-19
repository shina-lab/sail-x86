# Signed integer and floating-point conversions

Reviewed the 90 [indexed forms](instruction-forms.tsv) under these 16
headings. Pages refer to Intel SDM 093 Vol. 2A and AMD APM 4.11 Vol. 4
(printed pages). The opcode column omits the common 0F map and ModR/M
byte. W gives the EVEX bit. The last column lists possible MXCSR status
bits from active elements with exception reporting enabled.

| SDM | APM | Family | Prefix, opcode | W | Source → result | MXCSR |
|---|---|---|---|---|---|---|
| 3-208 | 103 | CVTDQ2PD | F3 E6 | 0 | half → full | none |
| 3-211 | 106 | CVTDQ2PS | NP 5B | 0 | full → full | PE |
| 3-214 | 109 | CVTPD2DQ | F2 E6 | 1 | full → half | IE PE |
| 3-219 | 112 | CVTPD2PS | 66 5A | 1 | full → half | IE DE OE UE PE |
| 3-225 | 115 | CVTPS2DQ | 66 5B | 0 | full → full | IE PE |
| 3-228 | 118 | CVTPS2PD | NP 5A | 0 | half → full | IE DE |
| 3-232 | 121 | CVTSD2SI | F2 2D | 0/1 | f64 → i32/i64 | IE PE |
| 3-234 | 124 | CVTSD2SS | F2 5A | 1 | f64 → f32 | IE DE OE UE PE |
| 3-236 | 127 | CVTSI2SD | F2 2A | 0/1 | i32/i64 → f64 | PE for i64 |
| 3-238 | 131 | CVTSI2SS | F3 2A | 0/1 | i32/i64 → f32 | PE |
| 3-240 | 134 | CVTSS2SD | F3 5A | 0 | f32 → f64 | IE DE |
| 3-242 | 137 | CVTSS2SI | F3 2D | 0/1 | f32 → i32/i64 | IE PE |
| 3-244 | 140 | CVTTPD2DQ | 66 E6 | 1 | full → half | IE PE |
| 3-249 | 143 | CVTTPS2DQ | F3 5B | 0 | full → full | IE PE |
| 3-253 | 146 | CVTTSD2SI | F2 2C | 0/1 | f64 → i32/i64 | IE PE |
| 3-255 | 149 | CVTTSS2SI | F3 2C | 0/1 | f32 → i32/i64 | IE PE |

## Encodings and writeback

* The eight packed families have six rows each. Full means VL bits,
  with legacy SSE2 at 128, VEX at 128 or 256 (WIG), and EVEX at 128,
  256 or 512. Half means VL/2. Each EVEX memory form also accepts a
  broadcast of one input element. The mask has VL/64 significant bits
  for changes of width, VL/32 otherwise. Narrowing clears bits above
  the half-width result even with merging. Legacy writes stop at bit
  127, including zeroing bits 127:64 on narrowing. VEX and EVEX clear
  all bits above the result.
* The six families with a GPR have a 32-bit and a 64-bit row for each
  encoding. The 64-bit integer needs 64-bit mode and REX.W, VEX.W or
  EVEX.W. VEX.W1 and EVEX.W1 act like W0 in the other tested modes.
  Integer results in a 32-bit register clear the upper half in 64-bit
  mode. There is no 16-bit integer form. SS always reads four bytes
  and SD eight when converting to an integer.
* Scalar SS ↔ SD has one legacy, one VEX.WIG and one EVEX row in each
  direction. For all scalar XMM results, legacy preserves bits above
  the low result. VEX and EVEX copy the rest of the XMM from the first
  source and clear above bit 127. Only SS ↔ SD admits a writemask here.
  Bit zero selects the low result or the merge/zero alternative. The
  copy of the upper XMM portion occurs even if bit zero is clear.

[Legacy SSE](../model/insn_sse_fp.sail), [VEX](../model/insn_vex_fp.sail)
and [VEX E6](../model/insn_vex_int.sail) select operand size before the
load. F3 5B is packed despite F3 also selecting scalar single on 5A.
[EVEX](../model/insn_evex_fp.sail) uses `evex_convert` for packed
operations. `CvtWiden` uses a Half tuple and `CvtSame` and `CvtNarrow`
use Full. Memory broadcast uses the element size for disp8 scaling.
The [mask helpers](../model/insn_evex.sail) gate memory accesses and
exclude inactive lanes from FP exceptions. RFLAGS are preserved.
No result bits in these forms require an undefined-value allowance.

## Conversion and exceptions

[The arithmetic helpers](../emu-shared/x86-externals-common.cpp)
round the magnitude before checking the signed range. CVTT truncates
toward zero. Otherwise MXCSR.RC applies unless overridden by embedded
rounding. NaNs, infinities and out-of-range results raise IE and give
the signed minimum when masked. A valid inexact integer conversion
raises PE. DAZ can make a subnormal input zero. The integer-to-float
path handles carries into the exponent. Single ↔ double uses host SSE
with the modeled MXCSR controls, including FTZ when narrowing.

With a register source EVEX.b implies SAE on scalar and packed forms,
and 512-bit VL on packed forms. L'L supplies RC where rounding applies.
Truncation and exact widening are independent of RC. A memory broadcast
still reports exceptions. `report_simd_exceptions` combines active
lanes with sticky MXCSR status before writeback. An unmasked exception
gives #XM (#UD if CR4.OSXMMEXCPT is clear), preserving the destination.

The SDM gives VEX/EVEX exception classes 2/E2 for packed operations
except DQ→PD (5/E5) and PS→PD (3/E2). Scalar SS ↔ SD uses 3/E3.
GPR forms use 3/E3NF except SI32→SD (5/E10NF). Checked the
[legacy dispatch](../model/insn_dispatch.sail),
[VEX table](../model/insn_vex_dispatch.sail) and
[EVEX forms](../model/insn_evex_forms.sail). The packed and GPR-result
forms reserve vvvv. The scalar XMM-result forms use it as a source.
GPR conversions reserve aaa. Legacy checks OSFXSR and EM for #UD.
VEX/EVEX require AVX state, and EVEX also requires opmask and ZMM
state. CR0.TS gives #NM on a valid enabled form. These decode and state
checks precede operand faults. The aligned legacy m128 forms give
#GP on misalignment under the tested settings.

## Hardware evidence and limits

[The conversion template](../kvm/kvm-tests-avx-conv.cpp) passed on the
AMD Threadripper 7980X and Intel Xeon Platinum 8562Y+ with both register
fills. The focused runs used a separately linked KVM harness with the
2d77217 model. Running `kvm_harness Conversion` gave 2,272 passes per
host, with no mismatches.

| Category | Cases per host | Inputs |
|---|---:|---|
| Conversion forms | 1,392 | Register, memory, last mapped source, then one byte over the page or a misaligned legacy m128 |
| Conversion broadcasts | 384 | Last active lane, page end, then the first out-of-range mask bit or last valid bit across a page |
| Conversion rounding | 448 | All L'L values against a different MXCSR.RC with PE unmasked and ZE sticky, then ±i32 limits |
| Conversion encodings | 48 | aaa = 1 with unmapped memory on GPR forms gives #UD |

For VCVT(T)PD2DQ, 2³¹ − 0.5 rounds out of range under nearest-even
and round-up, while truncation fits. The other lane holds exactly
−2³¹. Selecting one lane at a time distinguishes IE, PE and exact
conversion, including unmasked faults. The full conversion template
with variants passed 15,740 cases on AMD and 15,738 on Intel. The
SSE, FP edge and miscellaneous templates also passed on both, including
legacy SNaN, subnormal, overflow and underflow inputs.

Decoding successful cases with iced-x86 1.21.0 and matching by mode,
Code and operand kind gave all 372 combinations per fill. There were
90 register and 90 memory forms in 64-bit mode, 72 of each in 32-bit
compatibility mode, and 24 broadcasts in each mode. The 18 omitted
rows all require a 64-bit integer.

For 16-bit protected mode and VM86 a separate copy of the SIMD monitor
from `062b487` ran 768 cases per host with the system model. Both
passed. The inputs came from the 32-bit register, memory and broadcast
cases above, using ModR/M 05 for [DI] at offset 400h and clearing aaa
and z for broadcasts. Register sources used vector register 2 or EDX
(80000181h), with register 1 for the scalar copy. The 168 indexed
combinations plus 24 additional W1 encodings ran with both fills in
both modes. VM86 gives #UD for VEX and EVEX. This was a separate
experiment, outside the committed 32/64-bit template.

This is differential evidence and source review. There was no
independent arithmetic proof. The runs did not cover real mode,
AVX10, every redundant prefix, every CPL3 alignment setting or every
combination of MXCSR controls and competing faults.

## Manual discrepancies

[SDM-50](intel-sdm-issues.md#sdm-50) and
[SDM-51](intel-sdm-issues.md#sdm-51) cover vector sizes and memory loop
bounds. [SDM-52](intel-sdm-issues.md#sdm-52) covers VCVTSI2SS masking.
[SDM-53](intel-sdm-issues.md#sdm-53) and
[SDM-54](intel-sdm-issues.md#sdm-54) collect slice and intrinsic errors.

AMD APM Vol. 4 p. 135 lists mem64 for VEX VCVTSS2SD. Pages 138 and 150
also give mem64 in the legacy and VEX descriptions or operand columns
for CVTSS2SI and CVTTSS2SI with a 64-bit result. The single-precision
input is four bytes throughout. Both hosts accept the last four
mapped bytes and fault one byte later, matching the SDM and Sail.
