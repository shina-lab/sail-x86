# Compatibility encodings and reserved NOPs

These nine supplement entries contribute 59 [indexed forms](instruction-forms.tsv).
The compatibility rules are in Intel SDM 093 Vol. 3B
[§25.15](https://cdrdv2-public.intel.com/929360/253669-093-sdm-vol-3b.pdf#page=454)
and [§25.18.9](https://cdrdv2-public.intel.com/929360/253669-093-sdm-vol-3b.pdf#page=463).
AMD APM 4.11 Vol. 3 Tables A-4, A-6, A-7 and A-15 distinguish
the integer aliases, NOPs and reserved x87 cells.

## Obsolete x87 controls

DB E0, DB E1 and DB E4 are the no-wait forms of FENI, FDISI and
FSETPM. The three other keys add a separate 9B [WAIT](review-wait-wb.md#6-1-waitfwait).
The [x87 dispatcher](../model/insn_x87.sail) preserves the control,
status and tag words, the stack, the saved pointers and the opcode.
Both processors executed the three DB forms with an unmasked
divide-by-zero pending. WAIT reports #MF in that case. CR0.EM or
CR0.TS still causes #NM for the DB forms. WAIT takes #NM only with
TS and MP both set. LOCK raises #UD on a complete encoding.

## x87 stack operations and aliases

Each of the nine ranges below selects ST(i) for i = 0 through 7.
The dispatcher matches the register form before mapping to a
canonical opcode. It retains the original bytes for the saved FOP.
The APM marks these cells reserved. For the corresponding operations
see Vol. 5 pp. 234, 249, 302 and 324.

| Bytes | Effect |
| --- | --- |
| DC D0+i | [FCOM](review-x87-a.md#comparisons), D8 D0+i |
| DC D8+i, DE D0+i | FCOMP, D8 D8+i, with one pop |
| DD C8+i, DF C8+i | [FXCH](review-x87-c.md#arithmetic-and-comparisons), D9 C8+i |
| DF D0+i, DF D8+i | [FSTP](review-x87-c.md#stores), DD D8+i |
| D9 D8+i | FSTPNCE, FSTP without the stack-underflow exception |
| DF C0+i | FFREEP, [FFREE](review-x87-a.md#fdecstp-and-ffree) then pop |

The three compare ranges set C3:C2:C0 for greater, less, equal
and unordered. An unmasked invalid comparison suppresses the pop.
DE D9 remains FCOMPP. FXCH and the ordinary FSTP aliases inherit
the normal empty-stack responses. D9 D8+i with ST(0) empty instead
leaves the destination value and tag intact and pops even with
invalid operation unmasked. FFREEP marks the original ST(i) and
ST(0) empty and advances TOP once, including when i = 0.
See [SDM-787](intel-sdm-issues.md#sdm-787).

These operations preserve RFLAGS. FFREE leaves all four x87
condition codes undefined. FXCH and FSTP leave C0, C2 and C3
undefined. The existing `x87_finish_cc` preserves those three
bits and clears C1 on a successful register exchange, exact
store or free, including the FFREEP alias. The full status-word tests exercise this stronger
choice on both hosts. The saved environment after FFREEP
follows the same vendor-specific handling as FFREE, including
undefined pointers and opcode on Intel.

## Group 1 and Group 3

APM Vol. 3 Table A-6 pp. 536–537 and SDM Vol. 3B p. 25-6 agree.

* Outside 64-bit code, 82 /0–7 ib selects ADD, OR, ADC, SBB,
  AND, SUB, XOR and CMP in that order. The [decoder](../model/insn_dispatch.sail)
  shares the 80h [byte operations](../model/insn_alu.sail).
  ADC and SBB read CF. Arithmetic sets OF, SF, ZF, AF, PF and
  CF. Logical operations clear OF and CF, set SF, ZF and PF from
  the result and leave AF undefined. CMP only reads the operand.
  LOCK requires a writable memory destination and excludes CMP.
  A complete 82h instruction raises #UD in 64-bit code.
* F6 /1 ib and F7 /1 iw or id use the same [TEST](review-test.md#test)
  handlers as /0. The four operand widths are 8, 16, 32 and 64.
  A qword operand uses a sign-extended imm32. The [handlers](../model/insn_groups.sail)
  fetch the immediate before reading the operand, so RIP-relative
  addressing includes its length. The AND result sets logical
  flags without a write. LOCK always raises #UD before data access.

## Reserved NOPs

The 32 keys cover nine opcodes at three operand widths plus five
explicit 0F 0D /3–7 memory forms. The [handlers](../model/insn_baseline.sail)
consume ModR/M, SIB and displacement without a data transfer or a
flag change. A data address outside the mapped pages does not fault.

* 0F 0D includes PREFETCHW /1 and the PREFETCHWT1 /2 slot.
  AMD assigns /0 to PREFETCH and treats the other reserved
  memory fields as synonyms of /0, including the index's
  PREFETCHW spelling for /3. Register forms raise #UD on AMD
  and act as NOPs on Intel. See [prefetch results](review-shuffle.md#prefetchh-and-prefetchw).
* 0F 18 /0–3 selects data prefetch hints. /6 and /7 select
  instruction hints under the conditions in
  [SDM-788](intel-sdm-issues.md#sdm-788). 0F 19 and 0F 1D
  remain reserved. 0F 1C /0 memory without a mandatory prefix
  selects [CLDEMOTE](review-clear.md#cache-operations).
  0F 1F /0 is the multi-byte NOP.
* 0F 1A–1B covers [MPX](review-arpl.md#mpx).
  F3 0F 1E includes [ENDBR](review-emms.md#encodekey-and-endbr)
  and [RDSSP](review-rd.md#rdsspd-and-rdsspq).
  See [SDM-789](intel-sdm-issues.md#sdm-789).
  Only the disabled behavior of MPX, IBT and shadow stacks is
  covered here. Cache effects and optional page-table updates
  by prefetch hints are outside these comparisons.

## Instruction fetch and test results

The decoder previously rejected 82h in 64-bit code before fetching
ModR/M and the immediate. Invalid LOCK prefixes on D8–DF, 0F 0D and
0F 18–1F also bypassed the addressing bytes. Both Zen 4 and Emerald
Rapids finish fetching those instructions. A missing page can cause
#PF, and needing byte 16 gives #GP(0). The fix defers #UD through
the last instruction byte without accessing the data operand.
Only the mode, prefix and opcode control the new checks.

* With the new [regressions](../kvm/kvm-tests-exception.cpp),
  28 of 346 cases in `UD fetch` and `Invalid LOCK fetch` failed
  on each host before the fix. All passed afterwards. They are
  included in 9,096 passing cases per host across the selected
  integer, hint, x87 and fetch categories. The
  [x87 compatibility tests](../kvm/kvm-tests-x87-compat.cpp)
  cover every alias register, rotated TOP, stack holes for the
  two special forms and adjacent invalid encodings.
* A separate KVM sweep covered all D8–DF and hint opcode fetch
  boundaries, the obsolete DB forms with EM or TS, all eight
  ModR/M.reg fields of 0F 0D and 0F 18–1F, the 82h aliases and
  all four TEST widths. It included register and memory forms,
  LOCK, operand-size and other prefix variants. Before the fix,
  280 of 12,087 AMD cases and 252 of 11,623 Intel cases failed.
  All passed afterwards.
* A temporary [16-bit runner](../kvm/test-vm86.cpp) expansion
  passed 292 cases per host across protected mode and VM86.
  It used ST(1) for each x87 range, all three DB forms with and
  without WAIT, every 82h operation, byte, word and dword TEST
  and one hint field per opcode at 16 and 32 bits. The two sweeps
  were local review probes. Only the focused fetch regressions
  were added to the regular suite.
