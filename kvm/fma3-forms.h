// Three-operand, non-alternating binary32 and binary64 forms on map 0F38.
// The decimal order gives the multiplicands, then the addend.
#pragma once
#include <format>
#include <string>

struct Fma3Form {
  std::string name;
  u8 opcode;
  int order;
  bool scalar, w, evex;
  int ll;

  int elem() const { return w ? 8 : 4; }
  int bytes() const { return scalar ? elem() : 16 << ll; }
};

template<class Emit>
void fma3_forms(bool fma, bool avx512, bool vl, Emit emit) {
  constexpr const char *names[] = {"VFMADD", "VFMSUB", "VFNMADD", "VFNMSUB"};
  constexpr int orders[] = {132, 213, 231};
  for (int op = 0; op < 4; ++op) for (int i = 0; i < 3; ++i) {
    for (bool scalar : {false, true}) for (bool w : {false, true}) {
      auto name = std::format("{}{}{}{}", names[op], orders[i], scalar ? 'S' : 'P', w ? 'D' : 'S');
      u8 opcode = 0x98 + (i << 4) + 2 * op + scalar;
      for (bool evex : {false, true}) {
        if (!(evex ? avx512 : fma)) continue;
        int max_ll = scalar ? 0 : evex ? 2 : 1;
        for (int ll = evex && !scalar && !vl ? 2 : 0; ll <= max_ll; ++ll) {
          auto tag = std::format("{} {}.{}", name, evex ? "EVEX" : "VEX", 128 << ll);
          emit(Fma3Form{tag, opcode, orders[i], scalar, w, evex, ll});
        }
      }
    }
  }
}
