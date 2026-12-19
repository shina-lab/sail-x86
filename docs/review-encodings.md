# KVM inputs that need decoding context

## Vendor encodings

At `921ed118`, 397 raw keys have a successful AMD input and an Intel
fault input. These include 201 keys in 32-bit mode and 196 in 64-bit
mode. Of those, 174 also have variants allowing either outcome. The
[form index](../verify/instructions/README.md) keeps all of these
apart from the corresponding canonical forms. The counts refer to
distinct encodings and modes. They exclude duplicate register fills.

| Keys | Field or prefix | Path checked in Sail |
| ---: | --- | --- |
| 360 | EVEX.b on register sources | [EVEX form checks](../model/insn_evex_forms.sail) |
| 10 | 66, F2 or F3 on CLAC or STAC | [Group 7](../model/insn_baseline.sail) |
| 8 | VEX.R or high vvvv on opmask operands | [VEX dispatch](../model/insn_vex_dispatch.sail) |
| 2 | W0 on immediate VPERMQ and VPERMPD | [VEX dispatch](../model/insn_vex_dispatch.sail) |
| 5 | V' in 32-bit VPXORD, VMOVDQA32 and VPGATHERDD | [EVEX prefix](../model/insn_evex_dispatch.sail) |
| 6 | V' or z on VUCOMISS and VUCOMISD | [Scalar compare](review-u.md) |
| 6 | V' on VGETEXPPS and VGETEXPPD | [Exponent extraction](review-getexp.md) |

SDM Vol. 2A §2.7 and APM Vol. 4 §3.2.4 describe reserved EVEX
fields. APM's #UD rule for b on a register source without embedded
rounding or SAE differs from Zen 4. Sail follows the observed AMD
behavior only when the memory counterpart admits broadcast. Those
60 mnemonics each have three lengths in both modes here. The
[index test](../verify/instructions/test_index.py) verifies ModR/M,
the b bit and decoding with that bit cleared. The AMD handling
leaves the vector length intact. The high VSIB index bit in a
32-bit address also follows the observed AMD V' rule.

The [opmask](review-mask.md) and [permutation](review-vperm.md)
exceptions concern the indicated fields of those forms. Other
operand constraints remain in force. F2 and F3 on 0F 01 CA in
64-bit mode already have [FRED keys](review-enter.md#erets-and-eretu),
leaving ten [CLAC](review-clear.md) and [STAC](review-st.md) prefix
keys here. These observations cover the two tested processors.
A reserved input accepted by one of them establishes no guarantee
for another implementation.

## Mode switches

The [compatibility tests](../kvm/kvm-tests-compat.cpp) load RSP with
11000h, then execute IRETQ at offset 10. The five eight-byte frame
entries select the next byte at offset 12, CS 48h, RFLAGS 2, the
guest stack top and SS 10h. The return pops RSP and SS even at the
same privilege level. The [IRET path](../model/insn_dispatch.sail)
sets the mode from CS.L before decoding the next instruction
(SDM Vol. 2A p. 3-490 and [return checks](review-control.md)).

In compatibility mode the last byte 40h increments EAX from 41h
to 42h, and 48h decrements it to 40h (SDM pp. 3-457 and 3-262).
A decoder fixed to 64 bits sees an incomplete REX prefix in both
cases. The index uses the two whole byte strings as raw keys. The
index regression decodes the two parts separately in each vendor
profile. Both KVM suites passed the two inputs under both register
fills at `921ed118`. These four comparisons per host cover this
transition only. The broader IRET review remains partial.
