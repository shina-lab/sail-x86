# FP16 addition and comparison

The five entries below cover nine [indexed forms](instruction-forms.tsv).
The page numbers refer to Intel SDM revision 093 Vol. 2C and AMD APM 4.11
Vol. 4 (26568 revision 3.27). Every row uses EVEX.W0. The packed forms
operate on 8, 16 or 32 binary16 elements. The scalar forms operate on
the low word of an XMM register.

| Instruction | SDM pages | APM pages | Prefix, map, opcode | Forms | Exception type |
| --- | --- | --- | --- | ---: | --- |
| VADDPH | 5-1–2 | 807–808 | NP MAP5 58 | 3 | E2 |
| VADDSH | 5-3 | 809–810 | F3 MAP5 58 | 1 | E3 |
| VCMPPH | 5-20–21 | 848–850 | NP 0F3A C2 ib | 3 | E2 |
| VCMPSH | 5-22–23 | 851–853 | F3 0F3A C2 ib | 1 | E3 |
| VCOMISH | 5-24–25 | 854–855 | NP MAP5 2F | 1 | E3NF |

The [form table](../model/insn_evex_forms.sail) checks
AVX512_FP16 (CPUID.07H.0:EDX[23]) and also AVX512VL for the packed
128- and 256-bit forms. Scalar and ZMM forms work with VL disabled.
VADDPH, VADDSH, VCMPPH and VCMPSH use EVEX.vvvv plus V' for source 1
([SDM-372](intel-sdm-issues.md#sdm-372)). VCOMISH reads ModR/M.reg
and reserves vvvv and V'. All five read source 2 from ModR/M.r/m.
A scalar memory operand is two bytes. Packed memory forms allow
either the vector width or a two-byte broadcast. These are also the
compressed displacement scales. Inactive mask bits suppress operand
access and floating-point exceptions. VCOMISH has no writemask.

## Addition

[EVEX FP16](../model/insn_evex_fp16.sail) uses `evex_fp16_binop`.
Masked-off results merge or zero. Scalar bits 127 through 16 always
come from source 1, even when bit 0 of the writemask is clear. Higher
bits clear above the selected width. The
[runtime](../emu-shared/x86-externals-common.cpp) evaluates the sum as
an exact product of the first operand and 1.0 plus the second operand
and rounds once to binary16. Neither DAZ nor FTZ flushes FP16 values.

The tests cover the first NaN payload when a signaling NaN is also
present, opposite infinities, both signs of zero, cancellation,
halfway sums and exact and inexact overflow. An exact tiny sum can
raise underflow when the underflow mask is clear. For example, the
sum of 0401h and 8400h is the smallest positive subnormal.
Embedded rounding on a register source implies SAE and selects
scalar or packed 512-bit operation. Memory operands use MXCSR.RC
([SDM-373](intel-sdm-issues.md#sdm-373)). See also the
[declaration corrections](intel-sdm-issues.md#sdm-374).

## Mask and flag comparisons

The [0F3A dispatcher](../model/insn_evex_imm.sail) routes both
C2 instructions to [evex_compare](../model/insn_evex_fp.sail).
It reads the immediate before resolving RIP-relative addressing.
The low five bits select the predicate. The high three are ignored.
Each result bit is ANDed with the corresponding writemask bit.
All higher bits clear, including bits 63 through 1 for VCMPSH.
A destination can also supply its own writemask. EVEX.z is reserved.

With EVEX.b set, a packed memory source broadcasts one word. A
register source gives SAE and preserves distinct lane inputs. With
ZMM1 starting with words 3C00h, 4000h, 7E12h and 0001h, ZMM2 starting
with 3C00h and 4000h and zeros elsewhere, EQ_OQ yielded FFFFFFF3h
for the register and 1 for the broadcast of 3C00h. See
[SDM-375](intel-sdm-issues.md#sdm-375) for the exact bytes and
[SDM-376](intel-sdm-issues.md#sdm-376) for the mask return types.

The [predicate helpers](../model/insn_sse_fp.sail) use bits 3 through
0 for the truth table. Signaling predicates raise invalid on a QNaN.
Their numbers are 1, 2, 5, 6, 9, 10, 13, 14, 16, 19, 20, 23, 24,
27, 28 and 31. All predicates raise invalid on an SNaN unless the
lane or its exception reporting is suppressed. For unordered operands
the other input does not trigger a denormal exception. FP16 comparison
ignores DAZ.

VCOMISH calls `simd_comi` with signaling enabled. Unordered, greater,
less and equal produce ZF/PF/CF of 111, 000, 001 and 100. OF, AF and
SF clear. An unmasked exception leaves the flags unchanged because
exception reporting precedes the flag write. A register input permits
SAE. A memory operand with EVEX.b set gives #UD.

## Discrepancies in the AMD manual

* APM pp. 849 and 852 group predicate codes by their low three bits.
  The alias tables also group operations that differ in truth value
  or QNaN handling. For a QNaN compared to zero, 00h (EQ_OQ) is
  false without invalid, 08h (EQ_UQ) is true without invalid, 10h
  (EQ_OS) is false with invalid and 18h (EQ_US) is true with invalid.
  The 32-entry SDM tables and the Xeon agree.
* On p. 850 the VCMPPH opcode table prints pp=10b, which selects
  VCMPSH. Packed comparison uses pp=00b. Page 851 describes the
  low 32 bits of the scalar operands before specifying 16-bit memory
  and a single result bit. VCMPSH needs only the low 16 bits.
  Reading just two bytes at the end of a page succeeds.

## Evidence and limits

The isolated tests used the model libraries, generated header and
platform headers from `ecbfcba`. The first standalone 16-bit binary
used a newer platform header with an additional TSC field. It exited
before reporting any cases. Rebuilding it with the matching header
gave the results below.

* On a Xeon Platinum 8562Y+, the [FP16 add compare](../kvm/kvm-tests-avx-fp16.cpp)
  category passed 5,460 cases, or 9,053 including automatic variants.
  In each of 32-bit compatibility and 64-bit mode, the inventory
  decoder identified nine register forms, nine memory forms and six
  broadcasts among successful cases. Tests include page crossings,
  suppressed faults, reserved encodings, missing OSXSAVE or XCR0
  components, #XM and #UD with CR4.OSXMMEXCPT clear.
* A Ryzen Threadripper 7980X lacks AVX512_FP16. Its harness excluded
  all 5,460 cases. The [16-bit tests](../kvm/test-vm86.cpp) explicitly
  set the model feature to match the host. Both machines passed 72
  comparisons covering all nine forms, registers and DS:[DI], two
  initial fills and both protected and virtual-8086 modes. The Xeon
  executes them in protected mode. The AMD guest raises #UD there.
  Both raise #UD in virtual-8086 mode.
* The [system regression](../system-emu/tests/test-basic.cpp) passed
  on both machines with FP16 enabled in the model. It checks exact
  sums, masks, flags, broadcast, SAE, VL and feature absence.
  Independent native Xeon probes checked the VADDPH memory forms in
  all four rounding modes, the VCMPPH mask pair above and 160 VCMPSH
  result and MXCSR comparisons over 32 predicates and five operand
  pairs (less, greater, equal, QNaN and SNaN).

No Sail change was necessary. AMD hardware with FP16, real-mode
hardware, CPL3 alignment checking and AVX10.1 were outside these
runs.
