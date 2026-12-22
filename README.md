# sail-x86

This repo contains a comprehensive formal specification of the x86-64
instruction set written in the
[Sail](https://github.com/rems-project/sail) ISA specification
language, based on the
[Intel Software Developer's Manual](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html)
(SDM) and actual hardware behavior. Our goal is to provide an
authoritative, machine-readable formalization of x86-64 for researchers
and practitioners who need to formally verify software or hardware
targeting the architecture.

## Status

The specification covers the general-purpose, SSE, SSE2, SSE3, SSSE3,
SSE4.1, SSE4.2, AES-NI, AVX/AVX2, AVX-512/EVEX, and x87 FPU
instruction sets, plus the system level: segmentation, paging
(32-bit/PAE/4-level/5-level with EPT), exceptions and interrupts,
real, [virtual-8086](docs/virtual-8086.md) and compatibility modes, SMM,
and VMX virtualization (Linux/KVM
runs as a nested hypervisor on the model's VMX).  SGX, AMX, CET, MPX,
and TSX are out of scope; see docs/x86-64-completeness-checklist.md
for the per-unit inventory.  Memory accesses go through Sail's
concurrency interface, so the model can be run against an x86-TSO
memory model with isla-axiomatic, and the user-mode emulator runs guest
threads in parallel; see [docs/memory-model.md](docs/memory-model.md).

The Sail model can be compiled to C++ using the Sail compiler and serves
as the CPU core in two emulators: a user-mode emulator that runs real
Linux x86-64 binaries (coreutils, Python, Clang), and a system-level
emulator that boots Linux to an interactive shell and SeaBIOS+FreeDOS
to a DOS prompt. The
emulators provide the scaffolding not covered by the ISA specification
itself — memory, peripherals, syscall emulation.

## Building

Prerequisites:

- [Sail](https://github.com/rems-project/sail) 0.20.3+
- GMP (`sudo apt install libgmp-dev`)
- CMake 3.20+
- GCC or Clang with C++23 support

```
mkdir build && cd build
cmake ..
make -j$(nproc)
```

## User-mode emulator

```
./build/usermode-emu/sail-x86-user <elf-binary> [args...]
```

Both statically and dynamically linked x86-64 ELF binaries are
supported. The emulator interprets each instruction through the Sail
model and emulates Linux syscalls.

```
$ ./build/usermode-emu/sail-x86-user /bin/ls /
bin  boot  dev  etc  home  lib  ...
$ ./build/usermode-emu/sail-x86-user /usr/bin/python3 -c "print('hello')"
hello
```

Pass `-d` for a debug trace of each instruction.

## System emulator (Linux boot)

The system emulator loads a bzImage through the kernel's own 16-bit
real-mode setup path and
boots Linux with an initramfs to an interactive serial console.

To download the Linux kernel source, build it with a minimal
configuration, build a BusyBox initramfs, and print the boot command:

```
cd build
make linux
```

This requires `curl`, `busybox-static`, and `fakeroot` in addition to
the standard kernel build tools. The kernel source is downloaded
automatically.

To run the emulator manually:

```
./build/system-emu/sail-x86-system -i initramfs.cpio bzImage
```

You can also build the system emulator with
[sail-llvm](https://github.com/shina-lab/sail-llvm), our LLVM-based
Sail compiler. In [our benchmarks](#paper), sail-llvm compiled this
model about 4x faster than the official Sail compiler, and the
emulator it generated booted Linux to a shell about 20x faster.

After building sail-llvm in `~/sail-llvm`, run
[`./system-emu/build-llvm.sh`](system-emu/build-llvm.sh) to produce
`build/llvm/sail-x86-system`. If you built sail-llvm elsewhere, set
`SAIL_LLVM` to the path of your checkout.

## Testing

```
cd build && ctest -j$(nproc) --output-on-failure
```

## Differences between processors

Where processors or their manuals differ in behaviour that is fixed for
any one processor (CPUID's identity, faults that only one manual
describes, ...), the model has a configuration register like `vendor`
(`model/regs.sail`); the emulators keep its default.  For targets other
than the C/C++ emulators, the externs of `model/extern.sail` that model
the environment (RDTSC, port reads, unknown MSRs, ...) return undefined
values and drop their outputs.

## Project structure

- `model/` — Sail specification (~40 files)
  - Instruction decoder (prefix, ModR/M, opcode maps)
  - Per-instruction semantics (ALU, SSE, AVX, x87, system)
  - Types, registers, memory, flags, floating-point externals
- `usermode-emu/` — user-mode Linux emulator in C++
  - ELF loader, Linux syscall emulation, execution loop
- `system-emu/` — system-level emulator in C++
  - Physical memory, device emulation (UART, PIT, PIC)
  - Paging, interrupt/exception delivery
  - Scripts to build a minimal Linux kernel and initramfs
- `emu-shared/` — code shared between both emulators
- `kvm/` — KVM-based differential tests against real hardware
- `test/` — test programs

## Paper

How the model was built and validated, and how it is used for
machine-code verification, is described in
[sail-x86: Formalizing x86-64 for Full-System Execution and Machine-Code Verification](https://arxiv.org/abs/2611.40606)
by Rui Ueyama and Takahiro Shinagawa.

## Acknowledgement

This work was supported by JST, CREST Grant Number JPMJCR22M3, Japan.
