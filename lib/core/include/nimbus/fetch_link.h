#pragma once
// The address a download approval shows the person (the copy pass of 15 Dec 2026, review copyc2-4): the
// host always whole (the part a person must check, the registrable domain at its end), then as much of the
// path (or query) as fits the budget, cut with "..."; a host that leaves no room is shown whole with "..." for
// what was dropped.
// The scheme is left off. Header-only and portable: test/test_fetch_link.
#include <cstddef>
#include <string>

namespace nimbus {

inline std::string approvalLink(const std::string& url, size_t budget = 100) {
  const size_t at = url.find("://");
  const std::string rest = at == std::string::npos ? url : url.substr(at + 3);
  // The host ends at the first "/", "?" or "#": a query or fragment with no path is cut like a path.
  const size_t end = rest.find_first_of("/?#");
  const std::string host = rest.substr(0, end);
  if (end == std::string::npos) return host;
  const std::string path = rest.substr(end);
  const size_t room = host.size() < budget ? budget - host.size() : 0;
  if (path.size() <= room) return host + path;
  // A path cut, or dropped for room: "..." shows it was there.
  return room > 3 ? host + path.substr(0, room - 3) + "..." : host + "...";
}

}  // namespace nimbus
