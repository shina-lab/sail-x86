// Splice for running x86 litmus tests with isla-axiomatic (see
// docs/memory-model.md).
//
// isla-axiomatic runs main() once per litmus thread, with the thread's code
// assembled into concrete memory at elf_entry().  Every instruction is one
// cycle: its fetch is an ifetch read event, followed by the instruction
// announce and then the instruction's own events, which come from the
// unmodified model through the concurrency interface (mem_interface.sail).
//
// x86 instructions vary in length, but Isla identifies an instruction by
// one opcode value, and its footprint analysis re-runs isla_footprint on
// that value alone.  The opcode is therefore the 8 bytes at RIP: the
// instruction is decoded from them (fetch reads from insn_buf), so a
// litmus instruction must be at most 8 bytes long, and trailing bytes that
// belong to the next instruction do not matter.  Memory after a thread's
// code is zero, so an all-zero opcode ends the thread.

// The named litmus registers are in litmus_regs.sail.

val isla_elf_entry = impure "elf_entry" : unit -> int

function translate_addr(linear, access) = linear
function __check_pending_irq() = negate(1)
function __check_pending_smi() = false
// The MSRs that live in the emulator's MSR store (SYSENTER, PAT, DEBUGCTL,
// which VM entry and exit load and save) read as 0.
function __rdmsr(_) = zeros()
function __wrmsr(_, _) = ()

function fetch(n) = {
  let idx = unsigned(decode_pos - insn_start);
  assert(idx + n <= 8, "litmus instructions are at most 8 bytes");
  let result : bits(8 * 'n) = insn_buf[(8 * (idx + n) - 1) .. (8 * idx)];
  decode_pos = decode_pos + n;
  result
}

function __tlb_flush() = ()
// Translation is the identity: no cached paging-structure entries.
function ptc_invalidate(_) = ()
function ptc_speculate() = ()

// A 64-bit processor in the mode, CPL and CR4 the test's inputs select;
// the defaults (x86_litmus.toml) are user mode, as the user-mode emulator
// sets it up.
val litmus_init : unit -> unit
function litmus_init() = {
  // Fixed feature flags, so decode does not fork on them
  enable_features_all();
  system_mode = false;
  has_vmx = cpuid_vmx[0] == bitone;
  fault_vec = 0x0000000000000100;
  system_state = SysRunning;
  fault_pending = false;
  locked_insn = false;
  cur_mode = if cs_l[0] == bitone then LongMode else CompatibilityMode;
  cur_cpl = unsigned(cpl[1..0]);
  CR0 = 0x0000000080050033;  // PE MP ET NE WP AM PG
  CR4 = cr4;
  EFER = 0x0000000000000D01;
  write_rflags(0x0000000000000202);
  foreach (i from 0 to 5) {
    SegReg[i] = 0x0000;
    SegCache[i] = default_seg_desc_cache()
  };
  SegCache[1] = { SegCache[1] with seg_l = cs_l[0], seg_type = 0xB };
  foreach (i from 0 to 15) GPR[i] = zeros();
  GPR[0] = rax;
  GPR[3] = rbx;
  GPR[1] = rcx;
  GPR[2] = rdx;
  GPR[6] = rsi;
  GPR[7] = rdi;
  GPR[8] = r8;
  GPR[9] = r9;
  GPR[10] = r10;
  GPR[11] = r11;
  // The VMCS memory format is unspecified; no test reads a VMCS region's
  // data, and a symbolic mask makes every field VMPTRLD loads symbolic.
  foreach (i from 0 to 759) vmcs_format_key[i] = 0x00
}

val litmus_finish : unit -> unit
function litmus_finish() = {
  rax = GPR[0];
  rbx = GPR[3];
  rcx = GPR[1];
  rdx = GPR[2];
  rsi = GPR[6];
  rdi = GPR[7];
  r8 = GPR[8];
  r9 = GPR[9];
  r10 = GPR[10];
  r11 = GPR[11];
  sflags = read_rflags() & 0x00000000000008D5;
  vmx_mode = if in_vmx_non_root then 0x0000000000000002
             else if in_vmx_root then 0x0000000000000001
             else zeros();
  vmcs_cur = match vmcs_ptr { Some(pa) => pa, None() => ones() };
  vmcs_launch = zero_extend(vmcs.launch_state);
  vm_err = zero_extend(vmcs.vm_instruction_error);
  exit_rsn = zero_extend(vmcs.exit_reason)
}

// Execute the instruction in insn_buf at RIP.  A VM exit completes as in
// step(); a fault is recorded in fault_vec and ends the thread (result
// false) without advancing RIP.
val litmus_step : unit -> bool
function litmus_step() = {
  fault_pending = false;
  locked_insn = false;
  decode_pos = RIP;
  insn_start = RIP;
  rip_rel_pending = false;
  next_rip = None();
  let ok : bool = try { decode_execute(); true } catch {
    Fault(vec, _) => { fault_vec = to_bits(64, vec); false },
    VMExit(reason, qual) => { complete_vm_exit(reason, qual); true },
    X87Unmasked() => true,
  };
  locked_insn = false;
  if ok then RIP = match next_rip { Some(t) => t, None() => decode_pos };
  ok
}

function main() = {
  litmus_init();
  RIP = get_slice_int(64, isla_elf_entry(), 0);
  sail_end_cycle();
  var running : bool = true;
  while running do {
    let opcode : bits(64) = mem_read_event(64, acc_ifetch, RIP);
    if opcode == zeros() then running = false
    else {
      sail_instr_announce(opcode);
      insn_buf = zero_extend(opcode);
      running = litmus_step();
      sail_end_cycle()
    }
  };
  litmus_finish()
}

val isla_footprint : bits(64) -> bool
function isla_footprint(opcode) = {
  try {
    litmus_init();
    RIP = 0x0000000000400000;
    sail_end_cycle();
    insn_buf = zero_extend(opcode);
    let _ = litmus_step();
    true
  } catch {
    _ => false
  }
}
