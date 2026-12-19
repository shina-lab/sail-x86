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

## Reviewed and set aside

Keep these observations here so that a later review can reuse the
evidence. Reopen them if the specification or the evidence changes.

| Subject | Reason to set aside |
| --- | --- |
| Zero-count dword shift or rotate | Revision 093 writes the temporary destination back even at zero. The [historical report](kvm-test-bug-report.md) predates that wording. See [shift verification](shift-verification.md). |
| SHL/SHR carry at or above the width | [Flags Affected](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=614) explicitly leaves CF undefined. The observed last-bit behavior is allowed. |
| Word SHLD/SHRD above 16 | The [results and arithmetic flags are undefined](shift-verification.md). The observed CPU difference at 19 is allowed. |
| VCVTPS2PH precision on subnormal input | The Intel result agrees with [Vol. 2C, p. 5-68](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=74). |
| DPPS/DPPD with several NaNs | DPPS permits implementation-dependent selection. The evidence for DPPD is insufficient. See `cb00262`. |
| FP16 complex arithmetic, VRNDSCALEPH and VSCALEFPH | The exception behavior was accounted for in `0ec94ed`, `786ac86` and `1b8ebf2`. |
| PCMPESTRI/PCMPESTRM length registers | The W bit determines the width. The truncation was in the model, fixed in `f6fe33d`. |
| FPREM/FPREM1 with an infinite divisor | The Xeon's result agrees with [Table 3-33](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=484) and [Table 3-34](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=486). |
| VCVTSI2SH overflow on 65536 | The two status flags agree with [Vol. 2C, p. 5-96](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf#page=102). |
