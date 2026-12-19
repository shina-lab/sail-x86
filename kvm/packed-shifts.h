// Uniform-count packed shifts, SDM Vol. 2B pp. 4-441 to 4-478.
// The immediate and register-count encodings use vvvv differently.
#pragma once
#include <format>
#include <string>
#include <vector>

struct PackedShiftForm {
  std::string name;
  int bits;
  u8 opcode;
  u8 digit;
  std::vector<u8> prefix;
  int ll;

  bool immediate() const { return digit != 0; }
  bool mmx() const { return prefix[0] == 0x0f; }
  bool evex() const { return prefix[0] == 0x62; }
  bool legacy() const { return mmx() || prefix[0] == 0x66; }
  bool memory() const { return !immediate() || evex(); }
  bool broadcast() const { return evex() && immediate() && (bits == 32 || bits == 64); }

  // Register 1 supplies the data. Register 2 supplies the scalar count.
  // A memory operand replaces the corresponding r/m field.
  std::vector<u8> encode(u8 count, int mem_rm = -1, bool alias = false) const {
    auto code = prefix;
    int reg = immediate() ? digit : legacy() ? 1 : alias ? 2 : 0;
    if (alias && immediate() && !legacy()) code[2] &= ~8; // vvvv = 1
    code.push_back(opcode);
    int rm = mem_rm >= 0 ? mem_rm : immediate() ? 0xc1 : 0xc2;
    code.push_back((reg << 3) | rm);
    if (immediate()) code.push_back(count);
    return code;
  }
};

template<class Emit>
void packed_shift_forms(bool avx, bool avx2, bool avx512, bool vl, bool bw, Emit emit) {
  struct Op { const char *name; int bits; u8 reg, imm, digit; };
  constexpr Op ops[] = {
    {"PSLLDQ", 128, 0,    0x73, 7},
    {"PSLLW",   16, 0xf1, 0x71, 6},
    {"PSLLD",   32, 0xf2, 0x72, 6},
    {"PSLLQ",   64, 0xf3, 0x73, 6},
    {"PSRAW",   16, 0xe1, 0x71, 4},
    {"PSRAD",   32, 0xe2, 0x72, 4},
    {"PSRAQ",   64, 0xe2, 0x72, 4},
    {"PSRLDQ", 128, 0,    0x73, 3},
    {"PSRLW",   16, 0xd1, 0x71, 2},
    {"PSRLD",   32, 0xd2, 0x72, 2},
    {"PSRLQ",   64, 0xd3, 0x73, 2},
  };
  for (auto op : ops) for (bool imm : {false, true}) {
    auto opcode = imm ? op.imm : op.reg;
    if (!opcode) continue;
    auto form = [&](std::string tag, std::vector<u8> prefix, int ll = 0) {
      auto name = std::format("{} {} {}", tag, op.name, imm ? "imm8" : "count");
      emit(PackedShiftForm{name, op.bits, opcode, u8(imm ? op.digit : 0), prefix, ll});
    };
    u8 p = imm ? 0x79 : 0x71;
    if (!(op.bits == 64 && op.digit == 4)) { // VPSRAQ is EVEX only
      if (op.bits != 128) form("MMX", {0x0f});
      form("SSE2", {0x66, 0x0f});
      if (avx) form("VEX.128", {0xc4, 0xe1, p});
      if (avx2) form("VEX.256", {0xc4, 0xe1, u8(p | 4)}, 1);
    }
    if (!avx512 || ((op.bits == 16 || op.bits == 128) && !bw)) continue;
    for (int ll = vl ? 0 : 2; ll <= 2; ++ll)
      form(std::format("EVEX.{}", 128 << ll),
           {0x62, 0xf1, u8(p | 4 | (op.bits == 64 ? 0x80 : 0)), u8(8 | (ll << 5))}, ll);
  }
}
