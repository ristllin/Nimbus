// The one table of everything that waits for the owner (plain/asks.h, lane E2-ASK2).
#include "nimbus/harness/plain/asks.h"

#include <strings.h>

#include <algorithm>
#include <cstring>
#include <iterator>

#include "nimbus/orch/deliver_text.h"   // kTelegramPartBytes
#include "nimbus/orch/file_aids.h"   // Num, Txt
#include "nimbus/util/b64url.h"
#include "nimbus/util/sha256.h"

namespace agent {
namespace plain {

namespace {

constexpr AskKindRow kKindRows[kAskKinds] = {
    {"a skill", "/skill", ""},      {"a routine", "/loop", ""},   {"a note", "/prefs", "note "},
    {"a tool server", "/mcp", ""},  {"a download", "/fetch", ""}, {"an action", "", ""},
};

using nimbus::orch::aids::detail::Num;
using nimbus::orch::aids::detail::Txt;

// Everything a yes puts in force, as 43 characters. The kind and the id stand in it.
std::string digestOf(const AskThing& t) {
  return nimbus::b64::urlEncode(nimbus::crypto::Sha256::digest(askFields({askKindRow(t.kind).noun, t.id, t.body})));
}

constexpr char kFileHead[] = "asks 2";
constexpr uint32_t kReserve = 16;   // numbers the second place is ahead: one write there for so many cards
constexpr size_t kWholeMax = 30000;   // what eight messages hold, however it is cut (orch/deliver_text.h)
constexpr char kTooLong[] = "It's too long for a message, so nothing was done. Read it on the web page and answer it there.";
constexpr char kNotRead[] = "Couldn't read it just now, so nothing was done. Try again in a minute.";

// "/skill approve 5", or "/ok 5" for a kind with no command of its own.
std::string commandFor(const AskEntry& e, bool yes) {
  const AskKindRow& k = askKindRow(e.kind);
  if (!*k.command) return askSay(yes ? "/ok %u" : "/no %u", unsigned(e.n));
  return askSay("%s %s %s%u", k.command, yes ? "approve" : "deny", k.object, unsigned(e.n));
}

}  // namespace

const AskKindRow& askKindRow(AskKind k) { return kKindRows[size_t(k) < kAskKinds ? size_t(k) : 0]; }

std::string askUsage() { return "Send /ok and the number of what waits, or /no to decline it. For example: /ok 2."; }

std::string askFields(std::initializer_list<std::string_view> parts) {
  Txt out;
  for (const std::string_view p : parts) out << uint64_t(p.size()) << ":" << p;
  return std::move(out.s);
}

std::string AskFields::text() {
  size_t n = 0, i = 0;
  while (i < left.size() && i < 6 && left[i] >= '0' && left[i] <= '9') n = n * 10 + size_t(left[i++] - '0');
  ok = ok && i && i < left.size() && left[i] == ':' && n <= left.size() - i - 1;
  if (!ok) return std::string();
  const std::string out(left.substr(i + 1, n));
  left.remove_prefix(i + 1 + n);
  return out;
}

AskChar nextChar(const std::string& text, size_t& i) {
  const auto at = [&](size_t k) { return (uint32_t)(unsigned char)text[k]; };
  const uint32_t c = at(i);
  AskChar out{c, i, 1, c < 0x80};
  const size_t len = c < 0xC2 || c > 0xF4 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
  uint32_t cp = c & (0xFFu >> (len + 1));
  size_t k = 1;
  for (; k < len && i + k < text.size() && (at(i + k) & 0xC0) == 0x80; ++k) cp = cp << 6 | (at(i + k) & 0x3F);
  constexpr uint32_t kLeast[] = {0, 0x80, 0x800, 0x10000};
  if (len > 1 && k == len && cp >= kLeast[len - 1] && cp >> 11 != 0x1B) out = AskChar{cp, i, len, true};   // no half of a pair
  i += out.len;
  return out;
}

namespace {
constexpr size_t kUnseenRows = 15;
constexpr uint32_t kCharRows[][2] = {{0, 0x1F}, {0x7F, 0x9F}, {0xAD, 0xAD}, {0x34F, 0x34F}, {0x61C, 0x61C}, {0x115F, 0x1160},
                                     {0x180E, 0x180E}, {0x200B, 0x200F}, {0x2028, 0x202E}, {0x2060, 0x206F}, {0x2800, 0x2800},
                                     {0x3164, 0x3164}, {0xFEFF, 0xFEFF}, {0xFFA0, 0xFFA0}, {0xE0000, 0xE0FFF},   // not seen; blank:
                                     {0x20, 0x20}, {0xA0, 0xA0}, {0x1680, 0x1680}, {0x2000, 0x200A}, {0x202F, 0x202F},
                                     {0x205F, 0x205F}, {0x3000, 0x3000}};
bool inRows(uint32_t cp, size_t from, size_t to) {
  for (; from < to; ++from)
    if (cp >= kCharRows[from][0] && cp <= kCharRows[from][1]) return true;
  return false;
}
}  // namespace

bool unseenChar(uint32_t cp) { return inRows(cp, 0, kUnseenRows); }
bool blankChar(uint32_t cp) { return inRows(cp, kUnseenRows, std::size(kCharRows)); }

std::string askLine(const std::string& text, size_t max) {
  std::string out;
  bool gap = false;
  for (size_t i = 0; i < text.size();) {
    const AskChar c = nextChar(text, i);
    if (c.whole && (c.cp < 0x21 || c.cp == 0x7F || c.cp == 0x2028 || c.cp == 0x2029 || blankChar(c.cp))) {
      gap = !out.empty();
      continue;
    }
    if (!c.whole || unseenChar(c.cp)) continue;
    if (out.size() + (gap ? 1 : 0) + c.len + 3 > max) return out + "...";
    if (gap) out += ' ';
    gap = false;
    out.append(text, c.from, c.len);
  }
  return out;
}

void AskDesk::load(const std::string& file, bool there) {
  entries_.clear();
  reserved_ = host_.reserved();
  next_ = std::max<uint32_t>(reserved_, 1);
  first_ = !there && !reserved_;
  if (!there) return;
  AskFields f{file};
  const bool ours = f.text() == kFileHead;
  next_ = (uint32_t)f.number();
  while (f.more()) {
    AskEntry& e = entries_.emplace_back();
    uint64_t v[6];
    for (uint64_t& one : v) one = f.number();
    for (std::string* const one : {&e.id, &e.digest, &e.tag, &e.chat}) *one = f.text();
    e.n = (uint32_t)v[0], e.kind = AskKind(v[1]), e.state = AskState(v[2]), e.flags = (uint8_t)v[3], e.at = v[4], e.ended = v[5];
    next_ = std::max(next_, e.n + 1);
    if (!e.n || v[1] >= kAskKinds || v[2] > unsigned(AskState::Gone) || entries_.size() > kMax) entries_.pop_back();
  }
  if (ours && f.ok && next_) return;
  entries_.clear();
  next_ = reserved_ ? reserved_ : 1000 + host_.random() % 8000;   // numbers were given and are lost: none of them may come again
}

bool AskDesk::store() {
  if (next_ > reserved_ && host_.reserve(next_ + kReserve)) reserved_ = next_ + kReserve;
  std::string out = askFields({kFileHead, Num(next_)});
  for (const AskEntry& e : entries_) {
    for (const uint64_t v : {uint64_t(e.n), uint64_t(e.kind), uint64_t(e.state), uint64_t(e.flags), e.at, e.ended}) out += askFields({Num(v)});
    out += askFields({e.id, e.digest, e.tag, e.chat});
  }
  return host_.save(out);
}

AskEntry* AskDesk::byNumber(uint32_t n) {
  for (AskEntry& e : entries_)
    if (e.n == n) return &e;
  return nullptr;
}

AskEntry* AskDesk::openOf(AskKind kind, const std::string& id) {
  for (AskEntry& e : entries_)
    if (e.state == AskState::Open && e.kind == kind && e.id == id) return &e;
  return nullptr;
}

// What waits under a name as he types it: capitals count for nothing, as on the card's file system, unless two differ in them alone.
AskEntry* AskDesk::openNamed(AskKind kind, const std::string& name) {
  AskEntry* found = openOf(kind, name);
  if (found) return found;
  for (AskEntry& e : entries_) {
    if (e.state != AskState::Open || e.kind != kind || strcasecmp(e.id.c_str(), name.c_str())) continue;
    if (found) return nullptr;
    found = &e;
  }
  return found;
}

const AskThing* AskDesk::thingOf(AskKind kind, const std::string& id) const {
  for (const AskThing& t : things_)
    if (t.kind == kind && t.id == id) return &t;
  return nullptr;
}

// Its card shows only the beginning, and he was not given the rest yet.
bool AskDesk::partOnly(const AskEntry& e) const {
  const AskThing* t = thingOf(e);
  return t && t->partly && !(e.flags & AskEntry::kWhole);
}

// This version's own message went out.
bool AskDesk::shown(const AskEntry& e) { return (e.flags & AskEntry::kTold) && (e.flags & AskEntry::kSeen); }

// Where the message of a thing that was not shown yet goes (lane E2-CURF). `here`: to him, who is there and waits for it. What
// another Admin typed is no question of the owner's: in his chat it is a notice as any other.
const char* AskDesk::follow(AskEntry& e, bool here) {
  e.flags = uint8_t((e.flags & ~AskEntry::kTold) | (here ? AskEntry::kAsked : 0));
  (void)store();
  return here ? ", and its message follows." : ". Its message goes to the owner's chat. In quiet hours it waits.";
}

void AskDesk::close(AskEntry& e, AskState s) {
  e.state = s;
  e.ended = host_.now();
}

// An action always finds a place: it waits nowhere else, and it was promised to the assistant.
bool AskDesk::makeRoom(AskKind kind) {
  size_t others = 0;
  for (const AskEntry& e : entries_) others += e.state == AskState::Open && e.kind != AskKind::Call;
  if (kind != AskKind::Call && others >= kMax - kForCalls) return false;
  for (auto it = entries_.begin(); entries_.size() >= kMax;) {
    if (it == entries_.end()) return false;
    it = it->state == AskState::Open ? std::next(it) : entries_.erase(it);
  }
  return true;
}

// The cards whose thing is gone, or is another one now.
bool AskDesk::closeEnded() {
  bool any = false;
  for (AskEntry& e : entries_) {
    if (e.state != AskState::Open || unreadable(e.kind)) continue;
    const AskThing* t = thingOf(e);
    if (t && digestOf(*t) == e.digest) continue;
    close(e, t ? AskState::Changed : AskState::Gone);
    if (!t && e.kind == AskKind::Call && host_.mayHaveRun(e)) e.flags |= AskEntry::kRan;
    any = true;
  }
  return any;
}

// A card for each waiting thing that has none.
bool AskDesk::openNew(const std::string& chat) {
  bool any = false;
  for (const AskThing& t : things_) {
    if (openOf(t.kind, t.id) || !makeRoom(t.kind)) continue;
    bool again = false;
    uint8_t asked = 0;   // the message he was promised did not go out before it changed: this one follows
    for (const AskEntry& was : entries_) {   // the newest card of this thing decides
      if (was.kind != t.kind || was.id != t.id) continue;
      again = was.state == AskState::Changed && (was.flags & (AskEntry::kSeen | AskEntry::kAgain));
      asked = was.state == AskState::Changed ? was.flags & AskEntry::kAsked : 0;
    }
    AskEntry& e = entries_.emplace_back();
    e.n = next_++;
    e.kind = t.kind;
    e.id = t.id;
    e.digest = digestOf(t);
    e.chat = t.chat.empty() ? chat : t.chat;
    e.at = host_.now();
    e.flags = (first_ ? AskEntry::kTold : 0) | (again ? AskEntry::kAgain : 0) | asked;   // no shower of messages after an update
    for (int i = 0; i < 8; ++i) e.tag += "abcdefghijkmnpqrstuvwxyz23456789"[host_.random() & 31];
    any = true;
  }
  return any;
}

void AskDesk::scan(const std::string& chat) {
  things_.clear();
  unread_ = 0;
  host_.waiting(things_, unread_);
  const bool ended = closeEnded();
  const uint32_t from = next_;
  const bool made = openNew(chat);
  first_ = false;
  if (!made && !ended && !late_) return;
  late_ = false;
  if (store() || !made) return;
  while (!entries_.empty() && entries_.back().n >= from) entries_.pop_back();   // the numbers are not on the disk: nobody is shown one of them
  next_ = from;
}

// `all`: the whole of a thing whose card shows only the beginning. Nothing is run before he was given that.
AskCard AskDesk::cardOf(const AskEntry& e, const AskThing& t, bool all) const {
  AskCard c;
  const unsigned n = e.n;
  c.n = c.buttons.n = e.n;
  c.kind = e.kind;
  c.chat = e.chat;
  c.text = all ? host_.show(e) : t.text;
  c.text += '\n';
  for (const AskEntry& was : entries_)   // two that wait of the same tool: the newer one names the earlier
    if (!t.earlier.empty() && was.kind == e.kind && was.id == t.earlier && was.state == AskState::Open)
      askAdd(c.text, "Number %u is the same kind of action and still waits.\n", unsigned(was.n));
  askAdd(c.text, "{Asked at %s. }To answer, tap a button, or send /ok %u or /no %u.", host_.clock(e.at).c_str(), n, n);
  std::strncpy(c.buttons.tag, e.tag.c_str(), sizeof c.buttons.tag - 1);
  c.buttons.set = all ? uint8_t(t.buttons & ~nimbus::net::kTgShow) : partOnly(e) ? uint8_t(nimbus::net::kTgDrop | nimbus::net::kTgShow) : t.buttons;
  return c;
}

bool AskDesk::next(AskCard& out) {
  const AskEntry* e = nullptr;
  const auto due = [](const AskEntry& one) { return one.state == AskState::Open && (one.flags & (AskEntry::kTold | AskEntry::kAll)) != AskEntry::kTold; };
  for (const uint8_t wanted : {uint8_t(AskEntry::kAsked), uint8_t(0)})
    for (const AskEntry& one : entries_)
      if (!e && due(one) && (one.flags & wanted) == wanted && thingOf(one)) e = &one;
  if (!e) return false;
  out = cardOf(*e, *thingOf(*e), e->flags & AskEntry::kAll);
  out.asked = e->flags & AskEntry::kAsked;
  return true;
}

void AskDesk::told(uint32_t n, bool whole) {
  AskEntry* e = byNumber(n);
  if (!e) return;
  const uint8_t all = whole && (e->flags & AskEntry::kAll) ? AskEntry::kWhole : 0;
  e->flags = uint8_t((e->flags & ~(AskEntry::kAsked | AskEntry::kAll)) | AskEntry::kTold | AskEntry::kSeen | all);
  (void)store();
}

uint32_t AskDesk::listed(AskKind kind, const std::string& id) {
  AskEntry* e = openOf(kind, id);
  if (!e) return 0;
  late_ |= !(e->flags & AskEntry::kSeen);   // one write for the whole list, with the next scan
  e->flags |= AskEntry::kSeen;
  return e->n;
}

std::string AskDesk::closedLine(const AskEntry& e, bool here) {
  const unsigned n = e.n;
  if (e.flags & AskEntry::kRan) return askSay("Number %u isn't waiting any more. It may have gone through: check before you repeat it.", n);
  if (e.state == AskState::Gone)
    return askSay(e.kind == AskKind::Call
                      ? "Number %u isn't waiting any more: an action waits for six hours. Nothing was sent. Ask the assistant again if you still want it."
                      : "Number %u isn't waiting any more.", n);
  if (e.state != AskState::Changed)
    return askSay("Number %u was already %s{ at %s}.", n, e.state == AskState::Approved ? "approved" : "declined", host_.clock(e.ended).c_str());
  std::string out = askSay("Number %u changed after you saw it, so nothing was done.", n);
  AskEntry* now = openOf(e.kind, e.id);
  if (now && shown(*now)) askAdd(out, " It's number %u now: %s.", unsigned(now->n), commandFor(*now, true).c_str());
  else if (now) askAdd(out, " It's number %u now%s", unsigned(now->n), follow(*now, here));
  return out;
}

std::string AskDesk::settle(AskEntry& e, bool yes, bool& done) {
  done = false;
  if (unreadable(e.kind)) return kNotRead;   // it cannot be compared with what was shown
  std::string line;
  done = host_.carry(e, yes, line);
  if (!done) return line;
  close(e, yes ? AskState::Approved : AskState::Dropped);
  (void)store();
  return line;
}

// By its name only what the owner was shown is approved: a name says nothing about which version he read.
std::string AskDesk::answerOpen(AskEntry& e, bool byName, bool yes, bool here) {
  const bool again = e.flags & AskEntry::kAgain;
  if (yes && !shown(e))   // whatever he typed, this version's own message goes first
    return askSay(again ? "Nothing was approved: it changed since the first message. It's number %u now%s"
                        : "Nothing was approved: you haven't been shown it yet. It's number %u%s", unsigned(e.n), follow(e, here));
  if (byName && yes && again)
    return askSay("Nothing was approved: it changed since the first message. It's number %u. To approve it, send %s.", unsigned(e.n), commandFor(e, true).c_str());
  if (yes && partOnly(e)) return wantAll(e, here);
  bool done = false;
  return settle(e, yes, done);
}

// Typed: all of it goes out first, and the yes to that counts.
std::string AskDesk::wantAll(AskEntry& e, bool here) {
  if (host_.show(e).size() > kWholeMax) return kTooLong;
  e.flags |= AskEntry::kAll | (here ? AskEntry::kAsked : 0);
  const char* const done = e.kind == AskKind::Call ? "run" : "approved";
  return askSay("Nothing was %s yet: it's too long for one message%s To %s it, read that and send /ok %u again.", done,
                here ? ", so all of it follows." : ". All of it goes to the owner's chat. In quiet hours it waits.",
                e.kind == AskKind::Call ? "run" : "approve", unsigned(e.n));
}

// The whole of what a card shows only the beginning of goes out as a card of its own, and counts as shown once it is out (told()).
// So does any text that takes more than one message: he answers under its last part, not a few screens further up.
void AskDesk::tapShow(AskEntry& e, AskTap& out) {
  const AskThing* t = thingOf(e);
  out.message = host_.show(e);
  if (!t || out.message.empty()) out.toast = kNotRead;
  else if (out.message.size() > kWholeMax) out.toast = kTooLong;
  else if (t->partly || out.message.size() > nimbus::orch::kTelegramPartBytes) e.flags |= AskEntry::kAll | AskEntry::kAsked, out.toast = "All of it follows.";
  if (!out.toast.empty()) out.message.clear();
}

std::string AskDesk::answer(const AskKind* wanted, const std::string& arg, bool yes, bool here) {
  scan();
  const bool byName = arg.empty() || arg.size() > 9 || arg.find_first_not_of("0123456789") != std::string::npos;   // a number is a card's alone
  AskEntry* e = !byName ? byNumber((uint32_t)std::strtoul(arg.c_str(), nullptr, 10)) : wanted ? openNamed(*wanted, arg) : nullptr;
  if (!e) {
    if (!byName) return askSay("Nothing is waiting with number %s.", arg.c_str());
    if (!wanted) return askUsage();
    return unreadable(*wanted) || thingOf(*wanted, arg) ? "Couldn't store a number for it, so nothing was done. Try again in a minute." : std::string();
  }
  if (e->state != AskState::Open) return closedLine(*e, here);
  if (wanted && *wanted != e->kind)
    return askSay("Number %u is %s. To answer it, send %s.", unsigned(e->n), askKindRow(e->kind).noun, commandFor(*e, yes).c_str());
  return answerOpen(*e, byName, yes, here);
}

void AskDesk::tapAnswer(AskEntry& e, char answer, AskTap& out) {
  const AskThing* t = thingOf(e);   // as the last scan read it: no answer changes that
  bool done = false;
  std::string line = settle(e, answer != 'd', done);
  if (!done || !t) {
    out.toast = "Not done.";
    out.message = line;
    return;
  }
  AskEntry* was = answer == 'i' ? openOf(AskKind::Call, t->earlier) : nullptr;   // once this one is through
  if (was) {
    (void)settle(*was, false, done);
    askAdd(line, done ? " Number %u was declined." : " Number %u couldn't be declined and still waits.", unsigned(was->n));
  }
  // What ends the card: "Approved 14:03."
  const char* const word = e.state == AskState::Approved ? "Approved" : "Declined";
  out.toast = askSay("%s.", word);
  const std::string end = askSay("%s{ %s}.{ %s}", word, host_.clock(e.ended).c_str(), e.kind == AskKind::Call ? line.c_str() : "");
  // The buttons of a long one stand under its last part: that stays as it is.
  out.strip = t->partly || (e.flags & AskEntry::kWhole);
  (out.strip ? out.message : out.edit) = out.strip ? askSay("Number %u: %s", unsigned(e.n), end.c_str()) : askSay("%s\n\n%s", t->text.c_str(), end.c_str());
}

AskTap AskDesk::tap(const std::string& data, TapIo* io, const std::string& query) {
  AskTap out;
  nimbus::net::TgTapData d;
  AskEntry* e = nullptr;
  if (nimbus::net::parseTgTapData(data, d)) scan(), e = byNumber(d.n);
  const bool old = !e || e->tag != d.tag;
  if (old || e->state != AskState::Open) {
    out.toast = old ? "This button is from an older message. Nothing was done." : closedLine(*e);
    if (!old && e->kind == AskKind::Call && e->state == AskState::Gone) out.message = out.toast;   // the line on a button is gone in seconds
    out.strip = true;
    return out;
  }
  const bool yes = d.answer != 'd';
  if (d.answer == 's' || (yes && partOnly(*e))) {   // not all of it was shown yet: first that
    tapShow(*e, out);
    return out;
  }
  out.answered = io && yes && e->kind == AskKind::Call;
  if (out.answered) io->answer(query, "Running it now.");
  tapAnswer(*e, d.answer, out);
  return out;
}

void serveTap(AskDesk& desk, const nimbus::tg::Tap& t, TapIo& io, TapCrowd& crowd, uint64_t now) {
  if (!t.byItsPerson() || !io.owner(t.chatId)) {
    if (crowd.mayAnswer(now)) io.answer(t.id, "Only the owner can answer this.");
    return;
  }
  const AskTap a = desk.tap(t.data, &io, t.id);
  const bool out = a.message.empty() || io.send(t.chatId, a.message);
  if (!a.answered) io.answer(t.id, out || !a.toast.empty() ? a.toast : "It couldn't be sent here. Read it on the web page.");
  if (!a.edit.empty() && !io.edit(t.chatId, t.messageId, a.edit)) (void)io.send(t.chatId, a.edit);
  if (a.edit.empty() && a.strip) io.strip(t.chatId, t.messageId);
}

}  // namespace plain
}  // namespace agent
