// SDM Vol. 2B pp. 4-165–170, 4-177–215, 4-479–497, 4-502–521,
// 4-530–532 and 4-744–759.
// Keep the 16-bit and 32/64-bit tests on the same opcodes. Sizes in bytes.
#pragma once
#include <format>
#include <string>
#include <vector>

struct PackedArithmetic {
  const char *name;
  u8 opcode;
  int element; // source width, twice the result width for packs

  bool logical() const { return opcode == 0x56; }
  bool fp_unpack() const { return opcode == 0x14 || opcode == 0x15; }
  bool unpack() const {
    return fp_unpack() || (opcode >= 0x60 && opcode <= 0x62) || (opcode >= 0x68 && opcode <= 0x6a) ||
           opcode == 0x6c || opcode == 0x6d;
  }
  bool pxor() const { return opcode == 0xef; }
  bool absolute() const { return opcode >= 0x1c && opcode <= 0x1f; }
  bool pack() const {
    return opcode == 0x63 || opcode == 0x67 || opcode == 0x6b || opcode == 0x2b;
  }
};

template<class Emit>
void packed_arithmetic_forms(bool ssse3, bool sse41, bool avx, bool avx2,
                             bool avx512, bool vl, bool bw, bool dq, Emit emit) {
  constexpr PackedArithmetic ops[] = {
    {"ORPD", 0x56, 8}, {"ORPS", 0x56, 4},
    {"PABSB", 0x1c, 1}, {"PABSW", 0x1d, 2}, {"PABSD", 0x1e, 4}, {"PABSQ", 0x1f, 8},
    {"PACKSSWB", 0x63, 2}, {"PACKSSDW", 0x6b, 4},
    {"PACKUSDW", 0x2b, 4}, {"PACKUSWB", 0x67, 2},
    {"PADDB", 0xfc, 1}, {"PADDW", 0xfd, 2}, {"PADDD", 0xfe, 4}, {"PADDQ", 0xd4, 8},
    {"PADDSB", 0xec, 1}, {"PADDSW", 0xed, 2}, {"PADDUSB", 0xdc, 1}, {"PADDUSW", 0xdd, 2},
    {"PSUBB", 0xf8, 1}, {"PSUBW", 0xf9, 2}, {"PSUBD", 0xfa, 4}, {"PSUBQ", 0xfb, 8},
    {"PSUBSB", 0xe8, 1}, {"PSUBSW", 0xe9, 2}, {"PSUBUSB", 0xd8, 1}, {"PSUBUSW", 0xd9, 2},
    {"PUNPCKHBW", 0x68, 1}, {"PUNPCKHWD", 0x69, 2},
    {"PUNPCKHDQ", 0x6a, 4}, {"PUNPCKHQDQ", 0x6d, 8},
    {"PUNPCKLBW", 0x60, 1}, {"PUNPCKLWD", 0x61, 2},
    {"PUNPCKLDQ", 0x62, 4}, {"PUNPCKLQDQ", 0x6c, 8},
    {"PXOR", 0xef, 4}, {"PXOR", 0xef, 8},
    {"UNPCKHPD", 0x15, 8}, {"UNPCKHPS", 0x15, 4},
    {"UNPCKLPD", 0x14, 8}, {"UNPCKLPS", 0x14, 4},
  };
  for (auto op : ops) {
    bool usd = op.opcode == 0x2b;
    u8 map = op.absolute() || usd ? 2 : 1;
    bool fp = op.logical() || op.fp_unpack();
    u8 pp = fp && op.element == 4 ? 0 : 1;
    auto form = [&](std::string tag, std::vector<u8> code, int bytes) {
      code.push_back(op.opcode);
      tag += " ";
      tag += op.name;
      if (op.pxor() && code[0] == 0x62) tag += op.element == 4 ? "D" : "Q";
      emit(op, tag, code, bytes);
    };
    // Vector register 1 supplies the first input except for unary PABS.
    u8 p = (op.absolute() ? 0x78 : 0x70) | pp;
    if (op.opcode != 0x1f && !(op.pxor() && op.element == 8)) {
      if ((!op.absolute() || ssse3) && (!usd || sse41)) {
        std::vector<u8> legacy{0x0f};
        if (map == 2) legacy.push_back(0x38);
        if (!fp && !usd && !(op.unpack() && op.element == 8)) form("MMX", legacy, 8);
        if (pp) legacy.insert(legacy.begin(), 0x66);
        form("XMM", legacy, 16);
      }
      if (avx) {
        form("VEX.128", {0xc4, u8(0xe0 | map), p}, 16);
        if (fp || avx2)
          form("VEX.256", {0xc4, u8(0xe0 | map), u8(p | 0x84)}, 32); // WIG
      }
    }
    if (!avx512 || (op.logical() && !dq) || ((op.element < 4 || op.pack()) && !bw))
      continue;
    for (int ll = vl ? 0 : 2; ll <= 2; ++ll) {
      bool w = op.element == 8 || (op.element < 4 && ll == 1); // WIG for B/W
      form(std::format("EVEX.{}", 128 << ll),
           {0x62, u8(0xf0 | map), u8(p | 4 | (w << 7)), u8(8 | (ll << 5))}, 16 << ll);
    }
  }
}
