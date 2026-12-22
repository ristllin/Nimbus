#pragma once
#include <string>

#include "nimbus/net/tg_owner.h"        // detail::trimmed
#include "nimbus/orch/status_json.h"    // addText: a stored text as a JSON value

// tg_people_json - the People panel's list of allowed chats (GET /api/telegram "allow"). A name is what the person calls
// himself on Telegram: a quote in it made the whole answer unreadable, and with it the way to remove him (lane E2-SML2).
// Portable and host-tested (test_nvs_full).
namespace nimbus::net {

// The display name of `id` in the "id:name,..." sidecar; the last entry wins. Ids are compared whole.
inline std::string nameIn(const std::string& names, const std::string& id) {
  std::string name;
  for (size_t p = 0; p <= names.size();) {
    size_t e = names.find(',', p);
    if (e == std::string::npos) e = names.size();
    const std::string entry = detail::trimmed(names.substr(p, e - p));
    const size_t colon = entry.find(':');
    if (colon != std::string::npos && entry.substr(0, colon) == id) name = entry.substr(colon + 1);
    p = e + 1;
  }
  return name;
}

// [{"owner":true,"id":"1001","name":"Roy"},...] in the allowlist's order. `owner(id)`: is it an owner's chat?
template <class OwnerFn>
std::string peopleJson(const std::string& allow, const std::string& names, OwnerFn owner) {
  std::string out = "[";
  for (size_t p = 0; p <= allow.size();) {
    size_t e = allow.find(',', p);
    if (e == std::string::npos) e = allow.size();
    const std::string id = detail::trimmed(allow.substr(p, e - p));
    p = e + 1;
    if (id.empty()) continue;
    out += out.size() > 1 ? ",{" : "{";
    out += owner(id) ? "\"owner\":true" : "\"owner\":false";
    nimbus::orch::addText(out, "id", id.c_str());
    nimbus::orch::addText(out, "name", nameIn(names, id).c_str());
    out += '}';
  }
  return out + "]";
}

}  // namespace nimbus::net
