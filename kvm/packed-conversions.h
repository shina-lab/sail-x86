// EVEX-only packed conversions in SDM Vol. 2C pp. 5-42–49,
// 5-74–82, 5-85–86, 5-101–106 and 5-119–124. Sizes in bytes.
#pragma once

struct PackedConversion {
  const char *name;
  u8 opcode, pp;
  int src, dst;

  bool from_integer() const { return opcode == 0xe6 || opcode == 0x5b; }
  bool truncate() const { return opcode == 0x78 || opcode == 0x7a; }
  bool signed_result() const { return opcode == 0x7a || opcode == 0x7b; }
  bool needs_dq() const { return from_integer() || dst == 8; }
  int lanes(int ll) const { return (16 << ll) / (src > dst ? src : dst); }
};

constexpr PackedConversion packed_conversions[] = {
  {"VCVTPD2QQ",   0x7b,1,8,8}, {"VCVTPD2UDQ",  0x79,0,8,4}, {"VCVTPD2UQQ",  0x79,1,8,8},
  {"VCVTPS2QQ",   0x7b,1,4,8}, {"VCVTPS2UDQ",  0x79,0,4,4}, {"VCVTPS2UQQ",  0x79,1,4,8},
  {"VCVTQQ2PD",   0xe6,2,8,8}, {"VCVTQQ2PS",   0x5b,0,8,4},
  {"VCVTTPD2QQ",  0x7a,1,8,8}, {"VCVTTPD2UDQ", 0x78,0,8,4}, {"VCVTTPD2UQQ", 0x78,1,8,8},
  {"VCVTTPS2QQ",  0x7a,1,4,8}, {"VCVTTPS2UDQ", 0x78,0,4,4}, {"VCVTTPS2UQQ", 0x78,1,4,8},
};
