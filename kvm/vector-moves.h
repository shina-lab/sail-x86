// Shared opcode table for the 16-, 32- and 64-bit KVM differential tests.
// SDM Vol. 2B pp. 4-37, 41, 47, 54, 59, 64, 99, 122, 126.
#pragma once
#include <format>
#include <string>
#include <vector>

struct VectorMove {
  const char *name;
  u8 pp;
  u8 load;
  u8 store;
  // Packed element width in bytes. Zero for scalar GPR and XMM MOVD/Q.
  int element;

  bool aligned() const { return load == 0x28 || (load == 0x6f && pp == 1); }
  bool ddup() const { return load == 0x12; }
  bool gpr() const { return load == 0x6e; }
};

template<class Emit>
void vector_move_forms(bool avx, bool avx512, bool vl, bool bw, bool sse3, Emit emit) {
  constexpr VectorMove moves[] = {
    {"MOVAPD", 1, 0x28, 0x29, 8},
    {"MOVAPS", 0, 0x28, 0x29, 4},
    {"MOVUPD", 1, 0x10, 0x11, 8},
    {"MOVUPS", 0, 0x10, 0x11, 4},
    {"MOVDQA", 1, 0x6f, 0x7f, 4},
    {"MOVDQA", 1, 0x6f, 0x7f, 8},
    {"MOVDQU", 2, 0x6f, 0x7f, 4},
    {"MOVDQU", 2, 0x6f, 0x7f, 8},
    {"MOVDQU", 3, 0x6f, 0x7f, 1},
    {"MOVDQU", 3, 0x6f, 0x7f, 2},
    {"MOVDDUP", 3, 0x12, 0, 8},
    {"MOVD", 1, 0x6e, 0x7e, 0},
    {"MOVQ", 2, 0x7e, 0xd6, 0},
  };
  for (auto m : moves) {
    for (bool store : {false, true}) {
      u8 op = store ? m.store : m.load;
      if (!op) continue;
      u8 pp = (op == 0xd6 ? 1 : m.pp);
      auto form = [&](std::string tag, std::vector<u8> prefix, int ll, bool w) {
        bool evex = prefix[0] == 0x62;
        std::string name = m.gpr() && w ? "MOVQ GPR" : m.name;
        if (evex && m.load == 0x6f) name += std::to_string(m.element * 8);
        prefix.push_back(op);
        auto label = std::format("{} {} {:02x}", tag, name, op);
        emit(m, label, prefix, store, ll, w);
      };
      for (bool q : {false, true}) {
        if (q && !m.gpr()) continue;
        if (m.load != 0x6f || m.element == 4) {
          if (sse3 || !m.ddup()) {
            constexpr u8 mandatory[] = {0, 0x66, 0xf3, 0xf2};
            std::vector<u8> code;
            if (pp) code.push_back(mandatory[pp]);
            if (q) code.push_back(0x48);
            code.push_back(0x0f);
            form("legacy", code, 0, q);
          }
          if (avx)
            for (int ll = 0; ll <= (m.element ? 1 : 0); ++ll)
              form(std::format("VEX.{}", 128 << ll),
                   {0xc4, 0xe1, u8(0x78 | pp | (ll << 2) | (q << 7))}, ll, q);
        }
        if (!avx512 || (m.element && m.element < 4 && !bw)) continue;
        bool w = m.element ? (m.element == 2 || m.element == 8) : (!m.gpr() || q);
        for (int ll = 0; ll <= (m.element ? 2 : 0); ++ll) {
          if (m.element && ll < 2 && !vl) continue;
          form(std::format("EVEX.{}", 128 << ll),
               {0x62, 0xf1, u8(0x7c | pp | (w << 7)), u8(8 | (ll << 5))}, ll, w);
        }
      }
    }
  }
}
