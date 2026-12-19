# VSCALEF review

The six SDM 093 Vol. 2C entries cover twelve [indexed forms](instruction-forms.tsv).
APM references give PDF pages in revision 4.11 Vol. 4.
All use EVEX.66, ModR/M.reg for the destination, vvvv with V′ for
the first source, and ModR/M.r/m for the exponent.

| SDM | APM | Instruction | Map | W | Opcode | Forms | Exponent memory |
| --- | ---: | --- | --- | ---: | --- | ---: | --- |
| 5-725 | 3787 | VSCALEFPD | 0F38 | 1 | 2C | 3 | Full vector or m64 broadcast |
| 5-728 | 3789 | VSCALEFPH | MAP6 | 0 | 2C | 3 | Full vector or m16 broadcast |
| 5-731 | 3791 | VSCALEFPS | 0F38 | 0 | 2C | 3 | Full vector or m32 broadcast |
| 5-734 | 3793 | VSCALEFSD | 0F38 | 1 | 2D | 1 | m64 |
| 5-736 | 3795 | VSCALEFSH | MAP6 | 0 | 2D | 1 | m16 |
| 5-738 | 3797 | VSCALEFSS | 0F38 | 0 | 2D | 1 | m32 |

The model uses AVX512F for binary32/64 and AVX512_FP16 for binary16.
Packed XMM and YMM also need AVX512VL. The VSCALEFSH prose on APM
PDF p. 3795 says 32-bit memory. Its encoding table, the SDM and the
[FP16 path](../model/insn_evex_fp16.sail) agree on m16. The Xeon read
the last two accessible bytes successfully and faulted on a one-byte
overrun at both the page and segment boundaries.

## Operation and exceptions

The [single and double precision path](../model/insn_evex_fma.sail)
and FP16 path use shared [EVEX controls](../model/insn_evex.sail).
The packed forms update enabled elements, merge or zero the others
and clear bits above VL. For the scalar forms, only mask bit 0 applies.
The rest of the low XMM comes from the first source and bits above
127 clear. Suppressed elements contribute neither a memory fault nor
floating-point status. EVEX.b selects embedded rounding with SAE on
a scalar or 512-bit register operation. With memory it selects a
one-element broadcast for packed inputs and is reserved for scalar
inputs. The SDM assigns exception classes E2 and E3 respectively.

The [arithmetic helpers](../emu-shared/x86-externals-common.cpp)
scale the first operand by 2 raised to the floor of the second.
The floor is independent of the rounding mode. Rounding applies to
the final scaled value. A separate power calculation in the destination
format would fail for the following exact results.

| Precision | Least subnormal scaled to 1 | Largest finite scaled down | Result bits |
| --- | ---: | ---: | --- |
| FP16 | +24 | −26 | 13FF |
| FP32 | +149 | −151 | 33FFFFFF |
| FP64 | +1074 | −1076 | 3CAFFFFFFFFFFFFF |

The last column gives the result of the downward scale. With default
MXCSR, native tests raised only DE for the upward scale and no flags
for the downward scale. Both hosts ran FP32/64 and the Xeon ran FP16.

I checked SDM Tables 5-37 through 5-41. A signaling NaN raises invalid.
NaN propagation gives the first operand priority when both are NaNs.
A quiet NaN scaled by positive or negative infinity gives positive
infinity or positive zero respectively. Zero scaled by positive
infinity and infinity scaled by negative infinity raise invalid and
produce the indefinite quiet NaN when masked. The remaining infinite
exponents preserve the sign of the numeric first operand. The tests
also check overflow, underflow, precision, sticky flags, unmasked #XM,
SAE and the absence of RFLAGS changes.

## Earlier finding and new manual observations

The [earlier entry](intel-sdm-issues.md#reviewed-and-set-aside) groups
three FP16 fixes. Commit `1b8ebf25` covers VSCALEFPH and VSCALEFSH.
The other two cover complex arithmetic and VRNDSCALE. I reran the
[existing denormal cases](../kvm/kvm-tests-avx-fp16.cpp). Only a
subnormal first operand can signal DE, and a NaN exponent suppresses
that check. The least negative subnormal exponent still floors to −1
in binary16, including with DAZ set. FP32/64 apply DAZ to both operands
and preserve the sign on substitution.

These observations agree with the existing fix. The separate
[SDM-674](intel-sdm-issues.md#sdm-674) through
[SDM-680](intel-sdm-issues.md#sdm-680) observations concern FTZ, the
finite overflow result, EVEX operand encoding, signed zeros, exact
intermediates, range-table conditions and an incomplete prototype.

## Verification

Focused KVM differential tests used the model built at `3a9d2486`
on the Ryzen Threadripper 7980X and Xeon Platinum 8562Y+ (xeon3).
Counts include both initial register fills. The Ryzen lacks AVX512_FP16.
Its 16-bit tests check #UD for FP16 encodings. Other Ryzen counts
exclude those cases explicitly.

| Cases | Ryzen passed | Xeon passed | Ryzen unavailable |
| --- | ---: | ---: | ---: |
| [Scale FP](../kvm/kvm-tests-avx-special.cpp) | 712/712 | 1,068/1,068 | 356 |
| [VM86 and protected 16-bit](../kvm/test-vm86.cpp) | 216/216 | 216/216 | 0 |
| Existing denormal cases from `1b8ebf25` | — | 72/72 | 72 |
| Independent scalar combinations | 6,720/6,720 | 10,080/10,080 | 3,360 |
| Independent packed pairs | 2,304/2,304 | 3,456/3,456 | 1,152 |

The 16-bit model-only run passed 216/216. The new cases include
compressed displacements, page and segment limits, inactive sNaNs,
aliases, source register 18, compatibility mode, scalar LL encodings,
XCR0, rounding modes and unmasked traps. The independent scalar probe
crossed 15 value patterns, 14 exponent patterns and eight MXCSR
settings per precision. The packed probe combined two lanes from
eight operand pairs under nine MXCSR settings, including simultaneous
exceptions. No differential mismatch was observed. The current model
needed no change.
