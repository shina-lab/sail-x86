// x86-64 — Fetch-Decode-Execute Loop
//
// Top-level entry point for the instruction cycle.
// Fetches and decodes one instruction from RIP, executes it,
// and advances RIP past the instruction bytes.

// Raise #DB reporting the given DR6 status bits: the processor clears B0-B3
// and sets what it reports, never clearing the rest (SDM Vol.3B §20.2.3).
// The B0-B3 in `open_bps` are undefined.  With an IDT the exception is
// delivered with RIP as the return address: already advanced past the
// instruction for a trap (single step), still at the instruction for a
// fault (instruction breakpoint).  Without an IDT it is reported like any
// fault, with that RIP.
val raise_debug_exception : (qword, bits(4)) -> unit
function raise_debug_exception(status, open_bps) = {
  let reported : qword = status | zero_extend((undefined : bits(4)) & open_bps);
  db_prev_dr6 = DR6;
  db_prev_dr7 = DR7;
  db_exit_qual = reported;
  DR6 = (dr6_after_db(false) & 0xFFFFFFFFFFFFFFF0) | reported;
  if system_mode then {
    try {
      deliver_exception(EXN_DB, 0x00000000, EV_Exception)
    } catch {
      Fault(vec2, err2) => {
        fault_pending = true;
        fault_vector = vec2;
        fault_error_code = err2
      },
      VMExit(reason, qual) => complete_vm_exit(reason, qual),
    }
  } else {
    fault_pending = true;
    fault_vector = EXN_DB;
    fault_error_code = 0x00000000
  }
}

// Instruction breakpoints matching a linear address (SDM Vol.3B §20.2.5):
// R/Wn = 00 (execute) with LENn = 00 (any other length is undefined for
// instruction breakpoints), and DRn equal to the address of the
// instruction's first byte, prefixes included.  `enabled` selects the
// breakpoints that Ln or Gn enables, the hits, or the others.
val insn_breakpoint_matches : (qword, bool) -> bits(4)
function insn_breakpoint_matches(lin, enabled) = {
  var hits : bits(4) = 0x0;
  foreach (n from 0 to 3) {
    let on : bool = DR7[2 * n] == bitone | DR7[2 * n + 1] == bitone;
    let rw_len : bits(4) = DR7[(19 + 4 * n) .. (16 + 4 * n)];
    let dr : qword = match n { 0 => DR0, 1 => DR1, 2 => DR2, _ => DR3 };
    if on == enabled & rw_len == 0x0 & dr == lin then hits[n] = bitone
  };
  hits
}

// The try blocks of step, in functions of their own: Sail's Lean backend
// mistypes a try inside a function with early returns.
val deliver_external_int : exception_vector -> unit
function deliver_external_int(vec) =
  try {
    deliver_exception(vec, 0x00000000, EV_ExternalInt)
  } catch {
    Fault(vec2, err2) => {
      fault_pending = true;
      fault_vector = vec2;
      fault_error_code = err2
    },
    VMExit(reason, qual) => {
      complete_vm_exit(reason, qual)
    },
  }

// Executes one instruction. 0: executed, 1: faulted, 2: event handled, step
// finished.
val step_execute : (qword, qword) -> range(0, 2)
function step_execute(saved_rsp, saved_rflags) =
  try {
    // VME faults before the instruction when a virtual interrupt is
    // both enabled and pending (SDM Vol.3B §23.3.2), even at IOPL 3.
    if cur_mode == Virtual8086Mode & CR4[0] == bitone &
       VIF == bitone & VIP == bitone then raise_GP0();
    // Decode and execute one instruction
    simd_fp_begin();
    decode_execute();
    simd_fp_end();
    0
  } catch {
    Fault(vec, err) => {
      simd_fp_abort();
      // The delivery of the fault is not part of a locked access.
      locked_insn = false;
      GPR[RSP] = saved_rsp;
      // AMD keeps the flags of the completed iterations of a faulting
      // REPE/REPNE CMPS or SCAS (rep_keep_flags, insn_dispatch.sail).
      if ~(rep_keep_flags) then {
        write_rflags(saved_rflags);
        VIF = saved_rflags[19];
        VIP = saved_rflags[20]
      };
      if system_mode then {
        // In system mode, deliver faults through the IDT.
        try {
          deliver_exception(vec, err, EV_Exception)
          // RIP already set to handler by deliver_exception; skip normal advance
        } catch {
          // deliver_exception itself faulted — double/triple fault
          Fault(vec2, err2) => {
            fault_pending = true;
            fault_vector = vec2;
            fault_error_code = err2
          },
          // The exception bitmap intercepts the fault, or its delivery
          // causes a VM exit (an EPT violation on the IDT or stack).
          VMExit(reason, qual) => complete_vm_exit(reason, qual),
        };
        2
      } else {
        // RF as the pushed RFLAGS image would carry it (see
        // deliver_exception): 1 for a fault-class exception, but the
        // current value, cleared at the start of the instruction, for a
        // software interrupt whatever its vector (SDM Vol.3B §20.3.1.1).
        // INT n, INT3, INTO and INT1 set sw_return_rip before raising.
        match sw_return_rip {
          Some(_) => sw_return_rip = None(),
          None()  => if is_fault_class(vec) then RF = 0b1,
        };
        fault_pending = true;
        fault_vector = vec;
        fault_error_code = err;
        1
      }
    },
    // VMX: VM exit from VMX non-root operation.
    // Save guest state, load host state, record exit info.
    VMExit(reason, qual) => {
      simd_fp_abort();
      locked_insn = false;
      complete_vm_exit(reason, qual);
      2
    },
    // The freeze of a waiting x87 or MMX instruction (check_pending_x87), before
    // it changed anything: the halt state, with RIP not advanced.
    X87Freeze() => {
      simd_fp_abort();
      locked_insn = false;
      system_state = SysHalted;
      0
    },
  }

// A speculative walk for an arbitrary address, which may fill the TLBs
// and paging-structure caches (SDM Vol.3A §4.10.2.3, §4.10.3.1) and set
// accessed flags.  Its faults and VM exits do not happen.
val ptc_speculate_one : unit -> unit
function ptc_speculate_one() = {
  let cr2 = CR2;
  let prev_cr2 = pf_prev_cr2;
  let gpa = vmcs.guest_physical_address;
  let len = vmcs.exit_instr_length;
  ptc_speculating = true;
  let linear : qword = undefined;
  try { let _ = translate_addr(linear, PT_Implicit); () } catch { _ => () };
  if ept_active then {
    let gpa2 : qword = undefined;
    try { let _ = ept_translate(gpa2, PT_Read); () } catch { _ => () }
  };
  ptc_speculating = false;
  CR2 = cr2;
  pf_prev_cr2 = prev_cr2;
  vmcs.guest_physical_address = gpa;
  vmcs.exit_instr_length = len
}

// The processor may fill its caches at any time: before an instruction,
// any number of speculative walks.  Never in the C emulator, where
// undefined is false.
val ptc_speculate : unit -> unit
function ptc_speculate() = {
  let speculate : bool = undefined;
  if system_mode & CR0[31] == 0b1 & speculate then {
    let n : bits(16) = undefined;
    foreach (i from 1 to unsigned(n)) ptc_speculate_one()
  }
}

// A trap-like VM exit after an instruction (TPR below threshold, MTF): the
// guest RIP is that of the next instruction, and the instruction's debug
// traps are recorded in the guest's pending debug exceptions field (SDM
// Vol.3C §28.3.4; Table 25-5: B3-B0 in bits 3:0, enabled breakpoint in
// bit 12, BS in bit 14).
val vmx_trap_exit : (dword, bool) -> unit
function vmx_trap_exit(reason, tf_at_start) = {
  let bs : qword = if ss_shadow != 2 & tf_at_start & ~(event_delivered) then 0x0000000000004000 else zeros();
  let dbp : bits(4) = if ss_shadow != 2 then pending_dbp else 0x0;
  let enabled_bp : qword = if dbp != 0x0 then 0x0000000000001000 else zeros();
  vmcs.guest_pending_dbg_exc = bs | enabled_bp | zero_extend(dbp);
  vmcs.exit_instr_length = 0x00000000;
  ss_shadow = match ss_shadow { 2 => 1, _ => 0 };
  sti_shadow = match sti_shadow { 2 => 1, _ => 0 };
  complete_vm_exit(reason, zeros())
}

// The MTF VM exit after the delivery of an event (SDM Vol.3C §26.5.2),
// unless the delivery caused a VM exit or a shutdown.  Delivery clears TF,
// so there is no pending debug exception.
val vmx_mtf_after_event : bool -> unit
function vmx_mtf_after_event(armed) =
  if (armed | vmx_mtf_pending) & in_vmx_non_root & ~(fault_pending)
     & (system_state == SysRunning | system_state == SysHalted) then {
    vmx_mtf_pending = false;
    vmcs.guest_pending_dbg_exc = zeros();
    vmcs.exit_instr_length = 0x00000000;
    complete_vm_exit(VMEXIT_MONITOR_TRAP, zeros())
  }

// Decode and execute one instruction.
// Sets fault_pending/fault_vector/fault_error_code on exception.
val step : unit -> unit
function step() = {
  // A processor in the wait-for-SIPI state executes nothing (SDM Vol.3A
  // §10.4); it leaves the state only through x86_startup_ipi.
  if system_state == SysWaitForSIPI then return ();
  ptc_speculate();
  fault_pending = false;
  event_delivered = false;
  vectoring_info = zeros();
  locked_insn = false;
  rep_trap_rf = false;
  vmx_tpr_below_pending = false;
  rep_keep_flags = false;
  // Data breakpoints hit by a MOV SS/POP SS are delivered after the
  // following instruction (SDM Vol.3B §20.3.1.2), so they survive one step.
  if ss_shadow != 1 then {
    pending_dbp = 0x0;
    open_dbp = 0x0
  };

  // Check for pending SMI before anything else.
  // SDM §34.2: "The SMI takes precedence over [...] debug exceptions
  // and external interrupts." SMIs are non-maskable (not blocked by IF).
  if system_mode & ~(in_smm) & __check_pending_smi() then {
    deliver_smi();
    return ()
  };

  // The monitor trap flag (SDM Vol.3C §26.5.2): an MTF VM exit follows the
  // next guest instruction, or the delivery of an event (or of a fault of
  // the instruction).  It is sampled here, so the VM entry that sets it
  // up is not followed by one.
  let mtf_armed : bool = in_vmx_non_root & vmcs.primary_proc_controls[27] == 0b1;

  // Check for pending NMIs and external interrupts before fetching, not
  // in the instruction following STI or MOV SS/POP SS (SDM Vol.3A §7.8.1
  // and §7.8.3).  NMIs outrank maskable interrupts and ignore IF (SDM
  // Vol.3A §§7.7–7.9). Do not acknowledge a PIC or APIC request for an
  // NMI.  Maskable interrupts need IF = 1 and system mode.
  let nmi = nmi_pending & ~(nmi_blocked);
  if system_mode & (nmi | IF_flag == bitone) & ss_shadow == 0 & sti_shadow == 0 then {
    // VMX interrupt-window exiting (SDM Vol.3C §26.7.5): a VM exit at the
    // first instruction boundary where external interrupts are not
    // blocked, before any interrupt is recognized.
    if in_vmx_non_root & ~(nmi) & vmcs.primary_proc_controls[2] == 0b1 then {
      vmcs.exit_instr_length = 0x00000000;
      complete_vm_exit(VMEXIT_INTERRUPT_WINDOW, zeros());
      return ()
    };
    let irq_vec = if nmi then {
      nmi_pending = false;
      nmi_blocked = true;
      EXN_NMI
    } else __check_pending_irq();
    if 0 <= irq_vec & irq_vec <= 255 then {
      let vec : exception_vector = irq_vec;
      // VMX: NMI exit (pin_based_controls bit 3), type 2 (NMI)
      if in_vmx_non_root & nmi & vmcs.pin_based_controls[3] == bitone then {
        vmcs.exit_instr_length = zeros();
        vmcs.exit_interruption_info = 0x80000202;
        complete_vm_exit(VMEXIT_EXCEPTION_NMI, 0x0000000000000202);
        return ()
      };
      // VMX: external interrupt exit (pin_based_controls bit 0)
      if in_vmx_non_root & ~(nmi) & vmcs.pin_based_controls[0] == bitone then {
        vmcs.exit_instr_length = 0x00000000;
        // "Acknowledge interrupt on exit" is always 1 (the platform has
        // acknowledged the interrupt): the vector is reported in the
        // VM-exit interruption information, type 0 (SDM Vol.3C §28.2.2).
        vmcs.exit_interruption_info = 0x80000000 | to_bits(32, vec);
        complete_vm_exit(VMEXIT_EXTERNAL_INT, zeros());
        return ()
      };
      // An NMI is interruption type 2 (SDM Vol.3C Table 25-17).
      if nmi then next_event_type = Some(0b010);
      deliver_external_int(vec);
      vmx_mtf_after_event(mtf_armed);
      return ()
    }
  };

  // An instruction breakpoint faults before execution unless RF is set
  // (SDM Vol.3B §20.3.1.1). Intel also suppresses the breakpoint in the
  // MOV SS/POP SS shadow as if RF were set (SDM Vol.3A §7.8.3). APM Vol.2
  // §8.1.4 describes a delay for debug exceptions, but Zen 4 takes this
  // fault at the instruction after MOV SS even in native execution.
  // Keep the shadow for single-step and data traps on both vendors.
  if RF == 0b0 & (ss_shadow != 1 | vendor == Vendor_AMD) then {
    let lin = RIP + get_seg_base(CS);
    let hits = insn_breakpoint_matches(lin, true);
    if hits != 0x0 then {
      raise_debug_exception(zero_extend(hits), insn_breakpoint_matches(lin, false));
      vmx_mtf_after_event(mtf_armed);
      return ()
    }
  };
  RF = 0b0;

  // Set decode position to current RIP
  decode_pos = RIP;
  insn_start = RIP;
  rip_rel_pending = false;
  next_rip = None();

  // Save RSP and flags so we can restore them if the instruction faults.
  // x86 guarantees that a faulting instruction leaves architectural state
  // as if it never executed. RSP and flags are the registers most likely
  // to be modified before a memory op that can fault (e.g. PUSH modifies
  // RSP before the store; ALU-to-memory ops update flags before writeback).
  // Other registers (x87, segments) are handled by reordering the
  // individual instructions so that side effects follow memory ops.
  let saved_rsp = GPR[RSP];
  let saved_rflags = read_rflags();

  // TF is sampled before the instruction: the instruction that sets TF
  // (POPF, IRET) is not trapped, the one that clears it still is.
  let tf_at_start : bool = TF == 0b1;

  let step_res = step_execute(saved_rsp, saved_rflags);
  if step_res == 2 then {
    vmx_mtf_after_event(mtf_armed);
    return ()
  };
  let faulted : bool = step_res == 1;
  locked_insn = false;

  // Advance RIP unless we faulted or halted.
  // Control-flow instructions set next_rip to the branch target;
  // otherwise we fall through to the next instruction.
  if ~(faulted) & system_state == SysRunning then
    RIP = match next_rip { Some(t) => t, None() => decode_pos };

  // TPR-below-threshold VM exit (SDM Vol.3C §30.1.2): trap-like, so the
  // guest RIP is that of the next instruction.  It takes priority over the
  // debug traps of the instruction, which are recorded in the guest's
  // pending debug exceptions field instead (SDM Vol.3C §28.3.4; Table
  // 25-5: B3-B0 in bits 3:0, enabled breakpoint in bit 12, BS in bit 14).
  if vmx_tpr_below_pending & ~(faulted) & system_state == SysRunning then {
    vmx_tpr_below_pending = false;
    vmx_trap_exit(VMEXIT_TPR_BELOW, tf_at_start);
    return ()
  };

  // The MTF VM exit after the instruction, also trap-like and with
  // priority over its debug traps (SDM Vol.3C §26.5.2); after HLT, from
  // the HLT activity state.  After a VM entry that injected an event, the
  // MTF VM exit is pending before the first guest instruction.
  if ~(faulted) & in_vmx_non_root & (system_state == SysRunning | system_state == SysHalted) then {
    if vmx_mtf_pending then {
      vmx_mtf_pending = false;
      vmcs.exit_instr_length = 0x00000000;
      complete_vm_exit(VMEXIT_MONITOR_TRAP, zeros());
      return ()
    };
    if mtf_armed then {
      // RF after a non-final iteration of a REP string instruction, as for
      // a debug trap below.
      if rep_trap_rf then RF = undefined;
      vmx_trap_exit(VMEXIT_MONITOR_TRAP, tf_at_start);
      return ()
    }
  };

  // Debug traps after the instruction, reported together in DR6:
  //   BS — single step (SDM Vol.3B §20.3.1.4): TF was set at the start,
  //        unless the instruction delivered an event through the IDT
  //        (INT n, INT3, INTO and INT1 clear TF as part of delivery);
  //   Bn — data breakpoints hit by the instruction's accesses (§20.3.1.2),
  //        which INT n does not discard.
  // With BS the other B0-B3 are undefined: "When the BS flag is set, any of
  // the other debug status bits also may be set" (§20.2.3 p.20-4); "Other
  // status bits within the DR6 register can be set by the processor along
  // with the BS bit" (APM Vol.2 §13.1.1.3 p.395).  A fault loses them (the
  // early return above), and after MOV SS/POP SS the single-step trap is
  // suppressed and the data breakpoints wait for the following instruction
  // (§7.8.3, §20.3.1.2).
  if ~(faulted) & system_state == SysRunning & ss_shadow != 2 then {
    let bs : qword = if tf_at_start & ~(event_delivered) then 0x0000000000004000 else zeros();
    let status : qword = bs | zero_extend(pending_dbp);
    let open_bps : bits(4) = (if bs != zeros() then 0xF else open_dbp) & ~(pending_dbp);
    if status != zeros() then {
      // Intel saves RF = 1 on a trap between REP iterations (SDM
      // Vol.3B §20.3.1.1). AMD clears RF in the saved image for #DB
      // even when the string instruction resumes (APM Vol.2 §8.2.2).
      if rep_trap_rf then RF = bool_to_bit(vendor == Vendor_Intel);
      raise_debug_exception(status, open_bps)
    }
  };

  // The SS-load shadow lasts through the following instruction.
  ss_shadow = match ss_shadow { 2 => 1, _ => 0 };
  sti_shadow = match sti_shadow { 2 => 1, _ => 0 }
}

// Run instructions until a fault, halt, or step count reached.
val run : int -> unit
function run(max_steps) = {
  var remaining : int = max_steps;

  while remaining > 0 & ~(fault_pending) & system_state == SysRunning do {
    step();
    remaining = remaining - 1
  }
}

// Dummy main function required by the Sail C++ backend.
val main : unit -> unit
function main() = ()
