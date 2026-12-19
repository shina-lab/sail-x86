// SDM Vol. 2C, pp. 5-214, 5-229, 5-243, 5-263, 5-279 and 5-292.
// MAP6.W0 encodes the operand permutation in the high opcode nibble.
#pragma once
#include <format>

template<class F>
void half_fma_forms(F emit) {
  constexpr const char *names[] = {
    "vfmaddsub", "vfmsubadd", "vfmadd", "vfmadd", "vfmsub",
    "vfmsub", "vfnmadd", "vfnmadd", "vfnmsub", "vfnmsub",
  };
  for (int high : {9, 10, 11}) {
    int order = high == 9 ? 132 : high == 10 ? 213 : 231;
    for (int low = 6; low <= 15; ++low) {
      bool scalar = low >= 9 && (low & 1);
      auto name = std::format("{}{}{}", names[low - 6], order, scalar ? "sh" : "ph");
      for (int ll = 0; ll <= (scalar ? 0 : 2); ++ll)
        emit(name, (high << 4) | low, scalar, ll);
    }
  }
}
