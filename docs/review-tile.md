# AMX and user interrupts

Checked all 15 forms in ten [review entries](instruction-review.md)
against Intel SDM 093 Vol. 2B pp. 4-712–720, 4-723–728 and
4-738–739, Vol. 2A §2.10 Table 2-67 and Vol. 1 §13.14.
AMD APM 4.11 has no corresponding instruction entries.

## AMX gates and tile state

The [VEX decoder](../model/insn_vex_dispatch.sail) routes
VEX.128.0F38.W0 49, 4B, 5C and 5E to
[dispatch_amx](../model/insn_amx.sail). AMX requires 64-bit mode,
AMX-TILE, CR4.OSXSAVE and XCR0[18:17] = 11b. The mandatory prefix
is encoded in VEX. LOCK, a separate 66, F2, F3 or REX, a set L or
W bit, or an unavailable AMX component raises #UD. Tile management
and memory forms require encoded vvvv = 1111b. CR0.EM and TS permit
execution. Valid tile data accesses with IA32_XFD[18] set raise
#NM and set IA32_XFD_ERR[18]. On Xeon, invalid or unconfigured tile
operands raise #UD before this #NM, which precedes an unmapped
TILELOADDT1 operand. The control tests set arithmetic flags with
CMP after writing CR0. All these AMX operations preserve RFLAGS.

* **4-726 TILERELEASE** uses NP 49 C0, class E6. It resets all
  64 configuration bytes and all eight tiles to INIT, even without
  an active palette or when XFD disables TILEDATA.
* **4-728 TILEZERO** uses F2 49 with a register destination and
  r/m = 0, class E5. It requires a configured, valid destination,
  clears all 16 rows of that tile, resets start_row and leaves
  other tiles and dimensions intact. See also
  [LDTILECFG](review-load.md#ldtilecfg).

## Tile memory and restart

**4-724 TILELOADD and TILELOADDT1** use F2 and 66 with 4B.
**4-727 TILESTORED** uses F3. Class E3 requires a SIB memory
operand, a valid configured tile, colsb divisible by four and
start_row below the configured row count. The SIB base plus
displacement selects row zero. The scaled index is the stride,
zero if absent. Tests include overlapping rows, scaled and negative
strides, a32 truncation and a noncanonical base raising #SS(0)
with RBP or #GP(0) with RBX. Both loads clear rows from start_row
upward, replacing each complete row with colsb bytes and zero
padding. TILELOADDT1's cache hint has no modeled effect. Stores
touch just colsb bytes per row. Success clears start_row and a
fault leaves the index to retry. See
[SDM-348](intel-sdm-issues.md#sdm-348) and
[SDM-349](intel-sdm-issues.md#sdm-349).

**Partial row bug.** The original store committed each dword
before translating the next. On Xeon a #PF left the failing row
untouched, even with 63 accessible bytes, and preserved writes
to earlier rows. A sweep of 4-, 12- and 64-byte rows against
25 page boundaries per width and two initial register fills
found 46 store mismatches and none for either load. The fix
checks all pages of the current row before its first store.
Loads already stage each row before writing TMM. STTILECFG uses
a single 512-bit write with the shared page check. The regression
tests cover faults in rows 0, 1 and 2 with both a split row and
a wholly missing row in the matrix. They compare CR2, the fault
frame, the last page, TILECFG and all eight tiles. This tests
fault visibility on the Xeon, without a concurrency guarantee.

**Row address bugs.** Checking each dword individually also
truncated its address again under 67h, and let #PF on the first
dword precede a canonicality fault on a later byte. In a 64-byte
row sweep on Xeon, 54 cases with FS and a32 spanning offset
FFFFFFFFh incorrectly faulted in Sail. At the low canonical
limit, 108 cases delivered #PF in Sail where the Xeon gave #GP
or #SS. The same helper affected both loads and the store.
The model now applies the address size once per row. It adds
the segment base and checks the entire linear range for
canonicality before translation. Tests use FS to keep the
linear range mapped across the offset boundary, and separately
put the start of a row up to 64 bytes below the canonical limit.

## Matrix products

Class E4 takes three distinct configured tiles, C in ModRM.reg,
A in ModRM.r/m and B in VEX.vvvv. Widths are dword multiples.
C matches A in rows and B in width. A.colsb / 4 equals B.rows.
Palette 1 enforces the 16-row and 64-byte bounds, including the
TMUL limits. On success the model zeroes unused destination bytes
and rows and clears start_row.

* **4-717 TDPBSSD, TDPBSUD, TDPBUSD and TDPBUUD** use F2, F3,
  66 and NP with 5E and require AMX-INT8. Each pair of dwords
  contributes four corresponding byte products to the dword
  accumulator modulo 2^32. The two letters specify A then B
  signedness. Tests include mixed signs, 80h and FFh, wrap at
  signed and unsigned boundaries, rectangular shapes, full tiles
  and repeated accumulation.
* **4-715 TDPBF16PS** uses F3 5C and AMX-BF16. The model widens
  each BF16 into the upper half of an FP32, fuses the even and
  odd chains separately across K, adds the chains and then adds
  C. It saves MXCSR, computes with 9FC0h and restores MXCSR. The
  tests distinguish rounding order at 2^24, exercise special values
  and set MXCSR to 4020h to check round-to-nearest-even, DAZ, FTZ,
  suppressed exceptions and an unchanged sticky bit under upward
  rounding with all traps unmasked. See
  [SDM-347](intel-sdm-issues.md#sdm-347).

## Unimplemented extensions

The following five forms have verified disabled behavior only.
Neither guest nor the [CPUID model](../model/insn_baseline.sail)
advertises these features. The enabled paths remain out of scope.

* **4-712 TCMMIMFP16PS and TCMMRLFP16PS** require AMX-COMPLEX
  (CPUID.7.1:EDX[8]). The VEX map rejects 66 and NP 6C.
  Enabled, they accumulate the two cross products for the
  imaginary component or the real product minus the imaginary
  product for the real component.
* **4-719 TDPFP16PS** requires AMX-FP16 (CPUID.7.1:EAX[21]).
  The 5C decoder rejects F2. Enabled, it sums the even and odd
  FP16 product chains separately before adding the pair and C.
  All three FP16 forms would retain FP16 input subnormals on
  conversion, use FP32 round-to-nearest-even with DAZ and FTZ
  and leave MXCSR unchanged. The Xeon rejects all three with
  AMX state enabled and valid tile shapes.
* **4-723 TESTUI and 4-738 UIRET** use F3 0F 01 ED and EC.
  The 0F 01 group defaults to #UD. Both require 64-bit mode,
  CPUID.7.0:EDX[5] and CR4.UINTR, reject LOCK and enclave
  execution, and have no CPL restriction. Enabled TESTUI would
  copy UIF to CF and clear OF, SF, ZF, AF and PF. UIRET would
  pop RIP, RFLAGS and RSP, check RIP canonicality and any active
  shadow stack, restore flags selected by 254DD5h and clear
  monitor state. UIF would come from saved bit 1 with
  CPUID.7.1:EDX[17], otherwise it would be set. The
  [disabled tests](../kvm/kvm-tests-exception.cpp) put the frame
  on an unmapped page and verify #UD before a stack access.

## Differential runs

The [AMX tests](../kvm/kvm-tests-amx.cpp) and user-interrupt tests
select `KVM_FILTERS='AMX;UINTR disabled'` with both templates.
Decoding the 64-bit listings with iced-x86 found all 15 form keys
in the disabled cases on each machine and all ten implemented
keys in successful sequences on the Xeon. Both initial register
fills were checked. The cases also cover compatibility mode.
The [16-bit tests](../kvm/test-vm86.cpp) check all 15 in protected
mode and VM86 under both fills. Real mode was inspected in the
decoder only. TSX aborts, enclave execution, other palettes and
enabled AMX on AMD were unavailable.

The initial run linked the tests against model ecbfcba. Threadripper
7980X passed 68/68. Xeon Platinum 8562Y+ passed 506/516 with
all ten failures in the split-row store cases above. After
the store preflight fix the integrated f9a0035 run passed
68/68 and 558/558 respectively, including 42 additional Xeon
STTILECFG cases. The 16-bit subset passed 60/60 on each processor
with both builds. These runs preceded the separate row address
regressions.

With the row address fix and all 90 boundary regressions in
0a867ac9, the integrated subset passed 68/68 on Threadripper and
648/648 on Xeon. This includes all three memory instructions at
the 4 GiB offset boundary and across the low canonical limit.
