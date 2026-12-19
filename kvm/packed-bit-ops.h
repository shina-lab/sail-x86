// Per-element shifts, bit shuffle, ternary logic and mask tests.
// SDM Vol. 2C pp. 5-634–660.
#pragma once
#include <format>
#include <string>
#include <vector>

struct PackedBitForm {
  std::string name;
  int bytes, elem;
  u8 opcode;
  std::vector<u8> prefix;

  bool evex() const { return prefix.front() == 0x62; }
  bool shuffle() const { return opcode == 0x8f; }
  bool ternary() const { return opcode == 0x25; }
  bool mask_dest() const { return shuffle() || opcode == 0x26 || opcode == 0x27; }
  bool broadcast() const { return evex() && elem >= 4; }

  // Source 1 occupies register 1. Register 2 is replaced by [DI] in
  // 16-bit code and [EDI] or [RDI] in 32- or 64-bit code.
  std::vector<u8> encode(int mem_rm = -1, int dst = 0, u8 imm = 0xca) const {
    auto code = prefix;
    code.push_back(opcode);
    code.push_back((dst << 3) | (mem_rm < 0 ? 0xc2 : mem_rm));
    if (ternary()) code.push_back(imm);
    return code;
  }
};

template<class Emit>
void packed_bit_forms(bool avx2, bool avx512, bool vl, bool bw, bool bitalg, Emit emit) {
  struct Op { const char *name; int elem; u8 opcode; bool w, vex = false; int pp = 1; };
  constexpr Op ops[] = {
    {"VPSHUFBITQMB", 1, 0x8f, false},
    {"VPSLLVW", 2, 0x12, true}, {"VPSLLVD", 4, 0x47, false, true},
    {"VPSLLVQ", 8, 0x47, true, true},
    {"VPSRAVW", 2, 0x11, true}, {"VPSRAVD", 4, 0x46, false, true},
    {"VPSRAVQ", 8, 0x46, true},
    {"VPSRLVW", 2, 0x10, true}, {"VPSRLVD", 4, 0x45, false, true},
    {"VPSRLVQ", 8, 0x45, true, true},
    {"VPTERNLOGD", 4, 0x25, false}, {"VPTERNLOGQ", 8, 0x25, true},
    {"VPTESTMB", 1, 0x26, false}, {"VPTESTMW", 2, 0x26, true},
    {"VPTESTMD", 4, 0x27, false}, {"VPTESTMQ", 8, 0x27, true},
    {"VPTESTNMB", 1, 0x26, false, false, 2}, {"VPTESTNMW", 2, 0x26, true, false, 2},
    {"VPTESTNMD", 4, 0x27, false, false, 2}, {"VPTESTNMQ", 8, 0x27, true, false, 2},
  };
  for (auto op : ops) {
    const int p = (op.w << 7) | 0x70 | op.pp;
    if (avx2 && op.vex) for (int ll : {0, 1})
      emit(PackedBitForm{std::format("{} VEX.{}", op.name, 128 << ll), 16 << ll, op.elem,
                         op.opcode, {0xc4, 0xe2, u8(p | (ll << 2))}});
    if (!avx512 || (op.opcode == 0x8f ? !bitalg : op.elem <= 2 && !bw)) continue;
    for (int ll = vl ? 0 : 2; ll <= 2; ++ll)
      emit(PackedBitForm{std::format("{} EVEX.{}", op.name, 128 << ll), 16 << ll, op.elem,
                         op.opcode, {0x62, u8(op.opcode == 0x25 ? 0xf3 : 0xf2),
                                     u8(p | 4), u8(8 | (ll << 5))}});
  }
}
