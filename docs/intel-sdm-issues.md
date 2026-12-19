# Intel SDM findings

These potential corrections and questions concern SDM revision 093
(September 2026). Page numbers refer to the printed manual unless a
footer is itself in question. Reporting decisions are pending unless
recorded in the entry or under “Reviewed and set aside.”

The native results below come from an Intel Xeon Platinum 8562Y+ and,
where indicated, an AMD Ryzen Threadripper 7980X. CPU observations alone
do not establish an architectural guarantee.

<a name="sdm-01"></a>

## FCOMI, FCOMIP, FUCOMI and FUCOMIP preserve C1 with nonempty operands

[Vol. 2A, p. 3-328](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=446)
lists C1 as cleared. Compare −1 with +1 after FXAM has set C1 from the sign.

```asm
fninit
fld1
fld1
fchs
fxam
fnstsw ax
mov dx, ax
clc
fcomi st(0), st(1)
fnstsw ax
```

Both hosts give DX = 3600h and AX = 3600h. Clearing C1 would give
AX = 3400h. CF becomes 1, confirming that the comparison executed.
With either popping form, AX = 3E00h because TOP changes while C1 stays set.

**Question for Intel.** Does a comparison with nonempty operands preserve
C1, with a separate rule for stack underflow?

[Model](../model/insn_x87.sail) and [KVM tests](../kvm/kvm-tests-x87-cc.cpp)
in `9bc8a1e` preserve C1 on the nonempty path.

<a name="sdm-02"></a>

## x87 comparisons can report unordered with the invalid exception unmasked

The footnotes to [Table 3-23](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=442),
[Table 3-24](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=445)
and [Table 3-43](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=520)
in Vol. 2A indicate that an unmasked invalid operand prevents flag updates.

Start with ST(0) holding an 80-bit signaling NaN (exponent 7FFFh,
significand 8000000000000001h) and ST(1) holding +1. Set the x87
control word to 037Eh. Clear the comparison bits. Read the status with
FNSTSW immediately after the comparison and use FNCLEX before any
waiting x87 instruction.

```text
Instructions    Bits       Before   After   x87 status
FCOM, FUCOM     C3 C2 C0   000      111     3000h -> F581h
FCOMI, FUCOMI   ZF PF CF   000      111     3000h -> B081h
```

Both hosts set IE and ES. The invalid exception is pending. The popping
forms also report unordered but leave TOP unchanged.

**Question for Intel.** Is the unordered result guaranteed while the
exception is pending, or are these flags unspecified? The footnotes and
the operation descriptions should agree about which effects are suppressed.

[Model](../model/insn_x87.sail) reports unordered and inhibits the pop.
[Regression tests](../kvm/kvm-tests-x87-cc.cpp) in `1dd7eed` seed both
initial states of the comparison flags.

<a name="sdm-03"></a>

## VREDUCE can flush a subnormal result with underflow unmasked

[Vol. 1, §10.2.3.3](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=257)
describes FTZ as ignored when UM is clear. Compare
[Vol. 2C, Table 5-27](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=692)
and the [exception list](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=693).

VREDUCESS with imm8 = 0 and input 80000001h (the negative binary32
subnormal closest to zero) gave the following results with DAZ clear.

```text
Initial MXCSR   UM   FTZ   Xeon result   Final MXCSR   AMD result   Final MXCSR
1780h            0     0    80000001h     1780h         80000001h    1780h
9780h            0     1    80000000h     97A0h         80000001h    9780h
```

The Xeon sets precision and leaves underflow clear. The same distinction
appears in VREDUCEPS, VREDUCEPD and VREDUCESD.

**Question for Intel.** Since these instructions list only invalid and
precision exceptions, do they always treat underflow as masked for FTZ?

[Model](../emu-shared/x86-externals-common.cpp) and
[KVM tests](../kvm/kvm-tests-avx-special.cpp) in `6e4118a` use the
vendor profile for this operation. The observation excludes FP16 forms.

<a name="sdm-04"></a>

## Zero-count REP can clear the upper halves of RCX, RSI and RDI

In [REP](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=572),
[REPE](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=574)
and [REPNE](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=576)
(Vol. 2B, pp. 4-564, 4-566 and 4-568), the register updates appear
inside a loop whose condition is false if the initial count is zero.

In 64-bit mode, use a 67h address-size override and ECX = 0. Reset the
registers before each test. Only the high 32 bits are shown here.

```text
                     RCX   RSI   RDI
Initial                1     2     3
Xeon REP MOVSB         0     0     0
Xeon REP STOSB         0     2     0
Xeon REP LODSB         0     2     3
Xeon REPE/NE CMPSB     0     2     3
Xeon REPE/NE SCASB     0     2     3
AMD all seven forms    1     2     3
```

The low halves were unchanged on both hosts.

**Question for Intel.** Which zero extensions, if any, are guaranteed
when the initial count is zero? Is the answer specific to each operation?

[Model](../model/insn_dispatch.sail) and [KVM tests](../kvm/kvm-tests-baseline.cpp)
in `bfaeea6` distinguish the two vendors.

<a name="sdm-05"></a>

## Conflicting OF rules for RCL, RCR, ROL and ROR at masked count zero

In [Vol. 2B, pp. 4-535–536](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=543),
the OF selection makes OF undefined for every masked count other than
one. [Flags Affected, p. 4-537](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=545)
preserves flags at zero. Both CPUs preserved OF at masked zero.

**Suggested correction.** Keep each instruction's existing one-bit
formula and evaluation order. In particular, RCR computes OF before
the loop. Leave OF alone at masked zero.

```text
m := COUNT AND COUNTMASK
IF m = 1
    THEN OF := one_bit_overflow
ELSE IF m > 1
    THEN OF is undefined
FI
```

A full carry rotation is a distinct case. For RCL AL,9 the masked
count is 9, even though the nine-bit ring returns to its starting
position. The Xeon preserved OF. On AMD it changed in 512 of the 1,024
input combinations of AL, CF and OF. Clarifying the meaning of a
zero-bit rotate would prevent confusion here.

[Model and evidence](rotate-verification.md) use the masked count for
OF, including the full-turn case fixed in `518a8d4`.

<a name="sdm-06"></a>

## RCR and ROR read the outgoing bit from an uninitialized SRC

Both loops on [Vol. 2B, p. 4-536](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=544)
need the low bit of the current temporary destination on every step.
Reading the original operand repeatedly would also be wrong. From
AL = 01h and CF = 0, the outgoing bits are 1 then 0 on both hosts.

```text
RCR AL,2    AL = 80h    CF = 0
ROR AL,2    AL = 40h    CF = 0
```

**Suggested correction.** Read the low bit of tempDEST on each step.
The [rotate proof](../proofs/prop_rotate.sail) follows this rule.

<a name="sdm-07"></a>

## RCR and ROR insert the incoming bit one position too high

[Vol. 2B, p. 4-536](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=544)
uses an exponent of SIZE. An n-bit operand has its top bit at n−1.
Both hosts gave AL = 80h for RCR AL,1 from AL = 00h and CF = 1,
and for ROR AL,1 from AL = 01h.

**Suggested correction for both loop errors.** The relevant
steps of each loop should read as follows.

```text
RCR
    tempCF := LSB(tempDEST)
    tempDEST := (tempDEST / 2) + CF * 2^(SIZE - 1)
    CF := tempCF

ROR
    tempCF := LSB(tempDEST)
    tempDEST := (tempDEST / 2) + tempCF * 2^(SIZE - 1)
```

The [model](../model/insn_groups.sail) and [register proof](rotate-verification.md)
agree with these steps.

<a name="sdm-08"></a>

## Group 2 shifts and rotates use REX.B to extend the destination

The descriptions of [RCL/RCR/ROL/ROR, p. 4-535](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=543)
and [SAL/SAR/SHL/SHR, p. 4-605](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=613)
in Vol. 2B name REX.R. ModR/M.reg is an opcode extension in both
groups. The destination occupies ModR/M.r/m.

```text
Prefix   Rotate bytes   Destination   Shift bytes   Destination
REX      40 D0 C0       AL            40 D0 E0      AL
REX.R    44 D0 C0       AL            44 D0 E0      AL
REX.B    41 D0 C0       R8B           41 D0 E0      R8B
```

Both CPUs selected the registers shown. [KVM tests](../kvm/kvm-tests-alu.cpp)
also check the byte register selected with and without a REX prefix.

**Suggested correction.** Replace REX.R with REX.B in both Group 2
descriptions. SHLD and SHRD have a separate register source, so the
same edit would be inappropriate there.

<a name="sdm-09"></a>

## Incorrect six-bit count in the RCR r/m32,1 entry

The [D1 /3 entry on Vol. 2B, p. 4-533](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=541)
mentions a six-bit count. The opcode encodes an implicit one.

**Suggested correction.** Remove the six-bit count sentence from this
row. The [decoder](../model/insn_dispatch.sail) supplies one directly.

<a name="sdm-10"></a>

## Incorrect operand width in the ROR r/m8,imm8 entry

The [C0 /1 ib entry on Vol. 2B, p. 4-534](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=542)
refers to r/m16 in the description. Starting with AX = 1201h, both
hosts gave AX = 1280h for the following encoding.

```text
C0 C8 01    ROR AL,1
```

**Suggested correction.** Change r/m16 to r/m8 in that description.
The [decoder](../model/insn_dispatch.sail) already selects eight bits.

<a name="sdm-11"></a>

## Incorrect page footers for RDMSRLIST and SALC

Three pages of Vol. 2B identify themselves as Vol. 2A. The
[contents in Vol. 2A](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf)
place RDMSRLIST and SALC in chapter 4. The instruction titles and
the surrounding page numbers in Vol. 2B agree with the contents.

| Instruction | PDF page in Vol. 2B | Printed footer | Suggested footer |
| --- | --- | --- | --- |
| RDMSRLIST | [554](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=554) | Vol. 2A 3-546 | Vol. 2B 4-546 |
| RDMSRLIST | [555](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=555) | Vol. 2A 3-547 | Vol. 2B 4-547 |
| SALC | [616](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=616) | Vol. 2A 3-608 | Vol. 2B 4-608 |

The [instruction review list](instruction-review.md) uses the numbers
from the contents. This is an editorial issue with no model impact.

<a name="sdm-12"></a>

## AAS names the wrong adjustment instruction

[Vol. 2A, p. 3-7](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=125)
names AAA in the description of the adjustment after subtraction.
The opcode 3Fh and the operation both specify AAS. With AX = 0100h
and AF set, AAS gives FF0Ah. AAA would give 0206h. See the
[adjustment tests](../kvm/kvm-tests-compat.cpp).

<a name="sdm-13"></a>

## ADC intrinsic has an invalid parameter type

[Vol. 2A, p. 3-10](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=128)
gives the third parameter of `_addcarry_u32` as `unsigned char int`.
GCC rejects this declaration. Its `adxintrin.h` declares that operand
as `unsigned int`, matching the width of the second input.

<a name="sdm-14"></a>

## ADCX requires ADX in every mode

[Vol. 2A, p. 3-13](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=131)
labels CPUID.07H.00H:EBX[19] as AVX in the real-address, virtual-8086
and 64-bit exception lists. The bit is ADX. The protected-mode list,
the table on p. 3-12 and the corresponding ADOX lists on p. 3-32
all identify it correctly. ADCX and ADOX both run with XCR0 = 3.

<a name="sdm-15"></a>

## ADDPS merge source type

[Vol. 2A, p. 3-21](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=139)
declares the merge input of `_mm_mask_add_ps` as `__m128d`. It supplies
single-precision elements and should have the return type `__m128`.
G++ 13.3 and 14.2 with `-mavx512vl` reject the former input type.

<a name="sdm-16"></a>

## ADDSS reads and writes single precision

[Vol. 2A, p. 3-24](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=142)
describes a double-precision result and a 64-bit memory source.
The row, the operation on p. 3-25 and APM Vol. 4 pp. 36–37 specify
single precision and m32. With a page boundary at 200000h,
`F3 0F 58 07`, `C5 F2 58 07` and `62 F1 76 08 58 07` all complete
at 1FFFFCh and fault at 1FFFFDh on both hosts. The corresponding
ADDSD forms require eight bytes. See the [page tests](../kvm/kvm-tests-avx-fp.cpp).

<a name="sdm-17"></a>

## ADDSUBPD and ADDSUBPS put memory in the second source

[Vol. 2A, p. 3-26](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=144)
and [p. 3-28](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=146)
allow memory as the first source of the VEX.128 form in the prose.
VEX.vvvv always selects a register. Only the second source, encoded
by ModR/M.r/m, can be memory. The RVM operand tables agree.

<a name="sdm-18"></a>

## ADDSUB alignment depends on the encoding

[Vol. 2A, p. 3-27](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=145)
and [p. 3-29](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=147)
state a 16-byte alignment requirement without qualifying the encoding.
Table 2-19 on p. 2-27 restricts that #GP to legacy SSE. With default
MXCSR and an operand at 11001h, `66 0F D0 07` and `F2 0F D0 07`
fault on both hosts. The VEX versions with prefixes C5 F1, C5 F3,
C5 F5 and C5 F7 complete. The VEX.256 operations also omit the
clearing of the destination above bit 255 seen with the ones fill.

<a name="sdm-19"></a>

## Wide Key Locker descriptions misnumber the handle operand

Vol. 2A [p. 3-41](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=159),
[p. 3-43](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=161),
[p. 3-53](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=171)
and [p. 3-55](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=173)
refer to a handle in operand 2. Each encoding table lists the memory
handle first and the implicit XMM0–7 operands as operands 2–9.

<a name="sdm-20"></a>

## AESDECWIDE128KL has an empty feature column

The [row on p. 3-41](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=159)
omits AES_WIDE. The other three wide forms list it. The #UD rules
on p. 3-42 explicitly require CPUID.19H:EBX[2]. This and the
preceding observation are cross-checks of the tables only.

<a name="sdm-21"></a>

## AESENC misspells the final round mnemonic

[Vol. 2A, p. 3-45](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=163)
splits the name into AESENC- and CLAST across two lines. Removing
the extra C gives AESENCLAST, the mnemonic on p. 3-51.

<a name="sdm-22"></a>

## EVEX VANDNPS inverts its first source

[Vol. 2A, p. 3-66](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=184),
rows 4–6, describe ordinary AND. The operation on p. 3-67 and APM
Vol. 4 p. 64 specify AND NOT. With `62 F1 74 08 55 C2` and low
dwords 7F800001h and DEADBEEFh, the result is 802DBEEEh. Ordinary
AND gives 5E800001h.

<a name="sdm-23"></a>

## VANDPS broadcast writes one dword per mask bit

[Vol. 2A, p. 3-73](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=191)
writes `DEST[i+63:i]` in the broadcast branch. The range should be
`DEST[i+31:i]` as in the other branch and APM Vol. 4 p. 70.
For `62 F1 74 19 54 07` with k1 = 5555h and the same low inputs
as above, lane 0 becomes 5E800001h and lane 1 retains A53C0FF0h.
See the [merge tests](../kvm/kvm-tests-and.cpp).

<a name="sdm-24"></a>

## MMX and XMM conversions use different register fields

The descriptions of [CVTPD2PI, p. 3-218](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=336),
[CVTPS2PI, p. 3-231](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=349),
[CVTTPD2PI, p. 3-248](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=366)
and [CVTTPS2PI, p. 3-252](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=370)
name REX.R for XMM8–15. In all four encodings the XMM source occupies
ModR/M.r/m, extended by REX.B. ModR/M.reg selects MM0–7. With the
low two elements of XMM0 set to (1, 2) and XMM8 to (9, 3), both CPUs
gave MM0 = 0000000300000009h for `41 0F 2D C0` and 0000000200000001h
for `44 0F 2D C0`. The same held for 2C and for the double-precision
forms with 66h before REX. The intrinsic labels on pp. 3-218 and
3-248 also spell the instructions CVTPD1PI and CVTTPD1PI.

On p. 3-231 the CVTPS2PI description gives a 128-bit memory source.
The opcode table gives m64, as does APM Vol. 5, p. 10. Both CPUs
completed `0F 2D 07` with RDI pointing to the last eight bytes of a
readable page followed by an inaccessible page.

[CVTPI2PS, p. 3-224](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=342)
describes a transition to MMX and a check for pending x87 exceptions
without distinguishing the two sources. On both CPUs, after FNINIT
and FLD1, FXSAVE reported FSW = 3800h and abridged FTW = 80h.
`CVTPI2PS xmm0, m64` left both unchanged. `CVTPI2PS xmm0, mm7`
then gave FSW = 0000h and FTW = FFh. With an unmasked x87 divide by
zero pending in KVM, only the MMX source caused #MF.

**Suggested correction.** Specify REX.B for the four XMM sources,
correct the mnemonic labels and CVTPS2PI memory width, and distinguish
the two CVTPI2PS sources as [CVTPI2PD, p. 3-223](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=341)
does. See the [conversion tests](review-cvtpi.md).

<a name="sdm-25"></a>

## BEXTR accepts VEX.W1

[Vol. 2A, p. 3-77](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=195)
lists #UD for VEX.W = 1 under Other Exceptions. Its second opcode row
requires W1 for 64-bit operands. The description, Table 2-29 and APM
Vol. 3 pp. 97–98 agree that L = 1 raises #UD. W is ignored outside
64-bit mode.

On both CPUs in 64-bit mode, `C4 E2 F0 F7 C2` extracts bit 63 of RDX
when CX = 013Fh. With RDX = 8000000000000000h it writes RAX = 1 and
clears ZF. In compatibility mode the same W1 encoding reads a dword,
as shown by a successful read ending at a page boundary with the next
page unmapped (`C4 E2 F0 F7 07`). Setting L = 1 causes #UD there and
in 64-bit mode even with an unmapped operand.

The same page refers to extraction from the second source when
discussing an excessive START. The first source supplies data and the
second supplies START and LEN. Both intrinsic declarations need a
comma after `start` in place of the period.

<a name="sdm-26"></a>

## BLSI clears CF for a zero source

The description on [Vol. 2A, p. 3-87](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=205)
says zero input sets both ZF and CF. On both CPUs, `C4 E2 78 F3 DA`
with EDX = 0 gives EAX = 0, ZF = 1 and CF = 0. W1 gives the same
flags for RDX = 0. This agrees with Operation, Flags Affected and
the carry of NEG in APM Vol. 3 p. 113.

<a name="sdm-27"></a>

## BZHI preserves the top bit for an index at or beyond the width

[Vol. 2A, p. 3-120](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=238)
describes saturation at OperandSize − 1. Applying that bound before
clearing the high bits would always clear the sign bit. APM Vol. 3
p. 134 has the same ambiguity. The SDM Operation uses the original
low byte and clears bits only if the index is less than the width.

Both CPUs give these results for `C4 E2 F0 F5 C2` with RDX =
8123456789ABCDF0h. The 32-bit form behaves analogously at 31 and 32.

| CL (decimal) | RAX (hex) | SF | CF |
| ---: | --- | ---: | ---: |
| 63 | 0123456789ABCDF0 | 0 | 0 |
| 64 | 8123456789ABCDF0 | 1 | 1 |
| 255 | 8123456789ABCDF0 | 1 | 1 |

<a name="sdm-28"></a>

## BSF and BSR set PF from the bit index on both test CPUs

[Vol. 2A, p. 3-107](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=225)
and [p. 3-109](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=227)
define PF from the parity of the source. Footnote 2 describes older
processors leaving PF unchanged.

Start with PF clear and EBX = 1. Run `BSF EAX, EBX` (0F BC C3) or
`BSR EAX, EBX` (0F BD C3) and read RFLAGS immediately with PUSHFQ.
On the Xeon and Threadripper, EAX becomes 0 and PF becomes 1. The
source has one bit set, so source parity and preservation both predict
PF = 0. With EBX = 2 the index becomes 1 and PF becomes 0. Both results
agree with even parity of the index. APM Vol. 3 pp. 123–124 leaves PF
undefined.

**Question for Intel.** Should PF be specified in terms of the bit
index for nonzero sources, or left undefined? What does PF report on
a zero source, which produces no index?

<a name="sdm-29"></a>

## The CMOVG r64 row combines two mode columns

[Vol. 2A, p. 3-157](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=275)
puts “V/N.E.” in the 64-bit column and “N/A” under compatibility and
legacy modes for REX.W + 0F 4F /r. The identical CMOVNLE encoding on
[p. 3-158](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=276)
gives “Valid” and “N.E.” in separate columns. Those entries fit CMOVG
as well. Both names select ZF = 0 and SF = OF. The
[comparison tests](../kvm/kvm-tests-misc.cpp) include 48 0F 4F C1 and
48 0F 4F 07 with all eight assignments to those three flags in 64-bit mode.

<a name="sdm-30"></a>

## The CMP real-mode list omits the LOCK exception

[Vol. 2A, p. 3-162](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=280)
lists only #GP and #SS under real-address mode. The
[LOCK rules](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=683)
on pp. 3-565–566 prohibit LOCK with CMP in every mode. The list for CMP
should also give #UD in real mode, as it does for protected, virtual-8086
and 64-bit modes. The LOCK description and protected-mode exception list
both spell CMPXCHG8B as CMPXCH8B.

<a name="sdm-31"></a>

## CMPccXADD uses CS in its flag list and inconsistent mode marks

[Vol. 2A, p. 3-166](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=284)
lists CS among the flags set by the comparison. CF is the carry flag
used by CMPBXADD and CMPBEXADD on p. 3-163. CS is a segment register.
The footnote prints the excluded ModR/M.mod value as 011B. The two-bit
field is 11B, as in the opcode column.

[Table 2-31, p. 2-36](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=66)
marks #AC in virtual-8086, protected and compatibility modes as well as
64-bit mode. The same table and all 32 opcode rows restrict the
instruction to 64-bit mode. Should the #AC row only mark 64-bit mode?
The available processors lack CMPCCXADD, so their #UD cannot distinguish
these conditions on a CPU that implements the feature.

<a name="sdm-32"></a>

## ARPL reads the first operand before a possible update

The MR row on [Vol. 2A, p. 3-75](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=193)
marks ModRM:r/m as write-only. The comparison needs the original
destination RPL, even if the selector remains unchanged. Mark operand 1
as read/write. For example, with CX = 3, ARPL AX,CX sets ZF for AX =
1234h and clears it for AX = 1237h. Both cases end with AX = 1237h.

[Page 3-76](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=194)
lists #GP for a destination in a non-writable segment. On both hosts
in 32-bit compatibility mode, with read-only DS and CX = 3, `63 0F`
raises #GP(0) for [EDI] = 0 but completes with ZF cleared for [EDI] = 3.
Does the write permission check apply only when the RPL changes?

<a name="sdm-33"></a>

## MPX operand fields and memory transfers

* [BNDCL, p. 3-90](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=208)
  and [BNDCU/BNDCN, p. 3-92](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=210)
  mark ModRM:reg as a write. The operations read the bound and can
  update BNDSTATUS. They leave the bound register intact.
* Throughout pp. 3-90–104 the #UD checks for BND4 and higher refer to
  ModRM.r/m. The bound register is in ModRM.reg, extended by REX.R in
  64-bit mode. Only the register-to-register BNDMOV forms also encode
  a bound register in r/m. For example, the r/m field of
  [BNDLDX, p. 3-94](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=212)
  selects the SIB byte for a memory operand.
* [BNDMOV, p. 3-99](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=217)
  describes all moves as 128-bit. The table, Figure 3-5 and the
  operations on p. 3-100 show a 64-bit memory transfer outside 64-bit
  mode, comprising two dwords.
* [BNDSTX, p. 3-102](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=220)
  allows partial updates of the bound register on memory faults, as
  does BNDLDX. BNDSTX reads that register. Does this caveat concern
  partial writes to the bound table entry instead?

These observations concern the text. The test CPUs lack MPX.

<a name="sdm-34"></a>

## BOUND compares the index directly with the inclusive upper bound

The description on [Vol. 2A, p. 3-105](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=223)
adds the operand size in bytes to the upper bound. The operation on
the same page and AMD APM Vol. 3 p. 121 use the upper bound directly.

In a 32-bit compatibility segment, place signed bounds −3 and 2 at
[EDI]. Use `66 62 07` for two words or `62 07` for two dwords.
Both hosts accept index 2 and raise #BR at BOUND for index 3 in
[the KVM tests](../kvm/kvm-tests-compat.cpp). The description should
omit the addition.

There are two further questions about the memory reads.

* Does address size apply separately to each bound? With 16-bit
  addressing, both hosts read two words from SS:FFFEh and SS:0000h
  in 16-bit protected and virtual-8086 modes. For dwords they use
  SS:FFFCh and SS:0000h. A single lower bound crossing the SS limit
  raises #SS(0).
* May the processor report #BR before reading the upper bound? Let
  [EDI] hold −3 and the index be −4. If only the upper bound touches
  an unmapped page, the Xeon gives #BR while the Threadripper gives
  #PF. With index −3 both hosts give #PF. This holds for both widths
  and every split within the upper bound.

<a name="sdm-35"></a>

## CLFLUSHOPT wording and executable segments for CLWB

The speculative fetching paragraph of [Vol. 2A, p. 3-146](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=264)
twice names CLFLUSH. Both occurrences appear to refer to CLFLUSHOPT.
The wording matches the corresponding paragraph on p. 3-144. This
distinction matters because the two instructions have different
ordering rules in the following paragraphs.

[CLFLUSH, p. 3-144](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=262)
and CLFLUSHOPT explicitly allow references through execute-only code
segments. [CLWB, p. 3-154](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=272)
specifies the permission checks of a byte load without this exception.
AMD APM Vol. 3, p. 154 extends the permission to CLWB too.

In a 32-bit compatibility code segment with type 8h and EDI = 11000h,
both KVM hosts completed `2E 66 0F AE 37` (CLWB through CS) and the
corresponding CLFLUSH and CLFLUSHOPT. An ordinary `2E 8A 07` byte load
raised #GP(0). The [tests](../kvm/kvm-tests-system.cpp) check the saved
RIP at the access or the following UD2. Should CLWB list the same
execute-only segment exception as CLFLUSH and CLFLUSHOPT?

<a name="sdm-36"></a>

## CLRSSBSY uses an uninitialized success result and always clears SSP

The operation on [Vol. 2A, p. 3-150](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=268)
sets `invalid_token` only on failure and reads it to compute CF even on
success. Initialize it to zero before comparing the token. The stated
flag effects require CF = 0 on success.

The same operation clears SSP even on failure. The description only
discusses SSP after clearing the busy bit. AMD APM Vol. 3, pp. 386–387
preserves SSP on failure. Is the unconditional clear intentional on Intel?
Tests with CET disabled can establish #UD but cannot resolve the SSP rule.

<a name="sdm-37"></a>

## The /is4 register field depends on the mode

[Vol. 2A §2.3.9, p. 2-19](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=49)
names PBLENDVB among the VEX forms and gives bits 7:4 for the third
source. The legacy PBLENDVB has an implicit XMM0 mask. The VEX form
is VPBLENDVB. In 32-bit mode all three instructions ignore bit 7,
as specified under [/is4 on p. 3-4](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=104)
and in the descriptions of [VBLENDVPD](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=200),
[VBLENDVPS](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=202)
and [VPBLENDVB](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=239).
For example, `C4 E3 71 4A C2 BF` selects XMM3 in compatibility mode
and XMM11 in 64-bit mode. The [mask tests](../kvm/kvm-tests-avx-vex.cpp)
cover both vector lengths and all three opcodes.

<a name="sdm-38"></a>

## Blend element sizes and intrinsic return types

The descriptions of [BLENDPD, p. 3-78](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=196)
and [BLENDPS, p. 3-80](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=198)
associate a mask bit with a word. Each bit actually controls a qword
for PD or a dword for PS. The stated four and eight bits apply to
YMM operands. XMM operands use only the low two and four bits.
[BLENDVPS, p. 3-84](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=202)
also calls a destination element a quadword. Its operation selects
each dword independently, as in APM Vol. 4 p. 79.

The VBLENDVPD intrinsic entries on [p. 3-83](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=201)
give `__m128` and `__m256` as return types. The legacy entry on the
same page gives the correct `__m128d` for `_mm_blendv_pd`.
`_mm256_blendv_pd` returns `__m256d`. G++ 13.3 with `-mavx` rejects
both printed VEX types when returning the intrinsic result directly
from a wrapper with that type.

<a name="sdm-39"></a>

## BT with a 16-bit operand uses four bits of the immediate

[Vol. 2A, p. 3-112](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=230)
describes how an assembler can split a large immediate bit offset between
the displacement and the immediate. It gives three low bits for the
16-bit form. A word has 16 bit positions, which require four bits, as in
[Table 3-2](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=112)
and APM Vol. 3 p. 126.

For example, with the word 0100h at RDI, `66 0F BA 27 F8` selects
bit 8 and sets CF. Three bits would select bit 0 and clear CF.
The same rule applies to BTC, BTR and BTS with a word operand.

<a name="sdm-40"></a>

## CALL stack space and fault order for a target outside CS

The 32-bit far CALL in real-address and virtual-8086 mode on
[Vol. 2A, p. 3-127](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=245)
checks for six bytes of stack space. Its two pushes require eight
bytes because CS occupies a padded dword. The real-address and
virtual-8086 exception lists on
[p. 3-136](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=254)
omit #SS.

In virtual-8086 mode, set CS = 2000h, SS = 3000h and SP = 6. Execute
`66 9A 08 01 00 00 00 20` at IP = 0100h. On both hosts the first push
writes 00002000h at SS:0002h. The second would span FFFEh through
10001h, and #SS(0) saves the original SP and faulting IP. SP = 8
succeeds and leaves 00000108h and 00002000h at SS:0000h and SS:0004h.
The [monitor tests](../kvm/test-vm86.cpp) also exercise 16-bit
protected mode.

The near CALL operations on
[pp. 3-125–126](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=243)
check the CS limit before pushing. The [compatibility tests](../kvm/kvm-tests-encoding.cpp)
run `E8 10 00 00 00` at EIP = 1000Ch with CS.limit = 10020h.
Both CPUs raise #GP(0) for target 10021h. The Xeon leaves 10011h
in the return slot. The Threadripper leaves it untouched. Both report
a stack #PF instead when ESP = 8 and the first page is absent.
With a direct far CALL to an equivalent segment and offset, both
leave the frame written on #GP(0).

**Question for Intel.** Which stack writes and fault priorities
are guaranteed when the target is outside the code segment?

<a name="sdm-41"></a>

## Floating-point NLE and GT differ on NaNs

The emulation advice under [CMPPD, p. 3-170](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=288),
[CMPPS, p. 3-176](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=294),
[CMPSD, pp. 3-185–186](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=303)
and [CMPSS, p. 3-190](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=308)
suggests replacing GT by NLE. This works only for ordered operands.
With a QNaN and positive infinity, both CPUs gave FFFFFFFFh for
VCMPSS with predicate 06h (NLE_US) and zero with 0Eh (GT_OS), as
in Table 3-8. Swapping the operands and using LT_OS works in both
cases. The same sections also assume that a subsequent computation
on an all-ones result cannot raise an exception. Such a mask is a
QNaN and can still signal invalid in COMISS or COMISD.

The intrinsic return types for VCMPPD on [pp. 3-173–174](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=291)
are missing a final `d`. With G++ 13.3 and `-mavx`, the types are
`__m256d` for `_mm256_cmp_pd` and `__m128d` for `_mm_cmp_pd`.

<a name="sdm-42"></a>

## Scalar VCMP writes one opmask bit and clears the other 63

[CMPSD, p. 3-185](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=303)
and [CMPSS, p. 3-189](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=307)
give the cleared range as MAX_KL−1 through 128. The operation on
pp. 3-188 and 3-192 and the APM Vol. 4 pp. 89 and 93 give bits
63 through 1. Both hosts produced zero in the entire register for
an ordered GT comparison on a QNaN with the destination preset to
all ones. The immediate descriptions should also group EVEX with
VEX for the five-bit predicate, as the opcode tables do.

<a name="sdm-43"></a>

## COMISD and COMISS read both explicit operands

Both encoding tables on [p. 3-199](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=317)
and [p. 3-201](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=319)
mark ModR/M.reg as written. This register supplies the first source
in all three encodings. Both XMM operands stay unchanged. The COMISS
description also calls the inputs quadwords. Its operation uses bits
31 through 0, as in APM Vol. 4 p. 100. With positive zeros in the low
dwords and SNaNs in the next dwords, both hosts set ZF and left
MXCSR.IE clear. The [comparison tests](review-compare.md) include
a four-byte COMISS operand immediately before an unmapped page.

<a name="sdm-44"></a>

## A first-iteration fault can clear upper halves under addr32 REP

[Vol. 2B, p. 4-564](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=572),
[p. 4-566](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=574)
and [p. 4-568](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=576)
describe register updates after each iteration. The [zero-count
observation](#sdm-04) also applies on the Xeon in KVM when the very
first memory access faults.

Start with ECX = 1 and nonzero upper halves in the count and index
registers. Use 67h, F3h and an unmapped page for the operand that
faults. Use a mapped source for MOVSB and CMPSB. The saved ECX,
ESI and EDI retain their low 32 bits. On the Xeon the upper half of
RCX clears for MOVSB, STOSB, LODSB, CMPSB and SCASB. MOVSB also
clears the upper halves of RSI and RDI, and STOSB clears that of RDI.
INSB and OUTSB preserve all three registers. On the Threadripper
all seven forms preserve the upper halves.

The REPE and REPNE restart paragraphs also say CMPS and SCAS do
not use EFLAGS as input. Both instructions read DF. The restart
argument works for the arithmetic flags.

**Question for Intel.** Which upper halves may change on a fault
before the first iteration completes? Should the restart text refer
specifically to arithmetic status flags?

<a name="sdm-45"></a>

## CMPXCHG omits RAX from the ZF description

The flags paragraph on
[Vol. 2A, p. 3-195](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=313)
lists AL, AX and EAX. The [opcode table and operation](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=312)
also cover RAX. The final assignment to DEST on failure can be
misread as an ordinary register write. With EAX unequal to EBX and
the upper half of RBX nonzero, both KVM hosts preserve that half on
`CMPXCHG EBX, ECX`. Writing EBX to itself would clear it.

**Suggested correction.** Include RAX in the ZF description and
restrict the explicit failed-comparison writeback to memory.

<a name="sdm-46"></a>

## CMPXCHG16B flags, operand size and missing-feature exception

[Vol. 2A, p. 3-197](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=315)
describes ZF using EDX:EAX alone. The wide branch compares RDX:RAX.
Each inner comparison also has a surplus FI. The guard uses an
effective operand size of 64 for CMPXCHG16B while
[the preceding description](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=314)
calls its operation size 128. AMD APM Vol. 3, p. 169 distinguishes
the effective operand size from the memory width.

[Vol. 2A, p. 3-198](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=316)
lists missing CX16 under #GP(0). [AMD APM Vol. 3, p. 170](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=1497)
specifies #UD. Both hosts have CX16, so these tests cannot decide the
missing-feature case.

**Question for Intel.** Is #GP(0) intended when CX16 is absent?
Please also distinguish the two register pairs and refer explicitly
to REX.W when selecting the 128-bit memory operation.

<a name="sdm-47"></a>

## CPUID reports the CLFLUSH line size in leaf 1

The platform-domain example in [Vol. 1, §21.1.4](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=440)
locates the line size in CPUID.00H:EBX[15:8]. That byte contains the
second letter of the vendor string. The field is CPUID.01H:EBX[15:8]
in units of eight bytes, as in [Table 21-8](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=447).
The Xeon returned 65h for the first byte field and 08h for the second,
giving a 64-byte line.

<a name="sdm-48"></a>

## CPUID places SYSCALL and SYSRET at bit 11

[Vol. 1, Table 21-1](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=441)
lists SYSCALL_SYSRET_64 at CPUID.80000001H:EDX[20].
[Table 21-90](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=526)
uses bit 11 and assigns bit 20 to Execute Disable, consistent with
APM Vol. 3 Appendix E, Fn8000_0001_EDX.

Run `mov eax,80000001h`, `xor ecx,ecx`, `cpuid` in 32-bit and 64-bit
Linux executables. The Xeon returned EDX = 2C100000h in compatibility
mode and 2C100800h in 64-bit mode. Only bit 11 changed. The Threadripper
returned 2FD3FBFFh in both modes.

<a name="sdm-49"></a>

## The Intel vendor string has a capital I in EDX

[Vol. 1, Table 21-4](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=445)
prints `inel` for CPUID.00H:EDX. The last letter is capital I, giving
`ineI` as shown just below the table. The Xeon returned 49656E69h.
In little-endian byte order, EBX, EDX and ECX spell `GenuineIntel`.

<a name="sdm-50"></a>

## The vector widths disagree in several packed conversion descriptions

* [Vol. 2A, p. 3-208](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=326)
  gives eight double results for EVEX.128 VCVTDQ2PD. Two signed dwords
  produce two doubles. The memory operand is eight bytes or one broadcast
  dword. The operation on p. 3-209 agrees.
* [Page 3-214](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=332)
  describes only 512-bit memory and broadcast vectors for EVEX VCVTPD2DQ
  and includes a ZMM destination. The three encodings read VL bits or a
  broadcast qword. VL of 128, 256 or 512 produces respectively 64, 128 or
  256 bits of results. The remaining destination bits are zero. The
  corresponding VCVTTPD2DQ paragraph on
  [p. 3-244](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=362)
  only mentions clearing from bit 256. Both operations clear from VL/2.
* The EVEX.512 VCVTPS2PD row on
  [p. 3-228](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=346)
  calls the broadcast `b32bcst` in the description. The operand column
  gives `m32bcst`.

Both hosts match the opcode tables and operations for these lengths,
including page-end inputs and initially all-one upper destination bits.
See [the conversion tests](../kvm/kvm-tests-avx-conv.cpp).

<a name="sdm-51"></a>

## VCVTPS2DQ and VCVTTPS2DQ use 16 memory iterations for every VL in the pseudocode

[Vol. 2A, p. 3-226](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=344)
and [p. 3-250](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=368)
compute KL = 4, 8 or 16, then loop through index 15 for a memory source.
Use KL−1 as in the register case. The EVEX description on p. 3-225 also
omits XMM and YMM forms.

With RDI pointing 16 bytes before an unmapped page, both hosts complete
`62 f1 7d 08 5b 07` and `62 f1 7e 08 5b 07`. Adding one to RDI gives #PF.
Changing `08` to `28` moves the boundary to 32 bytes. With a broadcast
crossing the page, setting only k1[KL] suppresses the access while
setting only k1[KL−1] gives #PF. See the `Conversion forms` and
`Conversion broadcasts` cases in [KVM](../kvm/kvm-tests-avx-conv.cpp).

<a name="sdm-52"></a>

## VCVTSI2SS has no writemask

[Vol. 2A, p. 3-238](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=356)
describes a masked write for EVEX VCVTSI2SS. Neither the operand table
nor the operation has a mask. APM Vol. 4, p. 132 fixes EVEX.aaa to 000.
Both hosts raise #UD for `62 f1 76 09 2a 07` (aaa = 1), even with RDI
pointing into an unmapped page. The corresponding aaa = 0 form reads
a dword and copies bits 127:32 from XMM1. Only the legacy form leaves
the upper three dwords of the destination XMM unchanged.

On p. 3-239 the VEX and EVEX conversions refer to `SRC` for the integer
input. Use `SRC2`, as in the register test for embedded rounding and
in VCVTSI2SD on p. 3-237.

<a name="sdm-53"></a>

## Several conversion pseudocode slices omit a closing bracket

[Vol. 2A, p. 3-213](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=331)
ends the last CVTDQ2PS and VEX.128 VCVTDQ2PS conversions with
`SRC[127z:96)`. Both take the fourth input dword, `SRC[127:96]`.
The VEX.256 case on the same page omits `]` for the fourth and eighth
dwords. The VEX.256 operations on pp. 3-210, 3-216, 3-221, 3-227,
3-230, 3-246 and 3-250 have the same missing bracket.

<a name="sdm-54"></a>

## The masked VCVTDQ2PD intrinsics for YMM results take four dwords

[Vol. 2A, p. 3-210](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=328)
gives `__m256i` as the last argument of `_mm256_mask_cvtepi32_pd` and
`_mm256_maskz_cvtepi32_pd`. The source is an XMM register or m128.
GCC 13 declares both with `__m128i` in `avx512vlintrin.h`.

On p. 3-213 the masked rounding name is missing `32` in
`_mm512_mask_cvt_roundepi32_ps`. On p. 3-241 the two vector arguments
of `_mm_maskz_cvt_roundss_sd` and `_mm_cvtss_sd` are both named `a`.
There is also no space between the return type and `_mm_cvtsd_ss`,
`_mm_cvtsi32_sd` and `_mm_cvtss_sd` on pp. 3-235, 3-237 and 3-241.

<a name="sdm-55"></a>

## DAA and DAS examples

The last example on [Vol. 2A, p. 3-258](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=376)
has AL = 2Eh and AF = CF = 0 before DAA. Adding 06h gives 34h.
The original AL was at most 99h and CF was clear, so the high
adjustment is skipped and CF is zero. Both hosts return OSZAPC =
X00100. The example gives X00101.

The [DAS example on p. 3-260](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=378)
labels the second instruction DAA. After 35h − 47h yields EEh
with AF and CF set, DAS subtracts 66h to get the listed 88h.
DAA would add 66h and give 54h.

<a name="sdm-56"></a>

## DEC and DIV use REX.B for extended registers

The [DEC](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=380)
and [DIV](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=382)
descriptions in Vol. 2A pp. 3-262 and 3-264 name REX.R. As in
[Group 2](#sdm-08), ModR/M.reg holds the opcode extension.
REX.B extends the register in ModR/M.r/m. Both hosts select ECX
for `44 FF C9` and `44 F7 F1`, and R9D for `41 FF C9` and `41 F7 F1`.

On p. 3-262 the restriction on DEC r16 and DEC r32 in 64-bit mode
applies to the short 48h–4Fh encodings. FF /1 still accepts word
and dword registers in that mode.

<a name="sdm-57"></a>

## DIV reads the divisor and takes the remainder of the original dividend

The operand encoding on [Vol. 2A, p. 3-264](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=382)
marks ModR/M.r/m as written. It supplies a read-only divisor.
On both hosts a page fault on `F7 37` has W/R = 0. The outputs
are implicit in Table 3-17 and APM Vol. 3 p. 180.

[Operation on p. 3-265](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=383)
writes the quotient before computing the remainder from the same
register pair at all four widths. With AX = 10 and CL = 3 (decimal),
`F6 F1` gives AL = 3 and AH = 1. A sequential evaluation would
use the new AX = 3 and give AH = 0. Compute both values before
writing either, also covering cases where SRC aliases the output.

The [real-address exceptions on p. 3-266](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=384)
list #GP for a null DS, ES, FS or GS selector. In real mode a segment
value of zero selects base zero. APM Vol. 3 p. 181 restricts this
null-segment fault to protected mode. On both hosts, real-mode DIV
with each of these segments set to zero read a divisor of 3 at
offset 2000h and divided 10 successfully at 8, 16 and 32 bits.

<a name="sdm-58"></a>

## VDIVPS lists four VDIVPD intrinsics

The VDIVPS intrinsic table on [Vol. 2A p. 3-272](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=390)
repeats the masked XMM and YMM entries from [VDIVPD, p. 3-269](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=387).
The VDIVPS names are `_mm_mask_div_ps`, `_mm_maskz_div_ps`,
`_mm256_mask_div_ps` and `_mm256_maskz_div_ps`. The vector arguments
and result use `__m128` or `__m256`. All four take `__mmask8`.
G++ 13.3 with `-O2 -mavx512f -mavx512vl` emits masked VDIVPS for
each, with zeroing for the two maskz forms.

<a name="sdm-59"></a>

## VDPPD and VDPPS source operands

The VEX.128 descriptions for [DPPD, p. 3-277](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=395)
and [DPPS, p. 3-279](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=397)
allow memory for the first source. The RVMI tables put that source
in VEX.vvvv. Only the second source (ModRM:r/m) can be memory.
The VEX.128 DPPS row also describes xmm1 and xmm2/mem as inputs to
`VDPPS xmm1, xmm2, xmm3/m128, imm8`. The inputs are xmm2 and xmm3/m128.

Both versions of `DP_primitive(SRC1, SRC2)` multiply elements of
`DEST` and `SRC`. Using the formal parameters would make the
non-destructive VEX behavior clear. The [Dot product tests](../kvm/kvm-tests-fp-edge.cpp)
use distinct registers and both initial fills for the destination.

<a name="sdm-60"></a>

## DPPS exception checks between reductions

The [DPPS operation, p. 3-280](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=398)
shows an exception check after each of the two pair sums and none
between the products and those sums. The Xeon Platinum 8562Y+ and
Threadripper 7980X check the products first, then both pair sums
together, then the final sum.

For `66 0F 3A 40 C2 FF`, set all four multipliers in XMM2 to 1.
In XMM0 use two maximum positive finite floats, +infinity and
−infinity, in order from low to high. The low pair overflows and the
high pair raises invalid. Both hosts raise #XM and preserve XMM0.

| Initial MXCSR | Saved MXCSR | Newly set flags |
| --- | --- | --- |
| 1B80h | 1B89h | IE and OE |
| 1B00h | 1B01h | IE |

A trap immediately after the low pair would miss IE in both cases.
With invalid unmasked, IE prevents the low pair from reporting OE.
For a separate product check, multiply the smallest normal by 0.5
in element zero and use 1 × 1 elsewhere. At MXCSR 1680h both hosts
trap at 1690h. The tiny product raises UE before adding it to 1 can
raise DE. See the [pair and product exception tests](../kvm/kvm-tests-fp-edge.cpp).

<a name="sdm-61"></a>

## Dot product NaN propagation depends on both masks

The [DPPD](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=395)
and [DPPS](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=397)
descriptions promise at least one NaN in the destination when a
source or calculation has a NaN. This needs two qualifications.
A NaN in an excluded product has no effect. An empty output mask
writes only positive zeros even if an enabled product produced a
NaN and set IE. With a signaling NaN only in element zero, the
[Dot product tests](../kvm/kvm-tests-fp-edge.cpp) exercise the first
case with imm8=EEh and the second with imm8=10h and invalid masked.
Unmasking invalid in the latter case raises #XM.

<a name="sdm-62"></a>

## ENDBR32 leaves its mode condition open

The first IF in [ENDBR32, p. 3-287](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=405)
opens two parentheses after the enable check and closes one. The
description requires both the enable check and a mode other than
64-bit mode.

**Suggested correction.** Close the outer disjunction as well,
giving `EndbranchEnabled(CPL) & (IA32_EFER.LMA = 0 | (IA32_EFER.LMA = 1 & CS.L = 0))`.

<a name="sdm-63"></a>

## ENQCMD and ENQCMDS read the register that holds the ES offset

[ENQCMD, p. 3-289](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=407)
and [ENQCMDS, p. 3-292](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=410)
mark ModRM:reg as written and list only r32/r64 in the opcode rows.
The descriptions read this register to form the destination address
in ES. The width footnotes include a 16-bit address size. The flags
paragraphs on [p. 3-290](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=408)
and [p. 3-293](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=411)
describe ZF and say that all other flags are cleared.

On Xeon Platinum 8562Y+ in KVM, ENQCMDS to ordinary RAM returned
retry with the offset register and DF unchanged. In compatibility
mode with ES.base = 11001h, AX = 007Fh and EAX[31:16] = FFFFh,
`67 F3 0F 38 F8 05` completed. With AX = 0080h it raised #GP.
The guest lacked a valid PASID for an ENQCMD completion.

**Suggested correction.** List r16/r32/r64 and mark the register
as read. Specify that the other *arithmetic* flags are cleared.

<a name="sdm-64"></a>

## ENQCMD and ENQCMDS omit the sense of the 64-bit feature check

The 64-bit #UD entries for [ENQCMD, p. 3-291](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=409)
and [ENQCMDS, p. 3-294](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=412)
give the feature bit without a comparison. The protected-mode and
real-address entries explicitly test for zero. In 64-bit KVM runs,
both opcodes gave #UD on the Ryzen Threadripper 7980X without
ENQCMD. On the Xeon with ENQCMD, ENQCMDS to RAM completed and
ENQCMD with IA32_PASID.Valid clear gave #GP.

**Suggested correction.** Use `CPUID.07H.00H:ECX.ENQCMD[29] = 0`
in both entries. See the [enqueue command checks](review-emms.md).

<a name="sdm-65"></a>

## ENTER uses the operand width for BP and the stack address width for SP

[Vol. 2A, p. 3-297](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=415)
assigns `FrameTemp[15:1]` to BP. This leaves out bit 0. A word copy
needs bits 15 through 0, including the low bit of an odd frame pointer.
The 64-bit mode branch assigns RBP even with a 16-bit operand, whereas
[the description](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=413)
says the operand size controls the transfer and discusses preserving the
high bits on a 66H ENTER.

The same pseudocode makes the allocation depend on operand size outside
64-bit mode. APM Vol. 3 p. 183 separates the widths with `RBP.v` for
the frame pointer and `RSP.s` for the allocation. Both hosts follow
that distinction. For example, in 32-bit compatibility mode with
ESP = 11003h, `67 66 C8 02 10 00` checks a write at FFFFh after
the push and allocation. A subtraction into SP alone would check
1FFFFh. With the page below 10000h unmapped, both hosts give #PF.

<a name="sdm-66"></a>

## ERETU mode availability and the ERETS stack checks

[Vol. 2A, p. 3-301](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=419)
marks ERETU valid in compatibility and legacy modes. The description
requires 64-bit mode, the operation raises #UD when CS.L is clear,
and [pp. 3-303–304](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=421)
specify #UD in each other mode. The table appears to need “Invalid”,
as for ERETS. The mode to which ERETU returns can be compatibility mode.

In [ERETS, p. 3-298](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=416),
the comparison of tempSS against the current SS selector ends with an
extra `OR` immediately before `THEN #GP(0)`. The regular-stack checks
already account for the corresponding #GP(0) conditions on p. 3-300.

<a name="sdm-67"></a>

## VEXTRACTPS rejects VEX.L = 1

The additional exceptions on
[Vol. 2A, p. 3-306](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=424)
say #UD for VEX.L = 0. This is reversed relative to the VEX.128 row
and description on [p. 3-305](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=423)
and APM Vol. 4 pp. 170–171. Both hosts execute `C4 E3 79 17 C8 FC`
and raise #UD for `C4 E3 7D 17 0F 00` with the destination unmapped,
before a store can raise #PF.

<a name="sdm-68"></a>

## Pending x87 exceptions are missing from several instruction entries

The mode exception lists for [F2XM1](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=425),
[FABS](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=427),
[FCHS](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=436)
and [FCMOVcc](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=441)
omit #MF. For FADD, FBLD, FBSTP, FCOM, FDIV, FDIVR and FICOM, only
the 64-bit lists on pp. 3-313, 315, 317, 326, 335, 338 and 341
mention #MF. The compatibility lists inherit the omission from
protected mode. Compare the entry for [FCOS](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=449)
and the pending-exception rows in APM Vol. 5 pp. 218–251.

With CR0.NE set, restore an unmasked invalid exception with FRSTOR.
In 64-bit and compatibility mode on both hosts, F2XM1, FABS, FCHS
and FCMOVB all fault with #MF, even with CF clear for FCMOVB.
FADD, FBLD, FBSTP, FCOM, FIDIV, FIDIVR and FICOM also give #MF
when their memory operand is unmapped. FNCLEX clears the exception
and the WAIT in FCLEX takes #MF. See the [pending cases](../kvm/kvm-tests-x87-cc.cpp).

**Question for Intel.** Should the entries list the pending-exception
condition for all modes where #MF delivery is enabled?

<a name="sdm-69"></a>

## FBSTP describes a segment-register load in a store exception

The first protected-mode #GP(0) condition for [FBSTP](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=435)
on p. 3-317 concerns loading a selector into a segment register.
FBSTP stores a packed BCD value to memory. APM Vol. 5 p. 228
identifies the relevant condition as a destination in a nonwritable
segment.

With a readable, nonwritable 16-bit code segment at CPL 3 and
DI = 0400h, both hosts allow FBLD CS:[DI] (`2E DF 25`) and raise
#GP(0) for FBSTP CS:[DI] (`2E DF 35`) with ST(0) = +1.

**Question for Intel.** Should the entry refer to the segment used
for the destination?

<a name="sdm-70"></a>

## FCMOVcc links the feature check to COMISS

The CPUID paragraph on [Vol. 2A, p. 3-322](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=440)
points to COMISS. The features named in the same paragraph are CMOV
and FPU, reported in CPUID.01H:EDX bits 15 and 0. The first paragraph
also has “mnemonic os” in place of “mnemonic is”.

**Suggested correction.** Link to the CPUID feature table and correct
the typo.

<a name="sdm-71"></a>

## FUCOMI pseudocode sends ordered values to the invalid case

In the Operation on [Vol. 2A, p. 3-328](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=446)
the FUCOMI/FUCOMIP block tests for a quiet NaN with no signaling
NaN or unsupported operand. The unconditional ELSE then raises #IA.
Ordinary finite operands also reach that ELSE. The comment on the
ELSE, the Description on p. 3-327 and APM Vol. 5 pp. 319–320 limit
invalid operands to signaling NaNs and unsupported encodings.

After FNINIT, load +3 then −7. On both hosts, FUCOMI ST(0), ST(1)
(`DB E9`) sets CF, clears the other five arithmetic flags and leaves
FSW at 3000h with IE clear.

**Suggested correction.** Guard the invalid case explicitly with a
test for a signaling NaN or unsupported operand.

<a name="sdm-72"></a>

## FDIV and FDIVR need a numerator condition for zero divide

The Operation on [p. 3-334](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=452)
and [p. 3-337](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=455)
raises #Z whenever the divisor is zero. Tables 3-26 and 3-27 on
the same pages require a finite, nonzero numerator. The #Z entries
on pp. 3-335 and 3-338 exclude a zero numerator but still admit infinity.

Start with FNINIT and divide each numerator by +0. Load the numerator
then +0 for `DE F9` (FDIVP), or +0 then the numerator for `DE F1`
(FDIVRP). Read FSW with FNSTSW before any waiting instruction.
Both instructions on both hosts give these results.

| Numerator | FCW = 037Fh | FCW = 037Ah |
| --- | --- | --- |
| +0 or signaling NaN | 3801h | B081h |
| +1 | 3804h | B084h |
| +∞ or quiet NaN | 3800h | 3800h |

With invalid and zero divide unmasked, TOP stays at 6 on either
exception. In the other cases TOP advances to 7.

**Suggested correction.** Apply the numerator restrictions from the
tables and make the pop conditional on completion.

<a name="sdm-73"></a>

## FISTTP has inconsistent exception lists across modes

[Vol. 2A, pp. 3-350–351](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=468)
lists #UD for a CPU without SSE3 and for LOCK in protected, real and
virtual-8086 modes. In the 64-bit list, the LOCK line appears under
#AC and the SSE3 check is missing. Only the 64-bit list mentions a
pending x87 exception. APM Vol. 5 pp. 261–262 includes the SSE3
requirement and pending #MF in all its mode columns.

**Question for Intel.** Should the 64-bit list have a separate #UD row
for both conditions and the other modes include pending #MF?

<a name="sdm-74"></a>

## FPATAN can return the signed π endpoint

[Vol. 2A, p. 3-364](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=482)
gives a strict magnitude bound of π. Table 3-32 includes ±π when X is
−0 and Y is ±0. The Operation on p. 3-365 uses a one-argument arctangent
of a ratio, which loses quadrant and signed-zero information.

Starting from FNINIT, load Y = +0 or −0, then X = −0. On both hosts
FPATAN produces +π or −π rounded to extended precision, respectively
(significand C90FDAA22168C235h, biased exponent 4000h). FSW is 3A20h
in both cases, with precision set and invalid clear.

**Question for Intel.** Should the Description include the endpoints
and the Operation use the two-argument arctangent of Y and X?

<a name="sdm-75"></a>

## A remainder's magnitude does not determine C2

[Vol. 2A, pp. 3-366–369](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=484)
describes a completed FPREM1 reduction as producing a remainder strictly
below half the modulus. That excludes a tie. Both FPREM and FPREM1 can
also produce zero on a partial step.

After FNINIT, load the divisor, then the dividend. Both hosts agree on
these results after one instruction, before popping either register.

| Instruction | Dividend | Divisor | Remainder | FSW |
|---|---:|---:|---:|---:|
| FPREM1 | 5 | 2 | 1 | 7000h |
| FPREM | 2⁶⁴ | 1 | 0 | 3400h |
| FPREM1 | 2⁶⁴ | 1 | 0 | 3400h |

The first row has C2 clear and an even quotient of 2. Both zero results
have C2 set, as predicted by the exponent difference in Operation.

**Question for Intel.** Could both descriptions use the exponent
difference to explain C2 and explicitly allow half-modulus ties for
FPREM1?

<a name="sdm-76"></a>

## FPTAN and FSINCOS omit the lower bound and mislabel the stack results

The Operations for [FPTAN, p. 3-371](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=489)
and [FSINCOS, p. 3-383](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=501)
test only the upper bound of +2⁶³. Their C2 definitions use both
bounds, as does FSIN on p. 3-380. Table 3-35 labels the tangent as
ST(0), and Table 3-38 labels the cosine ST(1) and the sine ST(0).

Start with FNINIT and one FLD of −2⁶³. On both hosts either instruction
leaves FSW = 3C00h, with C2 set, TOP still 7 and ST(0) unchanged. For
an input of −0 each instead leaves FSW = 3000h, ST(0) = +1 and
ST(1) = −0. The push puts the tangent or sine in ST(1).

**Question for Intel.** Should the finite-input test be −2⁶³ < ST(0) <
+2⁶³ and the tables use stack indices after the push?

<a name="sdm-77"></a>

## FSCALE can signal invalid operation on zero and infinity

[Vol. 2A, pp. 3-378–379](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=496)
shows NaN results in Table 3-36 for zero scaled by +∞ and infinity
scaled by −∞. The #IA row only mentions signaling NaNs and unsupported
formats. APM Vol. 5 p. 295 has the same omission.

With FNINIT followed by two loads and FSCALE, both hosts produce the
indefinite NaN and FSW = 3001h for ST(0) = +0, ST(1) = +∞ and also
for ST(0) = +∞, ST(1) = −∞. Bit 0 records the invalid operation.

**Question for Intel.** Should the #IA row include both combinations
and the table identify the NaN as the masked response?

<a name="sdm-78"></a>

## The x87 store exception lists do not distinguish waits and modes

Only the 64-bit lists on [Vol. 2A, pp. 3-387–393](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=505)
mention #MF for a pending exception. The same omission affects FSUB
and FSUBR on [pp. 3-396 and 3-399](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=514).
FST, FSTP and the subtraction instructions wait for pending exceptions
in all modes. FSTCW, FSTENV and FSTSW instead have a separate WAIT
instruction. The no-wait forms of the latter three do not check for
pending exceptions.

**Question for Intel.** Could the tables list #MF consistently across
modes and attribute it to WAIT where appropriate? See also
[SDM-73](#sdm-73) and the [control-store tests](../kvm/kvm-tests-x87-cc.cpp).

<a name="sdm-79"></a>

## FNSTENV also changes the live control word

The opcode table and description on [Vol. 2A, p. 3-390](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=508)
mask all x87 exceptions after FSTENV and FNSTENV. The Operation ends
after copying the opcode to the image. A translation of just those
assignments leaves the live exception masks unchanged.

Both hosts saved FCW = 037Bh and FSW = B884h in VM86 after an unmasked
divide by zero. Immediately after FNSTENV the live FCW was 037Fh and
FSW was 3804h. The saved words retain the original masks and summary.

**Question for Intel.** Should the Operation set FCW bits 5:0 and
update the live summary and busy bits after a successful store?

<a name="sdm-80"></a>

## FUCOMPP needs two pops and a separate unordered case

The Operation on [Vol. 2A, p. 3-403](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=521)
has one pop for FUCOMP and one for FUCOMPP. The opcode table and
description on p. 3-402 give FUCOMPP two pops, as does AMD APM
Vol. 5 p. 317. Also, the test for a quiet NaN follows the ordered
comparison unconditionally. Ordinary finite inputs would reach the
invalid-operation branch.

After FNINIT, FLDPI, FLD1 and FUCOMPP, both hosts finish with TOP
back at zero, all registers empty and IE clear. This is separate from
the unmasked comparison question in [SDM-02](#sdm-02).

**Question for Intel.** Could the NaN and unsupported-format logic
be scoped to the unordered case and the second pop added for FUCOMPP?

<a name="sdm-81"></a>

## FXRSTOR bit numbering and FXSAVE area bounds

[Vol. 2A, p. 3-409](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=527)
numbers the reserved upper bits of MXCSR through bit 32. The field has
32 bits numbered 0 through 31, as shown in Table 3-45 on p. 3-412.
The 64-bit arm of the Operation also omits the assignment before the
load.

**Question for Intel.** Should the upper bound be 31 and the load use
the same assignment as the non-64-bit arm?

The real-mode and VM86 exceptions on
[pp. 3-410](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=528)
and [3-418](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=536)
specify #GP for a part of the operand outside offsets 0 through FFFFh.
On both hosts, in VM86 and 16-bit protected mode, an aligned image
beginning at DI = FFF0h succeeds. The MXCSR field at displacement
24 uses DS:0008h. With the address-size override and EDI = 0000FFF0h,
the access instead faults with #GP(0). The [tests](../kvm/test-vm86.cpp)
compare all application memory and live x87 state.

**Question for Intel.** Should the description say that the effective
address size applies to each component before segment checks?

<a name="sdm-82"></a>

## FYL2X and FYL2XP1 exception lists omit invalid products

Tables 3-50 and 3-51 on [Vol. 2A, pp. 3-422–425](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=540)
distinguish invalid operation from division by zero more precisely than
the exception lists. Start with FNINIT, load Y then X, execute the
instruction and read FNSTSW AX. Both hosts gave the following results.

| Instruction | X | Y | Result | FSW |
|---|---|---|---|---|
| FYL2X | −∞ | 1 | indefinite | 3801h |
| FYL2X | ±0 | 0 | indefinite | 3801h |
| FYL2X | ±0 | 1 | −∞ | 3804h |
| FYL2X | ±0 | +∞ | −∞ | 3800h |
| FYL2X | 1 | +∞ | indefinite | 3801h |
| FYL2X | +∞ | 0 | indefinite | 3801h |
| FYL2XP1 | ±0 | +∞ | indefinite | 3801h |

**Question for Intel.** Could the #IA lists include the invalid
products and negative infinity for FYL2X? Could the #Z entry for
FYL2X restrict Y to finite nonzero values?

<a name="sdm-83"></a>

## GFNI affine source numbering changes with the encoding

The descriptions on [p. 3-426](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=544)
and [p. 3-429](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=547)
put the data bytes in operand 1 and the matrices in operand 2.
These are the legacy operand numbers. For VEX and EVEX, operand 1
is the destination, operand 2 supplies the bytes through vvvv and
operand 3 supplies the matrices through ModR/M.r/m. Both CPUs agree
with the encoding tables for distinct operands and for a destination
that overwrites the matrices.

<a name="sdm-84"></a>

## The EVEX inverse affine byte loop belongs inside the qword loop

On [p. 3-427](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=545)
the loop over bytes has the same indentation as the loop over qwords,
and the assignment calls the byte helper eight times with the same
arguments. The corresponding operation on p. 3-430 shows the intended
nesting. Each selected byte uses the matrix from its own qword, or
the one broadcast matrix. The helper already computes all eight bits.
See [the GFNI tests](review-horizontal.md) with differing qwords.

<a name="sdm-85"></a>

## The first source of VHADD and VHSUB is always a register

The VEX.128 prose on [p. 3-434](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=552),
[p. 3-437](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=555),
[p. 3-443](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=561)
and [p. 3-446](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=564)
allows a memory operand as the first source. The RVM encoding
tables assign the first source to VEX.vvvv and the second source
to ModR/M.r/m. Only the latter can be memory. Both 128-bit and
256-bit forms place the first source's results in the low half of
each 128-bit lane, as in APM Vol. 4 pp. 181–190.

<a name="sdm-86"></a>

## Horizontal arithmetic alignment depends on the encoding

The exceptions on [p. 3-434](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=552),
[p. 3-438](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=556),
[p. 3-443](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=561)
and [p. 3-447](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=565)
require 16-byte alignment without distinguishing legacy SSE and VEX.
Table 2-19 on p. 2-27 limits this #GP to legacy SSE. With the
default MXCSR on both hosts, unaligned HADDPD, HADDPS, HSUBPD and
HSUBPS faulted. The same addresses worked in all eight VEX forms.
The VEX.256 pseudocode also omits clearing the destination above
bit 255, which both hosts do.

<a name="sdm-87"></a>

## HADD operand order can affect the selected NaN

The operations on [p. 3-434](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=552)
and [p. 3-438](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=556)
add the high element of each pair first. Figures 3-12 through 3-15
show the low element first. Addition is commutative for the numeric
results here, but the order can select a different NaN. With low
element 7FC00001h and high element FFC00002h, HADDPS produced
7FC00001h on both hosts. HADDPD likewise chose 7FF8000000000001h
over FFF8000000000002h. This observation does not establish a
portable guarantee about NaN payload selection.

<a name="sdm-88"></a>

## LOCK HLT in real mode

The real-address exception list on [Vol. 2A, p. 3-439](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=557)
says “None”. HLT is absent from the list of instructions that accept
LOCK. In separate real-mode KVM guests on both hosts, F4h and
66h F4h halted at the following IP. F0h F4h reached the handler
for vector 6 (#UD).

<a name="sdm-89"></a>

## HRESET operands and virtual-8086 exceptions

The encoding table on [Vol. 2A, p. 3-440](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=558)
lists a ModR/M.r/m source and omits the explicit imm8. The opcode
fixes ModR/M to C0h. The description identifies an implicit EAX
input and an ignored, encoded imm8.

The virtual-8086 entry lists #GP(0) unconditionally. Neither host
advertises HRESET. In virtual-8086 mode both took #UD for
`F3 0F 3A F0 C0 00`, consistent with the missing-feature check
in the protected-mode entry. This leaves the virtual-8086 behavior
on a processor with HRESET untested.

<a name="sdm-90"></a>

## IDIV quotient limits and remainder

The lower bounds in [Operation on Vol. 2A, p. 3-449](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=567)
are written as 80h, 8000h and so on. They mean the negative limits
`−2^(n−1)` from Table 3-53. Compare the full signed quotient before
truncation. For instance −128 divided by 1 fits in AL, while
−128 divided by −1 raises #DE.

As in [DIV](#sdm-57), the quotient assignment changes the dividend
used on the next line. Both hosts give AL = FDh and AH = FFh for
AX = FFF6h and CL = 3 with `F6 F9` (−10 divided by 3). Using the
updated AX = FFFDh would yield zero remainder. Use both original
operands until the quotient and remainder have been computed.

<a name="sdm-91"></a>

## IMUL operand access

The table on [Vol. 2A, p. 3-451](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=569)
marks the single explicit operand of F6 /5 and F7 /5 as read/write.
It supplies the multiplier. Only the implicit accumulator or register
pair receives the product. The page fault on `F7 2F` has W/R = 0
on both hosts.

The same table marks the destination of 69h and 6Bh as read/write.
These forms multiply r/m by the immediate and overwrite ModR/M.reg.
The old destination contributes only when it also supplies an input,
as in the two-operand assembly shorthand with an immediate.

<a name="sdm-92"></a>

## REX bits on IDIV, IMUL and INC

The descriptions of [IDIV](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=566),
[IMUL](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=570)
and [INC](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=575)
on Vol. 2A pp. 3-448, 3-452 and 3-457 cite REX.R for access to
extended registers. In F6/F7 /7, F6/F7 /5 and FE/FF /0 the reg
field extends the opcode. Both hosts select ECX with prefix 44h
and R9D with 41h on `F7 F9`, `F7 E9` and `FF C1`. REX.R selects
an extended destination on 0F AF, 69h and 6Bh.

As with [DEC](#sdm-56), the 64-bit mode restriction on INC r16
and INC r32 concerns the short opcodes 40h–47h. FF /0 can still
increment a word or dword register.

<a name="sdm-93"></a>

## INT selector error codes retain the high byte

[Vol. 2A, INT, p. 3-469](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=587)
defines the selector case of `error_code` with `num & FCH`. This
drops bits 15–8 of the selector. With IDT[3] naming 0108h, beyond
the GDT limit, INT3 produced #GP(0108h) in both long and compatibility
mode on the Ryzen and Xeon.

**Suggested correction.** Use `(num & FFFCH) | ext` when idt = 0.

<a name="sdm-94"></a>

## Which RIP is saved on a fault delivering INT1?

[INT, p. 3-469](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=587)
assigns EXT = 1 to a nested exception during INT1.
[Page 3-471](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=589)
specifies #NP for a gate with P clear. The restart address for this
combination is less clear. With a valid 64-bit interrupt gate type
and P = 0 in IDT[1], executing F1 at 10004h produced #NP(000Bh) in
KVM on both hosts. The Xeon Platinum 8562Y+ saved 10005h. The Ryzen
Threadripper 7980X saved 10004h. The same split occurred when the
instruction executed in compatibility mode.

**Clarification requested.** State which instruction pointer Intel
saves on a fault while delivering the trap from INT1.

<a name="sdm-95"></a>

## IRET reports the selector of a non-present return stack

The 64-bit exception table on
[IRET, p. 3-498](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=616)
groups a non-present return stack with #SS(0). With a writable
DPL 0 stack descriptor at selector 0038h and only P clear, both CPUs
produced #SS(0038h) on return to CPL 0. The starting mode was 64-bit
and all three operand sizes gave the same result.

**Suggested correction.** Give this case its own #SS(selector) entry.

<a name="sdm-96"></a>

## IRET within virtual-8086 mode with VME enabled

[IRET, pp. 3-491–492](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=609)
sends IOPL below 3 directly to #GP on a return within virtual-8086
mode. With CR4.VME set and IOPL = 0, both KVM guests executed a
16-bit IRET with stacked TF = 0, IF = 1 and VIP = 0. The image of IF
updated VIF and actual IF was preserved. Setting VIP gave #GP in
that case. A stacked TF or a 32-bit IRETD also gave #GP.

**Suggested correction.** Account for CR4.VME in this path, including
the virtual IF update and rejection conditions. Compare APM Vol. 3
pp. 407–408 and the [monitor tests](../kvm/test-vm86.cpp).

<a name="sdm-97"></a>

## IRETD entering virtual-8086 mode truncates EIP

The entry path on
[IRET, p. 3-492](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=610)
checks the return EIP against the CS limit. On both KVM hosts the
CPL 0 monitor supplied EIP = 10000h and VM = 1. Both reached INT3
at 2000h:0000h, consistent with the low-word assignment in APM
Vol. 3 p. 409. The current protected-mode CS is flat. The new
virtual-8086 CS has limit FFFFh.

**Clarification requested.** Identify the limit used for the check
and specify that entry loads a 16-bit IP.

<a name="sdm-98"></a>

## Jcc operation lacks the 64-bit target calculation

[Jcc, p. 3-502](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=620)
describes 64-bit RIP arithmetic, but the operation on
[p. 3-503](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=621)
uses only EIP and the CS limit. With ZF set, a JE at 10000h with
disp32 = 80000000h faulted on the fetch at FFFFFFFF80010006h on
both 64-bit hosts. In compatibility mode the fetch was at 80010006h.

**Suggested correction.** Add a taken 64-bit path that adds the
sign-extended displacement to the next RIP and checks canonicality.

<a name="sdm-99"></a>

## JMP near with a 16-bit target wraps before the CS limit check

[JMP, p. 3-506](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=624)
compares tempEIP against the limit before masking it to 16 bits.
In 16-bit protected mode and virtual-8086 mode, both hosts executed
`E9 FD 00` at FF00h with a CS limit of FFFFh. The sum of the next IP
and displacement is 10000h. Both reached INT3 at offset zero.

**Suggested correction.** Truncate the 16-bit near target before
checking the limit, as in [Jcc, p. 3-503](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=621).
See the [control transfer review](review-control.md).

<a name="sdm-100"></a>

## VINSERTPS requires VEX.L = 0

[Vol. 2A, p. 3-463](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=581)
lists VEX.L = 0 as the additional #UD condition. The opcode table
and last paragraph on
[p. 3-461](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=579)
require L = 0 and give #UD for L = 1. APM Vol. 4 p. 193 also specifies
L = 0. Both hosts execute `c4 e3 71 21 07 00` with a mapped dword
at RDI and raise #UD for `c4 e3 75 21 07 00` even with an unmapped
address. Change the exception condition to L = 1.

On p. 3-462 the first test of the VEX/EVEX operation should refer to
`SRC2` for the register or memory choice. The intrinsic list on
p. 3-463 also spells INSERTPS as INSETRTPS.
See [the insertion tests](../kvm/kvm-tests-avx-perm.cpp).

<a name="sdm-101"></a>

## KANDNB reads its second and third operands

The KANDNB opcode description on
[Vol. 2A, p. 3-515](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=633)
calls k1 and k2 the inputs of `KANDNB k1,k2,k3`. Use k2 and k3 as
in the other widths. The RVR table, operation and APM Vol. 4 p. 203
agree. Both hosts execute `c5 f5 42 c2` (KANDNB k0,k1,k2) with low
bytes 89h, E3h and B5h respectively and leave k0 = 14h. That is
`(~E3h) & B5h` in the low byte, with the remaining 56 bits cleared.

<a name="sdm-102"></a>

## The KSHIFTL and KSHIFTR opcode columns omit ib

All eight rows on
[Vol. 2A, p. 3-523](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=641)
and [p. 3-525](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=643)
end the opcode with `/r`. Append `ib` to match operand 3 of RRI and
the count in the operation. APM Vol. 4 pp. 225–232 gives `/r ib`
for all eight. The [opmask cases](../kvm/kvm-tests-misc.cpp) execute
each with an immediate byte, including counts at and above the width.

<a name="sdm-103"></a>

## KTEST examines all operand bits and clears four more flags

[Vol. 2A, p. 3-527](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=645)
refers to the sign bit in all four KTEST rows. The operation tests
the complete selected width. ZF indicates that `a & b` is zero, and
CF that `(~a) & b` is zero. The entry omits the effect on OF, SF, AF
and PF. APM Vol. 4 pp. 233–236 specifies that these four flags clear.

For example, with k1 = 1 and k2 = 3 in the low word and all six status
flags initially set, `c5 f8 99 ca` (KTESTW k1,k2) clears all six on
both hosts. Neither source has bit 15 set. Changing the second low
word to 1 sets CF, leaving ZF clear. See
[the opmask tests](../kvm/kvm-tests-misc.cpp).

<a name="sdm-105"></a>

## IN AL,DX uses the entire port number

[Vol. 2A, p. 3-455](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=573)
correctly gives the port range of DX as 0–65535. The next paragraph
can be read as limiting an 8-bit transfer to ports below 256. It says
the upper eight address bits are zero immediately after discussing
the shorter encoding for an 8-bit port.

With DX = FF80h, opcode EC produced a one-byte read from FF80h in
both KVM guests. Opcode E4 with immediate FFh reads port 00FFh.
The [port input tests](../kvm/kvm-tests-misc.cpp) compare the full
port number as well as the value returned.

**Suggested correction.** Tie zero-extension of the port address to
the immediate encoding, independently of the data width.

<a name="sdm-106"></a>

## INSW in 64-bit mode can advance RDI

[Vol. 2A, p. 3-465](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=583)
uses (E)DI for the word transfer in the 64-bit branch, although the
byte and dword branches use (E|R)DI. The address-size rule above the
operation and the [table footnote](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=582)
select RDI or EDI for all three widths. The REP paragraph names only
ECX. Compare the count-register rule in
[Vol. 2B, p. 4-563](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=571).

**Suggested correction.** Use (E|R)DI in both branches for words
and describe the count as CX, ECX or RCX according to address size.
Restore the missing comparison in the CPL ≤ IOPL comment and separate
the extra FI from the 64-bit heading.

<a name="sdm-107"></a>

## Which INS data access could raise #SS?

[Vol. 2A, p. 3-466](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=584)
includes a noncanonical SS access for 64-bit INS and a stack-segment
limit violation for real mode. The destination is fixed to ES and
no other explicit or implicit data operand uses SS. With RDI set
to 0100000000000000h, even the SS-prefixed byte encoding 36 6C
raised #GP(0) in both KVM guests.

**Question for Intel.** Should these #SS entries be removed and the
real-mode segment-limit condition refer only to ES?

<a name="sdm-109"></a>

## INVD names the BIOS completion MSR two ways

[Vol. 2A, p. 3-483](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=601)
uses `SR_BIOS_DONE` in the description. The exception conditions on
[p. 3-484](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=602)
use `MSR_BIOS_DONE`. Both identify bit 0 of MSR 151H. An initial M
appears to be missing from the description.

<a name="sdm-110"></a>

## INVPCID accepts a nonzero PCID in compatibility mode with PCIDE set

[Vol. 2A, p. 3-489](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=607)
refers compatibility mode to the protected-mode exceptions on
[p. 3-488](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=606).
Those give an unconditional #GP(0) for a nonzero PCID with type 0 or 1.
The description on p. 3-488 ties this restriction to CR4.PCIDE = 0.
As [Vol. 3A §5.10.1](https://cdrdv2-public.intel.com/929359/253668-093-sdm-vol-3a.pdf#page=153)
explains, IA-32e mode permits CR4.PCIDE = 1. This includes compatibility
mode.

With CR4.PCIDE set and the 128-bit descriptor equal to ABCh,
`66 0F 38 82 07` succeeds with EAX = 0 or 1 in 32-bit compatibility
mode on both KVM hosts. With CR4.PCIDE clear, a nonzero PCID with
these types gives #GP(0). The compatibility-mode entry should qualify
this condition as the 64-bit entry does. In that entry, #SS refers
to a memory destination, though the descriptor is a source operand.

<a name="sdm-111"></a>

## The VM-exit qualification list omits INVPCID

[Vol. 3C §27.9.1, p. 27-28](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=34)
lists INVEPT, INVLPG and INVVPID among instructions with an exit
qualification. INVPCID is missing. The detailed rules on
[p. 30-6](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=106)
explicitly give INVPCID the displacement qualification used by
INVEPT and INVVPID. The three also share the instruction-information
format in [Table 30-9](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=118).

In the [canonicality discussion of INVVPID](https://cdrdv2-public.intel.com/929359/253668-093-sdm-vol-3a.pdf#page=111),
the type and descriptor appear under the name INVPCID.

<a name="sdm-112"></a>

## LEA omits a valid combination of operand and address sizes

[Vol. 2A, p. 3-548](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=666)
has no operation for a 64-bit destination and 32-bit address. In
[Table 3-58](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=665),
the effective address wraps at 32 bits and is zero-extended to 64.
For example, with EBX = FFFFFFF0h and ECX = 1234h, both KVM guests
get RAX = 48B0h from `67 48 8D 44 8B F0`, which computes
EBX + 4 × ECX − 16. In the 32-bit destination, 64-bit address case,
the operation selects bits 31 through 0 but calls the result 16 bits.

<a name="sdm-113"></a>

## LEAVE can raise a page fault or a stack fault

[Vol. 2A, p. 3-551](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=669)
omits #PF from the 64-bit list. A pop that crosses into an unmapped
page faults with #PF on both KVM hosts, for both C9 and 66 C9. The
original stack and frame pointers survive the fault.

The real and virtual-8086 lists give #GP for an address outside
0000h–FFFFh. APM Vol. 3 p. 220 specifies #SS for a stack limit
violation. With BP = FFFEh in virtual-8086 mode, both KVM guests
complete C9 and fault with #SS(0) on 66 C9. The word fits exactly,
whereas the dword crosses the stack limit. The corresponding
[16-bit tests](../kvm/test-vm86.cpp) also check protected mode.
The real-mode entry warrants the same review.

<a name="sdm-114"></a>

## XCHG locks a memory operand without requiring a bus signal

[LOCK, Vol. 2A, p. 3-565](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=683)
says XCHG always asserts LOCK#. Two qualifications are missing.
[XCHG, Vol. 2D, p. 6-32](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=35)
invokes the locking protocol for an exchange involving memory. The
compatibility note on p. 3-565 explains how a cache can enforce
atomicity without asserting LOCK#. The wording could say that a memory
XCHG always uses the locking protocol, with or without F0. Both KVM
guests accept `F0 87 0F` with mapped memory and reject `F0 87 CF`
with #UD. These checks observe prefix legality only.

<a name="sdm-115"></a>

## LODS tests assignments in place of operand widths

[Vol. 2A, p. 3-568](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=686)
puts assignments to AL, AX, EAX and RAX in the four conditions and
then duplicates the byte load. The word branch ends with IF in place
of FI. The operation should select the operand width, load the
corresponding accumulator once and advance or retreat the source
index by that width in bytes.

Address size selects SI, ESI or RSI for all four operations, including
the narrow loads in 64-bit mode. The same rule selects the REP count
register. The paragraph on REP lists only ECX and widths up to a
dword. The [opcode table](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=685)
includes LODSQ. Both KVM guests repeat `F3 48 AD` and `F3 67 48 AD`
in both directions, using eight-byte steps.

<a name="sdm-116"></a>

## The LOOP target depends on operand size

[Vol. 2A, p. 3-571](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=689)
omits the plus sign between EIP and the sign-extended displacement.
The real-mode exception list, also used for virtual-8086 mode,
attributes a target beyond FFFFh to an address-size override.
In 16-bit code 67h selects ECX, while 66h gives the branch a 32-bit
target. The operand-size comparison also lacks an equals sign.

With the selected counter set to 2, both KVM guests in virtual-8086
mode raise #GP(0) on `66 E2 10` at FFF3h. The target is 10006h.
The fault leaves the counter at 2. At FFF6h, `67 E2 10` instead
reaches 0009h and ECX becomes 1. See the [16-bit tests](../kvm/test-vm86.cpp).

<a name="sdm-118"></a>

## LDMXCSR and subsequent ZMM exceptions

[Vol. 2A p. 3-539](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=657)
requires an XMM or YMM operand on a subsequent instruction that
reports an exception whose status bit was set and mask bit cleared
by (V)LDMXCSR. The list omits ZMM registers. Loading MXCSR=1D84h
sets ZE and clears ZM. The load and an exact ADDSS can both complete.
A fresh divide by zero in element 15 of
`62 F1 74 48 5E C2` (VDIVPS ZMM0, ZMM1, ZMM2) raises #XM. The
[SIMD loads tests](../kvm/kvm-tests-misc.cpp) reproduce this on a
Xeon Platinum 8562Y+ and Threadripper 7980X with both forms of
LDMXCSR in compatibility and 64-bit modes.

<a name="sdm-119"></a>

## LDTILECFG reserved bytes with palette zero

[Table 3-56 on p. 3-544](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=662)
requires zeros in bytes 2–15, 32–47 and 56–63. The
[operation on p. 3-545](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=663)
places those checks inside the nonzero palette case. The distinction
matters for palette zero. On the Xeon Platinum 8562Y+, loading 00h
followed by 63 bytes of FFh succeeds and leaves TILECFG and TILEDATA
in INIT. An invalid reserved byte with palette one raises #GP(0).
The [AMX config and AMX faults tests](../kvm/kvm-tests-amx.cpp)
cover both. The table could qualify the requirement by palette.

<a name="sdm-120"></a>

## MONITOR address size and exception operands

The description on [Vol. 2B p. 4-26](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=34)
selects AX, EAX or RAX by address size and names ECX as the extension
input. The operation omits AX and assumes RAX in 64-bit mode even
when 67h selects EAX. The [exception list on p. 4-27](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=35)
uses EAX for a noncanonical SS address. A zero-extended 32-bit value
is always canonical. The condition should refer to the linear address,
as in the #GP entry. The same list tests RCX for a nonzero extension,
whereas the description and APM Vol. 3 p. 424 specify ECX. The
treatment of RCX[63:32] on Intel remains unverified. The KVM guests
do not expose MONITOR.

<a name="sdm-122"></a>

## LAR gives a dword destination for REX.W

[Vol. 2A, p. 3-533](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=651)
lists r32 in the REX.W row. The description specifies a 64-bit
operand and zero-extension of the 32-bit result. The two widths give
identical register contents. [The operation on p. 3-534](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=652)
also omits the null-selector test and leaves the scope of the
conforming-code exception ambiguous. Both hosts accept a conforming
code segment even when RPL alone exceeds DPL.

**Suggested correction.** Use r64 for the REX.W destination. Reject
a null selector before looking up an entry. Apply both privilege
comparisons only to segments other than conforming code.

<a name="sdm-123"></a>

## The LxS operation masks the selector and its exception list requires both privilege violations

[Vol. 2A, p. 3-542](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=660)
ANDs the incoming selector with RPL in the protected and compatibility
mode path for DS, ES, FS and GS. This loses the selector index. The
same page and [p. 3-543](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=661)
require *both* RPL and CPL to exceed DPL for one #GP(selector) case.
The [operation on p. 3-541](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=659)
uses OR. At CPL 0 with selector 13h pointing to a DPL 0 data segment,
LFS and LGS raise #GP(10h) on both hosts in compatibility and 64-bit
modes. With selector 10h the visible selector reads back as 10h.

**Suggested correction.** Retain the full selector. For data and
nonconforming code, either privilege violation is sufficient.

<a name="sdm-124"></a>

## LGDT and LIDT can fault on the base stored in memory

[Vol. 2A, p. 3-555](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=673)
lists a noncanonical memory address under #GP(0). There are two
independent addresses. With a canonical, mapped ten-byte operand,
both hosts raise #GP(0) when its base field is 0100000000000000h.
They accept 0001000000000000h with CR4.LA57 clear on these 57-bit
processors. APM Vol. 3 pp. 414 and 416 explicitly mention the new
table base.

**Suggested correction.** Distinguish the source address from the
loaded base, and specify the linear width used to check each one.

<a name="sdm-125"></a>

## LKGS omits the absent descriptor exception from its list

[Vol. 2A, p. 3-556](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=674)
raises #NP(selector) when a valid descriptor has P clear. The
[64-bit exception list on p. 3-557](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=675)
omits that vector. This is an internal discrepancy. Neither KVM
guest advertises LKGS.

**Suggested correction.** Include #NP(selector) in the 64-bit list.

<a name="sdm-126"></a>

## LLDT has two more checks on the upper half of an LDT descriptor

[Vol. 2A, pp. 3-558–559](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=676)
describes a 16-byte descriptor in 64-bit mode. Its operation and
exception list leave the checks on the upper eight bytes implicit.
With a present type 2 descriptor at 18h, setting bit 8 of the last
dword or supplying a base of 0100000000000000h independently causes
#GP(18h) on each host. The operand was a register. APM Vol. 3 p. 418
lists both checks.

**Suggested correction.** Include the nonzero upper type and
noncanonical new LDT base among the causes of #GP(selector).

<a name="sdm-127"></a>

## The LMSW assignment could clear PE

[Vol. 2A, p. 3-560](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=678)
copies all four low source bits into CR0 in the operation. The text
on the same page forbids clearing PE. On both hosts, LMSW with a
zero source followed by SMSW leaves PE set and clears MP, EM and TS.

**Suggested correction.** Assign bits 3 through 1 from the source,
and use the OR of old PE and source bit 0 for new PE.

<a name="sdm-128"></a>

## LSL omits the successful flag update and skips the write for page granularity

[Vol. 2A, p. 3-573](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=691)
requires a byte limit even for page-granular segments. In the
[operation on p. 3-574](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=692),
the destination assignments occur under ELSE following the
granularity test. ZF is never set on success. An out-of-bounds
selector still reaches the descriptor read. Also, the REX.W row
labels compatibility and legacy mode valid.

The IA-32e footnote to Table 3-59 describes 16-byte TSS and LDT
descriptors. In compatibility mode the Xeon accepts the last eight
bytes of the GDT as a complete entry and ignores the upper type.
The Threadripper requires space for all 16 bytes but also ignores
the upper type. In 64-bit mode both enforce the full check.

**Suggested correction.** Stop on null or out-of-bounds selectors.
Compute the byte limit first, then write it at the selected width
and set ZF. Restrict REX.W to 64-bit mode. Clarify the compatibility
mode scope of the footnote.

<a name="sdm-129"></a>

## LTR can fault on the new TSS base

[Vol. 2A, p. 3-577](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=695)
mentions a noncanonical memory address and the descriptor's upper
type. With a register operand selecting a present available TSS at
18h and a zero upper type, a base of 0100000000000000h raises
#GP(18h) on both hosts in 64-bit mode. APM Vol. 3 p. 423 explicitly
lists the noncanonical new TSS base.

**Suggested correction.** Add this case to #GP(selector) before
the busy-bit update.

<a name="sdm-130"></a>

## MASKMOVQ stores its last byte at offset 7

[Vol. 2B, p. 4-3](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=11)
uses offset 15 for the byte selected by mask bit 63. MASKMOVQ has
an eight-byte destination. Use offset 7 and repeat the middle step
through the seventh byte. Likewise the repeat on
[p. 4-2](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=10)
should include the fifteenth byte of MASKMOVDQU. Both operations also
omit RDI from the address alternatives given in the descriptions.

The [masked store tests](../kvm/kvm-tests-mmx.cpp) select the last two
bytes separately. With exactly eight mapped bytes left and mask bit 63
alone set, both CPUs write the last byte and complete MASKMOVQ.

<a name="sdm-131"></a>

## MASKMOVDQU requires the register ModR/M form

The operand encoding footnote on
[Vol. 2B, p. 4-1](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=9)
writes `ModRM.MOD = 011B`. The field has two bits. Use `11B`, and
specify the same constraint for MASKMOVQ on p. 4-3. Both source and
mask are registers, with an implicit memory destination. With RDI
unmapped both hosts give #UD for `0f f7 07`, `66 0f f7 07` and
`c5 f9 f7 07` before an operand fault.

<a name="sdm-132"></a>

## Legacy MINSS preserves the destination above bit 31

[Vol. 2B, p. 4-25](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=33)
marks only bits MAXVL−1:128 as unmodified in the legacy operation.
Include bits 127:32 as well. Compare MAXSS on p. 4-14 and the MINSS
description on p. 4-24. Both CPUs preserve those bits. The corresponding
description on p. 4-24 refers to emulating MINSD in the NaN paragraph.
It should refer to MINSS. The legacy upper bound on pp. 4-13 and 4-24,
and the VEX/EVEX upper bound on p. 4-13, should read MAXVL−1.

<a name="sdm-133"></a>

## MINSS cites packed exception classes

[Vol. 2B, p. 4-25](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=33)
points to Types 2 and E2. MINSS has a four-byte memory source and
VMINSS supports scalar mask suppression. The class descriptions in
[Vol. 2A §§2.5.2–3](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=57)
and §§2.8.2–3 instead suggest Types 3 and E3, as for MAXSS and MINSD.
Type 3 includes #AC for a misaligned four-byte access with alignment
checking enabled at CPL3. Type 2 is for accesses of at least 16 bytes.

**Question for Intel.** Should the MINSS entry cite Tables 2-20 and
2-49?

<a name="sdm-136"></a>

## MOV segment selector memory width

The REX.W + 8E row on [Vol. 2B, p. 4-28](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=36)
uses r/m64. The register supplies its low 16 bits and the memory
form reads only two bytes. With RDI two bytes before an unmapped
page, both hosts execute `48 8E 1F` with a valid selector there.
Moving RDI one byte forward gives #PF. The APM specifies a word
source on p. 241. Both REX.W segment rows (8Ch and 8Eh) also mark
compatibility and legacy modes valid even though REX prefixes are
available only in 64-bit mode.

<a name="sdm-137"></a>

## MOV segment checks in 64-bit mode

The [64-bit #GP list on p. 4-31](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=39)
requires *both* RPL and CPL to exceed DPL for a data or
nonconforming code segment. Either suffices, as in the
[operation on p. 4-30](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=38).
With CPL = DPL = 0 and RPL = 3, loading DS with 13h raises
#GP(10h) on both hosts. The same 64-bit list omits #NP(selector)
for a non-present, otherwise valid data segment. The protected
mode list and APM Vol. 3 p. 242 include it.

<a name="sdm-138"></a>

## MOVBE dword destination range

The 32-bit operation on [Vol. 2B, p. 4-45](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=53)
copies TEMP[7:0] to DEST[31:23], overlapping the preceding byte.
The correct destination is DEST[31:24]. Swapping FEDC81ABh
gives AB81DCFEh in either direction, with bit 23 supplied by
source bit 15.

<a name="sdm-139"></a>

## MOVDIR64B register access and destination alignment

The operand encoding on [Vol. 2B, p. 4-50](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=58)
marks ModR/M.reg as written. The register supplies the ES-relative
offset and stays unchanged. The 64-byte write goes to memory.

The [exception list on p. 4-51](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=59)
describes alignment of the address in the register. On Emerald
Rapids it is the linear destination that must be 64-byte aligned.
With ES = 3001h in virtual-8086 mode, AX = 0200h gives #GP(0)
(linear 30210h), while AX = 0230h succeeds (linear 30240h).
The source was SS:0101h in both cases.

<a name="sdm-140"></a>

## MOVDIRI destination width

The title and opening of [Vol. 2B, p. 4-52](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=60)
describe a doubleword transfer to a 32-bit memory location. The
opcode table, REX.W rule and atomicity paragraph include a qword
form. With RAX = 89ABCDEF12345678h, Emerald Rapids stores all
eight bytes for `48 0F 38 F9 07` and the low four for `0F 38 F9 07`.

<a name="sdm-141"></a>

## MOVAPD refers to single precision in its unaligned alternatives

On [p. 4-38](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=46)
the EVEX.512 and 128-bit paragraphs recommend VMOVUPD for single
precision. The corresponding 256-bit paragraph says double precision.
VMOVUPD is the double-precision counterpart of VMOVAPD at all widths.
The distinction matters with masking. VMOVUPD assigns one mask bit
to each qword, VMOVUPS one to each dword.

<a name="sdm-142"></a>

## VMOVDDUP has inconsistent bounds in the last 128-bit lane

The last two assignments to TMP_SRC on
[p. 4-48](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=56)
use 477 and 484 as boundaries, leaving bits 483 through 478 unassigned.
Both destination ranges [447:384] and [511:448] take source bits
[447:384]. APM Vol. 4 p. 290 gives the correct destinations but prints
[191:384] for the source. The [vector move tests](review-vector-move.md)
use distinct data in all eight qwords and confirm the fourth pair
on both processors.

<a name="sdm-143"></a>

## VMOVD and VMOVQ need consistent ModR/M and W annotations

On [p. 4-54](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=62)
the VEX.W0 6E opcode ends in a bare slash. It takes /r, as operand
encoding A on p. 4-55 specifies. The EVEX.W1 6E row lacks footnote 1
on ignoring W outside 64-bit mode. The other three VEX/EVEX.W1
rows have it. In 16-bit protected and 32-bit compatibility mode
both CPUs executed all four encodings as 32-bit transfers. In
64-bit mode all four transferred a full qword.

<a name="sdm-144"></a>

## MOVDQ2Q uses REX.B for the XMM source

The description on
[p. 4-58](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=66)
says that REX.R selects XMM8 through XMM15. For F2 0F D6 the XMM
source is in ModR/M.r/m. F2 41 0F D6 C7 reads XMM15 and F2 44 0F
D6 C7 reads XMM7 on both hosts. REX.R extends the XMM destination
in the reverse direction, MOVQ2DQ on
[p. 4-102](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=110).

<a name="sdm-145"></a>

## The MOVQ memory operations and exception reference need clarification

The EVEX 7E memory load on
[p. 4-100](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=108)
has a stray colon before MAXVL. It clears DEST[MAXVL-1:64].
The D6 store names SRC2 although the sole source is the XMM
register encoded by ModR/M.reg. The exception reference covers
only MMX. The XMM forms in the same entry also need the SSE2,
AVX or AVX-512 state checks and the reserved-field rules on p. 4-99.
The intrinsic signatures spell `__m128i` as `m128i` here and as `__128i`
on p. 4-102. The MOVD signature on p. 4-56 joins `__m64` to the
parameter name.

<a name="sdm-146"></a>

## A faulting MMX store can change TOP without changing the tags

The operations for
[MOVD/MOVQ](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=63),
[MOVQ](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=107)
and [MOVNTQ](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=106)
leave the timing of the MMX transition on a store fault unclear.
With TOP = 7 and only physical register 7 nonempty, a store #GP or
#PF left TOP = 0 on Emerald Rapids and TOP = 7 on Zen 4. Both kept
the original tags. A faulting
[MASKMOVQ](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=11)
set TOP to zero and marked every register valid on both hosts.
See [the KVM and native observations](review-vector-move.md).
Other implementations may differ.

<a name="sdm-147"></a>

## WRFSBASE and WRGSBASE intrinsics return void

[Vol. 2D, p. 6-6](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=9)
omits the return types of `_writefsbase_u64`, `_writegsbase_u32` and
`_writegsbase_u64`. All three return `void` like the first entry,
`_writefsbase_u32`. G++ 13.3 with `-mfsgsbase` accepts
`static_assert(std::is_same_v<void, decltype(_writegsbase_u32(0))>)`
for all four names.

<a name="sdm-148"></a>

## VMOVHLPS and VMOVLPD operand selection

The VEX and EVEX rows on [Vol. 2B p. 4-72](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=80)
take the low half of the first source. The description and operation
on that page use its high half. With distinct source halves,
`C5 F0 12 C2` and `62 F1 74 08 12 C2` put XMM1[127:64] in
XMM0[127:64] and XMM2[127:64] in XMM0[63:0].

[VMOVLPD, p. 4-80](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=88)
lists ModRM.r/m as a read operand in both columns 1 and 3 of row B.
In `C5 F1 12 07`, ModRM.reg selects the destination XMM0. ModRM.r/m
selects the memory source for the low half. The [Lane moves tests](../kvm/kvm-tests-avx-mov.cpp)
reproduce both results on the Xeon Platinum 8562Y+ and Threadripper
7980X, in agreement with APM Vol. 4 pp. 302 and 310–311.

<a name="sdm-149"></a>

## MOVMSKPD and MOVMSKPS source registers

The descriptions on [Vol. 2B pp. 4-84](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=92)
and [4-86](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=94)
specify a YMM source for the 128-bit forms. The opcode tables and
operations use XMM, producing two sign bits for PD and four for PS.
Only VEX.256 uses YMM. Both pages also attribute access to XMM8–15
and R8–15 to REX.R. In the legacy encodings, REX.R extends the GPR
destination in ModRM.reg and REX.B extends the XMM source in ModRM.r/m.

<a name="sdm-150"></a>

## VMOVNTDQ and VMOVNTPD allow VEX.L=1

The notes on [Vol. 2B pp. 4-88](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=96)
and [4-94](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=102)
require VEX.L=0 on pain of #UD. Both tables include VEX.256.
The [Streaming moves tests](../kvm/kvm-tests-avx-mov.cpp) execute
`C5 FD E7 17` and `C5 FD 2B 17` on both CPUs. Each stores 32 bytes
from YMM2 at a 32-byte aligned address. Adding one to that address
raises #GP(0). The reserved vvvv check applies at either length.
On p. 4-88 the EVEX.256 VMOVNTDQ description calls the source ZMM1.
The operand column gives the correct width, YMM1.

<a name="sdm-151"></a>

## EVEX streaming stores end at VL

The operations for [VMOVNTDQ, p. 4-89](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=97),
[VMOVNTPD, p. 4-95](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=103)
and [VMOVNTPS, p. 4-96](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=104)
clear DEST[MAXVL-1:VL]. These instructions have only memory
destinations. The extra assignment should be removed. With VL=128
or 256, the [Streaming moves tests](../kvm/kvm-tests-avx-mov.cpp)
leave nonzero bytes following the destination intact. Each store
also succeeds when it ends at the last mapped byte on both hosts.

The [MOVNTPS intrinsics on p. 4-97](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=105)
give the double-precision argument types for the 128- and 512-bit
stores. The corresponding single-precision types are `__m128` and
`__m512`.

<a name="sdm-152"></a>

## MOVNTI operand sizes

The title and opening description on [Vol. 2B p. 4-92](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=100)
describe only a doubleword store. The table and the 64-bit mode
paragraph also define a quadword store with REX.W. A clarification
for CS.D=0 would help. On both CPUs, `0F C3 05` in 16-bit protected
mode or virtual-8086 mode writes all four bytes of EAX at DS:DI.
DI=FFFCh succeeds with a FFFFh limit and FFFDh raises #GP(0).
Adding 66h raises #UD. See the [16-bit tests](../kvm/test-vm86.cpp)
and the two widths in [Streaming moves](../kvm/kvm-tests-avx-mov.cpp).

<a name="sdm-153"></a>

## Scalar move directions and opcode labels

The first two EVEX operations on [Vol. 2B p. 4-118](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=126)
reverse the VMOVSS opcodes. The load uses 10h and the store uses
11h, as in the table on p. 4-117. [VMOVSD, p. 4-109](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=117)
calls the zero-extending memory load a store. Its EVEX register
operation labels only 11h, though 10h performs the same merge with
the ModRM register fields exchanged. The [Scalar moves tests](../kvm/kvm-tests-avx-mov.cpp)
exercise both directions, with mask bit zero set and clear.

<a name="sdm-154"></a>

## VMOVSD and VMOVSS use vvvv for register moves

The #UD entries on [Vol. 2B pp. 4-110](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=118)
and [4-119](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=127)
reserve VEX.vvvv without qualifying the operand form. Only the
memory forms require 1111b. The register forms use vvvv for the
upper portion of XMM. For example, `C5 F3 10 C2` and `C5 F3 11 D0`
both copy the high quadword from XMM1 and the low quadword from
XMM2 to XMM0 on both CPUs. The operand encoding tables on pp. 4-108
and 4-117 could show both VEX.vvvv and EVEX.vvvv on rows B and E,
as both prefix families use each row.

<a name="sdm-155"></a>

## MOVS pointer updates and REP MOVSQ

[Vol. 2B pp. 4-104–106](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=112)
lists MOVSQ but stops at doublewords in the prose on index updates and
REP. The pseudocode closes the DF test before its ELSE for word,
doubleword and quadword copies. APM Vol. 3 p. 259 includes a step of
eight. In both directions on both CPUs, F3 48 A5 updates RSI and RDI
by eight per completed copy and decrements RCX once. With 67h the
count is ECX and the indices are ESI and EDI.

<a name="sdm-156"></a>

## Word-to-word MOVSX and MOVZX

The [MOVSX](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=128)
and [MOVZX](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=138)
tables on Vol. 2B pp. 4-120 and 4-130 omit the 16-bit operand size for
0F BF and 0F B7. Both CPUs copy the word and retain the rest of the
destination in 16-, 32- and 64-bit code. A word at the end of a mapped
page succeeds and a word spanning the boundary faults. The MOVSX
description also lists only 16- and 32-bit results despite the REX.W rows.

**Question for Intel.** Are the two word-copy encodings guaranteed?

<a name="sdm-157"></a>

## VMPSADBW with VEX.L=1

[Vol. 2B pp. 4-132–133](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=140)
says that VEX.L=1 raises #UD immediately after describing the AVX2
VEX.256 operation. The table's 256-bit summary also uses 128-bit
operands, and the VEX.128 description gives an empty bit range
127:128 for upper clearing. APM Vol. 4 pp. 354–355 distinguishes
AVX from AVX2. On both CPUs the AVX2 form accepts all 64 pairs of
lane selectors and a missing last byte of m256 faults even when
imm8 is zero. VEX.128 clears the bits above bit 127.

<a name="sdm-158"></a>

## REX.B selects the extended MUL source

[Vol. 2B p. 4-140](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=148)
attributes R8–R15 selection to REX.R. ModRM.reg contains the /4 opcode
extension. The explicit operand is ModRM.r/m. On both CPUs 41 F7 E1
uses R9D and 44 F7 E1 uses ECX. Table 4-9 also includes the quadword
form omitted from the description of the implicit source and result.

<a name="sdm-161"></a>

## MULPS describes double-precision results

The opening Description on [Vol. 2B, p. 4-145](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=153)
says the packed single-precision inputs produce double-precision
results. The opcode table, the 32-bit elements in the Operation on
p. 4-146 and APM Vol. 4 pp. 359–360 all give single precision.

**Suggested correction.** Use single precision for the products.

<a name="sdm-162"></a>

## Six packed multiply maskz intrinsics include a merge source

[Vol. 2B, p. 4-144](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=152)
and [p. 4-147](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=155)
give a leading vector parameter `s` for these zero-masked operations.

| Function | Arguments |
| --- | --- |
| `_mm512_maskz_mul_pd`, `_mm512_maskz_mul_ps` | mask, a, b |
| `_mm512_maskz_mul_round_pd`, `_mm512_maskz_mul_round_ps` | mask, a, b, rounding |
| `_mm256_maskz_mul_ps`, `_mm_maskz_mul_ps` | mask, a, b |

The zero-masking paths write zero to inactive elements. GCC 13's
`avx512fintrin.h` and `avx512vlintrin.h` declare the argument lists
above. Calls with mask 1 and operands 1.5 and 2 produced 3 in lane
zero for all six functions on both hosts.

**Suggested correction.** Drop the initial vector parameter from
the six maskz signatures.

<a name="sdm-163"></a>

## Scalar VMULSD and VMULSS end a nonexistent loop

The EVEX Operations on [p. 4-149](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=157)
and [p. 4-151](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=159)
include an ENDFOR after testing mask bit zero. Each scalar operation
has just one product. The upper portion of XMM comes from the first
source regardless of the mask.

**Suggested correction.** Remove the unmatched ENDFOR and the extra
THEN in the zeroing alternative on both pages.

<a name="sdm-164"></a>

## VMULSS describes the EVEX first source using only VEX.vvvv

[Vol. 2B, p. 4-150](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=158)
attributes the first source in the combined VEX and EVEX description
to VEX.vvvv. The EVEX form also uses V′ to reach XMM16–31 in 64-bit
mode. The encoding table on APM Vol. 4 p. 366 shows both fields.

With k1 = 1, XMM1 = (1, 2, 3, 4), XMM17 = (2, 1.5, 5, 6) and the
low element of XMM2 equal to 1.5, `62 F1 76 01 59 C2` produces
XMM0 = (3, 1.5, 5, 6) on both hosts. Elements are in low-to-high
order. Both the product and the copied elements select XMM17.

**Suggested correction.** Specify VEX.vvvv for VEX and EVEX.vvvv
with EVEX.V′ for EVEX.

<a name="sdm-165"></a>

## Which MWAIT extension bits does 64-bit mode check?

The [description](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=162)
and [Table 4-10](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=163)
describe extensions in ECX. The 64-bit exception list on
[p. 4-157](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=165)
also makes RCX[63:32] nonzero a #GP condition. AMD explicitly gives
the operand a width of 32 bits (APM Vol. 3 p. 430).

**Question for Intel.** Does RCX = 1_00000000h fault with MWAIT
enabled and CPL = 0? If so, please state the high-half restriction
alongside the table. The [KVM probe](review-out.md#mwait) uses
guests without MWAIT and cannot settle this question.

<a name="sdm-166"></a>

## NEG and NOT use REX.B to extend the register operand

The [NEG](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=166)
and [NOT](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=169)
descriptions name REX.R. ModR/M.reg is fixed at /3 or /2. The
operand uses ModR/M.r/m. In both KVM guests, prefix 41h selected
R9D and 44h selected ECX for both F7 D9 and F7 D1. The same holds
for Group 1 OR, 83 C9 80. REX.R does extend the separate register
operand in 08–0B.

**Suggested correction.** Name REX.B in the two Group 3 entries
and distinguish the fields in the
[OR description](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=171).

<a name="sdm-167"></a>

## Multi-byte NOP checks the base family field

The [NOP description and Table 4-12](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=168)
identify a model encoding in bytes 11 through 8 of CPUID.01H:EAX.
The four-bit values 6h and Fh refer to the base family field,
EAX bits 11 through 8. The NP notation on both forms also appears
to exclude 66h under Vol. 2A §3.1.1.1, yet the table recommends
it for the 2-, 6- and 9-byte sequences.

**Suggested correction.** Use Family ID and bits 11 through 8.
Clarify that 66h is allowed on both forms.

<a name="sdm-168"></a>

## OUT with a byte transfer can use a port above FFh

The [OUT description](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=179)
has the same [ambiguity as IN](#sdm-105). The upper eight address
bits are zero with an immediate regardless of the width of the
data. Opcode EE wrote a byte to FF80h in both KVM guests, while
E6 FF, 66 E7 FF and E7 FF all wrote to 00FFh.

<a name="sdm-169"></a>

## OUTS transfers a block to the port and updates the source index

[Vol. 2B p. 4-173](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=181)
describes REP OUTS as block input and names only ECX. The
[64-bit index updates](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=182)
on pp. 4-174–175 repeat RSI before addition and insert an OR
before subtraction for each of the three element sizes.

**Suggested correction.** Describe block output with CX, ECX or
RCX selected by address size, as on
[p. 4-563](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=571).
At 64-bit address size use RSI := RSI + size for DF clear and
RSI := RSI − size for DF set.

<a name="sdm-170"></a>

## OUTS can raise #SS in protected and virtual-8086 modes

The [protected-mode list](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=183)
on p. 4-175 omits an SS limit fault. The
[virtual-8086 list](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=184)
also omits other source-segment limit faults. Real mode lists
both. APM Vol. 3 p. 279 lists both faults in all three modes.

With CS.D clear, SI = FFFFh, a 64 KiB segment and a permitted
port, 6F delivered #GP(0) and 36 6F delivered #SS(0) in protected
and virtual-8086 mode in both KVM guests. The [64-bit KVM
difference](review-out.md#ss-override-in-64-bit-mode) involves
a different rule and a noncanonical address.

**Suggested correction.** Add #SS(0) for an SS limit violation to
the protected and virtual-8086 lists and a #GP(0) for other source
segment limit violations to the virtual-8086 list.

<a name="sdm-171"></a>

## MOV to CR3 retains ignored bits and MOV to CR4 checks reserved bits

[Vol. 2B, p. 4-32](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=40)
says attempts to set CR3 bits 11:5 and 2:0 are ignored when PCIDs are
disabled. Does this describe only their effect on address translation?
On each KVM host, in 64-bit and compatibility modes with PCIDE clear,
the guest ORs FE7h into its current CR3 value, writes CR3 and reads
it back. The low twelve bits read as FE7h. KVM can intercept control
register accesses, so this observation concerns what the guest can
read and leaves native readback open.

The same page specifies #GP(0) for reserved bits in CR4. The
[compatibility-mode list on p. 4-33](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=41)
omits this condition, although the protected and 64-bit lists include
it. Setting bit 15 in the guest's CR4 gives #GP(0) on both hosts in
both tested modes. The [System CR tests](../kvm/kvm-tests-system.cpp)
cover both questions.

<a name="sdm-172"></a>

## VORPD describes a dword broadcast for qword elements

The description on [Vol. 2B, p. 4-165](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=173)
gives a 32-bit memory source for EVEX broadcast. The table on the
same page gives m64bcst at all three vector lengths. The operation on
p. 4-166 uses bits 63:0. AMD APM Vol. 4 pp. 368–369 agrees with the
table. Both KVM hosts completed an active VORPD broadcast with eight
mapped bytes and raised #PF with seven. For VORPS the boundary was
four bytes.

<a name="sdm-173"></a>

## The PABS and PACKSS operations omit some MMX forms

[Vol. 2B, pp. 4-179–181](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=187)
give the MMX operation for PABSB. PABSW and PABSD start at 128 bits
despite the MMX entries on p. 4-177. The [PACKSSWB and PACKSSDW
operations](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=193)
also start at 128 bits. Page 4-183 lists MMX forms for both, and
Figure 4-6 illustrates MMX PACKSSDW. Both hosts took four word or
two doubleword absolute values per MMX register. The packs filled
the low 32 bits from the old destination and the high 32 bits from
the second input after signed saturation.

<a name="sdm-174"></a>

## EVEX VPACKUSDW reads an undefined temporary for masking

[Vol. 2B, pp. 4-193–195](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=201)
assign the saturated words directly to DEST. The final mask loop reads
TMP_DEST, which the operation never initializes. An early write to
DEST would also lose the old values required for merging. Each word
should go to TMP_DEST first, as for VPACKSSDW on pp. 4-189–190.
The [description on p. 4-191](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=199)
names only ZMM as the destination, though the table also gives XMM
and YMM. The two hosts agreed on merging, zeroing and clearing bits
above VL at all three widths.

<a name="sdm-175"></a>

## VPACKUSDW has overlapping and reversed bit ranges in its upper lanes

The 512-bit case on [Vol. 2B, pp. 4-194–195](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=202)
has several indexing errors. Numbering from zero, word 20 should
occupy bits 335:320 and take its in-range value from TMP at the same
offset. The printed range 335:304 also covers word 19 and the
in-range branch reads word 4. For word 22, the low half of the
second source's doubleword 10 is 335:320, printed as 315:320.
Words 29–31 should use 479:464, 495:480 and 511:496. The printed
ranges have widths 12, 16 and 20. With distinct in-range inputs,
both hosts produced four independent 128-bit lanes, each containing
four words from the first source followed by four from the second.

<a name="sdm-176"></a>

## VPADDD and PADDSW give inconsistent repetition bounds

[Vol. 2B, p. 4-205](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=213)
names the second and seventh doublewords between the explicitly
written first and eighth sums of VEX.256 VPADDD. All six intermediate
sums are required. The [MMX PADDSW operation on p. 4-210](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=218)
also names the second and seventh words. Its four-word result has
only two intermediate words, the second and third. Both hosts added
all elements in each form.

<a name="sdm-177"></a>

## Four VEX.128 saturating adds say to subtract the middle elements

The repetition comments for [VPADDSB and VPADDSW](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=217)
on pp. 4-209–210 and [VPADDUSB and VPADDUSW](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=221)
on pp. 4-213–214 specify subtraction for the intermediate elements.
The explicit sums at either end, the descriptions and the EVEX loops
agree with the two KVM hosts. Every element uses addition with the
specified signed or unsigned saturation.

<a name="sdm-178"></a>

## The 128-bit saturating byte additions skip a byte and reverse a slice

[Vol. 2B, p. 4-209](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=217)
and [p. 4-213](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=221)
end the repetition at the fourteenth byte in both the legacy and
VEX.128 forms of PADDSB and PADDUSB. The next explicit sum is the
sixteenth. The repetitions should include the fifteenth byte. The
last sum uses the reversed range 111:120 for the first input in
legacy PADDSB, VEX.128 VPADDSB and VEX.128 VPADDUSB. That input
should use bits 127:120, matching the second input. Both hosts
performed all sixteen additions.

<a name="sdm-179"></a>

## PALIGNR alignment and the upper lane of VPALIGNR

The 128-bit memory alignment requirement on
[Vol. 2B, p. 4-217](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=225)
appears to include the vector encodings. With ordinary alignment
checking disabled and the data at an aligned address plus one, the
legacy instruction raises #GP on both hosts. VEX.128 and EVEX.128
complete. The [packed immediate tests](../kvm/kvm-tests-avx-perm.cpp)
check the same address with all three encodings.

For VEX.256 the last assignment on
[p. 4-218](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=226)
writes a 128-bit value to bits MAXVL−1 through 128. On a processor
with ZMM registers this range is 384 bits wide.

**Question for Intel.** Should the alignment rule be limited to the
legacy encoding, and should the last assignment write bits 255:128
and separately clear the bits above 255?

<a name="sdm-180"></a>

## PAUSE and the B bit in a REX prefix

[PAUSE, Vol. 2B, p. 4-226](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=234)
gives F3 90. [XCHG, Vol. 2D, p. 6-32](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=35)
uses 90h plus the register number. REX.B selects register 8 even
when the low three bits of that number are zero. Which decoding
applies with both F3 and REX.B?

| Bytes in 64-bit mode | Emerald Rapids | Zen 4 |
|---|---|---|
| 41 90 or F2 41 90 | XCHG EAX, R8D | XCHG EAX, R8D |
| 66 F3 41 90 | PAUSE | XCHG AX, R8W |
| F3 41 90 | PAUSE | XCHG EAX, R8D |
| F3 49 90 | PAUSE | XCHG RAX, R8 |
| F3 41 91 | XCHG EAX, R9D | XCHG EAX, R9D |

Both native execution and [KVM](../kvm/kvm-tests-hints.cpp) give
these register effects. On the Xeon the F3 90 cases with REX.B
also take about as long as ordinary PAUSE in a tight loop.

**Question for Intel.** Is the F3 90 decoding guaranteed to ignore
REX.B on Intel processors?

<a name="sdm-181"></a>

## The middle elements and final word of packed averages

The repetitions on [Vol. 2B, p. 4-228](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=236)
omit the penultimate byte for both legacy PAVGB widths and the
penultimate word for XMM PAVGW, counting elements from one as on
the next page. The VEX.256 VPAVGW operation on
[p. 4-229](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=237)
ends with a destination range starting at bit 14 for a single
16-bit result whose source ranges start at bit 240.

**Question for Intel.** Should the middle ranges be bytes 2–7
and 2–15 and words 2–7, and the last VPAVGW word bits 255:240?

<a name="sdm-182"></a>

## Upper bits of the 256-bit packed averages and blends

The VEX.256 operations for [VPAVGB and VPAVGW](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=237),
[VPBLENDVB](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=242)
and [VPBLENDW](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=244)
stop with the last YMM element. Their VEX.128 counterparts specify
the upper zeroing. Both test CPUs clear bits 511:256 on the 256-bit
forms as well. The [16-bit protected-mode tests](../kvm/test-vm86.cpp)
compare those bits after starting with all ones.

**Question for Intel.** Could the four operations explicitly clear
bits MAXVL−1 through 256 as well?

<a name="sdm-183"></a>

## PBNDKB references two names for the input and control byte

The Operation on [Vol. 2B, p. 4-239](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=247)
loads TMP_BIND_STRUCT and tests KEY_GENERATION_CTRL, then refers to
KEY_GENERATION_CONTROL. On [p. 4-240](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=248)
the output assignment refers to IN_BIND_STRUCT, which has no prior
definition. Neither of the two test machines advertises PBNDKB.

**Question for Intel.** Should both references use
`TMP_BIND_STRUCT.BTDATA.KEY_GENERATION_CTRL`?

<a name="sdm-184"></a>

## VPCLMULQDQ with VEX.L set

The exception list on [Vol. 2B, p. 4-244](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=252)
requires #UD whenever VEX.L is one. This conflicts with the
VEX.256 row on [p. 4-242](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=250)
and the two iterations in the operation. Both hosts advertise
CPUID.07H.00H:ECX[10]. The [KVM tests](../kvm/kvm-tests-avx-perm.cpp)
execute the 256-bit form with four combinations of selection bits.

**Question for Intel.** Should the VEX.L check be qualified by the
absence of the VPCLMULQDQ extension?

<a name="sdm-185"></a>

## VPCLMULQDQ source identity and product count

The 256- and 512-bit opcode rows on
[Vol. 2B, p. 4-242](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=250)
describe two multiplies per 128-bit lane. Also, the note below
[Table 4-14](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=251)
identifies the first source with the destination and preserves
bits above bit 127. The operand table gives the first source its
own vvvv field on VEX and EVEX forms. The Operation uses one
multiply per lane and clears the bits above the selected width.
Tests with three distinct registers confirm that reading.

**Question for Intel.** Should the opcode rows give one product per
lane and the note limit the implicit first source and upper-bit
preservation to the legacy encoding?

<a name="sdm-186"></a>

## PCMPESTRM and PCMPISTRM expand each bit to the source element width

[Vol. 2B, Table 4-6, p. 4-3](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=5)
says the expanded mask width depends on `imm8[1]`.
[Table 4-1](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=3)
assigns signedness to bit 1 and element width to bit 0.

Fill the first operand with 11h and use three low bytes of 11h followed
by thirteen of 22h in the second. Set both explicit lengths to nine.
On the Xeon and Ryzen, both instructions and their VEX forms gave
XMM0 = FFFFh for 41h (one matching word) and XMM0 = FFFFFFh for 42h
(three matching bytes).

**Suggested correction.** Change the bit reference in the byte/word
mask row to `imm8[0]`.

<a name="sdm-187"></a>

## PCMPESTRI and PCMPESTRM select the length limit with bit 0

The length saturation paragraphs for
[PCMPESTRI, p. 4-254](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=262)
and [PCMPESTRM, p. 4-256](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=264)
refer to `imm8[bit3]`. That bit is part of the aggregation mode in
[Table 4-2](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=4).
With EAX = EDX = 9 on both hosts, SF and ZF were both set for 00h and
08h, and both clear for 01h and 09h, with either legacy or VEX encoding.

**Suggested correction.** Use `imm8[0]` to select a limit of 16 bytes
or 8 words, as in Table 4-1.

<a name="sdm-188"></a>

## PCMPESTRI and PCMPESTRM flag descriptions omit the wide lengths

The SF and ZF definitions on
[pp. 4-254](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=262)
and [4-256](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=264)
name only EAX and EDX. The effective operand size tables on pp. 4-254
and [4-257](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=265)
already give RAX and RDX for REX.W. The same choice governs the flags.

With RAX = RDX = 100000000h and imm8 = 0, both CPUs set SF and ZF
with W=0 and cleared both with W=1 in 64-bit code. REX.W and VEX.W
gave the same result. The [earlier model fix](#reviewed-and-set-aside)
addressed truncation before taking the magnitude.

**Suggested correction.** Refer to Length 1 and Length 2 from the
tables in the flag definitions. Label the 64-bit length rows for both
REX.W and VEX.W.

<a name="sdm-189"></a>

## EVEX.512 VPCMPGTD writes sixteen mask bits

The operation on
[Vol. 2B, p. 4-262](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=270)
uses `(KL, VL) = (4, 128), (8, 256), (8, 512)`. The last pair would
discard comparisons 8–15. On both hosts, `62 F1 75 48 66 C2` compared
ZMM1 with ZMM2 and wrote AAAAh to K0. ZMM1 alternated INT32_MIN and
INT32_MAX, starting with INT32_MIN. ZMM2 matched every fourth element
starting at index zero and held the bitwise complement elsewhere.

**Suggested correction.** Use `(16, 512)` for the last pair, consistent
with the 16-bit mask intrinsic on p. 4-263.

<a name="sdm-190"></a>

## PCMPGTD intrinsic label

[Vol. 2B, p. 4-263](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=271)
labels `_mm_cmpgt_epi32` as `(V)DCMPGTD`. The opcode table on p. 4-258
and GCC output with `-msse2` and `-mavx` both identify PCMPGTD and
VPCMPGTD.

**Suggested correction.** Use `(V)PCMPGTD`.

<a name="sdm-191"></a>

## VPCMPGTD and VPCMPGTQ broadcast different element sizes

The last paragraph of
[PCMPGTQ, p. 4-264](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=272)
names VPCMPGTD/Q together for a 64-bit memory broadcast.
[Page 4-260](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=268)
specifies a 32-bit broadcast for VPCMPGTD. In KVM on both hosts, the
last four mapped bytes sufficed for VPCMPGTD and the last eight for
VPCMPGTQ. Moving the source forward by one byte in each case gave
#PF at all three vector lengths.

**Suggested correction.** Restrict the paragraph on p. 4-264 to VPCMPGTQ.

<a name="sdm-192"></a>

## The PDEP intrinsic takes a 64-bit mask

[Vol. 2B p. 4-283](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=291)
declares the mask of `_pdep_u64` as `unsigned __int32`. The W1 row on
p. 4-282 and the loop bound both require 64 bits. With source 1 and just
mask bit 63 set, the result is 8000000000000000h. G++ 13.3 with
`-mbmi2` declares both arguments as `unsigned long long`.
The [BMI tests](../kvm/kvm-tests-alu.cpp) exercise every single-bit mask
in the instruction on both hosts.

<a name="sdm-193"></a>

## VPEXTRQ selects a qword

The VEX and EVEX rows on [Vol. 2B p. 4-286](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=294)
describe a dword offset for VPEXTRQ. The offset unit is a qword.
The operation on p. 4-287 uses bit 0 of the immediate and multiplies
by 64. The heading there calls VPEXTRD `VPEXTRTD`. Both CPUs extracted
the high qword for FFh and the low qword for F0h in the
[element tests](../kvm/kvm-tests-avx-mov.cpp).

<a name="sdm-194"></a>

## PEXTRW clears bit 16 and extends the register fields separately

[Vol. 2B p. 4-289](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=297)
says the destination above bit 16 is cleared. Bit 16 is cleared too,
as p. 4-290 specifies. The same paragraph on extended registers
mentions only REX.R. With C5, REX.R extends the GPR destination and
REX.B extends the XMM source. With 0F 3A 15 their roles switch.
The corresponding note for PINSRB/D/Q on
[p. 4-306](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=314)
also needs REX.B to name an extended GPR source.

<a name="sdm-195"></a>

## VPINSRQ outside 64-bit mode

Note 2 on [Vol. 2B p. 4-305](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=313)
says W is ignored outside 64-bit mode. The VEX paragraph on p. 4-306
says VPINSRQ raises #UD there. In 32-bit compatibility mode the
Xeon executed VEX.W1 opcode 22 as VPINSRD for both register and
memory sources. Zen 4 raised #UD. Both hosts executed EVEX.W1 as
VPINSRD. The [element tests](review-extract.md) distinguish these
cases. The last sentence on p. 4-305 also omits the count width for
qwords. The selector uses 1, 2 or 4 low bits for qwords, dwords or
bytes respectively.

<a name="sdm-196"></a>

## PINSR exception classes

[Vol. 2B p. 4-307](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=315)
and [p. 4-309](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=317)
label both exception classes EVEX. The first entry should say non-EVEX
for Table 2-22 (Type 5). Table 2-59 (Type E9NF) applies to EVEX.
The corresponding extraction instructions distinguish them on
pp. 4-288 and 4-291. The MMX form also has its own note on p. 4-308.

<a name="sdm-197"></a>

## VPINSRW source order

The four-operand paragraph on [Vol. 2B p. 4-308](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=316)
takes the inserted word from the first source. The operation on
p. 4-309 takes it from the second source, a GPR or memory. The first
source is the XMM register supplying the other seven words. Both CPUs
follow the operation with distinct source and destination registers
in the [element tests](../kvm/kvm-tests-avx-mov.cpp).

<a name="sdm-198"></a>

## Six AVX2 horizontal operations allow VEX.L=1

The Other Exceptions lists for
[PHADDSW](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=301),
[PHADDW/PHADDD](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=305),
[PHSUBSW](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=309)
and [PHSUBW/PHSUBD](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=312)
give #UD for VEX.L=1. Their own opcode tables and APM Vol. 4
pp. 487–494 and 497–504 include the AVX2 forms. On both CPUs
`C4 E2 F5 op C2` executes with op = 01, 02, 03, 05, 06 and 07.
The m256 forms also complete with 32 bytes left on the mapped
page and fault with just 31.

**Suggested correction.** Remove the unconditional length restriction
from these four entries. Keep it for VPHMINPOSUW on p. 4-299.

<a name="sdm-199"></a>

## VPHADDSW and VPHADDW pair the wrong source words

The VEX.256 operations on
[Vol. 2B p. 4-293](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=301)
and [p. 4-296](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=304)
start the upper half of SRC2 at word 7. This crosses the 128-bit
boundary. VPHADDSW also uses two 32-bit slices for result word 14.
With SRC2 words 100 through 115, both instructions on both CPUs
return 217, 221, 225 and 229 in words 12 through 15, as in APM
Vol. 4 pp. 489 and 492.

**Suggested correction.** Pair SRC2 words (8,9), (10,11), (12,13)
and (14,15) in order. Apply signed word saturation for VPHADDSW.

<a name="sdm-200"></a>

## Two VPHADDD sums share the wrong label

[Figure 4-10 on p. 4-295](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=303)
labels three intermediate sums S3. For X = 0 through 7 and
Y = 100 through 107, both processors returned 1, 5, 201, 205,
9, 13, 209, 213 in low-to-high order. The Operation on p. 4-296
and APM Vol. 4 p. 487 give the same lane order.

**Suggested correction.** Label Y5 + Y4 as S6 and Y3 + Y2 as S5.
Keep S3 for X7 + X6.

<a name="sdm-201"></a>

## VPHSUB and VPMADD operand roles

The RVM rows on [p. 4-300](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=308)
and [p. 4-302](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=310)
mark ModRM.reg as read and written. VPHSUBSW, VPHSUBW and VPHSUBD
take both inputs from VEX.vvvv and ModRM.r/m. The opening prose
for [(V)PMADDUBSW](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=318)
and [PMADDWD](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=321)
also describes the destination as the first multiplicand. This
applies to the legacy forms. On both CPUs changing the old VEX
destination leaves the result unchanged.

**Suggested correction.** Mark the RVM destination write-only.
Describe the two sources separately from the destination in the
extended forms. EVEX merging retains the old inactive elements.

<a name="sdm-202"></a>

## Horizontal integer m128 alignment depends on the encoding

The descriptions on [pp. 4-292 and 4-294](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=300),
[pp. 4-300 and 4-302](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=308)
and [p. 4-310](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=318)
appear to require every m128 source to be 16-byte aligned. With
MXCSR.MM clear on both CPUs, an address one byte past a 16-byte
boundary raised #GP for the legacy XMM forms. The same address
worked for all seven VEX.128 forms and EVEX.128 VPMADDUBSW.

**Suggested correction.** Limit the alignment sentence to legacy
XMM encodings. See Vol. 2A Tables 2-21 and 2-52.

<a name="sdm-203"></a>

## Four VPMADDWD intrinsics use oversized masks

[Vol. 2B p. 4-315](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=323)
lists a 32-bit mask for the 512-bit mask and maskz intrinsics and
a 16-bit mask for their 256-bit counterparts. Each mask bit controls
one 32-bit sum, as in the KL values above the list and APM Vol. 4
p. 518. Native tests on both CPUs selected the last result with
bit 15 for ZMM and bit 7 for YMM.

**Suggested correction.** Use `__mmask16` for the two
`_mm512_*madd_epi16` intrinsics and `__mmask8` for the corresponding
`_mm256_*` functions, as in GCC 13's `avx512bwintrin.h` and
`avx512vlbwintrin.h`.

<a name="sdm-204"></a>

## Packed byte comparisons use eight-bit operands and destinations

The MMX operations for
[PMAXUB, Vol. 2B p. 4-324](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=332)
and [PMINUB, p. 4-342](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=350)
compare the low byte of the destination to SRC[17:0]. Use SRC[7:0]
in both comparisons. An input with low bytes 80h and 7Fh and nonzero
bits 17:8 in the second source distinguishes the two readings. Both
CPUs select 80h for PMAXUB and 7Fh for PMINUB.

The second-source assignments for the low byte of legacy XMM and
VEX.256 PMAXUB (pp. 4-324–325),
[PMINSB (pp. 4-333–334)](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=341)
and PMINUB (pp. 4-342–343) write DEST[15:0]. Use DEST[7:0] there
as well. Each byte is independent.

<a name="sdm-205"></a>

## VEX.256 VPMAXUB and VPMAXUW preserve all 256 result bits

The final assignments in
[Vol. 2B, pp. 4-325–326](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=333)
clear DEST[MAXVL−1:128] after computing the upper half of the YMM
result. Start the clear at bit 256. Both CPUs return nonzero maxima
above bit 127 with the [packed input patterns](../kvm/kvm-tests-avx-int.cpp).
Compare the corresponding minima on pp. 4-343–344.

<a name="sdm-206"></a>

## Legacy packed dword minima and maxima repeat for two middle dwords

The 128-bit legacy operations for
[PMAXSD, Vol. 2B p. 4-320](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=328),
[PMAXUD, p. 4-329](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=337),
[PMINSD, p. 4-338](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=346)
and [PMINUD, p. 4-347](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=355)
repeat the comparison for words two through seven. The explicit
first and last comparisons cover bits 31:0 and 127:96. Repeat for
the second and third dwords, as in the VEX.128 operations.

<a name="sdm-207"></a>

## PMOVMSKB uses REX.B to extend the XMM source

[Vol. 2B, p. 4-350](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=358)
attributes both additional register sets to REX.R. That bit extends
ModR/M.reg, the destination GPR. REX.B extends ModR/M.r/m for the
XMM source. Both CPUs decode `66 44 0f d7 c2` as PMOVMSKB R8D,XMM2
and `66 41 0f d7 c2` as PMOVMSKB EAX,XMM10.

The opening description allows just the low byte or word of the
destination. Include the low dword for the YMM form. Its mask has
32 bits, as stated in the next sentence and shown on p. 4-351.

<a name="sdm-208"></a>

## VPMOVSXWD and VPMOVZXWD read exactly 256 source bits at VL = 512

The last word-to-dword expansion on
[Vol. 2B, p. 4-357](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=365)
and [p. 4-367](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=375)
passes SRC[256:192] to a helper expecting four words. Use
SRC[255:192]. The operand tables specify YMM or m256, and both
hosts successfully load from the last 32 mapped bytes. An
unmasked load one byte farther on faults.

<a name="sdm-209"></a>

## EVEX PMOVSX and PMOVZX refer to two names for the temporary result

The EVEX operations on
[Vol. 2B, pp. 4-355–358](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=363)
and [pp. 4-365–368](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=373)
write extended elements to TMP_DEST, then read TEMP_DEST for
enabled lanes. Use TMP_DEST throughout the twelve operations.

The [opcode table on p. 4-363](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=371)
also prints the first EVEX.128 opcode as `EVEX.128.66.0F38 30.WIG`.
Use `EVEX.128.66.0F38.WIG 30 /r`, matching the longer forms and
the [indexed encoding](instruction-forms.tsv).

<a name="sdm-210"></a>

## The VPMULDQ zeroing intrinsics need a z suffix

[Vol. 2B, p. 4-374](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=382)
gives both the three- and four-argument 128-bit forms the name
`_mm_mask_mul_epi32`. The same duplication occurs for 256 bits.
The three-argument forms have no merge source and should be
`_mm_maskz_mul_epi32` and `_mm256_maskz_mul_epi32`, as in GCC's
`avx512vlintrin.h`. The 512-bit pair on the same page already makes
this distinction. The [operation on p. 4-373](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=381)
supports merging and zeroing at all three lengths.

<a name="sdm-211"></a>

## Qualify the 128-bit alignment rule for PMULHRSW

[Vol. 2B, p. 4-375](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=383)
requires 16-byte alignment for a 128-bit memory source. That rule
applies to the legacy XMM encoding. The VEX and EVEX cases follow
the respective Type 4 and E4.nb rules referenced on
[p. 4-378](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=386).

With RDI pointing one byte past a 16-byte boundary in a mapped page,
both KVM hosts give #GP(0) for `66 0F 38 0B 07`. They complete
`C4 E2 71 0B 07` and `62 F2 75 08 0B 07` at the same address. The
[tests](../kvm/kvm-tests-avx-int.cpp) also check EDI in compatibility
mode.

<a name="sdm-212"></a>

## Three packed high multiplies refer to an undefined temporary

The EVEX loops for
[VPMULHRSW, p. 4-378](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=386),
[VPMULHUW, p. 4-382](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=390)
and [VPMULHW, p. 4-386](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=394)
assign `temp` and read `tmp`. Use the same name for each pair.
The rounded product contributes bits 16 through 1 of the adjusted
intermediate. The other two instructions take bits 31 through 16
of the unsigned or signed product.

[VPMULHRSW on pp. 4-376–377](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=384)
also misses the closing square bracket on the last source in several
expressions for temp7 and temp15. The VEX.256 expression for temp10
selects `SRC1[75:160]`. Both inputs need bits 175 through 160.
With both input words at index 10 set to 8000h, native
`C4 E2 75 0B C2` produces 8000h there on both CPUs.

<a name="sdm-213"></a>

## VPMULHUW, VPMULHW and VPMULLW accept VEX.L set with AVX2

The VEX.128 descriptions on
[Vol. 2B, p. 4-380](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=388),
[p. 4-384](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=392)
and [p. 4-392](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=400)
state that VEX.L = 1 causes #UD. Each following paragraph and the
corresponding opcode table describe the 256-bit form. On an AVX2
processor, VEX.L selects the vector length. Both KVM guests execute
`C5 F5 E4 C2`, `C5 F5 E5 C2` and `C5 F5 D5 C2` as YMM operations.
Qualify the exception to cover a processor lacking AVX2.

<a name="sdm-214"></a>

## VPMULLW computes low words and legacy PMULLW preserves the upper vector

The VEX.128 row on
[Vol. 2B, p. 4-391](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=399)
specifies dword inputs and low 32-bit products.
[The operation on p. 4-393](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=401)
selects the low 16 bits of each word product. With low input dwords
00018000h and 40008000h, both CPUs produce 40000000h in the low
dword of `C5 F1 D5 C2`. A dword multiply would give C0000000h.

[Page 4-392](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=400)
clears bits MAXVL−1 through 256 after the legacy XMM operation.
The VEX.256 operation is missing. Move this clearing step into the
VEX.256 operation after writing its sixteen products. In native tests
on both CPUs, word 31 in ZMM0 retained its initial 0020h after
`66 0F D5 C2` and became zero after `C5 F5 D5 C2`. APM Vol. 4
pp. 614–616 also distinguishes the legacy and extended forms.

<a name="sdm-215"></a>

## An unsigned dword product fits in a qword

[Vol. 2B, p. 4-396](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=404)
discusses discarding a carry when the PMULUDQ result exceeds 64 bits.
The largest possible unsigned product is
`FFFFFFFFh × FFFFFFFFh = FFFFFFFE00000001h`. There is no carry beyond
bit 63. The MMX instruction reads an entire qword from memory and
multiplies its low dword by the destination's low dword. The same
page also leaves off the closing square bracket on `SRC2[95:64]` in
the VEX.256 operation.

<a name="sdm-216"></a>

## POP register extension and stack pointer destination

[Vol. 2B p. 4-399](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=407)
names REX.R for R8–R15. Both the opcode register and ModR/M.r/m
are extended by REX.B. On both hosts, `41 58` and `41 8F C0` pop
into R8. Replacing 41h with 44h selects RAX. The
[8F /0 descriptions](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=406)
mention only memory even though the mnemonic and operand table
also allow registers.

The operation writes DEST before incrementing the stack pointer.
That ordering would add the slot size to a value popped into SP,
ESP or RSP. The description gives the correct order for POP ESP.
The register write wins on both hosts, for both opcodes.

<a name="sdm-217"></a>

## POP segment selector read width

The [POP operation on pp. 4-399–400](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=407)
implies a full operand-size read. The width matters at a page
boundary. With two bytes left on the page and the following page
unmapped, a valid selector suffices for a dword or qword POP FS
on Emerald Rapids. It advances the stack pointer by four or eight.
Zen 4 raises #PF. Both fault with only one byte left. POP GS gives
the same result, as do the legacy dword pops of DS, ES and SS.

An SS limit of FFFFh and SP = FFFEh distinguish the same behaviors
in 16-bit protected and virtual-8086 code. POP DS with 66h succeeds
on Intel and raises #SS(0) on AMD. The real-address and virtual-8086
[exception lists on p. 4-402](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=410)
omit #SS, even for a word pop at FFFFh.

<a name="sdm-218"></a>

## POP segment privilege checks

The [protected-mode](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=409)
and [64-bit](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=410)
exception lists require both RPL and CPL to exceed DPL for a data
or nonconforming code segment. The operation uses OR, consistent
with APM Vol. 3 p. 286. With CPL = DPL = 0, popping a data
selector 13h into FS raises #GP(10h) on both hosts.

<a name="sdm-219"></a>

## POPA access to the discarded stack pointer

[Vol. 2B p. 4-403](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=411)
shows only an increment of ESP for the saved SP or ESP. This
misses an observable read. A read/write breakpoint on the first
byte of the fourth slot produces #DB on both hosts, in both
operand sizes. APM Vol. 3 p. 287 describes a pop and discard.
The increment also uses SP when SS.B is clear, including when the
16-bit stack wraps between two reads.

<a name="sdm-220"></a>

## POPCNT zero input

The [flags paragraph on p. 4-405](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=413)
first includes ZF among the cleared flags and then assigns ZF
from the zero test. Only OF, SF, AF, CF and PF are cleared
unconditionally. A zero source sets ZF in all three widths,
as shown by the APM Vol. 3 p. 288 flags table and both hosts.

<a name="sdm-221"></a>

## POPF privilege and operand-size overrides

The [description on p. 4-407](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=415)
lists IF among the flags preserved at nonzero CPL even when
CPL ≤ IOPL. The [word operation on p. 4-409](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=417)
allows changing IF at any nonzero CPL. [Table 4-20](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=416)
and APM Vol. 3 p. 291 agree on the actual test. IF is writable
when CPL ≤ IOPL. At CPL 3 a word pop setting IF preserves a
cleared IF with IOPL 0 and sets it with IOPL 3.

The [virtual-8086 exception list on p. 4-410](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=418)
also lists an operand-size override as an unconditional #GP.
With IOPL 3, `66 9D` executes on both hosts. It raises #GP(0)
for IOPL below 3, including with VME enabled.

<a name="sdm-222"></a>

## POR source operands and the missing VPORQ operation

The VEX descriptions on [Vol. 2B p. 4-411](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=419)
assign the memory alternative to operand 2. The syntax and encoding
table put it in operand 3. The operations on
[p. 4-412](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=420)
end after VPORD. VPORQ needs the same loop with 64-bit elements,
2, 4 or 8 mask bits and an optional m64 broadcast. The
[Packed shuffles tests](../kvm/kvm-tests-avx-int.cpp) exercise this
at all three lengths, including the boundary where only the first
element is mapped. See also APM Vol. 4 pp. 1545–1546.

On [p. 4-413](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=421),
the second input of `_mm256_or_epi64` should have type `__m256i`.
`_mm256_mask_or_epi32` also has an extra comma before the closing
parenthesis.

<a name="sdm-223"></a>

## PREFETCHIT0 and PREFETCHIT1 outside 64-bit mode

The table on [Vol. 2B p. 4-414](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=422)
marks these rows V/I. The [description on p. 4-415](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=423)
specifies NOP behavior outside 64-bit RIP-relative addressing or
without PREFETCHI. Clarifying the 32-bit column would help readers
distinguish an unavailable hint from a faulting encoding. The
[Prefetch hints tests](../kvm/kvm-tests-hints.cpp) and
[16-bit tests](../kvm/test-vm86.cpp) complete 0F 18 /6 and /7
without a data fault in compatibility, protected and virtual-8086
modes on the Xeon Platinum 8562Y+ and Threadripper 7980X. Neither
CPU advertises the instruction prefetch feature.

<a name="sdm-224"></a>

## VPSADBW sums in the upper half of ZMM

The EVEX.512 operation on [Vol. 2B p. 4-420](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=428)
computes TEMP32 through TEMP63 but reuses TEMP0 through TEMP31
for the upper four sums. They should use groups 32–39, 40–47,
48–55 and 56–63 respectively. Both 256-bit paths on the same
page should clear bits 255:208 after writing the fourth sum.
The shorter operations on [p. 4-421](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=429)
also omit byte 1 from the repetition ranges.

Use `62 F1 75 48 F6 C2` with ZMM1 clear and each group of eight
bytes in ZMM2 filled with FFh, FEh, FDh, FCh, FBh, FAh, F9h and
F8h in increasing address order. Both CPUs produce the quadwords
2040, 2032, 2024, 2016, 2008, 2000, 1992 and 1984 in that order.
See [the regression](../kvm/kvm-tests-avx-int.cpp) and the
[description on p. 4-419](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=427).

<a name="sdm-225"></a>

## VPSHUFD upper lane

The VEX.256 description on [Vol. 2B p. 4-427](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=435)
gives the upper destination range as 255-1:128. The fourth
doubleword in that lane includes bit 255, as shown in the
[operation on p. 4-428](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=436).
The range should read 255:128.

<a name="sdm-226"></a>

## VPSHUFHW selectors and VPSHUFHW/LW mask sizes

[Vol. 2B p. 4-430](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=438)
lists five possible indices for a two-bit selector. Each selector
chooses one of the four words in the high quadword. The statement
about #UD for VEX.L=1 should account for the AVX2 row.
`C4 E1 7E 70 C2 1B` reverses those words in both 128-bit lanes
on both CPUs. In the [VEX.256 operation on p. 4-431](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=439),
the range 207192 should read 207:192.

The 256- and 512-bit masked intrinsics on
[pp. 4-432](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=440)
and [4-435](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=443)
use masks half the required width. Each output word has its own
mask bit, including words copied from the unshuffled half.
The respective mask types should be `__mmask16` and `__mmask32`.

<a name="sdm-227"></a>

## PSHUFW with REX.R

[Vol. 2B p. 4-436](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=444)
says REX.R selects XMM8–15 for PSHUFW. The NP form operates only
on MMX registers or memory. On both CPUs `44 0F 70 07 1B` still
writes MM0, as checked by the following MOVQ2DQ in the
[Packed shuffles tests](../kvm/kvm-tests-avx-int.cpp).

<a name="sdm-228"></a>

## VPSIGN source operands and VEX.L

The opening paragraph on [Vol. 2B p. 4-438](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=446)
describes the destructive legacy forms. With VEX, operand 2
supplies the data and operand 3 the sign control. The old value of
operand 1 plays no role. The #UD entry on
[p. 4-440](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=448)
rejects VEX.L=1 unconditionally, in conflict with the AVX2 rows
on [p. 4-437](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=445).
The [Packed shuffles tests](../kvm/kvm-tests-avx-int.cpp) execute
`C4 E2 75 08 C2` and the corresponding 09h and 0Ah forms on
both hosts, matching the 256-bit operations on p. 4-439.

<a name="sdm-229"></a>

## EVEX uniform shifts use all 64 low bits of the count

The descriptions on
[p. 4-446](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=454),
[p. 4-458](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=466)
and [p. 4-470](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=478)
describe an eight-bit variable count. Only the immediate is eight
bits. An XMM or m128 count supplies the same unsigned low qword to
every element. Setting bit 63 alone produces zero or sign fill on
both hosts. Changing the high qword has no effect on the result,
but the memory form still needs the full 16 bytes even with an
empty writemask. See [the packed shift tests](review-packed-shifts.md).

<a name="sdm-230"></a>

## EVEX.256 VPSLLW by an immediate shifts left

In the VL = 256 branch of the immediate VPSLLW operation on
[p. 4-449](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=457)
the helper name says RIGHT. The other two vector lengths, the
register-count form and APM Vol. 4 p. 652 all specify a left shift.
Both hosts transform the low word CBA9h into 9752h with count one.

<a name="sdm-231"></a>

## The EVEX logical qword shifts need consistent vector bounds

On [p. 4-451](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=459)
the immediate VPSLLQ operation ends at the masked element loop.
It omits clearing DEST[MAXVL-1:VL]. The register-count operation
on p. 4-452 includes that step. Both forms cleared the upper bits
on both CPUs, including with merging masking.

On [p. 4-475](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=483)
VPSRLQ with an XMM or m128 count computes both halves of a 512-bit
temporary unconditionally before repeating the work for the chosen
VL. The first two assignments refer to bits outside shorter source
operands. The VL-specific assignments already supply every result.

<a name="sdm-232"></a>

## PSRLDQ uses REX.B for its XMM operand

The REX.R sentence on
[p. 4-465](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=473)
conflicts with the /3 encoding. ModR/M.reg selects the operation
and r/m selects the read-write register. On both processors
66 41 0F 73 D9 03 shifted XMM9 and 66 44 0F 73 D9 03 shifted XMM1.
The REX.R guidance in PSLL, PSRA and PSRL applies to their /r
forms. Their immediate forms also use REX.B.

<a name="sdm-233"></a>

## MMX logical shifts clear a 64-bit result for oversized counts

On [p. 4-446](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=454)
and [pp. 4-470–471](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=478)
six branches assign zero to DEST[64:0]. The destination is [63:0].
The MMX write also sets physical x87 register bits [79:64] to ones,
as verified with both register and immediate counts on both hosts.
The count lists in the MMX paragraphs here and on
[p. 4-457](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=465)
omit the immediate alternative shown in the opcode tables.

<a name="sdm-234"></a>

## The VEX packed shift data source must be a register

The VEX.256 paragraphs on
[p. 4-446](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=454),
[p. 4-457](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=465)
and [p. 4-470](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=478)
allow a memory data source. VEX permits memory only for an m128
count. With an immediate, vvvv gives the destination and r/m must
be a register. Several operation headings omit that source and give
the legacy register-count forms an extra operand, for example on
[p. 4-451](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=459).
Both VEX lengths raised #UD on memory data sources on both CPUs.
The immediate arithmetic shift note on
[p. 4-458](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=466)
also includes 73 /4. The opcodes are 71 /4 and 72 /4. VPSRAQ
selects EVEX.W1 72 /4, as listed on p. 4-456.

<a name="sdm-235"></a>

## VPSUBD and VPSUBQ each have a single broadcast width

[Vol. 2B, p. 4-481](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=489)
and [p. 4-488](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=496)
each mention both 32- and 64-bit memory sources for a broadcast.
The opcode rows and operations specify a dword for VPSUBD and a
qword for VPSUBQ. With a nonempty mask the last four or eight
mapped bytes respectively suffice on both hosts. Moving the source
one byte higher gives #PF.

**Suggested correction.** Specify only m32bcst for VPSUBD and only
m64bcst for VPSUBQ.

<a name="sdm-236"></a>

## Legacy PSUBQ opcode rows reverse the subtraction

[Vol. 2B, p. 4-487](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=495)
describes subtracting the MMX or XMM destination from the second
operand in the first two opcode rows. The description below the
table and the [operation on p. 4-488](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=496)
use the opposite order. The APM and both hosts agree with the
operation for distinct inputs.

**Suggested correction.** Subtract the second operand from the
first in both legacy rows.

<a name="sdm-237"></a>

## The signed saturating subtract loops omit or exceed elements

[Vol. 2B, p. 4-492](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=500)
mentions the seventh word of an MMX PSUBSW operand. There are
only four words. The two 128-bit PSUBSB loops end the repetition
at byte 14 and then assign byte 16, leaving byte 15 unspecified.
Both hosts update the whole register at the selected width.

**Suggested correction.** Use words 2 and 3 for the interior MMX
results, and bytes 2 through 15 in the 128-bit loops.

<a name="sdm-238"></a>

## VPSUBUSB writes a 108-bit slice for its last byte

[Vol. 2B, p. 4-496](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=504)
assigns bits 255 through 148 from an eight-bit difference in the
VEX.256 operation. The 128-bit byte operations also omit byte 15.
This page and [p. 4-495](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=503)
describe addition for the interior MMX results of PSUBUSW and
PSUBUSB. The endpoint operations use subtraction.

**Suggested correction.** Write bits 255 through 248, include
byte 15 in the 128-bit loops and subtract throughout.

<a name="sdm-239"></a>

## The PTEST carry flag rule also applies to legacy SSE

[Vol. 2B, p. 4-498](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=506)
names both encodings for ZF but mentions only VPTEST for CF in
the description. The legacy opcode row and the 128-bit operation
specify both flags. The first operand is a read-only source.
Both hosts set CF when the second operand has no set bits outside
the first, including for legacy PTEST.

**Suggested correction.** State the same CF test for PTEST and
VPTEST, using the complement of the first source.

<a name="sdm-240"></a>

## PTWRITE reads the operand even when tracing is disabled

[Vol. 2B, p. 4-500](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=508)
conditions the operation on trace enables and records the payload
size, but omits the source read and the payload value itself. The
exception lists allow memory faults. With tracing off on the Xeon,
an unmapped byte within the dword or qword produces #PF. A data
breakpoint on the last source byte triggers #DB. One immediately
past the end does not.

**Suggested correction.** Read the source after the opcode checks.
Condition generation of the PTW packet on the trace enables and
specify the selected source bytes as its payload.

<a name="sdm-241"></a>

## A zero second source extends the low half in PUNPCKL

The conversion example in
[Vol. 2B, p. 4-514](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=522)
says PUNPCKLBW and PUNPCKLWD zero-extend high-order bytes and
words. It repeats the explanation of PUNPCKH on p. 4-504. Use the
low half of each 128-bit lane for PUNPCKL, or the low dword for
MMX. Figure 4-22 and the operations on p. 4-515 agree. Both CPUs
produce the low-half results with a [zero second source](../kvm/kvm-tests-avx-int.cpp).

<a name="sdm-242"></a>

## PUNPCK and VPUNPCK write bit 127

The upper ranges on
[Vol. 2B, pp. 4-507–509](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=515)
for HBW, HWD and HDQ, and on
[pp. 4-517–518](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=525)
for LBW and LWD, overlap the last bit of the result.
Use DEST[MAXVL−1:128] for both the legacy preservation and the
VEX.128 clear. The final byte, word or dword comes from source 2,
including bit 127 of the result. Both hosts preserve this computed
bit when set and leave higher vector bits unchanged only for legacy.

<a name="sdm-243"></a>

## Three low interleave operations overwrite the masked result

After the mask loop, the EVEX operations for VPUNPCKLBW,
VPUNPCKLWD and VPUNPCKLDQ on
[Vol. 2B, pp. 4-518–520](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=526)
write a second, unmasked 512-bit interleave to DEST. Delete these
three assignments. They discard merging and zeroing, and for LDQ
bypass the prepared broadcast operand. The LBW and LWD lines would
also undo upper-bit clearing for VL below 512. The equivalent high
operations have no such assignment.

The LBW and LWD headings on p. 4-518 and VPUNPCKHDQ heading on
p. 4-509 should cover all three EVEX lengths. Their KL and VL
lists, opcode tables and the [KVM results](review-unpack.md) agree.

<a name="sdm-244"></a>

## The 512-bit byte and word interleaves take SRC2

In the 512-bit helpers in
[Vol. 2B, pp. 4-505–506](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=513)
and [pp. 4-515–516](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=523),
use slices of SRC2 for the second argument of the 256-bit helpers.
The current SRC is undefined there. The dword and qword helpers
use SRC2 as expected.

The MMX word heading on p. 4-505 should read PUNPCKHWD. On
[p. 4-511](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=519),
the E4NF exception reference should name VPUNPCKHDQ and VPUNPCKHQDQ.
The byte and word instructions use E4NF.nb.

<a name="sdm-245"></a>

## VPXORD and VPXORQ apply masking at the current element

The merging and zeroing clauses on
[Vol. 2B, pp. 4-531–532](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=539)
always name the low dword or qword. Use DEST[i+31:i] for VPXORD
and DEST[i+63:i] for VPXORQ in both clauses, with i calculated at
the top of the loop. A mask with alternating bits set preserves
the computed low element even when the next element is zeroed.
Both CPUs agree at all three lengths.

<a name="sdm-246"></a>

## Masked unpack and XOR intrinsics use narrower argument types

Checked these prototypes with G++ 13.3, `-mavx512f -mavx512bw
-mavx512vl` and static assertions on the function pointer types.

* On [Vol. 2B, p. 4-511](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=519)
  the 128- and 256-bit masked and maskz unpackhi functions for
  epi32 and epi64 should take vector arguments matching their
  result type. They currently take `__m512i` arguments.
* On p. 4-511 and
  [p. 4-521](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=529)
  replace `v s` by `__m128i s` in the 128-bit merging forms of
  unpackhi and unpacklo for epi8 and epi16 and unpacklo for epi32.
* On [p. 4-532](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=540)
  the mask of `_mm_maskz_xor_epi32` should have type `__mmask8`.

<a name="sdm-247"></a>

## PUSHA and PUSHAD stack-limit exceptions in real mode and VM86

[Vol. 2B, pp. 4-526–527](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=534)
lists #GP for SP equal to 7, 9, 11, 13 or 15 in real mode and VM86.
Both hosts delivered #SS for all five values in both modes.

With SS.B clear and a limit of FFFFh, execute `60` or `66 60` in
16-bit code. A word store straddles the limit at an odd initial SP
below 16. A dword store does so at any initial SP below 32 that is
not a multiple of four. SP may wrap between complete stores.
For example, PUSHAD at SP = 2 faults on its first store and at
SP = 30 on its last. Both select vector 12. In real mode a six-byte
exception frame can itself fault at SP = 1, 3 or 5, leading to the
shutdown described on p. 4-526.

Specify #SS when a stack store crosses the limit, including for
PUSHAD. See AMD APM Vol. 3 p. 299 and the
[real-mode](../system-emu/tests/test-basic.cpp) and
[VM86](../kvm/test-vm86.cpp) cases.

<a name="sdm-248"></a>

## PUSHF operation in 64-bit mode and with virtual interrupts

[Vol. 2B, pp. 4-528–529](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=536)
takes the first branch whenever PE = 1 and VM = 0. This includes
64-bit mode, making the later PUSHFQ branch unreachable. Test
64-bit mode first or exclude it from the first branch. In 64-bit
code both hosts push eight bytes for `9C` and two for `66 9C`.

In the virtual-interrupt path, the operation copies only EFLAGS
bits 15–0 into tempFLAGS before reading tempFLAGS[19]. Assign
EFLAGS[19] to tempFLAGS[9] instead. For example, with VM = 1,
IOPL = 1 and CR4.VME = 1, both hosts copy VIF into the saved IF
position even when IF and VIF differ. See AMD APM Vol. 3 pp. 300–301
and the [VM86 cases](../kvm/test-vm86.cpp).

<a name="sdm-249"></a>

## PUSHF exception tables omit the VME permission and stack faults

[Vol. 2B, p. 4-529](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=537)
lists #GP whenever IOPL is below 3 in VM86. Qualify this condition
with CR4.VME clear or a 32-bit operand, as in the operation above.
With VME enabled and IOPL = 1 or 2 both hosts allow a word PUSHF
and reject PUSHFD. A privilege fault precedes the stack access.

Add #SS to the real-mode and VM86 tables for a store crossing the
stack limit. In a 16-bit stack segment ending at FFFFh, `66 9C` at
SP = 2 selects vector 12 in real mode and in VM86 at IOPL = 3.
Even a permitted word PUSHF at SP = 1 delivers #SS(0) in VM86.
In real mode the latter case leads to shutdown as on p. 4-528.
See AMD APM Vol. 3 p. 301 and the [stack tests](review-push.md).

<a name="sdm-250"></a>

## PUSH size rules in 64-bit mode

[Vol. 2B, pp. 4-522–523](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=530)
attributes the default address and operand sizes to CS.D without
qualifying the mode. In 64-bit mode CS.D is clear, but both sizes
default to 64 for PUSH. The operation includes a 32-bit operand
with a 64-bit stack and a 64-bit operand with a 32-bit stack.
Neither combination can be encoded.

Qualify the D-bit rule, state the 64-bit defaults and remove or
mark the unreachable cases. As the table on p. 4-522 indicates,
the immediate in `68 id` can have 32 bits even though a dword
stack operation cannot be encoded in 64-bit mode. Both hosts
sign-extend it and decrement RSP by eight. See the
[width tests](../kvm/kvm-tests-baseline.cpp).

<a name="sdm-253"></a>

## The rotate operand table omits the destination read

The M1, MC and MI rows on [Vol. 2B, p. 4-534](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=542)
mark operand 1 as `ModRM:r/m (w)`. All four operations on pp. 4-535–536
initialize the temporary destination from this operand before rotating
it. The original value also determines CF for a one-bit rotate.
Mark operand 1 as read/write in all three rows.

<a name="sdm-254"></a>

## The rotate description wraps RCL and RCR directly within the operand

The second paragraph on [Vol. 2B, p. 4-534](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=542)
includes RCL and RCR when describing a bit moving directly from one
end of the operand to the other. That description applies to ROL and
ROR. For RCL and RCR the outgoing bit enters CF and the old CF enters
the operand, as the next paragraph explains.

With AL = F3h and CF clear, both hosts produced E6h for RCL AL,1 and
79h for RCR AL,1, with CF set in each case. Direct wraparound would
give E7h and F9h. APM Vol. 3 pp. 302 and 304 includes CF in the ring.

<a name="sdm-255"></a>

## The rotate exception lists refer to a nonwritable source

The protected-mode #GP(0) condition on [Vol. 2B, p. 4-537](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=545)
refers to the source. Only the destination can be a memory operand.
APM Vol. 3 pp. 303, 305, 319 and 321 refer to the destination. In
16-bit protected mode, both hosts raised #GP(0) for the four word
rotates of CS:[0400h] by immediate 32, even though the masked count
was zero. CS was a readable code segment.

The 64-bit list repeats the same condition. With DS loaded from a
read-only data descriptor, both hosts raised #GP(0) in compatibility
mode and completed the four dword rotates in 64-bit mode on a writable
page. Should the protected-mode entry name the destination and the
64-bit list omit this segment check?

<a name="sdm-258"></a>

## RCPPS and RCPSS reverse both bounds for tiny results

[Vol. 2B p. 4-538](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=546)
and [p. 4-540](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=548)
guarantee a non-tiny reciprocal for magnitudes at or above 7E7FE800h
and a tiny reciprocal at or below 7E800C01h. These guarantees overlap
and reverse the dependence on input magnitude. At the lower endpoint
both CPUs returned a normal result. At the upper endpoint both
returned zero. In an exhaustive RCPSS scan the last positive input
with a normal result was 7E7FFFFFh and the first with a zero result
was 7E800000h on both CPUs.

**Suggested correction.** Guarantee a non-tiny result below or at
the lower bound and a tiny result above or at the upper bound for
finite normal inputs. Keep the intervening interval implementation
dependent. See the [reciprocal tests](review-rcp.md).

<a name="sdm-259"></a>

## Packed reciprocal and rounding operations have one source

The VEX.256 descriptions of [VRCPPS](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=546)
and [VRSQRTPS](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=602)
mention two sources. The [RSQRTPS operations](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=603)
switch among SRC, SRC1 and SRC2. The legacy prose also refers to a
first source sharing the destination, as do [ROUNDPD](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=591)
and [ROUNDPS](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=594).
All four packed instructions read their only vector input through
ModRM.r/m. Both CPUs rejected VEX.vvvv ≠ 1111b
before an unmapped read.

**Suggested correction.** Describe one vector source at all widths
and use SRC consistently. Specify encoded VEX.vvvv = 1111b.

<a name="sdm-260"></a>

## Reciprocal and rounding intrinsic names and types

[Vol. 2B p. 4-539](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=547)
labels `_mm_rcp_ps` as RCCPS. [Page 4-585](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=593)
lists single-precision return types for all six packed double
round, floor and ceil functions. [Pages 4-589](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=597)
and [4-591](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=599)
omit the leading underscore from the six scalar names. GCC 13's
headers accept the corrected forms. The packed tests on both CPUs
returned 1, 1 and 2 for 1.25 with nearest, floor and ceil.

**Suggested correction.** Use RCPPS, `__m128d` and `__m256d` for
the respective packed entries. Start the scalar names with `_mm_`.

<a name="sdm-261"></a>

## ROUND immediate field diagram

[Figure 4-24 on p. 4-584](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=592)
labels the leftmost bit of imm8 as 8. The P=1 label also leaves
unclear whether an inexact result sets PE. APM Vol. 4 pp. 730,
733, 736 and 739 specify reserved bits 7:4 and suppression of the
precision flag update and trap. Both CPUs rounded 0.5 with imm8=8
and precision unmasked without setting PE or trapping. With imm8=0
the same inputs raised #XM.

**Suggested correction.** Label the top bit 7 and P=1 as precision
exception suppression. The packed operations on pp. 4-584 and
4-587 also have surplus closing brackets on the source slices.

<a name="sdm-262"></a>

## ROUNDSD writes bit 63

The introductory operation on [p. 4-588](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=596)
preserves bits 127:63 while writing 63:0. Bit 63 is the sign of
the rounded double. On both processors rounding −0.5 to nearest
with a positive old low double produced 8000000000000000h.

**Suggested correction.** Preserve bits 127:64 in the XMM result of
legacy ROUNDSD, consistent with the encoding-specific operation.

<a name="sdm-263"></a>

## VEX scalar passthrough and operand numbering

The opening descriptions of [RCPSS](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=548),
[RSQRTSS](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=604),
[ROUNDSD](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=596)
and [ROUNDSS](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=598)
describe arithmetic on operand two while retaining the old upper
part of XMM. This describes legacy forms. In VEX tests with
distinct registers the upper part came from operand two and the
computed element from operand three on both hosts.

**Suggested correction.** Separate the VEX forms as in the opcode
tables. For scalar VROUND, the immediate is operand four.

<a name="sdm-264"></a>

## RSQRT and negative denormals

[RSQRTPS](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=602)
and [RSQRTSS](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=604)
describe denormals as signed zeros, then list only negative zero as
an exception to the negative-input rule. APM Vol. 4 pp. 742 and 744
explicitly exclude negative denormals as well. On both CPUs even
with DAZ clear, 80000001h and 807FFFFFh produced FF800000h, while
80800000h produced the indefinite FFC00000h.

**Suggested correction.** State that negative denormals return
negative infinity and clarify that the indefinite rule applies to
negative normal numbers and negative infinity.

<a name="sdm-265"></a>

## RDMSR with an immediate MSR address writes operand 1

The [RDMSR table on p. 4-544](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=552)
marks the MI form's ModR/M r/m register as read. The opcode row,
description and operation all write that register with the value of
the MSR selected by imm32. Please change the access from (r) to (w).

<a name="sdm-266"></a>

## Which RDMSR address is checked for a reserved MSR?

The [64-bit #GP list on p. 4-545](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=553)
mentions only ECX. The immediate form selects an MSR with imm32
and has no ECX input. Please specify the reserved or unimplemented
address test for the operand selected by each encoding. Neither
test guest supports the immediate form.

<a name="sdm-267"></a>

## RDMSRLIST alignment checks and an empty mask

The [64-bit #GP list](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=555)
requires eight-byte alignment of both tables. The [operation on p.
4-546](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=554)
omits this check. With RCX zero the loop never reads either
address. Are unaligned RSI or RDI still grounds for #GP(0) in that
case? Please show where the alignment check occurs relative to the
initial RCX test. Neither test guest supports MSRLIST.

<a name="sdm-268"></a>

## RDPID's ModR/M mode field has two bits

The operand encoding footnote on
[p. 4-548](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=556)
prints 011B. The numeric value is 3, but ModR/M.mod has only two
bits. The register form requires 11B. Please use that spelling.

<a name="sdm-269"></a>

## RDRAND and RDSEED leave DF unchanged

The [RDRAND](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=562)
and [RDSEED](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=564)
descriptions say that all flags other than CF are cleared. The
flags sections list only OF, SF, ZF, AF and PF. APM Vol. 3
pp. 309–310 gives the same five. The [guest tests](review-rd.md#rdrand-and-rdseed)
preserve an initially set DF on both processors. Please limit
the wording to the five arithmetic flags.

<a name="sdm-270"></a>

## RDSSPD and RDSSPQ intrinsic return types

The [intrinsics on p. 4-558](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=566)
run each mnemonic into its return type, producing
`RDSSPD__int32` and `RDSSPQ__int64`. Separate the instruction
names from the C declarations.

<a name="sdm-271"></a>

## VMX offsetting does not exchange EDX and EAX

[Vol. 3C §28.3 p. 28-12](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=54)
places the timestamp in EAX:EDX four times, covering RDTSC and
RDTSCP with and without TSC scaling. The [RDTSC](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=567)
and [RDTSCP](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=569)
entries both assign the low dword to EAX and the high dword to EDX.
Please use EDX:EAX in the VMX descriptions.

<a name="sdm-275"></a>

## F2 on the five count-only string operations

The [REP table, Vol. 2B p. 4-563](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=571)
lists F3 for INS, LODS, MOVS, OUTS and STOS. The
[REPNE table, p. 4-567](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=575)
lists F2 only for CMPS and SCAS. In 32- and 64-bit KVM guests,
F2 before 6C, AC, A4, 6E or AA repeated three times with an
initial count of three on both hosts. Initial ZF did not matter.
These observations include KVM emulation of string I/O.

**Question for Intel.** Are these F2 combinations reserved, or
does Intel specify repetition by count alone for any of them?

<a name="sdm-276"></a>

## JECXZ can test the wrong count after a repeated comparison

[REPE, p. 4-565](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=573)
and [REPNE, p. 4-567](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=575)
recommend JECXZ to test the remaining count. With 64-bit addresses,
RCX = 100000001h, AL = 1 and a zero first byte, F3 AE stopped after
one comparison on the Xeon and Ryzen. RCX was 100000000h and ECX
was zero. F2 AE with AL = 0 gave the same counts.

**Suggested correction.** Select JCXZ, JECXZ or JRCXZ to match
the original string instruction's address size.

<a name="sdm-277"></a>

## A final comparison can meet both termination conditions

The same paragraphs on
[p. 4-565](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=573)
and [p. 4-567](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=575)
suggest either test can identify why the repetition stopped. With
RCX = 1 and a zero memory byte, REPE SCASB leaves RCX = 0 both
when AL = 0 (ZF = 1) and when AL = 1 (ZF = 0). With AL = 0,
REPNE SCASB leaves RCX = 0 and ZF = 1. Both CPUs gave these
results. A zero initial count preserves the incoming ZF.

**Suggested correction.** Explain that the count reports how many
elements remain and ZF reports the last comparison only if at least
one ran. Both conditions can hold after the same comparison.

<a name="sdm-278"></a>

## The SCAS heading omits SCASQ and the block count depends on address size

[Vol. 2B p. 4-616](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=624)
lists SCASQ and SCAS m64 in the opcode table. The heading ends at
SCASD. The first paragraph includes quadwords but lists only AL,
AX and EAX, while [p. 4-617](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=625)
names ECX for block comparisons. The operation on p. 4-618 correctly
subtracts the quadword from RAX and advances or retreats by eight.

**Suggested correction.** Include SCASQ in the heading and distinguish
the REX.W form in the opening paragraph. Give the block count as CX,
ECX or RCX according to address size.

<a name="sdm-279"></a>

## SCAS always reads through ES, including with a 36h prefix

The real-address and virtual-8086 exception tables on
[Vol. 2B p. 4-618](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=626)
list limits for CS, DS, FS, GS and SS as well as ES.
[Page 4-616](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=624)
disallows a segment override. With DI = FFFFh and an ES limit of
FFFFh, 36 AF gave #GP(0) on both hosts in VM86 and 16-bit protected
code, even with the SS prefix. STOSW gave the same result.

**Suggested correction.** List ES limit violations for the data
operand as in STOS. Remove the SS data-operand condition or explain
how it could apply to SCAS.

<a name="sdm-280"></a>

## REP STOSQ stores one quadword per iteration

The short-form description on
[Vol. 2B p. 4-677](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=685)
mentions quadwords but stops at STOSD in the register and mnemonic
lists. The block-store paragraph on
[p. 4-678](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=686)
uses ECX and stops at doublewords. In 64-bit code, F3 48 AB with DF
clear and RCX = 2 wrote two copies of RAX, added 16 to RDI and left
RCX = 0 on both hosts.

**Suggested correction.** Include STOSQ with RAX and a step of eight
bytes. State that the count is in CX, ECX or RCX by address size.

<a name="sdm-281"></a>

## RETF can wrap SP between slots and read just the selector word

[Vol. 2B, p. 4-571](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=579)
requires the top four or eight bytes to be within stack limits in
real mode and VM86. In 16-bit code with a 16-bit stack ending at
FFFFh, both hosts successfully executed `CB` at SP = FFFEh. IP
came from FFFEh, CS from 0000h and the final SP was 0002h. The same
wrap occurred with `66 CB` at SP = FFFCh.

With `66 CB` at SP = FFFAh the dword offset fits but only the low
word of the CS slot fits. The Xeon succeeded and advanced SP by
eight. Zen 4 delivered #SS. Both delivered #SS at SP = FFFBh.
In IA-32e mode the Xeon likewise succeeded with two bytes mapped
in a dword or qword selector slot. This applies to both CS and
the outer SS. Zen 4 required the full slot.

Distinguish the slot increment from the bytes actually accessed
and describe the limit check at each access. See the
[16-bit tests](../kvm/test-vm86.cpp) and
[IA-32e frames](../kvm/kvm-tests-baseline.cpp).

<a name="sdm-282"></a>

## RETF reports a non-present return stack with #SS(selector)

The [protected-mode exception table, Vol. 2B p. 4-580](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=588)
lists #SS(0) for a non-present return stack. The 64-bit table on
p. 4-581 lists #NP(selector). Both conflict with the operation on
[pp. 4-573](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=581)
and [4-577](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=585).

Return from CPL 0 to a user code segment with CS = 53h and a
writable user stack at SS = 5Bh. Clear P on just the stack
descriptor. Both hosts delivered #SS(58h) on RETF in compatibility
and 64-bit code. Clearing P on just the code descriptor instead
gave #NP(50h). Use #SS(selector) for the missing stack in both
tables. See the [RET frames tests](../kvm/kvm-tests-baseline.cpp).

<a name="sdm-283"></a>

## IA-32e far return restores the full outer RSP

[Vol. 2B, pp. 4-578–579](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=586)
pops the outer stack pointer into tempESP, then assigns it to ESP
even for the 64-bit operand case.

Execute `48 CA 08 00` at CPL 0 with a qword offset, user CS, eight
bytes of arguments, outer RSP of 00000001_00011200h and user SS.
Place HLT at the return target so the #GP frame captures the user
stack pointer. Both hosts saved 00000001_00011208h. Specify the
full RSP transfer for a 64-bit stack before releasing the caller's
arguments. See AMD APM Vol. 3 p. 315 and the
[high RSP case](../kvm/kvm-tests-baseline.cpp).

<a name="sdm-284"></a>

## RET target checks in the 32-bit and 64-bit operation paths

[Vol. 2B, pp. 4-570–571](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=578)
checks a 16-bit near return offset against CS.limit but omits that
test for a dword offset. The real-mode and VM86 far-return operation
also omits the dword test. With CS.limit = FFFFh, popping 10000h in
16-bit code with `66 C2 08 00` or `66 CA 08 00` in VM86 caused
#GP(0) at the return instruction on both hosts.

The 64-bit near-return path similarly lacks the canonical target
check. A noncanonical popped RIP produced #GP(0) at RET with the
old RSP. Add the checks before committing the return, consistent
with the exception tables on pp. 4-580–581. See the
[16-bit](../kvm/test-vm86.cpp) and
[64-bit cases](../kvm/kvm-tests-baseline.cpp).

<a name="sdm-285"></a>

## The RET exception tables omit LOCK and the near-return #CP reason

[Vol. 2B, pp. 4-580–581](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=588)
does not list #UD for LOCK. With an unmapped stack both hosts
raised #UD before the stack read on the four LOCK-prefixed RET
opcodes in compatibility and 64-bit code. Add the LOCK condition
to the tables. See the [prefix cases](../kvm/kvm-tests-baseline.cpp).

The #CP entries give only the far-return or IRET reason. For a
near-return address mismatch also list the NEAR_RET reason from
[the operation on p. 4-570](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=578).
This second point is a comparison of the manual text. The model
has CET disabled.

<a name="sdm-289"></a>

## RSM state map selection and IA32_EFER

The operation on [Vol. 2B p. 4-592](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=600)
uses the Intel 64 save map for IA-32e capable processors and
signature 06_0CH. [Vol. 3C Table 34-2](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=219)
instead lists 06_17H, 06_0FH and 06_1CH as the exceptions
independent of 64-bit support. Which signatures should the
operation list? The same instruction page says that MSRs are
unaffected, although [Table 34-3](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=219)
includes a writable IA32_EFER at offset 7FE0H. The
[model](../model/smm.sail) implements the Intel 64 map and
restores IA32_EFER from that slot.

<a name="sdm-290"></a>

## RSTORSSP token type check

The operation on [Vol. 2B p. 4-598](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=606)
requires bit 1 of the restore token to be zero. A set bit
independently triggers #CP even if the L bit and the address
match. The #CP lists on [p. 4-599](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=607)
and [p. 4-600](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=608)
omit this condition. APM Vol. 3 pp. 466–468 includes the type
bit in both the operation and the exception list.

<a name="sdm-291"></a>

## SAVEPREVSSP mode bit and conditional scope

The bit 1 check on [Vol. 2B p. 4-611](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=619)
needs a closing FI after the #GP. A separate question concerns
bit 0 of the previous-SSP token. RSTORSSP records the mode bit
on [p. 4-598](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=606).
APM Vol. 3 p. 469 checks it against the current mode on
SAVEPREVSSP. The Intel operation discards it, and the exception
table on [p. 4-612](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=620)
lists only bit 1. Is the difference intentional? The guest tests
run with shadow stacks disabled.

<a name="sdm-292"></a>

## SENDUIPI operand field and user interrupt names

The encoding table on [Vol. 2B p. 4-620](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=628)
assigns the register to ModRM.reg, which is fixed by /6.
The operand is ModRM.r/m with mod=11, extended by REX.B.
The table size reference should read IA32_UINTR_MISC[31:0]
as in [Vol. 3A §9.3.1](https://cdrdv2-public.intel.com/929359/253668-093-sdm-vol-3a.pdf#page=289).
The UPID field at 127:64 is named PIR in
[Vol. 3A Table 9-1](https://cdrdv2-public.intel.com/929359/253668-093-sdm-vol-3a.pdf#page=291)
and the [operation on p. 4-621](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=629).
The PIF label on p. 4-620 appears to be a typo.

<a name="sdm-293"></a>

## SETSSBSY address mismatch in the 64-bit exception list

The operation on [Vol. 2B p. 4-626](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=634)
requires the entire old token to equal the aligned IA32_PL0_SSP.
The exception table on [p. 4-627](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=635)
mentions a busy token and the 4-GByte bound. Its final
parenthetical appears to remove every address check in 64-bit
mode. Only the bound should go away. The comparison still
detects a non-busy token containing the wrong address, as in
APM Vol. 3 pp. 471–472.

<a name="sdm-294"></a>

## SGDT and SIDT with a 16-bit operand size

The IA-32 compatibility notes on
[Vol. 2B p. 4-629](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=637)
and [p. 4-655](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=663)
say that later processors fill the high byte with zero. The
operations on both pages store the full 32-bit base even for
a 16-bit operand size. The SIDT description also starts with
an unconditional six-byte size before giving ten in 64-bit mode.

In compatibility mode load a base of A1325476h with LGDT or
LIDT using a 32-bit operand size, then store with 66 0F 01 /0
or /1. The Xeon Platinum 8562Y+ and Threadripper 7980X both
store A1h in the sixth byte. See the [full base tests](../kvm/kvm-tests-system.cpp)
and APM Vol. 3 pp. 473–474. A preceding 16-bit load would
itself have truncated the base to 24 bits.

<a name="sdm-297"></a>

## SARX, SHLX and SHRX shift the first source and mask the second

The opening sentence and the RMV table on
[Vol. 2B p. 4-609](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=617)
agree with the operation. The next two paragraphs describe shifting
the destination. The count paragraph then refers to the value of
the first source when explaining the mask. These three instructions
read data from ModR/M.r/m and a count from VEX.vvvv. The old value
of ModR/M.reg is irrelevant unless that register aliases an input.

Both hosts shifted a dword of 1 left by one bit for SHLX with a
count of 33. The result was 2 with either initial destination fill.
The [KVM cases](../kvm/kvm-tests-alu.cpp) also check the corresponding
qword shift with count 65, both right shifts and destination aliases.

**Suggested correction.** Describe the shifted value as the first
source. Mask the second source to five bits for a dword or six for
a qword, regardless of the data value.

<a name="sdm-298"></a>

## SHLD and SHRD read the destination

The MRI and MRC tables on
[Vol. 2B p. 4-640](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=648)
and [p. 4-643](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=651)
mark ModR/M.r/m as write-only. Both operation blocks begin by copying
DEST to a temporary. The old value supplies the unshifted bits and
the last bit shifted out. For instance, with AX = 8081h, DX = 4567h
and CL = 33, both hosts produced AX = 0102h for SHLD and C040h for
SHRD. Each set CF. The [16-bit programs](../kvm/test-vm86.cpp) also
check the same operations in memory, including a read-only segment
with a masked count of zero.

**Suggested correction.** Mark operand 1 as ModR/M.r/m (r, w) in
all four rows, consistent with the Group 2 table on p. 4-604.

<a name="sdm-303"></a>

## LOCK SAHF outside 64-bit mode

[Vol. 2B p. 4-601](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=609)
lists no exceptions in protected, real-address, virtual-8086 or
compatibility mode. Page 4-602 lists #UD for LOCK only in the
64-bit section. As for [LAHF on Vol. 2A p. 3-532](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=650),
the LOCK restriction applies in all modes. Both hosts raised #UD
on F0 9E in [protected 16-bit mode and VM86](../kvm/test-vm86.cpp)
and in [32-bit compatibility and 64-bit mode](../kvm/kvm-tests-encoding.cpp).
Real-address mode was not tested.

<a name="sdm-304"></a>

## SAHF and SETcc use the term IA-64 for 64-bit mode

The SAHF operation on [Vol. 2B p. 4-601](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=609)
and the SETcc description on [p. 4-624](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=632)
refer to IA-64. Both passages concern 64-bit mode on Intel 64.
Only that mode requires the LAHF/SAHF feature for 9E and permits
REX prefixes for 0F 90–9F.

<a name="sdm-305"></a>

## The third parameter of _subborrow_u32

[Vol. 2B p. 4-614](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=622)
prints `unsigned char int` as the third parameter of `_subborrow_u32`.
It should read `unsigned int src2`. With G++ 13.3, `decltype(_subborrow_u32)`
is `unsigned char(unsigned char, unsigned int, unsigned int, unsigned int*)`.
See also [SDM-13](#sdm-13) for the corresponding ADC intrinsic.

<a name="sdm-306"></a>

## SETcc to a non-writable segment

The protected-mode #GP(0) list on [Vol. 2B p. 4-624](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=632)
covers segment limits and null selectors but omits a non-writable
destination segment. Compatibility mode inherits this list. AMD APM
Vol. 3 p. 337 explicitly lists the write restriction. With a valid
offset inside the code segment, both CPUs raised #GP(0) on SETC
through CS in [protected 16-bit mode](../kvm/test-vm86.cpp) and
[32-bit compatibility mode](../kvm/kvm-tests-encoding.cpp).

<a name="sdm-309"></a>

## Section 4.2 lists SHA256RNDS4 and leaves a parenthesis open

[Vol. 2B §4.2, p. 4-5](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=7)
lists SHA256RNDS4 among the instructions that use the common
operations. The [instruction on p. 4-638](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=646)
is SHA256RNDS2 (0F 38 CB /r) and writes the state after two rounds.
The definition of f0 on p. 4-5 also opens two parentheses before
NOT(B) and closes only one of those two.

**Suggested correction.** Replace SHA256RNDS4 with SHA256RNDS2 and
remove the extra opening parenthesis before NOT(B).

<a name="sdm-310"></a>

## SHA1NEXTE adds E to one dword

[SHA1NEXTE, p. 4-633](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=641)
describes E as being added to the scheduled dwords in the second
operand. The operation adds E only to bits 127:96 and copies the
other three dwords from that operand. Results for both register
and memory sources on the Xeon and Ryzen agree with the operation.

**Suggested correction.** Identify the high dword as the only
addend from the second operand and specify the copy of bits 95:0.

<a name="sdm-315"></a>

## VEX.256 VSHUFPD clears the upper half of ZMM

[Vol. 2B, p. 4-649](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=657)
marks bits MAXVL−1 through 256 unmodified. The operation should end
with `DEST[MAXVL-1:256] := 0`. The summary on
[p. 4-646](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=654)
also calls the VEX.256 destination xmm1 where the syntax says ymm1.

On a Xeon Platinum 8562Y+ and a Ryzen Threadripper 7980X, a native
test initialized ZMM0 and ZMM1 with qwords 11 through 18 and ZMM2
with 21 through 28, low first. Executing `C5 F5 C6 C2 96` gave
`[11,22,14,23,0,0,0,0]` in ZMM0. From the same initial state, legacy
`66 0F C6 C2 96` gave `[11,22,13,14,15,16,17,18]`. APM Vol. 4
p. 761 specifies clearing above bit 255 for the YMM encoding.

<a name="sdm-316"></a>

## Identify both source operands of VSHUFPS xmm

[Vol. 2B, p. 4-651](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=659)
describes the VEX.128 and EVEX.128 inputs using the legacy operand
numbers. The first two results select from xmm2 (vvvv), and the last
two select from xmm3/m128 (ModR/M.r/m), also allowing m32bcst under
EVEX. The original xmm1 contributes only to masked-off elements under
merging. For the legacy row, use xmm2/m128 consistently in the syntax
and description. Both EVEX operation headings on
[pp. 4-652–653](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=660)
spell the mnemonic `VPSHUFPS` instead of `VSHUFPS`.

<a name="sdm-317"></a>

## Packed square root has one arithmetic source

The VEX.128 descriptions for [SQRTPD on p. 4-661](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=669)
and [SQRTPS on p. 4-664](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=672)
omit the XMM register alternative and refer to a second source. Both
legacy descriptions also identify a first source in the destination.
Each instruction computes all 128 result bits from the ModR/M.r/m
operand alone, either an XMM register or 128 bits of memory. The
legacy form preserves bits above 127. The operand tables and the
reserved vvvv requirement agree with this reading.

<a name="sdm-318"></a>

## Remove the rounding parameter from short masked packed square roots

The intrinsic lists for [VSQRTPD on p. 4-662](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=670)
and [VSQRTPS on p. 4-666](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=674)
append `int r` to all 128- and 256-bit mask and maskz prototypes.
For these encodings rounding comes from MXCSR. In GCC's
`avx512vlintrin.h`, the merge intrinsics take a destination, a mask
and an input. The zeroing intrinsics take a mask and an input.
The 512-bit `_round_` forms on the same pages do take a rounding
control for a register source.

<a name="sdm-319"></a>

## Include the upper-bit clear in VEX.256 VSQRTPS

[Vol. 2B, p. 4-665](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=673)
ends the VEX.256 operation after writing element seven. Append
`DEST[MAXVL-1:256] := 0`, as specified by the
[description on p. 4-664](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=672).
With a nonzero initial upper half of ZMM0 and eight copies of 4.0f
in YMM2, native `C5 FC 51 C2` produced eight copies of 2.0f and a
zero upper half on both the Xeon and the Threadripper.

<a name="sdm-320"></a>

## Legacy SQRTSS preserves the rest of ZMM

[Vol. 2B, p. 4-669](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=677)
calls the preserved bits MAXVL−1 through 32 part of YMM. With
MAXVL = 512, this range includes bits 511 through 256. Use the
corresponding ZMM register, as in the following paragraph. The
[operation on p. 4-670](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=678)
already preserves the entire range. Native `F3 0F 51 C2` with a
4.0f input changed only the low dword of ZMM0 on both hosts.

<a name="sdm-321"></a>

## The extended register in SLDT uses REX.B

[Vol. 2B p. 4-657](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=665)
points to REX.R for R8 through R15. The destination is the r/m
field. The reg field selects /0. On both CPUs, with distinct
initial values, `41 0F 00 C0` wrote R8D and `44 0F 00 C0` wrote
EAX. The same distinction held at 16 and 64 bits.

**Suggested correction.** Name REX.B as the extension of the
register destination.

<a name="sdm-322"></a>

## SLDT and STR opcode tables omit the wide register destinations

The [SLDT table on p. 4-657](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=665)
and the [STR table on p. 4-680](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=688)
list only r/m16. Both descriptions discuss wider registers. APM
Vol. 3 pp. 477 and 484 lists each register width and m16.
With nonzero bits above AX both processors preserved those bits
at operand size 16 and cleared them at sizes 32 and 64 in 64-bit
mode. With REX.W a memory destination ending at the last mapped
word succeeded.

**Suggested correction.** Include r32/m16 and REX.W r64/m16.
Qualify the register result by operand size in each operation.

<a name="sdm-323"></a>

## SMSW instruction rows and operation omit high CR0 bits

[Vol. 2B p. 4-659](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=667)
describes bits 31:16 of r32 as undefined even in the r64 opcode
row. The operation copies only CR0[15:0]. The examples below the
table specify CR0[31:0] for a dword and CR0[63:0] for a qword in
64-bit mode. On both hosts CR0.PG appeared in bit 31 of either
register result. Memory received only bits 15:0 in every case.
Both hosts exposed PG in the dword form outside 64-bit mode too,
where this edition leaves the high word undefined and APM Vol. 3
p. 479 specifies CR0[31:0].

**Suggested correction.** Separate register and memory writes in
the operation and limit the undefined result to the modes covered
by the description. The r64 row should describe a qword result.

<a name="sdm-324"></a>

## The SMSW reference to VMX non-root behavior points to Chapter 27

[Vol. 2B p. 4-659](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=667)
directs the reader to Chapter 27 for changes to instruction behavior.
The named section is [Vol. 3C §28.3](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=50).
Its [SMSW entry on p. 28-12](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=54)
explains how the read shadow supplies masked bits and how operand
size limits the result.

**Suggested correction.** Refer to §28.3.

<a name="sdm-327"></a>

## STI reverses the VIP condition in its description

The paragraph before Table 4-22 on [Vol. 2B, p. 4-674](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=682)
says STI sets VIF when IOPL is below 3, VME or PVI mode is active
and VIP is set. The table, the operation and the exceptions on
p. 4-675, and APM Vol. 3 pp. 481–482 give the opposite condition.

With IF and VIF initially clear, both hosts set VIF and preserved
IF when VIP was clear. With VIP set they raised #GP(0). The
[16-bit checks](../kvm/test-vm86.cpp) cover IOPL 0–2 with VME
in virtual-8086 mode and PVI in protected mode. The [SYSRET
cases](../kvm/kvm-tests-system.cpp) also check PVI at CPL 3 in
compatibility and 64-bit modes. Change the paragraph to VIP = 0.

<a name="sdm-333"></a>

## VSUBPD and VSUBPS apply the writemask to each result element

Both EVEX loops on
[Vol. 2B, p. 4-688](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=696)
and
[p. 4-691](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=699)
use a fixed low element for the inactive case. Use DEST[i+63:i]
for PD and DEST[i+31:i] for PS in the merge and zero paths. The
non-broadcast memory path for PD also drops the D from DEST.
With only bit 0 of k1 set, both CPUs keep the low difference and
merge or clear each higher element. The [regression](../kvm/kvm-tests-avx-fp.cpp)
covers register and memory sources at all three vector lengths.

<a name="sdm-334"></a>

## Short EVEX forms of VSUBPD and VSUBPS support broadcast

The 128- and 256-bit descriptions on
[Vol. 2B, p. 4-687](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=695)
and
[p. 4-690](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=698)
list only a register and a full-width memory operand. Add the EVEX
broadcast alternatives shown in the opcode tables. With only the last
mask bit active, both CPUs accept a single qword for PD or dword for
PS at the end of a mapped page. Moving that operand up by one byte
causes #PF.

<a name="sdm-335"></a>

## The 128- and 256-bit zero-masked VSUBPS intrinsics take an eight-bit mask

[Vol. 2B, p. 4-692](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=700)
lists `__mmask16` for `_mm_maskz_sub_ps` and `_mm256_maskz_sub_ps`.
Use `__mmask8` in both declarations, as in GCC 13's
`avx512vlintrin.h`. The two instructions have four and eight lanes
respectively. Only the 512-bit case has sixteen mask bits.

<a name="sdm-336"></a>

## SUBSS produces a single-precision difference

The first sentence of the description on
[Vol. 2B, p. 4-695](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=703)
calls the result double precision and leaves the direction unclear.
Subtract the low single-precision value of source 2 from that of
source 1 and write the single-precision result to bits 31:0. The
opcode table and the next page's operations agree with both CPUs.
The final sentence warning about VEX.L=1 should name VSUBSS in both
places. It switches to VSUBSD halfway through.

<a name="sdm-339"></a>

## SYSCALL and SYSENTER entry addresses under four-level paging

The operations for [SYSCALL](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=708)
and [SYSENTER](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=711)
load RIP directly from their MSRs when FRED is disabled. The exception
lists on pp. 4-701 and 4-705 mention a noncanonical RIP only for FRED.
[Vol. 3A §4.5.2](https://cdrdv2-public.intel.com/929359/253668-093-sdm-vol-3a.pdf#page=109)
also requires an entry check without FRED. A processor supporting
five-level paging may accept an MSR value that exceeds the current
paging width.

With CR4.LA57 clear on Emerald Rapids, WRMSR accepted bit 47 set and
bits 63:48 clear. With such a target in IA32_LSTAR or IA32_SYSENTER_EIP,
the respective instruction raised #GP(0) at its own address. The same
high bit in IA32_SYSENTER_ESP allowed entry. Add the RIP check before
the entry state changes and distinguish it from WRMSR validation.

<a name="sdm-340"></a>

## RF in the R11 image saved by SYSCALL

[Vol. 2B p. 4-700](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=708)
copies RFLAGS to R11 before applying IA32_FMASK. The text leaves
unclear whether the RF bit has already been cleared at that point.
Starting the guest with RF, IF and DF set and only DF masked,
Emerald Rapids and Zen 4 both saved IF and DF in R11 with RF clear.
APM Vol. 3 p. 489 explicitly describes the cleared RF. Clarify the
snapshot timing in the non-FRED operation.

<a name="sdm-341"></a>

## SYSEXITQ requires 64-bit code

[Vol. 2B p. 4-706](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=714)
marks the REX.W form of SYSEXIT valid in compatibility and legacy
modes. Those modes decode 48h as DEC. Only 64-bit code recognizes
the REX.W prefix and can select the 64-bit return.

<a name="sdm-342"></a>

## SYSEXIT selector and address checks

The [64-bit exception list](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=716)
tests IA32_SYSENTER_CS for zero. The
[operation](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=715)
tests bits 15:2. On Emerald Rapids, 1, 2, 3 and 10000h all caused
#GP(0) with and without REX.W. Both forms accepted 4.

The same exception list gives #GP(0) for a noncanonical RCX or RDX
without qualifying the operand size. With just bit 47 or bit 56 set
above valid ECX and EDX values and four-level paging, only the REX.W
form faulted. Add that operand-size condition and the corresponding
checks before the 64-bit assignments in the operation.

<a name="sdm-343"></a>

## LOCK SYSEXIT in virtual-8086 mode

[Vol. 2B p. 4-708](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=716)
lists only #GP(0) for virtual-8086 mode. It lists the LOCK #UD in
the other modes. Both hosts raised #UD for F0 0F 35 in virtual-8086
mode and #GP(0) for the unprefixed instruction. Add the LOCK exception
with priority over the privilege check.

<a name="sdm-344"></a>

## SYSRET to compatibility mode uses ECX

The stack-switch discussion on
[Vol. 2B p. 4-709](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=717)
describes a #GP(0) for noncanonical RCX without specifying the
operand size. The operation and the 64-bit exception list on
pp. 4-710–711 restrict the check to a return to 64-bit code.
On the Xeon, setting bit 56 above a valid ECX caused #GP(0) at
SYSRETQ and allowed SYSRETD to resume at ECX. Apply the same
qualification to the stack-switch discussion.

<a name="sdm-345"></a>

## WRMSR compatibility note describes a read

The IA-32 Architecture Compatibility paragraph on
[Vol. 2D p. 6-8](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=11)
describes reading MSRs with WRMSR. The operation writes EDX:EAX to
the selected MSR. RDMSR performs the read.

<a name="sdm-347"></a>

## The floating-point tile products write an undefined row

[Vol. 2B pp. 4-713–714](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=721)
for TCMMIMFP16PS and TCMMRLFP16PS,
[p. 4-716](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=724)
for TDPBF16PS and
[p. 4-720](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=728)
for TDPFP16PS pass an undefined `tmp` to `write_row_and_zero`.
The preceding loop updates the destination directly, spelling it
`srcdest` in the FP16 operations and `tsrcdest` in TDPBF16PS.
The later write could discard the accumulated values.

**Suggested correction.** Follow the [byte dot products on p. 4-718](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=726).
Copy `tsrcdest.row[m]` to `tmp`, add the horizontal sum to
`tmp.fp32[n]` and commit that row. The [Xeon BF16 tests](review-tile.md)
check nonzero accumulators. The FP16 cases are a textual finding.

<a name="sdm-348"></a>

## The restart row can be zero after a tile memory fault

The descriptions of [TILELOADD and TILELOADDT1 on p. 4-724](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=732)
and [TILESTORED on p. 4-727](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=735)
say a restartable event leaves a nonzero `TILECFG.start_row`.
The operations save the current zero-based row index. The
[Xeon tests](review-tile.md) fault in rows 0, 1 and 2 and observe
those same indices for all three opcodes.

**Suggested correction.** A fault records the row to retry, which
can be row zero even after some of its bytes were accessible.

<a name="sdm-349"></a>

## TILESTORED uses an undefined destination tile for the row count

[Vol. 2B p. 4-727](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=735)
uses `start < tdest.rows` as the loop condition. The destination
is memory and the sole tile operand is `tsrc`. The data and byte
count already come from that tile. Use `start < tsrc.rows` to
store precisely the remaining source rows.

<a name="sdm-354"></a>

## TEST only checks a null segment selector when using that segment

[Vol. 2B, p. 4-722](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=730)
lists #GP(0) in protected mode if DS, ES, FS or GS contains a null
selector. State that the instruction must use that register for a
memory access, as in the [TZCNT entry on p. 4-732](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=740).

With a null DS in a protected 16-bit guest, `85 06 00 10` faults
with #GP(0) on both hosts. Prefixing the same bytes with 2Eh
selects readable CS instead. Both hosts complete the instruction
even with a read-only page. See the [16-bit TEST cases](../kvm/test-vm86.cpp).

<a name="sdm-355"></a>

## UD0 and UD1 decode addressing bytes without reading the data

[Vol. 2B, p. 4-737](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=745)
marks the ModR/M operands as reads. Clarify that decoding SIB and
displacement bytes need not entail reading data from that address.
In 64-bit code both hosts raise #UD for `0F FF 07` and `0F B9 07`
with a noncanonical RDI. In contrast, when the ModR/M byte itself
is on a missing page the Xeon raises an instruction-fetch #PF for
both opcodes. Zen 4 raises #UD in both cases. See the
[fetch tests](../kvm/kvm-tests-exception.cpp).

In the same table use the operand encoding label ZO for UDB,
matching UD2 and the operand encoding table. The UDB row prints
Z0 with a digit.

<a name="sdm-360"></a>

## Zero operating-system time limit for TPAUSE and UMWAIT

The descriptions on [Vol. 2B p. 4-729](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=737)
and [p. 4-742](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=750)
give a zero IA32_UMWAIT_CONTROL[31:2] field the meaning of no
limit. The operations on [p. 4-730](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=738)
and [p. 4-743](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=751)
add zero to the current TSC and compare the sum to the instruction
deadline. That would select an immediate operating-system timeout
for any future deadline. Both comparisons should require a
nonzero limit, as in [the shared handler](../model/insn_baseline.sail).

Both exception lists also omit LOCK. The [Wait encodings tests](../kvm/kvm-tests-waitpkg.cpp)
observed #UD for locked TPAUSE and UMWAIT on the Xeon even with
a reserved control bit set, which otherwise raises #GP.

<a name="sdm-361"></a>

## TPAUSE transactional execution reference

The paragraph on transactions on [Vol. 2B p. 4-729](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=737)
points to the AVX10 chapter. The discussion of transactional
regions is in [Vol. 1 Chapter 17](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=403).

<a name="sdm-362"></a>

## UMONITOR address faults on the Xeon Platinum 8562Y+

[Vol. 2B p. 4-740](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=748)
specifies the permission and fault checks of a byte load.
The [64-bit exception table](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=749)
lists #PF and #GP(0) for the corresponding DS references.

On a Xeon Platinum 8562Y+ with WAITPKG, native CPL3 execution
of F3 0F AE F7 completed for RDI pointing at a readable page,
the same page after mprotect with PROT_NONE, the address after
munmap and 8000000000000000h. Signal handlers for SIGILL,
SIGSEGV and SIGBUS saw no signal. The [KVM cases](../kvm/kvm-tests-waitpkg.cpp)
also completed for unmapped and noncanonical addresses. Does
this processor omit the access checks under some conditions?
The [system tests](../system-emu/tests/test-basic.cpp) retain
the SDM behavior for the architectural profile.

<a name="sdm-363"></a>

## URDMSR and UWRMSR register access annotations

Both URDMSR rows on [Vol. 2B p. 4-760](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=768)
mark operand 1 as read. ModRM.r/m names the GPR receiving
the 64-bit result and should be marked written. The UWRMSR
register form on [p. 4-762](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=770)
marks ModRM.reg as read and written. This field names the GPR
supplying the MSR number, which is only read. The UWRMSR
description also refers to both instructions reading MSRs
where it discusses the bitmap controlling reads and writes.

<a name="sdm-364"></a>

## Upper bound of the user MSR bitmaps

The #GP lists on [Vol. 2B p. 4-761](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=769)
and [p. 4-763](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=771)
give an upper bound of 3FFh for the permission bit test. Each
2-KByte bitmap has 16,384 bits, covering 0 through 3FFFh as
specified on [p. 4-760](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=768)
and [p. 4-762](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=770).
The additional check of bits 63:14 also gives the 3FFFh bound.
The only MSR listed as writable by UWRMSR is 1B01h, already
above the smaller bound.

<a name="sdm-366"></a>

## EVEX VUCOMISD and VUCOMISS read ModR/M.reg

Row B on [Vol. 2B p. 4-733](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=741)
and [p. 4-735](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=743)
marks the first XMM operand as written. The comparison reads its low
quadword or dword. Both source registers survive, including the bits
above the compared field. The [KVM cases](../kvm/kvm-tests-avx-cmp.cpp)
check this on both hosts with distinct inputs, signaling NaNs in the
next element, and both sources in the same register.

**Suggested correction.** Mark operand 1 as ModR/M.reg (r), as in
row A. The [ordered compares](#sdm-43) have a similar table error.

<a name="sdm-367"></a>

## The VUCOMI length warnings name the ordered comparisons

At the end of the descriptions on
[Vol. 2B p. 4-733](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=741)
and [p. 4-735](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=743),
the VEX.L guidance names VCOMISD and VCOMISS. Those are 2F
instructions. Both 2E tables specify LIG. VEX.L = 1 completed on the
two tested CPUs. That observation cannot establish portability.

**Suggested correction.** Clarify whether this advice applies to
VUCOMISD and VUCOMISS and use those names if so.

<a name="sdm-368"></a>

## UNPCKHPD points to a byte shuffle

[Vol. 2B p. 4-744](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=752)
refers to [Figure 4-15](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=432).
That figure shows PSHUFB on 64-bit operands. UNPCKHPD interleaves
the high qwords from each pair of 128-bit lanes.

**Suggested correction.** Remove the cross-reference or point to the
operation on pp. 4-745–746.

<a name="sdm-369"></a>

## VUNPCKLPS builds the memory source at 32-bit intervals

On [Vol. 2B p. 4-758](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=766)
the first loop in the memory operation advances by 31 bits when
constructing TMP_SRC2. The slices then overlap. For a broadcast of
80000180h, iteration one would clear bit 31 of the first copy. In
the [broadcast tests](../kvm/kvm-tests-avx-int.cpp) on both CPUs
each odd output dword was 80000180h, including the top bit.

**Suggested correction.** Use `i := j * 32`, consistent with the
later mask loop and the VUNPCKHPS operation on p. 4-750.

<a name="sdm-372"></a>

## Identify the EVEX first source in the FP16 add and compare tables

The operand tables for [VADDPH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=7),
[VADDSH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=9),
[VCMPPH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=26)
and [VCMPSH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=28)
call operand 2 `VEX.vvvv`. All four instructions use EVEX. Identify
the field as EVEX.vvvv and include its V' extension in 64-bit mode.
The low four bits alone would alias register 17 to register 1.
The Xeon KVM tests select register 17 with distinct values in those
two registers for every listed length.

<a name="sdm-373"></a>

## Specify MXCSR rounding for both memory forms of VADDPH

[Vol. 2C, p. 5-1](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=7)
sets the rounding mode for register sources. The
[memory operation on p. 5-2](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=8)
omits the corresponding step. Make `SET_RM(MXCSR.RC)` explicit
before the loop. EVEX.b requests a 16-bit broadcast here. It leaves
the rounding mode under MXCSR control.

On a Xeon Platinum 8562Y+, native `62 F5 74 48 58 00` and
`62 F5 74 58 58 00` added low elements 3C00h and 1000h, a sum
halfway between 1 and the next binary16 number. In both encodings
the low result was 3C01h for rounding toward positive infinity
and 3C00h for the other three MXCSR rounding modes.

<a name="sdm-374"></a>

## Fix the FP16 add intrinsic declarations

[Vol. 2C, p. 5-2](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=8)
lists the identical unmasked `_mm512_add_ph` prototype twice.
On [p. 5-3](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=9)
five VADDSH return types have an extra leading underscore.
All six declarations return `__m128h`, as in GCC's
`avx512fp16intrin.h`.

<a name="sdm-375"></a>

## Restrict VCMPPH broadcast to a memory source

[Vol. 2C, p. 5-21](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=27)
selects the low source element whenever EVEX.b is set. The condition
needs a memory operand check. For a ZMM register, b requests SAE
and comparison still uses element j of each source. The
[opcode table on p. 5-20](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=26)
includes both cases.

On a Xeon Platinum 8562Y+, set ZMM1 to binary16 words
`[3C00h,4000h,7E12h,0001h]` and ZMM2 to `[3C00h,4000h]`, low first,
with all remaining words zero. Native `62 F3 74 18 C2 C2 00`
compared for equality with SAE. K0 became FFFFFFF3h and MXCSR
remained 9EC0h, with the denormal exception unmasked. The broadcast
form `62 F3 74 58 C2 00 00` with [RAX] = 3C00h and MXCSR = 9FC0h
gave K0 = 1 and MXCSR = 9FC2h. The
[system regression](../system-emu/tests/test-basic.cpp) checks both.

<a name="sdm-376"></a>

## Use the standard mask return types for VCMPPH

[Vol. 2C, p. 5-21](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=27)
starts each return type with three underscores. Use `__mmask8`,
`__mmask16` and `__mmask32` for 128, 256 and 512 bits respectively,
matching the argument types and the declarations in GCC's
`avx512fp16vlintrin.h` and `avx512fp16intrin.h`. The
[scalar table on p. 5-23](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=29)
uses the correct spelling.

<a name="sdm-379"></a>

## VALIGND and VALIGNQ encode the fourth operand in imm8

The operand table on
[Vol. 2C, p. 5-4](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=10)
marks operand 4 as N/A. It should say imm8. All six opcode rows end
in `ib`, and the operations on pp. 5-5–6 use the low bits of that
byte to select the shift. The [tests](../kvm/kvm-tests-avx-perm.cpp)
exercise every distinct count at each width.

<a name="sdm-380"></a>

## VBLENDMPS broadcasts one dword

The shared description on
[Vol. 2C, p. 5-9](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=15)
gives a 64-bit memory broadcast for both instructions. Use m32bcst
for VBLENDMPS and m64bcst for VBLENDMPD, as in the opcode table
and operations. With only the highest mask bit set and four mapped
bytes left, both processors complete a VBLENDMPS broadcast. Moving
the address forward one byte causes #PF.

<a name="sdm-381"></a>

## AVX2 allows VEX register sources for VBROADCASTSS and VBROADCASTSD

[Vol. 2C, p. 5-13](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=19)
describes all VEX.256 register sources as reserved. On both CPUs the
AVX2 forms listed on p. 5-12 accept an XMM source for VBROADCASTSS
and VBROADCASTSD. VBROADCASTF128 still requires memory. Among the
EVEX tuple forms grouped in the next paragraph, only VBROADCASTF32X2
allows a register. F32X4, F64X2, F32X8 and F64X4 require memory.

<a name="sdm-382"></a>

## VBROADCASTF128 has one vector length and VBROADCASTSS has no legacy form

The width summary on
[Vol. 2C, p. 5-13](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=19)
groups VBROADCASTF128 with instructions available at 256 and 512
bits. VBROADCASTF128 is VEX.256 only. The same opcode with EVEX
selects VBROADCASTF32X4 or VBROADCASTF64X2. The first operation on
[p. 5-15](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=21)
also labels VBROADCASTSS as legacy. That operation is VEX.128.
The EVEX.128 case belongs to the later masked operation.

<a name="sdm-383"></a>

## VBROADCASTF64X2 clears bits above VL

The operation on
[Vol. 2C, p. 5-17](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=23)
ends after the loop over the active vector length. Add
`DEST[MAXVL−1:VL] := 0` as for VBROADCASTF32X4 immediately above it.
Both hosts clear bits 511:256 of a YMM destination, including when
the old ZMM was filled with ones and merging is selected.

<a name="sdm-386"></a>

## The BF16 conversion intrinsic lists contain a split name and duplicates

The 256-bit zero-masking entry on [Vol. 2C, p. 5-33](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=39)
inserts a space between the last underscore and `pbh`. The name is
`_mm256_maskz_cvtne2ps_pbh`, as in GCC's `avx512bf16vlintrin.h`.
The corresponding 128- and 512-bit entries have no internal space.

[Page 5-39](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=45)
lists `_mm_cvtneps_pbh` twice and `_mm256_cvtneps_pbh` twice.
Each pair differs only in the argument name. The separate VEX
intrinsics with `_avx_` in their names should remain.

<a name="sdm-394"></a>

## VCVTPH2PSX and VCVTPS2PHX cite the wrong Type E2 table

[VCVTPH2PSX, p. 5-57](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=63)
and [VCVTPS2PHX, p. 5-73](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=79)
identify Type E2 but point to Table 2-46.
[Table 2-46](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=79)
describes E1 and includes an alignment restriction.
[Table 2-48](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=81)
describes E2 and includes SIMD floating-point exceptions.

**Suggested correction.** Change the table number to 2-48 in both
entries. The older VCVTPH2PS encoding has a separate E11 reference.

<a name="sdm-395"></a>

## VCVTPH2PSX reports denormal input even without a broadcast

The shared [description on p. 5-54](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=60)
says no denormal exception is reported. The
[exception list on p. 5-57](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=63)
associates the denormal exception with the broadcast-capable encoding.
With a register source containing 0001h in the low word and zeros
elsewhere, the Xeon set MXCSR.DE for VCVTPH2PSX. It raised #XM with
MXCSR = 1EC0h (DAZ set, DM clear). VEX and EVEX VCVTPH2PS completed
without setting DE. AMD APM Vol. 4 p. 889 also distinguishes the
two instructions.

**Suggested correction.** Scope the claim on p. 5-54 to VCVTPH2PS.
State that VCVTPH2PSX reports DE for an active subnormal input with
any source form unless SAE suppresses reporting.

<a name="sdm-396"></a>

## Seven VCVTPS2PH intrinsic signatures omit the immediate

The [opcode table on p. 5-68](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=74)
requires imm8 for every form. The [intrinsic list on p. 5-71](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=77)
omits the rounding argument from `_mm512_cvtps_ph` and from the
`mask` and `maskz` versions of `cvtps_ph` at all three vector lengths.
GCC 13 rejected those seven calls with too few arguments. Adding
a final 3 produced VCVTPS2PH with immediate 03h in all seven cases.

**Suggested correction.** Append `const int imm` to those prototypes.

<a name="sdm-397"></a>

## VCVTPS2PHX lists a VEX prefix condition for an EVEX instruction

[VCVTPS2PHX, p. 5-73](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=79)
lists VEX.W and VEX.vvvv in its additional #UD conditions.
[All three opcodes on p. 5-72](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=78)
are EVEX.66.MAP5.W0. On the Xeon, setting EVEX.W caused #UD with
each vector length in both 32- and 64-bit code.

**Suggested correction.** Identify EVEX.W and EVEX.vvvv as the
fields constrained here and drop the VEX references.

<a name="sdm-404"></a>

## VCVTPD2UDQ writes half the source vector length

The description on [Vol. 2C p. 5-44](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=50)
names ZMM, YMM and XMM destinations for sources of decreasing
width and mentions clearing bits above 255. The table and operation
agree on a narrower result. A 512-bit source produces eight dwords
in YMM, a 256-bit source produces four in XMM and a 128-bit source
produces two in the low qword of XMM. Clear bits from VL/2 upward
in every case. This also applies under merging, as both hosts
confirmed in the [packed conversions](review-vcvtpd.md).

<a name="sdm-405"></a>

## VCVTPD2UQQ converts four doubles at VL = 256

The EVEX.256 row on
[Vol. 2C p. 5-47](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=53)
refers to the fourth value. Change “fourth” to “four”. Each mask
bit independently selects the corresponding one of the four inputs.

<a name="sdm-406"></a>

## Packed single conversion descriptions give only the largest count

The opening descriptions of VCVTPS2QQ and VCVTTPS2QQ on
[pp. 5-74](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=80)
and [5-119](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=125)
give eight elements. VCVTPS2UDQ and VCVTTPS2UDQ on
[pp. 5-76](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=82)
and [5-121](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=127)
give sixteen. Those counts apply at VL = 512. Use 2/4/8 for the
qword destinations and 4/8/16 for dword destinations, as in the
respective opcode rows and KL assignments.

<a name="sdm-407"></a>

## VCVTPS2QQ and VCVTPS2UQQ intrinsic inputs are half-width

[Vol. 2C p. 5-75](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=81)
and [p. 5-80](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=86)
give the floating-point vector argument the same width as the
integer result for the 512- and 256-bit intrinsics. The former
take eight singles in `__m256` and the latter four in `__m128`.
This includes the masked and embedded-rounding variants. The
128-bit result takes the low two singles of `__m128`. These types
agree with the Half tuple and the GCC 13 AVX-512 headers.

<a name="sdm-408"></a>

## Eight qwords use eight mask bits

Some 512-bit intrinsic prototypes on
[pp. 5-75](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=81),
[5-80](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=86),
[5-82](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=88),
[5-86](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=92),
[5-120](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=126)
and [5-124](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=130)
use `__mmask16` for conversions between packed singles and signed
or unsigned qwords or from signed qwords to doubles. Use
`__mmask8`, as in the GCC 13 declarations. The operation sections
give KL = 8. On both hosts mask bit 8 alone left even an unmapped
broadcast source untouched.

<a name="sdm-409"></a>

## The unmasked 256-bit VCVTPS2UDQ intrinsic takes singles

[Vol. 2C p. 5-78](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=84)
gives `_mm256_cvtps_epu32` a `__m256d` argument. The source contains
eight singles. Use `__m256`, consistent with the masked forms and
the declaration in GCC 13.

<a name="sdm-410"></a>

## The VCVTQQ2PD register operation uses EVEX

The register operation heading on
[Vol. 2C p. 5-81](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=87)
labels its encoding EVEX2. All three opcode rows and the memory
operation use EVEX. Remove the extra digit in the register heading.

<a name="sdm-411"></a>

## VCVTQQ2PS omits the rounding selection in its operation

[Vol. 2C p. 5-85](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=91)
lists {er} on the EVEX.512 register form. The conversion loop
does not select a rounding mode. Specify EVEX.RC for a register
operand with EVEX.b set and MXCSR.RC otherwise, including memory
broadcast. For 16777217 the next higher binary32 value is 16777218.
Both hosts selected it under embedded round-up despite MXCSR
specifying round-down. No precision fault occurred with PM clear.

<a name="sdm-412"></a>

## The masked VCVTQQ2PS rounding intrinsic omits the source size

[Vol. 2C p. 5-86](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=92)
lists `_mm512_mask_cvt_roundepi_ps`. The GCC 13 header and the
neighboring zeroing and unmasked forms include the source width.
Use `_mm512_mask_cvt_roundepi64_ps`.

<a name="sdm-413"></a>

## The EVEX.256 VCVTTPD2UDQ opcode has an extra byte

[Vol. 2C p. 5-103](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=109)
prints `78 02 /r` for the middle row. After 78 the next byte is
already the ModR/M byte. For example, both CPUs executed
`62 F1 FC 28 78 C2` with YMM2 as input and XMM0 as destination.
Remove 02. The corrected opcode agrees with the 128- and 512-bit
rows, APM Vol. 4 p. 938 and the [index](instruction-forms.tsv).

<a name="sdm-414"></a>

## Six scalar unsigned conversions specify signed range checks

The invalid-result descriptions for
[VCVTSD2USI on p. 5-88](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=94),
[VCVTSH2USI on p. 5-94](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=100),
[VCVTSS2USI on p. 5-99](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=105),
[VCVTTSD2USI on p. 5-125](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=131),
[VCVTTSH2USI on p. 5-128](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=134)
and [VCVTTSS2USI on p. 5-129](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=135)
apply signed limits to unsigned results. [Native tests](review-vcvts.md)
on both processors converted 2^31 to a dword and 2^63 to a qword
exactly, with IE clear. Rounding −0.75 to nearest in VCVTSS2USI
raised invalid, while truncating it in VCVTTSS2USI produced zero
and set PE. The Xeon gave the same results with the FP16 pair.

**Suggested correction.** Test the rounded or truncated result
against 0 through 2^32−1 or 0 through 2^64−1. Keep the all-ones
indefinite result for masked invalid conversions.

<a name="sdm-415"></a>

## VCVTSD2USI omits its quadword result in the description

[Vol. 2C p. 5-88](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=94)
describes only an unsigned doubleword destination. The W1 opcode
row and the operation include a full unsigned quadword in 64-bit
mode. Both processors returned 8000000000000000h for 2^63.
Specify the two widths as in the truncating form on p. 5-125.

<a name="sdm-416"></a>

## VCVTSH2SS masks the full FP32 result

The last sentence of the description on
[Vol. 2C p. 5-93](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=99)
applies the mask to an FP16 destination. Its operation correctly
updates a 32-bit lane. The [Xeon tests](review-vcvts.md) with k1[0]
clear, zero masking and an all-ones old destination cleared all
32 low bits. Change the destination element type to FP32.

<a name="sdm-417"></a>

## Scalar conversion descriptions omit the embedded rounding override

[VCVTSD2SH on p. 5-87](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=93),
[VCVTSS2SH on p. 5-98](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=104)
and [VCVTUSI2SD on p. 5-144](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=150)
describe rounding using MXCSR alone. The operations select EVEX.RC
when EVEX.b is set on a register source. With MXCSR set to nearest
and embedded rounding set upward, Xeon rounded the next FP64 and
FP32 values above 2.75 to FP16 bits 4181h. Both processors converted
2^63 + 1 to FP64 bits 43E0000000000001h.

**Suggested correction.** Describe the EVEX override for both
narrowing conversions and the qword input of VCVTUSI2SD. Its
dword input always converts exactly.

<a name="sdm-418"></a>

## VCVTSS2USI refers to a VEX.W1 form

[Vol. 2C p. 5-99](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=105)
mentions both VEX.W1 and EVEX.W1 for the 64-bit result. Only EVEX
is assigned. Both processors raised #UD for C4 E1 FA 79 C2 and
accepted the EVEX encoding. Refer to EVEX.W1 alone.

<a name="sdm-419"></a>

## VCVTUSI2SS names an undefined integer source

[Vol. 2C p. 5-148](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=154)
uses SRC2 to test for a register and SRC1 for the upper XMM bits,
but reads SRC in both conversions. Use SRC2[63:0] and SRC2[31:0]
for the ModRM r/m operand as in VCVTUSI2SD.

<a name="sdm-424"></a>

## VCVTTPH2DQ writes integer dwords

[Vol. 2C p. 5-107](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=113)
uses `DEST.fp32` for an integer conversion, zeroing and merging.
The description mentions an invalid result above the maximum
signed dword. Every finite binary16 value fits this integer range,
but both infinities and NaNs raise invalid. With IM set the Xeon
returns 80000000h for each. For 1.5 it returns 00000001h.

**Suggested correction.** Use dword elements throughout and cover
nonfinite input explicitly, as in APM Vol. 4 p. 941.

<a name="sdm-425"></a>

## VCVTUDQ2PD accepts the register encoding with EVEX.b set

The [opcode table on p. 5-131](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=137)
omits `{er}`. The description says that an attempt to encode it
is ignored. APM Vol. 4 pp. 967–968 explicitly allows the encoding.
For `62 F1 7E 18 7A C2` and the other three L'L values, both hosts
converted eight unsigned dwords into eight doubles. The width is
implicit even though rounding cannot affect the exact conversion.

**Suggested correction.** Show the accepted 512-bit register
encoding and distinguish the ignored rounding direction from the
implied vector length.

<a name="sdm-426"></a>

## The VCVTUQQ2PD intrinsics have the single-precision suffix

[Vol. 2C p. 5-139](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=145)
uses `_ps` for all twelve double-precision prototypes. The names
are also used for VCVTUQQ2PS on p. 5-143. GCC 13 with
`-O2 -march=sapphirerapids` rejects all twelve examples when
wrapped with their listed argument and return types. Changing
only the suffix makes all twelve compile to VCVTUQQ2PD.

**Suggested correction.** Replace the final `_ps` with `_pd` in
the VCVTUQQ2PD entries, including the rounded and masked forms.

<a name="sdm-427"></a>

## VCVTUQQ2PS also takes a broadcast qword

The description on [p. 5-142](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=148)
lists a register and full-width memory operands. The opcode rows
and [operation on p. 5-143](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=149)
also allow m64bcst. Both hosts accepted a broadcast with exactly
eight mapped bytes for every VL and faulted with seven bytes when
the last lane was active.

**Suggested correction.** Include the 64-bit broadcast source in
the description.

<a name="sdm-428"></a>

## The unsigned word conversion helper in VCVTUW2PH is misspelled

The [operation on p. 5-150](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=156)
uses `Convert_unsignd_integer16_to_fp16`. The dword and qword
operations on pp. 5-133 and 5-140 use `unsigned`.

**Suggested correction.** Use `Convert_unsigned_integer16_to_fp16`.

<a name="sdm-435"></a>

## VDBPSADBW loop bounds and immediate declarations

The selection and SAD loops on
[Vol. 2C p. 5-155](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=161)
end at VL with steps of 128 and 64 bits. An inclusive reading,
as in the later mask loop ending at KL−1, processes an extra block
starting at VL. Use I < VL for both. All nine intrinsic declarations
on [p. 5-156](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=162)
also need a comma before `int imm8`.

<a name="sdm-436"></a>

## VDPBF16PS reads the accumulator

The operand table on
[Vol. 2C p. 5-160](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=166)
marks ModRM.reg as write-only. The [operation](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=167)
accumulates the high pair product into the old FP32 destination
before accumulating the low pair product. A nonzero accumulator
changes the result even with no writemask. Mark operand 1 as
read/write. The last comment in Table 5-4 should also condition
propagation of a NaN accumulator on both source pairs being
NaN-free. The table assigns all four BF16 inputs higher priority.

<a name="sdm-437"></a>

## VEXPANDPS lists eight short intrinsics as VEXPANDPD

[Vol. 2C p. 5-167](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=173)
labels the 128- and 256-bit single-precision intrinsics VEXPANDPD.
Their names end in `_ps`, their types are `__m128` or `__m256` and the
encoding has W0. Label all eight VEXPANDPS.

<a name="sdm-438"></a>

## The extract descriptions group different element widths together

[Vol. 2C p. 5-168](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=174)
describes VEXTRACTF64X2 as extracting single-precision elements
and VEXTRACTF32X8 as extracting double-precision elements.
[Page 5-174](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=180)
similarly describes VEXTRACTI64X2 as a dword operation and
VEXTRACTI32X8 as a qword operation. The opcode rows and masking
loops give the correct widths. X2 selects two 64-bit elements,
X8 selects eight 32-bit elements. The [sparse store tests](review-vexpand.md)
distinguish the widths in both families.

<a name="sdm-439"></a>

## VEXTRACT immediate width depends on both operand sizes

The descriptions on
[Vol. 2C p. 5-168](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=174)
and [p. 5-174](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=180)
repeat the 256-bit extraction selector and mention a 256-bit
input there. The opcode rows allow only a 512-bit source for
a 256-bit result. Page 5-168 says six high bits are ignored, and
[p. 5-175](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=181)
gives that count for all EVEX.512 forms. Only a 512-to-128
extraction uses imm8[1:0]. All other forms use only imm8[0].

<a name="sdm-443"></a>

## The FP16 complex opcode descriptions reverse the conjugate forms

The F2 and F3 rows for [packed accumulation](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=186),
[scalar accumulation](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=189),
[packed multiplication](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=191)
and [scalar multiplication](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=195)
assign the conjugation to F3. The mnemonics and operations
assign it to F2. APM Vol. 4 pp. 1016–1023, 1033–1036 and
1100–1103 agree with the operations.

With inputs 1 + 2i and 3 + 4i, the [Xeon tests](review-vcomplex.md#complex-arithmetic)
gave 11 + 2i for F2 and −5 + 10i for F3. The accumulating forms
added the corresponding product to the old destination.
Please describe F2 as conjugating source 2 and F3 as using
source 2 unchanged in all sixteen opcode rows.

<a name="sdm-444"></a>

## Scalar complex FP16 masking covers both components

The [scalar accumulate](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=189)
and [scalar multiply](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=195)
descriptions specify masking in dwords and later describe the
update as applying to the low FP16 element. The operation sections
update both halves together. On the Xeon, mask bit 0 controlled
both the real and imaginary halves with merge and zero masking.
Please refer to the low pair in bits 31:0.

<a name="sdm-445"></a>

## EVEX first sources in FP16 division and complex arithmetic

The operand tables for [VDIVPH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=163),
[VDIVSH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=165)
and the [four complex entries](#sdm-443) identify operand 2 as
`VEX.vvvv`. As in [SDM-372](#sdm-372), these instructions use
EVEX.vvvv with V′ in 64-bit mode. Selecting register 17 instead
of register 1 changed the input in the Xeon tests. Mention V′
also for the complex register overlap check.

<a name="sdm-446"></a>

## The EVEX encoding notation omits MAP5 and MAP6

[Vol. 2A, PDF p. 104](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=104)
lists only 0F, 0F 38 and 0F 3A in the EVEX opcode template
and says only three EVEX.mmm encodings are valid.
[Table 2-32](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=68)
also includes maps 5 and 6. The [opcode-independent #UD table](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=73)
reserves maps 0, 4 and 7.

[VDIVPH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=163)
uses MAP5 and [VFCMULCPH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=191)
uses MAP6. The Xeon executed both. Please add these maps to
the template and limit the legacy escape-byte explanation to
the first three maps.

<a name="sdm-452"></a>

## VERR and VERW must stop on a null or out-of-bounds selector

The [operation on p. 5-162](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=168)
omits the null selector check, compares only the selector offset
with the table limit and proceeds to read the descriptor even
after clearing ZF. The description requires a non-null selector
whose descriptor fits in the table.

With a writable DPL 3 descriptor in GDT entry zero, selector 3
still cleared ZF on both CPUs. LDT selector 7 succeeded with a
limit of 7 and failed with a limit of 6. Test the null selector,
LDT availability and the final byte of the entry. On failure
clear ZF and finish without reading the descriptor.

<a name="sdm-453"></a>

## VERR bypasses both privilege comparisons for conforming code

The [VERR privilege test](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=168)
leaves the RPL comparison outside the apparent scope of the
nonconforming condition. The description and APM Vol. 3 p. 500
exempt conforming code from both comparisons. With readable
conforming code at DPL 0, both hosts set ZF at CPL 0 with RPL 3
and at CPL 3 with RPL 0. Group the two comparisons as
`!conforming && (CPL > DPL || RPL > DPL)`.

<a name="sdm-454"></a>

## VERR and VERW do not require a present descriptor

The [description on p. 5-162](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=168)
equates verification with loading the segment and performing
the access. A load checks P. The listed verification conditions
omit P, as do APM Vol. 3 pp. 500 and 502. Clearing P on a
writable data descriptor left ZF set after VERR and VERW on
both CPUs. Qualify the comparison to a segment load so that a
successful check carries no guarantee of presence.

<a name="sdm-455"></a>

## VERR and VERW can fault while reading a descriptor

The [protected-mode exception list](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=169)
limits exceptions to addressing the source operand. The #PF
entry also covers an implicit descriptor read. Both processors
raised #PF for a register source containing 18h when that GDT
entry started on an unmapped page and the table limit was 1Fh.
Reducing the limit to 1Eh cleared ZF without a fault. This also
applies in compatibility mode, which refers to the same list.

<a name="sdm-456"></a>

## VFIXUPIMM honors the MXCSR exception masks

[Vol. 2C p. 5-191](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=197),
[5-195](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=201),
[5-199](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=205)
and [5-203](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=209)
say the masks are ignored. For example, `62 F3 75 08 55 C2 03`
classifies XMM1[31:0] and requests both IE and ZE for zero. With
that input and CR4.OSXMMEXCPT set, both processors completed with
MXCSR=1FA0h on entry. Clearing IM, ZM or both gave #XM and kept
the entire destination intact. Both status bits were set in all
four cases. SAE suppressed the reports.

**Suggested correction.** Distinguish imm8, which selects which
conditions to report, from MXCSR, which controls whether reported
exceptions trap. Cover the effect of SAE on both status and traps.

<a name="sdm-457"></a>

## A VFIXUPIMM subnormal input can select a response and report invalid

The same four descriptions say subnormal inputs with DAZ clear
cause neither a fixup nor a fault report. On both CPUs a negative
subnormal selects the negative-value class. For example,
`62 F3 75 09 55 C2 40`, k1=1, XMM1[31:0]=80000001h and
MXCSR=1C00h produced #XM for invalid. With imm8=01h and
XMM2[31:0]=66666666h the result was negative infinity. The sign
classes on [p. 5-204](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=210)
and APM Vol. 4 pp. 1024–1025 explain both results.

**Suggested correction.** State that subnormals with DAZ clear
are classified by sign and do not raise a denormal exception.
They still participate in response selection and imm8 reporting.

<a name="sdm-458"></a>

## VFIXUPIMM DAZ processing preserves the input sign

The helper on [p. 5-192](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=198),
repeated on pp. 5-196, 5-200 and 5-204, replaces an input with
exponent zero by 0.0 when DAZ is set. The sign matters even
though both zeros classify alike. With a negative minimum
subnormal and DAZ set, responses 1 and 6 returned negative zero
and negative infinity on both processors.

**Suggested correction.** Clear the fraction while retaining the
sign. Apply DAZ to the classified source only.

<a name="sdm-459"></a>

## VFIXUPIMM mask suppression and table response zero differ

The opening descriptions on pp. 5-191, 5-195,
[5-199](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=205)
and [5-203](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=209)
describe a clear mask bit as preserving the destination, just as
response zero does. The operations distinguish zeroing masking.
Both processors zeroed an inactive element with EVEX.z=1. For
scalar forms they still copied the rest of the low XMM from SRC1.

**Suggested correction.** Limit preservation on a clear mask bit
to merging. Explain response zero separately for an active element.

<a name="sdm-460"></a>

## VFIXUPIMM uses two names for the positive one class

The enumeration in [VFIXUPIMMPD on p. 5-192](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=198)
declares `POS_ONE_VALUE_TOKEN`. The imm8[2] and imm8[3] tests
use the undeclared `ONE_VALUE_TOKEN`. The other three helpers
repeat this inconsistency. APM Vol. 4 p. 1025 uses class 3 for
both tests.

**Suggested correction.** Use `POS_ONE_VALUE_TOKEN` throughout.

<a name="sdm-461"></a>

## The second parameter of _mm256_fixupimm_pd lacks two underscores

[Vol. 2C p. 5-194](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=200)
uses `m256d` for parameter b. GCC 13 rejects that type. With
`__m256d` the wrapper emits VFIXUPIMMPD, matching the masked
prototypes on the same page.

**Suggested correction.** Change the second parameter to `__m256d b`.

<a name="sdm-462"></a>

## Packed VFMADD has three EVEX vector lengths

The descriptions on [Vol. 2C p. 5-208](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=214)
and [p. 5-221](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=227)
describe all EVEX versions using ZMM registers and 512-bit inputs.
Qualify these paragraphs as EVEX.512 or include XMM and YMM with
128- and 256-bit vector operands. Each length also accepts a
broadcast from 64 bits for PD or 32 bits for PS. The opcode rows,
KL assignments and [tests on both vendors](review-fma.md) agree.

<a name="sdm-463"></a>

## VFMADD213PD repeats the register condition

The first operation heading on [Vol. 2C p. 5-211](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=217)
repeats “is a” before “register”. Delete the duplicate. This
operation selects embedded rounding for EVEX.b with a register
source. The next heading covers memory including broadcast.

<a name="sdm-464"></a>

## VEX.256 packed single FMA with order 231 uses W0

The VEX.256 rows for VFMADD231PS, VFMSUB231PS, VFNMADD231PS
and VFNMSUB231PS on
[Vol. 2C p. 5-220](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=226),
[p. 5-269](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=275),
[p. 5-312](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=318)
and [p. 5-332](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=338)
use `0F38.0`. Restore the missing W in `0F38.W0`, as for the
other orders. W1 selects the corresponding PD operation.

<a name="sdm-465"></a>

## The VEX VFMADD scalar double result includes bit 63

[Vol. 2C p. 5-228](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=234)
puts a stray `MAXVL-1:128` before the rounding function for
VFMADD132SD. Remove it. In all three VEX operations on that
page, preserve bits 127 through 64. Bit 63 belongs to the
new low double. Both CPUs changed its sign bit on the
[exact cancellation](review-fma.md) for VFMADD132SD.

<a name="sdm-466"></a>

## Three packed single FMA families halve the VEX loop count

For VFMSUBPS, VFNMADDPS and VFNMSUBPS on
[Vol. 2C p. 5-271](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=277),
[p. 5-314](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=320)
and [p. 5-334](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=340),
all three VEX orders set MAXNUM to 2 or 4. The loop steps by 32 bits.
Use 4 for VEX.128 and 8 for VEX.256. Both hosts updated the entire
selected vector, in agreement with the descriptions, the AMD
operations and [the independent arithmetic checks](review-fma.md).

<a name="sdm-467"></a>

## Three scalar single FMA operations read too many source bits

The EVEX operations for VFMSUB231SS, VFNMADD231SS and VFNMSUB231SS on
[Vol. 2C p. 5-284](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=290),
[p. 5-324](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=330)
and [p. 5-344](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=350)
take bits 63 through 0 of SRC3. Use bits 31 through 0, consistent
with the m32 opcode rows and VEX operations. Both CPUs accepted
the final four bytes of a mapped page as the source and faulted
when the operand started one byte later.

<a name="sdm-468"></a>

## VFNMADD132PD uses different register names in one row

The EVEX.128 VFNMADD132PD row on [Vol. 2C p. 5-305](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=311)
numbers the operands 0, 1 and 2 in the instruction column and
1, 2 and 3 in the description. Use the same numbering in both
columns. With the printed instruction operands, XMM0 receives
the negated product of XMM0 and the third operand plus XMM1.

<a name="sdm-469"></a>

## Packed negative multiply-add needs a final addition

[Vol. 2C p. 5-306](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=312)
omits the verb before the negated intermediate result in
VFNMADD231PD. Insert “adds”. The introduction to the operation
should cover multiplication, negation and addition before one
rounding. It currently names multiplication and subtraction.
All three orders add the third arithmetic operand to the negated
product, as the formulas on the following pages show.

<a name="sdm-470"></a>

## The EVEX.512 VFNMADD132PS row adds AVX512VL

[Vol. 2C p. 5-313](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=319)
requires AVX512VL for the 512-bit 132 order on the AVX-512 path.
The neighboring 213 and 231 rows require AVX512F alone. APM
Vol. 4 p. 1113 also lists AVX512F alone at 512 bits for all three.
Use the same feature expression as the 213 row. Both review
machines have AVX512VL, so their executions cannot independently
resolve this feature requirement.

<a name="sdm-474"></a>

## VFMADDSUB uses the parity rule in Table 5-7

The description on
[Vol. 2C, p. 5-244](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=250)
refers to Table 5-10 on
[p. 5-293](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=299).
That table gives the opposite signs for VFMSUBADD. Refer to Table
5-7 immediately below the description. VFMADDSUB subtracts in
even lanes and adds in odd lanes. The
[FP16 tests](review-fma16.md#operand-order-and-signs) distinguish
the two operations at all three vector lengths.

<a name="sdm-475"></a>

## Identify the EVEX operand field in the FP16 FMA tables

The operand tables on Vol. 2C
[pp. 5-215](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=221),
[5-229](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=235),
[5-243](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=249),
[5-264](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=270),
[5-279](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=285)
and [5-292](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=298)
label operand 2 as VEX.vvvv. All six groups use EVEX. Cite
EVEX.vvvv with its V' extension in 64-bit mode, as for
[SDM-372](#sdm-372). The [Xeon KVM tests](../kvm/kvm-tests-avx-fp16.cpp)
select register 17 with register 1 holding a different value.

<a name="sdm-476"></a>

## Specify MXCSR rounding for packed FP16 FMA memory sources

The memory operations on Vol. 2C
[pp. 5-216–218](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=222),
[5-244–246](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=250),
[5-265–267](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=271)
and [5-293–295](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=299)
omit the rounding-mode setup given for the register alternatives.
Add `SET_RM(MXCSR.RC)` before each memory loop. With a memory source
EVEX.b requests a broadcast and leaves the rounding mode unchanged.

On a Xeon Platinum 8562Y+, VFMADD213PH with both multiplicands
equal to 1 and the memory addend equal to 2⁻¹¹ returned 3C01h
under round-up and 3C00h under the other three modes. Both the
m512 and m16bcst forms set the precision flag in all four modes.

<a name="sdm-486"></a>

## Use the same broadcast rule on both parities of VFMSUBADD213PS

The odd-element branch of the
[EVEX memory operation on p. 5-302](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=308)
reverses the two selections of SRC3. Subtract SRC3[31:0] when EVEX.b
is one and SRC3[i+31:i] when EVEX.b is zero. The even-element branch
and the other 11 combinations of operation, precision and operand
order use the correct selection.

With all products equal to 20 and memory beginning with 5, 6, 7, 8,
elements 1 and 3 were 14 and 12 for a vector load and 15 and 15 for
a broadcast on both Ryzen and Xeon. This held at 128, 256 and 512
bits. A literal implementation would also read beyond the scalar
operand for a broadcast at the end of a page.

<a name="sdm-487"></a>

## Clear the upper destination in VEX.256 alternating double FMAs

All three VEX.256 operations on
[p. 5-237](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=243)
and all three on
[p. 5-287](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=293)
stop at the assignment to bits 255 through 192. Close the rounding
expression on that line and add `DEST[MAXVL-1:256] := 0` before
`FI`, as in the corresponding PS operations. With nonzero initial
upper halves, all six YMM instructions cleared ZMM bits 511 through
256 on Ryzen and Xeon. Bit 255 can remain set for a negative result
in the last double.

<a name="sdm-488"></a>

## Include all eight double elements in the alternating FMA descriptions

The descriptions of
[VFMADDSUBPD](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=242)
and [VFMSUBADDPD](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=292)
allow eight elements in one multiplicand but list only two or four
in the other multiplicand and in the result. For each operand order
the three vectors have the same element count, including eight in
the EVEX.512 form. The memory broadcast supplies one double to each
active element. Both machines produced all eight results.

<a name="sdm-489"></a>

## Specify single rounding for both signs of an alternating FMA

The operation note for
[VFMADDSUBPD](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=243)
lists multiplication and subtraction as exact intermediate
operations. The notes for
[VFMADDSUBPS](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=256),
[VFMSUBADDPD](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=293)
and [VFMSUBADDPS](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=305)
list multiplication and addition. Include all three operators in
each note. The product and the following addition or subtraction
are exact before the one rounding step. For example, with u equal
to one ulp at 1, (1+u)(1-u) minus 1 gives exactly −u². Adding −1
in the lanes with the opposite operation gives the same result.
Both hosts produced −u² in every active lane of all 60 encodings.

<a name="sdm-492"></a>

## VFPCLASSPS calls the wrong classifier

The broadcast and normal paths on
[Vol. 2C, p. 5-352](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=358)
call `CheckFPClassDP` on a 32-bit slice. Both need `CheckFPClassSP`,
defined on the [preceding page](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=357).
For instance, 7FC00000h matches immediate bit 0, the quiet NaN
predicate. Zero-extending the same bits to double precision would
produce a subnormal. Both hosts agree on the single-precision result
in the [predicate tests](../kvm/kvm-tests-avx-special.cpp).

<a name="sdm-493"></a>

## VFPCLASS takes an immediate byte in every form

The operand tables for
[VFPCLASSPD](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=351),
[VFPCLASSPS](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=357),
[VFPCLASSSD](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=359)
and [VFPCLASSSS](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=362)
mark operand 3 as N/A. List `imm8 (r)` as in
[VFPCLASSPH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=354).
The VFPCLASSSS opcode line also needs `ib` after `/r`.

For example, both hosts consume all seven bytes of
`62 F3 7D 08 67 CA 02` and test the low single-precision element
of XMM2 for positive zero. Replacing 02h with 04h tests negative
zero. See the [scalar cases](../kvm/kvm-tests-avx-special.cpp).

<a name="sdm-494"></a>

## The VFPCLASS zero-exponent condition needs a terminator

In the classifiers on
[Vol. 2C, p. 5-346](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=352),
[p. 5-351](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=357),
[p. 5-353](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=359)
and [p. 5-356](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=362),
close the test that sets `ExpAllZeros` before testing MXCSR.DAZ.
It currently encloses a second conditional without a matching
`FI` of its own. Computing the exponent and fraction predicates
as direct Boolean assignments also makes their false cases clear.
The zero-fraction test must run for an all-ones exponent to
distinguish infinities from NaNs.

<a name="sdm-500"></a>

## VGATHERDPD sources its indices from VSIB

[Vol. 2C p. 5-358](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=364)
places the dword indices in the low half of the mask register.
The two or four dwords come from the VSIB index register. The
separate VEX.vvvv register supplies one qword sign per load.
The table and the VGATHERDPD operation make this distinction.

<a name="sdm-501"></a>

## VGATHERDPD feature test

The EVEX.128 VGATHERDPD row on
[Vol. 2C p. 5-362](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=368)
ends its feature test with `R AVX10.11`. The adjacent EVEX.256
row and both narrow VGATHERDPS rows give the intended expression
`(AVX512VL AND AVX512F) OR AVX10.1`.

<a name="sdm-502"></a>

## EVEX gather destinations are read and written

The operand tables on
[Vol. 2C p. 5-362](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=368),
[p. 5-369](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=375),
[p. 5-548](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=554)
and [p. 5-559](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=565)
mark ModRM.reg as write-only. VGATHER and VPGATHER permit only
merging masking. Each inactive result element takes its old
destination value, making this operand read/write. The completion
mask is also both input and output.

<a name="sdm-503"></a>

## VGATHERQPS and VGATHERQPD require an explicit mask

Both EVEX operations on
[Vol. 2C p. 5-370](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=376)
allow a no-writemask alternative after testing k1[j]. This
alternative is unreachable. The same page specifies #UD for
aaa=000b. Both machines rejected that encoding at all three
lengths. Use the k1[j] test alone as for VGATHERDPS and VGATHERDPD.

<a name="sdm-504"></a>

## VGATHERQPS and VGATHERQPD element counts

The EVEX description on
[Vol. 2C p. 5-369](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=375)
fixes the count at eight locations. The table and operations
give two, four or eight qword indices at VL 128, 256 or 512.
The effective load count also depends on the mask. The VINDEX
definition on the next page should allow XMM and YMM as well as
ZMM.

<a name="sdm-505"></a>

## VEX gather effective-address expressions

The operations on
[Vol. 2C pp. 5-359–360](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=365),
[pp. 5-366–368](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=372),
[pp. 5-552–554](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=558)
and [pp. 5-556–557](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=562)
switch from the declared VINDEX to VINDEX1 without defining
another vector. The first three groups also leave a parenthesis
unclosed in DATA_ADDR. There is one VSIB index register in each
case. The address is base plus signed index times scale plus
displacement, truncated to the address size.

<a name="sdm-506"></a>

## EVEX floating-point gather intrinsic names and masks

On [Vol. 2C p. 5-371](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=377)
the 128- and 256-bit EVEX qword-index intrinsic names use
`_mask_`, colliding with the VEX names on pp. 5-361 and 5-368.
The forms taking an opmask use `_mm_mmask_` or `_mm256_mmask_`.
The 512-bit index version of `_mm512_mask_i64gather_ps` takes
`__mmask8` for its eight indices. The list prints `__mmask16`.
The last VGATHERDPS entry on
[p. 5-364](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=370)
also drops the initial V from the mnemonic. Compared with the
GCC 14 AVX2, AVX512VL and AVX512F headers.

<a name="sdm-508"></a>

## VGETEXP normalization gives the wrong sign when the exponent reaches zero

The helpers on [Vol. 2C, p. 5-373](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=379)
and [p. 5-380](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=386)
set the sign bit even when a single shift normalizes the fraction.
The adjusted exponent is then zero. The arithmetic right shift
instead yields −2048 for FP64 and −256 for FP32. After bias
subtraction the pseudocode gives −3071 and −383 respectively.

With DAZ clear, both hosts returned −1023 for 0008000000000000h
and −127 for 00400000h, in agreement with the logarithm formula.
For FP16, [p. 5-377](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=383)
never initializes the sign of the temporary used in the shift.
Xeon returned −15 for 0200h and −24 for 0001h. Counting the
normalization shifts in a signed integer and returning the floating
conversion of one minus that count minus the bias covers all cases.

<a name="sdm-509"></a>

## VGETEXP needs the original NaN sign and payload

The operations on [pp. 5-373](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=379),
[5-377](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=383)
and [5-380](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=386)
clear the source sign before the NaN test. If that changes the
argument passed to the quieting helper, negative NaNs lose their sign.
On both hosts FF800013h became FFC00013h and FFF0000000000013h
became FFF8000000000013h. Xeon also converted FC13h to FE13h.
Each set IE. Quiet the original input before taking the magnitude
of non-NaNs. The FP16 version also uses `qnan` as both a Boolean
and a function and tests an uninitialized `negative` for infinity.

<a name="sdm-510"></a>

## VGETEXPPH points to a multiply-subtract table

The description on [p. 5-376](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=382)
refers to Table 5-8 for special cases. That table describes FP16
fused multiply-subtract operand numbering. The VGETEXPPH and
VGETEXPSH cases appear in Table 5-14 on the same page.

<a name="sdm-511"></a>

## VGETEXPSH takes the exponent from operand three

The description on [p. 5-385](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=391)
names the second operand as the exponent input. The opcode row,
operation and Xeon tests use the third operand, xmm3/m16. Operand
two supplies bits 127:16 even when masking suppresses the low word.
The operand encoding table should label its field EVEX.vvvv.

<a name="sdm-512"></a>

## VGETEXPSS calls the double-precision helper

[Page 5-388](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=394)
passes a 32-bit operand to `ConvertExpDPFP`. The preceding page
identifies the correct helper, `ConvertExpSPFP`. Both hosts used
the single-precision exponent and bias. The scalar pseudocode
also ends a loop that it never opens.

<a name="sdm-513"></a>

## VGETEXP can raise unmasked floating-point exceptions

The usage notes for [VGETEXPPH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=382),
[VGETEXPPS](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=385),
[VGETEXPSH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=391)
and [VGETEXPSS](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=393)
suggest that software need not handle SIMD exceptions. The exception
lists and [tests](../kvm/kvm-tests-avx-special.cpp) show when a handler
can be necessary. An active signaling NaN with IM clear or a subnormal
with DM clear and DAZ clear caused #XM on both processors for FP32
and FP64 and on Xeon for FP16. DAZ suppressed the latter exception
only for FP32 and FP64. Register SAE and inactive lanes suppressed
the corresponding exceptions.

<a name="sdm-516"></a>

## VGETMANTPD and VGETMANTPS retain masked elements only in merging mode

The descriptions of [VGETMANTPD, p. 5-390](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=396)
and [VGETMANTPS, p. 5-397](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=403)
say that a clear mask bit preserves the old element. The operations on
[pp. 5-392](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=398)
and [5-399](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=405)
also specify zeroing. With k1 = 2 the Xeon and Ryzen kept the low
element under merging and cleared it under zeroing for both opcodes.

**Suggested correction.** Qualify preservation by merging mode and
include the zeroing alternative.

<a name="sdm-517"></a>

## The high FP16 fraction bit affects the exponent in interval 3

[VGETMANTPH, p. 5-394](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=400)
and [VGETMANTSH, p. 5-402](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=408)
list the leading fraction bit as an input to sign selection.
[The operation on p. 5-395](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=401)
uses that bit to choose the exponent for interval 3. With imm8 = 03h
the Xeon returned 1.25 for 1.25 and 0.75 for 1.5 for both instructions.
Negative inputs returned the corresponding negative results.

**Suggested correction.** For finite nonzero values, describe the
leading fraction bit as selecting the exponent in interval 3.
Describe the result sign using the sign control and input sign.

<a name="sdm-518"></a>

## VGETMANTPS has no VEX.L field

The note on [p. 5-397](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=403)
requires VEX.L = 0. All three rows are EVEX. The 256-bit form
uses EVEX.L'L = 01b. It completed on both the Xeon and Ryzen.

**Suggested correction.** Drop the VEX.L condition. Retain the
EVEX.vvvv constraint as in [Other Exceptions, p. 5-399](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=405).

<a name="sdm-519"></a>

## VGETMANTSD and VGETMANTSS leave the helper arguments unbound

[VGETMANTSD, p. 5-401](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=407)
and [VGETMANTSS, p. 5-405](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=411)
set SignCtrl and Interv, then call the helper using src,
sign_control and normalization_interval. The instructions have two
sources. [VGETMANTSH, p. 5-403](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=409)
specifies the low element of SRC2 and uses the assigned names.

**Suggested correction.** Pass SRC2[63:0] or SRC2[31:0], respectively,
followed by SignCtrl and Interv. SRC1 supplies the upper XMM bits.

<a name="sdm-520"></a>

## Three VGETMANTSD intrinsics give one source the single-precision type

[The list on p. 5-401](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=407)
uses `__m128` for b in `_mm_getmant_sd` and `_mm_getmant_round_sd`
and for a in `_mm_maskz_getmant_sd`. GCC 13 rejected each of those
calls with the printed argument types. Using `__m128d` for both
sources produced VGETMANTSD in all three cases.

**Suggested correction.** Use `__m128d` for these three arguments.
The adjacent [VGETMANTPS list, p. 5-399](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=405)
also lacks a closing parenthesis before the semicolon in
`_mm512_mask_getmant_ps`.

<a name="sdm-524"></a>

## VINSERT needs a single temporary for both sources

The eight EVEX operations on
[Vol. 2C pp. 5-407–409](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=413)
and [pp. 5-412–414](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=418)
initialize `TEMP_DEST` from SRC1. They then insert SRC2 into
`TMP_DEST` and read that second variable in the mask loop. Use
the same name throughout so that enabled elements outside the
inserted block come from SRC1. The
[tests](../kvm/kvm-tests-avx-perm.cpp) distinguish the source
registers and the merging destination.

<a name="sdm-525"></a>

## Correct the VINSERTI intrinsic names and types

[Vol. 2C p. 5-414](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=420)
gives the three 512-bit VINSERTI32X4 declarations a malformed
return type and omits `_mm512` from each function name. The
VINSERTI64X4 declarations lack return types. All six return
`__m512i`. The mask argument of `_mm512_maskz_inserti64x4`
has type `__mmask8`. GCC's `avx512fintrin.h` has these forms.
For VINSERTI128, `_mm256_inserti128_si256` in `avx2intrin.h`
is the AVX2 intrinsic. The listed AVX intrinsic also appears
under VINSERTF128 on
[p. 5-409](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=415).

<a name="sdm-526"></a>

## VMASKMOV loads use full dword and qword ranges

[Vol. 2C p. 5-417](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=423)
starts the last dword of a 128-bit VMASKMOVPS load at bit 97,
leaving bit 96 unspecified. Use bits 127:96. The 256-bit
VMASKMOVPD load puts its last qword boundary between bits 195
and 196, creating 68- and 60-bit fields. Use 191:128 and
255:192, as in the store on
[p. 5-418](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=424).
The [VMASKMOV tests](../kvm/kvm-tests-avx-perm.cpp) exercise
these elements with alternating and full masks.

<a name="sdm-527"></a>

## The second XMM VMASKMOVPD load uses offset eight

The upper qword load on
[Vol. 2C p. 5-417](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=423)
uses mem + 16, outside the m128 operand on
[p. 5-416](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=422).
Use mem + 8 as in the YMM form. With only the upper element enabled,
both hosts load the last eight bytes of the mapped page when
the base is sixteen bytes before its end. Advancing the base
by one byte causes #PF.

<a name="sdm-528"></a>

## VMASKMOVPS and VMASKMOVPD clear the upper half of ZMM

The 256-bit loads on
[Vol. 2C p. 5-417](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=423)
omit `DEST[MAXVL-1:256] := 0`. Both 128-bit loads include the
corresponding step. APM Vol. 4 pp. 1212 and 1214 specify the
clearing for both widths. The Xeon and Threadripper cleared the
high 256 bits even with no enabled memory elements.

<a name="sdm-529"></a>

## The YMM masked double load accepts a const pointer

In the intrinsic list on
[Vol. 2C p. 5-418](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=424),
`_mm256_maskload_pd` is the only load whose pointer lacks
`const`. Its first parameter should be `double const *`, as
in GCC's `avxintrin.h` and the XMM form on this page.

<a name="sdm-532"></a>

## Restrict VMAXPH and VMINPH broadcast to memory sources

The loops for [VMAXPH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=426)
and [VMINPH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=430)
use element zero whenever EVEX.b is set. Require both EVEX.b
and a memory source for that case. A register source with b set
requests SAE and supplies element j.

On the Xeon Platinum 8562Y+, the low dwords of ZMM1 and ZMM2
were 38003C00h and 3C007C21h. With MXCSR = 0004h, native
`62 F5 74 18 5F C2` gave 3C007C21h and `62 F5 74 18 5D C2`
gave 38007C21h. MXCSR stayed at 0004h. The
[model regression](../system-emu/tests/test-basic.cpp) checks
the two low words. With [RDI] = 7C21h and MXCSR = 1F80h,
`62 F5 74 58 5F 07` and `62 F5 74 58 5D 07` both gave
7C217C21h and set the invalid flag.

<a name="sdm-533"></a>

## Use element zero in the VMAXSH and VMINSH merge comments

The [maximum](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=428)
and [minimum](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=432)
scalar operations refer to an undefined index j in their merge
comments. Use `DEST.fp16[0]` there. Only the low word is merged.
Bits 127:16 still come from the first source.

<a name="sdm-534"></a>

## Correct the upper bit in VMOVSH and VMOVW clearing ranges

The [VMOVSH memory load](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=433)
and [VMOVW load](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=435)
clear a range ending at bit MAXVL. The same upper bound appears
in the [VMOVSH register operation](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=434).
MAXVL counts bits. Use `DEST[MAXVL-1:16]` for both loads and
`DEST[MAXVL-1:128]` for the register operation.

<a name="sdm-535"></a>

## Identify the EVEX register field in the FP16 operand tables

The operand tables for [VMAXPH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=425),
[VMAXSH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=427),
[VMINPH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=429),
[VMINSH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=431),
[VMOVSH rows C and D](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=433),
[VMULPH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=436)
and [VMULSH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=438)
call the first source field VEX.vvvv. Use EVEX.vvvv and account
for EVEX.V′ as its extension in 64-bit mode. The
[Xeon comparisons](review-vmaxph.md#test-runs) distinguish
register 17 from register 1.

<a name="sdm-536"></a>

## State the rounding mode for VMULPH memory sources

[Vol. 2C, p. 5-430](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=436)
sets the rounding mode for register inputs. The
[memory operation](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=437)
leaves that step implicit. Add `SET_RM(MXCSR.RC)` before its loop
for both full and broadcast memory inputs.

On the Xeon, native `62 F5 74 48 59 07` and `62 F5 74 58 59 07`
multiplied low words of 3C01h by 3C01h. Both produced 3C03h
when rounding toward positive infinity and 3C02h for the other
three MXCSR rounding modes. Both set the precision flag.

<a name="sdm-537"></a>

## Specify the scalar upper boundary in VMULSH

The [VMULSH operation](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=438)
clears bits MAXVL-1:VL without setting VL in the pseudocode.
The description gives the fixed boundary explicitly. Use
`DEST[MAXVL-1:128]` like VMAXSH. This also covers embedded
rounding, where L′L specifies the rounding direction.

<a name="sdm-540"></a>

## VPBLENDD selects between two sources

The first paragraph on
[Vol. 2C p. 5-435](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=441)
places the immediate third and leaves the destination unchanged for
a clear bit. The encoding table and operation have four operands.
For example, with distinct XMM0, XMM1 and XMM2,
`C4 E3 71 02 C2 01` copies dword 0 of XMM2 and dwords 1–3 of
XMM1 into XMM0 on both processors.

**Suggested correction.** Describe imm8 as operand four. Each bit
selects the corresponding element of operand two when clear or
operand three when set. Only the low four bits matter at VL=128.

<a name="sdm-541"></a>

## VPBLENDMB and VPBLENDMW can zero unselected elements

[Vol. 2C p. 5-437](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=443)
says every clear bit selects the first source. The rows allow
`{z}` and the operation on p. 5-438 supplies zeros in that case.
Both CPUs produced these zeros for byte and word elements at
all three vector lengths.

**Suggested correction.** Qualify the first-source rule with EVEX.z=0,
as on p. 5-439. List the vector memory alternative once.

<a name="sdm-542"></a>

## VPBLENDMQ broadcast writes one quadword per selected element

The broadcast assignment on
[Vol. 2C p. 5-440](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=446)
has a malformed destination slice, `DEST[i+63i]`. Use
`DEST[i+63:i]`, as in the full-vector case. Both processors copy
the same 64 memory bits to each selected position.

<a name="sdm-543"></a>

## VPBROADCASTQ has a VEX.128 form

The additional #UD condition on
[Vol. 2C p. 5-450](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=456)
excludes VEX.L=0. The opcode table and AMD APM Vol. 4 p. 1263
include it. Both processors executed `C4 E2 79 59 C2` and
`C4 E2 79 59 07`, duplicating the low quadword of XMM2 or the
quadword at [RDI] into XMM0. The memory form succeeds with only
eight bytes left on the page.

**Suggested correction.** Apply the VEX.L=0 restriction only to
VBROADCASTI128. Include VPBROADCASTQ in the VEX.128 description
and operation.

<a name="sdm-544"></a>

## Integer tuple broadcasts have distinct destination widths

[Vol. 2C p. 5-444](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=450)
calls the VBROADCASTI32X4 destination a ZMM register. The opcode
table and operation also allow YMM. Both processors executed
`62 F2 7D 29 5A 47 FF` with a 16-byte source, copying the selected
dwords into both halves of YMM0.

**Suggested correction.** Use the VBROADCASTI mnemonics from the
table. Describe I32X4 and I64X2 as m128 to YMM or ZMM, I32X8 and
I64X4 as m256 to ZMM. The latter two also identify the operations
shown as “VBROADCASTI256” in Figure 5-20 on p. 5-445.

<a name="sdm-545"></a>

## VBROADCASTI64X2 has four or eight mask bits

[Vol. 2C p. 5-448](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=454)
assigns VBROADCASTI64X2 the same KL values as VBROADCASTI32X4.
With 64-bit elements that loop runs past VL. It also omits
upper clearing. On both processors, with a 256-bit destination,
only k1[4] set and [RDI] unmapped, `62 F2 FD 29 5A 07` completed,
preserved YMM0 and cleared ZMM0[511:256]. Selecting bit 3 produced
a page fault.

**Suggested correction.** Set (KL, VL) to (4, 256) or (8, 512)
and clear bits above VL after the loop.

<a name="sdm-546"></a>

## The integer broadcast exception references cover VEX and EVEX

[Vol. 2C p. 5-450](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=456)
labels both exception references EVEX. The Type 6 list in Vol. 2A
includes the VEX integer broadcasts. Type E6 covers the EVEX
vector and memory source forms and supports fault suppression
by element.

**Suggested correction.** Label the reference to Table 2-23 VEX.
Retain EVEX for Table 2-55.

<a name="sdm-547"></a>

## VPBROADCASTMW2D takes a 16-bit mask at every vector length

[Vol. 2C p. 5-455](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=461)
lists `__mmask8` inputs for `_mm_broadcastmw_epi32` and
`_mm256_broadcastmw_epi32`. Both processors copied CA97h from
the source mask into every dword of the XMM and YMM results.
GCC 13 declares both intrinsics with `__mmask16` in
`avx512vlintrin.h`.

**Suggested correction.** Use `__mmask16` for all three MW2D
intrinsics. The MB2Q intrinsics take `__mmask8`.

<a name="sdm-550"></a>

## The byte and word VPCMP forms have an immediate operand

The operand-encoding rows for
[VPCMPB and VPCMPUB](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=462)
and [VPCMPW and VPCMPUW](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=471)
list operand 4 as N/A. The opcode rows include `ib` and all
forms consume an imm8 after ModR/M and any address bytes.
Operand 4 should say imm8 as it does for VPCMPD and VPCMPQ.

<a name="sdm-551"></a>

## The not-less-than VPCMP pseudo-op has an extra P

[Table 5-19](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=463)
spells the mnemonic for predicate 5 `VPPCMPNLT*`. The spelling
consistent with the other rows is `VPCMPNLT*`. This is the
greater-than-or-equal comparison in the selected signed or
unsigned interpretation.

<a name="sdm-552"></a>

## VPCMP dword and qword broadcasts also work at shorter lengths

The descriptions of [VPCMPD and VPCMPUD](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=465)
and [VPCMPQ and VPCMPUQ](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=468)
describe a 512-bit broadcast result. The opcode rows and operations
also support broadcast to 128 and 256 bits. With only the highest
lane enabled and one dword or qword mapped at the end of a page,
both processors completed the broadcast at all three lengths.
Describe the broadcast as extending to the selected vector length.

<a name="sdm-553"></a>

## VPCMPW tests a different variable from the comparison result

The [signed word operation](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=472)
assigns the result to ICMP and then tests CMP. Use CMP in both
places as the VPCMPUW operation does.

<a name="sdm-554"></a>

## The word compression mnemonic is VPCOMPRESSW

The [heading on p. 5-468](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=474)
and the page footers through p. 5-470 omit P in `VCOMPRESSW`.
The word opcode rows, operation and intrinsic list use
`VPCOMPRESSW`, as does APM Vol. 4 p. 1296.

<a name="sdm-555"></a>

## Only register destinations permit VPCOMPRESS zeroing

[VPCOMPRESSD](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=477)
and [VPCOMPRESSQ](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=479)
show `{z}` after a combined register or memory destination.
The descriptions require EVEX.z clear on a store. With an empty
writemask and an unmapped address both CPUs raised #UD for z = 1
and completed for z = 0. Separate the destination forms as on
p. 5-468 to make the restriction visible in the opcode tables.

<a name="sdm-556"></a>

## VPCONFLICT always writes a vector register

The [VPCONFLICTD/Q heading](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=481)
mentions a dense memory or register destination. All six opcode
rows write a vector register named by ModR/M.reg. Memory can
supply the input. Remove the reference to a dense memory
destination from the heading and footers.

<a name="sdm-557"></a>

## Fixed-predicate VPCMPUB and VPCMPUW intrinsics have an extra argument

The [unsigned byte](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=464)
and [unsigned word](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=473)
intrinsic tables append `int cmp` even to names that specify
the comparison. For example, `_mm512_cmpeq_epu8_mask(a, b)`
takes only the two vectors. GCC 13.3 accepted all six predicates
for both widths and all three lengths, with and without a
writemask, using no predicate argument. Retain `int cmp` only
on the generic compare intrinsics.

<a name="sdm-560"></a>

## Use the 32-bit unsigned saturation limit for VPDPBUUDS

The [description on p. 5-479](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=485)
uses `FFFFF_FFFFH` as the overflow threshold. It has nine hex digits.
Use `FFFF_FFFFH`, the largest unsigned dword. For example, an initial
FFFFFFFFH and a dot product of one already require saturation.
The operation on the next page uses unsigned dword saturation, as
does the description in AMD APM Vol. 4, p. 1328. The test hosts
lack AVX_VNNI_INT8, so this correction rests on the specifications.

<a name="sdm-561"></a>

## Select the saturating intrinsics for VPDPWSSDS

Eight [intrinsics on p. 5-490](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=496)
use `dpwssd` where the operation calls for `dpwssds`. These are
the two masked 128-bit spellings, both masked and the unmasked EVEX
256-bit spellings, and all three 512-bit spellings. Retain the
prefix, mask and suffix in each name and add the final s to the
stem. With AVX512VL and AVX512VNNI enabled, GCC 13 emitted opcode
52H for all eight printed names and 53H for their corrected forms.
With accumulator zero and both word pairs equal to (−32768, −32768),
52H wraps to 80000000H while 53H saturates to 7FFFFFFFH.

<a name="sdm-562"></a>

## Define both byte extensions in the VEX dot products

The VEX operations for
[VPDPBUSD](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=488)
and [VPDPBUSDS](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=491)
define `src1extend` and `src2extend` only in comments, then call
them in each product. Make the two definitions executable or inline
them as in the EVEX operations. Zero-extend each byte from vvvv and
sign-extend the corresponding byte from r/m. This assigns a product
of −32640 to FFH times 80H.

<a name="sdm-563"></a>

## Clarify where the signed dot products saturate

The descriptions of
[VPDPBUSDS](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=490)
and [VPDPWSSDS](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=495)
refer to an intermediate sum and join the two saturation choices
with “of”. Specify that the complete mathematical sum, including
the original accumulator, clamps once to 7FFFFFFFH on positive
overflow or 80000000H on negative overflow. Two products of −32768
times −32768 sum to 2147483648, but adding an initial −1 brings
the result into range. Both hosts returned 7FFFFFFFH in this case.
Clamping the products' sum before accumulation would give 7FFFFFFEH.

<a name="sdm-564"></a>

## Qualify memory fault suppression by encoding for VPDP

The descriptions of
[VPDPBUSD](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=487),
[VPDPBUSDS](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=490),
[VPDPWSSD](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=493)
and [VPDPWSSDS](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=495)
state that the instruction supports fault suppression without
distinguishing the encodings. Scope this to EVEX writemasking.
Only active dwords are read and an entirely inactive mask suppresses
even a broadcast. For VEX the full vector must be accessible. On
Xeon, a VEX operand crossing a page boundary by one byte faulted at
both widths. With four bytes remaining, EVEX succeeded for mask 1
and faulted for mask 2 at all widths on both hosts.

<a name="sdm-568"></a>

## Both VPERM2 forms clear the destination above bit 255

[Vol. 2C p. 5-495](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=501)
clears the high part of the destination only inside the
VPERM2F128 imm8[7] condition.
[Page 5-497](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=503)
ends the VPERM2I128 operation after handling the high half.
In both operations clear bits MAXVL−1 through 256 unconditionally.
Bit 7 controls only bits 255 through 128. Both hosts cleared the
upper ZMM half for every immediate in the [native tests](review-vperm.md).

<a name="sdm-569"></a>

## VPERMB at 256 bits needs both VL and VBMI

The EVEX.256 row on [Vol. 2C p. 5-498](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=504)
omits the opening parenthesis and AND between the two AVX-512
features. Use the same feature condition as EVEX.128. APM Vol. 4
p. 1338 also pairs AVX512VL with AVX512VBMI at both short lengths.

<a name="sdm-570"></a>

## Two VPERMIL operations omit the shorter EVEX lengths

The immediate VPERMILPD operation on
[Vol. 2C p. 5-513](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=519)
and variable VPERMILPS on
[p. 5-520](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=526)
initialize KL and VL only for 512 bits. Add (2, 128) and (4, 256)
for PD and (4, 128) and (8, 256) for PS. Also remove the extra
FI tokens attached to individual Select4 assignments in the
immediate PS loop on [p. 5-519](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=525).
The two length checks close after their respective groups of lanes.

<a name="sdm-571"></a>

## VPERMIL variable intrinsics take data before integer controls

The AVX-512 variable intrinsic lists on
[Vol. 2C p. 5-515](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=521)
and [p. 5-521](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=527)
put the indices before the data. The shorter masked versions also
use floating-point vectors for the indices. Use the data vector
followed by an integer control vector of the same size. For
example, the last two parameters of `_mm256_mask_permutevar_pd`
are `__m256d` and `__m256i` in the GCC 13 AVX-512VL header.

<a name="sdm-572"></a>

## The vector-controlled VPERMPD, VPERMPS and VPERMQ forms include YMM

The EVEX vector descriptions on
[Vol. 2C p. 5-522](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=528),
[p. 5-526](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=532)
and [p. 5-529](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=535)
describe ZMM alone. Include the YMM forms from the opcode tables
and their m256 or broadcast alternatives. At 256 bits, use two
index bits for PD and Q and three for PS. At 512 bits, use three
and four respectively. See APM Vol. 4 pp. 1368, 1371 and 1373.

<a name="sdm-573"></a>

## Immediate VPERMPD takes its lower four elements from 256 bits

The four lower-half shifts on
[Vol. 2C p. 5-523](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=529)
use `TMP_SRC[256:0]`. Use `TMP_SRC[255:0]` as for VPERMQ.
The extra bit lies outside a YMM source and can never contribute
to the low 64 bits after any legal shift.

<a name="sdm-574"></a>

## VPERMPD intrinsics use double vectors and eight mask bits

[Vol. 2C p. 5-525](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=531)
uses `__mmask16` for the 512-bit VPERMPD operations. Use
`__mmask8` for the eight qwords. The 256-bit entries give the
integer names ending in `_epi64`. Use `_pd` for the immediate
and variable forms, including masked variants. The merge operand
has type `__m256d`. The vector indices have type `__m256i`.
These signatures match the GCC 13 AVX-512 headers.

<a name="sdm-575"></a>

## EVEX.256 VPERMPS loses one index bit in element six

[Vol. 2C p. 5-526](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=532)
uses `SRC1[193:192]` to select output bits 223 through 192.
Use `SRC1[194:192]`, as in the VEX.256 operation. In the
[regression](review-vperm.md) the control byte C6h selected
element six on both hosts. The printed slice would select
element two. Also put the equals sign after (KL, VL) before
listing (8, 256) and (16, 512).

<a name="sdm-576"></a>

## YMM VPERMPS intrinsics use integer indices

The 256-bit permutexvar intrinsic entries on
[Vol. 2C p. 5-528](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=534)
give the index vector type `__m256`. Use `__m256i` followed by
the data vector of type `__m256`, as in the GCC 13 AVX-512VL
header and the 512-bit signatures at the corresponding width.

<a name="sdm-577"></a>

## The VPERMQ length restriction names VPERMPQ

The last paragraph of the description on
[Vol. 2C p. 5-529](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=535)
calls the instruction VPERMPQ. Use VPERMQ. Its VEX.L = 0 and
EVEX.128 encodings both raised #UD on the two review CPUs.

<a name="sdm-578"></a>

## VPERMI2B gets the byte offset from the old destination

The operation on
[Vol. 2C, p. 5-504](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=510)
computes the within-table offset from SRC1. Replace it with
`off := 8 * TMP_DEST[j*8+id:j*8]`. Both the offset and the adjacent
table selector come from the same index byte. SRC1 holds table one.

In the 128-bit [KVM case](../kvm/kvm-tests-avx-perm.cpp)
`62 F2 75 08 75 C2`, XMM0 starts with EFh and XMM1 contains
41h through 50h. Both CPUs select byte 15 of XMM1, giving 50h.
The printed operation would select byte 1 and give 42h.

<a name="sdm-579"></a>

## VPERMT2D and VPERMT2PS use the old destination for table one

The Dword/PS paragraph on
[Vol. 2C, p. 5-536](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=542)
calls table one the first source. The introduction on that page
uses first source for the index vector in operand 2. Identify table
one as the original destination, consistent with TMP_DEST on
[p. 5-537](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=543).
The [two-table tests](review-vpermi2.md#two-table-permutations)
check each possible index with distinct values in the two registers.

<a name="sdm-580"></a>

## Separate broadcast selection from memory access in VPERMI2 and VPERMT2

The descriptions on Vol. 2C
[pp. 5-506](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=512)
and [5-536](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=542)
can suggest that the table select bit gates the broadcast read.
Clarify that EVEX.b with a memory operand selects a single dword
or qword read. Each index controls whether the output takes that
value. Under type E4NF both hosts take #PF on an unmapped broadcast
even when all indices select table one or the writemask is empty.

<a name="sdm-581"></a>

## Describe both source forms and element sizes for VPEXPANDB and VPEXPANDW

The description on
[Vol. 2C, p. 5-541](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=547)
limits the source to memory, then discusses byte data alone.
Both instructions accept either a vector register or memory. They
consume one byte or one word respectively for each selected output.
Both CPUs complete the ZMM word form with one active lane and only
two mapped bytes, and fault with only one mapped byte.
On [p. 5-543](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=549),
label the byte intrinsic rows VPEXPANDB instead of VPEXPAND.

<a name="sdm-582"></a>

## VPEXPANDD and VPEXPANDQ also support XMM and YMM operands

The descriptions on Vol. 2C
[pp. 5-544](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=550)
and [5-546](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=552)
restrict register operands to ZMM and refer to fewer than eight
elements when describing a partial vector. Use the VL-sized
registers in the opcode rows and compare the number of selected
elements with KL. For example, the ZMM dword form still has eight
unselected lanes when k1 is 00FFh. Both hosts accept every listed
length and read exactly the selected count.

<a name="sdm-583"></a>

## Use const pointers for the VPEXPANDD and VPEXPANDQ load intrinsics

The `expandloadu` signatures on Vol. 2C
[pp. 5-545](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=551)
and [5-547](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=553)
take `void *`. Use `const void *` as for the corresponding byte
and word loads on p. 5-543. GCC's `avx512fintrin.h` and
`avx512vlintrin.h` declare the pointed-to data const at all widths.

<a name="sdm-588"></a>

## VPGATHERQQ clears part of its own result in the operation

The EVEX operation on
[Vol. 2C p. 5-560](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=566)
pairs KL of 2, 4 or 8 with VL of 64, 128 or 256. The final clear
from VL upward would erase the upper half of the qwords just
loaded. Use VL of 128, 256 or 512 respectively, as in the opcode
table and VGATHERQPD. Both CPUs preserved the full result.

<a name="sdm-589"></a>

## VPGATHERQD gathers dwords

[Vol. 2C p. 5-551](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=557)
describes gathering two or four qwords with qword indices and
clearing 128 or 256 high bits. The **indices** are qwords. The
data elements are dwords. The result occupies 64 or 128 low bits,
with all higher bits cleared on completion. The length-specific
notes at the foot of the same page and the operations agree.

<a name="sdm-590"></a>

## VPGATHERDQ index and mask registers

As in VGATHERDPD,
[Vol. 2C p. 5-555](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=561)
places the dword indices in the lower half of the vector mask.
The first two or four dwords come from the VSIB index register.
Each qword sign bit in the separate vector mask selects one
memory access.

<a name="sdm-591"></a>

## EVEX integer gather descriptions assume the longest form

[Vol. 2C p. 5-548](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=554)
describes 16 or 8 elements with a ZMM index. The counts are
4/8/16 for DD and 2/4/8 for DQ. Even the longest DQ uses a YMM
index. Likewise the eight locations on
[p. 5-559](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=565)
apply only at VL 512. QD and QQ use two or four locations at
VL 128 or 256, before masking.

<a name="sdm-592"></a>

## EVEX integer gather intrinsic spellings

The VPGATHERDQ declarations on
[Vol. 2C p. 5-550](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=556)
include `i32logather`. The corresponding GCC 14 AVX512F and
AVX512VL headers use `i32gather`. Likewise on
[p. 5-561](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=567)
the VPGATHERQD forms use `i64gather_epi32` without a final
`lo`. The 128- and 256-bit EVEX QD and QQ forms use the
`_mm_mmask_` or `_mm256_mmask_` prefix for their opmask,
distinguishing them from VEX vector-mask forms.

<a name="sdm-594"></a>

## VPLZCNTD and VPLZCNTQ need an explicit broadcast source in the loops

The [description on p. 5-562](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=568)
allows a single dword or qword in memory. Both [loops on p. 5-563](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=569)
index `SRC[i+temp-1]` using the destination element offset. This works if
`SRC` already denotes the replicated vector. With a single dword of 1,
both the Xeon and Ryzen produced 31 in every YMM lane.

**Suggested correction.** Define `SRC` as the replicated scalar for
memory broadcast, or use zero as the source element offset in that case.

<a name="sdm-595"></a>

## VPMADD52HUQ and VPMADD52LUQ need encoding-specific operand descriptions

The descriptions of [VPMADD52HUQ, p. 5-565](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=571)
and [VPMADD52LUQ, p. 5-568](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=574)
include ZMM, m64 broadcast and conditional writes under k1 without
specifying the encoding. The same pages list VEX rows with XMM or YMM
operands and ordinary vector memory only. The VEX loops update every
element.

**Suggested correction.** Qualify all three features as EVEX options
and describe the unmasked VEX forms separately.

<a name="sdm-596"></a>

## The VPMADD52 operations drop the width from the VEX mnemonics

The VEX headings on [p. 5-566](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=572)
and [p. 5-569](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=575)
use `VPMADDHUQ` and `VPMADDLUQ`. Their upper-bit clears start at
`MAXVL`, one bit beyond the register. In each EVEX loop the
non-broadcast assignment of `tsrc2` lacks a closing parenthesis.

**Suggested correction.** Use `VPMADD52HUQ` and `VPMADD52LUQ`, clear
`srcdest[MAXVL-1:VL]`, and close `ZeroExtend64(src2[i+51:i])`.

<a name="sdm-597"></a>

## The merging VPMADD52 intrinsics have an extra argument

The intrinsic lists on [p. 5-566](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=572)
and [p. 5-569](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=575)
give separate merge and accumulator arguments for all six
`_mask_madd52hi_epu64` and `_mask_madd52lo_epu64` variants.
The destination supplies both values. GCC 13.3 rejected all six
five-argument calls and emitted the corresponding masked instruction
for each four-argument call.

**Suggested correction.** Use `(a, k, b, c)` at each width, with `a`
serving as both accumulator and merge source.

<a name="sdm-598"></a>

## VPMASKMOVD and VPMASKMOVQ loads split elements at the wrong bits

The [load operations on p. 5-572](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=578)
assign only bits 127:97 to the final XMM dword. The last two YMM
qwords occupy 195:128 and 255:196, giving widths of 68 and 60 bits.
On both the Xeon and Ryzen, enabling only dword 3 loaded `65432101h`
including bit 96. Enabling qwords 2 and 3 loaded `1111222233334444h`
and `5555666677778889h` with the final qword starting at bit 192.

**Suggested correction.** Use 127:96, 191:128 and 255:192 respectively,
as in the corresponding stores.

<a name="sdm-599"></a>

## VPMASKMOV integer intrinsics list floating-point inputs and a malformed pointer

The [intrinsic list on p. 5-573](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=579)
uses `__m256d` for the data of `_mm256_maskstore_epi64` and `__m128`
for `_mm_maskstore_epi32`. GCC 13.3 rejected both types and emitted
VPMASKMOVQ and VPMASKMOVD with integer inputs. The pointer for
`_mm_maskload_epi64` is printed as `__int cont *`.

**Suggested correction.** Use `__m256i` and `__m128i` for the stores
and `__int64 const *` for the load.

<a name="sdm-600"></a>

## The vector-to-mask intrinsic list adds a letter to every mnemonic

All twelve labels on [Vol. 2C, p. 5-576](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=582)
start with `VPMPOV`. The opcodes on p. 5-574 and operations on
p. 5-575 use `VPMOVB2M`, `VPMOVW2M`, `VPMOVD2M` and `VPMOVQ2M`.

<a name="sdm-601"></a>

## Two 512-bit mask expansion intrinsics swap their input widths

[Page 5-587](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=593)
gives `_mm512_movm_epi32` an eight-bit mask and `_mm512_movm_epi64`
a sixteen-bit mask. The lane counts on p. 5-586 and both CPUs
require the opposite widths. GCC's `avx512dqintrin.h` declares
`__mmask16` for the sixteen doublewords and `__mmask8` for the
eight quadwords.

<a name="sdm-602"></a>

## The short VPMOVQB forms clear the destination above 16 or 32 bits

The description on [p. 5-589](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=595)
mentions only the zeroing above bit 63. That accounts for the
512-bit source. For 128- and 256-bit sources the first cleared
bit is 16 and 32 respectively, including when the mask selects
no elements and the low bytes merge. Both hosts follow the
pseudocode's VL/8 boundary for all three conversions. A memory
destination has only the reduced width.

<a name="sdm-603"></a>

## The VPMOVQD description uses the quadword-to-word mnemonics

The first paragraph on [p. 5-593](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=599)
names `VPMOVQW`, `VPMOVSQW` and `VPMOVUSQW` while describing
doubleword results. The opcode table on p. 5-592 and the operations
use `VPMOVQD`, `VPMOVSQD` and `VPMOVUSQD`. The separate word-result
family starts on p. 5-596.

<a name="sdm-612"></a>

## VPMULTISHIFTQB needs both features at 256 bits

In the 256-bit row of
[Vol. 2C, p. 5-604](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=610),
insert AND between AVX512VL and AVX512_VBMI, as in the 128-bit
row. APM Vol. 4 p. 1533 also lists both. The AVX10.1 alternative
is separate. The [feature tests](../system-emu/tests/test-basic.cpp)
disable VL for the YMM form.

<a name="sdm-613"></a>

## VPMULTISHIFTQB clears upper bits using a bit range

The final assignment on
[p. 5-605](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=611)
applies MAX_VL and VL to a qword-indexed destination. Both
quantities count bits. Use `DEST[MAX_VL-1:VL] := 0` or index
qwords from VL/64 through MAX_VL/64 − 1. In the XMM form both
hosts clear qwords 2–7 even when masked-off bytes in qwords
0–1 merge with the old destination.

<a name="sdm-614"></a>

## VPOPCNTQ broadcasts a qword

All three VPOPCNTQ descriptions on
[p. 5-606](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=612)
say m32bcst. Change these to m64bcst, as in the operand column
and the [qword operation](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=614).
Both CPUs count 32 bits in FFFFFFFF00000000h. With the first
seven bytes mapped and the eighth unmapped, an active broadcast
faults on both. See the [page boundary cases](../kvm/kvm-tests-avx-shift.cpp).

<a name="sdm-615"></a>

## Immediate packed rotates encode the destination in EVEX

The A rows for
[VPROLD/Q](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=616)
and [VPRORD/Q](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=620)
label the destination VEX.vvvv. These are EVEX forms. Specify
EVEX.vvvv with EVEX.V′ supplying the high bit in 64-bit mode.
ModR/M.reg holds the opcode extension /1 or /0. In the
[high destination tests](../kvm/kvm-tests-avx-shift.cpp),
both hosts write register 16 with the encoded V′ bit clear,
including with the encoded R and R′ bits clear.

<a name="sdm-616"></a>

## The 512-bit VPROLD description names the wrong source

The description on
[p. 5-610](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=616)
names zmm3. Use zmm2 to agree with the instruction column.
VPROLD takes one data source in ModR/M.r/m and an immediate
count. The adjacent VPROLVD form has a separate count source.

<a name="sdm-617"></a>

## The VPROLVD and VPRORVD feature notes lack an explanation

In the 512-bit variable dword rows on
[p. 5-610](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=616)
and [p. 5-614](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=620)
a superscript 1 follows AVX10.1. Neither entry supplies the
corresponding note. Clarify what it qualifies or remove it.
The AVX512F alternative is unambiguous.

<a name="sdm-618"></a>

## Immediate double shifts concatenate the two explicit sources

The descriptions for
[VPSHLD](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=628)
and [VPSHRD](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=634)
describe concatenating the destination and a source. The active
operation uses operands 2 and 3. With imm8=0 both CPUs copy
operand 2 in all three element widths. The old destination is
an input for merging inactive lanes. The variable shifts on
[p. 5-625](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=631)
and [p. 5-631](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=637)
do concatenate the old destination and operand 2, with operand
3 supplying the count. See the [count and alias cases](../kvm/kvm-tests-avx-shift.cpp).

<a name="sdm-622"></a>

## Scatter faults leave partial stores in memory

The suspension rules on
[Vol. 2C p. 5-619](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=625)
and [p. 5-741](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=747)
refer to a partially updated destination register. Completed
stores update memory and clear the corresponding mask bits.
The source and index vectors stay intact. On p. 5-619, count
elements from the low end of the source vector and describe
the optional higher elements as scattered. The
[restart test](../system-emu/tests/test-basic.cpp) changes a
completed element in memory before retrying the instruction
and checks that it stays changed.

<a name="sdm-623"></a>

## VPSCATTERQQ needs a qword stride and a mask update

The operation on
[Vol. 2C p. 5-620](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=626)
uses `VINDEX[j+63:j]`, advancing one bit per iteration. Use
`VINDEX[i+63:i]` with `i = 64*j` and clear `k1[j]` after
each successful store. The final mask assignment covers only
bits above the active width. VSCATTERQPD on
[p. 5-742](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=748)
includes both steps. Both hosts clear the bits of the completed
stores even on a subsequent page fault.

<a name="sdm-624"></a>

## Use the narrower operand in mixed-width VSCATTER encodings

The table on
[Vol. 2C p. 5-740](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=746)
overstates one operand width in four rows. VSCATTERDPD uses
four dword indices (`vm32x`) at VL=256 and eight (`vm32y`)
at VL=512. VSCATTERQPS uses four dword data elements (`xmm1`)
at VL=256 and eight (`ymm1`) at VL=512. APM Vol. 4 pp. 1732
and 1738 and the integer forms on
[p. 5-618](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=624)
agree on these widths.

<a name="sdm-625"></a>

## Count VSCATTERQPS elements by qword index

The single-precision count in the description on
[Vol. 2C p. 5-741](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=747)
and the VSCATTERQPS loop on
[p. 5-742](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=748)
give 4, 8 and 16 elements. Those counts apply to VSCATTERDPS.
With 64-bit indices, VL=128, 256 and 512 select 2, 4 and 8
elements. Larger counts run past VINDEX. On both CPUs setting
only the bits above these lanes and using an unmapped base
completes without a fault and clears the entire mask.

<a name="sdm-626"></a>

## Correct the VSCATTERDPD and VSCATTERQPS intrinsic types

[Vol. 2C p. 5-743](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=749)
doubles the index width of the 256- and 512-bit
`i32scatter_pd` intrinsics and the data width of the
corresponding `i64scatter_ps` intrinsics. The respective
index types are `__m128i` and `__m256i`. The data types are
`__m128` and `__m256`. These changes apply to both masked and
unmasked declarations, as in GCC's `avx512vlintrin.h` and
`avx512fintrin.h`.

<a name="sdm-627"></a>

## Clarify scatter prefetch elements and VSIB displacements

[Vol. 2D p. 8-36](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=155)
and [p. 8-38](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=157)
include a two-byte displacement despite excluding 16-bit
addresses. VSIB here permits an optional one- or four-byte
displacement. Both descriptions also conflate the integer
indices with the data. Use single- and double-precision
locations and identify the index as a vector register.
The DPD form takes eight dword indices in YMM.

<a name="sdm-628"></a>

## Use the same VL for both QPS scatter prefetch hints

VSCATTERPF0QPS on
[Vol. 2D p. 8-37](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=156)
sets VL to 256. VSCATTERPF1QPS on
[p. 8-39](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=158)
sets VL to 512. Both encodings are EVEX.512 and both operations
use eight qword indices. Use VL=512 for both. The eight single-
precision values account for 256 bits of data.

<a name="sdm-629"></a>

## All scatter stores require a writemask

The eight operations on
[Vol. 2C pp. 5-619–620](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=625)
and [p. 5-742](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=748)
allow a store if no writemask is present. Both descriptions
explicitly reject k0, leaving no such encoding. Test just
`k1[j]` in these loops. The
[scatter cases](../kvm/kvm-tests-avx-special.cpp) verify
#UD with aaa=0 in both modes on AMD and Intel.

<a name="sdm-630"></a>

## Clear the full high qword on an oversized VPSLLVQ shift

[Vol. 2C, p. 5-639](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=645)
clears only bits 127:96 in the VEX.128 case with COUNT_1 at
least 64. Clear bits 127:64. The VEX.256 repeat comments on
this page and on [p. 5-649](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=655)
also call qwords dwords.

On both processors, native `C4 E2 F1 47 C2` with XMM0 initially
all ones, both XMM1 qwords equal to 8000000000000003h and XMM2
counts 1 and 64 produced qwords 6 and 0, low first.

<a name="sdm-631"></a>

## Use complete element counts in EVEX arithmetic right shifts

The VPSRAV pseudocode extracts only four bits for
[words](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=648),
five for [dwords](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=649)
and six for [qwords](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=650).
That makes the sign-fill alternatives unreachable. Use all 16,
32 or 64 bits as an unsigned count. For a broadcast, use the
entire low dword or qword.

On both processors, counts of 16, 32 and 64 in their respective
element widths filled every bit with the sign of the input.
With inputs 8000000000000003h and 3 and counts of 64,
`62 F2 F5 08 46 C2` returned all ones and zero, low first.
The [tests](review-vptest.md#variable-shifts) also check a set
top bit and a zero low byte.

<a name="sdm-632"></a>

## Index the masked VPSRAVD and VPSRAVQ destination

The masked-off branches of [VPSRAVD](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=649)
and [VPSRAVQ](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=650)
refer to bits 31:0 or 63:0 in every iteration. In both merge
and zero cases use `DEST[i+31:i]` or `DEST[i+63:i]`. The
[alternating-mask tests](../kvm/kvm-tests-avx-shift.cpp)
keep element zero active while masking off element one.

<a name="sdm-633"></a>

## Match the VPSRAV broadcast descriptions to their element sizes

[Vol. 2C, p. 5-642](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=648)
groups VPSRAVD and VPSRAVW as accepting broadcast and omits
broadcast from VPSRAVQ. The [opcode table](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=647)
has the correct grouping. Use D/Q for m32bcst and m64bcst and W
for the full-vector-only memory description. Both hosts accepted
the dword and qword broadcasts and raised #UD for the word form
with EVEX.b set.

<a name="sdm-634"></a>

## Include short broadcasts for vector logical shifts

The [VPSLLVD/Q](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=643)
and [VPSRLVD/Q](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=653)
descriptions give a 512-bit broadcast vector. Describe a vector
of the selected length, 128, 256 or 512 bits. On both processors
the short forms could read one count at the end of a page with
only the second destination element active. Moving that count
one byte later caused #PF.

<a name="sdm-635"></a>

## Correct the variable-shift intrinsic labels and widths

* On [p. 5-640](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=646)
  label the four masked 128- and 256-bit `sllv_epi64` intrinsics
  VPSLLVQ. The page labels them VPSLLVD.
* On [p. 5-645](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=651)
  the last VPSRAVW entry duplicates the VPSRAVD name. Use
  `_mm_maskz_srav_epi16`, as in GCC's avx512vlbwintrin.h.
* On [p. 5-650](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=656)
  label `_mm256_srlv_epi32` VPSRLVD. This intrinsic shifts
  eight dwords and is available with AVX2.

<a name="sdm-636"></a>

## Describe all vector lengths for ternary logic

[Vol. 2C, p. 5-652](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=658)
describes 512 indices, a 512-bit result and a ZMM destination.
The [opcode table](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=657)
also lists XMM and YMM forms. Use VL input bits per source, VL
indices and VL result bits, with clearing above VL. Both hosts
accepted all six D/Q forms.

<a name="sdm-637"></a>

## Write a single mask bit for a VPTESTNMD broadcast

[Vol. 2C, p. 5-659](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=665)
assigns a Boolean value to `DEST[i+31:i]` on the broadcast path.
Use `DEST[j]`, as in the full-vector case.

On both processors, native `62 F2 76 59 27 0F` with a dword of 1
at [RDI], ZMM1 alternating 1 and 2, low first, and K1 initially
FFFFFFFFFFFF3333h gave K1 = 2222h. The corresponding VPTESTMD
gave 1111h. The [system test](../system-emu/tests/test-basic.cpp)
checks both outputs.

<a name="sdm-638"></a>

## Describe VPTESTNM as an elementwise zero test of AND

The [opcode descriptions](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=663)
and the start of the [description](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=664)
call the operation bitwise NAND. Testing a bitwise NAND for
nonzero would return one for two inputs of 1. The operation
returns zero in that case. Use an AND followed by an elementwise
zero test, as in the pseudocode and APM Vol. 4 pp. 1655–1662.

<a name="sdm-639"></a>

## Restore two conditional separators in the VPTERNLOG map

In [Vol. 2C, Table 5-2](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=5),
entry 8Dh omits a separator after B and E7h omits one after
orBC. Use `C?B:!A` and `A?orBC:nandBC`, respectively. With
input bytes F0h, CCh and AAh these expressions give 8Dh and
E7h. Evaluating all 256 entries after these two corrections
gave each immediate as the result. The [regression](review-vptest.md#vpternlogd-and-vpternlogq)
checks the same byte pattern at all three vector lengths.

<a name="sdm-640"></a>

## The VRANGESD and VRANGESS opcode columns omit ib

The opcode rows on
[Vol. 2C p. 5-668](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=674)
and [p. 5-671](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=677)
end at `51 /r`. The VRANGESS operand table also lists N/A for
operand four. The syntax and operation use an immediate in both
cases. APM Vol. 4 pp. 1671 and 1673 give `51 /r ib`. On both
processors, with +0 in XMM1 and −0 in XMM2,
`62 F3 75 08 51 C2 04` produced −0 in the low dword of XMM0
and changing the last byte to 05h produced +0. The W1 form
with F5h in place of 75h did the same in the low qword.

**Suggested correction.** Add `ib` after `/r` in both rows and
put imm8 in the fourth operand column for VRANGESS.

<a name="sdm-641"></a>

## Three VRANGEPD intrinsics give a single-precision argument

[Vol. 2C p. 5-664](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=670)
uses `__m512` for the merge operand of `_mm512_mask_range_pd`,
and `__m128` for the first parameters of `_mm_range_pd` and
`_mm_mask_range_pd`. All correspond to packed doubles.

**Suggested correction.** Use `__m512d` and `__m128d` respectively,
as in GCC 13's avx512dqintrin.h and avx512vldqintrin.h.

<a name="sdm-642"></a>

## The scalar VRANGE examples mix scalar and packed notation

The VRANGESD clipping example on
[Vol. 2C p. 5-670](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=676)
calls its result VRANGEPD. The VRANGESS example on
[p. 5-673](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=679)
uses ZMM operands, though the definitions directly below refer to
XMM. The scalar forms compare only the low elements.

**Suggested correction.** Keep VRANGESD throughout the first
example. Use XMM register names throughout the VRANGESS example.

<a name="sdm-643"></a>

## VRANGE immediate bits 7 through 4

The descriptions on
[Vol. 2C p. 5-661](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=667),
[p. 5-665](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=671),
[p. 5-668](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=674)
and [p. 5-671](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=677)
require imm8[7:4] to be zero. The operation only reads bits 3:0.
Both processors accepted F6h and produced the same results and
status as 06h on the tested register operands for all eight forms.

**Question for Intel.** Must software clear these bits for
compatibility with future extensions, or is ignoring them part
of the current architectural definition?

<a name="sdm-646"></a>

## Describe all three vector lengths for VRCP14PD and VRCP14PS

The operand prose for
[VRCP14PD](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=680)
and [VRCP14PS](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=682)
mentions only ZMM registers and 512-bit vectors. Include the XMM
and YMM forms from the opcode and operation tables. Each source
can be a register or memory of the selected vector length, or one
64-bit or 32-bit memory element broadcast to that length. KVM
confirmed each choice on both hosts.

<a name="sdm-647"></a>

## Match the intrinsic prefix to the 256-bit reciprocal operands

The masked 256-bit declarations for
[VRCP14PS](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=683)
and [VRSQRT14PD](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=721)
repeat the 512-bit names. Use `_mm256_mask_rcp14_ps`,
`_mm256_maskz_rcp14_ps`, `_mm256_mask_rsqrt14_pd` and
`_mm256_maskz_rsqrt14_pd`. The 256-bit return and argument types
are already correct.

<a name="sdm-648"></a>

## Use equality for the infinite inputs in Table 5-26

[Table 5-26 for VRCPPH and VRCPSH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=688)
lists `X > +∞` and `X < −∞` for the two zero results. Both conditions
are impossible. Use equality in each row. The Xeon returned 0000H
for 7C00H and 8000H for FC00H for packed and scalar instructions.

<a name="sdm-649"></a>

## Qualify the relative error bound for subnormal FP16 reciprocals

The stated relative error bound for
[VRCPPH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=688)
and [VRCPSH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=690)
is strictly less than 2^−11 + 2^−14, or 9/16384. A subnormal output
can make that impossible even with a correctly rounded reciprocal.
For x = 64160 (7BD5H), the ideal output is about 261.490274 units
of 2^−24. The nearest value 0105H has relative error 0.001874924.
The Xeon returned 0106H with error 0.001949310. Both exceed the
stated 0.00054931640625.

Across all 65,536 inputs, 1,648 finite nonzero reciprocals on Xeon
exceeded the bound and 24 exactly equaled it. All 1,672 had
subnormal results. For each, even the nearest binary16 value failed
the strict inequality. The counts use the exact product |1 − xy|
for input x and output y. Specify a separate error rule when the
result is subnormal, or say at which step the relative bound holds.

<a name="sdm-650"></a>

## Identify the scalar passthrough register as EVEX.vvvv

The operand tables for
[VRCPSH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=690),
[VRSQRT14SS](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=726)
and [VRSQRTSH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=730)
use VEX.vvvv for operand 2. All three use EVEX.vvvv with the V'
extension in 64-bit mode. Source register 17 supplies the copied
bits independently of the low element from ModR/M.r/m.

<a name="sdm-651"></a>

## Limit the normal reciprocal square root result to positive subnormals

Tables [5-32](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=721),
[5-33](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=723),
[5-34](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=725)
and [5-35](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=727)
give a normal result for any denormal. For VRSQRT14 this applies to
positive subnormals with MXCSR.DAZ clear. A negative subnormal gives
the indefinite quiet NaN with DAZ clear. Setting DAZ changes both
signs to signed zero inputs and hence to signed infinity results.
Both CPUs matched those distinctions. In
[Table 5-36](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=728)
also limit the normal result to positive subnormals. The FP16
instructions ignore DAZ, so the negative case always gives the
indefinite quiet NaN. The column headed “Reset Value” gives results.

<a name="sdm-652"></a>

## Use the EVEX exception class for VRSQRT14PS

The [exception list on p. 5-717](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=723)
refers to Type 4 in Table 2-21. This is an EVEX instruction with
writemasking, dword broadcast and reserved vvvv. Refer to Type E4
in Table 2-51 as for VRSQRT14PD. Both hosts suppressed inactive
memory lanes and rejected encoded vvvv values other than 1111b
before an inaccessible memory operand.

<a name="sdm-653"></a>

## Distinguish the two VRSQRT14 scalar sources

The descriptions of
[VRSQRT14SD](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=724)
and [VRSQRT14SS](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=726)
refer to operand 2 as the arithmetic input. The operation uses
SRC2, which is operand 3 in the assembly syntax. Operand 2 supplies
the rest of the low XMM register. An inactive low element still
copies those upper bits.

<a name="sdm-654"></a>

## Read eight bytes for a VRSQRT14SD memory source

The [VRSQRT14SD description](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=724)
allows a 32-bit memory location. Use m64 as in the opcode table and
the low quadword operation. A load at the last eight bytes of a
mapped page completed on both hosts. Moving the address one byte
farther caused #PF, although a 32-bit read would still fit.

<a name="sdm-655"></a>

## Remove packed vector lengths from VRSQRTSH

The [VRSQRTSH operation on p. 5-724](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=730)
sets VL to 128, 256 or 512 and derives a mask length of VL/16.
Those two lines apply to VRSQRTPH. VRSQRTSH ignores valid L'L values, uses
only k1[0], updates one FP16 result and always clears bits above
127. The other 112 XMM bits come from the first source register.

<a name="sdm-658"></a>

## VREDUCEPD broadcasts one double

The description column for all three vector lengths on
[Vol. 2C p. 5-685](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=691)
says m32bcst. The instruction column says m64bcst and the operation
takes SRC[63:0]. Both CPUs agree with an eight-byte load and an
eight-byte compressed-displacement scale for broadcast.

<a name="sdm-659"></a>

## The VREDUCE error bound includes an extra exponent

The descriptions of
[VREDUCEPD](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=691),
[VREDUCEPS](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=697),
[VREDUCESD](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=699)
and [VREDUCESS](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=703)
include the source exponent p in the bounds. With src = 5/16,
p = −2 and M = 1, VREDUCESS returns −3/16 for imm8 = 10h
and 5/16 for imm8 = 11h on both CPUs. The printed bounds
are 1/16 and 1/8 respectively. The step is 2^(−M) regardless
of p. Use the bounds from
[VREDUCEPH](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=694),
at most half a step for nearest and less than one step otherwise.

<a name="sdm-660"></a>

## The VREDUCE helpers omit the infinity case

[ReduceArgumentDP](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=692),
[ReduceArgumentSP](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=698)
and [reduce_fp16](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=695)
check for NaNs, then subtract the rounded source. For either
infinity this would subtract equal infinities and raise invalid.
Tables 5-27 and 5-28 specify +0 for both signs under every rounding
mode. Return +0 before the subtraction in the packed and scalar
operations. The hardware tests include rounding down with invalid
unmasked.

<a name="sdm-661"></a>

## Which step of VREDUCE can report precision?

The [double](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=692),
[single](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=698)
and [half](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=695)
helpers pass SPE to ROUND and apply the same control to subtraction.
AMD APM Vol. 4 pp. 1685–1696 explicitly suppresses precision during
rounding to the fixed-point grid. SPE controls only the subtraction.

VREDUCESS on both CPUs returns −0.5 for 1.5 with imm8 = 0 and MXCSR
= 0F80h, leaving PE clear with precision unmasked. For input 00000001h
and MXCSR = 1F80h, imm8 = 02h and 0Ah both give BF7FFFFFh.
Only 02h sets PE. The scaling in ROUND also needs enough exponent
range to avoid intermediate overflow. Input 7F7FFFFFh and imm8 = F0h
give +0 with MXCSR remaining zero.

<a name="sdm-662"></a>

## Table 5-27 uses an undefined name for round select

The [footnote to Table 5-27](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=692)
uses `imm8.MS1` to choose the rounding source. Figure 5-28 on
the same page identifies this as RS, imm8[2]. Table 5-28 uses
the explicit bit number.

<a name="sdm-663"></a>

## VREDUCESD and VREDUCESS have four operands

The operand encoding tables for
[VREDUCESD](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=699)
and [VREDUCESS](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=703)
show operand 4 as N/A. It is imm8. In the double form the opcode
line also ends after 57 and the mnemonic ends in `imm8/r`. The
opcode should end in `57 /r ib` and the final operand in `imm8`.

<a name="sdm-664"></a>

## VREDUCESH reduces the second source

On [Vol. 2C p. 5-695](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=701)
the description identifies the second operand as the input to
reduce, and the operation header lists a single source. The
instruction row and operation body distinguish two sources.
Operand 2 supplies bits 127:16 through EVEX.vvvv. Operand 3
supplies the FP16 value through ModRM.r/m.

<a name="sdm-665"></a>

## Several VREDUCE intrinsic signatures use the wrong name or mask

The intrinsic lists for
[VREDUCEPD](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=693),
[VREDUCEPS](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=698),
[VREDUCESD](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=700)
and [VREDUCESS](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=704)
give the unmasked forms a `mask_` prefix. The forms with an explicit
SAE argument use `reduce_round_`, for example
`_mm512_reduce_round_pd(a, imm, sae)`. The scalar mask types are
`__mmask8`. Compare the FP16 lists and the declarations in GCC's
`avx512dqintrin.h` and `avx512vldqintrin.h`.

<a name="sdm-666"></a>

## The scaled rounding helpers need a special-case exception rule

The precision tests in the [double](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=706),
[half](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=709)
and [single](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=712)
precision helpers compare the input with the output to decide
whether to set PE. Quieting an SNaN changes its bits. A floating
comparison also treats even a QNaN as unequal to itself.

Limit the inexact test to finite inputs after any DAZ conversion.
With imm8=20h, both processors quieted FP32 and FP64 SNaNs and
set IE alone. A QNaN set neither flag. Xeon gave the same results
for FP16. SPE inhibited PE and left the invalid trap enabled.

<a name="sdm-667"></a>

## VRNDSCALEPD and PS need distinct full and broadcast memory reads

The operations on [p. 5-701](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=707)
and [p. 5-706](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=712)
call BROADCAST64 and BROADCAST32 for every memory operand without
showing the EVEX.b condition. Both CPUs read distinct elements
when b=0 and replicated the first element when b=1. Make this
test explicit as for VRNDSCALEPH on p. 5-704. The PD helper call
also has an extra opening parenthesis and the PS call closes
before the immediate argument.

<a name="sdm-668"></a>

## VRNDSCALEPH rounds the scaled intermediate

The FP16 helper on [p. 5-703](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=709)
assigns the scaled value to `tsrc1`. All four rounding branches
read the undefined `trc1`. Use `tsrc1` in each branch. VRNDSCALESH
calls the same helper on p. 5-711.

<a name="sdm-669"></a>

## VRNDSCALEPS also supports 128- and 256-bit operands

The description on [p. 5-705](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=711)
covers only ZMM and 512-bit memory or broadcast results. Both
hosts also support the two shorter widths in the opcode table.
With AVX512VL, list XMM and YMM inputs and outputs, m128 and
m256 inputs and the corresponding broadcasts from m32.

<a name="sdm-670"></a>

## The XMM VRNDSCALEPS intrinsic takes an XMM input

The unmasked `_mm_roundscale_ps` prototype on
[p. 5-707](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=713)
uses `__m256` for the source. Use `__m128` as in the two masked
variants and GCC's `avx512vlintrin.h`.

<a name="sdm-671"></a>

## The scalar VRNDSCALESD and SS helper calls take imm8

The operations on [p. 5-709](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=715)
and [p. 5-713](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=719)
refer to `Zero_upper_imm`, which is undefined. Pass the complete
eight-bit immediate, including the scale in its upper nibble.
On both processors an input of 1.125 rounded up to 1.25 for
imm8=22h and to 2 for imm8=02h.

<a name="sdm-672"></a>

## The VRNDSCALESS operand table drops the immediate

Operand 4 is N/A on [p. 5-712](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=718).
Use imm8, consistent with the opcode row and the corresponding
VRNDSCALESD table on p. 5-708.

<a name="sdm-673"></a>

## VRNDSCALESH encodes its upper source in EVEX

The operand table on [p. 5-710](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=716)
labels operand 2 VEX.vvvv. The sole encoding is EVEX, and the
source register supplies bits 127:16 even when the low half is
masked off. Use EVEX.vvvv as in the other two scalar forms.

<a name="sdm-674"></a>

## VSCALEFSH preserves tiny results even with FTZ set

[VSCALEFSH, p. 5-736](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=742)
lists the FTZ bit among settings affecting the underflow response.
[VSCALEFPH, p. 5-728](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=734)
omits FTZ. With MXCSR = 9FC0h, both instructions on the Xeon scaled
0400h by 2^-1 to 0200h exactly. Both also scaled 1 by a negative
subnormal exponent to 0.5 with DAZ set.

**Suggested correction.** Remove FTZ from the VSCALEFSH description.
State that these FP16 forms preserve subnormal inputs and results
regardless of DAZ and FTZ.

<a name="sdm-675"></a>

## The finite FP16 overflow result is the largest normal value

[Table 5-40, p. 5-728](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=734)
lists Max-Denormal as the finite alternative to infinity on overflow
for VSCALEFPH and VSCALEFSH. On the Xeon, scaling 7BFFh by 2^1 with
MXCSR = 7F80h returned 7BFFh in both instructions with OE and PE.
The largest subnormal would be 03FFh.

**Suggested correction.** Use Max-normal, as in Tables 5-38 and 5-41.

<a name="sdm-676"></a>

## VSCALEFPH and VSCALEFSH use the EVEX first-source field

The operand tables for [VSCALEFPH, p. 5-728](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=734)
and [VSCALEFSH, p. 5-736](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=742)
label operand 2 as VEX.vvvv. Both forms are EVEX. On the Xeon both
operations used register 18 as the value input in 64-bit mode.

**Suggested correction.** Use EVEX.vvvv with its V′ extension, as for
the corresponding single and double precision forms.

<a name="sdm-677"></a>

## VSCALEF needs signed zeros in the DAZ substitutions

The SCALE helpers on [p. 5-726](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=732),
[p. 5-732](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=738),
[p. 5-734](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=740)
and [p. 5-738](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=744)
replace denormals with 0 when DAZ is set. The sign of SRC1 is
observable. With MXCSR = 9FC0h and both single precision operands
equal to 80000001h, the Xeon and Ryzen returned 80000000h without
raising any flags.

**Suggested correction.** Specify a zero with the sign of the original
operand in each DAZ substitution.

<a name="sdm-678"></a>

## The power of two in VSCALEF is an exact intermediate

The scaling helpers on [p. 5-726](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=732),
[p. 5-729](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=735)
and [p. 5-732](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=738)
use POW inside a multiplication. Evaluating POW in destination
precision can introduce an intermediate overflow or underflow.
Scaling the least positive subnormal by 2^24, 2^149 or 2^1074
respectively returned exactly 1 in binary16, binary32 and binary64,
with only DE set. The Xeon ran all three tests and the Ryzen ran
the latter two.

**Suggested correction.** Specify exact exponent adjustment followed
by a single rounding and range check of the scaled product.

<a name="sdm-679"></a>

## VSCALEF range tables include exact zeros in the underflow condition

The underflow rows of [Table 5-38](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=732),
[Table 5-40](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=734)
and [Table 5-41](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=737)
use only an upper bound on the magnitude. The corresponding
special-value tables give signed zero for zero scaled by a finite
power. On the Xeon, both FP16 forms returned zero for 0 scaled
by 2^1 with MXCSR unchanged at 1F80h.

**Suggested correction.** Restrict these range rows to finite nonzero
inputs to the scaling step and use the exact product magnitude before
rounding. The special-value tables take precedence.

<a name="sdm-680"></a>

## The VSCALEFPH masked zeroing intrinsic is incomplete

[VSCALEFPH, p. 5-730](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=736)
ends the `_mm512_maskz_scalef_round_ph` declaration after `const int`.
The argument list is missing its closing parenthesis. With the
completed four-argument call GCC 13.3 emitted a masked zeroing
VSCALEFPH with embedded rounding.

**Suggested correction.** End the argument list with `const int rounding)`.

<a name="sdm-682"></a>

## SHA512 and SM3 VEX writes also clear the upper bits

The operations for
[VSHA512MSG1 through VSHA512RNDS2](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=750)
and [VSM3MSG1 through VSM3RNDS2](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=761)
in Vol. 2C pp. 5-744–749 and 5-755–760 end after writing the
destination qwords or dwords. Add the implicit upper clear from
[Vol. 2A §2.3.10.1](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=49)
on successful completion, above bit 255 for SHA512 and above bit 127
for SM3. This is a documentation omission inferred from the VEX rule.
Neither [review host](review-vshuf.md) implements these extensions.

<a name="sdm-683"></a>

## The VSHUF block selector is operand 4

[Vol. 2C p. 5-750](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=756)
marks operand 4 as N/A in row A and twice identifies the selector as
operand 3. All eight rows end in `ib`. Operand 3 is the ModR/M r/m
source, followed by operand 4, the immediate byte. The
[tests](review-vshuf.md) vary that byte independently of both sources.

<a name="sdm-684"></a>

## VSHUF selects 128-bit blocks within two vector halves

[Vol. 2C pp. 5-750–751](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=756)
put 256 bits in each double quadword in the 512-bit description.
Each double quadword is 128 bits. The low two blocks come from the
first source and the high two from the second. All four mnemonics
copy bits irrespective of the element type. The following paragraph
lists only 512-bit sources. Include YMM, m256 and the corresponding
broadcast for VL = 256. The operation headings on pp. 5-752–753
for VSHUFF64X2, VSHUFI32X4 and VSHUFI64X2 should also include VL = 256.

<a name="sdm-685"></a>

## The 256-bit VSHUF operations must select from the expanded source

All four operations on
[Vol. 2C pp. 5-751–753](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=757)
build TMP_SRC2, then select the high destination block from SRC2 for
VL = 256. Use `Select2(TMP_SRC2[255:0], imm8[1])`. A scalar memory
operand has no high 128-bit block until broadcast. Both hosts repeated
the scalar across the high block for either bit value in the
[immediate sweep](review-vshuf.md), consistent with APM Vol. 4
pp. 1739, 1741, 1743 and 1745.

<a name="sdm-686"></a>

## The integer block shuffles also reject 128-bit encodings

[Vol. 2C p. 5-754](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=760)
names only VSHUFF32X4 and VSHUFF64X2 in the additional #UD condition
for L’L = 00b. Include VSHUFI32X4 and VSHUFI64X2. APM Vol. 4
pp. 1743 and 1745 explicitly exclude VL = 128. Both hosts raised
#UD before accessing an unmapped source in the
[32-bit and 64-bit tests](review-vshuf.md).

<a name="sdm-687"></a>

## VSHUF intrinsic names and parameter list

[Vol. 2C p. 5-754](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=760)
gives both vector sources of `_mm512_mask_shuffle_i64x2` the name
`b`. Name them `a` and `b` in order. The 256-bit list covers
only I32X4. GCC's `avx512vlintrin.h` also provides the unmasked,
merge and zero forms for F32X4, F64X2 and I64X2.

<a name="sdm-688"></a>

## VSM4KEY4 lists EVEX lengths without an EVEX encoding

[Vol. 2C p. 5-762](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=768)
introduces an EVEX alternative with lengths up to 512 bits.
[Page 5-761](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=767)
defines only VEX.128 and VEX.256, as does VSM4RNDS4 on p. 5-763.
Remove the EVEX alternative or supply its encoding and feature
requirements. The [review](review-vshuf.md) covers only the listed
VEX forms with SM4 absent.

<a name="sdm-692"></a>

## Make the rounding control explicit in VSQRTPH and VSQRTSH

The operations on Vol. 2C
[pp. 5-765](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=771)
and [5-767](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=773)
call SQRT without selecting the rounding control. Use EVEX.RC and
suppress exceptions for register b=1 on ZMM or SH. Otherwise use
MXCSR.RC, including for m16bcst. On a Xeon Platinum 8562Y+, the
square root of FP16 2 was 3DA9h under round-up and 3DA8h in the
other three modes for both SH and PH. The [KVM tests](review-vsub.md#half-precision-arithmetic)
also exercise embedded rounding against a conflicting MXCSR.RC.

<a name="sdm-693"></a>

## VSQRTSH, VSUBPH and VSUBSH use EVEX.vvvv with the V' extension

The operand 2 entries on Vol. 2C
[pp. 5-767](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=773),
[5-768](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=774)
and [5-770](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=776)
say VEX.vvvv. As in [SDM-372](#sdm-372), identify the EVEX field
and its V' extension. The [64-bit tests](../kvm/kvm-tests-avx-fp16.cpp)
distinguish registers 1 and 17 both as the minuend for subtraction
and as the source of bits 127:16 for scalar square root.

<a name="sdm-694"></a>

## The memory form of VSUBPH rounds under MXCSR.RC

The register operation on
[Vol. 2C, p. 5-768](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=774)
selects a rounding mode. The memory loop on
[p. 5-769](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=775)
omits that step. Add `SET_RM(MXCSR.RC)` before the loop, including
when EVEX.b specifies a broadcast. On the Xeon, 1 minus 2⁻¹²
gave 3C00h under nearest-even and round-up, and 3BFFh under
round-down and truncation, for both m512 and m16bcst.

<a name="sdm-695"></a>

## VTESTPD also requires VEX.W=0

The VTESTPD paragraph on
[Vol. 2C, p. 5-771](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=777)
names VTESTPS in its final sentence. Change that occurrence to
VTESTPD. Both opcode rows require W0 and both CPUs raise #UD for
W1 even when the memory source would fault.

<a name="sdm-696"></a>

## VTESTPS uses sign bits 159 and 223 in the upper half of YMM

Both VEX.256 VTESTPS tests on
[Vol. 2C, p. 5-772](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=778)
use bits 160 and 224 in place of 159 and 223. Use positions
`32*i+31` for i from 0 through 7 in both the ZF and CF reductions.

The [single-bit tests](../kvm/kvm-tests-avx-vex.cpp) set one
of these positions in the second operand. With that same bit set
in the first operand, both CPUs clear ZF for 159 and 223 and set
it for 160 and 224. Clearing the first operand gives the same
distinction for CF.

<a name="sdm-697"></a>

## Both arguments of _mm256_testnzc_ps are 256 bits

The declaration on
[Vol. 2C, p. 5-773](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=779)
gives the second argument type as `__m128`. Change it to `__m256`,
consistent with the opcode, the other two 256-bit PS declarations
and GCC's `avxintrin.h`. A sign bit in the high half of either
operand can affect the result.

<a name="sdm-698"></a>

## VUCOMISH reads its first operand and compares against VCOMISH

The operand table on
[Vol. 2C, p. 5-774](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=780)
marks ModRM:reg as written. Mark it read. The operation updates
EFLAGS and leaves both input registers unchanged. The invalid-operation
discussion also switches from VCOMISH to COMISS. Refer to VCOMISH
consistently when contrasting signaling and quiet NaNs with VUCOMISH.
The [Xeon tests](review-vsub.md#vucomish) check both NaN classes
with the invalid exception unmasked.

<a name="sdm-702"></a>

## Chapter 6 refers to the wrong volume for the V instructions

[Vol. 2D §6.1](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=3)
locates Chapter 5 in Vol. 2D. It is in
[Vol. 2C](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=1).
Both the chapter opener and the following WAIT/FWAIT page
carry the printed number 6-1.

<a name="sdm-703"></a>

## WAIT/FWAIT can deliver a pending #MF

[Vol. 2D p. 6-1](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=4)
lists #NM and #UD and says there are no floating-point exceptions.
The operation checks for a pending exception. While WAIT creates
no new arithmetic exception, it can take #MF at its own IP with
CR0.NE set. See [Vol. 3A pp. 7-51–52](https://cdrdv2-public.intel.com/929359/253668-093-sdm-vol-3a.pdf#page=253)
and AMD APM Vol. 5 p. 321. Both CPUs took #MF after an unmasked
0/0 in 64-bit, compatibility, protected 16-bit and VM86 code.
The exception lists should distinguish delivery from generation.

<a name="sdm-704"></a>

## WBINVD and WBNOINVD with LOCK in VM86

The VM86 exception lists on
[Vol. 2D p. 6-3](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=6)
and [p. 6-4](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=7)
give only #GP(0). Both CPUs raised #GP(0) for 0F 09 and F3 0F 09
in VM86, but #UD for both with F0 prepended. Include the LOCK
exception as in the protected-mode lists.

<a name="sdm-705"></a>

## WBNOINVD external write-back in the operation

The opcode table and description on
[Vol. 2D p. 6-4](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=7)
describe initiating external write-back and continuing without
waiting for it. The operation shows only internal write-back
before continuing. Should it also show the external write-back
signal as in [WBINVD on p. 6-2](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=5),
omitting the two invalidation steps?

<a name="sdm-710"></a>

## Align the WRMSR canonical-address list with Volume 3A

[Vol. 2D, p. 6-9](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=12)
names seven MSRs in its noncanonical-address #GP conditions.
[Vol. 3A §4.5.3](https://cdrdv2-public.intel.com/929359/253668-093-sdm-vol-3a.pdf#page=110)
also includes, among others, IA32_INTERRUPT_SSP_TABLE_ADDR,
IA32_PL0_SSP through IA32_PL3_SSP and the IA32_RTIT_ADDR
pairs. The [WRMSRNS exception table](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=16)
lists these additional registers. Please use the same list for
WRMSR or refer to §4.5.3. Section 4.5 explicitly assigns the
same canonicality checks to WRMSR, WRMSRLIST and WRMSRNS.

<a name="sdm-711"></a>

## Clarify WRMSRLIST alignment when RCX is zero

The [64-bit #GP conditions](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=14)
require RSI and RDI to be eight-byte aligned. The operation on
the same page starts with the RCX test and omits the alignment
check. Does a misaligned table pointer cause #GP even when
RCX is zero? Please place the check relative to the first RCX
test, as for the [corresponding RDMSRLIST question](#sdm-267).
Neither guest enumerated MSRLIST.

<a name="sdm-712"></a>

## Specify #UD for an unavailable implicit WRMSRNS

The [opcode table](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=15)
and [Vol. 3A §2.8.10](https://cdrdv2-public.intel.com/929359/253668-093-sdm-vol-3a.pdf#page=87)
give a separate CPUID feature for each form. The
[exception tables](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=16)
specify #UD for the [missing immediate feature](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=17)
but omit the case of the implicit form with CPUID.7.1:EAX[19]
clear. In virtual-8086 mode they give #GP(0) for the implicit
form without qualifying it by feature support.

[Both guests](review-wrmsr.md#wrmsrns) had this bit clear and
raised #UD on `0F 01 C6`, including virtual-8086 mode and
protected 16-bit code at CPL 3. Please distinguish the absent
feature from the privilege check on a supporting processor.

<a name="sdm-713"></a>

## Correct the instruction name in the WRMSRNS ordering example

The performance-monitoring discussion on
[Vol. 2D, p. 6-12](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=15)
refers to stores issued before WRMSRMS. Use WRMSRNS there.

<a name="sdm-720"></a>

## Specify eight-byte alignment for WRSSQ and WRUSSQ in the #GP tables

The [WRSS operation](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=20)
and [WRUSS operation](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=22)
check the low three bits of the linear address for a qword store.
The 64-bit mode #GP entries for
[WRSS](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=21)
and [WRUSS](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=23)
give only a four-byte alignment condition. Please distinguish dword
and qword stores so that an address congruent to 4 modulo 8 is
covered for WRSSQ and WRUSSQ.

<a name="sdm-721"></a>

## Check the compatibility-mode exception tables for WRSS and WRUSS

[WRSS, p. 6-18](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=21)
lists only #UD and #PF in compatibility mode. Where is the #GP
for an unaligned dword destination specified in the operation?
[WRUSS, p. 6-20](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=23)
lists noncanonical addresses under #GP and #SS in compatibility
mode, where linear addresses are limited to 32 bits. Please clarify
which segment-limit, null-selector and segment-write checks from
the protected-mode tables apply to each instruction.

<a name="sdm-722"></a>

## Update the HLE lock requirements reference

[XACQUIRE/XRELEASE, p. 6-23](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=26)
refers to Vol. 1 §16.3.3. The requirements are now in
[Vol. 1 §17.3.3](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=406).

<a name="sdm-723"></a>

## Update both TSX load-tracking references to Chapter 17

[XRESLDTRK, p. 6-48](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=51)
and [XSUSLDTRK, p. 6-72](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=75)
refer to Chapter 16 of Vol. 1 for TSX programming. In revision
093 this is [Chapter 17](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=403).

<a name="sdm-724"></a>

## Clarify RTM and XTEST decoding when TSX enumeration is suppressed

The #UD conditions for
[XABORT](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=25),
[XBEGIN](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=33)
and [XEND](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=38)
specify a clear CPUID.7.0:EBX[11] (RTM).
[XTEST](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=76)
specifies #UD when both RTM and EBX[4] (HLE) are clear. See also
[Vol. 1 §§17.3.1.2–3](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=405).

On the [review Xeon](review-wrss.md#rtm-and-xtest), native CPL 3
code observed EBX = F3BFB7EFh and EDX = FFDD4432h at CPUID.7.0.
RTM, HLE and EDX[11] (RTM_ALWAYS_ABORT) were all clear.
XABORT completed, both XBEGIN forms went to the fallback with
EAX = 0, XEND raised #GP and XTEST set ZF. KVM produced the
same outcomes. Can the exception descriptions distinguish a
processor lacking the instructions from configurations in which
enumeration is suppressed and transactions always abort? The
probe did not read IA32_TSX_CTRL.

<a name="sdm-725"></a>

## Complete the word “page” in the WRUSS description

The first sentence of [WRUSS, p. 6-19](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=22)
ends in “pag.” Please use “page.”

<a name="sdm-730"></a>

## Mark both XCHG operands as read and written

The MR row on [p. 6-32](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=35)
marks the ModR/M register field as read-only. The RM row marks it as
write-only and the r/m field as read-only. Both operands are read and
written in both rows. Reversing the spelling keeps the same bytes and
the same exchange. The #UD entries on [p. 6-33](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=36)
could likewise refer to the absence of a memory operand with LOCK.
Referring to the destination is ambiguous when the memory operand
comes second. Both hosts accepted `F0 66 87 3F` and exchanged DI with
the word at the original address. They raised #UD on `F0 87 C8`.
See also [the locking protocol](#sdm-114).

<a name="sdm-731"></a>

## Select the XLAT base by address size

The opcode table on [p. 6-38](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=41)
lists only (E)BX for plain D7 and gives RBX its own REX.W row.
Could the table follow the operation on the same page and use BX,
EBX or RBX according to address size for either spelling? Operand
size is ignored, as [AMD APM Vol. 3, p. 372](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=1699)
also explains. With bit 60 set in RBX and a mapped table in the low
4 GiB, both 64-bit guests raised #GP on `D7` and loaded the expected
byte on `67 48 D7`.

<a name="sdm-732"></a>

## Include the broadcast source in the VXORPD and VXORPS descriptions

The descriptions on [p. 6-42](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=45)
and [p. 6-45](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=48)
list registers and full-width memory as the second source. Add the
EVEX broadcast alternative at each vector length. The opcode tables
and operations already specify m64bcst for PD and m32bcst for PS.
Both hosts matched the broadcast with alternating enabled lanes.
With an unmapped source, enabling only the last lane raised #PF and
a mask with only bits above the vector length set suppressed the read.

<a name="sdm-733"></a>

## Supply both inputs to the masked VXORPD and VXORPS intrinsics

The six masked signatures on [p. 6-43](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=46)
and the six on [p. 6-47](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=50)
are each one vector argument short. The merging variants take
`(src, k, a, b)` and the zeroing variants take `(k, a, b)` at all
three lengths. The merge source supplies disabled elements. GCC
13.3 with `-mavx512dq -mavx512vl -fsyntax-only` diagnosed too few
arguments in all twelve calls using the printed arities and accepted
all twelve with the additional vector.

<a name="sdm-740"></a>

## Show the ECX = 1 result in the XGETBV operation

[Vol. 2D, p. 6-36](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=39)
assigns XCR[ECX] to EDX:EAX in the operation. Its description
gives ECX = 1 a different meaning on a processor with XGETBV1.
Please show the intersection of XCR0 and XINUSE for this case,
including the non-reset MXCSR rule from
[Vol. 1 §13.6](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=338).
The [XSETBV description](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=73)
identifies XCR0 as the only supported extended control register.

<a name="sdm-741"></a>

## Separate the compacted format flag from the component masks

The #GP tables for
[XRSTOR](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=55)
and [XRSTORS](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=59)
compare XCOMP_BV against the enabled components without limiting
that check to bits 62:0. Bit 63 must be one for a compacted image
even though no such component can be enabled.
[Vol. 1 §13.8.2](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=340)
and [§13.12](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=345)
give the correct range for that check. Both sections then compare
XSTATE_BV, explicitly including bit 63, against XCOMP_BV. Please
specify that XSTATE_BV[63] must be zero. With an empty request
and only XCOMP_BV[63] set, XRSTOR and XRSTORS completed on a
Xeon Platinum 8562Y+ under KVM. Setting XSTATE_BV[63] as well
caused #GP(0) on both instructions.

<a name="sdm-742"></a>

## Apply component alignment when stepping through a compacted image

The loops for [XRSTOR](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=54),
[XRSTORS](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=58),
[XSAVEC](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=65)
and [XSAVES](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=71)
advance NEXT_FEATURE_OFFSET by the component size. They omit the
rounding required by [Vol. 1 §13.4.3](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=329).
For each component present in the layout, round the offset up to
a multiple of 64 when CPUID.0DH.i:ECX[1] is set. Do this before
the conditional transfer, even when the transfer can be skipped.

<a name="sdm-743"></a>

## Correct the register range for Hi16_ZMM initialization

[Vol. 1 §13.6](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=338)
gives the range ZMM31–ZMM31 for the registers preserved outside
64-bit mode. [Section 13.5.5](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=332)
gives ZMM16–ZMM31. Please use that range in §13.6 as well.
A compatibility-mode XRSTOR with RFBM[7] set preserved all
sixteen registers on a Xeon Platinum 8562Y+ under KVM, with
XSTATE_BV[7] both clear and set.

<a name="sdm-744"></a>

## Name XSAVES in its SSE optimization footnote

[Vol. 2D, p. 6-67, footnote 1](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=70)
calls the instruction XSAVEC when explaining the modified-state
optimization for XSAVES. Please change this occurrence to XSAVES.

<a name="sdm-745"></a>

## Include the AVX-512 and AMX dependencies in XSETBV exceptions

The [XSETBV #GP table](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=73)
covers reserved bits, the x87 requirement and the AVX dependency
on SSE. [Vol. 1 §13.3](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=325)
also requires the AVX-512 components to be enabled together and
with AVX. [The following page](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=326)
requires both AMX components to be enabled together. Please
reference those #GP conditions in the exception table. On a
Xeon Platinum 8562Y+ with AVX-512 enabled in guest CPUID, a
write of 27h to XCR0 caused #GP(0) under KVM.

<a name="sdm-746"></a>

## Correct the XRSTOR_INFO description for unprivileged XRSTOR

[Vol. 1 §13.8.3](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=341)
adds a parenthetical zero after CPL and contrasts standard XRSTOR
with compacted XRSTORS. XRSTOR can execute at CPL 3 and supports
both formats. Please remove the zero and name XRSTOR in the
compacted case, as in the [Vol. 2D operation](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=55).
The supervisor instruction has a separate description in §13.12.

<a name="sdm-747"></a>

## Clarify XINUSE[7] after restoring Hi16_ZMM in compatibility mode

[Vol. 1 §13.8.3](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=341)
and [§13.12](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=346)
say that requesting a component present in the image sets its
XINUSE bit. [Section 13.6](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=338)
describes Hi16_ZMM as always in its initial configuration outside
64-bit mode. On a Xeon Platinum 8562Y+ under KVM, compatibility-mode
XRSTOR with RFBM = XSTATE_BV = 80h followed by XGETBV with ECX = 1
returned EAX[7] clear, with XCR0[7] set. This occurred with both
image formats and with XRSTORS. Should the tracking rule exclude
component 7 outside 64-bit mode?

<a name="sdm-752"></a>

## PREFETCHWT1 cannot affect every flag

[Vol. 2D p. 8-2](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=121)
says all flags are affected, but describes a hint that has no
effect on program behavior and can be skipped. The operation
assigns no flags. Specify no flags affected, as for PREFETCHW.
Both test CPUs preserve the flags for `0F 0D /2`. Neither
advertises PREFETCHWT1, so the measurements establish only
the behavior of the fallback encoding.

<a name="sdm-753"></a>

## Both four-step FMA helpers copy the wrong temporary

In NFMA_PS on
[Vol. 2D p. 8-5](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=124)
and NFMA_SS on
[p. 8-6](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=125),
the accumulator initialized from the destination and updated
throughout the four steps is `tmpdest`. Copy that same temporary
back at the end. The `tmpdst` named in the assignment is never
defined.

<a name="sdm-754"></a>

## Qualify the exact integer cases for VEXP2

Tables 8-1 and 8-2 on
[Vol. 2D p. 8-9](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=128)
and [p. 8-11](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=130)
mark the result for an integral input N as exact. Limit that
statement to normal finite results. In single precision,
N = −127 produces a subnormal power of two that the description
requires flushing to zero. N = 128 overflows. The corresponding
examples for double precision are −1023 and 1024.

<a name="sdm-755"></a>

## Clarify gather prefetch elements and VSIB displacements

[Vol. 2D p. 8-12](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=131)
and [p. 8-14](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=133)
list an optional two-byte displacement despite forbidding
16-bit addressing. VSIB permits displacement widths of one or
four bytes here. The dword and qword integers are indices into
single- or double-precision data. The index register can be
YMM for both DPD hints, whose opcode rows specify `vm32y`.
The [scatter prefetch entries](#sdm-627) have the same problem.

<a name="sdm-756"></a>

## Remove the unpaired loop endings from scalar AVX512ER operations

VRCP28SD and VRCP28SS on
[Vol. 2D p. 8-22](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=141)
and [p. 8-26](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=145)
and VRSQRT28SD and VRSQRT28SS on
[p. 8-30](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=149)
and [p. 8-34](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=153)
each have an `ENDFOR` without a matching loop. They compute
one low element from SRC2. Use that name in the two square
root expressions where the operation currently says SRC.
The upper part of the XMM result comes from SRC1 independently
of mask bit zero.

<a name="sdm-757"></a>

## Supply the result type of the unmasked VRCP28PS intrinsic

[Vol. 2D p. 8-25](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=144)
omits the return type of `_mm512_rcp28_round_ps`. Like the two
masked forms on that page, it returns `__m512`.

<a name="sdm-758"></a>

## Include negative arguments in the invalid cases for VRSQRT28

The exception summaries on
[Vol. 2D p. 8-29](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=148),
[p. 8-31](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=150),
[p. 8-33](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=152)
and [p. 8-35](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=154)
mention only signaling NaNs for invalid operation. Each
description also specifies invalid for negative normal inputs
and negative infinity. Qualify the negative rows of Tables
8-7 through 8-10 accordingly. The more specific rule for
negative subnormals gives negative infinity and divide-by-zero,
as for negative zero.

<a name="sdm-764"></a>

## VMXON has a nine-bit opcode byte in Table B-40

[Vol. 2D, p. B-113](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=301)
prints `000011111` between F3H and C7H. The
[VMXON instruction entry, Vol. 3C, p. 33-28](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=208)
gives F3 0F C7 /6.

**Suggested correction.** Change the second group to `00001111`.

<a name="sdm-765"></a>

## Table B-40 lists 32-bit memory operands for VMCS pointers

[Vol. 2D, pp. B-112–113](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=300)
lists mem32 and mem64 variants of VMCLEAR, VMPTRLD and VMPTRST.
Their entries in Vol. 3C specify an m64 operand in all supported
modes. See [VMCLEAR, p. 33-11](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=191),
[VMPTRLD, p. 33-17](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=197)
and [VMPTRST, p. 33-19](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=199).
IA32_VMX_BASIC[48] can limit the physical address to 32 bits while
the operand still occupies eight bytes.

**Suggested correction.** Remove the three mem32 rows.

<a name="sdm-766"></a>

## INVEPT does not check the upper half of the descriptor in Operation

[Vol. 3C, Figure 33-1, p. 33-3](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=183)
marks descriptor bits 127:64 reserved and requires them to be zero.
[Operation, p. 33-4](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=184)
reads the full operand but checks only the EPTP in the low half for
type 1. Type 2 uses neither half after the read.

**Question for Intel.** Does a nonzero upper half cause VMfail for
either invalidation type, or is zero solely a software requirement?

<a name="sdm-779"></a>

## The SGX introduction counts three mnemonics but lists two

[Vol. 3D §37.6, p. 37-3](https://cdrdv2-public.intel.com/929362/332831-093-sdm-vol-3d.pdf#page=5)
counts three mnemonics and lists only ENCLS and ENCLU.
[Chapter 41, p. 41-1](https://cdrdv2-public.intel.com/929362/332831-093-sdm-vol-3d.pdf#page=51)
also covers just these two. The Group 7 map in
[Vol. 2D Table A-6, p. A-18](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=176)
has no ENCLV entry at 0F 01 C0. Should the count in §37.6 be two?

<a name="sdm-780"></a>

## ENCLS assigns two address widths to compatibility mode

[Vol. 3D p. 41-8](https://cdrdv2-public.intel.com/929362/332831-093-sdm-vol-3d.pdf#page=58)
uses OR in both the 32-bit and the 64-bit conditions. With
IA32_EFER.LMA = 1 and CS.L = 0 both hold. The 64-bit condition
should use AND, as in the ENCLU description on
[p. 41-10](https://cdrdv2-public.intel.com/929362/332831-093-sdm-vol-3d.pdf#page=60).

<a name="sdm-781"></a>

## The SGX reference and paging chapter disagree on CR0.PG = 0

[Vol. 3D §42.4, p. 42-2](https://cdrdv2-public.intel.com/929362/332831-093-sdm-vol-3d.pdf#page=182)
exempts EDBGRD and EDBGWR from the paging requirement and gives
#UD for the other leaves when paging is off. The common operations for
[ENCLS, p. 41-9](https://cdrdv2-public.intel.com/929362/332831-093-sdm-vol-3d.pdf#page=59)
and [ENCLU, p. 41-11](https://cdrdv2-public.intel.com/929362/332831-093-sdm-vol-3d.pdf#page=61)
both raise #GP(0) before dispatch, with no exemption. Which exception
applies when all earlier checks pass, and can the two debug leaves run?

<a name="sdm-782"></a>

## ENCLU lists a data segment size check missing from the operation

[Vol. 3D p. 41-11](https://cdrdv2-public.intel.com/929362/332831-093-sdm-vol-3d.pdf#page=61)
lists separate #GP(0) conditions for 16-bit execution and a 16-bit
data segment. The comment mentions both, but the code tests only CS.D
outside 64-bit mode. [Section 42.3.3, p. 42-2](https://cdrdv2-public.intel.com/929362/332831-093-sdm-vol-3d.pdf#page=182)
requires a usable expand-up DS. Is there an additional size check
on DS when CS.D = 1?

<a name="sdm-783"></a>

## Two ENCLU exception entries name ENCLS

[Vol. 3D p. 41-11](https://cdrdv2-public.intel.com/929362/332831-093-sdm-vol-3d.pdf#page=61)
names ENCLS under both real-address and virtual-8086 mode exceptions
for ENCLU. Both names should read ENCLU. The #UD result agrees with
the CR0.PE and RFLAGS.VM checks on the preceding page.

<a name="sdm-787"></a>

## FFREE opcode range in the description of DF C0–C7

[Vol. 3B §25.18.9, p. 25-15](https://cdrdv2-public.intel.com/929360/253669-093-sdm-vol-3b.pdf#page=463)
describes DF C0–C7 as FFREE followed by a pop and gives DD C0–D7
as the FFREE range. [FFREE, p. 3-339](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=457)
uses DD C0+i for the eight registers. DD C8–CF selects FXCH under
the same §25.18.9 and DD D0–D7 selects [FST, p. 3-386](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=504).

**Suggested correction.** Change the upper bound of the FFREE
range to DD C7. The [compatibility tests](../kvm/kvm-tests-x87-compat.cpp)
check all eight DF C0+i and DD C8+i encodings on both CPUs.

<a name="sdm-788"></a>

## Group 16 omits the instruction prefetch hints

[Vol. 2D Table A-6, p. A-20](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=178)
groups 0F 18 memory forms /4 through /7 under Reserved NOP.
[PREFETCHh, pp. 4-414–415](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=422)
assigns /6 to PREFETCHIT1 and /7 to PREFETCHIT0 for RIP-relative
addressing in 64-bit mode with PREFETCHI available.

**Suggested correction.** Mark these two assignments in Group 16
and refer to the instruction page for the no-op fallback.
See also [SDM-223](#sdm-223) on the mode column.

<a name="sdm-789"></a>

## The 0F 1E opcode map omits CET assignments

[Vol. 2D Table A-3, p. A-9](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=167)
labels 0F 1D and 0F 1E together as Reserved-NOP across all four
prefix rows. With F3, 0F 1E FA and FB select
[ENDBR64 and ENDBR32, pp. 3-287–288](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=405).
F3 0F 1E /1 with mod=11 selects
[RDSSPD or RDSSPQ, p. 4-558](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=566).

**Suggested correction.** Distinguish these F3 encodings in Table A-3
and refer to the instruction pages for the conditions under which
each changes architectural state.

<a name="sdm-790"></a>

## Clarify the unused half of the VEX gather mask on a fault

For VGATHERQPS and VPGATHERQD, the descriptions on
[p. 5-365](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=371)
and [p. 5-551](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=557)
permit the unused upper half to be cleared on an exception. The
operations on [p. 5-367](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=373)
and [pp. 5-553–554](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=559)
clear the mask from VL/2 up before expanding all VL/32 dwords
from their signs. The unused mask dwords therefore expand from zero.

On Xeon Platinum 8562Y+, a split-page #PF exposed the sign expansion
of the *original* unused dwords instead. For VEX.128, ZMM1[127:64]
started as 7FFFFFFF80000001H and became 00000000FFFFFFFFH.
Zen 4 preserved the input. The same pattern repeated for VEX.256,
both instructions, 32-bit and 64-bit code, and faults at the first
or last element. Does a fault also permit this third outcome?
The [gather review](review-gather.md#unused-vex-mask-dwords-on-xeon)
records the inputs and exact differences.

<a name="sdm-791"></a>

## State the subtraction order in the CMPccXADD opcode rows

The CMPBXADD rows on [p. 3-163](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=281)
name the second operand (register) first in the English comparison.
The other conditions follow that wording. For an ordered condition,
this can suggest a register-minus-memory subtraction. The description
and operation on [p. 3-166](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=284)
compare the old memory value against the second operand. Could the
rows also give memory first? For example, memory 0 compared to
register 1 sets CF, so CMPBXADD stores the addend and writes zero to
the comparison register. The [model tests](review-cmov.md#cmpccxadd)
check this interpretation. Neither test host advertises CMPCCXADD.

<a name="sdm-795"></a>

## CPUID reports the largest MONITOR line size in EBX

[Vol. 1, Table 21-2](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=442)
places LARGEST_MONITOR_LINE_SIZE in CPUID.05H:EDX[15:0].
[Table 21-15](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=461)
assigns it to EBX[15:0]. EDX gives MWAIT substate counts in
four-bit fields. With EAX = 5 and ECX = 0 or 1, the Xeon returned
EAX = EBX = 40h and EDX = 1020h. The Threadripper returned the
same line sizes and EDX = 11h.

<a name="sdm-796"></a>

## Intel PT uses an inclusive maximum subleaf index

[Vol. 1, p. 21-56](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=494)
restricts positive subleaf indices to values below the population
count of CPUID.14H.0:EAX. The validity rule on the same page and
Table 21-51 use the numeric maximum in EAX, inclusive. With EAX = 14h,
ECX = 0 the Xeon reported a maximum of 1. Its population count is
also 1, which would exclude index 1 under the first rule. ECX = 1
returned EAX = 02490002h and EBX = 003F003Fh, the packet generation
fields in [Table 21-52](https://cdrdv2-public.intel.com/929351/253665-093-sdm-vol-1.pdf#page=495).

<a name="sdm-799"></a>

## ENQCMDS omits the virtual-8086 #UD conditions

[Vol. 2A p. 3-293](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=411)
lists only #GP(0) in virtual-8086 mode. The adjacent protected and
real-address tables both include #UD for LOCK or a clear ENQCMD flag.

The [virtual-8086 checks](../kvm/test-vm86.cpp) ran
`36 F3 0F 38 F8 06 C1 FF` with a source beyond the SS limit. The
Xeon gave #GP(0) and the Threadripper without ENQCMD gave #UD.
Prepending F0 gave #UD on both.

**Suggested correction.** Include the same #UD conditions and
explain #GP(0) as the privilege check when the instruction is
available and correctly encoded.

<a name="sdm-800"></a>

## The enqueue descriptions start with the source read

[ENQCMD, p. 3-289](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=407)
and [ENQCMDS, p. 3-292](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=410)
both describe a source read as the first operation. The ENQCMD
[operation, p. 3-290](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=408)
uses SRC only after checking IA32_PASID.Valid. The ENQCMDS
[operation, p. 3-293](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=411)
omits the CPL check.

The [16-bit CPL 3 tests](../kvm/test-vm86.cpp) used a 64-byte source
at SS:FFC1h with a FFFFh limit. On the Xeon both instructions gave
#GP(0) before the potential #SS. In [64-bit code](../kvm/kvm-tests-misc.cpp)
with a noncanonical stack source, ENQCMD with an invalid PASID gave
#GP(0) while ENQCMDS at CPL 0 gave #SS(0).

**Question for Intel.** Are the valid-PASID and privilege checks
guaranteed to precede source faults? If so, qualify the descriptions
and include the privilege check in the ENQCMDS operation.

<a name="sdm-807"></a>

## Gate target checks appear too early in CALL and INT

[CALL on pp. 3-132–133](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=250)
checks the target limit or canonicality before pushing the frame.
[INT on p. 3-474](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=592)
and [p. 3-478](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=596)
also check the legacy target limit first. AMD APM Vol. 3 p. 142
places the gate target check before the CALL pushes as well.

Both review CPUs wrote the return frame before #GP(0). When a
ring-1 stack page was missing, a 16-bit or 32-bit CALL or INT gate
with an out-of-limit target raised #PF instead. CR2 and the bytes
written before the fault identified the failing push. The ring-0
handler used a separate stack. A 64-bit call gate with a noncanonical
target also left CS and the return IP in memory. JMP through the
same gate left the stack unchanged.

These two observations concern defined, visible state. A literal
reading predicts both a different exception priority and different
memory. Move the target checks after the pushes for these paths,
retaining the caller's register state on a fault. The [CALL review](review-call.md#gate-fault-order)
describes the controls and the limits of this evidence.

<a name="sdm-808"></a>

## The inward 64-bit call gate loads NewRSP but uses NewESP

[Vol. 2A p. 3-131](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=249)
loads eight bytes from the current TSS into NewRSP. The 64-bit
branch on [p. 3-132](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=250)
assigns NewESP to RSP and refers to oldESP and oldEIP in the frame.
This branch never assigned NewESP. Use NewRSP and save the full
old RSP and RIP in the four eight-byte slots. The null SS comment
also lacks a closing asterisk.

<a name="sdm-809"></a>

## Does IRET check access to the padding of every selector?

[Vol. 2A pp. 3-492–493](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=610)
describes 32- and 64-bit pops that discard the high bits. On Xeon
Platinum 8562Y+ the low word sufficed for CS before a 16-bit stack
wrap and for a protected return SS at an unmapped page. Yet IRETD
entering virtual-8086 mode faulted when only the padding of GS was
unmapped. Zen 4 needed the entire slot in all three tests.

The [IRET cases](review-control.md#iret-selector-accesses) separate
the stack increment from the bytes accessed. Is the width used for
segment and page checks defined for each kind of return?

<a name="sdm-810"></a>

## RDPMC points to Last Branch Records for performance counters

[Vol. 2B p. 4-551](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=559)
and [Vol. 3A §2.8.8](https://cdrdv2-public.intel.com/929359/253668-093-sdm-vol-3a.pdf#page=86)
both direct readers to Chapter 21 for details of the programmable
and fixed-function counters. Chapter 21 describes last branch records.

**Suggested correction.** Point both references to
[Vol. 3B Chapter 22, Performance Monitoring](https://cdrdv2-public.intel.com/929360/253669-093-sdm-vol-3b.pdf#page=233).

<a name="sdm-811"></a>

## RDPMC pseudocode omits fast reads and metrics clearing

The [description on pp. 4-551–552](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=559)
specifies zero in EDX on a supported legacy fast read. It also
specifies conditional clearing of performance metrics resources
and fixed counter 3 after reading PERF_METRICS. The
[operation](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=560)
always takes EDX from the upper counter bits and has no state
updates beyond EDX:EAX.

**Suggested correction.** Distinguish fast reads from ordinary
reads and include the conditional side effects of a successful
metrics read. State the processor and enable conditions for both.

<a name="sdm-819"></a>

## Clarify whether an Intel 64 SMI handler may read the saved CR4

[Vol. 3C §34.3.2](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=215)
describes the saved CR4 as reserved and inaccessible. In the Intel
64 map, [Table 34-3](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=220)
identifies it as the 64-bit field at 7E40h and marks it nonwritable.
The adjacent offsets are explicitly marked reserved. Is the
prohibition on reading CR4 specific to the older map, or does it
also apply to this named field? Both descriptions prohibit writing
it. Please state the read rule alongside the Intel 64 entry.

<a name="sdm-829"></a>

## WRMSR names only two classes of non-serializing destinations

[Vol. 2D p. 6-8](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=11)
classifies WRMSR as serializing and mentions IA32_TSC_DEADLINE
and the x2APIC registers as exceptions.
[Vol. 3A §11.3, p. 11-19, footnote 2](https://cdrdv2-public.intel.com/929359/253668-093-sdm-vol-3a.pdf#page=333)
also identifies IA32_SPEC_CTRL, IA32_PRED_CMD, IA32_TSX_CTRL,
IA32_PKRS and IA32_HWP_REQUEST. Clarify that p. 6-8 gives examples
and point to the longer list in §11.3.

<a name="sdm-832"></a>

## VEX map 7 is assigned to immediate MSR instructions

[Vol. 2A Figure 2-9](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=45)
and [Table 2-10](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=48)
reserve every five-bit VEX map from 00100b to 11111b. The figure
says that all of them fault with #UD. Four opcode tables assign
00111b to VEX.128.W0 encodings with an imm32 operand.

| Opcode | F2 | F3 |
| --- | --- | --- |
| F6 | [RDMSR](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=552) | [WRMSRNS](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf#page=15) |
| F8 | [URDMSR](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=768) | [UWRMSR](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=770) |

Update the figure, §2.3.6.1 and its table to list MAP7 separately.
The F6 forms require MSR_IMM and the F8 forms require USER_MSR.
[Both review hosts](review-wrmsr.md#wrmsrns) lack these features.
Their #UD results do not distinguish a reserved map from a disabled
instruction.

<a name="sdm-833"></a>

## Clarify which side of VEX carries an invalid REX prefix

[Vol. 2A §2.3.4](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=43)
uses “proceeding VEX” for REX. Please use “preceding VEX” to
match the ordering in §§2.3.2–3,
[Table 2-29](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=65)
and [Table 2-31](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=66).
Bytes following VEX are part of the opcode or operands.

[Both guests](review-wrmsr.md#wrmsrns) executed the BMI2
instruction `C4 E2 71 F7 C2` in 64-bit mode. Placing 48h
immediately before C4 caused #UD. Inserting 67h between 48h
and C4 allowed the instruction to execute again.

<a name="sdm-840"></a>

## Which IRET frame access determines CR2?

[Vol. 2A pp. 3-491–493](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=609)
and [p. 3-496](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=614)
list IP, CS and FLAGS in pop order, then SP and SS if required.
On both KVM hosts a wholly unmapped IRETQ frame at 200000h
gave #PF with CR2 = 200010h, the FLAGS slot. With the first
three slots mapped and a valid user CS, CR2 identified SS ahead
of SP. When only IP and CS were inaccessible on a 16-bit stack,
both hosts reported the CS address.

Does the pseudocode specify only the layout? Please clarify the
[priority of simultaneous stack faults](review-control.md#iret-frame-fault-priority),
including whether CS validation precedes the SS and SP reads.
With a data selector for CS and both outer slots unmapped, the
Xeon raised #GP(selector) and Zen 4 raised #PF.

<a name="sdm-843"></a>

## Qualify the IOPL checks for software interrupts in VM86

[INT, p. 3-468](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=586)
describes #GP(selector) for IOPL below 3. The
[VM86 exception list](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=598)
also applies the IOPL test to INTO. Follow the
[operation](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=587)
and [Vol. 3B Table 23-2](https://cdrdv2-public.intel.com/929360/253669-093-sdm-vol-3b.pdf#page=437).
At low IOPL, CD ib raises #GP(0) unless CR4.VME is set and
the corresponding redirection bit is clear. CC, CE and F1 bypass
both tests. Both hosts took CE with OF set at IOPL 0. CD 04
reached the virtual handler with its redirection bit clear.

<a name="sdm-844"></a>

## Identify the virtual interrupt vector table and its read order

[INT, p. 3-470](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=588)
mentions a vector table referenced from the TSS after the three
pushes. The TSS locates the redirection bitmap. The virtual IVT
starts at linear address zero, as specified in
[Vol. 3B §23.3.3.4](https://cdrdv2-public.intel.com/929360/253669-093-sdm-vol-3b.pdf#page=439).
Could the operation also show when the processor reads the target?

With SS = 0 and SP = 008Ah, a redirected CD 21 stores CS and IP
over IVT[21h] at 0084h. Xeon and Zen 4 took the original target
2000h:0400h, as in the read-before-push order of
[APM Vol. 3 p. 198](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=1525).

<a name="sdm-845"></a>

## Which VM86 handler checks precede the target DPL fault?

[INT, p. 3-472](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=590)
requires #GP(CS) for a nonconforming VM86 handler at DPL 1 or 2
before selecting a stack. With CS selector 33h and SS1 null,
the Xeon Platinum 8562Y+ delivered #TS(0) for DPL 1. With SS2
selecting an absent writable DPL 2 segment at 3Ah, it delivered
#SS(38h) for DPL 2. The Ryzen Threadripper 7980X gave #GP(30h)
in both cases. Only the Xeon set the target code descriptor's
accessed bit. Are these stack checks and the update of the
accessed bit before #GP part of the Intel architecture?
See the [VM86 cases](review-control.md#vm86-handler-checks).

<a name="sdm-846"></a>

## Does changing CR0.WP reload the legacy PAE PDPTEs?

[Vol. 3A §5.4.1](https://cdrdv2-public.intel.com/929359/253668-093-sdm-vol-3a.pdf#page=126)
lists CR0.PG, CD and NW as reload triggers. It omits WP.
[Vol. 2B p. 4-33](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=41)
specifies #GP(0) for reserved bits when the MOV loads the table.

In the [Xeon 8562Y+ KVM guest](review-l.md#legacy-pae-in-kvm),
rewriting PDPTE 1 with P and bit 1 set, then executing INVLPG,
still allowed a load through the previous entry. Changing WP alone
in either direction after INVLPG gave #GP(0) at MOV CR0. With P
and bit 1 both clear, setting WP completed but the load gave #PF(0).
A same-value MOV CR0 retained the previous mapping.

Please clarify whether WP changes can also reload these registers.
The guest results are consistent with a reload. The test has not
been run on bare metal.

<a name="sdm-849"></a>

## Correct the busy TSS test for task gates and task returns

[Vol. 2A INT, p. 3-471](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=589)
identifies 00001b as busy. In
[Vol. 3A Table 3-2](https://cdrdv2-public.intel.com/929359/253668-093-sdm-vol-3a.pdf#page=102)
that value describes an available 16-bit TSS. Check for an available
16- or 32-bit TSS (types 1 and 9 with S clear). Busy types 3 and Bh
give #GP. Both guests [rejected the busy types](review-call.md#task-descriptor-checks)
and raised #NP for absent available descriptors.

In the opposite direction, the IRET row of
[Table 10-1](https://cdrdv2-public.intel.com/929359/253668-093-sdm-vol-3a.pdf#page=307)
requires the return task to be available. Please require a busy TSS
for a nested task return, as in
[§10.3 step 4](https://cdrdv2-public.intel.com/929359/253668-093-sdm-vol-3a.pdf#page=304).

<a name="sdm-850"></a>

## Distinguish an inclusive TSS limit from the size in bytes

[Vol. 3A Table 10-1, pp. 10-13–14](https://cdrdv2-public.intel.com/929359/253668-093-sdm-vol-3a.pdf#page=307)
gives minimum limits of 108 and 44, and repeats 108 for CR4.CET = 1.
[§10.6](https://cdrdv2-public.intel.com/929359/253668-093-sdm-vol-3a.pdf#page=312)
gives 2Ch for a 16-bit task. The last byte of a 44-byte TSS is at
offset 2Bh. Please give the inclusive minima as 2Bh for a 16-bit
TSS and 67h for a 32-bit TSS with CR4.CET clear. With CR4.CET set,
[§10.3 step 3](https://cdrdv2-public.intel.com/929359/253668-093-sdm-vol-3a.pdf#page=304)
requires the 32-bit format with a minimum limit of 6Bh.

[Direct CALL probes](review-call.md#task-descriptor-checks) reached
the new task at exactly 2Bh and 67h with CR4.CET clear on both guests.

<a name="sdm-857"></a>

## Which PDPTEs does RSM install when returning to PAE paging?

[Vol. 3A §5.4.1](https://cdrdv2-public.intel.com/929359/253668-093-sdm-vol-3a.pdf#page=126)
lists MOV CR, task switches and VMX transitions as loads of the
four PDPTE registers. [Vol. 3C §34.5.2](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=223)
allows an SMI handler to enable its own paging and execute RSM
directly. Please specify whether RSM restores the pre-SMI PDPTEs
or loads the table at the incoming CR3, and how a reserved bit
in a present entry is handled in the latter case.

The [Xeon guest](review-system-s.md#legacy-pae-and-nmis-across-rsm)
saw a directory change made in the handler. A second change after
RSM took effect only on a CR3 reload. KVM emulates the transition,
so this does not establish how hardware handles a physical SMI.

<a name="sdm-858"></a>

## Identify the host in the example for CS.D/B on VM exit

[Vol. 3C §30.5.2, p. 30-32](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=132)
describes a zero host address-space size control as indicating
a “32-bit guest”. Please change “guest” to “host”. Bit 9 of the
[VM-exit controls](https://cdrdv2-public.intel.com/929361/326019-093-sdm-vol-3c.pdf#page=28)
selects the mode after the exit. A virtual-8086 guest, for example,
can exit to a 32-bit host. The rule for CS.D/B itself is consistent
with the control definition.

## Reviewed and set aside

Keep these observations here so that a later review can reuse the
evidence. Reopen them if the specification or the evidence changes.

| Subject | Reason to set aside |
| --- | --- |
| Zero-count dword shift or rotate | Revision 093 writes the temporary destination back even at zero. The [historical report](kvm-test-bug-report.md) predates that wording. See [shift verification](shift-verification.md). |
| SHL/SHR carry at or above the width | [Flags Affected](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=614) explicitly leaves CF undefined. The observed last-bit behavior is allowed. |
| Word SHLD/SHRD above 16 | The [results and arithmetic flags are undefined](shift-verification.md). The observed CPU difference at 19 is allowed. |
| VCVTPS2PH precision on subnormal input | The Intel result agrees with [Vol. 2C, p. 5-68](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=74). |
| DPPS/DPPD with several NaNs | Vol. 2A pp. 3-277 and 3-279 both leave horizontal NaN selection and placement to the implementation. See [the dot product tests](review-divfp.md) and [SDM-61](#sdm-61) for the separate question of masked lanes. |
| FP16 complex arithmetic, VRNDSCALEPH and VSCALEFPH | The exception behavior was accounted for in `0ec94ed`, `786ac86` and `1b8ebf2`. |
| PCMPESTRI/PCMPESTRM length registers | The W bit determines the width. The truncation was in the model, fixed in `f6fe33d`. |
| FPREM/FPREM1 with an infinite divisor | The Xeon's result agrees with [Table 3-33](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=484) and [Table 3-34](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=486). |
| VCVTSI2SH overflow on 65536 | The two status flags agree with [Vol. 2C, p. 5-96](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=102). |
