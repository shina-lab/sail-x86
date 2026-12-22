// x86-64 — Exception Handling

// Sail exception type for faults raised during decode/execute.
// Caught by step() and stored in fault registers.
union exception = {
  Fault  : (exception_vector, dword),
  VMExit : (dword, qword),  // (exit_reason, exit_qualification)
  // An unmasked x87 exception detected before writing a result. It
  // ends the x87 instruction without delivering an exception; the #MF
  // waits for the next waiting x87 instruction (dispatch_x87).
  X87Unmasked : unit,
}

// System state — tracks whether the CPU is running, halted, or handling a
// syscall.  SysWaitForSIPI is the wait-for-SIPI state of an application
// processor after INIT (SDM Vol.3A §10.4): it executes nothing until a
// startup IPI (x86_startup_ipi in mp.sail).
enum SystemState = { SysRunning, SysHalted, SysSyscall, SysWaitForSIPI }
register system_state : SystemState

// Fault registers — set by step() when an exception is caught.
// The C++ harness reads these to determine the fault disposition.
register fault_pending : bool
register fault_vector : exception_vector
register fault_error_code : dword

// Raise #GP(0) — the most common fault.
val raise_GP0 : forall ('a : Type). unit -> 'a
function raise_GP0() = {
  throw Fault(EXN_GP, 0x00000000);
  exit()  // never reached; satisfies type checker
}

// Raise #GP with a selector error code.
val raise_GP : forall ('a : Type). dword -> 'a
function raise_GP(sel) = {
  throw Fault(EXN_GP, sel);
  exit()  // never reached; satisfies type checker
}

// Raise #UD — invalid opcode.
val raise_UD : forall ('a : Type). unit -> 'a
function raise_UD() = {
  throw Fault(EXN_UD, 0x00000000);
  exit()  // never reached; satisfies type checker
}

// Raise #SS(0) — stack segment fault.
val raise_SS0 : forall ('a : Type). unit -> 'a
function raise_SS0() = {
  throw Fault(EXN_SS, 0x00000000);
  exit()  // never reached; satisfies type checker
}

// Raise #DE — divide error.
val raise_DE : forall ('a : Type). unit -> 'a
function raise_DE() = {
  throw Fault(EXN_DE, 0x00000000);
  exit()  // never reached; satisfies type checker
}

// Raise #BR — BOUND range exceeded.
val raise_BR : forall ('a : Type). unit -> 'a
function raise_BR() = {
  throw Fault(EXN_BR, 0x00000000);
  exit()  // never reached; satisfies type checker
}

// Raise #NM — device not available.
val raise_NM : forall ('a : Type). unit -> 'a
function raise_NM() = {
  throw Fault(EXN_NM, 0x00000000);
  exit()  // never reached; satisfies type checker
}

// CR0.EM and CR0.TS (SDM Vol.3A §2.5; APM Vol.2 §3.1.1).  An OS sets TS
// on a task switch and saves the x87, MMX and SIMD state of the old task
// only when the new one first uses it, on the #NM; EM says there is no
// x87 FPU.
//
// #UD and #NM are both faults from decoding the instruction, in one class
// whose internal order the manuals leave open: "Faults from Decoding the
// Next Instruction ... Invalid Opcode (#UD), Coprocessor Not Available
// (#NM)", and "the priority of events within a class is
// implementation-dependent" (SDM Vol.3A §7.9, Table 7-2, class 9);
// "interrupt prioritization within a group is implementation dependent"
// (APM Vol.2 §8.5, Table 8-9, group 6). The checks generally follow
// encoding validation (insn_dispatch.sail, vex_check_form,
// evex_check_form). For x87 the D8-DF escape checks EM and TS before
// validating its subopcode (dispatch_x87). Group 15 opcodes /0 and /1
// also perform this check early, depending on the vendor and encoding.
// Both come before the instruction touches its operands: Table 7-2 "does
// not specify the prioritization of faults that arise during instruction
// execution" (#GP, #SS, #PF, #AC), which follow the decoding, and the
// APM puts those in group 7, below group 6.
//
// PAUSE, PREFETCHh, SFENCE, LFENCE, MFENCE, MOVNTI, CLFLUSH, CRC32 and
// POPCNT (SDM Vol.3A §2.5) and the VEX-encoded general-purpose
// instructions (BMI1, BMI2: Vol.2A §2.6.1, Type 13) are not affected.

// MMX and legacy-encoded SSE instructions, LDMXCSR, STMXCSR and EMMS: #UD
// if EM = 1, whatever TS; else #NM if TS = 1.  SDM Vol.3A §2.5: "If the EM
// flag is set, the setting of the TS flag has no effect on the execution
// of x87 FPU/MMX/SSE/SSE2/SSE3/SSSE3/SSE4 instructions" (Table 15-1 for
// MMX, Table 16-1 for SSE; the exception classes of Vol.2A §2.5; the EMMS
// page).  APM Vol.2 §3.1.1: EM "forces an invalid-opcode exception (#UD)
// when an attempt is made to execute any of the 64-bit or 128-bit media
// instructions", TS an #NM, whose order is open (§8.5, Table 8-9, group
// 6); the model takes the SDM's.
val check_cr0_sse : unit -> unit
function check_cr0_sse() = {
  if CR0[2] == 0b1 then raise_UD();   // EM
  if CR0[3] == 0b1 then raise_NM()    // TS
}

// Legacy XMM instructions, including mixed MMX/XMM operations, and
// LDMXCSR/STMXCSR require CR4.OSFXSR (SDM Vol.2A §2.5). MMX-only and
// VEX/EVEX instructions have no such requirement.
val check_legacy_sse : unit -> unit
function check_legacy_sse() = {
  if CR4[9] == bitzero then raise_UD();
  check_cr0_sse()
}

// The VEX- and EVEX-encoded SIMD instructions, the opmask instructions,
// and XSAVE, XRSTOR, XSAVEOPT, XSAVEC, XSAVES and XRSTORS: #NM if TS = 1.
// EM does not affect them in the SDM: its VEX classes name it only as
// "Legacy SSE instruction: If CR0.EM[bit 2] = 1" (Vol.2A §2.5, Type 5,
// Table 2-22) or not at all (Types 6, 8 and 12), the EVEX Types E1-E12
// (§2.8) and the opmask Types K20 and K21 (§2.9) not at all, and neither
// manual's XSAVE pages name it.  The APM's #UD for "any SSE instruction
// (uses ZMM/YMM/XMM registers) ... when CR0.EM = 1" (Vol.2 §8.2.7), and
// for AVX-512 under "CR0.EM = 1" (Vol.4 §3.2.1), was not observed on
// Zen 4 in general. VLDMXCSR and VSTMXCSR on that host do follow the
// legacy EM rule (dispatch_vex_with_byte2).
val check_cr0_ts : unit -> unit
function check_cr0_ts() = if CR0[3] == 0b1 then raise_NM()

// x87 instructions (Vol.3A Table 2-2), FXSAVE and FXRSTOR: #NM if EM = 1
// or TS = 1.  FXSAVE and FXRSTOR: "#NM If CR0.TS[bit 3] = 1. If
// CR0.EM[bit 2] = 1." (SDM Vol.2A FXSAVE, FXRSTOR); "setting EM to 1
// forces an invalid-opcode exception (#UD) when an attempt is made to
// execute any of the 64-bit or 128-bit media instructions except the
// FXSAVE and FXRSTOR instructions.  Attempting to execute these
// instructions when EM is set results in an #NM exception instead" (APM
// Vol.2 §3.1.1). WAIT/FWAIT has a rule of its own (opcode 9B).
val check_cr0_x87 : unit -> unit
function check_cr0_x87() = if CR0[2] == 0b1 | CR0[3] == 0b1 then raise_NM()

// Native x87 exception delivery (SDM Vol.1 §8.7.1). The instruction
// that sets FSW.ES has finished. Fault at the next waiting instruction
// before it can touch the x87 stack or its memory operand. With NE clear
// the external FERR#/IGNNE# protocol is outside the CPU model.
val check_pending_x87 : unit -> unit
function check_pending_x87() =
  if (CR0[5] & x87_sw[7]) == bitone then throw Fault(EXN_MF, 0x00000000)
