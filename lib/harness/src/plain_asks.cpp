// The one table of everything that waits for the owner (plain/asks.h, lane E2-ASK2).
#include "nimbus/harness/plain/asks.h"

#include <ArduinoJson.h>

#include <algorithm>
#include <cstring>

#include "nimbus/util/sha256.h"

namespace agent {
namespace plain {

namespace {

constexpr AskKindRow kKindRows[kAskKinds] = {
    {"a skill", "/skill", ""},      {"a routine", "/loop", ""},   {"a note", "/prefs", "note "},
    {"a tool server", "/mcp", ""},  {"a download", "/fetch", ""}, {"an action", "", ""},
};

std::string num(uint32_t n) { return std::to_string((unsigned long)n); }

// Everything a yes puts in force, as 32 characters. The kind and the id stand in it, each with its length.
std::string digestOf(const AskThing& t) {
  nimbus::crypto::Sha256 s;
  const auto part = [&s](const std::string& x) {
    const std::string head = std::to_string((unsigned long)x.size()) + ":";
    s.update(reinterpret_cast<const uint8_t*>(head.data()), head.size());
    s.update(reinterpret_cast<const uint8_t*>(x.data()), x.size());
  };
  part(askKindRow(t.kind).noun);
  part(t.id);
  part(t.body);
  uint8_t d[nimbus::crypto::Sha256::kDigestLen];
  s.final(d);
  std::string out;
  for (int i = 0; i < 16; ++i) {
    out += "0123456789abcdef"[d[i] >> 4];
    out += "0123456789abcdef"[d[i] & 15];
  }
  return out;
}

bool isNumber(const std::string& s) {
  return !s.empty() && s.size() <= 9 && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// "/skill approve 5", or "/ok 5" for a kind with no command of its own.
std::string commandFor(const AskEntry& e, bool yes) {
  const AskKindRow& k = askKindRow(e.kind);
  if (!*k.command) return std::string(yes ? "/ok " : "/no ") + num(e.n);
  return std::string(k.command) + (yes ? " approve " : " deny ") + k.object + num(e.n);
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
  return std::string(stateWord(s)) + (clock.empty() ? "" : " " + clock) + ".";
}

}  // namespace

const AskKindRow& askKindRow(AskKind k) { return kKindRows[size_t(k) < kAskKinds ? size_t(k) : 0]; }

std::string askUsage() { return "Send /ok and the number of what waits, or /no to drop it. For example: /ok 2."; }

std::string askLine(const std::string& text, size_t max) {
  std::string out;
  bool gap = false;
  for (size_t i = 0; i < text.size();) {
    const unsigned char c = (unsigned char)text[i];
    const size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
    if (i + len > text.size()) break;
    const std::string one = text.substr(i, len);
    i += len;
    const bool sep = one == "\xE2\x80\xA8" || one == "\xE2\x80\xA9";   // U+2028, U+2029
    if (c < 0x21 || c == 0x7F || sep) {
      gap = !out.empty();
      continue;
    }
    // Marks that turn or hide what follows: zero width and direction marks, the isolates, the byte order mark, C1.
    const bool mark = (len == 3 && one[0] == '\xE2' && one[1] == '\x80' && (unsigned char)one[2] >= 0x8B && (unsigned char)one[2] <= 0xAE) &&
                      ((unsigned char)one[2] <= 0x8F || (unsigned char)one[2] >= 0xAA);
    const bool isolate = len == 3 && one[0] == '\xE2' && one[1] == '\x81' && (unsigned char)one[2] >= 0xA0 && (unsigned char)one[2] <= 0xAF;
    if (mark || isolate || one == "\xEF\xBB\xBF" || (len == 2 && one[0] == '\xC2' && (unsigned char)one[1] < 0xA0)) continue;
    if (out.size() + (gap ? 1 : 0) + len + 3 > max) return out + "...";
    if (gap) out += ' ';
    gap = false;
    out += one;
  }
  return out;
}

void AskDesk::load(const std::string& file, bool there) {
  entries_.clear();
  next_ = 1;
  first_ = !there;
  if (!there) return;
  ArduinoJson::JsonDocument d;
  const uint32_t next = !deserializeJson(d, file) ? d["next"] | 0u : 0u;
  if (next == 0) {   // numbers were given and are lost: none of them may come again
    next_ = 1000 + host_.random() % 8000;
    return;
  }
  next_ = next;
  for (ArduinoJson::JsonObjectConst o : d["asks"].as<ArduinoJson::JsonArrayConst>()) {
    AskEntry e;
    e.n = o["n"] | 0u;
    const unsigned kind = o["k"] | 99u, state = o["s"] | 99u, flags = o["f"] | 0u;
    if (!e.n || kind >= kAskKinds || state > unsigned(AskState::Gone) || entries_.size() >= kMax) continue;
    e.kind = AskKind(kind);
    e.state = AskState(state);
    e.told = flags & 1, e.seen = flags & 2, e.again = flags & 4, e.whole = flags & 8;
    e.id = o["i"] | "", e.digest = o["d"] | "", e.tag = o["t"] | "", e.chat = o["c"] | "";
    e.at = o["a"] | 0ull, e.ended = o["e"] | 0ull;
    if (e.n >= next_) next_ = e.n + 1;
    entries_.push_back(std::move(e));
  }
}

bool AskDesk::store() {
  ArduinoJson::JsonDocument d;
  d["next"] = next_;
  ArduinoJson::JsonArray all = d["asks"].to<ArduinoJson::JsonArray>();
  for (const AskEntry& e : entries_) {
    ArduinoJson::JsonObject o = all.add<ArduinoJson::JsonObject>();
    o["n"] = e.n, o["k"] = unsigned(e.kind), o["s"] = unsigned(e.state);
    o["f"] = (e.told ? 1u : 0u) | (e.seen ? 2u : 0u) | (e.again ? 4u : 0u) | (e.whole ? 8u : 0u);
    o["i"] = e.id, o["d"] = e.digest, o["t"] = e.tag, o["c"] = e.chat;
    o["a"] = e.at;
    if (e.ended) o["e"] = e.ended;
  }
  if (d.overflowed()) return false;
  std::string out;
  serializeJson(d, out);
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
      c.text += "Number " + num(was.n) + " is the same kind of action and still waits.\n";
  c.text += "To answer, tap a button, or send /ok " + num(e.n) + " or /no " + num(e.n) + ".";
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
  const std::string head = "Number " + num(e.n) + " ";
  if (e.state == AskState::Changed) {
    const AskEntry* now = openOf(e.kind, e.id);
    return head + "changed after you saw it, so nothing was done." +
           (now ? " It's number " + num(now->n) + " now: " + commandFor(*now, true) + "." : "");
  }
  if (e.state == AskState::Gone) return head + "isn't waiting any more.";
  const std::string at = host_.clock(e.ended);
  return head + "was already " + (e.state == AskState::Approved ? "approved" : "dropped") + (at.empty() ? "" : " at " + at) + ".";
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
    return std::string("Nothing was approved: ") + (e.again ? "it changed since the first message." : "you haven't been shown it yet.") +
           " It's number " + num(e.n) + ". To approve it, send " + commandFor(e, true) + ".";
  const AskThing* t = thingOf(e.kind, e.id);
  if (yes && t && t->partly && !e.whole) {
    const AskTap all = tapShow(*byNumber(e.n));
    return all.message + "\n\nNothing was run yet: that was too long for one message. To run it, send /ok " + num(e.n) + " again.";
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
    if (isNumber(arg)) return "Nothing is waiting with number " + arg + ".";
    return wanted ? std::string() : askUsage();
  }
  if (e->state != AskState::Open) return closedLine(*e);
  if (wanted && *wanted != e->kind)
    return "Number " + num(e->n) + " is " + askKindRow(e->kind).noun + ". To answer it, send " + commandFor(*e, yes) + ".";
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
  out.toast = action && yes ? std::string() : std::string(stateWord(now->state)) + ".";
  out.edit = text + "\n\n" + endedLine(now->state, host_.clock(now->ended)) + (action && !line.empty() ? " " + line : "");
  return out;
}

bool AskDesk::runs(const std::string& data) {
  nimbus::net::TgTapData d;
  if (!nimbus::net::parseTgTapData(data, d) || (d.answer != 'a' && d.answer != 'i')) return false;
  const AskEntry* e = byNumber(d.n);
  const AskThing* t = e ? thingOf(e->kind, e->id) : nullptr;
  return t && e->kind == AskKind::Call && e->state == AskState::Open && e->tag == d.tag && (!t->partly || e->whole);
}

AskTap AskDesk::tap(const std::string& data) {
  AskTap out;
  nimbus::net::TgTapData d;
  const bool ours = nimbus::net::parseTgTapData(data, d);
  if (ours) scan();
  const AskEntry* e = ours ? byNumber(d.n) : nullptr;
  if (!e || e->tag != d.tag) {
    out.toast = "This button is from an older message. Nothing was done.";
    out.strip = true;
    return out;
  }
  if (e->state != AskState::Open) {
    out.toast = closedLine(*e);
    out.strip = true;
    return out;
  }
  if (d.answer == 's') return tapShow(*byNumber(d.n));
  if (d.answer != 'd')
    if (const AskThing* t = thingOf(e->kind, e->id); t && t->partly && !e->whole) return tapShow(*byNumber(d.n));
  if (d.answer == 'i') {
    const AskThing* t = thingOf(e->kind, e->id);
    const AskEntry* was = t && !t->earlier.empty() ? openOf(e->kind, t->earlier) : nullptr;
    bool gone = !was;
    const uint32_t n = e->n;
    if (was) (void)settle(was->n, false, gone);
    if (!gone) {
      out.toast = "The earlier one couldn't be dropped. Nothing was run.";
      return out;
    }
    e = byNumber(n);
  }
  return tapAnswer(*e, d.answer != 'd');
}

void serveTap(AskDesk& desk, const nimbus::tg::Tap& t, const TapIo& io, TapCrowd& crowd, uint64_t now) {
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
