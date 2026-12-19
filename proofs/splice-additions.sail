// Supply one instruction and one aligned memory operand to decode_execute.
// Like verify/splice_ours.sail, bypass paging and require accesses inside
// the data window. Check the exact address before using a constant offset.
// Isla can represent a fixed ModR/M address as a symbolic expression,
// which it cannot then use as a slice index.
function fetch(n) = {
  let offset = unsigned(decode_pos);
  assert(offset + n <= 15, "instruction exceeds 15 bytes");
  let bytes = insn_buf[(8 * (offset + n) - 1)..(8 * offset)];
  decode_pos = decode_pos + n;
  bytes
}

function translate_addr(linear, access) = linear

function phys_read(n, addr) = {
  assert(addr == 0x0000000000007000 & n <= 64, "unexpected load");
  mem_window[n - 1 .. 0]
}

function phys_write(n, addr, data) = {
  assert(addr == 0x0000000000007000 & n <= 64, "unexpected store");
  mem_window[n - 1 .. 0] = data
}
