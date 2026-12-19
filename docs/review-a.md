# Instruction review from AAA through ANDPS

The first 34 entries cover 151 form keys. See the [integer addition
review](review-add.md) for ADC, ADCX, ADD and ADOX. Page references
use SDM revision 093 and APM 4.11. The KVM tests use both register
fills on the AMD Ryzen Threadripper 7980X and Intel Xeon Platinum 8562Y+.
The [test record](review-runs.md) distinguishes executed cases from
the [input listings](instruction-forms.tsv).

## ASCII adjustments

SDM Vol. 2A pp. 3-1–8 and APM Vol. 3 pp. 81–84 (PDF 1408–1411)
cover six rows. `AAA` (37) and `AAS` (3F) have one row each.
`AAD_IMM8` (D5 ib) and `AAM_IMM8` (D4 ib) each include the
base-ten row as ib = 0Ah. None uses ModR/M or a memory operand.

[decode_execute](../model/insn_dispatch.sail) uses the same 16- and
32-bit paths regardless of CS.D and size overrides. [write_gpr](../model/regs.sail)
preserves EAX[31:16]. AAA/AAS adjust AX by ±0106h if AF is set or
AL[3:0] > 9, then always clear AL[7:4]. AF and CF report adjustment.
OF, SF, ZF and PF are undefined. AAS at AX = 0110h with AF clear gives
0100h despite the APM's whole-byte wording. Outside unpacked-digit
examples, AAA at FEFAh and AAS at 0100h with AF set change AH by two,
as in the SDM operations. See [SDM-12](intel-sdm-issues.md#sdm-12).

AAD clears AH and writes the low byte of AL + AH × ib. AAM divides
unsigned AL by ib, writing quotient to AH and remainder to AL.
[update_SF_ZF_PF](../model/rflags.sail) uses AL alone. OF, AF and CF
are undefined. LOCK (APM §1.2.5) and 64-bit mode raise #UD before
AAM's zero-base #DE. Faults precede AX writes.
[step](../model/fetch_execute.sail) retains the faulting RIP.

The [BCD tests](../kvm/kvm-tests-compat.cpp) in `05886fd` cover every
AL × AF at selected AH, every base at selected AX, 66h + 67h and
the exceptions above. Both fills compare all flags on faults.
Compatibility tests exclude the inaccessible high halves of RAX–RDI.
A separate native i386 run on the Threadripper 7980X matched EAX and
defined arithmetic flags against the formulas for all AX × AF × CF
for AAA/AAS and all AX × base for AAD/AAM except AAM 0.
This checks one CPU and supplies no formal proof of Sail.

The dedicated [16-bit tests](../kvm/test-vm86.cpp) use the same AX
operations in a protected code segment and virtual-8086 mode. They
compare the saved and live flags after clearing only the bits the
manual leaves undefined. AAM 0 delivers #DE with the original flags.

## SIMD addition

SDM Vol. 2A pp. 3-16–30 and APM Vol. 4 pp. 25–44.

Checked all 24 rows in the form index against the encodings in both manuals.
No aliases among these rows. No undefined arithmetic result or RFLAGS bits
on the defined forms. AVX10.1 is a separate, unimplemented feature profile.

* ADDPD and ADDPS rows 1–6 each use 66 or NP with 0F 58. They cover legacy
  XMM, VEX XMM/YMM and EVEX XMM/YMM/ZMM, including m64bcst or m32bcst and
  512-bit embedded rounding. EVEX.W selects double or single precision.
* ADDSD and ADDSS rows 1–3 each use F2 or F3 with 0F 58. Legacy forms
  preserve everything above the low 64 or 32 bits. VEX and EVEX copy the
  rest of XMM from vvvv even if EVEX mask bit zero disables the low result.
  Scalar memory accesses are 8 or 4 bytes. The SDM recommends VEX.L=0.
* ADDSUBPD and ADDSUBPS rows 1–3 each use 66 or F2 with 0F D0. The SSE3
  and VEX XMM/YMM forms subtract source two from source one at even indexes
  and add at odd indexes, repeated per 128 bits. No EVEX form.

Traced simd_0f_forms, vex_check_form and evex_check_form through
insn_sse_fp.sail, insn_vex_fp.sail, insn_vex_int.sail and insn_evex_fp.sail.
insn_simd.sail shares the element operations. Legacy writes preserve high
bits and VEX/EVEX clear above VL. Checked EVEX masking, memory suppression,
rounding and SAE in insn_evex.sail. report_simd_exceptions combines active
IE, DE, OE, UE and PE before writeback, preserves sticky ZE, and takes #XM
or #UD with CR4.OSXMMEXCPT clear. A fault preserves the whole destination.
FP arithmetic uses host SSE_LANE in emu-shared/x86-externals-common.cpp.
These are differential checks, with no independent proof of IEEE arithmetic.

The [operand matrix](../kvm/kvm-tests-avx-fp.cpp) tests every form in
long and compatibility modes with both register and memory operands.
It checks the last mapped byte, legacy alignment, six broadcasts and
mask bits outside the active width. The [exception tests](../kvm/kvm-tests-fp-edge.cpp)
exercise all four embedded rounding controls with both signs and a
different MXCSR rounding mode, competing invalid and overflow, sticky
flags, masked signaling NaNs and broadcasts without SAE. See
[SDM-15](intel-sdm-issues.md#sdm-15), [SDM-16](intel-sdm-issues.md#sdm-16),
[SDM-17](intel-sdm-issues.md#sdm-17) and [SDM-18](intel-sdm-issues.md#sdm-18).

APM Vol. 4 pp. 31 and 35 mention 128-bit memory for scalar addition
despite the encoding tables. The ADDSUBPD/PS support rows on pp. 39
and 42 give SSE2 and SSE respectively where the instructions require
SSE3. The ADDSUBPD encoding description on p. 40 reverses the low
subtraction compared with p. 39 and both hosts.

## AES

SDM 093 pp. 3-33, 3-39, 3-45 and 3-51, rows 1–6 each, plus 3-57 and
3-58, rows 1–2 each. Checked all 28 forms against the SDM and APM
4.11 Vol. 4 pp. 45–60. AESENC starts on combined APM PDF page 2119,
omitted from the bookmarks but included in the corrected form index.

* The four rounds use 66 0F 38 DC–DF with an XMM destination/state and
  XMM/m128 source. VEX.128/256 and EVEX.128/256/512 take the state in
  vvvv and the round key from a full-width register or memory operand.
  The EVEX tuple scales disp8 by 16, 32 or 64 without masking, broadcast
  or fault suppression. Independent 128-bit lanes use the appropriate
  ordinary or final round in model/crypto.sail via model/insn_simd.sail.
* AESIMC uses 66 0F 38 DB and AESKEYGENASSIST uses 66 0F 3A DF ib.
  They write XMM from XMM/m128. The assist uses source dwords 1 and 3
  and zero-extends imm8. Only the VEX.128 alternative exists, with
  encoded vvvv = 1111b. Legacy writes preserve upper bits. VEX and EVEX
  clear bits above VL. RFLAGS and MXCSR are unchanged. No undefined
  outputs or relaxed comparisons.
* Legacy forms require AES, VEX.128 adds enabled AVX state, VEX.256
  requires VAES, and EVEX requires VAES and AVX512VL or AVX512F according
  to width. See insn_dispatch.sail, insn_vex_dispatch.sail and
  insn_evex_forms.sail. Check Type 4 and E4NF per SDM Tables 2-21 and
  2-52. On both hosts legacy XMM instructions raised #UD with
  CR4.OSFXSR clear, even before a data #PF. The old model completed or
  took #PF (30 AMD and 28 Intel mismatches). `3ec106d` adds the regression
  and MMX, VEX and EVEX controls. `a481d7e` gates legacy XMM and MXCSR
  instructions, including mixed MMX/XMM forms and SSE4a.
* `2550ae8` adds AES operands. Each form runs in 64-bit and 32-bit
  compatibility mode, with register overlap, distinct memory bytes,
  exact page-end reads and #PF. Legacy misalignment gives #GP or succeeds
  with AMD MXCSR.MM. VEX/EVEX permit misalignment and fault if the last
  byte crosses the page. Disabled XCR0 state gives #UD before #PF in
  64-bit mode. Both register fills compare the full state on faults.
  No CPL3 #AC, AVX10.1 or formal proof.
  The model has no independent AVX CPUID flag for VEX.128.

### Key Locker scope

SDM pp. 3-35, 3-37, 3-41, 3-43, 3-47, 3-49, 3-53 and 3-55 each
have one separate memory-only F3 row. DC–DF take XMM plus m384/m512,
D8 /0–3 takes m384/m512 with implicit XMM0–7. Out of scope per the ISA
checklist §1.20. The model has no internal wrapping key or Key Locker
extension. These encodings reach #UD. No Key Locker execution claimed.

See [SDM-19](intel-sdm-issues.md#sdm-19) for the implicit registers,
[SDM-20](intel-sdm-issues.md#sdm-20) for the feature bit and
[SDM-21](intel-sdm-issues.md#sdm-21) for the AESENC text.

## Logical AND

SDM Vol. 2A pp. 3-60–74.

Compared all 45 indexed rows with APM 4.11 PDF pp.1420–1423 and
2129–2140, and the SDM exception tables 2-21, 2-29 and 2-51.
The new KVM template in `647a2bb` covers every applicable 64-bit and
32-bit compatibility form, including both r/m choices and each EVEX
broadcast. The iced-x86 1.21.0 check used normal single-instruction
inputs only.

* AND (19 rows) uses 20–25 and 80/81/83 /4. Checked both directions,
  sign extension, byte registers before and after REX, partial writes,
  32-bit zero extension, 82 /4 outside 64-bit mode, legal memory LOCK
  and illegal LOCK, and read versus write-intent #PF. AND clears CF/OF,
  sets SF/ZF and low-byte parity, and leaves AF undefined.
* ANDN (2 rows) complements the VEX.vvvv input before AND with r/m.
  Checked W0/W1, W ignored in compatibility mode, L=1 #UD, execution
  with AVX state disabled, and memory faults. CF/OF clear, SF/ZF
  follow the result, AF/PF are undefined. Fault tests compare all flags.
* ANDNPD, ANDNPS, ANDPD and ANDPS (6 rows each) use NP/66, opcodes
  55/54, VEX.WIG and EVEX.W0/W1. Checked the SSE/SSE2 low-XMM write,
  VEX/EVEX upper clearing, preservation of flags and MXCSR with
  signaling NaNs and subnormals, 32/64-bit masks, full and broadcast
  scales, and fault suppression when only high mask bits are set.
  Existing SSE and AVX FP packed tests also check legacy alignment,
  unaligned VEX memory and EVEX page crossings.

`00d3187` prevents C4, C5 and 62 vector encodings from executing in
real mode after distinguishing LES, LDS and BOUND. The regression
failed on the previous model. A standalone Zen 4 KVM real-mode probe
with CR4.OSFXSR/OSXSAVE set and XCR0=E7h delivered #UD at the input
IP for ANDN, VANDNPS and EVEX VANDPS. Legacy ANDPS and AND AX ran.
The system test also accepts all three encodings with CS.D=0 in
protected mode.

See [SDM-22](intel-sdm-issues.md#sdm-22) and
[SDM-23](intel-sdm-issues.md#sdm-23) for the EVEX examples. APM Vol. 4
pp. 61, 64 and 67 omit 512 bits from the introductory list of widths.
Their support and encoding tables include it. Page 64 also gives XMM
for the second YMM source, corrected to YMM by the table on p. 65.

## Shared checks

The original [ModR/M decoder](../model/insn_modrm.sail) for EVEX
treated 16-bit r/m = 5 as an absolute disp32 and consumed bytes of
the next instruction. All 32 EVEX forms with [DI] disagreed in both
fills on the AMD host. The decoder now uses the same 16-bit table
as the legacy and VEX paths. The signed disp8 is multiplied by the
tuple size before wrapping. A disp16 remains unscaled. VSIB still
requires 32- or 64-bit addressing.

The [16-bit runner](../kvm/test-vm86.cpp) exercises all 76 SIMD
encodings above with a register source and [DI] in protected mode
and VM86. It checks MXCSR, the eight visible vector registers, the
opmasks, the interrupt frame, the GPRs and memory. The 18 broadcast
forms also run in both modes. Legacy instructions can execute in
VM86. VEX and EVEX must fault even with the required XCR0 state.
Other probes cover BP-based SS selection, address wrap, compressed
disp8, 67h, segment limits and the CR4.OSFXSR check.

The [CR0 tests](../kvm/kvm-tests-cr0.cpp) combine TS, disabled OSFXSR
and an unmapped address. Both hosts prioritize #UD over #NM for ADDPS
and CVTPS2PI. MMX PINSRW takes #NM. The [feature tests](../kvm/kvm-tests-features.cpp)
also check the MMX-only forms of SSSE3 and the independent requirements
of VEX and EVEX. FXSAVE and FXRSTOR retain their own checks.

The review does not exhaust real-mode permutations, segment and page
fault combinations, or all floating-point data. CPL3 alignment checks
and concurrency between processors are outside the tested model.

A separate check selected a representative ModR/M byte for every
map, mandatory prefix, opcode, shift-group subopcode and register or
memory alternative accepted by the three legacy SIMD form tables.
iced-x86 1.21.0 decoded all 700 inputs. With CR0.TS set and explicit memory
sources or destinations unmapped, the 166 pure MMX forms took #NM
regardless of CR4.OSFXSR. The other 534 forms took #UD with OSFXSR
clear and #NM with it set, except that the two unsupported SSE4a
stores on Intel always took #UD. Both register fills agreed with the
model on each CPU (2,800/2,800 per host). This checks fault selection
before data access. It supplies no arithmetic coverage.
