#pragma once
// plain/kept_calls.h - the calls that wait for the owner's tap (lane E2-ASK2; the rule is plain/rails.h's): a changing tool of an
// app, a message to another person, a file shared by link, a helper. The assistant wrote them after text from outside had
// arrived, so the device keeps each one as it was written, shows it on a card of the desk (plain/asks.h, AskKind::Call), and runs
// it once after his yes. No model is asked again.
//
// What a call only names is shown too: the entry of the app behind an id, the file or the routine behind its name. The file's
// checksum and the routine's words are kept with the call and compared right before it runs: another one is another card.
//
// A few places, each a small file of its own. "Running" is written before a call goes out, so one that a restart cut is known as
// that: it may have gone through, and it is never run again. Portable; one task owns it. Tests: test/test_plain_kept_calls.
#include <cstdint>
#include <string>
#include <vector>

#include "nimbus/harness/plain/asks.h"
#include "nimbus/harness/plain/turn.h"   // TurnCtx, ToolCall

namespace nimbus::orch {
class FileToolsIo;
}
namespace agent {
namespace plain {

enum class KeptState : uint8_t { Free = 0, Waiting, Running, Done, Failed, Unknown, Dropped };

struct KeptOne {
  std::string args;    // one JSON object
  std::string about;   // card lines: what the app said of its ids (KeptIds), or what the device knows of the thing it names
  std::string sum;     // KeptFact::sum as the card was written
};

struct KeptCall {
  KeptState state = KeptState::Free;
  std::string id;                   // random: the desk's name for it
  std::string tool;                 // as the registry has it ("mcp.gmail.send_email", "send")
  std::string chat;                 // the chat whose turn wrote it
  // Why it asks: the tool that brought the outside text in ("mcp.gmail.read_email"; "?" not known); "*gmail": nothing came from
  // outside, and the tool list of this app is another than the one he approved; "": a card of his within the hour.
  std::string by;
  std::string sum;                  // the app's tool list as it was then
  std::vector<KeptOne> calls;       // calls of one tool in one message share a card
  uint32_t turn = 0;
  uint32_t ran = 0;                 // how many of them are through
  uint64_t at = 0, ended = 0;
};

// What running one brought.
struct KeptRun {
  bool sent = false;       // it went out, or a part of it (a tool of the device: it ran)
  bool answered = false;   // ... and it is known what became of it
  bool ok = false;
  std::string text;        // the answer, or why it did not go out
};

// What the device itself knows of the thing a call of its own tools names: card lines ("" : nothing to say), and what tells this
// one from another that has the same name (a file's checksum).
struct KeptFact {
  std::string shown, sum;
};

// The ids in an app's call ({"message_id":"19ab77"}), and what the app itself said of each in this message.
class KeptIds {
 public:
  explicit KeptIds(const std::string& argsJson);
  bool any() const { return !ids_.empty(); }
  // One answer of the app. Only JSON counts, and of it only an object whose own id field is the very id: a text that somebody
  // wrote into a field never explains anything.
  void read(const std::string& text);
  // The card lines. An id with no entry, or with more than one that differ, is said to be one that can't be shown.
  std::string lines() const;

 private:
  struct One {
    std::string key, id, said;   // `said`: the entry on one line
    bool more = false;           // another entry has this id too
  };
  void match(const std::string& entry);
  void take(const std::string& key, const std::string& id);
  std::vector<One> ids_;
  bool only_ = true;             // the call holds nothing else
};

// KeptHost::said for a conversation of engine 2. Its answers to the calls that this device made ("mcp.todo.list") and to those
// that the AI provider made itself ("todo__list", its words between two lines of the device's).
void readAnswers(const TurnCtx& turn, const std::string& server, KeptIds& ids);

class KeptHost {
 public:
  virtual ~KeptHost() = default;
  virtual bool write(size_t slot, const std::string& blob) = 0;
  virtual bool read(size_t slot, std::string& blob) = 0;   // false: nothing there
  virtual uint32_t random() = 0;
  virtual uint64_t now() = 0;                              // epoch seconds; 0 while the clock is not set
  virtual std::string listSum(const std::string& tool) = 0;
  // An app whose tool list is another than the one he approved, this tool's own first ("": none).
  virtual std::string otherList(const std::string& tool) = 0;
  // Every answer of this app in the message under way, to ids.read().
  virtual void said(const TurnCtx& turn, const std::string& server, KeptIds& ids) = 0;
  virtual KeptFact fact(const std::string& tool, const std::string& argsJson) = 0;
  // Whose chat this is, for the card: "Kim (777)"; "" the owner's own.
  virtual std::string who(const std::string& chat) = 0;
  // Asked again right before it runs: may the chat's person call it now? "": yes, else the reason.
  virtual std::string closed(const KeptCall& k, const std::string& args) = 0;
  virtual KeptRun run(const KeptCall& k, const std::string& args) = 0;
};

class KeptCalls {
 public:
  // kMaxShown: what Telegram takes of one text in eight messages, however it is cut (orch/deliver_text.h).
  static constexpr size_t kSlots = AskDesk::kForCalls, kMaxBytes = 8000, kMaxTogether = 12, kMaxShown = 15000;
  static constexpr uint64_t kLifeS = 6 * 3600, kPressS = 3600;
  enum class Keep : uint8_t { Kept, Same, Full, TooLong, NotStored };

  explicit KeptCalls(KeptHost& host) : host_(host) {}
  // The files, once after the start. Returns each call that a restart cut, to be told.
  std::vector<KeptCall> load();

  Keep keep(const TurnCtx& turn, const ToolCall& call);
  // The cards of what waits.
  void waiting(std::vector<AskThing>& out);
  // The owner's answer. `line`: what he reads. `answer`: what the app or the tool said, from outside. False: it waits on.
  bool carry(const std::string& id, bool yes, std::string& line, std::string& answer);
  const KeptCall* find(const std::string& id) const;
  // It was under way when the device stopped, no clear answer came, or some of its calls are through.
  bool mayHaveRun(const std::string& id) const;
  std::string show(const std::string& id) const;

  // For an hour after a card of an app its changing tools ask, whatever came before; for an hour after a "Drop it" every app's do,
  // and messages to other people.
  bool pressed(const std::string& tool);
  bool droppedLately();

 private:
  void tidy();
  bool lately(uint64_t at) const;
  KeptCall* room();
  KeptCall* shared(const TurnCtx& turn, const std::string& tool, const std::string& args, bool& again);
  void begin(KeptCall& k, const TurnCtx& turn, const std::string& tool);
  Keep put(KeptCall& k, const KeptOne& one);
  bool store(const KeptCall& k);
  void readSlot(size_t i);
  void addArg(std::string& out, bool own, const char* key, const std::string& value, size_t max) const;
  void addArgs(std::string& out, const KeptCall& k, const std::string& json, size_t max) const;
  bool unsureBefore(const std::string& tool) const;
  std::string words(const KeptCall& k, size_t max) const;
  bool runAll(KeptCall& k, std::string& line, std::string& answer);
  bool asShown(KeptCall& k, std::string& line);

  KeptHost& host_;
  KeptCall all_[kSlots];
};

// The device line the conversation keeps of a call that ended (texts.h kKept): which one, what became of it, when, and where the
// app's answer stands (`file`; "": it could not be stored). Never a word of that answer: it came from outside.
std::string keptOutcome(const KeptCall& k, uint32_t n, const std::string& clock, const std::string& answer, const std::string& file);
// "gmail: send_email" for a tool server's, a few words for the device's own.
std::string keptTitle(const std::string& tool);
// The files that a call of the device's own names ("path", "files"), as they are now: size, time, checksum (of the content: one
// that the index does not know is read whole). `when`: a time in his words.
KeptFact keptFiles(const std::string& argsJson, nimbus::orch::FileToolsIo& io, std::string (*when)(uint64_t));
// One field of a call's arguments, as text ("": none).
std::string keptArg(const std::string& argsJson, const char* key);
// A person for a card: "Kim (777)"; without a name he is not one the owner named.
std::string keptPerson(const std::string& label, const std::string& chat);
// One value as a card shows it: on one line, with every line break, run of blanks, control and direction mark as a sign.
std::string keptValue(const std::string& text);

}  // namespace plain
}  // namespace agent
