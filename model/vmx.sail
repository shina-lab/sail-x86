// x86-64 — VMX VM Entry, VM Exit, and Helpers
//
// SDM Vol.3C Chapter 25-28: VM Entries and VM Exits.
//
// VMfail/VMsucceed result helpers, vm_entry(), complete_vm_exit(),
// and VM-exit guard functions.
//
// Follows the SMM pattern (deliver_smi / exec_rsm) for bulk state
// save/restore.

// =========================================================================
// VMfail result helpers (SDM Vol.3C §33.2)
//
// VMX instructions set RFLAGS to indicate success/failure:
//   VMsucceed:     CF=0, PF=0, AF=0, ZF=0, SF=0, OF=0
//   VMfailValid:   ZF=1, all others 0; write error number to VMCS
//   VMfailInvalid: CF=1, all others 0 (no current VMCS)
// =========================================================================

val vmx_succeed : unit -> unit
function vmx_succeed() = {
  CF = 0b0; PF = 0b0; AF = 0b0; ZF = 0b0; SF = 0b0; OF = 0b0
}

val vmx_fail_valid : dword -> unit
function vmx_fail_valid(error_number) = {
  CF = 0b0; PF = 0b0; AF = 0b0; ZF = 0b1; SF = 0b0; OF = 0b0;
  vmcs.vm_instruction_error = error_number
}

val vmx_fail_invalid : unit -> unit
function vmx_fail_invalid() = {
  CF = 0b1; PF = 0b0; AF = 0b0; ZF = 0b0; SF = 0b0; OF = 0b0
}

// =========================================================================
// VMfail selects the status flag according to whether a current VMCS
// exists. Only VMfailValid updates the VM-instruction error field.
val vmx_fail : dword -> unit
function vmx_fail(error_number) = match vmcs_ptr {
  None() => vmx_fail_invalid(),
  Some(_) => vmx_fail_valid(error_number),
}

// =========================================================================
// VM-Entry Checks (SDM Vol.3C §27.1-27.3)
//
// Validate VMCS control fields and host/guest state before VM entry.
// Returns true if checks pass, false otherwise.
// =========================================================================

// Vol.3C §29.2.1.1. IA32_VMX_EPT_VPID_CAP advertises four levels,
// UC or WB, and no accessed/dirty flags. Bits 11:7 are reserved.
val vmx_valid_eptp : qword -> bool
function vmx_valid_eptp(eptp) =
  (eptp[11..0] == 0x018 | eptp[11..0] == 0x01E) &
  eptp[63..sizeof(MAXPHYADDR)] == zeros()

// Vol.3D §§A.2–A.3. The masks are shared by RDMSR and VM entry.
let VMX_PIN_ALLOWED1 : dword = 0x0000003F
let VMX_PRIMARY_ALLOWED1 : dword = 0xFFF9FFFE

// IA32_VMX_PROCBASED_CTLS2 high dword. This profile supports EPT,
// RDTSCP, VPID, WBINVD exiting, unrestricted guest, INVPCID and
// XSAVES. In particular, bit 26 (enable user wait and pause) is clear.
let VMX_SECONDARY_ALLOWED1 : dword = 0x001010EA

// SDM Vol.3C §§29.2.1.2–3. A nonempty MSR list must be 16-byte
// aligned and the final byte must fit the physical address width.
val vmx_valid_msr_list : (qword, dword) -> bool
function vmx_valid_msr_list(addr, count) = {
  let last : qword = addr + (zero_extend(64, count) << 4) - 1;
  count == zeros() | (addr[3..0] == 0x0 &
    (addr | last)[63..sizeof(MAXPHYADDR)] == zeros())
}

// SDM Vol.3D §§A.7–A.8 and Vol.3C §26.8. VMXON and both VMCS
// states use the same bounds, except that an unrestricted guest can
// clear PE and PG. VMXE must be set throughout VMX operation.
let VMX_CR0_FIXED0 : qword = 0x0000000080000021
let VMX_CR0_FIXED1 : qword = 0x00000000FFFFFFFF
let VMX_CR4_FIXED0 : qword = 0x0000000000002000

val vmx_valid_cr0 : (qword, bool) -> bool
function vmx_valid_cr0(value, unrestricted) = {
  var required = VMX_CR0_FIXED0;
  required[0] = bool_to_bit(~(unrestricted));
  required[31] = required[0];
  (value & required) == required & (value & VMX_CR0_FIXED1) == value
}

val vmx_valid_cr4 : qword -> bool
function vmx_valid_cr4(value) =
  (value & VMX_CR4_FIXED0) == VMX_CR4_FIXED0 & (value & cr4_supported_mask()) == value

// SDM Vol. 3C §29.2.1. Check the VM-execution, VM-exit and VM-entry controls.
val check_vmentry_controls : unit -> bool
function check_vmentry_controls() = {
  let pin = vmcs.pin_based_controls;
  let proc1 = vmcs.primary_proc_controls;
  let exit_ctl = vmcs.exit_controls;

  if (pin & ~(VMX_PIN_ALLOWED1)) != zeros() |
     (proc1 & ~(VMX_PRIMARY_ALLOWED1)) != zeros() then return false;

  // SDM Vol. 3C §29.2.1.1. Only check secondary controls when
  // activated. Otherwise even reserved bits are ignored.
  if proc1[31] == bitone then {
    let secondary = vmcs.secondary_proc_controls;
    if (secondary & ~(VMX_SECONDARY_ALLOWED1)) != zeros() |
       (secondary[5] == bitone & vmcs.vpid == 0x0000) |
       (secondary[7] == bitone & secondary[1] == bitzero) then return false;
    if secondary[1] == bitone & ~(vmx_valid_eptp(vmcs.ept_pointer)) then return false
  };

  // VM-exit controls: "host address-space size" (bit 9) must be consistent
  // with IA-32e mode. If host EFER.LMA will be set, bit 9 must be 1.
  // (We check this in host state checks instead.)

  // CR3-target count must not exceed 4 (SDM §27.2.1.1)
  if unsigned(vmcs.cr3_target_count) > 4 then return false;

  // If "use I/O bitmaps" (bit 25), bitmap addresses must be 4KB-aligned
  if proc1[25] == 0b1 then {
    let addresses = vmcs.io_bitmap_a | vmcs.io_bitmap_b;
    if addresses[11..0] != 0x000 |
       addresses[63..sizeof(MAXPHYADDR)] != zeros() then return false
  };

  // If "use MSR bitmaps" (bit 28), bitmap address must be 4KB-aligned
  if proc1[28] == 0b1 then {
    if vmcs.msr_bitmap[11..0] != 0x000 |
       vmcs.msr_bitmap[63..sizeof(MAXPHYADDR)] != zeros() then return false
  };

  if ~(vmx_valid_msr_list(vmcs.entry_msr_load_addr, vmcs.entry_msr_load_count) &
       vmx_valid_msr_list(vmcs.exit_msr_load_addr, vmcs.exit_msr_load_count) &
       vmx_valid_msr_list(vmcs.exit_msr_store_addr, vmcs.exit_msr_store_count)) then
    return false;

  // VM-entry interruption info: if valid (bit 31), type must be consistent
  if vmcs.entry_interruption_info[31] == 0b1 then {
    let int_type : bits(3) = vmcs.entry_interruption_info[10..8];
    // Type 1 (reserved) is invalid
    if int_type == 0b001 then return false
  };

  true
}

// Check guest-state area (SDM Vol.3C §29.3.1).
val valid_vm86_segment : (word, qword, dword, dword) -> bool
function valid_vm86_segment(selector, base, limit, access) =
  base == (zero_extend(64, selector) << 4) & limit == 0x0000FFFF & access == 0x000000F3

val valid_vmcs_link : unit -> bool
function valid_vmcs_link() =
  vmcs.guest_vmcs_link_pointer == 0xFFFFFFFFFFFFFFFF |
  vmcs.guest_vmcs_link_pointer[11..0] == 0x000

val check_vmentry_guest_state : unit -> bool
function check_vmentry_guest_state() = {
  let entry_ctl = vmcs.entry_controls;

  // SDM Vol.3C §29.3.1.1. Unrestricted guest relaxes two CR0 bits.
  let unrestricted : bool = vmcs.primary_proc_controls[31] == 0b1
                          & vmcs.secondary_proc_controls[7] == 0b1;
  if ~(vmx_valid_cr0(vmcs.guest_cr0, unrestricted) & vmx_valid_cr4(vmcs.guest_cr4))
    then return false;

  // CR0.PG=1 requires CR0.PE=1 (SDM §29.3.1.1)
  if vmcs.guest_cr0[31] == 0b1 & vmcs.guest_cr0[0] == 0b0 then return false;

  // IA-32e mode consistency (SDM §29.3.1.1):
  // If entry controls bit 9 (IA-32e mode guest) = 1:
  //   EFER.LMA, CR0.PG and CR4.PAE must be 1
  // If entry controls bit 9 = 0:
  //   EFER.LMA and CR4.PCIDE must be 0
  if entry_ctl[9] == 0b1 then {
    if vmcs.guest_efer[10] == 0b0 then return false;  // LMA must be 1
    if vmcs.guest_cr0[31] == bitzero | vmcs.guest_cr4[5] == bitzero then return false
  } else {
    if vmcs.guest_efer[10] == bitone | vmcs.guest_cr4[17] == bitone then return false
  };

  // RFLAGS checks (SDM §29.3.1.4):
  // Bit 1 must be 1 (reserved, always 1)
  if vmcs.guest_rflags[1] == 0b0 then return false;
  // Bits 63:22 must be 0
  if vmcs.guest_rflags[63..22] != zeros() then return false;

  // If IA-32e mode guest, VM flag (bit 17) must be 0
  if entry_ctl[9] == 0b1 & vmcs.guest_rflags[17] == 0b1 then return false;

  // Activity state checks (SDM §29.3.1.5):
  // Must be 0 (active), 1 (HLT) or 3 (wait-for-SIPI); shutdown (2) is
  // not supported.
  if unsigned(vmcs.guest_activity_state) > 3 |
     vmcs.guest_activity_state == 0x00000002 then return false;

  // VM86 uses fixed segment caches, including a data-type CS cache
  // (SDM Vol.3C, Checks on Guest Segment Registers).
  if vmcs.guest_rflags[17] == bitone then {
    if ~(valid_vm86_segment(vmcs.guest_cs_selector, vmcs.guest_cs_base,
                           vmcs.guest_cs_limit, vmcs.guest_cs_access)) then return false;
    if ~(valid_vm86_segment(vmcs.guest_ss_selector, vmcs.guest_ss_base,
                           vmcs.guest_ss_limit, vmcs.guest_ss_access)) then return false;
    if ~(valid_vm86_segment(vmcs.guest_ds_selector, vmcs.guest_ds_base,
                           vmcs.guest_ds_limit, vmcs.guest_ds_access)) then return false;
    if ~(valid_vm86_segment(vmcs.guest_es_selector, vmcs.guest_es_base,
                           vmcs.guest_es_limit, vmcs.guest_es_access)) then return false;
    if ~(valid_vm86_segment(vmcs.guest_fs_selector, vmcs.guest_fs_base,
                           vmcs.guest_fs_limit, vmcs.guest_fs_access)) then return false;
    if ~(valid_vm86_segment(vmcs.guest_gs_selector, vmcs.guest_gs_base,
                           vmcs.guest_gs_limit, vmcs.guest_gs_access)) then return false
  } else {
    // CS type must be a code segment (type bit 3 = 1, S = 1).
    if vmcs.guest_cs_access[3] == bitzero then return false;
    if vmcs.guest_cs_access[4] == bitzero then return false
  };

  // SDM Vol.3C §29.3.1.5. The no-link sentinel is exempt from alignment.
  valid_vmcs_link()
}

// Check host-state area (SDM Vol.3C §§29.2.2–29.2.4).
val check_vmentry_host_state : unit -> bool
function check_vmentry_host_state() = {
  // SDM Vol.3C §§29.2.2, 29.2.4. A 64-bit host also requires PAE.
  if ~(vmx_valid_cr0(vmcs.host_cr0, false) & vmx_valid_cr4(vmcs.host_cr4)) |
     (vmcs.exit_controls[9] == bitone & vmcs.host_cr4[5] == bitzero) then return false;

  // Host CS and TR selectors must not be 0x0000 (SDM §29.2.3)
  if vmcs.host_cs_selector == 0x0000 then return false;
  if vmcs.host_tr_selector == 0x0000 then return false;

  // Host SS selector must not be 0 unless "host address-space size" = 1
  // (64-bit host can have SS=0)
  if vmcs.exit_controls[9] == 0b0 & vmcs.host_ss_selector == 0x0000 then
    return false;

  // Selector RPL and TI must be 0 for all host segment selectors
  if vmcs.host_cs_selector[2..0] != 0b000 then return false;
  if vmcs.host_ss_selector[2..0] != 0b000 & vmcs.host_ss_selector != 0x0000 then
    return false;
  if vmcs.host_ds_selector[2..0] != 0b000 & vmcs.host_ds_selector != 0x0000 then
    return false;
  if vmcs.host_es_selector[2..0] != 0b000 & vmcs.host_es_selector != 0x0000 then
    return false;
  if vmcs.host_fs_selector[2..0] != 0b000 & vmcs.host_fs_selector != 0x0000 then
    return false;
  if vmcs.host_gs_selector[2..0] != 0b000 & vmcs.host_gs_selector != 0x0000 then
    return false;
  if vmcs.host_tr_selector[2..0] != 0b000 then return false;

  // Host address-space size (exit controls bit 9):
  // If 1 (64-bit host): host EFER.LMA and EFER.LME must be set,
  //   CS.L (implied) must be set.
  // If 0 (32-bit host): host EFER.LMA and EFER.LME must be clear.
  if vmcs.exit_controls[9] == 0b1 then {
    // 64-bit host
    if vmcs.host_efer[10] == 0b0 then return false;  // LMA
    if vmcs.host_efer[8] == 0b0 then return false     // LME
  } else {
    // 32-bit host — should not have LMA/LME
    if vmcs.host_efer[10] == 0b1 then return false;
    if vmcs.host_efer[8] == 0b1 then return false
  };

  // Host RIP must be canonical in 64-bit mode
  // (simplified: we trust the host to set valid values)

  true
}

// =========================================================================
// VM Entry (SDM Vol.3C Chapter 29)
//
// Called by VMLAUNCH/VMRESUME. Validates VMCS, loads guest state from
// the current VMCS into architectural registers, enters non-root.
// =========================================================================

val vmx_load_host_state : unit -> unit

val vm_entry : bool -> unit
function vm_entry(is_launch) = {
  // SDM Vol.3C p.33-15. Check MOV/POP SS blocking before launch state.
  if ss_shadow == 1 then {
    vmx_fail_valid(VMXERR_VMENTRY_MOV_SS);
    return ()
  };

  // Check launch state
  if is_launch then {
    if vmcs.launch_state != 0x00000000 then {
      vmx_fail_valid(VMXERR_VMLAUNCH_NONCLEAR);
      return ()
    }
  } else {
    if vmcs.launch_state != 0x00000001 then {
      vmx_fail_valid(VMXERR_VMRESUME_NONLAUNCHED);
      return ()
    }
  };

  // SDM Vol.3C §§29.2–29.3. Control and host-state errors cause
  // VMfailValid before the processor starts loading guest state.
  if ~(check_vmentry_controls()) then {
    vmx_fail_valid(VMXERR_VMENTRY_INVALID_CTRL);
    return ()
  };
  if ~(check_vmentry_host_state()) then {
    vmx_fail_valid(VMXERR_VMENTRY_INVALID_HOST);
    return ()
  };
  if ~(check_vmentry_guest_state()) then {
    // §29.8. Load the host without saving guest state or exit MSRs.
    // Of the checks above only a bad link needs a nonzero qualification.
    vmcs.exit_reason = 0x80000000 | VMEXIT_ENTRY_FAIL_GUEST;
    vmcs.exit_qualification = zero_extend(64, bool_to_bit(~(valid_vmcs_link()))) << 2;
    vmx_load_host_state();
    return ()
  };

  // --- Load guest control registers ---
  CR0 = vmcs.guest_cr0;
  CR3 = vmcs.guest_cr3;
  pae_pdptes = None(); // Discard the previous address space’s PDPTEs.
  CR4 = vmcs.guest_cr4;
  DR7 = vmcs.guest_dr7;
  EFER = vmcs.guest_efer;

  // --- Load guest RIP, RSP, RFLAGS ---
  RIP = vmcs.guest_rip;
  v(RSP) = vmcs.guest_rsp;
  write_rflags(vmcs.guest_rflags);
  RF = vmcs.guest_rflags[16];
  VIF = vmcs.guest_rflags[19];
  VIP = vmcs.guest_rflags[20];

  // --- Load guest segment registers ---
  write_segreg(ES, vmcs.guest_es_selector);
  SegCache[ES].seg_base = vmcs.guest_es_base;
  SegCache[ES].seg_limit = vmcs.guest_es_limit;
  SegCache[ES].seg_type = vmcs.guest_es_access[3..0];
  SegCache[ES].seg_s = vmcs.guest_es_access[4];
  SegCache[ES].seg_dpl = unsigned(vmcs.guest_es_access[6..5]);
  SegCache[ES].seg_present = vmcs.guest_es_access[7];
  SegCache[ES].seg_db = vmcs.guest_es_access[14];
  SegCache[ES].seg_g = vmcs.guest_es_access[15];
  SegCache[ES].seg_l = vmcs.guest_es_access[13];

  write_segreg(CS, vmcs.guest_cs_selector);
  SegCache[CS].seg_base = vmcs.guest_cs_base;
  SegCache[CS].seg_limit = vmcs.guest_cs_limit;
  SegCache[CS].seg_type = vmcs.guest_cs_access[3..0];
  SegCache[CS].seg_s = vmcs.guest_cs_access[4];
  SegCache[CS].seg_dpl = unsigned(vmcs.guest_cs_access[6..5]);
  SegCache[CS].seg_present = vmcs.guest_cs_access[7];
  SegCache[CS].seg_db = vmcs.guest_cs_access[14];
  SegCache[CS].seg_g = vmcs.guest_cs_access[15];
  SegCache[CS].seg_l = vmcs.guest_cs_access[13];

  write_segreg(SS, vmcs.guest_ss_selector);
  SegCache[SS].seg_base = vmcs.guest_ss_base;
  SegCache[SS].seg_limit = vmcs.guest_ss_limit;
  SegCache[SS].seg_type = vmcs.guest_ss_access[3..0];
  SegCache[SS].seg_s = vmcs.guest_ss_access[4];
  SegCache[SS].seg_dpl = unsigned(vmcs.guest_ss_access[6..5]);
  SegCache[SS].seg_present = vmcs.guest_ss_access[7];
  SegCache[SS].seg_db = vmcs.guest_ss_access[14];
  SegCache[SS].seg_g = vmcs.guest_ss_access[15];
  SegCache[SS].seg_l = vmcs.guest_ss_access[13];

  write_segreg(DS, vmcs.guest_ds_selector);
  SegCache[DS].seg_base = vmcs.guest_ds_base;
  SegCache[DS].seg_limit = vmcs.guest_ds_limit;
  SegCache[DS].seg_type = vmcs.guest_ds_access[3..0];
  SegCache[DS].seg_s = vmcs.guest_ds_access[4];
  SegCache[DS].seg_dpl = unsigned(vmcs.guest_ds_access[6..5]);
  SegCache[DS].seg_present = vmcs.guest_ds_access[7];
  SegCache[DS].seg_db = vmcs.guest_ds_access[14];
  SegCache[DS].seg_g = vmcs.guest_ds_access[15];
  SegCache[DS].seg_l = vmcs.guest_ds_access[13];

  write_segreg(FS, vmcs.guest_fs_selector);
  SegCache[FS].seg_base = vmcs.guest_fs_base;
  SegCache[FS].seg_limit = vmcs.guest_fs_limit;
  SegCache[FS].seg_type = vmcs.guest_fs_access[3..0];
  SegCache[FS].seg_s = vmcs.guest_fs_access[4];
  SegCache[FS].seg_dpl = unsigned(vmcs.guest_fs_access[6..5]);
  SegCache[FS].seg_present = vmcs.guest_fs_access[7];
  SegCache[FS].seg_db = vmcs.guest_fs_access[14];
  SegCache[FS].seg_g = vmcs.guest_fs_access[15];
  SegCache[FS].seg_l = vmcs.guest_fs_access[13];

  write_segreg(GS, vmcs.guest_gs_selector);
  SegCache[GS].seg_base = vmcs.guest_gs_base;
  SegCache[GS].seg_limit = vmcs.guest_gs_limit;
  SegCache[GS].seg_type = vmcs.guest_gs_access[3..0];
  SegCache[GS].seg_s = vmcs.guest_gs_access[4];
  SegCache[GS].seg_dpl = unsigned(vmcs.guest_gs_access[6..5]);
  SegCache[GS].seg_present = vmcs.guest_gs_access[7];
  SegCache[GS].seg_db = vmcs.guest_gs_access[14];
  SegCache[GS].seg_g = vmcs.guest_gs_access[15];
  SegCache[GS].seg_l = vmcs.guest_gs_access[13];

  // LDTR and TR
  LDTR = vmcs.guest_ldtr_selector;
  LDTR_base = vmcs.guest_ldtr_base;
  LDTR_limit = vmcs.guest_ldtr_limit;
  LDTR_valid = vmcs.guest_ldtr_access[16] == 0b0;
  TR = vmcs.guest_tr_selector;
  TR_base = vmcs.guest_tr_base;
  TR_limit = vmcs.guest_tr_limit;
  TR_type = vmcs.guest_tr_access[3..0];

  // GDTR and IDTR
  GDTR_base = vmcs.guest_gdtr_base;
  GDTR_limit = vmcs.guest_gdtr_limit[15..0];
  IDTR_base = vmcs.guest_idtr_base;
  IDTR_limit = vmcs.guest_idtr_limit[15..0];

  // --- Set processor mode from guest state ---
  set_mode(if EFER[10] == 0b1 then {
    if SegCache[CS].seg_l == 0b1 then LongMode else CompatibilityMode
  } else if CR0[0] == 0b1 then {
    if vmcs.guest_rflags[17] == bitone then Virtual8086Mode else ProtectedMode
  } else {
    RealMode
  });

  // Virtual-8086 CPL is always 3; selector low bits are address bits.
  cur_cpl = if cur_mode == Virtual8086Mode then 3
            else unsigned(vmcs.guest_cs_selector[1..0]);

  // --- Activity state ---
  system_state = match vmcs.guest_activity_state {
    0x00000001 => SysHalted,
    0x00000003 => SysWaitForSIPI,
    _ => SysRunning,
  };

  // --- VM-entry MSR load (SDM §27.6) ---
  if unsigned(vmcs.entry_msr_load_count) > 0 then {
    var msr_off : qword = zeros();
    var msr_rem : dword = vmcs.entry_msr_load_count;
    while unsigned(msr_rem) > 0 do {
      let entry_addr : qword = vmcs.entry_msr_load_addr + msr_off;
      let msr_idx : dword = phys_read(entry_addr);
      let msr_val : qword = phys_read(entry_addr + 8);
      match msr_idx {
        0xC0000080 => EFER = msr_val,
        0xC0000100 => SegCache[FS].seg_base = msr_val,
        0xC0000101 => SegCache[GS].seg_base = msr_val,
        0xC0000102 => KERNEL_GS_BASE = msr_val,
        _ => __wrmsr(msr_idx, msr_val),
      };
      msr_off = msr_off + 16;
      msr_rem = msr_rem - 1
    }
  };

  // --- Switch to VMX non-root ---
  in_vmx_non_root = true;
  // Cache EPT-active flag for fast phys_read/phys_write path
  ept_active = vmcs.primary_proc_controls[31] == 0b1
             & vmcs.secondary_proc_controls[1] == 0b1;

  // Mark as launched (for VMRESUME)
  if is_launch then vmcs.launch_state = 0x00000001;

  // --- VM-entry event injection (SDM §27.6) ---
  // If entry_interruption_info[31] (valid) is set, inject the event.
  if vmcs.entry_interruption_info[31] == 0b1 then {
    let inj_vec : exception_vector = unsigned(vmcs.entry_interruption_info[7..0]);
    let inj_type : bits(3) = vmcs.entry_interruption_info[10..8];
    let has_ec : bool = vmcs.entry_interruption_info[11] == 0b1;
    let ec : dword = if has_ec then vmcs.entry_exception_errcode else 0x00000000;
    // Interruption type (SDM Vol.3C Table 25-13): 0 external interrupt,
    // 2 NMI, 3 hardware exception, 4 software interrupt, 5 privileged
    // software exception (INT1), 6 software exception (INT3, INTO).
    let kind : EventKind =
      if inj_type == 0b000 | inj_type == 0b010 then EV_ExternalInt
      else if inj_type == 0b100 | inj_type == 0b110 then EV_SoftwareInt
      else EV_Exception;
    deliver_exception(inj_vec, ec, kind);
    // Clear valid bit after injection
    vmcs.entry_interruption_info = vmcs.entry_interruption_info & 0x7FFFFFFF
  };

  // Set next_rip so step() transfers control to guest RIP
  next_rip = Some(RIP)
}

// =========================================================================
// VM Exit (SDM Vol.3C Chapter 30)
//
// Called when a VM exit occurs. Saves guest state to VMCS, loads host
// state from VMCS, records exit reason and qualification.
// =========================================================================

// Encode segment access rights for VMCS save (SDM §24.4.1):
// Bits 3:0 = type, 4 = S, 6:5 = DPL, 7 = P, 13 = L, 14 = D/B, 15 = G
val encode_seg_access : segreg_idx -> dword
function encode_seg_access(seg) = {
  zero_extend(SegCache[seg].seg_type)
  | (zero_extend(SegCache[seg].seg_s) << 4)
  | (to_bits(32, SegCache[seg].seg_dpl) << 5)
  | (zero_extend(SegCache[seg].seg_present) << 7)
  | (zero_extend(SegCache[seg].seg_l) << 13)
  | (zero_extend(SegCache[seg].seg_db) << 14)
  | (zero_extend(SegCache[seg].seg_g) << 15)
}

val complete_vm_exit : (dword, qword) -> unit
function complete_vm_exit(reason, qual) = {
  // --- Save guest state to VMCS ---
  vmcs.guest_cr0 = CR0;
  vmcs.guest_cr3 = CR3;
  vmcs.guest_cr4 = CR4;
  vmcs.guest_dr7 = DR7;
  vmcs.guest_efer = EFER;

  vmcs.guest_rip = RIP;
  vmcs.guest_rsp = v(64, RSP);
  vmcs.guest_rflags = read_rflags();

  // Save segment registers
  vmcs.guest_es_selector = read_segreg(ES);
  vmcs.guest_cs_selector = read_segreg(CS);
  vmcs.guest_ss_selector = read_segreg(SS);
  vmcs.guest_ds_selector = read_segreg(DS);
  vmcs.guest_fs_selector = read_segreg(FS);
  vmcs.guest_gs_selector = read_segreg(GS);

  vmcs.guest_es_base = SegCache[ES].seg_base;
  vmcs.guest_cs_base = SegCache[CS].seg_base;
  vmcs.guest_ss_base = SegCache[SS].seg_base;
  vmcs.guest_ds_base = SegCache[DS].seg_base;
  vmcs.guest_fs_base = SegCache[FS].seg_base;
  vmcs.guest_gs_base = SegCache[GS].seg_base;

  vmcs.guest_es_limit = SegCache[ES].seg_limit;
  vmcs.guest_cs_limit = SegCache[CS].seg_limit;
  vmcs.guest_ss_limit = SegCache[SS].seg_limit;
  vmcs.guest_ds_limit = SegCache[DS].seg_limit;
  vmcs.guest_fs_limit = SegCache[FS].seg_limit;
  vmcs.guest_gs_limit = SegCache[GS].seg_limit;

  // Save segment access rights (SDM §28.3.1.2)
  vmcs.guest_es_access = encode_seg_access(ES);
  vmcs.guest_cs_access = encode_seg_access(CS);
  vmcs.guest_ss_access = encode_seg_access(SS);
  vmcs.guest_ds_access = encode_seg_access(DS);
  vmcs.guest_fs_access = encode_seg_access(FS);
  vmcs.guest_gs_access = encode_seg_access(GS);

  vmcs.guest_gdtr_base = GDTR_base;
  vmcs.guest_gdtr_limit = zero_extend(GDTR_limit);
  vmcs.guest_idtr_base = IDTR_base;
  vmcs.guest_idtr_limit = zero_extend(IDTR_limit);

  vmcs.guest_tr_selector = TR;
  vmcs.guest_tr_base = TR_base;
  vmcs.guest_tr_limit = TR_limit;
  vmcs.guest_tr_access[3..0] = TR_type;
  vmcs.guest_ldtr_selector = LDTR;
  vmcs.guest_ldtr_base = LDTR_base;
  vmcs.guest_ldtr_limit = LDTR_limit;
  vmcs.guest_ldtr_access[16] = if LDTR_valid then 0b0 else 0b1;

  // Save activity state
  vmcs.guest_activity_state = match system_state {
    SysHalted => 0x00000001,
    SysWaitForSIPI => 0x00000003,
    _ => 0x00000000,
  };

  // --- Record exit information ---
  vmcs.exit_reason = reason;
  vmcs.exit_qualification = qual;
  // exit_instr_length is set by the throwing instruction when applicable

  // VM-exit MSR lists use host physical addresses, outside EPT.
  ept_active = false;

  // --- VM-exit MSR store (SDM §30.4) ---
  // Save guest MSRs listed in the MSR-store area.
  if unsigned(vmcs.exit_msr_store_count) > 0 then {
    var msr_off : qword = zeros();
    var msr_rem : dword = vmcs.exit_msr_store_count;
    while unsigned(msr_rem) > 0 do {
      let entry_addr : qword = vmcs.exit_msr_store_addr + msr_off;
      let msr_idx : dword = phys_read(entry_addr);
      let msr_val : qword = match msr_idx {
        0xC0000080 => EFER,
        0xC0000100 => SegCache[FS].seg_base,
        0xC0000101 => SegCache[GS].seg_base,
        0xC0000102 => KERNEL_GS_BASE,
        _ => __rdmsr(msr_idx),
      };
      phys_write(64, entry_addr + 8, msr_val);
      msr_off = msr_off + 16;
      msr_rem = msr_rem - 1
    }
  };

  vmx_load_host_state()
}

// SDM Vol. 3C §30.5.2. A 64-bit host loads FS/GS bases even for null
// selectors. With a null selector on a 32-bit host the base is undefined
// but still canonical for the linear-address width reported by CPUID.
val vmx_host_fs_gs_base : (word, qword) -> qword
function vmx_host_fs_gs_base(selector, base) = {
  let load = vmcs.exit_controls[9] | is_nonzero(selector);
  let raw = blend(undefined, base, load);
  blend(sign_extend(64, raw[47..0]), sign_extend(64, raw[56..0]), bool_to_bit(has_la57))
}

// SDM Vol.3C §§30.5–30.6. Also used on late VM-entry failure.
function vmx_load_host_state() = {
  CR0 = vmcs.host_cr0;
  CR3 = vmcs.host_cr3;
  pae_pdptes = None(); // Discard the previous address space’s PDPTEs.
  CR4 = vmcs.host_cr4;
  EFER = vmcs.host_efer;

  v(RSP) = vmcs.host_rsp;
  RIP = vmcs.host_rip;

  // Host segment selectors (SDM §30.5.2)
  write_segreg(ES, vmcs.host_es_selector);
  write_segreg(CS, vmcs.host_cs_selector);
  write_segreg(SS, vmcs.host_ss_selector);
  write_segreg(DS, vmcs.host_ds_selector);
  write_segreg(FS, vmcs.host_fs_selector);
  write_segreg(GS, vmcs.host_gs_selector);
  TR = vmcs.host_tr_selector;
  LDTR = 0x0000;
  LDTR_valid = false;
  LDTR_base = undefined;
  LDTR_limit = undefined;

  TR_base = vmcs.host_tr_base;
  TR_limit = 0x00000067;
  TR_type = 0xB;

  // VM exits install fixed limits even when the guest's IDT is empty
  // (SDM Vol. 3C §30.5.2).
  GDTR_base = vmcs.host_gdtr_base;
  GDTR_limit = 0xFFFF;
  IDTR_base = vmcs.host_idtr_base;
  IDTR_limit = 0xFFFF;

  // Usable data segments are flat, writable and accessed. As in
  // load_null_segment, seg_present tracks whether the cache is usable.
  foreach (seg from 0 to 5) {
    let usable = is_nonzero(read_segreg(seg));
    let access = blend(undefined, 0xC093, usable);
    SegCache[seg].seg_base = blend(undefined, 0x0000000000000000, usable);
    SegCache[seg].seg_limit = blend(undefined, 0xFFFFFFFF, usable);
    SegCache[seg].seg_type = access[3..0];
    SegCache[seg].seg_s = access[4];
    SegCache[seg].seg_dpl = unsigned(access[6..5]);
    SegCache[seg].seg_present = usable;
    SegCache[seg].seg_db = access[14];
    SegCache[seg].seg_g = access[15];
    SegCache[seg].seg_l = access[13];
  };
  SegCache[FS].seg_base = vmx_host_fs_gs_base(vmcs.host_fs_selector, vmcs.host_fs_base);
  SegCache[GS].seg_base = vmx_host_fs_gs_base(vmcs.host_gs_selector, vmcs.host_gs_base);

  // SS.DPL and SS.B are defined even with a null selector.
  SegCache[SS].seg_dpl = 0;
  SegCache[SS].seg_db = bitone;
  SegCache[CS].seg_type = 0xB;
  SegCache[CS].seg_l = vmcs.exit_controls[9];
  SegCache[CS].seg_db = ~(vmcs.exit_controls[9]);

  // Determine host processor mode from EFER.LMA
  set_mode(if vmcs.host_efer[10] == 0b1 then LongMode
           else if vmcs.host_cr0[0] == 0b1 then ProtectedMode
           else RealMode);

  // Host is always CPL 0
  cur_cpl = 0;
  system_state = SysRunning;

  // --- VM-exit MSR load (SDM §30.6) ---
  // Load host MSRs from the MSR-load area.
  if unsigned(vmcs.exit_msr_load_count) > 0 then {
    var msr_off : qword = zeros();
    var msr_rem : dword = vmcs.exit_msr_load_count;
    while unsigned(msr_rem) > 0 do {
      let entry_addr : qword = vmcs.exit_msr_load_addr + msr_off;
      let msr_idx : dword = phys_read(entry_addr);
      let msr_val : qword = phys_read(entry_addr + 8);
      match msr_idx {
        0xC0000080 => EFER = msr_val,
        0xC0000100 => SegCache[FS].seg_base = msr_val,
        0xC0000101 => SegCache[GS].seg_base = msr_val,
        0xC0000102 => KERNEL_GS_BASE = msr_val,
        _ => __wrmsr(msr_idx, msr_val),
      };
      msr_off = msr_off + 16;
      msr_rem = msr_rem - 1
    }
  };

  // --- Return to VMX root operation ---
  in_vmx_non_root = false;
  // in_vmx_root remains true

  // RFLAGS: SDM §30.5.3: "RFLAGS is cleared, except bit 1 (always 1)"
  write_rflags(0x0000000000000002);
  RF = bitzero;
  VIF = bitzero;
  VIP = bitzero;

  // Transfer control to host RIP
  next_rip = Some(RIP)
}

// =========================================================================
// VM-Exit Guard Functions
//
// One-liner guards inserted at the top of instructions that cause
// conditional or unconditional VM exits. No-ops when not in VMX
// non-root mode.
// =========================================================================

// Unconditional VM exit for CPUID (SDM §26.1.2: always exits).
val vmx_exit_cpuid : unit -> unit
function vmx_exit_cpuid() = {
  if in_vmx_non_root then {
    vmcs.exit_instr_length = (decode_pos - insn_start)[31..0];
    throw VMExit(VMEXIT_CPUID, 0x0000000000000000)
  }
}

// Unconditional VM exit for INVD (SDM §26.1.2).
val vmx_exit_invd : unit -> unit
function vmx_exit_invd() = {
  if in_vmx_non_root then {
    vmcs.exit_instr_length = (decode_pos - insn_start)[31..0];
    throw VMExit(VMEXIT_INVD, 0x0000000000000000)
  }
}

// Unconditional VM exit for XSETBV (SDM §26.1.2).
val vmx_exit_xsetbv : unit -> unit
function vmx_exit_xsetbv() = {
  if in_vmx_non_root then {
    vmcs.exit_instr_length = (decode_pos - insn_start)[31..0];
    throw VMExit(VMEXIT_XSETBV, 0x0000000000000000)
  }
}

// Unconditional VM exits in non-root operation (SDM §28.1.2).
val vmx_exit_vmx_insn : dword -> unit
function vmx_exit_vmx_insn(reason) = {
  if in_vmx_non_root then {
    vmcs.exit_instr_length = (decode_pos - insn_start)[31..0];
    throw VMExit(reason, 0x0000000000000000)
  }
}

// =========================================================================
// Conditional VM-Exit Guards (Phase 3)
//
// Each guard checks in_vmx_non_root and the relevant VMCS control bit.
// If both are set, throws VMExit with the appropriate reason/qualification.
// =========================================================================

// HLT exit: primary_proc_controls bit 7 (SDM §25.1, Table 25-6)
val vmx_exit_if_hlt : unit -> unit
function vmx_exit_if_hlt() = {
  if in_vmx_non_root & vmcs.primary_proc_controls[7] == 0b1 then {
    vmcs.exit_instr_length = (decode_pos - insn_start)[31..0];
    throw VMExit(VMEXIT_HLT, 0x0000000000000000)
  }
}

// INVLPG exit: primary_proc_controls bit 9 (SDM §25.1, Table 25-6)
val vmx_exit_if_invlpg : qword -> unit
function vmx_exit_if_invlpg(linear_addr) = {
  if in_vmx_non_root & vmcs.primary_proc_controls[9] == 0b1 then {
    vmcs.exit_instr_length = (decode_pos - insn_start)[31..0];
    throw VMExit(VMEXIT_INVLPG, linear_addr)
  }
}

// For intercepted VMX instructions and INVPCID the VMCS describes the operands.
// Decode only, without reading the descriptor. The exit qualification
// holds the displacement (plus next RIP for RIP-relative addressing).
// SDM Vol.3C §§28.1, 30.2.1 and Tables 30-9, 30-14, 30-15.
val vmx_exit_descriptor : (dword, byte, Prefixes) -> unit
function vmx_exit_descriptor(reason, modrm, pfx) = {
  let md = modrm[7..6];
  let rm = modrm[2..0];
  let asz = get_address_size(pfx);
  var info : dword = undefined;
  if reason == VMEXIT_INVEPT | reason == VMEXIT_INVPCID |
     reason == VMEXIT_VMREAD | reason == VMEXIT_VMWRITE then
    info[31..28] = pfx.rex_r @ modrm[5..3];
  info[10] = bool_to_bit(md == 0b11);
  if md == 0b11 then {
    // VMREAD and VMWRITE register forms have no displacement.
    info[6..3] = pfx.rex_b @ rm;
    vmcs.exit_instr_info = info;
    vmx_exit_vmx_insn(reason)
  };
  info[27] = bitzero;
  info[22] = bitone; // no index unless decoded below
  var seg : segreg_idx = DS;
  var disp : qword = zeros();
  if asz == 16 then {
    info[9..7] = 0b000;
    // SDM Vol.2A Table 2-1. Pairs use BX or BP as the base
    // and SI or DI as the index. There is no SIB byte.
    let bp = rm == 0b010 | rm == 0b011 | (rm == 0b110 & md != 0b00);
    if bp then seg = SS;
    info[26..23] = match rm {
      0b100 => 0x6, 0b101 => 0x7,
      _ => if bp then 0x5 else 0x3,
    };
    if rm[2] == bitzero then {
      info[1..0] = 0b00;
      info[22] = bitzero;
      info[21..18] = 0b011 @ rm[0]
    };
    if md == 0b00 & rm == 0b110 then info[27] = bitone;
    if md == 0b01 then disp = sign_extend(fetch(1))
    else if md == 0b10 | info[27] == bitone then disp = sign_extend(fetch(2))
  } else {
    info[9..7] = if asz == 64 then 0b010 else 0b001;
    var base = rm;
    if rm == 0b100 then {
      let sib = fetch(1);
      base = sib[2..0];
      info[1..0] = sib[7..6];
      info[21..18] = pfx.rex_x @ sib[5..3];
      if info[21..18] != 0x4 then info[22] = bitzero
    };
    info[26..23] = pfx.rex_b @ base;
    seg = base_default_seg(base, unsigned(md), pfx);
    if md == 0b00 & base == 0b101 then info[27] = bitone;
    if md == 0b01 then disp = sign_extend(fetch(1))
    else if md == 0b10 | info[27] == bitone then disp = sign_extend(fetch(4));
    if cur_mode == LongMode & md == 0b00 & rm == 0b101 then disp = disp + decode_pos
  };
  // Only INVPCID checks privilege before the VM exit.
  if reason == VMEXIT_INVPCID & cur_cpl != 0 then raise_GP0();
  if info[22] == bitone then {
    info[1..0] = undefined;
    info[21..18] = undefined
  };
  if info[27] == bitone then info[26..23] = undefined;
  if asz == 16 then disp[63..16] = undefined;
  if asz == 32 then disp[63..32] = undefined;
  info[17..15] = to_bits(3, resolve_seg(pfx, seg));
  vmcs.exit_instr_info = info;
  vmcs.exit_instr_length = (decode_pos - insn_start)[31..0];
  throw VMExit(reason, disp)
}

// SDM Vol. 3C §§28.1.1, 28.1.3. The privilege check precedes
// interception. The counter-index check follows interception.
val vmx_exit_if_rdpmc : unit -> unit
function vmx_exit_if_rdpmc() = {
  if in_vmx_non_root & vmcs.primary_proc_controls[11] == bitone &
     (cur_cpl == 0 | CR4[8] == bitone) then {
    vmcs.exit_instr_length = (decode_pos - insn_start)[31..0];
    throw VMExit(VMEXIT_RDPMC, zeros())
  }
}

// SDM Vol. 3C §28.3. The model advertises offsetting but no
// scaling. The offset applies to TSC reads after interception.
val vmx_tsc_offset : unit -> qword
function vmx_tsc_offset() =
  vmcs.tsc_offset & sign_extend(bool_to_bit(in_vmx_non_root &
                                             vmcs.primary_proc_controls[3] == bitone))

// RDTSC exit: primary_proc_controls bit 12 (SDM §25.1, Table 25-6)
val vmx_exit_if_rdtsc : unit -> unit
function vmx_exit_if_rdtsc() = {
  if in_vmx_non_root & vmcs.primary_proc_controls[12] == 0b1 then {
    vmcs.exit_instr_length = (decode_pos - insn_start)[31..0];
    throw VMExit(VMEXIT_RDTSC, 0x0000000000000000)
  }
}

// MSR bitmap helper (SDM §25.1.3):
// Returns true if the bitmap indicates VM exit for the given MSR.
// The 4KB bitmap has 4 regions of 1KB each:
//   0x000: Read bitmap for MSRs 0x00000000–0x00001FFF
//   0x400: Read bitmap for MSRs 0xC0000000–0xC0001FFF
//   0x800: Write bitmap for MSRs 0x00000000–0x00001FFF
//   0xC00: Write bitmap for MSRs 0xC0000000–0xC0001FFF
val vmx_check_msr_bitmap : (dword, bool) -> bool
function vmx_check_msr_bitmap(msr_idx, is_write) = {
  // Determine region base offset and MSR-relative index
  var region_base : qword = zeros();
  var msr_rel : bits(13) = zeros();
  var in_range : bool = false;

  if msr_idx <=_u 0x00001FFF then {
    region_base = if is_write then 0x0000000000000800 else zeros();
    msr_rel = msr_idx[12..0];
    in_range = true
  } else if msr_idx >=_u 0xC0000000 & msr_idx <=_u 0xC0001FFF then {
    region_base = if is_write then 0x0000000000000C00 else 0x0000000000000400;
    msr_rel = msr_idx[12..0];
    in_range = true
  };

  if ~(in_range) then {
    // MSR not covered by bitmap → exit unconditionally
    true
  } else {
    // msr_rel[12:3] = byte offset, msr_rel[2:0] = bit within byte
    let addr : qword = vmcs.msr_bitmap + region_base + zero_extend(msr_rel[12..3]);
    let byte_val : bits(8) = phys_read(addr);
    let bit_in_byte : range(0, 7) = unsigned(msr_rel[2..0]);
    byte_val[bit_in_byte] == 0b1
  }
}

// RDMSR exit: primary_proc_controls bit 28 (use MSR bitmaps) (SDM §25.1)
// If bit 28 = 0, all RDMSR exit unconditionally.
// If bit 28 = 1, consult MSR bitmap for the specific MSR (in ECX).
val vmx_exit_if_rdmsr : unit -> unit
function vmx_exit_if_rdmsr() = {
  if in_vmx_non_root then {
    let should_exit : bool = if vmcs.primary_proc_controls[28] == 0b0 then
      true  // No MSR bitmaps → exit unconditionally
    else
      vmx_check_msr_bitmap(v(RCX), false);
    if should_exit then {
      vmcs.exit_instr_length = (decode_pos - insn_start)[31..0];
      throw VMExit(VMEXIT_RDMSR, 0x0000000000000000)
    }
  }
}

// WRMSR exit: same control bit 28 as RDMSR
val vmx_exit_if_wrmsr : unit -> unit
function vmx_exit_if_wrmsr() = {
  if in_vmx_non_root then {
    let should_exit : bool = if vmcs.primary_proc_controls[28] == 0b0 then
      true
    else
      vmx_check_msr_bitmap(v(RCX), true);
    if should_exit then {
      vmcs.exit_instr_length = (decode_pos - insn_start)[31..0];
      throw VMExit(VMEXIT_WRMSR, 0x0000000000000000)
    }
  }
}

// MOV DR exit: primary_proc_controls bit 23 (SDM §25.1, Table 25-6)
val vmx_exit_if_dr_access : unit -> unit
function vmx_exit_if_dr_access() = {
  if in_vmx_non_root & vmcs.primary_proc_controls[23] == 0b1 then {
    vmcs.exit_instr_length = (decode_pos - insn_start)[31..0];
    throw VMExit(VMEXIT_DR_ACCESS, 0x0000000000000000)
  }
}

// I/O bitmap helper (SDM Vol. 3C §§27.6.4, 28.1.3).
// Bitmap A: ports 0x0000–0x7FFF (at vmcs.io_bitmap_a)
// Bitmap B: ports 0x8000–0xFFFF (at vmcs.io_bitmap_b)
// Any set bit or a transfer past port FFFFh causes an exit.
val vmx_check_io_bitmap : (word, operand_size) -> bool
function vmx_check_io_bitmap(port, size) = {
  let nbytes : bits(3) = match size {
    8  => 0b001,
    16 => 0b010,
    32 => 0b100,
    _  => 0b100,
  };
  var any_set : bool = false;
  foreach (i from 0 to 3) {
    if to_bits(3, i) <_u nbytes then {
      let p : bits(17) = zero_extend(port) + zero_extend(to_bits(3, i));
      if p[16] == 0b0 then {
        let port16 : word = p[15..0];
        let bitmap_base : qword = if port16[15] == 0b0 then vmcs.io_bitmap_a else vmcs.io_bitmap_b;
        // Bit index within the 32K-port region
        let bit_idx : bits(15) = port16[14..0];
        let addr : qword = bitmap_base + zero_extend(bit_idx[14..3]);
        let byte_val : bits(8) = phys_read(addr);
        let bit_in_byte : range(0, 7) = unsigned(bit_idx[2..0]);
        if byte_val[bit_in_byte] == 0b1 then any_set = true
      } else any_set = true
    }
  };
  any_set
}

enum IOForm = { IO_dx, IO_imm, IO_string, IO_rep_string }

// If bit 25 is set, the bitmaps take precedence over bit 24.
val check_io_access : (word, operand_size, bool, IOForm) -> unit
function check_io_access(port, size, is_in, form) = {
  // Check the TSS before an I/O exit (SDM Vol. 3C §28.1.1) and
  // before testing the REP count. Both vendors raise #GP for a
  // denied REP INS or REP OUTS even with a zero count.
  check_io_permission(port, if size == 64 then 4 else size / 8);
  let should_exit : bool =
    if in_vmx_non_root & vmcs.primary_proc_controls[25] == 0b1 then
      vmx_check_io_bitmap(port, size)
    else
      vmcs.primary_proc_controls[24] == 0b1;
  if in_vmx_non_root & should_exit then {
    // SDM Vol. 3C Table 30-5. Bits 6:4 are immediate, REP and string.
    let form_bits : qword = match form {
      IO_dx         => 0x0000000000000000,
      IO_imm        => 0x0000000000000040,
      IO_string     => 0x0000000000000010,
      IO_rep_string => 0x0000000000000030,
    };
    let size_enc : qword = match size {
      8  => 0x0000000000000000,
      16 => 0x0000000000000001,
      32 => 0x0000000000000003,
      64 => 0x0000000000000003,
    };
    let dir_bit : qword = if is_in then 0x0000000000000008 else 0x0000000000000000;
    let qual : qword = size_enc | dir_bit | form_bits | (zero_extend(port) << 16);
    vmcs.exit_instr_length = (decode_pos - insn_start)[31..0];
    throw VMExit(VMEXIT_IO_INSTRUCTION, qual)
  }
}

// PAUSE exit: primary_proc_controls bit 30 (SDM §25.1, Table 25-6)
val vmx_exit_if_pause : unit -> unit
function vmx_exit_if_pause() = {
  if in_vmx_non_root & vmcs.primary_proc_controls[30] == 0b1 then {
    vmcs.exit_instr_length = (decode_pos - insn_start)[31..0];
    throw VMExit(VMEXIT_PAUSE, 0x0000000000000000)
  }
}

// WBINVD exit: secondary_proc_controls bit 6 (SDM §25.1, Table 25-7)
val vmx_exit_if_wbinvd : unit -> unit
function vmx_exit_if_wbinvd() = {
  if in_vmx_non_root then {
    // WBINVD exiting is controlled by secondary proc controls bit 6.
    // But also check activate-secondary (primary bit 31).
    if vmcs.primary_proc_controls[31] == 0b1 & vmcs.secondary_proc_controls[6] == 0b1 then {
      vmcs.exit_instr_length = (decode_pos - insn_start)[31..0];
      throw VMExit(VMEXIT_WBINVD, 0x0000000000000000)
    }
  }
}

// SDM Vol. 3C §28.3. RDTSCP and RDPID raise #UD when the secondary
// enable is clear. Inactive secondary controls count as zero.
val vmx_rdtscp_enabled : unit -> bool
function vmx_rdtscp_enabled() =
  ~(in_vmx_non_root) | (vmcs.primary_proc_controls[31] == 0b1 &
                        vmcs.secondary_proc_controls[3] == 0b1)

// SDM Vol.3C §28.3. IA32_XSS has no supported bits on this profile,
// so enabled XSAVES/XRSTORS cannot cause a bitmap-based VM exit.
val vmx_xsaves_enabled : unit -> bool
function vmx_xsaves_enabled() =
  ~(in_vmx_non_root) | (vmcs.primary_proc_controls[31] == bitone &
                        vmcs.secondary_proc_controls[20] == bitone)

// After the enable and privilege checks, bit 12 of the primary
// controls intercepts RDTSCP, just as for RDTSC (SDM §28.1).
val vmx_exit_if_rdtscp : unit -> unit
function vmx_exit_if_rdtscp() = {
  if in_vmx_non_root & vmcs.primary_proc_controls[12] == 0b1 then {
    vmcs.exit_instr_length = (decode_pos - insn_start)[31..0];
    throw VMExit(VMEXIT_RDTSCP, 0x0000000000000000)
  }
}

// SDM Vol. 3C §§28.1.3, 28.3. Compare the source to the read shadow
// before validating the guest-owned bits. Preserve host-owned bits
// from the actual CR, even when the shadow presents a different value.
val vmx_prepare_cr_write : (range(0, 15), gpr_idx, qword) -> qword
function vmx_prepare_cr_write(cr_idx, reg, source) = {
  if ~(in_vmx_non_root) then return source;
  let (owned, shadow_val, actual) : (qword, qword, qword) = match cr_idx {
    0 => (vmcs.cr0_guest_host_mask, vmcs.cr0_read_shadow, CR0),
    4 => (vmcs.cr4_guest_host_mask, vmcs.cr4_read_shadow, CR4),
    _ => (zeros(), zeros(), zeros()),
  };
  // Vol.3C §§27.6.7, 28.1.3. A matching active CR3 target suppresses
  // CR3-load exiting. Compare the source before applying MOV CR masks.
  let n = unsigned(vmcs.cr3_target_count);
  let target = (n > 0 & source == vmcs.cr3_target_0) |
               (n > 1 & source == vmcs.cr3_target_1) |
               (n > 2 & source == vmcs.cr3_target_2) |
               (n > 3 & source == vmcs.cr3_target_3);
  let cr3_exit = cr_idx == 3 & vmcs.primary_proc_controls[15] == bitone & ~(target);
  if cr3_exit | ((source ^ shadow_val) & owned) != zeros() then {
    // Table 30-3. MOV to CR has access type zero.
    let qual : qword = zero_extend(to_bits(4, reg) @ 0x0 @ to_bits(4, cr_idx));
    vmcs.exit_instr_length = (decode_pos - insn_start)[31..0];
    throw VMExit(VMEXIT_CR_ACCESS, qual)
  };
  let value = (source & ~(owned)) | (actual & owned);
  // Use the same mandatory bits as VM entry. Unrestricted guests
  // can clear PE and PG, subject to the ordinary paging checks.
  let unrestricted = vmcs.primary_proc_controls[31] == bitone &
                     vmcs.secondary_proc_controls[7] == bitone;
  let required : qword = match cr_idx {
    0 => if unrestricted then 0x0000000000000020 else 0x0000000080000021,
    4 => 0x0000000000002000,
    _ => zeros(),
  };
  if (value & required) != required then raise_GP0();
  value
}

// CR read: for CR0/CR4, return shadow value for masked bits (SDM §28.3).
// Returns true if the read was handled (caller should use returned value),
// false if no VMX interception needed.
val vmx_cr_read_shadow : range(0, 15) -> option(qword)
function vmx_cr_read_shadow(cr_idx) = {
  if in_vmx_non_root then {
    match cr_idx {
      0 => Some((CR0 & ~(vmcs.cr0_guest_host_mask)) | (vmcs.cr0_read_shadow & vmcs.cr0_guest_host_mask)),
      4 => Some((CR4 & ~(vmcs.cr4_guest_host_mask)) | (vmcs.cr4_read_shadow & vmcs.cr4_guest_host_mask)),
      _ => None(),
    }
  } else {
    None()
  }
}
