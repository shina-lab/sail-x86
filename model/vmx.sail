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

// VMXON and VMCS region addresses, bitmaps and the EPTP list: 4-KByte
// aligned and within the CPUID physical-address width (IA32_VMX_BASIC[48]
// is clear).
val vmx_valid_region : qword -> bool
function vmx_valid_region(pa) =
  pa[11..0] == 0x000 & pa[63..sizeof(MAXPHYADDR)] == zeros()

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

// "Use TPR shadow" (primary processor-based control 21): MOV to/from CR8
// that does not exit accesses VTPR, the 32-bit field at offset 80H of the
// virtual-APIC page, instead of the APIC TPR (SDM Vol.3C §30.3).  The
// virtual-APIC address is a host physical address, so the access bypasses
// EPT.
val vmx_tpr_shadow : unit -> bool
function vmx_tpr_shadow() = in_vmx_non_root & vmcs.primary_proc_controls[21] == 0b1

val read_vtpr : unit -> dword
function read_vtpr() = mem_read_event(32, acc_implicit, vmcs.virtual_apic_page_addr + 0x0000000000000080)

// Vol.3C §29.2.1.1. IA32_VMX_EPT_VPID_CAP advertises four levels,
// UC or WB, and no accessed/dirty flags. Bits 11:7 are reserved.
val vmx_valid_eptp : qword -> bool
function vmx_valid_eptp(eptp) =
  (eptp[11..0] == 0x018 | eptp[11..0] == 0x01E) &
  eptp[63..sizeof(MAXPHYADDR)] == zeros()

// Vol.3D §§A.2–A.3. The allowed 1-settings, shared by RDMSR and VM entry.
// Only controls that the model implements are allowed to be 1:
//   pin-based: external-interrupt and NMI exiting (no virtual NMIs or
//     preemption timer);
//   primary: no NMI-window, MWAIT or MONITOR exiting;
//   secondary: EPT, RDTSCP, VPID, WBINVD exiting, unrestricted guest,
//     INVPCID, VM functions and XSAVES. In particular, bit 26 (enable
//     user wait and pause) is clear.
let VMX_PIN_ALLOWED1 : dword = 0x0000001F
let VMX_PRIMARY_ALLOWED1 : dword = 0xDFB9FBFE
let VMX_SECONDARY_ALLOWED1 : dword = 0x001030EA

// VMX capability MSRs (SDM Vol.3C Appendix A), as RDMSR reports them and
// as the VM-entry checks enforce them.  IA32_VMX_BASIC[55] = 1, so the
// TRUE_*_CTLS MSRs govern the checks (Appendix A.2).  Bits 31:0 are the
// allowed 0-settings (a 1 there means the control must be 1), bits 63:32
// the allowed 1-settings (above).  Further restrictions:
//   exit: no IA32_PERF_GLOBAL_CTRL load.  "Acknowledge interrupt on exit"
//     must be 1: the platform hands the model an interrupt only by
//     acknowledging it, so it cannot leave one pending in the APIC;
//   entry: no IA32_PERF_GLOBAL_CTRL load, entry to SMM or dual-monitor
//     deactivation.
let VMX_BASIC              : qword = 0x0098040000000001
let VMX_PINBASED_CTLS      : qword = VMX_PIN_ALLOWED1 @ 0x00000016
let VMX_PROCBASED_CTLS     : qword = VMX_PRIMARY_ALLOWED1 @ 0x0401E172
let VMX_EXIT_CTLS          : qword = 0x003FEFFF0003EDFF
let VMX_ENTRY_CTLS         : qword = 0x0000D3FF000011FF
let VMX_TRUE_PINBASED_CTLS : qword = VMX_PIN_ALLOWED1 @ 0x00000016
let VMX_TRUE_PROCBASED_CTLS : qword = VMX_PRIMARY_ALLOWED1 @ 0x04006172
let VMX_TRUE_EXIT_CTLS     : qword = 0x003FEFFF0003EDFB
let VMX_TRUE_ENTRY_CTLS    : qword = 0x0000D3FF000011FB
let VMX_PROCBASED_CTLS2    : qword = VMX_SECONDARY_ALLOWED1 @ 0x00000000

// SDM Vol.3D §§A.7–A.8 and Vol.3C §26.8. VMXON and both VMCS
// states use the same bounds, except that an unrestricted guest can
// clear PE and PG. VMXE must be set throughout VMX operation.
// IA32_VMX_CR4_FIXED1 is cr4_supported_mask().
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

// A control field satisfies a capability MSR: every must-be-1 bit set and
// no bit set that is not allowed to be 1 (SDM Vol.3C §29.2.1.1).
val vmx_ctls_ok : (dword, qword) -> bool
function vmx_ctls_ok(value, cap) =
  (value & cap[31..0]) == cap[31..0] & (value & ~(cap[63..32])) == zeros()

// A physical address within MAXPHYADDR.
val vmx_phys_ok : qword -> bool
function vmx_phys_ok(pa) = phys_addr_ok(pa)

// SDM Vol.3C §§29.2.1.2–3. A nonempty MSR list must be 16-byte
// aligned and the final byte must fit the physical address width.
val vmx_valid_msr_list : (qword, dword) -> bool
function vmx_valid_msr_list(addr, count) = {
  let last : qword = addr + (zero_extend(64, count) << 4) - 1;
  count == zeros() | (addr[3..0] == 0x0 &
    (addr | last)[63..sizeof(MAXPHYADDR)] == zeros())
}

// The VM-entry interruption-information field of a valid event (SDM
// Vol.3C §29.2.1.3): no reserved type (1); NMI vector 2; hardware exception vector at most 31; an error code
// exactly for a hardware exception that has one, outside unrestricted
// real mode, with bits 31:16 clear; reserved bits 30:12 clear; an
// instruction length of 1 to 15 for a software interrupt or exception.
val vmx_injection_ok : unit -> bool
function vmx_injection_ok() = {
  let info = vmcs.entry_interruption_info;
  let vec : bits(8) = info[7..0];
  let typ : bits(3) = info[10..8];
  let unrestricted : bool = vmcs.primary_proc_controls[31] == 0b1
                          & vmcs.secondary_proc_controls[7] == 0b1;
  let wants_ec : bool =
    (~(unrestricted) | vmcs.guest_cr0[0] == 0b1) & typ == 0b011
    & (vec == 0x08 | vec == 0x0A | vec == 0x0B | vec == 0x0C | vec == 0x0D
       | vec == 0x0E | vec == 0x11);
  let len = unsigned(vmcs.entry_instr_length);
  // This processor supports MTF. A pending MTF exit can be injected even
  // when the monitor trap flag is clear (SDM Vol.3C §29.6.2).
  (typ != 0b111 | vec == 0x00)
  & typ != 0b001
  & (typ != 0b010 | vec == 0x02)
  & (typ != 0b011 | unsigned(vec) <= 31)
  & ((info[11] == 0b1) == wants_ec)
  & (info[11] == 0b0 | vmcs.entry_exception_errcode[31..16] == zeros())
  & info[30..12] == zeros()
  & (~(typ == 0b100 | typ == 0b101 | typ == 0b110) | (1 <= len & len <= 15))
}

// A valid IA32_PAT value: every entry a memory type 0, 1, 4, 5, 6 or 7
// (SDM Vol.3C §§29.2.2, 29.3.1.1).
val vmx_pat_ok : qword -> bool
function vmx_pat_ok(pat) = {
  var ok : bool = true;
  foreach (i from 0 to 7) {
    let t : bits(8) = pat[8 * i + 7 .. 8 * i];
    if ~(t == 0x00 | t == 0x01 | t == 0x04 | t == 0x05 | t == 0x06 | t == 0x07) then
      ok = false
  };
  ok
}

// SDM Vol. 3C §29.2.1. Check the VM-execution, VM-exit and VM-entry controls.
val check_vmentry_controls : unit -> bool
function check_vmentry_controls() = {
  let pin = vmcs.pin_based_controls;
  let proc1 = vmcs.primary_proc_controls;
  let exit_ctl = vmcs.exit_controls;
  let entry_ctl = vmcs.entry_controls;
  // With "activate secondary controls" 0 the secondary controls are not
  // checked and act as 0, even their reserved bits (SDM Vol. 3C §29.2.1.1).
  let sec : dword = if proc1[31] == 0b1 then vmcs.secondary_proc_controls else zeros();

  if ~(vmx_ctls_ok(pin, VMX_TRUE_PINBASED_CTLS)) then return false;
  if ~(vmx_ctls_ok(proc1, VMX_TRUE_PROCBASED_CTLS)) then return false;
  if ~(vmx_ctls_ok(sec, VMX_PROCBASED_CTLS2)) then return false;
  if ~(vmx_ctls_ok(exit_ctl, VMX_TRUE_EXIT_CTLS)) then return false;
  if ~(vmx_ctls_ok(entry_ctl, VMX_TRUE_ENTRY_CTLS)) then return false;

  // CR3-target count must not exceed 4 (SDM §27.2.1.1)
  if unsigned(vmcs.cr3_target_count) > 4 then return false;

  // I/O and MSR bitmap addresses: 4-KByte aligned, within MAXPHYADDR
  if proc1[25] == 0b1 then {
    if ~(vmx_valid_region(vmcs.io_bitmap_a)) then return false;
    if ~(vmx_valid_region(vmcs.io_bitmap_b)) then return false
  };
  if proc1[28] == 0b1 & ~(vmx_valid_region(vmcs.msr_bitmap)) then return false;

  // If "use TPR shadow" (bit 21) (SDM Vol.3C §29.2.1.1): the virtual-APIC
  // address must be 4-KByte aligned; without virtual-interrupt delivery
  // (not supported) bits 31:4 of the TPR threshold must be 0; and without
  // "virtualize APIC accesses" (not supported) the TPR threshold[3:0] must
  // not exceed VTPR[7:4].
  if proc1[21] == 0b1 then {
    if ~(vmx_valid_region(vmcs.virtual_apic_page_addr)) then return false;
    if vmcs.tpr_threshold[31..4] != zeros() then return false;
    let vtpr = read_vtpr();
    if unsigned(vmcs.tpr_threshold[3..0]) > unsigned(vtpr[7..4]) then return false
  };

  // EPT, VPID and VM-function controls (SDM §29.2.1.1)
  if sec[1] == 0b1 & ~(vmx_valid_eptp(vmcs.ept_pointer)) then return false;
  if sec[5] == 0b1 & vmcs.vpid == 0x0000 then return false;
  if sec[7] == 0b1 & sec[1] == 0b0 then return false;
  if sec[13] == 0b1 then {
    if vmcs.vm_function_controls[63..1] != zeros() then return false;
    if vmcs.vm_function_controls[0] == 0b1
       & (sec[1] == 0b0 | ~(vmx_valid_region(vmcs.eptp_list_address))) then return false
  };

  // VM-exit and VM-entry MSR areas: 16-byte aligned, last byte within
  // MAXPHYADDR (SDM §29.2.1.2, §29.2.1.3)
  if ~(vmx_valid_msr_list(vmcs.exit_msr_store_addr, vmcs.exit_msr_store_count)) then return false;
  if ~(vmx_valid_msr_list(vmcs.exit_msr_load_addr, vmcs.exit_msr_load_count)) then return false;
  if ~(vmx_valid_msr_list(vmcs.entry_msr_load_addr, vmcs.entry_msr_load_count)) then return false;

  // VM-entry event injection (SDM §29.2.1.3)
  if vmcs.entry_interruption_info[31] == 0b1 & ~(vmx_injection_ok()) then return false;

  true
}

// Guest-state checks (SDM Vol.3C §29.3.1).
val valid_vm86_segment : (word, qword, dword, dword) -> bool
function valid_vm86_segment(selector, base, limit, access) =
  base == (zero_extend(64, selector) << 4) & limit == 0x0000FFFF & access == 0x000000F3

// Access-rights bits common to the usable segment registers other than in
// virtual-8086 mode: present, reserved bits 11:8 and 31:17 clear, and the
// granularity consistent with the limit (SDM §29.3.1.2).
val vmx_seg_common_ok : (dword, dword) -> bool
function vmx_seg_common_ok(limit, access) =
  access[7] == 0b1 & access[11..8] == 0x0 & access[31..17] == zeros()
  & (limit[11..0] == 0xFFF | access[15] == 0b0)
  & (limit[31..20] == 0x000 | access[15] == 0b1)

// DS, ES, FS or GS: when usable, an accessed data or readable code
// segment, S = 1, and outside unrestricted guest a DPL not below the RPL
// for data and nonconforming code.
val vmx_data_seg_ok : (word, dword, dword, bool) -> bool
function vmx_data_seg_ok(sel, limit, access, unrestricted) =
  access[16] == 0b1
  | (access[0] == 0b1 & (access[3] == 0b0 | access[1] == 0b1) & access[4] == 0b1
     & (unrestricted | access[3..2] == 0b11 | unsigned(access[6..5]) >= unsigned(sel[1..0]))
     & vmx_seg_common_ok(limit, access))

val check_vmentry_guest_segments : (bool, bool, bool) -> bool
function check_vmentry_guest_segments(ia32e, unrestricted, vm86) = {
  let cs_ar = vmcs.guest_cs_access;
  let ss_ar = vmcs.guest_ss_access;
  let tr_ar = vmcs.guest_tr_access;
  let ldtr_ar = vmcs.guest_ldtr_access;
  let ldtr_usable : bool = ldtr_ar[16] == 0b0;

  // Selectors
  if vmcs.guest_tr_selector[2] == 0b1 then return false;
  if ldtr_usable & vmcs.guest_ldtr_selector[2] == 0b1 then return false;
  if ~(vm86) & ~(unrestricted)
     & vmcs.guest_ss_selector[1..0] != vmcs.guest_cs_selector[1..0] then return false;

  // Bases
  if ~(is_canonical_linear(vmcs.guest_tr_base)) then return false;
  if ~(is_canonical_linear(vmcs.guest_fs_base)) then return false;
  if ~(is_canonical_linear(vmcs.guest_gs_base)) then return false;
  if ldtr_usable & ~(is_canonical_linear(vmcs.guest_ldtr_base)) then return false;
  if vmcs.guest_cs_base[63..32] != zeros() then return false;
  if ss_ar[16] == 0b0 & vmcs.guest_ss_base[63..32] != zeros() then return false;
  if vmcs.guest_ds_access[16] == 0b0 & vmcs.guest_ds_base[63..32] != zeros() then return false;
  if vmcs.guest_es_access[16] == 0b0 & vmcs.guest_es_base[63..32] != zeros() then return false;

  if vm86 then {
    // Virtual-8086 mode uses fixed segment caches, including a data-type
    // CS cache.
    if ~(valid_vm86_segment(vmcs.guest_cs_selector, vmcs.guest_cs_base,
                           vmcs.guest_cs_limit, cs_ar)) then return false;
    if ~(valid_vm86_segment(vmcs.guest_ss_selector, vmcs.guest_ss_base,
                           vmcs.guest_ss_limit, ss_ar)) then return false;
    if ~(valid_vm86_segment(vmcs.guest_ds_selector, vmcs.guest_ds_base,
                           vmcs.guest_ds_limit, vmcs.guest_ds_access)) then return false;
    if ~(valid_vm86_segment(vmcs.guest_es_selector, vmcs.guest_es_base,
                           vmcs.guest_es_limit, vmcs.guest_es_access)) then return false;
    if ~(valid_vm86_segment(vmcs.guest_fs_selector, vmcs.guest_fs_base,
                           vmcs.guest_fs_limit, vmcs.guest_fs_access)) then return false;
    if ~(valid_vm86_segment(vmcs.guest_gs_selector, vmcs.guest_gs_base,
                           vmcs.guest_gs_limit, vmcs.guest_gs_access)) then return false
  } else {
    // CS: accessed code (or, with unrestricted guest, accessed read/write
    // data), S = 1, present, DPL per type, never unusable.
    let cs_type = cs_ar[3..0];
    let ss_dpl = unsigned(ss_ar[6..5]);
    let cs_dpl = unsigned(cs_ar[6..5]);
    if ~(cs_type == 0x9 | cs_type == 0xB | cs_type == 0xD | cs_type == 0xF
         | (unrestricted & cs_type == 0x3)) then return false;
    if cs_ar[4] == 0b0 | cs_ar[16] == 0b1 then return false;
    if ~(vmx_seg_common_ok(vmcs.guest_cs_limit, cs_ar)) then return false;
    if cs_type == 0x3 & cs_dpl != 0 then return false;
    if (cs_type == 0x9 | cs_type == 0xB) & cs_dpl != ss_dpl then return false;
    if (cs_type == 0xD | cs_type == 0xF) & cs_dpl > ss_dpl then return false;
    if ia32e & cs_ar[13] == 0b1 & cs_ar[14] == 0b1 then return false;

    // SS: when usable, read/write data with S = 1; its DPL is the RPL
    // outside unrestricted guest, and 0 for a data-type CS or in real
    // mode.
    if ss_ar[16] == 0b0 then {
      if ~(ss_ar[3..0] == 0x3 | ss_ar[3..0] == 0x7) | ss_ar[4] == 0b0 then return false;
      if ~(vmx_seg_common_ok(vmcs.guest_ss_limit, ss_ar)) then return false
    };
    if ~(unrestricted) & ss_dpl != unsigned(vmcs.guest_ss_selector[1..0]) then return false;
    if (cs_type == 0x3 | vmcs.guest_cr0[0] == 0b0) & ss_dpl != 0 then return false;

    if ~(vmx_data_seg_ok(vmcs.guest_ds_selector, vmcs.guest_ds_limit,
                         vmcs.guest_ds_access, unrestricted)) then return false;
    if ~(vmx_data_seg_ok(vmcs.guest_es_selector, vmcs.guest_es_limit,
                         vmcs.guest_es_access, unrestricted)) then return false;
    if ~(vmx_data_seg_ok(vmcs.guest_fs_selector, vmcs.guest_fs_limit,
                         vmcs.guest_fs_access, unrestricted)) then return false;
    if ~(vmx_data_seg_ok(vmcs.guest_gs_selector, vmcs.guest_gs_limit,
                         vmcs.guest_gs_access, unrestricted)) then return false
  };

  // TR: a busy TSS (64-bit, or also 16-bit outside IA-32e mode), S = 0,
  // usable.
  let tr_type = tr_ar[3..0];
  if ~(tr_type == 0xB | (~(ia32e) & tr_type == 0x3)) then return false;
  if tr_ar[4] == 0b1 | tr_ar[16] == 0b1 then return false;
  if ~(vmx_seg_common_ok(vmcs.guest_tr_limit, tr_ar)) then return false;

  // LDTR: when usable, an LDT descriptor with S = 0.
  if ldtr_usable then {
    if ldtr_ar[3..0] != 0x2 | ldtr_ar[4] == 0b1 then return false;
    if ~(vmx_seg_common_ok(vmcs.guest_ldtr_limit, ldtr_ar)) then return false
  };

  // GDTR and IDTR (§29.3.1.3)
  if ~(is_canonical_linear(vmcs.guest_gdtr_base)) then return false;
  if ~(is_canonical_linear(vmcs.guest_idtr_base)) then return false;
  if vmcs.guest_gdtr_limit[31..16] != zeros() then return false;
  if vmcs.guest_idtr_limit[31..16] != zeros() then return false;

  true
}

val check_vmentry_guest_state : unit -> bool
function check_vmentry_guest_state() = {
  let entry_ctl = vmcs.entry_controls;
  let ia32e : bool = entry_ctl[9] == 0b1;
  let load_debug : bool = entry_ctl[2] == 0b1;
  let unrestricted : bool = vmcs.primary_proc_controls[31] == 0b1
                          & vmcs.secondary_proc_controls[7] == 0b1;
  let cr0 = vmcs.guest_cr0;
  let cr4 = vmcs.guest_cr4;
  let rflags = vmcs.guest_rflags;
  let vm86 : bool = rflags[17] == 0b1;

  // Control registers, debug registers and MSRs (§29.3.1.1).  With
  // unrestricted guest, PE and PG need not be set.
  if ~(vmx_valid_cr0(cr0, unrestricted) & vmx_valid_cr4(cr4)) then return false;
  if cr0[31] == 0b1 & cr0[0] == 0b0 then return false;
  if load_debug then {
    if (vmcs.guest_debugctl & 0xFFFFFFFFFFFF003C) != zeros() then return false;
    if vmcs.guest_dr7[63..32] != zeros() then return false
  };
  if ia32e & (cr0[31] == 0b0 | cr4[5] == 0b0) then return false;
  if ~(ia32e) & cr4[17] == 0b1 then return false;
  if ~(vmx_phys_ok(vmcs.guest_cr3)) then return false;
  if ~(is_canonical_linear(vmcs.guest_sysenter_esp)) then return false;
  if ~(is_canonical_linear(vmcs.guest_sysenter_eip)) then return false;
  if entry_ctl[14] == 0b1 & ~(vmx_pat_ok(vmcs.guest_pat)) then return false;
  if entry_ctl[15] == 0b1 then {
    let efer = vmcs.guest_efer;
    if (efer & 0xFFFFFFFFFFFFF2FE) != zeros() then return false;
    if (efer[10] == 0b1) != ia32e then return false;
    if cr0[31] == 0b1 & efer[8] != efer[10] then return false
  };

  // Segments, GDTR and IDTR (§29.3.1.2, §29.3.1.3)
  if ~(check_vmentry_guest_segments(ia32e, unrestricted, vm86)) then return false;

  // RIP and RFLAGS (§29.3.1.4)
  let cs_l : bool = vmcs.guest_cs_access[13] == 0b1;
  if ia32e & cs_l then {
    if ~(is_canonical_linear(vmcs.guest_rip)) then return false
  } else {
    if vmcs.guest_rip[63..32] != zeros() then return false
  };
  if (rflags & 0xFFFFFFFFFFC0802A) != 0x0000000000000002 then return false;
  if vm86 & (ia32e | cr0[0] == 0b0) then return false;
  let info = vmcs.entry_interruption_info;
  let injecting : bool = info[31] == 0b1;
  let inj_type : bits(3) = info[10..8];
  let inj_vec : bits(8) = info[7..0];
  let inj_extint : bool = injecting & inj_type == 0b000;
  let inj_nmi : bool = injecting & inj_type == 0b010;
  if inj_extint & rflags[9] == 0b0 then return false;

  // Non-register state (§29.3.1.5).  Activity states: active, HLT and
  // wait-for-SIPI (IA32_VMX_MISC[8:6]); HLT needs SS.DPL 0 and admits
  // only external interrupts, NMIs, #DB and #MC; wait-for-SIPI admits no
  // event.
  let activity = vmcs.guest_activity_state;
  if ~(activity == 0x00000000 | activity == 0x00000001 | activity == 0x00000003) then
    return false;
  if activity == 0x00000001 then {
    if vmcs.guest_ss_access[6..5] != 0b00 then return false;
    if injecting & ~(inj_type == 0b000 | inj_type == 0b010
                    | (inj_type == 0b011 & (inj_vec == 0x01 | inj_vec == 0x12))) then
      return false
  };
  if activity == 0x00000003 & injecting then return false;

  // Interruptibility state: bits 31:4 reserved (no SGX); not both STI and
  // MOV SS blocking; STI blocking needs IF; no blocking by STI or MOV SS
  // in a non-active state or with an injected external interrupt; no MOV
  // SS blocking (nor NMI blocking, without virtual NMIs) with an injected
  // NMI; no SMI blocking outside SMM.  Whether STI blocking may accompany
  // an injected NMI is model-specific (§29.3.1.5), so either outcome is
  // possible.
  let intr = vmcs.guest_interruptibility;
  let sti_blk : bool = intr[0] == 0b1;
  let movss_blk : bool = intr[1] == 0b1;
  if intr[31..4] != zeros() then return false;
  if sti_blk & movss_blk then return false;
  if sti_blk & rflags[9] == 0b0 then return false;
  if (sti_blk | movss_blk) & activity != 0x00000000 then return false;
  if inj_extint & (sti_blk | movss_blk) then return false;
  if inj_nmi & (movss_blk | intr[3] == 0b1) then return false;
  if inj_nmi & sti_blk & (undefined : bool) then return false;
  if intr[2] == 0b1 then return false;

  // Pending debug exceptions: B3-B0, enabled breakpoint and BS only; in a
  // blocking or HLT state BS is set exactly for a pending single step
  // (TF = 1 and IA32_DEBUGCTL.BTF = 0).
  let pend = vmcs.guest_pending_dbg_exc;
  if (pend & 0xFFFFFFFFFFFFAFF0) != zeros() then return false;
  if sti_blk | movss_blk | activity == 0x00000001 then {
    let debugctl : qword = if load_debug then vmcs.guest_debugctl else IA32_DEBUGCTL;
    let single_step : bool = rflags[8] == 0b1 & debugctl[1] == 0b0;
    if (pend[14] == 0b1) != single_step then return false
  };

  true
}

// The VMCS link pointer (§29.3.1.5): either all ones, or the 4-KByte
// aligned address of a region that starts with the VMCS revision
// identifier and a clear shadow-VMCS indicator (no VMCS shadowing).
val check_vmentry_link_pointer : unit -> bool
function check_vmentry_link_pointer() = {
  let link = vmcs.guest_vmcs_link_pointer;
  link == ones()
  | (vmx_valid_region(link) & host_phys_read(32, link) == VMCS_REVISION_ID)
}

// Host-state checks (SDM Vol.3C §29.2.2-§29.2.4).
val check_vmentry_host_state : unit -> bool
function check_vmentry_host_state() = {
  let host64 : bool = vmcs.exit_controls[9] == 0b1;

  // Control registers and MSRs (§29.2.2)
  if ~(vmx_valid_cr0(vmcs.host_cr0, false) & vmx_valid_cr4(vmcs.host_cr4)) then return false;
  if ~(vmx_phys_ok(vmcs.host_cr3)) then return false;
  if ~(is_canonical_linear(vmcs.host_sysenter_esp)) then return false;
  if ~(is_canonical_linear(vmcs.host_sysenter_eip)) then return false;
  if vmcs.exit_controls[19] == 0b1 & ~(vmx_pat_ok(vmcs.host_pat)) then return false;
  if vmcs.exit_controls[21] == 0b1 then {
    // Only SCE, LME, LMA and NXE are defined; LMA and LME match the
    // host address-space size.
    if (vmcs.host_efer & 0xFFFFFFFFFFFFF2FE) != zeros() then return false;
    if (vmcs.host_efer[10] == 0b1) != host64 then return false;
    if (vmcs.host_efer[8] == 0b1) != host64 then return false
  };

  // Segment and descriptor-table registers (§27.2.3): RPL and TI clear;
  // CS and TR not null, nor SS for a 32-bit host; canonical bases.
  if vmcs.host_es_selector[2..0] != 0b000 then return false;
  if vmcs.host_cs_selector[2..0] != 0b000 then return false;
  if vmcs.host_ss_selector[2..0] != 0b000 then return false;
  if vmcs.host_ds_selector[2..0] != 0b000 then return false;
  if vmcs.host_fs_selector[2..0] != 0b000 then return false;
  if vmcs.host_gs_selector[2..0] != 0b000 then return false;
  if vmcs.host_tr_selector[2..0] != 0b000 then return false;
  if vmcs.host_cs_selector == 0x0000 then return false;
  if vmcs.host_tr_selector == 0x0000 then return false;
  if ~(host64) & vmcs.host_ss_selector == 0x0000 then return false;
  if ~(is_canonical_linear(vmcs.host_fs_base)) then return false;
  if ~(is_canonical_linear(vmcs.host_gs_base)) then return false;
  if ~(is_canonical_linear(vmcs.host_gdtr_base)) then return false;
  if ~(is_canonical_linear(vmcs.host_idtr_base)) then return false;
  if ~(is_canonical_linear(vmcs.host_tr_base)) then return false;

  // Address-space size (§27.2.4): a 64-bit host exactly when VM entry
  // starts in IA-32e mode; only a 64-bit host can enter an IA-32e guest.
  if host64 != (EFER[10] == 0b1) then return false;
  if host64 then {
    if vmcs.host_cr4[5] == 0b0 then return false;  // PAE
    if ~(is_canonical_linear(vmcs.host_rip)) then return false
  } else {
    if vmcs.entry_controls[9] == 0b1 then return false;
    if vmcs.host_cr4[17] == 0b1 then return false;  // PCIDE
    if vmcs.host_rip[63..32] != zeros() then return false
  };

  true
}

// The MSR-load loop of vm_exit_load_host, in a function of its own: Lean
// 4.32's `do` elaborator fails on it inline.
val vm_exit_msr_load : unit -> unit
function vm_exit_msr_load() = {
  var msr_off : qword = zeros();
  var msr_rem : dword = vmcs.exit_msr_load_count;
  while unsigned(msr_rem) > 0 do {
    let entry_addr : qword = vmcs.exit_msr_load_addr + msr_off;
    let msr_idx : dword = host_phys_read(entry_addr);
    let msr_val : qword = host_phys_read(entry_addr + 8);
    match msr_idx {
      // A value WRMSR would #GP on is a VMX abort (SDM §28.7), which the
      // model does not have; it leaves IA32_EFER as it is.
      0xC0000080 => if efer_write_ok(msr_val) then efer_write(msr_val),
      0xC0000100 => SegCache[FS].seg_base = msr_val,
      0xC0000101 => SegCache[GS].seg_base = msr_val,
      0xC0000102 => KERNEL_GS_BASE = msr_val,
      _ => msr_write(msr_idx, msr_val),
    };
    msr_off = msr_off + 16;
    msr_rem = msr_rem - 1
  }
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

// Record the exit reason and load host state from the VMCS (SDM §28.5).
// Shared by VM exits and VM-entry failures, which skip the guest-state save.
val vm_exit_load_host : (dword, qword) -> unit
function vm_exit_load_host(reason, qual) = {
  vmx_mtf_pending = false;
  vmcs.exit_reason = reason;
  vmcs.exit_qualification = qual;

  // --- Load host state from VMCS (SDM §28.5) ---
  let host64 : bool = vmcs.exit_controls[9] == 0b1;
  // CR0: PE, MP, EM, TS, NE, WP, AM and PG are loaded; ET, CD, NW and the
  // reserved bits are not (§28.5.1). PE, NE and PG are fixed to 1 in VMX
  // operation (the host-state checks require them in host_cr0); they must be
  // loaded, as an unrestricted guest may have cleared PE and PG.
  let cr0_loaded : qword = 0x000000008005002F;
  CR0 = (CR0 & ~(cr0_loaded)) | (vmcs.host_cr0 & cr0_loaded);
  CR3 = vmcs.host_cr3;
  ptc_vmx_transition();
  __tlb_flush();
  CR4 = vmcs.host_cr4 | VMX_CR4_FIXED0;
  DR7 = 0x0000000000000400;
  IA32_DEBUGCTL = zeros();
  IA32_SYSENTER_CS = zero_extend(vmcs.host_sysenter_cs);
  IA32_SYSENTER_ESP = vmcs.host_sysenter_esp;
  IA32_SYSENTER_EIP = vmcs.host_sysenter_eip;
  if vmcs.exit_controls[19] == 0b1 then IA32_PAT = vmcs.host_pat;
  // Without "load IA32_EFER", LMA and LME follow the host address-space
  // size.
  if vmcs.exit_controls[21] == 0b1 then EFER = vmcs.host_efer
  else {
    EFER[10] = vmcs.exit_controls[9];
    EFER[8] = vmcs.exit_controls[9]
  };

  v(RSP) = vmcs.host_rsp;
  RIP = vmcs.host_rip;

  // Segment registers (SDM Vol. 3C §30.5.2): the host selectors. Usable
  // segments are flat (base 0, limit 4 GBytes), writable, accessed and
  // DPL 0; a null selector makes the register unusable with an otherwise
  // undefined cache. As in load_null_segment, seg_present tracks whether
  // the cache is usable. CS is 64-bit code for a 64-bit host, 32-bit code
  // otherwise.
  write_segreg(ES, vmcs.host_es_selector);
  write_segreg(CS, vmcs.host_cs_selector);
  write_segreg(SS, vmcs.host_ss_selector);
  write_segreg(DS, vmcs.host_ds_selector);
  write_segreg(FS, vmcs.host_fs_selector);
  write_segreg(GS, vmcs.host_gs_selector);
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

  // TR: a busy 32/64-bit TSS with limit 67H; LDTR unusable; GDTR and
  // IDTR limits FFFFH, even when the guest's IDT is empty.
  TR = vmcs.host_tr_selector;
  TR_base = vmcs.host_tr_base;
  TR_limit = 0x00000067;
  TR_type = 0xB;
  LDTR = 0x0000;
  LDTR_valid = false;
  LDTR_base = undefined;
  LDTR_limit = undefined;
  GDTR_base = vmcs.host_gdtr_base;
  GDTR_limit = 0xFFFF;
  IDTR_base = vmcs.host_idtr_base;
  IDTR_limit = 0xFFFF;

  // Processor mode from the host address-space size
  set_mode(if host64 then LongMode else ProtectedMode);

  // No blocking by STI or MOV SS in the host
  sti_shadow = 0;
  ss_shadow = 0;

  // Host is always CPL 0
  cur_cpl = 0;
  system_state = SysRunning;

  // --- VM-exit MSR load (SDM §28.5.4) ---
  // Load host MSRs from the MSR-load area.
  if unsigned(vmcs.exit_msr_load_count) > 0 then vm_exit_msr_load();

  // --- Return to VMX root operation ---
  in_vmx_non_root = false;
  ept_active = false;
  // A host using PAE paging reloads its PDPTEs from host CR3 (SDM §28.5.4).
  // A reserved bit in one is a VMX abort, which the model does not have:
  // the first use of the PDPTE is then a #PF.
  pae_pdptes = if pae_paging(CR0, CR4, EFER[10]) then Some(read_pae_pdptes(CR3)) else None();
  // A VM exit during event delivery ends that delivery: the host starts
  // with no exception being delivered.
  exception_depth = 0;
  // in_vmx_root remains true

  // RFLAGS: SDM §28.5.5: "RFLAGS is cleared, except bit 1 (always 1)"
  write_rflags(0x0000000000000002);
  RF = bitzero;
  VIF = bitzero;
  VIP = bitzero;

  // Transfer control to host RIP
  next_rip = Some(RIP)
}

// =========================================================================
// VM Entry (SDM Vol.3C Chapter 29)
//
// Called by VMLAUNCH/VMRESUME. Validates VMCS, loads guest state from
// the current VMCS into architectural registers, enters non-root.
// =========================================================================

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
      vmx_fail(VMXERR_VMLAUNCH_NONCLEAR);
      return ()
    }
  } else {
    if vmcs.launch_state != 0x00000001 then {
      vmx_fail(VMXERR_VMRESUME_NONLAUNCHED);
      return ()
    }
  };

  // SDM Vol.3C §§29.2–29.3. Control and host-state errors cause
  // VMfailValid before the processor starts loading guest state; a
  // guest-state failure is a VM-entry-failure VM exit (§29.8: reason 33
  // with bit 31 set).
  if ~(check_vmentry_controls()) then {
    vmx_fail(VMXERR_VMENTRY_INVALID_CTRL);
    return ()
  };
  if ~(check_vmentry_host_state()) then {
    vmx_fail(VMXERR_VMENTRY_INVALID_HOST);
    return ()
  };
  if ~(check_vmentry_guest_state()) then {
    vm_exit_load_host(0x80000000 | VMEXIT_ENTRY_FAIL_GUEST, zeros());
    return ()
  };
  // A bad VMCS link pointer reports exit qualification 4 (SDM §27.8).
  if ~(check_vmentry_link_pointer()) then {
    vm_exit_load_host(0x80000000 | VMEXIT_ENTRY_FAIL_GUEST, 0x0000000000000004);
    return ()
  };
  // A guest using PAE paging: its PDPTEs come from the guest-PDPTE fields
  // with EPT, else from the PDPT at guest CR3.  A reserved bit in a present
  // one fails VM entry with exit qualification 2 (SDM §27.3.1.6, §27.8).
  if pae_paging(vmcs.guest_cr0, vmcs.guest_cr4, vmcs.entry_controls[9]) then {
    let ept : bool = vmcs.primary_proc_controls[31] == 0b1
                   & vmcs.secondary_proc_controls[1] == 0b1;
    let pdptes = if ept then pae_pdptes_of_vector(vmcs.guest_pdpte)
                 else read_pae_pdptes(vmcs.guest_cr3);
    if ~(pae_pdptes_ok(pdptes)) then {
      vm_exit_load_host(0x80000000 | VMEXIT_ENTRY_FAIL_GUEST, 0x0000000000000002);
      return ()
    };
    pae_pdptes = Some(pdptes)
  } else pae_pdptes = None();

  // --- Load guest control registers and MSRs (SDM §27.3.2.1) ---
  CR0 = vmcs.guest_cr0;
  CR3 = vmcs.guest_cr3;
  ptc_vmx_transition();
  __tlb_flush();
  CR4 = vmcs.guest_cr4;
  if vmcs.entry_controls[2] == 0b1 then {
    DR7 = vmcs.guest_dr7;
    IA32_DEBUGCTL = vmcs.guest_debugctl
  };
  IA32_SYSENTER_CS = zero_extend(vmcs.guest_sysenter_cs);
  IA32_SYSENTER_ESP = vmcs.guest_sysenter_esp;
  IA32_SYSENTER_EIP = vmcs.guest_sysenter_eip;
  if vmcs.entry_controls[14] == 0b1 then IA32_PAT = vmcs.guest_pat;
  // Without "load IA32_EFER", LMA follows "IA-32e mode guest", and so does
  // LME if the guest's CR0.PG is 1; otherwise LME is unmodified (SDM
  // Vol.3C §27.3.2.1).
  if vmcs.entry_controls[15] == 0b1 then EFER = vmcs.guest_efer
  else {
    EFER[10] = vmcs.entry_controls[9];
    if vmcs.guest_cr0[31] == 0b1 then EFER[8] = vmcs.entry_controls[9]
  };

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
  SegCache[ES].seg_present = vmcs.guest_es_access[7] & ~(vmcs.guest_es_access[16]);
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
  SegCache[SS].seg_present = vmcs.guest_ss_access[7] & ~(vmcs.guest_ss_access[16]);
  SegCache[SS].seg_db = vmcs.guest_ss_access[14];
  SegCache[SS].seg_g = vmcs.guest_ss_access[15];
  SegCache[SS].seg_l = vmcs.guest_ss_access[13];

  write_segreg(DS, vmcs.guest_ds_selector);
  SegCache[DS].seg_base = vmcs.guest_ds_base;
  SegCache[DS].seg_limit = vmcs.guest_ds_limit;
  SegCache[DS].seg_type = vmcs.guest_ds_access[3..0];
  SegCache[DS].seg_s = vmcs.guest_ds_access[4];
  SegCache[DS].seg_dpl = unsigned(vmcs.guest_ds_access[6..5]);
  SegCache[DS].seg_present = vmcs.guest_ds_access[7] & ~(vmcs.guest_ds_access[16]);
  SegCache[DS].seg_db = vmcs.guest_ds_access[14];
  SegCache[DS].seg_g = vmcs.guest_ds_access[15];
  SegCache[DS].seg_l = vmcs.guest_ds_access[13];

  write_segreg(FS, vmcs.guest_fs_selector);
  SegCache[FS].seg_base = vmcs.guest_fs_base;
  SegCache[FS].seg_limit = vmcs.guest_fs_limit;
  SegCache[FS].seg_type = vmcs.guest_fs_access[3..0];
  SegCache[FS].seg_s = vmcs.guest_fs_access[4];
  SegCache[FS].seg_dpl = unsigned(vmcs.guest_fs_access[6..5]);
  SegCache[FS].seg_present = vmcs.guest_fs_access[7] & ~(vmcs.guest_fs_access[16]);
  SegCache[FS].seg_db = vmcs.guest_fs_access[14];
  SegCache[FS].seg_g = vmcs.guest_fs_access[15];
  SegCache[FS].seg_l = vmcs.guest_fs_access[13];

  write_segreg(GS, vmcs.guest_gs_selector);
  SegCache[GS].seg_base = vmcs.guest_gs_base;
  SegCache[GS].seg_limit = vmcs.guest_gs_limit;
  SegCache[GS].seg_type = vmcs.guest_gs_access[3..0];
  SegCache[GS].seg_s = vmcs.guest_gs_access[4];
  SegCache[GS].seg_dpl = unsigned(vmcs.guest_gs_access[6..5]);
  SegCache[GS].seg_present = vmcs.guest_gs_access[7] & ~(vmcs.guest_gs_access[16]);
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

  // --- Interruptibility state (SDM §27.3.2.5): blocking by STI or MOV
  // SS covers the first guest instruction ---
  sti_shadow = if vmcs.guest_interruptibility[0] == 0b1 then 2 else 0;
  ss_shadow = if vmcs.guest_interruptibility[1] == 0b1 then 2 else 0;

  // --- Activity state ---
  system_state = match vmcs.guest_activity_state {
    0x00000001 => SysHalted,
    0x00000003 => SysWaitForSIPI,
    _ => SysRunning,
  };

  // VM-entry MSR load (SDM Vol.3C §§29.4, 29.8). A failed entry reports
  // its one-based index. Earlier entries have already taken effect.
  var msr_fail : qword = zeros();
  if unsigned(vmcs.entry_msr_load_count) > 0 then {
    var msr_off : qword = zeros();
    var msr_idx_n : qword = zeros();
    var msr_rem : dword = vmcs.entry_msr_load_count;
    while unsigned(msr_rem) > 0 & msr_fail == zeros() do {
      let entry_addr : qword = vmcs.entry_msr_load_addr + msr_off;
      let header : qword = host_phys_read(entry_addr);
      let msr_idx = header[31..0];
      let msr_val : qword = host_phys_read(entry_addr + 8);
      msr_idx_n = msr_idx_n + 1;
      // The upper dword is reserved. FS/GS base and x2APIC registers
      // cannot be loaded from this area.
      if header[63..32] != zeros() | msr_idx == 0xC0000100 | msr_idx == 0xC0000101
         | msr_idx[31..8] == 0x000008 then msr_fail = msr_idx_n
      else match msr_idx {
        0xC0000080 =>
          if efer_write_ok(msr_val) then efer_write(msr_val)
          else msr_fail = msr_idx_n,
        0xC0000102 => KERNEL_GS_BASE = msr_val,
        _ => msr_write(msr_idx, msr_val),
      };
      msr_off = msr_off + 16;
      msr_rem = msr_rem - 1
    }
  };
  if msr_fail != zeros() then {
    vm_exit_load_host(0x80000000 | VMEXIT_ENTRY_FAIL_MSR, msr_fail);
    return ()
  };

  // --- Switch to VMX non-root ---
  in_vmx_non_root = true;
  // Cache EPT-active flag for fast phys_read/phys_write path
  ept_active = vmcs.primary_proc_controls[31] == 0b1
             & vmcs.secondary_proc_controls[1] == 0b1;

  // Mark as launched (for VMRESUME)
  if is_launch then vmcs.launch_state = 0x00000001;

  // --- VM-entry event injection (SDM §27.6) ---
  // If entry_interruption_info[31] (valid) is set, inject the event.  With
  // the "monitor trap flag" control, an MTF VM exit is then pending before
  // the first guest instruction (SDM Vol.3C §26.5.2); type 7 injects
  // just that pending MTF VM exit (§27.6.2).
  vmx_mtf_pending = false;
  if vmcs.entry_interruption_info[31] == 0b1 & vmcs.entry_interruption_info[10..8] == 0b111 then {
    vmx_mtf_pending = true;
    vmcs.entry_interruption_info = vmcs.entry_interruption_info & 0x7FFFFFFF
  } else if vmcs.entry_interruption_info[31] == 0b1 then {
    vmx_mtf_pending = vmcs.primary_proc_controls[27] == 0b1;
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
    // Injection bypasses the exception bitmap; a software interrupt or
    // exception pushes RIP plus the VM-entry instruction length (§27.6.1).
    next_event_type = Some(inj_type);
    next_event_injected = true;
    if inj_type == 0b100 | inj_type == 0b101 | inj_type == 0b110 then
      sw_return_rip = Some(RIP + zero_extend(vmcs.entry_instr_length));
    deliver_exception_fuel(64, inj_vec, ec, kind);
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
// Bits 3:0 = type, 4 = S, 6:5 = DPL, 7 = P, 13 = L, 14 = D/B, 15 = G,
// 16 = unusable (a data segment register without a usable segment).
val encode_seg_access : segreg_idx -> dword
function encode_seg_access(seg) = {
  zero_extend(SegCache[seg].seg_type)
  | (zero_extend(SegCache[seg].seg_s) << 4)
  | (to_bits(32, SegCache[seg].seg_dpl) << 5)
  | (zero_extend(SegCache[seg].seg_present) << 7)
  | (zero_extend(SegCache[seg].seg_l) << 13)
  | (zero_extend(SegCache[seg].seg_db) << 14)
  | (zero_extend(SegCache[seg].seg_g) << 15)
  | (if seg != CS & SegCache[seg].seg_present == 0b0 then 0x00010000 else 0x00000000)
}

// The MSR-store loop of complete_vm_exit, in a function of its own: Lean
// 4.32's `do` elaborator fails on it inline.
val vm_exit_msr_store : unit -> unit
function vm_exit_msr_store() = {
  var msr_off : qword = zeros();
  var msr_rem : dword = vmcs.exit_msr_store_count;
  while unsigned(msr_rem) > 0 do {
    let entry_addr : qword = vmcs.exit_msr_store_addr + msr_off;
    let msr_idx : dword = host_phys_read(entry_addr);
    let msr_val : qword = match msr_idx {
      0xC0000080 => EFER,
      0xC0000100 => SegCache[FS].seg_base,
      0xC0000101 => SegCache[GS].seg_base,
      0xC0000102 => KERNEL_GS_BASE,
      _ => msr_read(msr_idx),
    };
    host_phys_write(64, entry_addr + 8, msr_val);
    msr_off = msr_off + 16;
    msr_rem = msr_rem - 1
  }
}

val complete_vm_exit : (dword, qword) -> unit
function complete_vm_exit(reason, qual) = {
  // IDT-vectoring information: the event whose delivery the exit
  // interrupted (SDM §28.2.4), with the instruction length of a software
  // interrupt or exception.
  vmcs.idt_vectoring_info = vectoring_info;
  vmcs.idt_vectoring_errcode = vectoring_err;
  let vtype = vectoring_info[10..8];
  if vectoring_info[31] == 0b1 & (vtype == 0b100 | vtype == 0b101 | vtype == 0b110) then
    vmcs.exit_instr_length = vectoring_len;
  vectoring_info = zeros();
  sw_return_rip = None();
  // --- Save guest state to VMCS ---
  vmcs.guest_cr0 = CR0;
  vmcs.guest_cr3 = CR3;
  vmcs.guest_cr4 = CR4;
  // With EPT, the PDPTEs of a guest using PAE paging; undefined values for
  // any other guest (SDM §28.3.4).
  if ept_active then {
    if pae_paging(CR0, CR4, EFER[10]) then
      vmcs.guest_pdpte = pae_pdptes_to_vector(match pae_pdptes {
        Some(e) => e,
        None() => read_pae_pdptes(CR3),
      })
    else {
      foreach (i from 0 to 3) {
        let e : qword = undefined;
        vmcs.guest_pdpte[i] = e
      }
    }
  };
  // Debug controls, IA32_PAT and IA32_EFER per the "save" VM-exit
  // controls; the SYSENTER MSRs always (SDM §28.3.1).
  if vmcs.exit_controls[2] == 0b1 then {
    vmcs.guest_dr7 = DR7;
    vmcs.guest_debugctl = IA32_DEBUGCTL
  };
  if vmcs.exit_controls[18] == 0b1 then vmcs.guest_pat = IA32_PAT;
  if vmcs.exit_controls[20] == 0b1 then vmcs.guest_efer = EFER;
  vmcs.guest_sysenter_cs = IA32_SYSENTER_CS[31..0];
  vmcs.guest_sysenter_esp = IA32_SYSENTER_ESP;
  vmcs.guest_sysenter_eip = IA32_SYSENTER_EIP;

  // VMX_MISC[5]: the "IA-32e mode guest" entry control receives EFER.LMA.
  vmcs.entry_controls[9] = EFER[10];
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

  // Save interruptibility state: blocking by STI and by MOV SS
  vmcs.guest_interruptibility[1..0] =
    (if ss_shadow != 0 then 0b1 else 0b0) @ (if sti_shadow != 0 then 0b1 else 0b0);

  // exit_instr_length is set by the throwing instruction when applicable

  // VM-exit MSR lists use host physical addresses, outside EPT.
  ept_active = false;

  // --- VM-exit MSR store (SDM §30.4) ---
  // Save guest MSRs listed in the MSR-store area.
  if unsigned(vmcs.exit_msr_store_count) > 0 then vm_exit_msr_store();

  vm_exit_load_host(reason, qual)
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
  if reason == VMEXIT_INVEPT | reason == VMEXIT_INVVPID | reason == VMEXIT_INVPCID |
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
    let byte_val : bits(8) = host_phys_read(addr);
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
        let byte_val : bits(8) = host_phys_read(addr);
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

// The secondary processor-based control `n`, which counts as 0 unless the
// primary control "activate secondary controls" is set.
val vmx_secondary_on : range(0, 31) -> bool
function vmx_secondary_on(n) =
  vmcs.primary_proc_controls[31] == 0b1 & vmcs.secondary_proc_controls[n] == 0b1

// SDM Vol. 3C §28.3. RDTSCP and RDPID raise #UD when the secondary
// enable is clear. Inactive secondary controls count as zero.
val vmx_rdtscp_enabled : unit -> bool
function vmx_rdtscp_enabled() = ~(in_vmx_non_root) | vmx_secondary_on(3)

// SDM Vol.3C §28.3. IA32_XSS has no supported bits on this profile,
// so enabled XSAVES/XRSTORS cannot cause a bitmap-based VM exit.
val vmx_xsaves_enabled : unit -> bool
function vmx_xsaves_enabled() = ~(in_vmx_non_root) | vmx_secondary_on(20)

// After the enable and privilege checks, bit 12 of the primary
// controls intercepts RDTSCP, just as for RDTSC (SDM §28.1).
val vmx_exit_if_rdtscp : unit -> unit
function vmx_exit_if_rdtscp() = {
  if in_vmx_non_root & vmcs.primary_proc_controls[12] == 0b1 then {
    vmcs.exit_instr_length = (decode_pos - insn_start)[31..0];
    throw VMExit(VMEXIT_RDTSCP, 0x0000000000000000)
  }
}

// With "CR3-load exiting", MOV to CR3 exits "unless the value of its
// source operand is equal to one of the CR3-target values"; only the first
// CR3-target-count values are considered (SDM Vol.3C §28.1.3).
val cr3_is_target : qword -> bool
function cr3_is_target(value) = {
  let n = unsigned(vmcs.cr3_target_count);
  (n > 0 & value == vmcs.cr3_target_0) | (n > 1 & value == vmcs.cr3_target_1)
  | (n > 2 & value == vmcs.cr3_target_2) | (n > 3 & value == vmcs.cr3_target_3)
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
  let cr3_exit = cr_idx == 3 & vmcs.primary_proc_controls[15] == bitone & ~(cr3_is_target(source));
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

// In VMX operation, root included, a CR0 or CR4 value must respect the
// fixed bits (SDM Vol.3C §26.8); with "unrestricted guest", PE and PG
// may be 0.
val vmx_cr_fixed_check : (range(0, 15), qword) -> unit
function vmx_cr_fixed_check(cr_idx, value) =
  if in_vmx_root then {
    let ok : bool = match cr_idx {
      0 => vmx_valid_cr0(value, in_vmx_non_root & vmx_secondary_on(7)),
      4 => vmx_valid_cr4(value),
      _ => true,
    };
    if ~(ok) then raise_GP0()
  }

// MOV to CR8 with the TPR shadow: "bits 7:4 of VTPR are written with bits
// 3:0 of the source operand, and the remainder of VTPR (bits 3:0 and bits
// 31:8) are cleared", then TPR virtualization: without virtual-interrupt
// delivery, a VM exit occurs if VTPR[7:4] < TPR threshold[3:0] (SDM
// Vol.3C §30.3, §30.1.2).  The exit is trap-like, taken by step() after
// the instruction completes.
val write_vtpr : bits(4) -> unit
function write_vtpr(tpr) = {
  let vtpr : dword = zero_extend(tpr @ 0x0);
  mem_write_event(32, acc_implicit, vmcs.virtual_apic_page_addr + 0x0000000000000080, vtpr);
  if unsigned(tpr) < unsigned(vmcs.tpr_threshold[3..0]) then
    vmx_tpr_below_pending = true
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
      // MOV from CR8 with the TPR shadow reads VTPR[7:4] (SDM Vol.3C §30.3)
      8 => if vmx_tpr_shadow() then Some(zero_extend(read_vtpr()[7..4])) else None(),
      _ => None(),
    }
  } else {
    None()
  }
}

// CR0 as the guest reads it: in VMX non-root operation the host-owned
// bits come from the read shadow.
val vmx_guest_cr0 : unit -> qword
function vmx_guest_cr0() = match vmx_cr_read_shadow(0) { Some(v) => v, None() => CR0 }
