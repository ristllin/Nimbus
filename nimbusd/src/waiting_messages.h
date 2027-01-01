#pragma once
// waiting_messages.h - lane E2-MOV1: a person's message that waits for its turn is on the volume, not only in memory.
//
// Telegram forgets a message once it was received, and the page has shown it as sent. A Stop, a roll to another image or
// a kill ends the process while messages may wait behind a running turn (a Stop leaves about 30 seconds, a turn can take
// minutes), and they were gone. So each message is kept here when it is received and leaves when its turn starts; the
// next start of this release runs what is still here, in order, once. One that waited longer than a day (the volume ran
// an older release meanwhile) is not answered as if it were new: it goes into the conversation as a message without an
// answer (the caller's part).
//
// Never answered twice: when its turn starts, a mark says so and names the newest row of the history. The next start
// finds the mark, and a row of that person after it means that the conversation has the message (an engine 2 turn that
// was cut is finished there); with no such row the turn had not begun, and it runs, but not a third time: its sender is
// told.
//
// <data>/waiting, outside mem/, so that a backup does not hold it and a restored one never answers an old message
// again. It holds a person's words: the folder and its files are the daemon's user's alone. A message is one .json, one
// .bin for each photo and the .turn mark; the .json is written last and removed first, so a cut leaves a whole message
// or none. Bounded: what is past the bounds, or refused by the volume, runs from memory only, and its sender is told.
#include <sys/stat.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <ArduinoJson.h>

#include "hosted_photos.h"   // PhotoIn
#include "posix_fs.h"        // fsutil

namespace nimbusd {

// What the sender of a message that could not be kept is told while it waits.
inline constexpr char kNotKeptLine[] =
    "The assistant answers this after what it's working on now. It could not be saved meanwhile: if no answer comes, "
    "send it again.";
// ... and the sender of one that left the queue because too many wait.
inline constexpr char kTooManyWaitLine[] =
    "Too many messages are waiting, so your oldest one will not be answered. Send it again later.";

// ... and the sender of one whose turn ended the process twice, which is not tried a third time.
inline constexpr char kStoppedTwiceLine[] =
    "The assistant stopped twice while it worked on your message, so it was not answered. Send it again, perhaps in "
    "other words.";
// ... and the sender of one that waited while the assistant was stopped for more than a day.
inline constexpr char kWaitedTooLongLine[] =
    "Your message waited more than a day while the assistant was stopped, so it was not answered. Send it again if it "
    "still matters.";

// The Telegram update a message came with, and the bot that had it: every bot counts its own (lane E2-HST1). id 0: none.
struct TgUpdateId {
  int64_t bot = 0;
  int32_t id = 0;
};

struct WaitingMessage {
  std::string id;   // "" when it could not be kept
  std::string chat, text;
  uint64_t at = 0;    // when it was received
  uint32_t row = 0;   // the history's newest row then: a /clear after it takes the message along
  std::vector<PhotoIn> photos;
  TgUpdateId update;
  // Its turn's mark: how many times it started (0: never), and the newest row at the last start.
  int starts = 0;
  uint32_t startRow = 0;
};

class WaitingMessages {
 public:
  static constexpr size_t kMaxMessages = 200;
  static constexpr size_t kMaxBytes = 32 * 1024 * 1024;   // all of them, photos included (read into memory at a start)

  // The folder, and what an earlier process left in it (read now, before this one keeps anything there).
  void setDir(std::string dir) {
    dir_ = std::move(dir);
    (void)::chmod(dir_.c_str(), 0700);
    sizes_.clear();
    bytes_ = 0;
    left_ = readLeft();
  }
  // That, oldest first; once.
  std::vector<WaitingMessage> takeLeft() { return std::exchange(left_, {}); }
  // The newest update of `bot` among them, before they are taken; 0: none (lane E2-HST1).
  int32_t newestLeft(int64_t bot) const {
    int32_t newest = 0;
    for (const WaitingMessage& m : left_)
      if (m.update.bot == bot) newest = std::max(newest, m.update.id);
    return newest;
  }

  // Keeps `m` and answers its id; "" when nothing is kept (no folder set, past the bounds, or the volume refused).
  std::string add(const WaitingMessage& m, uint64_t nowMs) {
    if (dir_.empty() || sizes_.size() >= kMaxMessages) return std::string();
    size_t size = m.text.size();
    for (const PhotoIn& p : m.photos) size += p.bytes ? p.bytes->size() : 0;
    if (size > kMaxBytes - bytes_ || !fsutil::mkdirs(dir_) || ::chmod(dir_.c_str(), 0700) != 0) return std::string();
    last_ = std::max(last_ + 1, nowMs);   // rises, also over a restart: the names are the order
    char id[24];
    std::snprintf(id, sizeof id, "%016llx", (unsigned long long)last_);
    JsonDocument doc;
    doc["chat"] = m.chat;
    doc["text"] = m.text;
    doc["at"] = m.at;
    doc["row"] = m.row;
    if (m.update.id) {
      doc["update"]["bot"] = m.update.bot;
      doc["update"]["id"] = m.update.id;
    }
    for (size_t i = 0; i < m.photos.size(); ++i) {
      const PhotoIn& p = m.photos[i];
      describe(p, doc["photos"].add<JsonObject>());
      if (p.bytes && !fsutil::writeFileAtomic(photoPath(id, i), *p.bytes, 0600)) return remove(id), std::string();
    }
    std::string json;
    serializeJson(doc, json);
    if (!fsutil::writeFileAtomic(path(id), json, 0600)) return remove(id), std::string();
    count(id, size);
    return id;
  }

  // Its turn starts now, for the `starts`th time; `row`: the history's newest. False: no mark could be written.
  bool mark(const std::string& id, int starts, uint32_t row) {
    return !id.empty() && fsutil::writeFileAtomic(markPath(id), std::to_string(starts) + " " + std::to_string(row), 0600);
  }

  // Its turn is over, or nobody will answer it.
  void remove(const std::string& id) {
    if (id.empty()) return;
    const auto it = sizes_.find(id);
    if (it != sizes_.end()) bytes_ -= it->second, sizes_.erase(it);
    std::remove(path(id).c_str());
    for (const std::string& n : names())
      if (n.compare(0, id.size() + 1, id + ".") == 0) std::remove((dir_ + "/" + n).c_str());
  }

 private:
  // What is kept of a photo, a document or a voice note beside its bytes.
  static void describe(const PhotoIn& p, JsonObject o) {
    o["project"] = p.project;
    o["name"] = p.name;
    o["why"] = p.why;
    o["tooLarge"] = p.tooLarge;
    o["told"] = (int)p.told;
    if (!p.called.empty()) o["called"] = p.called;
    if (p.note) {   // lane E2-HST1: a voice note
      JsonObject v = o["voice"].to<JsonObject>();
      v["caption"] = p.note->caption;
      v["forwarded"] = p.note->forwarded;
      v["from"] = p.note->from;
      v["before"] = p.note->before;
    }
    o["size"] = p.bytes ? p.bytes->size() : 0;
  }
  std::vector<WaitingMessage> readLeft() {
    std::vector<WaitingMessage> out;
    const std::vector<std::string> all = names();
    for (const std::string& n : all) {
      if (n.size() != 21 || n.compare(16, 5, ".json") != 0) continue;
      WaitingMessage m;
      m.id = n.substr(0, 16);
      last_ = std::max(last_, (uint64_t)std::strtoull(m.id.c_str(), nullptr, 16));
      size_t size = 0;
      const bool whole = read(m, size);
      count(m.id, size);
      if (whole) out.push_back(std::move(m));
      else std::fprintf(stderr, "[nimbusd] a waiting message could not be read: %s\n", n.c_str());
    }
    for (const std::string& n : all)   // the rest of a message that was cut while it was written or removed
      if (std::none_of(all.begin(), all.end(), [&n](const std::string& j) { return j == n.substr(0, 16) + ".json"; }))
        std::remove((dir_ + "/" + n).c_str());
    return out;
  }

  void count(const std::string& id, size_t size) {
    sizes_[id] = size;
    bytes_ += size;
  }

  std::string path(const std::string& id) const { return dir_ + "/" + id + ".json"; }
  std::string markPath(const std::string& id) const { return dir_ + "/" + id + ".turn"; }
  std::string photoPath(const std::string& id, size_t i) const { return dir_ + "/" + id + "." + std::to_string(i) + ".bin"; }

  std::vector<std::string> names() const {
    std::vector<std::string> out = PosixEpiFs().list(dir_);
    std::sort(out.begin(), out.end());
    return out;
  }
  bool read(WaitingMessage& m, size_t& size) const {
    std::string json, mark;
    JsonDocument doc;
    if (!fsutil::readFile(path(m.id), json) || deserializeJson(doc, json)) return false;
    m.chat = doc["chat"] | "";
    m.text = doc["text"] | "";
    m.at = doc["at"] | uint64_t(0);
    m.row = doc["row"] | uint32_t(0);
    m.update = TgUpdateId{doc["update"]["bot"] | int64_t(0), doc["update"]["id"] | int32_t(0)};
    if (fsutil::readFile(markPath(m.id), mark)) {
      unsigned row = m.row;
      if (std::sscanf(mark.c_str(), "%d %u", &m.starts, &row) != 2) m.starts = 1;
      m.startRow = row;
    }
    size += m.text.size();
    size_t i = 0;
    for (JsonObjectConst o : doc["photos"].as<JsonArrayConst>()) {
      PhotoIn p;
      p.project = o["project"] | "";
      p.name = o["name"] | "";
      p.why = o["why"] | "";
      p.tooLarge = o["tooLarge"] | false;
      const JsonObjectConst v = o["voice"];
      if (!v.isNull()) p.note = std::make_shared<const VoiceNote>(VoiceNote{v["caption"] | "", v["forwarded"] | false, v["from"] | "", v["before"] | ""});
      p.told = nimbus::tg::kindRow((nimbus::tg::Attachment::Kind)(o["told"] | 0)).kind;
      p.called = o["called"] | "";
      const size_t want = o["size"] | size_t(0);
      std::string bytes;
      if (want && (!fsutil::readFile(photoPath(m.id, i), bytes) || bytes.size() != want)) return false;
      size += want;
      if (want) p.bytes = std::make_shared<const std::string>(std::move(bytes));
      m.photos.push_back(std::move(p));
      ++i;
    }
    return !m.chat.empty();
  }

  std::string dir_;
  std::vector<WaitingMessage> left_;
  uint64_t last_ = 0;
  std::map<std::string, size_t> sizes_;   // every message on the volume, and all their bytes
  size_t bytes_ = 0;
};

}  // namespace nimbusd
