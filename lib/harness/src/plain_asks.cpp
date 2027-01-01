// The one table of everything that waits for the owner (plain/asks.h, lane E2-ASK2).
#include "nimbus/harness/plain/asks.h"

#include <algorithm>
#include <cctype>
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
constexpr uint32_t kReserve = 16;   // numbers the second place is ahead: one write there for so many cards
constexpr char kNotRead[] = "Couldn't read it just now, so nothing was done. Try again in a minute.";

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
  static constexpr uint32_t kUnseen[][2] = {{0, 0x1F}, {0x7F, 0x9F}, {0xAD, 0xAD}, {0x34F, 0x34F}, {0x61C, 0x61C}, {0x115F, 0x1160},
                                            {0x180E, 0x180E}, {0x200B, 0x200F}, {0x2028, 0x202E}, {0x2060, 0x206F}, {0x2800, 0x2800},
                                            {0x3164, 0x3164}, {0xFEFF, 0xFEFF}, {0xFFA0, 0xFFA0}, {0xE0000, 0xE0FFF}};
  for (const auto& r : kUnseen)
    if (cp >= r[0] && cp <= r[1]) return true;
  return false;
}

bool blankChar(uint32_t cp) {
  return cp == ' ' || cp == 0xA0 || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200A) || cp == 0x202F || cp == 0x205F || cp == 0x3000;
}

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
  next_ = reserved_ ? reserved_ : 1000 + host_.random() % 8000;   // numbers were given and are lost: none of them may come again
}

bool AskDesk::store() {
  if (next_ > reserved_ && host_.reserve(next_ + kReserve)) reserved_ = next_ + kReserve;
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

// What waits under a name as he types it: capitals count for nothing, as on the card's file system, unless two differ in them alone.
AskEntry* AskDesk::openNamed(AskKind kind, const std::string& name) {
  const auto low = [](const std::string& s) {
    std::string out = s;
    for (char& c : out) c = (char)std::tolower((unsigned char)c);
    return out;
  };
  AskEntry* found = openOf(kind, name);
  if (found) return found;
  for (AskEntry& e : entries_) {
    if (e.state != AskState::Open || e.kind != kind || low(e.id) != low(name)) continue;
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

void AskDesk::close(AskEntry& e, AskState s) {
  e.state = s;
  e.ended = host_.now();
}

// An action always finds a place: it waits nowhere else, and it was promised to the assistant.
bool AskDesk::makeRoom(AskKind kind) {
  size_t others = 0;
  for (const AskEntry& e : entries_) others += e.state == AskState::Open && e.kind != AskKind::Call;
  if (kind != AskKind::Call && others >= kMax - kForCalls) return false;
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
    const AskThing* t = thingOf(e);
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
    if (openOf(t.kind, t.id) || !makeRoom(t.kind)) continue;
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
  if (!made && !ended && !late_) return;
  late_ = false;
  if (store() || !made) return;
  // The numbers are not on the disk: nobody is shown one of them.
  entries_.erase(std::remove_if(entries_.begin(), entries_.end(), [from](const AskEntry& e) { return e.n >= from; }), entries_.end());
  next_ = from;
}

// `all`: the whole of a thing whose card shows only the beginning. Nothing is run before he was given that.
AskCard AskDesk::cardOf(const AskEntry& e, const AskThing& t, bool all) const {
  AskCard c;
  c.n = e.n;
  c.chat = e.chat;
  c.text = (all ? host_.show(e) : t.text) + "\n";
  for (const AskEntry& was : entries_)   // two that wait of the same tool: the newer one names the earlier
    if (!t.earlier.empty() && was.kind == e.kind && was.id == t.earlier && was.state == AskState::Open)
      c.text += join({"Number ", Num(was.n), " is the same kind of action and still waits.\n"});
  const Num n(e.n);
  const std::string at = host_.clock(e.at);
  c.text += join({at.empty() ? "" : "Asked at ", at, at.empty() ? "" : ". ", "To answer, tap a button, or send /ok ", n, " or /no ", n, "."});
  c.buttons.n = e.n;
  std::strncpy(c.buttons.tag, e.tag.c_str(), sizeof c.buttons.tag - 1);
  c.buttons.set = t.partly && !e.whole && !all ? uint8_t(nimbus::net::kTgDrop | nimbus::net::kTgShow) : t.buttons;
  return c;
}

bool AskDesk::next(AskCard& out) {
  const AskEntry* e = full_ ? byNumber(full_) : nullptr;
  if (!e || e->state != AskState::Open || !thingOf(*e)) e = nullptr, full_ = 0;
  for (const AskEntry& one : entries_)
    if (!e && one.state == AskState::Open && !one.told && thingOf(one)) e = &one;
  if (e) out = cardOf(*e, *thingOf(*e), full_ != 0);
  return e != nullptr;
}

void AskDesk::told(uint32_t n, bool whole) {
  AskEntry* e = byNumber(n);
  if (!e) return;
  e->told = e->seen = true;
  if (n == full_) e->whole |= whole, full_ = 0;
  (void)store();
}

uint32_t AskDesk::listed(AskKind kind, const std::string& id) {
  AskEntry* e = openOf(kind, id);
  if (!e) return 0;
  late_ |= !e->seen;   // one write for the whole list, with the next scan
  e->seen = true;
  return e->n;
}

std::string AskDesk::closedLine(const AskEntry& e) {
  const Num n(e.n);
  if (e.state == AskState::Changed) {
    const AskEntry* now = openOf(e.kind, e.id);
    const std::string next = now ? join({" It's number ", Num(now->n), " now: ", commandFor(*now, true), "."}) : std::string();
    return join({"Number ", n, " changed after you saw it, so nothing was done.", next});
  }
  if (e.state == AskState::Gone)
    return join({"Number ", n, " isn't waiting any more", e.kind == AskKind::Call ? ": an action waits for six hours. Nothing was sent. Ask the assistant again if you still want it." : "."});
  const std::string at = host_.clock(e.ended);
  return join({"Number ", n, " was already ", e.state == AskState::Approved ? "approved" : "dropped", at.empty() ? "" : " at ", at, "."});
}

std::string AskDesk::settle(uint32_t n, bool yes, bool& done) {
  AskEntry* e = byNumber(n);
  std::string line;
  if (unreadable(e->kind)) return done = false, kNotRead;   // it cannot be compared with what was shown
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
  const AskThing* t = thingOf(e);
  if (yes && t && t->partly && !e.whole) {
    full_ = e.n;
    return join({"Nothing was run yet: it's too long for one message, so all of it follows. To run it, read that and send /ok ", Num(e.n), " again."});
  }
  bool done = false;
  return settle(e.n, yes, done);
}

// The whole of what a card shows only the beginning of goes out as a card of its own, and counts as shown once it is out (told()).
AskTap AskDesk::tapShow(const AskEntry& e) {
  AskTap out;
  const AskThing* t = thingOf(e);
  out.message = host_.show(e);
  if (!t || out.message.empty()) out.toast = kNotRead;
  else if (t->partly) full_ = e.n, out.toast = "All of it follows.";
  if (!out.toast.empty()) out.message.clear();
  return out;
}

std::string AskDesk::answer(const AskKind* wanted, const std::string& arg, bool yes) {
  scan();
  const bool byName = !isNumber(arg);   // a number is a card's alone: a store may give its own again
  const AskEntry* e = !byName ? byNumber((uint32_t)std::strtoul(arg.c_str(), nullptr, 10)) : wanted ? openNamed(*wanted, arg) : nullptr;
  if (!e) {
    if (!byName) return join({"Nothing is waiting with number ", arg, "."});
    if (!wanted) return askUsage();
    return unreadable(*wanted) || thingOf(*wanted, arg) ? "Couldn't store a number for it, so nothing was done. Try again in a minute." : std::string();
  }
  if (e->state != AskState::Open) return closedLine(*e);
  if (wanted && *wanted != e->kind)
    return join({"Number ", Num(e->n), " is ", askKindRow(e->kind).noun, ". To answer it, send ", commandFor(*e, yes), "."});
  return answerOpen(*e, byName, yes);
}

AskTap AskDesk::tapAnswer(const AskEntry& e, char answer) {
  AskTap out;
  const AskThing* t = thingOf(e);
  const std::string text = t ? t->text : std::string(), earlier = t && answer == 'i' ? t->earlier : std::string();
  const bool yes = answer != 'd', action = e.kind == AskKind::Call, partly = t && t->partly;
  const uint32_t n = e.n;
  bool done = false;
  std::string line = settle(n, yes, done);
  if (!done) {
    out.toast = "Not done.";
    out.message = line;
    return out;
  }
  if (const AskEntry* was = earlier.empty() ? nullptr : openOf(AskKind::Call, earlier)) {   // once this one is through
    const Num old(was->n);
    bool gone = false;
    (void)settle(was->n, false, gone);
    line += join({" Number ", old, gone ? " was dropped." : " couldn't be dropped and still waits."});
  }
  const AskEntry* now = byNumber(n);
  out.toast = endedLine(now->state, std::string());
  const std::string end = endedLine(now->state, host_.clock(now->ended)) + (action && !line.empty() ? " " + line : std::string());
  // The buttons of a long one stand under its last part: that stays as it is.
  if (partly) out.strip = true, out.message = join({"Number ", Num(n), ": ", end});
  else out.edit = join({text, "\n\n", end});
  return out;
}

AskTap AskDesk::tap(const std::string& data, TapIo* io, const std::string& query) {
  AskTap out;
  nimbus::net::TgTapData d;
  const bool ours = nimbus::net::parseTgTapData(data, d);
  if (ours) scan();
  const AskEntry* e = ours ? byNumber(d.n) : nullptr;
  const bool old = !e || e->tag != d.tag;
  if (old || e->state != AskState::Open) {
    out.toast = old ? "This button is from an older message. Nothing was done." : closedLine(*e);
    if (!old && e->kind == AskKind::Call && e->state == AskState::Gone) out.message = out.toast;   // the line on a button is gone in seconds
    out.strip = true;
    return out;
  }
  const AskThing* t = thingOf(*e);
  const bool yes = d.answer != 'd', unread = t && t->partly && !e->whole;   // not all of it was shown yet: first that
  if (d.answer == 's' || (yes && unread)) return tapShow(*e);
  const bool runs = io && yes && e->kind == AskKind::Call;
  if (runs) io->answer(query, "Running it now.");
  out = tapAnswer(*e, d.answer);
  out.answered = runs;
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
