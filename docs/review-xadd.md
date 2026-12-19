# Exchange, table lookup and exclusive OR

These six headings cover 43 [indexed forms](instruction-forms.tsv).
References use Intel SDM revision 093, Vol. 2D and AMD APM 4.11.

## XADD

SDM pp. 6-27–28, APM Vol. 3 pp. 368–369. The four forms use 0F C0
for bytes and 0F C1 for words, dwords and qwords. In
[exec_xadd](../model/insn_baseline.sail) both old values are read
before either write. The source receives the old destination first,
so that the sum wins for identical registers. AL and AH can also
share the same backing register. OF, SF, ZF, AF, CF and PF follow ADD.

The memory path checks write access over the entire operand and
stores the sum before updating the register or flags. Tests include
a page split and a locked word operation whose source is also part
of the effective address. LOCK with a register destination gives #UD.

## XCHG

SDM pp. 6-32–33, APM Vol. 3 pp. 370–371. Swapping the two operand
spellings leaves seven encodings. The [decoder](../model/insn_dispatch.sail)
exchanges the accumulator with the opcode register for 90+rd, or
uses both ModR/M fields for 86 and 87. Flags are preserved. Plain
90 leaves the high half of RAX intact. The dword write in `87 C0`
clears it even when both operands name EAX. REX.B selects register
8 with opcode 90. For the host difference with F3, see the
[PAUSE review](review-palign.md#pause).

A memory operand requires write access and invokes locking with or
without F0. The sequential tests check prefix legality, both results
and faults. They do not measure atomicity across processors or bus
signals. See [SDM-114](intel-sdm-issues.md#sdm-114) and
[SDM-730](intel-sdm-issues.md#sdm-730).

## XLAT and XLATB

SDM pp. 6-38–39, APM Vol. 3 p. 372. Both spellings encode D7.
The [handler](../model/insn_dispatch.sail) adds zero-extended AL to
BX, EBX or RBX, wraps at the address size, then uses DS or the
segment override. Only AL changes. LOCK gives #UD. With SS and
a 16-bit address, FF81H plus FFH wraps to 80H. With a 32-bit
address the sum exceeds the same segment limit and gives #SS.
The 64-bit cases distinguish address size from REX.W. See
[SDM-731](intel-sdm-issues.md#sdm-731).

## XOR

SDM pp. 6-40–41, APM Vol. 3 pp. 373–375. The 19 forms cover the
accumulator (34/35), immediate group (80/81/83, /6) and both
ModR/M directions (30/31 and 32/33). The decoder sign-extends
imm8 for 83 and imm32 for 64-bit destinations. [ALU_XOR](../model/insn_alu.sail)
uses the operand width for the result, including zero extension on
a dword register write. LOCK requires a memory destination. Even a
zero immediate requires write access.

[update_flags_logic](../model/rflags.sail) clears CF and OF, derives
SF, ZF and PF from the result and leaves AF `undefined`. The new
successful comparisons exclude only AF. A write fault or invalid
LOCK must preserve the original flags.

## XORPD and XORPS

SDM pp. 6-42–47, APM Vol. 4 pp. 1764–1769. Each heading has one
legacy, two VEX and three EVEX forms. Opcode 0F 57 uses 66 for PD
and no mandatory prefix for PS. The [AMD XORPS table](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf#page=3836)
prints the same 66 prefix as XORPD on p. 1765. The SDM and AMD's
VEX/EVEX pp fields distinguish them. Legacy results alone cannot
resolve this discrepancy because both operations XOR all 128 bits.

The [legacy path](../model/insn_sse_fp.sail) preserves bits above
127. The [VEX forms](../model/insn_vex_dispatch.sail) ignore W and
[write](../model/insn_vex_fp.sail) 128 or 256 bits, clearing the
rest. The [EVEX table](../model/insn_evex_forms.sail) selects
AVX512DQ and requires AVX512VL below 512 bits. W1 pairs with 66
for PD, W0 with pp=00 for PS. [PB_Xor](../model/insn_evex_fp.sail)
uses the [masked source and write helpers](../model/insn_evex.sail)
with 64-bit or 32-bit elements respectively. A broadcast reads a
single element when any in-range mask bit is set. Inactive elements
merge or zero, and bits above VL clear. There are no FP exceptions
or changes to RFLAGS or MXCSR, even with signaling NaNs and denormals
and all SIMD exception masks clear. See
[SDM-732](intel-sdm-issues.md#sdm-732) and
[SDM-733](intel-sdm-issues.md#sdm-733).

## Evidence

The focused KVM runs used the AMD Ryzen Threadripper 7980X and
Intel Xeon Platinum 8562Y+ with both register fills. All comparisons
passed. The results below include the tests added here.

* The selected 32-bit and 64-bit categories passed 12,226 comparisons
  on AMD and 12,190 on Intel. Decoding the `KVM_LIST` entries with
  [the form indexer](../verify/instructions/cases.py) identified 7,742
  normal single instructions and 46 fault cases for these forms per
  host. All 43 forms had normal inputs in each applicable mode, with
  register, memory and broadcast alternatives where available. The
  category totals also include unrelated instructions.
* The new [scalar cases](../kvm/kvm-tests-baseline.cpp) contributed
  210 comparisons per host and the [packed cases](../kvm/kvm-tests-avx-fp.cpp)
  contributed 136. They reuse the existing coverage of ALU boundary
  values, unaligned SSE and VEX operands, and EVEX masks and page splits.
* The [16-bit tests](../kvm/test-vm86.cpp) added 144 comparisons per
  host, split evenly between VM86 and protected mode. These include
  segment-limit and address-size checks, the legacy SIMD encodings
  and the VM86 #UD cases for VEX and EVEX. This is a sample of the
  scalar widths in 16-bit code. See the [run log](review-runs.md)
  for integration results.
