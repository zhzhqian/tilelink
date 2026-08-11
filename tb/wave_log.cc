#include "wave_log.h"

namespace tl {

std::string WaveLog::tail(size_t n) const {
  const size_t begin = lines_.size() > n ? lines_.size() - n : 0;
  std::string s;
  for (size_t i = begin; i < lines_.size(); ++i) s += lines_[i] + "\n";
  return s;
}

std::string WaveLog::all() const { return tail(lines_.size()); }

}  // namespace tl
