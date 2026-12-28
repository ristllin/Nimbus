#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "nimbus/tg_updates.h"

// tg_kinds - what becomes of each kind of thing a person sends (lane E2-IN1). The one table of both sides: the board
// (src/agent/telegram.cpp, nimbus/net/tg_receive.h) and the hosted daemon (nimbusd/src/tg_inbound.h) ask it, and nobody
// decides a kind anywhere else. Whatever the kind: it reaches the assistant, or the assistant is told what came
// (toldItem) and the person reads that it was not read (notReadLine). A kind without a row stops the build, and
// nimbusd/tests/test_tg_kinds.cpp walks every one of them on both sides, from Telegram's JSON to the two readers.
//
// Portable, Arduino-free. The new engine's image and every host build (NIMBUS_TG_EVERY_KIND).
#ifdef NIMBUS_TG_EVERY_KIND
namespace nimbus::tg {

enum class Side : uint8_t { Board, Hosted };

enum class Arrives : uint8_t {
  Words,   // as words: a text, a place, a contact, a poll (Update::text)
  Photo,   // as a picture in the turn
  File,    // stored, and the turn names its path
  Voice,   // written down, as the turn's words
  Told,    // not read: the assistant is told what came, and so is the person
};

struct KindRow {
  Attachment::Kind kind;
  const char* a;       // "a video": in a sentence to the person
  const char* word;    // "video": in the assistant's bracket
  Arrives board, hosted;
};
const KindRow& kindRow(Attachment::Kind k);
// How this one arrives. An image sent as a file is a photo on a hosted instance (the board stores the file and shows it).
Arrives arrives(Side side, const Attachment& a);

// The update starts a turn: it brings words, or something its turn reads. An edit does not, nor what is only told about.
bool startsTurn(Side side, const Update& u);

// Model-facing (E2_EXTRA_SOURCES): what stands in the turn for something that was not read, item k of n (0: not numbered):
// "[video 3/5, sent 09:58] (it came with this message and cannot be read here: ...)". `unheard`: a voice note that could
// have been written down and was not.
std::string toldItem(Attachment::Kind k, int item, int of, const std::string& sentAt = std::string(), bool unheard = false);

// Somebody's words for a line of the device's own (a name, a reply's quotation, a place): one line, and nothing in them ends
// the quotation or the line: [ ] " become ( ) '.
std::string lineWords(std::string words);

// Model-facing: a message that is a place, a contact or a poll, in one line: "[The sender shared a location: 51.5, -0.12]".
// `live`: a location that goes on moving. Bounded; a longer one says that it was cut.
std::string shareLine(Attachment::Kind k, const std::string& words, bool live = false);
struct PollAnswer {
  std::string text;
  long votes = 0;
};
std::string pollWords(const std::string& question, const std::vector<PollAnswer>& answers);
// Model-facing: the addresses under a message's buttons, on one line; and how many links of a message were left out whole.
struct Link {
  std::string words, url;
};
std::string buttonsLine(const std::vector<Link>& buttons);
std::string linksLeftOut(int n);

// Person-facing: the kinds of one message (or album) that were not read, each once, and the next step.
std::string notReadLine(Side side, const std::vector<Attachment::Kind>& kinds);

// "09:58" when `date` is on the day of `now`, else "21 Oct 09:58", in local time; "" for no date.
std::string clockText(int64_t date, int64_t now);

// Model-facing: the line that stands before a reply's words, whole for the assistant's own and the sender's own message:
// [In reply to the assistant's message of 09:58: "..."]. Of another person's message it says only that it is one and what
// it was; its words and its writer's name go after it as data (harness plain/forwarded.h). `now`: the reply's own date.
// `photoRef`: the ref of the photo replied to ("" when it is not known).
std::string replyLine(const Reply& r, int64_t now, const std::string& photoRef);

// The refs of the photos taken in lately, by the message that brought them, so a reply to one names it. Bounded, in RAM:
// after a restart a reply says "a photo" and its time.
class PhotoRefs {
 public:
  static constexpr size_t kKept = 64;
  void note(const std::string& chat, int64_t messageId, const std::string& ref);
  std::string find(const std::string& chat, int64_t messageId) const;

 private:
  struct Entry {
    uint32_t chat = 0;
    char ref[17] = {};
    int64_t messageId = 0;
  };
  Entry e_[kKept];
  size_t next_ = 0;
};

}  // namespace nimbus::tg
#endif
