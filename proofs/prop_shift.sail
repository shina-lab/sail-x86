// Intel SDM Vol. 2B, revision 093, pp. 4-605–606, 4-640–641, 4-643–644.
// Shift one bit at a time. The source supplies bits for SHLD/SHRD.
// Keep count masking, sign extension, carry and parity independent of the
// model's shifts of the concatenated operands and flag helpers.
val check_shift_result : forall 'n, 'n in {8, 16, 32, 64}.
  (int('n), bool, bool, bool, qword, qword, byte, bits(6)) -> bool
function check_shift_result(n, left, arithmetic, paired, x, y, raw, flags) = {
  let count = if n == 64 then unsigned(raw[5..0]) else unsigned(raw[4..0]);
  var value = x[n - 1..0];
  var supply = y[n - 1..0];
  var cf = flags[0];
  var i : int = 0;
  while i < count do {
    if left then {
      cf = value[n - 1];
      let incoming = if paired then supply[n - 1] else bitzero;
      value = value[n - 2..0] @ incoming;
      supply = supply[n - 2..0] @ bitzero
    } else {
      cf = value[0];
      let incoming = if paired then supply[0] else if arithmetic then value[n - 1] else bitzero;
      value = incoming @ value[n - 1..1];
      supply = bitzero @ supply[n - 1..1]
    };
    i = i + 1
  };

  var expected : qword = if n == 32 then zeros() else x;
  expected[n - 1..0] = value;
  if paired & count > n then {
    // Only possible for a word. AX and the arithmetic flags are
    // undefined, but the high 48 bits must still be preserved.
    GPR[RAX][63..16] == x[63..16]
  } else if count == 0 then {
    GPR[RAX] == expected & (OF @ SF @ ZF @ AF @ PF @ CF) == flags
  } else {
    let parity = bitone ^ value[0] ^ value[1] ^ value[2] ^ value[3]
                        ^ value[4] ^ value[5] ^ value[6] ^ value[7];
    let sign_change = x[n - 1] ^ value[n - 1];
    let check_cf = paired | arithmetic | count < n;
    GPR[RAX] == expected & (~(check_cf) | CF == cf)
      & (count != 1 | OF == sign_change) & SF == value[n - 1]
      & ((ZF == bitone) == (value == zeros())) & PF == parity
  }
}

val init_shift : (qword, bits(6)) -> unit
function init_shift(x, flags) = {
  cur_mode = LongMode;
  GPR[RAX] = x;
  CF = flags[0]; PF = flags[1]; AF = flags[2];
  ZF = flags[3]; SF = flags[4]; OF = flags[5]
}

val check_group2_shift : forall 'n, 'n in {8, 16, 32, 64}.
  (range(4, 7), int('n), bool, bool, qword, byte, bits(6)) -> bool
function check_group2_shift(digit, n, left, arithmetic, x, raw, flags) = {
  init_shift(x, flags);
  let dest = RM_reg(struct {gpr_idx = RAX, has_rex = n == 64});
  exec_shift_rm(digit, dest, raw, n);
  check_shift_result(n, left, arithmetic, false, x, zeros(), raw, flags)
}

// Exercise the model's double shifts with the read and write operations
// used by the 0F A4/A5 and 0F AC/AD dispatch arms after decoding.
val check_double_shift : forall 'n, 'n in {16, 32, 64}.
  (int('n), bool, qword, qword, byte, bits(6)) -> bool
function check_double_shift(n, left, x, y, raw, flags) = {
  init_shift(x, flags);
  GPR[RBX] = y;
  let dest = RM_reg(struct {gpr_idx = RAX, has_rex = n == 64});
  if left then
    v(n, dest) = exec_shld(n, read_rmw(n, dest), v(n, RBX), raw)
  else
    v(n, dest) = exec_shrd(n, read_rmw(n, dest), v(n, RBX), raw);
  GPR[RBX] == y & check_shift_result(n, left, false, true, x, y, raw, flags)
}
