#include "wave_log.h"

#include <cstdlib>

namespace tl {

std::string WaveLog::tail(size_t n) const {
  const size_t begin = lines_.size() > n ? lines_.size() - n : 0;
  std::string s;
  for (size_t i = begin; i < lines_.size(); ++i) {
    s += lines_[i];
    s += '\n';
  }
  return s;
}

std::string WaveLog::all() const { return tail(lines_.size()); }

WavePolicy wave_policy() {
  const char* env = std::getenv("TL_WAVE");
  if (env == nullptr) return WavePolicy::FailureOnly;
  const std::string v = env;
  if (v == "all") return WavePolicy::All;
  if (v == "off") return WavePolicy::Off;
  return WavePolicy::FailureOnly;
}

bool wave_should_write(bool failed) {
  switch (wave_policy()) {
    case WavePolicy::Off:         return false;
    case WavePolicy::All:         return true;
    case WavePolicy::FailureOnly: return failed;
  }
  return failed;  // 不可达；-Wswitch 已覆盖全部枚举，这行只为闭合返回路径
}

}  // namespace tl
