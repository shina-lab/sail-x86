// Packed FP16 conversions in SDM Vol. 2C, pp. 5-30 to 5-84.
// VL names the wider vector. VCVTPS2PH is the only store form.
#pragma once
#include <algorithm>

struct PackedHalf {
  const char *name;
  int map, pp;
  bool w;
  u8 opcode;
  int src, dst;  // bytes per element

  int memory_bytes(int ll) const {
    return (16 << ll) / std::max(src, dst) * (map == 3 ? dst : src);
  }
};

inline constexpr PackedHalf packed_half_ops[] = {
  {"vcvtdq2ph",  5, 0, false, 0x5b, 4, 2},
  {"vcvtpd2ph",  5, 1, true,  0x5a, 8, 2},
  {"vcvtph2dq",  5, 1, false, 0x5b, 2, 4},
  {"vcvtph2pd",  5, 0, false, 0x5a, 2, 8},
  {"vcvtph2ps",  2, 1, false, 0x13, 2, 4},
  {"vcvtph2psx", 6, 1, false, 0x13, 2, 4},
  {"vcvtph2qq",  5, 1, false, 0x7b, 2, 8},
  {"vcvtph2udq", 5, 0, false, 0x79, 2, 4},
  {"vcvtph2uqq", 5, 1, false, 0x79, 2, 8},
  {"vcvtph2uw",  5, 0, false, 0x7d, 2, 2},
  {"vcvtph2w",   5, 1, false, 0x7d, 2, 2},
  {"vcvtps2ph",  3, 1, false, 0x1d, 4, 2},
  {"vcvtps2phx", 5, 1, false, 0x1d, 4, 2},
  {"vcvtqq2ph",  5, 0, true,  0x5b, 8, 2},
};
