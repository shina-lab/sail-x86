# Scalar rotates and RORX

This review covers all 50 rows in the [form index](instruction-forms.tsv).
The [existing proof and long-mode tests](rotate-verification.md) cover
the arithmetic of the four Group 2 operations, including full turns,
one-bit overflow, zero counts and zero extension on dword writeback.
The new checks extend that evidence to other modes and faults and
check RORX separately.

| SDM Vol. 2B | Rows | APM Vol. 3 | Operation | Encoding |
| --- | ---: | --- | --- | --- |
| [4-533](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=541) | 1–12 | [302–303](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=1629) | RCL | /2 |
| 4-533 | 13–24 | 304–305 | RCR | /3 |
| 4-533 | 25–36 | 318–319 | ROL | /0 |
| 4-533 | 37–48 | 320–321 | ROR | /1 |
| [4-582](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf#page=590) | 1–2 | [322–323](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=1649) | RORX | VEX.LZ.F2.0F3A.W0/W1 F0 /r ib |

## Group 2

[Dispatch](../model/insn_dispatch.sail) uses the raw ModR/M.reg field
as the opcode extension. D0, D2 and C0 take a byte destination and
supply one, CL and imm8 respectively. D1, D3 and C1 use the same
counts with 16- and 32-bit operand sizes, or 64 bits with REX.W.
The old CL is read before writeback. REX.B extends the r/m register.

[Execution](../model/insn_groups.sail) masks to five count bits or
six for qwords. ROL and ROR wrap within the operand. RCL and RCR
include the old CF in the rotated value. The masked count controls
flag selection before any further reduction modulo the ring size.
Only OF for a masked count above one is undefined. The earlier
[SDM findings](intel-sdm-issues.md#sdm-05) cover the flag ambiguity,
right rotate loops, REX and opcode descriptions. The [operand table](intel-sdm-issues.md#sdm-253)
and [carry description](intel-sdm-issues.md#sdm-254) also need clarification.

[Operand access](../model/operands.sail) uses a read with write intent
and always writes back. With a masked count of zero, unmapped memory
still caused a write #PF. Noncanonical DS and SS addresses gave #GP
and #SS respectively. A null or read-only DS gave #GP in compatibility
mode and allowed access in 64-bit mode. The 16-bit tests also check
the [code segment write restriction](intel-sdm-issues.md#sdm-255)
and an operand crossing the SS limit. LOCK caused #UD before a
segment or page fault.

## RORX

The [VEX decoder](../model/insn_vex_dispatch.sail) checks L=0,
encoded vvvv=1111b and the F2 prefix. It rejects real and virtual-8086
modes. The [handler](../model/insn_vex_imm.sail) checks BMI2 and
reads the immediate before resolving a RIP-relative source.
The destination is ModR/M.reg and the read-only source is ModR/M.r/m.
W1 selects a qword only in 64-bit mode. Both W values read four
bytes in 16-bit protected and 32-bit compatibility modes. The low
five or six bits of the immediate select a right rotation. No flags
change, even at a count of one.

The tests sweep all immediate bytes with distinct registers and
exercise aliasing with OSXSAVE clear and XCR0=3. Memory cases check
unaligned reads, a zero count across a page boundary, read-only DS,
noncanonical addresses and the exact operand size at a segment limit.
Invalid L, a reserved vvvv value and LOCK gave #UD before the operand
#PF. In a separate model run, toggling BMI2 changed CPUID.7.0:EBX[8]
and changed both W encodings on an unmapped source from #UD to #PF.

## Results and limits

Source review used `07281f9`. Focused runners used the A6b generated
model at `210dbf3`. The rotate handlers, dispatch cases and operand
access paths were unchanged between these revisions. Counts are per
host on AMD Ryzen Threadripper 7980X and Intel Xeon Platinum 8562Y+.
All comparisons passed.

| Runner | Comparisons | Cases |
| --- | ---: | --- |
| [Rotate addressing](../kvm/kvm-tests-alu.cpp) | 3,240 | 32-bit compatibility and 64-bit modes, both initial fills |
| [16-bit runner](../kvm/test-vm86.cpp) | 544 | Protected and virtual-8086 modes, both fills |
| Separate real-mode probe | 78 | All 36 Group 2 forms with register and memory destinations, four LOCK faults and two RORX faults |

The real-mode probe used a 16-bit code segment at base zero,
EAX=ECX=5432AB01h, flags=2 and [0A00h]=81FF78AAh. The immediate
was 33. It compared IP at HLT, registers, flags and guest RAM.
The earlier 640 proof paths apply only to Group 2 on the decoded
64-bit-mode accumulator path. These samples do not exhaust address
forms or combinations of faults. Alignment checking (#AC) remains
outside the model.
