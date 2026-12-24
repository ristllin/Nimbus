// tg_archive - the engine: writes inbound updates, outbound messages and media
// files to the card through the Fs seam, keeps the download queue, applies the
// stranger budgets, and runs the storage-pressure pass. Pure policy lives in
// tg_archive.cpp.
#include <ArduinoJson.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

#include "nimbus/net/tg_dup_guard.h"   // dupHash: the same chat key as the duplicate guard
#include "nimbus/tg_archive.h"

namespace nimbus {
namespace tgarc {

using ArduinoJson::JsonDocument;

namespace {

constexpr int64_t kPlausibleClock = 1577836800LL;   // 2020-01-01: the device clock is set
constexpr size_t kCopySlice = 4096;
constexpr size_t kSeqCacheMax = 8;
constexpr size_t kSeenRing = 64;   // updates remembered per boot (over six full pages)
constexpr const char* kNoChat = "0";   // updates with no chat, and stranger overflow rows
// FAT gives every file whole clusters (16-32 KB on a 16-32 GB card); counting a file
// as 32 KB at least over-estimates what deleting it frees, so the pressure pass stops
// early and the next pass removes more, rather than deleting far more than needed.
constexpr uint64_t kClusterEstimate = 32 * 1024;

uint64_t onCard(uint64_t size) {
  const uint64_t clusters = size ? (size + kClusterEstimate - 1) / kClusterEstimate : 1;
  return clusters * kClusterEstimate;
}

// Every JSON document the engine builds rides this allocator when one is set (the
// device routes it to PSRAM, so even the small strings stay off internal SRAM).
ArduinoJson::Allocator* g_alloc = nullptr;
JsonDocument newDoc() { return g_alloc ? JsonDocument(g_alloc) : JsonDocument(); }

std::string toJson(const JsonDocument& doc) {
  std::string s;
  serializeJson(doc, s);
  return escapeControls(s);
}

std::string baseOf(const std::string& name) {
  const size_t dot = name.find('.');
  return dot == std::string::npos ? name : name.substr(0, dot);
}

std::string jobName(const Job& j) { return j.base + "." + j.ext; }

std::string inRow(const InMeta& m, const std::string& rawName, const std::string& fileName,
                  const std::string& st) {
  JsonDocument d = newDoc();
  d["v"] = 1;
  d["dir"] = "in";
  d["u"] = (long long)m.updateId;
  d["upd"] = m.updateType;
  d["chat"] = m.chat;
  if (!m.from.empty()) d["from"] = m.from;
  if (!m.fromId.empty()) d["fromId"] = m.fromId;
  if (m.messageId) d["mid"] = (long long)m.messageId;
  d["date"] = (long long)m.date;
  if (!m.mediaGroupId.empty()) d["mg"] = m.mediaGroupId;
  if (m.edited) d["edited"] = true;
  d["kind"] = contentInfo(m.content).name;
  if (!rawName.empty()) d["raw"] = rawName;
  if (!fileName.empty()) d["file"] = fileName;
  if (m.hasMedia) {
    d["fid"] = m.media.fileId;
    if (m.media.size) d["size"] = (unsigned long long)m.media.size;
  }
  d["st"] = st;
  return toJson(d);
}

// One media status line. `turnCopy`: it is about the turn's smaller copy, not the
// full-size file (the item is on the card, the full size is still due).
std::string eventRow(const std::string& ref, const std::string& file, const char* st,
                     uint64_t bytes, const std::string& err, bool turnCopy = false) {
  JsonDocument d = newDoc();
  d["v"] = 1;
  d["ev"] = "media";
  d["ref"] = ref;
  d["file"] = file;
  d["st"] = st;
  d["bytes"] = (unsigned long long)bytes;
  if (turnCopy) d["copy"] = "turn";
  if (!err.empty()) d["err"] = err;
  return toJson(d);
}

// The outbound record: the shape of a Telegram message, plus where it came from.
// The caller adds "text", or "caption" and the file fields.
void outItem(JsonDocument& d, const std::string& chat, uint32_t seq, int64_t epoch,
             const std::string& origin) {
  d["out"] = true;
  d["seq"] = seq;
  d["chat"]["id"] = (long long)std::strtoll(chat.c_str(), nullptr, 10);
  d["date"] = (long long)epoch;
  d["origin"] = origin;
}

struct OutRowArgs {
  std::string chat;
  uint32_t    seq = 0;
  int64_t     epoch = 0;
  std::string origin, kind, raw, file, st;
  uint64_t    bytes = 0;
};

std::string outRow(const OutRowArgs& a) {
  JsonDocument d = newDoc();
  d["v"] = 1;
  d["dir"] = "out";
  d["s"] = a.seq;
  d["chat"] = a.chat;
  d["date"] = (long long)a.epoch;
  d["origin"] = a.origin;
  d["kind"] = a.kind;
  d["raw"] = a.raw;
  if (!a.file.empty()) d["file"] = a.file;
  d["bytes"] = (unsigned long long)a.bytes;
  d["st"] = a.st;
  return toJson(d);
}

// The extension of an outbound file: its own when plain (a PNG stays a PNG), else
// by send kind.
std::string outExt(const std::string& kind, const std::string& srcPath) {
  Media m;
  m.type = Content::Document;
  m.fileName = srcPath.substr(srcPath.find_last_of('/') + 1);
  if (kind == "photo") m.mime = "image/jpeg";
  else if (kind == "voice") m.mime = "audio/ogg";
  else if (kind == "audio") m.mime = "audio/mpeg";
  return mediaExt(m);
}

}  // namespace

std::string escapeControls(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    if (c >= 0x20) {
      out.push_back((char)c);
      continue;
    }
    char b[8];
    std::snprintf(b, sizeof b, "\\u%04x", c);
    out += b;
  }
  return out;
}

// ---- small-file helpers -------------------------------------------------------

void setJsonAllocator(ArduinoJson::Allocator* alloc) { g_alloc = alloc; }
ArduinoJson::Allocator* jsonAllocator() { return g_alloc; }

void Archive::setRedactions(std::vector<std::string> secrets) {
  redact_.clear();
  for (std::string& s : secrets)
    if (s.size() >= 8 && std::find(redact_.begin(), redact_.end(), s) == redact_.end())
      redact_.push_back(std::move(s));
}

std::string Archive::scrub(const std::string& in) const {
  std::string s = in;
  for (const std::string& secret : redact_)
    for (size_t at = s.find(secret); at != std::string::npos; at = s.find(secret, at))
      s.replace(at, secret.size(), "[redacted]");
  return s;
}

// Every record goes through one of the two writers below, so nothing reaches the
// card unscrubbed.
bool Archive::writeSmallAtomic(const std::string& path, const std::string& bytes) {
  const std::string tmp = path + ".tmp";
  const std::string clean = scrub(bytes);
  std::unique_ptr<Writer> w = fs_.openWrite(tmp, false);
  bool ok = w && w->write((const uint8_t*)clean.data(), clean.size());
  ok = w && w->close() && ok;
  if (ok) ok = fs_.rename(tmp, path);
  if (!ok) fs_.remove(tmp);
  return ok;
}

bool Archive::appendLine(const std::string& path, const std::string& line) {
  std::unique_ptr<Writer> w = fs_.openWrite(path, true);
  if (!w) return false;
  const std::string l = scrub(line) + "\n";
  const bool ok = w->write((const uint8_t*)l.data(), l.size());
  return w->close() && ok;
}

namespace {

// Lines of a file to `fn` until it returns true. 1: stopped there, 0: read to the end,
// -1: the file could not be opened. Lines over 16 KB are skipped.
int streamLines(Fs& fs, const std::string& path, const std::function<bool(const std::string&)>& fn) {
  std::unique_ptr<Reader> r = fs.openRead(path);
  if (!r) return -1;
  std::string line;
  bool skipping = false;
  uint8_t buf[512];
  for (int n = r->read(buf, sizeof buf); n > 0; n = r->read(buf, sizeof buf)) {
    for (int i = 0; i < n; ++i) {
      const char c = (char)buf[i];
      if (c == '\n') {
        if (!skipping && !line.empty() && fn(line)) return 1;
        line.clear();
        skipping = false;
      } else if (!skipping) {
        line.push_back(c);
        if (line.size() > 16384) { line.clear(); skipping = true; }
      }
    }
  }
  return (!skipping && !line.empty() && fn(line)) ? 1 : 0;
}

}  // namespace

bool forEachLineUntil(Fs& fs, const std::string& path, const std::function<bool(const std::string&)>& fn) {
  return streamLines(fs, path, fn) == 1;
}

bool forEachLine(Fs& fs, const std::string& path,
                 const std::function<void(const std::string&)>& fn) {
  return streamLines(fs, path, [&](const std::string& l) {
           fn(l);
           return false;
         }) >= 0;
}

bool Archive::indexHas(const std::string& indexPath, const std::string& needle) {
  return forEachLineUntil(fs_, indexPath,
                          [&](const std::string& l) { return l.find(needle) != std::string::npos; });
}

bool Archive::seenThisBoot(uint32_t chat, int64_t id) const {
  for (const SeenId& s : seen_)
    if (s.chat == chat && s.id == id) return true;
  return false;
}

void Archive::noteSeen(uint32_t chat, int64_t id) {
  if (seenThisBoot(chat, id)) return;
  if (seen_.size() < kSeenRing) {
    seen_.push_back({chat, id});
    return;
  }
  seen_[seenHead_] = {chat, id};
  seenHead_ = (seenHead_ + 1) % kSeenRing;
}

// ---- inbound ----------------------------------------------------------------

int Archive::captureInboundPage(const char* body, size_t len, const Now& now) {
  std::vector<Span> spans;
  splitResult(body, len, spans);
  if (!spans.empty()) misses_ = 0;   // Telegram is there
  int added = 0;
  for (const Span& s : spans)
    if (archiveOneUpdate(body + s.off, s.len, now)) ++added;
  return added;
}

bool Archive::archiveOneUpdate(const char* raw, size_t len, const Now& now) {
  InMeta m;
  if (!parseUpdateMeta(raw, len, m)) { ++stats_.writeErrors; return false; }
  if (m.date > lastServerEpoch_) {
    lastServerEpoch_ = m.date;
    lastServerMs_ = now.ms;
  }
  // An update with no chat still is archived, under "0" (no real chat has that id),
  // within the stranger budgets: anyone can cause one.
  const std::string chat = validChatDir(m.chat) ? m.chat : kNoChat;
  const uint32_t chatKey = nimbus::net::dupHash(chat);
  if (seenThisBoot(chatKey, m.updateId)) {   // written or verified this boot: no card read
    ++stats_.dupes;
    return false;
  }
  const bool stranger = chat == kNoChat || (trust_ && trust_(chat) == Trust::Stranger);
  curTrust_ = stranger ? Trust::Stranger : Trust::Allowed;
  const std::string day = dayFromEpoch(m.date);
  const std::string base = inBase(m.updateId);
  const std::string rawPath = itemPath(chat, day, base + ".json");
  if (fs_.exists(rawPath)) {
    replayed(m, chat, day, base);
    noteSeen(chatKey, m.updateId);
    return false;
  }
  if (stranger && !strangerAdmitted(m, chat, day, len)) return false;
  fs_.mkdirs(dayDirPath(chat, day));
  if (!writeSmallAtomic(rawPath, std::string(raw, len))) { ++stats_.writeErrors; return false; }
  const uint32_t errs = stats_.writeErrors;
  writeInRow(m, chat, day, base);
  if (stats_.writeErrors == errs) noteSeen(chatKey, m.updateId);   // a lost line is repaired on replay
  ++stats_.inItems;
  return true;
}

// A stranger's update within its budgets (true), or the reason it is not written:
// a replay already recorded as over the limit, a spent budget, the folder cap.
bool Archive::strangerAdmitted(const InMeta& m, const std::string& chat, const std::string& day, size_t len) {
  if (strangerOverflowSeen(chat, day, m.updateId)) {
    ++stats_.dupes;   // a replay of an update already recorded as over the limit
    return false;
  }
  const Admit a = admitStranger(chat, day, len);
  if (a == Admit::No) {
    ++stats_.strangerSkipped;
    return false;
  }
  if (a == Admit::Overflow) {
    writeOverflowRow(m, day);
    return false;
  }
  return true;
}

// A replay of an update already on the card: nothing new is written. A crash between
// the raw write and its index line leaves the line missing; the replay restores it.
void Archive::replayed(const InMeta& m, const std::string& chat, const std::string& day,
                       const std::string& base) {
  ++stats_.dupes;
  char needle[40];
  std::snprintf(needle, sizeof needle, "\"u\":%lld,", (long long)m.updateId);
  if (indexHas(indexPathOf(chat, day), needle)) return;
  writeInRow(m, chat, day, base);
  ++stats_.repaired;
}

// Charge one stranger update against the day's budgets. No: a budget is spent (the
// update is only counted). Overflow: within budget, but the card already holds
// kStrangerChatsMax stranger chats, so it gets one row in the "0" directory.
Archive::Admit Archive::admitStranger(const std::string& chat, const std::string& day,
                                      size_t bytes) {
  const std::string budgetDay = day == "undated" ? strangerDay_ : day;
  if (budgetDay > strangerDay_) loadStrangerDay(budgetDay);   // a new day (or a restart)
  if (strangerUpdates_ >= kStrangerDayUpdates || strangerBytes_ + bytes > kStrangerDayBytes)
    return Admit::No;
  auto it = std::find_if(strangerCount_.begin(), strangerCount_.end(),
                         [&](const std::pair<std::string, uint32_t>& e) { return e.first == chat; });
  if (it == strangerCount_.end()) {
    if (strangerCount_.size() >= kStrangerTableMax) return Admit::No;   // full: deny, never evict
    strangerCount_.emplace_back(chat, 0);
    it = strangerCount_.end() - 1;
  }
  if (it->second >= kStrangerDailyCap) return Admit::No;
  ++it->second;
  ++strangerUpdates_;
  strangerBytes_ += bytes;
  return knownStrangerDir(chat) ? Admit::Yes : Admit::Overflow;
}

// The day's stranger budgets as the card shows them: raw updates already archived for
// stranger chats on `day` (and stranger-limit rows in "0"), so a restart mid-day
// resumes the day's budget instead of starting a fresh one.
void Archive::loadStrangerDay(const std::string& day) {
  strangerDay_ = day;
  strangerCount_.clear();
  strangerUpdates_ = 0;
  strangerBytes_ = 0;
  for (const std::string& chat : listChats(fs_)) {
    if (!isStrangerChat(chat)) continue;
    const uint32_t n = strangerItemsOn(chat, day);
    strangerUpdates_ += n;
    if (n && chat != kNoChat && strangerCount_.size() < kStrangerTableMax) strangerCount_.emplace_back(chat, n);
  }
}

bool Archive::isStrangerChat(const std::string& chat) const {
  return chat == kNoChat || (isTelegramChat(chat) && trust_ && trust_(chat) == Trust::Stranger);
}

// Stranger items on the card for one chat and day: raw inbound updates ("<digits>.json",
// their bytes added to the day's total), plus "stranger limit" rows in "0".
uint32_t Archive::strangerItemsOn(const std::string& chat, const std::string& day) {
  uint32_t n = 0;
  for (const Entry& e : fs_.list(dayDirPath(chat, day))) {
    const bool rawIn = !e.dir && !e.name.empty() && std::isdigit((unsigned char)e.name[0]) &&
                       e.name.size() > 5 && e.name.compare(e.name.size() - 5, 5, ".json") == 0;
    if (!rawIn) continue;
    ++n;
    strangerBytes_ += e.size;
  }
  if (chat == kNoChat)
    forEachLine(fs_, indexPathOf(chat, day), [&](const std::string& l) {
      if (l.find("not archived: stranger limit") != std::string::npos) ++n;
    });
  return n;
}

// Whether `chat` may have (or already has) its own directory: the "0" bucket always,
// a stranger chat while fewer than kStrangerChatsMax are on the card.
bool Archive::knownStrangerDir(const std::string& chat) {
  if (!strangerDirsLoaded_) {
    strangerDirsLoaded_ = true;
    for (const std::string& c : listChats(fs_))
      if (c != kNoChat && isTelegramChat(c) && trust_ && trust_(c) == Trust::Stranger)
        strangerDirs_.push_back(c);
  }
  if (chat == kNoChat) return true;
  if (std::find(strangerDirs_.begin(), strangerDirs_.end(), chat) != strangerDirs_.end()) return true;
  if (strangerDirs_.size() >= kStrangerChatsMax) return false;
  strangerDirs_.push_back(chat);
  return true;
}

// True when `chat` has no folder of its own (the stranger folder cap is reached) and
// this update already has its "stranger limit" row: a replay must not be charged or
// recorded twice.
bool Archive::strangerOverflowSeen(const std::string& chat, const std::string& day, int64_t updateId) {
  if (chat == kNoChat) return false;
  knownStrangerDir(kNoChat);   // loads the folder list without claiming a slot
  if (std::find(strangerDirs_.begin(), strangerDirs_.end(), chat) != strangerDirs_.end()) return false;
  if (strangerDirs_.size() < kStrangerChatsMax) return false;
  char needle[40];
  std::snprintf(needle, sizeof needle, "\"u\":%lld,", (long long)updateId);
  return indexHas(indexPathOf(kNoChat, day), needle);
}

void Archive::writeOverflowRow(const InMeta& m, const std::string& day) {
  fs_.mkdirs(dayDirPath(kNoChat, day));
  if (!appendLine(indexPathOf(kNoChat, day), inRow(m, "", "", "not archived: stranger limit")))
    ++stats_.writeErrors;
  ++stats_.notArchived;
}

void Archive::writeInRow(const InMeta& m, const std::string& chat, const std::string& day,
                         const std::string& base) {
  const MediaRow r = recordMedia(m, chat, day, base);
  if (!appendLine(indexPathOf(chat, day), inRow(m, base + ".json", r.file, r.st)))
    ++stats_.writeErrors;
}

Archive::MediaRow Archive::recordMedia(const InMeta& m, const std::string& chat,
                                       const std::string& day, const std::string& base) {
  MediaRow r{"", "ok"};
  auto skip = [&](const std::string& why) {
    r.st = "not archived: " + why;
    ++stats_.notArchived;
    return r;
  };
  const ContentInfo ci = contentInfo(m.content);
  if (ci.policy == Policy::NotArchived) return skip(ci.name);
  if (ci.policy != Policy::Download || !m.hasMedia) return r;
  if (curTrust_ == Trust::Stranger) return skip("sender not on the allowlist");
  if (m.media.size > kMaxFileBytes) return skip("too large");
  const std::string ext = mediaExt(m.media);
  r.file = base + "." + ext;
  if (fs_.exists(itemPath(chat, day, r.file))) return r;
  r.st = "pending";
  Job j;
  j.chat = chat;
  j.day = day;
  j.base = base;
  j.ext = ext;
  j.fileId = m.media.fileId;
  enqueue(j);
  return r;
}

bool Archive::enqueue(const Job& j) {
  for (const Job& q : jobs_)
    if (q.chat == j.chat && q.day == j.day && q.base == j.base) return false;
  if (jobs_.size() >= kMaxJobs) {
    overflowed_ = true;
    return false;
  }
  jobs_.push_back(j);
  return true;
}

// ---- one download, shared with the turn path -------------------------------------

void Archive::holdCopy(int64_t updateId, const char* fileId, const std::string& path, uint64_t len) {
  const std::string base = inBase(updateId);
  for (Job& j : jobs_) {
    if (j.base != base) continue;
    j.held = path;
    j.heldLen = len;
    j.heldWhole = j.fileId == fileId;
  }
}

Adopted Archive::adoptMedia(const std::string& chat, int64_t updateId, int64_t date, const std::string& fileId,
                            Reader* src) {
  if (!validChatDir(chat) || fileId.empty()) return Adopted::No;
  const std::string day = dayFromEpoch(date), base = inBase(updateId);
  auto it = std::find_if(jobs_.begin(), jobs_.end(),
                         [&](const Job& j) { return j.chat == chat && j.day == day && j.base == base; });
  if (it == jobs_.end()) return Adopted::No;
  if (it->fileId != fileId)   // another rendition: kept beside, the full size stays due
    return keepTurnCopy(*it, src) ? Adopted::TurnCopy : Adopted::No;
  const Job j = *it;
  const std::string file = itemPath(chat, day, jobName(j));
  const std::string part = file + ".part";
  uint64_t bytes = 0;
  if (!fs_.exists(file)) {
    if (!copyIn(src, part, bytes) || bytes == 0) {
      fs_.remove(part);
      return Adopted::No;   // the job stays queued: the archive fetches it itself
    }
    if (!fs_.rename(part, file)) {
      fs_.remove(part);
      return Adopted::No;
    }
  }
  jobs_.erase(it);   // nothing above touched the queue: the iterator is still valid
  finishJob(j, "ok", stats_.mediaOk, bytes, "");
  return Adopted::Whole;
}

// The turn's own download, kept as "<base>.turn.<ext>" with its own status line (the
// item is on the card from now on). The job is not touched: the full-size file is
// still fetched, as an upgrade. A copy already there (a replayed turn) is kept as is.
bool Archive::keepTurnCopy(const Job& j, Reader* src, uint64_t want) {
  const std::string name = turnCopyName(j.base, j.ext);
  if (!validItemName(name)) return false;
  const std::string file = itemPath(j.chat, j.day, name);
  if (fs_.exists(file)) return true;
  const std::string part = file + ".part";
  uint64_t bytes = 0;
  if (!copyIn(src, part, bytes) || bytes == 0 || (want && bytes != want) || !fs_.rename(part, file)) {
    fs_.remove(part);
    return false;
  }
  ++stats_.turnCopies;
  if (!appendLine(indexPathOf(j.chat, j.day), eventRow(j.base, name, "ok", bytes, "", true)))
    ++stats_.writeErrors;
  return true;
}

std::string Archive::mediaFor(const std::string& chat, int64_t updateId, int64_t date,
                              const std::string& fileId) {
  if (!validChatDir(chat) || fileId.empty()) return std::string();
  const std::string day = dayFromEpoch(date), base = inBase(updateId);
  std::unique_ptr<Reader> r = fs_.openRead(itemPath(chat, day, base + ".json"));
  if (!r) return std::string();
  std::string raw;
  uint8_t buf[512];
  for (int n = r->read(buf, sizeof buf); n > 0 && raw.size() < 64 * 1024; n = r->read(buf, sizeof buf))
    raw.append((const char*)buf, (size_t)n);
  InMeta m;
  if (!parseUpdateMeta(raw.data(), raw.size(), m) || !m.hasMedia || m.media.fileId != fileId) return std::string();
  const std::string file = itemPath(chat, day, base + "." + mediaExt(m.media));
  return fs_.exists(file) ? file : std::string();
}

// ---- outbound -----------------------------------------------------------------

int64_t Archive::bestEpoch(const Now& now) const {
  if (now.epoch >= kPlausibleClock) return now.epoch;
  if (lastServerEpoch_ > 0) return lastServerEpoch_ + (int64_t)((now.ms - lastServerMs_) / 1000);
  return 0;
}

uint32_t Archive::claimOutSeq(const std::string& chat, const std::string& day) {
  const std::string key = chat + "/" + day;
  auto it = std::find_if(seqCache_.begin(), seqCache_.end(),
                         [&](const std::pair<std::string, uint32_t>& e) { return e.first == key; });
  uint32_t seq;
  if (it != seqCache_.end()) {
    seq = it->second;
  } else {
    std::vector<std::string> names;
    for (const Entry& e : fs_.list(dayDirPath(chat, day))) names.push_back(e.name);
    seq = nextOutSeq(names);
  }
  // Belt and braces: never reuse a name that exists, whatever the cache says.
  for (int guard = 0; guard < 10000 && fs_.exists(itemPath(chat, day, outBase(seq) + ".json")); ++guard)
    ++seq;
  if (it != seqCache_.end()) {
    it->second = seq + 1;
  } else {
    if (seqCache_.size() >= kSeqCacheMax) seqCache_.erase(seqCache_.begin());
    seqCache_.emplace_back(key, seq + 1);
  }
  return seq;
}

// The day, directory and sequence number of the next outbound item for `chat`.
// Only real Telegram chats: the web, serial and voice pseudo-chats are not Telegram.
bool Archive::claimOut(const std::string& chat, const Now& now, OutSlot& slot) {
  if (!isTelegramChat(chat)) return false;
  slot.epoch = bestEpoch(now);
  slot.day = dayFromEpoch(slot.epoch);
  slot.dir = dayDirPath(chat, slot.day);
  fs_.mkdirs(slot.dir);
  slot.seq = claimOutSeq(chat, slot.day);
  return true;
}

bool Archive::captureOutText(const std::string& chat, const std::string& text,
                             const std::string& origin, const Now& now) {
  OutSlot s;
  if (!claimOut(chat, now, s)) return false;
  OutRowArgs a;
  a.chat = chat;
  a.seq = s.seq;
  a.epoch = s.epoch;
  a.raw = outBase(s.seq) + ".json";
  JsonDocument item = newDoc();
  outItem(item, chat, s.seq, s.epoch, origin);
  item["text"] = text;
  if (!writeSmallAtomic(s.dir + "/" + a.raw, toJson(item))) {
    ++stats_.writeErrors;
    return false;
  }
  a.origin = origin;
  a.kind = "text";
  a.bytes = text.size();
  a.st = "ok";
  if (!appendLine(indexPathOf(chat, s.day), outRow(a))) ++stats_.writeErrors;
  ++stats_.outItems;
  return true;
}

bool Archive::copyIn(Reader* src, const std::string& dstPath, uint64_t& bytes) {
  bytes = 0;
  std::unique_ptr<Writer> w = fs_.openWrite(dstPath, false);
  if (!src || !w) return false;
  std::vector<uint8_t> buf(kCopySlice);
  bool ok = true;
  int n;
  while ((n = src->read(buf.data(), buf.size())) > 0) {
    if (bytes + (uint64_t)n > kMaxFileBytes || !w->write(buf.data(), (size_t)n)) { ok = false; break; }
    bytes += (uint64_t)n;
  }
  if (n < 0) ok = false;
  return w->close() && ok;
}

bool Archive::captureOutMedia(const OutMedia& om, Fs& src, const Now& now) {
  OutSlot s;
  if (!claimOut(om.chat, now, s)) return false;
  OutRowArgs a;
  a.chat = om.chat;
  a.seq = s.seq;
  a.epoch = s.epoch;
  const std::string base = outBase(s.seq);
  a.raw = base + ".json";
  a.file = base + "." + outExt(om.kind, om.srcPath);
  JsonDocument item = newDoc();
  outItem(item, om.chat, s.seq, s.epoch, om.origin);
  item["caption"] = om.caption;
  item["kind"] = om.kind;
  item["file"] = a.file;
  item["source"] = om.srcPath;
  if (!writeSmallAtomic(s.dir + "/" + a.raw, toJson(item))) { ++stats_.writeErrors; return false; }
  const std::string part = s.dir + "/" + a.file + ".part";
  const bool copied = copyIn(src.openRead(om.srcPath).get(), part, a.bytes) && fs_.rename(part, s.dir + "/" + a.file);
  a.origin = om.origin;
  a.kind = om.kind;
  a.st = copied ? "ok" : "incomplete";
  if (!copied) ++stats_.mediaIncomplete;
  if (!appendLine(indexPathOf(om.chat, s.day), outRow(a))) ++stats_.writeErrors;
  ++stats_.outItems;
  return copied;
}

// ---- restored files ---------------------------------------------------------------

bool validRestoredName(const std::string& name) {
  if (name.size() < 20 || name.size() > 23 || name[0] != 'r' || name[17] != '.') return false;
  for (size_t i = 1; i < 17; ++i)
    if (!std::isxdigit((unsigned char)name[i]) || std::isupper((unsigned char)name[i])) return false;
  for (size_t i = 18; i < name.size(); ++i)
    if (!std::islower((unsigned char)name[i]) && !std::isdigit((unsigned char)name[i])) return false;
  return true;
}

bool Archive::recordRestored(const Restored& r) {
  if (!validChatDir(r.chat) || !validDay(r.day) || !validRestoredName(r.file)) return false;
  const std::string needle = "\"file\":\"" + r.file + "\"";
  if (indexHas(indexPathOf(r.chat, r.day), needle)) return true;   // already recorded
  JsonDocument d = newDoc();
  d["v"] = 1;
  d["dir"] = "restored";
  d["chat"] = r.chat;
  d["date"] = (long long)r.date;
  d["kind"] = r.kind;
  if (!r.role.empty()) d["role"] = r.role;
  d["file"] = r.file;
  d["bytes"] = (unsigned long long)r.bytes;
  if (!r.note.empty()) d["src"] = r.note;
  d["st"] = "ok";
  if (!appendLine(indexPathOf(r.chat, r.day), toJson(d))) { ++stats_.writeErrors; return false; }
  return true;
}

// ---- downloads ----------------------------------------------------------------

void Archive::finishJob(const Job& j, const char* st, uint32_t& counter, uint64_t bytes,
                        const std::string& err) {
  ++counter;
  if (!appendLine(indexPathOf(j.chat, j.day), eventRow(j.base, jobName(j), st, bytes, err)))
    ++stats_.writeErrors;
  // The full size landed: the turn's smaller copy has done its job (the photo the head
  // saw is kept in the memory store), so the item is one file on the card again.
  if (std::strcmp(st, "ok") == 0) fs_.remove(itemPath(j.chat, j.day, turnCopyName(j.base, j.ext)));
}

// A source error: the job goes to the back of the queue (others proceed) until it
// has used its tries; a permanent error ends it at once.
Step Archive::retryOrFail(const std::string& err, bool permanent) {
  Job j = jobs_.front();
  jobs_.pop_front();
  if (!j.held.empty()) keepTurnCopy(j, fs_.openRead(j.held).get(), j.heldLen);   // the size the turn read, until the full one comes
  j.held.clear();
  if (permanent || ++j.tries >= kMaxTries) {
    finishJob(j, "failed", stats_.mediaFailed, 0, err.empty() ? "download failed" : err);
    return Step::Failed;
  }
  jobs_.push_back(j);
  return Step::Retry;
}

struct Archive::Pump {
  uint8_t*                         buf;
  size_t                           cap;
  uint32_t                         budgetMs;
  const std::function<uint32_t()>* nowMs;
  const std::function<bool()>*     yield;
};

enum class Archive::PumpEnd : uint8_t { Eof, SrcError, WriteError, TooLarge, Removed, Budget };

namespace {

// Move bytes from the source to the card in slices until the file ends, the source
// fails, the card refuses a write, the size passes the bot limit, or (when this
// transfer may stop early) the budget or the yield check ends it. `got` counts
// the bytes on the card, including any resumed head.
Archive::PumpEnd pumpBytes(Source& src, Writer& w, const Archive::Pump& p, bool mayStop,
                           uint64_t& got) {
  const uint32_t start = (*p.nowMs)();
  for (;;) {
    const int n = src.read(p.buf, p.cap);
    if (n == 0) return Archive::PumpEnd::Eof;
    if (n < 0) return Archive::PumpEnd::SrcError;
    if (got + (uint64_t)n > kMaxFileBytes) return Archive::PumpEnd::TooLarge;
    if (!w.write(p.buf, (size_t)n)) return Archive::PumpEnd::WriteError;
    got += (uint64_t)n;
    if (!mayStop) continue;
    if ((*p.nowMs)() - start >= p.budgetMs || (*p.yield && (*p.yield)()))
      return Archive::PumpEnd::Budget;
  }
}

}  // namespace

Step Archive::downloadStep(Source& src, uint8_t* buf, size_t cap, uint32_t budgetMs,
                           const std::function<uint32_t()>& nowMs,
                           const std::function<bool()>& yield) {
  if (jobs_.empty() && overflowed_) {
    overflowed_ = false;
    resumePending();
  }
  if (jobs_.empty() || !buf || !cap || nobodyAllowed()) return Step::Idle;
  const Pump p{buf, cap, budgetMs, &nowMs, &yield};
  const Step s = runFront(src, p);
  if (s == Step::Done || s == Step::Partial) misses_ = 0;
  else if (s == Step::Retry || (s == Step::Failed && misses_)) {   // a last try's too
    misses_ += misses_ < 6;
    missedAt_ = nowMs();
  }
  return s;
}

namespace {
// The turn's own file of an item, read as a download is.
struct HeldSource : Source {
  std::unique_ptr<Reader> file;
  OpenResult open(const std::string&, uint64_t) override { return OpenResult{}; }
  int read(uint8_t* buf, size_t cap) override { return file ? file->read(buf, cap) : -1; }
  void close() override {}
};
}  // namespace

// The job's file out of the turn's own one. Partial: it gave way, and starts anew on a later step (so it gives way to
// `yield` alone: a budget it can never meet would never let it end). Idle: the turn holds none of it, or the copy is not
// whole, and Telegram is asked.
Step Archive::fromHeldCopy(Job& j, const Pump& p) {
  if (j.held.empty() || !j.heldWhole) return Step::Idle;
  HeldSource src;
  src.file = fs_.openRead(j.held);
  Pump all = p;
  all.budgetMs = UINT32_MAX;
  uint64_t got = 0;
  bool closed = true;
  const PumpEnd end = transfer(src, all, j, false, got, closed);
  const std::string file = itemPath(j.chat, j.day, jobName(j)), part = file + ".part";
  if (end == PumpEnd::Eof && closed && got == j.heldLen && fs_.rename(part, file)) {
    const Job done = j;
    jobs_.pop_front();
    finishJob(done, "ok", stats_.mediaOk, got, "");
    return Step::Done;
  }
  fs_.remove(part);
  if (end == PumpEnd::Budget && closed) return Step::Partial;
  j.held.clear();
  return Step::Idle;
}

// Lane E2-SML3: the job's chat was taken off the list since its message came. Nothing more of it is fetched, now or after
// a restart: the item's last line says why, and what was fetched so far goes. Idle: the chat has its access. Engine 2 only.
Step Archive::endRemoved() {
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
  if (isStrangerChat(jobs_.front().chat)) return endJob(PumpEnd::Removed, true, 0, -1);
#endif
  return Step::Idle;
}

Step Archive::runFront(Source& src, const Pump& p) {
  Job& j = jobs_.front();
  const std::string file = itemPath(j.chat, j.day, jobName(j));
  const std::string part = file + ".part";
  if (fs_.exists(file)) {   // it landed and its line was lost (a restart): say so now
    const Job done = j;
    jobs_.pop_front();
    const int64_t size = fs_.size(file);
    finishJob(done, "ok", stats_.mediaOk, size > 0 ? (uint64_t)size : 0, "");
    return Step::Done;
  }
  Step held = endRemoved();
  if (held == Step::Idle) held = fromHeldCopy(j, p);
  if (held != Step::Idle) return held;
  const int64_t have = fs_.size(part);
  const uint64_t resumeAt = (have > 0 && !j.noResume) ? (uint64_t)have : 0;
  const OpenResult o = src.open(j.fileId, resumeAt);
  if (!o.ok) return retryOrFail(o.err, o.permanent);
  const bool append = resumeAt > 0 && o.resumed;
  if (resumeAt > 0 && !o.resumed) j.noResume = true;   // fetch whole from here on
  const int64_t expect = o.total >= 0 ? o.total + (int64_t)(append ? resumeAt : 0) : -1;
  uint64_t got = append ? resumeAt : 0;
  bool closed = true;
  const PumpEnd end = expect > (int64_t)kMaxFileBytes
                          ? PumpEnd::TooLarge
                          : transfer(src, p, j, append, got, closed);
  src.close();
  return endJob(end, closed, got, expect);
}

// One transfer into the job's .part file. A file that cannot resume is fetched
// whole; otherwise the transfer stops at the budget and resumes on a later step.
Archive::PumpEnd Archive::transfer(Source& src, const Pump& p, const Job& j, bool append,
                                   uint64_t& got, bool& closed) {
  fs_.mkdirs(dayDirPath(j.chat, j.day));
  std::unique_ptr<Writer> w = fs_.openWrite(itemPath(j.chat, j.day, jobName(j)) + ".part", append);
  if (!w) return PumpEnd::WriteError;
  const PumpEnd end = pumpBytes(src, *w, p, !j.noResume, got);
  closed = w->close();
  return end;
}

Step Archive::endJob(PumpEnd end, bool closed, uint64_t got, int64_t expect) {
  const Job done = jobs_.front();
  const std::string file = itemPath(done.chat, done.day, jobName(done));
  const std::string part = file + ".part";
  if (end == PumpEnd::Budget && closed) return Step::Partial;
  if (end == PumpEnd::TooLarge || end == PumpEnd::Removed) {
    fs_.remove(part);
    jobs_.pop_front();
    finishJob(done, end == PumpEnd::TooLarge ? "not archived: too large" : "not archived: sender not on the allowlist",
              stats_.notArchived, 0, "");
    return Step::Failed;
  }
  if (end == PumpEnd::WriteError || !closed) return incompleteOrRetry(got, "card write failed");
  if (end == PumpEnd::SrcError || (expect >= 0 && got != (uint64_t)expect))
    return retryOrFail("download cut short", false);
  if (!fs_.rename(part, file)) return incompleteOrRetry(got, "card rename failed");
  jobs_.pop_front();
  finishJob(done, "ok", stats_.mediaOk, got, "");
  return Step::Done;
}

// The card refused a write or the rename: the .part stays and an "incomplete" line
// says so at once; the job goes to the back of the queue and is tried again from the
// .part until it has used kMaxTries (a card that stays full fails the same way each
// time, so the attempts are bounded, and the lines count them across a restart).
Step Archive::incompleteOrRetry(uint64_t got, const char* err) {
  Job j = jobs_.front();
  jobs_.pop_front();
  finishJob(j, "incomplete", stats_.mediaIncomplete, got, err);
  if (++j.tries < kMaxTries) jobs_.push_back(j);
  return Step::Incomplete;
}

// Items of one day still waiting for their media, with no finished file on the card:
// a "pending" row with no final status line. The turn's copy is not final (the full
// size is still due); an "incomplete" line is final only once kMaxTries of them were
// written, and the job resumes with the tries it has left.
std::vector<Job> Archive::pendingIn(const std::string& chat, const std::string& day) {
  std::map<std::string, Job> pend;
  forEachLine(fs_, indexPathOf(chat, day), [&](const std::string& line) {
    JsonDocument d = newDoc();
    if (deserializeJson(d, line)) return;
    if (d["ev"].is<const char*>()) {
      if (d["copy"].is<const char*>()) return;
      const auto it = pend.find(d["ref"] | "");
      if (it == pend.end()) return;
      if (std::strcmp(d["st"] | "", "incomplete") == 0 && ++it->second.tries < kMaxTries) return;
      pend.erase(it);
      return;
    }
    const std::string st = d["st"] | "";
    if (st != "pending" || !d["file"].is<const char*>() || !d["fid"].is<const char*>()) return;
    Job j;
    j.chat = chat;
    j.day = day;
    const std::string file = d["file"].as<const char*>();
    j.base = baseOf(file);
    if (j.base.size() + 1 >= file.size()) return;   // a hand-edited row: no extension
    j.ext = file.substr(j.base.size() + 1);
    j.fileId = d["fid"].as<const char*>();
    pend[j.base] = j;
  });
  std::vector<Job> out;
  for (const auto& kv : pend)
    if (!fs_.exists(itemPath(chat, day, jobName(kv.second)))) out.push_back(kv.second);
  return out;
}

int Archive::resumePending(int days) {
  int added = 0;
  for (const std::string& chat : listChats(fs_)) {
    std::vector<std::string> ds = listDays(fs_, chat);
    if ((int)ds.size() > days) ds.resize((size_t)days);
    for (const std::string& day : ds)
      for (const Job& j : pendingIn(chat, day)) added += enqueue(j) ? 1 : 0;
  }
  return added;
}

// ---- storage pressure ------------------------------------------------------------

std::vector<DayUsage> Archive::usage() {
  std::vector<DayUsage> days;
  for (const std::string& chat : listChats(fs_)) {
    const bool stranger = isStrangerChat(chat);
    for (const std::string& day : listDays(fs_, chat)) {
      DayUsage u;
      u.chat = chat;
      u.day = day;
      u.stranger = stranger;
      for (const Entry& e : fs_.list(dayDirPath(chat, day))) u.bytes += onCard(e.size);
      days.push_back(u);
    }
  }
  return days;
}

// Remove the planned day directories (and their queued downloads); report the
// oldest day left.
void Archive::applyPlan(const std::vector<DayUsage>& days, const PressurePlan& plan,
                        PressureOutcome& out) {
  std::vector<bool> removed(days.size(), false);
  for (size_t i : plan.remove) {
    // A day with a transfer in flight (a paused download, a restore upload) waits for
    // the next pass rather than losing a file that is being written.
    const std::vector<Entry> es = fs_.list(dayDirPath(days[i].chat, days[i].day));
    const bool busy = std::any_of(es.begin(), es.end(), [](const Entry& e) {
      return e.name.size() > 5 && e.name.compare(e.name.size() - 5, 5, ".part") == 0;
    });
    if (busy || !fs_.removeTree(dayDirPath(days[i].chat, days[i].day))) continue;
    removed[i] = true;
    ++out.removedDays;
    out.freed += days[i].bytes;
    jobs_.erase(std::remove_if(jobs_.begin(), jobs_.end(), [&](const Job& j) {
                  return j.chat == days[i].chat && j.day == days[i].day;
                }), jobs_.end());
  }
  for (size_t i = 0; i < days.size(); ++i) {
    if (removed[i] || days[i].day == "undated") continue;
    if (out.keptFrom.empty() || days[i].day < out.keptFrom) out.keptFrom = days[i].day;
  }
  // A chat with no day left loses its directory too (and stops counting against the
  // stranger directory cap, which is re-read on next need).
  for (size_t i = 0; i < days.size(); ++i)
    if (removed[i] && fs_.list(chatDirPath(days[i].chat)).empty()) fs_.removeTree(chatDirPath(days[i].chat));
  if (out.removedDays) {
    strangerDirs_.clear();
    strangerDirsLoaded_ = false;
  }
}

PressureOutcome Archive::pressurePass(uint64_t freeBytes, uint64_t totalBytes) {
  PressureOutcome out;
  const std::string marker = std::string(kRoot) + "/.pressure";
  if (freeBytes >= lowWater(totalBytes)) {
    if (freeBytes >= targetFree(totalBytes) && fs_.exists(marker)) fs_.remove(marker);
    return out;
  }
  const std::vector<DayUsage> days = usage();
  const PressurePlan plan = planPressure(days, freeBytes, totalBytes);
  out.triggered = plan.triggered;
  applyPlan(days, plan, out);
  stats_.pressureDays += out.removedDays;
  if (out.removedDays && !fs_.exists(marker)) {
    writeSmallAtomic(marker, "1");
    out.tellOwner = true;
  }
  return out;
}

// ---- reading -------------------------------------------------------------------

namespace {
// listDays' order: newest first, "undated" last (as a string it would sort above every date).
bool dayFirst(const std::string& a, const std::string& b) {
  if ((a == "undated") != (b == "undated")) return b == "undated";
  return a > b;
}
}  // namespace

std::vector<std::string> listChats(Fs& fs) {
  std::vector<std::string> out;
  for (const Entry& e : fs.list(kRoot))
    if (e.dir && validChatDir(e.name)) out.push_back(e.name);
  std::sort(out.begin(), out.end());
  return out;
}

std::vector<std::string> listDays(Fs& fs, const std::string& chat) {
  std::vector<std::string> out;
  if (!validChatDir(chat)) return out;
  for (const Entry& e : fs.list(chatDirPath(chat)))
    if (e.dir && validDay(e.name)) out.push_back(e.name);
  std::sort(out.begin(), out.end(), dayFirst);   // newest first, "undated" last
  return out;
}

RowPage readRows(Fs& fs, const std::string& chat, const std::string& day, size_t from,
                 size_t limit) {
  RowPage p;
  if (!validChatDir(chat) || !validDay(day)) return p;
  size_t i = 0;
  forEachLine(fs, indexPathOf(chat, day), [&](const std::string& line) {
    if (i >= from && p.rows.size() < limit) p.rows.push_back(line);
    else if (i >= from) p.more = true;
    ++i;
  });
  p.next = from + p.rows.size();
  return p;
}

namespace {
// The full-size file's own state when it is not on the card.
std::string fullState(const MediaFacts& f) {
  if (f.lastEv.empty()) {
    if (f.rowSt == "pending") return f.inResumeWindow ? "pending" : "missing";
    return f.rowSt == "ok" ? "missing" : f.rowSt;   // "ok" over no file: it is gone
  }
  if (f.lastEv == "ok") return "missing";   // saved once, no longer on the card
  if (f.lastEv == "incomplete")
    return f.incompleteEvs < (int)kMaxTries && f.inResumeWindow ? "pending" : "incomplete";
  return f.lastEv;   // "failed", "not archived: <why>"
}
}  // namespace

ItemStatus foldMediaStatus(const MediaFacts& f) {
  ItemStatus s;
  if (f.fullOnCard) {
    s.st = "ok";
    return s;
  }
  const std::string full = fullState(f);
  if (f.turnOnCard) {
    s.st = "ok";
    s.turnCopy = true;
    s.full = full;
    return s;
  }
  s.st = full;
  return s;
}

namespace {
// What the status lines say about one item (its full-size file and its turn copy).
struct EvFacts {
  std::string last;   // the latest full-size line's st
  int incomplete = 0;
};

// The page rows with their status folded in (the rows are already parsed).
void foldPage(Fs& fs, const std::string& chat, const std::string& day, std::vector<JsonDocument>& docs,
              const std::map<std::string, EvFacts>& evs, std::vector<std::string>& out) {
  std::vector<std::string> names;
  for (const Entry& e : fs.list(dayDirPath(chat, day)))
    if (!e.dir) names.push_back(e.name);
  std::sort(names.begin(), names.end());
  const auto onCard = [&](const std::string& n) { return std::binary_search(names.begin(), names.end(), n); };
  const std::vector<std::string> days = listDays(fs, chat);
  const size_t window = std::min(days.size(), (size_t)kResumeDays);
  const bool inWindow = std::find(days.begin(), days.begin() + (long)window, day) != days.begin() + (long)window;
  for (JsonDocument& d : docs) {
    const char* file = d["file"] | (const char*)nullptr;
    if (file && std::strcmp(d["dir"] | "", "in") == 0 && d["u"].is<long long>()) {
      const std::string base = inBase(d["u"].as<long long>());
      const std::string name = file;
      MediaFacts f;
      f.rowSt = d["st"] | "";
      const auto ev = evs.find(base);
      if (ev != evs.end()) {
        f.lastEv = ev->second.last;
        f.incompleteEvs = ev->second.incomplete;
      }
      f.fullOnCard = onCard(name);
      const std::string turn = name.size() > base.size() + 1 && name.compare(0, base.size() + 1, base + ".") == 0
                                   ? turnCopyName(base, name.substr(base.size() + 1))
                                   : std::string();
      f.turnOnCard = !turn.empty() && onCard(turn);
      f.inResumeWindow = inWindow;
      const ItemStatus s = foldMediaStatus(f);
      d["st"] = s.st;
      if (s.turnCopy) {
        d["file"] = turn;
        d["copy"] = "turn";
        d["full"] = s.full;
      }
    }
    out.push_back(toJson(d));
  }
}
}  // namespace

RowPage readItemRows(Fs& fs, const std::string& chat, const std::string& day, size_t from,
                     size_t limit) {
  RowPage p;
  if (!validChatDir(chat) || !validDay(day)) return p;
  std::vector<JsonDocument> docs;
  std::map<std::string, EvFacts> evs;   // only the page's items (a line follows its item)
  size_t items = 0;
  forEachLine(fs, indexPathOf(chat, day), [&](const std::string& line) {
    JsonDocument d = newDoc();
    if (deserializeJson(d, line) || !d.is<ArduinoJson::JsonObject>()) return;   // unreadable: skipped
    if (d["ev"].is<const char*>()) {
      const auto it = evs.find(d["ref"] | "");
      if (it == evs.end() || d["copy"].is<const char*>()) return;   // the turn's copy: read from the card
      it->second.last = d["st"] | "";
      if (it->second.last == "incomplete") ++it->second.incomplete;
      return;
    }
    if (items++ < from) return;
    if (docs.size() >= limit) {
      p.more = true;
      return;
    }
    if (d["u"].is<long long>()) evs[inBase(d["u"].as<long long>())] = EvFacts();
    docs.push_back(std::move(d));
  });
  p.next = from + docs.size();
  foldPage(fs, chat, day, docs, evs, p.rows);
  return p;
}

bool isMediaName(const std::string& name) {
  if (!validItemName(name) || name == "index.jsonl") return false;
  const size_t dot = name.find_last_of('.');
  const std::string ext = dot == std::string::npos ? "" : name.substr(dot + 1);
  return ext != "json" && ext != "part" && ext != "tmp";
}

Fs::Step Fs::listSome(const std::string& dir, size_t skip, size_t max, uint32_t, bool,
                      std::vector<Entry>& out) {
  const std::vector<Entry> all = list(dir);
  for (size_t i = skip; i < all.size() && out.size() < max; ++i) out.push_back(all[i]);
  return skip + out.size() >= all.size() ? Step::End : Step::More;
}

namespace {

constexpr size_t kCursorPosMax = 10000000;

struct MediaCursor {
  std::string day, chat;   // "" (both): the start
  size_t pos = 0;          // the day folder's entries already read
};

// "<day>/<chat>/<entries read>", or "" for the start.
bool parseMediaCursor(const std::string& s, MediaCursor& c) {
  c = MediaCursor();
  if (s.empty()) return true;
  const size_t a = s.find('/');
  const size_t b = a == std::string::npos ? a : s.find('/', a + 1);
  if (b == std::string::npos) return false;
  c.day = s.substr(0, a);
  c.chat = s.substr(a + 1, b - a - 1);
  const std::string n = s.substr(b + 1);
  if (!validDay(c.day) || !validChatDir(c.chat) || n.empty() || n.size() > 8 ||
      n.find_first_not_of("0123456789") != std::string::npos)
    return false;
  c.pos = (size_t)std::strtoul(n.c_str(), nullptr, 10);
  return c.pos <= kCursorPosMax;
}

// The walk's order: newest day first across chats ("undated" last), chats in name order inside one day. A pair
// is (day, index into the sorted chats): a day name fits std::string's small buffer, so the list costs only its own
// reserved block, never a heap block per pair (ruling 172: a string per pair took internal heap on every page).
using DayChat = std::pair<std::string, size_t>;
bool pairFirst(const DayChat& a, const DayChat& b) {
  return a.first != b.first ? dayFirst(a.first, b.first) : a.second < b.second;
}

}  // namespace

bool validMediaCursor(const std::string& cursor) {
  MediaCursor c;
  return parseMediaCursor(cursor, c);
}

namespace {

// One page of the media walk: the steps, the budget and where the page ends.
class MediaWalk {
 public:
  MediaWalk(Fs& fs, const MediaPageLimits& lim) : fs_(fs), lim_(lim), t0_(lim.nowMs ? lim.nowMs() : 0) {}
  MediaPage pg;

  // The page ends here: true, so a caller returns at once.
  bool stop(MediaPage::End end, const std::string& at) {
    pg.end = end;
    pg.cursor = at;
    return true;
  }
  // A folder of chats or of one chat's days, read whole as one step (names only). False when the page ended on it:
  // busy (the page's own cursor is handed back) or an unreadable root (error). A chat folder whose read fails is
  // said (unread) and the days read before the failure are walked; none read, the chat is left out of this page.
  bool folders(const std::string& dir, bool chats, const std::string& cursor, std::vector<std::string>& names) {
    std::vector<Entry> es;
    const Fs::Step st = step(dir, 0, SIZE_MAX, 0, false, es);
    if (st == Fs::Step::Busy || (chats && st == Fs::Step::Error)) return !failed(st, [&] { return cursor; });
    pg.unread |= st == Fs::Step::Error;
    for (const Entry& e : es)
      if (e.dir && (chats ? validChatDir(e.name) : validDay(e.name))) names.push_back(e.name);
    return true;
  }
  // Every (day, chat index) pair of the chats the walk shows, in the walk's order, the list reserved once after
  // the folder reads. False when the page ended on a folder read.
  bool pairs(const std::vector<std::string>& chats, const std::string& chat, const std::string& cursor,
             std::vector<DayChat>& out) {
    std::vector<std::vector<std::string>> days(chats.size());
    size_t n = 0;
    for (size_t i = 0; i < chats.size(); ++i) {
      // The all-chats walk leaves out what the route does not show (the restored folder): the route's own test.
      if (chat.empty() ? !isTelegramChat(chats[i]) : chats[i] != chat) continue;
      if (!folders(chatDirPath(chats[i]), false, cursor, days[i])) return false;
      n += days[i].size();
    }
    // Each chat's days newest first (listDays' order), then merged across chats: the newest next day wins, the
    // lower chat index on a tie, so the list comes out in the walk's order.
    for (std::vector<std::string>& ds : days) std::sort(ds.begin(), ds.end(), dayFirst);
    std::vector<size_t> next(chats.size(), 0);
    out.reserve(n);
    for (size_t k = 0; k < n; ++k) {
      size_t best = chats.size();
      for (size_t i = 0; i < chats.size(); ++i)
        if (next[i] < days[i].size() && (best == chats.size() || dayFirst(days[i][next[i]], days[best][next[best]])))
          best = i;
      out.emplace_back(std::move(days[best][next[best]++]), best);
    }
    return true;
  }
  // One day folder of one chat from `pos`; true when the page ended inside it. The row cap is met at the next media
  // row (the cursor names that entry), so "more" means a row is there; an unreadable day is passed and said.
  bool day(const std::string& d, const std::string& c, size_t pos) {
    const std::string dir = dayDirPath(c, d);
    auto at = [&] { return d + "/" + c + "/" + std::to_string(pos); };
    for (;;) {
      if (spent()) return stop(MediaPage::End::More, at());
      std::vector<Entry> es;
      const Fs::Step st = step(dir, pos, lim_.stepEntries ? lim_.stepEntries : 1, lim_.stepMs, true, es);
      if (st == Fs::Step::Busy) return failed(st, at);
      if (st == Fs::Step::Error) {
        pg.unread = true;
        break;
      }
      for (const Entry& e : es) {
        if (!e.dir && isMediaName(e.name)) {
          if (pg.rows.size() >= lim_.rows) return stop(MediaPage::End::More, at());
          pg.rows.push_back({c, d, e.name, e.size});
        }
        ++pos;
        moved_ = true;
      }
      if (st == Fs::Step::End) break;
    }
    moved_ = true;
    return false;
  }

 private:
  Fs& fs_;
  const MediaPageLimits& lim_;
  uint32_t t0_;
  bool moved_ = false;   // the budget ends a page only once the walk has moved past its cursor

  bool spent() const { return moved_ && lim_.budgetMs && lim_.nowMs && lim_.nowMs() - t0_ >= lim_.budgetMs; }
  Fs::Step step(const std::string& dir, size_t skip, size_t max, uint32_t ms, bool sizes, std::vector<Entry>& out) {
    if (pg.steps++ && lim_.pace) lim_.pace();
    return fs_.listSome(dir, skip, max, ms, sizes, out);
  }
  template <class At>
  bool failed(Fs::Step st, const At& at) {
    if (st != Fs::Step::Busy && st != Fs::Step::Error) return false;
    return stop(st == Fs::Step::Busy ? MediaPage::End::Busy : MediaPage::End::Error, at());
  }
};

}  // namespace

MediaPage mediaPage(Fs& fs, const std::string& chat, const std::string& cursor, const MediaPageLimits& lim) {
  MediaWalk w(fs, lim);
  MediaCursor cur;
  if (!parseMediaCursor(cursor, cur)) {
    w.stop(MediaPage::End::Error, std::string());
    return std::move(w.pg);
  }
  // Every page reads the root and each chat's folder of days first (names only, one step each), so the newest day
  // across chats comes first; a (day, chat) pair before the cursor's is passed, one that is gone is walked past.
  std::vector<std::string> chats;
  if (!w.folders(kRoot, true, cursor, chats)) return std::move(w.pg);
  std::sort(chats.begin(), chats.end());
  std::vector<DayChat> pairs;
  if (!w.pairs(chats, chat, cursor, pairs)) return std::move(w.pg);
  const auto it = std::lower_bound(chats.begin(), chats.end(), cur.chat);
  const DayChat at{cur.day, cursor.empty() ? 0 : size_t(it - chats.begin())};
  const bool atKnown = it != chats.end() && *it == cur.chat;
  for (const DayChat& p : pairs) {
    // A pair before the cursor's was read by earlier pages; a cursor chat that is gone sorts where it was.
    if (!cursor.empty() && pairFirst(p, at)) continue;
    const bool resume = !cursor.empty() && atKnown && p == at;
    if (w.day(p.first, chats[p.second], resume ? cur.pos : 0)) return std::move(w.pg);
  }
  w.stop(MediaPage::End::Done, std::string());
  return std::move(w.pg);
}

}  // namespace tgarc
}  // namespace nimbus
