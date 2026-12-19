#pragma once
#include <cstdint>

// SDM Vol. 2C pp. 5-7–8, 5-34–38. All use VEX.0F38.W0 with
// encoded vvvv=1111b. Only opcode 72 also accepts a register source.
struct NeConvertForm {
  const char *name;
  std::uint8_t opcode, pp;
};

inline constexpr NeConvertForm ne_convert_forms[] = {
    {"vbcstnebf162ps", 0xB1, 2}, {"vbcstnesh2ps", 0xB1, 1},
    {"vcvtneebf162ps", 0xB0, 2}, {"vcvtneeph2ps", 0xB0, 1},
    {"vcvtneobf162ps", 0xB0, 3}, {"vcvtneoph2ps", 0xB0, 0},
    {"vcvtneps2bf16", 0x72, 2},
};
