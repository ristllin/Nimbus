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
// Its address and token. The lower half: one changed character always shows in it, in the upper one not. A token that is minted
// anew by itself is no change of his.
uint16_t setUpOf(const orch::ConnectorInfo& c, const std::string& token) {
  const uint32_t h = hashed(hashed(kSeed, c.url), c.connectorId);
  return (uint16_t)(c.hasOauth ? h : hashed(h, token));
}

bool watched(const orch::ConnectorInfo& c) { return c.enabled && c.kind != "builtin"; }

}  // namespace

ConnectorWatch connectorWatch;

void ConnectorWatch::read() {
  if (read_) return;
  read_ = true;
  const std::string bytes = load ? load() : std::string();
  n_ = (uint8_t)(std::min(bytes.size(), sizeof all_) / sizeof(Entry));
  std::memcpy((void*)all_, bytes.data(), n_ * sizeof(Entry));
  stored_ = hashed(kSeed, bytes);
}

void ConnectorWatch::store() {
  std::string bytes;
  for (size_t i = 0; i < n_; ++i) {
    Entry e = all_[i];
    if (!(e.flags & (kOut | kLines))) continue;
    e.flags = (uint16_t)((e.flags & (kSeen - 1)) | kDue);   // the first message after a restart is a try
    e.atMs = 0;
    bytes.append((const char*)&e, sizeof e);
  }
  const uint32_t h = hashed(kSeed, bytes);
  if (h != stored_ && save) (void)save(bytes);
  stored_ = h;
}

// One entry a connector, in the list's order (blank for one that is not watched), with what is known of it, and marked when this
// head's wire carries it. Returns the one this turn may try (null: none).
ConnectorWatch::Entry* ConnectorWatch::match(const Infos& cs, const orch::BearerFn& bearer, const char* head, uint32_t nowMs) {
  Entry was[kMax];
  std::memcpy((void*)was, all_, sizeof was);
  const size_t n = n_;
  n_ = (uint8_t)std::min(cs.size(), kMax);
  std::memset((void*)all_, 0, sizeof all_);
  Entry* trial = nullptr;
  uint32_t most = 0;
  for (size_t at = 0; at < n_; ++at) {
    const orch::ConnectorInfo& c = cs[at];
    if (!watched(c)) continue;
    Entry& e = all_[at];
    e.id = idOf(c);
    for (size_t i = 0; i < n; ++i)
      if (was[i].id == e.id) e = was[i];
    e.flags &= (uint16_t)~kCarried;
    // (a token that is minted is asked only for the kind that needs one to ride)
    const std::string token = !c.hasOauth || c.kind == "connector" ? orch::bearerOf(c, bearer) : std::string();
    const uint16_t setUp = setUpOf(c, token);
    if (e.flags && e.setUp != setUp) e.flags = (uint16_t)((e.flags & ~kFound) | kChanged | kDue);   // no longer known dead
    e.setUp = setUp;
    if (!orch::onProviderWire(c, head, token)) continue;   // not carried, tried or named
    e.flags |= kCarried;
    const uint32_t w = waits(e, nowMs);
    if (w > most) most = w, trial = &e;
  }
  return trial;
}

bool ConnectorWatch::look(Infos& cs, const orch::BearerFn& bearer, const char* head, bool first, uint32_t nowMs, std::string* text) {
  read();
  if (first) undo();   // a turn that ended before its verdict
  const Entry* const trial = match(cs, bearer, head, nowMs);
  bool carries = false;
  const char* before = texts::tool_descriptions::kConnOut;
  for (size_t i = 0; i < n_; ++i) {
    orch::ConnectorInfo& c = cs[i];
    Entry& e = all_[i];
    if (!(e.flags & kCarried)) continue;
    if (!(e.flags & (kOut | kAsked)) || (first && &e == trial)) {
      carries = true;
      continue;
    }
    e.flags &= (uint16_t)~kCarried;
    c.enabled = false;
    if (!text) continue;
    const std::string name = safeName(c.name);
    *text += before;
    *text += name.empty() ? texts::tool_descriptions::kConnNoName : name.c_str();
    before = ", ";
  }
  return carries;
}

void ConnectorWatch::rest(Entry& e, uint32_t nowMs) {
  e.flags = (uint16_t)((e.flags & ~kDue) | kSeen);
  e.atMs = nowMs;
}

// The next one of those in use to be left out alone: the latest in trouble first. False: nobody was in trouble for a day, one is in
// use alone, or enough were tried.
bool ConnectorWatch::askOne(uint32_t nowMs) {
  Entry* next = nullptr;
  int inUse = 0, cleared = 0;
  for (size_t i = 0; i < n_; ++i) {
    Entry& e = all_[i];
    if ((e.flags & kOut) || !(e.flags & (kCarried | kAsked))) continue;
    if (e.flags & kAsked) e.flags = (uint16_t)((e.flags & ~kAsked) | kCleared);   // left out alone, and refused all the same
    ++inUse;
    if (e.flags & kCleared) ++cleared;
    else if (!next || nowMs - e.atMs < nowMs - next->atMs) next = &e;
  }
  if (!next || inUse < 2 || (cleared >= kSingles && inUse > kSingles + 1) || (!cleared && !recent(*next, nowMs, kDayS * 1000))) return false;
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
  int inUse = 0;   // of those left out for this answer; one on trial may be with them
  for (size_t i = 0; i < n_; ++i) inUse += (all_[i].flags & (kAsked | kOut)) == kAsked;
  for (size_t i = 0; i < n_; ++i) {
    Entry& e = all_[i];
    const bool out = e.flags & kOut;
    if (e.flags & kAsked) {
      const bool found = out ? !inUse : inUse == 1 && recent(e, nowMs, kRestMs);
      rest(e, nowMs - (e.flags & (kOut | kCleared) ? 4 : 0));   // (less suspect than those that were in use: tried before them)
      e.flags |= found ? kOut | kFound : kOut | kDue;
    } else if (e.flags & kCarried) {
      if (out) rest(e, nowMs);   // back: trouble again within kRestMs has no second chance
      e.flags &= kTold | kChanged | kLines | kSeen | kCarried;
    }
  }
  undo();
  store();
}

bool ConnectorWatch::owed(const std::function<Infos()>& list, uint32_t nowS, char (&text)[256]) {
  for (at_ = 0; at_ < n_ && !hold; ++at_) {
    const Entry& e = all_[at_];
    // Dead and not told, or still dead after his change; or in use again and told that it is gone.
    const uint16_t f = e.flags & (kOut | kFound | kTold);
    const bool dead = f == (kOut | kFound) || (f == (kOut | kFound | kTold) && (e.flags & kChanged));
    if ((!dead && f != kTold) || !mayTell(e, nowS)) continue;
    for (const orch::ConnectorInfo& c : list()) {
      if (idOf(c) != e.id) continue;
      std::snprintf(text, sizeof text, dead ? kConnectorGone : kConnectorBack, nimbus::utf8CapLen(c.name.c_str(), (int)c.name.size(), 64),
                    c.name.c_str());
      return true;
    }
  }
  return false;
}

void ConnectorWatch::told(uint32_t nowS) {
  Entry& e = all_[at_];
  if (nowS - e.saidS >= kDayS) e.flags &= (uint16_t)~kLines;   // a day of silence: counted anew
  e.flags = (uint16_t)((e.flags & ~(kChanged | kTold)) + (e.flags & kOut) * kTold + ((e.flags & kLines) == kLines ? 0 : kLine));
  e.saidS = nowS;
  store();
}

}  // namespace plain
}  // namespace agent
