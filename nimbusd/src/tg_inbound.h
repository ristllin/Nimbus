#pragma once
#include <ctime>
#include <functional>
#include <string>
#include <vector>

#include "hosted_photos.h"
#include "hosted_voice.h"
#include "nimbus/harness/plain/forwarded.h"   // E2-SML2 W1: a forward's words are data
#include "nimbus/orch/tg_kinds.h"             // E2-IN1: what becomes of each kind, the board's table too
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
  Fetch fetchFile, fetchVoice, fetchDoc;   // fetchDoc: any other file, up to plain::kPageFileMax (lane E2-HAB1)
  // Lane E2-HST1: what a voice note is answered with while nobody listens ("" = its turn hears it). Asked for each note,
  // right before its download; from the poll thread.
  std::function<std::string()> voiceLine;
  // Lane E2-IN1: a line this bot answered a message with, kept in that chat's conversation: no turn tells the assistant.
  std::function<void(const std::string& chat, const std::string& line)> keepLine;
  // The photos taken in lately: a reply to one names it.
  std::shared_ptr<nimbus::tg::PhotoRefs> photoRefs = std::make_shared<nimbus::tg::PhotoRefs>();
  // A forwarded message goes in as data and marks its turn (plain/forwarded.h, E2-SML2 W1). False only where the
  // earlier engine serves this instance: its turns are as they were.
  bool forwardsAsData = true;
  // Lane E2-HST1: each update is a step of its own (an album: its first to its last), so a kill loses none and repeats
  // none (telegram.h begin, taken). `begin` false: it ended the process twice, and is passed by. `stopping`: the rest of
  // the batch stays with Telegram.
  std::function<bool(int32_t first, int32_t last)> begin;
  std::function<void()> taken;
  std::function<bool()> stopping;
  // Lane E2-ASK2: a tap on a button under one of this bot's messages. It is never a message, and never queues its chat.
  std::function<void(const nimbus::tg::Tap& t)> tap;
};

inline std::string tgRepliedPhoto(const nimbus::tg::Update& u, const TgInboundIo& io) {
  return u.reply && io.photoRefs ? io.photoRefs->find(u.chatId, u.reply->messageId) : std::string();
}
// The words one update brings to its turn.
inline std::string tgWords(const nimbus::tg::Update& u, const TgInboundIo& io) {
  return io.forwardsAsData ? agent::plain::wordsOf(u, tgRepliedPhoto(u, io)) : u.text;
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

// What the sender of a message reads that is not tried a third time.
constexpr const char* kTgNotReceived = "Couldn't receive that message. Send it again, or send it in another form.";

// One approved update's photo or voice note: fetched now (this thread owns the poll transport); a
// fetch that failed still reaches the turn, as its reason.
inline PhotoIn fetchTgFile(const nimbus::tg::Attachment& a, const TgInboundIo::Fetch& fetch) {
  PhotoIn p;
  static constexpr const char* kTooMany = "too many files are waiting for their turn; send it again in a while";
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

// The last update of the message that begins at `first`: Telegram sends an album's items, of any kinds, as neighbouring
// updates of one media group, and they are one message.
inline size_t lastOfMessage(const std::vector<nimbus::tg::Update>& ups, size_t first) {
  const nimbus::tg::Update& head = ups[first];
  if (head.mediaGroupId.empty()) return first;
  size_t i = first + 1;
  while (i < ups.size() && i - first < nimbus::orch::kTurnImageMax && ups[i].mediaGroupId == head.mediaGroupId &&
         ups[i].chatId == head.chatId)
    ++i;
  return i - 1;
}

// One message that brings more than words, or its whole album: its photos, and between them what this bot does not read,
// each as an item of its own kind.
struct TgAlbum {
  std::string words;            // the message's one caption, as its turn shows it; a forward is marked without one too
  bool said = false;            // somebody wrote words with it
  std::vector<PhotoIn> items;
  std::vector<nimbus::tg::Attachment::Kind> told;   // the items nobody reads
};
// A document: brought here, stored in the inbox of Files when its turn starts, where read_file reads it (lane E2-HAB1). The
// update's number leads its name, so a message that runs again after a restart stores the same file.
inline PhotoIn tgDocument(const nimbus::tg::Update& u, const TgInboundIo& io) {
  PhotoIn p;
  if (u.attachment.fileSize > agent::plain::kPageFileMax) p.tooLarge = true;   // by the reported size: not even downloaded
  else p = fetchTgFile(u.attachment, io.fetchDoc);
  p.told = u.attachment.kind;
  const std::string path = nimbus::net::inboxDocPath(uint64_t(u.updateId), u.attachment.fileName);
  p.project = path.substr(0, path.find('/'));
  p.name = path.substr(p.project.size() + 1);
  p.called = u.attachment.fileName;
  return p;
}
inline PhotoIn tgItem(const nimbus::tg::Update& u, const TgInboundIo& io) {
  PhotoIn p;
  const nimbus::tg::Arrives how = io.photoTurn ? nimbus::tg::arrives(nimbus::tg::Side::Hosted, u.attachment) : nimbus::tg::Arrives::Told;
  if (how == nimbus::tg::Arrives::File) return tgDocument(u, io);
  if (how == nimbus::tg::Arrives::Photo) {
    p = fetchTgFile(u.attachment, io.fetchFile);
    if (p.bytes && io.photoRefs) io.photoRefs->note(u.chatId, u.messageId, nimbus::orch::blobHash(*p.bytes));
  } else {
    p.told = u.attachment.kind;
  }
  return p;
}
inline TgAlbum collectTgAlbum(const std::vector<nimbus::tg::Update>& ups, size_t first, size_t last, const TgInboundIo& io) {
  TgAlbum out;
  for (size_t i = first; i <= last; i++) {
    const nimbus::tg::Update& u = ups[i];
    if (!out.said) out.words = tgWords(u, io);
    out.said = out.said || !u.text.empty();
    out.items.push_back(tgItem(u, io));
    const PhotoIn& it = out.items.back();
    if (it.told != nimbus::tg::Attachment::Kind::None && !it.isFile()) out.told.push_back(it.told);
  }
  return out;
}

// The words of a message none of whose items is read: they run as a turn that names what came with them, so the assistant
// never answers as if it had read it. `unheard`: a voice note that did not arrive; what stands beside one is no command
// (E2-HST1), so words that look like one stand after it.
inline std::string tgToldTurn(const std::string& words, const std::vector<nimbus::tg::Attachment::Kind>& told, bool unheard = false) {
  if (unheard && nimbus::orch::isCommandText(words))
    return nimbus::tg::toldItem(told.at(0), 1, 1, std::string(), unheard) + "\n\n" + words;
  std::string out = words + "\n";
  for (size_t k = 0; k < told.size(); k++)
    out += "\n" + nimbus::tg::toldItem(told[k], (int)k + 1, (int)told.size(), std::string(), unheard);
  return out;
}

// Lane E2-HST1: a voice note on engine 2, brought here (this thread owns the poll transport) and written down by its turn,
// inside the limits. One that did not arrive runs its own words, when it has some, like any attachment that did not.
inline bool serveVoice(const nimbus::tg::Update& u, const TgInboundIo& io) {
  const std::string words = u.text.empty() ? std::string() : tgToldTurn(tgWords(u, io), {u.attachment.kind}, true);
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
  p.note = std::make_shared<const VoiceNote>(VoiceNote{u.text, u.forwarded, u.forwardedFrom, agent::plain::beforeReply(u, tgRepliedPhoto(u, io))});
  io.photoTurn(u.chatId, words, {p});
  return true;
}

// Photos, and whatever is not read: one message or a whole album. Its sender reads at once what was not read (the turn may
// wait behind others). Returns whether a turn starts; one without words and without a photo is kept as that line.
inline bool serveAlbum(const std::string& chat, const TgAlbum& a, const TgInboundIo& io) {
  const std::string line = a.told.empty() ? std::string() : nimbus::tg::notReadLine(nimbus::tg::Side::Hosted, a.told);
  if (!line.empty() && io.send) io.send(chat, line);
  if (a.told.size() < a.items.size()) return io.photoTurn(chat, a.words, a.items), true;
  if (a.said && io.turn) return io.turn(chat, tgToldTurn(a.words, a.told)), true;
  if (io.keepLine) io.keepLine(chat, line);
  return false;
}

// One admitted message (`i` to `last`), by its kind (nimbus/orch/tg_kinds.h): words are a turn; a photo is one with its
// album; a voice note is heard; whatever else came is named to the assistant beside the words, and its sender reads that
// it was not read.
inline void serveOne(const std::vector<nimbus::tg::Update>& ups, size_t i, size_t last, const TgInboundIo& io,
                     TgRouteStats& st) {
  const auto& u = ups[i];
  if (u.edited) return;
  const nimbus::tg::Arrives how = nimbus::tg::arrives(nimbus::tg::Side::Hosted, u.attachment);
  if (how == nimbus::tg::Arrives::Words) {
    if (u.text.empty() || !io.turn) return;   // a chat's service message
    io.turn(u.chatId, tgWords(u, io));
    st.turns++;
    return;
  }
  if (how == nimbus::tg::Arrives::Voice && io.forwardsAsData && io.photoTurn) {   // forwardsAsData: engine 2 serves this instance
    st.turns += serveVoice(u, io) ? 1 : 0;
    return;
  }
  st.turns += serveAlbum(u.chatId, collectTgAlbum(ups, i, last, io), io) ? 1 : 0;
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

// Lane E2-ASK2: a tap on a button, no message and no turn.
inline void serveOneTap(const nimbus::tg::Update& u, const TgInboundIo& io) {
  const bool take = !io.begin || io.begin(u.updateId, u.updateId);
  if (io.taken) io.taken();   // before it is served: a tap never runs twice
  if (take && io.tap) io.tap(*u.tap);
}

inline TgRouteStats routeTelegramUpdates(const std::vector<nimbus::tg::Update>& ups,
                                         TelegramAccess& access, const TgInboundIo& io,
                                         time_t now) {
  TgRouteStats st;
  for (size_t i = 0, last = 0; i < ups.size() && !(io.stopping && io.stopping()); i = last + 1) {
    const auto& u = ups[i];
    if (u.tap) {
      serveOneTap(u, io);
      last = i;
      continue;
    }
    const bool chat = TelegramAccess::isChatId(u.chatId);   // no chat, nothing to gate on
    const TelegramAccess::Admit why = chat ? access.admit(u.chatId) : TelegramAccess::Admit::Unlisted;
    const bool admitted = chat && why == TelegramAccess::Admit::Serve;
    last = admitted ? lastOfMessage(ups, i) : i;
    if (io.begin && !io.begin(u.updateId, ups[last].updateId)) passBy(u, admitted, io);
    else if (admitted) serveOne(ups, i, last, io, st);
    else if (chat) refuseOne(u, why, access, io, now, st);
    if (io.taken) io.taken();
  }
  return st;
}

}  // namespace nimbusd
