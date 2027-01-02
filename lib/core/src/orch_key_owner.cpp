// Which key is on the device, and whose it is (lane E2-Z74). See nimbus/orch/key_owner.h.
#include "nimbus/orch/key_owner.h"

#include <cstring>
#include <mutex>
#include <strings.h>

namespace nimbus::orch::keyowner {
namespace {

bool printable(char c) { return c >= 0x20 && c <= 0x7E; }

// The documented owner headers (key_owner.h names each source page).
struct HeaderRule {
  const char* provider;
  const char* name;
  Part part;
};
constexpr HeaderRule kRules[] = {
    {"anthropic", "anthropic-organization-id", Part::Org},
    {"anthropic", "anthropic-workspace-id", Part::Workspace},
    {"openai", "openai-organization", Part::Org},
};

struct Slot {
  const char* provider;
  uint64_t print = 0;
  std::string org{}, workspace{};
};
// One slot per provider that documents an owner header; read by the web task, written by the
// turn and verify tasks. Allocated on first use (heap, not the device's static internal RAM),
// never freed.
struct Book {
  Slot slots[2] = {{"anthropic"}, {"openai"}};
  std::mutex mx;
};
Book& book() {
  static Book* b = new Book();
  return *b;
}

Slot* slotFor(Book& b, const char* provider) {
  if (!provider) return nullptr;
  for (Slot& s : b.slots)
    if (!std::strcmp(s.provider, provider)) return &s;
  return nullptr;
}

std::string trimmed(const char* p, size_t n) {
  while (n && (*p == ' ' || *p == '\t')) { ++p; --n; }
  while (n && (p[n - 1] == ' ' || p[n - 1] == '\t' || p[n - 1] == '\r')) --n;
  return std::string(p, n);
}

}  // namespace

std::string keyTail(const std::string& key) {
  if (key.size() < kTailMinKeyLen) return std::string();
  std::string t = key.substr(key.size() - kTailChars);
  for (char c : t)
    if (!printable(c) || c == ' ') return std::string();
  return t;
}

uint64_t keyPrint(const char* key, size_t len) {
  if (!key || !len) return 0;
  uint64_t h = 1469598103934665603ULL;   // FNV-1a 64
  for (size_t i = 0; i < len; ++i) {
    h ^= (uint8_t)key[i];
    h *= 1099511628211ULL;
  }
  return h ? h : 1;
}

const char* providerForHost(const std::string& host) {
  if (host == "api.anthropic.com") return "anthropic";
  if (host == "api.openai.com") return "openai";
  return nullptr;
}

Part parseHeaderLine(const char* provider, const char* line, size_t len, std::string& value) {
  value.clear();
  if (!provider || !line || !len || len > kLineMax) return Part::None;
  const char* colon = static_cast<const char*>(std::memchr(line, ':', len));
  if (!colon) return Part::None;
  const std::string name = trimmed(line, (size_t)(colon - line));
  const HeaderRule* rule = nullptr;
  for (const HeaderRule& r : kRules)
    if (!std::strcmp(r.provider, provider) && name.size() == std::strlen(r.name) &&
        !strncasecmp(name.c_str(), r.name, name.size()))
      rule = &r;
  if (!rule) return Part::None;
  std::string v = trimmed(colon + 1, len - (size_t)(colon + 1 - line));
  if (v.empty() || v.size() > kValueMax) return Part::None;
  for (char c : v)
    if (!printable(c)) return Part::None;
  value = std::move(v);
  return rule->part;
}

uint64_t requestKeyPrint(const std::vector<std::pair<std::string, std::string>>& headers) {
  const std::string* bearer = nullptr;
  for (const auto& h : headers) {
    if (!strcasecmp(h.first.c_str(), "x-api-key")) return keyPrint(trimmed(h.second.data(), h.second.size()));
    if (!strcasecmp(h.first.c_str(), "Authorization")) bearer = &h.second;
  }
  if (!bearer || bearer->size() < 7 || strncasecmp(bearer->c_str(), "Bearer ", 7)) return 0;
  return keyPrint(trimmed(bearer->data() + 7, bearer->size() - 7));
}

void note(const char* provider, uint64_t print, Part part, const std::string& value) {
  if (!print || part == Part::None || value.empty()) return;
  Book& b = book();
  std::lock_guard<std::mutex> lk(b.mx);
  Slot* s = slotFor(b, provider);
  if (!s) return;
  if (s->print != print) {
    s->print = print;
    s->org.clear();
    s->workspace.clear();
  }
  std::string& dst = part == Part::Org ? s->org : s->workspace;
  if (dst != value) dst = value;
}

Owner heard(const char* provider, uint64_t print) {
  Owner o;
  if (!print) return o;
  Book& b = book();
  std::lock_guard<std::mutex> lk(b.mx);
  const Slot* s = slotFor(b, provider);
  if (!s || s->print != print) return o;
  o.org = s->org;
  o.workspace = s->workspace;
  return o;
}

void forgetAll() {
  Book& b = book();
  std::lock_guard<std::mutex> lk(b.mx);
  for (Slot& s : b.slots) {
    s.print = 0;
    s.org.clear();
    s.workspace.clear();
  }
}

void noteHeaderLine(const std::string& host, uint64_t print, const char* line, size_t len) {
  const char* provider = providerForHost(host);
  if (!provider || !print) return;
  std::string v;
  const Part p = parseHeaderLine(provider, line, len, v);
  if (p != Part::None) note(provider, print, p, v);
}

void noteResponseHeader(const std::string& host,
                        const std::vector<std::pair<std::string, std::string>>& requestHeaders,
                        const char* line, size_t len) {
  const char* provider = providerForHost(host);
  if (!provider) return;
  std::string v;
  const Part p = parseHeaderLine(provider, line, len, v);
  if (p == Part::None) return;   // the key is fingerprinted only for an owner header
  note(provider, requestKeyPrint(requestHeaders), p, v);
}

void keyFacts(ArduinoJson::JsonObject o, const char* provider, const std::string& key) {
  const std::string tail = keyTail(key);
  if (!tail.empty()) o["keyTail"] = tail;
  if (!provider || key.empty()) return;
  const Owner w = heard(provider, keyPrint(key));
  if (!w.org.empty()) o["keyOrg"] = w.org;
  if (!w.workspace.empty()) o["keyWs"] = w.workspace;
}

}  // namespace nimbus::orch::keyowner
