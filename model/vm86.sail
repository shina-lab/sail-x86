// Virtual-8086 execution and interrupt virtualization (SDM Vol.3B §23).
// VM is represented by cur_mode; VIF and VIP are independent EFLAGS bits.

// IRETD at CPL 0 is the non-task-switch entry to virtual-8086 mode.
// Read the complete frame before changing any segment or privilege state.
val iret_to_vm86 : (qword, word, qword) -> unit
function iret_to_vm86(ip, cs, flags) = {
  if EFER[10] == bitone then raise_GP0();
  let sp : dword = pop(32);
  // On entry to VM86 both hosts read the full dword of the final
  // (GS) slot, including its padding. Use the SDM's 32-bit pops for
  // this extension of the frame, distinct from a protected return.
  let ss : word = pop(32)[15..0];
  let es : word = pop(32)[15..0];
  let ds : word = pop(32)[15..0];
  let fs : word = pop(32)[15..0];
  let gs : word = pop(32)[15..0];
  if cpu_vm86_iret_limit_gp & (unsigned(ip) > 65535 | unsigned(ip) > unsigned(SegCache[CS].seg_limit)) then
    raise_GP0();
  cur_mode = Virtual8086Mode;
  cur_cpl = 3;
  write_rflags(flags);
  RF = flags[16];
  VIF = flags[19];
  VIP = flags[20];
  load_vm86_segment(CS, cs);
  load_vm86_segment(SS, ss);
  load_vm86_segment(ES, es);
  load_vm86_segment(DS, ds);
  load_vm86_segment(FS, fs);
  load_vm86_segment(GS, gs);
  v(RSP) = sp;
  // IRETD entry loads the low 16 bits of EIP: "RIP = temp_RIP AND
  // 0x0000FFFF" (APM Vol.3 IRET p.409).  The SDM's "IF EIP not within CS
  // limit THEN #GP(0)" (Vol.2A IRET, RETURN-TO-VIRTUAL-8086-MODE) is a
  // fault of one manual only, raised when cpu_vm86_iret_limit_gp is set,
  // before any state changes (see the top of the function).
  next_rip = Some(zero_extend(ip[15..0]))
}

// IRET within virtual-8086 mode cannot leave it or change IOPL/VIP.
// With VME, a 16-bit IRET virtualizes IF like POPF: at IOPL < 3, "VIF =
// EFLAGS.IF Stack Image", and with VIP = 1 an image with IF = 1 is #GP
// (APM Vol.2 §8.10.3 Table 8-12 p.295); the SDM's IRET pseudocode leaves
// this out, and Vol.3B §23.3.2 (p.23-16) names IRET beside POPF as an
// instruction after which VIF and VIP can both be set.
val iret_in_vm86 : forall 'os, 'os in {16, 32}. int('os) -> unit
function iret_in_vm86(os) = {
  let virtualize = IOPL != 0b11;
  // With VME active AMD reads the frame before rejecting IRETD
  // (APM Vol. 3 IRET_VIRTUAL). Intel rejects it before any pop.
  if virtualize & (CR4[0] == bitzero | (os != 16 & vendor == Vendor_Intel)) then raise_GP0();
  let (ip, cs, image) = pop_iret_frame(os);
  var flags : qword = image;
  if unsigned(ip) > 65535 then raise_GP0();
  if virtualize then {
    if os != 16 | flags[8] == bitone | (VIP == bitone & flags[9] == bitone) then raise_GP0();
    VIF = flags[9];
    flags[9] = IF_flag
  };
  flags[13..12] = IOPL;
  if os == 16 then {
    flags[18] = AC_flag;
    flags[21] = ID
  };
  write_rflags(flags);
  if os == 32 then RF = flags[16];
  load_vm86_segment(CS, cs);
  next_rip = Some(ip)
}

// IN/OUT/INS/OUTS always consult the I/O map in virtual-8086 mode.
// In protected mode only CPL > IOPL requires it (SDM Vol.1 §20.5).
// Reading the map is an implicit supervisor access, not a user data load.
val check_io_permission : (word, range(1, 4)) -> unit
function check_io_permission(port, nbytes) = {
  if cur_mode != RealMode & (cur_mode == Virtual8086Mode | cur_cpl > unsigned(IOPL)) then {
    if unsigned(TR_limit) < 103 then raise_GP0();
    let map_base : word = read_mem_implicit(TR_base + 102);
    let offset = unsigned(map_base) + unsigned(port[15..3]);
    if offset + 1 > unsigned(TR_limit) then raise_GP0();
    let permissions : word = read_mem_implicit(TR_base + offset);
    let mask : word = (0x0001 << nbytes) - 1;
    if ((permissions >> unsigned(port[2..0])) & mask) != zeros() then raise_GP0()
  }
}

// CLI/STI at insufficient IOPL can operate on VIF instead of IF. VME
// applies in virtual-8086 mode, PVI at CPL 3 in the other protected modes.
val exec_interrupt_flag : bool -> unit
function exec_interrupt_flag(enable) = {
  if cur_mode == RealMode | cur_cpl <= unsigned(IOPL) then {
    if enable & IF_flag == bitzero then sti_shadow = 2;
    IF_flag = if enable then bitone else bitzero
  } else {
    let virtualize = cur_cpl == 3 &
      (if cur_mode == Virtual8086Mode then CR4[0] == bitone else CR4[1] == bitone);
    if ~(virtualize) | (enable & VIP == bitone) then raise_GP0();
    VIF = if enable then bitone else bitzero
  }
}

// Return true if INT imm8 was redirected through the virtual-8086 IVT.
// The redirection bitmap occupies the 32 bytes before the TSS I/O map.
// INT3, INTO and INT1 never use it (SDM Vol.3B §23.3.3).
val redirect_vm86_interrupt : (exception_vector, qword) -> bool
function redirect_vm86_interrupt(vec, return_ip) = {
  if cur_mode != Virtual8086Mode then return false;
  if CR4[0] == bitone then {
    if unsigned(TR_limit) < 103 then raise_GP0();
    let map_base : word = read_mem_implicit(TR_base + 102);
    let base : range(0, 65535) = unsigned(map_base);
    // READ_BIT_ARRAY checks the addressed byte. Even if bit 0 would
    // lie before the TSS, a later vector can select a valid byte.
    let vec_bits : byte = to_bits(8, vec);
    let offset = base - 32 + unsigned(vec_bits[7..3]);
    if offset < 0 | offset > unsigned(TR_limit) then raise_GP0();
    let entry : byte = read_mem_implicit(TR_base + offset);
    if entry[unsigned(vec_bits[2..0])] == bitzero then {
      // The virtual IVT is at linear address zero, not IDTR.base, and
      // its implicit reads use supervisor privilege (Vol.3A §4.6).
      let target : dword = read_mem_implicit(to_bits(64, vec * 4));
      // APM Vol.3 INT_N_VIRTUAL uses three word pushes. SP can wrap
      // between slots. On a later #SS or #PF, step restores RSP but
      // the earlier stores remain visible.
      // No `var` updated under an `if`: the Lean backend rejects it here.
      let flags0 : word = read_rflags()[15..0];
      let flags : word = if IOPL != 0b11 then [flags0 with 9 = VIF, 13..12 = 0b11] else flags0;
      push(flags);
      push(read_segreg(CS));
      push(return_ip[15..0]);
      if IOPL == 0b11 then IF_flag = bitzero else VIF = bitzero;
      TF = bitzero;
      load_vm86_segment(CS, target[31..16]);
      next_rip = Some(zero_extend(target[15..0]));
      event_delivered = true;
      return true
    }
  };
  if IOPL != 0b11 then raise_GP0();
  false
}
