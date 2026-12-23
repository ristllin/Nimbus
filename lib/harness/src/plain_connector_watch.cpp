// plain_connector_watch.cpp - see plain/connector_watch.h (lane E2-CON1).
#include "nimbus/harness/plain/connector_watch.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "nimbus/harness/plain/connectors.h"   // safeName
#include "nimbus/harness/plain/texts.h"
#include "nimbus/mem_cap.h"                    // utf8CapLen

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

}  // namespace

ConnectorWatch connectorWatch;

void ConnectorWatch::read() {
  if (read_) return;
  read_ = true;
  const std::string bytes = load ? load() : std::string();
  n_ = (uint8_t)(std::min(bytes.size(), sizeof all_) / sizeof(Entry));
  std::memcpy((void*)all_, bytes.data(), n_ * sizeof(Entry));
  for (size_t i = 0; i < n_; ++i) all_[i].flags |= kDue;   // the first message after a restart is a try
  stored_ = hashed(kSeed, bytes);
}

void ConnectorWatch::store() {
  std::string bytes;
  for (size_t i = 0; i < n_; ++i) {
    Entry e = all_[i];
    e.flags &= kSeen - 1;
    e.atMs = 0;
    if (e.flags & (kOut | kLines)) bytes.append((const char*)&e, sizeof e);
  }
  const uint32_t h = hashed(kSeed, bytes);
  if (h != stored_ && save) (void)save(bytes);
  stored_ = h;
}

// One entry a watched connector, in the list's order, with what is known of it.
void ConnectorWatch::match(const Infos& cs, const orch::BearerFn& bearer) {
  Entry was[kMax];
  std::memcpy((void*)was, all_, sizeof was);
  const size_t n = n_;
  n_ = 0;
  for (const orch::ConnectorInfo& c : cs) {
    if (!watched(c) || n_ == kMax) continue;
    Entry& e = all_[n_++];
    e = Entry{idOf(c), 0, 0, 0, 0};
    for (size_t i = 0; i < n; ++i)
      if (was[i].id == e.id) e = was[i];
    e.flags &= (uint16_t)~kCarried;
    if (!e.flags) continue;
    uint32_t now = hashed(hashed(kSeed, c.url), c.connectorId);
    if (bearer && !c.hasOauth) now = hashed(now, bearer(c));   // (a token that is minted anew by itself is no change of his)
    const uint16_t setUp = (uint16_t)(now >> 16);
    if (e.setUp && e.setUp != setUp) e.flags |= kChanged | kDue;
    e.setUp = setUp;
  }
}

bool ConnectorWatch::look(Infos& cs, const orch::BearerFn& bearer, const char* head, bool first, uint32_t nowMs, std::string* text) {
  read();
  if (first) undo();   // a turn that ended before its verdict
  match(cs, bearer);
  bool carries = false;
  const char* before = texts::tool_descriptions::kConnOut;
  Entry* at = all_;
  for (orch::ConnectorInfo& c : cs) {
    if (!watched(c) || at == all_ + n_) continue;
    Entry& e = *at++;
    // Not on this head's wire: not carried, tried or named (a token is asked only for the kind that needs one to ride).
    if (!orch::onProviderWire(c, head, bearer && c.kind == "connector" ? bearer(c) : std::string())) continue;
    const bool out = e.flags & (kOut | kAsked);
    if (out && !(first && ((e.flags & kDue) || !recent(e, nowMs)))) {
      c.enabled = false;
      if (!text) continue;
      const std::string name = safeName(c.name);
      *text += before;
      *text += name.empty() ? texts::tool_descriptions::kConnNoName : name.c_str();
      before = ", ";
      continue;
    }
    e.flags |= kCarried;
    carries = true;
    first = first && !out;   // one try a turn
  }
  return carries;
}

void ConnectorWatch::rest(Entry& e, uint32_t nowMs) {
  e.flags = (uint16_t)((e.flags & ~kDue) | kSeen);
  e.atMs = nowMs;
}

// The next one of those in use to be left out alone: the latest in trouble first. False: nobody was in trouble lately, one is in
// use alone, or enough were tried.
bool ConnectorWatch::askOne(uint32_t nowMs) {
  Entry* next = nullptr;
  int inUse = 0, cleared = 0;
  const auto quietMs = [nowMs](const Entry& e) { return recent(e, nowMs) ? nowMs - e.atMs : kRestMs; };
  for (size_t i = 0; i < n_; ++i) {
    Entry& e = all_[i];
    if ((e.flags & kOut) || !(e.flags & (kCarried | kAsked))) continue;
    if (e.flags & kAsked) e.flags = (uint16_t)((e.flags & ~kAsked) | kCleared);   // left out alone, and refused all the same
    ++inUse;
    if (e.flags & kCleared) ++cleared;
    else if (!next || quietMs(e) < quietMs(*next)) next = &e;
  }
  if (!next || inUse < 2 || cleared >= kSingles || (!cleared && !recent(*next, nowMs))) return false;
  next->flags |= kAsked;
  return true;
}

void ConnectorWatch::refused(uint32_t nowMs) {
  bool found = false;
  for (size_t i = 0; i < n_; ++i)
    if ((all_[i].flags & (kCarried | kOut)) == (kCarried | kOut)) all_[i].flags |= kAsked, found = true;   // the one on trial
  if (found || askOne(nowMs)) return;
  for (size_t i = 0; i < n_; ++i)
    if (all_[i].flags & (kCarried | kCleared)) all_[i].flags |= kAsked;   // all in use (the one on trial is not carried now)
}

void ConnectorWatch::undo() {
  for (size_t i = 0; i < n_; ++i) all_[i].flags &= (uint16_t)~(kAsked | kCleared);
}

void ConnectorWatch::answered(uint32_t nowMs) {
  int asked = 0, inUse = 0;
  for (size_t i = 0; i < n_; ++i) {
    if (!(all_[i].flags & kAsked)) continue;
    ++asked;
    inUse += !(all_[i].flags & kOut);
  }
  for (size_t i = 0; i < n_; ++i) {
    Entry& e = all_[i];
    const bool out = e.flags & kOut;
    if (e.flags & kAsked) {
      const bool found = out ? asked == 1 : inUse == 1 && recent(e, nowMs);
      rest(e, nowMs);
      e.flags |= found ? kOut | kFound : kOut | kDue;
      if (found && (e.flags & kChanged)) e.flags &= (uint16_t)~kTold;   // he changed it, and it is still dead: said again
    } else if (e.flags & kCarried) {
      if (out) rest(e, nowMs);   // back: trouble again within kRestMs has no second chance
      e.flags &= kTold | kChanged | kLines | kSeen | kCarried;
    }
  }
  undo();
  store();
}

bool ConnectorWatch::mayTell(const Entry& e, uint32_t nowS) {
  if (!e.saidS) return nowS || (e.flags & kLines) != kLines;   // never, or while the clock was not set
  const uint32_t since = nowS - e.saidS;
  if (!nowS || since >= kDayS) return nowS != 0;
  return (e.flags & kLines) != kLines && (since >= kQuietS || (e.flags & kChanged));
}

bool ConnectorWatch::owed(const std::function<Infos()>& list, uint32_t nowS, char (&text)[256]) {
  for (at_ = 0; at_ < n_ && !hold; ++at_) {
    const Entry& e = all_[at_];
    const uint16_t f = e.flags & (kOut | kFound | kTold);
    if ((f != (kOut | kFound) && f != kTold) || !mayTell(e, nowS)) continue;
    for (const orch::ConnectorInfo& c : list()) {
      if (idOf(c) != e.id) continue;
      std::snprintf(text, sizeof text, f == kTold ? kConnectorBack : kConnectorGone, nimbus::utf8CapLen(c.name.c_str(), (int)c.name.size(), 64),
                    c.name.c_str());
      return true;
    }
  }
  return false;
}

void ConnectorWatch::told(uint32_t nowS) {
  Entry& e = all_[at_];
  if (nowS - e.saidS >= kDayS) e.flags &= (uint16_t)~kLines;   // a day of silence: counted anew
  e.flags = (uint16_t)(((e.flags & ~kChanged) ^ kTold) + ((e.flags & kLines) == kLines ? 0 : kLine));
  e.saidS = nowS;
  store();
}

}  // namespace plain
}  // namespace agent
