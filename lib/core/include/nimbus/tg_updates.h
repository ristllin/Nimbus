#pragma once
// Portable Telegram getUpdates parser. Replaces the hand-rolled flat jsonStr +
// 2 KB scan-window that (a) truncated any message past 255 chars, (b) mangled
// JSON escapes (\n became the letter 'n', \uXXXX became "uXXXX"), and (c) could
// not see fields of a large update. This uses ArduinoJson's FILTERED parse, so
// it decodes escapes correctly (incl. surrogate pairs -> UTF-8) and only
// allocates the handful of fields it keeps, regardless of body size.
//
// Portable + host-tested (test_tg_updates) with canned bodies. The device feeds
// the whole getUpdates body (in a PSRAM buffer) and gets back structured updates
// in wire order; the chat-id auth gate and per-message dispatch stay in the
// device layer.
//
// Arduino-free at the interface (std::string / std::vector); the .cpp includes
// ArduinoJson, which is already a lib/core dependency.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// Lane E2-IN1: every kind of message, what it replies to, and the addresses behind its words: the new engine's image and
// everything built for a host. The earlier engine's image parses what it always did.
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
#define NIMBUS_TG_EVERY_KIND 1
#endif

namespace nimbus {
namespace tg {

// At most one media attachment per message (Telegram never mixes them). Metadata
// only - the download is the device's job (and, for documents/photos, the files
// lane). fileId is the getFile handle.
// Largest inbound photo or document the device will download (the download cap and the
// size check before it). Sized so the download, its base64 in PSRAM, and the
// vision-token bill all stay modest.
constexpr uint32_t kPhotoBudget = 512u * 1024;
// The photo rendition a model reads: the one download both the head's image part and
// the vision caption take (the Telegram archive keeps its own largest copy). Telegram
// offers a phone photo at 90, 320, 800 and 1280 px; the 1280 px copy is 140-170 KB, so
// its request body (base64 plus the conversation) is 220-280 KB. Bench unit L, 26 Oct,
// internal heap fragmented to a 7,156-11,252 B largest block (Lumi's state), 17-30 KB
// free: with v4.6.1's pacing the 1280 px bodies went out 10 times of 11 (one cut at
// 98,304 B) and 800 px bodies (86-152 KB) 14 of 14; v4.6.0 paced every 220 KB photo
// request with a 60 s deadline into that deadline (4 of 4 lost). The 800 px copy halves
// the body, the pacing and the vision tokens, and a label stays legible at it (a cheap
// vision call read every value of a printed label at 800 px). So the photo path takes
// the LARGEST legible rendition within kPhotoPickBudget, which is the 800 px one (50-80
// KB), and when none fits, the SMALLEST legible one within kPhotoBudget: never a
// thumbnail a label cannot be read from while a legible copy exists. A photo with no
// legible copy keeps the old rule (the largest within kPhotoBudget). The archive's own
// largest copy is then a second download, made by the archive in its own time.
constexpr uint32_t kPhotoPickBudget = 80u * 1024;
constexpr uint32_t kPhotoMinLongSide = 640;   // 800 px copies qualify, 320 px ones do not
static_assert(kPhotoPickBudget < kPhotoBudget, "the pick budget sits under the download cap");
// Legible: the long side reaches kPhotoMinLongSide (Telegram always reports a photo's
// width and height; a rendition without them is not counted as legible).
inline bool photoLegible(uint32_t width, uint32_t height) {
  return (width > height ? width : height) >= kPhotoMinLongSide;
}

struct Attachment {
  // Append new kinds before Count, never reorder: the Telegram archive maps every
  // kind to a decision (nimbus/tg_archive.h contentForKind), and so does what a person sends
  // in (nimbus/orch/tg_kinds.h kindRow: the assistant gets it, or is told what came). Both
  // tables have one row a kind or the build stops, and their tests walk every value below Count.
  // Location to Poll have no file: they are words (Update::text). Other: whatever the parser
  // does not know.
  enum class Kind : uint8_t {
    None, Document, Photo, Voice, Video, Sticker, Other,
    Audio, VideoNote, Animation,
    Location, Venue, Contact, Poll,
    Count
  };
  Kind        kind = Kind::None;
  std::string fileId;
  // Telegram's file_unique_id: the same for the same file over time and across bots
  // (it cannot be used to download). The duplicate guard keys a re-sent identical
  // file on it, and the files store receives it with the content hash.
  std::string fileUniqueId;
  std::string fileName;   // documents only ("" otherwise)
  std::string mime;       // "" if absent
  uint32_t    fileSize = 0;  // bytes as reported by Telegram (0 = unknown)
  // Pixel size of the chosen photo rendition (0 when absent or not a photo), for
  // the receive log lines.
  uint32_t    width = 0;
  uint32_t    height = 0;
};

constexpr size_t kForwardedNameMax = 60;   // bytes, cut at a character

#ifdef NIMBUS_TG_EVERY_KIND
constexpr size_t kReplyTextMax = 300;   // bytes of the message replied to, cut at a character

// The message an update replies to (Telegram's reply_to_message, external_reply and quote).
struct Reply {
  // Whose words they are: this bot's own, the sender's own, or somebody else's (another member's, another bot's, a
  // forwarded message's, one from another chat).
  enum class Whose : uint8_t { Assistant, Sender, Other };
  Whose            whose = Whose::Other;
  Attachment::Kind kind = Attachment::Kind::None;   // what the message was, besides its words
  std::string      name;           // who wrote it (Other only), one line of at most kForwardedNameMax bytes
  std::string      text;           // the part the sender quoted, else the message's beginning: one line, at most kReplyTextMax
  bool             quoted = false; // `text` is the part the sender picked
  bool             cut = false;    // the words go on after `text`
  int64_t          date = 0;       // when it was sent (0: not said)
  int64_t          messageId = 0;  // in this chat (0: it is from another one)
};
#endif

#ifdef NIMBUS_TG_EVERY_KIND
// A tap on a button under one of this bot's messages (callback_query, lane E2-ASK2). It is no message: its update keeps every
// other field empty, so nothing that reads a chat, a text or a file ever takes one for a person's words.
struct Tap {
  std::string id;          // callback_query.id, what its answer names
  std::string data;        // what the button carries (nimbus/net/tg_buttons.h)
  std::string fromId;      // who tapped
  std::string chatId;      // the chat the message stands in
  bool        inPrivate = false;   // ... a private chat, one person and the bot
  int64_t     messageId = 0;
  // Who tapped is the one person of that chat: in a private chat the two ids are the same number.
  bool byItsPerson() const { return inPrivate && !fromId.empty() && fromId == chatId; }
};
#endif

struct Update {
  int32_t     updateId = 0;
  std::string chatId;     // message.chat.id - the auth gate is on THIS, never from.id
  std::string from;       // first_name, else username
  std::string text;       // text OR caption, fully unescaped UTF-8 ("" if neither); a place, a contact and a poll in
                          // words, and the addresses behind linked words (tg_message.h)
  bool        textIsCaption = false;
  bool        forwarded = false;   // forwarded from someone else (forward_origin, or the
                                   // older forward_from / forward_from_chat / forward_date):
                                   // its words are not the sender's own, so a forwarded
                                   // "/command" never runs as one
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
  std::string forwardedFrom;       // who wrote it first, a person's first name or a chat's title, one line of at most
                                   // kForwardedNameMax bytes ("" when Telegram does not say): shown as data
                                   // (E2-SML2 W1, plain/forwarded.h)
  std::shared_ptr<const Reply> reply;   // what the message replies to; null: nothing
  std::string buttons;             // the addresses under the message's buttons, one line ("" for none): a bot or a channel
                                   // wrote them, never the sender (plain/forwarded.h shows them as data)
#endif
  Attachment  attachment;
  int64_t     messageId = 0;    // message.message_id (0 when absent)
  int64_t     date = 0;         // message.date, Telegram server time (edit_date for an edit)
  std::string mediaGroupId;     // message.media_group_id: the items of one album share it
#ifdef NIMBUS_TG_EVERY_KIND
  std::shared_ptr<const Tap> tap;   // null: no tap
#endif
  // An edited_message update. It carries ids and the edit time only (no text, no
  // attachment), so the dispatch path treats it as handled, never as a new message.
  bool        edited = false;
};

// Parse a getUpdates response body. Returns true when the JSON parsed cleanly.
// okFlag is Telegram's top-level "ok". truncatedTail is set when the body ended
// mid-JSON (incomplete input) - the caller must NOT ack past the last WHOLE
// update it received (re-poll with limit=1 at the same offset). Updates come out
// in wire order. `botId`: this bot's own id (tgBotIdOf its token), which tells its own messages from another bot's in a
// group (0: not known, only a private chat's bot is then taken for it).
bool parseUpdates(const char* body, size_t len, std::vector<Update>& out,
                  bool& okFlag, bool& truncatedTail, int64_t botId = 0);

}  // namespace tg
}  // namespace nimbus
