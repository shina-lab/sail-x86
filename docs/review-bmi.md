# BMI bit selection and extraction

Both rows of each heading use a three-byte VEX prefix, map 0F 38,
L = 0 and pp = 00. Row 1 uses W0 for a 32-bit operand. Row 2 uses W1
for 64 bits in 64-bit mode. In protected and compatibility modes W1
has the same effect as W0, even with a 16-bit code segment.

| SDM Vol. 2A | APM Vol. 3 | Opcode | Operation on the r/m operand x | Carry |
| --- | --- | --- | --- | --- |
| 3-77 BEXTR | 97–98 | F7 /r | Extract up to LEN bits starting at START, zero-fill above the field | 0 |
| 3-87 BLSI | 113–114 | F3 /3 | Isolate the lowest set bit with `-x & x` | x ≠ 0 |
| 3-88 BLSMSK | 117–118 | F3 /2 | Form `(x - 1) XOR x` including the lowest set bit | x = 0 |
| 3-89 BLSR | 119–120 | F3 /1 | Clear the lowest set bit with `(x - 1) & x` | x = 0 |
| 3-120 BZHI | 134–135 | F5 /r | Clear bit positions at or above INDEX | INDEX ≥ operand width |

## Model and specification

[Prefix decoding](../model/insn_vex.sail) inverts vvvv. For the three
F3 forms this selects the destination, while
[`fetch_modrm_raw`](../model/insn_modrm.sail) uses the three unextended
reg bits for the opcode extension. For F5 and F7, vvvv selects the
control register and ModR/M.reg selects the destination. The other
prefixes on F7 select BMI2 shifts. F2 and F3 on F5 select PDEP and PEXT.
[The handlers](../model/insn_vex_arith.sail) read the operands before
[writing the GPR](../model/regs.sail), including when the destination
aliases a source. A dword write clears the upper half in 64-bit mode.
In compatibility mode those bits are undefined.

BEXTR uses START = control[7:0] and LEN = control[15:8].
[`min_u`](../model/branchless.sail) bounds both values independently
at the width. The logical right shift inserts zeros beyond the input
and the two shifts by width − bounded LEN keep the low field. A zero
length or a start at or beyond the width gives zero, as specified by
the APM. BZHI applies the same low-bit mask to the original input
using INDEX = control[7:0]. The comparison for CF uses the original
index. The saturation wording on APM p. 134 shares the
[SDM ambiguity](intel-sdm-issues.md#sdm-27).

All five clear OF and report a zero result in ZF. BLSMSK always sets
at least one bit, including for zero input, so ZF is always zero.
BLSI clears CF on zero input as in [Operation](intel-sdm-issues.md#sdm-26).
SF reports the result sign except on BEXTR where it is undefined.
AF and PF are undefined on success. Other flags are preserved.

[VEX dispatch](../model/insn_vex_dispatch.sail) and the arithmetic
handlers enforce BMI1 for F3 and unprefixed F7, BMI2 for F5.
SDM Tables 2-28 and 2-29 require #UD in real and virtual-8086 modes,
for L1, or after LOCK, 66h, F2h, F3h or a REX prefix. These GPR
instructions require no AVX state. See the
[BEXTR W1 exception discrepancy](intel-sdm-issues.md#sdm-25).
Reserved F3 extensions raise #UD before the data read. A valid memory
source goes through the usual segment and paging checks even for
zero LEN or INDEX.

APM pp. 99–100 describe a different BEXTR with immediate control.
It uses XOP map 0Ah opcode 10h and CPUID.80000001h:ECX[21] (TBM).
The [8F decoder](../model/insn_dispatch.sail) only implements POP /0
and rejects that encoding. The two XOP rows remain under TBM in the
supplement. Neither host provides TBM.

## Evidence and limits

The [BMI boundaries tests](../kvm/kvm-tests-alu.cpp) passed 1,624
cases per host on the Threadripper 7980X and Xeon Platinum 8562Y+,
using the model from `2d77217`. Both fills ran. The 908 long-mode and
716 compatibility cases include all ten indexed forms with register
and memory inputs wherever encodable, W1 in compatibility mode, every
single set bit for the three F3 operations, aliased operands with
OSXSAVE clear, and unaligned reads. The 120 fault cases include
page crossings, L1 and reserved F3 extensions. Fault cases retain
all flag comparisons.

A separate native check on each host used zero, all ones,
8123456789ABCDF0h and each single-bit input, truncated to the
operand width. For each input it tested all 65,536 BEXTR control
pairs, all 256 BZHI indices and the three F3 operations against
integer formulas. All 2,302,825 dword and 4,408,265 qword results
and defined arithmetic flags matched. This checks the hardware
interpretation. It supplies no formal proof of the Sail decoder.

Two additional KVM runs against the same model used separate probes.
Each host passed 80 cases using the [16-bit monitor](../kvm/test-vm86.cpp).
Each instruction ran with W0 and W1 and either EDX or SS:[0100h].
Protected mode used a 32-bit operand and virtual-8086 mode took #UD.
Another 236 cases per host checked forbidden legacy prefixes, #GP and
#SS for noncanonical addresses via RDI and RBP, and #UD for the
unavailable XOP BEXTR with a register or unmapped memory operand.
The probes cover selected fault paths. CPL3 alignment checking is a
model-wide gap. No execution with TBM enabled is claimed.
