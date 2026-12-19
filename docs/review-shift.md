# Scalar single and double shifts

This pass extends the [register and flag checks](shift-verification.md)
to the remaining modes and memory faults and adds BMI2 shifts. The
four SDM 093 headings cover 54 indexed forms. Twelve more forms are
in the Group 2 supplement. Page references below use Intel Vol. 2B
and AMD APM Vol. 3 revision 3.39.

| SDM | APM | Operation and encoding | Forms |
| --- | --- | --- | ---: |
| 4-603 | 325–326, 328–329, 339, 344–345 | SAL/SHL /4, SHR /5, SAR /7 on C0/C1 and D0–D3 | 36 |
| 4-609 | 330–331, 342–343, 348–349 | SARX, SHLX, SHRX on VEX.0F38 F7 | 6 |
| 4-640 | 340–341 | SHLD on 0F A4/A5 | 6 |
| 4-643 | 346–347 | SHRD on 0F AC/AD | 6 |
| Group 2 | No separate entry | Undocumented /6 alias of /4 | 12 |

## Legacy encodings

[Dispatch](../model/insn_dispatch.sail) takes the count from imm8
for C0/C1, uses one for D0/D1 and reads CL for D2/D3. The even
opcodes shift bytes and the odd ones use the operand size. The
three-bit reg field is an opcode extension. The r/m field selects
the destination, including [REX.B](intel-sdm-issues.md#sdm-08) and
the REX change from high byte registers to low ones.
[Group 2](../model/insn_groups.sail) calls the same left shift for
/4 and /6. The index uses SHL for /4 and SAL for /6 to distinguish
the encodings. Both manuals use /4 for both documented names.

[SHLD and SHRD](../model/insn_baseline.sail) use reg for the source,
r/m for the read-write destination and imm8 or CL for the count.
Both inputs are read before writeback. A left shift keeps the top
half of the shifted concatenation of destination and source. A right
shift reverses the pair and keeps the bottom half.
See the [operand table correction](intel-sdm-issues.md#sdm-298).

All counts use five bits, or six for a 64-bit operand. A masked
count of zero preserves all flags and still writes the operand.
Dword writes zero the high half in 64-bit mode. All six arithmetic
flags are checked where defined, including CF at a full word for
SHLD and SHRD. For word counts 17–31, the double shifts leave
the result and arithmetic flags undefined. The previous native
test recorded differing results across vendors. The KVM cases
continue to omit these undefined results. For SHL and SHR at or
above the width, APM pp. 325 and 344 still describe a last bit
shifted out. Sail follows the SDM and leaves CF undefined. SAR
retains its sign bit in CF at those counts.

The [memory reader](../model/operands.sail) checks write permission
before a shift can set flags. Both CPUs required this even for
zero effective counts. The tests check #GP on a read-only code
segment, #SS over the stack limit and #PF when the last byte is on
an unmapped page. The #PF comparison includes the write bit and
the fault address. Faults retain all flag comparisons.

## Three-operand shifts

[The VEX decoder](../model/insn_vex_dispatch.sail) selects a general
purpose instruction with exception class 13. Only L = 0 is valid.
In [the F7 handler](../model/insn_vex_arith.sail) F3 selects SARX,
66 selects SHLX and F2 selects SHRX. All require BMI2. The unprefixed
form selects [BEXTR](review-bmi.md). W1 selects a qword only in
64-bit mode. With CS.L clear the [width](../model/insn_vex.sail)
is 32 bits even for a 16-bit code segment.

ModR/M.r/m supplies the data and inverted vvvv selects the count.
The handler takes the low five or six bits even when the data
is small, as in [SDM-297](intel-sdm-issues.md#sdm-297). SARX fills
with the sign, SHLX and SHRX with zero. Only ModR/M.reg is written.
No flags change. The memory operand is read even for count zero.
Both hosts accepted aliased destinations with CR4.OSXSAVE clear
and rejected L1 before accessing an unmapped operand. VM86 rejected
the VEX forms even for an operand beyond the SS limit.

## Results

The AMD Ryzen Threadripper 7980X and Intel Xeon Platinum 8562Y+
each passed the following 27,704 comparisons, including both fills.
The focused builds linked the generated models from `6a8f104`.
The first two rows repeat the earlier counts. The remaining rows
are 3,968 new cases per host.

| [KVM category](../kvm/kvm-tests-alu.cpp) or [16-bit entry](../kvm/test-vm86.cpp) | Completed | #UD | #SS | #GP | #PF |
| --- | ---: | ---: | ---: | ---: | ---: |
| Shift counts | 17,496 | 0 | 0 | 0 | 0 |
| Double shift counts | 6,240 | 0 | 0 | 0 | 0 |
| Shift modes | 1,048 | 0 | 0 | 0 | 360 |
| BMI boundaries, SARX/SHLX/SHRX only | 2,052 | 24 | 0 | 0 | 24 |
| Protected 16-bit | 200 | 0 | 24 | 12 | 0 |
| VM86 | 176 | 36 | 12 | 0 | 0 |

Decoding the two case listings and the 16-bit programs with
iced-x86 1.21.0 found both register and memory executions of all
54 forms in 64-bit mode, all 38 applicable forms in protected
16-bit and compatibility mode and all 35 legacy forms in VM86.
The /6 supplement adds 12 forms in 64-bit mode and nine per other
mode, again with both kinds of destination. The existing
[LOCK tests](../kvm/kvm-tests-exception.cpp) passed in the
Exception #UD runs on both CPUs.

A temporary KVM probe checked another 132 BMI2 fault cases per
CPU. All matched. In both compatibility and 64-bit mode, preceding
VEX with LOCK, F2, F3 or 66 raised #UD before an unmapped memory
read. The same held for a REX.W prefix in 64-bit mode. Noncanonical
RDI and RBP addresses raised #GP and #SS respectively. Each opcode
ran with both W values and both fills.

A separate native test repeated each 16-bit pattern in every word
of a dword or qword. It used each possible count byte with all
higher count bits set. The reference used unsigned C++ shifts at
the masked count and complemented a logical shift of the inverted
input for negative SARX. RFLAGS were sampled after CMP and after
each shift. Both CPUs passed 50,331,648 data and flag comparisons
per width. This checks the hardware interpretation independently
of Sail. The [earlier proof](../proofs/prop_shift.sail) covers
legacy register semantics. It does not cover BMI2, decoding, memory
or exception delivery. Real mode and BMI2-disabled profiles were
reviewed in source only. CPL3 alignment checking remains outside
the model.

## Faulting and completing variants

At `f9a0035`, the AMD run reported 20 AF mismatches for D1 /4–7 with
a count of one. Twelve memory operands became registers and eight
accesses became narrower with 66h or a change to REX.W. All twenty
completed, even though the original memory access crossed the page
boundary. Every defined flag agreed. The original test required all
flags to survive #PF and incorrectly carried that requirement over
to successful execution. The harness now selects the comparison
after checking whether both executions completed or both faulted.
A fault still requires every flag to match.

A native check varied CL from 0 to 255, both initial values of AF and
nine data patterns for SHL, SHR, SAR, SHLD and SHRD at all legal
widths. With a nonzero masked count, AF was set on the 7980X and
clear on the 8562Y+. Both preserved it for a masked count of zero.
Neither observed value for a nonzero count is an architectural
guarantee. The [Sail shifts](../model/insn_groups.sail) still use
`undefined` and the existing count-dependent flag rules apply.
