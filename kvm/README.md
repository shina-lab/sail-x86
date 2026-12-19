# Differential test inputs

Each test must explicitly initialize the register values its instruction
sequence reads, including zero-valued inputs. Leave unrelated registers and
write-only destinations at their defaults. This lets the harness detect both
missing writes and unintended changes to preserved state.

The harness constructs every test twice. Unspecified GPRs, ZMM registers,
opmask registers, and arithmetic flags (CF, PF, AF, ZF, SF, OF) start with
either all zero bits or all one bits. Explicit inputs override that background
in both runs. The test name reports the fill used. RSP, RIP, control flags,
MXCSR, and debug controls retain valid execution defaults. Setting all of
RFLAGS would enable single stepping and other changes to the execution setup.

For example, a 64-bit unsigned division with a zero high dividend must specify
RDX, even though it happens to be zero in the first run:

```cpp
ArchState input = {.rax = 42, .rcx = 7, .rdx = 0};
```

Do not add an RDX initializer to the corresponding 8-bit division, whose
dividend is AX. Likewise, initialize a store's source register without setting
the destination of the corresponding load.

When several forms share an operand pool, use `with_gpr_inputs` or
`with_vector_inputs` to select the inputs of the individual form. A memory form
must not carry over a register operand used only by the register form. These
helpers select existing values; the pool still needs explicit assignments for
every selected input.

Flags are inputs at bit granularity. For ADC with an incoming carry of zero,
use `.rflags = initial_flags(FL_CF, 0)`. ADOX instead declares OF. Conditional
operations select the flags their condition reads with `condition_flags_mask`
and `with_flag_inputs`. Do not preset the entire flags register just to supply
one carry bit. Flags that an instruction only writes or preserves must follow
the background, including CF for INC/DEC and all flags for a zero-count shift.
LAHF and PUSHF need explicit flag inputs because they read flags as data.

An old destination can be an input: FMA and variable funnel shifts read it,
and merging masks use its masked-off elements. EVEX test helpers supply a
nonzero merging input only for the merging variant. Scalar AVX operations can
also copy upper XMM bits from a source, so those bits need explicit values.
Bits merely preserved in their original register can stay at the background.

Review implicit inputs as well as encoded operands. XSAVE reads every register
in the requested state components; `with_xsave_vector_inputs` initializes the
vector and opmask portions of those components before distinctive values are
added. Conversely, an invalid encoding or disabled feature can fault before
reading its apparent operands; those values need no initialization.

Use `ZmmVal::set<T>` or `memcpy` for element-sized writes. Casting the qword
storage to a word or dword pointer violates C++ aliasing rules and has caused
operand initialization to disappear in optimized builds.

# Starting the guest

The emulators default to native execution. The differential harness
sets `kvm_guest` and the CPU vendor before the model executes. These
settings determine a single outcome for each instruction.

| Instruction | Native model | KVM guest model |
| --- | --- | --- |
| MOV DR with DR7.GD set | #DB saves RF=1 | #DB saves RF=0 on both hosts |
| UMONITOR with WAITPKG enabled | Checks a byte at the operand address | On Intel it completes even for an unmapped or noncanonical address |

The guest behavior was measured on Zen 4 and Emerald Rapids. A different
CPU or kernel that produces another result will fail the comparison.
The system tests check the native and guest expectations independently.

Every new VM first takes a checked #UD from UD2. This exercises the
exception tables and the handler stack before any selected case. On
Zen 4, an INT1 that delivers the first exception in a new VM saved the
address of INT1 itself. After a prior exception it saved the following
RIP. Running ordinary arithmetic first did not help. Checking setup
separately keeps the expected RIP independent of test selection and
order. A failed setup fails the run.

# What a run compares

KVM and Sail must both complete or take the same exception. The harness
also checks the expected outcome when a test specifies one. Any mismatch
fails the case and gives the run a nonzero exit status.

On both paths the harness compares the general-purpose registers, RIP,
RFLAGS, all 32 ZMM registers, the opmask registers, DR6, DR7,
MXCSR, x87 state, port I/O and three complete pages of memory. The data
page, stack page and last mapped page are initialized for every case.
Comparing the last page catches partial stores at the mapping boundary
even on a page fault. The MXCSR and x87 status comparisons include all
exception flags. The x87 comparison also checks the entire control word,
the tags and the contents of nonempty registers.

After a fault the harness uses the saved RIP, RSP and RFLAGS and also
compares the vector, error code and CR2. Exception handlers preserve RAX
on their own stack (IST1) and leave the test's pages alone.

The `SIMD exceptions` group in `kvm-tests-fp-edge.cpp` runs each case
with the relevant MXCSR mask set and clear. It also repeats the case
with the status bit already set and with CR4.OSXMMEXCPT clear. A fault
must leave the destination intact, including the upper vector bits.
The repeated case delivers faults through the guest IDT.

For example, converting binary32 0x00400000 with VCVTPS2PH and MXCSR
0x1780 raises #XM on both tested CPUs. Zen 4 reports MXCSR 0x1792
(DE and UE), while Emerald Rapids reports 0x17b2 (also PE). The model
uses the selected CPU vendor and the harness checks the entire value.

The `String ops` tests use a 32-bit address size in 64-bit mode and
set ECX to zero with nonzero upper halves in RCX, RSI and RDI. Zen 4
preserves all three registers. Emerald Rapids clears the high half of
RCX for every repeated string instruction, the high half of RDI for
MOVS and STOS, and that of RSI for MOVS. The model selects this
behavior by vendor. The tests compare all 64 bits on both hosts.

With CR4.OSFXSR clear, the guest saves MXCSR with FXSAVE before the
final HLT. On Emerald Rapids, KVM_GET_XSAVE2 can still report the old
value when FXRSTOR has loaded 0x1f80. The harness logs that discrepancy
and compares the guest's saved value with the model register. It also
checks the model's FXSAVE against that register. A missing readback
fails the test. Faults bypass the final HLT and use the regular KVM
state readout.

Tests can declare undefined arithmetic flags (`flags_mask`), register bits
(`undefined`) and stored bits (`data_undefined`). A numerical tolerance for
an approximate instruction applies only to the elements it computes.
A failure records a difference that needs investigation. For example,
implementations can differ in what FXSAVE saves with CR4.OSFXSR clear.

# Variants

A test case fixes one value in each of several dimensions that the hardware
and the model must agree on throughout. `kvm-variants.cpp` decodes every
case's code and derives variants along those dimensions, so that coverage
does not rely on each test's author choosing the values that matter. Each
kind of variant is a category of its own (`Variant ...`):

- Memory operands. A `[reg]` or `[reg+disp]` operand is re-encoded with a
  disp8, a disp32, a SIB byte (R13 base, R12 index), RIP-relative addressing,
  and the 67h address-size prefix. Each encoding reaches the same address; for
  the forms with a displacement, the base register is adjusted before the
  instruction and restored after it. EVEX operands also get disp8 = +1 and -1
  over a data page that differs at every offset. These move the access by
  the instruction's disp8*N scale, which only the hardware decides.
- The imm8 control byte of the last SSE/AVX instruction, with every value of
  its low five bits, every value of its high nibble, and FFh.
- MXCSR.RC set to round down, round up, and round toward zero.
- Register numbers. Every register field is renumbered by flipping bit 3 (or,
  for EVEX-only code, bit 4), and the initial state is permuted to match.
  This exercises the REX, VEX and EVEX extension bits. A further kind sets
  those bits on opmask register fields, which have three-bit numbers: the
  hardware ignores them or raises #UD.
- Operand values. The vector registers, the opmask registers, and the data
  page are filled with pseudo-random bits.

The kinds above keep each instruction what it was. The kinds below change
one instruction of a case into another encoding, so that what is tested is
how the model decodes it: its other operand forms, the fields it does not
use, and the prefixes it does not take. The result may be another
instruction or #UD, and the hardware decides which.

- Register operands as memory operands. An r/m register operand becomes
  `[r]` for a register the code does not use, pointing into the data page
  where the register's initial value is stored. EVEX forms are also tried
  with EVEX.b (broadcast) and with disp8 = +1 and -1, which move the access
  by the disp8*N of the instruction's tuple type.
- Memory operands as register operands (mod = 11b), which an instruction
  without a register form, such as a gather or a non-temporal store, rejects.
- VEX and EVEX fields, one at a time: W, vvvv and V', L or L'L, pp, EVEX.b,
  z and aaa, and the bits EVEX fixes.
- Prefixes: 66h, F2h, F3h, LOCK, CS and FS overrides, and for legacy
  instructions REX, a flipped REX.W, and 66h with REX.W. An immediate whose
  size the prefix decides is extended or cut to match. An F3h prefix
  can turn MFENCE into UMONITOR and exercise an unmapped address.

Variants run with the model translating through the guest's page tables, an
identity map of the low 2MB, so that an access outside it faults on both
sides rather than reaching the harness's own memory. The map leaves out the
first 64KB, which the harness process cannot map (`vm.mmap_min_addr`): an
access through a zeroed base register is a #PF on both sides. When both sides translate, each starts with a fresh
copy of the tables at physical address 0x15000. Even an instruction
sequence interrupted immediately after reading CR3 sees the same root.
With model paging off the guest uses its own tables below 64KB. The
descriptor tables and exception handlers have the same addresses and
contents on both sides.

Floating-point arithmetic is left to the model's externs, so the kinds that
change operand values, the rounding mode or the immediate leave it out, and
the EVEX disp8*N kind gives it data whose elements are positive normal
numbers. Approximate results keep their tolerance only for the template's
inputs, so the kinds that change inputs leave them out as well.

A variant may fault where its case does not, and the reverse. The model must do
whatever the hardware does. Cases with the same instruction forms (encoding,
opcode, prefixes, vector length, masking, operand kinds) get one set of
variants, from the first of them. Variants are constructed only for the
categories that a run selects. Some cases get no variants: compatibility-mode
cases, and cases whose code the decoder does not handle. A case with a
transfer of control or a RIP-relative operand gets only the variants that leave
instruction lengths unchanged.

# Running the suite

`kvm_harness PREFIX` runs the categories whose names start with the prefix.
The build writes CTest entries for the host using `KVM_CTEST=<file>`.
Each category is divided into slices of at most 1,500 inputs. To rerun
one slice, use `kvm_harness --category=NAME --slice=K/N`. A repeatable
`--template=FILE` selects the source files needed by an ordinary category.
A variant needs the complete set of templates. Registration compares
the instruction bytes and the compatibility and system mode flags for
each pair of template inputs after host filtering. When both fills
give the same ordered sequence, the first representative of each
form is always in the first fill. Only then does CTest pass
`--first-fill-sources` to the variant batches. The template tests
continue to run both fills, and `KVM_LIST` builds the full set.

The independent [REP I/O fault experiment](../docs/review-io.md#open-kvm-difference)
uses the same comparison with separate inputs. Build it with
`cmake --build build --target kvm_rep_io_probe`. Running
`build/kvm/kvm_rep_io_probe` reports the outstanding KVM differences
on REP INS and exits with failure on both review hosts. Its counts
are separate from CTest.

CTest groups slices of a large template or a variant category into one
entry. The parent builds the shared inputs once. Each child runs one
slice with its own VM. The `--batch=N` argument limits the number of
concurrent children and CTest reserves that many processors. A failed
child reports the exact category and slice, and fails the entry.

To check that the registration covers every category and slice once,
run these commands from the repository root on the same host.

```sh
KVM_LIST=build/listing.tsv build/kvm/kvm_harness
python3 kvm/check-ctest.py build/listing.tsv build/kvm/kvm-tests-generated.cmake
```

The 16-bit harness reuses a VM within each worker, replacing its RAM
and resetting CPU state between runs. `kvm_vm86 --check-reuse` compares
the raw results with fresh guests before processing undefined fields.
The regular CTest suite includes a sample of this slower check.

The following `build/kvm/kvm_vm86` options run the direct comparisons
separately. They return 1 on a difference, including a known one.
For a documented difference CTest checks each side against its own
prediction, except for string I/O where it checks the model alone.

| Raw comparison | CTest option | Evidence |
| --- | --- | --- |
| `--gate-rf` | `--check-gate-rf` | [Saved RF on a stack fault](../docs/review-control.md#legacy-gate-stack-faults) |
| `--verw` | `--check-verw` | [VERW on AMD](../docs/review-verr.md#second-pass) |
| `--int-target` | `--check-int-target --check-reuse` | [Rejected VM86 handlers](../docs/review-control.md#vm86-handler-checks) |
| `--task-limit` | `--check-task-limit` | [Short task segments](../docs/review-call.md#task-descriptor-checks) |
| `--pae` | `--check-pae` and `--model-only --pae` | [Legacy PAE reloads](../docs/review-l.md#legacy-pae-in-kvm) |
| `--io-ac` | `--model-only --io-ac` | [String I/O alignment and split stores](../docs/review-io.md#string-io-alignment) |

The model has the AVX-512 features of the host, each extension its own CPUID
bit, and a case runs only where the host has the features its instructions
need: AVX512F, the extension of each EVEX or opmask instruction, and AVX512VL
for a 128- or 256-bit form, which the harness reads from the encodings
(`avx512_case_features` in `kvm-variants.cpp`), so templates need no gates of
their own for them. `KVM_LIST` reports how many cases need each feature. To
check those gates against the model on a host that has the feature,
`--host-lacks=NAME` runs as a host without it would, the model lacking it and
the cases that need it not run, and every case must pass but the variants
whose encoding needs it (#UD on both sides of a host that lacks it);
`--model-lacks=NAME` clears it in the model only, and a case that needs it
must then fail with the model's #UD where the host executes it.

If a host extension gives meaning to an encoding that the model does
not implement, the case still runs. A host that executes the instruction
and a model that raises #UD produce a test failure.
