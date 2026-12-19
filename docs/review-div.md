# CWD through DIV

| SDM Vol. 2A | Rows | APM Vol. 3 | Operands |
| --- | --- | --- | --- |
| 3-257 CWD/CDQ/CQO | 1–3 | 147 | 99h, AX/EAX/RAX to DX/EDX/RDX |
| 3-258 DAA | 1 | 176 | 27h, AL, AF and CF |
| 3-260 DAS | 1 | 177 | 2Fh, AL, AF and CF |
| 3-262 DEC | 1–4 | 178–179 | FE /1 byte, FF /1 word, dword or qword |
| 3-262 DEC | 5–6 | 178–179 | 48h–4Fh word or dword register |
| 3-264 DIV | 1–4 | 180–181 | F6 /6 byte, F7 /6 word, dword or qword |

## Decode and results

[Dispatch](../model/insn_dispatch.sail) uses
[`opsize`](../model/operands.sail) for 99h, FFh, F7h and short DEC.
CS.D selects the 16- or 32-bit default outside 64-bit mode. In
64-bit mode the default is 32, and 48h–4Fh are REX prefixes.
66h toggles 16 and 32. REX.W takes precedence and selects 64.
For 99h the sign bit of the selected accumulator fills the high
half of the pair. All accumulator bits and flags are preserved.
[Register writes](../model/regs.sail) preserve bits above a word
write. A dword write clears bits 63–32 in 64-bit mode. Those bits
are undefined in compatibility mode.

DAA and DAS use the original AL and flags for both adjustments.
A low nibble above 9 or AF requests 06h and sets AF, otherwise AF
clears. AL above 99h or CF requests 60h. DAA adds the corrections
and sets CF to the high adjustment condition. DAS subtracts them
and also sets CF if subtracting 06h borrowed out of the whole byte.
With AF set and CF clear, AL = 05h gives FFh with CF set, while
15h gives 0Fh with CF clear. This distinguishes the SDM operation
from a low-nibble reading of “borrow for either nibble” on APM
p. 177. Both operations write only AL, derive SF, ZF and even parity
from its final value, and leave OF undefined. See the
[SDM examples](intel-sdm-issues.md#sdm-55).

For both DEC and DIV the [ModR/M decoder](../model/insn_modrm.sail)
keeps the opcode extension at three bits.
[REX.B](intel-sdm-issues.md#sdm-56) extends the register operand.
Any REX switches byte encodings 4–7 from AH–BH to SPL–DIL.
[`exec_dec`](../model/insn_groups.sail) subtracts one modulo the
operand width. [Flag updates](../model/rflags.sail) preserve CF,
set OF at the most negative input and AF for a zero low nibble,
and compute SF, ZF and low-byte parity from the result.

DIV reads the unsigned divisor before changing any registers.
[`exec_div`](../model/insn_groups.sail) computes both results from
the [original dividend](intel-sdm-issues.md#sdm-57). Byte division
maps AX to quotient AL and remainder AH. Wider divisions use
DX:AX, EDX:EAX or RDX:RAX with the quotient in the low register
and remainder in the high one. A zero divisor or an oversized
quotient raises #DE before writeback. For a nonzero divisor d
and width n, the first overflowing dividend is d × 2ⁿ. The
preceding value yields quotient 2ⁿ − 1 and remainder d − 1.
All six arithmetic flags are undefined on success.

## Exceptions and evidence

64-bit mode rejects DAA and DAS. LOCK is valid only for a memory
DEC among these instructions. Both violations raise #UD before any
data access. A memory DEC uses `read_rmw` with write permission
before updating flags. DIV uses a normal read before checking for
#DE. The [memory helpers](../model/mem.sail) check segment limits
or canonical addresses (#SS for SS, #GP otherwise) before paging.
The shared access checks in `ee0ab8b` also reject protected-mode
access through a null data segment and DEC on a read-only segment.

Focused KVM comparisons used model `2d77217` on the Threadripper
7980X and Xeon Platinum 8562Y+. Each host passed all cases below.
The runs predate the shared segment access update.

* [Division and decrement](../kvm/kvm-tests-alu.cpp) ran 416 cases
  with both register fills. The 294 successes cover all 13 forms
  of CWD/CDQ/CQO, DEC and DIV, with register and memory operands
  in each applicable 32-bit compatibility and 64-bit mode. They
  include division of 10 by 3, the maximum quotient, aliased inputs,
  DEC wraparound and signed overflow, and LOCK on memory. The
  56 #DE, 38 #UD and 28 #PF cases retain flag comparisons and
  distinguish write faults on DEC from read faults on DIV.
* [BCD](../kvm/kvm-tests-compat.cpp) ran 7,264 cases across six
  instructions, including all AL × AF × CF inputs for both DAA
  and DAS, combined 66h and 67h prefixes, and #UD for 64-bit
  mode or LOCK. A separate native 32-bit check varied all of AX,
  AF and CF for both opcodes. EAX and the five defined arithmetic
  flags matched the formulas above in all 524,288 cases.
* A separate [16-bit monitor](../kvm/test-vm86.cpp) run compared
  152 cases in protected and virtual-8086 modes, including 66h,
  short DEC, byte through dword DEC and DIV with register and
  SS:[0100h] operands, #UD and #DE. A hardware-only KVM probe ran
  12 real-mode DIV cases with zero-valued data segments as described
  in [the exception table issue](intel-sdm-issues.md#sdm-57).

The [DAS property](../proofs/prop_bcd.sail) still tested a low-nibble
borrow on both sides after the model fix in `0b65d64`. Correcting
the reference alone let Z3 find AL = 70h, AF = 1, CF = 0 as a
counterexample. Using the model's nine-bit subtraction restored
equivalence. Sail SMT generation and Z3 gave `unsat` for all four
BCD properties and [three sign extensions](../proofs/prop_cwd.sail).
For DAA/DAS this proves equivalence for AL, CF and AF only. These
properties do not cover instruction dispatch, memory or exceptions.

CPL3 alignment checking remains a model-wide gap. These runs did
not test interprocessor atomicity, every segment and page permission
combination, or general real-mode Sail execution.
