# Instruction index checks

Use the [review list](../../docs/instruction-review.md) for progress and
the [form index](../../docs/instruction-forms.tsv) to find the encodings
under each entry. For instance, this lists the ADDPS family, including
the VEX and EVEX widths.

```sh
awk -F '\t' 'NR == 1 || $1 == "3-19"' docs/instruction-forms.tsv
```

## What the index counts

The index joins three different units. Preserve these distinctions when
updating a review.

* The 822 headings in chapters 3–8 of Intel SDM revision 093 contain
  4,227 opcode rows. The **Rows** numbers restart at each heading.
  JE and JZ share an encoding. A single short branch row can refer to
  several operand sizes. AAD with base ten is a special case of AAD
  with an immediate. Keep all the row numbers in such cases.
* The [AMD APM 4.11 combined PDF](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf)
  has 1,162 distinct instruction start pages in volumes 3–5. Several
  bookmarks can share a page. The **APM** column is a lookup by family,
  including AMD-specific instructions. Page 3531 uses VPMACSWWD in the
  bookmark and VPMADCSSWD in the opcode table. Pages 2932 and 2934
  give different operand widths for the same encodings. Keep both
  entries pending clarification.
* The index includes all 4,930 instruction codes from
  [iced-x86 1.21.0](https://pypi.org/project/iced-x86/1.21.0/)
  ([license](iced-LICENSE.txt)). It also records separate prefixes,
  REP strings, GETSEC leaves, additional SDM and APM entries, and raw
  inputs that require vendor or mode context. The 5,011 keys include
  historical encodings and features outside the model. Use the stable
  **Code** key when citing results. The row position can change.

A form can cover register and memory operands, masking, rounding and
multiple modes. Its presence does not establish implementation, test
execution or agreement with the manual. The review must still check
these cases individually. In particular, the index does not enumerate
every immediate, address expression, prefix permutation or invalid byte
sequence.

## KVM snapshot

The inputs come from the same `kvm_harness` binary on a Ryzen Threadripper
7980X and a Xeon Platinum 8562Y+ at the model revision in `89e98a6`.
The listings include both register fills, variants and cases that the
host may lack the features to run. They exclude the separate VM86 runner.

| Listing | Inputs | Forms mentioned | Normal single-instruction forms | Undecoded fault or variant inputs |
| --- | ---: | ---: | ---: | ---: |
| AMD | 423,045 | 3,407 | 2,626 | 78,797 |
| Intel | 450,989 | 3,671 | 2,872 | 90,864 |

The third numeric column counts keys with an R, M, B or P marker.
Across both hosts 3,680 keys occur and 2,880 have such a marker.
The 17 raw keys include 15 AMD encodings and two IRET sequences that
switch bitness. An S marker only records membership in a linear
disassembly. An earlier branch or fault may prevent that instruction
from executing. Undecodable negative tests and variants remain separate
and earn no coverage for the nearest valid opcode.
