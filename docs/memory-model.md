# Concurrency and the x86 memory model

The Sail model describes one processor. It reports physical memory accesses
through Sail's concurrency interface so that isla-axiomatic can check
executions involving multiple processors against the x86-TSO memory model
in `verify/litmus/x86tso.cat`.

## Model

`model/mem_interface.sail` defines the interface:

- **Access kind.** `x86_mem_acc = { access_type, locked }`. The
  `access_type` is one of:
  - `AT_data`: explicit operands, including stack accesses.
  - `AT_ifetch`: instruction fetch.
  - `AT_ttw`: page-table and EPT walks, including A/D-bit updates.
  - `AT_implicit`: descriptor tables, the TSS, the IVT, VMCS, SMRAM and
    similar.
- **Locked accesses.** `locked` marks the read and the write of a locked
  read-modify-write: a LOCK prefix, or `XCHG` with a memory operand. These
  are exposed as *exclusive* accesses, so Isla derives the `rmw` relation
  from them. `decode_execute` sets `locked_insn`, and `step` clears it.
- **Single-copy atomicity.** `read_mem_linear` and `write_mem_linear`
  (`mem.sail`) split each access into its atomic pieces, following SDM
  Vol.3A §10.1.1:
  - a data access of up to 8 bytes that fits in one cache line is one
    event;
  - an aligned 16-byte access is one event;
  - a locked access is one event even when it crosses a cache line;
  - any other access is split into naturally aligned pieces of at most
    8 bytes;
  - instruction fetches and implicit accesses are one event per page.
- **Fences.** `MFENCE`, `LFENCE` and `SFENCE` emit
  `sail_barrier({kind = Barrier_MFENCE | Barrier_LFENCE | Barrier_SFENCE})`.
- **Processor-initiated locked updates.** Some updates are atomic
  read-modify-writes that OR the flag into the entry's current value
  (`phys_set_bits_locked`), with both accesses marked locked (SDM Vol.3A
  §10.1.2.1). A concurrent change by another processor is therefore never
  lost. This covers:
  - the accessed and dirty flags in paging-structure entries;
  - the accessed flag of segment descriptors;
  - the TSS busy flag set by `LTR`.
- **TLBs and paging-structure caches.** Each processor's walks may use
  cached entries (`ptc` in `model/paging.sail`) that another processor's
  writes to the paging structures have made stale, until the processor
  itself invalidates them (INVLPG, MOV to CR3, a page fault, ...); a
  TLB shootdown therefore has to reach every processor. Caches fill
  nondeterministically, also speculatively before any instruction. The
  litmus splice translates with the identity and has no cached entries.

### Multiprocessor signals (`model/mp.sail`)

A multiprocessor platform runs one model per logical processor. Fixed and
NMI IPIs arrive through `__check_pending_irq`, like any other external
interrupt. INIT and startup IPIs have their own entry points, which the
platform calls between instructions:

- **`x86_init_signal() -> bool`** applies the INIT state from SDM Vol.3A
  Table 12-1.
  - It resets the general-purpose, segment, control, debug and
    descriptor-table registers.
  - It keeps the x87, SSE, AVX and AVX-512 state, MXCSR, XCR0 and the
    MSRs, and flushes the emulator's software TLB.
  - The BSP (`IA32_APIC_BASE.BSP`) restarts at the reset vector. An AP
    enters `SysWaitForSIPI`, in which `step()` executes nothing.
  - It returns false when INIT is blocked (in SMM or VMX root operation),
    so the platform keeps the signal pending.
  - In VMX non-root operation it causes an INIT-signal VM exit instead.
- **`x86_startup_ipi(vector) -> bool`** starts a processor that is in
  wait-for-SIPI state in real mode, at CS:IP = VV00:0000 (physical address
  0VV000h). Any other processor ignores it and the function returns false.
  A VMX guest in the wait-for-SIPI activity state takes a SIPI VM exit
  instead. VM entry accepts that activity state, and `IA32_VMX_MISC`
  advertises it.

Both C++ emulators run a single processor. With `X86_EMULATOR_MEMORY`
enabled, reads and writes call `__read_mem` and `__write_mem` directly.
Fences have no effect in these emulators. The user-mode emulator runs
single-threaded programs.

## Exhaustive litmus testing with Isla (`verify/litmus/`)

The harness has these parts:

| File | Purpose |
|---|---|
| `splice_litmus.sail` | Litmus `main()`, which isla-axiomatic runs once per thread. It sets up 64-bit mode with identity translation, user mode unless the test's `cpl`, `cr4`, `cpuid_vmx` and `cs_l` say otherwise, and runs instructions until it fetches an all-zero opcode or one faults. VM exits complete as in `step()`. |
| `litmus_regs.sail` | Named scalar registers that tests can initialise and observe: `rax`, `rbx`, `rcx`, `rdx`, `rsi`, `rdi`, `r8`–`r11`; the inputs `cpl`, `cr4`, `cpuid_vmx`, `cs_l`; the outputs `fault_vec` (256 if no fault), `sflags` (RFLAGS & 0x8D5), `vmx_mode`, `vmcs_cur`, `vmcs_launch`, `vm_err`, `exit_rsn` |
| `x86_litmus.toml` | isla-axiomatic configuration. Tests are written in Intel syntax and assembled with GNU `as`. Symbolic addresses are 4KB apart. |
| `x86tso.cat` | x86-TSO from Owens, Sarkar and Sewell, written in Isla's cat dialect; used for multi-threaded tests |
| `uniproc.cat` | Uniprocessor coherence, which allows the same executions as x86-TSO for one thread; used for single-threaded tests, where `x86tso.cat` is too slow to solve |
| `tests/*.toml` | Tests, each with an `expect = "sat"` or `"unsat"` field |

It requires Sail with the Isla plugin and a built
[Isla](https://github.com/rems-project/isla). To run it:

```sh
cd verify/litmus
ISLA_PLUGIN=/path/to/sail_plugin_isla.cmxs ./generate_ir.sh   # ~35 min, writes ir/x86_litmus.ir
./run_litmus.sh                                                # or: ./run_litmus.sh tests/SB.toml
```

The tests cover SB with no fences, `mfence`, `xchg`, `lock add`, `sfence`
and `lfence`, plus SB+rfi, MP, LB, 2+2W, IRIW, CoRR, and INC with and
without LOCK. The single-threaded `VM*`, `INV*` and `MOV-CR4*` tests
check the VMX instructions against the SDM. A VMX test places each region
it reads as a `[section]` at a symbolic address and mirrors its contents
in `[locations]`, so the values
are concrete during execution and agree with the initial state.
Each test has an expected result: allowed or forbidden. To
check that every axiom is needed, weaken `x86tso.cat` and run the tests
again:
- without `mfence`, SB+mfences becomes allowed;
- without `implied` and `atomic`, the `xchg`, `lock add` and LOCK-INC
  tests become allowed.

The harness has these restrictions:
- each instruction is at most 8 bytes (the opcode is the 8 bytes at RIP);
- only the named registers above are available;
- address translation is the identity;
- a fault ends the thread and is reported in `fault_vec`; there are no
  interrupts.
- a test may not write a whole VMCS back to memory (VMCLEAR of the
  current VMCS or of an active one): Z3 does not solve the ~100 extra
  writes within 25 minutes. `system_test_vmx` covers that case.

## Limitations

- Memory types are not modeled: no WC, UC or non-temporal semantics. As a
  result, `SFENCE` and `LFENCE` order nothing beyond what TSO already
  orders.
- Split-lock detection is not modeled.
- The system emulator is still single-CPU. The model side of SMP is in
  place (`mp.sail` and locked processor updates). The platform still
  needs:
  - per-CPU local APICs with IPI routing;
  - a shared device model;
  - CPU-count reporting through `fw_cfg`;
  - a scheduler.
- NMIs are delivered as vector 2 through `__check_pending_irq`, so IF
  masks them, and NMI blocking is not modeled.
- In the user-mode emulator, signals are still stubs.
