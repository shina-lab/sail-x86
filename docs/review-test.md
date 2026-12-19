# TEST, TZCNT and UD

Intel SDM 093 Vol. 2B pp. 4-721–722, 4-731–732 and 4-737
correspond to [24 indexed forms](instruction-forms.tsv). Compare
AMD APM 4.11 Vol. 3 pp. 360–363 and 366.

## TEST

- Rows 1–4 select AL, AX, EAX or RAX with A8/A9. Rows 5–8 use
  F6/F7 /0 with a register or memory operand. A qword TEST takes a
  sign-extended dword immediate in both groups. Both hosts also
  decode /1 as TEST. The instruction tables list only /0. SDM Vol. 3B
  §25.15 and APM Vol. 3 Table A-6 also specify the
  [/1 alias](review-extra-legacy.md#group-1-and-group-3).
- Rows 9–12 use 84/85 with the second register in ModR/M.reg.
  The byte register codes 4–7 select AH, CH, DH, BH without REX
  and SPL, BPL, SIL, DIL with an unextended REX prefix.
- The [decoder](../model/insn_dispatch.sail) and
  [Group 3 handler](../model/insn_groups.sail) read both operands,
  form their bitwise AND and discard the result.
  [`update_flags_logic`](../model/rflags.sail) clears CF and OF,
  derives SF, ZF and low-byte parity and leaves AF undefined.

Neither operand receives a write. The #GP row on APM p. 361
mentions a non-writable destination segment. With CS readable,
both the register-source and immediate-source forms completed
through CS on a read-only page on both hosts. The same address
through a null DS faults. See [SDM-354](intel-sdm-issues.md#sdm-354).
An SS limit violation or noncanonical SS address gives #SS(0),
an invalid data address in another segment gives #GP(0), and
translation faults give #PF before the flag update.

## TZCNT

Rows 1–3 use F3 0F BC /r at 16, 32 and 64 bits. With
CPUID.(7,0):EBX[3] set, the [handler](../model/insn_baseline.sail)
reads the source before updating the destination, including
register aliases. It counts the low zero bits with
[`popcount(~x & (x - 1))`](../model/branchless.sail) at operand
width. Zero gives the operand width and sets CF. An odd input
gives zero and sets ZF. OF, SF, AF and PF are undefined. Without
BMI1 the same bytes execute [BSF](review-scan.md#bsf-and-bsr).
A zero input then sets ZF and the two tested CPU profiles preserve
the destination. The source uses the normal read fault checks.

## UD

The four SDM rows cover UD0 (0F FF), UD1 (0F B9), UD2 (0F 0B)
and UDB (D6). The index also includes word and qword forms of
UD0 and UD1 and a two-byte UD0 form. None requires a feature bit.
After successful decoding all fault with #UD at the first byte,
without a data read, write or flag change. D6 is UDB only in
64-bit code. Elsewhere [SALC](../model/insn_dispatch.sail) sets AL
from CF, preserving the flags.

Previously the decoder consumed a ModR/M byte for UD0 and stopped
at the opcode for UD1. Emerald Rapids fetches the full addressing
bytes for both, including SIB and displacement. Zen 4 stops at the
opcode for both. SDM note 1 mentions a shorter UD0 and APM p. 366
notes the possible early #UD on UD1. A missing addressing byte
therefore gives #PF or a segment fault on the Xeon and #UD on
Zen 4. See [SDM-355](intel-sdm-issues.md#sdm-355).

## Invalid LOCK and instruction fetch

Both hosts fetch the instruction bytes needed for TEST and TZCNT
before rejecting LOCK. Incomplete instructions can fault on the
next page or raise #GP at byte 16. The completed instruction
raises #UD before the data access, even with a noncanonical data
address. The former early LOCK check also affected the ALU forms
with a register or accumulator destination, BSF, BSR, LZCNT and
POPCNT. Their handlers now check LOCK after the addressing bytes
and immediate. The new checks depend on instruction encoding.
Group 3 still allows locked memory NOT and NEG.

The [instruction fetcher](../model/operands.sail) checked CS.limit
only in VM86. It now checks the entire byte range of each fetch
in every mode except 64-bit code. This also covers valid encodings
such as an A9 immediate that straddles the end of the segment.

## Evidence and limits

- A real-mode KVM probe passed 23 cases per host, including
  missing instruction bytes beyond CS.limit, invalid data
  addresses, SALC with both CF values, TEST parity and sign,
  and TZCNT with zero, odd and high-bit inputs.
- With the pre-fix model `f9a0035`, 204 of 1,786 selected
  compatibility and 64-bit comparisons failed on Zen 4 and 248
  on Emerald Rapids. The [fetch tests](../kvm/kvm-tests-exception.cpp)
  account for all mismatches. Invalid LOCK accounted for 200 per
  host and UD0/UD1 for 4 and 48 respectively. The remaining cases
  include [all TEST forms](../kvm/kvm-tests-baseline.cpp) and the
  [scan and count tests](../kvm/kvm-tests-encoding.cpp).
- The [16-bit and VM86 tests](../kvm/test-vm86.cpp) against the
  same model failed 22 of 170 cases on Zen 4 and 58 on Emerald
  Rapids, again at instruction fetch boundaries. The tests compare
  both initial fills, fault frames, CR2, registers and memory.
- The generated `0a867ac9` model passed all 1,786 compatibility
  and 64-bit cases per host. Four protected 16-bit cases on Zen 4
  and 16 on Emerald Rapids still raised #UD instead of #GP(0).
  Adding complete and truncated TEST encodings raised these
  counts to 6 and 18 out of 186. All involved the CS limit.
  With the fetch fix in `7a429ad2`, both hosts passed all 186
  protected 16-bit and VM86 cases and all 1,786 compatibility and
  64-bit cases.
- Both hosts support BMI1. The [system tests](../system-emu/tests/test-basic.cpp)
  toggle the feature in Sail, check CPUID and execute F3 0F BC at
  all three operand sizes. These checks passed on both machines.

The probes characterize two CPUs. In particular, other UD0 and
UD1 decoders may fetch different byte counts. CPL3 alignment
checking (#AC) remains outside this model.
