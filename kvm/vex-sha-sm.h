#pragma once
#include <cstdint>
#include <vector>

// SDM Vol. 1 Table 21-22 and Vol. 2C pp. 5-744–749, 5-755–764.
// The model does not enumerate CPUID.7.1:EAX[2:0]. Use these forms
// for #UD checks when the corresponding feature is absent.
struct VexShaSmForm {
  const char *name;
  unsigned feature_bit;
  std::uint8_t pp, opcode;
  bool wide;

  // ModR/M.reg = 0, r/m = register 2 or the caller's memory form.
  // VSHA512MSG1/2 reserve vvvv. The other forms read register 1.
  std::vector<std::uint8_t> encode(std::uint8_t modrm) const {
    bool imm = opcode == 0xde;
    bool reserved = opcode == 0xcc || opcode == 0xcd;
    auto p = std::uint8_t((reserved ? 0x78 : 0x70) | (wide ? 4 : 0) | pp);
    std::vector<std::uint8_t> bytes{0xc4, std::uint8_t(imm ? 0xe3 : 0xe2), p, opcode, modrm};
    if (imm) bytes.push_back(0x12);
    return bytes;
  }
};

inline constexpr VexShaSmForm vex_sha_sm_forms[] = {
    {"VSHA512MSG1",  0, 3, 0xcc, true},  {"VSHA512MSG2", 0, 3, 0xcd, true},
    {"VSHA512RNDS2", 0, 3, 0xcb, true},
    {"VSM3MSG1",     1, 0, 0xda, false}, {"VSM3MSG2",    1, 1, 0xda, false},
    {"VSM3RNDS2",    1, 1, 0xde, false},
    {"VSM4KEY4",     2, 2, 0xda, false}, {"VSM4KEY4",    2, 2, 0xda, true},
    {"VSM4RNDS4",    2, 3, 0xda, false}, {"VSM4RNDS4",   2, 3, 0xda, true},
};
