#include "nimbus/orch/episodic_log.h"

#include <ArduinoJson.h>

#include <algorithm>
#include <map>
#include <cstdio>
#include <cstring>
#include <functional>
#include <iterator>

#include "nimbus/orch/blob_store.h"
#include "nimbus/orch/history_rows.h"   // kClockValidHours - a no-clock day-stream
#include "nimbus/orch/retention.h"

namespace nimbus {
namespace orch {

namespace {
thread_local uint32_t t_cardReads = 0;   // card reads this task made (epiCardReads)
}  // namespace

uint32_t epiCardReads() { return t_cardReads; }

std::string AppendLogEpisodicStore::readCard(const std::string& path, long offset, long len) const {
  t_cardReads++;
  return fs_.readRange(path, offset, len);
}

namespace {
// ArduinoJson allocator over the working-set hooks (PSRAM on the device, malloc
// on the host), so the document behind every decode of a stored row stays off
// the internal heap. ArduinoJson grows its pools with reallocate(), which the
// hooks do not offer, so each block carries its size in a small header.
struct WorkingJsonAllocator : ArduinoJson::Allocator {
  static constexpr size_t kHdr = 16;   // keeps the payload 16-byte aligned
  void* allocate(size_t n) override {
    unsigned char* p = static_cast<unsigned char*>(workingAlloc(n + kHdr));
    if (!p) return nullptr;
    std::memcpy(p, &n, sizeof(n));
    return p + kHdr;
  }
  void deallocate(void* q) override {
    if (q) workingFree(static_cast<unsigned char*>(q) - kHdr);
  }
  void* reallocate(void* q, size_t n) override {
    if (!q) return allocate(n);
    size_t old = 0;
    std::memcpy(&old, static_cast<unsigned char*>(q) - kHdr, sizeof(old));
    void* r = allocate(n);
    if (!r) return nullptr;   // realloc contract: the old block stays valid
    std::memcpy(r, q, old < n ? old : n);
    deallocate(q);
    return r;
  }
  static WorkingJsonAllocator& instance() {
    static WorkingJsonAllocator a;
    return a;
  }
};

// Decode one stored line into `d`. False on a torn/garbage line (a torn line
// lacks the first key).
bool decodeDoc(const char* data, size_t len, JsonDocument& d) {
  if (!data || len == 0) return false;
  if (deserializeJson(d, data, len) != DeserializationError::Ok) return false;
  return d["id"].is<const char*>();
}

// The hash a blob path or name carries (blobHashOf's rule) as a view: the
// basename up to its first '.', empty when there is none.
std::string_view blobHashView(const char* p, size_t n) {
  size_t start = 0;
  for (size_t i = n; i > 0; --i)
    if (p[i - 1] == '/') { start = i; break; }
  size_t end = start;
  while (end < n && p[end] != '.') ++end;
  return std::string_view(p + start, end - start);
}
}  // namespace


// ---- JSONL codec ------------------------------------------------------------
// Compact keys keep the day-streams small; ArduinoJson handles escaping of text
// that contains quotes/newlines/backslashes (the reason we don't hand-roll it).
std::string encodeEpisodicLine(const EpisodicMessage& m) {
  JsonDocument d;
  d["id"] = m.id;
  d["sid"] = m.sessionId;
  d["ts"] = m.tsHours;
  d["role"] = m.role;
  d["kind"] = kindName(m.kind);
  d["text"] = m.text;
  if (!m.blobPath.empty()) d["blob"] = m.blobPath;
  if (!m.tags.empty()) d["tags"] = m.tags;
  std::string out;
  serializeJson(d, out);
  return out;
}

bool decodeEpisodicLine(const std::string& line, EpisodicMessage& out) {
  return decodeEpisodicLine(line.data(), line.size(), out);
}

bool decodeEpisodicLine(const char* data, size_t len, EpisodicMessage& out) {
  JsonDocument d(&WorkingJsonAllocator::instance());
  if (!decodeDoc(data, len, d)) return false;
  out.id = d["id"] | "";
  out.sessionId = d["sid"] | "";
  out.tsHours = d["ts"] | (uint32_t)0;
  out.role = d["role"] | "";
  MsgKind k = MsgKind::Message;
  kindFromName(d["kind"] | "message", k);
  out.kind = k;
  out.text = d["text"] | "";
  out.blobPath = d["blob"] | "";
  out.tags = d["tags"] | "";
  return true;
}

// ---- civil date from an epoch-day number (Howard Hinnant's algorithm) -------
std::string AppendLogEpisodicStore::civilDate(uint32_t dayNum) {
  int64_t z = (int64_t)dayNum + 719468;
  int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  int64_t doe = z - era * 146097;                            // [0, 146096]
  int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;  // [0,399]
  int64_t y = yoe + era * 400;
  int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);     // [0,365]
  int64_t mp = (5 * doy + 2) / 153;                          // [0,11]
  int64_t d = doy - (153 * mp + 2) / 5 + 1;                  // [1,31]
  int64_t m = mp < 10 ? mp + 3 : mp - 9;                     // [1,12]
  y += (m <= 2);
  char buf[16];
  snprintf(buf, sizeof(buf), "%04lld-%02lld-%02lld", (long long)y, (long long)m,
           (long long)d);
  return std::string(buf);
}

// Inverse of civilDate: "2026-07-16.jsonl" -> epoch-day. Deriving the day from
// the NAME costs no read; the previous probe (decode the file's first record)
// returned nothing for a file under the probe size and silently produced day 0.
uint32_t dayNumFromName(const std::string& name) {
  int y = 0, m = 0, d = 0;
  if (name.size() < 10) return 0;
  if (sscanf(name.c_str(), "%4d-%2d-%2d", &y, &m, &d) != 3) return 0;
  if (m < 1 || m > 12 || d < 1 || d > 31) return 0;
  int64_t yy = y - (m <= 2);
  const int64_t era = (yy >= 0 ? yy : yy - 399) / 400;
  const unsigned yoe = (unsigned)(yy - era * 400);
  const unsigned doy = (unsigned)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  const int64_t days = era * 146097 + (int64_t)doe - 719468;
  return days < 0 ? 0 : (uint32_t)days;
}

bool parseDayStreamName(const char* name, uint32_t& day) {
  if (!name) return false;
  const size_t n = std::strlen(name);
  if (n != 16 || std::strcmp(name + 10, ".jsonl") != 0) return false;
  for (size_t i = 0; i < 10; ++i) {
    const bool dash = (i == 4 || i == 7);
    if (dash ? name[i] != '-' : (name[i] < '0' || name[i] > '9')) return false;
  }
  const std::string date(name, 10);   // "YYYY-MM-DD" fits the small-string buffer: no allocation
  const uint32_t d = dayNumFromName(date);
  // Canonical round trip: the name must be exactly what dayFile() writes for that
  // day, which rejects impossible dates ("2026-02-31") and pre-epoch years.
  // Day 0 (1970-01-01) is valid: rows written before the clock is set land there.
  if (AppendLogEpisodicStore::civilDate(d).compare(0, 10, name, 10) != 0) return false;
  day = d;
  return true;
}

std::string AppendLogEpisodicStore::dayFile(uint32_t dayNum) const {
  return dir_ + "/" + civilDate(dayNum) + ".jsonl";
}

namespace {
const char* kSessionsFile = "sessions.jsonl";

// Parse the trailing hex run of an id ("m0000000a" -> 10) for the id high-water.
uint32_t parseIdSuffix(const std::string& id) {
  size_t i = id.size();
  while (i > 0) {
    char c = id[i - 1];
    bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    if (!hex) break;
    --i;
  }
  if (i >= id.size()) return 0;
  uint32_t v = 0;
  for (size_t j = i; j < id.size(); ++j) {
    char c = id[j];
    uint32_t nib = (c <= '9') ? (c - '0') : ((c | 0x20) - 'a' + 10);
    v = v * 16 + nib;
  }
  return v;
}

// Split a buffer into lines, yielding each line's byte offset + content (newline
// stripped). A trailing partial line (no terminating '\n') is still yielded so a
// tolerant decoder can reject it.
void forEachLine(const std::string& buf,
                 const std::function<void(long, const std::string&)>& fn) {
  size_t start = 0;
  while (start < buf.size()) {
    size_t nl = buf.find('\n', start);
    size_t end = (nl == std::string::npos) ? buf.size() : nl;
    fn((long)start, buf.substr(start, end - start));
    if (nl == std::string::npos) break;
    start = nl + 1;
  }
}
}  // namespace

// ---- ring-boundary string conversions (CUM-185) -----------------------------
// The recent ring + index cache their strings in PSRAM (PsString); the public
// EpisodicMessage/EpisodicSession API stays std::string. These bridge the two.
AppendLogEpisodicStore::PsString AppendLogEpisodicStore::ps(const std::string& s) {
  PsString o;
  o.assign(s.data(), s.size());
  return o;
}
std::string AppendLogEpisodicStore::st(const PsString& s) {
  return std::string(s.data(), s.size());
}
AppendLogEpisodicStore::CachedMsg AppendLogEpisodicStore::cacheOf(const EpisodicMessage& m) {
  CachedMsg c;
  c.id = ps(m.id);
  c.sessionId = ps(m.sessionId);
  c.tsHours = m.tsHours;
  c.role = ps(m.role);
  c.kind = m.kind;
  c.text = ps(m.text);
  c.blobPath = ps(m.blobPath);
  c.tags = ps(m.tags);
  return c;
}
EpisodicMessage AppendLogEpisodicStore::msgOf(const CachedMsg& c) {
  EpisodicMessage m;
  m.id = st(c.id);
  m.sessionId = st(c.sessionId);
  m.tsHours = c.tsHours;
  m.role = st(c.role);
  m.kind = c.kind;
  m.text = st(c.text);
  m.blobPath = st(c.blobPath);
  m.tags = st(c.tags);
  return m;
}

// ---- sessions ---------------------------------------------------------------
void AppendLogEpisodicStore::addSession(const EpisodicSession& s) {
  for (auto& e : sessions_)
    if (e.id == s.id) { e = s; appendSessionRow(s); return; }  // upsert
  sessions_.push_back(s);
  appendSessionRow(s);
}

bool AppendLogEpisodicStore::setSessionStatus(const std::string& id, const std::string& status) {
  for (auto& e : sessions_)
    if (e.id == id) { e.status = status; appendSessionRow(e); return true; }
  return false;
}

void AppendLogEpisodicStore::appendSessionRow(const EpisodicSession& s) {
  JsonDocument d;
  d["id"] = s.id;
  d["started"] = s.startedHours;
  d["provider"] = s.provider;
  d["title"] = s.title;
  d["status"] = s.status;
  std::string line;
  serializeJson(d, line);
  line += '\n';
  fs_.append(dir_ + "/" + kSessionsFile, line);
}

std::vector<EpisodicSession> AppendLogEpisodicStore::sessions(const std::string& status) const {
  std::vector<EpisodicSession> out;
  for (const auto& s : sessions_)
    if (status.empty() || s.status == status) out.push_back(s);
  return out;
}

// ---- messages ---------------------------------------------------------------
AppendLogEpisodicStore::IdxRec AppendLogEpisodicStore::recordOf(const EpisodicMessage& m) {
  IdxRec r;
  r.tsHours = m.tsHours;
  r.dayNum = m.tsHours / 24;
  r.idSfx = epiIdSuffix(m.id);
  r.kind = m.kind;
  r.sessionId = ps(m.sessionId);
  r.blobHash = ps(blobHashOf(m.blobPath));
  return r;
}

void AppendLogEpisodicStore::holdRow(const EpisodicMessage& m, const std::string& line) {
  // DON'T index a record we couldn't durably write, but keep it in the RAM
  // recent-window so the current conversation's working set survives the vanished
  // card, and hold its line for flushHeld(). unpersisted_ > 0 also signals the
  // device to demote the SD tier.
  unpersisted_++;
  maxIdSuffix_ = std::max(maxIdSuffix_, parseIdSuffix(m.id));
  recent_.push_back(cacheOf(m));
  if ((int)recent_.size() > recentCap_)
    recent_.erase(recent_.begin(), recent_.begin() + (recent_.size() - recentCap_));
  if ((int)held_.size() >= kHeldMaxRows) {   // bounded: the oldest held row goes, counted
    held_.erase(held_.begin());
    heldDropped_++;
    unpersisted_--;   // no longer waiting for the card: unpersisted_ counts the held rows
  }
  held_.push_back(HeldRow{ps(line), recordOf(m)});
}

void AppendLogEpisodicStore::addMessage(const EpisodicMessage& m) {
  std::string line = encodeEpisodicLine(m);
  if (!held_.empty()) {
    // Rows are waiting for the card: queue behind them so the day-streams keep the
    // arrival order, then move a few (a refused move is the demote signal).
    holdRow(m, line);
    lastAppendOk_ = flushHeld(kInlineFlushRows) > 0;
    return;
  }
  long off = fs_.append(dayFile(m.tsHours / 24), line + "\n");
  lastAppendOk_ = off >= 0;
  if (off < 0) {   // FS append failed (mid-op SD loss)
    holdRow(m, line);
    return;
  }
  IdxRec r = recordOf(m);
  r.offset = (uint32_t)off;
  r.len = (uint32_t)line.size();
  growForLiveRow();
  index_.push_back(r);
  maxIdSuffix_ = std::max(maxIdSuffix_, parseIdSuffix(m.id));
  recent_.push_back(cacheOf(m));
  if ((int)recent_.size() > recentCap_)
    recent_.erase(recent_.begin(), recent_.begin() + (recent_.size() - recentCap_));
}

int AppendLogEpisodicStore::flushHeld(int maxRows) {
  // The held rows are already in the recent window, in arrival order, and nothing
  // was indexed after the first of them (addMessage queues behind them), so writing
  // them oldest first keeps the ring the index's newest rows, in the same order.
  int written = 0;
  while (written < maxRows && !held_.empty()) {
    HeldRow& h = held_.front();
    const long off = fs_.append(dayFile(h.rec.dayNum), st(h.line) + "\n");
    if (off < 0) break;
    IdxRec r = std::move(h.rec);
    r.offset = (uint32_t)off;
    r.len = (uint32_t)h.line.size();
    growForLiveRow();
    index_.push_back(std::move(r));
    held_.erase(held_.begin());
    if (unpersisted_ > 0) unpersisted_--;
    written++;
  }
  return written;
}

// ---- index growth (candidate 6, revised) ------------------------------------
void AppendLogEpisodicStore::topUpIndex() {
  // T1: hysteresis, so a small index is not reallocated on every message: the top-up fires
  // only once the free slots fall under half its target.
  if (index_.capacity() - index_.size() >= std::max<size_t>(1, freeTarget() / 2) || topUpBackoff_ > 0) return;
  try {
    index_.reserve(index_.size() + indexStep());   // strong guarantee: refused, nothing changed
  } catch (const std::bad_alloc&) {
    topUpBackoff_ = kTopUpBackoffRows;   // S3: not one failed allocation per message
  }
}

void AppendLogEpisodicStore::growForLiveRow() {
  if (topUpBackoff_ > 0) topUpBackoff_--;
  topUpIndex();
  if (index_.size() == index_.capacity()) index_.reserve(index_.size() + indexStep());
}

// The slice's room plus the slots kept for live appends (S2: the backfill does not eat them).
// The ask covers the slice (max with the slice's room) and stops where the cap allows.
bool AppendLogEpisodicStore::backfillRoom(int sliceRows) {
  const int room = std::min(sliceRows, indexCap_ - (int)index_.size());
  if (room <= 0) return true;
  const size_t size = index_.size(), need = (size_t)room + freeTarget();
  if (index_.capacity() - size >= need) return true;
  // T2: the cap clamp keeps the free-slot term, so at the cap the backfill never ends with the
  // index full (the first message after it would need the unguarded step).
  const size_t want = std::max(size + need, std::min(size + std::max(indexStep(), need), (size_t)indexCap_ + freeTarget()));
  try {
    index_.reserve(want);   // strong guarantee: refused, nothing changed
  } catch (const std::bad_alloc&) {
    return false;
  }
  return true;
}

bool AppendLogEpisodicStore::backfillRefused() {
  if (++bfMemRefusals_ < kBackfillMaxReadErrors) return true;   // no progress this step; later
  bfStats_.stalled = true;   // the existing stop: incomplete for this boot, the device logs it once
  return false;
}

bool AppendLogEpisodicStore::indexRowPasses(const MsgQuery& q, const IdxRec& r,
                                            uint32_t beforeSfx) const {
  if (beforeSfx && r.idSfx >= beforeSfx) return false;   // paging cursor
  if (!q.sessionId.empty() && q.sessionId != r.sessionId.c_str()) return false;
  if (!q.sessionVisible(st(r.sessionId))) return false;   // v3.7.0 read boundary
  if (!q.kindVisible(r.kind)) return false;
  if (q.sinceHours && r.tsHours < q.sinceHours) return false;
  if (q.beforeHours && r.tsHours >= q.beforeHours) return false;
  return true;
}

size_t AppendLogEpisodicStore::loadRecBlock(const MsgQuery& q, IdxRevIt it, uint32_t beforeSfx,
                                            RecBlock& blk) const {
  const IdxRec& r = *it;
  const long end = (long)r.offset + (long)r.len;
  long start = (long)r.offset;
  // Extend down over the older rows of the same day-stream while they stay
  // inside one window, but only as far as the oldest one the filters keep: a
  // sparse match never drags in a window of rows nobody asked for. A row out of
  // file order (a clock that jumped back appends an older day at the END of the
  // index) ends the run.
  for (auto j = std::next(it); j != index_.rend(); ++j) {
    if (j->dayNum != r.dayNum || (long)j->offset + (long)j->len > start) break;
    if (end - (long)j->offset > (long)kColdWindow) break;
    if (indexRowPasses(q, *j, beforeSfx)) start = (long)j->offset;
  }
  blk.day = r.dayNum;
  blk.start = start;
  blk.buf = readCard(dayFile(r.dayNum), start, end - start);
  blk.end = start + (long)blk.buf.size();
  return (size_t)(end - start);
}

bool AppendLogEpisodicStore::decodeFromBlock(const RecBlock& blk, const IdxRec& r,
                                             EpisodicMessage& out) {
  if (!blk.covers(r)) return false;
  return decodeEpisodicLine(blk.buf.data() + ((long)r.offset - blk.start), r.len, out);
}

// The call's card-read budget: its own tighter cap (MsgQuery.maxReads), else the store's.
static int indexReadCap(const MsgQuery& q) {
  return q.maxReads > 0 && q.maxReads < kIndexReadsPerCall ? q.maxReads : kIndexReadsPerCall;
}

bool AppendLogEpisodicStore::queryIndex(const MsgQuery& q, EpiCollector& col, EpiQueryInfo& info,
                                        uint32_t& examinedDay) const {
  const uint32_t beforeSfx = epiIdSuffix(q.before);
  int reads = 0;
  size_t bytes = 0;
  RecBlock blk;
  // The ring holds the index's newest rows, in the same order (unpersisted_ is
  // 0 on this path): serve those from RAM and spend the card-read budget only
  // on older rows. Once the backfill makes the index bigger than the ring this
  // is what keeps a search of recent history free of card reads. Each ring row
  // is matched to its index row (id and hour) before it is trusted; a mismatch
  // falls back to the card.
  const size_t ringN = recent_.size();
  size_t fromNewest = 0;
  for (auto it = index_.rbegin(); it != index_.rend(); ++it, ++fromNewest) {
    const IdxRec& r = *it;
    if (!indexRowPasses(q, r, beforeSfx)) continue;
    const CachedMsg* c = fromNewest < ringN ? &recent_[ringN - 1 - fromNewest] : nullptr;
    if (c && c->tsHours == r.tsHours && epiIdSuffix(st(c->id)) == r.idSfx) {
      examinedDay = r.dayNum;
      const int sc = col.consider(c->id.data(), c->id.size(), c->text.data(), c->text.size());
      if (!col.wants(sc)) continue;
      col.add(msgOf(*c), sc);
      if (col.done()) return false;
      continue;
    }
    if (!blk.covers(r)) {
      if (reads >= indexReadCap(q) || bytes >= kIndexBytesPerCall) {  // bounded, then paged
        // Resume in the INDEXED range, not the cold one: a byte cursor would
        // send the next call straight to the cold pass, which is bounded BELOW
        // each day's index floor - the rows in between would vanish. +1 so the
        // record we stopped at is included next time (the filter is exclusive).
        char idbuf[16];
        snprintf(idbuf, sizeof(idbuf), "m%08x", (unsigned)(r.idSfx + 1));
        info.nextBefore = idbuf;
        info.olderExists = true;
        return true;
      }
      bytes += loadRecBlock(q, it, beforeSfx, blk);
      reads++;
    }
    examinedDay = r.dayNum;
    EpisodicMessage m;
    if (!decodeFromBlock(blk, r, m)) continue;  // tolerant: torn line drops out
    if (col.offer(std::move(m))) return false;
  }
  return false;
}

uint32_t AppendLogEpisodicStore::queryRing(const MsgQuery& q, EpiCollector& col) const {
  const uint32_t beforeSfx = epiIdSuffix(q.before);
  uint32_t examinedDay = 0;
  for (auto it = recent_.rbegin(); it != recent_.rend(); ++it) {
    // Run the pre-filters first (only the id/session bridges below allocate a small
    // transient std::string; the kind/time checks are alloc-free), then score the
    // text IN PLACE, so only a row that enters the page pays for the full
    // CachedMsg -> EpisodicMessage conversion.
    if (beforeSfx && epiIdSuffix(st(it->id)) >= beforeSfx) continue;
    if (!q.sessionId.empty() && q.sessionId != it->sessionId.c_str()) continue;
    if (!q.sessionVisible(st(it->sessionId))) continue;   // v3.7.0 read boundary
    if (!q.kindVisible(it->kind)) continue;
    if (q.sinceHours && it->tsHours < q.sinceHours) continue;
    if (q.beforeHours && it->tsHours >= q.beforeHours) continue;
    examinedDay = it->tsHours / 24;
    const int sc = col.consider(it->id.data(), it->id.size(), it->text.data(), it->text.size());
    if (!col.wants(sc)) continue;
    col.add(msgOf(*it), sc);
    if (col.done()) break;
  }
  return examinedDay;
}

uint32_t AppendLogEpisodicStore::indexFloorDay() const {
  return index_.empty() ? 0 : index_.front().dayNum;
}

std::vector<EpisodicMessage> AppendLogEpisodicStore::query(const MsgQuery& q) const {
  return query(q, nullptr);
}

std::vector<EpisodicMessage> AppendLogEpisodicStore::query(const MsgQuery& q,
                                                          EpiQueryInfo* info) const {
  EpiQueryInfo local;
  std::vector<EpisodicMessage> out;
  if (!q.after.empty()) {   // the forward cursor, oldest first (lane H)
    queryAfter(q, out, local);
    if (info) *info = local;
    return out;
  }
  // One collector for every tier below, so the ring, the index and the cold
  // pass share one text rule, one page and one ranking (CUM-515).
  EpiCollector col(q, out);
  if (col.impossible()) {   // only common words: nothing can match, read nothing
    if (info) *info = local;
    return out;
  }
  // Whole history resident -> answer from the PSRAM ring with zero FS reads.
  // Serve from the RAM ring when the whole history fits it OR when SD writes have
  // been failing (unpersisted_ > 0): the index then points at an unreliable/absent
  // card, so the recent window is the best available answer (graceful degradation).
  // ⚠ "the ring holds every INDEXED row" is not "the ring holds every row": when
  // the boot scan truncated, the ring can be resident and still be missing months
  // of on-card history. A cold-scan request must therefore beat this fast path,
  // or the deep query silently answers from the newest 256 rows.
  // A byte cursor ("<day>:<off>") is a COLD-region continuation: the ring and
  // the index have already been paged past, so every ring path must yield to
  // the cold pass. queryRing/the index loop key off `epiIdSuffix(before)`, which
  // would parse a byte cursor's trailing digits as a bogus hex id - re-emitting
  // recent rows on every page, or (on a broad query) filling the page from the
  // ring and handing back an id cursor that never re-enters the cold scan, so
  // deep history below the first cold page becomes unreachable. Both are only
  // visible when the ring is resident AND the boot scan truncated (recentCap 512
  // on-device with one large active day-stream) - the shipped config, which the
  // small-ring host tests never hit.
  const bool byteCursor = q.before.find(':') != std::string::npos;
  const bool coldWanted = q.coldScan && hydrateTruncated_;
  if (unpersisted_ > 0 || (ringResident() && !coldWanted && !byteCursor)) {
    const uint32_t ringDay = queryRing(q, col);
    // A full page stopped inside the ring: report the day it reached.
    if (col.full() && ringDay) local.searchedToDay = ringDay;
    else if (!recent_.empty()) local.searchedToDay = recent_.front().tsHours / 24;
    local.olderExists = hydrateTruncated_;
    local.matched = col.matched();
    if (info) *info = local;
    return out;
  }

  // Index-first: cheap filters off the in-RAM index (out-of-window day files are
  // never opened); read + text-filter only the survivors, newest-first, until the
  // collector is done (unranked: `limit` rows) or the read budget runs out.
  bool indexCapped = false;
  uint32_t examinedDay = 0;
  if (ringResident() && !byteCursor) {
    // Every indexed row is ALSO in the RAM ring: reading them back off the card
    // would be ~100 ms per row for data already in memory. (Measured: a
    // 490-row index took ~60 s of SD opens and wedged the web task.) A byte
    // cursor has paged past the ring already, so skip it and fall to the cold
    // pass below.
    examinedDay = queryRing(q, col);
  } else if (!byteCursor) {
    indexCapped = queryIndex(q, col, local, examinedDay);
  }
  // How far back this call looked. A walk that stopped early (budget or a full
  // page) reports the day it reached, not the index floor: "searched back to
  // <floor>" on a call that read one day of a deep index told the model there
  // was nothing more to find, when the rest was one cursor away.
  local.searchedToDay = (indexCapped || col.full()) && examinedDay ? examinedDay : indexFloorDay();

  // The index floor is not the history floor: everything the boot scan could not
  // afford is still on the card. Walk it only when the caller opted in AND the
  // hot pass came up short - a full window is what the caller asked for.
  if (indexCapped) {
    // Stopped on the read budget - the cursor is already set; do not also spend
    // this call's budget on the cold pass.
  } else if (col.full()) {
    // The page filled from the index: hand back the cursor that continues below
    // it. Without this a caller with a small window can never page past the
    // first screen of history. It is the oldest row EXAMINED: unranked that is
    // the last row returned; ranked, the bottom of the window it ranked.
    local.nextBefore = col.lastExamined();
    local.olderExists = true;
  } else if (q.coldScan) {
    queryCold(q, col, local);
  } else if (hydrateTruncated_) {
    local.olderExists = true;
  }

  local.matched = col.matched();
  if (info) *info = local;
  return out;
}

// ---- day-stream helpers -----------------------------------------------------
EpiPsVec<uint32_t> AppendLogEpisodicStore::dayStreams() const {
  EpiPsVec<uint32_t> days;
  fs_.forEachName(dir_, [&](const char* name) {
    uint32_t day = 0;
    if (parseDayStreamName(name, day)) days.push_back(day);
  });
  std::sort(days.begin(), days.end());
  days.erase(std::unique(days.begin(), days.end()), days.end());
  return days;
}

long AppendLogEpisodicStore::indexFloorOf(uint32_t day) const {
  // A linear pass, not a binary search: a clock that jumped back can append an
  // older day's row at the END of the index, and missing it here would make the
  // backfill index that row a second time.
  long floor = -1;
  for (const auto& r : index_)
    if (r.dayNum == day && (floor < 0 || (long)r.offset < floor)) floor = (long)r.offset;
  return floor;
}

namespace {
// Visit the '\n'-separated lines of `buf` newest first, as (offset in buf,
// length). Empty lines are skipped. Stops when `fn` returns true.
template <class Fn>
void forEachLineNewestFirst(const std::string& buf, Fn fn) {
  size_t e = buf.size();
  while (e > 0) {
    if (buf[e - 1] == '\n') { --e; continue; }
    size_t s = e;
    while (s > 0 && buf[s - 1] != '\n') --s;
    if (fn(s, e - s)) return;
    e = s;
  }
}
}  // namespace

AppendLogEpisodicStore::WinRead AppendLogEpisodicStore::readBackWindow(
    const std::string& path, long end, size_t window, size_t maxWindow, BackWindow& w) const {
  w.buf.clear();
  w.bytesRead = 0;
  w.first = end;
  if (window == 0) window = kColdWindow;
  if (maxWindow < window) maxWindow = window;
  long start = end > (long)window ? end - (long)window : 0;
  w.start = start;
  std::string buf = readCard(path, start, end - start);
  w.bytesRead = buf.size();
  if (buf.empty()) return WinRead::Empty;
  // A record boundary inside the window is a '\n' BEFORE its last byte: when
  // `end` is a record start, the last byte is the newest record's own
  // terminator, and treating it as a boundary would yield an empty window that
  // never moves `end` (a record longer than the window directly below the index
  // floor stalled the cold cursor that way).
  auto hasBoundary = [](const std::string& b) {
    return b.size() >= 2 && std::memchr(b.data(), '\n', b.size() - 1) != nullptr;
  };
  size_t win = (size_t)(end - start);
  while (start > 0 && !hasBoundary(buf)) {
    if (win >= maxWindow) { w.start = start; return WinRead::Stubborn; }
    // Grow backward: read only the earlier bytes (doubling, capped) and prepend.
    long add = (long)std::min(win, maxWindow - win);
    if (add > start) add = start;
    std::string head = readCard(path, start - add, add);
    if (head.empty()) { w.start = start; return WinRead::Empty; }
    w.bytesRead += head.size();
    head.append(buf);
    buf.swap(head);
    start -= add;
    win += (size_t)add;
  }
  w.start = start;
  long first = start;
  if (start > 0) {
    const size_t nl = buf.find('\n');   // before the last byte (hasBoundary)
    first = start + (long)nl + 1;
    buf.erase(0, nl + 1);
  }
  w.first = first;
  w.buf.swap(buf);
  return WinRead::Ok;
}

// ---- cold query -------------------------------------------------------------
// Reads day-streams the boot scan never indexed. Two rules make this safe to run
// inside a turn: a per-call budget (kColdMaxFiles / kColdMaxBytes) and a
// byte-resolution cursor, so a caller pages instead of ever asking for "all of
// it". Within a file the read is BACKWARD in kColdWindow chunks; each chunk
// drops its own partial head record and hands that boundary to the next (older)
// chunk, so a record straddling a boundary is read whole exactly once.
void AppendLogEpisodicStore::queryCold(const MsgQuery& q, EpiCollector& col,
                                       EpiQueryInfo& info) const {
  // Where to start: an explicit byte cursor, else just below the index floor.
  uint32_t curDay = 0;
  long     curEnd = -1;         // exclusive byte bound within curDay (-1 = whole file)
  const size_t colon = q.before.find(':');
  if (colon != std::string::npos) {
    curDay = (uint32_t)std::strtoul(q.before.substr(0, colon).c_str(), nullptr, 10);
    curEnd = std::strtol(q.before.substr(colon + 1).c_str(), nullptr, 10);
  }

  // Day-streams by name (the one day-stream rule), oldest first.
  const EpiPsVec<uint32_t> days = dayStreams();

  // ⚠ The unindexed region is PER FILE, not "every day below the index floor".
  // The boot scan reads each day-stream's TAIL, so the newest file can hold
  // thousands of rows the index never saw while its day is above the floor.
  // Anchoring on a single global floor skipped exactly the file that mattered
  // (a 1.7 MB day-stream, live on hardware). Per day: everything below the
  // oldest INDEXED offset in that same file is cold.
  std::map<uint32_t, uint32_t> floorOfDay;
  for (const auto& r : index_) {
    auto it2 = floorOfDay.find(r.dayNum);
    if (it2 == floorOfDay.end() || r.offset < it2->second) floorOfDay[r.dayNum] = r.offset;
  }

  int    files = 0;
  size_t bytes = 0;
  bool   more = false;
  // Where a budget-limited pass stopped, in FILE coordinates. Reporting the
  // day alone (with offset 0) reads as "this day is finished" and the next call
  // skips the file - losing everything below the point we actually reached.
  uint32_t stopDay = 0;
  long     stopOff = 0;

  for (auto it = days.rbegin(); it != days.rend(); ++it) {
    const uint32_t dayNum = *it;
    const std::string path = dayFile(dayNum);
    const long fsize = fs_.size(path);
    if (fsize <= 0) continue;

    // This file's exclusive upper byte bound: the cursor if we are resuming
    // inside it, else this day's own index floor, else the whole file.
    long end = fsize;
    auto fit = floorOfDay.find(dayNum);
    if (fit != floorOfDay.end()) end = (long)fit->second;
    if (curEnd >= 0) {                       // resuming from a cursor
      if (dayNum > curDay) continue;         // newer than the cursor - already paged
      // Clamped to the file: the cursor comes from the caller (a model can echo
      // a stale or invented one), and an offset past the end would otherwise
      // walk down to the data one empty read at a time, outside the byte budget.
      if (dayNum == curDay) end = std::min(curEnd, fsize);
    }
    if (end <= 0) continue;

    if (files >= kColdMaxFiles || bytes >= kColdMaxBytes) {
      more = true; stopDay = dayNum; stopOff = end; break;
    }
    files++;
    info.searchedToDay = dayNum;

    while (end > 0) {
      if (bytes >= kColdMaxBytes) { more = true; stopDay = dayNum; stopOff = end; break; }
      // Read backward one window at a time, growing only when a single record
      // spans the whole window (rare - a big tool_output row).
      BackWindow w;
      const WinRead rd = readBackWindow(path, end, kColdWindow, kColdWindowMax, w);
      bytes += w.bytesRead;
      if (rd == WinRead::Empty) break;       // the file would not read: on to older ones
      if (rd == WinRead::Stubborn) {         // one record longer than the window cap
        if (w.start <= 0) break;
        end = w.start;                       // skip that span, keep going older
        continue;
      }
      bool pageDone = false;
      forEachLineNewestFirst(w.buf, [&](size_t off, size_t len) {
        EpisodicMessage m;
        if (!decodeEpisodicLine(w.buf.data() + off, len, m)) return false;   // tolerant
        info.searchedToDay = m.tsHours / 24;
        // The cold rows sit below the id range, so no cursor filter (beforeSfx 0);
        // the read boundary holds here too.
        if (!epiPassesFilters(q, m, 0)) return false;
        if (!col.offer(std::move(m))) return false;
        // Page done (see EpiCollector::done): resume EXACTLY below the row just emitted.
        info.nextBefore = std::to_string((unsigned long)dayNum) + ":" +
                          std::to_string((long long)(w.first + (long)off));
        pageDone = true;
        return true;
      });
      if (pageDone) {
        info.olderExists = true;
        info.coldFiles = files;
        info.coldBytes = bytes;
        return;
      }
      end = w.first;
    }
    if (more) break;
  }

  if (more) {
    info.olderExists = true;
    info.nextBefore = std::to_string((unsigned long)stopDay) + ":" +
                      std::to_string((long long)stopOff);
  }
  info.coldFiles = files;
  info.coldBytes = bytes;
}

// ---- the after cursor (lane H of the history fix) ---------------------------------
// The fold reads a chat forward from the summary's last row (thru): oldest first, a page
// at a time, the same per-call budgets as the backward reads (this runs under the shared
// memory::Lock too). Three tiers, oldest rows first: the cold region (rows the boot scan
// never indexed, coldScan only), then the ring or the index.
namespace {
std::string byteCursor(uint32_t day, long off) {
  return std::to_string((unsigned long)day) + ":" + std::to_string((long long)off);
}
std::string idCursor(uint32_t sfx) {
  char b[16];
  snprintf(b, sizeof(b), "m%08x", (unsigned)sfx);
  return b;
}
// A span the card would not give back: the first one a call meets is kept (the caller
// pages on and meets the next).
void noteUnreadable(EpiQueryInfo& info, uint32_t day, long from, long to, size_t at = 0) {
  if (!info.unreadable.empty()) return;
  info.unreadable = byteCursor(day, from) + "-" + std::to_string((long long)to);
  info.unreadableAt = at;
}
bool pageFull(const MsgQuery& q, const std::vector<EpisodicMessage>& out) {
  return q.limit > 0 && (int)out.size() >= q.limit;
}
// A day-stream of rows stored before the clock was set (boot-relative hours): its ids
// interleave with the dated days', so the card alone cannot put it in id order.
bool noClockDay(uint32_t day) { return day < kClockValidHours / 24u; }
}  // namespace

namespace {
// The id of the last row a cold page served, carried in its byte cursor ("<day>:<off>:<sfx>", lane E2-SRCH5): the
// next page's indexed rows start after it. A cursor of two parts (an earlier build's) carries none (0).
uint32_t byteCursorSfx(const std::string& after) {
  const size_t first = after.find(':');
  const size_t second = first == std::string::npos ? first : after.find(':', first + 1);
  return second == std::string::npos ? 0 : (uint32_t)std::strtoul(after.c_str() + second + 1, nullptr, 10);
}
}  // namespace

void AppendLogEpisodicStore::queryAfter(const MsgQuery& q, std::vector<EpisodicMessage>& out,
                                        EpiQueryInfo& info) const {
  out.clear();
  const bool byteCur = q.after.find(':') != std::string::npos;
  const uint32_t afterSfx = byteCur ? byteCursorSfx(q.after) : epiIdSuffix(q.after);
  const EpiAfterFilter f(q, afterSfx);
  if (f.impossible()) return;
  // The rows the boot scan left unindexed are a prefix of each dated day-stream. An after read walks them whenever one
  // may be newer than the cursor (its reader, the fold, starts from the summary's last row and must never anchor past
  // rows it did not read), under the cold budget, and serves them with the indexed rows newer than the cursor as one
  // run in id order (lane E2-SRCH5: the device's own first rows are indexed with the smallest ids while older rows are
  // not, so neither "every indexed row is newer than the cold ones" nor "a cursor above the smallest indexed id is past
  // the cold region" holds).
  std::map<uint32_t, uint32_t> floorOfDay;
  bool belowIndex = false;
  if (hydrateTruncated_) {
    floorOfDay = coldFloors();
    belowIndex = byteCur || coldRowAfter(dayStreams(), floorOfDay, afterSfx);
  }
  if (byteCur && !belowIndex) {   // a cold cursor on a store whose index has no gap left
    info.cursorStale = true;
    return;
  }
  if (!belowIndex) return indexAfter(q, afterSfx, out, info);
  std::vector<EpisodicMessage> cold, idx;
  const bool whole = queryAfterCold(q, f, afterSfx, floorOfDay, cold, info);
  if (!whole && cold.empty()) {   // nothing read: its byte cursor (carrying the cursor's id) or the span it named stands
    if (std::count(info.nextAfter.begin(), info.nextAfter.end(), ':') == 1) info.nextAfter += ":" + std::to_string(afterSfx);
    return;
  }
  const std::string coldNext = info.nextAfter;
  const size_t coldSpanAt = info.unreadable.empty() ? SIZE_MAX : info.unreadableAt;
  info.newerExists = false;
  info.nextAfter.clear();
  // The indexed rows are read off the card only when one of them comes before the cold rows' end (an ordinary store
  // has none: the index starts above the cold region); the smallest one is known from RAM.
  const uint32_t coldLast = cold.empty() ? 0 : epiIdSuffix(cold.back().id);
  const uint32_t idxFirst = firstIndexedAfter(q, afterSfx);
  if (idxFirst != UINT32_MAX && (whole || idxFirst < coldLast)) indexAfter(q, afterSfx, idx, info);
  const size_t idxSpanAt = coldSpanAt == SIZE_MAX && !info.unreadable.empty() ? info.unreadableAt : SIZE_MAX;
  // Cold rows are served only below the first indexed row not fetched: none of those is skipped by the next cursor.
  const bool idxMore = info.newerExists || (idx.empty() && idxFirst != UINT32_MAX);
  const uint32_t horizon = !idxMore ? UINT32_MAX
                           : idx.empty() ? idxFirst
                                         : firstIndexedAfter(q, epiIdSuffix(idx.back().id));
  mergeAfter(q, cold, whole, coldNext, idx, idxMore, horizon, coldSpanAt, idxSpanAt, out, info);
}

uint32_t AppendLogEpisodicStore::firstIndexedAfter(const MsgQuery& q, uint32_t afterSfx) const {
  const AfterCands c = afterCandidates(q, EpiAfterFilter(q, afterSfx), 1);
  return c.empty() ? UINT32_MAX : c.front().first;
}

void AppendLogEpisodicStore::indexAfter(const MsgQuery& q, uint32_t from, std::vector<EpisodicMessage>& out,
                                        EpiQueryInfo& info) const {
  const EpiAfterFilter rest(q, from);
  if (unpersisted_ > 0 && !ringResident()) {
    queryAfterFailing(q, rest, from, out, info);
    return;
  }
  if (unpersisted_ > 0 || ringResident())
    queryAfterRing(q, rest, out, info);
  else
    queryAfterIndex(q, rest, out, info);
}

void AppendLogEpisodicStore::mergeAfter(const MsgQuery& q, std::vector<EpisodicMessage>& cold, bool whole,
                                        const std::string& coldNext, std::vector<EpisodicMessage>& idx, bool idxMore,
                                        uint32_t horizon, size_t coldSpanAt, size_t idxSpanAt,
                                        std::vector<EpisodicMessage>& out, EpiQueryInfo& info) const {
  const uint32_t coldLast = cold.empty() ? 0 : epiIdSuffix(cold.back().id);
  size_t i = 0, j = 0, spanAt = SIZE_MAX;
  bool lastCold = false;
  for (;;) {
    if (i == coldSpanAt || j == idxSpanAt) spanAt = std::min(spanAt, out.size());
    const bool idxOk = j < idx.size() && (whole || epiIdSuffix(idx[j].id) < coldLast);
    const bool coldOk = i < cold.size() && epiIdSuffix(cold[i].id) < horizon;
    if (pageFull(q, out) || (!coldOk && !idxOk)) break;
    lastCold = coldOk && (!idxOk || epiIdSuffix(cold[i].id) < epiIdSuffix(idx[j].id));
    out.push_back(std::move(lastCold ? cold[i++] : idx[j++]));
  }
  if (spanAt == SIZE_MAX) info.unreadable.clear();   // a span past this page is met again by the next one
  info.unreadableAt = spanAt == SIZE_MAX ? 0 : spanAt;
  info.matched = (int)out.size();
  info.newerExists = i < cold.size() || j < idx.size() || idxMore || !whole;
  info.nextAfter.clear();
  if (!info.newerExists || out.empty()) return;
  const uint32_t last = epiIdSuffix(out.back().id);
  // Every cold row read was served and the walk stopped mid-way: it goes on from its byte cursor, past this row.
  const bool onCold = lastCold && i == cold.size() && !whole && !coldNext.empty() && coldNext.find(':') != std::string::npos;
  info.nextAfter = onCold ? coldNext.substr(0, coldNext.find(':', coldNext.find(':') + 1)) + ":" + std::to_string(last)
                          : idCursor(last);
}

void AppendLogEpisodicStore::queryAfterFailing(const MsgQuery& q, const EpiAfterFilter& f, uint32_t from,
                                               std::vector<EpisodicMessage>& out, EpiQueryInfo& info) const {
  // The card is failing: only the RAM ring answers, and only when it holds the row right
  // after the cursor (it is a contiguous suffix of arrivals). Otherwise nothing: a reader
  // that takes an empty page for the end must never see a gap as the history.
  const bool covers = !recent_.empty() && (uint64_t)epiIdSuffix(st(recent_.front().id)) <= (uint64_t)from + 1;
  if (covers) queryAfterRing(q, f, out, info);
  else info.olderExists = true;
}

void AppendLogEpisodicStore::queryAfterRing(const MsgQuery& q, const EpiAfterFilter& f,
                                            std::vector<EpisodicMessage>& out, EpiQueryInfo& info) const {
  // In id order: rows stored before the clock was set sit in the day-0 stream, ahead of
  // their ids, after a restart.
  std::vector<std::pair<uint32_t, size_t>> rows;
  for (size_t i = 0; i < recent_.size(); i++) {
    const CachedMsg& c = recent_[i];
    const uint32_t sfx = epiIdSuffix(st(c.id));
    if (!f.newer(sfx)) continue;
    if (!q.sessionId.empty() && q.sessionId != c.sessionId.c_str()) continue;
    if (!q.sessionVisible(st(c.sessionId))) continue;   // v3.7.0 read boundary
    if (!q.kindVisible(c.kind)) continue;
    if (q.sinceHours && c.tsHours < q.sinceHours) continue;
    if (q.beforeHours && c.tsHours >= q.beforeHours) continue;
    if (!f.text(c.text.data(), c.text.size())) continue;
    rows.push_back({sfx, i});
  }
  std::stable_sort(rows.begin(), rows.end(),
                   [](const std::pair<uint32_t, size_t>& a, const std::pair<uint32_t, size_t>& b) { return a.first < b.first; });
  for (const auto& r : rows) {
    if (pageFull(q, out)) {
      info.newerExists = true;
      info.nextAfter = out.back().id;   // the newest served: everything older was served
      return;
    }
    out.push_back(msgOf(recent_[r.second]));
    info.matched++;
  }
}

size_t AppendLogEpisodicStore::loadRecBlockFwd(const MsgQuery& q, const EpiAfterFilter& f, size_t i,
                                               RecBlock& blk) const {
  const IdxRec& r = index_[i];
  const long start = (long)r.offset;
  long end = start + (long)r.len;
  // Run up over the newer rows of the same day-stream while they stay inside one window,
  // only as far as the newest one the filters keep (a sparse match reads only itself). A
  // row out of file order ends the run.
  for (size_t j = i + 1; j < index_.size(); j++) {
    const IdxRec& x = index_[j];
    if (x.dayNum != r.dayNum || (long)x.offset < end) break;
    if ((long)x.offset + (long)x.len - start > (long)kColdWindow) break;
    if (f.newer(x.idSfx) && indexRowPasses(q, x, 0)) end = (long)x.offset + (long)x.len;
  }
  blk.day = r.dayNum;
  blk.start = start;
  blk.buf = readCard(dayFile(r.dayNum), start, end - start);
  blk.end = start + (long)blk.buf.size();
  return (size_t)(end - start);
}

AppendLogEpisodicStore::AfterCands AppendLogEpisodicStore::afterCandidates(const MsgQuery& q, const EpiAfterFilter& f,
                                                                           size_t want) const {
  // The candidates in id order, never the index's (rows stored before the clock was set sit
  // in the day-0 stream, ahead of their ids): the `want` smallest ids newer than the cursor,
  // one more than the page holds so a newer row is known to remain. A max-heap keeps them.
  AfterCands heap;
  for (size_t i = 0; i < index_.size() && want; i++) {
    const IdxRec& r = index_[i];
    if (!f.newer(r.idSfx) || !indexRowPasses(q, r, 0)) continue;
    if (heap.size() < want) {
      heap.push_back({r.idSfx, i});
      std::push_heap(heap.begin(), heap.end());
    } else if (r.idSfx < heap.front().first) {
      std::pop_heap(heap.begin(), heap.end());
      heap.back() = {r.idSfx, i};
      std::push_heap(heap.begin(), heap.end());
    }
  }
  std::sort_heap(heap.begin(), heap.end());   // ascending ids
  return heap;
}

// One indexed candidate of an after read into the page: from the RAM ring when it holds the
// row (matched by id and hour), else off the card in a forward block. False when the per-call
// read budget stopped the call (its cursor set: the next call starts exactly at this row).
bool AppendLogEpisodicStore::serveAfterRow(AfterPage& p, size_t pos, AfterReads& rd) const {
  const IdxRec& r = index_[pos];
  const size_t n = index_.size(), ringN = recent_.size();
  const size_t fromNewest = n - 1 - pos;
  const CachedMsg* c = fromNewest < ringN ? &recent_[ringN - 1 - fromNewest] : nullptr;
  if (c && c->tsHours == r.tsHours && epiIdSuffix(st(c->id)) == r.idSfx) {
    if (p.f.text(c->text.data(), c->text.size())) {
      p.out.push_back(msgOf(*c));
      p.info.matched++;
    }
    return true;
  }
  if (!rd.blk.covers(r)) {
    bool go = true;
    if (!loadBlock(p, pos, rd, go)) return go;
  }
  EpisodicMessage m;
  if (!decodeFromBlock(rd.blk, r, m)) return true;   // tolerant: a torn line drops out
  if (!p.f.text(m.text.data(), m.text.size())) return true;
  p.out.push_back(std::move(m));
  p.info.matched++;
  return true;
}

// The block holding the row at `pos`, read unless the budget is spent or the row lies in a span known unreadable.
// False: the row is not served from it (`go`: the page goes on). E2-Z75 (z73-span-naming:2): a row past a block that
// would not read is in the span already named (the rest of that day-stream, as on the cold side); one the memory
// knows is named without a read.
bool AppendLogEpisodicStore::loadBlock(AfterPage& p, size_t pos, AfterReads& rd, bool& go) const {
  const IdxRec& r = index_[pos];
  const bool naming = p.q.nameIndexSpans;   // round 2: the earlier engine's readers read as before (the row drops out)
  const long off = (long)r.offset;
  if (naming && r.dayNum == rd.failDay && off >= rd.failFrom && off < rd.failTo) return go = true, false;
  if (naming && badAt(r.dayNum, off)) return go = indexSpan(p, r, off, badTo(r.dayNum), rd), false;
  if (rd.reads > 0 && (rd.reads >= kIndexReadsPerCall || rd.bytes >= kIndexBytesPerCall)) {
    p.info.newerExists = true;
    p.info.nextAfter = idCursor(r.idSfx ? r.idSfx - 1 : 0);
    return go = false, false;
  }
  const bool answered = fs_.cardAnswers();
  const long len = (long)loadRecBlockFwd(p.q, p.f, pos, rd.blk);
  rd.bytes += (size_t)len;
  rd.reads++;
  return !naming || blockRead(p, r, len, answered, rd, go);
}

// Engine 2's read of an indexed block: one that reads forgets a span it retried (round 2, as the cold walk does);
// one that will not read is remembered and named for its own byte range only.
bool AppendLogEpisodicStore::blockRead(AfterPage& p, const IdxRec& r, long len, bool answered, AfterReads& rd,
                                       bool& go) const {
  if (!rd.blk.buf.empty()) {
    const long retry = retryFrom(r.dayNum);
    if (retry >= 0 && rd.blk.start <= retry && retry < rd.blk.end) forgetBad(r.dayNum);
    return true;
  }
  // Closing (spans-and-engine1:0, ruling 159): a block that will not read gives up the rest of that day's indexed rows
  // for the epoch: one span, one failing read a day, never a page per failed block.
  const long off = (long)r.offset;
  const long to = std::max(off + len, runEnd(r));
  rememberBad(r.dayNum, off, answered, to);
  return go = indexSpan(p, r, off, to, rd), false;
}

// Ruling 159 (the cold walk's rule in the indexed region): the end of `r`'s day-stream's last indexed row as it is
// now. No probe and no further read of that day this epoch; rows appended after the fault lie past it.
long AppendLogEpisodicStore::runEnd(const IdxRec& r) const {
  long end = (long)r.offset + (long)r.len;
  for (const IdxRec& x : index_)
    if (x.dayNum == r.dayNum) end = std::max(end, (long)x.offset + (long)x.len);
  return end;
}

// Lane E2-Z75 (z73-span-naming:2): a block of the indexed region that would not read is named like a cold span (one a
// page: at a second the page ends before this row, and the next page names it); its rows are not read again.
bool AppendLogEpisodicStore::indexSpan(AfterPage& p, const IdxRec& r, long from, long to, AfterReads& rd) const {
  if (!p.info.unreadable.empty()) {
    p.info.newerExists = true;
    p.info.nextAfter = idCursor(r.idSfx ? r.idSfx - 1 : 0);
    return false;
  }
  rd.failDay = r.dayNum;
  rd.failFrom = from;
  rd.failTo = to;
  noteUnreadable(p.info, r.dayNum, from, to, p.out.size());
  return true;
}

void AppendLogEpisodicStore::queryAfterIndex(const MsgQuery& q, const EpiAfterFilter& f,
                                             std::vector<EpisodicMessage>& out, EpiQueryInfo& info) const {
  const size_t n = index_.size();
  const size_t want = q.limit > 0 ? (size_t)q.limit - out.size() + 1 : n;
  const AfterCands heap = afterCandidates(q, f, want);
  const bool more = heap.size() >= want && want < n;   // a newer candidate may lie past the kept ones
  AfterPage page{q, f, out, info};
  AfterReads rd;
  for (const AfterCand& cand : heap) {
    if (pageFull(q, out)) {
      info.newerExists = true;
      info.nextAfter = out.back().id;   // the newest served: every smaller id was served
      return;
    }
    if (!serveAfterRow(page, cand.second, rd)) return;
  }
  if (more && !heap.empty()) {   // the text filter thinned the kept candidates: page on after the last
    info.newerExists = true;
    info.nextAfter = idCursor(heap.back().first);
  }
}

bool AppendLogEpisodicStore::probeRecordAt(const std::string& path, long pos, long end, long& start,
                                           uint32_t& idSfx, size_t& bytes) const {
  if (pos >= end) return false;
  long len = std::min<long>((long)kColdWindow, end - pos);
  std::string buf = readCard(path, pos, len);
  bytes += buf.size();
  if (buf.empty()) return false;
  // A position inside a record: its record starts after the next newline.
  size_t s = 0;
  if (pos > 0) {
    const size_t nl = buf.find('\n');
    if (nl == std::string::npos) return false;
    s = nl + 1;
  }
  const size_t e = buf.find('\n', s);
  if (e == std::string::npos) return false;
  EpisodicMessage m;
  if (!decodeEpisodicLine(buf.data() + s, e - s, m)) return false;
  start = pos + (long)s;
  idSfx = epiIdSuffix(m.id);
  return true;
}

void AppendLogEpisodicStore::coldAfterStart(const EpiPsVec<uint32_t>& days,
                                            const std::map<uint32_t, uint32_t>& floorOfDay, uint32_t afterSfx,
                                            size_t& dayIdx, long& off, size_t& bytes) const {
  // The day: the last one whose first record is at or before the cursor (ids are minted
  // in arrival order, and day-streams hold arrival order). A day that will not read is
  // taken as newer: the walk then starts earlier and skips, never later and loses rows.
  // The no-clock streams sort first and hold ids out of day order: the search runs over the
  // dated days only, so the walk starts at the cursor's own day and a page the budget cuts
  // continues past the cursor row (queryAfterCold stops at a no-clock stream with cold bytes).
  // Lane E2-SRCH5: only among the days before the last one with cold bytes. The device's own first rows (the smallest
  // ids) open the day it first ran in, the newest one, so that day's first record says nothing of where the cursor
  // sits; a walk that starts one day early reads on into it.
  size_t first = 0;
  while (first < days.size() && noClockDay(days[first])) first++;
  dayIdx = first;
  off = 0;
  if (first >= days.size()) return;
  size_t lastCold = first;
  for (size_t i = days.size(); i-- > first;)
    if (coldEndOf(days[i], floorOfDay) > 0) {
      lastCold = i;
      break;
    }
  size_t lo = first, hi = lastCold;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    long s = 0;
    uint32_t sfx = 0;
    const std::string path = dayFile(days[mid]);
    if (probeRecordAt(path, 0, coldBound(days[mid], fs_.size(path)), s, sfx, bytes) && sfx <= afterSfx) {
      dayIdx = mid;
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  // Inside the day's cold bytes: a record start at or before the cursor, within a window of it.
  const std::string path = dayFile(days[dayIdx]);
  long lowOff = 0, highOff = coldBound(days[dayIdx], coldEndOf(days[dayIdx], floorOfDay));   // never a bad span
  while (highOff - lowOff > (long)kColdWindow) {
    const long mid = lowOff + (highOff - lowOff) / 2;
    long s = 0;
    uint32_t sfx = 0;
    if (!probeRecordAt(path, mid, highOff, s, sfx, bytes) || s >= highOff) {
      highOff = mid;
    } else if (sfx <= afterSfx) {
      lowOff = s;
    } else {
      highOff = mid;
    }
  }
  off = lowOff;
}

void AppendLogEpisodicStore::coldStart(const MsgQuery& q, const EpiPsVec<uint32_t>& days,
                                       const std::map<uint32_t, uint32_t>& floorOfDay, uint32_t afterSfx, size_t& di,
                                       long& off, size_t& bytes) const {
  di = 0;
  off = 0;
  const size_t colon = q.after.find(':');
  if (colon == std::string::npos) {
    coldAfterStart(days, floorOfDay, afterSfx, di, off, bytes);
    return;
  }
  // A cold page continues exactly where the last one stopped.
  const uint32_t day = (uint32_t)std::strtoul(q.after.substr(0, colon).c_str(), nullptr, 10);
  off = std::max(0L, std::strtol(q.after.substr(colon + 1).c_str(), nullptr, 10));
  while (di < days.size() && days[di] < day) di++;
  if (di < days.size() && days[di] != day) off = 0;
}

bool AppendLogEpisodicStore::coldWindow(const std::string& path, long off, long end, std::string& buf, size_t& last,
                                        size_t& bytes) const {
  // One forward window of whole records, growing (without re-reading) while a single record
  // spans it, up to kColdWindowMax.
  buf = readCard(path, off, std::min<long>((long)kColdWindow, end - off));
  bytes += buf.size();
  if (buf.empty()) return false;
  last = buf.rfind('\n');
  while (last == std::string::npos && off + (long)buf.size() < end && buf.size() < kColdWindowMax) {
    const long more = std::min<long>((long)buf.size(), end - off - (long)buf.size());
    const std::string tail = readCard(path, off + (long)buf.size(), more);
    bytes += tail.size();
    if (tail.empty()) break;
    buf += tail;
    last = buf.rfind('\n');
  }
  return last != std::string::npos;   // false: one record longer than the window cap, or a torn read
}

// The whole records of `buf` up to `last` (read at file offset `off` of day-stream `day`),
// oldest first, into the page. True when the page filled (the cursor names the next record).
bool AppendLogEpisodicStore::emitColdLines(AfterPage& p, const std::string& buf, size_t last, uint32_t day,
                                           long off) {
  for (size_t s = 0; s <= last;) {
    const size_t e = buf.find('\n', s);
    const long lineAt = off + (long)s;
    EpisodicMessage m;
    const bool ok = e > s && decodeEpisodicLine(buf.data() + s, e - s, m);
    s = e + 1;
    if (ok) heldDecided(p, epiIdSuffix(m.id));
    if (!ok || !p.f.passes(m)) continue;
    if (pageFull(p.q, p.out)) {
      p.info.newerExists = true;
      p.info.nextAfter = byteCursor(day, lineAt);
      return true;
    }
    p.out.push_back(std::move(m));
    p.info.matched++;
  }
  return false;
}

bool AppendLogEpisodicStore::coldDay(AfterPage& p, uint32_t day, long off, long end, size_t& bytes) const {
  const std::string path = dayFile(day);
  // Lane E2-Z73: a span that failed before is not read again (each failed read can cost the card's timeouts): the
  // walk reads up to its start and names it there (round 3: whatever offset the walk came in at).
  const long bad = badFrom(day);
  const long stop = bad >= 0 ? std::min(end, bad) : end;
  long retry = bad < 0 ? retryFrom(day) : -1;   // E2-Z75: tried once after the latch reopened
  while (off < end) {
    if (bytes >= kColdMaxBytes) {
      p.info.newerExists = true;
      p.info.nextAfter = byteCursor(day, off);
      return false;
    }
    std::string buf;
    size_t last = 0;
    const bool answered = fs_.cardAnswers();   // before the read: its own failure may close the latch
    if (off >= stop || !coldWindow(path, off, stop, buf, last, bytes)) {   // the card would not give it back
      if (off < stop) rememberBad(day, off, answered, end);   // closing: the cold walk's own end, never the index
      // The rest of this day's cold bytes: named (one span a page), and the walk goes on with the next day-stream's
      // first whole row (ruling 154: a resync inside the stream is a stated limit).
      return !spanMet(p, day, off, end);
    }
    if (retry >= 0 && off + (long)last + 1 > retry) forgetBad(day), retry = -1;   // it reads now: forgotten
    if (emitColdLines(p, buf, last, day, off)) return false;
    off += (long)last + 1;
  }
  return true;
}

long AppendLogEpisodicStore::coldBound(uint32_t day, long end) const {
  const long bad = badFrom(day);
  return bad >= 0 ? std::min(end, bad) : end;
}

// Lane E2-Z75 (ruling 156 item 4): a span is skipped while it is confirmed or failed in the current latch epoch; one
// learned before the latch reopened is tried once (retryFrom): failing again while the card answers confirms it for
// the boot, reading forgets it. A remount that answered with the latch open, or hydrate, forgets every span.
long AppendLogEpisodicStore::badFrom(uint32_t day) const {
  if (fs_.cardMounts() != badMounts_) {
    badSpans_.clear();
    badMounts_ = fs_.cardMounts();
  }
  for (const BadSpan& b : badSpans_)
    if (b.day == day && (b.confirmed || b.epoch == fs_.cardEpoch())) return b.from;
  return -1;
}

// Round 2: a known span's end (LONG_MAX: the rest of the day-stream, the cold walk's; a block's end in the indexed
// region), and whether `off` lies in a known span.
long AppendLogEpisodicStore::badTo(uint32_t day) const {
  for (const BadSpan& b : badSpans_)
    if (b.day == day) return b.to;
  return LONG_MAX;
}

bool AppendLogEpisodicStore::badAt(uint32_t day, long off) const {
  const long from = badFrom(day);
  return from >= 0 && off >= from && off < badTo(day);
}

long AppendLogEpisodicStore::retryFrom(uint32_t day) const {
  for (const BadSpan& b : badSpans_)
    if (b.day == day && !b.confirmed && b.epoch != fs_.cardEpoch()) return b.from;
  return -1;
}

void AppendLogEpisodicStore::forgetBad(uint32_t day) const {
  for (size_t i = 0; i < badSpans_.size(); ++i)
    if (badSpans_[i].day == day) return (void)badSpans_.erase(badSpans_.begin() + (long)i);
}

// Round 2 (span-memory-latch:0): a failure confirms a span from an earlier epoch only where the two overlap (a cold
// span runs to the day-stream's end); a failure elsewhere in that day replaces it, unconfirmed, so a block that read
// is never confirmed from its old start.
void AppendLogEpisodicStore::rememberBad(uint32_t day, long from, bool answered, long to) const {
  const uint32_t now = fs_.cardEpoch();
  for (BadSpan& b : badSpans_) {
    if (b.day != day) continue;
    const bool overlap = from < b.to && to > b.from, touch = from <= b.to && to >= b.from;
    if (!(overlap || (touch && b.epoch == now))) return (void)(b = BadSpan{day, from, to, now, false});
    if (b.epoch != now && answered) b.confirmed = true;   // the one retry failed too, the card answering
    b.epoch = now;
    b.from = std::min(b.from, from);
    b.to = std::max(b.to, to);
    return;
  }
  if (badSpans_.size() < kBadSpansMax) badSpans_.push_back(BadSpan{day, from, to, now, false});
  else badSpans_[day % kBadSpansMax] = BadSpan{day, from, to, now, false};   // full: one given up
}

bool AppendLogEpisodicStore::spanMet(AfterPage& p, uint32_t day, long from, long to) {
  if (!p.passed && p.held.set) {   // round 2 (span-memory-latch:1): never a held span dropped: it is named, and the
    noteUnreadable(p.info, p.held.day, p.held.from, p.held.to, p.out.size());   // page ends at the new one
    p.held.set = false;
    p.info.newerExists = true;
    p.info.nextAfter = byteCursor(day, from);
    return true;
  }
  if (!p.passed) {   // decided by the next record (heldDecided)
    p.held = AfterPage::Held{true, day, from, to};
    return false;
  }
  if (!p.info.unreadable.empty()) {   // a second span: the page ends at it and the next one names it
    p.info.newerExists = true;
    p.info.nextAfter = byteCursor(day, from);
    return true;
  }
  noteUnreadable(p.info, day, from, to, p.out.size());
  return false;
}

void AppendLogEpisodicStore::heldDecided(AfterPage& p, uint32_t sfx) {
  if (p.passed) return;
  if (sfx && sfx <= p.afterSfx) return (void)(p.held.set = false);   // the span lies wholly before the cursor
  p.passed = true;
  if (p.held.set) noteUnreadable(p.info, p.held.day, p.held.from, p.held.to, p.out.size());
  p.held.set = false;
}

long AppendLogEpisodicStore::coldEndOf(uint32_t day, const std::map<uint32_t, uint32_t>& floorOfDay) const {
  const long size = fs_.size(dayFile(day));
  const auto fit = floorOfDay.find(day);
  return fit == floorOfDay.end() ? size : std::min(size, (long)fit->second);
}

// The id suffix of the newest cold row of a day-stream (the last whole record before `end`;
// 0 = unknown): one window read at the end of its cold bytes.
uint32_t AppendLogEpisodicStore::newestColdSfx(uint32_t day, long end) const {
  end = coldBound(day, end);   // lane E2-Z73 round 3: the rows before a known bad span only
  if (end <= 0) return 0;
  const long from = std::max(0L, end - (long)kColdWindow);
  const std::string buf = readCard(dayFile(day), from, end - from);
  if (buf.empty()) return 0;
  size_t e = buf.size();
  while (e > 0 && buf[e - 1] == '\n') e--;
  const size_t s = buf.rfind('\n', e ? e - 1 : 0);
  if (s == std::string::npos || e <= s + 1) return 0;   // no whole record in the window
  EpisodicMessage m;
  return decodeEpisodicLine(buf.data() + s + 1, e - s - 1, m) ? epiIdSuffix(m.id) : 0;
}

// A no-clock stream the index has not read whole: its rows cannot be placed among the dated
// days' from the card, so the read names it and gives nothing (its reader waits; the
// background indexing reads the stream, and the index serves every row in id order). Unless
// the cursor is newer than every row it holds (lane CTXR1): an id cursor past its newest cold
// row, or a byte cursor already in a dated day's walk, reads on, the stream has nothing for it.
bool AppendLogEpisodicStore::noClockColdSpan(const EpiPsVec<uint32_t>& days,
                                             const std::map<uint32_t, uint32_t>& floorOfDay, const MsgQuery& q,
                                             uint32_t afterSfx, EpiQueryInfo& info) const {
  const size_t colon = q.after.find(':');
  if (colon != std::string::npos && !noClockDay((uint32_t)std::strtoul(q.after.c_str(), nullptr, 10))) return false;
  for (const uint32_t day : days) {
    if (!noClockDay(day)) return false;   // days are sorted: the no-clock ones come first
    const long end = coldEndOf(day, floorOfDay);
    if (end <= 0) continue;
    const uint32_t newest = colon == std::string::npos ? newestColdSfx(day, end) : 0;
    if (newest && afterSfx >= newest) continue;   // every row of it is at or before the cursor
    noteUnreadable(info, day, 0, end);
    return true;
  }
  return false;
}

std::map<uint32_t, uint32_t> AppendLogEpisodicStore::coldFloors() const {
  // Per day: everything below the oldest INDEXED offset in that same file is cold (the
  // boot scan reads each day-stream's tail; see queryCold).
  std::map<uint32_t, uint32_t> floorOfDay;
  for (const auto& r : index_) {
    auto it = floorOfDay.find(r.dayNum);
    if (it == floorOfDay.end() || r.offset < it->second) floorOfDay[r.dayNum] = r.offset;
  }
  return floorOfDay;
}

bool AppendLogEpisodicStore::coldRowAfter(const EpiPsVec<uint32_t>& days, const std::map<uint32_t, uint32_t>& floorOfDay,
                                          uint32_t afterSfx) const {
  // The cold region is the oldest part of the dated days: its newest row ends the last day that still has cold bytes,
  // or the one before it when that last day's cold bytes are only the device's own first rows (the smallest ids). A
  // no-clock stream with cold bytes is the walk's to name.
  int seen = 0;
  for (size_t i = days.size(); i-- > 0 && seen < 2;) {
    const long end = coldEndOf(days[i], floorOfDay);
    if (end <= 0) continue;
    if (noClockDay(days[i])) return true;
    ++seen;
    // A known bad span before the cold end hides the day's newest rows: unknown (the walk names the span).
    const uint32_t newest = coldBound(days[i], end) < end ? 0 : newestColdSfx(days[i], end);
    if (newest == 0 || newest > afterSfx) return true;   // unknown: walk it (the walk filters by id)
  }
  return false;
}

bool AppendLogEpisodicStore::queryAfterCold(const MsgQuery& q, const EpiAfterFilter& f, uint32_t afterSfx,
                                            const std::map<uint32_t, uint32_t>& floorOfDay,
                                            std::vector<EpisodicMessage>& out, EpiQueryInfo& info) const {
  const EpiPsVec<uint32_t> days = dayStreams();   // oldest first
  if (days.empty()) return true;
  if (noClockColdSpan(days, floorOfDay, q, afterSfx, info)) return false;
  size_t bytes = 0, di = 0;
  long off = 0;
  coldStart(q, days, floorOfDay, afterSfx, di, off, bytes);
  int files = 0;
  AfterPage page{q, f, out, info};
  page.afterSfx = afterSfx;
  page.passed = q.after.find(':') != std::string::npos;   // a byte cursor starts right after its row
  bool whole = true;
  for (; di < days.size() && whole; ++di, off = 0) {
    const uint32_t day = days[di];
    const long end = coldEndOf(day, floorOfDay);
    if (end <= off) continue;   // no cold bytes left in this day
    if (files >= kColdMaxFiles || bytes >= kColdMaxBytes) {
      info.newerExists = true;
      info.nextAfter = byteCursor(day, off);
      whole = false;
      break;
    }
    if (coldBound(day, end) > off) files++;   // a day known bad from here reads nothing: not one of the files
    whole = coldDay(page, day, off, end, bytes);
  }
  // A span still held when the page ends: no record after it said where it lies, so it is named (lane E2-Z73).
  if (page.held.set && info.unreadable.empty())
    noteUnreadable(info, page.held.day, page.held.from, page.held.to, out.size());
  info.coldFiles = files;
  info.coldBytes = bytes;
  return whole;
}

// ---- hydrate ----------------------------------------------------------------
int AppendLogEpisodicStore::hydrate(int maxRows, size_t maxBytes,
                                    const std::function<void()>& yield) {
  index_.clear();
  recent_.clear();
  sessions_.clear();
  maxIdSuffix_ = 0;
  resetBackfill();
  badSpans_.clear();   // lane E2-Z73 round 3: a new read-in starts with no memory of bad spans

  // Replay sessions first (LWW by id). This file is small and bounded by the
  // number of sub-agent sessions, not by message volume.
  const std::string sessPath = dir_ + "/" + kSessionsFile;
  if (fs_.exists(sessPath)) {
    std::string buf = fs_.readAll(sessPath);
    forEachLine(buf, [&](long, const std::string& line) {
      JsonDocument d;
      if (line.empty() || deserializeJson(d, line) != DeserializationError::Ok) return;
      if (!d["id"].is<const char*>()) return;
      EpisodicSession s;
      s.id = d["id"] | "";
      s.startedHours = d["started"] | (uint32_t)0;
      s.provider = d["provider"] | "";
      s.title = d["title"] | "";
      s.status = d["status"] | "active";
      bool found = false;
      for (auto& e : sessions_)
        if (e.id == s.id) { e = s; found = true; break; }
      if (!found) sessions_.push_back(s);
    });
    if (yield) yield();
  }

  // Walk the day-streams NEWEST FIRST so the budget spends itself on the history
  // anyone actually asks for. (The unbounded version went oldest-first and read
  // everything, which is how a board with a month of chat stopped being able to
  // boot at all.)
  const EpiPsVec<uint32_t> days = dayStreams();

  std::vector<IdxRec> newestFirst;
  std::vector<CachedMsg> recentNewestFirst;   // CUM-185: cache mirror (PSRAM strings)
  size_t bytesRead = 0;
  bool truncated = false;

  for (auto it = days.rbegin(); it != days.rend(); ++it) {
    if (maxRows > 0 && (int)newestFirst.size() >= maxRows) { truncated = true; break; }
    // How much of this file we may read. 0 = no byte budget: the whole file.
    size_t window = 0;
    if (maxBytes > 0) {
      const size_t room = maxBytes > bytesRead ? maxBytes - bytesRead : 0;
      // So little budget left that a tail read would hold a row or two: stop
      // here rather than open one more file for it (the walk that kept going
      // with a few hundred bytes of room opened every remaining file and
      // indexed one isolated row from each).
      if (room < kHydrateMinTail) { truncated = true; break; }
      window = room < kHydrateFileWindow ? room : kHydrateFileWindow;
    }
    const uint32_t day = *it;
    const std::string path = dayFile(day);
    const long fsize = fs_.size(path);
    if (fsize <= 0) continue;
    // Read the file's TAIL, not the whole thing. Checking the budget between
    // files is not enough: one day-stream can be megabytes on a busy device, and
    // readAll would pull all of it into a single string before the next budget
    // check ever ran - which is exactly how the boot scan blew past the watchdog
    // and left a board unable to start.
    std::string buf;
    long bufBase = 0;             // FILE offset of buf[0] (tail reads start mid-file)
    bool partial = false;
    if (window > 0 && (size_t)fsize > window) {
      // Take the NEWEST bytes, then drop the partial first record a tail read
      // almost certainly starts inside, so decodeEpisodicLine never sees a torn row.
      buf = readCard(path, fsize - (long)window, (long)window);
      bytesRead += window;
      const size_t nl = buf.find('\n');
      // ⚠ The index stores FILE offsets; forEachLine reports offsets within
      // `buf`. Without this base every row indexed from a tail-read file pointed
      // at the wrong bytes - the index read then decoded garbage and dropped the row,
      // so on any device with a day-stream over the window (~128 KB, i.e. any
      // busy month) episodic search silently returned nothing for those rows and
      // the RAM ring was quietly carrying the feature.
      bufBase = (nl == std::string::npos) ? 0 : (fsize - (long)window + (long)nl + 1);
      buf = (nl == std::string::npos) ? std::string() : buf.substr(nl + 1);
      partial = true;
      truncated = true;
    } else {
      buf = fs_.readAll(path);
      bytesRead += buf.size();
    }
    // Within a day the file is append-ordered, so collect then reverse to keep
    // the newest-first accumulation consistent. The row's day is its FILE's day:
    // The index pass reads dayFile(dayNum), so the two must agree.
    std::vector<IdxRec> dayIdx;
    std::vector<EpisodicMessage> dayMsgs;
    forEachLine(buf, [&](long off, const std::string& line) {
      EpisodicMessage m;
      if (!decodeEpisodicLine(line, m)) return;  // torn/garbage line skipped
      IdxRec r;
      r.tsHours = m.tsHours;
      r.dayNum = day;
      r.offset = (uint32_t)(bufBase + off);
      r.len = (uint32_t)line.size();
      r.idSfx = epiIdSuffix(m.id);
      r.kind = m.kind;
      r.sessionId = ps(m.sessionId);
      r.blobHash = ps(blobHashOf(m.blobPath));
      dayIdx.push_back(r);
      dayMsgs.push_back(m);
      maxIdSuffix_ = std::max(maxIdSuffix_, parseIdSuffix(m.id));
    });
    for (auto ri = dayIdx.rbegin(); ri != dayIdx.rend(); ++ri) {
      if (maxRows > 0 && (int)newestFirst.size() >= maxRows) { truncated = true; break; }
      newestFirst.push_back(*ri);
    }
    // The ring never holds a row the index does not: when maxRows cut the index
    // short of recentCap_, an un-indexed ring row sat below the per-file index
    // floor too, so a cold scan returned it a second time (found by the CUM-515
    // read-boundary test; latent at the device defaults, maxRows 4000 > ring 512).
    for (auto mi = dayMsgs.rbegin();
         mi != dayMsgs.rend() && (int)recentNewestFirst.size() < recentCap_ &&
         recentNewestFirst.size() < newestFirst.size();
         ++mi)
      recentNewestFirst.push_back(cacheOf(*mi));
    if (yield) yield();   // the caller feeds the watchdog here
    // A file read only in part ends the walk: indexing an older file now would
    // leave this file's head as a hole inside the index, so the floor, the cold
    // cursor and "newest first" would all paper over missing rows. The backfill
    // continues from exactly here.
    if (partial) break;
  }

  // Flip both back to the oldest-first order the rest of the class assumes.
  index_.assign(newestFirst.rbegin(), newestFirst.rend());
  recent_.assign(recentNewestFirst.rbegin(), recentNewestFirst.rend());
  hydrateTruncated_ = truncated;
  bfStats_.complete = !truncated;
  bootIndexed_ = (int)index_.size();
  return bootIndexed_;
}

// ---- index backfill ---------------------------------------------------------
void AppendLogEpisodicStore::resetBackfill() {
  bfMemRefusals_ = 0;
  bfInit_ = false;
  bfDays_.clear();
  bfPos_ = 0;
  bfEnd_ = -1;
  bfReadErrors_ = 0;
  bfSkipped_ = false;
  bfStats_ = EpiBackfillStats{};
}

bool AppendLogEpisodicStore::backfillStep(size_t sliceBytes, int sliceRows) {
  topUpIndex();   // free slots for live appends, also once the backfill is done
  if (!hydrateTruncated_) { bfStats_.complete = true; return false; }
  if (bfStats_.capped || bfStats_.stalled) return false;
  if (sliceBytes == 0) sliceBytes = kBackfillSliceBytes;
  if (sliceRows <= 0) sliceRows = kBackfillSliceRows;
  // The slice's room first, before anything is read, decoded or moved (the bench crash was
  // this insert doubling the index under ballast). A refused reserve leaves the vector as it
  // was: no progress this step, tried again on a later one.
  if (!backfillRoom(sliceRows)) return backfillRefused();
  bfMemRefusals_ = 0;
  if (!bfInit_) {
    // Captured once: the walk only ever moves to OLDER days, and days older than
    // the cursor can only disappear (retention), never appear. A day that
    // vanishes reads back empty and is skipped.
    bfDays_ = dayStreams();
    std::reverse(bfDays_.begin(), bfDays_.end());   // newest first
    bfPos_ = 0;
    bfEnd_ = -1;
    bfInit_ = true;
  }
  while (bfPos_ < bfDays_.size()) {
    const uint32_t day = bfDays_[bfPos_];
    const std::string path = dayFile(day);
    if (bfEnd_ < 0) {
      // The unindexed region of a day is everything below its oldest indexed
      // row; a day with no indexed row is unindexed whole.
      const long floor = indexFloorOf(day);
      bfEnd_ = floor >= 0 ? floor : fs_.size(path);
    }
    if (bfEnd_ <= 0) { ++bfPos_; bfEnd_ = -1; continue; }
    // Rows remain unindexed: past the cap the index stays honestly incomplete
    // (cold queries still reach the rest, retention keeps deferring the sweep).
    if ((int)index_.size() >= indexCap_) { bfStats_.capped = true; return false; }
    return backfillWindow(day, path, sliceBytes, sliceRows);
  }
  if (bfSkipped_) {
    // A record too long to read whole was skipped: the card still holds a row
    // the index lacks, so the index must not claim to be complete.
    bfStats_.stalled = true;
    return false;
  }
  hydrateTruncated_ = false;
  bfStats_.complete = true;
  return false;
}

bool AppendLogEpisodicStore::backfillWindow(uint32_t day, const std::string& path,
                                            size_t sliceBytes, int sliceRows) {
  BackWindow w;
  const WinRead rd = readBackWindow(path, bfEnd_, sliceBytes, kBackfillWindowMax, w);
  bfStats_.bytes += w.bytesRead;
  bfStats_.slices++;
  if (rd == WinRead::Empty) {
    if (!fs_.exists(path)) { ++bfPos_; bfEnd_ = -1; return true; }   // pruned under us
    // The file is there but would not read: retry on later steps, then give up
    // for this boot with the index still marked incomplete (fail closed).
    if (++bfReadErrors_ >= kBackfillMaxReadErrors) { bfStats_.stalled = true; return false; }
    return true;
  }
  bfReadErrors_ = 0;
  if (rd == WinRead::Stubborn) {
    bfSkipped_ = true;
    bfEnd_ = w.start;   // skip the span, keep indexing older rows
    return true;
  }

  // Decode at most sliceRows lines (and never past the index cap), newest first.
  const int room = std::min(sliceRows, indexCap_ - (int)index_.size());
  EpiPsVec<IdxRec> rows;           // newest first
  EpiPsVec<CachedMsg> ringRows;    // newest first, only what the ring has room for
  const size_t ringRoom = recent_.size() < (size_t)recentCap_ ? (size_t)recentCap_ - recent_.size() : 0;
  int lines = 0;
  bool budgetHit = false;
  long oldestTaken = w.first;
  JsonDocument d(&WorkingJsonAllocator::instance());
  forEachLineNewestFirst(w.buf, [&](size_t off, size_t len) {
    if (lines >= room) { budgetHit = true; return true; }
    lines++;
    oldestTaken = w.first + (long)off;
    if (!decodeDoc(w.buf.data() + off, len, d)) return false;   // torn/garbage line skipped
    const char* id = d["id"] | "";
    const char* sid = d["sid"] | "";
    const char* blob = d["blob"] | "";
    MsgKind k = MsgKind::Message;
    kindFromName(d["kind"] | "message", k);
    IdxRec r;
    r.tsHours = d["ts"] | (uint32_t)0;
    r.dayNum = day;
    r.offset = (uint32_t)(w.first + (long)off);
    r.len = (uint32_t)len;
    r.idSfx = epiIdSuffix(id);
    r.kind = k;
    r.sessionId.assign(sid);
    const std::string_view h = blobHashView(blob, std::strlen(blob));
    r.blobHash.assign(h.data(), h.size());
    maxIdSuffix_ = std::max(maxIdSuffix_, parseIdSuffix(id));
    if (ringRows.size() < ringRoom) {
      CachedMsg c;
      c.id.assign(id);
      c.sessionId.assign(sid);
      c.tsHours = r.tsHours;
      c.role.assign(d["role"] | "");
      c.kind = k;
      c.text.assign(d["text"] | "");
      c.blobPath.assign(blob);
      c.tags.assign(d["tags"] | "");
      ringRows.push_back(std::move(c));
    }
    rows.push_back(std::move(r));
    return false;
  });
  // Stopped on the row budget: the next step resumes just above the oldest row
  // taken (the lines below it in this window are read again then). Otherwise
  // the whole window is done.
  bfEnd_ = budgetHit ? oldestTaken : w.first;

  if (!rows.empty()) {
    // Every row here sits below the day's indexed region, so it belongs just in
    // front of the first indexed row that is newer than it. A forward scan finds
    // that spot at once for a contiguous index (it is the front).
    const uint32_t newestOff = rows.front().offset;
    auto pos = std::find_if(index_.begin(), index_.end(), [&](const IdxRec& x) {
      return x.dayNum > day || (x.dayNum == day && x.offset > newestOff);
    });
    index_.insert(pos, std::make_move_iterator(rows.rbegin()), std::make_move_iterator(rows.rend()));
    // Keep "the ring is the newest rows of the index": rows older than the whole
    // ring go in front of it, oldest first.
    recent_.insert(recent_.begin(), std::make_move_iterator(ringRows.rbegin()),
                   std::make_move_iterator(ringRows.rend()));
    bfStats_.rows += (int)rows.size();
  }
  return true;
}

// ---- retention prune --------------------------------------------------------
void AppendLogEpisodicStore::sweepBlobs(const std::string& blobDir, EpiPruneReport& rep) {
  // Every hash any row references, as views into the PSRAM index and ring
  // strings: no per-row allocation, one PSRAM buffer. The ring is included so a
  // row the card refused (kept in RAM after a write failure) keeps its blob.
  EpiPsVec<std::string_view> refs;
  refs.reserve(index_.size() + recent_.size());
  for (const auto& r : index_)
    if (!r.blobHash.empty()) refs.emplace_back(r.blobHash.data(), r.blobHash.size());
  for (const auto& m : recent_) {
    const std::string_view h = blobHashView(m.blobPath.data(), m.blobPath.size());
    if (!h.empty()) refs.push_back(h);
  }
  std::sort(refs.begin(), refs.end());
  refs.erase(std::unique(refs.begin(), refs.end()), refs.end());

  // Stream the directory (no materialized listing) and collect the orphans;
  // delete after the walk, never while the directory is open.
  EpiPsVec<EpiPsString> dead;
  int present = 0;
  fs_.forEachName(blobDir, [&](const char* name) {
    present++;
    const std::string_view h = blobHashView(name, std::strlen(name));
    if (!h.empty() && std::binary_search(refs.begin(), refs.end(), h)) return;
    dead.emplace_back(name);
  });
  rep.blobsPresent = present;
  for (const auto& name : dead) {
    std::string path = blobDir;
    path += '/';
    path.append(name.data(), name.size());
    if (isRetentionExempt(path)) continue;
    if (fs_.remove(path)) rep.removedBlobs.push_back(name);
  }
}

EpiPruneReport AppendLogEpisodicStore::prune(uint32_t cutoffDayNum, const std::string& blobDir) {
  EpiPruneReport rep;

  // Which whole day-files are strictly older than the cutoff? By FILE NAME, not
  // by the index: after a truncated boot the index does not know every day on
  // the card, and a day it never saw must still age out.
  EpiPsVec<uint32_t> oldDays = dayStreams();
  oldDays.erase(std::lower_bound(oldDays.begin(), oldDays.end(), cutoffDayNum), oldDays.end());

  // Remove each old day-file, but only treat a day as GONE (droppable from the
  // index) once its file is confirmed off disk. If remove() fails on an I/O error
  // the file survives; keeping its index records in sync with disk avoids hydrate()
  // replaying "pruned" rows on the next boot, and the day is retried next pass.
  EpiPsVec<uint32_t> gone;   // stays sorted (oldDays is)
  for (uint32_t day : oldDays) {
    const std::string path = dayFile(day);
    if (isRetentionExempt(path)) continue;
    fs_.remove(path);
    if (!fs_.exists(path)) {
      gone.push_back(day);
      rep.removedDayFiles.emplace_back(path.data(), path.size());
    }
  }
  auto isGone = [&](uint32_t day) { return std::binary_search(gone.begin(), gone.end(), day); };

  // Drop from the index + recent ring only the records whose day-file is gone.
  index_.erase(std::remove_if(index_.begin(), index_.end(),
                              [&](const IdxRec& r) { return isGone(r.dayNum); }),
               index_.end());
  recent_.erase(std::remove_if(recent_.begin(), recent_.end(),
                               [&](const CachedMsg& m) { return isGone(m.tsHours / 24); }),
                recent_.end());

  // Reference-count-scan blobs - but only over a COMPLETE index. With rows on
  // the card that the index has not seen yet, "referenced by no indexed row"
  // includes blobs those rows still point at, and the sweep would delete them
  // (it did, on a device whose boot scan indexed 400 of 1,346 rows). Defer it;
  // the backfill completes the index and a later pass sweeps.
  if (hydrateTruncated_) rep.blobGcSkipped = true;
  else sweepBlobs(blobDir, rep);

  // Compact sessions.jsonl (Release C4): the file was append-only-FOREVER - one
  // row per upsert, replayed whole at every hydrate. Rewrite it as exactly one
  // row per live session. Non-atomic (remove+append), but sessions_ stays in
  // RAM and rows re-append on the next upsert, so the crash window loses only
  // display metadata until then.
  {
    const std::string path = dir_ + "/" + kSessionsFile;
    if (!isRetentionExempt(path)) {
      fs_.remove(path);
      for (const auto& sess : sessions_) appendSessionRow(sess);
    }
  }

  rep.keptMessages = (int)index_.size();
  return rep;
}

}  // namespace orch
}  // namespace nimbus
