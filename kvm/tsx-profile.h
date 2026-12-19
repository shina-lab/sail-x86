#pragma once
#include <cpuid.h>

// KVM cannot intercept these instructions merely by hiding a CPUID
// bit. On the review Xeon, RTM is disabled but the instructions still
// decode and every XBEGIN immediately takes the abort path.
struct TsxProfile {
  bool advertised;
  bool force_abort;
  bool load_tracking;
};

inline TsxProfile host_tsx_profile() {
  static const TsxProfile profile = [] {
    unsigned sig, a, b, c, d;
    if (!__get_cpuid(1, &sig, &b, &c, &d) || !__get_cpuid_count(7, 0, &a, &b, &c, &d))
      return TsxProfile{};
    bool advertised = b & ((1u << 4) | (1u << 11));  // HLE or RTM
    bool emerald = (sig & 0x0fff0ff0) == 0x000c06f0;
    return TsxProfile{advertised, emerald && !advertised, bool(d & (1u << 16))};
  }();
  return profile;
}
