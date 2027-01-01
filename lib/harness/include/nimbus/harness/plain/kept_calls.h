#pragma once
// plain/kept_calls.h - the calls that wait for the owner's tap (lane E2-ASK2; the rule is plain/rails.h's): a changing tool of an
// app, a message to another person, a file shared by link, a helper. The assistant wrote them after text from outside had
// arrived, so the device keeps each one as it was written, shows it on a card of the desk (plain/asks.h, AskKind::Call), and runs
// it once after his yes. No model is asked again.
//
// A few places, each a small file of its own. "Running" is written before a call goes out, so one that a restart cut is known as
// that: it may have gone through, and it is never run again. Portable; one task owns it. Tests: test/test_plain_kept_calls.
#include <cstdint>
#include <string>
#include <vector>

#include "nimbus/harness/plain/asks.h"
#include "nimbus/harness/plain/turn.h"   // TurnCtx, ToolCall

namespace agent {
namespace plain {

enum class KeptState : uint8_t { Free = 0, Waiting, Running, Done, Failed, Unknown, Dropped };

struct KeptCall {
  KeptState state = KeptState::Free;
  std::string id;                   // random: the desk's name for it
  std::string tool;                 // as the registry has it ("mcp.gmail.send_email", "send")
  std::string chat;                 // the chat whose turn wrote it
  std::string by;                   // what brought the outside text in ("gmail: read_email"; "" not known)
  std::string sum;                  // the app's tool list as it was then
  std::vector<std::string> args;    // one JSON object a call: calls of one tool in one message share a card
  std::vector<std::string> about;   // what the app said of a call that holds only a number
  uint32_t turn = 0;
  uint32_t ran = 0;                 // how many of them are through
  uint64_t at = 0, ended = 0;
};

// What running one brought.
struct KeptRun {
  bool sent = false;       // it went out (a tool of the device: it ran)
  bool answered = false;   // ... and was answered
  bool ok = false;
  std::string text;        // the answer, or why it did not go out
};

class KeptHost {
 public:
  virtual ~KeptHost() = default;
  virtual bool write(size_t slot, const std::string& blob) = 0;
  virtual bool read(size_t slot, std::string& blob) = 0;   // false: nothing there
  virtual uint32_t random() = 0;
  virtual uint64_t now() = 0;                              // epoch seconds; 0 while the clock is not set
  virtual std::string listSum(const std::string& tool) = 0;
  // Asked again right before it runs: may the chat's person call it now? "": yes, else the reason.
  virtual std::string closed(const KeptCall& k, const std::string& args) = 0;
  virtual KeptRun run(const KeptCall& k, const std::string& args) = 0;
};

class KeptCalls {
 public:
  static constexpr size_t kSlots = 8, kMaxBytes = 8000, kMaxTogether = 12;
  static constexpr uint64_t kLifeS = 6 * 3600, kPressS = 3600;
  enum class Keep : uint8_t { Kept, Same, Full, TooLong, NotStored };

  explicit KeptCalls(KeptHost& host) : host_(host) {}
  // The files, once after the start. Returns the title of each call that a restart cut, to be told.
  std::vector<std::string> load();

  Keep keep(const TurnCtx& turn, const ToolCall& call, const std::string& about);
  // The cards: what waits, oldest first. What waited for six hours is dropped.
  void waiting(std::vector<AskThing>& out);
  // The owner's answer. `line`: what he reads. `answer`: what the app or the tool said, from outside. False: it waits on.
  bool carry(const std::string& id, bool yes, std::string& line, std::string& answer);
  const KeptCall* find(const std::string& id) const;
  std::string show(const std::string& id) const;

  // For an hour after a card of an app its changing tools ask, whatever came before; for an hour after a "Drop it" every app's do,
  // and messages to other people.
  bool pressed(const std::string& tool) const;
  bool droppedLately() const;

 private:
  bool lately(uint64_t at) const;
  KeptCall* room();
  KeptCall* shared(const TurnCtx& turn, const std::string& tool, const std::string& args, size_t size, bool& again);
  bool store(const KeptCall& k);
  const KeptCall* earlierOf(const KeptCall& k) const;
  KeptRun runNext(KeptCall& k, std::string& why);
  bool runAll(KeptCall& k, std::string& line, std::string& answer);
  Keep join_(KeptCall& k, const std::string& args, const std::string& about);

  KeptHost& host_;
  KeptCall all_[kSlots];
};

// The device line the conversation keeps of a call that ended (texts.h kKept): which one, what became of it, when, and where the
// app's answer stands (`file`; "": it could not be stored). Never a word of that answer: it came from outside.
std::string keptOutcome(const KeptCall& k, uint32_t n, const std::string& clock, const std::string& answer, const std::string& file);
// "gmail: send_email" for a tool server's, a few words for the device's own.
std::string keptTitle(const std::string& tool);
// One value as a card shows it: on one line, with every line break, control and direction mark as a sign.
std::string keptValue(const std::string& text);
// Does this call hold nothing but numbers of things (an "id" and no words)? `id` gets the first.
bool onlyIds(const std::string& argsJson, std::string& id);
// The entry with `id` in what a tool answered, on one line ("" when there is none).
std::string entryWith(const std::string& text, const std::string& id);

}  // namespace plain
}  // namespace agent
