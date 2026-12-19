# Uniform packed shifts and double-quadword byte shifts

The five SDM 093 Vol. 2B headings below cover 130 indexed forms.
The AMD references use APM 4.11, Vol. 4 pp. 644–671 and 1629–1631
(PDF 2712–2739, 3697–3699) and Vol. 5 pp. 169–184 (PDF 4186–4201).
All forms use the 0F map. The opcode columns give the W, D and Q
variants in order where applicable.

| SDM | Instructions | Shared count in r/m | Immediate | Forms |
| --- | --- | --- | --- | ---: |
| 4-441 | PSLLDQ | — | 73 /7 | 6 |
| 4-443 | PSLLW, PSLLD, PSLLQ | F1, F2, F3 | 71, 72, 73 /6 | 42 |
| 4-455 | PSRAW, PSRAD, VPSRAQ | E1, E2, EVEX.W1 E2 | 71, 72, EVEX.W1 72 /4 | 34 |
| 4-465 | PSRLDQ | — | 73 /3 | 6 |
| 4-467 | PSRLW, PSRLD, PSRLQ | D1, D2, D3 | 71, 72, 73 /2 | 42 |

## Encodings and effects

Each W, D and logical Q instruction has two count forms each for
MMX, legacy SSE2, VEX.128, VEX.256 and the three EVEX widths.
VPSRAQ has only the six EVEX forms. The byte shifts have an
immediate count and no MMX form.

* [Legacy dispatch](../model/insn_dispatch.sail) selects MMX without
  a mandatory prefix and SSE2 with 66. An r/m count leaves ModR/M.reg
  for the read-write destination. An immediate leaves r/m for that
  register and uses reg as an opcode extension. This makes REX.B
  select XMM8–15 for immediate forms, including
  [PSRLDQ](intel-sdm-issues.md#sdm-232).
  [MMX](../model/insn_mmx.sail) uses physical x87 slots, waits for
  pending exceptions and updates TOP and the tags on completion.
  [XMM writes](../model/insn_sse_int.sail) preserve bits above 127.
* [VEX](../model/insn_vex_dispatch.sail) requires AVX for XMM and
  AVX2 for YMM. With an r/m count, vvvv selects the data and reg
  selects the destination. With an immediate, vvvv selects the
  destination and r/m must select a register. Both hosts gave #UD
  for immediate forms with memory. See
  [SDM-234](intel-sdm-issues.md#sdm-234).
* [EVEX](../model/insn_evex_forms.sail) extends these fields and
  permits memory data with an immediate. AVX512F covers D and Q,
  AVX512BW covers W and DQ, and the short widths require AVX512VL.
  W is ignored for word and byte shifts. D uses W0 and Q uses W1.
  Register destinations merge or zero per element under the mask,
  except that DQ forbids a mask. Both VEX and EVEX clear bits
  above VL. See [SDM-231](intel-sdm-issues.md#sdm-231).

All five groups preserve RFLAGS and MXCSR. For the arithmetic
shifts, each element's original sign bit supplies every vacated
position. Logical shifts insert zeros. PSLLDQ and PSRLDQ count
bytes independently in each 128-bit lane. An immediate of 16 or
more zeros every lane. The [KVM inputs](../kvm/kvm-tests-avx-shift.cpp)
use distinct lanes, both signs and nonzero bits at the boundaries.
The EVEX.256 VPSLLW immediate case resolves the direction error on
[p. 4-449](intel-sdm-issues.md#sdm-230).

## Counts and memory

For a non-immediate count the low 64 bits determine one unsigned
count for the entire result. Even bit 63 alone saturates the count.
The other 64 bits of an XMM operand are ignored. APM Vol. 4 p. 1629
describes independent VPSRAQ counts. Its E2 form applies the same
low qword to every element. The separate VPSRAVQ instruction uses
per-element counts. On p. 658 the PSRAW description mentions
doublewords. The actual sign fill is per word, including for
count 16. See [SDM-229](intel-sdm-issues.md#sdm-229) and
[SDM-233](intel-sdm-issues.md#sdm-233).

In [packed_shift_count](../model/insn_simd.sail) the top bit of the
65-bit difference between the unsigned count and element width is
one exactly when the count is smaller. In that case all count bits
above bit 7 are zero and the low byte is sufficient. Otherwise the
[blend](../model/branchless.sail) selects the width itself. A shift
by that width yields the required zero or replicated sign without
branching on the count. A separate handwritten bit-vector check
with Z3 found no counterexample to this clamp or the resulting
single-element shifts for any 64-bit count and 16-, 32- or 64-bit
data. It also compared clamping against a direct 128-bit logical
shift by eight times an arbitrary imm8. That check concerns the
formula only. It does not translate or prove the Sail decoder.

An MMX memory count occupies eight bytes. SSE2 requires an aligned
m128 with default MXCSR. The [VEX](../model/insn_vex.sail) and
[EVEX](../model/insn_evex_int.sail) count readers access 16 bytes
at every VL, including when the first eight bytes are accessible
and the rest cross the page boundary. The larger count operands
described for some AMD YMM and ZMM forms conflict with the opcode
tables. Both CPUs accept a count in the last 16 mapped bytes and
fault with just the last eight. EVEX uses the Mem128 tuple and
E4NF.nb. Even an empty mask requires a readable count.

EVEX immediate shifts with masking use Full Mem for
words and Full for dwords and qwords. Only these last two data
sizes allow scalar broadcast. Inactive elements suppress faults.
The [masked read](../model/insn_evex.sail) skips the entire broadcast
read for an empty mask. PSLLDQ and PSRLDQ always read the full
vector from memory in the EVEX memory forms, which are listed in
the AMD encoding tables despite the register-only wording on
pp. 647 and 664.

## Differential results

All counts include both initial register fills. The Ryzen Threadripper
7980X and Xeon Platinum 8562Y+ each passed all 7,292 new cases.

| Group | Completed | #UD | #GP | #PF | Total |
| --- | ---: | ---: | ---: | ---: | ---: |
| Packed shifts, 32-bit compatibility and 64-bit mode | 5,192 | 344 | 32 | 764 | 6,332 |
| Protected 16-bit | 480 | 0 | 0 | 0 | 480 |
| VM86 | 100 | 380 | 0 | 0 | 480 |

The [shared opcode table](../kvm/packed-shifts.h) also drives the
[16-bit programs](../kvm/test-vm86.cpp). Decoding both host listings
and the generated protected-mode bytes with iced-x86 1.21.0 found
130 register forms, 92 memory alternatives and 18 broadcasts with
successful executions in each of the three code sizes. MMX cases
use MOVQ setup sequences. VM86 rejects the vector prefixes.
The cases cover zero, one, width minus one, width, 255, high count
bits, aliases, masking, reserved fields, alignment and page ends.
Real mode was checked only in the decoder. This pass does not cover
every address, every mask, CPL3 #AC or AVX10-only profiles.
