// x86-64 — VMX Instruction Implementations
//
// SDM Vol.3C Chapter 33: VMX Instructions.
// VMXON, VMXOFF, VMPTRLD, VMPTRST, VMCLEAR, VMREAD, VMWRITE,
// VMLAUNCH, VMRESUME, VMCALL, VMFUNC, INVEPT, INVVPID.
//
// Each instruction follows the SDM check order: #UD, VM exit in non-root,
// #GP(0) at CPL > 0, then operand reads, so memory operands take the
// MemRef and fault only after those checks.

// VMfail/VMsucceed helpers are defined in vmx.sail (compiled before this file).

// =========================================================================
// Common VMX instruction checks
// =========================================================================

// Vol.3C Ch.33. Mode restrictions precede non-root exits, which precede
// the privilege check. VMCALL exits even from a virtual-8086 guest.
val vmx_check_mode : dword -> unit
function vmx_check_mode(reason) = {
  if reason == VMEXIT_VMXON then {
    if ~(has_vmx) | CR4[13] == bitzero then raise_UD()
  } else if ~(in_vmx_root | in_vmx_non_root) then raise_UD();
  if CR0[0] == bitzero | cur_mode == Virtual8086Mode |
     cur_mode == CompatibilityMode then raise_UD()
}

val vmx_check_preconditions : dword -> unit
function vmx_check_preconditions(reason) = {
  vmx_check_mode(reason);
  vmx_exit_vmx_insn(reason);
  if cur_cpl != 0 then raise_GP0()
}

// Decode the operand for a non-root exit before any operand access.
// This model does not advertise VMCS shadowing.
val vmx_intercept_operand : (dword, byte, Prefixes) -> unit
function vmx_intercept_operand(reason, modrm, pfx) = {
  if in_vmx_non_root then {
    vmx_check_mode(reason);
    vmx_exit_descriptor(reason, modrm, pfx)
  }
}

// =========================================================================
// VMXON — Enter VMX Operation (SDM Vol.3C p.33-28)
//
// Encoding: F3 0F C7 /6 mem
// Operand: m64 containing physical address of VMXON region.
// =========================================================================

val exec_vmxon : MemRef -> unit
function exec_vmxon(m) = {
  vmx_check_preconditions(VMEXIT_VMXON);
  if in_vmx_root then {
    vmx_fail(VMXERR_VMXON_IN_ROOT);
    return ()
  };

  // IA32_FEATURE_CONTROL checks (SDM §24.11.5):
  // Lock bit (bit 0) must be set, and VMX-outside-SMX (bit 2) must be enabled.
  if ia32_feature_control[0] == 0b0 then raise_GP0();
  if ia32_feature_control[2] == 0b0 then raise_GP0();

  // SDM Vol.3C §26.8 and VMXON. Check fixed bits before reading memory.
  if ~(vmx_valid_cr0(CR0, false) & vmx_valid_cr4(CR4)) then raise_GP0();

  // Read the 64-bit physical address from the operand memory location
  let vmxon_pa : qword = read_mem(m);

  if ~(vmx_valid_region(vmxon_pa)) then {
    vmx_fail_invalid();
    return ()
  };

  // Revision identifier, bit 31 included (must be 0)
  let rev_id : dword = phys_read(32, vmxon_pa);
  if rev_id != VMCS_REVISION_ID then {
    vmx_fail_invalid();
    return ()
  };

  // Enter VMX root operation
  in_vmx_root = true;
  in_vmx_non_root = false;
  vmxon_region_pa = vmxon_pa;
  vmcs_ptr = None();
  vmcs_slots_drop();

  vmx_succeed()
}

// =========================================================================
// VMXOFF — Leave VMX Operation (SDM Vol.3C p.33-26)
//
// Encoding: 0F 01 C4
// =========================================================================

val exec_vmxoff : unit -> unit
function exec_vmxoff() = {
  vmx_check_preconditions(VMEXIT_VMXOFF);

  in_vmx_root = false;
  in_vmx_non_root = false;
  // Active VMCSs that software did not VMCLEAR are lost; their memory
  // images are left as they are.
  vmcs_ptr = None();
  vmcs_slots_drop();

  // Clear CR4.VMXE is NOT done by VMXOFF per SDM — software must do it.
  vmx_succeed()
}

// =========================================================================
// VMPTRLD — Load Pointer to VMCS (SDM Vol.3C p.33-17)
//
// Encoding: NP 0F C7 /6 mem
// Operand: m64 containing physical address of VMCS region.
//
// Makes the specified VMCS current.  Its data come from the processor if
// it is active, else from memory.
// =========================================================================

val exec_vmptrld : MemRef -> unit
function exec_vmptrld(m) = {
  vmx_check_preconditions(VMEXIT_VMPTRLD);

  let new_vmcs_pa : qword = read_mem(m);

  if ~(vmx_valid_region(new_vmcs_pa)) then {
    vmx_fail(VMXERR_VMPTRLD_INVALID_ADDR);
    return ()
  };

  // Cannot VMPTRLD the VMXON region
  if new_vmcs_pa == vmxon_region_pa then {
    vmx_fail(VMXERR_VMPTRLD_VMXON_PTR);
    return ()
  };

  // IA32_VMX_PROCBASED_CTLS2 disallows VMCS shadowing (bit 31).
  let rev_id : dword = phys_read(32, new_vmcs_pa);
  if rev_id != VMCS_REVISION_ID then {
    vmx_fail(VMXERR_VMPTRLD_WRONG_REV);
    return ()
  };

  // The previous current VMCS stays active, on the processor.
  let already_current : bool = match vmcs_ptr { Some(pa) => pa == new_vmcs_pa, None() => false };
  if ~(already_current) then {
    match vmcs_ptr { Some(old_pa) => vmcs_slot_put(old_pa, vmcs), None() => () };
    vmcs_ptr = Some(new_vmcs_pa);
    match vmcs_slot_find(new_vmcs_pa) {
      Some(i) => { vmcs = vmcs_slot_data[i]; vmcs_slot_pa[i] = None() },
      None() => vmcs_deserialize(new_vmcs_pa),
    }
  };

  vmx_succeed()
}

// =========================================================================
// VMCLEAR — Clear VMCS (SDM Vol.3C p.33-11)
//
// Encoding: 66 0F C7 /6 mem
// Operand: m64 containing physical address of VMCS region.
//
// Sets the launch state to "clear", writes the VMCS data back to memory
// and makes the VMCS inactive (and not current).
// =========================================================================

val exec_vmclear : MemRef -> unit
function exec_vmclear(m) = {
  vmx_check_preconditions(VMEXIT_VMCLEAR);

  let clear_pa : qword = read_mem(m);

  if ~(vmx_valid_region(clear_pa)) then {
    vmx_fail(VMXERR_VMCLEAR_INVALID_ADDR);
    return ()
  };

  // Cannot VMCLEAR the VMXON region
  if clear_pa == vmxon_region_pa then {
    vmx_fail(VMXERR_VMCLEAR_VMXON_PTR);
    return ()
  };

  // Write the data back to memory with launch state "clear"; the VMCS
  // becomes inactive.
  let is_current : bool = match vmcs_ptr { Some(pa) => pa == clear_pa, None() => false };
  if is_current then {
    vmcs.launch_state = 0x00000000;
    vmcs_serialize(clear_pa, vmcs);
    vmcs_ptr = None()
  } else match vmcs_slot_find(clear_pa) {
    Some(i) => {
      vmcs_slot_data[i].launch_state = 0x00000000;
      vmcs_serialize(clear_pa, vmcs_slot_data[i]);
      vmcs_slot_pa[i] = None()
    },
    None() => vmcs_put(32, clear_pa, clear_pa + 8 + 656, 0x00000000),
  };

  vmx_succeed()
}

// =========================================================================
// VMPTRST — Store Pointer to VMCS (SDM Vol.3C p.33-19)
//
// Encoding: 0F C7 /7 mem
// Operand: m64 destination for the current VMCS pointer.
//
// Stores the physical address of the current VMCS to the destination.
// If no current VMCS, stores FFFFFFFFFFFFFFFF.
// =========================================================================

val exec_vmptrst : MemRef -> unit
function exec_vmptrst(m) = {
  vmx_check_preconditions(VMEXIT_VMPTRST);

  let result : qword = match vmcs_ptr {
    Some(pa) => pa,
    None() => 0xFFFFFFFFFFFFFFFF,
  };
  write_mem(m, result);

  vmx_succeed()
}

// Vol.3C §27.11.2, pp.27-32–33. Preserve invalid upper bits in the
// field lookup by folding bits 63:32 into reserved bit 31. Only 64-bit
// fields (width 01) accept an odd encoding to access the high half.
val vmx_field : gpr_idx -> (dword, bit)
function vmx_field(reg) = {
  let index : qword = if cur_mode == LongMode then v(64, reg)
                      else zero_extend(v(32, reg));
  let high = index[0] & bool_to_bit(index[14..13] == 0b01);
  let field = index[31..0] | (or_reduce(index[63..32]) @ zeros(31));
  (field ^ zero_extend(high), high)
}

// VMREAD (Vol.3C p.33-21). Check the field before writing the operand.
val exec_vmread : (RM, gpr_idx) -> unit
function exec_vmread(dest, reg) = {
  vmx_check_preconditions(VMEXIT_VMREAD);
  match vmcs_ptr {
    None() => { vmx_fail_invalid(); return () },
    Some(_) => (),
  };

  let (encoding, high) = vmx_field(reg);
  match vmcs_read_field(encoding) {
    Some(value) => {
      let result = blend(value, zero_extend(value[63..32]), high);
      let os : {32, 64} = if cur_mode == LongMode then 64 else 32;
      v(dest) = result[os - 1 .. 0];
      vmx_succeed()
    },
    None() => vmx_fail(VMXERR_VMRW_UNSUPPORTED_FIELD),
  }
}

// VMWRITE (Vol.3C p.33-24). Read memory after checking the VMCS
// pointer and before checking the field. The source is at least 32 bits
// even in a 16-bit code segment. Full writes clear any remaining bits.
val exec_vmwrite : (RM, gpr_idx) -> unit
function exec_vmwrite(src, reg) = {
  vmx_check_preconditions(VMEXIT_VMWRITE);
  match vmcs_ptr {
    None() => { vmx_fail_invalid(); return () },
    Some(_) => (),
  };

  let os : {32, 64} = if cur_mode == LongMode then 64 else 32;
  let value : qword = zero_extend(v(os, src));
  let (encoding, high) = vmx_field(reg);
  match vmcs_read_field(encoding) {
    Some(old) => {
      let result = blend(value, value[31..0] @ old[31..0], high);
      if vmcs_write_field(encoding, result) then vmx_succeed()
      else vmx_fail_valid(VMXERR_VMWRITE_READONLY)
    },
    None() => vmx_fail_valid(VMXERR_VMRW_UNSUPPORTED_FIELD),
  }
}

// =========================================================================
// VMLAUNCH — Launch Virtual Machine (SDM Vol.3C p.33-15)
//
// Encoding: 0F 01 C2
// Requires current VMCS with launch_state = "clear" (0).
// Performs VM entry: validates VMCS, loads guest state, enters non-root.
// =========================================================================

val exec_vmlaunch : unit -> unit
function exec_vmlaunch() = {
  vmx_check_preconditions(VMEXIT_VMLAUNCH);

  // Must have a current VMCS
  match vmcs_ptr {
    None() => { vmx_fail_invalid(); return () },
    Some(_) => (),
  };

  vm_entry(true)
}

// =========================================================================
// VMRESUME — Resume Virtual Machine (SDM Vol.3C p.33-15)
//
// Encoding: 0F 01 C3
// Requires current VMCS with launch_state = "launched" (1).
// =========================================================================

val exec_vmresume : unit -> unit
function exec_vmresume() = {
  vmx_check_preconditions(VMEXIT_VMRESUME);

  match vmcs_ptr {
    None() => { vmx_fail_invalid(); return () },
    Some(_) => (),
  };

  vm_entry(false)
}

// =========================================================================
// VMCALL — Call to VM Monitor (SDM Vol.3C p.33-9)
//
// Encoding: 0F 01 C1
// In VMX root: VMfail without dual-monitor treatment.
// In VMX non-root: unconditional VM exit with reason VMEXIT_VMCALL.
// =========================================================================

val exec_vmcall : unit -> unit
function exec_vmcall() = {
  vmx_exit_vmx_insn(VMEXIT_VMCALL);
  vmx_check_mode(VMEXIT_VMCALL);
  if cur_cpl != 0 then raise_GP0();
  vmx_fail(VMXERR_VMCALL_IN_ROOT)
}

// =========================================================================
// INVEPT / INVVPID (SDM Vol.3C §33.3)
//
// Encodings: 66 0F 38 80 /r (INVEPT), 66 0F 38 81 /r (INVVPID); r, m128.
// They invalidate the model's cached entries as the SDM requires (§30.4.3);
// the C emulator's software TLB is not tagged and is flushed whole.
// The register is 32 bits in either protected-mode code size. An
// unsupported type skips the memory read.
// =========================================================================

// INVEPT (Vol.3C pp.33-3–5).
val exec_invept : Prefixes -> unit
function exec_invept(pfx) = {
  let modrm = fetch(1);
  if modrm[7..6] == 0b11 then raise_UD();
  vmx_intercept_operand(VMEXIT_INVEPT, modrm, pfx);
  let reg = modrm_reg(modrm, pfx);
  let src = modrm_rm(modrm, pfx);
  vmx_check_preconditions(VMEXIT_INVEPT);
  let kind : qword = if cur_mode == LongMode then v(64, reg)
                     else zero_extend(v(32, reg));
  // Types 1 (single-context) and 2 (all-context) are supported
  if kind != 0x0000000000000001 & kind != 0x0000000000000002 then {
    vmx_fail(VMXERR_INVALID_INVEPT);
    return ()
  };
  let desc : xmmword = rm_mem(src);
  if kind == 0x0000000000000001 & ~(vmx_valid_eptp(desc[63..0])) then {
    vmx_fail(VMXERR_INVALID_INVEPT);
    return ()
  };
  // The guest-physical and combined mappings of the EP4TA, or all of them.
  if kind == 0x0000000000000001 then {
    let ep4ta : qword = desc[63..0] & 0x000FFFFFFFFFF000;
    ptc_invalidate({ ptc_sel_ept() with sel_ep4ta = Some(ep4ta) });
    ptc_invalidate({ ptc_sel_all() with sel_combined = Some(true), sel_ep4ta = Some(ep4ta) })
  } else {
    ptc_invalidate(ptc_sel_ept());
    ptc_invalidate({ ptc_sel_all() with sel_combined = Some(true) })
  };
  __tlb_flush();
  vmx_succeed()
}

// INVVPID (Vol.3C pp.33-6–8). INVEPT and INVVPID share the error number.
val exec_invvpid : Prefixes -> unit
function exec_invvpid(pfx) = {
  let modrm = fetch(1);
  if modrm[7..6] == 0b11 then raise_UD();
  vmx_intercept_operand(VMEXIT_INVVPID, modrm, pfx);
  let reg = modrm_reg(modrm, pfx);
  let src = modrm_rm(modrm, pfx);
  vmx_check_preconditions(VMEXIT_INVVPID);
  let kind : qword = if cur_mode == LongMode then v(64, reg)
                     else zero_extend(v(32, reg));
  // Types 0 (address), 1 (single-context), 2 (all-context) and
  // 3 (single-context retaining globals) are supported
  if unsigned(kind) > 3 then {
    vmx_fail(VMXERR_INVALID_INVEPT);
    return ()
  };
  let desc : xmmword = rm_mem(src);
  if desc[63..16] != zeros()
     | (kind != 0x0000000000000002 & desc[15..0] == 0x0000)
     | (kind == 0x0000000000000000 & ~(is_canonical_linear(desc[127..64]))) then {
    vmx_fail(VMXERR_INVALID_INVEPT);
    return ()
  };
  // The linear and combined mappings of the VPID: for the address, all,
  // or all but global ones; type 2 those of every VPID but 0.
  let vpid : bits(16) = desc[15..0];
  match kind[1..0] {
    0b00 => ptc_invalidate({ ptc_sel_all() with sel_vpid = Some(vpid), sel_addr = Some(desc[127..64]) }),
    0b01 => ptc_invalidate({ ptc_sel_all() with sel_vpid = Some(vpid) }),
    0b10 => ptc_invalidate({ ptc_sel_all() with sel_not_vpid0 = true }),
    _ => ptc_invalidate({ ptc_sel_all() with sel_vpid = Some(vpid), sel_globals = false }),
  };
  __tlb_flush();
  vmx_succeed()
}

// =========================================================================
// VMFUNC — Invoke VM Function (SDM Vol.3C §33.3; Vol.3C §27.5.6)
//
// Encoding: NP 0F 01 D4
// Only VM function 0 (EPTP switching) is supported. Valid only in VMX
// non-root with "enable VM functions"; no CPL or mode check.
// =========================================================================

val exec_vmfunc : unit -> unit
function exec_vmfunc() = {
  let enabled : bool = vmcs.primary_proc_controls[31] == 0b1
                     & vmcs.secondary_proc_controls[13] == 0b1;
  if ~(in_vmx_non_root) | ~(enabled) | unsigned(v(32, RAX)) > 63 then raise_UD();
  if v(32, RAX) != 0x00000000 | vmcs.vm_function_controls[0] == 0b0
     | unsigned(v(32, RCX)) >= 512 then vmx_exit_vmx_insn(VMEXIT_VMFUNC);
  // The EPTP list is host-physical: read it without EPT translation, as
  // ept_walk does for EPT paging structures.
  let eptp : qword = mem_read_event(64, acc_implicit,
                       vmcs.eptp_list_address + (zero_extend(v(32, RCX)) << 3));
  if ~(vmx_valid_eptp(eptp)) then vmx_exit_vmx_insn(VMEXIT_VMFUNC);
  vmcs.ept_pointer = eptp;
  __tlb_flush()
}
