// EVEX.F3.0F38 mask transfers and narrowing moves, SDM Vol.2C
// pp.5-574–603. Element widths are in bytes.
#pragma once

struct VpmovMask {
  const char *name;
  u8 opcode;
  int bytes;
  bool to_mask() const { return opcode & 1; }
  bool w() const { return bytes == 2 || bytes == 8; }
};

constexpr VpmovMask vpmov_masks[] = {
  {"VPMOVB2M", 0x29, 1}, {"VPMOVW2M", 0x29, 2},
  {"VPMOVD2M", 0x39, 4}, {"VPMOVQ2M", 0x39, 8},
  {"VPMOVM2B", 0x28, 1}, {"VPMOVM2W", 0x28, 2},
  {"VPMOVM2D", 0x38, 4}, {"VPMOVM2Q", 0x38, 8},
};

struct VpmovNarrow {
  const char *name;
  u8 opcode;
  int src, dst;
  int lanes(int ll) const { return (16 << ll) / src; }
};

constexpr VpmovNarrow vpmov_narrow[] = {
  {"VPMOVWB", 0x30, 2, 1}, {"VPMOVSWB", 0x20, 2, 1}, {"VPMOVUSWB", 0x10, 2, 1},
  {"VPMOVDB", 0x31, 4, 1}, {"VPMOVSDB", 0x21, 4, 1}, {"VPMOVUSDB", 0x11, 4, 1},
  {"VPMOVQB", 0x32, 8, 1}, {"VPMOVSQB", 0x22, 8, 1}, {"VPMOVUSQB", 0x12, 8, 1},
  {"VPMOVDW", 0x33, 4, 2}, {"VPMOVSDW", 0x23, 4, 2}, {"VPMOVUSDW", 0x13, 4, 2},
  {"VPMOVQW", 0x34, 8, 2}, {"VPMOVSQW", 0x24, 8, 2}, {"VPMOVUSQW", 0x14, 8, 2},
  {"VPMOVQD", 0x35, 8, 4}, {"VPMOVSQD", 0x25, 8, 4}, {"VPMOVUSQD", 0x15, 8, 4},
};
