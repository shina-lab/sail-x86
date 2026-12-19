# VFPCLASS

Intel SDM 093 Vol. 2C pp. 5-345–357 and AMD APM 4.11 Vol. 4
pp. 1141–1149 cover [12 indexed forms](instruction-forms.tsv).
All use EVEX.0F3A and an immediate byte. ModR/M.reg selects a
mask register and r/m the source. The immediate selects predicates
([SDM-493](intel-sdm-issues.md#sdm-493)).

| SDM | Forms | APM | Opcode | pp, W | Source or memory broadcast |
| --- | --- | --- | --- | --- | --- |
| 5-345 | VFPCLASSPD 1–3 | 1141–1142 | 66 | 66, 1 | 2/4/8 doubles or m64bcst |
| 5-348 | VFPCLASSPH 1–3 | 1143–1144 | 66 | NP, 0 | 8/16/32 halves or m16bcst |
| 5-351 | VFPCLASSPS 1–3 | 1146–1147 | 66 | 66, 0 | 4/8/16 singles or m32bcst |
| 5-353 | VFPCLASSSD 1 | 1148 | 67 | 66, 1 | low double or m64 |
| 5-355 | VFPCLASSSH 1 | 1145 | 67 | NP, 0 | low half or m16 |
| 5-356 | VFPCLASSSS 1 | 1149 | 67 | 66, 0 | low single or m32 |

The APM tables give pp=01 for PH and pp=10 for SH. The former
duplicates PS. Both FP16 encodings use pp=00 in the SDM and on
Emerald Rapids. Zen 4 lacks AVX512_FP16.

## Predicates and masks

[The classifier](../model/insn_sse_fp.sail) tests immediate bits
0–7 for quiet NaN, +0, −0, +∞, −∞, subnormal, finite negative
and signaling NaN respectively. A negative subnormal matches
both bits 5 and 6. Negative zero matches only bit 2. The highest
fraction bit distinguishes quiet and signaling NaNs. The input
precision determines the field widths even on a broadcast
([SDM-492](intel-sdm-issues.md#sdm-492)).

Previously the classifier always used the raw fraction. Single
and double precision with MXCSR.DAZ set require signed zero for
subnormals. Masking the fraction-nonzero bit when the exponent
is zero implements this without branching on the input
([SDM-494](intel-sdm-issues.md#sdm-494)). Half precision ignores
DAZ. The raw helper remains available for comparison and VRANGE,
which handle DAZ and exception reporting separately.

[Packed classification](../model/insn_evex_fp16.sail) ORs the
selected predicates within each element. [The handlers](../model/insn_evex_imm.sail)
AND the resulting mask with the old writemask, including aliases.
Inactive and out-of-range bits clear. Scalar instructions write
only bit 0 and clear bits 63–1. The instruction preserves RFLAGS
and MXCSR even with invalid and denormal exceptions unmasked.

## Decode and exceptions

[Form checks](../model/insn_evex_forms.sail) require AVX512DQ
(CPUID.07H.0:EBX[17]) for single and double precision and
AVX512_FP16 (EDX[23]) for half. The 128- and 256-bit packed
forms also require AVX512VL (EBX[31]). Scalar LL values 0–2
select the same operation. LL=3, EVEX.z, a reserved vvvv field,
an extended mask destination in 64-bit code and disabled ZMM
state give #UD. A valid instruction with CR0.TS set gives #NM.
No CPL restriction applies. VM86 rejects EVEX.

The [source helpers](../model/insn_evex.sail) suppress data
faults for inactive lanes. An active broadcast reads one
element. Its disp8 scale is the element width, as for scalar
forms. Other packed forms scale by vector width. An active
out-of-range address can give #GP or #SS before paging. A
missing data page gives #PF. These unaligned loads follow E4
for packed forms, E6 for SS and SD and E10 for SH. Both hosts
reject scalar EVEX.b. On a packed register operand Zen 4
ignores EVEX.b and Emerald Rapids raises #UD.

## Evidence and limits

- With the generated `0a867ac9` model the new
  [KVM comparisons](../kvm/kvm-tests-avx-special.cpp) found
  100 differences out of 2,104 cases on Zen 4 and 100 out of
  2,980 on Emerald Rapids. All involved DAZ and predicate bits
  1, 2, 5 or 6. For example, the first four single-precision
  inputs were a positive subnormal, a negative subnormal, +0
  and −0. Both CPUs returned 5 for immediate 02h with DAZ set.
  The model returned 4. All 520 and 780 encoding and memory
  cases respectively passed, including compressed displacements,
  page boundaries and noncanonical addresses. With the DAZ fix
  in `3a9d2486`, the same selections passed all 2,104 cases on
  Zen 4 and all 2,980 on Emerald Rapids.
- After the DAZ correction, `python3 proofs/check-fpclass.py`
  produced three unsatisfiable counterexample queries with Sail
  0.20.1 and Z3. The [check](../proofs/check-fpclass.py) specializes
  the live classifier at the three widths and compares it with an
  independent ordering of unsigned magnitudes for every bit pattern,
  immediate and DAZ setting. It covers a single lane before masking.
- [Protected 16-bit and VM86](../kvm/test-vm86.cpp) comparisons
  passed 144 cases per host on that model. These cover the full
  tuple ending at DS.limit, a one-byte overrun and the FP16 #UD
  on Zen 4. The [system test](../system-emu/tests/test-basic.cpp)
  passed on both machines with the feature bits independently
  toggled and an unmapped source.
- The AVX10.1 alternative, real-mode execution and CPL3 alignment
  checking were outside these runs. The 32- and 64-bit harness
  excludes unavailable FP16 cases on Zen 4.
