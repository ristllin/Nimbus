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
// <data>/waiting, outside mem/, so that a restored backup never answers an old message again. A message is one .json
// and one .bin for each photo; the .json is written last and removed first, so a cut leaves a whole message or none.
#include <dirent.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <ArduinoJson.h>

#include "hosted_photos.h"   // PhotoIn
#include "posix_fs.h"        // fsutil

namespace nimbusd {

struct WaitingMessage {
  std::string id;   // "" when it could not be kept
  std::string chat, text;
  uint64_t at = 0;   // when it was received
  std::vector<PhotoIn> photos;
};

class WaitingMessages {
 public:
  // The folder, and what an earlier process left in it (read now, before this one keeps anything there).
  void setDir(std::string dir) {
    dir_ = std::move(dir);
    left_ = readLeft();
  }
  // That, oldest first; once.
  std::vector<WaitingMessage> takeLeft() { return std::exchange(left_, {}); }

  // Keeps `m` and answers its id; "" when nothing is kept (no folder set, or the volume refused).
  std::string add(const WaitingMessage& m, uint64_t nowMs) {
    if (dir_.empty()) return std::string();
    last_ = std::max(last_ + 1, nowMs);   // rises, also over a restart: the names are the order
    char id[24];
    std::snprintf(id, sizeof id, "%016llx", (unsigned long long)last_);
    JsonDocument doc;
    doc["chat"] = m.chat;
    doc["text"] = m.text;
    doc["at"] = m.at;
    for (size_t i = 0; i < m.photos.size(); ++i) {
      const PhotoIn& p = m.photos[i];
      JsonObject o = doc["photos"].add<JsonObject>();
      o["project"] = p.project;
      o["name"] = p.name;
      o["why"] = p.why;
      o["tooLarge"] = p.tooLarge;
      o["size"] = p.bytes ? p.bytes->size() : 0;
      if (p.bytes && !fsutil::writeFileAtomic(photoPath(id, i), *p.bytes)) return remove(id), std::string();
    }
    std::string json;
    serializeJson(doc, json);
    if (!fsutil::writeFileAtomic(path(id), json)) return remove(id), std::string();
    return id;
  }

  // Its turn starts, or nobody will answer it.
  void remove(const std::string& id) {
    if (id.empty()) return;
    std::remove(path(id).c_str());
    for (const std::string& n : names())
      if (n.compare(0, id.size() + 1, id + ".") == 0) std::remove((dir_ + "/" + n).c_str());
  }

 private:
  std::vector<WaitingMessage> readLeft() {
    std::vector<WaitingMessage> out;
    const std::vector<std::string> all = names();
    for (const std::string& n : all) {
      if (n.size() != 21 || n.compare(16, 5, ".json") != 0) continue;
      WaitingMessage m;
      m.id = n.substr(0, 16);
      last_ = std::max(last_, (uint64_t)std::strtoull(m.id.c_str(), nullptr, 16));
      if (read(m)) out.push_back(std::move(m));
      else std::fprintf(stderr, "[nimbusd] a waiting message could not be read: %s\n", n.c_str());
    }
    for (const std::string& n : all)   // the rest of a message that was cut while it was written or removed
      if (std::none_of(all.begin(), all.end(), [&n](const std::string& j) { return j == n.substr(0, 16) + ".json"; }))
        std::remove((dir_ + "/" + n).c_str());
    return out;
  }

  std::string path(const std::string& id) const { return dir_ + "/" + id + ".json"; }
  std::string photoPath(const std::string& id, size_t i) const { return dir_ + "/" + id + "." + std::to_string(i) + ".bin"; }

  std::vector<std::string> names() const {
    std::vector<std::string> out = PosixEpiFs().list(dir_);
    std::sort(out.begin(), out.end());
    return out;
  }
  bool read(WaitingMessage& m) const {
    std::string json;
    JsonDocument doc;
    if (!fsutil::readFile(path(m.id), json) || deserializeJson(doc, json)) return false;
    m.chat = doc["chat"] | "";
    m.text = doc["text"] | "";
    m.at = doc["at"] | uint64_t(0);
    size_t i = 0;
    for (JsonObjectConst o : doc["photos"].as<JsonArrayConst>()) {
      PhotoIn p;
      p.project = o["project"] | "";
      p.name = o["name"] | "";
      p.why = o["why"] | "";
      p.tooLarge = o["tooLarge"] | false;
      const size_t size = o["size"] | size_t(0);
      std::string bytes;
      if (size && (!fsutil::readFile(photoPath(m.id, i), bytes) || bytes.size() != size)) return false;
      if (size) p.bytes = std::make_shared<const std::string>(std::move(bytes));
      m.photos.push_back(std::move(p));
      ++i;
    }
    return !m.chat.empty();
  }

  std::string dir_;
  std::vector<WaitingMessage> left_;
  uint64_t last_ = 0;
};

}  // namespace nimbusd
