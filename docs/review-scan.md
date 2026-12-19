# BSF, BSR and BSWAP

Compared SDM 093 Vol. 2A pp. 3-107–111 and APM 4.11 Vol. 3 pp. 123–125
(combined PDF pp. 1450–1452) with the [form index](instruction-forms.tsv).
The eight opcode rows and the additional `BSWAP_R16` decoder entry
account for nine keys.

## BSF and BSR

Rows 1–3 of each instruction use 0F BC or 0F BD with a 16-, 32- or
64-bit ModR/M register destination and a register or memory source.
[Operand size](../model/operands.sail) follows CS.D and 66h outside
64-bit mode. In 64-bit mode it defaults to 32 bits, 66h selects 16
and REX.W overrides both. The [ModR/M decoder](../model/insn_modrm.sail)
applies REX.R and REX.B to the respective fields. The source read
precedes any flag or register changes, including for aliases.

[BSF](../model/insn_baseline.sail) counts the low zero bits with
`popcount(~x & (x - 1))`. BSR finds the highest set bit by filling the
bits below it and counting the resulting ones, then subtracting one.
The extra bit at index zero ensures that [bsr](../model/branchless.sail)
always receives a nonzero input. It cannot move an existing highest bit.
A successful word write preserves bits above 15. A doubleword write
clears bits 63–32 in 64-bit mode.

A zero source sets ZF and selects the old destination instead of the
index. The previous code made the high half of a 32-bit scan destination
arbitrary. The executable model cleared it and the tests excluded it.
With the full register compared, 12 of 858 BSF/BSR and BSWAP cases on
each host differed only in RAX[63:32]. For example, with RAX =
FFFFFFFF00000000h, `BSF EAX,EAX` and `BSR EAX,EAX` preserved all bits on
both hosts and Sail returned zero. Both operations now use
`finish_bit_scan`. The APM specifies preservation. SDM footnote 1
allows older CPUs also to clear the entire upper half. One unspecified
bit selects between those outcomes on Intel. The C++ backend selects
preservation. Other [32-bit register writes](../model/regs.sail) still
leave the high half unspecified outside 64-bit mode.

Only ZF has a common definition. The model and tests retain the APM
rule for CF, OF, SF, AF and PF, all undefined. [SDM-28](intel-sdm-issues.md#sdm-28)
records the open PF question. Native runs on each host sampled eleven
source patterns at every width with all six input flags clear or set.
In all 132 cases, CF, OF, SF and AF cleared. PF indicated even parity
of the index and was set for a zero source. These observations do not
establish the SDM's flag rule.

F3 selects TZCNT with BMI1 or LZCNT with the LZCNT feature bit. Each
falls back independently to its scan when the feature is absent
(SDM pp. 4-731 and 3-578, APM Vol. 3 pp. 362 and 234). The F2 cells
in APM Table A-4 are blank. Both CPUs produced the same native results
with F2 in the 132 cases above. Sail ignores F2 here. This reserved
combination is outside the indexed forms.

## BSWAP

Rows 1–2 use 0F C8–CF with 32- or 64-bit operands. The low opcode
bits and REX.B select one GPR. REX.R has no effect. The decoder
uses the same operand size rules as the scans. The byte concatenations
in [bswap](../model/branchless.sail) reverse all four or eight bytes.
The instruction leaves all flags unchanged. Both descriptions leave a
16-bit result undefined. The instruction writes only that word, keeping
the 16-bit reversal in the helper available for MOVBE.

## Coverage and limits

* On each CPU, iced-x86 decoded normal single-instruction inputs for
  all 25 combinations of form, mode (64-bit or 32-bit compatibility)
  and register or memory operand in each fill. The
  [encoding tests](../kvm/kvm-tests-encoding.cpp) include every bit
  index, overlapping registers, misaligned reads, #PF on crossing the
  last page by one byte and #GP versus #SS for noncanonical addresses.
  The [decoder](../model/insn_dispatch.sail) rejects LOCK on all three
  instructions before data access. Fault cases compare every flag.
* The [16-bit runner](../kvm/test-vm86.cpp) passed 40 scan and swap
  cases on each CPU in protected and virtual-8086 mode. An SS read at
  FFFEh fits for a word and gives #SS for a doubleword. The
  [system test](../system-emu/tests/test-basic.cpp) also checks real
  mode and independently disables BMI1 and LZCNT for the F3 fallbacks.
* Neither CPU lacks the two count extensions. Real mode and feature
  absence were checked in Sail only. CPL3 #AC remains unmodeled.
  No independent proof of the full instruction paths was performed.
