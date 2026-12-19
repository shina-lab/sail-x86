// Intel SDM Vol. 2A pp. 3-9, 3-12, 3-14 and 3-31. The independent
// reference adds a bit at a time. The carry entering the sign bit XOR
// the carry leaving it detects signed overflow.
enum AddOperation = { RefADD, RefADC, RefADCX, RefADOX }
enum AddOperands = { RegReg, RegMem, MemReg, RegImm, MemImm }

val check_addition : forall 'n, 'n in {8, 16, 32, 64}.
  (AddOperation, int('n), AddOperands, bits(120), range(1, 15),
   qword, qword, qword, qword, bits(6)) -> bool
function check_addition(op, n, operands, code, length, a, b, m, imm, flags) = {
  // splice-additions.sail supplies fetch bytes from insn_buf and
  // checks that any data access starts at 7000h without paging.
  cur_mode = LongMode;
  has_adx = true;
  CR4 = zeros();
  DR7 = zeros();
  DR0 = zeros(); DR1 = zeros(); DR2 = zeros(); DR3 = zeros();
  insn_buf = code;
  decode_pos = zeros();
  insn_start = zeros();
  rip_rel_pending = false;
  GPR[RAX] = a;
  GPR[RBX] = b;
  GPR[RDI] = 0x0000000000007000;
  mem_window = zeros();
  mem_window[63..0] = m;
  CF = flags[0]; PF = flags[1]; AF = flags[2];
  ZF = flags[3]; SF = flags[4]; OF = flags[5];
  decode_execute();

  let store = operands == MemReg | operands == MemImm;
  let x = if store then m else a;
  let y : qword = match operands {
    RegReg => b,
    RegMem => m,
    MemReg => b,
    RegImm => imm,
    MemImm => imm,
  };
  var value = x;
  if n == 32 & ~(store) then value[63..32] = zeros();
  var carry : bit = match op {
    RefADD  => bitzero,
    RefADC  => flags[0],
    RefADCX => flags[0],
    RefADOX => flags[5],
  };
  var parity = bitone;
  var aux = bitzero;
  var overflow = bitzero;
  foreach (i from 0 to n - 1) {
    let p = x[i] ^ y[i];
    let next = (x[i] & y[i]) | (p & carry);
    value[i] = p ^ carry;
    if i == 3 then aux = next;
    if i < 8 then parity = parity ^ value[i];
    if i == n - 1 then overflow = carry ^ next;
    carry = next
  };

  let flags_ok = if op == RefADCX then {
    CF == carry & (OF @ SF @ ZF @ AF @ PF) == flags[5..1]
  } else if op == RefADOX then {
    OF == carry & (SF @ ZF @ AF @ PF @ CF) == flags[4..0]
  } else {
    CF == carry & OF == overflow & PF == parity & AF == aux &
      SF == value[n - 1] & ((ZF == bitone) == (value[n - 1..0] == zeros()))
  };
  let expected_rax = if store then a else value;
  let expected_mem = if store then value else m;
  flags_ok & GPR[RAX] == expected_rax & GPR[RBX] == b &
    GPR[RDI] == 0x0000000000007000 & mem_window == zero_extend(expected_mem) &
    unsigned(decode_pos) == length
}
