#pragma once

// SDM Vol. 2C pp. 5-87–100, 5-125–130 and 5-144–149. A zero width
// denotes a GPR, whose width depends on the current mode and EVEX.W.
struct ScalarConversion {
  const char *name;
  int map, pp;
  unsigned char opcode;
  int src, dst; // bytes
  bool gpr() const { return !src || !dst; }
  bool w(bool w1) const { return gpr() ? w1 : src == 8; }
};
inline constexpr ScalarConversion scalar_conversions[] = {
  {"vcvtsd2sh",   5, 3, 0x5a, 8, 2},
  {"vcvtsd2usi",  1, 3, 0x79, 8, 0},
  {"vcvtsh2sd",   5, 2, 0x5a, 2, 8},
  {"vcvtsh2si",   5, 2, 0x2d, 2, 0},
  {"vcvtsh2ss",   6, 0, 0x13, 2, 4},
  {"vcvtsh2usi",  5, 2, 0x79, 2, 0},
  {"vcvtsi2sh",   5, 2, 0x2a, 0, 2},
  {"vcvtss2sh",   5, 0, 0x1d, 4, 2},
  {"vcvtss2usi",  1, 2, 0x79, 4, 0},
  {"vcvttsd2usi", 1, 3, 0x78, 8, 0},
  {"vcvttsh2si",  5, 2, 0x2c, 2, 0},
  {"vcvttsh2usi", 5, 2, 0x78, 2, 0},
  {"vcvttss2usi", 1, 2, 0x78, 4, 0},
  {"vcvtusi2sd",  1, 3, 0x7b, 0, 8},
  {"vcvtusi2sh",  5, 2, 0x7b, 0, 2},
  {"vcvtusi2ss",  1, 2, 0x7b, 0, 4},
};
