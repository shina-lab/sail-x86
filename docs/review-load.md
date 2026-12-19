# SIMD loads, tile configuration, fences, LOADIWKEY and MONITOR

Checked SDM 093 Vol. 2A pp. 3-537–539, 3-544–546, 3-552 and
3-562–564, Vol. 2B pp. 4-15, 4-26–27 and 4-628, and AMD APM 4.11
Vol. 4 pp. 248–251 and Vol. 3 pp. 221, 237, 338 and 424–425.
The APM has no matching LDTILECFG or LOADIWKEY entries.

## LDDQU and LDMXCSR

* F2 0F F0 loads 16 bytes into XMM while preserving the upper
  register. VEX.F2.0F.WIG F0 loads 16 or 32 bytes and clears above
  VL. Both [SSE3](../model/insn_sse_int.sail) and [AVX](../model/insn_vex_int.sail)
  require memory. The unaligned read is permitted by the LDDQU
  exception in Table 2-21. The APM p. 249 reference to writing a
  read-only segment is inapplicable to this load. Neither version
  changes MXCSR or flags.
* NP 0F AE /2 and VEX.LZ.0F.WIG AE /2 load four bytes into MXCSR.
  Both [Group 15](../model/insn_baseline.sail) and the [VEX decoder](../model/insn_vex_dispatch.sail)
  call [load_mxcsr](../model/insn_xsave.sail), which checks reserved
  bits before changing any state. The default mask when MXCSR_MASK
  is zero is FFBFh. The actual masks were 2FFFFh on Threadripper
  and FFFFh on Xeon. Loading all allowed bits succeeds and setting
  bit 31 raises #GP(0). RFLAGS are unchanged. Loading an unmasked
  sticky exception flag does not deliver an exception until a
  subsequent operation reports it again. See [SDM-118](intel-sdm-issues.md#sdm-118).
* Both legacy instructions require CR4.OSFXSR=1 and CR0.EM=0.
  Both VEX forms require CR4.OSXSAVE=1 and encoded vvvv=1111b.
  VLDDQU requires XCR0[2:1]=11b. The Xeon applies that check to
  VLDMXCSR as well. Zen 4 executes [VLDMXCSR and VSTMXCSR](review-st.md)
  even with XCR0=1. TS raises #NM before a data read. [CR0 tests](../kvm/kvm-tests-cr0.cpp)
  also cover the Zen 4 exception to Table 2-22. VLDMXCSR on this
  CPU checks EM like LDMXCSR. The Xeon ignores EM for VLDMXCSR.

The [SIMD loads tests](../kvm/kvm-tests-misc.cpp) include a split
cache line, the last mapped byte, #PF one byte beyond it and #UD
for register forms, LOCK and invalid vvvv. The [16-bit tests](../kvm/test-vm86.cpp)
end [DI] operands at FFFFh and one byte later. VM86 rejects VEX
before checking that limit. The model has no CPL3 #AC, optional
extra LDDQU fetches or atomicity guarantee across cache lines.

## LDTILECFG

The [AMX decoder](../model/insn_amx.sail) distinguishes the memory
form VEX.128.NP.0F38.W0 49 /0 from TILERELEASE (C0h). It requires
64-bit mode, AMX-TILE, OSXSAVE, XCR0[18:17]=11b and vvvv=1111b.
AMX-E1 (Table 2-67) has no #AC or TS check. XFD disabling TILEDATA
does not prevent LDTILECFG.

The decoder reads a full 64-byte image before validating it. Palette
zero initializes both state components. Palette one stores start_row
and all eight pairs of row and column counts. Each pair is either
zero or in 1–16 rows and 1–64 bytes per row. A successful load
clears all tile data and preserves RFLAGS. [AMX tests](../kvm/kvm-tests-amx.cpp)
on Xeon cover an unaligned load with start_row=255, a page split,
invalid shapes, reserved bytes and an invalid replacement after
loading nonzero tile data. The latter raises #GP(0) and preserves
the old configuration and data. See [SDM-119](intel-sdm-issues.md#sdm-119).
Both hosts reject the instruction with tile state disabled. Only
Xeon ran enabled AMX. TSX aborts and other palettes remain untested.

## LFENCE, MFENCE and fence aliases

[Group 15](../model/insn_baseline.sail) handles NP 0F AE with
mod=11b and extension /5, /6 or /7 as LFENCE, MFENCE or SFENCE.
The three SDM entries explicitly ignore r/m. The APM gives only
E8h, F0h and F8h. All 21 additional rows in the supplement behaved
like the canonical encodings. All 24 preserve flags and registers.
The tests include LOCK rejection for the first and last value of
each group. LFENCE and MFENCE require SSE2. SFENCE requires SSE
or the AMD MMX extensions. These baseline features are fixed here.

LFENCE orders loads. Intel also specifies local execution ordering
and AMD describes dispatch serialization as a feature or setting.
MFENCE orders previous loads and stores before later loads and
stores. The APM calls it serializing. Intel says it does not serialize
the instruction stream. In the sequential model the operations have no
additional state effect. The tests check decoding and visible state.
They cannot establish ordering across cores, speculative execution
or interactions with device memory.

## LOADIWKEY

[Key Locker is outside this profile](x86-64-completeness-checklist.md#120-key-locker).
The F3 0F 38 DC register encoding fails the [mandatory prefix check](../model/insn_dispatch.sail)
for the AES opcode shared with 66h. With CPUID.07H:ECX[23] and
CR4.KL clear, both guests took #UD in 64-bit, compatibility, 16-bit
protected and VM86 code. The enabled instruction would consume the
two explicit XMM sources, XMM0 and EAX, update internal key state,
report success or entropy failure in ZF and clear the other arithmetic
flags. The model lacks that state and the enabled path, including
its privilege, EAX and optional feature checks.

## MONITOR

The three forms use 0F 01 C8. Address size selects DS:AX, DS:EAX
or DS:RAX with segment override allowed. ECX requests extensions
and EDX supplies hints. With monitoring enabled the address needs
byte-read checks, including #GP, #SS and #PF, before arming the
range. RFLAGS are preserved. Intel requires CPL0 and AMD describes
an optional user-mode enable. See [SDM-120](intel-sdm-issues.md#sdm-120).
[MONITOR and MWAIT are outside the target](x86-64-completeness-checklist.md).
[Group 7](../model/insn_baseline.sail) rejects C8h and C9h as
register forms of SIDT, giving #UD. The model has no MONITOR state.

Both KVM guests report CPUID.01H:ECX[3]=0. A separate CPL0 probe
used 0F 01 C8 with and without 67h in 64-bit and compatibility
code. It compared both fills against the unchanged Sail #UD path.
**Default KVM disagreed in 16 of 24 MONITOR cases on each host.**
The following results include a second VM with the Linux compatibility
behavior for MONITOR and MWAIT disabled.

| Input | Cases | AMD default | Intel default | AMD quirk off | Intel quirk off |
| --- | ---: | --- | --- | --- | --- |
| MONITOR, ECX=0 | 8 | completed | completed | #UD | #UD |
| MONITOR, ECX=1 | 8 | #GP(0) | completed | #GP(0) | #UD |
| LOCK MONITOR | 8 | #UD | #UD | #UD | #UD |
| MWAIT, EAX=ECX=0 | 4 | completed | completed | #UD | #UD |

Linux documents the NOP emulation under KVM_CAP_DISABLE_QUIRKS2
in Documentation/virt/kvm/api.rst. Even with the quirk disabled,
**all eight AMD ECX=1 cases still disagree**. The guest result
does not establish priority on bare hardware with MONITOR disabled.
With a 16-bit user code segment or VM86, both address sizes produced
#UD for ECX=EDX=0 in both VM configurations.

To reproduce the CPL0 probe in a separate build, add the following
cases to `add_misc_instruction_tests` and select `KVM_FILTERS=MONITOR`
or `KVM_FILTERS=MWAIT`. Each address points into mapped guest RAM.

```cpp
for (bool compat : {false, true}) for (bool addr : {false, true}) {
  for (int kind : {0, 1, 2}) {
    TestCase tc;
    tc.name = std::format("compat={} 67h={} kind={}", compat, addr, kind);
    tc.category = "MONITOR";
    tc.compat_mode = compat;
    tc.initial = {.rax = compat && addr ? 0x4000ULL : DATA_ADDR,
                  .rcx = u64(kind == 1), .rdx = 0};
    if (addr) tc.code.push_back(0x67);
    if (kind == 2) tc.code.push_back(0xf0);
    tc.code.insert(tc.code.end(), {0x0f, 1, 0xc8});
    tc.expect_fault = true;
    tc.expected_vector = 6;
    tests.push_back(tc);
  }
  if (!addr)
    tests.push_back({.name = "mwait", .category = "MWAIT", .code = {0x0f, 1, 0xc9},
                     .initial = {.rax = 0, .rcx = 0}, .expect_fault = true,
                     .expected_vector = 6, .compat_mode = compat});
}
```

For the second VM only, issue this request after KVM_CREATE_VM and
before KVM_CREATE_VCPU in the probe copy of `kvm-harness.cpp`.

```cpp
kvm_enable_cap cap{};
cap.cap = KVM_CAP_DISABLE_QUIRKS2;
cap.args[0] = KVM_X86_QUIRK_MWAIT_NEVER_UD_FAULTS;
if (ioctl(vm_fd, KVM_ENABLE_CAP, &cap) < 0) return false;
```

## Test runs

The standard harness keeps the default KVM behavior. On Threadripper
7980X and Xeon Platinum 8562Y+, SIMD loads (160), Fence aliases (114),
Fences (6) and LDMXCSR (8) all passed. Xeon also passed AMX config
(34), AMX faults (114) and AMX XFD (54). The independent probe above
uses the same comparison and reports the differences separately.

Each host passed all 3,490 cases in the 16-bit runner, including
148 cases for this review. An initial run against an older model
had 88 BOUND and far-pointer mismatches per host. They disappeared
after relinking with the updated system model.
