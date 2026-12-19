# VERR and VERW

SDM Vol. 2C pp. 5-162–163 and APM Vol. 3 pp. 500–502 specify
0F 00 /4 and /5 with a word selector. Each has three indexed
spellings, o16, o32 and o64. The operand-size prefixes do not
change the source width. Only the low word of a register or
two bytes of memory supply the selector. The address size and
segment override apply to memory. Only ZF changes on success.
Neither manual marks a result bit undefined.

## AMD memory VERW

SDM Vol. 2C p. 5-163 specifies #UD for LOCK, real mode and
virtual-8086 mode. APM Vol. 3 §1.2.5 excludes VERW from the list
of lockable instructions. Its p. 502 specifies #UD in real and
virtual-8086 modes. The original Sail decoder enforces these
rules before reading the selector. The Threadripper 7980X
deviates in the memory form of VERW.

| Probe | Zen 4 | Emerald Rapids |
| --- | --- | --- |
| Native CPL 3, F0 0F 00 2F, selectors 0 and 2Bh (SS) | ZF = 0, 1 | SIGILL for both |
| KVM 64-bit and compatibility code, same bytes, 0, 10h and 38h | ZF = 0, 1, 0 | #UD |
| Same with unmapped source | #PF, read | #UD |
| Noncanonical source, 64-bit mode, DS or SS default | #GP(0) or #SS(0) | #UD |
| Real and virtual-8086 modes, VERW m16, with and without LOCK | Reads the word and tests write permission | #UD |
| Real and virtual-8086 modes, VERW AX | #UD | #UD |
| LOCK VERW AX or LOCK VERR m16 | #UD | #UD |

The native test pointed RDI at a word, ran the four bytes and
saved ZF with SETZ. The KVM tests initialized arithmetic flags
both clear and set. On Zen 4 only ZF changed. A real-mode guest
set GDTR.base to 2000h, GDTR.limit to 1Fh and placed writable
data at index 2. With DS.base zero, 0F 00 2E 00 30 read the word
at 3000h. Selectors 0 and 10h gave ZF = 0 and 1. Offset FFFFh
gave #GP(0). A virtual-8086 guest used a writable DPL 3 entry
at 18h and SS offsets FFFEh and FFFFh. The first gave ZF = 1,
the second #SS(0). Both tests gave the same results with LOCK.

APM Vol. 3 describes CPUID.80000021H:EAX[5] (VERW_CLEAR) in
terms of the memory form's microarchitectural effect. It gives
no alternative decoding rules. The native AMD host returned
00062FCFh (bit 5 clear) and KVM_GET_SUPPORTED_CPUID returned
18020367h (bit 5 set). Clearing bit 5 in the real-mode guest
left the outcomes unchanged. This evidence supports the
observed behavior on this processor only. These tests establish
no buffer-clearing or timing properties.

Two independent sweeps exposed the discrepancy before any
changes. The first tried LOCK with all Group 6 digits and
15–17 byte encodings. Of 288 cases, 160 failed per host on
instruction length and eight more failed on AMD on VERW m16.
The second varied the mode, LOCK, opcode, address and length.
It found 458 mismatches in 2,064 cases on AMD and 428 on Intel.
The 30 extra AMD failures concerned LOCK VERW m16. No compared
state was masked.
