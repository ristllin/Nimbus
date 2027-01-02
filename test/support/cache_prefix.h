// What a provider's prompt cache can hold of a request: the part its content has in common with the start of the one before
// (lane E2-CURE). Counted from the first list on, so a figure ahead of it (the output limit) does not count as a change, and
// without Anthropic's cache marks, which move on with each request and are no content.
#pragma once

#include <algorithm>
#include <string>

namespace nimbus_test {

inline std::string cacheContent(const std::string& body) {
  static const std::string kMark = ",\"cache_control\":{";
  std::string out;
  size_t from = std::min(body.find('['), body.size());
  for (size_t at; (at = body.find(kMark, from)) != std::string::npos;) {
    out.append(body, from, at - from);
    from = std::min(body.find('}', at), body.size() - 1) + 1;
  }
  return out.append(body, from, std::string::npos);
}

// Bytes of `body` the cache cannot hold after `before` was sent ("": nothing was).
inline size_t newBytes(const std::string& before, const std::string& body) {
  const std::string a = cacheContent(before), b = cacheContent(body);
  const size_t most = std::min(a.size(), b.size());
  return b.size() - (size_t)(std::mismatch(b.begin(), b.begin() + most, a.begin()).first - b.begin());
}

}  // namespace nimbus_test
