// x86-64 — VMX Instruction Implementations
//
// SDM Vol.3C Chapter 33: VMX Instructions.
// VMXON, VMXOFF, VMPTRLD, VMPTRST, VMCLEAR, VMREAD, VMWRITE,
// VMLAUNCH, VMRESUME, VMCALL.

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

// IA32_VMX_BASIC[48] is clear. Use the CPUID physical address width.
val vmx_valid_region : qword -> bool
function vmx_valid_region(pa) =
  pa[11..0] == 0x000 & pa[63..sizeof(MAXPHYADDR)] == zeros()

// =========================================================================
// VMXON — Enter VMX Operation (SDM Vol.3C p.33-28)
//
// Encoding: F3 0F C7 /6 mem
// Operand: m64 containing physical address of VMXON region.
//
// Checks: CPL=0, CR4.VMXE=1, CR0.PE=1, not in V8086, not already in VMX,
//         IA32_FEATURE_CONTROL (simplified), VMXON region revision ID.
// =========================================================================

val exec_vmxon : MemRef -> unit
function exec_vmxon(addr) = {
  vmx_check_preconditions(VMEXIT_VMXON);
  if in_vmx_root then {
    vmx_fail(VMXERR_VMXON_IN_ROOT);
    return ()
  };

  // IA32_FEATURE_CONTROL checks (SDM §24.11.5):
  // Lock bit (bit 0) must be set, and VMX-outside-SMX (bit 2) must be enabled.
  if ia32_feature_control[0] == 0b0 then raise_GP0();
  if ia32_feature_control[2] == 0b0 then raise_GP0();

  // CR0 fixed-bit enforcement (SDM §24.8):
  // (CR0 & CR0_FIXED0) == CR0_FIXED0 and (CR0 | ~CR0_FIXED1) == CR0
  let cr0_fixed0 : qword = 0x0000000080000021;  // PE + NE + PG
  let cr0_fixed1 : qword = 0x00000000FFFFFFFF;
  if (CR0 & cr0_fixed0) != cr0_fixed0 then raise_GP0();
  if (CR0 & cr0_fixed1) != CR0 then raise_GP0();

  // CR4 fixed-bit enforcement:
  let cr4_fixed0 : qword = 0x0000000000002000;  // VMXE
  let cr4_fixed1 : qword = 0x00000000FFFFFFFF;
  if (CR4 & cr4_fixed0) != cr4_fixed0 then raise_GP0();
  if (CR4 & cr4_fixed1) != CR4 then raise_GP0();

  // Read the 64-bit physical address from the operand memory location
  let vmxon_pa : qword = read_mem(addr);

  if ~(vmx_valid_region(vmxon_pa)) then {
    vmx_fail_invalid();
    return ()
  };

  // Check revision ID at the VMXON region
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
  vmcs_ptr = None();

  // Clear CR4.VMXE is NOT done by VMXOFF per SDM — software must do it.
  vmx_succeed()
}

// =========================================================================
// VMPTRLD — Load Pointer to VMCS (SDM Vol.3C p.33-17)
//
// Encoding: NP 0F C7 /6 mem
// Operand: m64 containing physical address of VMCS region.
//
// Loads the specified VMCS as the current VMCS. Deserializes from memory.
// =========================================================================

val exec_vmptrld : MemRef -> unit
function exec_vmptrld(addr) = {
  vmx_check_preconditions(VMEXIT_VMPTRLD);

  let new_vmcs_pa : qword = read_mem(addr);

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

  // If there's already a current VMCS, serialize it first
  match vmcs_ptr {
    Some(old_pa) => vmcs_serialize(old_pa),
    None() => (),
  };

  // Load the new VMCS
  vmcs_ptr = Some(new_vmcs_pa);
  vmcs_deserialize(new_vmcs_pa);

  vmx_succeed()
}

// =========================================================================
// VMCLEAR — Clear VMCS (SDM Vol.3C p.33-11)
//
// Encoding: 66 0F C7 /6 mem
// Operand: m64 containing physical address of VMCS region.
//
// Sets the launch state to "clear" and serializes to memory.
// If the operand is the current VMCS, also invalidates vmcs_ptr.
// =========================================================================

val exec_vmclear : MemRef -> unit
function exec_vmclear(addr) = {
  vmx_check_preconditions(VMEXIT_VMCLEAR);

  let clear_pa : qword = read_mem(addr);

  if ~(vmx_valid_region(clear_pa)) then {
    vmx_fail(VMXERR_VMCLEAR_INVALID_ADDR);
    return ()
  };

  // Cannot VMCLEAR the VMXON region
  if clear_pa == vmxon_region_pa then {
    vmx_fail(VMXERR_VMCLEAR_VMXON_PTR);
    return ()
  };

  match vmcs_ptr {
    Some(cur_pa) => {
      if cur_pa == clear_pa then {
        // Clearing the current VMCS: set to "clear" state, serialize, invalidate
        vmcs.launch_state = 0x00000000;
        vmcs_serialize(clear_pa);
        vmcs_ptr = None()
      } else {
        // Clearing a non-current VMCS: write launch_state=clear directly
        // We read the VMCS from memory, clear launch_state, write back
        phys_write(32, clear_pa + 8 + 656, 0x00000000 : dword)
      }
    },
    None() => {
      // No current VMCS; just clear the launch state in memory
      phys_write(32, clear_pa + 8 + 656, 0x00000000 : dword)
    },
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
function exec_vmptrst(addr) = {
  vmx_check_preconditions(VMEXIT_VMPTRST);

  let result : qword = match vmcs_ptr {
    Some(pa) => pa,
    None() => 0xFFFFFFFFFFFFFFFF,
  };
  write_mem(addr, result);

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
    None() => vmx_fail_valid(VMXERR_VMRW_UNSUPPORTED_FIELD),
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

// INVEPT (Vol.3C pp.33-3–5). The register is 32 bits in either
// protected-mode code size. An unsupported type skips the memory read.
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
  if kind != 0x0000000000000001 & kind != 0x0000000000000002 then {
    vmx_fail(VMXERR_INVALID_INVEPT);
    return ()
  };
  let desc : xmmword = rm_mem(src);
  if kind == 0x0000000000000001 & ~(vmx_valid_eptp(desc[63..0])) then {
    vmx_fail(VMXERR_INVALID_INVEPT);
    return ()
  };
  // The SDM permits invalidating additional mappings for type 1.
  __tlb_flush();
  vmx_succeed()
}
