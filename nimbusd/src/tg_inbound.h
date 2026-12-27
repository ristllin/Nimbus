#pragma once
#include <ctime>
#include <functional>
#include <string>
#include <vector>

#include "hosted_photos.h"
#include "hosted_voice.h"
#include "nimbus/harness/plain/forwarded.h"   // E2-SML2 W1: a forward's words are data
#include "nimbus/tg_updates.h"
#include "tg_access.h"

// tg_inbound - one getUpdates batch through the device trust model (CUM-459).
//
// The device classifies each update on its poll task (telegram.cpp handleUpdate):
// an allow-listed chat's text becomes a turn; an unlisted chat is queued for the
// owner's one-tap approval and gets NO turn. This is the same routing, kept out of
// main.cpp so it is host-tested with fakes. The only hosted addition is the reply
// to a refused chat: one polite message, at most once per cooldown per chat,
// telling them the owner has to approve them (a hosted bot has no screen where
// the owner would notice the knock).
namespace nimbusd {

struct TgInboundIo {
  // Run one turn for an approved chat (the daemon posts it to the engine thread).
  std::function<void(const std::string& chat, const std::string& text)> turn;
  // Send a Telegram message (the refusal).
  std::function<void(const std::string& chat, const std::string& text)> send;
  // A turn that brings photos: its caption and the photos (an album arrives together).
  std::function<void(const std::string& chat, const std::string& text, const std::vector<PhotoIn>& photos)> photoTurn;
  // Download one Telegram file: a photo, and a voice note, each with its own limit (kImagePartBytes, kVoiceNoteMax).
  // False leaves the reason in `err`.
  using Fetch = std::function<bool(const std::string& fileId, std::string& bytes, std::string& err)>;
  Fetch fetchFile, fetchVoice;
  // Lane E2-HST1: what a voice note is answered with while nobody listens ("" = its turn hears it). Asked for each note,
  // right before its download; from the poll thread.
  std::function<std::string()> voiceLine;
  // A forwarded message goes in as data and marks its turn (plain/forwarded.h, E2-SML2 W1). False only where the
  // earlier engine serves this instance: its turns are as they were.
  bool forwardsAsData = true;
  // Lane E2-HST1: each update is a step of its own (an album: its first to its last), so a kill loses none and repeats
  // none (telegram.h begin, taken). `begin` false: it ended the process twice, and is passed by. `stopping`: the rest of
  // the batch stays with Telegram.
  std::function<bool(int32_t first, int32_t last)> begin;
  std::function<void()> taken;
  std::function<bool()> stopping;
};

// The words one update brings to its turn.
inline std::string tgWords(const nimbus::tg::Update& u, const TgInboundIo& io) {
  return io.forwardsAsData ? agent::plain::wordsOf(u) : u.text;
}

struct TgRouteStats {
  int turns = 0;        // messages handed to the engine
  int refused = 0;      // updates from unlisted or revoked chats
  int refusalsSent = 0; // refusal messages actually sent (rate-limited)
};

// The refusal copy. The chat id is included so the sender can hand it to the owner,
// who can approve them by id from the web app.
inline std::string tgRefusalText(TelegramAccess::Admit why, const std::string& chatId) {
  if (why == TelegramAccess::Admit::Revoked)
    return "Your access to this assistant has been removed, so it has not read your "
           "message. Ask its owner if you think this is a mistake.";
  return "This assistant only answers people its owner has approved, so it has not read "
         "your message. The owner can approve you in the Nimbus web app. Your chat ID is " +
         chatId + ".";
}

// What the hosted bot says to a voice note, video or file: it takes text and photos.
// Never silence: the sender would wait for an answer that never comes.
constexpr const char* kTgNotTaken = "This assistant reads text and photos here. Send it as text, or add it under Files on its page.";

// What the sender of a message reads that is not tried a third time.
constexpr const char* kTgNotReceived = "Couldn't receive that message. Send it again, or send it in another form.";

// The words of a message that came with something this bot cannot read: they run as a
// turn, and the head is told what did not reach it, so it never answers as if it had read
// it. Constant words: a file name is the sender's text and stays out of the framing.
inline const char* tgAttachmentWord(nimbus::tg::Attachment::Kind k) {
  using K = nimbus::tg::Attachment::Kind;
  switch (k) {
    case K::Document: return "file";
    case K::Voice: return "voice note";
    case K::Video:
    case K::VideoNote: return "video";
    case K::Sticker: return "sticker";
    case K::Audio: return "audio clip";
    case K::Animation: return "animation";
    default: return "attachment";
  }
}
inline std::string tgCaptionTurn(const nimbus::tg::Update& u, const TgInboundIo& io) {
  if (u.attachment.kind == nimbus::tg::Attachment::Kind::None) return tgWords(u, io);
  const bool hears = io.fetchVoice && u.attachment.kind == nimbus::tg::Attachment::Kind::Voice;   // it could have been read
  return tgWords(u, io) + "\n\n[The sender also attached a " + tgAttachmentWord(u.attachment.kind) +
         " to this message. It did not reach you: " +
         (hears ? "it could not be written down. " : "this assistant reads only text and photos here. ") +
         "Say so, and do not guess what it holds.]";
}

// A photo the head can take: a Telegram photo, or an image sent as a file.
inline bool isTgPhoto(const nimbus::tg::Attachment& a) {
  using K = nimbus::tg::Attachment::Kind;
  if (a.kind == K::Photo) return true;
  return a.kind == K::Document && a.mime.rfind("image/", 0) == 0;
}

// One approved update's photo or voice note: fetched now (this thread owns the poll transport); a
// fetch that failed still reaches the turn, as its reason.
inline PhotoIn fetchTgFile(const nimbus::tg::Attachment& a, const TgInboundIo::Fetch& fetch) {
  PhotoIn p;
  static constexpr const char* kTooMany = "too many photos are waiting for their turn; send it again in a while";
  if (!photoBudget().hasRoom()) {   // not even downloaded
    p.why = kTooMany;
    return p;
  }
  std::string err, bytes;
  if (!fetch || !fetch(a.fileId, bytes, err)) {
    p.why = err.empty() ? "the download failed" : err;
    p.tooLarge = err == nimbus::orch::kMediaTooLarge;   // Telegram::fetchFile's own reason
    return p;
  }
  p.bytes = photoBudget().hold(std::move(bytes));
  if (!p.bytes) p.why = kTooMany;
  return p;
}

// The last update of the message that begins at `first`: Telegram sends an album's items as neighbouring updates of one
// media group, and they are one message.
inline size_t lastOfMessage(const std::vector<nimbus::tg::Update>& ups, size_t first) {
  const nimbus::tg::Update& head = ups[first];
  if (!isTgPhoto(head.attachment) || head.mediaGroupId.empty()) return first;
  size_t i = first + 1;
  while (i < ups.size() && i - first < nimbus::orch::kTurnImageMax && ups[i].mediaGroupId == head.mediaGroupId &&
         ups[i].chatId == head.chatId && isTgPhoto(ups[i].attachment))
    ++i;
  return i - 1;
}

// The photos of one message (`first` to `last`) and their shared caption.
inline void collectTgPhotos(const std::vector<nimbus::tg::Update>& ups, size_t first, size_t last, const TgInboundIo& io,
                            std::string& caption, std::vector<PhotoIn>& photos) {
  bool captioned = false;
  for (size_t i = first; i <= last; i++) {
    const nimbus::tg::Update& u = ups[i];
    if (!captioned) caption = tgWords(u, io);   // the album's one caption; a forward is marked without one too
    captioned = captioned || !u.text.empty();
    photos.push_back(fetchTgFile(u.attachment, io.fetchFile));
  }
}

// Lane E2-HST1: a voice note on engine 2, brought here (this thread owns the poll transport) and written down by its turn,
// inside the limits. One that did not arrive runs its own words, when it has some, like any attachment that did not.
inline bool serveVoice(const nimbus::tg::Update& u, const TgInboundIo& io) {
  const std::string words = u.text.empty() ? std::string() : tgCaptionTurn(u, io);
  std::string line = io.voiceLine ? io.voiceLine() : std::string();
  PhotoIn p;
  p.tooLarge = u.attachment.fileSize > kVoiceNoteMax;   // by the reported size: not even downloaded
  if (line.empty() && !p.tooLarge) p = fetchTgFile(u.attachment, io.fetchVoice);
  const size_t size = p.bytes ? p.bytes->size() : 0;   // an empty file is one that did not arrive
  if (line.empty() && (p.tooLarge || size > kVoiceNoteMax)) line = kVoiceTooLong;
  if (line.empty() && !size) line = kVoiceNotReceived;
  if (!line.empty()) {
    if (io.send) io.send(u.chatId, line);
    if (words.empty() || !io.turn) return false;
    io.turn(u.chatId, words);
    return true;
  }
  p.note = std::make_shared<const VoiceNote>(VoiceNote{u.text, u.forwarded, u.forwardedFrom});
  io.photoTurn(u.chatId, words, {p});
  return true;
}

// One admitted message: a photo turn (its album collected, up to `last`), a text turn (with a note
// when an unreadable attachment came with the words), or the plain "not taken" line.
inline void serveOne(const std::vector<nimbus::tg::Update>& ups, size_t i, size_t last, const TgInboundIo& io,
                     TgRouteStats& st) {
  const auto& u = ups[i];
  if (isTgPhoto(u.attachment) && io.photoTurn) {
    std::string caption;
    std::vector<PhotoIn> photos;
    collectTgPhotos(ups, i, last, io, caption, photos);
    io.photoTurn(u.chatId, caption, photos);
    st.turns++;
    return;
  }
  const bool voice = u.attachment.kind == nimbus::tg::Attachment::Kind::Voice && !u.edited;
  if (voice && io.forwardsAsData && io.photoTurn) {   // forwardsAsData: engine 2 serves this instance
    st.turns += serveVoice(u, io) ? 1 : 0;
    return;
  }
  const bool attached = u.attachment.kind != nimbus::tg::Attachment::Kind::None && !u.edited;
  if (!u.text.empty() && io.turn) {
    if (attached && io.send) io.send(u.chatId, kTgNotTaken);   // said at once: the turn may wait behind others
    io.turn(u.chatId, tgCaptionTurn(u, io));
    st.turns++;
  } else if (attached && io.send) {
    io.send(u.chatId, kTgNotTaken);
  }
}

// A chat that is not let in: queued for the owner's approval, and told so now and then.
inline void refuseOne(const nimbus::tg::Update& u, TelegramAccess::Admit why, TelegramAccess& access, const TgInboundIo& io,
                      time_t now, TgRouteStats& st) {
  st.refused++;
  if (why == TelegramAccess::Admit::Unlisted) access.notePending(u.chatId, u.from, u.text);
  if (!io.send || !access.takeRefusal(u.chatId, now)) return;
  io.send(u.chatId, tgRefusalText(why, u.chatId));
  st.refusalsSent++;
}

// A message that ended the process twice.
inline void passBy(const nimbus::tg::Update& u, bool admitted, const TgInboundIo& io) {
  std::fprintf(stderr, "[nimbusd] telegram: update %d ended the process twice and is passed by\n", (int)u.updateId);
  if (!admitted || u.edited || !io.send) return;
  io.send(u.chatId, u.attachment.kind == nimbus::tg::Attachment::Kind::Voice ? kVoiceNotReceived : kTgNotReceived);
}

inline TgRouteStats routeTelegramUpdates(const std::vector<nimbus::tg::Update>& ups,
                                         TelegramAccess& access, const TgInboundIo& io,
                                         time_t now) {
  TgRouteStats st;
  for (size_t i = 0, last = 0; i < ups.size() && !(io.stopping && io.stopping()); i = last + 1) {
    const auto& u = ups[i];
    const bool chat = TelegramAccess::isChatId(u.chatId);   // no chat, nothing to gate on
    const TelegramAccess::Admit why = chat ? access.admit(u.chatId) : TelegramAccess::Admit::Unlisted;
    const bool admitted = chat && why == TelegramAccess::Admit::Serve;
    last = admitted && io.photoTurn ? lastOfMessage(ups, i) : i;
    if (io.begin && !io.begin(u.updateId, ups[last].updateId)) passBy(u, admitted, io);
    else if (admitted) serveOne(ups, i, last, io, st);
    else if (chat) refuseOne(u, why, access, io, now, st);
    if (io.taken) io.taken();
  }
  return st;
}

}  // namespace nimbusd
