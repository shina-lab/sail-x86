// x86-64 — Exception and Interrupt Delivery
//
// In system mode, faults are delivered through the IDT:
//   1. Read 16-byte gate descriptor from IDTR_base + vector * 16
//   2. Read the TSS stack pointer for an IST or privilege change
//   3. Push interrupt frame: SS, RSP, RFLAGS, CS, RIP [, error code]
//   4. Install the handler CS, RIP and CPL
//   5. If interrupt gate (not trap gate), clear IF
//
// Double-fault escalation follows SDM Vol.3 Table 7-5:
//   - Contributory during contributory → #DF
//   - Contributory or #PF during #PF → #DF
//   - Contributory or #PF during #DF → Triple fault (shutdown)
//   - All other combinations → handle serially
//
// This mirrors sail-riscv's trap_handler() but is more complex because
// x86 pushes a stack frame through memory (which can itself fault).

// IDT gate descriptor (parsed from 16-byte raw descriptor)
struct IDTGate = {
  gate_offset  : qword,        // handler RIP (assembled from 3 fields)
  gate_sel     : word,         // target CS selector
  gate_ist     : range(0, 7),  // IST index (0 = legacy stack switching)
  gate_type    : bits(4),      // 0xE = interrupt gate, 0xF = trap gate
  gate_dpl     : range(0, 3),  // gate DPL
  gate_present : bool,
  gate_s       : bit,        // must be zero for a system descriptor
}

// Classify an exception vector for double-fault escalation.
// SDM Vol.3 Table 7-4.
val classify_exception : exception_vector -> ExceptionClass
function classify_exception(vec) =
  if vec == 0 | vec == 10 | vec == 11 | vec == 12 | vec == 13 then
    EC_Contributory
  else if vec == 14 then
    EC_PageFault
  else
    EC_Benign

// Fault-class exceptions (SDM Vol.3A Table 7-1).  The RFLAGS image pushed
// for these carries RF = 1 so the instruction restarts past any instruction
// breakpoint (Vol.3B §20.3.1.1).  #DB is left out: its instruction-
// breakpoint fault pushes the current RF, like a trap.
val is_fault_class : exception_vector -> bool
function is_fault_class(vec) =
  vec == 0 | vec == 5 | vec == 6 | vec == 7 | vec == 10 | vec == 11 | vec == 12
  | vec == 13 | vec == 14 | vec == 16 | vec == 17 | vec == 19 | vec == 20 | vec == 21

// Read and parse a 16-byte IDT gate descriptor.
val read_idt_gate : exception_vector -> IDTGate
function read_idt_gate(vec) = {
  let vec_offset : qword = to_bits(64, vec * 16);
  let base : qword = IDTR_base + vec_offset;
  // IDT reads go through virtual address translation because the kernel
  // stores IDTR_base as a virtual address.  These are implicit supervisor
  // accesses (SDM Vol.3A §4.6) — they bypass U/S even though the CPU
  // may still be at CPL=3 for the first moment of fault delivery.
  let lo : qword = read_mem_implicit(base);
  let hi : qword = read_mem_implicit(base + 8);

  // Offset = hi[31:0] @ lo[63:48] @ lo[15:0]
  let offset_lo  : word  = lo[15..0];
  let offset_mid : word  = lo[63..48];
  let offset_hi  : dword = hi[31..0];
  let offset : qword = zero_extend(offset_hi) @ offset_mid @ offset_lo;

  // Selector = lo[31:16]
  let sel : word = lo[31..16];

  // IST = lo[34:32]
  let ist : range(0, 7) = unsigned(lo[34..32]);

  // Type = lo[43:40]
  let gtype : bits(4) = lo[43..40];

  // DPL = lo[46:45]
  let dpl : range(0, 3) = unsigned(lo[46..45]);

  // Present = lo[47]
  let present : bool = lo[47] == 0b1;

  struct {
    gate_offset = offset,
    gate_sel = sel,
    gate_ist = ist,
    gate_type = gtype,
    gate_dpl = dpl,
    gate_present = present,
    gate_s = lo[44],
  }
}

// Check if an exception vector has an error code.
val has_error_code : exception_vector -> bool
function has_error_code(vec) =
  vec == EXN_DF | vec == EXN_TS | vec == EXN_NP |
  vec == EXN_SS | vec == EXN_GP | vec == EXN_PF | vec == EXN_AC

// Push a value onto a stack given as a linear address.
// The caller is responsible for segmentation; this just decrements,
// writes, and returns the new linear stack pointer.
val push_to_stack : forall 'n, 8 <= 'n & 'n <= 64. (implicit('n), qword, bits('n)) -> qword
function push_to_stack(n, sp, value) = {
  let new_sp = sp - n / 8;
  write_mem(new_sp, value);
  new_sp
}

// Optional return address override for software interrupts (INT n, INT3).
// When Some(addr), deliver_exception_inner pushes addr instead of RIP.
// Reset to None() after each use.
register sw_return_rip : option(qword) = None()

// Read and parse an 8-byte IDT gate descriptor (protected mode).
// SDM Vol.3A §6.11: offset[31:16] @ offset[15:0], selector, type/DPL/P.
val read_idt_gate_32 : exception_vector -> IDTGate
function read_idt_gate_32(vec) = {
  let vec_offset : qword = to_bits(64, vec * 8);
  let base : qword = IDTR_base + vec_offset;
  let lo : dword = read_mem_implicit(base);
  let hi : dword = read_mem_implicit(base + 4);

  // Offset = hi[31:16] @ lo[15:0]
  let offset : dword = hi[31..16] @ lo[15..0];
  let sel : word = lo[31..16];
  let gtype : bits(4) = hi[11..8];
  let dpl : range(0, 3) = unsigned(hi[14..13]);
  let present : bool = hi[15] == 0b1;

  struct {
    gate_offset = zero_extend(offset),
    gate_sel = sel,
    gate_ist = 0,  // No IST in protected mode
    gate_type = gtype,
    gate_dpl = dpl,
    gate_present = present,
    gate_s = hi[12],
  }
}

// Task gates can appear in a legacy IDT, including for entry from
// virtual-8086 mode. The IDT error code applies only to the gate.
val check_legacy_idt_gate : (IDTGate, EventKind, cpl_t, dword, dword) -> unit
function check_legacy_idt_gate(gate, kind, level, idt_err, ext) = {
  if gate.gate_s == bitone | (gate.gate_type != 0x5 & gate.gate_type != 0x6 &
     gate.gate_type != 0x7 & gate.gate_type != 0xE & gate.gate_type != 0xF) then raise_GP(idt_err);
  if kind == EV_SoftwareInt & gate.gate_dpl < level then raise_GP(idt_err);
  if ~(gate.gate_present) then throw Fault(EXN_NP, idt_err);
  if gate.gate_type == 0x5 then {
    check_task_gate_target(gate.gate_sel, ext);
    // The switch itself is still unsupported.
    raise_GP(idt_err)
  }
}

// Read ESP0 and SS0 from the 32-bit TSS (for privilege-level changes).
// ESP0 is at offset 4, SS0 is at offset 8 (low 16 bits).
val read_tss_esp0_32 : unit -> (dword, word)
function read_tss_esp0_32() = {
  let esp0 : dword = read_mem_implicit(TR_base + 4);
  let ss0  : word  = read_mem_implicit(TR_base + 8);
  (esp0, ss0)
}

// Protected mode interrupt delivery (SDM Vol.3A §6.12).
// Reads 8-byte IDT gate, pushes 32-bit or 16-bit interrupt frame.
// Virtual-8086 delivery always enters a ring-0, nonconforming code segment
// and saves all six segment selectors (SDM Vol.3B §23.3.1.1; Vol.2 INT,
// INTERRUPT-FROM-VIRTUAL-8086-MODE). Validate before changing the mode or
// caches, so a fault in delivery can still build the virtual-8086 frame.
val deliver_exception_vm86 : (exception_vector, dword, EventKind) -> unit
function deliver_exception_vm86(vec, err_code, kind) = {
  let old_ip : qword = match sw_return_rip { Some(ip) => ip, None() => RIP };
  sw_return_rip = None();
  let ext : dword = if kind == EV_SoftwareInt then 0x00000000 else 0x00000001;
  let idt_err : dword = to_bits(32, vec * 8 + 2) | ext;
  if vec * 8 + 7 > unsigned(IDTR_limit) then raise_GP(idt_err);
  let gate = read_idt_gate_32(vec);
  check_legacy_idt_gate(gate, kind, 3, idt_err, ext);
  let cs_err = selector_error_code(gate.gate_sel) | ext;
  if gate.gate_sel[15..2] == zeros() then raise_GP(ext);
  if ~(descriptor_in_bounds(gate.gate_sel)) then raise_GP(cs_err);
  let code_desc = read_descriptor(gate.gate_sel);
  // SDM Vol.2A p.3-472 checks presence before the VM86-specific
  // restrictions. Zen 4 rejects an illegal handler with #GP even if
  // the code segment is absent (APM Vol.3 INT, p.201).
  let invalid_handler = code_desc.seg_type[2] == bitone | code_desc.seg_dpl != 0;
  if code_desc.seg_s == bitzero | code_desc.seg_type[3] == bitzero |
     (invalid_handler & (vendor == Vendor_AMD | code_desc.seg_present == bitone)) then
    raise_GP(cs_err);
  if code_desc.seg_present == bitzero then throw Fault(EXN_NP, cs_err);
  let is_32bit = gate.gate_type[3] == bitone;
  let target = if is_32bit then gate.gate_offset else zero_extend(gate.gate_offset[15..0]);
  if unsigned(target) > unsigned(code_desc.seg_limit) then raise_GP(ext);

  if unsigned(TR_limit) < 9 then throw Fault(EXN_TS, selector_error_code(TR) | ext);
  let (esp0, ss0) = read_tss_esp0_32();
  let ss_err = selector_error_code(ss0) | ext;
  if ss0[15..2] == zeros() then throw Fault(EXN_TS, ext);
  let stack_desc : SegDescCache = try { read_descriptor(ss0) } catch {
    Fault(v, e) => {
      if v == EXN_GP then throw Fault(EXN_TS, e | ext) else throw Fault(v, e);
      exit()
    }
  };
  if ss0[1..0] != 0b00 | stack_desc.seg_dpl != 0 |
     stack_desc.seg_s == bitzero | stack_desc.seg_type[3] == bitone |
     stack_desc.seg_type[1] == bitzero then throw Fault(EXN_TS, ss_err);
  if stack_desc.seg_present == bitzero then throw Fault(EXN_SS, ss_err);

  let with_error = kind == EV_Exception & has_error_code(vec);
  let frame_bytes = (if is_32bit then 4 else 2) * (if with_error then 10 else 9);
  let sas : {16, 32} = if stack_desc.seg_db == bitone then 32 else 16;
  let sp = esp0[sas - 1 .. 0];
  let bottom = sp - frame_bytes;
  // An empty stack may use SP=0 to denote the top of its address range.
  // Expand-down segments accept offsets above, rather than below, limit.
  // Subtract at stack width before widening so zero denotes 2^sas.
  let top : range(1, 4294967296) = unsigned(sp - 1) + 1;
  let outside_limit : bool = if stack_desc.seg_type[2] == bitone then
                               top - frame_bytes <= unsigned(stack_desc.seg_limit)
                             else top - 1 > unsigned(stack_desc.seg_limit);
  if top < frame_bytes | outside_limit then
    throw Fault(EXN_SS, ss_err);
  let flags = read_rflags();
  let old_sp : dword = v(RSP);
  var addr : qword = stack_desc.seg_base + top;

  // The new stack is an implicit supervisor access, even though the
  // interrupted virtual-8086 program was running at CPL 3.
  var accessed_code = code_desc;
  var accessed_stack = stack_desc;
  cur_cpl = 0;
  try {
    accessed_code = access_segment_descriptor(gate.gate_sel, code_desc);
    accessed_stack = access_segment_descriptor(ss0, stack_desc);
    foreach (j from 0 to 4) {
      let i : segreg_idx = match j { 0 => GS, 1 => FS, 2 => DS, 3 => ES, _ => SS };
      if is_32bit then addr = push_to_stack(addr, zero_extend(32, read_segreg(i)))
      else addr = push_to_stack(addr, read_segreg(i))
    };
    if is_32bit then {
      addr = push_to_stack(addr, old_sp);
      addr = push_to_stack(addr, flags[31..0]);
      addr = push_to_stack(addr, zero_extend(32, read_segreg(CS)));
      addr = push_to_stack(addr, old_ip[31..0]);
      if with_error then addr = push_to_stack(addr, err_code)
    } else {
      addr = push_to_stack(addr, old_sp[15..0]);
      addr = push_to_stack(addr, flags[15..0]);
      addr = push_to_stack(addr, read_segreg(CS));
      addr = push_to_stack(addr, old_ip[15..0]);
      if with_error then addr = push_to_stack(addr, err_code[15..0])
    }
  } catch {
    Fault(v, e) => { cur_cpl = 3; throw Fault(v, e) }
  };

  sw_return_rip = None();
  cur_mode = ProtectedMode;
  SegCache[CS] = accessed_code;
  SegCache[SS] = accessed_stack;
  write_segreg(CS, gate.gate_sel & 0xFFFC);
  write_segreg(SS, ss0);
  // The INT pseudocode loads ESP0, but the AMD and Intel hosts write
  // only SP for a 16-bit monitor stack, preserving the interrupted ESP's
  // high half. The gate width determines the frame slots independently.
  v(RSP) = bottom;
  foreach (j from 0 to 3) {
    let i : segreg_idx = match j { 0 => ES, 1 => DS, 2 => FS, _ => GS };
    write_segreg(i, 0x0000);
    SegCache[i] = {default_seg_desc_cache() with seg_present = bitzero, seg_limit = zeros()}
  };
  RIP = target;
  if gate.gate_type == 0xE | gate.gate_type == 0x6 then IF_flag = bitzero;
  TF = bitzero;
  NT = bitzero;
  RF = bitzero
}

// Legacy protected-mode interrupt/trap gates. SDM Vol.3A section 7.12.1
// and Vol.2A INT, INTER/INTRA-PRIVILEGE-LEVEL-INTERRUPT: the target code
// descriptor chooses CPL, and every frame is relative to the selected SS.
val deliver_exception_inner_32 : (exception_vector, dword, EventKind) -> unit
function deliver_exception_inner_32(vec, err_code, kind) = {
  let old_eip : dword = match sw_return_rip {
    Some(addr) => addr[31..0],
    None() => RIP[31..0],
  };
  sw_return_rip = None();
  let old_cs = read_segreg(CS);
  let old_eflags = read_rflags()[31..0];
  let old_esp : dword = v(RSP);
  let old_ss = read_segreg(SS);
  let old_cpl = cur_cpl;
  let ext : dword = if kind == EV_SoftwareInt then 0x00000000 else 0x00000001;
  let idt_err : dword = to_bits(32, vec * 8 + 2) | ext;
  if vec * 8 + 7 > unsigned(IDTR_limit) then throw Fault(EXN_GP, idt_err);
  let gate = read_idt_gate_32(vec);
  check_legacy_idt_gate(gate, kind, old_cpl, idt_err, ext);
  let cs_err = selector_error_code(gate.gate_sel) | ext;
  if gate.gate_sel[15..2] == zeros() then raise_GP(ext);
  if ~(descriptor_in_bounds(gate.gate_sel)) then raise_GP(cs_err);
  let target = read_descriptor(gate.gate_sel);
  if target.seg_s == 0b0 | target.seg_type[3] == 0b0 | target.seg_dpl > old_cpl then
    raise_GP(cs_err);
  if target.seg_present == 0b0 then throw Fault(EXN_NP, cs_err);
  let width : {16, 32} = if gate.gate_type[3] == 0b1 then 32 else 16;
  let offset : qword = zero_extend(gate.gate_offset[width - 1 .. 0]);
  let inward : bool = target.seg_type[2] == 0b0 & target.seg_dpl < old_cpl;
  let level : cpl_t = if inward then target.seg_dpl else old_cpl;
  var stack_desc = SegCache[SS];
  var stack_sel = old_ss;
  var stack_sp : qword = zero_extend(old_esp);
  if inward then {
    let (new_sp, new_ss) = read_privilege_stack(level);
    stack_desc = validate_privilege_stack(new_ss, level);
    stack_sel = new_ss;
    stack_sp = new_sp
  };
  var frame : vector(6, dword) = [
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000
  ];
  let first : {0, 1} = if kind == EV_Exception & has_error_code(vec) then 1 else 0;
  frame[0] = err_code;
  frame[first] = old_eip;
  frame[first + 1] = zero_extend(old_cs);
  frame[first + 2] = old_eflags;
  if inward then {
    frame[first + 3] = old_esp;
    frame[first + 4] = zero_extend(old_ss)
  };
  let count : range(3, 6) = first + (if inward then 5 else 3);
  let new_sp = write_legacy_frame(stack_desc, stack_sp, frame, count, 0, width, level,
                                  if inward then selector_error_code(stack_sel) else 0x00000000);
  // Both hosts fault on a bad target offset after writing the frame
  // but before changing the segment registers, stack pointer or CPL.
  if unsigned(offset) > unsigned(target.seg_limit) then raise_GP(ext);
  let accessed_target = access_segment_descriptor(gate.gate_sel, target);
  if inward then {
    let accessed_stack = access_segment_descriptor(stack_sel, stack_desc);
    write_segreg(SS, stack_sel);
    // SDM Vol.3A 3.4.3/7.12.1: implicit SS loads replace its hidden cache.
    SegCache[SS] = accessed_stack
  };
  let sas = stack_addr_size();
  v(RSP) = new_sp[sas - 1 .. 0];
  cur_cpl = level;
  write_segreg(CS, (gate.gate_sel & 0xFFFC) | zero_extend(to_bits(2, level)));
  SegCache[CS] = accessed_target;
  RIP = offset;
  if gate.gate_type == 0xE | gate.gate_type == 0x6 then IF_flag = 0b0;
  TF = 0b0;
  NT = 0b0;
  RF = 0b0;
}

// Real mode interrupt delivery via IVT (SDM Vol.3A §7.9).
// IDTR addresses a table of 4-byte entries (IP:CS, little-endian).
// Pushes FLAGS, CS, IP (16-bit each). Clears IF, TF, AC and RF.
// No error codes, no privilege checks.
val deliver_exception_real : (exception_vector) -> unit
function deliver_exception_real(vec) = {
  let old_ip  : word = match sw_return_rip {
    Some(addr) => addr[15..0],
    None() => RIP[15..0],
  };
  sw_return_rip = None();
  let old_cs    : word = read_segreg(CS);
  let old_flags : word = read_rflags()[15..0];

  // Read IVT entry: 2 bytes IP at vec*4, 2 bytes CS at vec*4+2
  if vec * 4 + 3 > unsigned(IDTR_limit) then raise_GP0();
  let ivt_addr : qword = IDTR_base + to_bits(64, vec * 4);
  let new_ip : word = phys_read(ivt_addr);
  let new_cs : word = phys_read(ivt_addr + 2);

  // Push FLAGS, CS, IP (16-bit each) onto SS:SP stack
  push(old_flags);
  push(old_cs);
  push(old_ip);

  // Load new CS:IP
  load_segment_register(CS, new_cs);
  RIP = zero_extend(new_ip);

  // SDM Vol.2A p.3-470, APM Vol.3 INT_N_REAL. Neither AC nor
  // RF has a slot in the 16-bit FLAGS image.
  IF_flag = 0b0;
  TF = 0b0;
  AC_flag = 0b0;
  RF = 0b0;
}

// IA-32e mode delivery through a 64-bit interrupt or trap gate (SDM
// Vol.2A INT n, "IA-32e-MODE", INTER- and INTRA-PRIVILEGE-LEVEL-INTERRUPT;
// Vol.3A §7.14; APM Vol.2 §8.9).  Every check precedes the first change of
// state, and CPL stays the interrupted one until the frame is pushed, so a
// fault in delivery is itself delivered from the interrupted context.
//   - The 16-byte gate must lie within the IDT limit and be a 64-bit
//     interrupt (E) or trap (F) gate; INT n, INT3 and INTO also need gate
//     DPL >= CPL; all #GP(vector*8+2+EXT); a not-present gate #NP(same).
//   - The target selector must not be null (#GP(EXT)), and must name a
//     present (#NP(sel+EXT)) 64-bit code segment (L = 1, D = 0) with
//     DPL <= CPL (#GP(sel+EXT)).
//   - A nonconforming segment with DPL < CPL raises CPL to its DPL and
//     takes RSP from the TSS's RSP[DPL] (or the gate's IST entry), with SS
//     a null selector of RPL = new CPL; otherwise CPL, and SS, stay, and
//     RSP is the interrupted one (or the IST entry).  A TSS entry beyond
//     the TSS limit is #TS(TSS selector+EXT), a non-canonical new stack
//     #SS(EXT), and a non-canonical handler address #GP(EXT).
// EXT (bit 0 of those error codes) is clear for INT n, INT3 and INTO, and
// set for everything else, INT1 included (Vol.3A §7.13).
val deliver_exception_ia32e : (exception_vector, dword, EventKind) -> unit
function deliver_exception_ia32e(vec, err_code, kind) = {
  let old_rip : qword = match sw_return_rip {
    Some(addr) => addr,
    None() => RIP,
  };
  sw_return_rip = None();
  let old_cs  : word  = read_segreg(CS);
  let old_rflags : qword = read_rflags();
  let old_rsp : qword = v(RSP);
  let old_ss  : word  = read_segreg(SS);
  let old_cpl : cpl_t = cur_cpl;
  let ext : dword = if kind == EV_SoftwareInt then 0x00000000 else 0x00000001;
  let idt_err : dword = to_bits(32, vec * 8 + 2) | ext;

  // SDM Vol.2A INT, IA-32e-MODE and TRAP-OR-INTERRUPT-GATE.
  // The IDT uses 16-byte entries, but an error code uses vector * 8.
  // INT1 bypasses the DPL check and contributes EXT = 1.
  if vec * 16 + 15 > unsigned(IDTR_limit) then raise_GP(idt_err);
  let gate = read_idt_gate(vec);
  if gate.gate_s == bitone | (gate.gate_type != 0xE & gate.gate_type != 0xF) then raise_GP(idt_err);
  if kind == EV_SoftwareInt & gate.gate_dpl < old_cpl then raise_GP(idt_err);
  if ~(gate.gate_present) then throw Fault(EXN_NP, idt_err);
  let cs_err = selector_error_code(gate.gate_sel) | ext;
  if gate.gate_sel[15..2] == zeros() then raise_GP(ext);
  if ~(descriptor_in_bounds(gate.gate_sel)) then raise_GP(cs_err);
  let target = read_descriptor(gate.gate_sel);
  if target.seg_s == bitzero | target.seg_type[3] == bitzero |
     target.seg_l == bitzero | target.seg_db == bitone |
     target.seg_dpl > old_cpl then raise_GP(cs_err);
  if target.seg_present == bitzero then throw Fault(EXN_NP, cs_err);
  let inward = target.seg_type[2] == bitzero & target.seg_dpl < old_cpl;
  let level : cpl_t = if inward then target.seg_dpl else old_cpl;
  var new_rsp : qword = old_rsp;
  if inward | gate.gate_ist != 0 then {
    let offset = if gate.gate_ist == 0 then 4 + 8 * level else 28 + 8 * gate.gate_ist;
    if offset + 7 > unsigned(TR_limit) then throw Fault(EXN_TS, selector_error_code(TR) | ext);
    new_rsp = read_mem_implicit(TR_base + to_bits(64, offset))
  };
  if ~(is_canonical_linear(new_rsp)) then throw Fault(EXN_SS, ext);
  if ~(is_canonical_linear(gate.gate_offset)) then raise_GP(ext);
  // The whole frame must be canonical (SDM Vol.2A INT n, IA-32e-MODE).
  let frame_bottom : qword = (new_rsp & 0xFFFFFFFFFFFFFFF0)
                             - (if kind == EV_Exception & has_error_code(vec) then 48 else 40);
  if ~(is_canonical_linear(frame_bottom)) then throw Fault(EXN_SS, ext);
  let code = access_segment_descriptor(gate.gate_sel, target);
  // The IDT, GDT and TSS lookups above are implicit supervisor accesses.
  // The stack write uses the destination CPL. Restore the old CPL on a
  // nested fault so that the next gate sees the original context.
  cur_cpl = level;

  // Align stack to 16 bytes (architecturally required in IA-32e mode,
  // SDM Vol.3 §7.14.2).
  new_rsp = new_rsp & 0xFFFFFFFFFFFFFFF0;

  // 4. Push interrupt frame: SS, RSP, RFLAGS, CS, RIP
  new_rsp = push_to_stack(new_rsp, zero_extend(64, old_ss));
  new_rsp = push_to_stack(new_rsp, old_rsp);
  new_rsp = push_to_stack(new_rsp, old_rflags);
  new_rsp = push_to_stack(new_rsp, zero_extend(64, old_cs));
  new_rsp = push_to_stack(new_rsp, old_rip);

  // 5. Push error code if applicable: only an exception has one (SDM
  // Vol.3A Table 7-1, §7.13); a software or external interrupt at the
  // same vector does not.
  if kind == EV_Exception & has_error_code(vec) then {
    new_rsp = push_to_stack(new_rsp, zero_extend(64, err_code))
  };

  // 6. Update RSP
  v(RSP) = new_rsp;

  if inward then {
    write_segreg(SS, to_bits(16, level));
    SegCache[SS] = {default_seg_desc_cache() with seg_dpl = level}
  };
  write_segreg(CS, (gate.gate_sel & 0xFFFC) | to_bits(16, level));
  SegCache[CS] = code;
  cur_mode = LongMode;
  RIP = gate.gate_offset;
  if gate.gate_type == 0xE then IF_flag = 0b0;
  // "the processor also clears the VM, RF, and NT flags after saving
  // RFLAGS on the stack" (SDM Vol.3A §7.12.1.3).
  TF = 0b0;
  NT = 0b0;
  RF = 0b0
}

// Top-level inner delivery: dispatches by mode.
// May throw Fault if gate is not present or stack push faults.
// kind: EV_SoftwareInt for INT n, INT3 and INTO (gate DPL check, no error
//       code); EV_ExternalInt for an interrupt from the PIC/APIC (no error
//       code whatever the vector); EV_Exception otherwise, including INT1.
val deliver_exception_inner : (exception_vector, dword, EventKind) -> unit
function deliver_exception_inner(vec, err_code, kind) =
  if cur_mode == RealMode then deliver_exception_real(vec)
  else if cur_mode == Virtual8086Mode then deliver_exception_vm86(vec, err_code, kind)
  else if EFER[10] != 0b1 then deliver_exception_inner_32(vec, err_code, kind)
  else deliver_exception_ia32e(vec, err_code, kind)

// Deliver an exception/interrupt through the IDT.
//
// Handles double-fault escalation per SDM Vol.3 Table 7-5:
//   exception_depth 0: normal delivery
//   exception_depth 1: delivering an exception (class tracked in delivering_exc_class)
//   exception_depth 2: delivering #DF
//
// If delivery itself faults, the fault is caught and re-entered through
// this function, which applies the escalation rules before retrying.
// Triple fault throws Fault(EXN_MC, 0) as an unrecoverable signal; in VMX
// non-root operation it is VM exit 2 instead (SDM Vol.3C §26.2), which
// records no IDT-vectoring information (§28.2.4).
// Nested delivery recurses with one unit of fuel less (a termination measure
// for Lean); running out is a model failure, like the C emulator's stack.
// (Flags rather than early returns: Sail's Lean backend mistypes a try in a
// function with early returns.)
val deliver_exception_fuel : (nat, exception_vector, dword, EventKind) -> unit
termination_measure deliver_exception_fuel(fuel, _, _, _) = fuel
function deliver_exception_fuel(fuel, vec, err_code, kind) = {
  // Single-step bookkeeping (fetch_execute.sail): an event delivered during
  // an instruction means no single-step trap after it, and delivery ends
  // the STI and MOV SS/POP SS shadows (SDM Vol.3A §7.8.1, §7.8.3).
  event_delivered = true;
  ss_shadow = 0;
  sti_shadow = 0;

  // RF in the pushed RFLAGS image (SDM Vol.3B §20.3.1.1): 1 for a fault-
  // class exception, otherwise the current value (traps, software and
  // external interrupts, instruction-breakpoint #DB).  RF itself is cleared
  // again once the frame is pushed.
  if kind == EV_Exception & is_fault_class(vec) then RF = 0b1;

  // The interruption type (SDM Vol.3C Table 25-17): 0 external
  // interrupt, 3 hardware exception, or what the caller recorded.
  let typ : bits(3) = match next_event_type {
    Some(t) => t,
    None() => if kind == EV_ExternalInt then 0b000
              else if kind == EV_SoftwareInt then 0b100 else 0b011,
  };
  let injected = next_event_injected;
  next_event_type = None();
  next_event_injected = false;
  // An error code goes with a hardware exception that has one, outside
  // real-address mode.
  let has_ec : bool = typ == 0b011 & has_error_code(vec) & CR0[0] == 0b1;

  // VMX exception bitmap (SDM Vol.3C §26.2): in VMX non-root operation an
  // exception (hardware, INT1, INT3 or INTO; not INT n, an interrupt or an
  // event injected by VM entry) whose bit is set causes a VM exit instead
  // of delivery.  For #PF the bit is inverted unless the error code
  // matches the page-fault error-code mask and match fields.  #PF and #DB
  // leave CR2, DR6 and DR7 as they were and report the address or the
  // debug-exception bits in the exit qualification (§28.2.1).
  if in_vmx_non_root & vec <= 31 & ~(injected)
     & (typ == 0b011 | typ == 0b101 | typ == 0b110) then {
    let bit : bool = vmcs.exception_bitmap[vec] == 0b1;
    let exits : bool =
      if vec == EXN_PF then
        bit == ((err_code & vmcs.page_fault_error_mask) == vmcs.page_fault_error_match)
      else bit;
    if exits then {
      sw_return_rip = None();
      let qual : qword =
        if vec == EXN_PF then {
          let addr = CR2;
          CR2 = pf_prev_cr2;
          addr
        } else if vec == EXN_DB & typ == 0b011 then {
          DR6 = db_prev_dr6;
          DR7 = db_prev_dr7;
          db_exit_qual
        } else zeros();
      vmcs.exit_interruption_info = 0x80000000 | (zero_extend(typ) << 8) | to_bits(32, vec)
                                  | (if has_ec then 0x00000800 else 0x00000000);
      if has_ec then vmcs.exit_interruption_errcode = err_code;
      vmcs.exit_instr_length = if typ == 0b011 then zeros()
                               else (decode_pos - insn_start)[31..0];
      throw VMExit(VMEXIT_EXCEPTION_NMI, qual)
    }
  };

  // INT n is a software event even if n names a contributory fault.
  let second_class = if kind == EV_Exception then classify_exception(vec) else EC_Benign;

  // === Double-fault escalation (SDM Vol.3 Table 7-5) ===
  let escalated : bool = if exception_depth >= 2 then {
    // Currently delivering #DF
    match second_class {
      EC_Benign => (),  // Handle serially: deliver benign exception normally
      _ => {
        // Contributory or page fault during #DF → shutdown (triple fault)
        exception_depth = 0;
        if in_vmx_non_root then {
          vectoring_info = zeros();
          throw VMExit(VMEXIT_TRIPLE_FAULT, 0x0000000000000000)
        } else throw Fault(EXN_MC, 0x00000000)
      },
    };
    false
  } else if exception_depth == 1 then {
    // Currently delivering another exception — check escalation
    let escalate : bool = match delivering_exc_class {
      EC_Contributory => second_class == EC_Contributory,
      EC_PageFault    => second_class == EC_Contributory | second_class == EC_PageFault,
      EC_Benign       => false,
    };
    if escalate then {
      // Escalate to #DF
      exception_depth = 2;
      if fuel > 0 then deliver_exception_fuel(fuel - 1, EXN_DF, 0x00000000, EV_Exception)
        else assert(false, "deliver_exception: nesting too deep");
      true
    } else {
      // Handle serially: update class for further nesting checks
      delivering_exc_class = second_class;
      false
    }
  } else false;
  if ~(escalated) then {

    // Set nesting state for the duration of this delivery
    if exception_depth == 0 then {
      exception_depth = 1;
      delivering_exc_class = second_class;
    };

    // Attempt delivery — catch faults and re-enter with escalation
    // A VM exit during the delivery records the event being delivered
    // as IDT-vectoring information (SDM Vol.3C §28.2.4).
    vectoring_info = 0x80000000 | (zero_extend(typ) << 8) | to_bits(32, vec)
                   | (if has_ec then 0x00000800 else 0x00000000);
    vectoring_err = err_code;
    vectoring_len = if injected then vmcs.entry_instr_length
                    else (decode_pos - insn_start)[31..0];
    let saved_cpl = cur_cpl;
    // A fault delivering INT1 saves the address past F1 on the Xeon,
    // but that of F1 on Zen 4. Other #DB events have no INT1 override.
    let icebp = vendor == Vendor_Intel & kind == EV_Exception & vec == EXN_DB;
    let retry_ip = if icebp then sw_return_rip else None();
    let delivered : bool = try {
      deliver_exception_inner(vec, err_code, kind);
      vectoring_info = zeros();
      true
    } catch {
      Fault(vec2, err2) => {
        // The stack pushes run at the new CPL; the nested event is
        // delivered from the interrupted context.
        cur_cpl = saved_cpl;
        sw_return_rip = retry_ip;
        // Fault during delivery — re-enter with escalation logic (always an exception)
        if fuel > 0 then deliver_exception_fuel(fuel - 1, vec2, err2, EV_Exception)
        else assert(false, "deliver_exception: nesting too deep");
        false
      }
    };

    // Successful delivery — reset nesting
    if delivered then exception_depth = 0
  }
}

val deliver_exception : (exception_vector, dword, EventKind) -> unit
function deliver_exception(vec, err_code, kind) = deliver_exception_fuel(64, vec, err_code, kind)
