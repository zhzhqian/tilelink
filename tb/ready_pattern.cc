#include "ready_pattern.h"

#include <cassert>

namespace tl {

ReadyGen::ReadyGen(ReadyPattern p) { reset(p); }

void ReadyGen::reset(ReadyPattern p) {
  assert(p.k > 0 && "EveryK requires k > 0");
  assert(p.percent <= 100 && "percent must be in [0, 100]");
  p_      = p;
  cycle_  = 0;
  // seed 为 0 时 LCG 仍能正常推进（加法常数非零），但显式偏移一下更省心。
  lcg_    = p.seed * 2654435761u + 1u;
}

bool ReadyGen::next() {
  bool r = false;
  switch (p_.kind) {
    case ReadyPattern::Always:
      r = true;
      break;
    case ReadyPattern::Never:
      r = false;
      break;
    case ReadyPattern::EveryK:
      r = ((cycle_ + p_.offset) % p_.k) == 0;
      break;
    case ReadyPattern::Random:
      // Numerical Recipes 的 LCG 参数。取高位而非低位：LCG 低位的周期很短。
      lcg_ = lcg_ * 1664525u + 1013904223u;
      r    = ((lcg_ >> 16) % 100u) < p_.percent;
      break;
  }
  ++cycle_;
  return r;
}

}  // namespace tl
