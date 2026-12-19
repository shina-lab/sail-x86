# Instruction review order

Start at the first Pending or Partial entry. Work down the list in
page order. The [Intel SDM revision 093 contents](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf#page=4)
supply 822 instruction headings in chapters 3–8. One heading can cover
many mnemonics and encodings. Page numbers distinguish repeated names.
The [supplement](#supplement) tracks additional families outside those
headings. The [ISA checklist](x86-64-completeness-checklist.md) remains
useful for shared behavior and earlier coverage. The pages below follow
the contents where a printed footer is wrong.

See the [integration results](review-runs.md) for the two CPU models,
test commands, suite totals and independent property checks. The
[remaining partial reviews](review-runs.md#remaining-partial-reviews)
list the open questions by topic.

## Finding the forms of an instruction

The [form index](instruction-forms.tsv) follows this list. Filter
**Review** by the printed page below, or by the instruction or group
name in the supplement. For example, `3-19` gives six ADDPS and VADDPS
forms. Use **Code** to identify a specific form in a partial review.

* **Rows** gives the one-based opcode rows under the SDM heading,
  continuing across pages. A row can cover several widths. Several
  rows can identify the same encoding, as with JE and JZ. A dash means
  the form has no separate row assigned in this edition.
* **APM** gives the PDF start pages of related instruction headings in
  [AMD APM 4.11](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf).
  The page points to the family. Check the exact operands in its tables.
* **Opcode**, **Instruction** and **Modes** use the spelling and bitness
  of [iced-x86 1.21.0](https://pypi.org/project/iced-x86/1.21.0/) where
  available. A decoder entry makes no claim about Sail or CPU support.
* **AMD** and **Intel** show generated KVM inputs. For example, `64R`,
  `64M` and `64B` distinguish a normal 64-bit case without an explicit
  memory operand, a memory operand and a broadcast. `F` expects a fault,
  `?` allows either outcome, `S` appears in a sequence, `P` is a prefix
  and `X` identifies a separately indexed byte string. A dash means no
  matching input was identified in that listing. Only a test log can
  establish what actually ran.

See [index checks](../verify/instructions/README.md) for the editions,
decoder cross-checks, test snapshots and coverage limits.

## Recording a review

* **Pending** means this pass has no review record yet. Existing
  implementations and tests can supply evidence.
* **Partial** means some evidence is available. Record the forms and
  modes checked, remaining gaps and any blockers. If a case is blocked,
  leave it visible and continue with the next entry.
* **Reviewed** means the record accounts for all in-scope forms and
  explains the evidence and limits. **Out of scope** needs a reason.
  Link the record or commit in the last column.

For each entry, check the indexed opcode rows, aliases, widths, modes
and register or memory forms against the manual. Compare the
description, operation, flags and exceptions with the decoder and
execution path. Check defined outputs and preserved state, including
writes on zero counts and fault paths.
Document any undefined bits. Record which cases ran on AMD and Intel
and the scope of any independent proof. Keep hardware gaps explicit.
When a bug is found, add a regression and check callers of the same
helper. Link any manual discrepancy to the [single SDM record](intel-sdm-issues.md).

When a comparison fails, first check the translation, the test setup,
the advertised CPU features and whether KVM handled the instruction.
If the manuals require a specific result and both CPUs consistently
give the same different result after those checks, model that result,
record the evidence and flag the likely documentation error. A value
observed for an undefined output does not contradict the manual.
Preserve `undefined` in Sail unless an exception has a documented
compatibility requirement. Keep unresolved differences reproducible
and distinguish tests of known observations from agreement tests.

## Chapter 3 · A–L (239)

| Page | Instruction | Review | Evidence or remaining work |
| --- | --- | --- | --- |
| 3-1 | `AAA` | Reviewed | [ASCII adjustments](review-a.md#ascii-adjustments) |
| 3-3 | `AAD` | Reviewed | [ASCII adjustments](review-a.md#ascii-adjustments) |
| 3-5 | `AAM` | Reviewed | [ASCII adjustments](review-a.md#ascii-adjustments) |
| 3-7 | `AAS` | Reviewed | [ASCII adjustments](review-a.md#ascii-adjustments) |
| 3-9 | `ADC` | Reviewed | [Integer addition](review-add.md) |
| 3-12 | `ADCX` | Reviewed | [Integer addition](review-add.md) |
| 3-14 | `ADD` | Reviewed | [Integer addition](review-add.md) |
| 3-16 | `ADDPD` | Reviewed | [SIMD addition](review-a.md#simd-addition) |
| 3-19 | `ADDPS` | Reviewed | [SIMD addition](review-a.md#simd-addition) |
| 3-22 | `ADDSD` | Reviewed | [SIMD addition](review-a.md#simd-addition) |
| 3-24 | `ADDSS` | Reviewed | [SIMD addition](review-a.md#simd-addition) |
| 3-26 | `ADDSUBPD` | Reviewed | [SIMD addition](review-a.md#simd-addition) |
| 3-28 | `ADDSUBPS` | Reviewed | [SIMD addition](review-a.md#simd-addition) |
| 3-31 | `ADOX` | Reviewed | [Integer addition](review-add.md) |
| 3-33 | `AESDEC` | Reviewed | [AES](review-a.md#aes) |
| 3-35 | `AESDEC128KL` | Out of scope | [Key Locker disabled](review-a.md#key-locker-scope) |
| 3-37 | `AESDEC256KL` | Out of scope | [Key Locker disabled](review-a.md#key-locker-scope) |
| 3-39 | `AESDECLAST` | Reviewed | [AES](review-a.md#aes) |
| 3-41 | `AESDECWIDE128KL` | Out of scope | [Key Locker disabled](review-a.md#key-locker-scope) |
| 3-43 | `AESDECWIDE256KL` | Out of scope | [Key Locker disabled](review-a.md#key-locker-scope) |
| 3-45 | `AESENC` | Reviewed | [AES](review-a.md#aes) |
| 3-47 | `AESENC128KL` | Out of scope | [Key Locker disabled](review-a.md#key-locker-scope) |
| 3-49 | `AESENC256KL` | Out of scope | [Key Locker disabled](review-a.md#key-locker-scope) |
| 3-51 | `AESENCLAST` | Reviewed | [AES](review-a.md#aes) |
| 3-53 | `AESENCWIDE128KL` | Out of scope | [Key Locker disabled](review-a.md#key-locker-scope) |
| 3-55 | `AESENCWIDE256KL` | Out of scope | [Key Locker disabled](review-a.md#key-locker-scope) |
| 3-57 | `AESIMC` | Reviewed | [AES](review-a.md#aes) |
| 3-58 | `AESKEYGENASSIST` | Reviewed | [AES](review-a.md#aes) |
| 3-60 | `AND` | Reviewed | [Logical AND](review-a.md#logical-and) |
| 3-62 | `ANDN` | Reviewed | [Logical AND](review-a.md#logical-and) |
| 3-63 | `ANDNPD` | Reviewed | [Logical AND](review-a.md#logical-and) |
| 3-66 | `ANDNPS` | Reviewed | [Logical AND](review-a.md#logical-and) |
| 3-69 | `ANDPD` | Reviewed | [Logical AND](review-a.md#logical-and) |
| 3-72 | `ANDPS` | Reviewed | [Logical AND](review-a.md#logical-and) |
| 3-75 | `ARPL` | Reviewed | [ARPL](review-arpl.md#arpl) |
| 3-77 | `BEXTR` | Reviewed | [BMI](review-bmi.md) |
| 3-78 | `BLENDPD` | Reviewed | [Blends](review-blend.md) |
| 3-80 | `BLENDPS` | Reviewed | [Blends](review-blend.md) |
| 3-82 | `BLENDVPD` | Reviewed | [Blends](review-blend.md) |
| 3-84 | `BLENDVPS` | Reviewed | [Blends](review-blend.md) |
| 3-87 | `BLSI` | Reviewed | [BMI](review-bmi.md) |
| 3-88 | `BLSMSK` | Reviewed | [BMI](review-bmi.md) |
| 3-89 | `BLSR` | Reviewed | [BMI](review-bmi.md) |
| 3-90 | `BNDCL` | Out of scope | [MPX disabled](review-arpl.md#mpx) |
| 3-92 | `BNDCU/BNDCN` | Out of scope | [MPX disabled](review-arpl.md#mpx) |
| 3-94 | `BNDLDX` | Out of scope | [MPX disabled](review-arpl.md#mpx) |
| 3-97 | `BNDMK` | Out of scope | [MPX disabled](review-arpl.md#mpx) |
| 3-99 | `BNDMOV` | Out of scope | [MPX disabled](review-arpl.md#mpx) |
| 3-102 | `BNDSTX` | Out of scope | [MPX disabled](review-arpl.md#mpx) |
| 3-105 | `BOUND` | Reviewed | [BOUND](review-arpl.md#bound) |
| 3-107 | `BSF` | Reviewed | [Bit scan and byte swap](review-scan.md) |
| 3-109 | `BSR` | Reviewed | [Bit scan and byte swap](review-scan.md) |
| 3-111 | `BSWAP` | Reviewed | [Bit scan and byte swap](review-scan.md) |
| 3-112 | `BT` | Reviewed | [Bit tests](review-bt.md) |
| 3-114 | `BTC` | Reviewed | [Bit tests](review-bt.md) |
| 3-116 | `BTR` | Reviewed | [Bit tests](review-bt.md) |
| 3-118 | `BTS` | Reviewed | [Bit tests](review-bt.md) |
| 3-120 | `BZHI` | Reviewed | [BMI](review-bmi.md) |
| 3-121 | `CALL` | Partial | [CALL and gate limits](review-call.md) |
| 3-138 | `CBW/CWDE/CDQE` | Reviewed | [Accumulator and flags](review-clear.md#accumulator-and-flags) |
| 3-139 | `CLAC` | Reviewed | [Accumulator and flags](review-clear.md#accumulator-and-flags) |
| 3-140 | `CLC` | Reviewed | [Accumulator and flags](review-clear.md#accumulator-and-flags) |
| 3-141 | `CLD` | Reviewed | [Accumulator and flags](review-clear.md#accumulator-and-flags) |
| 3-142 | `CLDEMOTE` | Reviewed | [Cache operations](review-clear.md#cache-operations) |
| 3-144 | `CLFLUSH` | Reviewed | [Cache operations](review-clear.md#cache-operations) |
| 3-146 | `CLFLUSHOPT` | Reviewed | [Cache operations](review-clear.md#cache-operations) |
| 3-148 | `CLI` | Reviewed | [Accumulator and flags](review-clear.md#accumulator-and-flags) |
| 3-150 | `CLRSSBSY` | Out of scope | [CET and UINTR disabled](review-clear.md#disabled-extensions) |
| 3-152 | `CLTS` | Reviewed | [Accumulator and flags](review-clear.md#accumulator-and-flags) |
| 3-153 | `CLUI` | Out of scope | [CET and UINTR disabled](review-clear.md#disabled-extensions) |
| 3-154 | `CLWB` | Reviewed | [Cache operations](review-clear.md#cache-operations) |
| 3-156 | `CMC` | Reviewed | [Accumulator and flags](review-clear.md#accumulator-and-flags) |
| 3-157 | `CMOVcc` | Reviewed | [CMOVcc](review-cmov.md#cmovcc) |
| 3-161 | `CMP` | Reviewed | [CMP](review-cmov.md#cmp) |
| 3-163 | `CMPccXADD` | Reviewed | [CMPccXADD conditions and faults](review-cmov.md#cmpccxadd) |
| 3-168 | `CMPPD` | Reviewed | [FP comparisons](review-compare.md) |
| 3-175 | `CMPPS` | Reviewed | [FP comparisons](review-compare.md) |
| 3-181 | `CMPS/CMPSB/CMPSW/CMPSD/CMPSQ` | Reviewed | [Strings and compare-exchange](review-cmpx.md) |
| 3-185 | `CMPSD` | Reviewed | [FP comparisons](review-compare.md) |
| 3-189 | `CMPSS` | Reviewed | [FP comparisons](review-compare.md) |
| 3-194 | `CMPXCHG` | Reviewed | [Strings and compare-exchange](review-cmpx.md) |
| 3-196 | `CMPXCHG8B/CMPXCHG16B` | Reviewed | [Strings and compare-exchange](review-cmpx.md) |
| 3-199 | `COMISD` | Reviewed | [FP comparisons](review-compare.md) |
| 3-201 | `COMISS` | Reviewed | [FP comparisons](review-compare.md) |
| 3-203 | `CPUID` | Partial | [CPUID profiles](review-cpuid.md) |
| 3-205 | `CRC32` | Reviewed | [CRC32](review-cpuid.md) |
| 3-208 | `CVTDQ2PD` | Reviewed | [Conversions](review-conversions.md) |
| 3-211 | `CVTDQ2PS` | Reviewed | [Conversions](review-conversions.md) |
| 3-214 | `CVTPD2DQ` | Reviewed | [Conversions](review-conversions.md) |
| 3-218 | `CVTPD2PI` | Reviewed | [MMX conversions](review-cvtpi.md) |
| 3-219 | `CVTPD2PS` | Reviewed | [Conversions](review-conversions.md) |
| 3-223 | `CVTPI2PD` | Reviewed | [MMX conversions](review-cvtpi.md) |
| 3-224 | `CVTPI2PS` | Reviewed | [MMX conversions](review-cvtpi.md) |
| 3-225 | `CVTPS2DQ` | Reviewed | [Conversions](review-conversions.md) |
| 3-228 | `CVTPS2PD` | Reviewed | [Conversions](review-conversions.md) |
| 3-231 | `CVTPS2PI` | Reviewed | [MMX conversions](review-cvtpi.md) |
| 3-232 | `CVTSD2SI` | Reviewed | [Conversions](review-conversions.md) |
| 3-234 | `CVTSD2SS` | Reviewed | [Conversions](review-conversions.md) |
| 3-236 | `CVTSI2SD` | Reviewed | [Conversions](review-conversions.md) |
| 3-238 | `CVTSI2SS` | Reviewed | [Conversions](review-conversions.md) |
| 3-240 | `CVTSS2SD` | Reviewed | [Conversions](review-conversions.md) |
| 3-242 | `CVTSS2SI` | Reviewed | [Conversions](review-conversions.md) |
| 3-244 | `CVTTPD2DQ` | Reviewed | [Conversions](review-conversions.md) |
| 3-248 | `CVTTPD2PI` | Reviewed | [MMX conversions](review-cvtpi.md) |
| 3-249 | `CVTTPS2DQ` | Reviewed | [Conversions](review-conversions.md) |
| 3-252 | `CVTTPS2PI` | Reviewed | [MMX conversions](review-cvtpi.md) |
| 3-253 | `CVTTSD2SI` | Reviewed | [Conversions](review-conversions.md) |
| 3-255 | `CVTTSS2SI` | Reviewed | [Conversions](review-conversions.md) |
| 3-257 | `CWD/CDQ/CQO` | Reviewed | [Integer and decimal arithmetic](review-div.md) |
| 3-258 | `DAA` | Reviewed | [Integer and decimal arithmetic](review-div.md) |
| 3-260 | `DAS` | Reviewed | [Integer and decimal arithmetic](review-div.md) |
| 3-262 | `DEC` | Reviewed | [Integer and decimal arithmetic](review-div.md) |
| 3-264 | `DIV` | Reviewed | [Integer and decimal arithmetic](review-div.md) |
| 3-267 | `DIVPD` | Reviewed | [SIMD division and dot products](review-divfp.md) |
| 3-270 | `DIVPS` | Reviewed | [SIMD division and dot products](review-divfp.md) |
| 3-273 | `DIVSD` | Reviewed | [SIMD division and dot products](review-divfp.md) |
| 3-275 | `DIVSS` | Reviewed | [SIMD division and dot products](review-divfp.md) |
| 3-277 | `DPPD` | Reviewed | [SIMD division and dot products](review-divfp.md) |
| 3-279 | `DPPS` | Reviewed | [SIMD division and dot products](review-divfp.md) |
| 3-282 | `EMMS` | Reviewed | [EMMS](review-emms.md#emms) |
| 3-283 | `ENCODEKEY128` | Out of scope | [Key Locker disabled](review-emms.md#encodekey-and-endbr) |
| 3-285 | `ENCODEKEY256` | Out of scope | [Key Locker disabled](review-emms.md#encodekey-and-endbr) |
| 3-287 | `ENDBR32` | Reviewed | [IBT disabled](review-emms.md#encodekey-and-endbr) |
| 3-288 | `ENDBR64` | Reviewed | [IBT disabled](review-emms.md#encodekey-and-endbr) |
| 3-289 | `ENQCMD` | Reviewed | [Enqueue to ordinary memory](review-emms.md#enqcmd-and-enqcmds) |
| 3-292 | `ENQCMDS` | Reviewed | [Enqueue to ordinary memory](review-emms.md#enqcmd-and-enqcmds) |
| 3-295 | `ENTER` | Reviewed | [ENTER](review-enter.md#enter) |
| 3-298 | `ERETS` | Out of scope | [FRED disabled](review-enter.md#erets-and-eretu) |
| 3-301 | `ERETU` | Out of scope | [FRED disabled](review-enter.md#erets-and-eretu) |
| 3-305 | `EXTRACTPS` | Reviewed | [EXTRACTPS](review-enter.md#extractps) |
| 3-307 | `F2XM1` | Reviewed | [Unary x87 operations](review-x87-a.md#f2xm1-fabs-fchs-and-fcos) |
| 3-309 | `FABS` | Reviewed | [Unary x87 operations](review-x87-a.md#f2xm1-fabs-fchs-and-fcos) |
| 3-311 | `FADD/FADDP/FIADD` | Reviewed | [x87 arithmetic](review-x87-a.md#addition-and-division) |
| 3-314 | `FBLD` | Reviewed | [Packed BCD](review-x87-a.md#fbld-and-fbstp) |
| 3-316 | `FBSTP` | Reviewed | [Packed BCD](review-x87-a.md#fbld-and-fbstp) |
| 3-318 | `FCHS` | Reviewed | [Unary x87 operations](review-x87-a.md#f2xm1-fabs-fchs-and-fcos) |
| 3-320 | `FCLEX/FNCLEX` | Reviewed | [Exception state](review-x87-a.md#fclex-and-fnclex) |
| 3-322 | `FCMOVcc` | Reviewed | [FCMOVcc](review-x87-a.md#fcmovcc) |
| 3-324 | `FCOM/FCOMP/FCOMPP` | Reviewed | [x87 comparisons](review-x87-a.md#comparisons) |
| 3-327 | `FCOMI/FCOMIP/FUCOMI/FUCOMIP` | Reviewed | [x87 comparisons](review-x87-a.md#comparisons) |
| 3-330 | `FCOS` | Reviewed | [Unary x87 operations](review-x87-a.md#f2xm1-fabs-fchs-and-fcos) |
| 3-332 | `FDECSTP` | Reviewed | [Stack and tags](review-x87-a.md#fdecstp-and-ffree) |
| 3-333 | `FDIV/FDIVP/FIDIV` | Reviewed | [x87 arithmetic](review-x87-a.md#addition-and-division) |
| 3-336 | `FDIVR/FDIVRP/FIDIVR` | Reviewed | [x87 arithmetic](review-x87-a.md#addition-and-division) |
| 3-339 | `FFREE` | Reviewed | [Stack and tags](review-x87-a.md#fdecstp-and-ffree) |
| 3-340 | `FICOM/FICOMP` | Reviewed | [x87 comparisons](review-x87-a.md#comparisons) |
| 3-342 | `FILD` | Reviewed | [Loads and arithmetic](review-x87-b.md#loads-integer-conversions-and-arithmetic) |
| 3-344 | `FINCSTP` | Reviewed | [x87 state](review-x87-b.md#stack-environment-and-state) |
| 3-345 | `FINIT/FNINIT` | Reviewed | [x87 state](review-x87-b.md#stack-environment-and-state) |
| 3-347 | `FIST/FISTP` | Reviewed | [Loads and arithmetic](review-x87-b.md#loads-integer-conversions-and-arithmetic) |
| 3-350 | `FISTTP` | Reviewed | [Loads and arithmetic](review-x87-b.md#loads-integer-conversions-and-arithmetic) |
| 3-352 | `FLD` | Reviewed | [Loads and arithmetic](review-x87-b.md#loads-integer-conversions-and-arithmetic) |
| 3-354 | `FLD1/FLDL2T/FLDL2E/FLDPI/FLDLG2/FLDLN2/FLDZ` | Reviewed | [Loads and arithmetic](review-x87-b.md#loads-integer-conversions-and-arithmetic) |
| 3-356 | `FLDCW` | Reviewed | [x87 state](review-x87-b.md#stack-environment-and-state) |
| 3-358 | `FLDENV` | Reviewed | [x87 state](review-x87-b.md#stack-environment-and-state) |
| 3-360 | `FMUL/FMULP/FIMUL` | Reviewed | [Loads and arithmetic](review-x87-b.md#loads-integer-conversions-and-arithmetic) |
| 3-363 | `FNOP` | Reviewed | [x87 state](review-x87-b.md#stack-environment-and-state) |
| 3-364 | `FPATAN` | Reviewed | [Angles and remainders](review-x87-b.md#angles-and-remainders) |
| 3-366 | `FPREM` | Reviewed | [Angles and remainders](review-x87-b.md#angles-and-remainders) |
| 3-368 | `FPREM1` | Reviewed | [Angles and remainders](review-x87-b.md#angles-and-remainders) |
| 3-370 | `FPTAN` | Reviewed | [Angles and remainders](review-x87-b.md#angles-and-remainders) |
| 3-372 | `FRNDINT` | Reviewed | [Angles and remainders](review-x87-b.md#angles-and-remainders) |
| 3-373 | `FRSTOR` | Reviewed | [x87 state](review-x87-b.md#stack-environment-and-state) |
| 3-375 | `FSAVE/FNSAVE` | Reviewed | [x87 state](review-x87-b.md#stack-environment-and-state) |
| 3-378 | `FSCALE` | Reviewed | [Angles and remainders](review-x87-b.md#angles-and-remainders) |
| 3-380 | `FSIN` | Reviewed | [Angles and remainders](review-x87-b.md#angles-and-remainders) |
| 3-382 | `FSINCOS` | Reviewed | [Angles and remainders](review-x87-b.md#angles-and-remainders) |
| 3-384 | `FSQRT` | Reviewed | [Loads and arithmetic](review-x87-b.md#loads-integer-conversions-and-arithmetic) |
| 3-386 | `FST/FSTP` | Reviewed | [x87 stores](review-x87-c.md#stores) |
| 3-388 | `FSTCW/FNSTCW` | Reviewed | [x87 stores](review-x87-c.md#stores) |
| 3-390 | `FSTENV/FNSTENV` | Reviewed | [x87 stores](review-x87-c.md#stores) |
| 3-392 | `FSTSW/FNSTSW` | Reviewed | [x87 stores](review-x87-c.md#stores) |
| 3-394 | `FSUB/FSUBP/FISUB` | Reviewed | [x87 arithmetic and comparisons](review-x87-c.md#arithmetic-and-comparisons) |
| 3-397 | `FSUBR/FSUBRP/FISUBR` | Reviewed | [x87 arithmetic and comparisons](review-x87-c.md#arithmetic-and-comparisons) |
| 3-400 | `FTST` | Reviewed | [x87 arithmetic and comparisons](review-x87-c.md#arithmetic-and-comparisons) |
| 3-402 | `FUCOM/FUCOMP/FUCOMPP` | Reviewed | [x87 arithmetic and comparisons](review-x87-c.md#arithmetic-and-comparisons) |
| 3-405 | `FXAM` | Reviewed | [x87 arithmetic and comparisons](review-x87-c.md#arithmetic-and-comparisons) |
| 3-407 | `FXCH` | Reviewed | [x87 arithmetic and comparisons](review-x87-c.md#arithmetic-and-comparisons) |
| 3-409 | `FXRSTOR` | Reviewed | [FX state images](review-x87-c.md#fx-state-images) |
| 3-412 | `FXSAVE` | Reviewed | [FX state images](review-x87-c.md#fx-state-images) |
| 3-420 | `FXTRACT` | Reviewed | [Extraction and logarithms](review-x87-c.md#extraction-and-logarithms) |
| 3-422 | `FYL2X` | Reviewed | [Extraction and logarithms](review-x87-c.md#extraction-and-logarithms) |
| 3-424 | `FYL2XP1` | Reviewed | [Extraction and logarithms](review-x87-c.md#extraction-and-logarithms) |
| 3-426 | `GF2P8AFFINEINVQB` | Reviewed | [GFNI](review-horizontal.md#gfni) |
| 3-429 | `GF2P8AFFINEQB` | Reviewed | [GFNI](review-horizontal.md#gfni) |
| 3-431 | `GF2P8MULB` | Reviewed | [GFNI](review-horizontal.md#gfni) |
| 3-433 | `HADDPD` | Reviewed | [Horizontal arithmetic](review-horizontal.md#horizontal-arithmetic) |
| 3-436 | `HADDPS` | Reviewed | [Horizontal arithmetic](review-horizontal.md#horizontal-arithmetic) |
| 3-439 | `HLT` | Reviewed | [HLT](review-integer.md#hlt-and-disabled-extensions) |
| 3-440 | `HRESET` | Out of scope | [HRESET and CET disabled](review-integer.md#hlt-and-disabled-extensions) |
| 3-442 | `HSUBPD` | Reviewed | [Horizontal arithmetic](review-horizontal.md#horizontal-arithmetic) |
| 3-445 | `HSUBPS` | Reviewed | [Horizontal arithmetic](review-horizontal.md#horizontal-arithmetic) |
| 3-448 | `IDIV` | Reviewed | [IDIV, IMUL and INC](review-integer.md#idiv-imul-and-inc) |
| 3-451 | `IMUL` | Reviewed | [IDIV, IMUL and INC](review-integer.md#idiv-imul-and-inc) |
| 3-455 | `IN` | Reviewed | [IN](review-io.md#in) |
| 3-457 | `INC` | Reviewed | [IDIV, IMUL and INC](review-integer.md#idiv-imul-and-inc) |
| 3-459 | `INCSSPD/INCSSPQ` | Out of scope | [HRESET and CET disabled](review-integer.md#hlt-and-disabled-extensions) |
| 3-461 | `INSERTPS` | Reviewed | [INSERTPS](review-mask.md#insertps) |
| 3-464 | `INS/INSB/INSW/INSD` | Partial | [REP INS discrepancy](review-io.md#open-kvm-difference) |
| 3-467 | `INT n/INTO/INT3/INT1` | Partial | [Interrupts and returns](review-control.md) |
| 3-483 | `INVD` | Reviewed | [INVD](review-invalidate.md#invd) |
| 3-485 | `INVLPG` | Reviewed | [INVLPG](review-invalidate.md#invlpg) |
| 3-487 | `INVPCID` | Reviewed | [INVPCID](review-invalidate.md#invpcid) |
| 3-490 | `IRET/IRETD/IRETQ` | Partial | [Interrupts and returns](review-control.md) |
| 3-499 | `Jcc` | Reviewed | [Conditional jumps](review-control.md#jcc-jcxz-jecxz-and-jrcxz) |
| 3-504 | `JMP` | Partial | [Jumps and gates](review-control.md#jmp) |
| 3-513 | `KADDW/KADDB/KADDQ/KADDD` | Reviewed | [Opmask registers](review-mask.md#opmask-registers) |
| 3-515 | `KANDNW/KANDNB/KANDNQ/KANDND` | Reviewed | [Opmask registers](review-mask.md#opmask-registers) |
| 3-516 | `KANDW/KANDB/KANDQ/KANDD` | Reviewed | [Opmask registers](review-mask.md#opmask-registers) |
| 3-517 | `KMOVW/KMOVB/KMOVQ/KMOVD` | Reviewed | [Opmask registers](review-mask.md#opmask-registers) |
| 3-519 | `KNOTW/KNOTB/KNOTQ/KNOTD` | Reviewed | [Opmask registers](review-mask.md#opmask-registers) |
| 3-520 | `KORTESTW/KORTESTB/KORTESTQ/KORTESTD` | Reviewed | [Opmask registers](review-mask.md#opmask-registers) |
| 3-522 | `KORW/KORB/KORQ/KORD` | Reviewed | [Opmask registers](review-mask.md#opmask-registers) |
| 3-523 | `KSHIFTLW/KSHIFTLB/KSHIFTLQ/KSHIFTLD` | Reviewed | [Opmask registers](review-mask.md#opmask-registers) |
| 3-525 | `KSHIFTRW/KSHIFTRB/KSHIFTRQ/KSHIFTRD` | Reviewed | [Opmask registers](review-mask.md#opmask-registers) |
| 3-527 | `KTESTW/KTESTB/KTESTQ/KTESTD` | Reviewed | [Opmask registers](review-mask.md#opmask-registers) |
| 3-529 | `KUNPCKBW/KUNPCKWD/KUNPCKDQ` | Reviewed | [Opmask registers](review-mask.md#opmask-registers) |
| 3-530 | `KXNORW/KXNORB/KXNORQ/KXNORD` | Reviewed | [Opmask registers](review-mask.md#opmask-registers) |
| 3-531 | `KXORW/KXORB/KXORQ/KXORD` | Reviewed | [Opmask registers](review-mask.md#opmask-registers) |
| 3-532 | `LAHF` | Reviewed | [LAHF](review-l.md#lahf) |
| 3-533 | `LAR` | Reviewed | [Descriptor queries](review-descriptors.md#lar-and-lsl) |
| 3-537 | `LDDQU` | Reviewed | [SIMD loads](review-load.md#lddqu-and-ldmxcsr) |
| 3-539 | `LDMXCSR` | Reviewed | [SIMD loads](review-load.md#lddqu-and-ldmxcsr) |
| 3-540 | `LDS/LES/LFS/LGS/LSS` | Reviewed | [Far pointer loads](review-descriptors.md#lds-les-lfs-lgs-and-lss) |
| 3-544 | `LDTILECFG` | Reviewed | [LDTILECFG](review-load.md#ldtilecfg) |
| 3-547 | `LEA` | Reviewed | [LEA](review-l.md#lea) |
| 3-550 | `LEAVE` | Reviewed | [LEAVE](review-l.md#leave) |
| 3-552 | `LFENCE` | Reviewed | [Fences](review-load.md#lfence-mfence-and-fence-aliases) |
| 3-553 | `LGDT/LIDT` | Reviewed | [Descriptor tables](review-descriptors.md#lgdt-and-lidt) |
| 3-556 | `LKGS` | Out of scope | [LKGS disabled](review-descriptors.md#lkgs) |
| 3-558 | `LLDT` | Reviewed | [System segments](review-descriptors.md#lldt-and-ltr) |
| 3-560 | `LMSW` | Reviewed | [LMSW](review-descriptors.md#lmsw) |
| 3-562 | `LOADIWKEY` | Out of scope | [Key Locker disabled](review-load.md#loadiwkey) |
| 3-565 | `LOCK` | Reviewed | [LOCK](review-l.md#lock) |
| 3-567 | `LODS/LODSB/LODSW/LODSD/LODSQ` | Reviewed | [LODS](review-l.md#lods) |
| 3-570 | `LOOP/LOOPcc` | Reviewed | [LOOP](review-l.md#loop) |
| 3-573 | `LSL` | Reviewed | [Descriptor queries](review-descriptors.md#lar-and-lsl) |
| 3-576 | `LTR` | Reviewed | [System segments](review-descriptors.md#lldt-and-ltr) |
| 3-578 | `LZCNT` | Reviewed | [LZCNT](review-l.md#lzcnt) |

## Chapter 4 · M–U (253)

| Page | Instruction | Review | Evidence or remaining work |
| --- | --- | --- | --- |
| 4-1 | `MASKMOVDQU` | Reviewed | [MASKMOV, MIN and MAX](review-minmax.md) |
| 4-3 | `MASKMOVQ` | Reviewed | [MASKMOV, MIN and MAX](review-minmax.md) |
| 4-5 | `MAXPD` | Reviewed | [MASKMOV, MIN and MAX](review-minmax.md) |
| 4-8 | `MAXPS` | Reviewed | [MASKMOV, MIN and MAX](review-minmax.md) |
| 4-11 | `MAXSD` | Reviewed | [MASKMOV, MIN and MAX](review-minmax.md) |
| 4-13 | `MAXSS` | Reviewed | [MASKMOV, MIN and MAX](review-minmax.md) |
| 4-15 | `MFENCE` | Reviewed | [Fences](review-load.md#lfence-mfence-and-fence-aliases) |
| 4-16 | `MINPD` | Reviewed | [MASKMOV, MIN and MAX](review-minmax.md) |
| 4-19 | `MINPS` | Reviewed | [MASKMOV, MIN and MAX](review-minmax.md) |
| 4-22 | `MINSD` | Reviewed | [MASKMOV, MIN and MAX](review-minmax.md) |
| 4-24 | `MINSS` | Reviewed | [MASKMOV, MIN and MAX](review-minmax.md) |
| 4-26 | `MONITOR` | Out of scope | [Disabled feature and KVM differences](review-load.md#monitor) |
| 4-28 | `MOV (data transfer)` | Reviewed | [MOV and MOVBE](review-mov.md#data-transfers) |
| 4-32 | `MOV (control registers)` | Partial | [MOV control registers](review-l.md#mov-control-registers) |
| 4-35 | `MOV (debug registers)` | Reviewed | [Debug registers](review-mov.md#debug-registers) |
| 4-37 | `MOVAPD` | Reviewed | [Vector and MMX moves](review-vector-move.md) |
| 4-41 | `MOVAPS` | Reviewed | [Vector and MMX moves](review-vector-move.md) |
| 4-45 | `MOVBE` | Reviewed | [MOV and MOVBE](review-mov.md#data-transfers) |
| 4-47 | `MOVDDUP` | Reviewed | [Vector and MMX moves](review-vector-move.md) |
| 4-50 | `MOVDIR64B` | Reviewed | [Direct stores](review-mov.md#direct-stores) |
| 4-52 | `MOVDIRI` | Reviewed | [Direct stores](review-mov.md#direct-stores) |
| 4-54 | `MOVD/MOVQ` | Reviewed | [Vector and MMX moves](review-vector-move.md) |
| 4-58 | `MOVDQ2Q` | Reviewed | [Vector and MMX moves](review-vector-move.md) |
| 4-59 | `MOVDQA,VMOVDQA32/64` | Reviewed | [Vector and MMX moves](review-vector-move.md) |
| 4-64 | `MOVDQU,VMOVDQU8/16/32/64` | Reviewed | [Vector and MMX moves](review-vector-move.md) |
| 4-72 | `MOVHLPS` | Reviewed | [Lane, scalar and streaming moves](review-move-lanes.md) |
| 4-74 | `MOVHPD` | Reviewed | [Lane, scalar and streaming moves](review-move-lanes.md) |
| 4-76 | `MOVHPS` | Reviewed | [Lane, scalar and streaming moves](review-move-lanes.md) |
| 4-78 | `MOVLHPS` | Reviewed | [Lane, scalar and streaming moves](review-move-lanes.md) |
| 4-80 | `MOVLPD` | Reviewed | [Lane, scalar and streaming moves](review-move-lanes.md) |
| 4-82 | `MOVLPS` | Reviewed | [Lane, scalar and streaming moves](review-move-lanes.md) |
| 4-84 | `MOVMSKPD` | Reviewed | [Lane, scalar and streaming moves](review-move-lanes.md) |
| 4-86 | `MOVMSKPS` | Reviewed | [Lane, scalar and streaming moves](review-move-lanes.md) |
| 4-88 | `MOVNTDQ` | Reviewed | [Lane, scalar and streaming moves](review-move-lanes.md) |
| 4-90 | `MOVNTDQA` | Reviewed | [Lane, scalar and streaming moves](review-move-lanes.md) |
| 4-92 | `MOVNTI` | Reviewed | [Lane, scalar and streaming moves](review-move-lanes.md) |
| 4-94 | `MOVNTPD` | Reviewed | [Lane, scalar and streaming moves](review-move-lanes.md) |
| 4-96 | `MOVNTPS` | Reviewed | [Lane, scalar and streaming moves](review-move-lanes.md) |
| 4-98 | `MOVNTQ` | Reviewed | [Lane, scalar and streaming moves](review-move-lanes.md) |
| 4-99 | `MOVQ` | Reviewed | [Vector and MMX moves](review-vector-move.md) |
| 4-102 | `MOVQ2DQ` | Reviewed | [Vector and MMX moves](review-vector-move.md) |
| 4-104 | `MOVS/MOVSB/MOVSW/MOVSD/MOVSQ` | Reviewed | [MOVS](review-extend.md#movs) |
| 4-108 | `MOVSD` | Reviewed | [Lane, scalar and streaming moves](review-move-lanes.md) |
| 4-111 | `MOVSHDUP` | Reviewed | [Lane, scalar and streaming moves](review-move-lanes.md) |
| 4-114 | `MOVSLDUP` | Reviewed | [Lane, scalar and streaming moves](review-move-lanes.md) |
| 4-117 | `MOVSS` | Reviewed | [Lane, scalar and streaming moves](review-move-lanes.md) |
| 4-120 | `MOVSX/MOVSXD` | Reviewed | [MOVSX and MOVSXD](review-extend.md#movsx-movsxd-and-movzx) |
| 4-122 | `MOVUPD` | Reviewed | [Vector and MMX moves](review-vector-move.md) |
| 4-126 | `MOVUPS` | Reviewed | [Vector and MMX moves](review-vector-move.md) |
| 4-130 | `MOVZX` | Reviewed | [MOVZX](review-extend.md#movsx-movsxd-and-movzx) |
| 4-132 | `MPSADBW` | Reviewed | [MPSADBW](review-extend.md#mpsadbw) |
| 4-140 | `MUL` | Reviewed | [MUL](review-extend.md#mul-and-mulx) |
| 4-142 | `MULPD` | Reviewed | [SIMD multiplication](review-simd-mul.md) |
| 4-145 | `MULPS` | Reviewed | [SIMD multiplication](review-simd-mul.md) |
| 4-148 | `MULSD` | Reviewed | [SIMD multiplication](review-simd-mul.md) |
| 4-150 | `MULSS` | Reviewed | [SIMD multiplication](review-simd-mul.md) |
| 4-152 | `MULX` | Reviewed | [MULX](review-extend.md#mul-and-mulx) |
| 4-154 | `MWAIT` | Out of scope | [MWAIT and KVM differences](review-out.md#mwait) |
| 4-158 | `NEG` | Reviewed | [NEG and NOT](review-out.md#neg-and-not) |
| 4-160 | `NOP` | Reviewed | [NOP](review-out.md#nop) |
| 4-161 | `NOT` | Reviewed | [NEG and NOT](review-out.md#neg-and-not) |
| 4-163 | `OR` | Reviewed | [OR](review-out.md#or) |
| 4-165 | `ORPD` | Reviewed | [ORPD and ORPS](review-pack.md#orpd-and-orps) |
| 4-168 | `ORPS` | Reviewed | [ORPD and ORPS](review-pack.md#orpd-and-orps) |
| 4-171 | `OUT` | Reviewed | [OUT](review-out.md#out) |
| 4-173 | `OUTS/OUTSB/OUTSW/OUTSD` | Reviewed | [OUTS and KVM segment overrides](review-out.md#outs) |
| 4-177 | `PABSB/PABSW/PABSD/PABSQ` | Reviewed | [PABS](review-pack.md#pabs) |
| 4-183 | `PACKSSWB/PACKSSDW` | Reviewed | [PACK](review-pack.md#pack) |
| 4-191 | `PACKUSDW` | Reviewed | [PACK](review-pack.md#pack) |
| 4-196 | `PACKUSWB` | Reviewed | [PACK](review-pack.md#pack) |
| 4-201 | `PADDB/PADDW/PADDD/PADDQ` | Reviewed | [PADD](review-pack.md#padd) |
| 4-208 | `PADDSB/PADDSW` | Reviewed | [PADD](review-pack.md#padd) |
| 4-212 | `PADDUSB/PADDUSW` | Reviewed | [PADD](review-pack.md#padd) |
| 4-216 | `PALIGNR` | Reviewed | [PALIGNR](review-palign.md#palignr) |
| 4-220 | `PAND` | Reviewed | [PAND and PANDN](review-palign.md#pand-and-pandn) |
| 4-223 | `PANDN` | Reviewed | [PAND and PANDN](review-palign.md#pand-and-pandn) |
| 4-226 | `PAUSE` | Reviewed | [PAUSE](review-palign.md#pause) |
| 4-227 | `PAVGB/PAVGW` | Reviewed | [PAVGB and PAVGW](review-palign.md#pavgb-and-pavgw) |
| 4-231 | `PBLENDVB` | Reviewed | [PBLENDVB and PBLENDW](review-palign.md#pblendvb-and-pblendw) |
| 4-235 | `PBLENDW` | Reviewed | [PBLENDVB and PBLENDW](review-palign.md#pblendvb-and-pblendw) |
| 4-238 | `PBNDKB` | Out of scope | [PBNDKB unavailable](review-palign.md#pbndkb) |
| 4-242 | `PCLMULQDQ` | Reviewed | [PCLMULQDQ](review-palign.md#pclmulqdq) |
| 4-245 | `PCMPEQB/PCMPEQW/PCMPEQD` | Reviewed | [Packed comparisons](review-pcmp.md#packed-comparisons) |
| 4-251 | `PCMPEQQ` | Reviewed | [Packed comparisons](review-pcmp.md#packed-comparisons) |
| 4-254 | `PCMPESTRI` | Reviewed | [String comparisons](review-pcmp.md#string-comparisons) · [Earlier findings](intel-sdm-issues.md#reviewed-and-set-aside) |
| 4-256 | `PCMPESTRM` | Reviewed | [String comparisons](review-pcmp.md#string-comparisons) · [Earlier findings](intel-sdm-issues.md#reviewed-and-set-aside) |
| 4-258 | `PCMPGTB/PCMPGTW/PCMPGTD` | Reviewed | [Packed comparisons](review-pcmp.md#packed-comparisons) |
| 4-264 | `PCMPGTQ` | Reviewed | [Packed comparisons](review-pcmp.md#packed-comparisons) |
| 4-267 | `PCMPISTRI` | Reviewed | [String comparisons](review-pcmp.md#string-comparisons) |
| 4-269 | `PCMPISTRM` | Reviewed | [String comparisons](review-pcmp.md#string-comparisons) |
| 4-271 | `PCONFIG` | Out of scope | [Disabled PCONFIG](review-extract.md) |
| 4-282 | `PDEP` | Reviewed | [Bit and element extraction and insertion](review-extract.md) |
| 4-284 | `PEXT` | Reviewed | [Bit and element extraction and insertion](review-extract.md) |
| 4-286 | `PEXTRB/PEXTRD/PEXTRQ` | Reviewed | [Bit and element extraction and insertion](review-extract.md) |
| 4-289 | `PEXTRW` | Reviewed | [Bit and element extraction and insertion](review-extract.md) |
| 4-292 | `PHADDSW` | Reviewed | [Integer reductions and multiply-add](review-phadd.md) |
| 4-294 | `PHADDW/PHADDD` | Reviewed | [Integer reductions and multiply-add](review-phadd.md) |
| 4-298 | `PHMINPOSUW` | Reviewed | [Integer reductions and multiply-add](review-phadd.md) |
| 4-300 | `PHSUBSW` | Reviewed | [Integer reductions and multiply-add](review-phadd.md) |
| 4-302 | `PHSUBW/PHSUBD` | Reviewed | [Integer reductions and multiply-add](review-phadd.md) |
| 4-305 | `PINSRB/PINSRD/PINSRQ` | Reviewed | [Bit and element extraction and insertion](review-extract.md) |
| 4-308 | `PINSRW` | Reviewed | [Bit and element extraction and insertion](review-extract.md) |
| 4-310 | `PMADDUBSW` | Reviewed | [Integer reductions and multiply-add](review-phadd.md) |
| 4-313 | `PMADDWD` | Reviewed | [Integer reductions and multiply-add](review-phadd.md) |
| 4-316 | `PMAXSB/PMAXSW/PMAXSD/PMAXSQ` | Reviewed | [Packed min and max](review-pmin.md#packed-min-and-max) |
| 4-323 | `PMAXUB/PMAXUW` | Reviewed | [Packed min and max](review-pmin.md#packed-min-and-max) |
| 4-328 | `PMAXUD/PMAXUQ` | Reviewed | [Packed min and max](review-pmin.md#packed-min-and-max) |
| 4-332 | `PMINSB/PMINSW` | Reviewed | [Packed min and max](review-pmin.md#packed-min-and-max) |
| 4-337 | `PMINSD/PMINSQ` | Reviewed | [Packed min and max](review-pmin.md#packed-min-and-max) |
| 4-341 | `PMINUB/PMINUW` | Reviewed | [Packed min and max](review-pmin.md#packed-min-and-max) |
| 4-346 | `PMINUD/PMINUQ` | Reviewed | [Packed min and max](review-pmin.md#packed-min-and-max) |
| 4-350 | `PMOVMSKB` | Reviewed | [PMOVMSKB](review-pmin.md#pmovmskb) |
| 4-352 | `PMOVSX` | Reviewed | [Widening conversions](review-pmin.md#pmovsx-and-pmovzx) |
| 4-362 | `PMOVZX` | Reviewed | [Widening conversions](review-pmin.md#pmovsx-and-pmovzx) |
| 4-372 | `PMULDQ` | Reviewed | [Packed integer multiplies](review-pmul.md) |
| 4-375 | `PMULHRSW` | Reviewed | [Packed integer multiplies](review-pmul.md) |
| 4-379 | `PMULHUW` | Reviewed | [Packed integer multiplies](review-pmul.md) |
| 4-383 | `PMULHW` | Reviewed | [Packed integer multiplies](review-pmul.md) |
| 4-387 | `PMULLD/PMULLQ` | Reviewed | [Packed integer multiplies](review-pmul.md) |
| 4-391 | `PMULLW` | Reviewed | [Packed integer multiplies](review-pmul.md) |
| 4-395 | `PMULUDQ` | Reviewed | [Packed integer multiplies](review-pmul.md) |
| 4-398 | `POP` | Reviewed | [POP](review-pop.md#stack-and-destination) |
| 4-403 | `POPA/POPAD` | Reviewed | [POPA and POPCNT](review-pop.md#popa-and-popcnt) |
| 4-405 | `POPCNT` | Reviewed | [POPA and POPCNT](review-pop.md#popa-and-popcnt) |
| 4-407 | `POPF/POPFD/POPFQ` | Reviewed | [POPF](review-pop.md#popf) |
| 4-411 | `POR` | Reviewed | [Packed OR, prefetch and shuffles](review-shuffle.md) |
| 4-414 | `PREFETCHh` | Reviewed | [Packed OR, prefetch and shuffles](review-shuffle.md) |
| 4-416 | `PREFETCHW` | Reviewed | [Packed OR, prefetch and shuffles](review-shuffle.md) |
| 4-418 | `PSADBW` | Reviewed | [Packed OR, prefetch and shuffles](review-shuffle.md) |
| 4-422 | `PSHUFB` | Reviewed | [Packed OR, prefetch and shuffles](review-shuffle.md) |
| 4-426 | `PSHUFD` | Reviewed | [Packed OR, prefetch and shuffles](review-shuffle.md) |
| 4-430 | `PSHUFHW` | Reviewed | [Packed OR, prefetch and shuffles](review-shuffle.md) |
| 4-433 | `PSHUFLW` | Reviewed | [Packed OR, prefetch and shuffles](review-shuffle.md) |
| 4-436 | `PSHUFW` | Reviewed | [Packed OR, prefetch and shuffles](review-shuffle.md) |
| 4-437 | `PSIGNB/PSIGNW/PSIGND` | Reviewed | [Packed OR, prefetch and shuffles](review-shuffle.md) |
| 4-441 | `PSLLDQ` | Reviewed | [Packed shifts](review-packed-shifts.md) |
| 4-443 | `PSLLW/PSLLD/PSLLQ` | Reviewed | [Packed shifts](review-packed-shifts.md) |
| 4-455 | `PSRAW/PSRAD/PSRAQ` | Reviewed | [Packed shifts](review-packed-shifts.md) |
| 4-465 | `PSRLDQ` | Reviewed | [Packed shifts](review-packed-shifts.md) |
| 4-467 | `PSRLW/PSRLD/PSRLQ` | Reviewed | [Packed shifts](review-packed-shifts.md) |
| 4-479 | `PSUBB/PSUBW/PSUBD` | Reviewed | [Packed subtraction](review-psub.md#packed-subtraction) |
| 4-487 | `PSUBQ` | Reviewed | [Packed subtraction](review-psub.md#packed-subtraction) |
| 4-490 | `PSUBSB/PSUBSW` | Reviewed | [Packed subtraction](review-psub.md#packed-subtraction) |
| 4-494 | `PSUBUSB/PSUBUSW` | Reviewed | [Packed subtraction](review-psub.md#packed-subtraction) |
| 4-498 | `PTEST` | Reviewed | [PTEST](review-psub.md#ptest) |
| 4-500 | `PTWRITE` | Partial | [PTWRITE with tracing disabled](review-psub.md#ptwrite) |
| 4-502 | `PUNPCKHBW/PUNPCKHWD/PUNPCKHDQ/PUNPCKHQDQ` | Reviewed | [High interleaves](review-unpack.md#interleave-and-memory-width) |
| 4-512 | `PUNPCKLBW/PUNPCKLWD/PUNPCKLDQ/PUNPCKLQDQ` | Reviewed | [Low interleaves and MMX read width](review-unpack.md#interleave-and-memory-width) |
| 4-522 | `PUSH` | Reviewed | [Stack slots and faults](review-push.md#push) |
| 4-526 | `PUSHA/PUSHAD` | Reviewed | [PUSHA and PUSHAD](review-push.md#pusha-and-pushad) |
| 4-528 | `PUSHF/PUSHFD/PUSHFQ` | Reviewed | [Flags on the stack](review-push.md#pushf-pushfd-and-pushfq) |
| 4-530 | `PXOR` | Reviewed | [PXOR](review-unpack.md#exclusive-or) |
| 4-533 | `RCL/RCR/ROL/ROR` | Reviewed | [Rotate checks across modes](review-rotate.md) · [Flag proofs](rotate-verification.md) · [SDM-05](intel-sdm-issues.md#sdm-05) |
| 4-538 | `RCPPS` | Reviewed | [Reciprocal approximations](review-rcp.md#reciprocal-approximations) |
| 4-540 | `RCPSS` | Reviewed | [Reciprocal approximations](review-rcp.md#reciprocal-approximations) |
| 4-542 | `RDFSBASE/RDGSBASE` | Reviewed | [RDFSBASE and RDGSBASE](review-rd.md#rdfsbase-and-rdgsbase) |
| 4-544 | `RDMSR` | Partial | [MSR support and unmodeled indices](review-rd.md#rdmsr) |
| 4-546 | `RDMSRLIST` | Out of scope | [RDMSRLIST unavailable](review-rd.md#rdmsrlist) · [SDM-11](intel-sdm-issues.md#sdm-11) covers the footer only |
| 4-548 | `RDPID` | Reviewed | [RDPID](review-rd.md#rdpid) |
| 4-549 | `RDPKRU` | Out of scope | [Protection keys disabled](review-rd.md#rdpkru) |
| 4-551 | `RDPMC` | Partial | [RDPMC and missing performance counters](review-rd.md#rdpmc) |
| 4-554 | `RDRAND` | Reviewed | [RDRAND and RDSEED](review-rd.md#rdrand-and-rdseed) |
| 4-556 | `RDSEED` | Reviewed | [RDRAND and RDSEED](review-rd.md#rdrand-and-rdseed) |
| 4-558 | `RDSSPD/RDSSPQ` | Out of scope | [Shadow stacks disabled](review-rd.md#rdsspd-and-rdsspq) |
| 4-559 | `RDTSC` | Reviewed | [TSC reads and virtualization](review-rd.md#rdtsc-and-rdtscp) |
| 4-561 | `RDTSCP` | Reviewed | [TSC reads and virtualization](review-rd.md#rdtsc-and-rdtscp) |
| 4-563 | `REP` | Partial | [REP and the INS restart difference](review-rep.md#rep) · [SDM-04](intel-sdm-issues.md#sdm-04) |
| 4-565 | `REPE/REPZ` | Reviewed | [REPE and REPNE](review-rep.md#repe-and-repne) · [SDM-04](intel-sdm-issues.md#sdm-04) |
| 4-567 | `REPNE/REPNZ` | Reviewed | [REPE and REPNE](review-rep.md#repe-and-repne) · [SDM-04](intel-sdm-issues.md#sdm-04) |
| 4-569 | `RET` | Reviewed | [RET across modes](review-ret.md) |
| 4-582 | `RORX` | Reviewed | [RORX](review-rotate.md) |
| 4-583 | `ROUNDPD` | Reviewed | [Rounding and exceptions](review-rcp.md#rounding-and-exceptions) |
| 4-586 | `ROUNDPS` | Reviewed | [Rounding and exceptions](review-rcp.md#rounding-and-exceptions) |
| 4-588 | `ROUNDSD` | Reviewed | [Rounding and exceptions](review-rcp.md#rounding-and-exceptions) |
| 4-590 | `ROUNDSS` | Reviewed | [Rounding and exceptions](review-rcp.md#rounding-and-exceptions) |
| 4-592 | `RSM` | Partial | [RSM and save map limits](review-system-s.md#rsm) |
| 4-594 | `RSQRTPS` | Reviewed | [Reciprocal approximations](review-rcp.md#reciprocal-approximations) |
| 4-596 | `RSQRTSS` | Reviewed | [Reciprocal approximations](review-rcp.md#reciprocal-approximations) |
| 4-598 | `RSTORSSP` | Out of scope | [CET disabled](review-system-s.md#rstorssp-saveprevssp-and-setssbsy) |
| 4-601 | `SAHF` | Reviewed | [SAHF](review-sbb.md#sahf) |
| 4-603 | `SAL/SAR/SHL/SHR` | Reviewed | [Scalar shifts across modes](review-shift.md) · [Shift checks](shift-verification.md) · [SDM-08](intel-sdm-issues.md#sdm-08) |
| 4-608 | `SALC` | Reviewed | [SALC](review-sbb.md#salc) · [SDM-11](intel-sdm-issues.md#sdm-11) covers the footer only |
| 4-609 | `SARX/SHLX/SHRX` | Reviewed | [Scalar shifts across modes](review-shift.md) · [Shift checks](shift-verification.md) |
| 4-611 | `SAVEPREVSSP` | Out of scope | [CET disabled](review-system-s.md#rstorssp-saveprevssp-and-setssbsy) |
| 4-613 | `SBB` | Reviewed | [SBB](review-sbb.md#sbb) |
| 4-616 | `SCAS/SCASB/SCASW/SCASD` | Reviewed | [SCAS and STOS](review-rep.md#scas-and-stos) |
| 4-620 | `SENDUIPI` | Out of scope | [User interrupts disabled](review-system-s.md#senduipi) |
| 4-622 | `SERIALIZE` | Reviewed | [SERIALIZE and SFENCE](review-system-s.md#serialize-and-sfence) |
| 4-623 | `SETcc` | Reviewed | [SETcc](review-sbb.md#setcc) |
| 4-626 | `SETSSBSY` | Out of scope | [CET disabled](review-system-s.md#rstorssp-saveprevssp-and-setssbsy) |
| 4-628 | `SFENCE` | Reviewed | [SERIALIZE and SFENCE](review-system-s.md#serialize-and-sfence) |
| 4-629 | `SGDT` | Reviewed | [SGDT and SIDT](review-system-s.md#sgdt-and-sidt) |
| 4-631 | `SHA1MSG1` | Reviewed | [SHA instruction semantics and alignment](review-sha.md) |
| 4-632 | `SHA1MSG2` | Reviewed | [SHA instruction semantics and alignment](review-sha.md) |
| 4-633 | `SHA1NEXTE` | Reviewed | [SHA instruction semantics and alignment](review-sha.md) |
| 4-634 | `SHA1RNDS4` | Reviewed | [SHA instruction semantics and alignment](review-sha.md) |
| 4-636 | `SHA256MSG1` | Reviewed | [SHA instruction semantics and alignment](review-sha.md) |
| 4-637 | `SHA256MSG2` | Reviewed | [SHA instruction semantics and alignment](review-sha.md) |
| 4-638 | `SHA256RNDS2` | Reviewed | [SHA instruction semantics and alignment](review-sha.md) |
| 4-640 | `SHLD` | Reviewed | [Scalar shifts across modes](review-shift.md) · [Shift checks](shift-verification.md) |
| 4-643 | `SHRD` | Reviewed | [Scalar shifts across modes](review-shift.md) · [Shift checks](shift-verification.md) |
| 4-646 | `SHUFPD` | Reviewed | [SHUF and SQRT](review-shuf.md) |
| 4-651 | `SHUFPS` | Reviewed | [SHUF and SQRT](review-shuf.md) |
| 4-655 | `SIDT` | Reviewed | [SGDT and SIDT](review-system-s.md#sgdt-and-sidt) |
| 4-657 | `SLDT` | Reviewed | [SLDT and STR](review-sldt.md#sldt-and-str) |
| 4-659 | `SMSW` | Reviewed | [SMSW](review-sldt.md#smsw) |
| 4-661 | `SQRTPD` | Reviewed | [SHUF and SQRT](review-shuf.md) |
| 4-664 | `SQRTPS` | Reviewed | [SHUF and SQRT](review-shuf.md) |
| 4-667 | `SQRTSD` | Reviewed | [SHUF and SQRT](review-shuf.md) |
| 4-669 | `SQRTSS` | Reviewed | [SHUF and SQRT](review-shuf.md) |
| 4-671 | `STAC` | Reviewed | [STAC, STC and STD](review-st.md#setting-flags) |
| 4-672 | `STC` | Reviewed | [STAC, STC and STD](review-st.md#setting-flags) |
| 4-673 | `STD` | Reviewed | [STAC, STC and STD](review-st.md#setting-flags) |
| 4-674 | `STI` | Reviewed | [STI](review-st.md#interrupt-enable) |
| 4-676 | `STMXCSR` | Reviewed | [STMXCSR](review-st.md#mxcsr-stores-and-their-controls) |
| 4-677 | `STOS/STOSB/STOSW/STOSD/STOSQ` | Reviewed | [SCAS and STOS](review-rep.md#scas-and-stos) |
| 4-680 | `STR` | Reviewed | [SLDT and STR](review-sldt.md#sldt-and-str) |
| 4-682 | `STTILECFG` | Reviewed | [STTILECFG](review-sldt.md#sttilecfg) |
| 4-684 | `STUI` | Out of scope | [STUI](review-sldt.md#stui) |
| 4-685 | `SUB` | Reviewed | [Integer and SIMD subtraction](review-sub.md) |
| 4-687 | `SUBPD` | Reviewed | [Integer and SIMD subtraction](review-sub.md) |
| 4-690 | `SUBPS` | Reviewed | [Integer and SIMD subtraction](review-sub.md) |
| 4-693 | `SUBSD` | Reviewed | [Integer and SIMD subtraction](review-sub.md) |
| 4-695 | `SUBSS` | Reviewed | [Integer and SIMD subtraction](review-sub.md) |
| 4-697 | `SWAPGS` | Reviewed | [SWAPGS](review-syscall.md#swapgs) |
| 4-699 | `SYSCALL` | Reviewed | [SYSCALL and SYSRET](review-syscall.md#syscall-and-sysret) |
| 4-702 | `SYSENTER` | Reviewed | [SYSENTER and KVM interception](review-syscall.md#sysenter-and-sysexit) |
| 4-706 | `SYSEXIT` | Reviewed | [SYSEXIT](review-syscall.md#sysenter-and-sysexit) |
| 4-709 | `SYSRET` | Reviewed | [SYSCALL and SYSRET](review-syscall.md#syscall-and-sysret) |
| 4-712 | `TCMMIMFP16PS/TCMMRLFP16PS` | Out of scope | [Unavailable tile extensions](review-tile.md#unimplemented-extensions) |
| 4-715 | `TDPBF16PS` | Reviewed | [Matrix products](review-tile.md#matrix-products) |
| 4-717 | `TDPBSSD/TDPBSUD/TDPBUSD/TDPBUUD` | Reviewed | [Matrix products](review-tile.md#matrix-products) |
| 4-719 | `TDPFP16PS` | Out of scope | [Unavailable tile extensions](review-tile.md#unimplemented-extensions) |
| 4-721 | `TEST` | Reviewed | [TEST](review-test.md#test) |
| 4-723 | `TESTUI` | Out of scope | [Unavailable tile extensions](review-tile.md#unimplemented-extensions) |
| 4-724 | `TILELOADD/TILELOADDT1` | Reviewed | [Tile transfers and restart](review-tile.md#tile-memory-and-restart) |
| 4-726 | `TILERELEASE` | Reviewed | [Tile transfers and restart](review-tile.md#tile-memory-and-restart) |
| 4-727 | `TILESTORED` | Reviewed | [Tile transfers and restart](review-tile.md#tile-memory-and-restart) |
| 4-728 | `TILEZERO` | Reviewed | [Tile transfers and restart](review-tile.md#tile-memory-and-restart) |
| 4-729 | `TPAUSE` | Partial | [Deadline and carry observations](review-wait.md#tpause-and-umwait) |
| 4-731 | `TZCNT` | Reviewed | [TZCNT](review-test.md#tzcnt) |
| 4-733 | `UCOMISD` | Reviewed | [Scalar FP comparison](review-u.md#ucomisd-and-ucomiss) |
| 4-735 | `UCOMISS` | Reviewed | [Scalar FP comparison](review-u.md#ucomisd-and-ucomiss) |
| 4-737 | `UD` | Reviewed | [UD](review-test.md#ud) |
| 4-738 | `UIRET` | Out of scope | [Unavailable tile extensions](review-tile.md#unimplemented-extensions) |
| 4-740 | `UMONITOR` | Partial | [Monitor address checks](review-wait.md#umonitor) |
| 4-742 | `UMWAIT` | Partial | [Deadline and carry observations](review-wait.md#tpause-and-umwait) |
| 4-744 | `UNPCKHPD` | Reviewed | [Unpack operations](review-u.md) |
| 4-748 | `UNPCKHPS` | Reviewed | [Unpack operations](review-u.md) |
| 4-752 | `UNPCKLPD` | Reviewed | [Unpack operations](review-u.md) |
| 4-756 | `UNPCKLPS` | Reviewed | [Unpack operations](review-u.md) |
| 4-760 | `URDMSR` | Out of scope | [User MSR access](review-wait.md#urdmsr-and-uwrmsr) |
| 4-762 | `UWRMSR` | Out of scope | [User MSR access](review-wait.md#urdmsr-and-uwrmsr) |

## Chapter 5 · V (272)

| Page | Instruction | Review | Evidence or remaining work |
| --- | --- | --- | --- |
| 5-1 | `VADDPH` | Reviewed | [Half-precision addition and comparison](review-vadd.md) |
| 5-3 | `VADDSH` | Reviewed | [Half-precision addition and comparison](review-vadd.md) |
| 5-4 | `VALIGND/VALIGNQ` | Reviewed | [Alignment and blending](review-valign.md#valign-and-vblendm) |
| 5-7 | `VBCSTNEBF162PS` | Out of scope | [Disabled AVX-NE-CONVERT](review-vcvtne.md) |
| 5-8 | `VBCSTNESH2PS` | Out of scope | [Disabled AVX-NE-CONVERT](review-vcvtne.md) |
| 5-9 | `VBLENDMPD/VBLENDMPS` | Reviewed | [Alignment and blending](review-valign.md#valign-and-vblendm) |
| 5-12 | `VBROADCAST` | Reviewed | [Broadcasts](review-valign.md#vbroadcast) |
| 5-20 | `VCMPPH` | Reviewed | [Half-precision addition and comparison](review-vadd.md) |
| 5-22 | `VCMPSH` | Reviewed | [Half-precision addition and comparison](review-vadd.md) |
| 5-24 | `VCOMISH` | Reviewed | [Half-precision addition and comparison](review-vadd.md) |
| 5-26 | `VCOMPRESSPD` | Reviewed | [Compression](review-valign.md#vcompress) |
| 5-28 | `VCOMPRESSPS` | Reviewed | [Compression](review-valign.md#vcompress) |
| 5-30 | `VCVTDQ2PH` | Reviewed | [Packed FP16 conversions](review-vcvtph.md) |
| 5-32 | `VCVTNE2PS2BF16` | Reviewed | [BF16 conversion and disabled VEX forms](review-vcvtne.md) |
| 5-34 | `VCVTNEEBF162PS` | Out of scope | [Disabled AVX-NE-CONVERT](review-vcvtne.md) |
| 5-35 | `VCVTNEEPH2PS` | Out of scope | [Disabled AVX-NE-CONVERT](review-vcvtne.md) |
| 5-36 | `VCVTNEOBF162PS` | Out of scope | [Disabled AVX-NE-CONVERT](review-vcvtne.md) |
| 5-37 | `VCVTNEOPH2PS` | Out of scope | [Disabled AVX-NE-CONVERT](review-vcvtne.md) |
| 5-38 | `VCVTNEPS2BF16` | Reviewed | [BF16 conversion and disabled VEX forms](review-vcvtne.md) |
| 5-40 | `VCVTPD2PH` | Reviewed | [Packed FP16 conversions](review-vcvtph.md) |
| 5-42 | `VCVTPD2QQ` | Reviewed | [Packed floating-point conversions](review-vcvtpd.md) |
| 5-44 | `VCVTPD2UDQ` | Reviewed | [Packed floating-point conversions](review-vcvtpd.md) |
| 5-47 | `VCVTPD2UQQ` | Reviewed | [Packed floating-point conversions](review-vcvtpd.md) |
| 5-50 | `VCVTPH2DQ` | Reviewed | [Packed FP16 conversions](review-vcvtph.md) |
| 5-52 | `VCVTPH2PD` | Reviewed | [Packed FP16 conversions](review-vcvtph.md) |
| 5-54 | `VCVTPH2PS/VCVTPH2PSX` | Reviewed | [Packed FP16 conversions](review-vcvtph.md) |
| 5-58 | `VCVTPH2QQ` | Reviewed | [Packed FP16 conversions](review-vcvtph.md) |
| 5-60 | `VCVTPH2UDQ` | Reviewed | [Packed FP16 conversions](review-vcvtph.md) |
| 5-62 | `VCVTPH2UQQ` | Reviewed | [Packed FP16 conversions](review-vcvtph.md) |
| 5-64 | `VCVTPH2UW` | Reviewed | [Packed FP16 conversions](review-vcvtph.md) |
| 5-66 | `VCVTPH2W` | Reviewed | [Packed FP16 conversions](review-vcvtph.md) |
| 5-68 | `VCVTPS2PH` | Reviewed | [Packed FP16 conversions](review-vcvtph.md) |
| 5-72 | `VCVTPS2PHX` | Reviewed | [Packed FP16 conversions](review-vcvtph.md) |
| 5-74 | `VCVTPS2QQ` | Reviewed | [Packed floating-point conversions](review-vcvtpd.md) |
| 5-76 | `VCVTPS2UDQ` | Reviewed | [Packed floating-point conversions](review-vcvtpd.md) |
| 5-79 | `VCVTPS2UQQ` | Reviewed | [Packed floating-point conversions](review-vcvtpd.md) |
| 5-81 | `VCVTQQ2PD` | Reviewed | [Packed floating-point conversions](review-vcvtpd.md) |
| 5-83 | `VCVTQQ2PH` | Reviewed | [Packed FP16 conversions](review-vcvtph.md) |
| 5-85 | `VCVTQQ2PS` | Reviewed | [Packed floating-point conversions](review-vcvtpd.md) |
| 5-87 | `VCVTSD2SH` | Reviewed | [Scalar conversions](review-vcvts.md) |
| 5-88 | `VCVTSD2USI` | Reviewed | [Scalar conversions](review-vcvts.md) |
| 5-90 | `VCVTSH2SD` | Reviewed | [Scalar conversions](review-vcvts.md) |
| 5-91 | `VCVTSH2SI` | Reviewed | [Scalar conversions](review-vcvts.md) |
| 5-93 | `VCVTSH2SS` | Reviewed | [Scalar conversions](review-vcvts.md) |
| 5-94 | `VCVTSH2USI` | Reviewed | [Scalar conversions](review-vcvts.md) |
| 5-96 | `VCVTSI2SH` | Reviewed | [Scalar conversions](review-vcvts.md) |
| 5-98 | `VCVTSS2SH` | Reviewed | [Scalar conversions](review-vcvts.md) |
| 5-99 | `VCVTSS2USI` | Reviewed | [Scalar conversions](review-vcvts.md) |
| 5-101 | `VCVTTPD2QQ` | Reviewed | [Packed floating-point conversions](review-vcvtpd.md) |
| 5-103 | `VCVTTPD2UDQ` | Reviewed | [Packed floating-point conversions](review-vcvtpd.md) |
| 5-105 | `VCVTTPD2UQQ` | Reviewed | [Packed floating-point conversions](review-vcvtpd.md) |
| 5-107 | `VCVTTPH2DQ` | Reviewed | [FP16 truncation](review-vcvtu.md#fp16-truncation) |
| 5-109 | `VCVTTPH2QQ` | Reviewed | [FP16 truncation](review-vcvtu.md#fp16-truncation) |
| 5-111 | `VCVTTPH2UDQ` | Reviewed | [FP16 truncation](review-vcvtu.md#fp16-truncation) |
| 5-113 | `VCVTTPH2UQQ` | Reviewed | [FP16 truncation](review-vcvtu.md#fp16-truncation) |
| 5-115 | `VCVTTPH2UW` | Reviewed | [FP16 truncation](review-vcvtu.md#fp16-truncation) |
| 5-117 | `VCVTTPH2W` | Reviewed | [FP16 truncation](review-vcvtu.md#fp16-truncation) |
| 5-119 | `VCVTTPS2QQ` | Reviewed | [Packed floating-point conversions](review-vcvtpd.md) |
| 5-121 | `VCVTTPS2UDQ` | Reviewed | [Packed floating-point conversions](review-vcvtpd.md) |
| 5-123 | `VCVTTPS2UQQ` | Reviewed | [Packed floating-point conversions](review-vcvtpd.md) |
| 5-125 | `VCVTTSD2USI` | Reviewed | [Scalar conversions](review-vcvts.md) |
| 5-127 | `VCVTTSH2SI` | Reviewed | [Scalar conversions](review-vcvts.md) |
| 5-128 | `VCVTTSH2USI` | Reviewed | [Scalar conversions](review-vcvts.md) |
| 5-129 | `VCVTTSS2USI` | Reviewed | [Scalar conversions](review-vcvts.md) |
| 5-131 | `VCVTUDQ2PD` | Reviewed | [Conversions from integers](review-vcvtu.md#integer-sources) |
| 5-133 | `VCVTUDQ2PH` | Reviewed | [Conversions from integers](review-vcvtu.md#integer-sources) |
| 5-135 | `VCVTUDQ2PS` | Reviewed | [Conversions from integers](review-vcvtu.md#integer-sources) |
| 5-138 | `VCVTUQQ2PD` | Reviewed | [Conversions from integers](review-vcvtu.md#integer-sources) |
| 5-140 | `VCVTUQQ2PH` | Reviewed | [Conversions from integers](review-vcvtu.md#integer-sources) |
| 5-142 | `VCVTUQQ2PS` | Reviewed | [Conversions from integers](review-vcvtu.md#integer-sources) |
| 5-144 | `VCVTUSI2SD` | Reviewed | [Scalar conversions](review-vcvts.md) |
| 5-146 | `VCVTUSI2SH` | Reviewed | [Scalar conversions](review-vcvts.md) |
| 5-148 | `VCVTUSI2SS` | Reviewed | [Scalar conversions](review-vcvts.md) |
| 5-150 | `VCVTUW2PH` | Reviewed | [Conversions from integers](review-vcvtu.md#integer-sources) |
| 5-152 | `VCVTW2PH` | Reviewed | [Conversions from integers](review-vcvtu.md#integer-sources) |
| 5-154 | `VDBPSADBW` | Reviewed | [SAD and BF16 dot product](review-vexpand.md#vdbpsadbw-and-vdpbf16ps) |
| 5-157 | `VDIVPH` | Reviewed | [FP16 division](review-vcomplex.md#vdivph-and-vdivsh) |
| 5-159 | `VDIVSH` | Reviewed | [FP16 division](review-vcomplex.md#vdivph-and-vdivsh) |
| 5-160 | `VDPBF16PS` | Reviewed | [SAD and BF16 dot product](review-vexpand.md#vdbpsadbw-and-vdpbf16ps) |
| 5-162 | `VERR/VERW` | Partial | [Selector verification and AMD differences](review-verr.md) |
| 5-164 | `VEXPANDPD` | Reviewed | [Masked expansion](review-vexpand.md#vexpandpd-and-vexpandps) |
| 5-166 | `VEXPANDPS` | Reviewed | [Masked expansion](review-vexpand.md#vexpandpd-and-vexpandps) |
| 5-168 | `VEXTRACTF128/VEXTRACTF32x4/VEXTRACTF64x2/VEXTRACTF32x8/VEXTRACTF64x4` | Reviewed | [Lane extraction](review-vexpand.md#vextract) |
| 5-174 | `VEXTRACTI128/VEXTRACTI32x4/VEXTRACTI64x2/VEXTRACTI32x8/VEXTRACTI64x4` | Reviewed | [Lane extraction](review-vexpand.md#vextract) |
| 5-180 | `VFCMADDCPH/VFMADDCPH` | Reviewed | [Complex arithmetic](review-vcomplex.md#complex-arithmetic) |
| 5-183 | `VFCMADDCSH/VFMADDCSH` | Reviewed | [Complex arithmetic](review-vcomplex.md#complex-arithmetic) |
| 5-185 | `VFCMULCPH/VFMULCPH` | Reviewed | [Complex arithmetic](review-vcomplex.md#complex-arithmetic) |
| 5-189 | `VFCMULCSH/VFMULCSH` | Reviewed | [Complex arithmetic](review-vcomplex.md#complex-arithmetic) |
| 5-191 | `VFIXUPIMMPD` | Reviewed | [Classification and response tables](review-vfixup.md) |
| 5-195 | `VFIXUPIMMPS` | Reviewed | [Classification and response tables](review-vfixup.md) |
| 5-199 | `VFIXUPIMMSD` | Reviewed | [Classification and response tables](review-vfixup.md) |
| 5-203 | `VFIXUPIMMSS` | Reviewed | [Classification and response tables](review-vfixup.md) |
| 5-207 | `VFMADD132PD/VFMADD213PD/VFMADD231PD` | Reviewed | [Packed and scalar FMA](review-fma.md) |
| 5-214 | `VF[,N]MADD[132,213,231]PH` | Reviewed | [Half-precision FMA](review-fma16.md#operand-order-and-signs) |
| 5-220 | `VFMADD132PS/VFMADD213PS/VFMADD231PS` | Reviewed | [Packed and scalar FMA](review-fma.md) |
| 5-226 | `VFMADD132SD/VFMADD213SD/VFMADD231SD` | Reviewed | [Packed and scalar FMA](review-fma.md) |
| 5-229 | `VF[,N]MADD[132,213,231]SH` | Reviewed | [Half-precision FMA](review-fma16.md#operand-order-and-signs) |
| 5-232 | `VFMADD132SS/VFMADD213SS/VFMADD231SS` | Reviewed | [Packed and scalar FMA](review-fma.md) |
| 5-235 | `VFMADDSUB132PD/VFMADDSUB213PD/VFMADDSUB231PD` | Reviewed | [Alternating packed FMA](review-fma-alt.md) |
| 5-243 | `VFMADDSUB132PH/VFMADDSUB213PH/VFMADDSUB231PH` | Reviewed | [Half-precision FMA](review-fma16.md#operand-order-and-signs) |
| 5-248 | `VFMADDSUB132PS/VFMADDSUB213PS/VFMADDSUB231PS` | Reviewed | [Alternating packed FMA](review-fma-alt.md) |
| 5-256 | `VFMSUB132PD/VFMSUB213PD/VFMSUB231PD` | Reviewed | [Packed and scalar FMA](review-fma.md) |
| 5-263 | `VF[,N]MSUB[132,213,231]PH` | Reviewed | [Half-precision FMA](review-fma16.md#operand-order-and-signs) |
| 5-269 | `VFMSUB132PS/VFMSUB213PS/VFMSUB231PS` | Reviewed | [Packed and scalar FMA](review-fma.md) |
| 5-276 | `VFMSUB132SD/VFMSUB213SD/VFMSUB231SD` | Reviewed | [Packed and scalar FMA](review-fma.md) |
| 5-279 | `VF[,N]MSUB[132,213,231]SH` | Reviewed | [Half-precision FMA](review-fma16.md#operand-order-and-signs) |
| 5-282 | `VFMSUB132SS/VFMSUB213SS/VFMSUB231SS` | Reviewed | [Packed and scalar FMA](review-fma.md) |
| 5-285 | `VFMSUBADD132PD/VFMSUBADD213PD/VFMSUBADD231PD` | Reviewed | [Alternating packed FMA](review-fma-alt.md) |
| 5-292 | `VFMSUBADD132PH/VFMSUBADD213PH/VFMSUBADD231PH` | Reviewed | [Half-precision FMA](review-fma16.md#operand-order-and-signs) |
| 5-297 | `VFMSUBADD132PS/VFMSUBADD213PS/VFMSUBADD231PS` | Reviewed | [Alternating packed FMA](review-fma-alt.md) |
| 5-305 | `VFNMADD132PD/VFNMADD213PD/VFNMADD231PD` | Reviewed | [Packed and scalar FMA](review-fma.md) |
| 5-312 | `VFNMADD132PS/VFNMADD213PS/VFNMADD231PS` | Reviewed | [Packed and scalar FMA](review-fma.md) |
| 5-319 | `VFNMADD132SD/VFNMADD213SD/VFNMADD231SD` | Reviewed | [Packed and scalar FMA](review-fma.md) |
| 5-322 | `VFNMADD132SS/VFNMADD213SS/VFNMADD231SS` | Reviewed | [Packed and scalar FMA](review-fma.md) |
| 5-325 | `VFNMSUB132PD/VFNMSUB213PD/VFNMSUB231PD` | Reviewed | [Packed and scalar FMA](review-fma.md) |
| 5-332 | `VFNMSUB132PS/VFNMSUB213PS/VFNMSUB231PS` | Reviewed | [Packed and scalar FMA](review-fma.md) |
| 5-339 | `VFNMSUB132SD/VFNMSUB213SD/VFNMSUB231SD` | Reviewed | [Packed and scalar FMA](review-fma.md) |
| 5-342 | `VFNMSUB132SS/VFNMSUB213SS/VFNMSUB231SS` | Reviewed | [Packed and scalar FMA](review-fma.md) |
| 5-345 | `VFPCLASSPD` | Reviewed | [Floating-point classification](review-fpclass.md) |
| 5-348 | `VFPCLASSPH` | Reviewed | [Floating-point classification](review-fpclass.md) |
| 5-351 | `VFPCLASSPS` | Reviewed | [Floating-point classification](review-fpclass.md) |
| 5-353 | `VFPCLASSSD` | Reviewed | [Floating-point classification](review-fpclass.md) |
| 5-355 | `VFPCLASSSH` | Reviewed | [Floating-point classification](review-fpclass.md) |
| 5-356 | `VFPCLASSSS` | Reviewed | [Floating-point classification](review-fpclass.md) |
| 5-358 | `VGATHERDPD/VGATHERQPD` | Reviewed | [Gather results and restart behavior](review-gather.md#fault-results-and-remaining-differences) |
| 5-362 | `VGATHERDPS/VGATHERDPD` | Reviewed | [Gather results and restart behavior](review-gather.md#fault-results-and-remaining-differences) |
| 5-365 | `VGATHERDPS/VGATHERQPS` | Partial | [Unused VEX mask dwords on Xeon](review-gather.md#unused-vex-mask-dwords-on-xeon) |
| 5-369 | `VGATHERQPS/VGATHERQPD` | Reviewed | [Gather results and restart behavior](review-gather.md#fault-results-and-remaining-differences) |
| 5-372 | `VGETEXPPD` | Reviewed | [Exponent extraction](review-getexp.md) |
| 5-376 | `VGETEXPPH` | Reviewed | [Exponent extraction](review-getexp.md) |
| 5-379 | `VGETEXPPS` | Reviewed | [Exponent extraction](review-getexp.md) |
| 5-383 | `VGETEXPSD` | Reviewed | [Exponent extraction](review-getexp.md) |
| 5-385 | `VGETEXPSH` | Reviewed | [Exponent extraction](review-getexp.md) |
| 5-387 | `VGETEXPSS` | Reviewed | [Exponent extraction](review-getexp.md) |
| 5-389 | `VGETMANTPD` | Reviewed | [Mantissa extraction](review-getmant.md) |
| 5-393 | `VGETMANTPH` | Reviewed | [Mantissa extraction](review-getmant.md) |
| 5-397 | `VGETMANTPS` | Reviewed | [Mantissa extraction](review-getmant.md) |
| 5-400 | `VGETMANTSD` | Reviewed | [Mantissa extraction](review-getmant.md) |
| 5-402 | `VGETMANTSH` | Reviewed | [Mantissa extraction](review-getmant.md) |
| 5-404 | `VGETMANTSS` | Reviewed | [Mantissa extraction](review-getmant.md) |
| 5-406 | `VINSERTF128/VINSERTF32x4/VINSERTF64x2/VINSERTF32x8/VINSERTF64x4` | Reviewed | [Vector inserts and AMD alignment checks](review-insert.md#alignment-checking) |
| 5-411 | `VINSERTI128/VINSERTI32x4/VINSERTI64x2/VINSERTI32x8/VINSERTI64x4` | Reviewed | [Vector inserts and AMD alignment checks](review-insert.md#alignment-checking) |
| 5-416 | `VMASKMOV` | Reviewed | [Masked floating-point transfers](review-insert.md#vmaskmovps-and-vmaskmovpd) |
| 5-419 | `VMAXPH` | Reviewed | [FP16 extrema](review-vmaxph.md#maximum-and-minimum) |
| 5-421 | `VMAXSH` | Reviewed | [FP16 extrema](review-vmaxph.md#maximum-and-minimum) |
| 5-423 | `VMINPH` | Reviewed | [FP16 extrema](review-vmaxph.md#maximum-and-minimum) |
| 5-425 | `VMINSH` | Reviewed | [FP16 extrema](review-vmaxph.md#maximum-and-minimum) |
| 5-427 | `VMOVSH` | Reviewed | [VMOVSH](review-vmaxph.md#vmovsh) |
| 5-429 | `VMOVW` | Reviewed | [VMOVW](review-vmaxph.md#vmovw) |
| 5-430 | `VMULPH` | Reviewed | [FP16 multiplication](review-vmaxph.md#multiplication) |
| 5-432 | `VMULSH` | Reviewed | [FP16 multiplication](review-vmaxph.md#multiplication) |
| 5-433 | `VP2INTERSECTD/VP2INTERSECTQ` | Reviewed | [Intersection masks and unavailable CPU support](review-vpblend.md#intersections) |
| 5-435 | `VPBLENDD` | Reviewed | [Integer blends](review-vpblend.md#blends) |
| 5-437 | `VPBLENDMB/VPBLENDMW` | Reviewed | [Integer blends](review-vpblend.md#blends) |
| 5-439 | `VPBLENDMD/VPBLENDMQ` | Reviewed | [Integer blends](review-vpblend.md#blends) |
| 5-442 | `VPBROADCAST` | Reviewed | [Integer broadcasts](review-vpblend.md#broadcasts) |
| 5-451 | `VPBROADCASTB/W/D/Q` | Reviewed | [Integer broadcasts](review-vpblend.md#broadcasts) |
| 5-454 | `VPBROADCASTM` | Reviewed | [Integer broadcasts](review-vpblend.md#broadcasts) |
| 5-456 | `VPCMPB/VPCMPUB` | Reviewed | [Integer compare predicates](review-vpcmp.md#compare-predicates) |
| 5-459 | `VPCMPD/VPCMPUD` | Reviewed | [Integer compare predicates](review-vpcmp.md#compare-predicates) |
| 5-462 | `VPCMPQ/VPCMPUQ` | Reviewed | [Integer compare predicates](review-vpcmp.md#compare-predicates) |
| 5-465 | `VPCMPW/VPCMPUW` | Reviewed | [Integer compare predicates](review-vpcmp.md#compare-predicates) |
| 5-468 | `VPCOMPRESSB/VCOMPRESSW` | Reviewed | [Integer compression](review-vpcmp.md#compression) |
| 5-471 | `VPCOMPRESSD` | Reviewed | [Integer compression](review-vpcmp.md#compression) |
| 5-473 | `VPCOMPRESSQ` | Reviewed | [Integer compression](review-vpcmp.md#compression) |
| 5-475 | `VPCONFLICTD/Q` | Reviewed | [Conflict detection](review-vpcmp.md#conflict-detection) |
| 5-478 | `VPDPB[SU,UU,SS]D[,S]` | Out of scope | [Disabled VNNI extensions](review-vpdp.md#encoding-and-feature-selection) |
| 5-481 | `VPDPBUSD` | Reviewed | [Integer dot products](review-vpdp.md#implemented-arithmetic) |
| 5-484 | `VPDPBUSDS` | Reviewed | [Integer dot products](review-vpdp.md#implemented-arithmetic) |
| 5-487 | `VPDPWSSD` | Reviewed | [Integer dot products](review-vpdp.md#implemented-arithmetic) |
| 5-489 | `VPDPWSSDS` | Reviewed | [Integer dot products](review-vpdp.md#implemented-arithmetic) |
| 5-491 | `VPDPW[SU,US,UU]D[,S]` | Out of scope | [Disabled VNNI extensions](review-vpdp.md#encoding-and-feature-selection) |
| 5-494 | `VPERM2F128` | Reviewed | [Permutation controls and source widths](review-vperm.md) |
| 5-496 | `VPERM2I128` | Reviewed | [Permutation controls and source widths](review-vperm.md) |
| 5-498 | `VPERMB` | Reviewed | [Permutation controls and source widths](review-vperm.md) |
| 5-500 | `VPERMD/VPERMW` | Reviewed | [Permutation controls and source widths](review-vperm.md) |
| 5-503 | `VPERMI2B` | Reviewed | [Two-table permutations](review-vpermi2.md#two-table-permutations) |
| 5-505 | `VPERMI2W/D/Q/PS/PD` | Reviewed | [Two-table permutations](review-vpermi2.md#two-table-permutations) |
| 5-511 | `VPERMILPD` | Reviewed | [Permutation controls and source widths](review-vperm.md) |
| 5-517 | `VPERMILPS` | Reviewed | [Permutation controls and source widths](review-vperm.md) |
| 5-522 | `VPERMPD` | Reviewed | [Permutation controls and source widths](review-vperm.md) |
| 5-526 | `VPERMPS` | Reviewed | [Permutation controls and source widths](review-vperm.md) |
| 5-529 | `VPERMQ` | Reviewed | [Permutation controls and source widths](review-vperm.md) |
| 5-533 | `VPERMT2B` | Reviewed | [Two-table permutations](review-vpermi2.md#two-table-permutations) |
| 5-535 | `VPERMT2W/D/Q/PS/PD` | Reviewed | [Two-table permutations](review-vpermi2.md#two-table-permutations) |
| 5-541 | `VPEXPANDB/VPEXPANDW` | Reviewed | [Integer expansion](review-vpermi2.md#integer-expansion) |
| 5-544 | `VPEXPANDD` | Reviewed | [Integer expansion](review-vpermi2.md#integer-expansion) |
| 5-546 | `VPEXPANDQ` | Reviewed | [Integer expansion](review-vpermi2.md#integer-expansion) |
| 5-548 | `VPGATHERDD/VPGATHERDQ` | Reviewed | [Gather results and restart behavior](review-gather.md#fault-results-and-remaining-differences) |
| 5-551 | `VPGATHERDD/VPGATHERQD` | Partial | [Unused VEX mask dwords on Xeon](review-gather.md#unused-vex-mask-dwords-on-xeon) |
| 5-555 | `VPGATHERDQ/VPGATHERQQ` | Reviewed | [Gather results and restart behavior](review-gather.md#fault-results-and-remaining-differences) |
| 5-559 | `VPGATHERQD/VPGATHERQQ` | Reviewed | [Gather results and restart behavior](review-gather.md#fault-results-and-remaining-differences) |
| 5-562 | `VPLZCNTD/Q` | Reviewed | [Leading zeros, IFMA and masked transfers](review-vplzcnt.md) |
| 5-565 | `VPMADD52HUQ` | Reviewed | [Leading zeros, IFMA and masked transfers](review-vplzcnt.md) |
| 5-568 | `VPMADD52LUQ` | Reviewed | [Leading zeros, IFMA and masked transfers](review-vplzcnt.md) |
| 5-571 | `VPMASKMOV` | Reviewed | [Leading zeros, IFMA and masked transfers](review-vplzcnt.md) |
| 5-574 | `VPMOVB2M/VPMOVW2M/VPMOVD2M/VPMOVQ2M` | Reviewed | [Vector and mask transfers](review-vpmov.md#mask-transfers) |
| 5-577 | `VPMOVDB/VPMOVSDB/VPMOVUSDB` | Reviewed | [Narrowing writes](review-vpmov.md#narrowing) |
| 5-581 | `VPMOVDW/VPMOVSDW/VPMOVUSDW` | Reviewed | [Narrowing writes](review-vpmov.md#narrowing) |
| 5-585 | `VPMOVM2B/VPMOVM2W/VPMOVM2D/VPMOVM2Q` | Reviewed | [Vector and mask transfers](review-vpmov.md#mask-transfers) |
| 5-588 | `VPMOVQB/VPMOVSQB/VPMOVUSQB` | Reviewed | [Narrowing writes](review-vpmov.md#narrowing) |
| 5-592 | `VPMOVQD/VPMOVSQD/VPMOVUSQD` | Reviewed | [Narrowing writes](review-vpmov.md#narrowing) |
| 5-596 | `VPMOVQW/VPMOVSQW/VPMOVUSQW` | Reviewed | [Narrowing writes](review-vpmov.md#narrowing) |
| 5-600 | `VPMOVWB/VPMOVSWB/VPMOVUSWB` | Reviewed | [Narrowing writes](review-vpmov.md#narrowing) |
| 5-604 | `VPMULTISHIFTQB` | Reviewed | [Bit counts, rotations and double shifts](review-vprol.md) |
| 5-606 | `VPOPCNT` | Reviewed | [Bit counts, rotations and double shifts](review-vprol.md) |
| 5-610 | `VPROLD/VPROLVD/VPROLQ/VPROLVQ` | Reviewed | [Bit counts, rotations and double shifts](review-vprol.md) |
| 5-614 | `VPRORD/VPRORVD/VPRORQ/VPRORVQ` | Reviewed | [Bit counts, rotations and double shifts](review-vprol.md) |
| 5-618 | `VPSCATTERDD/VPSCATTERDQ/VPSCATTERQD/VPSCATTERQQ` | Reviewed | [Scatter stores, traps and restart](review-scatter.md) |
| 5-622 | `VPSHLD` | Reviewed | [Bit counts, rotations and double shifts](review-vprol.md) |
| 5-625 | `VPSHLDV` | Reviewed | [Bit counts, rotations and double shifts](review-vprol.md) |
| 5-628 | `VPSHRD` | Reviewed | [Bit counts, rotations and double shifts](review-vprol.md) |
| 5-631 | `VPSHRDV` | Reviewed | [Bit counts, rotations and double shifts](review-vprol.md) |
| 5-634 | `VPSHUFBITQMB` | Reviewed | [Shuffle bits](review-vptest.md#vpshufbitqmb) |
| 5-636 | `VPSLLVW/VPSLLVD/VPSLLVQ` | Reviewed | [Variable shifts](review-vptest.md#variable-shifts) |
| 5-641 | `VPSRAVW/VPSRAVD/VPSRAVQ` | Reviewed | [Variable shifts](review-vptest.md#variable-shifts) |
| 5-646 | `VPSRLVW/VPSRLVD/VPSRLVQ` | Reviewed | [Variable shifts](review-vptest.md#variable-shifts) |
| 5-651 | `VPTERNLOGD/VPTERNLOGQ` | Reviewed | [Ternary logic](review-vptest.md#vpternlogd-and-vpternlogq) |
| 5-654 | `VPTESTMB/VPTESTMW/VPTESTMD/VPTESTMQ` | Reviewed | [Test masks](review-vptest.md#vptestm-and-vptestnm) |
| 5-657 | `VPTESTNMB/W/D/Q` | Reviewed | [Test masks](review-vptest.md#vptestm-and-vptestnm) |
| 5-661 | `VRANGEPD` | Reviewed | [Range selection, signs and exceptions](review-vrange.md) |
| 5-665 | `VRANGEPS` | Reviewed | [Range selection, signs and exceptions](review-vrange.md) |
| 5-668 | `VRANGESD` | Reviewed | [Range selection, signs and exceptions](review-vrange.md) |
| 5-671 | `VRANGESS` | Reviewed | [Range selection, signs and exceptions](review-vrange.md) |
| 5-674 | `VRCP14PD` | Reviewed | [Reciprocal accuracy and exceptional inputs](review-vrcp.md) |
| 5-676 | `VRCP14PS` | Reviewed | [Reciprocal accuracy and exceptional inputs](review-vrcp.md) |
| 5-678 | `VRCP14SD` | Reviewed | [Reciprocal accuracy and exceptional inputs](review-vrcp.md) |
| 5-680 | `VRCP14SS` | Reviewed | [Reciprocal accuracy and exceptional inputs](review-vrcp.md) |
| 5-682 | `VRCPPH` | Reviewed | [Reciprocal accuracy and exceptional inputs](review-vrcp.md) |
| 5-684 | `VRCPSH` | Reviewed | [Reciprocal accuracy and exceptional inputs](review-vrcp.md) |
| 5-685 | `VREDUCEPD` | Reviewed | [Reduction and exceptions](review-vreduce.md#reduction-and-exceptions) |
| 5-688 | `VREDUCEPH` | Reviewed | [Reduction and exceptions](review-vreduce.md#reduction-and-exceptions) |
| 5-691 | `VREDUCEPS` | Reviewed | [Reduction and exceptions](review-vreduce.md#reduction-and-exceptions) |
| 5-693 | `VREDUCESD` | Reviewed | [Reduction and exceptions](review-vreduce.md#reduction-and-exceptions) |
| 5-695 | `VREDUCESH` | Reviewed | [Reduction and exceptions](review-vreduce.md#reduction-and-exceptions) |
| 5-697 | `VREDUCESS` | Reviewed | [Reduction and exceptions](review-vreduce.md#reduction-and-exceptions) |
| 5-699 | `VRNDSCALEPD` | Reviewed | [Rounding and exception priority](review-vrndscale.md#rounding-and-exception-priority) |
| 5-702 | `VRNDSCALEPH` | Reviewed | [Rounding and exception priority](review-vrndscale.md#rounding-and-exception-priority) |
| 5-705 | `VRNDSCALEPS` | Reviewed | [Rounding and exception priority](review-vrndscale.md#rounding-and-exception-priority) |
| 5-708 | `VRNDSCALESD` | Reviewed | [Rounding and exception priority](review-vrndscale.md#rounding-and-exception-priority) |
| 5-710 | `VRNDSCALESH` | Reviewed | [Rounding and exception priority](review-vrndscale.md#rounding-and-exception-priority) |
| 5-712 | `VRNDSCALESS` | Reviewed | [Rounding and exception priority](review-vrndscale.md#rounding-and-exception-priority) |
| 5-714 | `VRSQRT14PD` | Reviewed | [Reciprocal accuracy and exceptional inputs](review-vrcp.md) |
| 5-716 | `VRSQRT14PS` | Reviewed | [Reciprocal accuracy and exceptional inputs](review-vrcp.md) |
| 5-718 | `VRSQRT14SD` | Reviewed | [Reciprocal accuracy and exceptional inputs](review-vrcp.md) |
| 5-720 | `VRSQRT14SS` | Reviewed | [Reciprocal accuracy and exceptional inputs](review-vrcp.md) |
| 5-722 | `VRSQRTPH` | Reviewed | [Reciprocal accuracy and exceptional inputs](review-vrcp.md) |
| 5-724 | `VRSQRTSH` | Reviewed | [Reciprocal accuracy and exceptional inputs](review-vrcp.md) |
| 5-725 | `VSCALEFPD` | Reviewed | [Scaling by a power of two](review-vscalef.md) |
| 5-728 | `VSCALEFPH` | Reviewed | [Scaling by a power of two](review-vscalef.md) |
| 5-731 | `VSCALEFPS` | Reviewed | [Scaling by a power of two](review-vscalef.md) |
| 5-734 | `VSCALEFSD` | Reviewed | [Scaling by a power of two](review-vscalef.md) |
| 5-736 | `VSCALEFSH` | Reviewed | [Scaling by a power of two](review-vscalef.md) |
| 5-738 | `VSCALEFSS` | Reviewed | [Scaling by a power of two](review-vscalef.md) |
| 5-740 | `VSCATTERDPS/VSCATTERDPD/VSCATTERQPS/VSCATTERQPD` | Reviewed | [Scatter stores, traps and restart](review-scatter.md) |
| 5-744 | `VSHA512MSG1` | Out of scope | [Disabled SHA512 and SM extensions](review-vshuf.md#encoding-and-feature-checks) |
| 5-746 | `VSHA512MSG2` | Out of scope | [Disabled SHA512 and SM extensions](review-vshuf.md#encoding-and-feature-checks) |
| 5-748 | `VSHA512RNDS2` | Out of scope | [Disabled SHA512 and SM extensions](review-vshuf.md#encoding-and-feature-checks) |
| 5-750 | `VSHUFF32x4/VSHUFF64x2/VSHUFI32x4/VSHUFI64x2` | Reviewed | [Cross-lane shuffles](review-vshuf.md#vshuf-at-128-bit-granularity) |
| 5-755 | `VSM3MSG1` | Out of scope | [Disabled SHA512 and SM extensions](review-vshuf.md#encoding-and-feature-checks) |
| 5-757 | `VSM3MSG2` | Out of scope | [Disabled SHA512 and SM extensions](review-vshuf.md#encoding-and-feature-checks) |
| 5-759 | `VSM3RNDS2` | Out of scope | [Disabled SHA512 and SM extensions](review-vshuf.md#encoding-and-feature-checks) |
| 5-761 | `VSM4KEY4` | Out of scope | [Disabled SHA512 and SM extensions](review-vshuf.md#encoding-and-feature-checks) |
| 5-763 | `VSM4RNDS4` | Out of scope | [Disabled SHA512 and SM extensions](review-vshuf.md#encoding-and-feature-checks) |
| 5-765 | `VSQRTPH` | Reviewed | [Half-precision arithmetic](review-vsub.md#half-precision-arithmetic) |
| 5-767 | `VSQRTSH` | Reviewed | [Half-precision arithmetic](review-vsub.md#half-precision-arithmetic) |
| 5-768 | `VSUBPH` | Reviewed | [Half-precision arithmetic](review-vsub.md#half-precision-arithmetic) |
| 5-770 | `VSUBSH` | Reviewed | [Half-precision arithmetic](review-vsub.md#half-precision-arithmetic) |
| 5-771 | `VTESTPD/VTESTPS` | Reviewed | [VTEST](review-vsub.md#vtest) |
| 5-774 | `VUCOMISH` | Reviewed | [VUCOMISH](review-vsub.md#vucomish) |
| 5-775 | `VZEROALL` | Reviewed | [Visible vector registers](review-vsub.md#vzeroall-and-vzeroupper) |
| 5-776 | `VZEROUPPER` | Reviewed | [Visible vector registers](review-vsub.md#vzeroall-and-vzeroupper) |

## Chapter 6 · W–Z (31)

| Page | Instruction | Review | Evidence or remaining work |
| --- | --- | --- | --- |
| 6-1 | `WAIT/FWAIT` | Reviewed | [Waiting, cache write-back and segment bases](review-wait-wb.md) |
| 6-2 | `WBINVD` | Reviewed | [Waiting, cache write-back and segment bases](review-wait-wb.md) |
| 6-4 | `WBNOINVD` | Reviewed | [Waiting, cache write-back and segment bases](review-wait-wb.md) |
| 6-6 | `WRFSBASE/WRGSBASE` | Reviewed | [Waiting, cache write-back and segment bases](review-wait-wb.md) |
| 6-8 | `WRMSR` | Partial | [WRMSR](review-wrmsr.md#wrmsr) |
| 6-10 | `WRMSRLIST` | Partial | [WRMSRLIST](review-wrmsr.md#wrmsrlist) |
| 6-12 | `WRMSRNS` | Partial | [WRMSRNS](review-wrmsr.md#wrmsrns) |
| 6-15 | `WRPKRU` | Partial | [WRPKRU](review-wrmsr.md#wrpkru) |
| 6-17 | `WRSSD/WRSSQ` | Partial | [WRSS](review-wrss.md#wrss) |
| 6-19 | `WRUSSD/WRUSSQ` | Partial | [WRUSS](review-wrss.md#wruss) |
| 6-21 | `XABORT` | Partial | [RTM and XTEST](review-wrss.md#rtm-and-xtest) |
| 6-23 | `XACQUIRE/XRELEASE` | Partial | [XACQUIRE and XRELEASE](review-wrss.md#xacquire-and-xrelease) |
| 6-27 | `XADD` | Reviewed | [XADD](review-xadd.md#xadd) |
| 6-29 | `XBEGIN` | Partial | [RTM and XTEST](review-wrss.md#rtm-and-xtest) |
| 6-32 | `XCHG` | Reviewed | [XCHG](review-xadd.md#xchg) |
| 6-34 | `XEND` | Partial | [RTM and XTEST](review-wrss.md#rtm-and-xtest) |
| 6-36 | `XGETBV` | Reviewed | [XGETBV and XSETBV](review-xstate.md#xgetbv-and-xsetbv) |
| 6-38 | `XLAT/XLATB` | Reviewed | [XLAT and XLATB](review-xadd.md#xlat-and-xlatb) |
| 6-40 | `XOR` | Reviewed | [XOR](review-xadd.md#xor) |
| 6-42 | `XORPD` | Reviewed | [XORPD and XORPS](review-xadd.md#xorpd-and-xorps) |
| 6-45 | `XORPS` | Reviewed | [XORPD and XORPS](review-xadd.md#xorpd-and-xorps) |
| 6-48 | `XRESLDTRK` | Partial | [XRESLDTRK and XSUSLDTRK](review-wrss.md#xresldtrk-and-xsusldtrk) |
| 6-49 | `XRSTOR` | Reviewed | [XRSTOR and XRSTORS](review-xstate.md#xrstor-and-xrstors) |
| 6-54 | `XRSTORS` | Reviewed | [XRSTOR and XRSTORS](review-xstate.md#xrstor-and-xrstors) |
| 6-58 | `XSAVE` | Reviewed | [XSAVE and compacted layouts](review-xstate.md#xsave-xsaveopt-xsavec-and-xsaves) |
| 6-61 | `XSAVEC` | Reviewed | [XSAVE and compacted layouts](review-xstate.md#xsave-xsaveopt-xsavec-and-xsaves) |
| 6-64 | `XSAVEOPT` | Reviewed | [XSAVE and compacted layouts](review-xstate.md#xsave-xsaveopt-xsavec-and-xsaves) |
| 6-67 | `XSAVES` | Reviewed | [XSAVE and compacted layouts](review-xstate.md#xsave-xsaveopt-xsavec-and-xsaves) |
| 6-70 | `XSETBV` | Reviewed | [XGETBV and XSETBV](review-xstate.md#xgetbv-and-xsetbv) |
| 6-72 | `XSUSLDTRK` | Partial | [XRESLDTRK and XSUSLDTRK](review-wrss.md#xresldtrk-and-xsusldtrk) |
| 6-73 | `XTEST` | Partial | [RTM and XTEST](review-wrss.md#rtm-and-xtest) |

## Chapter 7 · GETSEC leaves (8)

| Page | Instruction | Review | Evidence or remaining work |
| --- | --- | --- | --- |
| 7-7 | `GETSEC[CAPABILITIES]` | Out of scope | [SMX disabled](review-phi.md#smx-disabled) |
| 7-10 | `GETSEC[ENTERACCS]` | Out of scope | [SMX disabled](review-phi.md#smx-disabled) |
| 7-18 | `GETSEC[EXITAC]` | Out of scope | [SMX disabled](review-phi.md#smx-disabled) |
| 7-22 | `GETSEC[SENTER]` | Out of scope | [SMX disabled](review-phi.md#smx-disabled) |
| 7-31 | `GETSEC[SEXIT]` | Out of scope | [SMX disabled](review-phi.md#smx-disabled) |
| 7-34 | `GETSEC[PARAMETERS]` | Out of scope | [SMX disabled](review-phi.md#smx-disabled) |
| 7-38 | `GETSEC[SMCTRL]` | Out of scope | [SMX disabled](review-phi.md#smx-disabled) |
| 7-41 | `GETSEC[WAKEUP]` | Out of scope | [SMX disabled](review-phi.md#smx-disabled) |

## Chapter 8 · Xeon Phi (19)

| Page | Instruction | Review | Evidence or remaining work |
| --- | --- | --- | --- |
| 8-2 | `PREFETCHWT1` | Reviewed | [PREFETCHWT1](review-phi.md#prefetchwt1) |
| 8-4 | `V4FMADDPS/V4FNMADDPS` | Out of scope | [Knights Mill extensions disabled](review-phi.md#knights-mill-instructions) |
| 8-6 | `V4FMADDSS/V4FNMADDSS` | Out of scope | [Knights Mill extensions disabled](review-phi.md#knights-mill-instructions) |
| 8-8 | `VEXP2PD` | Reviewed | [AVX512ER model checks](review-phi.md#avx512er) |
| 8-10 | `VEXP2PS` | Reviewed | [AVX512ER model checks](review-phi.md#avx512er) |
| 8-12 | `VGATHERPF0DPS/VGATHERPF0QPS/VGATHERPF0DPD/VGATHERPF0QPD` | Reviewed | [Gather prefetch](review-phi.md#gather-prefetch) |
| 8-14 | `VGATHERPF1DPS/VGATHERPF1QPS/VGATHERPF1DPD/VGATHERPF1QPD` | Reviewed | [Gather prefetch](review-phi.md#gather-prefetch) |
| 8-16 | `VP4DPWSSDS` | Out of scope | [Knights Mill extensions disabled](review-phi.md#knights-mill-instructions) |
| 8-18 | `VP4DPWSSD` | Out of scope | [Knights Mill extensions disabled](review-phi.md#knights-mill-instructions) |
| 8-20 | `VRCP28PD` | Reviewed | [AVX512ER model checks](review-phi.md#avx512er) |
| 8-22 | `VRCP28SD` | Reviewed | [AVX512ER model checks](review-phi.md#avx512er) |
| 8-24 | `VRCP28PS` | Reviewed | [AVX512ER model checks](review-phi.md#avx512er) |
| 8-26 | `VRCP28SS` | Reviewed | [AVX512ER model checks](review-phi.md#avx512er) |
| 8-28 | `VRSQRT28PD` | Reviewed | [AVX512ER model checks](review-phi.md#avx512er) |
| 8-30 | `VRSQRT28SD` | Reviewed | [AVX512ER model checks](review-phi.md#avx512er) |
| 8-32 | `VRSQRT28PS` | Reviewed | [AVX512ER model checks](review-phi.md#avx512er) |
| 8-34 | `VRSQRT28SS` | Reviewed | [AVX512ER model checks](review-phi.md#avx512er) |
| 8-36 | `VSCATTERPF0DPS/VSCATTERPF0QPS/VSCATTERPF0DPD/VSCATTERPF0QPD` | Reviewed | [Scatter prefetch and feature checks](review-scatter.md) |
| 8-38 | `VSCATTERPF1DPS/VSCATTERPF1QPS/VSCATTERPF1DPD/VSCATTERPF1QPD` | Reviewed | [Scatter prefetch and feature checks](review-scatter.md) |

## Supplement

These entries are outside the chapter count. Some cover whole extensions.
Use the group name to find their individual instructions in the form index.
Keep unimplemented families visible until their scope is recorded.

| Source | Instruction | Review | Evidence or remaining work |
| --- | --- | --- | --- |
| VMX | `INVEPT` | Partial | [VMX instruction checks and limitations](review-vmx-extra.md#instruction-checks) |
| VMX | `INVVPID` | Partial | [VMX instruction checks and limitations](review-vmx-extra.md#instruction-checks) |
| VMX | `VMCALL` | Partial | [VMX instruction checks and limitations](review-vmx-extra.md#instruction-checks) |
| VMX | `VMCLEAR` | Partial | [VMX instruction checks and limitations](review-vmx-extra.md#instruction-checks) |
| VMX | `VMFUNC` | Partial | [VMX instruction checks and limitations](review-vmx-extra.md#instruction-checks) |
| VMX | `VMLAUNCH` | Partial | [VMX instruction checks and limitations](review-vmx-extra.md#instruction-checks) |
| VMX | `VMPTRLD` | Partial | [VMX instruction checks and limitations](review-vmx-extra.md#instruction-checks) |
| VMX | `VMPTRST` | Partial | [VMX instruction checks and limitations](review-vmx-extra.md#instruction-checks) |
| VMX | `VMREAD` | Partial | [VMX instruction checks and limitations](review-vmx-extra.md#instruction-checks) |
| VMX | `VMRESUME` | Partial | [VMX instruction checks and limitations](review-vmx-extra.md#instruction-checks) |
| VMX | `VMWRITE` | Partial | [VMX instruction checks and limitations](review-vmx-extra.md#instruction-checks) |
| VMX | `VMXOFF` | Partial | [VMX instruction checks and limitations](review-vmx-extra.md#instruction-checks) |
| VMX | `VMXON` | Partial | [VMX instruction checks and limitations](review-vmx-extra.md#instruction-checks) |
| SGX | `ENCLS` | Out of scope | [SGX disabled](review-extra-sse.md#sgx) |
| SGX | `ENCLU` | Out of scope | [SGX disabled](review-extra-sse.md#sgx) |
| SGX | `ENCLV` | Out of scope | [SGX disabled](review-extra-sse.md#sgx) |
| AMD SSE4a | `EXTRQ` | Reviewed | [SSE4a fields and stores](review-extra-sse.md#amd-sse4a) |
| AMD SSE4a | `INSERTQ` | Reviewed | [SSE4a fields and stores](review-extra-sse.md#amd-sse4a) |
| AMD SSE4a | `MOVNTSS` | Reviewed | [SSE4a fields and stores](review-extra-sse.md#amd-sse4a) |
| AMD SSE4a | `MOVNTSD` | Reviewed | [SSE4a fields and stores](review-extra-sse.md#amd-sse4a) |
| AMD | `PREFETCH` | Reviewed | [AMD prefetch hint](review-extra-sse.md#amd-prefetch) |
| x87 | `FENI/FNENI` | Reviewed | [Obsolete x87 controls](review-extra-legacy.md#obsolete-x87-controls) |
| x87 | `FDISI/FNDISI` | Reviewed | [Obsolete x87 controls](review-extra-legacy.md#obsolete-x87-controls) |
| x87 | `FSETPM/FNSETPM` | Reviewed | [Obsolete x87 controls](review-extra-legacy.md#obsolete-x87-controls) |
| x87 | `FFREEP` | Reviewed | [x87 stack operations and aliases](review-extra-legacy.md#x87-stack-operations-and-aliases) |
| x87 | `FSTPNCE` | Reviewed | [x87 stack operations and aliases](review-extra-legacy.md#x87-stack-operations-and-aliases) |
| x87 | `x87 aliases` | Reviewed | [x87 stack operations and aliases](review-extra-legacy.md#x87-stack-operations-and-aliases) |
| Legacy | `Group 1` | Reviewed | [Group 1 and Group 3](review-extra-legacy.md#group-1-and-group-3) |
| Legacy | `Group 2` | Reviewed | [C0/C1/D0–D3 /6](review-shift.md#legacy-encodings) |
| Legacy | `Group 3` | Reviewed | [Group 1 and Group 3](review-extra-legacy.md#group-1-and-group-3) |
| Legacy | `Reserved NOPs` | Reviewed | [Reserved NOPs](review-extra-legacy.md#reserved-nops) |
| Legacy | `Fence aliases` | Reviewed | [LFENCE, MFENCE and SFENCE](review-load.md#lfence-mfence-and-fence-aliases) |
| AMD | `3DNow!` | Out of scope | [Disabled AMD extensions](review-extra-amd.md#disabled-extensions) |
| AMD | `FMA4` | Out of scope | [Disabled AMD extensions](review-extra-amd.md#disabled-extensions) |
| AMD | `XOP` | Out of scope | [Disabled AMD extensions](review-extra-amd.md#disabled-extensions) |
| AMD | `TBM` | Out of scope | [Disabled AMD extensions](review-extra-amd.md#disabled-extensions) |
| AMD | `LWP` | Out of scope | [Disabled AMD extensions](review-extra-amd.md#disabled-extensions) |
| AMD | `CLZERO` | Reviewed | [Cache line zeroing](review-extra-amd.md#clzero) |
| AMD | `MCOMMIT` | Out of scope | [Disabled MCOMMIT and RDPRU](review-extra-amd.md#mcommit-and-rdpru) |
| AMD | `MONITORX` | Reviewed | [MONITORX and MWAITX](review-extra-amd.md#monitorx-and-mwaitx) |
| AMD | `MWAITX` | Reviewed | [MONITORX and MWAITX](review-extra-amd.md#monitorx-and-mwaitx) |
| AMD | `RDPRU` | Out of scope | [Disabled MCOMMIT and RDPRU](review-extra-amd.md#mcommit-and-rdpru) |
| AMD | `INVLPGB` | Out of scope | [AMD system instructions](review-extra-profiles.md#amd-system-instructions) |
| AMD | `TLBSYNC` | Out of scope | [AMD system instructions](review-extra-profiles.md#amd-system-instructions) |
| AMD | `SVM` | Out of scope | [AMD system instructions](review-extra-profiles.md#amd-system-instructions) |
| AMD | `SEV` | Out of scope | [AMD system instructions](review-extra-profiles.md#amd-system-instructions) |
| AMD | `VBITREV` | Out of scope | [AMD bit operations](review-extra-profiles.md#amd-bit-operations) |
| AMD | `VBMACOR16X16X16` | Out of scope | [AMD bit operations](review-extra-profiles.md#amd-bit-operations) |
| AMD | `VBMACXOR16X16X16` | Out of scope | [AMD bit operations](review-extra-profiles.md#amd-bit-operations) |
| AMD | `VCVTNEBF162PS` | Out of scope | [APM alias and disabled AVX-NE-CONVERT](review-vcvtne.md) |
| Intel | `GETSEC` | Out of scope | [Intel extensions](review-extra-profiles.md#intel-extensions) |
| Intel | `TDX` | Partial | [TDX and KVM internal errors](review-extra-profiles.md#intel-extensions) |
| Intel | `RAO-INT` | Out of scope | [Intel extensions](review-extra-profiles.md#intel-extensions) |
| KVM | `Vendor encodings` | Reviewed | [Vendor-specific keys](review-encodings.md#vendor-encodings) |
| KVM | `Mode switches` | Reviewed | [IRET into compatibility mode](review-encodings.md#mode-switches) |
| Other | `Historical` | Out of scope | [Historical and vendor encodings](review-extra-profiles.md#historical-and-vendor-encodings) |
| Other | `Knights Corner` | Out of scope | [Historical and vendor encodings](review-extra-profiles.md#historical-and-vendor-encodings) |
| Other | `Cyrix` | Out of scope | [Historical and vendor encodings](review-extra-profiles.md#historical-and-vendor-encodings) |
| Other | `Centaur/VIA` | Out of scope | [Historical and vendor encodings](review-extra-profiles.md#historical-and-vendor-encodings) |
