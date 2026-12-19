# ADC, ADCX, ADD and ADOX

Read Intel SDM 093 Vol. 2A pp. 3-9–15 and 3-31–32 with AMD APM 4.11
Vol. 3 pp. 85–92 (combined PDF pp. 1412–1419). The manuals agree on
the 42 indexed encodings, including the use of 32-bit operands outside
64-bit mode for both ADX instructions. See [SDM-13](intel-sdm-issues.md#sdm-13)
for the ADC intrinsic and [SDM-14](intel-sdm-issues.md#sdm-14) for the
ADCX feature name.

## Decode and execution

* ADC and ADD each have 19 rows. The [decoder](../model/insn_dispatch.sail)
  takes rows 1–4 from the accumulator opcodes 14/15 or 04/05.
  Rows 5–11 use Group 1 extension /2 or /0 with 80, 81 or 83.
  Opcode 82 aliases 80 outside 64-bit mode. The 64-bit forms sign-extend
  imm32 and 83 always sign-extends imm8. Rows 12–19 use opcodes
  10–13 or 00–03. The first pair writes r/m and the second writes
  ModR/M.reg. LOCK is valid only with a memory destination.
* [ALU operations](../model/insn_alu.sail) add the old CF for ADC.
  [Flag updates](../model/rflags.sail) take CF and AF from unsigned
  carries at the operand and nibble boundaries. ADD detects signed
  overflow by comparing signs, ADC by comparing the two highest bits
  of the widened signed sum. SF follows the sign bit, ZF tests the whole
  result and PF reports even parity of its low byte.
* ADCX and ADOX each have two rows. 66 and F3 select which flag carries
  into and out of the unsigned sum on 0F 38 F6. ADCX writes only CF,
  ADOX only OF. Both require ADX and reject LOCK. Neither needs AVX
  state. REX.W selects 64 bits. All other cases use 32 bits, including
  16-bit code. APM pp. 87 and 91 list a #GP for a destination in a
  non-writable segment, but both destinations are always registers.
* [Register access](../model/regs.sail) preserves unaffected bits on
  8- and 16-bit writes, distinguishes DH/BH from SIL/DIL with REX and
  clears the high half on 32-bit writes in 64-bit mode. No arithmetic
  flags are undefined. The upper halves of RAX–RDI are inaccessible
  in compatibility mode. [Memory destinations](../model/operands.sail)
  request write permission on the initial read, before flag updates.
  A fault retains the old flags and instruction pointer.

## Regressions

* With 67h, both ModR/M decoders formed the right 32-bit offset, then
  [address translation](../model/mem.sail) recomputed a 64-bit sum to
  include trailing immediates. For ADD at 10000h with disp32 = 80000000h
  and imm8 = 1, both hosts reported CR2 = 80010008h and Sail reported
  FFFFFFFF80010008h. EVEX VPADDD showed the same error. The fix applies
  the address-size mask to the final sum before adding any segment base
  (SDM Vol. 2A §2.2.1.6 and APM Vol. 1 §2.2.5.2). LEA reads the initial
  offset directly. BT fixes the base before indexing the bit string.
  The x87 data pointer also uses the shared fixup. Masked loads and
  stores add the element offset after fixing the base.
* Without a mandatory prefix, 0F 38 F6 07 denotes WRSSD, unavailable
  with CET disabled. Sail read [RDI] before checking the prefix and
  got #PF at 200000h. Both hosts raised #UD. The decoder now rejects
  this case and F2 before reading memory. Valid ADCX and ADOX with
  the same unmapped source give #PF.
* A segment limit alone admitted writes through read-only data and
  readable code in compatibility mode. Even a null selector could
  reach paging with a one-byte operand at offset zero. The shared
  [segment checks](../model/mem.sail) now validate access rights
  before paging. [Compat segment access](../kvm/kvm-tests-compat.cpp)
  covers ADD via CS and DS, locked ADC, read-only and null selectors,
  #GP before #PF and the 64-bit exceptions to these rules.

## Independent arithmetic proof

Run `python3 proofs/check-additions.py` with the [Isla proof
toolchain](rotate-verification.md#repeating-the-checks). The
[reference](../proofs/prop_additions.sail) adds one bit at a time.
It tracks the carry out of bit 3, the carries into and out of the sign
bit and the parity of the low byte. It calls the model's decoder with
[instruction and data buffers](../proofs/splice-additions.sail).
Each [encoding](../proofs/check-additions.py) fixes the opcode, prefixes
and ModR/M byte. Immediate bits, RAX, RBX, the low qword of the data
window and all six arithmetic flags are symbolic. Each check compares
the final RAX, RBX, RDI, the full data window, all six flags and the
number of bytes consumed.

The 76 properties cover each of the 42 SDM rows in 64-bit mode,
separating register and memory forms where applicable. They assume ADX
is enabled and bypass paging and breakpoints. RDI points to 7000h.
The memory functions assert that every data access starts at this
address before using the low bits of the window. The proof excludes
other address expressions, faults, alternate register assignments and
LOCK. It checks the resulting state without counting accesses or
distinguishing wider loads whose extra bits are discarded.

All 76 properties passed with one path each on the model at `9ae5efa`.
We generated the IR with the runner above and checked the properties
in parallel with `isla-property`. Decoding the inputs with iced-x86
1.21.0 confirmed 42 register forms and 34 memory forms. Six changes
to temporary copies of the IR each produced a counterexample. These
sign-extended an EAX result, made ADC read OF, cleared AF on ADD,
made ADOX read CF, redirected the ADCX carry to OF or zero-extended
the immediate of opcode 83.

## Evidence and limits

The [Addition tests](../kvm/kvm-tests-alu.cpp) cover register and memory
alternatives, both ModR/M directions and every immediate size at the
applicable widths in 64-bit and 32-bit compatibility mode. Decoding the
normal inputs in the `Addition forms` category with iced-x86 1.21.0
gave 134 distinct combinations of form, mode and register or memory
operand per fill, including four for the two 82h aliases. Other cases
cover valid and invalid LOCK, XCR0 = 3, #PF with read and write intent,
noncanonical DS and SS addresses, EIP-relative address truncation and
ADX prefix checks.

The existing ALU matrices vary each register operand over 30 boundary
values at all four widths and test ADC with both carry inputs. Separate
[ADX cases](../kvm/kvm-tests-fp-edge.cpp) include an interleaved ADCX
and ADOX chain. The [16-bit runner](../kvm/test-vm86.cpp) samples
protected mode and VM86, including 32-bit ADX without a size override.
These tests do not cover every 16-bit addressing form or real mode.
Neither #AC nor multiprocessor LOCK atomicity is modeled.
