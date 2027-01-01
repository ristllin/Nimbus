#include "nimbus/orch/owner_prefs.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "nimbus/mem_cap.h"   // utf8CapLen
#include "nimbus/orch/history_rows.h"   // kClockValidHours - an hour from before the clock was set
#include "nimbus/orch/word_match.h"     // whole-word phrase tests
#include "nimbus/utf8.h"      // utf8Repair

namespace nimbus {
namespace orch {

namespace {

constexpr const char kHeader[] = "#nimbus-prefs v1";

struct OriginSlug {
  PrefOrigin  o;
  const char* slug;
};
constexpr OriginSlug kOrigins[] = {
    {PrefOrigin::Chat, "chat"},     {PrefOrigin::Web, "web"},   {PrefOrigin::Command, "tgcmd"},
    {PrefOrigin::Seed, "seed"},     {PrefOrigin::Import, "import"},
};

PrefOrigin originFromSlug(const std::string& s) {
  for (const OriginSlug& e : kOrigins)
    if (s == e.slug) return e.o;
  return PrefOrigin::Chat;
}

using words::hasPhrase;
using words::isWordChar;
using words::lowerAscii;

bool contains(const std::string& hay, const char* needle) { return hay.find(needle) != std::string::npos; }

bool containsAny(const std::string& hay, const char* const* needles, size_t n) {
  for (size_t i = 0; i < n; i++)
    if (contains(hay, needles[i])) return true;
  return false;
}

// Collapse runs of spaces to one and trim both ends.
std::string collapseSpaces(const std::string& in) {
  std::string out;
  out.reserve(in.size());
  for (char c : in) {
    if (c == ' ' && (out.empty() || out.back() == ' ')) continue;
    out += c;
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

// Is the 3-byte sequence at s[i] a line or paragraph separator (U+2028, U+2029)?
bool isUnicodeLineBreak(const std::string& s, size_t i) {
  return i + 2 < s.size() && (unsigned char)s[i] == 0xE2 && (unsigned char)s[i + 1] == 0x80 &&
         ((unsigned char)s[i + 2] == 0xA8 || (unsigned char)s[i + 2] == 0xA9);
}

bool isNextLine(const std::string& s, size_t i) {   // U+0085
  return i + 1 < s.size() && (unsigned char)s[i] == 0xC2 && (unsigned char)s[i + 1] == 0x85;
}

// Cut to at most `cap` bytes at a word boundary, with "..." when anything was cut.
std::string cutAtWord(const std::string& t, size_t cap) {
  if (t.size() <= cap) return t;
  const size_t room = cap - 3;
  size_t keep = (size_t)utf8CapLen(t.c_str(), (int)t.size(), (int)room);
  const size_t sp = t.rfind(' ', keep);
  if (sp != std::string::npos && sp > room / 2) keep = sp;
  std::string out = t.substr(0, keep);
  while (!out.empty() && (out.back() == ' ' || out.back() == ',' || out.back() == ';')) out.pop_back();
  return out + "...";
}

bool allDigits(const std::string& s) {
  if (s.empty()) return false;
  for (char c : s)
    if (c < '0' || c > '9') return false;
  return true;
}

uint32_t toU32(const std::string& s) { return allDigits(s) ? (uint32_t)std::strtoul(s.c_str(), nullptr, 10) : 0; }

std::vector<std::string> splitTabs(const std::string& line, size_t maxFields) {
  std::vector<std::string> f;
  size_t pos = 0;
  while (f.size() + 1 < maxFields) {
    const size_t tab = line.find('\t', pos);
    if (tab == std::string::npos) break;
    f.push_back(line.substr(pos, tab - pos));
    pos = tab + 1;
  }
  f.push_back(line.substr(pos));   // the text keeps any further tabs (sanitized later)
  return f;
}

std::string filtersSlug(uint32_t filters) { return (filters & kPrefFilterNoDash) ? "nodash" : "-"; }

uint32_t filtersFromSlug(const std::string& s) {
  uint32_t out = 0;
  size_t pos = 0;
  while (pos <= s.size()) {
    size_t comma = s.find(',', pos);
    if (comma == std::string::npos) comma = s.size();
    if (s.compare(pos, comma - pos, "nodash") == 0) out |= kPrefFilterNoDash;
    pos = comma + 1;
  }
  return out;   // unknown names are ignored (a newer firmware's filter)
}

// One rule line of the file, or false when the line is not a well-formed rule.
bool parseRuleLine(const std::string& line, PrefEntry& e) {
  const std::vector<std::string> f = splitTabs(line, 6);
  if (f.size() != 6 || f[0].size() < 2 || (f[0][0] != 'p' && f[0][0] != 'P')) return false;
  e.id = toU32(f[0].substr(1));
  if (e.id == 0 || (f[1] != "A" && f[1] != "P" && f[1] != "M" && f[1] != "E")) return false;
  e.pending = f[1] == "P";
  e.moved = f[1] == "M";
  e.evicted = f[1] == "E";
  e.createdHours = toU32(f[2]);
  e.origin = originFromSlug(f[3]);
  e.filters = filtersFromSlug(f[4]);
  std::string t = sanitizePrefText(f[5]);
  if (t.size() > kPrefItemMax) t.resize((size_t)utf8CapLen(t.c_str(), (int)t.size(), (int)kPrefItemMax));
  e.text = t;
  return !e.text.empty();
}

// The header's key=value flags.
void parseHeader(const std::string& line, bool& seeded, bool& listed, bool& dated, uint32_t& next) {
  size_t pos = 0;
  while (pos < line.size()) {
    size_t sp = line.find(' ', pos);
    if (sp == std::string::npos) sp = line.size();
    const std::string tok = line.substr(pos, sp - pos);
    if (tok == "seeded=1") seeded = true;
    if (tok == "listed=1") listed = true;
    if (tok == "dated=1") dated = true;
    if (tok.rfind("next=", 0) == 0) next = toU32(tok.substr(5));
    pos = sp + 1;
  }
}

const char* stateLetter(const PrefEntry& e) {
  return e.moved ? "M" : e.evicted ? "E" : e.pending ? "P" : "A";
}

std::string serializeState(const std::vector<PrefEntry>& items, bool seeded, bool listed,
                           uint32_t nextId, bool dated) {
  std::string out = std::string(kHeader) + " seeded=" + (seeded ? "1" : "0") +
                    " listed=" + (listed ? "1" : "0") + " next=" + std::to_string(nextId) +
                    (dated ? " dated=1" : "") + "\n";
  for (const PrefEntry& e : items) {
    out += e.idStr() + "\t" + stateLetter(e) + "\t" + std::to_string(e.createdHours) + "\t" +
           prefOriginSlug(e.origin) + "\t" + filtersSlug(e.filters) + "\t" + e.text + "\n";
  }
  return out;
}

bool isActive(const PrefEntry& e) { return !e.pending && !e.moved && !e.evicted; }

size_t activeBytesOf(const std::vector<PrefEntry>& v) {
  size_t n = 0;
  for (const PrefEntry& e : v)
    if (isActive(e)) n += e.text.size();
  return n;
}

size_t pendingOf(const std::vector<PrefEntry>& v) {
  size_t n = 0;
  for (const PrefEntry& e : v)
    if (e.pending) n++;
  return n;
}

size_t movedOf(const std::vector<PrefEntry>& v) {
  size_t n = 0;
  for (const PrefEntry& e : v)
    if (e.moved) n++;
  return n;
}

size_t evictedOf(const std::vector<PrefEntry>& v) {
  size_t n = 0;
  for (const PrefEntry& e : v)
    if (e.evicted) n++;
  return n;
}

// The rules the 12-rule cap counts: active and pending (a moved or evicted one
// is not a rule).
size_t rulesOf(const std::vector<PrefEntry>& v) { return v.size() - movedOf(v) - evictedOf(v); }

// Would this entry fit the parsed list's caps? (The tolerant parse keeps every
// intact line up to the caps, in file order.)
bool fitsCaps(const std::vector<PrefEntry>& kept, const PrefEntry& e) {
  if (e.moved) return movedOf(kept) < kPrefsMovedMax;
  if (e.evicted) return evictedOf(kept) < kPrefsEvictedMax;
  if (rulesOf(kept) >= kPrefsMaxItems) return false;
  if (e.pending) return pendingOf(kept) < kPrefsPendingMax;
  return activeBytesOf(kept) + e.text.size() <= kPrefsMaxBytes;
}

// Lane CTX: a dated one-off fact is refused with where it belongs.
PrefErr datedRefusal(const std::string& text) {
  switch (datedKindOf(text)) {
    case DatedKind::Fact: return PrefErr::DatedFact;
    case DatedKind::None: break;
  }
  return PrefErr::Ok;
}

// Lane POL2: the rule that steps aside when the list is full. A seeded one
// first (the owner never typed it as a rule; the first-boot seed lifted it from
// memory), then the oldest, then the lowest id. Never a pending one (it waits
// for the owner) and never one already retired.
int evictionPick(const std::vector<PrefEntry>& v) {
  int best = -1;
  for (size_t i = 0; i < v.size(); i++) {
    const PrefEntry& e = v[i];
    if (!isActive(e)) continue;
    if (best < 0) { best = (int)i; continue; }
    const PrefEntry& b = v[(size_t)best];
    if (e.origin == PrefOrigin::Seed && b.origin != PrefOrigin::Seed) { best = (int)i; continue; }
    if (e.origin == b.origin &&
        (e.createdHours < b.createdHours || (e.createdHours == b.createdHours && e.id < b.id)))
      best = (int)i;
  }
  return best;
}

bool knownIdOrKey(const std::vector<PrefEntry>& kept, const PrefEntry& e) {
  const std::string key = prefKey(e.text);
  for (const PrefEntry& k : kept)
    if (k.id == e.id || prefKey(k.text) == key) return true;
  return false;
}

}  // namespace

// ---- words -------------------------------------------------------------------

const char* prefOriginSlug(PrefOrigin o) {
  for (const OriginSlug& e : kOrigins)
    if (e.o == o) return e.slug;
  return "chat";
}

const char* prefErrWords(PrefErr e) {
  switch (e) {
    case PrefErr::Ok:            return "ok";
    case PrefErr::Empty:         return "the rule is empty";
    case PrefErr::TooLong:       return "keep the rule under 240 characters";
    case PrefErr::Full:          return "the standing rules are full (12 rules, 1,200 characters); remove one first";
    case PrefErr::PendingFull:   return "4 rules already wait for the owner's approval; approve or remove one first";
    case PrefErr::NotFound:      return "no standing rule with that id";
    case PrefErr::NotPending:    return "that rule is already active";
    case PrefErr::PersistFailed: return "could not save the standing rules (storage error); nothing changed";
    case PrefErr::DatedFact:
      return "that is a dated one-off fact (a measurement or an event), not a standing rule: keep it in "
             "memory instead, where it is recalled when it matters";
    case PrefErr::NotMoved:      return "that rule was not retired";
  }
  return "error";
}

// ---- text helpers ------------------------------------------------------------

std::string sanitizePrefText(const std::string& in) {
  std::string s = in;
  utf8Repair(s);
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size();) {
    const unsigned char c = (unsigned char)s[i];
    if (isUnicodeLineBreak(s, i)) { out += ' '; i += 3; continue; }
    if (isNextLine(s, i)) { out += ' '; i += 2; continue; }
    if (c == '\r' || c == '\n' || c == '\t') { out += ' '; i++; continue; }
    if (c < 0x20 || c == 0x7F) { i++; continue; }
    out += (char)c;
    i++;
  }
  return collapseSpaces(out);
}

std::string prefKey(const std::string& text) {
  std::string k = collapseSpaces(lowerAscii(sanitizePrefText(text)));
  while (!k.empty() && (k.back() == '.' || k.back() == '!' || k.back() == ' ')) k.pop_back();
  return k;
}

uint32_t filtersForRule(const std::string& text) {
  const std::string s = lowerAscii(text);
  static const char* const kDash[] = {"em dash", "em-dash", "emdash", "mdash", "m-dash",
                                      "long dash", "\xE2\x80\x94"};   // em-dash-ok: rule words
  if (!containsAny(s, kDash, sizeof(kDash) / sizeof(kDash[0]))) return 0;
  static const char* const kAllow[] = {"can use em",           "may use em",         "use em dashes again",
                                       "use em-dashes again",  "em dashes are fine", "em dashes are ok",
                                       "em dashes are allowed", "allow em",          "em dashes back"};
  if (containsAny(s, kAllow, sizeof(kAllow) / sizeof(kAllow[0]))) return 0;
  static const char* const kBan[] = {"never",   "no em",  "don't", "dont",    "do not",     "avoid",
                                     "stop",    "without", "not use", "ban", "remove",     "replace",
                                     "instead of", "no more", "drop", "no long dash", "not to use"};
  return containsAny(s, kBan, sizeof(kBan) / sizeof(kBan[0])) ? uint32_t(kPrefFilterNoDash) : 0;
}

uint32_t parsePrefId(const std::string& raw) {
  std::string s = collapseSpaces(raw);
  if (!s.empty() && (s[0] == 'p' || s[0] == 'P')) s.erase(0, 1);
  return toU32(s);
}

// ---- the store ---------------------------------------------------------------

void OwnerPrefs::begin(PrefsStoreIO* io) {
  io_ = io;
  items_.clear();
  seeded_ = listed_ = datedChecked_ = false;
  nextId_ = 1;
  std::string blob;
  existed_ = io_ && io_->load(blob);
  if (existed_) parse(blob);
}

size_t OwnerPrefs::parse(const std::string& blob) {
  items_.clear();
  seeded_ = listed_ = datedChecked_ = false;
  uint32_t next = 1, maxId = 0;
  size_t pos = 0;
  while (pos < blob.size()) {
    size_t nl = blob.find('\n', pos);
    if (nl == std::string::npos) nl = blob.size();
    std::string line = blob.substr(pos, nl - pos);
    pos = nl + 1;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.rfind(kHeader, 0) == 0) { parseHeader(line, seeded_, listed_, datedChecked_, next); continue; }
    PrefEntry e;
    if (!parseRuleLine(line, e) || knownIdOrKey(items_, e) || !fitsCaps(items_, e)) continue;
    maxId = std::max(maxId, e.id);
    items_.push_back(std::move(e));
  }
  nextId_ = std::max(next, maxId + 1);
  return items_.size();
}

std::string OwnerPrefs::serialize() const {
  return serializeState(items_, seeded_, listed_, nextId_, datedChecked_);
}

int OwnerPrefs::indexOf(uint32_t id) const {
  for (size_t i = 0; i < items_.size(); i++)
    if (items_[i].id == id) return (int)i;
  return -1;
}

int OwnerPrefs::indexOfKey(const std::string& key) const {
  for (size_t i = 0; i < items_.size(); i++) {
    // Lane POL2 review: a retired rule is not a duplicate. Matching one made
    // a re-stated rule a silent no-op with a false "already a standing rule"
    // while it stayed retired, and a replace could erase the active rule to
    // "keep" a retired one.
    if (items_[i].moved || items_[i].evicted) continue;
    if (prefKey(items_[i].text) == key) return (int)i;
  }
  return -1;
}

const PrefEntry* OwnerPrefs::find(uint32_t id) const {
  const int i = indexOf(id);
  return i < 0 ? nullptr : &items_[(size_t)i];
}

size_t OwnerPrefs::activeCount() const { return rulesOf(items_) - pendingOf(items_); }
size_t OwnerPrefs::pendingCount() const { return pendingOf(items_); }
size_t OwnerPrefs::movedCount() const { return movedOf(items_); }
size_t OwnerPrefs::evictedCount() const { return evictedOf(items_); }
size_t OwnerPrefs::activeBytes() const { return activeBytesOf(items_); }

PrefErr OwnerPrefs::checkRoom(const std::vector<PrefEntry>& next) const {
  if (rulesOf(next) > kPrefsMaxItems) return PrefErr::Full;
  if (pendingOf(next) > kPrefsPendingMax) return PrefErr::PendingFull;
  if (activeBytesOf(next) > kPrefsMaxBytes) return PrefErr::Full;
  return PrefErr::Ok;
}

PrefErr OwnerPrefs::commit(const std::vector<PrefEntry>& next, bool seeded, bool listed,
                           uint32_t nextId, bool dated) {
  if (!io_ || !io_->saveChecked(serializeState(next, seeded, listed, nextId, dated))) return PrefErr::PersistFailed;
  items_ = next;
  seeded_ = seeded;
  listed_ = listed;
  datedChecked_ = dated;
  nextId_ = nextId;
  existed_ = true;
  return PrefErr::Ok;
}

PrefErr OwnerPrefs::evictForRoom(std::vector<PrefEntry>& next, std::vector<PrefEntry>& evicted) {
  while (checkRoom(next) != PrefErr::Ok) {
    if (evictedOf(next) >= kPrefsEvictedMax) return PrefErr::Full;
    const int pick = evictionPick(next);
    if (pick < 0) return PrefErr::Full;   // nothing active left to retire
    next[(size_t)pick].evicted = true;
    evicted.push_back(next[(size_t)pick]);
  }
  return PrefErr::Ok;
}

PrefErr OwnerPrefs::addDuplicate(int dup, bool pending, std::string* idOut) {
  if (idOut) *idOut = items_[(size_t)dup].idStr();
  if (!items_[(size_t)dup].pending || pending) return PrefErr::Ok;
  return approve(items_[(size_t)dup].id);
}

std::vector<PrefEntry> OwnerPrefs::nextForAdd(const std::string& key, const PrefEntry& e) const {
  std::vector<PrefEntry> next;
  next.reserve(items_.size() + 1);
  for (const PrefEntry& k : items_)
    if (!(k.moved || k.evicted) || prefKey(k.text) != key) next.push_back(k);
  next.push_back(e);
  return next;
}

PrefErr OwnerPrefs::commitMakingRoom(std::vector<PrefEntry>& next, const PrefEntry& e,
                                      std::string* idOut, std::vector<PrefEntry>* evictedOut) {
  std::vector<PrefEntry> evicted;
  const PrefErr made = evictForRoom(next, evicted);
  if (made != PrefErr::Ok) return made;
  const PrefErr r = commit(next, seeded_, listed_, nextId_ + 1);
  if (r == PrefErr::Ok) {
    if (idOut) *idOut = e.idStr();
    if (evictedOut) *evictedOut = evicted;
  }
  return r;
}

PrefErr OwnerPrefs::add(const std::string& text, PrefOrigin origin, uint32_t nowHours, bool pending,
                        std::string* idOut, std::vector<PrefEntry>* evictedOut) {
  const std::string t = sanitizePrefText(text);
  if (t.empty()) return PrefErr::Empty;
  if (t.size() > kPrefItemMax) return PrefErr::TooLong;
  if (const PrefErr dated = datedRefusal(t); dated != PrefErr::Ok) return dated;
  const int dup = indexOfKey(prefKey(t));
  if (dup >= 0) return addDuplicate(dup, pending, idOut);
  PrefEntry e;
  e.id = nextId_;
  e.pending = pending;
  e.createdHours = nowHours;
  e.origin = origin;
  e.filters = filtersForRule(t);
  e.text = t;
  // Lane POL2 review: a retired rule the owner re-states comes back as this
  // fresh add, and its retired copy is redundant now (nextForAdd drops it).
  std::vector<PrefEntry> next = nextForAdd(prefKey(t), e);
  const PrefErr room = checkRoom(next);
  if (room == PrefErr::Ok) {
    const PrefErr r = commit(next, seeded_, listed_, nextId_ + 1);
    if (r == PrefErr::Ok && idOut) *idOut = e.idStr();
    return r;
  }
  // Lane POL2: an active add makes room instead of degrading to a refusal the
  // model would paper over with a memory write. A pending add never evicts.
  if (room != PrefErr::Full || pending) return room;
  return commitMakingRoom(next, e, idOut, evictedOut);
}

PrefErr OwnerPrefs::replace(uint32_t id, const std::string& text, PrefOrigin origin, uint32_t nowHours) {
  const int i = indexOf(id);
  if (i < 0) return PrefErr::NotFound;
  const std::string t = sanitizePrefText(text);
  if (t.empty()) return PrefErr::Empty;
  if (t.size() > kPrefItemMax) return PrefErr::TooLong;
  if (const PrefErr dated = datedRefusal(t); dated != PrefErr::Ok) return dated;
  std::vector<PrefEntry> next = items_;
  const int same = indexOfKey(prefKey(t));
  if (same >= 0 && same != i) {
    next.erase(next.begin() + i);   // it now says what another rule says: keep that one
  } else {
    PrefEntry& e = next[(size_t)i];
    e.text = t;
    e.filters = filtersForRule(t);
    e.origin = origin;
    e.createdHours = nowHours;
  }
  const PrefErr room = checkRoom(next);
  if (room != PrefErr::Ok) return room;
  return commit(next, seeded_, listed_, nextId_);
}

PrefErr OwnerPrefs::remove(uint32_t id) {
  const int i = indexOf(id);
  if (i < 0) return PrefErr::NotFound;
  std::vector<PrefEntry> next = items_;
  next.erase(next.begin() + i);
  return commit(next, seeded_, listed_, nextId_);
}

PrefErr OwnerPrefs::approve(uint32_t id) {
  const int i = indexOf(id);
  if (i < 0) return PrefErr::NotFound;
  if (!items_[(size_t)i].pending) return PrefErr::NotPending;
  std::vector<PrefEntry> next = items_;
  next[(size_t)i].pending = false;
  const PrefErr room = checkRoom(next);
  if (room != PrefErr::Ok) return room;
  return commit(next, seeded_, listed_, nextId_);
}

PrefErr OwnerPrefs::clear() { return commit({}, seeded_, listed_, nextId_); }

PrefErr OwnerPrefs::seed(const std::vector<std::string>& texts, uint32_t nowHours,
                         std::vector<std::string>* idsOut) {
  std::vector<PrefEntry> next = items_;
  uint32_t nextId = nextId_;
  std::vector<std::string> ids;
  for (const std::string& raw : texts) {
    PrefEntry e;
    e.text = cutAtWord(sanitizePrefText(raw), kPrefItemMax);
    if (e.text.empty() || e.text == "..." || datedKindOf(e.text) != DatedKind::None) continue;
    e.id = nextId;
    e.createdHours = nowHours;
    e.origin = PrefOrigin::Seed;
    e.filters = filtersForRule(e.text);
    if (knownIdOrKey(next, e) || !fitsCaps(next, e)) continue;
    next.push_back(e);
    ids.push_back(e.idStr());
    nextId++;
  }
  const PrefErr r = commit(next, /*seeded=*/true, /*listed=*/ids.empty(), nextId);
  if (r == PrefErr::Ok && idsOut) *idsOut = ids;
  return r;
}

PrefErr OwnerPrefs::markListed() { return commit(items_, seeded_, true, nextId_); }

PrefErr OwnerPrefs::moveDatedFacts(std::vector<PrefEntry>* moved) {
  std::vector<PrefEntry> next = items_;
  std::vector<PrefEntry> out;
  for (PrefEntry& e : next) {
    if (!isActive(e) || datedKindOf(e.text) == DatedKind::None || movedOf(next) >= kPrefsMovedMax) continue;
    e.moved = true;
    out.push_back(e);
  }
  const PrefErr r = commit(next, seeded_, listed_, nextId_, /*dated=*/true);
  if (r == PrefErr::Ok && moved) *moved = out;
  return r;
}

PrefErr OwnerPrefs::restore(uint32_t id) {
  const int i = indexOf(id);
  if (i < 0) return PrefErr::NotFound;
  if (!items_[(size_t)i].moved && !items_[(size_t)i].evicted) return PrefErr::NotMoved;
  std::vector<PrefEntry> next = items_;
  next[(size_t)i].moved = false;
  next[(size_t)i].evicted = false;
  const PrefErr room = checkRoom(next);
  if (room != PrefErr::Ok) return room;
  return commit(next, seeded_, listed_, nextId_);
}

std::string OwnerPrefs::renderBlock() const {
  std::string out;
  size_t textBytes = 0;
  for (const PrefEntry& e : items_) {
    if (!isActive(e)) continue;
    if (textBytes + e.text.size() > kPrefsMaxBytes) continue;   // whole lines only
    textBytes += e.text.size();
    if (!out.empty()) out += '\n';
    out += "- (" + e.idStr() + ") " + e.text;
  }
  return out;
}

uint32_t OwnerPrefs::activeFilters() const {
  uint32_t f = 0;
  for (const PrefEntry& e : items_)
    if (isActive(e)) f |= e.filters;
  return f;
}

// ---- who sees them, and the first-boot seed ------------------------------------

bool standingRulesApply(Role role) { return role == Role::Admin; }

namespace {

// A standing marker: the words that make a sentence a rule for every later time.
const char* const kStandingMarkers[] = {
    "always",          "never",         "from now on",     "every time",    "each time",
    "whenever",        "by default",    "default",         "defaults",      "unless",
    "otherwise",       "assume",        "at all times",    "going forward", "in every reply",
    "in all replies",  "stop using",    "no more",         "don't ever",    "do not ever",
    "standing rule",   "standing default",
};
// Behavior markers: about how the assistant replies, logs or reads the owner.
const char* const kStrongBehavior[] = {
    "reply",    "replies",   "respond",   "response", "responses", "answer",   "answers",
    "format",   "formatting", "call me",  "call him", "call her",  "address him", "address her",
    "address me", "refer to", "tone",     "concise",  "emoji",     "emojis",   "em dash",
    "em dashes", "em-dash",  "em-dashes", "dash",     "dashes",    "bullet",   "bullets",
    "bullet points", "language", "english", "assistant", "you",    "your",     "log",
    "logs",     "logging",   "logged",    "treat",    "interpret", "assume",   "count as",
    "weight",   "weights",   "units",     "metric",   "imperial",
    "remind me", "notify me",
};
// Weak behavior markers: count only in a request or an imperative ("Never use
// exclamation marks"), because "Roy never uses Uber" is a fact about him.
const char* const kWeakBehavior[] = {"use", "uses", "using", "write", "writes", "writing",
                                     "send", "sends", "message", "messages", "speak", "voice"};
// A request verb: with an output-style marker it is a rule even without "always".
const char* const kRequestVerbs[] = {"prefers", "prefer", "wants", "want", "would like", "asked",
                                     "likes", "like"};
const char* const kOutputStyle[] = {"reply",   "replies", "response", "responses", "answers",
                                    "format",  "tone",    "language", "english",   "emoji",
                                    "emojis",  "em dash", "em dashes", "dashes",   "bullet",
                                    "bullets", "concise", "brief",    "short",     "call me",
                                    "call him", "units",  "metric",   "imperial"};

template <size_t N>
bool anyOf(const std::string& s, const char* const (&list)[N]) {
  return words::anyPhrase(s, list);
}

bool startsWithStanding(const std::string& s) {
  static const char* const kLead[] = {"always ", "never ", "don't ", "do not ", "please ",
                                      "from now on", "stop ", "no more "};
  for (const char* p : kLead)
    if (s.rfind(p, 0) == 0) return true;
  return false;
}

bool isRule(const std::string& s, const std::string& dev) {
  const bool devNamed = !dev.empty() && hasPhrase(s, dev.c_str());
  if (anyOf(s, kStandingMarkers)) {
    if (anyOf(s, kStrongBehavior) || devNamed) return true;
    if (anyOf(s, kWeakBehavior) && (startsWithStanding(s) || anyOf(s, kRequestVerbs))) return true;
  }
  return anyOf(s, kRequestVerbs) && anyOf(s, kOutputStyle);
}

}  // namespace

namespace {

// ---- lane CTX: a dated one-off fact -------------------------------------------
const char* const kMonthWords[] = {"jan",      "feb",     "mar",      "apr",     "jun",      "jul",
                                   "aug",      "sep",     "sept",     "oct",     "nov",      "dec",
                                   "january",  "february", "march",   "april",   "june",     "july",
                                   "august",   "september", "october", "november", "december"};
// Day words date a fact only beside a past-tense or reported figure ("today was",
// "had", "weighed"): "show today's total after each entry" is a rule.
const char* const kDayWords[] = {"today", "yesterday", "tonight", "this morning", "this evening",
                                 "this afternoon", "last night", "earlier today"};
const char* const kReported[] = {"had",      "was",    "were",   "closed at", "came to", "weighed", "weigh-in",
                                 "provided", "logged", "slept",  "measured",  "total",   "totals"};
// A date that bounds a rule is not the date of a fact ("until 31 Dec, keep replies short").
const char* const kTimeLimited[] = {"until", "till", "through", "starting"};
// A recurring instruction is not a one-off fact, even with today in it.
const char* const kRecurring[] = {"every", "daily", "weekly", "each day", "each morning", "each evening",
                                  "after each"};
// An instruction to the assistant is a rule, whatever date or figure it names.
const char* const kImperativeLeads[] = {"show", "report", "keep", "give", "send", "tell", "remind", "use",
                                        "track", "count", "list", "answer", "reply", "write", "make",
                                        "ask", "log", "treat"};

bool allDigitsN(const std::string& s, size_t from, size_t n) {
  if (from + n > s.size()) return false;
  for (size_t i = from; i < from + n; i++)
    if (s[i] < '0' || s[i] > '9') return false;
  return true;
}

bool hasIsoDate(const std::string& s) {
  for (size_t i = 0; i + 10 <= s.size(); i++)
    if (allDigitsN(s, i, 4) && s[i + 4] == '-' && allDigitsN(s, i + 5, 2) && s[i + 7] == '-' &&
        allDigitsN(s, i + 8, 2))
      return true;
  return false;
}

std::vector<std::string> wordTokens(const std::string& s) {
  std::vector<std::string> tok(1);
  for (char c : s) {
    if (isWordChar(c)) tok.back() += c;
    else if (!tok.back().empty()) tok.emplace_back();
  }
  if (tok.back().empty()) tok.pop_back();
  return tok;
}

// "16", "21st": a day of the month.
bool isDayNumber(const std::string& t) {
  size_t d = 0;
  while (d < t.size() && t[d] >= '0' && t[d] <= '9') d++;
  if (d == 0 || d > 2) return false;
  const std::string rest = t.substr(d);
  const int n = std::atoi(t.substr(0, d).c_str());
  return n >= 1 && n <= 31 && (rest.empty() || rest == "st" || rest == "nd" || rest == "rd" || rest == "th");
}

bool isMonthWord(const std::string& t) {
  for (const char* m : kMonthWords)
    if (t == m) return true;
  return false;
}

// A day of the month next to a month name: "16 oct", "oct 16", "21st october".
// ("may" is left out: "8 may be skipped" is not a date.)
bool hasDayMonth(const std::string& s) {
  const std::vector<std::string> tok = wordTokens(s);
  for (size_t i = 0; i < tok.size(); i++) {
    if (!isMonthWord(tok[i])) continue;
    if ((i > 0 && isDayNumber(tok[i - 1])) || (i + 1 < tok.size() && isDayNumber(tok[i + 1]))) return true;
  }
  return false;
}

// Dated: a calendar date, or a day word beside a reported figure or event.
bool isDated(const std::string& s) {
  return hasIsoDate(s) || hasDayMonth(s) || (anyOf(s, kDayWords) && anyOf(s, kReported));
}

// A figure that is not part of a date: a token with a digit, after the YYYY-MM-DD dates are
// taken out, leaving the day of the month beside a month name ("16 oct") and the year after
// a month name ("31 december 2026", "oct 2026") aside.
bool isIsoDateAt(const std::string& s, size_t i) {
  return allDigitsN(s, i, 4) && s[i + 4] == '-' && allDigitsN(s, i + 5, 2) && s[i + 7] == '-' && allDigitsN(s, i + 8, 2);
}

bool monthAt(const std::vector<std::string>& tok, size_t i) { return i < tok.size() && isMonthWord(tok[i]); }

// Token i is part of a written date: a day of the month beside a month name, or a year after one.
bool partOfDate(const std::vector<std::string>& tok, size_t i) {
  const bool nearMonth = (i > 0 && monthAt(tok, i - 1)) || monthAt(tok, i + 1);
  if (isDayNumber(tok[i]) && nearMonth) return true;
  if (tok[i].size() != 4 || !allDigitsN(tok[i], 0, 4) || i == 0) return false;
  return monthAt(tok, i - 1) || (i > 1 && isDayNumber(tok[i - 1]) && monthAt(tok, i - 2));
}

bool hasFigure(const std::string& s) {
  std::string rest = s;
  for (size_t i = 0; i + 10 <= rest.size(); i++)
    if (isIsoDateAt(rest, i)) rest.replace(i, 10, " ");
  const std::vector<std::string> tok = wordTokens(rest);
  for (size_t i = 0; i < tok.size(); i++)
    if (tok[i].find_first_of("0123456789") != std::string::npos && !partOfDate(tok, i)) return true;
  return false;
}

bool startsImperative(const std::string& s) {
  const std::vector<std::string> tok = wordTokens(s);
  if (tok.empty()) return false;
  for (const char* v : kImperativeLeads)
    if (tok[0] == v) return true;
  return false;
}

}  // namespace

DatedKind datedKindOf(const std::string& text) {
  const std::string s = collapseSpaces(lowerAscii(sanitizePrefText(text)));
  if (!isDated(s) || startsImperative(s) || anyOf(s, kStandingMarkers) || anyOf(s, kRecurring) ||
      anyOf(s, kTimeLimited))
    return DatedKind::None;
  return hasFigure(s) ? DatedKind::Fact : DatedKind::None;
}

std::string prefAgeText(uint32_t createdHours, uint32_t nowHours) {
  if (createdHours < kClockValidHours || nowHours < kClockValidHours || createdHours > nowHours)
    return std::string();
  const uint32_t days = (nowHours - createdHours) / 24;
  if (days == 0) return "added today";
  return "added " + std::to_string(days) + (days == 1 ? " day ago" : " days ago");
}

bool looksLikeStandingRule(const std::string& text, const std::string& devName) {
  const std::string s = collapseSpaces(lowerAscii(sanitizePrefText(text)));
  return !s.empty() && isRule(s, lowerAscii(devName));
}

bool rememberRequest(const std::string& text) {
  // The curly apostrophe is what a phone keyboard types ("don't" with U+2019).
  static const char* const kKeep[] = {"remember", "don't forget", "don\xe2\x80\x99" "t forget", "do not forget"};
  return words::anyPhrase(words::lowerAscii(text), kKeep);
}

std::string renderMemoryRoutingHint(const std::string& text) {
  if (!rememberRequest(text)) return std::string();
  return "[MEMORY ROUTING] This message mentions remembering. An always/never rule the owner "
         "wants followed in every reply: save it as a standing rule now with prefs.edit (a full "
         "list is no refusal: the oldest rule retires to make room). A durable fact: mem_write "
         "now. Asked whether you remember something: search memory and the episodic log, save "
         "nothing.";
}

std::vector<std::string> pickSeedRules(const std::vector<SeedCandidate>& in, const std::string& devName) {
  std::vector<const SeedCandidate*> picked;
  for (const SeedCandidate& c : in) {
    const std::string s = lowerAscii(sanitizePrefText(c.text));
    if (datedKindOf(c.text) != DatedKind::None) continue;   // lane CTX: a dated fact is never a rule
    if (looksLikeStandingRule(c.text, devName)) picked.push_back(&c);
  }
  std::stable_sort(picked.begin(), picked.end(), [](const SeedCandidate* a, const SeedCandidate* b) {
    if (a->pinned != b->pinned) return a->pinned;
    if (a->importance != b->importance) return a->importance > b->importance;
    return a->createdHours > b->createdHours;
  });
  std::vector<std::string> out;
  std::vector<std::string> keys;
  for (const SeedCandidate* c : picked) {
    const std::string k = prefKey(c->text);
    if (k.empty() || std::find(keys.begin(), keys.end(), k) != keys.end()) continue;
    keys.push_back(k);
    out.push_back(c->text);
  }
  return out;
}

std::string seedListingText(const OwnerPrefs& p) {
  std::string lines;
  for (const PrefEntry& e : p.entries())
    if (!e.pending && e.origin == PrefOrigin::Seed) lines += "(" + e.idStr() + ") " + e.text + "\n";
  if (lines.empty()) return std::string();
  return "Standing rules found in earlier conversations. They now apply to every reply:\n" + lines +
         "To drop one, send /prefs rm and its id (for example /prefs rm p2), or use the device's "
         "web page. /prefs lists them all.";
}

// ---- lane POL2: a standing rule binds routines and wakeups ---------------------

// Only an asking/mentioning veto shape blocks a fire. A bare "don't" or
// "stop" is not one: "don't forget to check the shed roof" ASKS for the
// reminder, and "stop the door slamming" is a device wish, not a topic veto.
const char* const kStopMarkers[] = {
    "never ask",    "stop asking",   "don't ask",    "dont ask",      "do not ask",
    "never mention", "stop mentioning", "don't mention", "dont mention", "do not mention",
    "never bring up", "stop bringing up", "don't bring up", "dont bring up", "do not bring up",
    "never discuss", "stop discussing", "don't discuss", "dont discuss", "do not discuss",
    "never talk about", "stop talking about", "don't talk about", "dont talk about",
    "do not talk about", "no more"};

// The days a rule's veto applies on, by the rule's own words: "on workdays" /
// "on weekdays" narrow it to Monday-Friday, "on weekends" to Saturday and
// Sunday. The 2 Nov signal was exactly this shape: the 13:00 workday check-in
// was the annoyance and the owner's remedy was a weekend-only routine.
RuleDays ruleDaysOf(const std::string& rule) {
  const std::string r = collapseSpaces(lowerAscii(sanitizePrefText(rule)));
  if (r.find("workday") != std::string::npos || r.find("weekday") != std::string::npos)
    return RuleDays::Workdays;
  if (r.find("weekend") != std::string::npos) return RuleDays::Weekends;
  return RuleDays::Any;
}

bool ruleDaysMatch(RuleDays days, int dayOfWeek) {
  if (days == RuleDays::Weekends) return dayOfWeek == 0 || dayOfWeek == 6;
  return dayOfWeek >= 1 && dayOfWeek <= 5;   // Workdays
}

#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
// Lane E2-SAY1: a rule is about its topic, never about a word that most routines hold ("never ask about the car"). The
// question words, pronouns and auxiliaries among them ("don" and its like stand for "don't").
static std::vector<std::string> topicWords(const std::string& text) {
  static const char kSmall[] =
      " the and for not any all are was you her his its our out off can but also than same what how who whom whose why which "
      "where him she hers ours theirs their these those were did does being may might must shall don doesn didn isn anything "
      "nothing something everything thing things anyone someone everyone nobody one only too now today ";
  std::vector<std::string> subject = words::subjectWords(text);
  for (size_t i = subject.size(); i-- > 0;)
    if (std::strstr(kSmall, (" " + subject[i] + " ").c_str())) subject.erase(subject.begin() + (long)i);
  return subject;
}
// Small words alone before the tail: the topic is what follows "for" ("what I did for fun" is about fun).
static std::vector<std::string> topicOf(const std::string& veto, std::string whole) {
  std::vector<std::string> subject = topicWords(veto);
  if (!subject.empty() || words::subjectWords(veto).empty()) return subject;
  subject = topicWords(whole.erase(0, whole.find(" for ")));
  if (subject.size() > 1) subject.resize(1);
  return subject;
}
#endif

// The veto subject of a rule: the words its asking/mentioning marker governs.
// The marker must govern the subject (the veto is the words AFTER it), the
// "about" lead-in is part of the asking, and a prepositional tail narrows the
// topic to its head ("never discuss politics at work" vetoes politics, not
// every work routine). "" when the rule carries no veto shape.
std::vector<std::string> ruleVetoWords(const std::string& rule) {
  const std::string r = collapseSpaces(lowerAscii(sanitizePrefText(rule)));
  size_t at = std::string::npos;
  size_t markerLen = 0;
  for (const char* marker : kStopMarkers) {
    const size_t pos = r.find(marker);
    if (pos != std::string::npos && (at == std::string::npos || pos < at)) {
      at = pos;
      markerLen = strlen(marker);
    }
  }
  // Lane POL2 review: a bare "stop" is a veto only when the rule names the
  // days it applies on ("stop the train brief on workdays"). A day scope is
  // about when a routine may fire, which a device wish never carries; without
  // one a bare stop stays what it was: "stop the door slamming" is a wish.
  if (at == std::string::npos) {
    if (ruleDaysOf(rule) == RuleDays::Any) return {};
    const size_t pos = r.find("stop ");
    if (pos == std::string::npos) return {};
    at = pos;
    markerLen = 5;
  }
  std::string veto = r.substr(at + markerLen);
  for (const char* lead : {"about ", "to "})
    if (veto.compare(0, strlen(lead), lead) == 0) { veto.erase(0, strlen(lead)); break; }
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
  const std::string whole = veto;
#endif
  for (const char* tail : {" at ", " in ", " on ", " during ", " unless ", " when ",
                           " while ", " if ", " by ", " for ", " with ", " over ", " under "}) {
    const size_t p = veto.find(tail);
    if (p != std::string::npos) veto.resize(p);
  }
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
  return topicOf(veto, whole);
#else
  return words::subjectWords(veto);
#endif
}

StandingBlock standingBlocksFire(const std::vector<std::string>& activeRuleTexts,
                                 const std::string& loopPrompt,
                                 const std::string& loopName, int dayOfWeek) {
  StandingBlock out;
  std::vector<std::string> promptWords = words::subjectWords(loopPrompt);
  // The routine's name is part of its topic (a "Duolingo streak check" whose
  // prompt only says "check the streak" is still the Duolingo routine).
  for (const std::string& w : words::subjectWords(loopName))
    if (std::find(promptWords.begin(), promptWords.end(), w) == promptWords.end())
      promptWords.push_back(w);
  if (promptWords.empty()) return out;
  for (const std::string& rule : activeRuleTexts) {
    // A day-scoped veto binds only on the days it names. An unknown day (no
    // clock) keeps the rule blocking: the owner's quiet is never lost to a
    // missing clock.
    const RuleDays days = ruleDaysOf(rule);
    if (days != RuleDays::Any && dayOfWeek >= 0 && !ruleDaysMatch(days, dayOfWeek)) continue;
    for (const std::string& w : ruleVetoWords(rule)) {
      if (std::find(promptWords.begin(), promptWords.end(), w) != promptWords.end()) {
        out.blocked = true;
        out.rule = rule;
        return out;
      }
    }
  }
  return out;
}

}  // namespace orch
}  // namespace nimbus
