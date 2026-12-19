// SDM Vol. 2B pp. 4-372–397. Shared by the 16-, 32- and 64-bit tests.
#pragma once

struct PackedMultiply {
  const char *name;
  int map;     // 1 = 0F, 2 = 0F 38
  u8 opcode;
  int bytes;   // result element size and EVEX mask granularity
  bool mmx;
};

inline constexpr PackedMultiply packed_multiply_forms[] = {
  {"PMULDQ",   2, 0x28, 8, false}, {"PMULHRSW", 2, 0x0B, 2, true},
  {"PMULHUW",  1, 0xE4, 2, true},  {"PMULHW",   1, 0xE5, 2, true},
  {"PMULLD",   2, 0x40, 4, false}, {"PMULLQ",   2, 0x40, 8, false},
  {"PMULLW",   1, 0xD5, 2, true},  {"PMULUDQ",  1, 0xF4, 8, true},
};
