#pragma once
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "posix_platform.h"

// reply_buffer - a bounded, thread-safe ring of the most recent chat entries
// (owner prompts and assistant replies). The web chat page (served at "/") polls
// it read-only through GET /api/replies. Two producers write to it: the HTTP
// control surface records the owner's prompt when a web message is posted, and
// the engine's delivery hook records every reply the engine produces (the same
// hook that forwards to Telegram).
//
// Read discipline: entries are NEVER cleared on read. A poll only ever asks for
// entries newer than a sequence number, so multiple browser tabs can each poll
// independently and all see the same transcript. Memory stays bounded: at most
// `cap` entries are retained; the oldest are evicted past that.
namespace nimbusd {

// Pictures a running turn made for a chat that draws them itself (the web chat), by chat, until that chat's next entry
// takes them (lane E2-HST1, design v6.5.0 B9). One a process: the tool that makes a picture and the hook that delivers
// a reply meet only here. Thread-safe.
class ReplyPictures {
 public:
  void add(const std::string& chat, const std::string& path) {
    std::lock_guard<std::mutex> lk(mu_);
    waiting_[chat].push_back(path);
  }
  std::vector<std::string> take(const std::string& chat) {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<std::string> out;
    const auto it = waiting_.find(chat);
    if (it == waiting_.end()) return out;
    out.swap(it->second);
    waiting_.erase(it);
    return out;
  }
  bool waiting(const std::string& chat) const {
    std::lock_guard<std::mutex> lk(mu_);
    return waiting_.count(chat) != 0;
  }

 private:
  mutable std::mutex mu_;
  std::map<std::string, std::vector<std::string>> waiting_;
};
// The tag of an assistant's row that names the picture it shows.
inline constexpr char kPictureTag[] = "file:";
inline ReplyPictures& replyPictures() {
  static ReplyPictures p;
  return p;
}

class ReplyBuffer {
 public:
  struct Entry {
    uint64_t    seq;      // monotonic, starts at 1
    uint64_t    tsEpoch;  // wall-clock seconds when recorded
    std::string role;     // "user" or "assistant"
    std::string text;
    std::string chat;     // delivery channel of an assistant reply ("owner" for web,
                          // a Telegram chat id otherwise); "" for untagged/user rows
    uint64_t    turnId;   // the web turn this assistant reply answers (its prompt-row
                          // seq); 0 for user rows and non-web deliveries (CUM-293)
    std::string file;     // the stored picture this entry shows ("images/cat.jpg"), "" for none (lane E2-HST1)
  };

  explicit ReplyBuffer(size_t cap = 50) : cap_(cap ? cap : 1) {}

  // Append an entry, assign the next sequence number, evict past the cap.
  // Returns the assigned sequence. `chat` tags an assistant reply's delivery channel
  // so the web chat surface can match only its own turns' replies (CUM-218); `turnId`
  // tags WHICH web turn it answers so the match is by id, not ring position (CUM-293).
  // An assistant entry takes the pictures that wait for its chat: it shows the last one, each earlier one is an entry
  // of its own before it (its text is the path). Thread-safe.
  uint64_t push(const std::string& role, const std::string& text,
                const std::string& chat = "", uint64_t turnId = 0) {
    std::vector<std::string> pictures;
    if (role == "assistant") pictures = replyPictures().take(chat);
    std::lock_guard<std::mutex> lk(mu_);
    for (size_t i = 0; i + 1 < pictures.size(); ++i)
      entries_.push_back(Entry{++lastSeq_, vclock::epoch(), role, pictures[i], chat, turnId, pictures[i]});
    const uint64_t seq = ++lastSeq_;
    entries_.push_back(Entry{seq, vclock::epoch(), role, text, chat, turnId, pictures.empty() ? std::string() : pictures.back()});
    // A reply no web turn is waiting for (a sub-agent's result, its acknowledgement, a
    // routine's message): the page's watcher re-reads the history when this moves.
    if (role == "assistant" && turnId == 0) asyncSeq_++;
    while (entries_.size() > cap_) entries_.pop_front();
    return seq;
  }

  // The highest sequence assigned so far (0 = nothing recorded yet).
  uint64_t lastSeq() const {
    std::lock_guard<std::mutex> lk(mu_);
    return lastSeq_;
  }

  // How many replies arrived outside any web turn, or after the message its page took as the turn's answer (device
  // WebChatBook::asyncSeq).
  uint32_t asyncSeq() const {
    std::lock_guard<std::mutex> lk(mu_);
    return asyncSeq_;
  }

  // A web turn finished running. Turns run strictly in order, so the newest id is
  // enough: every turn at or below it is over. One that sent more than one message (the reply, then
  // its check's line a second or two later) moves asyncSeq: the page took one of them and asks no
  // more for this turn; it reads the history, where all of them are by now.
  void noteTurnEnded(uint64_t turnId) {
    std::lock_guard<std::mutex> lk(mu_);
    if (turnId > endedTurn_) endedTurn_ = turnId;
    int sent = 0;
    for (const Entry& e : entries_) sent += turnId && e.turnId == turnId && e.role == "assistant";
    if (sent > 1) asyncSeq_++;
  }

  // Number of retained entries (for tests).
  size_t size() const {
    std::lock_guard<std::mutex> lk(mu_);
    return entries_.size();
  }

  // Outcome of matching a web turn against the ring (CUM-293):
  //   Own   - this turn delivered at least one reply; outText is its LAST (final) one.
  //   Later - this turn delivered nothing and it is over: the engine said so, or a LATER
  //           web turn already delivered, which (by the strict-FIFO one-turn-at-a-time
  //           engine) proves the same. Its bubble resolves to an honest empty.
  //   None  - neither yet; this turn is still in flight.
  enum class TurnMatch { None, Own, Later };

  // Match web turn `turnId` on the `chat` channel in ONE locked pass over the ring.
  // Matching by turn id (not ring position) is what makes the web reply matcher robust
  // to a turn that delivers zero or several messages: no earlier turn's spillover and
  // no later turn's reply can ever satisfy a different turn's id. A single scan (vs two
  // separate locked queries) also closes the window where this turn's own reply could
  // land between two calls and be skipped in favour of a later turn's. turnId 0 never
  // matches as "own", so user rows and non-web deliveries are excluded.
  // `outFile`: the picture that reply shows ("" for none).
  TurnMatch matchWebTurn(uint64_t turnId, const std::string& chat, std::string& outText, std::string* outFile = nullptr) const {
    std::lock_guard<std::mutex> lk(mu_);
    bool own = false, later = false;
    for (const auto& e : entries_) {
      if (e.role != "assistant" || e.chat != chat) continue;
      if (turnId != 0 && e.turnId == turnId) {   // last wins
        outText = e.text;
        if (outFile) *outFile = e.file;
        own = true;
      } else if (e.turnId > turnId) {
        later = true;
      }
    }
    if (own) return TurnMatch::Own;
    return (later || (turnId != 0 && turnId <= endedTurn_)) ? TurnMatch::Later : TurnMatch::None;
  }

  // A JSON array of the retained entries with seq > afterSeq, oldest first.
  std::string sinceJsonArray(uint64_t afterSeq) const {
    std::lock_guard<std::mutex> lk(mu_);
    std::string j = "[";
    bool first = true;
    for (const auto& e : entries_) {
      if (e.seq <= afterSeq) continue;
      if (!first) j += ",";
      first = false;
      // role is a fixed literal ("user"/"assistant") today; encode it through the
      // same escaper as text anyway, so a future non-literal role can never break
      // out of the JSON string (defense in depth).
      j += "{\"seq\":" + std::to_string(e.seq) +
           ",\"ts\":" + std::to_string(e.tsEpoch) +
           ",\"role\":" + jsonString(e.role) +
           ",\"text\":" + jsonString(e.text) +
           (e.file.empty() ? std::string() : ",\"file\":" + jsonString(e.file)) + "}";
    }
    j += "]";
    return j;
  }

  // Encode an arbitrary byte string as a JSON string literal (quotes included).
  // Escapes the JSON-reserved characters and all C0 control bytes; UTF-8 bytes
  // pass through unchanged (valid inside a JSON string).
  static std::string jsonString(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
      switch (c) {
        case '"':  o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n";  break;
        case '\r': o += "\\r";  break;
        case '\t': o += "\\t";  break;
        default:
          if (c < 0x20) { char b[8]; std::snprintf(b, sizeof(b), "\\u%04x", c); o += b; }
          else o += (char)c;
      }
    }
    o += "\"";
    return o;
  }

 private:
  mutable std::mutex   mu_;
  std::deque<Entry>    entries_;
  uint64_t             lastSeq_ = 0;
  uint64_t             endedTurn_ = 0;   // newest web turn the engine finished
  uint32_t             asyncSeq_ = 0;    // replies outside any web turn
  size_t               cap_;
};

}  // namespace nimbusd
