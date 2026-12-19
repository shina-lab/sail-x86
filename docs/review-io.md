# Port input

The [index](instruction-forms.tsv) gives six IN forms and three INS
forms. References below use SDM 093 Vol. 2A and APM 4.11 Vol. 3.
The [dispatch path](../model/insn_dispatch.sail) rejects LOCK with
#UD on all nine forms and leaves the arithmetic flags intact.

## IN

SDM pp. 3-455–456 and APM pp. 188–189 (PDF 1515–1516) agree on
the register, transfer widths and I/O checks.

| Rows | Bytes | Destination | Port |
| --- | --- | --- | --- |
| 1–3 | E4 ib, o16 E5 ib, o32 E5 ib | AL, AX, EAX | zero-extended imm8 |
| 4–6 | EC, o16 ED, o32 ED | AL, AX, EAX | low 16 bits of RDX |

The byte opcode fixes the width. A 64-bit effective operand size
still transfers a dword. The byte and word writes preserve the
remaining bits of RAX. A dword write clears the upper half in
64-bit mode. Outside 64-bit mode the upper half can be undefined.
The [address-width question](intel-sdm-issues.md#sdm-105) concerns
the description of an 8-bit port.

## INS

SDM pp. 3-464–466 and APM pp. 192–193 (PDF 1519–1520) pair the
explicit syntax and short mnemonics in rows 1/4, 2/5 and 3/6.
6C reads a byte, o16 6D a word and o32 6D a dword. DX supplies the
port, the operand size is capped at 32 bits, and the destination is
always ES with DI, EDI or RDI selected by address size. An override
cannot redirect it. See the [index rule](intel-sdm-issues.md#sdm-106)
and [exception question](intel-sdm-issues.md#sdm-107).

Each successful transfer moves the index by its size with the sign
selected by DF. F3 repeats by CX, ECX or RCX as specified by SDM
Vol. 2B pp. 4-563–564 rows 1–3. The count changes only after a
successful transfer. The destination access uses the normal segment,
canonical-address, alignment and paging checks. A port read can
precede a fault on the store (SDM p. 3-465). A [difference for
faulting REP INS](#open-kvm-difference) remains open.

## Permissions and virtualization

[The permission check](../model/vm86.sail) consults the TSS bitmap
in virtual-8086 mode and when CPL exceeds IOPL in protected modes.
It checks the TSS limit, reads the map as supervisor and checks one
bit per port byte, including a field that straddles map bytes.
A denied access raises #GP(0). Map access can itself fault.

The [VMX path](../model/vmx.sail) lacked immediate, string and repeat
bits in exit qualifications. Its bitmap loop also dropped a carry
out of the port number and interception bypassed a denied TSS
access. The corresponding OUT and OUTS forms shared these issues.
SDM Vol. 3C revision 090 §§27.6.4, 28.1.1, 28.1.3 and Table 30-5
specify the corrections. An operation spanning FFFFh and 0000h exits
with bitmap interception enabled. A TSS permission denial precedes
an I/O exit. A string data fault follows it. The new form selection
depends on instruction encoding. [VMX regressions](../system-emu/tests/test-vmx.cpp)
check the qualification, instruction length, saved guest RIP,
priority and wrapping ports in the system model.

## Coverage

Both the Threadripper 7980X and Xeon Platinum 8562Y+ passed 106
[Port input](../kvm/kvm-tests-misc.cpp) and 64
[System I/O](../kvm/kvm-tests-system.cpp) cases in focused KVM runs.
The new cases exercise all widths in 64-bit and 32-bit compatibility
mode, immediate FFh, nonzero bits above DX, a segment override,
DF in both directions, zero CX with a nonzero ECX, addr32 and REX.W,
LOCK, #GP and #PF. All port log entries, saved registers and defined
flags are compared. These KVM cases run at CPL 0.

[Additional 16-bit tests](../kvm/test-vm86.cpp) in protected and
virtual-8086 modes passed 44 cases per host. These exercise every
IN width with both encodings, REP INS at all widths and a denied
word transfer spanning two permission-map bytes. They compare
registers, memory and interrupt frames. Only the main KVM harness
compares port logs. Real mode, ring-3 #AC, hardware VMX interception
and asynchronous interruption remain untested. There is no symbolic
proof for this group.

## Open KVM difference

In a separate fault probe **360 of 396 cases failed on each host**.
The AMD host ran Linux 7.2.11-4.fastload.generic and the Intel host
ran 6.8.0-147-generic. Each reported 356 port-log differences and 32
cases with different RCX and RDI, with 28 cases in both groups.
These results are separate from the passing CTest cases.

Two small reproductions use DX = 80h, DF = 0 and paging enabled in
the differential harness. The guest map ends at 200000h. Both
paths fault on a write to 200000h with #PF error code 2.

| Encoding | Initial RCX | Initial RDI | KVM reads | Sail reads | Saved RCX and RDI |
| --- | --- | --- | --- | --- | --- |
| F3 6C | 7 | 200000h | 7 | 1 | both 7, 200000h |
| F3 66 6D | 3 | 1FFFFEh | 2 | 2 | KVM 3, 1FFFFEh and Sail 2, 200000h |

To rerun these two probes, insert the following cases into
`add_misc_instruction_tests`, rebuild the KVM harness and run it
with `KVM_FILTERS='REP INS probe'`. The unmodified comparison
reports failures.

```cpp
tests.push_back({.name = "first store", .category = "REP INS probe",
                 .code = {0xF3, 0x6C},
                 .initial = {.rcx = 7, .rdx = 0x80, .rdi = GUEST_MEM_SIZE},
                 .expect_fault = true, .expected_vector = 14, .enable_paging = true});
tests.push_back({.name = "second store", .category = "REP INS probe",
                 .code = {0xF3, 0x66, 0x6D},
                 .initial = {.rcx = 3, .rdx = 0x80, .rdi = GUEST_MEM_SIZE - 2},
                 .expect_fault = true, .expected_vector = 14, .enable_paging = true});
```

The full probe used both initial fills, all three element sizes,
both guest modes and both directions. With count 7 it varied RDI
over offsets 0, 1, 2, 3, 4, 7, 16, 31 and 4092–4095 in the first
unmapped page. At offset 2048 it tried counts 3 and 1025. Forward
transfers also started 1, 2, 3 or 5 elements below the page with
two more elements than fit. The 64-bit runs also tried count 4 at
0100000000000400h.

Linux `arch/x86/kvm/emulate.c`, `pio_in_emulated`, and
`arch/x86/kvm/kvm_emulate.h`, `struct read_cache`, at commit
`50d05c7c76c9` explain the pattern. KVM requests a batch before
writing memory. The batch is bounded by the count, 1024 bytes
divided by element size and a page-offset term measured in bytes.
That last bound is the page offset for DF = 1 and 4096 minus the
offset for DF = 0. A zero bound becomes one. The large-count probe
observed exactly 1024, 512 and 256 reads at the three widths.

For forward REP INS, KVM groups the destination write and advances
the index and count after that write. A group spanning 200000h can
therefore leave the registers at the start of the group. Sail
performs one port read and one store per iteration. The harness
retains the complete log and register comparison. The model keeps
the per-element semantics while the guest-specific restart behavior
remains unresolved.
