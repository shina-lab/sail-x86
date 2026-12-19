# Packed AVX-512 conversions between floats and integers

The 14 headings below cover 42 [indexed forms](instruction-forms.tsv).
The page numbers refer to SDM 093 Vol. 2C and APM 4.11 Vol. 4,
revision 3.27. Add 2,068 to the APM page number for the combined PDF.
Each row has 128-, 256- and 512-bit forms on map 0F. The two shorter
lengths additionally require AVX512VL.

| SDM | APM | Instruction | Prefix, W and opcode | Feature |
| --- | ---: | --- | --- | --- |
| 5-42 | 878 | VCVTPD2QQ | 66 W1 7B | AVX512DQ |
| 5-44 | 880 | VCVTPD2UDQ | NP W1 79 | AVX512F |
| 5-47 | 882 | VCVTPD2UQQ | 66 W1 79 | AVX512DQ |
| 5-74 | 907 | VCVTPS2QQ | 66 W0 7B | AVX512DQ |
| 5-76 | 909 | VCVTPS2UDQ | NP W0 79 | AVX512F |
| 5-79 | 911 | VCVTPS2UQQ | 66 W0 79 | AVX512DQ |
| 5-81 | 913 | VCVTQQ2PD | F3 W1 E6 | AVX512DQ |
| 5-85 | 917 | VCVTQQ2PS | NP W1 5B | AVX512DQ |
| 5-101 | 935 | VCVTTPD2QQ | 66 W1 7A | AVX512DQ |
| 5-103 | 937 | VCVTTPD2UDQ | NP W1 78 | AVX512F |
| 5-105 | 939 | VCVTTPD2UQQ | 66 W1 78 | AVX512DQ |
| 5-119 | 953 | VCVTTPS2QQ | 66 W0 7A | AVX512DQ |
| 5-121 | 955 | VCVTTPS2UDQ | NP W0 78 | AVX512F |
| 5-123 | 957 | VCVTTPS2UQQ | 66 W0 78 | AVX512DQ |

## Width, masks and addressing

The [form table](../model/insn_evex_forms.sail) selects the mandatory
prefix, W, length, feature and rounding controls. EVEX.vvvv and V'
are reserved. ModR/M.reg selects the destination and r/m the source.
These E2 instructions require AVX-512 state enabled in XCR0.
RFLAGS are unchanged. Both CPUs executed the 256-bit VCVTTPD2UDQ
register form as `62 F1 FC 28 78 C2`. The extra 02 in the middle
row of the SDM would change the operand. See
[SDM-413](intel-sdm-issues.md#sdm-413).

[evex_convert](../model/insn_evex_fp.sail) takes VL from the wider
operand. The number of mask bits is VL/32 for PS to UDQ and VL/64
for all other rows, including truncating conversions.

| Conversion | Dispatch | Input bits | Output bits | Tuple |
| --- | --- | --- | --- | --- |
| PD to QQ/UQQ, PS to UDQ, QQ to PD | CvtSame | VL | VL | Full |
| PS to QQ/UQQ | CvtWiden | VL/2 | VL | Half |
| PD to UDQ, QQ to PS | CvtNarrow | VL | VL/2 | Full |

A disabled element merges its old value or becomes zero. The
destination above the output width always clears, including bits
127–64 of a narrowing XMM result. The source is read before any
write even when both operands name the same register. See the
[width](intel-sdm-issues.md#sdm-404),
[256-bit count](intel-sdm-issues.md#sdm-405) and
[length-dependent counts](intel-sdm-issues.md#sdm-406) in the SDM.

[evex_masked_src](../model/insn_evex.sail) reads only enabled memory
elements. EVEX.b selects a single 32- or 64-bit memory element
for broadcast. If no relevant mask bit is set, even the broadcast
read is suppressed. Compressed disp8 scales by the full input size
or the broadcast element size. Memory forms use MXCSR.RC unless
the opcode specifies truncation.

## Rounding and exceptions

With a register source and EVEX.b set, all four L'L values select
VL = 512. They encode rounding with SAE, except that the six
VCVTT instructions always truncate with SAE. For example, VCVTQQ2PS
rounded 16777217 to 16777218 under embedded round-up with MXCSR
set to round down and precision unmasked. The instruction completed
and preserved MXCSR. See [SDM-411](intel-sdm-issues.md#sdm-411).
The [EVEX helpers](../model/insn_evex.sail) save and restore
MXCSR in this path. In ordinary execution, `evex_lane_flags` masks
new exceptions by lane. `evex_write_fp` checks them before changing
the destination. An unmasked exception raises #XM or, with
CR4.OSXMMEXCPT clear, #UD. A previously sticky flag does not
prevent a fresh fault.

The [conversion helpers](../emu-shared/x86-externals-common.cpp)
round an unsigned magnitude using the sign, discarded bits and
rounding mode. Converting a signed qword to floating point can
raise precision only. Ties include 2^24 + 1 for single precision
and 2^53 + 1 for double. The most negative qword is exact.
Rounding the maximum signed qword up carries into the next exponent.

For a floating-point input, the range test follows rounding.
The value −0.5 gives unsigned zero except under round-down, when
the rounded result −1 is invalid. Truncation gives zero. The
binary64 value `41EFFFFFFFFFFFFFh` just below 2^32 rounds out of
range for VCVTPD2UDQ under nearest-even or round-up. Round-down
and truncation give FFFFFFFFh with precision. A positive subnormal
rounds up to one with DAZ clear and converts to zero with DAZ set.
Neither case signals a denormal operand exception.

NaNs, infinities and out-of-range results signal invalid without
precision for that element. Masked invalid returns the signed
minimum for QQ and all ones for unsigned destinations. Converting
exactly −2^63 to QQ gives the same bits with IE clear. The APM on
pp. 878 and 935 calls the signed indefinite unsigned. Its p. 882
gives a dword range and indefinite for VCVTPD2UQQ and repeats
VCVTPD2UDQ in the footer. Both CPUs converted 2^32 exactly to
0000000100000000h and returned FFFFFFFFFFFFFFFFh for 2^64 with
invalid masked. On p. 909, VCVTPS2UDQ produces dwords despite
the reference to quadwords.

Other SDM discrepancies concern the intrinsic
[widths](intel-sdm-issues.md#sdm-407),
[mask types](intel-sdm-issues.md#sdm-408),
[single-precision argument](intel-sdm-issues.md#sdm-409) and
[missing source size](intel-sdm-issues.md#sdm-412), checked against
GCC 13.3.0, and the [EVEX heading](intel-sdm-issues.md#sdm-410).

## Evidence

The model generated at `f9a0035` passed 4,944 new comparisons on
each of a Ryzen Threadripper 7980X and a Xeon Platinum 8562Y+.
Both register fills are included. The [32- and 64-bit cases](../kvm/kvm-tests-avx-conv.cpp)
and [16-bit cases](../kvm/test-vm86.cpp) share the
[opcode table](../kvm/packed-conversions.h).

| Mode | Completed | #XM | #UD | #PF | #GP |
| --- | ---: | ---: | ---: | ---: | ---: |
| Compatibility 32 and long 64 | 2,968 | 576 | 224 | 336 | 0 |
| Protected 16 | 252 | 0 | 0 | 0 | 168 |
| Virtual 8086 | 0 | 0 | 420 | 0 | 0 |

The first run incorrectly expected completion just below 2^32.
The harness stopped at an unexpected Sail #XM in four cases per
host before comparing KVM. With the same value, IM clear and
k1 = 1, the expanded tests required #XM for nearest-even and
round-up and completion for the other two modes. Both CPUs
agreed. The existing Conversion tests also passed 2,272 cases
per host.

Decoding the emitted programs with iced-x86 1.21.0 in each vendor
mode confirmed successful register, memory and broadcast cases
for all 42 forms in each of protected 16, compatibility 32 and
long 64. Memory checks included unaligned disp8, page ends and
the last legal DS byte versus one byte beyond. VM86 gave #UD
even for a source crossing the segment limit.

A separate native check compared the low result and MXCSR with
a long double reference for 903,168 masked-exception cases per CPU.
It used VL = 512, one varying memory element and zeros elsewhere.
For each floating-point opcode the inputs covered every exponent,
both signs and fractions of zero, one, the high fraction bit and
all ones. The two integer opcodes used both signs of 2^j + d
modulo 2^64 for j from 0 through 63 and d from −4 through 4.
All four rounding modes and both DAZ settings agreed. The reference
used floor, ceiling, truncation and parity at ties for floating-point
inputs and adjusted the nearest floating-point result with nextafter
for directed rounding of integers.

These checks sample data and masks. They do not cover native real
mode, an AVX10-only feature profile or CPL3 alignment checks.
No model change was needed.
