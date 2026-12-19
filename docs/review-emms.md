# EMMS through ENQCMDS

Intel SDM 093 Vol. 2A has seven headings here. The index has eleven
forms, counting the three address sizes for each enqueue instruction.
AMD APM 4.11 has an EMMS entry in Vol. 5, p. 17 (PDF 4034). The
other six headings have no matching APM instruction entry.

| SDM | Encoding | Indexed forms | Scope |
| --- | --- | --- | --- |
| 3-282 | NP 0F 77 | EMMS | MMX |
| 3-283 | F3 0F 38 FA /r | ENCODEKEY128 r32,r32 | Key Locker unavailable |
| 3-285 | F3 0F 38 FB /r | ENCODEKEY256 r32,r32 | Key Locker unavailable |
| 3-287 | F3 0F 1E FB | ENDBR32 | IBT disabled |
| 3-288 | F3 0F 1E FA | ENDBR64 | IBT disabled |
| 3-289 | F2 0F 38 F8 /r | ENQCMD r16/r32/r64,m512 | ordinary memory |
| 3-292 | F3 0F 38 F8 /r | ENQCMDS r16/r32/r64,m512 | ordinary memory |

## EMMS

In [the 0F decoder](../model/insn_baseline.sail), EMMS empties all
eight x87 tags (FFFFh, abridged FTW = 00h), leaves the register
contents intact and clears TOP. The SDM operation lists only the tag
assignment. APM Vol. 1 pp. 255 and 279 specify data preservation and
the TOP rule for MMX instructions. RFLAGS are unchanged. This model
assumes baseline MMX. A mandatory prefix or LOCK gives #UD, as does
CR0.EM. CR0.TS gives #NM and a pending unmasked x87 exception gives
#MF with CR0.NE set. CR4.OSFXSR is unnecessary.

Starting from FLD1 exposes the TOP change from 7 to 0. The existing
MOVD, EMMS, FXSAVE sequence checks the saved tags and data.
[CR0 tests](../kvm/kvm-tests-cr0.cpp) exercise task switching,
emulation and a 66h prefix. The [pending-exception tests](../kvm/kvm-tests-x87-avx.cpp)
execute EMMS after both masked and unmasked x87 divide by zero.

## ENCODEKEY and ENDBR

[The profile](x86-64-completeness-checklist.md) excludes Key Locker
(§1.20). Both ENCODEKEY instructions require ModR/M.mod = 11,
KEY_LOCKER, AESKLE and CR4.KL. [Legacy SIMD dispatch](../model/insn_dispatch.sail)
rejects these encodings with #UD. The positive paths would consume
XMM0 or XMM1:XMM0, read restrictions from the source GPR and return
attributes in the destination GPR and a handle in XMM0–2 or XMM0–3.
The enabled behavior, including reserved-source #GP, XMM4–6 and
arithmetic flags, is outside this review's execution coverage.

With indirect branch tracking disabled (§1.21), both ENDBR encodings
consume the ModR/M byte and have no architectural effect, including
in the opposite code mode. The 0F 18–1E handler implements this.
LOCK gives #UD. Enabled CET would reset the selected tracker and
SUPPRESS in the matching mode. The profile has no such transition.
See [SDM-62](intel-sdm-issues.md#sdm-62) for the ENDBR32 condition.

## ENQCMD and ENQCMDS

[Dispatch](../model/insn_dispatch.sail) selects F2 or F3 before the
SIMD map. Both commands need CPUID.07H.00H:ECX[29] and a memory
source. LOCK raises #UD. The register-only encodings belong to
USER_MSR, unavailable here. Address size controls both the source
effective address and the width of the GPR supplying the ES offset.
The register is preserved. In 16-bit and 32-bit code the two sizes
are a16 and a32. In 64-bit code they are a64 and a32.

[exec_enqcmd](../model/insn_baseline.sail) checks the feature first.
ENQCMD requires IA32_PASID.Valid and a zero low source dword,
then substitutes the zero-extended 20-bit PASID. ENQCMDS requires
CPL 0 and zero source bits 30–20. Its command preserves bit 31
and the PASID. Violations cause #GP(0). The unaligned 64-byte
source load precedes the command bit checks and store. The ES
destination linear address must be 64-byte aligned. Its translation
checks write access even if the store will be dropped. Existing KVM
cases combine source faults, bad command bits, destination faults
and data breakpoints to check the order used on the test CPU.

No modeled device has an enqueue register (§1.25.11). Ordinary RAM
is unchanged and the instruction reports retry with ZF = 1, clearing
CF, PF, AF, SF and OF while preserving DF. On the Xeon, an odd ES
base and AX = 007Fh gave an aligned destination. AX = 0080h gave
#GP. A source starting 64 bytes before the end of the mapping
completed for ENQCMDS. Moving it one byte higher gave #PF. See
[SDM-63](intel-sdm-issues.md#sdm-63) and
[SDM-64](intel-sdm-issues.md#sdm-64).

The Ryzen lacks ENQCMD and took #UD for both opcodes. The Xeon
executes them even where KVM omits the CPUID bit. The guest's
invalid PASID makes ENQCMD fault before even an unmapped load.
[System model tests](../system-emu/tests/test-basic.cpp) supply a
valid PASID in 40 cases across real mode, 32-bit protected mode
at CPL 0 and 3, and long mode. They check low source bits, faults,
RIP, flags, GPR and PASID preservation and all 64 destination bytes.
The dropped command's payload is checked by reading the handler.
Hardware completion with a valid user PASID, device acceptance,
atomicity and ordering remain untested.

## Differential runs

The hosts were a Ryzen Threadripper 7980X and a Xeon Platinum 8562Y+.
The two new categories in [the miscellaneous tests](../kvm/kvm-tests-misc.cpp)
passed 78/78 cases per host including both initial fills, in long
and compatibility modes.

The first [16-bit runs](../kvm/test-vm86.cpp) exposed four mismatches
per host. The harness started Sail with zero control and tag words.
All eight physical registers appeared occupied and invalid operation
was unmasked. FLD1 left an exception pending and EMMS took #MF,
while the fresh KVM vCPU reached INT3. The test now initializes
both x87 environments to the FNINIT state (FCW = 037Fh, FSW = 0,
full FTW = FFFFh, APM Vol. 2 Table 14-3). The guest sequence remains
FLD1, EMMS, FNSTSW AX. It checks AX, the status word and the tags.
The 36 new 16-bit cases per host passed in protected mode and VM86,
including a16 and a32 enqueue faults at CPL 3. The focused run with
the other x87 cases passed 252/252 per host. No comparison was
removed or relaxed.
