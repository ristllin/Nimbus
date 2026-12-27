#pragma once
#include <sys/stat.h>
#include <sys/statvfs.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "nimbus/orch/episodic_log.h"
#include "nimbus/orch/open_questions.h"
#include "nimbus/orch/scratchpad.h"
#include "nimbus/orch/tx/export_pre_v2.h"
#include "nimbus/orch/tx/old_engine.h"
#include "posix_files.h"
#include "posix_fs.h"

// move_in.h - the data of an older hosted release, made ready for engine 2 (lane E2-MOV1).
//
// Rows without a number. nimbusd up to b6f9802 wrote every conversation row with an empty id, and engine 2's import
// takes rows by number, so it took none of them. Before the day streams are read, every row from the first one without a
// number on gets the next number, in file order: the order in which every release reads them. Rows before it keep
// theirs, and so does a row whose number is already higher than the last one given. A release that ran in between
// numbered its own rows from 2 on; those numbers change too, which is safe only while nothing on the volume names one of
// them: a summary's record, a photo's settled text, a "turn:" tag (v4.5.13 writes none of them), engine 2's store. Where
// something does, nothing is changed and engine 2 does not start: the earlier engine keeps the conversation and
// /api/state says why (engine2Refused). Names a refused start wrote are of its own rows, which keep their numbers.
//
// A record of the summaries that names a row after the first one without a number was made by a refused start, without
// those rows: the earlier engine cannot page them. It would cover them once they have a number, so the file goes to
// before-v6/ first. One that names rows before that one only (a release that numbers them, then one that does not) is
// right as it stands and stays.
//
// Safe to kill at any point. The old files are first copied whole to <data>/before-v6/episodic (outside mem/, which a
// backup holds in memory). Then the day files are written new, each at once, the newest first and the one with the
// first row without a number last: until that one is written, the next start finds the same first row and ends in the
// same bytes. A start that could not finish does not run engine 2, whose import would pass over the rest for good. The
// rows that start's own conversation writes are numbered past every number the move will give (moveInSeq), so they
// keep theirs and a later start still moves. A file that is not read to its end is never copied or written.
//
// An instance that has moved stays on engine 2 when a file cannot be read at a later start: the earlier engine knows
// nothing of what was said since, or cleared. Engine 2 goes on with the conversation it has; only the import, which would
// pass over that file's rows for good, waits for a start that reads them all.
namespace nimbusd {

class MoveIn {
 public:
  using FreeBytes = std::function<uint64_t(const std::string& dir)>;
  using Read = std::function<bool(const std::string& path, std::string& out)>;
  explicit MoveIn(std::string dataDir, FreeBytes freeBytes = nullptr, Read read = nullptr)
      : data_(std::move(dataDir)),
        freeBytes_(freeBytes ? std::move(freeBytes) : FreeBytes(&MoveIn::freeOnDisk)),
        read_(read ? std::move(read) : Read(&fsutil::readFile)) {}

  // "" when every row has a number now, else the one plain line why the conversation stays as it is.
  std::string run() {
    days_.clear();
    waits_ = false;
    top_ = next_ = 0;
    without_ = changed_ = 0;
    bytes_ = unread_ = 0;
    highest_ = changedTop_ = 0;
    lowestTag_ = UINT64_MAX;
    std::string unread;
    for (const std::string& name : dayNames())
      if (!scan(name) && !scan(name)) unread = name;   // one failed read may be the moment's
    if (!unread.empty()) return notRead(unread);
    if (!next_) return std::string();
    if (changed_ && namedByNumber())
      return "engine 2 did not start: " + std::to_string(without_) + " rows of this conversation have no number, and other "
             "rows are referred to by theirs. Nothing was changed, and the earlier engine keeps the conversation";
    std::string why = keepAside();
    if (why.empty()) why = summaryAside();
    for (size_t i = days_.size(); why.empty() && i-- > 0;) why = rewrite(days_[i]);
    if (why.empty())
      std::fprintf(stderr, "[nimbusd] move-in: %zu rows had no number: numbered up to %s, %zu other numbers changed\n", without_,
                   nimbus::orch::tx::rowIdString(next_ - 1).c_str(), changed_);
    return why;
  }
  // The number after which this start's new rows are numbered, `newest` being the highest one read: past what a later
  // start's numbering will give, and past every row read here, which the index may have missed. A file that could not be
  // read is counted by its bytes.
  uint64_t seq(uint64_t newest) const {
    return std::max({newest + unread_ / kShortestRow, next_ ? next_ - 1 : 0, highest_});
  }
  // Engine 2 runs, and this start's import would miss rows.
  bool waits() const { return waits_; }

  static bool movedAt(const std::string& data) {   // engine 2 has a store here
    struct stat st;
    return ::stat((data + "/mem/tx").c_str(), &st) == 0;
  }

 private:
  static constexpr uint64_t kShortestRow = 40;   // no release writes a row in fewer bytes
  struct Day {
    std::string name;
    uint64_t first;   // the number of its first row to number
    size_t skip;      // rows before it that keep theirs
  };

  std::string dir() const { return data_ + "/mem/episodic"; }
  std::string aside() const { return data_ + "/before-v6"; }

  static uint64_t freeOnDisk(const std::string& dir) {
    struct statvfs st;
    return ::statvfs(dir.c_str(), &st) == 0 ? (uint64_t)st.f_bavail * st.f_frsize : 0;
  }

  std::vector<std::string> dayNames() const {
    std::vector<std::string> out;
    uint32_t day = 0;
    for (const std::string& n : PosixEpiFs().list(dir()))
      if (nimbus::orch::parseDayStreamName(n.c_str(), day)) out.push_back(n);
    std::sort(out.begin(), out.end());
    return out;
  }

  // Each line of `bytes` with its line end; `row` is false for one that is no whole row (a kill cut it short).
  template <typename Fn>
  static void eachLine(const std::string& bytes, Fn fn) {
    for (size_t at = 0; at < bytes.size();) {
      const size_t nl = bytes.find('\n', at);
      const std::string line = bytes.substr(at, nl == std::string::npos ? std::string::npos : nl + 1 - at);
      nimbus::orch::EpisodicMessage m;
      fn(line, line.compare(0, kHead.size(), kHead) == 0 && nimbus::orch::decodeEpisodicLine(line, m), m);
      at += line.size();
    }
  }

  static uint64_t sizeOf(const std::string& path) {
    struct stat st;
    return ::stat(path.c_str(), &st) == 0 ? (uint64_t)st.st_size : 0;
  }
  bool moved() const { return movedAt(data_); }
  std::string notRead(const std::string& name) {
    for (const std::string& any : dayNames()) unread_ += sizeOf(dir() + "/" + any);
    waits_ = moved() && !next_;
    if (!waits_)
      return "engine 2 did not start: the conversation's file " + name + " could not be read to its end. Nothing was changed";
    std::fprintf(stderr, "[nimbusd] move-in: %s could not be read to its end: engine 2 goes on, and messages from another "
                 "version come in at a start that reads it\n", name.c_str());
    return std::string();
  }
  // The whole file, or false: a stream that meets an error in the middle ends there and says nothing.
  bool readWhole(const std::string& path, std::string& out) const {
    out.clear();
    return read_(path, out) && out.size() == sizeOf(path);
  }

  bool scan(const std::string& name) {
    std::string bytes;
    if (!readWhole(dir() + "/" + name, bytes)) return false;
    bytes_ += bytes.size();
    Day day{name, 0, 0};
    eachLine(bytes, [&](const std::string&, bool row, const nimbus::orch::EpisodicMessage& m) {
      if (!row) return;
      const uint64_t id = nimbus::orch::tx::rowIdNumber(m.id);
      highest_ = std::max(highest_, id);
      lowestTag_ = std::min(lowestTag_, numbersIn(m.tags).first);
      if (!next_ && !m.id.empty()) {
        top_ = std::max(top_, id);
        ++day.skip;
        return;
      }
      if (!next_) next_ = top_ + 1;
      if (!day.first) day.first = next_;
      if (m.id.empty()) ++without_;
      else if (id < next_) {
        ++changed_;
        changedTop_ = std::max(changedTop_, id);
      }
      next_ = std::max(next_, id) + 1;
    });
    if (day.first) days_.push_back(day);
    return true;
  }

  // The lowest and the highest row number that stand in `text` ("m0000001a"); UINT64_MAX and 0 for none (0 is no row's).
  static std::pair<uint64_t, uint64_t> numbersIn(const std::string& text) {
    constexpr size_t kLen = 9;
    std::pair<uint64_t, uint64_t> out{UINT64_MAX, 0};
    for (size_t at = 0; (at = text.find('m', at)) != std::string::npos; ++at) {
      const std::string id = text.substr(at, kLen);
      const bool whole = id.size() == kLen && id.find_first_not_of("0123456789abcdef", 1) == std::string::npos;
      const uint64_t n = whole ? nimbus::orch::tx::rowIdNumber(id) : 0;
      if (n) out = {std::min(out.first, n), std::max(out.second, n)};
    }
    return out;
  }
  // Something names a row whose number would change. A file that cannot be read may.
  bool namedByNumber() const {
    if (lowestTag_ <= changedTop_ || moved()) return true;
    std::string sums, texts;
    const std::string sumFile = data_ + "/mem/chatsum.txt", textFile = data_ + "/mem/rowtext.txt";
    if ((!readWhole(sumFile, sums) && sizeOf(sumFile)) || (!readWhole(textFile, texts) && sizeOf(textFile))) return true;
    return std::min(numbersIn(recordFields(sums, 1)).first, numbersIn(texts).first) <= changedTop_;
  }
  // What the records of chatsum.txt say about rows (orch_compact.cpp), never a summary's own words: the fourth field,
  // "<epoch>;<row>", the row a summary covers through, and with `count` 2 the fifth, the row a chat's window starts at.
  static std::string recordFields(const std::string& bytes, int count) {
    std::string out;
    for (size_t at = 0, end; (end = bytes.find('\x1e', at)) != std::string::npos; at = end + 1) {
      size_t f = at;
      for (int i = 0; i < 3 + count && f < end; ++i) {
        const size_t stop = std::min(bytes.find('\x1f', f), end);
        if (i >= 3) out += bytes.substr(f, stop - f) + "\n";
        f = stop + 1;
      }
    }
    return out;
  }
  std::string summaryAside() const {
    const std::string from = data_ + "/mem/chatsum.txt";
    std::string bytes;
    if (!sizeOf(from) || (readWhole(from, bytes) && numbersIn(recordFields(bytes, 2)).second <= top_)) return std::string();
    if (std::rename(from.c_str(), (aside() + "/chatsum.txt").c_str()) == 0) return std::string();
    return "engine 2 did not start: a summary made without the older messages could not be set aside. Nothing was changed";
  }

  // The old files, once: a copy is there already when an earlier start was killed after it.
  std::string keepAside() const {
    struct stat st;
    if (::stat(aside().c_str(), &st) == 0) return std::string();
    const uint64_t need = 3 * bytes_ + (1u << 20), room = freeBytes_(data_);   // the copy, and the files written new
    if (room < need)
      return "engine 2 did not start: there is no room to keep a copy of the conversation while it is moved (" +
             std::to_string(need >> 10) + " kB needed, " + std::to_string(room >> 10) + " kB free). Nothing was changed";
    const std::string part = aside() + ".part";
    for (const std::string& n : PosixEpiFs().list(dir())) {
      std::string bytes, back;
      const std::string to = part + "/episodic/" + n;
      if (!readWhole(dir() + "/" + n, bytes) || !fsutil::writeFileAtomic(to, bytes) || !readWhole(to, back) ||
          back != bytes)
        return "engine 2 did not start: the conversation could not be copied (" + n + "). Nothing was changed";
    }
    if (std::rename(part.c_str(), aside().c_str()) != 0)
      return "engine 2 did not start: the copy of the conversation could not be kept. Nothing was changed";
    fsutil::syncDir(data_);
    return std::string();
  }

  std::string rewrite(const Day& day) const {
    const std::string path = dir() + "/" + day.name;
    std::string bytes, out;
    bool ok = readWhole(path, bytes);
    out.reserve(bytes.size() + bytes.size() / 8);
    size_t skip = day.skip;
    uint64_t n = day.first;
    eachLine(bytes, [&](const std::string& line, bool row, const nimbus::orch::EpisodicMessage& m) {
      if (!row || skip) {
        skip -= row ? 1 : 0;
        out += line;
        return;
      }
      const std::string old = kHead + m.id + "\"";
      ok = ok && line.compare(0, old.size(), old) == 0;
      n = std::max(n, nimbus::orch::tx::rowIdNumber(m.id));
      out += kHead + nimbus::orch::tx::rowIdString(n++) + "\"" + line.substr(std::min(old.size(), line.size()));
    });
    if (ok && (out == bytes || fsutil::writeFileAtomic(path, out))) return std::string();
    return "engine 2 did not start: the conversation's file " + day.name + " could not be written. No row is lost, and the next start tries again";
  }

  inline static const std::string kHead = "{\"id\":\"";   // how every release's writer starts a row

  std::string data_;
  FreeBytes freeBytes_;
  Read read_;
  std::vector<Day> days_;   // from the first row without a number on
  uint64_t top_ = 0;        // the highest number before it
  uint64_t next_ = 0;       // the next number to give; 0: every row has one
  uint64_t highest_ = 0;    // the highest number of any row
  uint64_t changedTop_ = 0; // ... of those that change
  uint64_t lowestTag_ = UINT64_MAX;   // the lowest number a row's tags name
  uint64_t bytes_ = 0, unread_ = 0;   // unread_: the conversation's bytes, when a file of it could not be read
  size_t without_ = 0, changed_ = 0;
  bool waits_ = false;
};

// This start's move: why it must not run engine 2 ("" when it may), read by main.cpp, and the number its own rows
// follow, read by rig.h.
struct MoveInResult {
  std::string refusal;
  bool waits = false;   // engine 2 runs without its import (old_chats.h)
  std::function<uint64_t(uint64_t newest)> seq;
};
inline MoveInResult& moveInSlot() {
  static MoveInResult r;
  return r;
}
inline const std::string& moveInRefusal() { return moveInSlot().refusal; }
inline uint32_t moveInSeq(uint32_t newest) { return (uint32_t)moveInSlot().seq(newest); }

// Once at each start, before the day streams are read (rig.h buildMemory).
inline void moveInBeforeHydrate(const std::string& dataDir) {
  MoveIn move(dataDir);
  moveInSlot().refusal = move.run();
  moveInSlot().waits = move.waits();
  moveInSlot().seq = [move](uint64_t newest) { return move.seq(newest); };
}

// Then, once the index is built. A file it read short twice has rows, or a /clear, the import would not see: it waits for a
// start that reads them; an instance that has not moved yet stays on the earlier engine for this start.
inline void moveInAfterHydrate(const std::string& dataDir, const PosixEpiFs& fs) {
  MoveInResult& slot = moveInSlot();
  if (fs.readShort().empty() || !slot.refusal.empty()) return;
  slot.waits = MoveIn::movedAt(dataDir);
  std::fprintf(stderr, "[nimbusd] move-in: %s could not be read to its end when the history was read\n", fs.readShort().c_str());
  if (!slot.waits)
    slot.refusal = "engine 2 did not start: the conversation's file " + fs.readShort() + " could not be read to its end. No row is lost, and the next start tries again";
}

// The earlier engine's scratchpad and open questions into project export-pre-v2, once ever, as the device does it
// (src/agent/migrate_device.cpp exportEarlierNotesOnce): a refused save is tried again at the next start.
inline void exportEarlierNotes(const std::string& dataDir, PosixFiles& files, const nimbus::orch::Scratchpad& scratchpad,
                               const std::vector<nimbus::orch::OpenQEntry>& questions) {
  namespace tx = nimbus::orch::tx;
  const std::string marker = dataDir + "/mem/export_pre_v2.done";
  struct stat st;
  if (::stat(marker.c_str(), &st) == 0) return;
  const auto one = [&files](const char* path, const std::string& text) {
    std::string err;
    const tx::ExportOutcome o = tx::exportInto(
        path, text,
        [&files](const std::string& p, const std::string& n) {
          std::string there;
          return files.fetch(p, n, there);
        },
        [&files, &err](const std::string& p, const std::string& n, const std::string& t) { return files.put(p, n, t, err); });
    if (o == tx::ExportOutcome::Saved || o == tx::ExportOutcome::Refused)
      std::fprintf(stderr, "[nimbusd] move-in: %s %s\n", path, o == tx::ExportOutcome::Saved ? "saved" : ("not saved: " + err).c_str());
    return o;
  };
  const tx::ExportOutcome pad = one(tx::kScratchpadExportPath, tx::scratchpadExport(scratchpad));
  const tx::ExportOutcome open = one(tx::kOpenQuestionsExportPath, tx::openQuestionsExport(questions));
  if (tx::exportComplete(pad, open)) (void)fsutil::writeFileAtomic(marker, "done\n");
}

}  // namespace nimbusd
