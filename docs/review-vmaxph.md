# FP16 maximum, minimum, moves and multiplication

This review covers eight entries and 20 [indexed forms](instruction-forms.tsv).
It uses Intel SDM Vol. 2C revision 093, AMD APM Vol. 4 revision
3.27 and the model, generated header and libraries at `0a867ac9`.

| SDM pages | Rows | Instruction | MAP5 opcode | APM pages | APM PDF |
| --- | --- | --- | --- | --- | --- |
| 5-419–420 | 1–3 | VMAXPH | NP 5F /r | 1216–1217 | 3284–3285 |
| 5-421–422 | 1 | VMAXSH | F3 5F /r | 1218–1219 | 3286–3287 |
| 5-423–424 | 1–3 | VMINPH | NP 5D /r | 1220–1221 | 3288–3289 |
| 5-425–426 | 1 | VMINSH | F3 5D /r | 1222–1223 | 3290–3291 |
| 5-427–428 | 1–4 | VMOVSH | F3 10 /r and 11 /r | 1224 | 3292 |
| 5-429 | 1–2, two W values each | VMOVW | 66 6E /r and 7E /r | 1225 | 3293 |
| 5-430–431 | 1–3 | VMULPH | NP 59 /r | 1226–1227 | 3294–3295 |
| 5-432 | 1 | VMULSH | F3 59 /r | 1228 | 3296 |

## Maximum and minimum

The [decoder](../model/insn_evex_fp16.sail) passes PB_FMax or
PB_FMin through `evex_fp16_binop` to the
[half-precision primitives](../emu-shared/x86-externals-common.cpp).
`f16_minmax` chooses source 2 on a tie, including opposite signed
zeros. A NaN in either input signals invalid, including a QNaN.
The masked result retains source 2 verbatim, even an SNaN.
The NaN check takes precedence over the denormal condition.
Without NaNs, the comparison uses signed magnitudes and sets
the denormal flag for subnormal inputs even with DAZ set.

For a register source with EVEX.b set, the packed form uses
512 bits and SAE. The scalar form also accepts SAE. A packed
memory source with b set broadcasts one word. The distinction
matters for lanes above zero ([SDM-532](intel-sdm-issues.md#sdm-532)).
The Xeon retained distinct elements under SAE. Its memory form
replicated the SNaN and set the invalid flag. The scalar merge
uses index zero ([SDM-533](intel-sdm-issues.md#sdm-533)).

## VMOVSH

Rows 1 and 2 load or store one word. The load clears all bits
above bit 15, even under merge masking. A masked store leaves
memory untouched. Zero masking is reserved for the store.
Both memory forms reserve vvvv and V′. Rows 3 and 4 exchange
the ModRM fields for the destination and low-word source.
They always copy bits 127:16 from the first source and clear
bits above 127. Only mask bit zero controls the low word.
The [scalar helpers](../model/insn_evex.sail) and the explicit
opcode 11 register path implement these rules.

The SDM uses MAXVL as an inclusive index on these operations
and VMOVW ([SDM-534](intel-sdm-issues.md#sdm-534)). APM p. 1224
calls bits 15:0 a 32-bit value in the register description.
They transfer exactly 16 bits. Neither move changes MXCSR,
even for an SNaN. VMOVSH uses exception class E5.

## VMOVW

The 6E form loads a word from a GPR or memory and clears all
higher vector bits. The 7E form writes the low word of an XMM
register to memory or a GPR. A register destination clears
bits 31:16 and, in 64-bit mode, bits 63:32. The Sail write uses
[gpr32_result](../model/regs.sail), leaving the inaccessible
upper dword undefined outside 64-bit mode. The memory transfer
is always two bytes. There is no masking or fault suppression
(exception class E9NF). Both W values worked in 16-, 32- and
64-bit code. The inventory lists the r64 spelling only in
64-bit mode.

APM p. 1225 labels the register operands as two XMM registers
and prints mask decorators. Its description specifies a GPR or
memory and prohibits a mask. Its encoding has aaa = 000b and
z = 0. The SDM, Sail and Intel results agree with those fields.

## Multiplication

`evex_fp16_binop` selects PB_FMul. The primitive multiplies two
binary16 significands, adds a zero with the product's sign and
rounds once. This preserves negative zero. DAZ and FTZ leave
the FP16 operands and result intact. The tests cover infinity
times zero, NaN payloads, denormal input, exact underflow with
the exception unmasked, overflow and precision loss.

Scalar and 512-bit register forms allow embedded rounding
with SAE. Other forms use MXCSR rounding. The Xeon confirmed
the latter for both full and broadcast memory inputs
([SDM-536](intel-sdm-issues.md#sdm-536)). The scalar copy covers
bits 127:16. APM p. 1228 gives 127:32 for the destination range,
which would omit a word. The SDM description agrees with Sail
on the fixed upper clearing boundary
([SDM-537](intel-sdm-issues.md#sdm-537)).

## Shared checks

The [EVEX forms](../model/insn_evex_forms.sail) require W = 0
except for VMOVW. All eight entries require AVX512_FP16 in
the model. The short packed forms also require AVX512VL.
All preserve RFLAGS. Arithmetic source 1 and the VMOVSH
register copy use EVEX.vvvv with V′ in 64-bit mode
([SDM-535](intel-sdm-issues.md#sdm-535)). The tests exercise
register 17, destination aliases and reserved fields.

Packed arithmetic rows 1–3 cover 128, 256 and 512 bits, one
mask bit per half, with merge or zero masking and clearing above
VL. Scalar arithmetic copies bits 127:16 from the first source,
merges or zeroes only the inactive low word and clears higher
vector state above bit 127. The exception classes are E2 and E3.
Inactive elements contribute no FP exceptions. Tests cover #XM,
#UD with CR4.OSXMMEXCPT clear, missing OSXSAVE and incomplete
XCR0. Memory cases include unaligned operands, compressed disp8
scales of 2 or the full vector size, split-page faults and
suppression with inactive lanes.

## Test runs

* [FP16 extrema, FP16 multiply and FP16 moves](../kvm/kvm-tests-avx-fp16.cpp)
  passed 1,976 KVM comparisons on the Intel Xeon Platinum 8562Y+
  in 64-bit and compatibility modes. Selecting the same mode and
  mnemonic labels including automatic variants gave 5,950 passes.
  The AMD Ryzen Threadripper 7980X lacks AVX512_FP16. The normal
  harness excluded those categories on AMD.
* [16-bit checks](../kvm/test-vm86.cpp) passed 168 comparisons on
  each host with both initial fills. Protected mode executed the
  instructions on Intel and raised #UD on AMD. Both guests raised
  #UD in virtual-8086 mode. The move tests cross a DS limit by one
  byte. Model-only runs also passed 168 cases per host.
* [fp16_extrema_moves](../system-emu/tests/test-basic.cpp) passed
  on both machines. It checks explicit values, flags and feature
  gates including the absence of AVX512VL on scalar and move forms.
* An independent native Xeon run compared VMAXSH, VMINSH and
  VMULSH results and MXCSR flags with the three model primitives.
  Each first word ranged over all 65,536 patterns. The second
  word took 20 fixed values and one value given by
  `(9833 * first + 5857) mod 65536`. The fixed hex words were
  `0000 8000 0001 8001 03FF 0400 0401 3800 3BFF 3C00 3C01 BFFF
  4000 42AA 7BFF 7C00 FC00 7C22 FF31 FFFF`. With all exceptions
  masked, four rounding directions and DAZ and FTZ both clear
  or both set, all 33,030,144 comparisons agreed.

No Sail correction or change to comparison masks was needed.
The review leaves AMD execution with FP16 enabled, AVX10.1,
real-mode hardware, CPL 3 alignment checks and exhaustive
two-operand arithmetic coverage open.
