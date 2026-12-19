// SDM Vol. 2B pp. 4-411–413 and 4-418–440. Share the encodings
// between the 16-bit and compatibility/64-bit KVM runners.
#pragma once
#include <format>
#include <string>
#include <vector>

struct ShuffleForm {
  std::string name;
  std::vector<u8> prefix;
  int bytes;
  int broadcast;  // bytes per element, or zero for full memory only
  bool imm() const { return prefix.back() == 0x70; }
  bool mmx() const { return bytes == 8; }
  bool evex() const { return prefix[0] == 0x62; }
  bool legacy() const { return !evex() && prefix[0] != 0xc4; }

  // Destination 0, register operand 2 or memory. Use XMM registers
  // to initialize the MMX inputs and make the MMX output visible.
  std::vector<u8> encode(u8 rm, u8 order = 0x1b) const {
    std::vector<u8> code;
    if (mmx()) {
      if (!imm()) code = {0xf2, 0x0f, 0xd6, 0xc0};  // movdq2q mm0,xmm0
      if (rm == 0xc2) code.insert(code.end(), {0xf2, 0x0f, 0xd6, 0xd2});
    }
    code.insert(code.end(), prefix.begin(), prefix.end());
    code.push_back(rm);
    if (imm()) code.push_back(order);
    if (mmx()) code.insert(code.end(), {0xf3, 0x0f, 0xd6, 0xd8});  // movq2dq xmm3,mm0
    return code;
  }
};

template<class Emit>
void shuffle_forms(bool ssse3, bool avx, bool avx2, bool avx512, bool vl, bool bw, Emit emit) {
  struct Op { const char *name; u8 pp, op; };
  constexpr Op ops[] = {
    {"POR", 1, 0xeb}, {"PSADBW", 1, 0xf6}, {"PSHUFB", 1, 0},
    {"PSHUFW", 0, 0x70}, {"PSHUFD", 1, 0x70}, {"PSHUFHW", 2, 0x70},
    {"PSHUFLW", 3, 0x70}, {"PSIGNB", 1, 8}, {"PSIGNW", 1, 9}, {"PSIGND", 1, 10},
  };
  for (auto [name, pp, op] : ops) {
    bool map38 = op <= 10;
    if (!map38 || ssse3) {
      std::vector<u8> code = {0x0f};
      if (map38) code.push_back(0x38);
      code.push_back(op);
      if (op != 0x70 || !pp)
        emit(ShuffleForm{std::format("MMX {}", name), code, 8, 0});
      if (pp) {
        constexpr u8 prefix[] = {0, 0x66, 0xf3, 0xf2};
        code.insert(code.begin(), prefix[pp]);
        emit(ShuffleForm{std::format("XMM {}", name), code, 16, 0});
      }
    }
    if (!pp || !avx) continue;
    u8 map = map38 ? 2 : 1;
    // The immediate shuffles reserve vvvv. Binary forms use register 1.
    u8 p = (op == 0x70 ? 0x78 : 0x70) | pp;
    for (int ll = 0; ll <= int(avx2); ll++)
      emit(ShuffleForm{std::format("VEX.{} V{}", 128 << ll, name),
                       {0xc4, u8(0xe0 | map), u8(p | ll << 2), op}, 16 << ll, 0});
    if (!avx512 || (map38 && op != 0)) continue;
    bool dword = op == 0x70 && pp == 1;
    if (op != 0xeb && !dword && !bw) continue;
    for (int ll = vl ? 0 : 2; ll <= 2; ll++)
    for (bool w : {false, true}) {
      if (w && op != 0xeb) continue;
      const char *suffix = op != 0xeb ? "" : w ? "Q" : "D";
      int broadcast = op == 0xeb ? (w ? 8 : 4) : dword ? 4 : 0;
      emit(ShuffleForm{std::format("EVEX.{} V{}{}", 128 << ll, name, suffix),
                       {0x62, u8(0xf0 | map), u8(p | 4 | w << 7), u8(8 | ll << 5), op},
                       16 << ll, broadcast});
    }
  }
}
