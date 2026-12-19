// The same instructions run with 16-bit DI and 32/64-bit (E)DI addresses.
#pragma once
#include <vector>

struct EvexBitOp {
  const char *name;
  int bits;
  u8 map, opcode;
  bool w;
  int digit = -1;

  bool popcnt() const { return opcode == 0x54 || opcode == 0x55; }
  bool multishift() const { return opcode == 0x83; }
  bool double_shift() const { return digit < 0 && opcode >= 0x70 && opcode <= 0x73; }
  bool vvvv_source() const { return digit < 0 && !popcnt(); }
  bool immediate() const { return map == 3 || digit >= 0; }
  bool variable() const { return !immediate() && !popcnt() && !multishift(); }
  int broadcast_bytes() const { return multishift() ? 8 : bits >= 32 ? bits / 8 : 0; }

  // r/m selects register 2, [di] or [rdi]. Immediate rotates put the
  // destination in EVEX.vvvv. VPOPCNT reserves it. The remaining
  // forms take register 1 there, including the destructive shifts.
  std::vector<u8> encode(int ll, u8 count, int rm = 0xc2, int dst = 0) const {
    int v = digit >= 0 ? dst : popcnt() ? 0 : 1;
    int reg = digit >= 0 ? digit : dst;
    std::vector<u8> code{0x62, u8(0xf0 | map), u8((w << 7) | (0x7d ^ (v << 3))),
                         u8(8 | (ll << 5)), opcode, u8((reg << 3) | rm)};
    if (immediate()) code.push_back(count);
    return code;
  }
};

inline constexpr EvexBitOp evex_bitops[] = {
    {"VPMULTISHIFTQB", 8, 2, 0x83, true},
    {"VPOPCNTB", 8, 2, 0x54, false}, {"VPOPCNTW", 16, 2, 0x54, true},
    {"VPOPCNTD", 32, 2, 0x55, false}, {"VPOPCNTQ", 64, 2, 0x55, true},
    {"VPROLD", 32, 1, 0x72, false, 1}, {"VPROLQ", 64, 1, 0x72, true, 1},
    {"VPROLVD", 32, 2, 0x15, false}, {"VPROLVQ", 64, 2, 0x15, true},
    {"VPRORD", 32, 1, 0x72, false, 0}, {"VPRORQ", 64, 1, 0x72, true, 0},
    {"VPRORVD", 32, 2, 0x14, false}, {"VPRORVQ", 64, 2, 0x14, true},
    {"VPSHLDW", 16, 3, 0x70, true}, {"VPSHLDVW", 16, 2, 0x70, true},
    {"VPSHLDD", 32, 3, 0x71, false}, {"VPSHLDVD", 32, 2, 0x71, false},
    {"VPSHLDQ", 64, 3, 0x71, true}, {"VPSHLDVQ", 64, 2, 0x71, true},
    {"VPSHRDW", 16, 3, 0x72, true}, {"VPSHRDVW", 16, 2, 0x72, true},
    {"VPSHRDD", 32, 3, 0x73, false}, {"VPSHRDVD", 32, 2, 0x73, false},
    {"VPSHRDQ", 64, 3, 0x73, true}, {"VPSHRDVQ", 64, 2, 0x73, true},
};
