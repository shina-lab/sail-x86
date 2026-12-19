# Instruction review test record

The [review order](instruction-review.md) links each group to its
manual references, forms, execution paths and limitations. These runs
use Intel SDM revision 093 and AMD APM revision 4.11. A successful
CTest run covers the cases registered on that host. An instruction
that raises #UD because a feature is absent supplies no evidence for
the enabled operation.

## Method

Both hosts ran the same build. The AMD machine is a Ryzen Threadripper
7980X, the Intel machine a Xeon Platinum 8562Y+ (xeon3). On each host,
regenerate the [KVM registration](../kvm/README.md) and the case list
locally. Host feature filtering and vendor-specific inputs change both
the counts and the expected results. From a configured build directory
containing the binaries and the system test fixtures, run

```sh
KVM_CTEST="$PWD/kvm/kvm-tests-generated.cmake" kvm/kvm_harness
KVM_LIST="$PWD/listing.tsv" kvm/kvm_harness
ctest -j128 --output-on-failure
```

Sum the per-category pass counts in `Testing/Temporary/LastTest.log`
and check them against the KVM_LIST header for the corresponding host.
Count the separate `kvm_vm86_*` results independently. The
`system_vm86_*` tests run the model alone. The
[form index](../verify/instructions/README.md) distinguishes normal
inputs, expected faults, variants and instructions inside sequences.
It does not count the separate protected 16-bit and VM86 runner.

## Integration history

* At `2d77217` the initial integration passed 620/620 CTest tests on
  AMD and 649/649 on Intel, including 431,352 and 459,207 KVM cases.
  The first Intel deployment omitted the PNG test script. Copying the
  same script and rerunning the entire suite produced the Intel result.
* After the segment access checks in `ee0ab8b`, the APIC, GS wrap
  and expand-down tests used incomplete descriptor caches. The
  fixtures now set the required access rights. A local profile test
  also ran against a build predating the CLWB and CLFLUSHOPT fix.
* With the model at `22fcc43`, 456,314 AMD and 483,564 Intel KVM
  cases passed. One system test failed on each CPU. A compatibility
  IRETD encountered #SS on the frame before reaching the intended
  #PF on the descriptor write. The fixture in `a8d1acf` gives SS a
  readable data descriptor and keeps the original #PF and state checks.

## Independent properties

Running `sail --smt --smt-auto --smt-auto-solver z3` on the
[BCD](../proofs/prop_bcd.sail), [sign extension](../proofs/prop_cwd.sail),
[scalar compare-exchange](../proofs/prop_cmpxchg.sail) and
[pair compare-exchange](../proofs/prop_cmpxchg8b.sail) properties gave
`unsat` for all 13 counterexample queries (4, 3, 4 and 2 respectively).
Their scope is the isolated expressions described in the
[decimal](review-div.md) and [compare-exchange](review-cmpx.md) records.
They do not establish instruction decoding, memory access order or
exception behavior.
