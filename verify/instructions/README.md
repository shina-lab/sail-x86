# Instruction index checks

Use the [review list](../../docs/instruction-review.md) for progress and
the [form index](../../docs/instruction-forms.tsv) to find the encodings
under each entry. For instance, this lists the ADDPS family, including
the VEX and EVEX widths.

```sh
awk -F '\t' 'NR == 1 || $1 == "3-19"' docs/instruction-forms.tsv
```

Run `python3 verify/instructions/check.py` to count headings and
form keys by status. The status belongs to a whole group. A partial
group may still have individual forms with no test evidence. The check
also detects unknown statuses and missing evidence links on rows
marked Reviewed, Partial or Out of scope.

## What the index counts

The index joins three different units. Preserve these distinctions when
updating a review.

* The 822 headings in chapters 3–8 of Intel SDM revision 093 contain
  4,227 opcode rows. The **Rows** numbers restart at each heading.
  JE and JZ share an encoding. A single short branch row can refer to
  several operand sizes. AAD with base ten is a special case of AAD
  with an immediate. Keep all the row numbers in such cases.
* The [AMD APM 4.11 combined PDF](https://kib.kiev.ua/x86docs/AMD/AMD64/40332-r4.11.pdf)
  has 1,163 distinct instruction start pages in volumes 3–5. Several
  bookmarks can share a page. The outline omits AESENC and VAESENC
  on PDF page 2119. The **APM** column is a lookup by family,
  including AMD-specific instructions. Page 3531 uses VPMACSWWD in the
  bookmark and VPMADCSSWD in the opcode table. Pages 2932 and 2934
  give different operand widths for the same encodings. Keep both
  entries pending clarification.
* The index includes all 4,930 instruction codes from
  [iced-x86 1.21.0](https://pypi.org/project/iced-x86/1.21.0/)
  ([license](iced-LICENSE.txt)). It also records separate prefixes,
  REP strings, GETSEC leaves, additional SDM and APM entries, and raw
  inputs that require vendor or mode context. The 5,411 keys include
  historical encodings and features outside the model. Use the stable
  **Code** key when citing results. The row position can change.

A form can cover register and memory operands, masking, rounding and
multiple modes. Its presence does not establish implementation, test
execution or agreement with the manual. The review must still check
these cases individually. In particular, the index does not enumerate
every immediate, address expression, prefix permutation or invalid byte
sequence.

The [first-fault tests](../../kvm/kvm-tests-misc.cpp) include F2 on
INSB, LODSB, MOVSB, OUTSB and STOSB. The [repetition tests](../../docs/review-rep.md)
also cover the wider operands. These 18 additional keys in 4-563 have
no SDM table row. Their REPNE_ prefix identifies the F2
byte in the input, without implying a ZF termination condition or
claiming coverage of the documented F3 encoding.

## KVM snapshot

The inputs come from the same `kvm_harness` binary on a Ryzen Threadripper
7980X and a Xeon Platinum 8562Y+ at `039cbaf7`.
The listings contain the template cases that passed host filtering
under both register fills, followed by the generated variants. They
exclude the separate VM86 runner. The final listings matched the
[full-suite pass counts](../../docs/review-runs.md#runtime-and-differential-coverage).

| Listing | Inputs | Forms mentioned | Normal single-instruction forms | Undecoded fault or variant inputs |
| --- | ---: | ---: | ---: | ---: |
| AMD | 946,778 | 4,446 | 3,391 | 228,486 |
| Intel | 1,045,355 | 4,671 | 3,645 | 265,934 |

The third numeric column counts keys with an R, M, B or P marker.
Across both hosts 4,676 keys occur and 3,663 have such a marker.
Six SDM keys that iced-x86 cannot decode have a separate
[length and field check](cases.py). These cover the four immediate
[map 7 forms](../../docs/intel-sdm-issues.md#sdm-832) and the
register forms of [URDMSR and UWRMSR](../../docs/review-wait.md#urdmsr-and-uwrmsr).
All six have 64F markers on both hosts. The two register forms
also occur in 64? variants. These inputs supply no evidence for
execution with the feature enabled.

The 399 raw keys include 397 AMD encodings and two IRET sequences that
switch bitness. The 360 AMD register forms with EVEX.b set are listed
separately for [comparisons](../../docs/review-pcmp.md),
[multiplies](../../docs/review-pmul.md),
[shuffles](../../docs/review-shuf.md), [unpacks](../../docs/review-u.md),
[alignment and blends](../../docs/review-valign.md),
[BF16 conversions](../../docs/review-vcvtne.md),
[BF16 dot products](../../docs/review-vexpand.md),
[integer blends](../../docs/review-vpblend.md),
[integer dot products](../../docs/review-vpdp.md),
[two-table permutations](../../docs/review-vpermi2.md),
[packed bit operations and shifts](../../docs/review-vprol.md),
[reciprocals](../../docs/review-vrcp.md) and
[FP classification](../../docs/review-fpclass.md). They do not contribute
to the corresponding broadcast forms. Six [VUCOMI](../../docs/review-u.md)
inputs use reserved z or V' bits. Another six
[VGETEXP](../../docs/review-getexp.md) inputs clear V' in 32-bit mode.
The raw keys also separate the [AMD CLAC aliases](../../docs/review-enter.md#erets-and-eretu)
in compatibility mode from the 64-bit FRED opcodes. An S marker only records membership in a linear
disassembly. An earlier branch or fault may prevent that instruction
from executing. Undecodable negative tests and variants remain separate
and earn no coverage for the nearest valid opcode.

## Running the checks

Run from the repository root. Only the PDF comparison needs PyMuPDF.
These checks are independent of the emulator build and CTest.

```sh
python3 -m pip install --target build/index-python iced-x86==1.21.0 PyMuPDF==1.27.1
export PYTHONPATH="$PWD/build/index-python"
python3 verify/instructions/check.py
python3 verify/instructions/test_index.py
```

The default check requires unique codes, consecutive review groups in
document order, all iced instruction codes with their opcode, operands and
bitness, and continuous SDM row numbers. The cross-references are curated.
When updating them, match opcode map, prefix, width and operands, then
check aliases and reused mnemonics such as MOVSD against the source.

### Manuals

Put Intel revision 093 volumes
[2A](https://cdrdv2-public.intel.com/929353/253666-093-sdm-vol-2a.pdf),
[2B](https://cdrdv2-public.intel.com/929354/253667-093-sdm-vol-2b.pdf),
[2C](https://cdrdv2-public.intel.com/929355/326018-093-sdm-vol-2c.pdf) and
[2D](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf)
in one directory as `2a.pdf` through `2d.pdf`, with the combined APM
as `apm.pdf`.

```sh
python3 verify/instructions/check.py --manuals build/inventory
```

This compares the SDM outline with the review headings and counts
opcode rows by the rules in the first column of each table. It also
checks APM start pages against the printed headings and verifies the
one known omission in the PDF outline. When a linked mnemonic appears
in that outline, at least one referenced page must name it. This catches
swapped links even if the set of start pages stays the same. A change in
layout or edition requires checking page offsets and table extraction.
These are structural checks. They cannot establish that a row points
to the right operand variant or that every APM opcode has an SDM match.

### Sail decoder

Build the helper against a current CMake build of `x86_model`. The
example uses the default build directory and the same Sail installation
and C++ compiler as the build.

```sh
cmake --build build --target x86_model
c++ -std=c++23 -O2 -Ibuild -Iemu-shared -Iusermode-emu -I"$(sail --dir)/lib" \
    verify/instructions/forms.cpp build/usermode-emu/libx86_model.a \
    build/libsail_runtime.a -lgmp -o build/instruction-forms
python3 verify/instructions/check.py --decoder build/instruction-forms
```

The scalar pass reads outer opcode arms in `decode_execute` and
`dispatch_2byte_gpr` and the non-SIMD comparisons in the 0F 38 map.
It depends on their Sail source layout. The helper queries the generated
model directly for x87 opcode/ModR/M pairs and the MMX/SSE, VEX and
EVEX map, prefix and opcode combinations. The current snapshot has
374 scalar keys, 1,860 x87 pairs and 359, 411 and 525 SIMD keys,
respectively. Keys can overlap. The four unassigned AMX prefixes
listed by the check reach [dispatch_amx](../../model/insn_amx.sail),
which rejects them.

The pass looks for keys with no catalog entry. It does not infer
implementation from a matching key. Subopcodes, W, vector length,
effective address, masking, CPUID checks and handler behavior still
need review. For example, the broad VEX dispatch for 0F 38 5C also
reaches the AMX handler for TDPFP16PS, which the handler rejects.

### KVM inputs

Run the first command on AMD and the second on Intel using matching
builds. Collect both listings in the same directory for the check.

```sh
KVM_LIST=amd.tsv build/kvm/kvm_harness
KVM_LIST=intel.tsv build/kvm/kvm_harness
python3 verify/instructions/check.py --cases amd.tsv intel.tsv \
    --undecoded build/undecoded.tsv
```

The check decodes the full byte strings in the initial mode and rejects
unmapped normal inputs. It writes undecodable fault and variant inputs
to the optional report with case names and bytes. No case is removed
from the KVM suite. Expect differences on other CPU profiles. Inspect
them before using `--update` to refresh both snapshot columns.
