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
compares port logs. Real mode, hardware VMX interception and
asynchronous interruption remain untested. See the [ring-3 #AC
checks](#string-io-alignment) below. There is no symbolic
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

The [independent probe](../kvm/probe-rep-io.cpp) uses the normal
differential harness and returns failure on any difference. The two
commands after the build select the rows above with both register
fills. Each gave two failures in two comparisons on each host with
the model at `a7467429`.

```sh
cmake --build build --target kvm_rep_io_probe
build/kvm/kvm_rep_io_probe --category='REP INS probe' --slice=0/198
build/kvm/kvm_rep_io_probe --category='REP INS probe' --slice=33/198
```

Running `build/kvm/kvm_rep_io_probe` without filters includes the
[OUTS controls](review-out.md#outs) and automatic encoding variants.
These are separate from the CTest counts. Results per host were
identical on the Threadripper and the Xeon.

| Category | Passed | Failed |
| --- | ---: | ---: |
| REP INS probe | 36 | 360 |
| REP OUTS probe | 396 | 0 |
| SS probe | 64 | 0 |
| Segment order probe | 256 | 0 |
| All generated variants | 1,158 | 16 |

The additional 16 failures were all REP INS prefix variants at
200000h. They differed in the port log. The harness still compares
the complete log, registers, fault frames and all three memory
pages. No failed comparison is counted as a pass.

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

An instrumented run recorded `run->io.count` once per input exit.
The batch formula predicted all 412 exits for the 396 REP INS
cases on each host. For byte transfers starting in the mapped
page, the first batch fits exactly and another input exit precedes
the fault. For wider elements the offset bound can authorize more
bytes than fit.

### A stored word with the old count and index

For F3 66 6D at RDI = 1FFFFEh, KVM requests two **words** with
two **bytes** left in the page. Both KVM and Sail stored 8080h at
1FFFFEh before the fault. The last four bytes were 00 00 80 80 on
both sides, starting from a zeroed page. The saved RCX and RDI
therefore differ even when memory and both port logs match.

Three steps in Linux `50d05c7c76c9` explain the result.

1. For DF clear, `pio_in_emulated` in `arch/x86/kvm/emulate.c`
   creates one OP_MEM_STR destination for the whole batch.
   `writeback` passes its byte length to `segmented_write`.
2. `emulator_read_write` in `arch/x86/kvm/x86.c` splits the write
   at the page boundary. It writes the first part before attempting
   the second, which faults.
3. The fault exits the writeback path in `emulate.c` before
   `string_addr_inc` or the RCX decrement. KVM keeps the index and
   count from the start of the batch.

SDM Vol. 2A p. 3-465 and Vol. 2B p. 4-564 permit a port read
without a corresponding store on a write fault. The latter page
also places the index at the next element and the count after the
last successful iteration. APM Vol. 3 p. 192 describes storing
one element and then adjusting the index. Neither specifies
Linux's read-ahead size. The [Sail loop](../model/insn_dispatch.sail)
keeps per-element progress. The difference with KVM remains open.

The [direct restart test](../system-emu/tests/test-basic.cpp)
`rep_ins_restart` covers byte, word and dword transfers with a
fault on the first or second store. It checks #PF(2), CR2, RIP,
RCX, RDI and memory, maps the page and resumes at the saved RIP.
A sentinel detects replay of an already completed store. All six
cases passed on both hosts. This checks Sail against the restart
rule independently of KVM. It does not measure physical port I/O.

## Third pass

### String I/O alignment

SDM Vol. 2A pp. 3-465–466, Vol. 2B pp. 4-175–176 and APM
Vol. 3 pp. 193, 279 specify #AC(0) for an unaligned INS
destination or OUTS source with alignment checking enabled.
SDM Vol. 3A Table 7-7 requires 2-byte alignment for a word
and 4-byte alignment for a dword. The old handlers went through
the ordinary memory helpers, which skipped this check.

[Both handlers](../model/insn_dispatch.sail) now apply the
existing alignment check to the linear address at CPL 3 with
CR0.AM and RFLAGS.AC set. Permission and segment checks precede
#AC. INS can still read the port before a store fault. OUTS
checks the entire source before writing the port. A zero repeat
count skips the memory reference. The [system test](../system-emu/tests/test-basic.cpp)
`string_io_alignment` failed on the old model and passed after
the change. It checks the saved IP, count, index, CR2, memory
and PCI address register, plus controls for CPL, AM and AC.

The [16-bit monitor](../kvm/test-vm86.cpp) has two independent
commands. Run them from the build directory.

```sh
kvm/kvm_vm86 --model-only --io-ac
kvm/kvm_vm86 --io-ac
```

The port is E0h. Both protected mode (IOPL 0) and virtual-8086
mode (IOPL 3) allow all four port bytes. The test varies INS and
OUTS, all three widths, unprefixed and REP with CX = 1, both
initial register fills and both AC values with AM set. ES and DS
have base 30000h and limit FFFFh. The offsets are 1, 2, 4, FFFh,
1001h and FFFFh with the page at 31000h absent.

| Result on each host | Cases | Sail | KVM |
|---|---:|---|---|
| Agreed | 448 | Same frame, registers and memory | Same |
| AC set, unaligned and mapped | 48 | #AC(0) | Completed |
| AC set, unaligned and page missing | 64 | #AC(0) | #PF |
| AC clear, split INS store at FFFh | 16 | #PF(6), no store | #PF(6), first byte stored |

The model-only check passed 576/576. The direct comparison
returned status 1 on both hosts, with the same 128 failures
when checking VM reuse. The 16 split stores left 00h in Sail
and FFh in KVM at 30FFFh. Both sides reported CR2 = 31000h.
This can occur on a single word or dword even without REP.

### Separating interception from alignment

In an instrumented run the 48 mapped differences all reached
KVM_EXIT_IO. So did all 32 faulting INS cases with AC set.
The other 32 AC-enabled page faults were OUTS source reads and
never reached a userspace output exit. With guest port 80h and
no REP, the 72 mapped cases at offsets 1, 2 and 4 also all
reached KVM_EXIT_IO. No host port was accessed. Of these 144
port-80h comparisons including faulting addresses, 56 had the
same exception differences and 12 aligned word or dword reads
differed in data. The monitor returns FFh for every port byte.
The system model has DMA page registers at 81h through 83h.
All 68 differences were counted as failures.

Replacing the unprefixed instructions with ordinary MOV loads
and stores kept the same addresses, widths and privilege.
Both KVM guests raised #AC on all 56 unaligned cases within
the segment, including 32 with an absent page. Sail's ordinary
MOV originally completed 24 and raised #PF on 32. The remaining
88 comparisons agreed, including #GP at FFFFh for a word or
dword. The [scalar MOV fix](review-mov.md#scalar-alignment-checks)
brought all 144 into agreement on both hosts. Repeating the
string I/O comparisons still gave the same 128 differences at
E0h and 68 at 80h.

The string I/O fix uses this observed ordering. SDM Vol. 3A
§7.9 excludes faults during execution from Table 7-2, and APM
Vol. 2 Table 8-9 groups data #PF and #AC at priority 7. The
order for physical string I/O without interception is unverified.

### TSS limits and permission bits

SDM Vol. 1 §20.5.2 and APM Vol. 2 pp. 377–378 describe the
two-byte read and the final FFh byte. Two independent 16-bit
sweeps used the same modes, IOPLs and initial fills as above.

* For INS, 456/456 comparisons agreed on each host. Ports E5h,
  E7h, FFFCh, FFFDh and FFFFh covered the three widths, a TSS
  limit before, at and after the first map byte, denial in the
  next byte and map bases DFFFh, E000h and FFFFh. At E7h a
  separate layout put the second map byte on the absent page
  at B000h. Even a byte transfer and a denied first bit gave
  a supervisor #PF when the pair fit the TSS. A short limit
  gave #GP(0) first. Totals were 228 completions, 204 #GP and
  24 #PF. Both guests could read beyond TSS offset FFFFh when
  the limit allowed it. The last two bases exceed the APM's
  stated DFFFh bound for a full map. These are diagnostic cases.
* At E5h, E6h, E7h and FFFCh, an INS and OUTS sweep set each
  bit in the field in turn, then tried its immediate neighbors.
  All 416 comparisons agreed on each host, with 192 completions
  and 224 #GP(0) faults. The final FFh byte stayed set.

### Restart and regression results

An independent extension of `rep_ins_restart` passed all 36
cases on both hosts. It varied width, DF, address size and
whether zero or one element completed before #PF(2). The
boundary was 400000h. In compatibility mode ES:8000h mapped to
the boundary with 16-bit addressing. Long mode used 32- and
64-bit addressing. The test seeded bits above CX and DI or ECX
and EDI, checked CR2 and the saved count and index, then mapped
the missing page and resumed from the same RIP. A sentinel in
the previously mapped page detected replay in either direction.

Both hosts passed the 181 system tests in `system_test_basic`
and the focused KVM groups Port input (106), Port output (130)
and System I/O (64). The independent REP INS probe still failed
360 of 396 comparisons on each host. REP OUTS (396), SS (64)
and segment order (256) passed. The direct differences above
remain outside CTest.
