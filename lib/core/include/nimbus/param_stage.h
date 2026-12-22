#pragma once
// param_stage - the parameter changes the web page and the assistant hand to the main task, which alone writes the live
// Config. A change is stored BEFORE it is staged: stage() builds the overrides as the next drain leaves them, saves
// that whole set, and hands the change over only when the save landed. So a change is answered "saved" only when a
// restart keeps it, and a refused one leaves the value in force as it was.
#include <cstdint>

#include "nimbus/profile.h"

namespace nimbus {

enum class Staged : uint8_t { None = 0, Set, Clear };

class ParamStage {
 public:
  static constexpr uint16_t maskOf(Param p) { return uint16_t(1u << int(p)); }
  static_assert(kParamCount <= 16, "a param's bit fits the mask");

  // What is staged for `p` (the caller holds the lock).
  Staged  act(Param p) const { return act_[int(p)]; }
  int32_t value(Param p) const { return val_[int(p)]; }

  // `act` (and `v`) for every param in `params` (bits), on top of `live` and of what is staged already. `save(next)`
  // stores that set, with no lock held; false: nothing was stored and nothing is staged. `Guard` is the config lock's
  // guard: only plain copies run under it.
  template <typename Guard, typename Save>
  bool stage(const Config& live, uint16_t params, Staged act, int32_t v, Save&& save) {
    ParamStage one;
    for (int i = 0; i < kParamCount; ++i)
      if (params & maskOf(Param(i))) one.act_[i] = act;
    Config next;
    {
      Guard lk;
      next = live;
      applyTo(next);
    }
    for (int32_t& x : one.val_) x = v;
    one.applyTo(next);
    if (!save(next)) return false;
    Guard lk;
    for (int i = 0; i < kParamCount; ++i) {
      if (one.act_[i] == Staged::None) continue;
      act_[i] = act;
      val_[i] = v;
    }
    any_ = true;
    return true;
  }

  // The main task: every staged change onto the live Config, once.
  template <typename Guard>
  void drain(Config& live) {
    if (!any_) return;   // a change staged after this read is taken on the next pass
    Guard lk;
    applyTo(live);
    for (Staged& a : act_) a = Staged::None;
    any_ = false;
  }

 private:
  void applyTo(Config& c) const {
    for (int i = 0; i < kParamCount; ++i) {
      if (act_[i] == Staged::Set) c.setOverride(Param(i), val_[i]);
      if (act_[i] == Staged::Clear) c.clearOverride(Param(i));
    }
  }

  int32_t       val_[kParamCount] = {};
  Staged        act_[kParamCount] = {};
  volatile bool any_ = false;
};

}  // namespace nimbus
