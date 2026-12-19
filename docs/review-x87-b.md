# FILD through FSQRT

The 22 headings on SDM 093 Vol. 2A pp. 3-342–385 account for 51
[indexed forms](instruction-forms.tsv). The matching APM 4.11 entries
are in Vol. 5 pp. 252–301 (PDF pp. 4269–4318), with the MMX views of
FRSTOR and FSAVE/FNSAVE on pp. 20–23 (PDF pp. 4037–4040).

## Decoding and exceptions

The [x87 dispatcher](../model/insn_x87.sail) decodes the address before
accessing memory. D8–DF use ModR/M.reg as an opcode extension for
memory and the low three bits as a stack index for register groups.
The data sizes come from the opcode. Only environment and state image
sizes in this group depend on the operand-size attribute. REX.W selects
the larger image even with 66h. The address size is independent.

The main decoder rejects LOCK. EM or TS causes #NM on the x87 escape.
The subopcode and feature checks precede the pending-exception check.
FNINIT and FNSAVE can execute with an exception pending. FINIT and
FSAVE begin with a separate 9B WAIT, which can fault at its own IP.
FNOP waits. With CR0.NE set, a pending unmasked exception reaches the
next waiting instruction as #MF. External FERR# signaling with NE clear
and CPL3 #AC are outside this model.

[Stack and status helpers](../model/regs.sail) keep physical tags and
TOP separately. Empty sources and full push slots set IE and SF, with
C1 distinguishing overflow from underflow. Masked stack faults supply
the indefinite value. Unmasked invalid operands suppress writeback and
the pop. Unmasked precision can commit a result. The dispatcher merges
sticky exception flags, keeps ES and B consistent with the masks, and
records the instruction and data pointers according to the configured
CPU. These forms preserve RFLAGS. Undefined C0, C2 and C3 generally keep
their previous values in the executable model. The tests still compare
the whole FSW.

## Loads, integer conversions and arithmetic

* **FILD, FLD and the seven constants.** DF /0, DB /0 and DF /5 widen
  signed 16-, 32- and 64-bit integers exactly. D9 /0 and DD /0 widen
  binary32 and binary64, handling denormals and signaling NaNs. DB /5
  copies the 80-bit encoding, including the separately addressed
  [high word](review-x87-a.md). D9 C0+i reads the original ST(i)
  before decrementing TOP. D9 E8–EE load 1, log₂10, log₂e, π, log₁₀2, ln 2 and
  0 in order. RC controls the rounded constants independently of PC.
  These pushes clear C1 on success without setting PE for constants.
* **FIST, FISTP and FISTTP.** DF and DB /2 store 16- and 32-bit integers.
  The /3 forms also pop, as does DF /7 for a 64-bit destination. RC
  controls rounding and C1 indicates a rounded-up magnitude. DF, DB
  and DD /1 truncate to 16, 32 and 64 bits, clear C1 and pop. Masked
  invalid conversions store the integer indefinite. With an unmasked
  numerical exception that suppresses the store, the two test CPUs
  differ on whether the address still faults. The AMD path checks it
  first. See the [store tests](../kvm/kvm-tests-x87-cc.cpp).
* **FISTTP feature defect.** The decoder previously admitted all three
  stores when CPUID.01H:ECX[0] was clear. An unmapped destination on v1
  produced #PF instead of #UD. The gate now applies only to memory
  forms. The [system regression](../system-emu/tests/test-basic.cpp)
  checks CPUID on v1 and v2, mapped and unmapped destinations, TOP,
  OSFXSR independence and the register encodings of FCMOVNE and FXCH.
  Both hosts implement SSE3. See [SDM-73](intel-sdm-issues.md#sdm-73).
* **FMUL, FMULP and FIMUL.** D8 and DC /1 consume binary32 and binary64.
  DA and DE /1 consume signed 32- and 16-bit integers. The common
  memory path preserves signaling-NaN information across widening.
  D8 C8+i writes ST(0). DC and DE C8+i write ST(i), with DE popping
  after the write. DE C9 covers both SDM rows for FMULP ST(1),ST(0).
  Invalid inputs include zero times infinity. Arithmetic uses guest
  precision, rounding and masks.
* **FRNDINT, FSCALE and FSQRT.** D9 FC rounds ST(0) using RC and
  signals precision for nonintegral finite values. D9 FD truncates
  ST(1) independently of RC and scales ST(0) by that power of two.
  See [SDM-77](intel-sdm-issues.md#sdm-77) for two invalid combinations
  involving infinities. D9 FA preserves −0 and signals invalid on
  negative nonzero inputs. None of these three changes TOP.

## Stack, environment and state

* **FINCSTP and FNOP.** D9 F7 increments TOP modulo eight without
  changing any tags and clears C1. D9 D0 preserves the status word.
  The model records the last instruction for these operations on AMD.
  It leaves the saved pointers and opcode open on Intel, where the SDM
  classifies both as control instructions.
* **FINIT/FNINIT and FSAVE/FNSAVE.** DB E3 resets FCW to 037Fh, clears
  status, pointers and opcode, and sets all tags to empty. DD /6 saves
  the environment and all eight logical registers before doing the
  same. The previous helper also cleared the physical registers. Both
  CPUs retained −1 and π in R6 and R7 after a reset. A second FNSAVE
  with TOP zero made this visible despite all tags being empty. All
  24 new initialization comparisons reproduced the defect on each
  host before the fix and passed on both hosts after it. Fresh model
  state and XRSTOR initialization still clear the register payloads.
* **FLDCW, FLDENV and FRSTOR.** D9 /5 loads the control word including
  rounding, precision and masks. D9 /4 loads the 14- or 28-byte
  environment. DD /4 adds 80 register bytes, addressed relative to
  the restored TOP, bringing the total to 94 or 108. MMX aliases the
  low 64 bits of these physical registers. Loading the masks recomputes
  ES and B, so unmasking a sticky exception affects the next waiting
  instruction. The real and VM86 formats split linear pointers around
  FOP. The 14-byte protected format has no FOP and stores only the low
  16 bits of each offset. Saved selectors follow FCS/FDS deprecation.
  SDM Vol. 1 Figs. 8-9 and 8-10 leave blank the high words over FCW,
  FSW and FTW, and over FDS in protected mode or the two low offsets
  in real mode and VM86. APM Vol. 2 Figs. 11-4 and 11-5 mark these
  words reserved. Both hosts wrote FFFFh. Sail leaves each word
  undefined. The 16-bit loads also leave open the absent portions
  of the low doublewords of FIP and FDP (bits 31:16 in protected mode,
  31:20 in real mode and VM86). SDM Vol. 1 §8.1.8 clears bits 63:32.

Run [check-x87-env.py](../proofs/check-x87-env.py) with Sail and Z3
to check the 28-byte save, 14-byte pointer load and register-only
data pointer update. It extracts the helpers and supplies independent
symbolic inputs for the undefined fields on each path. All three
queries returned unsat. In separate copies, fixing one reserved word
to FFFFh, forcing the absent upper FDP bits to zero and retaining
Intel's register-only data pointer in VM86 each produced a
counterexample. These checks cover field values. The KVM tests below
check memory accesses and exceptions.

### Field addresses and exceptions

The previous single memory access for each state image missed three
effects on both CPUs. The same transfer helpers now cover FLDENV,
FRSTOR, FNSTENV and FNSAVE.

1. The CPU checks the first 2- or 4-byte field, then the image's last
   byte. When the first field fits and the last page is missing, CR2
   identifies the last byte, and no store has occurred. A fault within
   the first field reports the first inaccessible byte.
2. Offsets wrap at the address size between fields. Each environment
   field has the operand width. Each 80-bit register uses eight bytes
   followed by two. With 16-bit addressing an o32 FNSTENV starting
   at FFF2h writes three doublewords and faults on the fourth at FFFEh.
   Starting at FFFCh lets the second doubleword wrap to zero. A segment
   fault in a restore can leave FSW and FTW loaded and earlier registers
   replaced, with FCW still unchanged.
3. The same wrap applies at 4 GiB with 67h in 64-bit mode. Resolve
   EIP-relative addressing once, then add each field offset and wrap
   before adding FS.base or GS.base. A native GS probe compared the
   mapped and unmapped low offsets against a second mapping 4 GiB
   higher. Both hosts agreed across 368 combinations of operation,
   width, split and mapping.

These fault and wrap rules are observations on the two hosts. Each
ran a protected-mode KVM probe for 248 placements at a segment limit
and 248 at a page boundary for the two stores. Separate load and
address-size probes confirmed the ordering above. Native 64-bit probes
also agreed on the faulting byte in all 80 page-boundary cases.
Against the previous model, 64 of 160 new `x87 image faults` cases
failed on each CPU. In 32, CR2 pointed at the start of the page in
Sail. In the other 32, FS plus 67h produced #PF only on hardware.
The tests cover both EDI and EIP-relative addressing.

After the undefined-field correction (model revision `c393a3a8`),
all 768 x87 cases from `add_x87_tests` and all 153 system basic tests
passed on each host. To check the comparison itself, local copies of
the harness changed one byte in the model result before comparison.
Each host detected all 14 simulated missing writes to offset 2, both
extra writes to the fourth field of the faulting FNSTENV at FFF2h,
and all eight changes to the specified high zero bit at offset 19 in
the width conversions. Flipping only a reserved bit at offset 2
produced no failures. The two initial patterns still checked that
the byte was stored.

## Angles and remainders

* **FPATAN.** D9 F3 uses ST(1) as Y and ST(0) as X, writes ST(1) and
  pops. Independent operand signs select the quadrant, including ±π
  for X = −0 and Y = ±0. See [SDM-74](intel-sdm-issues.md#sdm-74).
* **FPREM and FPREM1.** D9 F8 truncates the quotient. D9 F5 rounds
  it to nearest with ties to even. A complete step puts the low three
  quotient magnitude bits in C0, C3 and C1 from high to low and clears
  C2. For an exponent difference D ≥ 64 the integer significand helper
  uses N = 32 + (D mod 32) and sets C2, even for a zero result. See
  [SDM-75](intel-sdm-issues.md#sdm-75). The model follows the APM choice
  of zero quotient bits on a partial step. For D = −1, FPREM1 follows
  SDM Operation and the APM remainder bound when the APM pseudocode
  would leave a dividend larger than half the divisor unchanged.
  The [earlier findings](intel-sdm-issues.md#reviewed-and-set-aside)
  include the CPU difference for subnormal dividends and an infinite
  divisor with underflow unmasked.
* **FPTAN, FSIN and FSINCOS.** D9 F2, FE and FB set C2 and preserve
  the input for finite magnitudes ≥ 2⁶³. Infinity signals invalid.
  For an in-range ordinary argument FPTAN pushes 1 over the tangent,
  FSINCOS pushes the cosine over the sine and FSIN replaces ST(0).
  The two pushes check for an occupied slot even on out-of-range
  inputs. See [SDM-76](intel-sdm-issues.md#sdm-76).

## Coverage and limits

The [numeric and initialization cases](../kvm/kvm-tests-x87-avx.cpp)
exercise all 51 forms in 32-bit compatibility and 64-bit sequences.
Both decoder settings identified 48 keys per mode. The remaining
three use the byte sequences 9B DB E3, 9B 66 DD 37 and 9B DD 37,
which iced-x86 decodes as WAIT followed by FNINIT or FNSAVE. The
numeric boundary cases passed 472/472 on each host. The
[16-bit tests](../kvm/test-vm86.cpp) cover protected mode and VM86,
including FISTTP with OSFXSR clear. The system test `fisttp_sse3`
passed on both hosts with the model configured first for v2 and then
v1. Real-mode evidence is limited to the shared decoder, helpers and
system tests. See the [integrated runs](review-runs.md) for final
suite results.

The [condition-code tests](../kvm/kvm-tests-x87-cc.cpp) cover stack
faults, trigonometric endpoints, quotient bits and tiny remainders.
The [arithmetic externs](../emu-shared/x86-externals-common.cpp)
execute many of the same x87 operations as the hardware reference.
Differential runs check operand selection, data movement, flags and
exceptions but do not independently establish transcendental accuracy.
No exhaustive arithmetic or exception-priority proof was performed.
