# Selector stores, SMSW, STTILECFG and STUI

Reviewed the eleven indexed forms in Intel SDM 093 Vol. 2B
pp. 4-657–660 and 4-680–684. AMD APM 4.11 Vol. 3 pp. 477–479
and 484 lists the selector and machine status forms. STTILECFG
and STUI are Intel extensions.

## SLDT and STR

[Group 6](../model/insn_baseline.sail) selects SLDT at 0F 00 /0
and STR at /1. Both read the visible selector, including the RPL.
Neither consults the descriptor again. The 16-, 32- and 64-bit
register forms zero-extend the selector to the operand size. A
16-bit write preserves the rest of the register. A dword write in
64-bit mode clears the high dword. REX.B extends r/m, and REX.W
selects the qword. See [SDM-321](intel-sdm-issues.md#sdm-321)
and [SDM-322](intel-sdm-issues.md#sdm-322).

Sail passed the word-sized LDTR or TR directly to the polymorphic
writer, so every register write used 16 bits. With the original
RAX set to 89ABCDEF12345678h and TR to 18h, STR EAX left
89ABCDEF12340018h in RAX. Both processors returned 18h. The
corrected path uses the operand size for registers and always
writes one word to memory.

## SMSW

0F 01 /4 stores CR0. Register writes take the low 16, 32 or 64
bits at the selected size. Memory receives exactly 16 bits. In
non-64-bit mode the SDM leaves bits 31:16 of a dword result
undefined, while APM Vol. 3 p. 479 specifies all 32. Both hosts
copied CR0.PG into bit 31 of EAX, including in VM86. Sail uses
`undefined` for those 16 bits on Intel and copies them from CR0
on AMD. See [SDM-323](intel-sdm-issues.md#sdm-323).

The KVM comparison excludes only bits 31:16 of the written
register on Intel after a completed SMSW r32 outside 64-bit mode.
In a separate comparison check using `f9a0035`, flipping these
bits in the model output passed on Intel and failed on AMD.
Flipping a low bit, a bit in another GPR or a destination bit on
LOCK #UD or UMIP #GP failed on both hosts. Changing bit 31 in
64-bit mode also failed on both.

## Privilege and faults

All three instructions preserve flags. LOCK gives #UD. Real mode
and VM86 reject SLDT and STR. SMSW is recognized in both. The
model previously omitted CR4.UMIP on these paths. With UMIP set,
a valid instruction at CPL3 gives #GP(0) before a destination
fault. In protected 16-bit code, SS:FFFF would otherwise give #SS,
while the final word at SS:FFFE succeeds. For the invalid group 6
forms in VM86, #UD still wins. CPUID does not advertise UMIP in
Sail. The [16-bit tests](../kvm/test-vm86.cpp) set CR4 directly
when KVM supports UMIP.

The [system tests](../kvm/kvm-tests-system.cpp) use both register
fills in 64-bit and compatibility modes. Memory cases include an
unaligned word between guard bytes, the last mapped word and a word
crossing a page boundary. In 64-bit mode a noncanonical DS address
gives #GP and a noncanonical SS address gives #SS. A preceding LLDT
or LTR exposes selectors with RPL 3. With the initial model both
Threadripper 7980X and Xeon Platinum 8562Y+ disagreed in 42 of 250
System store cases and 38 of 128 protected 16-bit and VM86 cases.
Of the 80 differences per host, 42 were selector widths, six were
SMSW high words and 32 were UMIP. The six Intel high-word
differences fall within the SDM's undefined range.

With the regenerated model at `f9a0035`, both hosts passed all 250
and 128 cases respectively. For each fill, iced-x86 decoded both
register and memory cases for all nine indexed keys in 64-bit mode
and all six applicable keys in compatibility mode.

An additional real-mode KVM probe against `f9a0035` passed 148
cases per host. It checked the vector, EAX, arithmetic flags and
memory around the segment limit. The 144 group 6 and 7 cases used
both address and operand sizes, both fills, register, DS and SS
destinations, offsets FFFE and FFFF and a locked SS form. The
other four cases checked that STUI and STTILECFG raised #UD.

With `0a867ac9` and the vendor-specific SMSW result, both hosts
passed 406 tests matching the System store prefix, including 258
in that category, 128 protected 16-bit and VM86 cases, and all
148 real-mode cases. The real-mode comparison also excludes
bits 31:16 on a completed Intel SMSW r32.

## VMX

SDM Vol. 3C §§27.6.6, 28.1 and 28.3 and Table 30-3 specify
the guest/host mask and read shadow. See
[SDM-324](intel-sdm-issues.md#sdm-324). In a VMX guest SMSW
first applies the same shadow as MOV from CR0. It then selects
the destination width. A [guest test](../system-emu/tests/test-vmx.cpp)
exercises AX, EBX, RCX and an m16 destination with REX.W. Before
the fix, AX read 0031h from the underlying CR0 in place of the
shadowed 0033h. The 23 VMX tests at `f9a0035`, including the new
SMSW case, passed on both hosts.

The same audit found that LMSW and CLTS modified host-owned bits.
MOV to CR0 or CR4 compared those bits with the actual register.
[VMX controls](../model/vmx.sail) now compare requested writes
with the read shadow. A difference causes an exit. An allowed
write retains the host-owned bits. A request to clear PE with
LMSW is ignored. A fault reading an LMSW operand precedes the
conditional exit. The guest tests check the exit qualification,
linear address for m16, fixed-bit faults and that MOV from CR3
honors CR3-store exiting independently of CR3-load exiting.

The first run with `0a867ac9` passed 27 of 28 VMX tests on each
host. The non-exiting CR3 load installed an empty page table in
the test, so the following CPUID fetch faulted. Sharing the PDPT
between the original and alternate PML4 restored the mapping.
All 28 tests then passed on both hosts, including an Intel
compatibility-mode guest checking the defined bits of SMSW AX
and SMSW EBX after the read shadow is applied.

These VMX cases use Sail guests. Nested hardware execution,
nonzero CR3-target counts and descriptor-table exiting are outside
this run. IA32_VMX_MISC reports zero CR3 targets and the secondary
control for descriptor-table exiting is absent from the modeled
capability MSR.

## STTILECFG

The single memory form VEX.128.66.0F38.W0 49 /0 requires 64-bit
mode, AMX-TILE, CR4.OSXSAVE and XCR0[18:17]=11b. AMX-E2 requires
encoded vvvv=1111b and rejects prefixes before VEX (Vol. 2A
Table 2-67). [The AMX handler](../model/insn_amx.sail) builds a
zero-initialized 64-byte image. For palette 1 it fills palette and
start row at bytes 0–1, eight column widths at 16–31 and eight row
counts at 48–55. All reserved bytes are zero. With no configured
tiles the entire image is zero. TILECFG, TILEDATA and flags survive
the store. Disabling TILEDATA via XFD still permits STTILECFG.

On the Xeon, [AMX tests](../kvm/kvm-tests-amx.cpp) cover both
palettes, guard bytes, start row 255, mixed shapes, preservation of
nonzero tile data, noncanonical addresses, invalid encodings and
a page split after 1, 16, 32, 48 or 63 writable bytes. Each split
gave #PF with no partial store. A focused run including existing
cases named for STTILECFG passed 68 comparisons on Intel. The four
disabled cases passed on AMD as well. At `f9a0035` both hosts
again passed the four disabled cases and Intel passed 42 cases
in the dedicated AMX STTILECFG group. Only Intel ran enabled AMX.
TSX aborts and other palettes were outside this run.

## STUI

F3 0F 01 EF sets UIF without the one-instruction delay of STI.
It has no operands or RFLAGS result. The [disabled UINTR
profile](x86-64-completeness-checklist.md#12510-uintr-user-interrupts)
does not implement UIF or user interrupt delivery. [Group 7](../model/insn_baseline.sail)
recognizes F3 before WRPKRU and raises #UD. Both hosts confirmed
#UD in the four tested modes, including locked forms in 32-bit
and 64-bit code. Enabled STUI, enclave execution and transaction
abort behavior remain outside scope.

CPL1–2 and CPL3 #AC were not tested. Sail does not implement #AC.
