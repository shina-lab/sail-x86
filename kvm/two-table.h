// EVEX.66.0F38 forms in SDM Vol. 2C, pp. 5-503, 5-505, 5-533,
// 5-535, 5-541, 5-544 and 5-546.
#pragma once

struct PermuteExpand {
  const char *name;
  u8 opcode;
  int elem; // bytes
  bool w() const { return elem == 2 || elem == 8; }
  bool expand() const { return opcode == 0x62 || opcode == 0x89; }
  bool broadcast() const { return !expand() && elem >= 4; }
};

inline constexpr PermuteExpand permute_expand_ops[] = {
  {"vpermi2b", 0x75, 1}, {"vpermi2w", 0x75, 2},
  {"vpermi2d", 0x76, 4}, {"vpermi2q", 0x76, 8},
  {"vpermi2ps", 0x77, 4}, {"vpermi2pd", 0x77, 8},
  {"vpermt2b", 0x7d, 1}, {"vpermt2w", 0x7d, 2},
  {"vpermt2d", 0x7e, 4}, {"vpermt2q", 0x7e, 8},
  {"vpermt2ps", 0x7f, 4}, {"vpermt2pd", 0x7f, 8},
  {"vpexpandb", 0x62, 1}, {"vpexpandw", 0x62, 2},
  {"vpexpandd", 0x89, 4}, {"vpexpandq", 0x89, 8},
};
