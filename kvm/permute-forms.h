// VPERM forms other than the two-table instructions, SDM Vol. 2C
// pp. 5-494 to 5-502 and 5-511 to 5-532. Element sizes are in bytes.
#pragma once
#include <format>
#include <string>

struct PermuteForm {
  std::string name;
  u8 opcode;
  int elem, ll;
  bool evex, w, imm;

  bool pair() const { return elem == 16; }
  bool in_lane() const { return opcode == 4 || opcode == 5 || opcode == 12 || opcode == 13; }
  bool has_v() const { return !imm || pair(); }
  bool broadcast() const { return evex && elem >= 4; }
};

template<class Emit>
void permute_forms(bool avx, bool avx2, bool avx512, bool vl, bool bw, bool vbmi, Emit emit) {
  auto add = [&](const char *name, u8 opcode, int elem, bool w, bool imm, int min_ll,
                 bool vex_ok, bool evex_ok) {
    for (bool evex : {false, true}) {
      if (evex ? !avx512 || !evex_ok : !vex_ok) continue;
      for (int ll = evex && !vl ? 2 : min_ll; ll <= (evex ? 2 : 1); ++ll) {
        auto tag = std::format("{} {}.{} {}", name, evex ? "EVEX" : "VEX", 128 << ll,
                               imm ? "imm" : "variable");
        emit(PermuteForm{tag, opcode, elem, ll, evex, w, imm});
      }
    }
  };
  add("VPERM2F128", 6, 16, false, true, 1, avx, false);
  add("VPERM2I128", 0x46, 16, false, true, 1, avx2, false);
  add("VPERMB", 0x8d, 1, false, false, 0, false, vbmi);
  add("VPERMW", 0x8d, 2, true, false, 0, false, bw);
  add("VPERMD", 0x36, 4, false, false, 1, avx2, true);
  add("VPERMPS", 0x16, 4, false, false, 1, avx2, true);
  for (bool imm : {false, true}) {
    add("VPERMILPS", imm ? 4 : 12, 4, false, imm, 0, avx, true);
    // W changes between VEX and EVEX even though the operation is the same.
    add("VPERMILPD", imm ? 5 : 13, 8, false, imm, 0, avx, false);
    add("VPERMILPD", imm ? 5 : 13, 8, true, imm, 0, false, true);
    add("VPERMPD", imm ? 1 : 0x16, 8, true, imm, 1, imm && avx2, true);
    add("VPERMQ", imm ? 0 : 0x36, 8, true, imm, 1, imm && avx2, true);
  }
}
