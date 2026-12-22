// x86-64 — Multiprocessor Signals: INIT and Startup IPI
//
// A multiprocessor platform runs one model per logical processor.  The
// processors share memory through the concurrency interface
// (mem_interface.sail) and signal each other through their local APICs,
// which are platform devices: the platform delivers fixed and NMI
// interrupts through __check_pending_irq like any other external
// interrupt, and INIT and startup IPIs through the two entry points here,
// between instructions.  The MP initialization protocol (SDM Vol.3A
// §10.4) is then software: the BSP sends INIT and two SIPIs to each AP,
// which starts in real mode at the SIPI vector.

// The processor state after INIT (SDM Vol.3A Table 12-1, INIT column).
// INIT resets the general-purpose, segment, control, debug and descriptor
// table registers but leaves the x87, SSE, AVX and AVX-512 state, MXCSR,
// XCR0, the MSRs (including the TSC, MTRRs and SMBASE) and A20M# alone.
// The BSP (IA32_APIC_BASE.BSP) restarts at the reset vector, an AP enters
// the wait-for-SIPI state.
val init_processor_state : unit -> unit
function init_processor_state() = {
  let (signature, _, _, _) = cpuid(0x00000001, 0x00000000);

  set_mode(RealMode);
  cur_cpl = 0;
  foreach (i from 0 to 15) GPR[i] = zeros();
  // EDX holds the processor signature, as after RESET.
  GPR[RDX] = zero_extend(signature);
  write_rflags(0x0000000000000002);
  RF = bitzero;
  VIF = bitzero;
  VIP = bitzero;
  RIP = 0x000000000000FFF0;

  // CR0: CD and NW unchanged, ET set, all others clear.
  CR0 = (CR0 & 0x0000000060000000) | 0x0000000000000010;
  CR2 = zeros();
  CR3 = zeros();
  CR4 = zeros();
  // CR8 aliases the TPR of the local APIC, which INIT clears.
  CR8 = zeros();
  // IA-32e mode ends with CR0.PG.
  EFER = zeros();

  // CS: selector F000H, base FFFF0000H, limit FFFFH; the other segment
  // registers selector 0, base 0, limit FFFFH; all present read/write
  // accessed.
  foreach (seg from 0 to 5) {
    write_segreg(seg, 0x0000);
    SegCache[seg] = default_seg_desc_cache()
  };
  write_segreg(CS, 0xF000);
  SegCache[CS].seg_base = 0x00000000FFFF0000;
  SegCache[CS].seg_type = 0xB;
  GDTR_base = zeros();
  GDTR_limit = 0xFFFF;
  IDTR_base = zeros();
  IDTR_limit = 0xFFFF;
  LDTR = 0x0000;
  LDTR_base = zeros();
  LDTR_limit = 0x0000FFFF;
  LDTR_valid = false;
  TR = 0x0000;
  TR_base = zeros();
  TR_limit = 0x0000FFFF;
  TR_type = 0xB;

  DR0 = zeros();
  DR1 = zeros();
  DR2 = zeros();
  DR3 = zeros();
  DR6 = 0x00000000FFFF0FF0;
  DR7 = 0x0000000000000400;

  // Nothing of the interrupted instruction stream survives.
  fault_pending = false;
  event_delivered = false;
  locked_insn = false;
  sw_return_rip = None();
  next_rip = None();
  ss_shadow = 0;
  sti_shadow = 0;
  pending_dbp = 0x0;
  open_dbp = 0x0;
  rep_trap_rf = false;
  exception_depth = 0;
  umonitor_armed = false;
  ept_active = false;
  // INIT invalidates the TLBs (SDM Vol.3A §4.10.4.1).
  __tlb_flush();

  system_state = if __rdmsr(0x0000001B)[8] == bitone then SysRunning else SysWaitForSIPI
}

// Deliver an INIT signal (an INIT IPI, or INIT# on the BSP).  Returns
// false when INIT is blocked, in which case the platform keeps it pending
// and delivers it again later: in SMM until RSM, and in VMX root operation
// (SDM Vol.3C §25.2: "INIT signals are blocked whenever a logical
// processor is in VMX root operation").  In VMX non-root operation INIT
// causes a VM exit instead (§26.2).
val x86_init_signal : unit -> bool
function x86_init_signal() = {
  if in_smm | in_vmx_root then false
  else if in_vmx_non_root then {
    vmcs.exit_instr_length = zeros();
    complete_vm_exit(VMEXIT_INIT_SIGNAL, zeros());
    true
  } else {
    init_processor_state();
    true
  }
}

// Deliver a startup IPI with the given vector.  It starts a processor in
// the wait-for-SIPI state in real mode at physical address 000VV000H
// (CS selector VV00H, base VV000H, IP 0; SDM Vol.3A §10.4.4.1) and is
// ignored, returning false, by any other processor.  A guest that VM entry
// put in the wait-for-SIPI activity state VM exits instead (Vol.3C
// §26.2).
val x86_startup_ipi : byte -> bool
function x86_startup_ipi(vector) = {
  if system_state != SysWaitForSIPI then false
  else if in_vmx_non_root then {
    vmcs.exit_instr_length = zeros();
    complete_vm_exit(VMEXIT_SIPI, zero_extend(vector));
    true
  } else {
    write_segreg(CS, vector @ 0x00);
    SegCache[CS].seg_base = zero_extend(vector @ 0x000);
    RIP = zeros();
    system_state = SysRunning;
    true
  }
}
