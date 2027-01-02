#pragma once
// plain/asks.h - the one table of everything that waits for the owner (lane E2-ASK2): a skill, a routine, a note, a tool
// server, a download, or a call the assistant wrote after text from outside. Portable, for the device and the hosted daemon.
//
// The stores stay the truth of what waits. The desk reads them (AskHost::waiting) and gives each waiting thing a card: a number
// that is used once, a digest over everything a yes would put in force, and a random tag for the buttons. So no store has to
// report a change: a thing that became another one has another digest. Its card closes and it gets a new one, and an answer to
// the old card, by number, by name or by tap, approves nothing. The counter and the cards stand in one small file, written
// before a number is shown; how far the counter may have come stands in a second place, so a lost file gives no number twice.
//
// One task owns a desk (the poll task; the daemon's engine thread). Tests: test/test_plain_asks.
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <list>
#include <string>
#include <string_view>
#include <vector>

#include "nimbus/net/tg_buttons.h"
#include "nimbus/orch/file_aids.h"   // askSay, askAdd
#include "nimbus/tg_updates.h"   // tg::Tap

namespace agent {
namespace plain {

using nimbus::orch::aids::detail::askAdd;
using nimbus::orch::aids::detail::askSay;

enum class AskKind : uint8_t { Skill = 0, Routine, Note, Server, Download, Call };
inline constexpr size_t kAskKinds = 6;

// How a kind is called, and the command that answers it ("" : /ok and /no alone).
struct AskKindRow {
  const char* noun;      // "a routine"
  const char* command;   // "/loop"
  const char* object;    // a word between the answer and the number ("note ")
};
const AskKindRow& askKindRow(AskKind k);

// One waiting thing, as its store tells it.
struct AskThing {
  AskKind kind = AskKind::Skill;
  std::string id;        // the store's own name for it
  std::string body;      // everything a yes puts in force; only its digest is kept
  std::string text;      // the card's words: a few short lines
  std::string chat;      // the chat whose message asks ("": the owner's)
  uint8_t buttons = nimbus::net::kTgYesNo;
  std::string earlier;   // kTgInstead: the id of the one that waited first
  bool partly = false;   // `text` is not the whole: no yes before all of it reached him, as a card of its own ("Show")
};

enum class AskState : uint8_t { Open = 0, Approved, Dropped, Changed, Gone };

struct AskEntry {
  uint32_t n = 0;
  AskKind kind = AskKind::Skill;
  AskState state = AskState::Open;
  enum : uint8_t {
    kTold = 1,     // its message went out (or an earlier version told of it)
    kSeen = 2,     // the owner saw it: its message, or its line in a list
    kAgain = 4,    // it took the place of a card the owner had seen
    kWhole = 8,    // he was sent the whole of a thing its card shows only the beginning of
    kRan = 16,     // an action that left the list after it, or a part of it, may have gone through (AskHost::mayHaveRun)
    kAsked = 32,   // he was told that its message follows: it is no notice, and no quiet hour holds it
    kAll = 64,     // the whole of it goes out next, as a card of its own
  };
  uint8_t flags = 0;
  std::string id, digest, tag, chat;
  uint64_t at = 0;       // when it was made
  uint64_t ended = 0;
};

// One message that asks.
struct AskCard {
  uint32_t n = 0;
  AskKind kind = AskKind::Skill;
  std::string chat, text;
  nimbus::net::TgButtons buttons{};
  bool asked = false;    // he asked for this message just now: it is no notice, and no quiet hour holds it
};

// What a tap is answered with. Every field empty: nothing.
struct AskTap {
  std::string toast;     // the small line Telegram shows on the button
  std::string edit;      // the message's new text; its buttons go with it
  bool strip = false;    // the buttons go, the text stays
  bool answered = false; // "Running it now" stands on the button: what came of it goes into a message
  std::string message;   // a message of its own (Show; why it did not work)
};

class AskHost {
 public:
  virtual ~AskHost() = default;
  // Everything that waits now. A bit of `unread` (1 << kind): that store could not be read, so its cards stay as they are.
  virtual void waiting(std::vector<AskThing>& out, uint32_t& unread) = 0;
  // Runs the owner's answer in the store. False: nothing changed. `line`: what he reads.
  virtual bool carry(const AskEntry& e, bool yes, std::string& line) = 0;
  // The whole text behind "Show".
  virtual std::string show(const AskEntry& e) = 0;
  // An action that waits no more: may it have gone through, or a part of it (KeptCalls::mayHaveRun)? Asked once, as its card closes.
  virtual bool mayHaveRun(const AskEntry& e) = 0;
  virtual bool save(const std::string& file) = 0;
  // The counter's second place: every number ever given is below this one (0: none was). It outlives the file.
  virtual uint32_t reserved() = 0;
  virtual bool reserve(uint32_t n) = 0;
  virtual uint32_t random() = 0;
  virtual uint64_t now() = 0;
  virtual std::string clock(uint64_t at) = 0;   // "14:03" on his clock; "" while it is not set
};

class TapIo;

class AskDesk {
 public:
  explicit AskDesk(AskHost& host) : host_(host) {}
  // What save() wrote. `there`: a file was found. One that is lost or does not read goes on above every number it may have given.
  void load(const std::string& file, bool there);

  // Reads the stores: new cards, changed ones, ended ones. `chat`: whose message a new card goes to when its thing names none.
  void scan(const std::string& chat = std::string());
  // The next message to send: one he asked for, then the oldest. False: none. told() once it is out; `whole`: every part of it is.
  bool next(AskCard& out);
  void told(uint32_t n, bool whole = true);

  // "/skill approve 2" (wanted: Skill), "/ok 2" (wanted: null): `arg` is a number or the thing's own name. `here`: he typed it
  // in the chat the cards go to, or on the page. Another Admin did not ask for a message in the owner's chat.
  std::string answer(const AskKind* wanted, const std::string& arg, bool yes, bool here = true);
  // `io`, `query`: a tap that runs an action, which may take a while, is answered there right before it runs.
  AskTap tap(const std::string& data, TapIo* io = nullptr, const std::string& query = std::string());

  // The open card of a thing (0: none), for the lists; the owner has seen it then.
  uint32_t listed(AskKind kind, const std::string& id);
  const std::list<AskEntry>& entries() const { return entries_; }

  // Cards in the table, and of them the places that an action always finds (KeptCalls::kSlots).
  static constexpr size_t kMax = 40, kForCalls = 8;

 private:
  AskEntry* byNumber(uint32_t n);
  AskEntry* openOf(AskKind kind, const std::string& id);
  AskEntry* openNamed(AskKind kind, const std::string& name);
  const AskThing* thingOf(AskKind kind, const std::string& id) const;
  const AskThing* thingOf(const AskEntry& e) const { return thingOf(e.kind, e.id); }
  bool unreadable(AskKind k) const { return unread_ >> unsigned(k) & 1; }
  bool makeRoom(AskKind kind);
  bool store();
  void close(AskEntry& e, AskState s);
  bool partOnly(const AskEntry& e) const;
  static bool shown(const AskEntry& e);
  const char* follow(AskEntry& e, bool here);
  std::string wantAll(AskEntry& e, bool here);
  bool closeEnded();
  bool openNew(const std::string& chat);
  AskCard cardOf(const AskEntry& e, const AskThing& t, bool all) const;
  std::string closedLine(const AskEntry& e, bool here = true);
  std::string settle(AskEntry& e, bool yes, bool& done);
  std::string answerOpen(AskEntry& e, bool byName, bool yes, bool here);
  void tapAnswer(AskEntry& e, char answer, AskTap& out);
  void tapShow(AskEntry& e, AskTap& out);

  AskHost& host_;
  std::list<AskEntry> entries_;    // in the order of their numbers
  std::vector<AskThing> things_;   // what the last scan read
  uint32_t unread_ = 0;            // ... and the kinds it could not
  uint32_t next_ = 1;
  uint32_t reserved_ = 0;          // AskHost::reserved
  bool first_ = false;             // no file yet: what waited before this desk was told of by an earlier version
  bool late_ = false;              // what a list showed is not in the file yet
};

// What a tap is answered with on Telegram. `edit` false: the message could not be changed.
class TapIo {
 public:
  virtual ~TapIo() = default;
  virtual bool owner(const std::string& chat) = 0;   // the owner rule: is this private chat his
  virtual void answer(const std::string& queryId, const std::string& toast) = 0;
  virtual bool edit(const std::string& chat, int64_t messageId, const std::string& text) = 0;
  virtual void strip(const std::string& chat, int64_t messageId) = 0;
  virtual bool send(const std::string& chat, const std::string& text) = 0;   // false: not all of it goes out
};
// Taps nobody is owed an answer to: a few are answered, the rest is passed by in silence, so a crowd on a button costs nothing.
struct TapCrowd {
  uint64_t minute = 0;
  int answered = 0;
  bool mayAnswer(uint64_t now) {
    if (now / 60 != minute) minute = now / 60, answered = 0;
    return ++answered <= 3;
  }
};
// One tap, whole: only the owner himself, in his own private chat with the bot, counts. It never becomes a message or a turn.
void serveTap(AskDesk& desk, const nimbus::tg::Tap& t, TapIo& io, TapCrowd& crowd, uint64_t now);

// "/ok 2" and "/no 2": the number, or the reason it is none.
std::string askUsage();
// A text as one quoted line of a card: no line breaks, no control or direction marks, at most `max` bytes.
std::string askLine(const std::string& text, size_t max);

// The character of `text` at `i`, which moves behind it. `whole` is false for bytes that are no UTF-8 (one of them is taken): a
// message that holds such a byte is refused by Telegram.
struct AskChar {
  uint32_t cp;
  size_t from, len;
  bool whole;
};
AskChar nextChar(const std::string& text, size_t& i);
// A character that is not seen, or turns what is: control marks, soft hyphen, zero width and direction marks, tags, fillers.
bool unseenChar(uint32_t cp);
bool blankChar(uint32_t cp);   // one that stands as an empty place: a space, in every width there is

// The files of the desk and of a kept call, and the text a digest is taken of: fields one after the other, each with its length
// ("5:hello"), a number as its digits. No two sets of fields read the same.
std::string askFields(std::initializer_list<std::string_view> parts);
struct AskFields {
  std::string_view left;
  bool ok = true;        // false: it ended early, or holds something else
  std::string text();    // the next field
  uint64_t number() { return strtoull(text().c_str(), nullptr, 10); }
  bool more() const { return ok && !left.empty(); }
};

}  // namespace plain
}  // namespace agent
