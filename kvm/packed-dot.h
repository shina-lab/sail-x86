#pragma once
#include <cstdint>

// SDM Vol. 2C pp. 5-478–493. Map 0F38, W0. The original VNNI
// operations have both VEX and EVEX forms. The extra signedness
// combinations are VEX-only and require CPUID.7.1:EDX[4] or [10].
struct PackedDot {
  const char *name;
  std::uint8_t opcode, pp;
  bool vnni() const { return opcode < 0xD2 && pp == 1; }
  unsigned extension_bit() const { return opcode < 0xD2 ? 4 : 10; }
};

inline constexpr PackedDot packed_dots[] = {
  {"VPDPBUSD", 0x50, 1}, {"VPDPBUSDS", 0x51, 1},
  {"VPDPWSSD", 0x52, 1}, {"VPDPWSSDS", 0x53, 1},
  {"VPDPBSSD", 0x50, 3}, {"VPDPBSSDS", 0x51, 3},
  {"VPDPBSUD", 0x50, 2}, {"VPDPBSUDS", 0x51, 2},
  {"VPDPBUUD", 0x50, 0}, {"VPDPBUUDS", 0x51, 0},
  {"VPDPWSUD", 0xD2, 2}, {"VPDPWSUDS", 0xD3, 2},
  {"VPDPWUSD", 0xD2, 1}, {"VPDPWUSDS", 0xD3, 1},
  {"VPDPWUUD", 0xD2, 0}, {"VPDPWUUDS", 0xD3, 0},
};
