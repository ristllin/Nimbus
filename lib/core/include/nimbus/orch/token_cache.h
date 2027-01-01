#pragma once
// token_cache.h - the short-lived access tokens a device got for its connectors' sign-ins (lane E2-CURA). In RAM only. A token is the
// one connector's at the one address it was made for: another address under the same name gets none of it. Pure and host-tested.
#include <cstddef>
#include <cstdint>
#include <string>

namespace nimbus {
namespace orch {

class TokenCache {
 public:
  // "" when there is none, or its time is over. `now`: a millisecond clock that may run over.
  std::string get(const std::string& name, const std::string& url, uint32_t now) const {
    for (const One& o : all_)
      if (!o.token.empty() && o.name == name && o.url == url && (int32_t)(o.until - now) > 0) return o.token;
    return std::string();
  }
  // Good for `ttlS` seconds by its service; used until a minute before that. A connector has one; with no place left, the one that
  // ends first goes.
  void put(const std::string& name, const std::string& url, const std::string& token, long ttlS, uint32_t now) {
    One* at = all_;
    for (One& o : all_) {
      if (o.name == name) {
        at = &o;
        break;
      }
      if (!at->token.empty() && (o.token.empty() || (int32_t)(o.until - at->until) < 0)) at = &o;
    }
    *at = {name, url, token, now + (uint32_t)(ttlS > 120 ? (ttlS < kMaxTtlS ? ttlS - 60 : kMaxTtlS) * 1000L : 60000L)};
  }

 private:
  static constexpr long kMaxTtlS = 24 * 3600;   // the clock's half is 24 days
  struct One {
    std::string name, url, token;
    uint32_t until = 0;
  };
  One all_[4];
};

}  // namespace orch
}  // namespace nimbus
