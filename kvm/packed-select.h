// SDM Vol. 2B pp. 4-316 to 4-371. The 16-, 32- and 64-bit tests
// supply their own ModR/M and the addressing appropriate to the mode.
#pragma once
#include <format>
#include <string>
#include <vector>

struct PackedSelect {
  const char *name;
  u8 opcode;
  int src, dst; // element widths in bytes, dst = 0 for PMOVMSKB

  bool compare() const { return src == dst; }
  bool mask() const { return !dst; }
  bool map38() const { return opcode < 0x40; }
};

template<class Emit>
void packed_select_forms(bool mode64, bool sse41, bool avx, bool avx2,
                         bool avx512, bool vl, bool bw, Emit emit) {
  constexpr PackedSelect ops[] = {
    {"PMAXSB", 0x3c, 1, 1}, {"PMAXSW", 0xee, 2, 2},
    {"PMAXSD", 0x3d, 4, 4}, {"PMAXSQ", 0x3d, 8, 8},
    {"PMAXUB", 0xde, 1, 1}, {"PMAXUW", 0x3e, 2, 2},
    {"PMAXUD", 0x3f, 4, 4}, {"PMAXUQ", 0x3f, 8, 8},
    {"PMINSB", 0x38, 1, 1}, {"PMINSW", 0xea, 2, 2},
    {"PMINSD", 0x39, 4, 4}, {"PMINSQ", 0x39, 8, 8},
    {"PMINUB", 0xda, 1, 1}, {"PMINUW", 0x3a, 2, 2},
    {"PMINUD", 0x3b, 4, 4}, {"PMINUQ", 0x3b, 8, 8},
    {"PMOVMSKB", 0xd7, 1, 0},
    {"PMOVSXBW", 0x20, 1, 2}, {"PMOVSXBD", 0x21, 1, 4},
    {"PMOVSXBQ", 0x22, 1, 8}, {"PMOVSXWD", 0x23, 2, 4},
    {"PMOVSXWQ", 0x24, 2, 8}, {"PMOVSXDQ", 0x25, 4, 8},
    {"PMOVZXBW", 0x30, 1, 2}, {"PMOVZXBD", 0x31, 1, 4},
    {"PMOVZXBQ", 0x32, 1, 8}, {"PMOVZXWD", 0x33, 2, 4},
    {"PMOVZXWQ", 0x34, 2, 8}, {"PMOVZXDQ", 0x35, 4, 8},
  };
  for (auto op : ops) {
    auto form = [&](std::string tag, std::vector<u8> prefix, int bytes, bool rex = false) {
      prefix.push_back(op.opcode);
      emit(op, std::format("{} {}{}", tag, op.name, rex ? " r64" : ""), prefix, bytes);
    };
    u8 map = op.map38() ? 2 : 1;
    // Compare vector 1 with r/m. Unary operations reserve vvvv.
    u8 p = op.compare() ? 0x71 : 0x79;
    if (op.src != 8) {
      for (bool rex : {false, true}) {
        if (rex && (!op.mask() || !mode64)) continue;
        if (!op.map38() || sse41) {
          std::vector<u8> code = {0x0f};
          if (rex) code.insert(code.begin(), 0x48);
          if (!op.map38()) form("MMX", code, 8, rex);
          code.insert(code.begin(), 0x66);
          if (op.map38()) code.push_back(0x38);
          form("legacy", code, 16, rex);
        }
        for (int ll = 0; ll < 2; ll++)
          if (ll ? avx2 : avx)
            form(std::format("VEX.{}", 128 << ll),
                 {0xc4, u8(0xe0 | map), u8(p | ll << 2 | rex << 7)}, 16 << ll, rex);
      }
    }
    if (op.mask() || !avx512 || (op.dst < 4 && !bw)) continue;
    for (int ll = 0; ll < 3; ll++) {
      if (ll < 2 && !vl) continue;
      form(std::format("EVEX.{}", 128 << ll),
           {0x62, u8(0xf0 | map), u8(p | 4 | (op.src == 8 ? 0x80 : 0)), u8(8 | ll << 5)},
           16 << ll);
    }
  }
}
