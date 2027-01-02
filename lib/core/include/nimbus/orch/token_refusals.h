#pragma once
#include <cstdint>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "nimbus/orch/connectors_wire.h"

// Which of the owner's tool servers refused the token it was last asked with (lane E2-CURB): his card says so, and the
// assistant reads it in its list of apps. The answer's status decides, never its words: 401 refuses the token; 403 does
// where the server was asked to open or for its list (of one call it says that this tool is not allowed); any good answer
// takes the token; everything else says nothing of it. A refusal is of one address and one token, so a new one of either
// is not refused. RAM only: after a restart the next request says it again. Any thread.
namespace nimbus {
namespace orch {

class TokenRefusals {
 public:
  void answered(const std::string& name, const std::string& url, const std::string& token, int status, bool opening) {
    const bool no = status == 401 || (status == 403 && opening);
    if (!no && !(status >= 200 && status < 300)) return;
    std::lock_guard<std::mutex> lk(mu_);
    for (size_t i = 0; i < all_.size(); ++i)
      if (all_[i].first == name) {
        all_.erase(all_.begin() + long(i));
        break;
      }
    if (!no) return;
    if (all_.size() >= kMost) all_.erase(all_.begin());
    all_.emplace_back(name, sum(url, token));
  }
  bool any() const {
    std::lock_guard<std::mutex> lk(mu_);
    return !all_.empty();
  }
  // `token`: the one `c` would be asked with now, "" for none. A card with a sign-in of its own that has none yet is not refused.
  bool refused(const ConnectorInfo& c, const std::string& token) const {
    if (token.empty() && signsInAt(c.url)) return false;
    std::lock_guard<std::mutex> lk(mu_);
    for (const auto& one : all_)
      if (one.first == c.name) return one.second == sum(c.url, token);
    return false;
  }

 private:
  static constexpr size_t kMost = 24;   // as many as he can store
  static bool signsInAt(const std::string& url) {
    int n = 0;
    const KnownConnector* k = knownConnectors(n);
    for (int i = 0; i < n; ++i)
      if (k[i].signin && url == k[i].url) return true;
    return false;
  }
  // FNV-1a: the token itself is not kept.
  static uint32_t sum(const std::string& url, const std::string& token) {
    uint32_t h = 2166136261u;
    for (const std::string* s : {&url, &token}) {
      for (const char c : *s) h = (h ^ uint8_t(c)) * 16777619u;
      h = (h ^ 0xFFu) * 16777619u;
    }
    return h;
  }
  mutable std::mutex mu_;
  std::vector<std::pair<std::string, uint32_t>> all_;
};

}  // namespace orch
}  // namespace nimbus
