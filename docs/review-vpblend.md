# Integer intersections, blends and broadcasts

Reviewed all 68 indexed forms against SDM 093 Vol. 2C pp. 5-433–455
and APM 4.11 Vol. 4. The table gives the APM printed pages. All
opcodes use map 0F38 except VPBLENDD (0F3A). The EVEX feature
column assumes AVX-512 state enabled. Short forms also need VL,
subject to the VP2INTERSECT qualification below. The model does
not advertise the separate AVX10.1 alternative.

| SDM | APM | Instruction | Encoding and opcode | Widths | Forms | Extension |
| --- | --- | --- | --- | --- | --- | --- |
| 5-433 | 1229–1232 | VP2INTERSECTD/Q | EVEX.F2 W0/1 68 | 128, 256, 512 | 6 | VP2INTERSECT |
| 5-435 | 1243–1244 | VPBLENDD | VEX.66 W0 02 ib | 128, 256 | 2 | AVX2 |
| 5-437 | 1245–1246, 1251–1252 | VPBLENDMB/MW | EVEX.66 W0/1 66 | 128, 256, 512 | 6 | BW |
| 5-439 | 1247–1250 | VPBLENDMD/MQ | EVEX.66 W0/1 64 | 128, 256, 512 | 6 | F |
| 5-442 | 1253–1258, 1262–1267 | VPBROADCASTB/W/D/Q | VEX.66 W0 78/79/58/59 | 128, 256 | 8 | AVX2 |
| 5-442 | 1253–1258, 1262–1267 | VPBROADCASTB/W/D/Q | EVEX.66 78/79/58/59, W1 only for Q | 128, 256, 512 | 12 | BW for B/W, F for D/Q |
| 5-442 | 836–837 | VBROADCASTI128 | VEX.66 W0 5A | 256 | 1 | AVX2 |
| 5-442 | 838–839 | VBROADCASTI32X2 | EVEX.66 W0 59 | 128, 256, 512 | 3 | DQ |
| 5-442 | 840, 842 | VBROADCASTI32X4/I64X2 | EVEX.66 W0/1 5A | 256, 512 | 4 | F/DQ |
| 5-442 | 841, 843 | VBROADCASTI32X8/I64X4 | EVEX.66 W0/1 5B | 512 | 2 | DQ/F |
| 5-451 | 1253–1258, 1262–1267 | VPBROADCASTB/W/D/Q | EVEX.66 7A/7B/7C/7C, W1 only for Q | 128, 256, 512 | 12 | BW for B/W, F for D/Q |
| 5-454 | 1259–1261 | VPBROADCASTMB2Q/MW2D | EVEX.F3 W1 2A, W0 3A | 128, 256, 512 | 6 | CD |

## Intersections

[EVEX arithmetic](../model/insn_evex_arith.sail) reads the first
vector via vvvvv and the second via ModRM.r/m. With EVEX.b the
memory source is one dword or qword replicated to VL. Otherwise the
load spans the entire vector. This is E4NF, with no writemask.
Both EVEX.z and aaa must be zero. The
[intersection loop](../model/insn_simd.sail) ORs every equality
into bit i of the even mask and bit j of the odd one. ModRM.reg
with bit 0 cleared selects the first mask. Duplicates keep all
matching positions and high bits clear. Both outputs follow the
successful source read.

The APM encoding tables on pp. 1230 and 1232 print pp=10.
Page 1230 also shows mem64bcst for D despite p. 1229 specifying
a 32-bit broadcast. Sail and the index use Intel's pp=11 and
32/64-bit sources respectively. The SDM lists VL for short forms
and F for 512 bits in addition to VP2INTERSECT. The APM lists
only VP2INTERSECT. The [feature table](../model/insn_evex_forms.sail)
accepts the latter combination. Neither review host exposes
VP2INTERSECT. We could check the absent-feature #UD with KVM,
but have no positive hardware result to arbitrate these details.

The [system emulator test](../system-emu/tests/test-basic.cpp)
enables the extension independently. For every form it checks
all eight ModRM.reg values against expected masks, including
preservation of the other six, and uses qwords with identical
low halves. Register, vector memory and broadcast sources cover
144 successful cases per host. Both memory sources use disp8=1
scaled by their actual size. Shifting the operand one byte past
the page end gives 96 faults with every mask preserved. It also
checks aaa, z and the disabled extension.

## Blends

[VPBLENDD](../model/insn_vex_imm.sail) reads the first source from
vvvv and the second from r/m. Each set immediate bit selects one
dword from the second source. Clear bits select the first source.
The upper nibble has no effect on XMM. A zero immediate still
requires the full Type 4 memory read. W1 gives #UD.
See [the operand correction](intel-sdm-issues.md#sdm-540).

The [byte and word](../model/insn_evex_arith.sail) and
[dword and qword](../model/insn_evex_perm.sail) blends use the
same source order. With aaa=0 every element comes from source
two. With a mask, a clear bit selects source one for merging or
zero for zeroing. Only selected memory elements are accessed
(E4). Only MD/MQ allow scalar broadcast. In a register encoding
with b set, MD/MQ executed on Zen 4 and gave #UD on Xeon.
MB/MW gave #UD on both. See [zeroing](intel-sdm-issues.md#sdm-541)
and [the MQ slice](intel-sdm-issues.md#sdm-542).

## Broadcasts

The [VEX forms](../model/insn_vex_dispatch.sail) require reserved
vvvv=1111 and W0. The [execution path](../model/insn_vex_arith.sail)
reads the low element of XMM or exactly 1, 2, 4 or 8 memory bytes.
I128 reads 16 memory bytes. The [EVEX path](../model/insn_evex_perm.sail)
adds I32X2 from XMM or m64. The X4/X2 and X8/X4 pairs are
memory-only and read 16 and 32 bytes respectively. The entire
tuple sets the compressed displacement scale. Masking acts on
individual result elements. For a masked memory source,
`evex_broadcast_input` ORs the mask bits for all copies of each
input before checking the address. Merge retains the previous
destination. See [VEX.L](intel-sdm-issues.md#sdm-543),
[tuple widths](intel-sdm-issues.md#sdm-544),
[I64X2 lane count](intel-sdm-issues.md#sdm-545) and
[Type 6 and E6](intel-sdm-issues.md#sdm-546).

The GPR forms require a register and use the low 8, 16 or 32
bits of r32 or all of r64. Outside 64-bit mode 7C W1 executes
as W0, including in 16-bit protected mode. MB2Q and MW2D
zero-extend the low 8 or 16 bits of the named mask register into
each qword or dword. Here k0 is an ordinary source. An additional
writemask or zeroing is reserved. Both register-only groups
require reserved vvvv and forbid memory (E7NM and E6NF).
See [MW2D input width](intel-sdm-issues.md#sdm-547).

## Evidence and limits

On AMD Threadripper 7980X and Intel Xeon Platinum 8562Y+,
[the two KVM test generators](../kvm/kvm-tests-avx-perm.cpp)
`add_broadcast_forms` and `add_align_blend_compress` passed
26,069 cases each host, including adjacent instructions and
variants. Of these, 2,480 direct cases belong to this review.
Decoding their successful cases against the index gave all 62
available forms at 64 bits and 59 at 32 bits per register fill.
The three r64 forms account for the difference. Tests include
both source kinds, high and low mask bits, operand overlap,
scaled displacements, split pages, missing XCR0 state and
reserved fields.

[Protected 16-bit and VM86 tests](../kvm/test-vm86.cpp) passed
254 cases per mode and host for these headings with both fills
combined. They exercise the same widths, [DI] addressing and
VM86 #UD, including 36 cases per mode for VP2INTERSECT.
A separate model-only run enabled VP2INTERSECT in protected mode.
The successful mask-pair value checks above use 64-bit mode.

All vector writes clear bits above VL. These operations leave
arithmetic flags and MXCSR unchanged and have no undefined result
bits. No comparison mask or Sail change was needed. The runs do
not exhaust feature combinations, segment faults or exception
priority and include no symbolic proof.
