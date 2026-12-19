# FST through FYL2XP1

Intel SDM revision 093, Vol. 2A pp. 3-386–425 covers 15 headings and
44 [indexed forms](instruction-forms.tsv). AMD references below use
APM 4.11 Vol. 5 unless specified otherwise.

## Common execution path

The [main decoder](../model/insn_dispatch.sail) rejects LOCK. The
[x87 dispatcher](../model/insn_x87.sail) checks CR0.EM and TS (#NM),
rejects reserved encodings and checks for a pending exception (#MF
when CR0.NE is set) before an ordinary operation. It skips that last
check on the no-wait controls. The separate 9Bh WAIT checks MP and
TS for #NM. All the operations here preserve integer flags. The
comparison harness checks the x87 control and status words, abridged
tags and all nonempty 80-bit values. Live x87 exception flags are
sticky until cleared, reset or replaced.

Memory accesses use the [segment and canonical checks](../model/mem.sail)
before paging. SS failures select #SS, other segment or canonical
failures #GP, and failed translations #PF. Non-writable segments
forbid stores. Enabled CPL 3 alignment checking for ordinary x87
operands, external FERR#/IGNNE# with NE clear, historic no-wait
interrupt windows and VMX interception are outside these tests.

## Stores

* **FST and FSTP** (3-386–387, APM pp. 302–303). D9 and DD /2 and
  /3 convert ST(0) to binary32 or binary64 using FCW.RC. DB /7
  copies all 80 bits. DD D0+i and DD D8+i copy the register before
  any pop, including a self-copy and an empty destination. /3,
  DB /7 and DD D8+i pop on completion. C1 indicates rounding or
  clears on underflow. C0, C2 and C3 are undefined. The masked
  empty-source result is the indefinite. Unmasked invalid operation
  or range exceptions suppress narrow stores. The [range and
  fault tests](../kvm/kvm-tests-x87-cc.cpp) cover exact tiny
  results and the exception masks.
* On Zen 4 a bad address takes priority over an unmasked numerical
  exception that suppresses a store. Emerald Rapids omits this
  access. The model used to omit it on AMD too. The early AMD check
  covers FST(P), FIST(P), FISTTP and FBSTP after the pending-exception
  check. Tests use a read-only CS, noncanonical addresses and page
  crossings, with masked controls. The Intel split-store path for
  FSTP m80 and FBSTP can leave the first eight bytes written when
  the last two fault. A fault preserves TOP and the original FSW.
* **FSTCW/FNSTCW** (3-388, APM pp. 304–305) and **FSTSW/FNSTSW**
  (3-392, pp. 308–309). D9 /7 stores FCW and DD /7 stores FSW
  to m16. DF E0 writes only AX. No pop or exception-mask change.
  [Control-store tests](../kvm/kvm-tests-x87-cc.cpp) exercise
  the no-wait and WAIT-prefixed forms with and without ZE pending.
  WAIT faults at its own RIP and prevents the store when ZE is
  unmasked. See [SDM-78](intel-sdm-issues.md#sdm-78).
* The first pending-exception probe left CR0.NE clear. Intel KVM
  delivered #MF where Sail completed the store. The AMD run did
  not return from the wait and was stopped. The model excludes
  [external exception signaling](x86-64-completeness-checklist.md).
  The regression sets NE before FRSTOR to check native exception
  delivery. PUSHF and POPF around MOV CR0 keep the input flags
  comparable despite MOV CR0 leaving arithmetic flags undefined.
* **FSTENV/FNSTENV** (3-390, pp. 306–307). D9 /6 writes 14 bytes
  with operand size 16 and 28 with size 32 or 64. The image retains
  the original exception masks. A successful store sets FCW bits
  5:0 and recomputes ES and B. The six exception bits remain intact.
  The control stores leave the four condition codes undefined.
  See [SDM-79](intel-sdm-issues.md#sdm-79).
* The [environment helpers](../model/regs.sail) used protected-mode
  selectors in every mode. In real mode and VM86 the linear pointers
  split across fields with FOP and zero bits. Operand size 16 keeps
  20 address bits, size 32 keeps 32. Both save and load paths now use
  APM Vol. 2 Figs. 11-5 and 11-7 for these modes, including the shared
  FNSAVE and FRSTOR paths. The VM86 tests compare the defined bits
  of the image. Both hosts stored FFFFh in the five reserved words.
  Two initial memory patterns check that each byte is overwritten,
  including the reserved words in the completed part of a faulting
  protected-mode save.
  [A real-mode test](../system-emu/tests/test-basic.cpp) checks a
  carry from the low 16 address bits and compares the two live
  states before and after masking. The protected-mode 14-byte layout
  omits FOP, the 28-byte layout includes it, and the selector fields
  follow FCS_FDS_DEPRECATION.
* On Emerald Rapids with FDP_EXCPTN_ONLY, FILD still records the
  selector in VM86. The offset stays unchanged and FLD1 retains both.
  On Zen 4, FILD updates both and FLD1 retains both. Tests start with
  FNINIT or a known image loaded by FLDENV and compare both FNSTENV
  widths directly after FILD and after FLD1. With no memory operand
  Intel leaves the pointer undefined (SDM Vol. 1 §8.1.8). Only AMD's
  profile compares its value after FLD1 (APM Vol. 1 §6.2.5.3 and
  Vol. 2 §11.4.3). The [environment transfer tests](review-x87-b.md#field-addresses-and-exceptions)
  cover wrapping, partial stores and faults within a field.

## Arithmetic and comparisons

* **FSUB/FSUBP/FISUB and FSUBR/FSUBRP/FISUBR** (3-394–399, APM
  pp. 310–315). D8 and DC memory /4 and /5 widen m32fp and m64fp,
  DA and DE convert signed m32int and m16int. /4 subtracts from
  ST(0), /5 reverses the operands. Register D8 E0+i and E8+i use
  the same order. DC and DE E8+i subtract ST(0) from ST(i) and
  E0+i reverse it. DE pops after the write. The no-operand forms
  DE E9 and DE E1 use i=1. Preserve the sign of zero where required
  and account for rounding with FCW.PC and RC. C1 reports rounding
  or a stack fault. C0, C2 and C3 are undefined.
* **FTST and FUCOM/FUCOMP/FUCOMPP** (3-400–404, pp. 316–318).
  D9 E4 compares ST(0) with zero, ignoring the sign of zero. DD E0+i
  and E8+i compare with ST(i). DA E9 uses ST(1). C3/C2/C0 encode
  greater, less, equal and unordered as 000, 001, 100 and 111.
  FTST raises invalid for any NaN. FUCOM permits quiet NaNs. Both
  report invalid for signaling NaNs and unsupported values. The
  comparison clears C1. Successful FUCOMP and FUCOMPP pop once and
  twice respectively. The unmasked invalid cases on both CPUs
  report unordered and inhibit the pops. See [SDM-02](intel-sdm-issues.md#sdm-02)
  and [SDM-80](intel-sdm-issues.md#sdm-80).
* **FXAM** (3-405, pp. 322–323). D9 E5 sets C1 to the sign even on
  an empty tag. For C3/C2/C0 the classes in order are unsupported,
  NaN, normal, infinity, zero, empty and denormal (000 through 110).
  The C++ host classifier treated unsupported encodings as NaNs
  and pseudo-denormals as normals. The new bit expressions inspect
  the integer bit, exponent, fraction and tag with no branch on
  the value. The tests exercise both signs in both code sizes.
* **FXCH** (3-407, p. 324). D9 C8+i exchanges two full 80-bit
  registers, default i=1. No pop. A masked underflow substitutes
  the indefinite for each empty input before the swap. C1 clears
  and C0, C2 and C3 are undefined. [Alias tests](../kvm/kvm-tests-x87-compat.cpp)
  also cover obsolete encodings of FXCH and FSTP.

## FX state images

**FXRSTOR and FXSAVE** (3-409–419, APM pp. 24–27). The [Group 15
decoder](../model/insn_baseline.sail) selects NP 0F AE /1 for restore
and /0 for save. CPUID.1:EDX.FXSR stays set in every profile. CR0.EM
or TS raises #NM. A pending x87 exception does not block either
instruction. Both require 16-byte alignment (#GP in this model) and
a segment that covers every byte of the 512-byte area. Restore requires
read permission and save requires write permission. Both hosts check
the last byte before moving state and report its address in CR2 for
an unmapped tail. The model formerly used the address of the first
failing field or completed when only unused bytes were unmapped. It
now translates byte 511 first. [Boundary tests](../kvm/kvm-tests-xsave.cpp)
exercise all three layouts including a tail containing only software bytes.

In VM86 and 16-bit protected mode the MXCSR of an image at DI = FFF0h
uses DS:0008h. The same numerical address with 67h exceeds DS and
faults. In 64-bit mode, 67h wraps field offsets at 4 GiB before adding
FS.base or GS.base. Native tests mapped both candidate addresses,
stored two different MXCSR values, and observed the wrapped one on
restore. Both hosts also wrapped the written fields on save. With
the wrapped page absent, the old model missed all 96 faults in the
new EDI and EIP-relative cases, including software-only tails.
In a flat 32-bit compatibility segment the old model raised #GP for
EDI = FFFFFFF0h with both endpoints unmapped. Both hosts raised #PF.

The [shared legacy region](../model/insn_xsave.sail) has an abridged
physical FTW, eight logical ST/MM slots, MXCSR and MXCSR_MASK. REX.W
selects 64-bit pointers. Other forms use 32-bit offsets and selectors.
AMD conditions pointer transfers on ES, while Intel specifies more
fields. The existing tests mark those differences and reserved fields
explicitly. MXCSR is checked for unsupported bits before changing
state. Restore ignores the saved mask. See [SDM-81](intel-sdm-issues.md#sdm-81).
Only the low 128 bits of XMM0–7 or, in 64-bit mode, XMM0–15 transfer.
The software tail at offsets 464–511 is preserved. With OSFXSR clear
both test hosts skip XMM transfers but still save and restore MXCSR.
The model follows this implementation choice. AMD fast FXSAVE/FXRSTOR
via EFER.FFXSR is outside the advertised feature set.

## Extraction and logarithms

* **FXTRACT** (3-420, APM pp. 325–326). D9 F4 replaces ST(0) with
  the exponent, then pushes the significand. With zero and ZM set,
  ST(1) becomes negative infinity and ST(0) retains the signed zero.
  C1 distinguishes stack overflow from underflow.
* **FYL2X and FYL2XP1** (3-422–425, pp. 327–330). D9 F1 and F9
  multiply ST(1) by the base-two logarithm of ST(0) or of one plus
  ST(0), then pop. C1 reports rounding or clears on stack underflow.
  All three operations leave C0, C2 and C3 undefined. The [tests](../kvm/kvm-tests-x87-cc.cpp)
  include signed zeros, infinities, signaling NaNs, denormals and
  unmasked invalid or divide-by-zero cases. The finite FYL2XP1 cases
  stay in the overlap of the two specified intervals. No result is
  required outside the SDM domain. See [SDM-82](intel-sdm-issues.md#sdm-82).

## Evidence and limits

The AMD Threadripper 7980X and Intel Xeon Platinum 8562Y+ both
reproduced the FXAM mismatches, the missing FXSAVE/FXRSTOR tail
faults and all 20 VM86 environment differences. An earlier model
also missed 96 AMD store faults that Intel suppresses. The
[16-bit monitor](../kvm/test-vm86.cpp) compares live registers and
memory in protected mode and VM86. Both hosts passed all 668 cases
in the focused control-store and numerical run. The [numerical externals](../emu-shared/x86-externals-common.cpp)
use host x87 instructions. Differential tests check operand choice,
stack and exception behavior but provide no independent proof of
rounding or transcendental accuracy. The 21 native logarithm
observations agreed between hosts. Precise CR2 selection, partial
stores and reserved-word values are observations on these processors.
