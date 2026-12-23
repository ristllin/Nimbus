// plain_connector_watch.cpp - see plain/connector_watch.h (lane E2-CON1).
#include "nimbus/harness/plain/connector_watch.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "nimbus/harness/plain/connectors.h"   // safeName

namespace agent {
namespace plain {

namespace {

namespace orch = nimbus::orch;

constexpr uint32_t kSeed = 2166136261u;
uint32_t hashed(uint32_t h, const std::string& s) {   // FNV-1a, a byte no text holds after each
  for (unsigned char c : s) h = (h ^ c) * 16777619u;
  return (h ^ 0xff) * 16777619u;
}
uint32_t idOf(const orch::ConnectorInfo& c) { return hashed(hashed(kSeed, c.name), c.prov); }
bool watched(const orch::ConnectorInfo& c) { return c.enabled && c.kind != "builtin"; }
bool attached(const orch::ConnectorInfo& c, const char* head) {   // auth 2: no sign-in, so OpenAI's own one is not attached
  return orch::forwardsToProviderHead(c, head) && (c.kind != "connector" || c.auth != 2);
}

}  // namespace

ConnectorWatch connectorWatch;

void ConnectorWatch::read(uint32_t nowMs) {
  if (read_) return;
  read_ = true;
  const std::string bytes = load ? load() : std::string();
  n_ = (uint8_t)(std::min(bytes.size(), sizeof all_) / sizeof(Entry));
  std::memcpy(all_, bytes.data(), n_ * sizeof(Entry));
  stored_ = hashed(kSeed, bytes);
  tickMs_ = nowMs;
}

void ConnectorWatch::store() {
  std::string bytes;
  for (size_t i = 0; i < n_; ++i) {
    Entry e = all_[i];
    e.flags &= (uint8_t)~(kAsked | kCarried);
    if (e.flags & (kOut | kTold)) bytes.append((const char*)&e, sizeof e);
  }
  const uint32_t h = hashed(kSeed, bytes);
  if (h != stored_ && save) (void)save(bytes);
  stored_ = h;
}

// One entry a watched connector, in the list's order, with what is known of it.
void ConnectorWatch::match(const Infos& cs, const orch::BearerFn& bearer) {
  Entry was[kMax];
  std::memcpy(was, all_, sizeof was);
  const size_t n = n_;
  n_ = 0;
  for (const orch::ConnectorInfo& c : cs) {
    if (!watched(c) || n_ == kMax) continue;
    Entry& e = all_[n_++];
    e = Entry{idOf(c), 0, 0};
    for (size_t i = 0; i < n; ++i)
      if (was[i].id == e.id) e = was[i];
    e.flags &= (uint8_t)~kCarried;
    if (!e.flags) continue;
    uint32_t now = hashed(hashed(kSeed, c.url), c.connectorId);
    if (bearer && !c.hasOauth) now = hashed(now, bearer(c));
    now >>= 8;
    if (e.setUp && e.setUp != now) e.flags |= kChanged | kDue;
    e.setUp = now;
  }
}

bool ConnectorWatch::look(Infos& cs, const orch::BearerFn& bearer, const char* head, bool first, uint32_t nowMs,
                          std::string& text) {
  read(nowMs);
  if (first) undo();   // a turn that ended before its verdict
  const uint8_t due = first && nowMs - tickMs_ >= kTryAgainMs ? kDue : 0;
  if (due) tickMs_ = nowMs;
  match(cs, bearer);
  Entry* e = all_;
  bool carries = false;
  for (orch::ConnectorInfo& c : cs) {
    if (!watched(c) || e == all_ + n_) continue;
    e->flags |= due;
    const uint8_t f = (e++)->flags;
    const bool out = f & (kOut | kAsked), rides = attached(c, head);
    if (out && !(first && rides && (f & kDue))) {
      c.enabled = false;
      text += text.empty() ? " " : ", ";
      text += safeName(c.name);
    } else if (rides) {
      e[-1].flags |= kCarried;
      carries = true;
      first = first && !out;   // one try a turn
    }
  }
  return carries;
}

void ConnectorWatch::refused() {
  uint8_t which = kCarried;
  for (size_t i = 0; i < n_; ++i)
    if ((all_[i].flags & (kCarried | kOut)) == (kCarried | kOut)) which = kCarried | kOut;
  for (size_t i = 0; i < n_; ++i)
    if ((all_[i].flags & which) == which) all_[i].flags |= kAsked;
}

void ConnectorWatch::undo() {
  for (size_t i = 0; i < n_; ++i) all_[i].flags &= (uint8_t)~kAsked;
}

void ConnectorWatch::answered(uint32_t nowMs) {
  int asked = 0;
  for (size_t i = 0; i < n_; ++i) asked += (all_[i].flags & kAsked) != 0;
  if (asked) tickMs_ = nowMs;
  for (size_t i = 0; i < n_; ++i) {
    uint8_t f = all_[i].flags;
    if (f & kAsked) {
      f = (uint8_t)((f & ~(kAsked | kDue)) | kOut | (asked == 1 ? kFound : kDue));
      if (asked == 1 && (f & kChanged)) f &= (uint8_t)~(kTold | kChanged);   // he changed it, and it is still dead: said again
    } else if (f & kCarried) {
      f &= kTold | kCarried;
    }
    all_[i].flags = f;
  }
  store();
}

bool ConnectorWatch::owes() {
  for (at_ = 0; at_ < n_; ++at_) {
    const uint8_t f = all_[at_].flags & (kOut | kFound | kTold);
    if (f == (kOut | kFound) || f == kTold) return true;
  }
  return false;
}

std::string ConnectorWatch::line(const Infos& cs) const {
  char text[256] = "";
  for (const orch::ConnectorInfo& c : cs)
    if (idOf(c) == all_[at_].id)
      std::snprintf(text, sizeof text, all_[at_].flags & kOut ? kConnectorGone : kConnectorBack, c.name.c_str());
  return text;
}

void ConnectorWatch::told() {
  all_[at_].flags ^= kTold;
  store();
}

}  // namespace plain
}  // namespace agent
