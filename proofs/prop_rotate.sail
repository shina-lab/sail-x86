// SDM Vol. 2B, revision 093, pp. 4-535 to 4-537. See check-rotates.py.
// Iterate one bit at a time, including complete turns. This avoids sharing
// the model's count reduction, wide rotation, or flag selection helpers.
// For ROR/RCR the outgoing bit comes from the current value, and the
// incoming bit goes at position n-1 (the pseudocode says SRC and 2^SIZE).
val rotate_reference : forall 'n, 'n in {8, 16, 32, 64}.
  (bool, bool, bits('n), byte, bit, bit) -> (bits('n), bit, bit, bool)
function rotate_reference(left, through_cf, x, raw, carry, overflow) = {
  let count = if 'n == 64 then unsigned(raw[5..0]) else unsigned(raw[4..0]);
  var value = x;
  var cf = carry;
  var i : int = 0;
  while i < count do {
    let outgoing = if left then value['n - 1] else value[0];
    let incoming = if through_cf then cf else outgoing;
    value = if left then value['n - 2..0] @ incoming
            else incoming @ value['n - 1..1];
    cf = outgoing;
    i = i + 1
  };
  // Follow Flags Affected at masked count zero. For a one-bit RCR
  // compare the top two result bits, independently of the model's
  // expression using the original high bit and carry.
  let oflag = if count == 0 then overflow
              else if left then value['n - 1] ^ cf
              else value['n - 1] ^ value['n - 2];
  (value, cf, oflag, count <= 1)
}

// Check the real Group 2 register path, including 32-bit zero extension.
// Each entry point fixes the ModRM digit and width. All 64 bits of RAX,
// all eight count bits and all six arithmetic flags are symbolic.
val check_rotate : forall 'n, 'n in {8, 16, 32, 64}.
  (range(0, 3), int('n), bool, bool, qword, byte, bits(6)) -> bool
function check_rotate(digit, n, left, through_cf, x, raw, flags) = {
  cur_mode = LongMode;
  GPR[RAX] = x;
  CF = flags[0]; PF = flags[1]; AF = flags[2];
  ZF = flags[3]; SF = flags[4]; OF = flags[5];
  let dest = RM_reg(struct {gpr_idx = RAX, has_rex = n == 64});
  exec_shift_rm(digit, dest, raw, n);

  let (value, cf, oflag, check_of) =
    rotate_reference(left, through_cf, x['n - 1..0], raw, flags[0], flags[5]);
  var expected : qword = if n == 32 then zeros() else x;
  expected['n - 1..0] = value;
  GPR[RAX] == expected & CF == cf & (~(check_of) | OF == oflag)
    & (SF @ ZF @ AF @ PF) == flags[4..1]
}
