#pragma once
#include <string>

// tg_owner - which Telegram chat the device's own notices go to (storage full, the
// duplicate and ceiling notices, the archive's card-pressure notice). One rule, used by
// every notice: the first explicit owner that is still on the allowlist, else (no
// owners set) the first allowlist entry; "" when there is none. On engine 2 a group is
// never it (lane E2-SML2): every member would read the owner's messages. A chat removed from the
// allowlist never receives a notice, even while the owners list still names it first.
// Portable and host-tested (test_tg_hooks).
namespace nimbus::net {

// A person's chat id: a number (a group's is one below zero). A list may hold other text: earlier versions took any.
inline bool isPerson(const std::string& id) {
  return !id.empty() && id.size() <= 20 && id.find_first_not_of("0123456789") == std::string::npos;
}

namespace detail {
inline std::string trimmed(const std::string& s) {
  const size_t b = s.find_first_not_of(" \t\r\n");
  if (b == std::string::npos) return std::string();
  const size_t e = s.find_last_not_of(" \t\r\n");
  return s.substr(b, e - b + 1);
}
inline std::string firstIn(const std::string& allowlist) {
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
  for (size_t p = 0; p <= allowlist.size();) {
    size_t e = allowlist.find(',', p);
    if (e == std::string::npos) e = allowlist.size();
    const std::string id = trimmed(allowlist.substr(p, e - p));
    if (isPerson(id)) return id;
    p = e + 1;
  }
  return std::string();
#else
  return trimmed(allowlist.substr(0, allowlist.find(',')));
#endif
}
}  // namespace detail

// May this chat be the owner's? Only a person's on engine 2.
inline bool mayOwn(const std::string& id) {
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
  return isPerson(id);
#else
  return !id.empty();
#endif
}

// `owners` and `allowlist` are comma-separated chat ids; `allowed(chat)` is the
// device's allowlist check.
template <class AllowedFn>
std::string ownerChatOf(const std::string& owners, const std::string& allowlist, AllowedFn allowed) {
  const std::string own = detail::trimmed(owners);
  if (own.empty()) return detail::firstIn(allowlist);
  size_t start = 0;
  while (start <= own.size()) {
    size_t end = own.find(',', start);
    if (end == std::string::npos) end = own.size();
    const std::string entry = detail::trimmed(own.substr(start, end - start));
    if (mayOwn(entry) && allowed(entry)) return entry;
    start = end + 1;
  }
  return std::string();
}

}  // namespace nimbus::net
