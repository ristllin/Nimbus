#pragma once
#include <sys/stat.h>
#include <sys/statvfs.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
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
// theirs. A release that ran in between numbered its own rows from 2 on; those numbers change too, which is safe only
// while nothing on the volume names a row by its number: a summary's record, a photo's settled text, engine 2's store, a
// "turn:" tag (v4.5.13 writes none of them). Where something does, nothing is changed and engine 2 does not start: the
// earlier engine keeps the conversation and /api/state says why (engine2Refused).
//
// Safe to kill at any point. The old files are first copied whole to <data>/before-v6/episodic (outside mem/, which a
// backup holds in memory). Then the day files are written new, each at once, the newest first and the one with the
// first row without a number last: until that one is written, the next start finds the same first row and ends in the
// same bytes. A start that could not finish does not run engine 2, whose import would pass over the rest for good.
namespace nimbusd {

class MoveIn {
 public:
  using FreeBytes = std::function<uint64_t(const std::string& dir)>;
  explicit MoveIn(std::string dataDir, FreeBytes freeBytes = nullptr)
      : data_(std::move(dataDir)), freeBytes_(freeBytes ? std::move(freeBytes) : FreeBytes(&MoveIn::freeOnDisk)) {}

  // "" when every row has a number now, else the one plain line why the conversation stays as it is.
  std::string run() {
    days_.clear();
    top_ = next_ = 0;
    without_ = changed_ = 0;
    bytes_ = 0;
    tagged_ = false;
    for (const std::string& name : dayNames()) scan(name);
    if (!next_) return std::string();
    if (changed_ && namedByNumber())
      return "engine 2 did not start: " + std::to_string(without_) + " rows of this conversation have no number, and other "
             "rows are referred to by theirs. Nothing was changed, and the earlier engine keeps the conversation";
    std::string why = keepAside();
    for (size_t i = days_.size(); why.empty() && i-- > 0;) why = rewrite(days_[i]);
    if (why.empty())
      std::fprintf(stderr, "[nimbusd] move-in: %zu rows had no number: numbered up to %s, %zu other numbers changed\n", without_,
                   nimbus::orch::tx::rowIdString(next_ - 1).c_str(), changed_);
    return why;
  }

 private:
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

  void scan(const std::string& name) {
    std::string bytes;
    (void)fsutil::readFile(dir() + "/" + name, bytes);
    bytes_ += bytes.size();
    Day day{name, 0, 0};
    eachLine(bytes, [&](const std::string&, bool row, const nimbus::orch::EpisodicMessage& m) {
      if (!row) return;
      const uint64_t id = nimbus::orch::tx::rowIdNumber(m.id);
      tagged_ = tagged_ || m.tags.find("turn:m") != std::string::npos;
      if (!next_ && !m.id.empty()) {
        top_ = std::max(top_, id);
        ++day.skip;
        return;
      }
      if (!next_) next_ = top_ + 1;
      if (!day.first) day.first = next_;
      if (m.id.empty()) ++without_;
      else if (id != next_) ++changed_;
      ++next_;
    });
    if (day.first) days_.push_back(day);
  }

  bool namedByNumber() const {
    std::string fold, photos;
    (void)fsutil::readFile(data_ + "/mem/chatsum.txt", fold);     // the summaries: covered through a row
    (void)fsutil::readFile(data_ + "/mem/rowtext.txt", photos);   // a photo row's settled text, by its row
    struct stat st;
    return tagged_ || !fold.empty() || !photos.empty() || ::stat((data_ + "/mem/tx").c_str(), &st) == 0;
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
      if (!fsutil::readFile(dir() + "/" + n, bytes) || !fsutil::writeFileAtomic(to, bytes) || !fsutil::readFile(to, back) ||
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
    bool ok = fsutil::readFile(path, bytes);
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
      out += kHead + nimbus::orch::tx::rowIdString(n++) + "\"" + line.substr(std::min(old.size(), line.size()));
    });
    if (ok && (out == bytes || fsutil::writeFileAtomic(path, out))) return std::string();
    return "engine 2 did not start: the conversation's file " + day.name + " could not be written; the next start goes on";
  }

  inline static const std::string kHead = "{\"id\":\"";   // how every release's writer starts a row

  std::string data_;
  FreeBytes freeBytes_;
  std::vector<Day> days_;   // from the first row without a number on
  uint64_t top_ = 0;        // the highest number before it
  uint64_t next_ = 0;       // the next number to give; 0: every row has one
  uint64_t bytes_ = 0;
  size_t without_ = 0, changed_ = 0;
  bool tagged_ = false;
};

// Why this start must not run engine 2 ("" when it may). Set before the engine starts, read by main.cpp.
inline std::string& moveInRefusalSlot() {
  static std::string why;
  return why;
}
inline const std::string& moveInRefusal() { return moveInRefusalSlot(); }

// Once at each start, before the day streams are read (rig.h buildMemory).
inline void moveInBeforeHydrate(const std::string& dataDir) { moveInRefusalSlot() = MoveIn(dataDir).run(); }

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
