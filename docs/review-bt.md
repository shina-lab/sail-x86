# BT, BTC, BTR and BTS

Checked Intel SDM 093 Vol. 2A pp. 3-112–119, Table 3-2 and Figure 3-2
against AMD APM 4.11 Vol. 3 pp. 126–133 (combined PDF pp. 1453–1460)
and §1.2.5. For each heading, rows 1–3 use a register index and rows
4–6 use imm8, in order of increasing operand size (16, 32, 64).
All 24 forms take either a register or a memory bit base.

| Instruction | Register index | Immediate index | Action after copying the old bit to CF |
| --- | --- | --- | --- |
| BT | 0F A3 /r | 0F BA /4 ib | Leave the base unchanged |
| BTC | 0F BB /r | 0F BA /7 ib | Complement the bit |
| BTR | 0F B3 /r | 0F BA /6 ib | Clear the bit |
| BTS | 0F AB /r | 0F BA /5 ib | Set the bit |

## Index and result

The [handlers](../model/insn_baseline.sail) use
[opsize](../model/operands.sail) for the base and any register index.
CS.D and 66h select between 16 and 32 bits outside 64-bit mode. In 64-bit mode,
32 is the default and REX.W selects 64. REX.B extends the bit base,
REX.R the register index. The Group 8 extension uses the raw reg field.
A 16-bit register write preserves higher bits. A 32-bit write clears
the upper half in 64-bit mode, even for a bit already set by BTS or
already clear for BTR. BT makes no such write.

* A register base or an immediate index takes the bit number modulo
  the operand width. With a word operand, F8h selects bit 8. See
  [SDM-39](intel-sdm-issues.md#sdm-39).
* With a memory base and register index, let `w` be the operand width
  and `i` the signed index. The accessed unit starts at
  `base + floor(i / w) * (w / 8)`. The bit within it is `i mod w`.
  The quotient in `bt_adjust` initially rounds toward zero. A negative
  remainder contributes −1 to the quotient and adds `w` to the
  remainder. Thus bit −1 is in the preceding unit. This follows the
  signed ranges in both manuals and the rounding rule in the SDM.
  APM p. 126 prints an ambiguous `DIV NumBitsi*8` expression.
* The SDM preserves ZF. All four APM flag tables mark it undefined.
  Both CPUs preserved ZF in these tests. Sail preserves it and the
  tests compare it on both hosts. OF, SF, AF and PF are undefined on
  success in both manuals. Faults compare all the original flags.

## Addressing and exceptions

[ModR/M decoding](../model/insn_modrm.sail) truncated the base correctly,
but `bt_adjust` then added the signed displacement at 64 bits and used
the untruncated sum. For `67 0F A3 0F` with EDI = FFFFFFFCh and ECX = 32,
both hosts reported #PF with CR2 = 0. Sail reported CR2 = 100000000h.
In compatibility mode, the wrong offset could exceed the segment limit
or land on a mapped page. The fix wraps the adjusted offset at the
effective address size after any EIP-relative fixup, before segment
checks or base addition (APM Vol. 1 §2.2.3.1). All four register-index
handlers use the same helper. Immediate indices never move the base.

[LOCK decoding](../model/insn_dispatch.sail) and `check_lock_rm` permit
LOCK only for memory BTC, BTR and BTS. LOCK BT and reserved Group 8
extensions /0–3 give #UD before any data access. BT uses a read.
[Read-modify-write](../model/operands.sail) checks write permission
on the initial read, before updating CF. A read-only DS with an
unmapped operand therefore gives #GP(0) for the modifying instructions
and #PF for BT. A noncanonical adjusted address gives #SS(0) with
an RBP base and #GP(0) with an RDI base.

## Evidence and limits

* On a Ryzen Threadripper 7980X and a Xeon Platinum 8562Y+, the
  [BT addressing](../kvm/kvm-tests-encoding.cpp) inputs against
  `2d77217` exposed 126 mismatches per host in 816 cases. Address
  wrapping accounted for 120, including eight EIP-relative cases.
  The other six required the shared segment permission fix. Normal
  single-instruction inputs decoded with iced-x86 1.21.0 cover all
  80 combinations of indexed form, applicable 32-bit compatibility
  or 64-bit mode and register or memory base for each initial fill.
  The cases include page crossings with bit zero still mapped.
* The [16-bit runner](../kvm/test-vm86.cpp) checks register and SS
  memory bases for every word and dword form in protected mode and
  VM86. It saves CF and ZF with SETC and SETZ before the memory test.
  With BP = 0 and index −1, both CPUs reached INT3 and the old model
  raised #SS in all 32 such runs among the 64 added cases.
* An independent native 64-bit check on both hosts tried all 256
  immediates at each operand width, with both base kinds, both initial
  ZF values and two complementary data patterns. All 24,576 cases per
  host matched the modulo rule, result, CF and ZF. This checks the
  hardware interpretation. There is no formal proof of the Sail paths.

Real mode was checked by inspection of the shared decode and access
paths. The tests do not cover every address expression or reserved
prefix combination. CPL3 alignment checks and multiprocessor LOCK
atomicity remain outside the model.
