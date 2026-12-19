# Descriptor queries and privileged loads

This review covers 37 [indexed forms](instruction-forms.tsv). Page
numbers below refer to SDM 093 Vol. 2A and APM 4.11 Vol. 3. The
[one-byte decoder](../model/insn_dispatch.sail) handles C4 and C5.
The other forms use the [0F decoder](../model/insn_baseline.sail).
LOCK raises #UD. Only the two queries change arithmetic flags.

## LAR and LSL

SDM pp. 3-533–535 and 3-573–575, APM pp. 411–412 and 420–421.
The three rows of each instruction use 0F 02 /r or 0F 03 /r with
16-, 32- or 64-bit destinations. The selector always comes from a
word, even with a wider register or a memory operand ending at a
page boundary. Real and virtual-8086 modes raise #UD.

A null selector, unavailable LDT, short table, invalid type or
insufficient privilege leaves the destination unchanged and clears
ZF. Conforming code bypasses the CPL and RPL tests. Otherwise both
must be at most DPL. Presence is irrelevant. Success sets ZF.
A word result preserves the upper bits. Wider results zero-extend
from 32 bits. A fault during lookup restores flags via
[the instruction step](../model/fetch_execute.sail).

* LAR returns FF00h-masked access rights for a word. Wider AMD
  results use the APM mask 00FFFF00h on the high descriptor dword.
  Intel leaves bits 19 through 16 undefined (SDM Vol. 2A p. 3-533).
  Both tested CPUs returned the descriptor bits. Sail uses
  `undefined` for the four bits on Intel. The
  [KVM comparison](../kvm/kvm-harness.cpp) omits them only when
  both runs complete with ZF set and the
  [decoded destination](../kvm/kvm-variants.cpp) is 32 or 64 bits.
  Failed queries, faults, word writes, AMD results and LSL have no
  such omission. See [SDM-122](intel-sdm-issues.md#sdm-122).
* LSL returns the 20-bit limit, shifting left 12 and filling the
  low 12 bits with ones when G is set. Truncation follows scaling.
  See [SDM-128](intel-sdm-issues.md#sdm-128). APM p. 420 refers to
  LAR in the LSL type test. Its own table excludes gates, matching
  the SDM and both CPUs.

The old code missed valid legacy types and checked too little of
the long system descriptors. Both instructions accept all code and
data types. The system types below follow Tables 3-55 and 3-59.

| Query | Legacy protected | IA-32e |
| --- | --- | --- |
| LAR | 1, 2, 3, 4, 5, 9, B, C | 2, 9, B, C |
| LSL | 1, 2, 3, 9, B | 2, 9, B |

In 64-bit mode an accepted system type needs 16 bytes and bits
12 through 8 of the final dword clear. The same applies to a call
gate in compatibility mode. For an LDT or TSS in compatibility mode
the Threadripper reads the second half but ignores its type, while
the Xeon needs only the first half. A data breakpoint confirms the
difference. A failing privilege check prevents the second read.

## LDS LES LFS LGS and LSS

SDM pp. 3-540–543 and APM pp. 216–217. Rows 1–2 and 6–7 encode LDS
(C5) and LES (C4) outside 64-bit mode with 16- and 32-bit offsets.
The decoder distinguishes the memory ModRM from a VEX prefix.
Rows 3–5, 8–10 and 11–13 encode LSS, LFS and LGS with 0F B2,
0F B4 and 0F B5. Register sources raise #UD. For REX.W the Xeon
loads an eight-byte offset as described in the SDM. The APM excludes
64-bit offsets. The Threadripper consumes a dword and clears the
high half of the destination.

[The memory helpers](../model/mem.sail) read the offset and then
the selector, wrapping the second address at the address size before
adding the segment base. A fault leaves the destination intact.
A 16-bit offset writes only the low word. In real and VM86 modes
the segment base follows the selector shifted left four bits.

In protected modes SS requires writable data with RPL and DPL both
equal to CPL. Other segments accept data or readable code, with
privilege checks except for conforming code. Invalid selectors
raise #GP. Absent descriptors raise #SS for SS or #NP otherwise.
The Accessed update precedes the segment cache write. See
[SDM-123](intel-sdm-issues.md#sdm-123).

A null SS is invalid outside 64-bit mode or at CPL 3. At CPL 0
and selectors 1 through 3 the Xeon raises #GP(0) and the
Threadripper succeeds, as for MOV SS. A null FS or GS invalidates
the cache. With the old base set to 132451234h and GDT entry zero
containing a base of 1234h, RDFSBASE and RDGSBASE read zero on both
CPUs after LFS, LGS or MOV. Reading GDT entry zero for a null
selector previously gave a spurious 1234h.

## LGDT and LIDT

SDM pp. 3-553–555 and APM pp. 413–416. The six forms are 0F 01 /2
and /3 with memory operands. Register encodings belong to other
Group 7 instructions or raise #UD. CPL above zero raises #GP(0).
The limit occupies the first word. The next four bytes provide the
legacy base, truncated to 24 bits with operand size 16. Even in
that case an unmapped sixth byte faults. In 64-bit mode the base
occupies eight bytes, including with 66h.

The new base must be canonical at the supported linear width.
Both 57-bit machines accept 0001000000000000h and reject
0100000000000000h with CR4.LA57 clear. This check precedes the
table register update. See [SDM-124](intel-sdm-issues.md#sdm-124).

As for far pointers, the second field address wraps independently.
With 67h and FS mapping FFFFFFFEh to the data page, both CPUs read
the base at FS offset zero. The related SGDT and SIDT stores leave
the limit in memory if the base store faults. The old contiguous
access missed this fault and partial store.

## LKGS

SDM pp. 3-556–557. No corresponding APM entry. The indexed 16-,
32- and 64-bit spellings all use F2 0F 00 /6 with a word selector.
The model and both KVM profiles leave CPUID.07H.01H:EAX[18] clear.
The Group 6 fallback gives #UD before a register or memory read,
including an unmapped address. Non-64-bit modes also reject it.
The enabled operation is outside the modeled profile. It would
retain the GS base, load the other GS attributes and put the
descriptor base into IA32_KERNEL_GS_BASE, or zero that MSR for a
null selector. See [SDM-125](intel-sdm-issues.md#sdm-125).

## LLDT and LTR

SDM pp. 3-558–559 and 3-576–577, APM pp. 417–418 and 422–423.
The three spellings per instruction use 0F 00 /2 or /3. Operand
size never widens the selector beyond a word. Real and VM86 modes
raise #UD. Protected modes require CPL 0. LLDT accepts a null
selector and invalidates the cached LDT. LTR raises #GP(0).

The GDT entry must fit, have S clear and describe an LDT (2) or
available TSS (9, also 1 in legacy protected mode). A wrong type
or TI bit raises #GP(selector). Absence raises #NP(selector).
In compatibility mode both hosts load eight-byte entries, including
the last eight bytes of the GDT. In 64-bit mode they require 16
bytes, a zero upper type and a canonical new base at the supported
linear width. For a truncated descriptor with P clear, LLDT on
both and LTR on AMD report #NP. Intel LTR reports #GP first.
If the table limit permits both halves but only the low half is
mapped, 64-bit LTR on the Xeon reads the upper half before testing
the low type or P. In that case #PF takes priority over #GP and
#NP. On the Threadripper, and for LLDT on both, the low type and
presence checks come first.
See [SDM-126](intel-sdm-issues.md#sdm-126) and
[SDM-129](intel-sdm-issues.md#sdm-129).

LLDT caches the selector, base and effective limit. LTR sets busy
before committing the selector, base, limit and busy type. The
tests use SLDT and STR and read back the changed GDT entry. No
task switch occurs. The sequential model does not test concurrent
observers of the locked descriptor update.

## LMSW

SDM pp. 3-560–561 and APM p. 419. All three spellings use 0F 01 /6
and read a word. CPL above zero, including VM86, raises #GP(0).
MP, EM and TS take bits 1 through 3 of the source. PE can be set
but cannot be cleared. SMSW to memory verifies these assignments
and preservation of the other low CR0 bits. System tests cover
entry from real mode with segment caches retained until reloaded.
See [SDM-127](intel-sdm-issues.md#sdm-127).

## Descriptor breakpoints

The processor reads the descriptor with supervisor privileges.
A data breakpoint on any byte read by the selector instruction
can still trap. The old model ignored these reads and treated
setting the busy bit as an ordinary four-byte store. DR0 and DR7
in the guest initial state distinguish a read/write breakpoint
from a write-only one. When setting Accessed or busy, the Xeon
trips a write breakpoint on any byte of the low eight bytes.
The Threadripper trips it only on the access byte at offset five.

Checking the other Group 6 callers exposed an independent mistake.
VERR and VERW rejected readable or writable descriptors when P was
clear. SDM Vol. 2C pp. 5-162–163 and APM Vol. 3 pp. 500–503 test
visibility and permissions. Changing only P did not affect ZF on
either host. This is a related check, leaving the full VERR and
VERW form review to their own entry.

## Evidence and limits

The [KVM system tests](../kvm/kvm-tests-system.cpp) run on the
Threadripper 7980X and Xeon Platinum 8562Y+ with both initial
fills. The table counts individual inputs. Columns at right give
the differences against the old model before the respective fixes.

| Category | Per host | AMD | Intel |
| --- | ---: | ---: | ---: |
| Descriptor queries | 768 | 44 | 32 |
| System descriptor loads | 164 | 14 | 12 |
| Descriptor tables | 64 | 24 | 24 |
| Far pointer loads and System selector inputs | 226 | 12 | 18 |
| Segment base loads | 48 | 32 | 32 |
| Descriptor breakpoints | 496 | 180 | 188 |
| Segment verification | 224 | 32 | 32 |
| Split system descriptors | 320 | 60 | 72 |

The [16-bit guest tests](../kvm/test-vm86.cpp) add 92 cases.
Twelve differences on each host came from the old treatment of
286 TSS and gate types. All 92 passed on both hosts after the fix.
The 16-bit tests also exercise wrapped pointer addresses. The
[encoding tests](../kvm/kvm-tests-encoding.cpp) cover 67h and FS
overrides. [System tests](../system-emu/tests/test-basic.cpp)
exercise real-mode rejection, sticky PE, selector cache behavior
after LLDT and 16- and 32-bit TSS loads. See the
[integration results](review-runs.md) for suite runs.

This pass does not establish CPL 3 alignment exceptions, bus
atomicity, debug behavior for unrelated implicit reads, or VMX
interception of these instructions. Only the disabled LKGS path
ran. The vendor-specific checks describe these two CPU profiles.
