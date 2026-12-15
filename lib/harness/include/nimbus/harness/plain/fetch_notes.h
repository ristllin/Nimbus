#pragma once
// fetch_notes.h - what became of a download a chat asked for, kept for that chat's next turn (lane E2-OWN1, B2c).
// fetch_url only queues: the download runs between turns, after the owner's approval when his policy asks for it.
// When it ends (saved, failed, denied) the device keeps one fact line for the chat that asked; that chat's next turn
// stores it as a device note (a Notice) right after the person's message, so the conversation holds it from then on
// and "fetch it, then play it" goes on without the owner repeating himself. It is never a turn of its own and never
// a model call: it waits for the chat's next message. The waiting step is already in the conversation: fetch_url's
// own result says the request waits for the owner. RAM only, as the fetch queue is: a restart drops both.
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "nimbus/harness/plain/texts.h"
#include "nimbus/orch/fetch_policy.h"

namespace agent {
namespace plain {

// "[device] download 3 saved as web/tone.mp3 (81234 B)" or "[device] download 3 not saved: <the queue's reason>".
inline std::string fetchNote(const nimbus::orch::FetchReq& r) {
  namespace dn = texts::device_notes;
  std::string out = std::string(dn::kFetchNote) + std::to_string(r.id);
  if (r.state == nimbus::orch::FetchState::Done)
    return out + dn::kFetchSaved + r.project + "/" + r.name + " (" + std::to_string(r.bytes) + " B)";
  std::string why;
  for (char c : r.err.substr(0, 160)) why += (static_cast<unsigned char>(c) < 0x20) ? ' ' : c;
  return out + dn::kFetchNotSaved + why;
}

// The lines kept for each chat until its next turn takes them (at most kMax in all; the oldest goes first). One
// task only (the device's turn task, which also pumps the fetch queue).
class ChatNotes {
 public:
  static constexpr size_t kMax = 16;
  void add(const std::string& chat, std::string line) {
    if (q_.size() >= kMax) q_.erase(q_.begin());
    q_.emplace_back(chat, std::move(line));
  }
  std::vector<std::string> take(const std::string& chat) {
    std::vector<std::string> out;
    for (auto it = q_.begin(); it != q_.end();) {
      if (it->first == chat) {
        out.push_back(std::move(it->second));
        it = q_.erase(it);
      } else {
        ++it;
      }
    }
    return out;
  }
  // Lines a turn that did not start (busy) took back, ahead of any newer ones.
  void putBack(const std::string& chat, const std::vector<std::string>& lines) {
    std::vector<std::pair<std::string, std::string>> back;
    for (const std::string& l : lines) back.emplace_back(chat, l);
    q_.insert(q_.begin(), back.begin(), back.end());
    while (q_.size() > kMax) q_.erase(q_.begin());
  }
  size_t size() const { return q_.size(); }

 private:
  std::vector<std::pair<std::string, std::string>> q_;
};

}  // namespace plain
}  // namespace agent
