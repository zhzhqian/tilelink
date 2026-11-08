#include "beat_fmt.h"

#include <cassert>
#include <cstdio>
#include <ostream>

namespace tl {

std::string beat_hex(const Beat& x, uint32_t nbytes) {
  assert(nbytes <= Beat::kBytes && "beat_hex beyond Beat capacity");
  std::string s;
  s.reserve(nbytes * 2);
  // 高位在左：byte lane nbytes-1 先印。little-endian 的内存序反过来，这里刻意
  // 取阅读序 —— 波形里 a_data 与 spec / 十六进制字面量对齐才好比对。
  for (uint32_t i = nbytes; i-- > 0;) {
    char b[4];
    std::snprintf(b, sizeof b, "%02x", static_cast<unsigned>(x[i]));
    s += b;
  }
  return s;
}

std::string beat_hash8(const Beat& x) {
  uint32_t h = 2166136261u;  // FNV-1a offset basis
  for (uint32_t i = 0; i < Beat::kBytes; ++i) {
    h ^= static_cast<uint32_t>(x[i]);
    h *= 16777619u;
  }
  char b[16];
  std::snprintf(b, sizeof b, "%08x", h);
  return b;
}

std::string beat_wave_field(const Beat& x, uint32_t w) {
  if (w <= 8) return "0x" + beat_hex(x, 8);
  return "0x" + beat_hex(x, 8) + "+" + beat_hash8(x);
}

uint32_t beat_wave_width(uint32_t w) {
  // "0x" + 16 位 = 18；w > 8 再加 "+" + 8 位 = 27。
  return w <= 8 ? 18u : 27u;
}

std::ostream& operator<<(std::ostream& os, const Beat& x) {
  // 打整拍（64 字节）而不是低 8 字节：这是失败信息，宁可长也不能骗人 ——
  // 一次 w = 64 的失配如果只印低 8 字节，两边看起来会完全一样。
  return os << "0x" << beat_hex(x, Beat::kBytes);
}

}  // namespace tl
