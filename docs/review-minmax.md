# MASKMOV, MAX and MIN

Reviewed all 39 [indexed forms](instruction-forms.tsv). Pages are printed
pages in Intel SDM 093 Vol. 2B and AMD APM 4.11 Vol. 4, except MASKMOVQ
in APM Vol. 5. All use map 0F with ModR/M.

| SDM | APM | Family | Forms | Prefix | Opcode |
|---|---|---|---:|---|---|
| 4-1 | 252–253 | MASKMOVDQU | 2 | 66 | F7 |
| 4-3 | Vol. 5, 28–30 | MASKMOVQ | 1 | NP | F7 |
| 4-5 | 254–257 | MAXPD | 6 | 66 | 5F |
| 4-8 | 258–260 | MAXPS | 6 | NP | 5F |
| 4-11 | 261–263 | MAXSD | 3 | F2 | 5F |
| 4-13 | 264–266 | MAXSS | 3 | F3 | 5F |
| 4-16 | 267–270 | MINPD | 6 | 66 | 5D |
| 4-19 | 271–274 | MINPS | 6 | NP | 5D |
| 4-22 | 275–277 | MINSD | 3 | F2 | 5D |
| 4-24 | 278–280 | MINSS | 3 | F3 | 5D |

## Masked byte stores

Checked [MMX](../model/insn_mmx.sail), [SSE2](../model/insn_sse_int.sail)
and [AVX](../model/insn_vex_int.sail). MASKMOVQ uses MMX registers
and requires SSE or the corresponding AMD extension. VMASKMOVDQU
requires VEX.128, WIG and reserved vvvv = 1111b. ModR/M.reg selects the data
register and r/m the mask register. An explicit memory mask gives #UD.
The address size selects DI, EDI or RDI with DS by default and segment
override allowed. Each mask byte's top bit selects the corresponding
data byte. No alignment is required. See
[SDM-130](intel-sdm-issues.md#sdm-130) for the byte offsets and
[SDM-131](intel-sdm-issues.md#sdm-131) for ModR/M.

Checked the state guards including CR0.EM, CR0.TS, OSFXSR for legacy
XMM, and AVX state enablement for VEX. MASKMOVQ checks for a pending
x87 exception and on success sets TOP to zero and all tags valid even
with an empty mask. All three preserve RFLAGS and MXCSR. The model
does not simulate write-combining or the non-temporal cache hint.

### Fault ordering and destination bounds

The old byte loop added each index before truncating the address,
checked only selected bytes, and could modify the first page before
a fault on the second. The SDM allows faults with an all-zero mask
and the APM describes implementation-dependent behavior for masked
bytes. Both tested CPUs check the entire destination even with an
empty mask. A fault leaves all bytes intact.

The shared [maskmov_store](../model/insn_sse_int.sail) now computes
the initial offset once and checks segment write access, the limit
and translation of the whole range before writing any bytes. The
existing mask-bit selection is unchanged. For an unmapped page
beginning at B and a store starting at A, the observed #PF reports
CR2 = max(A, B) for MASKMOVQ and for AMD's DQU forms. Intel checks
the upper qword of DQU first, giving max(A + 8, B) on the tested
crossings. Only vendor and operand width select that order.

Also inspected [VMASKMOVPS/PD and VPMASKMOV](../model/insn_vex_arith.sail)
and EVEX masked stores. Their per-element fault suppression rules
require checking only active elements, so the change is confined to
the three F7 forms.

## Floating-point selection

Checked [legacy](../model/insn_sse_fp.sail), [VEX](../model/insn_vex_fp.sail)
and [EVEX](../model/insn_evex_fp.sail) execution, [EVEX form
validation](../model/insn_evex_forms.sail), [masked memory
access](../model/insn_evex.sail) and [lane operations](../emu-shared/x86-externals-common.cpp).

* Legacy requires SSE for single and SSE2 for double precision.
  VEX requires AVX and ignores W. EVEX requires AVX512F, plus VL for
  128- and 256-bit packed forms. EVEX.W is 0 for single precision
  and 1 for double. Packed lengths are 128 for legacy, 128 or 256 for
  VEX, and 128, 256 or 512 for EVEX. Scalar length is ignored.
* Legacy uses the old destination as source 1 and preserves all bits
  above the result. VEX and EVEX select source 1 through vvvv and
  clear bits above the vector length. Scalar operations copy bits
  127:32 or 127:64 from that first source even when k[0] is clear.
  Masked lanes retain the old destination or become zero.
* The first source wins only on strict greater-than for MAX or strict
  less-than for MIN. Ties including opposite signed zeros and unordered
  comparisons select source 2. A selected SNaN retains its bits with
  invalid masked. QNaNs also signal invalid. The APM exception lists
  above mention SNaNs only. Both hosts give #XM for a QNaN with
  invalid unmasked. Subnormals signal denormal unless DAZ is set.
  Inactive lanes and SAE suppress exceptions. Unmasked exceptions
  preserve the destination. Checked sticky MXCSR flags and unchanged
  RFLAGS with no new exclusions.
* Packed memory uses full vector width, or one element for EVEX.b
  broadcast. Legacy packed inputs require 16-byte alignment. Scalar
  memory uses four or eight bytes. EVEX suppresses masked-off accesses.
  With a register source, EVEX.b requests SAE for scalar or 512-bit
  packed operations. Checked packed Type 2/E2 and scalar Type 3/E3.
  See [SDM-132](intel-sdm-issues.md#sdm-132) for legacy upper bits and
  [SDM-133](intel-sdm-issues.md#sdm-133) for the MINSS exception classes.

## Differential evidence

Ran independent KVM builds on the Ryzen Threadripper 7980X and
xeon3 (Xeon Platinum 8562Y+). Counts below include both initial
register fills. The boundary tests compare the last mapped page,
including after faults.

| Focus | Normal | Expected faults | Passed per host |
|---|---:|---:|---:|
| [MASKMOV bounds](../kvm/kvm-tests-mmx.cpp) | 144 | 288 #PF, 12 #UD | 444 |
| [SIMD minmax forms](../kvm/kvm-tests-avx-fp.cpp) | 1,440 | 288 #XM, 176 #PF, 16 #GP | 1,920 |

Decoded the successful 32- and 64-bit cases against the index with
iced-x86. Each mode and fill covers 87 combinations, comprising
three masked stores, both register and memory sources for all 36
arithmetic forms, and 12 broadcasts. The AVX FP template including
generated variants passed 23,571 cases on AMD and 23,569 on Intel.

[Protected 16-bit and VM86 tests](../kvm/test-vm86.cpp) passed 366
cases per CPU. These include the same 87 combinations in both modes
(VEX and EVEX give #UD in VM86), masked stores across the segment
limit with the last mask bit clear, and protected-mode stores through
a read-only DS. The 16-bit SIMD monitor does not compare x87 tags.
The arithmetic helpers use native SSE, so this comparison is not
an independent proof of their arithmetic. Invalid prefixes, debug
traps and cacheability combinations were not exhaustively tested.

A separate 64-bit probe put RDI at 0x200000 minus p for p from −2
through the store width in bytes. It used empty, full, both alternating
and every single-byte mask. Before the fix, 1,546 of 1,784 cases
differed on AMD and 1,574 on Intel. After the fix all 1,784 matched
on each CPU, including CR2 and memory.

## Separate discrepancy in the MMX template

The isolated MMX template generated a variant of the EMMS test
named `emms preserves masked divide-by-zero [register r/m as memory]`.
With zero fill its code was `d9 e8 41 d9 2b de f9 0f 77 df e0`.
Replacing FLDZ with FLDCW [r11] loads zero at 0x11800 and leaves
only one value on the stack. FDIVP thus leaves an unmasked stack
fault pending before EMMS.

With guest CR0 = 0x80000011 (NE clear), Intel raised #MF at 0x10007
and Sail completed. The Intel template had 3,691 passes and this
one failure. The isolated AMD run timed out after eight seconds
(exit 124). The model's [pending x87 check](../model/exceptions.sail)
requires NE. No global defaults or comparisons were changed.

Reproduce with this review's isolated harness. The slice number can
shift with generation order. Locate the exact bytes with KVM_LIST.

```sh
timeout -k 2s 8s build/kvm/kvm_harness --template=kvm-tests-mmx.cpp \
  --category='Variant reg to mem' --slice=4/99
```

The unfiltered case listing from the concurrent main build at
210dbf3 did not contain this sequence among 8,376 register-to-memory
variants. An earlier FLDZ followed by FSTP [rdi] had already claimed
the D9 EE transformation. A second build with the new tests had
8,382 variants overall and reproduced the same distinction.

For a separate NE-enabled experiment, prefixed the bytes with
`0f 22 c0 39 c9` (MOV CR0,RAX and CMP ECX,ECX), RAX = 0x80000031.
Ran with and without EMMS before FNSTSW AX. Control words 0 and
0x037e gave AX = 0xb8c1 immediately after FDIVP and #MF at 0x1000c
with EMMS. Control word 0x037f gave AX = 0x0041 either way. All
12 cases matched per host. The separate NE-clear discrepancy is
consistent with the [x87 store probes](review-x87-c.md) and remains
open. External exception signaling is outside the modeled scope.
