// The one table of everything that waits for the owner (plain/asks.h, lane E2-ASK2).
#include "nimbus/harness/plain/asks.h"

#include <algorithm>
#include <cstring>

#include "nimbus/orch/file_aids.h"   // join, Num: a line of parts costs little where it is written
#include "nimbus/util/sha256.h"

namespace agent {
namespace plain {

namespace {

constexpr AskKindRow kKindRows[kAskKinds] = {
    {"a skill", "/skill", ""},      {"a routine", "/loop", ""},   {"a note", "/prefs", "note "},
    {"a tool server", "/mcp", ""},  {"a download", "/fetch", ""}, {"an action", "", ""},
};

using nimbus::orch::aids::detail::join;
using nimbus::orch::aids::detail::Num;

// Everything a yes puts in force, as 32 characters. The kind and the id stand in it.
std::string digestOf(const AskThing& t) {
  const std::string all = askFields({askKindRow(t.kind).noun, t.id, t.body});
  nimbus::crypto::Sha256 s;
  s.update(reinterpret_cast<const uint8_t*>(all.data()), all.size());
  uint8_t d[nimbus::crypto::Sha256::kDigestLen];
  s.final(d);
  std::string out;
  for (int i = 0; i < 16; ++i) {
    out += "0123456789abcdef"[d[i] >> 4];
    out += "0123456789abcdef"[d[i] & 15];
  }
  return out;
}

constexpr char kFileHead[] = "asks 1";

bool isNumber(const std::string& s) {
  return !s.empty() && s.size() <= 9 && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// "/skill approve 5", or "/ok 5" for a kind with no command of its own.
std::string commandFor(const AskEntry& e, bool yes) {
  const AskKindRow& k = askKindRow(e.kind);
  if (!*k.command) return join({yes ? "/ok " : "/no ", Num(e.n)});
  return join({k.command, yes ? " approve " : " deny ", k.object, Num(e.n)});
}

const char* stateWord(AskState s) {
  switch (s) {
    case AskState::Approved: return "Approved";
    case AskState::Dropped: return "Dropped";
    case AskState::Changed: return "Changed";
    default: return "Closed";
  }
}

// A text line that ends the card after an answer: "Approved 14:03."
std::string endedLine(AskState s, const std::string& clock) {
  return join({stateWord(s), clock.empty() ? "" : " ", clock, "."});
}

}  // namespace

const AskKindRow& askKindRow(AskKind k) { return kKindRows[size_t(k) < kAskKinds ? size_t(k) : 0]; }

std::string askUsage() { return "Send /ok and the number of what waits, or /no to drop it. For example: /ok 2."; }

std::string askFields(std::initializer_list<std::string_view> parts) {
  std::string out;
  for (const std::string_view p : parts) out += join({Num(p.size()), ":", p});
  return out;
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

bool unseenChar(uint32_t cp) {
  static constexpr uint32_t kUnseen[][2] = {{0, 0x1F}, {0x7F, 0x9F}, {0xAD, 0xAD}, {0x61C, 0x61C}, {0x180E, 0x180E}, {0x200B, 0x200F},
                                            {0x2028, 0x202E}, {0x2060, 0x206F}, {0x3164, 0x3164}, {0xFEFF, 0xFEFF}, {0xFFA0, 0xFFA0},
                                            {0xE0000, 0xE0FFF}};
  for (const auto& r : kUnseen)
    if (cp >= r[0] && cp <= r[1]) return true;
  return false;
}

std::string askLine(const std::string& text, size_t max) {
  std::string out;
  bool gap = false;
  for (size_t i = 0; i < text.size();) {
    const AskChar c = nextChar(text, i);
    if (c.whole && (c.cp < 0x21 || c.cp == 0x7F || c.cp == 0x2028 || c.cp == 0x2029)) {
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
  next_ = 1;
  first_ = !there;
  if (!there) return;
  AskFields f{file};
  const bool ours = f.text() == kFileHead;
  next_ = (uint32_t)f.number();
  while (f.more()) {
    AskEntry e;
    e.n = (uint32_t)f.number();
    const uint32_t kind = (uint32_t)f.number(), state = (uint32_t)f.number(), flags = (uint32_t)f.number();
    e.id = f.text(), e.digest = f.text(), e.tag = f.text(), e.chat = f.text();
    e.at = f.number(), e.ended = f.number();
    if (!e.n || kind >= kAskKinds || state > unsigned(AskState::Gone) || entries_.size() >= kMax) continue;
    e.kind = AskKind(kind);
    e.state = AskState(state);
    e.told = flags & 1, e.seen = flags & 2, e.again = flags & 4, e.whole = flags & 8;
    if (e.n >= next_) next_ = e.n + 1;
    entries_.push_back(std::move(e));
  }
  if (ours && f.ok && next_) return;
  entries_.clear();
  next_ = 1000 + host_.random() % 8000;   // numbers were given and are lost: none of them may come again
}

bool AskDesk::store() {
  std::string out = askFields({kFileHead, Num(next_)});
  for (const AskEntry& e : entries_)
    out += askFields({Num(e.n), Num(unsigned(e.kind)), Num(unsigned(e.state)),
                      Num((e.told ? 1u : 0u) | (e.seen ? 2u : 0u) | (e.again ? 4u : 0u) | (e.whole ? 8u : 0u)), e.id, e.digest, e.tag, e.chat,
                      Num(e.at), Num(e.ended)});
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

const AskThing* AskDesk::thingOf(AskKind kind, const std::string& id) const {
  for (const AskThing& t : things_)
    if (t.kind == kind && t.id == id) return &t;
  return nullptr;
}

void AskDesk::close(AskEntry& e, AskState s) {
  e.state = s;
  e.ended = host_.now();
}

bool AskDesk::makeRoom() {
  while (entries_.size() >= kMax) {
    const auto old = std::find_if(entries_.begin(), entries_.end(), [](const AskEntry& e) { return e.state != AskState::Open; });
    if (old == entries_.end()) return false;
    entries_.erase(old);
  }
  return true;
}

// The cards whose thing is gone, or is another one now.
bool AskDesk::closeEnded(uint32_t unread) {
  bool any = false;
  for (AskEntry& e : entries_) {
    if (e.state != AskState::Open || (unread & (1u << unsigned(e.kind)))) continue;
    const AskThing* t = thingOf(e.kind, e.id);
    if (t && digestOf(*t) == e.digest) continue;
    close(e, t ? AskState::Changed : AskState::Gone);
    any = true;
  }
  return any;
}

// A card for each waiting thing that has none.
bool AskDesk::openNew(const std::string& chat) {
  bool any = false;
  for (const AskThing& t : things_) {
    if (openOf(t.kind, t.id) || !makeRoom()) continue;
    AskEntry e;
    e.n = next_++;
    e.kind = t.kind;
    e.id = t.id;
    e.digest = digestOf(t);
    e.chat = t.chat.empty() ? chat : t.chat;
    e.at = host_.now();
    e.told = first_;   // no shower of messages after an update: the lists have their numbers
    for (int i = 0; i < 8; ++i) e.tag += "abcdefghijkmnpqrstuvwxyz23456789"[host_.random() & 31];
    for (const AskEntry& was : entries_)   // the newest card of this thing decides
      if (was.kind == t.kind && was.id == t.id) e.again = was.state == AskState::Changed && (was.seen || was.again);
    entries_.push_back(std::move(e));
    any = true;
  }
  return any;
}

void AskDesk::scan(const std::string& chat) {
  things_.clear();
  uint32_t unread = 0;
  host_.waiting(things_, unread);
  unread_ = unread;
  const bool ended = closeEnded(unread);
  const uint32_t from = next_;
  const bool made = openNew(chat);
  first_ = false;
  if (!made && !ended) return;
  if (store() || !made) return;
  // The numbers are not on the disk: nobody is shown one of them.
  entries_.erase(std::remove_if(entries_.begin(), entries_.end(), [from](const AskEntry& e) { return e.n >= from; }), entries_.end());
  next_ = from;
}

// Nothing is run before he was given all of it.
nimbus::net::TgButtons AskDesk::buttonsOf(const AskEntry& e, const AskThing& t) const {
  nimbus::net::TgButtons b{};
  b.n = e.n;
  std::strncpy(b.tag, e.tag.c_str(), sizeof b.tag - 1);
  b.set = t.partly && !e.whole ? uint8_t(nimbus::net::kTgDrop | nimbus::net::kTgShow) : t.buttons;
  return b;
}

AskCard AskDesk::cardOf(const AskEntry& e, const AskThing& t) const {
  AskCard c;
  c.n = e.n;
  c.chat = e.chat;
  c.text = t.text + "\n";
  for (const AskEntry& was : entries_)   // two that wait of the same tool: the newer one names the earlier
    if (!t.earlier.empty() && was.kind == e.kind && was.id == t.earlier && was.state == AskState::Open)
      c.text += join({"Number ", Num(was.n), " is the same kind of action and still waits.\n"});
  const Num n(e.n);
  c.text += join({"To answer, tap a button, or send /ok ", n, " or /no ", n, "."});
  c.buttons = buttonsOf(e, t);
  return c;
}

bool AskDesk::next(AskCard& out) {
  for (const AskEntry& e : entries_) {
    if (e.state != AskState::Open || e.told) continue;
    const AskThing* t = thingOf(e.kind, e.id);
    if (!t || t->silent) continue;
    out = cardOf(e, *t);
    return true;
  }
  return false;
}

void AskDesk::told(uint32_t n) {
  AskEntry* e = byNumber(n);
  if (!e) return;
  e->told = e->seen = true;
  (void)store();
}

uint32_t AskDesk::listed(AskKind kind, const std::string& id) {
  AskEntry* e = openOf(kind, id);
  if (!e) return 0;
  if (!e->seen) {
    e->seen = true;
    (void)store();
  }
  return e->n;
}

std::vector<AskCard> AskDesk::open() {
  std::vector<AskCard> out;
  for (const AskEntry& e : entries_)
    if (const AskThing* t = e.state == AskState::Open ? thingOf(e.kind, e.id) : nullptr) out.push_back(cardOf(e, *t));
  return out;
}

std::string AskDesk::closedLine(const AskEntry& e) {
  const Num n(e.n);
  if (e.state == AskState::Changed) {
    const AskEntry* now = openOf(e.kind, e.id);
    const std::string next = now ? join({" It's number ", Num(now->n), " now: ", commandFor(*now, true), "."}) : std::string();
    return join({"Number ", n, " changed after you saw it, so nothing was done.", next});
  }
  if (e.state == AskState::Gone) return join({"Number ", n, " isn't waiting any more."});
  const std::string at = host_.clock(e.ended);
  return join({"Number ", n, " was already ", e.state == AskState::Approved ? "approved" : "dropped", at.empty() ? "" : " at ", at, "."});
}

std::string AskDesk::settle(uint32_t n, bool yes, bool& done) {
  AskEntry* e = byNumber(n);
  std::string line;
  if (unread_ & (1u << unsigned(e->kind))) {   // it cannot be compared with what was shown
    done = false;
    return "Couldn't read it just now, so nothing was done. Try again in a minute.";
  }
  const AskEntry was = *e;   // the store's own change must not reach into the table
  done = host_.carry(was, yes, line);
  if (!done) return line;
  e = byNumber(n);
  close(*e, yes ? AskState::Approved : AskState::Dropped);
  (void)store();
  return line;
}

// By its name only what the owner was shown is approved: a name says nothing about which version he read.
std::string AskDesk::answerOpen(const AskEntry& e, bool byName, bool yes) {
  if (byName && yes && (!e.seen || e.again))
    return join({"Nothing was approved: ", e.again ? "it changed since the first message." : "you haven't been shown it yet.", " It's number ",
                 Num(e.n), ". To approve it, send ", commandFor(e, true), "."});
  const AskThing* t = thingOf(e.kind, e.id);
  if (yes && t && t->partly && !e.whole) {
    const AskTap all = tapShow(*byNumber(e.n));
    return join({all.message, "\n\nNothing was run yet: that was too long for one message. To run it, send /ok ", Num(e.n), " again."});
  }
  bool done = false;
  return settle(e.n, yes, done);
}

AskTap AskDesk::tapShow(AskEntry& e) {
  AskTap out;
  const AskThing* t = thingOf(e.kind, e.id);
  out.message = host_.show(e);
  if (!t || out.message.empty()) {
    out.message.clear();
    out.toast = "Couldn't read it just now. Try again in a minute.";
    return out;
  }
  if (!t->partly) return out;
  const bool was = e.whole;
  e.whole = true;
  if (!was && !store()) e.whole = false;
  out.buttons = buttonsOf(e, *t);
  return out;
}

std::string AskDesk::answer(const AskKind* wanted, const std::string& arg, bool yes) {
  scan();
  const AskEntry* e = isNumber(arg) ? byNumber((uint32_t)std::strtoul(arg.c_str(), nullptr, 10)) : nullptr;
  const bool byName = e == nullptr;
  if (!e && wanted) e = openOf(*wanted, arg);
  if (!e) {
    if (wanted && ((unread_ & (1u << unsigned(*wanted))) || thingOf(*wanted, arg)))
      return "Couldn't store a number for it, so nothing was done. Try again in a minute.";
    if (isNumber(arg)) return join({"Nothing is waiting with number ", arg, "."});
    return wanted ? std::string() : askUsage();
  }
  if (e->state != AskState::Open) return closedLine(*e);
  if (wanted && *wanted != e->kind)
    return join({"Number ", Num(e->n), " is ", askKindRow(e->kind).noun, ". To answer it, send ", commandFor(*e, yes), "."});
  return answerOpen(*e, byName, yes);
}

AskTap AskDesk::tapAnswer(const AskEntry& e, bool yes) {
  AskTap out;
  const AskThing* t = thingOf(e.kind, e.id);
  const std::string text = t ? t->text : std::string();
  const uint32_t n = e.n;
  const bool action = e.kind == AskKind::Call;
  bool done = false;
  const std::string line = settle(n, yes, done);
  if (!done) {
    out.toast = "Not done.";
    out.message = line;
    return out;
  }
  const AskEntry* now = byNumber(n);
  if (!action || !yes) out.toast = endedLine(now->state, std::string());
  const bool tells = action && !line.empty();
  out.edit = join({text, "\n\n", endedLine(now->state, host_.clock(now->ended)), tells ? " " : "", tells ? line : std::string()});
  return out;
}

bool AskDesk::runs(const std::string& data) {
  nimbus::net::TgTapData d;
  if (!nimbus::net::parseTgTapData(data, d) || (d.answer != 'a' && d.answer != 'i')) return false;
  const AskEntry* e = byNumber(d.n);
  const AskThing* t = e ? thingOf(e->kind, e->id) : nullptr;
  return t && e->kind == AskKind::Call && e->state == AskState::Open && e->tag == d.tag && (!t->partly || e->whole);
}

// "Run this one instead": the earlier card is dropped first. False: it couldn't be.
bool AskDesk::dropEarlier(const AskEntry& e) {
  const AskThing* t = thingOf(e.kind, e.id);
  const AskEntry* was = t && !t->earlier.empty() ? openOf(e.kind, t->earlier) : nullptr;
  bool gone = !was;
  if (was) (void)settle(was->n, false, gone);
  return gone;
}

AskTap AskDesk::tap(const std::string& data) {
  AskTap out;
  nimbus::net::TgTapData d;
  const bool ours = nimbus::net::parseTgTapData(data, d);
  if (ours) scan();
  const AskEntry* e = ours ? byNumber(d.n) : nullptr;
  const bool old = !e || e->tag != d.tag;
  if (old || e->state != AskState::Open) {
    out.toast = old ? "This button is from an older message. Nothing was done." : closedLine(*e);
    out.strip = true;
    return out;
  }
  const AskThing* t = thingOf(e->kind, e->id);
  const bool unread = t && t->partly && !e->whole;   // not all of it was shown yet: first that
  if (d.answer == 's' || (d.answer != 'd' && unread)) return tapShow(*byNumber(d.n));
  if (d.answer == 'i' && !dropEarlier(*e)) {
    out.toast = "The earlier one couldn't be dropped. Nothing was run.";
    return out;
  }
  return tapAnswer(*byNumber(d.n), d.answer != 'd');
}

void serveTap(AskDesk& desk, const nimbus::tg::Tap& t, TapIo& io, TapCrowd& crowd, uint64_t now) {
  if (!t.byItsPerson() || !io.owner(t.chatId)) {
    if (crowd.mayAnswer(now)) io.answer(t.id, "Only the owner can answer this.");
    return;
  }
  const bool first = desk.runs(t.data);
  if (first) io.answer(t.id, "Running it now.");
  const AskTap a = desk.tap(t.data);
  if (!first) io.answer(t.id, a.toast);
  if (!a.message.empty()) io.send(t.chatId, a.message, a.buttons);
  if (!a.edit.empty() && !io.edit(t.chatId, t.messageId, a.edit)) io.send(t.chatId, a.edit, nimbus::net::TgButtons{});
  if (a.edit.empty() && a.strip) io.strip(t.chatId, t.messageId);
}

}  // namespace plain
}  // namespace agent
