// EVEX-only packed conversions in SDM Vol. 2C pp. 5-42–49,
// 5-74–82, 5-85–86, 5-101–124, 5-131–143 and 5-150–153.
// Sizes in bytes.
#pragma once

enum class PackedSource { Float, Signed, Unsigned };

struct PackedConversion {
  const char *name;
  u8 opcode, pp;
  int src, dst;
  PackedSource source = PackedSource::Float;

  int map() const { return src == 2 || dst == 2 ? 5 : 1; }
  bool from_integer() const { return source != PackedSource::Float; }
  bool from_half() const { return src == 2 && !from_integer(); }
  bool truncate() const { return !from_integer() && (from_half() || opcode == 0x78 || opcode == 0x7a); }
  bool signed_result() const {
    if (from_half()) return opcode != 0x78 && pp != 0;
    return !from_integer() && (opcode == 0x7a || opcode == 0x7b);
  }
  bool needs_dq() const { return map() == 1 && (from_integer() ? src : dst) == 8; }
  int lanes(int ll) const { return (16 << ll) / (src > dst ? src : dst); }
};

constexpr PackedConversion packed_conversions[] = {
  {"VCVTPD2QQ",   0x7b,1,8,8}, {"VCVTPD2UDQ",  0x79,0,8,4}, {"VCVTPD2UQQ",  0x79,1,8,8},
  {"VCVTPS2QQ",   0x7b,1,4,8}, {"VCVTPS2UDQ",  0x79,0,4,4}, {"VCVTPS2UQQ",  0x79,1,4,8},
  {"VCVTQQ2PD",   0xe6,2,8,8,PackedSource::Signed},
  {"VCVTQQ2PS",   0x5b,0,8,4,PackedSource::Signed},
  {"VCVTTPD2QQ",  0x7a,1,8,8}, {"VCVTTPD2UDQ", 0x78,0,8,4}, {"VCVTTPD2UQQ", 0x78,1,8,8},
  {"VCVTTPS2QQ",  0x7a,1,4,8}, {"VCVTTPS2UDQ", 0x78,0,4,4}, {"VCVTTPS2UQQ", 0x78,1,4,8},
  {"VCVTTPH2DQ",  0x5b,2,2,4}, {"VCVTTPH2QQ",  0x7a,1,2,8}, {"VCVTTPH2UDQ", 0x78,0,2,4},
  {"VCVTTPH2UQQ", 0x78,1,2,8}, {"VCVTTPH2UW",  0x7c,0,2,2}, {"VCVTTPH2W",   0x7c,1,2,2},
  {"VCVTUDQ2PD",  0x7a,2,4,8,PackedSource::Unsigned},
  {"VCVTUDQ2PH",  0x7a,3,4,2,PackedSource::Unsigned},
  {"VCVTUDQ2PS",  0x7a,3,4,4,PackedSource::Unsigned},
  {"VCVTUQQ2PD",  0x7a,2,8,8,PackedSource::Unsigned},
  {"VCVTUQQ2PH",  0x7a,3,8,2,PackedSource::Unsigned},
  {"VCVTUQQ2PS",  0x7a,3,8,4,PackedSource::Unsigned},
  {"VCVTUW2PH",   0x7d,3,2,2,PackedSource::Unsigned},
  {"VCVTW2PH",    0x7d,2,2,2,PackedSource::Signed},
};
