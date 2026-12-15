#pragma once
// The address a download approval shows the person (the copy pass of 15 Dec 2026, review copyc2-4): the
// host always whole (the part a person must check, the registrable domain at its end), then as much of the
// path as fits the budget, cut with "..."; a host longer than the budget alone is shown whole, with no path.
// The scheme is left off. Header-only and portable: test/test_fetch_link.
#include <cstddef>
#include <string>

namespace nimbus {

inline std::string approvalLink(const std::string& url, size_t budget = 100) {
  const size_t at = url.find("://");
  const std::string rest = at == std::string::npos ? url : url.substr(at + 3);
  const size_t slash = rest.find('/');
  const std::string host = rest.substr(0, slash);
  if (slash == std::string::npos) return host;
  const std::string path = rest.substr(slash);
  if (host.size() >= budget) return host;
  const size_t room = budget - host.size();
  if (path.size() <= room) return host + path;
  return room > 3 ? host + path.substr(0, room - 3) + "..." : host;
}

}  // namespace nimbus
