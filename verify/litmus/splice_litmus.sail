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

function fetch(n) = {
  let idx = unsigned(decode_pos - insn_start);
  assert(idx + n <= 8, "litmus instructions are at most 8 bytes");
  let result : bits(8 * 'n) = insn_buf[(8 * (idx + n) - 1) .. (8 * idx)];
  decode_pos = decode_pos + n;
  result
}

// A 64-bit user-mode processor, as the user-mode emulator sets it up.
val litmus_init : unit -> unit
function litmus_init() = {
  system_state = SysRunning;
  fault_pending = false;
  locked_insn = false;
  cur_mode = LongMode;
  cur_cpl = 3;
  CR0 = 0x0000000080050033;  // PE MP ET NE WP AM PG
  CR4 = 0x0000000000000620;  // PAE OSFXSR OSXMMEXCPT
  EFER = 0x0000000000000D01;
  write_rflags(0x0000000000000202);
  foreach (i from 0 to 5) {
    SegReg[i] = 0x0000;
    SegCache[i] = default_seg_desc_cache()
  };
  SegCache[1] = { SegCache[1] with seg_l = bitone, seg_type = 0xB };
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
  GPR[11] = r11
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
  r11 = GPR[11]
}

// Execute the instruction in insn_buf at RIP.  A fault is not caught: no
// litmus test is expected to fault, and Isla reports the uncaught
// exception.
val litmus_step : unit -> unit
function litmus_step() = {
  fault_pending = false;
  locked_insn = false;
  decode_pos = RIP;
  insn_start = RIP;
  rip_rel_pending = false;
  next_rip = None();
  decode_execute();
  locked_insn = false;
  RIP = match next_rip { Some(t) => t, None() => decode_pos }
}

function main() = {
  litmus_init();
  RIP = get_slice_int(64, isla_elf_entry(), 0);
  sail_end_cycle();
  var running : bool = true;
  while running do {
    let opcode : bits(64) = mem_read_event(64, acc_ifetch, RIP);
    if opcode == zeros() then {
      litmus_finish();
      running = false
    } else {
      sail_instr_announce(opcode);
      insn_buf = zero_extend(opcode);
      litmus_step();
      sail_end_cycle()
    }
  }
}

val isla_footprint : bits(64) -> bool
function isla_footprint(opcode) = {
  try {
    litmus_init();
    RIP = 0x0000000000400000;
    sail_end_cycle();
    insn_buf = zero_extend(opcode);
    litmus_step();
    true
  } catch {
    _ => false
  }
}
