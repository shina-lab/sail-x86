// x86-64 — System Management Mode (SMM)
//
// SDM Vol.3C Chapter 34: System Management Mode.
//
// SMM is entered via a System Management Interrupt (SMI). The processor
// saves its state to SMRAM at [SMBASE + 0x8000 + offset], switches to
// a real-address-like execution environment, and begins executing the
// SMI handler at SMBASE + 0x8000.
//
// The only way to exit SMM is the RSM instruction (0F AA), which
// restores the processor state from SMRAM and returns to the mode
// that was active when the SMI occurred.
//
// SMRAM state save map offsets for Intel 64 architecture (Table 34-3).
// All offsets are relative to SMBASE + 0x8000.

// =========================================================================
// SMI Delivery — save state to SMRAM and enter SMM
//
// SDM §34.3.1: "When the processor receives an SMI, it waits for all
// instructions to retire and for all stores to complete. The processor
// then saves its current context in SMRAM, enters SMM, and begins to
// execute the SMI handler."
//
// SDM §34.4.1: State save area at [SMBASE + 8000H + 7FFFH] down to
// [SMBASE + 8000H + 7C00H] for Intel 64.
//
// SDM §34.5.1 Table 34-4: Initial SMM execution environment.
// =========================================================================

// SMRAM helpers: read/write the state save area.
// The offset is the column-1 value of SDM Table 34-3, which is "added to
// SMBASE + 8000H" (§34.4.1: the area runs from [SMBASE + 8000H + 7FFFH]
// down to [SMBASE + 8000H + 7C00H]; §34.3.1: "[SMBASE + FE00H] to
// [SMBASE + FFFFH]").  The 8000H is the SMI handler's entry offset, so the
// save area lies just below the top of the 64-KByte SMRAM.
// We pass the offset as a bitvector to avoid Sail integer constraint issues.
val smram_state_addr : bits(16) -> qword
function smram_state_addr(offset) =
  (0x00000000 @ smbase) + 0x0000000000008000 + zero_extend(offset)

val smram_save64 : (bits(16), qword) -> unit
function smram_save64(offset, v) = phys_write(smram_state_addr(offset), v)

val smram_save32 : (bits(16), dword) -> unit
function smram_save32(offset, v) = phys_write(smram_state_addr(offset), v)

val smram_save16 : (bits(16), word) -> unit
function smram_save16(offset, v) = phys_write(smram_state_addr(offset), v)

val smram_load64 : bits(16) -> qword
function smram_load64(offset) = phys_read(smram_state_addr(offset))

val smram_load32 : bits(16) -> dword
function smram_load32(offset) = phys_read(smram_state_addr(offset))

val smram_load16 : bits(16) -> word
function smram_load16(offset) = phys_read(smram_state_addr(offset))

// Some saved descriptor state has no software-visible field in the
// Intel state map (SDM Vol. 3C §34.4.1, pp. 34-6–8). In particular,
// an SMI handler can replace the GDT. RSM must still recover the
// interrupted CS attributes, FS/GS bases and privilege level.
struct SmmDescriptorState = {
  segments : vector(6, SegDescCache),
  cpl : cpl_t,
  gdt_limit : word,
  idt_limit : word,
  ldt_limit : dword,
  ldt_valid : bool,
  tss_base : qword,
  tss_limit : dword,
  tss_type : bits(4),
}

register smm_descriptors : SmmDescriptorState

val deliver_smi : unit -> unit
function deliver_smi() = {
  // Save general-purpose registers (Table 34-3, Intel 64 format)
  smram_save64(0x7F5C, v(RAX));
  smram_save64(0x7F64, v(RCX));
  smram_save64(0x7F6C, v(RDX));
  smram_save64(0x7F74, v(RBX));
  smram_save64(0x7F7C, v(RSP));
  smram_save64(0x7F84, v(RBP));
  smram_save64(0x7F8C, v(RSI));
  smram_save64(0x7F94, v(RDI));
  smram_save64(0x7F54, v(R8));
  smram_save64(0x7F4C, v(R9));
  smram_save64(0x7F44, v(R10));
  smram_save64(0x7F3C, v(R11));
  smram_save64(0x7F34, v(R12));
  smram_save64(0x7F2C, v(R13));
  smram_save64(0x7F24, v(R14));
  smram_save64(0x7F1C, v(R15));

  // Save RIP
  smram_save64(0x7FD8, RIP);

  // Save RFLAGS
  smram_save64(0x7FE8, read_rflags());

  // Save control registers
  smram_save64(0x7FF8, CR0);
  smram_save64(0x7FF0, CR3);
  smram_save64(0x7FE0, EFER);

  // Save CR4 (64 bits at offset 7E40H per Table 34-3)
  smram_save64(0x7E40, CR4);

  // Save debug registers
  smram_save64(0x7FD0, DR6);
  smram_save64(0x7FC8, DR7);

  // Save segment selectors (32-bit fields, upper 16 bits reserved)
  smram_save32(0x7FA8, zero_extend(read_segreg(ES)));
  smram_save32(0x7FAC, zero_extend(read_segreg(CS)));
  smram_save32(0x7FB0, zero_extend(read_segreg(SS)));
  smram_save32(0x7FB4, zero_extend(read_segreg(DS)));
  smram_save32(0x7FB8, zero_extend(read_segreg(FS)));
  smram_save32(0x7FBC, zero_extend(read_segreg(GS)));
  smram_save32(0x7FC0, zero_extend(LDTR));
  smram_save32(0x7FC4, zero_extend(TR));

  smm_descriptors = struct {
    segments = SegCache, cpl = cur_cpl,
    gdt_limit = GDTR_limit, idt_limit = IDTR_limit,
    ldt_limit = LDTR_limit, ldt_valid = LDTR_valid,
    tss_base = TR_base, tss_limit = TR_limit, tss_type = TR_type,
  };

  // Save GDTR/IDTR/LDTR base (split: lower 32 at one offset, upper 32 at another)
  smram_save32(0x7E8C, GDTR_base[31..0]);
  smram_save32(0x7DD0, GDTR_base[63..32]);
  smram_save32(0x7E94, IDTR_base[31..0]);
  smram_save32(0x7DD8, IDTR_base[63..32]);
  smram_save32(0x7E9C, LDTR_base[31..0]);
  smram_save32(0x7DD4, LDTR_base[63..32]);

  // Save SMBASE (writable by SMI handler for relocation)
  smram_save32(0x7EF8, smbase);

  // Write SMM Revision Identifier (SDM §34.9)
  // Bits 17:16 indicate capabilities:
  //   Bit 17: SMBASE relocation supported
  //   Bit 16: I/O instruction restart supported
  // Lower 16 bits: revision ID. We use 0x0064 to indicate Intel 64 format.
  smram_save32(0x7EFC, 0x00030064);

  // Auto HALT Restart field (offset 7F02H)
  // Bit 0 = 1 if SMI was received while in HLT state
  smram_save16(0x7F02, if system_state == SysHalted then 0x0001 else 0x0000);

  // I/O Instruction Restart field (offset 7F00H) — set to 0 (no I/O restart)
  smram_save16(0x7F00, 0x0000);

  // === Set up initial SMM execution environment (Table 34-4) ===

  // The interrupted context is already in SMRAM. Table 34-4 leaves
  // live GPRs and DR6 status undefined for the Intel handler. APM
  // Vol. 2 Table 10-3 does not list them among the initialized registers.
  if vendor == Vendor_Intel then {
    foreach (i from 0 to 15) GPR[i] = undefined;
    DR6 = dr6_with_reserved_bits(undefined)
  };

  // SMI and RSM invalidate translations (APM Vol. 2 §15.16.1).
  // The software TLB is shared across paging modes and CR3 values.
  __tlb_flush();

  // CR0: clear PE (0), EM (2), TS (3), PG (31)
  // SDM Table 34-4: "PE, EM, TS, and PG flags in CR0 are cleared"
  CR0 = CR0 & ~(0x000000008000000D : qword);

  // CR4: cleared to zero
  CR4 = 0x0000000000000000;
  pae_pdptes = None();

  // EFLAGS: set to 00000002H (reserved bit 1 always 1)
  write_rflags(0x0000000000000002);
  RF = bitzero;
  VIF = bitzero;
  VIP = bitzero;

  // EFER: cleared (exits IA-32e mode if active)
  EFER = 0x0000000000000000;

  // EIP = 8000H (SMI handler entry point relative to SMBASE)
  RIP = 0x0000000000008000;

  // CS: selector = SMBASE >> 4, base = SMBASE
  write_segreg(CS, smbase[19..4]);
  SegCache[CS].seg_base = 0x00000000 @ smbase;
  SegCache[CS].seg_limit = 0xFFFFFFFF;
  SegCache[CS].seg_type = 0x3;
  SegCache[CS].seg_dpl = 0;
  SegCache[CS].seg_s = 0b1;
  SegCache[CS].seg_present = 0b1;
  SegCache[CS].seg_db = 0b0;  // 16-bit default
  SegCache[CS].seg_l = 0b0;
  SegCache[CS].seg_g = 0b0;

  // DS, ES, FS, GS, SS: selector = 0, base = 0, limit = 4GB
  // SDM Table 34-4: "Cleared to 0" for selectors, "000000000H" for bases,
  // "0FFFFFFFFH" for limits.
  foreach (seg from 0 to 5) {
    if seg != CS then {
      write_segreg(seg, 0x0000);
      SegCache[seg].seg_base = 0x0000000000000000;
      SegCache[seg].seg_limit = 0xFFFFFFFF;
      SegCache[seg].seg_type = 0x3;
      SegCache[seg].seg_dpl = 0;
      SegCache[seg].seg_s = 0b1;
      SegCache[seg].seg_present = 0b1;
      SegCache[seg].seg_db = 0b0;
      SegCache[seg].seg_l = 0b0;
      SegCache[seg].seg_g = 0b0;
    }
  };

  // DR7 = 00000400H (SDM Table 34-4)
  DR7 = 0x0000000000000400;

  // SDM Vol. 3C §34.8. An IRET in SMM can enable NMIs locally.
  smm_saved_nmi_blocked = nmi_blocked;
  nmi_blocked = true;

  // Enter SMM
  in_smm = true;
  cur_mode = RealMode;    // SMM execution environment is real-address-like
  cur_cpl = 0;
  system_state = SysRunning;
}

// =========================================================================
// RSM — Resume from System Management Mode (SDM Vol.2B §RSM)
//
// Opcode: 0F AA
// #UD if not in SMM.
//
// Restores processor state from SMRAM state save area.
// Reloads SMBASE from offset 7EF8H (for SMBASE relocation).
// Returns to the operating mode that was active when SMI occurred.
// =========================================================================

val exec_rsm : unit -> unit
function exec_rsm() = {
  if ~(in_smm) then raise_UD();

  // SMBASE relocation (SDM Vol.3C §34.11): "The RSM instruction reloads
  // the internal SMBASE register with the value in the SMBASE field each
  // time it exits SMM.  All subsequent SMI requests will use the new
  // SMBASE value".  The rest of this state save map is still read at the
  // current SMBASE, so the new value takes effect once the loads are done.
  let new_smbase : dword = smram_load32(0x7EF8);

  // Restore control registers
  CR0 = smram_load64(0x7FF8);
  CR3 = smram_load64(0x7FF0);
  EFER = smram_load64(0x7FE0);
  CR4 = smram_load64(0x7E40);
  // SDM Vol.3C §34.5.2 and Vol.3A §5.4.1. A return to Intel PAE
  // needs four PDPTE registers even when the handler used a different
  // paging mode. The Xeon guest observes the table at RSM.
  pae_pdptes = if vendor == Vendor_Intel & CR0[31] == bitone &
                  CR4[5] == bitone & EFER[10] == bitzero
               then Some(read_pae_pdptes(CR3)) else None();
  // Discard any translations installed by a paged SMI handler.
  __tlb_flush();

  // Restore RFLAGS
  let restored_flags = smram_load64(0x7FE8);
  write_rflags(restored_flags);
  RF = restored_flags[16];
  VIF = restored_flags[19];
  VIP = restored_flags[20];

  // Restore RIP
  RIP = smram_load64(0x7FD8);

  // Restore debug registers
  DR6 = smram_load64(0x7FD0);
  DR7 = smram_load64(0x7FC8);

  // Restore general-purpose registers
  v(RAX) = smram_load64(0x7F5C);
  v(RCX) = smram_load64(0x7F64);
  v(RDX) = smram_load64(0x7F6C);
  v(RBX) = smram_load64(0x7F74);
  v(RSP) = smram_load64(0x7F7C);
  v(RBP) = smram_load64(0x7F84);
  v(RSI) = smram_load64(0x7F8C);
  v(RDI) = smram_load64(0x7F94);
  v(R8)  = smram_load64(0x7F54);
  v(R9)  = smram_load64(0x7F4C);
  v(R10) = smram_load64(0x7F44);
  v(R11) = smram_load64(0x7F3C);
  v(R12) = smram_load64(0x7F34);
  v(R13) = smram_load64(0x7F2C);
  v(R14) = smram_load64(0x7F24);
  v(R15) = smram_load64(0x7F1C);

  // Reload the visible and hidden state separately. A normal segment
  // load here would rebuild a real-mode base or walk the handler's GDT.
  write_segreg(ES, smram_load16(0x7FA8));
  write_segreg(CS, smram_load16(0x7FAC));
  write_segreg(SS, smram_load16(0x7FB0));
  write_segreg(DS, smram_load16(0x7FB4));
  write_segreg(FS, smram_load16(0x7FB8));
  write_segreg(GS, smram_load16(0x7FBC));
  SegCache = smm_descriptors.segments;
  cur_cpl = smm_descriptors.cpl;

  LDTR = smram_load16(0x7FC0);
  LDTR_base = smram_load32(0x7DD4) @ smram_load32(0x7E9C);
  LDTR_limit = smm_descriptors.ldt_limit;
  LDTR_valid = smm_descriptors.ldt_valid;
  TR = smram_load16(0x7FC4);
  TR_base = smm_descriptors.tss_base;
  TR_limit = smm_descriptors.tss_limit;
  TR_type = smm_descriptors.tss_type;

  GDTR_limit = smm_descriptors.gdt_limit;
  IDTR_limit = smm_descriptors.idt_limit;
  GDTR_base = (zero_extend(smram_load32(0x7DD0)) << 32)
              | zero_extend(smram_load32(0x7E8C));
  IDTR_base = (zero_extend(smram_load32(0x7DD8)) << 32)
              | zero_extend(smram_load32(0x7E94));

  // Determine operating mode from restored CR0/EFER
  // SDM §34.5.2: "Execution of the RSM instruction restores the pre-SMI
  // processor state from the SMRAM state-state map."
  if EFER[10] == 0b1 then {
    // IA-32e mode active (LMA=1)
    if SegCache[CS].seg_l == 0b1 then cur_mode = LongMode
    else cur_mode = CompatibilityMode
  } else if CR0[0] == 0b1 then {
    cur_mode = if restored_flags[17] == bitone then Virtual8086Mode else ProtectedMode
  } else {
    cur_mode = RealMode
  };

  if cur_mode == Virtual8086Mode then {
    cur_cpl = 3;
    foreach (seg from 0 to 5) load_vm86_segment(seg, read_segreg(seg))
  } else if cur_mode == RealMode then cur_cpl = 0;

  // Handle Auto HALT Restart (SDM §34.10)
  if smram_load16(0x7F02)[0] == 0b1 then {
    // SMI occurred during HLT — re-enter HALT state
    system_state = SysHalted
  };

  // Exit SMM, with the relocated SMBASE for the next SMI
  smbase = new_smbase;
  nmi_blocked = smm_saved_nmi_blocked;
  in_smm = false;

  // RIP was already restored above; set next_rip so step() doesn't overwrite it
  next_rip = Some(RIP)
}
