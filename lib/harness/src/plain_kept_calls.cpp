// The calls that wait for the owner's tap (plain/kept_calls.h, lane E2-ASK2).
#include "nimbus/harness/plain/kept_calls.h"

#include <ArduinoJson.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

#include "nimbus/harness/plain/rails.h"    // afterOutside
#include "nimbus/harness/plain/texts.h"
#include "nimbus/orch/file_aids.h"     // join, Num
#include "nimbus/orch/file_tools.h"    // storedSum
#include "nimbus/orch/mcp_client.h"   // serverOf
#include "nimbus/orch/tx/arena.h"
#include "nimbus/orch/tx/log.h"

namespace agent {
namespace plain {

namespace {

namespace orch = nimbus::orch;
constexpr size_t kCardMax = 3000;    // of a card's own words: one message with what stands around them
constexpr size_t kValueHead = 300;   // of each value while the card shows only the beginning
constexpr size_t kMaxEntry = 500;    // of an app's entry behind an id
constexpr int kMaxDepth = 64;

using orch::aids::detail::join;
using orch::aids::detail::Num;

std::string cut(const std::string& s, size_t max) {
  if (s.size() <= max) return s;
  size_t n = max;
  while (n && ((unsigned char)s[n] & 0xC0) == 0x80) --n;
  return s.substr(0, n) + "...";
}

std::string low(std::string s) {
  for (char& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}

std::string textOf(ArduinoJson::JsonVariantConst v) {
  std::string out;
  if (v.is<const char*>()) out = v.as<std::string>();
  else serializeJson(v, out);
  return out;
}

bool readArgs(ArduinoJson::JsonDocument& d, const std::string& json) {
  return !deserializeJson(d, json, ArduinoJson::DeserializationOption::NestingLimit(kMaxDepth)) && d.is<ArduinoJson::JsonObjectConst>();
}

// "id", "message_id", "messageId": a field that names a thing ("paid" is none).
bool namesThing(const std::string& key) {
  const size_t n = key.size();
  return n > 1 && low(key.substr(n - 2)) == "id" && (n == 2 || key[n - 2] == 'I' || key[n - 3] == '_' || key[n - 3] == '-');
}

// What brought the outside text in, in his words.
std::string sourceWords(const std::string& by) {
  if (by == "web_search") return "a web search";
  if (by == "read_file" || by == "search" || by == "view") return "a file or a message from someone else";
  const size_t two = by.find("__");   // an app's tool that ran at the AI provider
  if (two != std::string::npos && two) return keptValue(join({by.substr(0, two), ": ", by.substr(two + 2)}));
  return orch::mcp::serverOf(by).empty() ? keptValue(by) : keptTitle(by);
}

constexpr char kFileHead[] = "call 1";

std::string blobOf(const KeptCall& k) {
  std::string out = askFields({kFileHead, Num(unsigned(k.state)), k.id, k.tool, k.chat, k.by, k.sum, Num(k.ran), Num(k.at), Num(k.ended)});
  if (k.state != KeptState::Waiting && k.state != KeptState::Running) return out;   // one that ended keeps no words
  for (const KeptOne& c : k.calls) out += askFields({c.args, c.about, c.sum});
  return out;
}

bool fromBlob(const std::string& blob, KeptCall& k) {
  AskFields f{blob};
  const bool ours = f.text() == kFileHead;
  const unsigned s = (unsigned)f.number();
  k.id = f.text(), k.tool = f.text(), k.chat = f.text(), k.by = f.text(), k.sum = f.text();
  k.ran = (size_t)f.number(), k.at = f.number(), k.ended = f.number();
  while (f.more()) {
    KeptOne c;
    c.args = f.text(), c.about = f.text(), c.sum = f.text();
    k.calls.push_back(std::move(c));
  }
  if (!ours || !f.ok || s == 0 || s > unsigned(KeptState::Dropped) || k.id.empty() || k.tool.empty()) return false;
  k.state = KeptState(s);
  return k.state != KeptState::Waiting || k.ran < k.calls.size();
}

size_t bytesOf(const KeptCall& k) {
  size_t n = 0;
  for (const KeptOne& c : k.calls) n += c.args.size() + c.about.size() + c.sum.size();
  return n;
}

}  // namespace

std::string keptTitle(const std::string& tool) {
  const std::string server = orch::mcp::serverOf(tool);
  if (!server.empty()) return keptValue(join({server, ": ", tool.substr(server.size() + 5)}));
  if (tool == "send") return "Send to another chat";
  if (tool == "share_file") return "Share a file by link (whoever has the link can open it)";
  if (tool == "agent_start") return "Start a helper with this task";
  if (tool == "schedule") return "Set up, change or end a routine or a reminder";
  return keptValue(tool);
}

std::string keptOutcome(const KeptCall& k, uint32_t n, const std::string& clock, const std::string& answer, const std::string& file) {
  namespace words = texts::device_notes;
  const int what = k.state == KeptState::Done ? 0 : k.state == KeptState::Failed ? 1 : k.state == KeptState::Unknown ? 2 : 3;
  std::string out = join({words::kKeptNumber, Num(n), ", ", askLine(k.tool, 120)});
  if (k.calls.size() > 1) out += join({" (", Num(k.ran), "/", Num(k.calls.size()), ")"});
  out += join({": ", words::kKept[what], clock.empty() ? "" : ", ", clock});
  if (answer.empty()) return out;
  const bool own = orch::mcp::serverOf(k.tool).empty();   // the device's own words
  return join({out, own ? words::kKeptResult : file.empty() ? words::kKeptNoAnswer : words::kKeptAnswer, own ? askLine(answer, 400) : file});
}

std::string keptValue(const std::string& text) {
  std::string out;
  size_t blanks = 0;
  char sign[16];
  for (size_t i = 0; i < text.size();) {
    const AskChar c = nextChar(text, i);
    // Three blanks and more are counted: a row of them could push words to where a line of the card's own would stand.
    const bool blank = c.whole && (c.cp == '\t' || blankChar(c.cp));
    if (blank) out += ++blanks < 3 ? " " : "";
    if (blank && i < text.size()) continue;
    if (blanks > 2) {
      out.resize(out.size() - 2);
      std::snprintf(sign, sizeof sign, "[%u blanks]", (unsigned)blanks);
      out += sign;
    }
    blanks = 0;
    if (blank) break;
    if (!c.whole) out += '?';
    else if (c.cp == '\n' || c.cp == 0x2028 || c.cp == 0x2029) out += "\xE2\x8F\x8E ";   // a sign for the line break
    else if (!unseenChar(c.cp)) out.append(text, c.from, c.len);
    else if (c.cp != '\r') {
      std::snprintf(sign, sizeof sign, "[U+%04lX]", (unsigned long)c.cp);
      out += sign;
    }
  }
  return out;
}

std::string keptPerson(const std::string& label, const std::string& chat) {
  return join({label.empty() ? "a chat without a name" : keptValue(cut(label, 80)), " (", keptValue(cut(chat, 40)), ")"});
}

KeptFact keptFiles(const std::string& argsJson, orch::FileToolsIo& io, std::string (*when)(uint64_t)) {
  KeptFact out;
  ArduinoJson::JsonDocument d;
  (void)readArgs(d, argsJson);
  const auto add = [&](const char* path) {
    if (!path || !*path) return;
    orch::StoredSum f;
    const bool there = orch::storedSum(io, path, f);
    const std::string at = there ? when(f.at) : std::string();
    out.shown += join({keptValue(path), there ? ": " : ": there is no such file", there ? std::string_view(Num(f.bytes)) : "", there ? " bytes" : "", at.empty() ? "" : ", from ", at, "\n"});
    // One that cannot be read now is never the same one later: nothing runs for a file nobody could compare.
    out.sum += join({Num(f.bytes), ":", Num(f.hash), ":", Num(there && !f.read ? io.now() : 0), ";"});
  };
  add(d["path"]);
  for (const ArduinoJson::JsonVariantConst f : d["files"].as<ArduinoJson::JsonArrayConst>()) add(f);
  return out;
}

// ---- the things behind an app's ids -----------------------------------------------------------------
KeptIds::KeptIds(const std::string& argsJson) {
  ArduinoJson::JsonDocument d;
  if (!readArgs(d, argsJson)) return;
  for (ArduinoJson::JsonPairConst kv : d.as<ArduinoJson::JsonObjectConst>()) {
    const ArduinoJson::JsonVariantConst v = kv.value();
    std::string key = kv.key().c_str();
    if (v.is<bool>() || v.isNull()) continue;
    const bool list = v.is<ArduinoJson::JsonArrayConst>();
    if (list && !key.empty() && key.back() == 's') key.pop_back();   // "ids", "message_ids"
    bool only = namesThing(key);
    if (!list) only = only && add(key, textOf(v));
    for (ArduinoJson::JsonVariantConst one : v.as<ArduinoJson::JsonArrayConst>()) only = only && add(key, textOf(one));
    if (only) continue;
    ids_.clear();
    return;
  }
}

bool KeptIds::add(const std::string& key, const std::string& id) {
  if (id.empty() || id.find_first_of(" \n{[") != std::string::npos) return false;   // words, or a thing of its own
  ids_.emplace_back();
  ids_.back().key = low(key), ids_.back().id = id;
  return true;
}

void KeptIds::read(const std::string& text) {
  struct Open {   // an object or a list that did not end yet
    size_t from;
    bool object;
    std::string key;           // the field whose value comes next
    std::string own;           // the value of its plain id field
    std::string named, value;  // ... or of the one field that names a thing
    int names = 0;
  };
  std::vector<Open> open;
  std::vector<std::pair<One*, std::string>> found;   // nothing counts before the text proved to be JSON to its end
  const auto take = [&open](const std::string& v) {
    Open& o = open.back();
    const std::string key = low(o.key);
    if (key == "id" || key == "_id" || key == "uid") o.own = o.own.empty() ? v : o.own;
    else if (namesThing(o.key)) ++o.names, o.named = key, o.value = v;
    o.key.clear();
  };
  for (size_t i = 0, end; i < text.size(); i = end) {
    const char c = text[i];
    end = i + 1;
    if (std::isspace((unsigned char)c)) continue;
    if (c == '{' || c == '[') {
      if (open.size() == (size_t)kMaxDepth) return;
      open.push_back({i, c == '{'});
      continue;
    }
    if (open.empty()) return;   // a line of text: whoever wrote it, it is no entry
    if (c == ',' || c == ':') continue;
    if (c == '}' || c == ']') {
      const Open o = std::move(open.back());
      open.pop_back();
      if (o.object != (c == '}')) return;
      for (One& one : ids_)
        if (o.own.empty() ? o.names == 1 && o.named == one.key && o.value == one.id : o.own == one.id) found.emplace_back(&one, text.substr(o.from, end - o.from));
      continue;
    }
    if (c != '"') {
      while (end < text.size() && !std::strchr(" \t\r\n,]}", text[end])) ++end;
      take(text.substr(i, end - i));
      continue;
    }
    while (end < text.size() && text[end] != '"') end += text[end] == '\\' ? 2 : 1;
    if (end >= text.size()) break;   // the answer was cut here: what ended before stands
    const std::string word = text.substr(i + 1, end++ - i - 1);
    const size_t next = text.find_first_not_of(" \t\r\n", end);
    if (next != std::string::npos && text[next] == ':') open.back().key = word;
    else take(word);
  }
  for (const auto& f : found) {
    ArduinoJson::JsonDocument d;
    std::string line;
    if (readArgs(d, f.second)) serializeJson(d, line);
    if (line.empty()) continue;
    f.first->more |= !f.first->said.empty() && f.first->said != line;
    f.first->said = line;
  }
}

namespace {
// The item at `i` is a result of this turn.
bool resultOf(const TurnCtx& turn, size_t i, orch::tx::Item& it) {
  orch::tx::ArenaEntry e;
  return turn.shown->header(i, e).ok() && e.turn == turn.turn && e.kind == orch::tx::ItemKind::Result && turn.shown->get(i, it).ok();
}
// Its words. Those from outside are not in the conversation itself but in its file (TxLog::appendBulk).
std::string textOf(const TurnCtx& turn, const orch::tx::Item& it) {
  std::string whole;
  if (!it.x.empty() || it.handle.empty() || !turn.kept) return it.x;
  return turn.kept->readBulk(it.handle, 0, orch::tx::kBulkMaxBytes, whole).ok() ? whole : std::string();
}
}  // namespace

void readAnswers(const TurnCtx& turn, const std::string& server, KeptIds& ids) {
  orch::tx::Item it;
  for (size_t i = 0; turn.shown && i < turn.shown->count(); ++i) {
    if (!resultOf(turn, i, it)) continue;
    const bool here = orch::mcp::serverOf(it.n) == server, there = !it.cp.empty() && it.n.compare(0, server.size() + 2, server + "__") == 0;
    if (!here && !there) continue;
    const std::string text = textOf(turn, it);
    const size_t from = here ? 0 : text.find('\n');
    if (from != std::string::npos) ids.read(here ? text : text.substr(from, text.rfind('\n') - from));
  }
}

std::string KeptIds::lines() const {
  std::string out, none;
  const bool one = ids_.size() == 1;
  for (const One& o : ids_) {
    const std::string id = keptValue(o.id);
    if (!o.said.empty() && !o.more) out += join({"The app says", one ? "" : " of ", one ? std::string() : id, ": ", keptValue(cut(o.said, kMaxEntry)), "\n"});
    else none += join({none.empty() ? "" : ", ", id});
  }
  if (none.empty()) return out;
  if (one) return "The app gets only this number. What it stands for can't be shown.\n";
  return join({out, out.empty() ? "The app gets only these numbers. " : "", "What these stand for can't be shown: ", none, ".\n"});
}

// ---- the words of a card ------------------------------------------------------------------------------
// One field of a tool of the device's own, in his words. "": as it stands.
std::string KeptCalls::ownLine(const KeptCall& k, const std::string& key, const std::string& value) const {
  if (key == "chat") {
    const std::string to = host_.who(value);
    return join({"To: ", to.empty() ? "you" : to});
  }
  if (key == "kind") return join({"As: ", value == "voice" ? "a spoken message" : "a ", value == "voice" ? "" : keptValue(value)});
  const char* name = key == "op" ? "Do" : key == "path" ? "File" : key == "text" ? "Text" : key == "task" ? "Task" : nullptr;
  return name ? join({name, ": "}) : std::string();
}

// One call's arguments, a line each. `max`: of one value (0: whole).
std::string KeptCalls::argLines(const KeptCall& k, const std::string& json, size_t max) const {
  ArduinoJson::JsonDocument d;
  if (!readArgs(d, json)) return keptValue(json) + "\n";
  const bool own = orch::mcp::serverOf(k.tool).empty();
  std::string out;
  if (k.tool == "send" && d["chat"].isNull()) out = ownLine(k, "chat", k.chat) + "\n";
  for (ArduinoJson::JsonPairConst kv : d.as<ArduinoJson::JsonObjectConst>()) {
    const std::string key = kv.key().c_str(), v = textOf(kv.value());
    std::string line = own ? ownLine(k, key, v) : std::string();
    if (line.empty()) line = keptValue(key) + ": ";
    if (line.back() == ' ') {
      const std::string shown = keptValue(v);
      line += max ? cut(shown, max) : shown;
    }
    out += line + "\n";
  }
  return out.empty() ? "(nothing else)\n" : out;
}

std::string KeptCalls::words(const KeptCall& k, size_t max) const {
  const bool named = !k.by.empty() && k.by != "?";
  const std::string who = host_.who(k.chat);   // written in another person's chat
  std::string out = join({who.empty() ? "The" : "In the chat with ", who, who.empty() ? "" : ", the", " assistant wants to do this. ",
                          k.by.empty() ? "For an hour after a question like this, every change asks"   // no outside text before this one
                                       : "It read something from outside first",
                          named ? ": " : "", named ? sourceWords(k.by) : std::string(), ".\n\n", keptTitle(k.tool), "\n"});
  const size_t left = k.calls.size() - k.ran;
  for (size_t i = 0; i < left; ++i) {
    const KeptOne& c = k.calls[k.ran + i];
    if (left > 1) out += join({Num(i + 1), " of ", Num(left), "\n"});
    out += argLines(k, c.args, max) + (max ? cut(c.about, max) : c.about);
    if (out.back() != '\n') out += '\n';
  }
  out.pop_back();
  return out;
}

std::vector<std::string> KeptCalls::load() {
  std::vector<std::string> cutOff;
  for (size_t i = 0; i < kSlots; ++i) {
    std::string blob;
    all_[i] = KeptCall();
    if (!host_.read(i, blob)) continue;
    KeptCall k;
    if (!fromBlob(blob, k)) continue;
    if (k.state == KeptState::Running) {
      cutOff.push_back(keptTitle(k.tool));
      k.state = KeptState::Unknown;
      k.ended = host_.now();
    }
    all_[i] = std::move(k);
    if (all_[i].state == KeptState::Unknown) (void)store(all_[i]);
  }
  return cutOff;
}

bool KeptCalls::store(const KeptCall& k) {
  const std::string blob = blobOf(k);
  return !blob.empty() && host_.write(size_t(&k - all_), blob);
}

// A free place, else that of the one which ended first. Null: eight wait.
KeptCall* KeptCalls::room() {
  KeptCall* out = nullptr;
  for (KeptCall& k : all_) {
    if (k.state == KeptState::Free) return &k;
    if (k.state == KeptState::Waiting || k.state == KeptState::Running) continue;
    if (!out || k.ended < out->ended) out = &k;
  }
  return out;
}

// Once a pass: what waited for six hours ends; what was written while the clock was not set gets the first time that is known.
void KeptCalls::tidy() {
  const uint64_t now = host_.now();
  for (KeptCall& k : all_) {
    if (!now || k.state == KeptState::Free || k.state == KeptState::Running) continue;
    const bool over = k.state == KeptState::Waiting && k.at && now > k.at + kLifeS;
    if (over) k.state = KeptState::Failed;
    const bool dated = k.at && (k.ended || k.state == KeptState::Waiting);
    if (!k.at) k.at = now;
    if (!k.ended && k.state != KeptState::Waiting) k.ended = now;
    if (!dated) (void)store(k);
  }
}

// The card this message's calls of this tool share, null: none. `again`: the very call waits.
KeptCall* KeptCalls::shared(const TurnCtx& turn, const std::string& tool, const std::string& args, bool& again) {
  KeptCall* same = nullptr;
  for (KeptCall& k : all_) {
    if (k.state != KeptState::Waiting || k.tool != tool || k.chat != turn.chatId) continue;
    for (size_t i = k.ran; i < k.calls.size(); ++i) again |= k.calls[i].args == args;
    if (k.turn && k.turn == turn.turn && !k.ran && k.calls.size() < kMaxTogether) same = &k;
  }
  return same;
}

void KeptCalls::begin(KeptCall& k, const TurnCtx& turn, const std::string& tool) {
  k.state = KeptState::Waiting;
  for (int i = 0; i < 8; ++i) k.id += "abcdefghijkmnpqrstuvwxyz23456789"[host_.random() & 31];
  k.tool = tool;
  k.chat = turn.chatId;
  if (afterOutside(turn)) k.by = turn.outsideBy.empty() ? "?" : turn.outsideBy;
  k.sum = host_.listSum(tool);
  k.turn = turn.turn;
  k.at = host_.now();
}

KeptCalls::Keep KeptCalls::put(KeptCall& k, const KeptOne& one) {
  k.calls.push_back(one);
  const bool fits = bytesOf(k) <= kMaxBytes && words(k, 0).size() <= kMaxShown;
  if (fits && store(k)) return Keep::Kept;
  k.calls.pop_back();
  return fits ? Keep::NotStored : Keep::TooLong;
}

KeptCalls::Keep KeptCalls::keep(const TurnCtx& turn, const ToolCall& call) {
  tidy();
  KeptOne one;
  one.args = call.argsJson.empty() ? std::string("{}") : call.argsJson;
  bool again = false;
  KeptCall* const same = shared(turn, call.name, one.args, again);
  if (again) return Keep::Same;
  if (one.args.size() > kMaxBytes) return Keep::TooLong;
  const std::string server = orch::mcp::serverOf(call.name);
  if (server.empty()) {
    const KeptFact f = host_.fact(call.name, one.args);
    one.about = f.shown, one.sum = f.sum;
  } else {
    KeptIds ids(one.args);
    if (ids.any()) host_.said(turn, server, ids);
    one.about = ids.lines();
  }
  const Keep joined = same ? put(*same, one) : Keep::TooLong;
  if (joined != Keep::TooLong) return joined;
  KeptCall* const place = room();
  if (!place) return Keep::Full;
  KeptCall was = std::move(*place);
  *place = KeptCall();
  begin(*place, turn, call.name);
  const Keep done = put(*place, one);
  if (done != Keep::Kept) *place = std::move(was);
  return done;
}

const KeptCall* KeptCalls::find(const std::string& id) const {
  for (const KeptCall& k : all_)
    if (k.state != KeptState::Free && k.id == id) return &k;
  return nullptr;
}

void KeptCalls::waiting(std::vector<AskThing>& out) {
  tidy();
  for (const KeptCall& k : all_) {
    if (k.state != KeptState::Waiting) continue;
    AskThing t;
    t.kind = AskKind::Call;
    t.id = k.id;
    t.chat = k.chat;
    t.body = askFields({k.tool, k.chat, k.sum, Num(k.ran)});
    for (const KeptOne& c : k.calls) t.body += askFields({c.args, c.about, c.sum});
    t.buttons = nimbus::net::kTgRun;
    t.text = words(k, 0);
    if (t.text.size() > kCardMax) {
      t.partly = true;
      t.text = cut(words(k, kValueHead), kCardMax) + "\n\nThis is only the beginning. Tap Show to read all of it; then you can run it.";
    }
    const KeptCall* was = nullptr;   // the newest of those that waited for the same tool before
    for (const KeptCall& o : all_)
      if (o.state == KeptState::Waiting && o.tool == k.tool && o.at < k.at && (!was || o.at > was->at)) was = &o;
    if (was) t.earlier = was->id, t.buttons |= nimbus::net::kTgInstead;
    out.push_back(std::move(t));
  }
}

std::string KeptCalls::show(const std::string& id) const {
  const KeptCall* k = find(id);
  return k && k->state == KeptState::Waiting ? words(*k, 0) : std::string();
}

// The calls of one card, one after the other. "Nothing was sent" is said only where nothing left the device.
bool KeptCalls::runAll(KeptCall& k, std::string& line, std::string& answer) {
  const size_t all = k.calls.size();
  const auto tell = [&](std::string_view what, std::string_view why) {
    const std::string reached = all > 1 ? join({Num(k.ran), " of ", Num(all), " are done. "}) : std::string();
    line = join({reached, what, why});
  };
  for (; k.ran < all; ++k.ran) {
    KeptOne& one = k.calls[k.ran];
    std::string why = host_.closed(k, one.args);
    if (why.empty() && host_.listSum(k.tool) != k.sum) {
      k.state = KeptState::Failed;
      tell("Nothing was sent: the app's tools changed since this was written. Ask the assistant again if you still want it.", "");
      return true;
    }
    if (why.empty() && orch::mcp::serverOf(k.tool).empty()) {
      const KeptFact now = host_.fact(k.tool, one.args);
      if (now.sum != one.sum || now.shown != one.about) {   // the desk closes this card for it, and opens one with the new words
        one.about = now.shown, one.sum = now.sum;
        (void)store(k);
        tell("Nothing was sent: what it is about changed after you saw this card. A new card follows.", "");
        return false;
      }
    }
    k.state = KeptState::Running;
    if (why.empty() && !store(k)) why = "it couldn't be written down first";   // never out before the file says so
    KeptRun r;
    if (why.empty()) r = host_.run(k, one.args), why = r.text;
    if (!r.sent) {
      k.state = KeptState::Waiting;
      (void)store(k);
      tell("Nothing was sent, and it still waits: ", askLine(why, 300) + ".");
      return false;
    }
    if (!r.text.empty()) answer += join({answer.empty() ? "" : "\n\n", r.text});
    if (r.answered && r.ok) continue;
    k.state = r.answered ? KeptState::Failed : KeptState::Unknown;
    if (r.answered) tell("It didn't work: ", askLine(r.text, 300));
    else tell("No clear answer came. It may have gone through: check before you repeat it.", r.text.empty() ? "" : join({" (", askLine(r.text, 200), ")"}));
    return true;
  }
  k.state = KeptState::Done;
  line = all > 1 ? join({"All ", Num(all), " are done."}) : "Done.";
  if (k.tool == "share_file") line += join({" ", askLine(answer, 600)});   // the link
  return true;
}

bool KeptCalls::carry(const std::string& id, bool yes, std::string& line, std::string& answer) {
  KeptCall* const k = const_cast<KeptCall*>(find(id));
  if (!k || k->state != KeptState::Waiting) {
    line = "It isn't waiting any more.";
    return false;
  }
  if (yes && !runAll(*k, line, answer)) return false;
  if (!yes) k->state = KeptState::Dropped;
  k->ended = host_.now();
  (void)store(*k);
  return true;
}

// With no clock nobody knows how long ago it was: it counts.
bool KeptCalls::lately(uint64_t at) const {
  const uint64_t now = host_.now();
  return !now || !at || now < at + kPressS;
}

bool KeptCalls::pressed(const std::string& tool) {
  tidy();
  const std::string server = orch::mcp::serverOf(tool);
  for (const KeptCall& k : all_)
    if (k.state != KeptState::Free && !server.empty() && orch::mcp::serverOf(k.tool) == server && lately(k.at)) return true;
  return false;
}

bool KeptCalls::droppedLately() {
  tidy();
  for (const KeptCall& k : all_)
    if (k.state == KeptState::Dropped && lately(k.ended)) return true;
  return false;
}

}  // namespace plain
}  // namespace agent
