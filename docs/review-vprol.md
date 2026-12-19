# Packed bit selection, population count, rotates and double shifts

Intel SDM 093 Vol. 2C pp. 5-604–617 and 5-622–633 correspond
to [75 indexed forms](instruction-forms.tsv). The APM references
below use revision 4.11 Vol. 4. All forms use EVEX.66 and
128-, 256- or 512-bit vectors.

| SDM | Rows | APM | Operation | Map and opcode |
| --- | --- | --- | --- | --- |
| 5-604 | 1–3 | 1533–1534 | VPMULTISHIFTQB | 0F38 W1 83 |
| 5-606 | 1–12 | 1535–1542 | VPOPCNTB, W, D, Q | 0F38 54 for B/W, 55 for D/Q |
| 5-610 | 1–12 | 1549–1556 | VPROLVD, D, VQ, Q | 0F38 15 variable, 0F 72 /1 ib immediate |
| 5-614 | 1–12 | 1557–1564 | VPRORVD, D, VQ, Q | 0F38 14 variable, 0F 72 /0 ib immediate |
| 5-622 | 1–9 | 1593–1596, 1603–1604 | VPSHLDW, D, Q | 0F3A 70 or 71 ib |
| 5-625 | 1–9 | 1597–1602 | VPSHLDVW, VD, VQ | 0F38 70 or 71 |
| 5-628 | 1–9 | 1609–1612, 1619–1620 | VPSHRDW, D, Q | 0F3A 72 or 73 ib |
| 5-631 | 1–9 | 1613–1618 | VPSHRDVW, VD, VQ | 0F38 72 or 73 |

For population count and double shifts each group of three rows
increases vector length for one element type. For rotates each
group of four rows lists both operand types and both count
sources at one length. W=0 selects bytes or dwords, W=1 words
or qwords. Double shifts use the lower opcode of each pair for
words and the higher one for dwords and qwords.

## Translation

- [VPMULTISHIFTQB](../model/insn_evex_arith.sail) reads a control
  byte per result byte. Each low six-bit offset starts an eight-bit
  extraction that wraps within the same source qword. Control FFh
  and data 8000000000000001h yield 03h. The mask applies per byte.
  The upper portion of the destination clears above the vector
  length ([SDM-613](intel-sdm-issues.md#sdm-613)).
- [VPOPCNT](../model/insn_simd.sail) zero-extends the
  [population count](../model/branchless.sail) of each element
  into that element. The count of an all-ones qword is 64.
  VPOPCNT reserves EVEX.vvvv. Dword and qword forms can
  broadcast one source element
  ([SDM-614](intel-sdm-issues.md#sdm-614)).
- [Immediate rotates](../model/insn_evex_int.sail) take the data
  in r/m and encode the destination in EVEX.vvvv and V′.
  [Variable rotates](../model/insn_evex_arith.sail) take data
  in EVEX.vvvv, counts in r/m and the destination in ModR/M.reg.
  The count is reduced modulo 32 or 64 and a zero count copies
  the input. See [SDM-615](intel-sdm-issues.md#sdm-615) and
  [SDM-616](intel-sdm-issues.md#sdm-616).
- [Immediate double shifts](../model/insn_evex_imm.sail) read A
  from EVEX.vvvv and B from r/m. For variable shifts A is the
  old destination, B is EVEX.vvvv and r/m supplies counts.
  [The operations](../model/insn_simd.sail) keep the high half
  of A:B shifted left or the low half of B:A shifted right.
  A zero count therefore returns A. Counts use the low 4, 5
  or 6 bits for words, dwords or qwords respectively.
  See [SDM-618](intel-sdm-issues.md#sdm-618).

The APM descriptions on pp. 1609, 1613, 1615, 1617 and 1619 put
the first input in the high half for VPSHRDD, VPSHRDVD, VPSHRDVQ,
VPSHRDVW and VPSHRDW. The VPSHRDQ entry on p. 1611 and the SDM
operations put it in the low half. With A=123456789ABCDEF0h,
B=FEDCBA9876543210h and count zero, native XMM probes returned
A on both CPUs for all six right shifts. The variable forms used
A as the initial destination. The KVM tests also distinguish the
two orders with nonzero counts. The model agrees with both CPUs.

## Features, state and faults

The [EVEX tables](../model/insn_evex_forms.sail) require the
following CPUID.07H.0 bits. All short forms additionally require
AVX512VL (EBX[31]). See [SDM-612](intel-sdm-issues.md#sdm-612)
and [SDM-617](intel-sdm-issues.md#sdm-617).

| Family | Feature | Bit |
| --- | --- | --- |
| VPMULTISHIFTQB | AVX512_VBMI | ECX[1] |
| VPOPCNTB/W | AVX512_BITALG | ECX[12] |
| VPOPCNTD/Q | AVX512_VPOPCNTDQ | ECX[14] |
| VPROL and VPROR | AVX512F | EBX[16] |
| VPSHLD and VPSHRD, including variable forms | AVX512_VBMI2 | ECX[6] |

All forms are unprivileged. EVEX is invalid in real mode and
VM86. An unavailable extension or disabled ZMM state produces
#UD. A valid encoding with CR0.TS set produces #NM. RFLAGS and
MXCSR are unchanged. [Masked writes](../model/insn_evex.sail)
merge or zero inactive elements and clear all bits above VL.

VPMULTISHIFTQB uses E4NF. Even with no active bytes the entire
vector or the one broadcast qword must be readable. The other
forms use E4 and suppress memory faults on inactive elements.
The broadcast forms read one dword or qword and scale disp8 by
its byte size. Other disp8 forms scale by vector length in bytes.
Segment violations produce #GP or #SS and translation failures
produce #PF. Both hosts reject EVEX.b for a memory form without
broadcast support. On register forms that allow broadcasting
with memory, Zen 4 ignores EVEX.b and Emerald Rapids faults #UD.

## Evidence and limits

Both hosts passed the following tests with the generated `7a429ad2` model.

- 6,024 [32- and 64-bit comparisons](../kvm/kvm-tests-avx-shift.cpp)
  covering the [75 forms](../kvm/evex-bitops.h), both initial
  fills, counts around each width, source aliases, register 16
  destinations, sparse and empty masks, compressed displacements,
  misalignment, page crossings and invalid encodings.
- 600 [protected 16-bit and VM86 comparisons](../kvm/test-vm86.cpp)
  including register forms, full tuples ending at DS.limit and
  one-byte overruns in protected mode, and VM86 #UD.
- [System tests](../system-emu/tests/test-basic.cpp) toggling
  the model features, comparing their CPUID bits and executing
  representative encodings with each feature enabled or disabled.

Neither run exercised an AVX10.1-only profile, real mode or CPL3
alignment checking. Both review CPUs expose all five extensions.
