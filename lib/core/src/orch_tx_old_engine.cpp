// What engine 2 reads from the earlier engine at a chat's first start (tx/old_engine.h), lane
// E2-MIG. Read only: the episodic store is queried, the fold record and the rules are copies.
#include "nimbus/orch/tx/old_engine.h"

#include <ArduinoJson.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>

#include "nimbus/orch/blob_store.h"     // blobHashOf
#include "nimbus/orch/history_rows.h"   // kClockValidHours
#include "nimbus/orch/owner_prefs.h"    // OwnerPrefs::parse - the earlier engine's rules file (R5)
#include "nimbus/orch/tx/digest.h"       // parseSummary - the mirror's text (P5)

namespace nimbus {
namespace orch {
namespace tx {

uint64_t rowIdNumber(const std::string& id) {
  if (id.size() < 2 || id[0] != 'm') return 0;
  char* end = nullptr;
  const unsigned long long n = std::strtoull(id.c_str() + 1, &end, 16);
  return (end && *end == 0) ? (uint64_t)n : 0;
}

std::string rowIdString(uint64_t n) {
  char buf[24];
  std::snprintf(buf, sizeof(buf), "m%08llx", (unsigned long long)n);
  return buf;
}

bool hasTag(const std::string& tags, const char* tag) {
  const std::string want(tag);
  size_t start = 0;
  while (start <= tags.size()) {
    size_t comma = tags.find(',', start);
    if (comma == std::string::npos) comma = tags.size();
    if (tags.compare(start, comma - start, want) == 0 && comma - start == want.size()) return true;
    start = comma + 1;
  }
  return false;
}

namespace {

RowRole roleOf(const EpisodicMessage& m) {
  if (m.role == "tool" || m.kind == MsgKind::ToolOutput) return RowRole::Tool;
  if (m.role == "user") {
    switch (m.kind) {
      case MsgKind::Message:
      case MsgKind::Image:
      case MsgKind::File:
      case MsgKind::Audio:
      case MsgKind::Transcript: return RowRole::Owner;
      default: return RowRole::Other;
    }
  }
  if (m.role == "assistant" && m.kind == MsgKind::Message) return RowRole::Assistant;
  return RowRole::Other;
}

}  // namespace

DayRow dayRowOf(const EpisodicMessage& m) {
  DayRow r;
  r.id = rowIdNumber(m.id);
  r.t = m.tsHours >= kClockValidHours ? (uint64_t)m.tsHours * 3600u : 0;   // boot-relative hours: unknown
  r.role = roleOf(m);
  if (hasTag(m.tags, "ev:ntc")) r.role = RowRole::Other;   // E2-NTC1: a device notice's row is no one's words (the note is)
  r.photo = m.kind == MsgKind::Image;
  if (r.photo) r.photoFile = blobHashOf(m.blobPath);
  r.media = r.role == RowRole::Owner && m.kind != MsgKind::Message;
  // Telegram's rows ("sent:<epoch>" first) are left out: that note is served again until its turn ran, and it may be a forward.
  r.spoken = r.media && m.kind == MsgKind::Audio && !m.text.empty() && m.tags.compare(0, 5, "sent:") != 0;
  r.ours = hasTag(m.tags, kStoredTag);
  r.held = !r.ours && hasTag(m.tags, kHeldTag);
  r.outside = r.held && hasTag(m.tags, kOutsideTag);
  // harness conversation.h kClearBoundaryTag. E2-Z15 item 3: only the earlier engine's own /clear rows bound its
  // rows for engine 2's search and view (E2-CFIX2); engine 2's row (tagged e2) draws the web divider and stops
  // engine 1's history and a sub-agent's brief, which read the tags themselves.
  r.clearBoundary = !r.ours && hasTag(m.tags, "ev:clear");
  r.summed = !r.ours && hasTag(m.tags, kSummedTag);
  r.text = m.text;
  return r;
}

std::string engine2RowTags(const std::string& role, const std::string& tags) {
  const bool person = role == "user";
  if ((!person && role != "assistant") || hasTag(tags, kStoredTag) || hasTag(tags, kHeldTag)) return tags;
  return tags + (tags.empty() ? "" : ",") + (person ? kHeldTag : kStoredTag);
}

OldFold oldFoldOf(const ChatFold& f) {
  OldFold o;
  o.summary = f.summary;
  o.thru = rowIdNumber(f.thru);
  o.shift = rowIdNumber(f.softStart);
  o.foldEpoch = f.lastFoldEpoch;
  return o;
}

Status dropMirroredPointer(RowSource& rows, OldFold& fold, bool& dropped) {
  dropped = false;
  if (!fold.thru) return Status::success();
  std::vector<DayRow> page;
  bool end = false;
  const Status s = rows.read(fold.thru - 1, fold.thru, 1, page, end);
  if (!s.ok()) return s;
  if (page.empty() || page.front().id != fold.thru || !page.front().ours) return Status::success();
  fold.thru = 0;
  fold.shift = 0;
  dropped = true;
  return Status::success();
}

namespace {

// The whole record of `chatId` in a fold blob (its fields, the 0x1E end included); npos when none.
size_t recordOf(const std::string& blob, const std::string& chatId, size_t& len) {
  for (size_t at = 0, end; (end = blob.find('\x1E', at)) != std::string::npos; at = end + 1) {
    if (blob.compare(at, chatId.size(), chatId) == 0 && blob.size() > at + chatId.size() && blob[at + chatId.size()] == '\x1F') {
      len = end - at + 1;
      return at;
    }
  }
  return std::string::npos;
}

// The mirror's shape (orch_tx_digest.cpp mirrorRecord): counters 0, ";m" in the epoch field, and as
// its text engine 2's own cumulative summary (tx::parseSummary takes it: the earlier engine's
// summaries are prose with "N. " sections, which it refuses). The earlier engine's record right
// after its own fold has the same counters, so the text is what tells them apart.
bool mirrorShape(const std::string& rec) {
  std::vector<std::string> f;
  size_t at = 0;
  for (;;) {
    const size_t sep = rec.find('\x1F', at);
    if (sep == std::string::npos || f.size() == 7) break;
    f.push_back(rec.substr(at, sep - at));
    at = sep + 1;
  }
  if (f.size() < 7 || f[3].find(";m") == std::string::npos) return false;
  for (size_t i : {1u, 2u, 4u, 5u, 6u})
    if (f[i] != "0") return false;
  std::string text = rec.substr(at);
  if (!text.empty() && text.back() == '\x1E') text.pop_back();
  if (!text.empty() && text.back() != '\n') text += '\n';   // the mirror keeps whole lines without the last end
  Summary s;
  return parseSummary(text, s).ok() && !s.lines.empty();
}

}  // namespace

bool restoreFoldRecord(const std::string& blob, const std::string& copy, const std::string& chatId, std::string& out) {
  out.clear();
  size_t len = 0, copyLen = 0;
  const size_t at = recordOf(blob, chatId, len);
  if (chatId.empty() || at == std::string::npos || !mirrorShape(blob.substr(at, len))) return false;
  const size_t from = recordOf(copy, chatId, copyLen);
  if (from == std::string::npos) return false;   // never a record removed: nothing to put back
  out = blob.substr(0, at) + copy.substr(from, copyLen) + blob.substr(at + len);
  return true;
}

// ---- EpisodicRowSource ----------------------------------------------------------------------

namespace {

// One store page into `out`: oldest first, each row once, none past upTo. True when a row past
// upTo ended the read.
bool takeRows(const std::vector<EpisodicMessage>& rows, uint64_t after, uint64_t upTo, std::vector<DayRow>& out) {
  for (const EpisodicMessage& m : rows) {
    DayRow r = dayRowOf(m);
    if (r.id <= after || (!out.empty() && r.id <= out.back().id)) continue;
    if (upTo && r.id > upTo) return true;
    out.push_back(std::move(r));
  }
  return false;
}

// The forward query of one chat from `cursor`, cold scan on.
MsgQuery forwardQuery(const std::string& sid, const std::string& cursor, size_t limit) {
  MsgQuery q;
  q.sessionId = sid;
  q.coldScan = true;
  q.after = cursor;
  q.limit = (int)limit;
  q.nameIndexSpans = true;   // lane E2-Z75 round 2: engine 2's reads name a failed indexed block
  return q;
}

// The newest row taken, else the read's start.
uint64_t newestOf(const std::vector<DayRow>& out, uint64_t after) { return out.empty() ? after : out.back().id; }

// The cursor after a page: the store's token, else the newest row id taken.
std::string nextCursor(const EpiQueryInfo& info, uint64_t newest) {
  return info.nextAfter.empty() ? rowIdString(newest) : info.nextAfter;
}

}  // namespace

// Lane E2-Z46: a photo row the photo intake wrote without "e2" (before the turn ran) is engine 2's when the next row
// of the chat that is not such a row is engine 2's (its answer, its stored message). An earlier-engine photo is
// followed by that engine's own untagged rows, a held message by its held (before E2-ALB1: untagged) text row.
// E2-ALB1: a file's and a voice note's row alike. Of a held message the photo rows are imported with it; a file's label
// is in the message's own row already. What he spoke into the microphone is too, but only once its turn ran: that row is
// stored when he speaks and its message waits in memory (src/main.cpp sendTurn), so it is held until markSpoken finds
// that message, and comes in once when there is none.
bool EpisodicRowSource::undecidedMedia(const DayRow& r) { return r.media && !r.ours; }

void EpisodicRowSource::decide(DayRow& r, const Decider& by) {
  r.ours = !r.spoken && (by.ours || (by.held && !r.photo));
  r.held = !r.ours && (r.held || by.ours || by.held);
}

namespace {

// The microphone's message is cut at 4,000 B with "[re: <session>] " before it: the bytes compared end below that.
constexpr size_t kSpokenCompare = 3900;

// `message` holds a voice note's words on lines of their own: alone, after "[re: <session>] ", or as one message of a
// turn that has more (orch_msg_batch.cpp render). A later message that only contains them ("ok") is another message.
bool holdsSpoken(const std::string& message, const std::string& words) {
  const size_t n = std::min(words.size(), kSpokenCompare);
  for (size_t at = 0; (at = message.find(words.data(), at, n)) != std::string::npos; ++at) {
    const size_t end = at + n;
    const bool starts = at == 0 || message[at - 1] == '\n' || (at > 1 && message[at - 2] == ']');
    if (starts && (n < words.size() || end == message.size() || message[end] == '\n')) return true;
  }
  return false;
}

// `r` is the person's message that has the words of the voice note's row `note`.
bool messageOf(const DayRow& note, const DayRow& r) {
  return r.role == RowRole::Owner && !r.media && holdsSpoken(r.text, note.text);
}

}  // namespace

void EpisodicRowSource::markSpoken(std::vector<DayRow>& out) {
  for (size_t i = 0; i < out.size(); ++i) {
    DayRow& note = out[i];
    if (!note.spoken || !note.held) continue;
    size_t j = i + 1;
    while (j < out.size() && !messageOf(note, out[j])) ++j;
    Decider by;
    if (j == out.size() && !followerOf(out.back().id, &note, by)) continue;
    note.ours = true;
    note.held = false;
  }
}

bool EpisodicRowSource::followerOf(uint64_t id, const DayRow* note, Decider& by) {
  std::string cursor = rowIdString(id);
  for (uint32_t n = 0; n < kFollowQueries; ++n) {
    EpiQueryInfo info;
    const std::vector<EpisodicMessage> rows = query_(forwardQuery(sid_, cursor, kFollowPage), info);
    ++queries_;
    uint64_t last = id;
    for (const EpisodicMessage& m : rows) {
      const DayRow r = dayRowOf(m);
      if (r.id <= last) continue;
      last = r.id;
      if (note ? !messageOf(*note, r) : undecidedMedia(r)) continue;
      by = Decider{r.ours, r.held};
      return true;
    }
    if (rows.empty() || !info.newerExists || last == id) return false;
    cursor = info.nextAfter.empty() || info.cursorStale ? rowIdString(last) : info.nextAfter;
    id = last;
  }
  return false;
}

void EpisodicRowSource::markMedia(std::vector<DayRow>& out) {
  if (out.empty()) return;
  Decider by;
  if (undecidedMedia(out.back())) (void)followerOf(out.back().id, nullptr, by);
  for (size_t i = out.size(); i-- > 0;) {
    if (undecidedMedia(out[i])) decide(out[i], by);
    else by = Decider{out[i].ours, out[i].held};
  }
  markSpoken(out);
}

Status EpisodicRowSource::read(uint64_t after, uint64_t upTo, size_t max, std::vector<DayRow>& out, bool& end) {
  out.clear();
  end = false;
  if (!max) return Status::success();
  // A read that goes on where the previous one stopped continues from the store's own token (a
  // cold byte cursor); any other start is the row id.
  const bool goesOn = after && after == lastServed_ && !resume_.empty();
  if (!goesOn) gapPending_ = false;
  std::string cursor = goesOn ? resume_ : rowIdString(after);
  for (uint32_t n = 0; n < kMaxQueriesPerRead && !end && out.size() < max; ++n) cursor = page(cursor, after, upTo, max, out, end);
  if (!end && out.empty()) return Status::fail(Err::Io, "tx::EpisodicRowSource::read");
  markMedia(out);   // lane E2-Z46
  lastServed_ = newestOf(out, after);
  resume_ = end ? std::string() : cursor;
  return Status::success();
}

std::string EpisodicRowSource::page(const std::string& cursor, uint64_t after, uint64_t upTo, size_t max,
                                    std::vector<DayRow>& out, bool& end) {
  EpiQueryInfo info;
  const std::vector<EpisodicMessage> rows = query_(forwardQuery(sid_, cursor, max - out.size()), info);
  ++queries_;
  if (pastBound(info, rows, upTo)) info.unreadable.clear();   // round 2 (record-bound:2): not this read's to name
  if (!info.unreadable.empty()) unreadable_.push_back(info.unreadable);
  // A stale byte cursor names a region that is gone: the row id again.
  if (info.cursorStale) return rowIdString(newestOf(out, after));
  const size_t was = out.size();
  end = takeRows(rows, after, upTo, out) || !info.newerExists;
  markGap(info, rows, out, was);
  return nextCursor(info, newestOf(out, after));
}

// Lane E2-Z75 round 2 (record-bound:2): a span the store met past the read's bound (a row past it comes before the
// span) lies in rows the read does not want (engine 2's own past the earlier engine's newest row): never named.
bool EpisodicRowSource::pastBound(const EpiQueryInfo& info, const std::vector<EpisodicMessage>& rows, uint64_t upTo) {
  if (!upTo || info.unreadable.empty()) return false;
  for (size_t i = 0; i < rows.size() && i < info.unreadableAt; ++i)
    if (rowIdNumber(rows[i].id) > upTo) return true;
  return false;
}

void EpisodicRowSource::markGap(const EpiQueryInfo& info, const std::vector<EpisodicMessage>& rows,
                                std::vector<DayRow>& out, size_t was) {
  if (!info.unreadable.empty()) {
    gapPending_ = true;
    gapId_ = info.unreadableAt < rows.size() ? dayRowOf(rows[info.unreadableAt]).id : UINT64_MAX;
  }
  for (size_t i = was; gapPending_ && i < out.size(); ++i)
    if (out[i].id >= gapId_) out[i].gapBefore = true, gapPending_ = false;
  if (gapPending_ && gapId_ == UINT64_MAX) gapId_ = 0;   // the next page's first row is the one after it
}

Status EpisodicRowSource::newest(uint64_t& id) {
  id = 0;
  // Lane E2-Z48: a trailing run of a person's media rows has no deciding row after it yet (the photo turn's own
  // intake, before its "e2" row): the newest row accounted for stays below it, so the next start decides those rows.
  // Lane E2-Z56: only once engine 2 has run in this chat (a row here is engine 2's, by either of its tags): a store
  // the earlier engine left, ending in a photo it never answered, has none, and its first import takes the photo.
  std::map<uint64_t, bool> seen;   // id -> an undecided media row
  bool engine2Ran = false;
  const auto note = [&seen, &engine2Ran](const EpisodicMessage& m) {
    const DayRow r = dayRowOf(m);
    seen[r.id] = undecidedMedia(r);
    engine2Ran = engine2Ran || r.ours || r.held;
  };
  // The store's newest-first page is a starting point only: after a restart its RAM ring is in
  // arrival order, not id order (rows stored before the clock was set come back out of place), so
  // the forward query then walks from the largest id seen to the real end.
  {
    MsgQuery q;
    q.sessionId = sid_;
    q.limit = (int)kRowPage;
    EpiQueryInfo info;
    for (const EpisodicMessage& m : query_(q, info)) {
      id = std::max(id, rowIdNumber(m.id));
      note(m);
    }
    ++queries_;
  }
  std::string cursor = rowIdString(id);
  for (uint32_t n = 0; n < kMaxQueriesPerRead; ++n) {
    EpiQueryInfo info;
    const std::vector<EpisodicMessage> rows = query_(forwardQuery(sid_, cursor, kRowPage), info);
    ++queries_;
    if (info.cursorStale) {
      cursor = rowIdString(id);
      continue;
    }
    for (const EpisodicMessage& m : rows) {
      id = std::max(id, rowIdNumber(m.id));
      note(m);
    }
    if (!info.newerExists) {
      for (auto it = seen.rbegin(); engine2Ran && it != seen.rend() && it->second && it->first == id; ++it)
        id = std::next(it) == seen.rend() ? it->first - 1 : std::next(it)->first;
      return Status::success();
    }
    cursor = nextCursor(info, id);
  }
  return Status::fail(Err::Io, "tx::EpisodicRowSource::newest");
}

// ---- the standing rules ---------------------------------------------------------------------

namespace {

uint32_t fnv1a(const std::string& s) {
  uint32_t h = 2166136261u;
  for (unsigned char c : s) {
    h ^= c;
    h *= 16777619u;
  }
  return h;
}

std::map<uint32_t, uint32_t> parseMarker(const std::string& marker) {
  std::map<uint32_t, uint32_t> m;
  size_t start = 0;
  while (start < marker.size()) {
    size_t nl = marker.find('\n', start);
    if (nl == std::string::npos) nl = marker.size();
    const std::string line = marker.substr(start, nl - start);
    start = nl + 1;
    unsigned id = 0, h = 0;
    if (std::sscanf(line.c_str(), "p%u %x", &id, &h) == 2 && id) m[(uint32_t)id] = (uint32_t)h;
  }
  return m;
}

// The owner's notes by key (pinned and unpinned): the value each holds.
// Key to value over both shelves; `more`: the unpinned ones.
std::map<std::string, std::string> notesByKey(notes::Notebook& nb, const Principal& owner, std::vector<notes::Note>& more) {
  std::map<std::string, std::string> out;
  const std::string block = nb.pinnedBlock(owner);
  size_t start = 0;
  while (start < block.size()) {
    size_t nl = block.find('\n', start);
    if (nl == std::string::npos) nl = block.size();
    notes::Note n;
    if (notes::parseLine(block.substr(start, nl - start), n)) out[n.key] = n.value;
    start = nl + 1;
  }
  (void)nb.unpinned(owner, more);   // refused: none
  for (const notes::Note& n : more) out[n.key] = n.value;
  return out;
}

bool setRule(notes::Notebook& nb, const Principal& owner, const std::string& key, const std::string& text,
             RulesImportOutcome& out) {
  bool pinned = false;
  const ToolResult r = nb.addRule(notes::Note{key, text, notes::Kind::Rule}, owner, out.moved, pinned);
  if (!pinned) ++(r.success || r.code == notes::kCodeNoRoom ? out.unseen : out.unsaved);   // E2-SAY1
  if (r.success) return true;
  ++out.refused;
  if (out.firstError.empty()) out.firstError = key + ": " + r.error;
  return false;
}

bool removeRule(notes::Notebook& nb, const Principal& owner, const std::string& key, RulesImportOutcome& out) {
  const ToolResult r = nb.dropRule(key, owner);
  if (r.success) return true;
  ++out.refused;
  if (out.firstError.empty()) out.firstError = key + ": " + r.error;
  return false;
}

// P6: the copied rules that are no longer active. A note leaves with its record, edited or not: nothing else removes it
// (E2-SAY1), and words that were not the rule's are handed back (`gone`); a note already gone keeps the record (never put back).
void reconcileRemoved(const std::vector<OldRule>& rules, std::map<uint32_t, uint32_t>& copied,
                      const std::map<std::string, std::string>& have, notes::Notebook& nb, const Principal& owner,
                      RulesImportOutcome& out) {
  for (auto it = copied.begin(); it != copied.end();) {
    const uint32_t id = it->first;
    const bool active = std::any_of(rules.begin(), rules.end(), [id](const OldRule& r) { return r.id == id; });
    const auto note = have.find(ruleNoteKey(id));
    if (active || note == have.end() || !removeRule(nb, owner, note->first, out)) {
      ++it;
      continue;
    }
    ++out.removed;
    if (fnv1a(note->second) != it->second) out.gone.push_back(notes::Note{note->first, note->second, notes::Kind::Rule});
    it = copied.erase(it);
  }
}

// E2-SAY1: the notes under a rule's key that are no copy of a rule get an ordinary key, as long as their own: "note-p6", or the
// next letter that is free.
void renameStray(const std::map<uint32_t, uint32_t>& copied, const std::map<std::string, std::string>& have,
                 notes::Notebook& nb, const Principal& owner) {
  for (const auto& note : have) {
    const std::string id = notes::importedRuleId(note.first);
    if (id.empty() || copied.count((uint32_t)std::strtoul(id.c_str() + 1, nullptr, 10))) continue;
    std::string to = "note-" + id;
    while (have.count(to) && to[5] < 'z') ++to[5];
    if (!have.count(to)) (void)nb.dropRule(note.first, owner, &to);
  }
}

}  // namespace

std::string ruleNoteKey(uint32_t id) { return "rule-p" + std::to_string(id); }

namespace {
// E2-SAY1: whether an earlier copy left this rule, word for word, among the unpinned notes.
bool leftUnpinned(const std::vector<notes::Note>& loose, const std::string& key, const std::string& text) {
  for (const notes::Note& n : loose)
    if (n.key == key && n.value == text) return true;
  return false;
}

// Whether the rule goes into its note now. One that was never copied (no `was`) takes its key, whatever stands there. One the
// earlier engine changed is followed only where engine 2 left the copy alone.
bool takesNote(const std::string* note, const uint32_t* was, const std::string& text) {
  if (!was) return !note || *note != text;
  return *was != fnv1a(text) && note && fnv1a(*note) == *was;
}
}  // namespace

void importRules(const std::vector<OldRule>& rules, const std::string& marker, notes::Notebook& nb,
                 const Principal& owner, std::string& markerOut, RulesImportOutcome& out) {
  out = RulesImportOutcome{};
  std::map<uint32_t, uint32_t> copied = parseMarker(marker);
  std::vector<notes::Note> loose;
  const std::map<std::string, std::string> have = notesByKey(nb, owner, loose);
  for (const OldRule& rule : rules) {
    if (!rule.id) continue;
    const std::string key = ruleNoteKey(rule.id);
    const auto at = have.find(key);
    const auto old = copied.find(rule.id);
    const std::string* note = at == have.end() ? nullptr : &at->second;
    const bool fresh = old == copied.end(), takes = takesNote(note, fresh ? nullptr : &old->second, rule.text);
    if ((takes || leftUnpinned(loose, key, rule.text)) && !setRule(nb, owner, key, rule.text, out)) continue;
    if (takes && fresh && note) out.replaced.push_back(notes::Note{key, *note, notes::Kind::Rule});
    ++(!takes ? out.kept : fresh ? out.added : out.updated);
    copied[rule.id] = fnv1a(rule.text);
  }
  renameStray(copied, have, nb, owner);
  reconcileRemoved(rules, copied, have, nb, owner, out);
  markerOut.clear();
  for (const auto& kv : copied) {
    char line[32];
    std::snprintf(line, sizeof(line), "p%u %08x\n", (unsigned)kv.first, (unsigned)kv.second);
    markerOut += line;
  }
}

bool restoreFoldRecordFrom(const std::string& blob, size_t fileSize, const std::string& copy, const std::string& chatId,
                           std::string& out) {
  out.clear();
  return blob.size() == fileSize && restoreFoldRecord(blob, copy, chatId, out);
}

namespace {
bool isActiveEntry(const PrefEntry& e) { return !e.pending && !e.moved && !e.evicted; }
}  // namespace

RulesRead oldRulesFrom(const std::string& blob, size_t fileSize) {
  // Lane E2-FIX5 (L3): whole is the file's shape: every line that is not empty and not a '#' line is a
  // well-formed rule. The active rules are parsed alone, so a retired or moved rule of the same wording
  // (the parser keeps one key once) never hides an active one.
  RulesRead r;
  std::string active;
  bool shaped = true;
  for (size_t pos = 0; pos < blob.size();) {
    size_t nl = blob.find('\n', pos);
    if (nl == std::string::npos) nl = blob.size();
    std::string line = blob.substr(pos, nl - pos);
    pos = nl + 1;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line[0] == '#') continue;
    OwnerPrefs one;   // the store's own parser over this line alone: one entry when it is well formed
    if (one.parse(line) != 1) shaped = false;
    else if (isActiveEntry(one.entries()[0])) active.append(line).push_back('\n');
  }
  OwnerPrefs p;
  p.parse(active);
  for (const PrefEntry& e : p.entries()) r.rules.push_back(OldRule{e.id, e.text});   // every one is active
  r.whole = shaped && blob.size() == fileSize && fileSize <= kPrefsFileMax;
  return r;
}

void importRules(const RulesRead& read, const std::string& marker, notes::Notebook& nb, const Principal& owner,
                 std::string& markerOut, RulesImportOutcome& out) {
  if (read.whole) return importRules(read.rules, marker, nb, owner, markerOut, out);
  out = RulesImportOutcome{};   // R5: cannot read is never "gone", nor "changed"
  markerOut = marker;
}

}  // namespace tx
}  // namespace orch
}  // namespace nimbus
