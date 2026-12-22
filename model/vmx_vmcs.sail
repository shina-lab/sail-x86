// x86-64 — VMX VMCS Field Access and Serialization
//
// SDM Vol.3C §27.11.2: VMCS field encodings.
// VMREAD and VMWRITE normalize high accesses to the corresponding full
// encoding and fold reserved upper bits into bit 31 before dispatch.
//
// VMCS field encoding format (SDM Table 27-22):
//   Bits 0: Access type (0=full, 1=high)
//   Bits 9..1: Field index
//   Bits 11..10: Field type (0=control, 1=VM-exit info, 2=guest, 3=host)
//   Bits 14..13: Field width (0=16-bit, 1=64-bit, 2=32-bit, 3=natural-width)
//   Bit 12: Reserved (0)

// =========================================================================
// VMCS Field Read
//
// Returns the field value as a 64-bit value (zero-extended for narrow fields).
// Returns None() for invalid encodings.
// =========================================================================

val vmcs_read_field : dword -> option(qword)
function vmcs_read_field(encoding) = {
  match encoding {
    // --- 16-bit control fields ---
    0x00000000 => Some(zero_extend(vmcs.vpid)),

    // --- 16-bit guest-state fields ---
    0x00000800 => Some(zero_extend(vmcs.guest_es_selector)),
    0x00000802 => Some(zero_extend(vmcs.guest_cs_selector)),
    0x00000804 => Some(zero_extend(vmcs.guest_ss_selector)),
    0x00000806 => Some(zero_extend(vmcs.guest_ds_selector)),
    0x00000808 => Some(zero_extend(vmcs.guest_fs_selector)),
    0x0000080A => Some(zero_extend(vmcs.guest_gs_selector)),
    0x0000080C => Some(zero_extend(vmcs.guest_ldtr_selector)),
    0x0000080E => Some(zero_extend(vmcs.guest_tr_selector)),

    // --- 16-bit host-state fields ---
    0x00000C00 => Some(zero_extend(vmcs.host_es_selector)),
    0x00000C02 => Some(zero_extend(vmcs.host_cs_selector)),
    0x00000C04 => Some(zero_extend(vmcs.host_ss_selector)),
    0x00000C06 => Some(zero_extend(vmcs.host_ds_selector)),
    0x00000C08 => Some(zero_extend(vmcs.host_fs_selector)),
    0x00000C0A => Some(zero_extend(vmcs.host_gs_selector)),
    0x00000C0C => Some(zero_extend(vmcs.host_tr_selector)),

    // --- 64-bit control fields ---
    0x00002000 => Some(vmcs.io_bitmap_a),
    0x00002002 => Some(vmcs.io_bitmap_b),
    0x00002004 => Some(vmcs.msr_bitmap),
    0x00002006 => Some(vmcs.exit_msr_store_addr),
    0x00002008 => Some(vmcs.exit_msr_load_addr),
    0x0000200A => Some(vmcs.entry_msr_load_addr),
    0x0000200C => Some(vmcs.executive_vmcs_pointer),
    0x00002010 => Some(vmcs.tsc_offset),

    // --- 64-bit read-only data field ---
    0x00002400 => Some(vmcs.guest_physical_address),

    // --- 64-bit control fields (continued) ---
    0x00002012 => Some(vmcs.virtual_apic_page_addr),
    0x0000201A => Some(vmcs.ept_pointer),
    0x00002018 => Some(vmcs.vm_function_controls),
    0x00002024 => Some(vmcs.eptp_list_address),
    0x0000202C => Some(vmcs.xss_exiting_bitmap),

    // --- 64-bit guest-state fields ---
    0x00002800 => Some(vmcs.guest_vmcs_link_pointer),
    0x00002802 => Some(vmcs.guest_debugctl),
    0x00002804 => Some(vmcs.guest_pat),
    0x00002806 => Some(vmcs.guest_efer),
    0x00002808 => Some(vmcs.guest_perf_global_ctrl),
    0x0000280A => Some(vmcs.guest_pdpte[0]),
    0x0000280C => Some(vmcs.guest_pdpte[1]),
    0x0000280E => Some(vmcs.guest_pdpte[2]),
    0x00002810 => Some(vmcs.guest_pdpte[3]),

    // --- 64-bit host-state fields ---
    0x00002C00 => Some(vmcs.host_pat),
    0x00002C02 => Some(vmcs.host_efer),
    0x00002C04 => Some(vmcs.host_perf_global_ctrl),

    // --- 32-bit control fields ---
    0x00004000 => Some(zero_extend(vmcs.pin_based_controls)),
    0x00004002 => Some(zero_extend(vmcs.primary_proc_controls)),
    0x00004004 => Some(zero_extend(vmcs.exception_bitmap)),
    0x00004006 => Some(zero_extend(vmcs.page_fault_error_mask)),
    0x00004008 => Some(zero_extend(vmcs.page_fault_error_match)),
    0x0000400A => Some(zero_extend(vmcs.cr3_target_count)),
    0x0000400C => Some(zero_extend(vmcs.exit_controls)),
    0x0000400E => Some(zero_extend(vmcs.exit_msr_store_count)),
    0x00004010 => Some(zero_extend(vmcs.exit_msr_load_count)),
    0x00004012 => Some(zero_extend(vmcs.entry_controls)),
    0x00004014 => Some(zero_extend(vmcs.entry_msr_load_count)),
    0x00004016 => Some(zero_extend(vmcs.entry_interruption_info)),
    0x00004018 => Some(zero_extend(vmcs.entry_exception_errcode)),
    0x0000401A => Some(zero_extend(vmcs.entry_instr_length)),
    0x0000401C => Some(zero_extend(vmcs.tpr_threshold)),
    0x0000401E => Some(zero_extend(vmcs.secondary_proc_controls)),

    // --- 32-bit read-only data fields ---
    0x00004400 => Some(zero_extend(vmcs.vm_instruction_error)),
    0x00004402 => Some(zero_extend(vmcs.exit_reason)),
    0x00004404 => Some(zero_extend(vmcs.exit_interruption_info)),
    0x00004406 => Some(zero_extend(vmcs.exit_interruption_errcode)),
    0x00004408 => Some(zero_extend(vmcs.idt_vectoring_info)),
    0x0000440A => Some(zero_extend(vmcs.idt_vectoring_errcode)),
    0x0000440C => Some(zero_extend(vmcs.exit_instr_length)),
    0x0000440E => Some(zero_extend(vmcs.exit_instr_info)),

    // --- 32-bit guest-state fields ---
    0x00004800 => Some(zero_extend(vmcs.guest_es_limit)),
    0x00004802 => Some(zero_extend(vmcs.guest_cs_limit)),
    0x00004804 => Some(zero_extend(vmcs.guest_ss_limit)),
    0x00004806 => Some(zero_extend(vmcs.guest_ds_limit)),
    0x00004808 => Some(zero_extend(vmcs.guest_fs_limit)),
    0x0000480A => Some(zero_extend(vmcs.guest_gs_limit)),
    0x0000480C => Some(zero_extend(vmcs.guest_ldtr_limit)),
    0x0000480E => Some(zero_extend(vmcs.guest_tr_limit)),
    0x00004810 => Some(zero_extend(vmcs.guest_gdtr_limit)),
    0x00004812 => Some(zero_extend(vmcs.guest_idtr_limit)),
    0x00004814 => Some(zero_extend(vmcs.guest_es_access)),
    0x00004816 => Some(zero_extend(vmcs.guest_cs_access)),
    0x00004818 => Some(zero_extend(vmcs.guest_ss_access)),
    0x0000481A => Some(zero_extend(vmcs.guest_ds_access)),
    0x0000481C => Some(zero_extend(vmcs.guest_fs_access)),
    0x0000481E => Some(zero_extend(vmcs.guest_gs_access)),
    0x00004820 => Some(zero_extend(vmcs.guest_ldtr_access)),
    0x00004822 => Some(zero_extend(vmcs.guest_tr_access)),
    0x00004824 => Some(zero_extend(vmcs.guest_interruptibility)),
    0x00004826 => Some(zero_extend(vmcs.guest_activity_state)),
    0x00004828 => Some(zero_extend(vmcs.guest_smbase)),
    0x0000482A => Some(zero_extend(vmcs.guest_sysenter_cs)),

    // --- 32-bit host-state fields ---
    0x00004C00 => Some(zero_extend(vmcs.host_sysenter_cs)),

    // --- Natural-width control fields ---
    0x00006000 => Some(vmcs.cr0_guest_host_mask),
    0x00006002 => Some(vmcs.cr4_guest_host_mask),
    0x00006004 => Some(vmcs.cr0_read_shadow),
    0x00006006 => Some(vmcs.cr4_read_shadow),
    0x00006008 => Some(vmcs.cr3_target_0),
    0x0000600A => Some(vmcs.cr3_target_1),
    0x0000600C => Some(vmcs.cr3_target_2),
    0x0000600E => Some(vmcs.cr3_target_3),

    // --- Natural-width read-only data fields ---
    0x00006400 => Some(vmcs.exit_qualification),
    // I/O RCX, RSI, RDI and RIP are undefined for the ordinary VM
    // exits modeled here (Vol.3C §30.2.5, Vol.3D Table B-13).
    0x00006402 => Some(undefined : qword),
    0x00006404 => Some(undefined : qword),
    0x00006406 => Some(undefined : qword),
    0x00006408 => Some(undefined : qword),
    0x0000640A => Some(vmcs.guest_linear_address),

    // --- Natural-width guest-state fields ---
    0x00006800 => Some(vmcs.guest_cr0),
    0x00006802 => Some(vmcs.guest_cr3),
    0x00006804 => Some(vmcs.guest_cr4),
    0x00006806 => Some(vmcs.guest_es_base),
    0x00006808 => Some(vmcs.guest_cs_base),
    0x0000680A => Some(vmcs.guest_ss_base),
    0x0000680C => Some(vmcs.guest_ds_base),
    0x0000680E => Some(vmcs.guest_fs_base),
    0x00006810 => Some(vmcs.guest_gs_base),
    0x00006812 => Some(vmcs.guest_ldtr_base),
    0x00006814 => Some(vmcs.guest_tr_base),
    0x00006816 => Some(vmcs.guest_gdtr_base),
    0x00006818 => Some(vmcs.guest_idtr_base),
    0x0000681A => Some(vmcs.guest_dr7),
    0x0000681C => Some(vmcs.guest_rsp),
    0x0000681E => Some(vmcs.guest_rip),
    0x00006820 => Some(vmcs.guest_rflags),
    0x00006822 => Some(vmcs.guest_pending_dbg_exc),
    0x00006824 => Some(vmcs.guest_sysenter_esp),
    0x00006826 => Some(vmcs.guest_sysenter_eip),

    // --- Natural-width host-state fields ---
    0x00006C00 => Some(vmcs.host_cr0),
    0x00006C02 => Some(vmcs.host_cr3),
    0x00006C04 => Some(vmcs.host_cr4),
    0x00006C06 => Some(vmcs.host_fs_base),
    0x00006C08 => Some(vmcs.host_gs_base),
    0x00006C0A => Some(vmcs.host_tr_base),
    0x00006C0C => Some(vmcs.host_gdtr_base),
    0x00006C0E => Some(vmcs.host_idtr_base),
    0x00006C10 => Some(vmcs.host_sysenter_esp),
    0x00006C12 => Some(vmcs.host_sysenter_eip),
    0x00006C14 => Some(vmcs.host_rsp),
    0x00006C16 => Some(vmcs.host_rip),

    // Vol.3C pp.33-21, 33-24. Only implemented components of the
    // advertised VMX profile have encodings (Vol.3D Appendix B).
    _ => None(),
  }
}

// =========================================================================
// VMCS Field Write
//
// Writes a 64-bit value to the specified VMCS field (truncating for
// narrow fields). The caller checks vmcs_read_field first to distinguish
// invalid encodings from read-only fields.
// =========================================================================

val vmcs_write_field : (dword, qword) -> bool
function vmcs_write_field(encoding, value) = {
  match encoding {
    // --- 16-bit control fields ---
    0x00000000 => { vmcs.vpid = value[15..0]; true },

    // --- 16-bit guest-state fields ---
    0x00000800 => { vmcs.guest_es_selector = value[15..0]; true },
    0x00000802 => { vmcs.guest_cs_selector = value[15..0]; true },
    0x00000804 => { vmcs.guest_ss_selector = value[15..0]; true },
    0x00000806 => { vmcs.guest_ds_selector = value[15..0]; true },
    0x00000808 => { vmcs.guest_fs_selector = value[15..0]; true },
    0x0000080A => { vmcs.guest_gs_selector = value[15..0]; true },
    0x0000080C => { vmcs.guest_ldtr_selector = value[15..0]; true },
    0x0000080E => { vmcs.guest_tr_selector = value[15..0]; true },

    // --- 16-bit host-state fields ---
    0x00000C00 => { vmcs.host_es_selector = value[15..0]; true },
    0x00000C02 => { vmcs.host_cs_selector = value[15..0]; true },
    0x00000C04 => { vmcs.host_ss_selector = value[15..0]; true },
    0x00000C06 => { vmcs.host_ds_selector = value[15..0]; true },
    0x00000C08 => { vmcs.host_fs_selector = value[15..0]; true },
    0x00000C0A => { vmcs.host_gs_selector = value[15..0]; true },
    0x00000C0C => { vmcs.host_tr_selector = value[15..0]; true },

    // --- 64-bit control fields ---
    0x00002000 => { vmcs.io_bitmap_a = value; true },
    0x00002002 => { vmcs.io_bitmap_b = value; true },
    0x00002004 => { vmcs.msr_bitmap = value; true },
    0x00002006 => { vmcs.exit_msr_store_addr = value; true },
    0x00002008 => { vmcs.exit_msr_load_addr = value; true },
    0x0000200A => { vmcs.entry_msr_load_addr = value; true },
    0x0000200C => { vmcs.executive_vmcs_pointer = value; true },
    0x00002010 => { vmcs.tsc_offset = value; true },

    0x00002400 => false,  // guest_physical_address (read-only)

    // --- 64-bit control fields (continued) ---
    0x00002012 => { vmcs.virtual_apic_page_addr = value; true },
    0x0000201A => { vmcs.ept_pointer = value; true },
    0x00002018 => { vmcs.vm_function_controls = value; true },
    0x00002024 => { vmcs.eptp_list_address = value; true },
    0x0000202C => { vmcs.xss_exiting_bitmap = value; true },

    // --- 64-bit guest-state fields ---
    0x00002800 => { vmcs.guest_vmcs_link_pointer = value; true },
    0x00002802 => { vmcs.guest_debugctl = value; true },
    0x00002804 => { vmcs.guest_pat = value; true },
    0x00002806 => { vmcs.guest_efer = value; true },
    0x00002808 => { vmcs.guest_perf_global_ctrl = value; true },
    0x0000280A => { vmcs.guest_pdpte[0] = value; true },
    0x0000280C => { vmcs.guest_pdpte[1] = value; true },
    0x0000280E => { vmcs.guest_pdpte[2] = value; true },
    0x00002810 => { vmcs.guest_pdpte[3] = value; true },

    // --- 64-bit host-state fields ---
    0x00002C00 => { vmcs.host_pat = value; true },
    0x00002C02 => { vmcs.host_efer = value; true },
    0x00002C04 => { vmcs.host_perf_global_ctrl = value; true },

    // --- 32-bit control fields ---
    0x00004000 => { vmcs.pin_based_controls = value[31..0]; true },
    0x00004002 => { vmcs.primary_proc_controls = value[31..0]; true },
    0x00004004 => { vmcs.exception_bitmap = value[31..0]; true },
    0x00004006 => { vmcs.page_fault_error_mask = value[31..0]; true },
    0x00004008 => { vmcs.page_fault_error_match = value[31..0]; true },
    0x0000400A => { vmcs.cr3_target_count = value[31..0]; true },
    0x0000400C => { vmcs.exit_controls = value[31..0]; true },
    0x0000400E => { vmcs.exit_msr_store_count = value[31..0]; true },
    0x00004010 => { vmcs.exit_msr_load_count = value[31..0]; true },
    0x00004012 => { vmcs.entry_controls = value[31..0]; true },
    0x00004014 => { vmcs.entry_msr_load_count = value[31..0]; true },
    0x00004016 => { vmcs.entry_interruption_info = value[31..0]; true },
    0x00004018 => { vmcs.entry_exception_errcode = value[31..0]; true },
    0x0000401A => { vmcs.entry_instr_length = value[31..0]; true },
    0x0000401C => { vmcs.tpr_threshold = value[31..0]; true },
    0x0000401E => { vmcs.secondary_proc_controls = value[31..0]; true },

    // --- 32-bit read-only fields: writes are rejected ---
    0x00004400 => false,  // vm_instruction_error
    0x00004402 => false,  // exit_reason
    0x00004404 => false,  // exit_interruption_info
    0x00004406 => false,  // exit_interruption_errcode
    0x00004408 => false,  // idt_vectoring_info
    0x0000440A => false,  // idt_vectoring_errcode
    0x0000440C => false,  // exit_instr_length
    0x0000440E => false,  // exit_instr_info

    // --- 32-bit guest-state fields ---
    0x00004800 => { vmcs.guest_es_limit = value[31..0]; true },
    0x00004802 => { vmcs.guest_cs_limit = value[31..0]; true },
    0x00004804 => { vmcs.guest_ss_limit = value[31..0]; true },
    0x00004806 => { vmcs.guest_ds_limit = value[31..0]; true },
    0x00004808 => { vmcs.guest_fs_limit = value[31..0]; true },
    0x0000480A => { vmcs.guest_gs_limit = value[31..0]; true },
    0x0000480C => { vmcs.guest_ldtr_limit = value[31..0]; true },
    0x0000480E => { vmcs.guest_tr_limit = value[31..0]; true },
    0x00004810 => { vmcs.guest_gdtr_limit = value[31..0]; true },
    0x00004812 => { vmcs.guest_idtr_limit = value[31..0]; true },
    0x00004814 => { vmcs.guest_es_access = value[31..0]; true },
    0x00004816 => { vmcs.guest_cs_access = value[31..0]; true },
    0x00004818 => { vmcs.guest_ss_access = value[31..0]; true },
    0x0000481A => { vmcs.guest_ds_access = value[31..0]; true },
    0x0000481C => { vmcs.guest_fs_access = value[31..0]; true },
    0x0000481E => { vmcs.guest_gs_access = value[31..0]; true },
    0x00004820 => { vmcs.guest_ldtr_access = value[31..0]; true },
    0x00004822 => { vmcs.guest_tr_access = value[31..0]; true },
    0x00004824 => { vmcs.guest_interruptibility = value[31..0]; true },
    0x00004826 => { vmcs.guest_activity_state = value[31..0]; true },
    0x00004828 => { vmcs.guest_smbase = value[31..0]; true },
    0x0000482A => { vmcs.guest_sysenter_cs = value[31..0]; true },

    // --- 32-bit host-state fields ---
    0x00004C00 => { vmcs.host_sysenter_cs = value[31..0]; true },

    // --- Natural-width control fields ---
    0x00006000 => { vmcs.cr0_guest_host_mask = value; true },
    0x00006002 => { vmcs.cr4_guest_host_mask = value; true },
    0x00006004 => { vmcs.cr0_read_shadow = value; true },
    0x00006006 => { vmcs.cr4_read_shadow = value; true },
    0x00006008 => { vmcs.cr3_target_0 = value; true },
    0x0000600A => { vmcs.cr3_target_1 = value; true },
    0x0000600C => { vmcs.cr3_target_2 = value; true },
    0x0000600E => { vmcs.cr3_target_3 = value; true },

    // --- Natural-width read-only fields: writes rejected ---
    0x00006400 => false,  // exit_qualification
    0x00006402 => false,  // I/O RCX
    0x00006404 => false,  // I/O RSI
    0x00006406 => false,  // I/O RDI
    0x00006408 => false,  // I/O RIP
    0x0000640A => false,  // guest_linear_address

    // --- Natural-width guest-state fields ---
    0x00006800 => { vmcs.guest_cr0 = value; true },
    0x00006802 => { vmcs.guest_cr3 = value; true },
    0x00006804 => { vmcs.guest_cr4 = value; true },
    0x00006806 => { vmcs.guest_es_base = value; true },
    0x00006808 => { vmcs.guest_cs_base = value; true },
    0x0000680A => { vmcs.guest_ss_base = value; true },
    0x0000680C => { vmcs.guest_ds_base = value; true },
    0x0000680E => { vmcs.guest_fs_base = value; true },
    0x00006810 => { vmcs.guest_gs_base = value; true },
    0x00006812 => { vmcs.guest_ldtr_base = value; true },
    0x00006814 => { vmcs.guest_tr_base = value; true },
    0x00006816 => { vmcs.guest_gdtr_base = value; true },
    0x00006818 => { vmcs.guest_idtr_base = value; true },
    0x0000681A => { vmcs.guest_dr7 = value; true },
    0x0000681C => { vmcs.guest_rsp = value; true },
    0x0000681E => { vmcs.guest_rip = value; true },
    0x00006820 => { vmcs.guest_rflags = value; true },
    0x00006822 => { vmcs.guest_pending_dbg_exc = value; true },
    0x00006824 => { vmcs.guest_sysenter_esp = value; true },
    0x00006826 => { vmcs.guest_sysenter_eip = value; true },

    // --- Natural-width host-state fields ---
    0x00006C00 => { vmcs.host_cr0 = value; true },
    0x00006C02 => { vmcs.host_cr3 = value; true },
    0x00006C04 => { vmcs.host_cr4 = value; true },
    0x00006C06 => { vmcs.host_fs_base = value; true },
    0x00006C08 => { vmcs.host_gs_base = value; true },
    0x00006C0A => { vmcs.host_tr_base = value; true },
    0x00006C0C => { vmcs.host_gdtr_base = value; true },
    0x00006C0E => { vmcs.host_idtr_base = value; true },
    0x00006C10 => { vmcs.host_sysenter_esp = value; true },
    0x00006C12 => { vmcs.host_sysenter_eip = value; true },
    0x00006C14 => { vmcs.host_rsp = value; true },
    0x00006C16 => { vmcs.host_rip = value; true },

    _ => false,
  }
}

// =========================================================================
// VMCS Serialize/Deserialize
//
// The format of the VMCS data in the VMCS region is implementation-specific
// (SDM Vol.3C §25.2): software may access only the revision identifier and
// the VMX-abort indicator.  The model stores the fields at fixed offsets from
// the start of the region and XORs every byte with vmcs_format_key, whose
// value is unspecified, so the bytes software sees in a cleared region are
// arbitrary, while VMCLEAR followed by VMPTRLD restores the data exactly.
// Neither function writes the revision identifier or the abort indicator.
// =========================================================================

val vmcs_key_byte : (qword, qword) -> byte
function vmcs_key_byte(pa, addr) = {
  let off = unsigned(addr - pa);
  assert(0 <= off & off < 792, "VMCS image offset");
  vmcs_format_key[off]
}

val vmcs_key : forall 'n, 'n in {16, 32, 64}. (int('n), qword, qword) -> bits('n)
function vmcs_key(n, pa, addr) = {
  var k : bits('n) = zeros();
  foreach (i from 0 to (n / 8 - 1))
    k = k | sail_shiftleft(sail_zero_extend(vmcs_key_byte(pa, addr + i), n), 8 * i);
  k
}

val vmcs_put : forall 'n, 'n in {16, 32, 64}. (int('n), qword, qword, bits('n)) -> unit
function vmcs_put(n, pa, addr, v) = phys_write(addr, v ^ vmcs_key(n, pa, addr))

val vmcs_get : forall 'n, 'n in {16, 32, 64}. (int('n), qword, qword) -> bits('n)
function vmcs_get(n, pa, addr) = phys_read(addr) ^ vmcs_key(n, pa, addr)

val vmcs_serialize : (qword, VMCS_data) -> unit
function vmcs_serialize(pa, d) = {
  // Control fields (offset 8)
  let base : qword = pa + 8;
  vmcs_put(32, pa, base + 0, d.pin_based_controls);
  vmcs_put(32, pa, base + 4, d.primary_proc_controls);
  vmcs_put(32, pa, base + 8, d.secondary_proc_controls);
  vmcs_put(32, pa, base + 12, d.exception_bitmap);
  vmcs_put(64, pa, base + 16, d.io_bitmap_a);
  vmcs_put(64, pa, base + 24, d.io_bitmap_b);
  vmcs_put(64, pa, base + 32, d.msr_bitmap);
  vmcs_put(64, pa, base + 40, d.tsc_offset);
  vmcs_put(64, pa, base + 48, d.cr0_guest_host_mask);
  vmcs_put(64, pa, base + 56, d.cr0_read_shadow);
  vmcs_put(64, pa, base + 64, d.cr4_guest_host_mask);
  vmcs_put(64, pa, base + 72, d.cr4_read_shadow);
  vmcs_put(32, pa, base + 80, d.cr3_target_count);
  vmcs_put(64, pa, base + 84, d.cr3_target_0);
  vmcs_put(64, pa, base + 92, d.cr3_target_1);
  vmcs_put(64, pa, base + 100, d.cr3_target_2);
  vmcs_put(64, pa, base + 108, d.cr3_target_3);
  vmcs_put(16, pa, base + 116, d.vpid);

  // Exit control fields (offset 126)
  let exit_base : qword = base + 126;
  vmcs_put(32, pa, exit_base + 0, d.exit_controls);
  vmcs_put(32, pa, exit_base + 4, d.exit_msr_store_count);
  vmcs_put(64, pa, exit_base + 8, d.exit_msr_store_addr);
  vmcs_put(32, pa, exit_base + 16, d.exit_msr_load_count);
  vmcs_put(64, pa, exit_base + 20, d.exit_msr_load_addr);

  // Entry control fields (offset 154)
  let entry_base : qword = base + 154;
  vmcs_put(32, pa, entry_base + 0, d.entry_controls);
  vmcs_put(32, pa, entry_base + 4, d.entry_msr_load_count);
  vmcs_put(64, pa, entry_base + 8, d.entry_msr_load_addr);
  vmcs_put(32, pa, entry_base + 16, d.entry_interruption_info);
  vmcs_put(32, pa, entry_base + 20, d.entry_exception_errcode);
  vmcs_put(32, pa, entry_base + 24, d.entry_instr_length);

  // Guest-state area (offset 186)
  let guest_base : qword = base + 186;
  vmcs_put(64, pa, guest_base + 0, d.guest_cr0);
  vmcs_put(64, pa, guest_base + 8, d.guest_cr3);
  vmcs_put(64, pa, guest_base + 16, d.guest_cr4);
  vmcs_put(64, pa, guest_base + 24, d.guest_dr7);
  vmcs_put(64, pa, guest_base + 32, d.guest_rsp);
  vmcs_put(64, pa, guest_base + 40, d.guest_rip);
  vmcs_put(64, pa, guest_base + 48, d.guest_rflags);

  vmcs_put(16, pa, guest_base + 56, d.guest_es_selector);
  vmcs_put(16, pa, guest_base + 58, d.guest_cs_selector);
  vmcs_put(16, pa, guest_base + 60, d.guest_ss_selector);
  vmcs_put(16, pa, guest_base + 62, d.guest_ds_selector);
  vmcs_put(16, pa, guest_base + 64, d.guest_fs_selector);
  vmcs_put(16, pa, guest_base + 66, d.guest_gs_selector);
  vmcs_put(16, pa, guest_base + 68, d.guest_ldtr_selector);
  vmcs_put(16, pa, guest_base + 70, d.guest_tr_selector);

  vmcs_put(64, pa, guest_base + 72, d.guest_es_base);
  vmcs_put(64, pa, guest_base + 80, d.guest_cs_base);
  vmcs_put(64, pa, guest_base + 88, d.guest_ss_base);
  vmcs_put(64, pa, guest_base + 96, d.guest_ds_base);
  vmcs_put(64, pa, guest_base + 104, d.guest_fs_base);
  vmcs_put(64, pa, guest_base + 112, d.guest_gs_base);
  vmcs_put(64, pa, guest_base + 120, d.guest_ldtr_base);
  vmcs_put(64, pa, guest_base + 128, d.guest_tr_base);

  vmcs_put(32, pa, guest_base + 136, d.guest_es_limit);
  vmcs_put(32, pa, guest_base + 140, d.guest_cs_limit);
  vmcs_put(32, pa, guest_base + 144, d.guest_ss_limit);
  vmcs_put(32, pa, guest_base + 148, d.guest_ds_limit);
  vmcs_put(32, pa, guest_base + 152, d.guest_fs_limit);
  vmcs_put(32, pa, guest_base + 156, d.guest_gs_limit);
  vmcs_put(32, pa, guest_base + 160, d.guest_ldtr_limit);
  vmcs_put(32, pa, guest_base + 164, d.guest_tr_limit);

  vmcs_put(32, pa, guest_base + 168, d.guest_es_access);
  vmcs_put(32, pa, guest_base + 172, d.guest_cs_access);
  vmcs_put(32, pa, guest_base + 176, d.guest_ss_access);
  vmcs_put(32, pa, guest_base + 180, d.guest_ds_access);
  vmcs_put(32, pa, guest_base + 184, d.guest_fs_access);
  vmcs_put(32, pa, guest_base + 188, d.guest_gs_access);
  vmcs_put(32, pa, guest_base + 192, d.guest_ldtr_access);
  vmcs_put(32, pa, guest_base + 196, d.guest_tr_access);

  vmcs_put(64, pa, guest_base + 200, d.guest_gdtr_base);
  vmcs_put(32, pa, guest_base + 208, d.guest_gdtr_limit);
  vmcs_put(64, pa, guest_base + 212, d.guest_idtr_base);
  vmcs_put(32, pa, guest_base + 220, d.guest_idtr_limit);

  vmcs_put(64, pa, guest_base + 224, d.guest_efer);
  vmcs_put(64, pa, guest_base + 232, d.guest_debugctl);
  vmcs_put(32, pa, guest_base + 240, d.guest_sysenter_cs);
  vmcs_put(64, pa, guest_base + 244, d.guest_sysenter_esp);
  vmcs_put(64, pa, guest_base + 252, d.guest_sysenter_eip);
  vmcs_put(32, pa, guest_base + 260, d.guest_activity_state);
  vmcs_put(32, pa, guest_base + 264, d.guest_interruptibility);
  vmcs_put(64, pa, guest_base + 268, d.guest_pending_dbg_exc);
  vmcs_put(64, pa, guest_base + 276, d.guest_vmcs_link_pointer);
  vmcs_put(32, pa, guest_base + 284, d.guest_smbase);

  // Host-state area (offset 474)
  let host_base : qword = base + 474;
  vmcs_put(64, pa, host_base + 0, d.host_cr0);
  vmcs_put(64, pa, host_base + 8, d.host_cr3);
  vmcs_put(64, pa, host_base + 16, d.host_cr4);
  vmcs_put(64, pa, host_base + 24, d.host_rsp);
  vmcs_put(64, pa, host_base + 32, d.host_rip);

  vmcs_put(16, pa, host_base + 40, d.host_es_selector);
  vmcs_put(16, pa, host_base + 42, d.host_cs_selector);
  vmcs_put(16, pa, host_base + 44, d.host_ss_selector);
  vmcs_put(16, pa, host_base + 46, d.host_ds_selector);
  vmcs_put(16, pa, host_base + 48, d.host_fs_selector);
  vmcs_put(16, pa, host_base + 50, d.host_gs_selector);
  vmcs_put(16, pa, host_base + 52, d.host_tr_selector);

  vmcs_put(64, pa, host_base + 54, d.host_fs_base);
  vmcs_put(64, pa, host_base + 62, d.host_gs_base);
  vmcs_put(64, pa, host_base + 70, d.host_tr_base);
  vmcs_put(64, pa, host_base + 78, d.host_gdtr_base);
  vmcs_put(64, pa, host_base + 86, d.host_idtr_base);

  vmcs_put(64, pa, host_base + 94, d.host_efer);
  vmcs_put(32, pa, host_base + 102, d.host_sysenter_cs);
  vmcs_put(64, pa, host_base + 106, d.host_sysenter_esp);
  vmcs_put(64, pa, host_base + 114, d.host_sysenter_eip);

  // VM-exit information (offset 596)
  let exit_info_base : qword = base + 596;
  vmcs_put(32, pa, exit_info_base + 0, d.exit_reason);
  vmcs_put(64, pa, exit_info_base + 4, d.exit_qualification);
  vmcs_put(32, pa, exit_info_base + 12, d.exit_interruption_info);
  vmcs_put(32, pa, exit_info_base + 16, d.exit_interruption_errcode);
  vmcs_put(32, pa, exit_info_base + 20, d.idt_vectoring_info);
  vmcs_put(32, pa, exit_info_base + 24, d.idt_vectoring_errcode);
  vmcs_put(32, pa, exit_info_base + 28, d.exit_instr_length);
  vmcs_put(32, pa, exit_info_base + 32, d.exit_instr_info);
  vmcs_put(64, pa, exit_info_base + 36, d.guest_linear_address);
  vmcs_put(64, pa, exit_info_base + 44, d.guest_physical_address);
  vmcs_put(32, pa, exit_info_base + 52, d.vm_instruction_error);

  // Launch state (offset 656)
  vmcs_put(32, pa, base + 656, d.launch_state);

  // Extended fields (offset 660)
  vmcs_put(64, pa, base + 660, d.virtual_apic_page_addr);
  vmcs_put(32, pa, base + 668, d.page_fault_error_mask);
  vmcs_put(32, pa, base + 672, d.page_fault_error_match);
  vmcs_put(32, pa, base + 676, d.tpr_threshold);
  vmcs_put(64, pa, base + 680, d.guest_pat);
  vmcs_put(64, pa, base + 688, d.host_pat);
  vmcs_put(64, pa, base + 696, d.ept_pointer);
  vmcs_put(64, pa, base + 704, d.vm_function_controls);
  vmcs_put(64, pa, base + 712, d.eptp_list_address);
  vmcs_put(64, pa, base + 720, d.guest_pdpte[0]);
  vmcs_put(64, pa, base + 728, d.guest_pdpte[1]);
  vmcs_put(64, pa, base + 736, d.guest_pdpte[2]);
  vmcs_put(64, pa, base + 744, d.guest_pdpte[3]);
  vmcs_put(64, pa, base + 752, d.executive_vmcs_pointer);
  vmcs_put(64, pa, base + 760, d.xss_exiting_bitmap);
  vmcs_put(64, pa, base + 768, d.guest_perf_global_ctrl);
  vmcs_put(64, pa, base + 776, d.host_perf_global_ctrl)
}

val vmcs_deserialize : qword -> unit
function vmcs_deserialize(pa) = {
  let base : qword = pa + 8;

  vmcs.pin_based_controls = vmcs_get(32, pa, base + 0);
  vmcs.primary_proc_controls = vmcs_get(32, pa, base + 4);
  vmcs.secondary_proc_controls = vmcs_get(32, pa, base + 8);
  vmcs.exception_bitmap = vmcs_get(32, pa, base + 12);
  vmcs.io_bitmap_a = vmcs_get(64, pa, base + 16);
  vmcs.io_bitmap_b = vmcs_get(64, pa, base + 24);
  vmcs.msr_bitmap = vmcs_get(64, pa, base + 32);
  vmcs.tsc_offset = vmcs_get(64, pa, base + 40);
  vmcs.cr0_guest_host_mask = vmcs_get(64, pa, base + 48);
  vmcs.cr0_read_shadow = vmcs_get(64, pa, base + 56);
  vmcs.cr4_guest_host_mask = vmcs_get(64, pa, base + 64);
  vmcs.cr4_read_shadow = vmcs_get(64, pa, base + 72);
  vmcs.cr3_target_count = vmcs_get(32, pa, base + 80);
  vmcs.cr3_target_0 = vmcs_get(64, pa, base + 84);
  vmcs.cr3_target_1 = vmcs_get(64, pa, base + 92);
  vmcs.cr3_target_2 = vmcs_get(64, pa, base + 100);
  vmcs.cr3_target_3 = vmcs_get(64, pa, base + 108);
  vmcs.vpid = vmcs_get(16, pa, base + 116);

  let exit_base : qword = base + 126;
  vmcs.exit_controls = vmcs_get(32, pa, exit_base + 0);
  vmcs.exit_msr_store_count = vmcs_get(32, pa, exit_base + 4);
  vmcs.exit_msr_store_addr = vmcs_get(64, pa, exit_base + 8);
  vmcs.exit_msr_load_count = vmcs_get(32, pa, exit_base + 16);
  vmcs.exit_msr_load_addr = vmcs_get(64, pa, exit_base + 20);

  let entry_base : qword = base + 154;
  vmcs.entry_controls = vmcs_get(32, pa, entry_base + 0);
  vmcs.entry_msr_load_count = vmcs_get(32, pa, entry_base + 4);
  vmcs.entry_msr_load_addr = vmcs_get(64, pa, entry_base + 8);
  vmcs.entry_interruption_info = vmcs_get(32, pa, entry_base + 16);
  vmcs.entry_exception_errcode = vmcs_get(32, pa, entry_base + 20);
  vmcs.entry_instr_length = vmcs_get(32, pa, entry_base + 24);

  let guest_base : qword = base + 186;
  vmcs.guest_cr0 = vmcs_get(64, pa, guest_base + 0);
  vmcs.guest_cr3 = vmcs_get(64, pa, guest_base + 8);
  vmcs.guest_cr4 = vmcs_get(64, pa, guest_base + 16);
  vmcs.guest_dr7 = vmcs_get(64, pa, guest_base + 24);
  vmcs.guest_rsp = vmcs_get(64, pa, guest_base + 32);
  vmcs.guest_rip = vmcs_get(64, pa, guest_base + 40);
  vmcs.guest_rflags = vmcs_get(64, pa, guest_base + 48);

  vmcs.guest_es_selector = vmcs_get(16, pa, guest_base + 56);
  vmcs.guest_cs_selector = vmcs_get(16, pa, guest_base + 58);
  vmcs.guest_ss_selector = vmcs_get(16, pa, guest_base + 60);
  vmcs.guest_ds_selector = vmcs_get(16, pa, guest_base + 62);
  vmcs.guest_fs_selector = vmcs_get(16, pa, guest_base + 64);
  vmcs.guest_gs_selector = vmcs_get(16, pa, guest_base + 66);
  vmcs.guest_ldtr_selector = vmcs_get(16, pa, guest_base + 68);
  vmcs.guest_tr_selector = vmcs_get(16, pa, guest_base + 70);

  vmcs.guest_es_base = vmcs_get(64, pa, guest_base + 72);
  vmcs.guest_cs_base = vmcs_get(64, pa, guest_base + 80);
  vmcs.guest_ss_base = vmcs_get(64, pa, guest_base + 88);
  vmcs.guest_ds_base = vmcs_get(64, pa, guest_base + 96);
  vmcs.guest_fs_base = vmcs_get(64, pa, guest_base + 104);
  vmcs.guest_gs_base = vmcs_get(64, pa, guest_base + 112);
  vmcs.guest_ldtr_base = vmcs_get(64, pa, guest_base + 120);
  vmcs.guest_tr_base = vmcs_get(64, pa, guest_base + 128);

  vmcs.guest_es_limit = vmcs_get(32, pa, guest_base + 136);
  vmcs.guest_cs_limit = vmcs_get(32, pa, guest_base + 140);
  vmcs.guest_ss_limit = vmcs_get(32, pa, guest_base + 144);
  vmcs.guest_ds_limit = vmcs_get(32, pa, guest_base + 148);
  vmcs.guest_fs_limit = vmcs_get(32, pa, guest_base + 152);
  vmcs.guest_gs_limit = vmcs_get(32, pa, guest_base + 156);
  vmcs.guest_ldtr_limit = vmcs_get(32, pa, guest_base + 160);
  vmcs.guest_tr_limit = vmcs_get(32, pa, guest_base + 164);

  vmcs.guest_es_access = vmcs_get(32, pa, guest_base + 168);
  vmcs.guest_cs_access = vmcs_get(32, pa, guest_base + 172);
  vmcs.guest_ss_access = vmcs_get(32, pa, guest_base + 176);
  vmcs.guest_ds_access = vmcs_get(32, pa, guest_base + 180);
  vmcs.guest_fs_access = vmcs_get(32, pa, guest_base + 184);
  vmcs.guest_gs_access = vmcs_get(32, pa, guest_base + 188);
  vmcs.guest_ldtr_access = vmcs_get(32, pa, guest_base + 192);
  vmcs.guest_tr_access = vmcs_get(32, pa, guest_base + 196);

  vmcs.guest_gdtr_base = vmcs_get(64, pa, guest_base + 200);
  vmcs.guest_gdtr_limit = vmcs_get(32, pa, guest_base + 208);
  vmcs.guest_idtr_base = vmcs_get(64, pa, guest_base + 212);
  vmcs.guest_idtr_limit = vmcs_get(32, pa, guest_base + 220);

  vmcs.guest_efer = vmcs_get(64, pa, guest_base + 224);
  vmcs.guest_debugctl = vmcs_get(64, pa, guest_base + 232);
  vmcs.guest_sysenter_cs = vmcs_get(32, pa, guest_base + 240);
  vmcs.guest_sysenter_esp = vmcs_get(64, pa, guest_base + 244);
  vmcs.guest_sysenter_eip = vmcs_get(64, pa, guest_base + 252);
  vmcs.guest_activity_state = vmcs_get(32, pa, guest_base + 260);
  vmcs.guest_interruptibility = vmcs_get(32, pa, guest_base + 264);
  vmcs.guest_pending_dbg_exc = vmcs_get(64, pa, guest_base + 268);
  vmcs.guest_vmcs_link_pointer = vmcs_get(64, pa, guest_base + 276);
  vmcs.guest_smbase = vmcs_get(32, pa, guest_base + 284);

  let host_base : qword = base + 474;
  vmcs.host_cr0 = vmcs_get(64, pa, host_base + 0);
  vmcs.host_cr3 = vmcs_get(64, pa, host_base + 8);
  vmcs.host_cr4 = vmcs_get(64, pa, host_base + 16);
  vmcs.host_rsp = vmcs_get(64, pa, host_base + 24);
  vmcs.host_rip = vmcs_get(64, pa, host_base + 32);

  vmcs.host_es_selector = vmcs_get(16, pa, host_base + 40);
  vmcs.host_cs_selector = vmcs_get(16, pa, host_base + 42);
  vmcs.host_ss_selector = vmcs_get(16, pa, host_base + 44);
  vmcs.host_ds_selector = vmcs_get(16, pa, host_base + 46);
  vmcs.host_fs_selector = vmcs_get(16, pa, host_base + 48);
  vmcs.host_gs_selector = vmcs_get(16, pa, host_base + 50);
  vmcs.host_tr_selector = vmcs_get(16, pa, host_base + 52);

  vmcs.host_fs_base = vmcs_get(64, pa, host_base + 54);
  vmcs.host_gs_base = vmcs_get(64, pa, host_base + 62);
  vmcs.host_tr_base = vmcs_get(64, pa, host_base + 70);
  vmcs.host_gdtr_base = vmcs_get(64, pa, host_base + 78);
  vmcs.host_idtr_base = vmcs_get(64, pa, host_base + 86);

  vmcs.host_efer = vmcs_get(64, pa, host_base + 94);
  vmcs.host_sysenter_cs = vmcs_get(32, pa, host_base + 102);
  vmcs.host_sysenter_esp = vmcs_get(64, pa, host_base + 106);
  vmcs.host_sysenter_eip = vmcs_get(64, pa, host_base + 114);

  let exit_info_base : qword = base + 596;
  vmcs.exit_reason = vmcs_get(32, pa, exit_info_base + 0);
  vmcs.exit_qualification = vmcs_get(64, pa, exit_info_base + 4);
  vmcs.exit_interruption_info = vmcs_get(32, pa, exit_info_base + 12);
  vmcs.exit_interruption_errcode = vmcs_get(32, pa, exit_info_base + 16);
  vmcs.idt_vectoring_info = vmcs_get(32, pa, exit_info_base + 20);
  vmcs.idt_vectoring_errcode = vmcs_get(32, pa, exit_info_base + 24);
  vmcs.exit_instr_length = vmcs_get(32, pa, exit_info_base + 28);
  vmcs.exit_instr_info = vmcs_get(32, pa, exit_info_base + 32);
  vmcs.guest_linear_address = vmcs_get(64, pa, exit_info_base + 36);
  vmcs.guest_physical_address = vmcs_get(64, pa, exit_info_base + 44);
  vmcs.vm_instruction_error = vmcs_get(32, pa, exit_info_base + 52);

  vmcs.launch_state = vmcs_get(32, pa, base + 656);

  // Extended fields (offset 660)
  vmcs.virtual_apic_page_addr = vmcs_get(64, pa, base + 660);
  vmcs.page_fault_error_mask = vmcs_get(32, pa, base + 668);
  vmcs.page_fault_error_match = vmcs_get(32, pa, base + 672);
  vmcs.tpr_threshold = vmcs_get(32, pa, base + 676);
  vmcs.guest_pat = vmcs_get(64, pa, base + 680);
  vmcs.host_pat = vmcs_get(64, pa, base + 688);
  vmcs.ept_pointer = vmcs_get(64, pa, base + 696);
  vmcs.vm_function_controls = vmcs_get(64, pa, base + 704);
  vmcs.eptp_list_address = vmcs_get(64, pa, base + 712);
  vmcs.guest_pdpte[0] = vmcs_get(64, pa, base + 720);
  vmcs.guest_pdpte[1] = vmcs_get(64, pa, base + 728);
  vmcs.guest_pdpte[2] = vmcs_get(64, pa, base + 736);
  vmcs.guest_pdpte[3] = vmcs_get(64, pa, base + 744);
  vmcs.executive_vmcs_pointer = vmcs_get(64, pa, base + 752);
  vmcs.xss_exiting_bitmap = vmcs_get(64, pa, base + 760);
  vmcs.guest_perf_global_ctrl = vmcs_get(64, pa, base + 768);
  vmcs.host_perf_global_ctrl = vmcs_get(64, pa, base + 776)
}

// =========================================================================
// Active VMCS slots
// =========================================================================

val vmcs_slot_find : qword -> option(range(0, 3))
function vmcs_slot_find(pa) = {
  var r : option(range(0, 3)) = None();
  foreach (i from 0 to 3)
    match vmcs_slot_pa[i] { Some(p) => if p == pa then r = Some(i), None() => () };
  r
}

// Keeps an active VMCS on the processor, writing slot 0 back to memory
// if no slot is free.
val vmcs_slot_put : (qword, VMCS_data) -> unit
function vmcs_slot_put(pa, d) = {
  var free : option(range(0, 3)) = None();
  foreach (i from 0 to 3)
    match vmcs_slot_pa[i] { Some(_) => (), None() => free = Some(i) };
  let i : range(0, 3) = match free {
    Some(i) => i,
    None() => {
      match vmcs_slot_pa[0] { Some(old) => vmcs_serialize(old, vmcs_slot_data[0]), None() => () };
      0
    },
  };
  vmcs_slot_pa[i] = Some(pa);
  vmcs_slot_data[i] = d
}

val vmcs_slots_drop : unit -> unit
function vmcs_slots_drop() =
  foreach (i from 0 to 3) vmcs_slot_pa[i] = None()
