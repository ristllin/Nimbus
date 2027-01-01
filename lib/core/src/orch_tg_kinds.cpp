#include "nimbus/orch/tg_kinds.h"

#include "nimbus/orch/file_aids.h"   // join, Num
#include "nimbus/utf8.h"

#ifdef NIMBUS_TG_EVERY_KIND

#include <cstdio>
#include <ctime>

// tg_kinds - see the header (lane E2-IN1).
namespace nimbus::tg {

namespace {

using Kind = Attachment::Kind;
using orch::aids::detail::join;
using orch::aids::detail::Num;

// One row a kind, in enum order.
constexpr KindRow kRows[] = {
    {Kind::None, "a message", "message", Arrives::Words, Arrives::Words},
    {Kind::Document, "a file", "file", Arrives::File, Arrives::File},
    {Kind::Photo, "a photo", "photo", Arrives::Photo, Arrives::Photo},
    {Kind::Voice, "a voice note", "voice note", Arrives::Voice, Arrives::Voice},
    {Kind::Video, "a video", "video", Arrives::Told, Arrives::Told},
    {Kind::Sticker, "a sticker", "sticker", Arrives::Told, Arrives::Told},
    {Kind::Other, "this kind of message", "attachment of an unknown kind", Arrives::Told, Arrives::Told},
    {Kind::Audio, "an audio file", "audio file", Arrives::Told, Arrives::Told},
    {Kind::VideoNote, "a video message", "video message", Arrives::Told, Arrives::Told},
    {Kind::Animation, "an animation", "animation", Arrives::Told, Arrives::Told},
    {Kind::Location, "a location", "location", Arrives::Words, Arrives::Words},
    {Kind::Venue, "a place", "place", Arrives::Words, Arrives::Words},
    {Kind::Contact, "a contact", "contact", Arrives::Words, Arrives::Words},
    {Kind::Poll, "a poll", "poll", Arrives::Words, Arrives::Words},
};
constexpr size_t kKinds = sizeof(kRows) / sizeof(kRows[0]);
static_assert(kKinds == (size_t)Kind::Count);   // every kind a person can send has a row: what becomes of it on both sides
constexpr bool inOrder() {
  for (size_t i = 0; i < kKinds; ++i)
    if ((size_t)kRows[i].kind != i) return false;
  return true;
}
static_assert(inOrder());

uint32_t hashOf(const std::string& s) {
  uint32_t h = 2166136261u;
  for (const char c : s) h = (h ^ (unsigned char)c) * 16777619u;
  return h;
}

}  // namespace

const KindRow& kindRow(Attachment::Kind k) { return kRows[(size_t)k < kKinds ? (size_t)k : (size_t)Kind::Other]; }

Arrives arrives(Side side, const Attachment& a) {
  const KindRow& r = kindRow(a.kind);
  if (side == Side::Board) return r.board;
  return a.kind == Kind::Document && a.mime.rfind("image/", 0) == 0 ? Arrives::Photo : r.hosted;
}

bool startsTurn(Side side, const Update& u) {
  if (u.edited || u.updateId <= 0) return false;
  const Arrives how = arrives(side, u.attachment);
  return !u.text.empty() || (how != Arrives::Words && how != Arrives::Told);
}

std::string toldItem(Attachment::Kind k, int item, int of, const std::string& sentAt, bool unheard) {
  const std::string place = item > 0 && of > 1 ? join({" ", Num(item), "/", Num(of)}) : std::string();
  return join({"[", kindRow(k).word, place, sentAt.empty() ? "" : ", sent ", sentAt, "] (it came with this message and ",
               unheard ? "could not be written down" : "cannot be read here", ": nothing of it reached the assistant)"});
}

std::string lineWords(std::string words) {
  for (char& c : words) {
    if ((unsigned char)c < 0x20 || c == 0x7F) c = ' ';
    if (c == '"') c = '\'';
    if (c == '[') c = '(';
    if (c == ']') c = ')';
  }
  return words;
}

std::string shareLine(Attachment::Kind k, const std::string& words, bool live) {
  constexpr size_t kMax = 4000;   // bytes; the turn's batch has a ceiling (msg_batch.h)
  const std::string line = lineWords(utf8Window(words, 0, 0, kMax));
  return join({"[The sender shared ", live ? "a live location, now at" : kindRow(k).a, ": ", line,
               line.size() < words.size() ? "... (cut here)]" : "]"});
}

std::string pollWords(const std::string& question, const std::vector<PollAnswer>& answers) {
  std::string out = question;
  const char* before = " Answers: ";
  for (const PollAnswer& a : answers) {
    out += join({before, a.text});
    if (a.votes > 0) out += join({" (", Num(a.votes), a.votes == 1 ? " vote)" : " votes)"});
    before = "; ";
  }
  return out;
}

std::string buttonsLine(const std::vector<Link>& buttons) {
  std::string out;
  for (const Link& b : buttons) out += join({out.empty() ? "\"" : ", \"", b.words, "\" ", b.url});
  return out.empty() ? out : join({"[Buttons under this message: ", out, "]"});
}

std::string linksLeftOut(int n) {
  if (n <= 0) return std::string();
  return join({"[", Num(n), n == 1 ? " link" : " links", " of this message left out: too long]"});
}

std::string clockText(int64_t date, int64_t now) {
  if (date <= 0) return std::string();
  const time_t t = (time_t)date, n = (time_t)now;
  struct tm d = {}, today = {};
  localtime_r(&t, &d);
  localtime_r(&n, &today);
  char buf[24];
  strftime(buf, sizeof buf, d.tm_yday == today.tm_yday && d.tm_year == today.tm_year ? "%H:%M" : "%d %b %H:%M", &d);
  return buf;
}

// The words replied to, when they are the assistant's or the sender's own: another person's stand under the line, as data.
static std::string ownWords(const Reply& r) {
  if (r.whose == Reply::Whose::Other || r.text.empty()) return std::string();
  return join({": \"", lineWords(r.text), r.cut ? "...\"" : "\""});
}

std::string replyLine(const Reply& r, int64_t now, const std::string& photoRef) {
  const char* const whose = r.whose == Reply::Whose::Assistant ? "the assistant's message"
                            : r.whose == Reply::Whose::Sender  ? "the sender's own message"
                                                               : "another person's message";
  const std::string at = clockText(r.date, now);
  const bool kind = r.kind != Kind::None, ref = !photoRef.empty();
  return join({"[In reply to ", whose, at.empty() ? "" : " of ", at, kind ? ", " : "", kind ? kindRow(r.kind).a : "",
               ref ? " (ref=" : "", photoRef, ref ? ")" : "", !r.text.empty() && r.quoted ? ", this part of it" : "",
               ownWords(r), "]"});
}

void PhotoRefs::note(const std::string& chat, int64_t messageId, const std::string& ref) {
  if (messageId <= 0 || ref.size() != sizeof(Entry::ref) - 1) return;
  Entry& e = e_[next_++ % kKept];
  e.chat = hashOf(chat);
  e.messageId = messageId;
  std::snprintf(e.ref, sizeof e.ref, "%s", ref.c_str());
}

std::string PhotoRefs::find(const std::string& chat, int64_t messageId) const {
  const uint32_t h = hashOf(chat);
  for (const Entry& e : e_)
    if (messageId > 0 && e.messageId == messageId && e.chat == h) return e.ref;
  return std::string();
}

}  // namespace nimbus::tg
#endif
