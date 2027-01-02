// The calls that wait for the owner's tap (plain/kept_calls.h, lane E2-ASK2).
#include "nimbus/harness/plain/kept_calls.h"

#include <ArduinoJson.h>
#include <strings.h>

#include <cctype>
#include <cstdio>
#include <cstring>

#include "nimbus/harness/plain/rails.h"    // afterOutside
#include "nimbus/harness/plain/texts.h"
#include "nimbus/orch/file_aids.h"     // join, Num, quoteCut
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

std::string cut(const std::string& s, size_t max) { return max ? orch::aids::detail::quoteCut(s, max) : s; }   // 0: whole

using Code = ArduinoJson::DeserializationError::Code;
Code parse(ArduinoJson::JsonDocument& d, const std::string& json) {
  return deserializeJson(d, json, ArduinoJson::DeserializationOption::NestingLimit(kMaxDepth)).code();
}
bool readArgs(ArduinoJson::JsonDocument& d, const std::string& json) { return parse(d, json) == Code::Ok && d.is<ArduinoJson::JsonObjectConst>(); }

// "id", "message_id", "messageId": a field that names a thing ("paid" is none).
bool namesThing(const char* key) {
  const size_t n = std::strlen(key);
  return n > 1 && !strcasecmp(key + n - 2, "id") && (n == 2 || key[n - 2] == 'I' || key[n - 3] == '_' || key[n - 3] == '-');
}

// What brought the outside text in, in his words.
std::string sourceWords(const std::string& by) {
  if (by == "web_search") return "a web search";
  if (by == "read_file" || by == "search" || by == "view") return "a file or a message from someone else";
  const size_t two = by.find("__");   // an app's tool that ran at the AI provider
  if (two != std::string::npos && two) return keptValue(by.substr(0, two) + ": " + by.substr(two + 2));
  return orch::mcp::serverOf(by).empty() ? keptValue(by) : keptTitle(by);
}

// Why this call asks.
std::string whyAsked(const std::string& by) {
  if (by.empty()) return "For an hour after a question like this, every change asks.";
  if (by[0] != '*') return askSay("It read something from outside first{: %s}.", by == "?" ? "" : sourceWords(by).c_str());
  return askSay("The service \"%s\" offers other tools than when you approved it, so every change asks until you answer that.", keptValue(by.substr(1)).c_str());
}

constexpr char kFileHead[] = "call 1";

// Written after outside content, and not for one of the other reasons to ask (whyAsked).
bool fromOutside(const KeptCall& k) { return !k.by.empty() && k.by[0] != '*'; }

std::string blobOf(const KeptCall& k) {
  std::string out = askFields({kFileHead, Num(unsigned(k.state)), k.id, k.tool, k.chat, k.by, k.sum, Num(k.ran), Num(k.at), Num(k.ended)});
  if (k.state != KeptState::Waiting && k.state != KeptState::Running) return out;   // one that ended keeps no words
  for (const KeptOne& c : k.calls) out += askFields({c.args, c.about, c.sum});
  return out;
}

bool fromBlob(const std::string& blob, KeptCall& k) {
  AskFields f{blob};
  const bool ours = f.text() == kFileHead;
  const uint64_t s = f.number();
  for (std::string* const one : {&k.id, &k.tool, &k.chat, &k.by, &k.sum}) *one = f.text();
  k.ran = (size_t)f.number(), k.at = f.number(), k.ended = f.number();
  while (f.more()) {
    KeptOne& c = k.calls.emplace_back();
    for (std::string* const one : {&c.args, &c.about, &c.sum}) *one = f.text();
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
  static constexpr const char* kOwn[][2] = {{"send", "Send to another chat"},
                                            {"share_file", "Share a file by link (whoever has the link can open it)"},
                                            {"agent_start", "Start a helper with this task"},
                                            {"schedule", "Set up, change or end a routine or a reminder"}};
  for (const auto& own : kOwn)
    if (tool == own[0]) return own[1];
  const std::string server = orch::mcp::serverOf(tool);
  return keptValue(server.empty() ? tool : server + ": " + tool.substr(server.size() + 5));
}

std::string keptOutcome(const KeptCall& k, uint32_t n, const std::string& clock, const std::string& answer, const std::string& file) {
  namespace words = texts::device_notes;
  const int what = k.state == KeptState::Done ? 0 : k.state == KeptState::Failed ? 1 : k.state == KeptState::Unknown ? 2 : 3;
  std::string out = askSay("%s%u, %s", words::kKeptNumber, unsigned(n), askLine(k.tool, 120).c_str());
  if (k.calls.size() > 1) askAdd(out, " (%u/%u)", unsigned(k.ran), unsigned(k.calls.size()));
  askAdd(out, ": %s{, %s}", words::kKept[what], clock.c_str());
  if (answer.empty()) return out;
  if (orch::mcp::serverOf(k.tool).empty()) return out + words::kKeptResult + askLine(answer, 400);   // the device's own words
  return file.empty() ? out + words::kKeptNoAnswer : out + words::kKeptAnswer + file;
}

// A character that is no blank, as a card shows it.
static void addShown(std::string& out, const std::string& text, const AskChar& c) {
  char sign[16];
  if (!c.whole) out += '?';
  else if (c.cp == '\n' || c.cp == 0x2028 || c.cp == 0x2029) out += "\xE2\x8F\x8E ";   // a sign for the line break
  else if (!unseenChar(c.cp)) out.append(text, c.from, c.len);
  else if (c.cp != '\r') {
    std::snprintf(sign, sizeof sign, "[U+%04lX]", (unsigned long)c.cp);
    out += sign;
  }
}

std::string keptValue(const std::string& text) {
  std::string out;
  size_t blanks = 0;
  for (size_t i = 0; i < text.size();) {
    const AskChar c = nextChar(text, i);
    // Three blanks and more are counted: a row of them could push words to where a line of the card's own would stand.
    const bool blank = c.whole && (c.cp == '\t' || blankChar(c.cp));
    if (blank) out += ++blanks < 3 ? " " : "";
    if (blank && i < text.size()) continue;
    if (blanks > 2) {
      out.resize(out.size() - 2);
      askAdd(out, "[%u blanks]", unsigned(blanks));
    }
    blanks = 0;
    if (blank) break;
    addShown(out, text, c);
  }
  return out;
}

std::string keptPerson(const std::string& label, const std::string& chat) {
  return askSay("%s (%s)", label.empty() ? "a chat without a name" : keptValue(cut(label, 80)).c_str(), keptValue(cut(chat, 40)).c_str());
}

std::string keptArg(const std::string& argsJson, const char* key) {
  ArduinoJson::JsonDocument d;
  (void)readArgs(d, argsJson);
  const ArduinoJson::JsonVariantConst v = d[key];
  return v.isNull() ? std::string() : v.as<std::string>();
}

KeptFact keptFiles(const std::string& argsJson, orch::FileToolsIo& io, std::string (*when)(uint64_t)) {
  KeptFact out;
  orch::aids::detail::Txt sum;
  ArduinoJson::JsonDocument d;
  (void)readArgs(d, argsJson);
  const ArduinoJson::JsonArrayConst more = d["files"];
  for (size_t i = 0; i <= more.size(); ++i) {
    const char* path = i ? more[i - 1].as<const char*>() : d["path"].as<const char*>();
    if (!path || !*path) continue;
    orch::StoredSum f;
    const bool there = orch::storedSum(io, path, f);
    askAdd(out.shown, there ? "%s: %u bytes{, from %s}\n" : "%s: there is no such file\n", keptValue(path).c_str(), unsigned(f.bytes), when(f.at).c_str());
    // One that cannot be read now is never the same one later: nothing runs for a file nobody could compare.
    sum << f.bytes << ":" << f.hash << ":" << (there && !f.read ? io.now() : uint64_t(0)) << ";";
  }
  out.sum = std::move(sum.s);
  return out;
}

// ---- the things behind an app's ids -----------------------------------------------------------------
KeptIds::KeptIds(const std::string& argsJson) {
  ArduinoJson::JsonDocument d;
  (void)readArgs(d, argsJson);
  for (ArduinoJson::JsonPairConst kv : d.as<ArduinoJson::JsonObjectConst>()) {
    const ArduinoJson::JsonVariantConst v = kv.value();
    std::string key = kv.key().c_str();
    if (v.is<bool>() || v.isNull()) continue;
    const ArduinoJson::JsonArrayConst list = v;
    if (!list.isNull() && !key.empty() && key.back() == 's') key.pop_back();   // "ids", "message_ids"
    if (list.isNull()) take(key, v.as<std::string>());
    for (ArduinoJson::JsonVariantConst one : list) take(key, one.as<std::string>());
  }
}

// One value of a field: an id, or something the card says itself (another field, words, a thing of its own).
void KeptIds::take(const std::string& key, const std::string& id) {
  if (!namesThing(key.c_str()) || id.empty() || id.find_first_of(" \n{[") != std::string::npos) return void(only_ = false);
  One& one = ids_.emplace_back();
  one.key = key, one.id = id;
}

static bool ownIdKey(const char* key) { return !strcasecmp(key, "id") || !strcasecmp(key, "_id") || !strcasecmp(key, "uid"); }

// One entry of an answer: does its own id, or its one field that names a thing, say that it is one of ours?
void KeptIds::match(const std::string& entry) {
  ArduinoJson::JsonDocument d;
  if (!readArgs(d, entry)) return;
  ArduinoJson::JsonVariantConst own, value;
  const char* named = "";
  int names = 0;
  for (ArduinoJson::JsonPairConst kv : d.as<ArduinoJson::JsonObjectConst>()) {
    const char* const key = kv.key().c_str();
    if (ownIdKey(key)) own = own.isNull() ? kv.value() : own;
    else if (namesThing(key)) ++names, named = key, value = kv.value();
  }
  const bool other = own.isNull();
  if (other && names != 1) return;
  const std::string id = (other ? value : own).as<std::string>();
  std::string line;
  serializeJson(d, line);
  for (One& one : ids_) {
    if (one.id != id || (other && strcasecmp(named, one.key.c_str()))) continue;
    one.more |= !one.said.empty() && one.said != line;
    one.said = line;
  }
}

// Where the JSON string that begins at `i` ends (the text's end when it does not).
static size_t stringEnd(const std::string& text, size_t i) {
  while (++i < text.size() && text[i] != '"') i += text[i] == '\\';
  return i;
}

void KeptIds::read(const std::string& text) {
  std::vector<size_t> open, entries;   // where each object and list begins that did not end yet; begin and length of each object
  ArduinoJson::JsonDocument d;
  for (size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '{' || c == '[') {
      open.push_back(i);
    } else if (open.empty()) {
      if (!std::isspace((unsigned char)c)) return;   // a line of text: whoever wrote it, it is no entry
    } else if (c == '"') {
      i = stringEnd(text, i);
    } else if (c == '}' || c == ']') {
      const size_t from = open.back(), n = i + 1 - from;
      open.pop_back();
      if (open.empty() && parse(d, text.substr(from, n)) != Code::Ok) return;
      if (c == '}') entries.push_back(from), entries.push_back(n);
    }
  }
  // Nothing counts before the text proved to be JSON to its end. Of an answer that was cut stands what ended before.
  if (!open.empty() && parse(d, text.substr(open[0])) != Code::IncompleteInput) return;
  for (size_t i = 0; i < entries.size(); i += 2) match(text.substr(entries[i], entries[i + 1]));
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
  const bool one = only_ && ids_.size() == 1;
  for (const One& o : ids_) {
    const std::string id = keptValue(o.id);
    if (o.said.empty() || o.more) askAdd(none, none.empty() ? "%s" : ", %s", id.c_str());
    else askAdd(out, "The app says{ of %s}: %s\n", one ? "" : id.c_str(), keptValue(cut(o.said, kMaxEntry)).c_str());
  }
  if (none.empty()) return out;
  if (one) return "The app gets only this number. What it stands for can't be shown.\n";
  if (ids_.size() == 1) return askSay("What %s stands for can't be shown.\n", none.c_str());
  askAdd(out, only_ && out.empty() ? "The app gets only these numbers. What these stand for can't be shown: %s.\n" : "What these stand for can't be shown: %s.\n", none.c_str());
  return out;
}

// ---- the words of a card ------------------------------------------------------------------------------
// One field of a call, on a line of its own; what the device's own tools call theirs, in his words. `max`: of the value (0: whole).
void KeptCalls::addArg(std::string& out, bool own, const char* key, const std::string& value, size_t max) const {
  static constexpr const char* kNames[][2] = {{"chat", "To"}, {"kind", "As"}, {"op", "Do"}, {"path", "File"}, {"text", "Text"}, {"task", "Task"}};
  size_t i = 0;
  while (i < std::size(kNames) && (!own || std::strcmp(key, kNames[i][0]))) ++i;
  std::string shown = i ? keptValue(value) : host_.who(value);
  if (!i && shown.empty()) shown = "you";
  const char* const as = i != 1 ? "" : value == "voice" ? "a spoken message" : "a ";
  if (i == 1 && value == "voice") shown.clear();
  askAdd(out, "%s: %s%s\n", i < std::size(kNames) ? kNames[i][1] : keptValue(key).c_str(), as, cut(shown, max).c_str());
}

// One call's arguments, a line each.
void KeptCalls::addArgs(std::string& out, const KeptCall& k, const std::string& json, size_t max) const {
  const size_t from = out.size();
  ArduinoJson::JsonDocument d;
  if (!readArgs(d, json)) return askAdd(out, "%s\n", keptValue(json).c_str());
  const bool own = orch::mcp::serverOf(k.tool).empty();
  if (k.tool == "send" && d["chat"].isNull()) addArg(out, own, "chat", k.chat, max);
  for (ArduinoJson::JsonPairConst kv : d.as<ArduinoJson::JsonObjectConst>()) addArg(out, own, kv.key().c_str(), kv.value().as<std::string>(), max);
  if (out.size() == from) out += "(nothing else)\n";
}

// Nobody knows what became of an earlier one of this tool, in the last day: a warning that is always there is not read.
bool KeptCalls::unsureBefore(const std::string& tool) const {
  for (const KeptCall& k : all_)
    if (k.state == KeptState::Unknown && k.tool == tool && host_.now() < k.ended + 24 * 3600) return true;
  return false;
}

std::string KeptCalls::words(const KeptCall& k, size_t max) const {
  const std::string who = host_.who(k.chat);   // written in another person's chat
  std::string out = askSay(who.empty() ? "The%s assistant wants to do this. " : "In the chat with %s, the assistant wants to do this. ", who.c_str());
  askAdd(out, "%s%s\n\n%s\n", whyAsked(k.by).c_str(), unsureBefore(k.tool) ? " One like it may have gone through already: check before you run this." : "",
         keptTitle(k.tool).c_str());
  const unsigned left = k.calls.size() - k.ran;
  for (unsigned i = 0; i < left; ++i) {
    const KeptOne& c = k.calls[k.ran + i];
    if (left > 1) askAdd(out, "%u of %u\n", i + 1, left);
    addArgs(out, k, c.args, max);
    out += cut(c.about, max);
    if (out.back() != '\n') out += '\n';
  }
  out.pop_back();
  return out;
}

// The call in its file, as it was written last; a free place when there is none.
void KeptCalls::readSlot(size_t i) {
  std::string blob;
  all_[i].calls.clear();
  if (!host_.read(i, blob) || !fromBlob(blob, all_[i])) all_[i].state = KeptState::Free;
}

std::vector<KeptCall> KeptCalls::load() {
  std::vector<KeptCall> cutOff;
  for (size_t i = 0; i < kSlots; ++i) {
    readSlot(i);
    KeptCall& k = all_[i];
    if (k.state != KeptState::Running) continue;
    k.state = KeptState::Unknown;
    k.ended = host_.now();
    cutOff.push_back(k);
    (void)store(k);
  }
  return cutOff;
}

bool KeptCalls::store(const KeptCall& k) { return host_.write(size_t(&k - all_), blobOf(k)); }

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

// The card this message's calls of this tool share, null: none. `again`: the very call waits. What was written before the message
// read anything from outside and what was written after it share none: a card says why it asks, and Safety counts by that.
KeptCall* KeptCalls::shared(const TurnCtx& turn, const std::string& tool, const std::string& args, bool& again) {
  KeptCall* same = nullptr;
  for (KeptCall& k : all_) {
    if (k.state != KeptState::Waiting || k.tool != tool || k.chat != turn.chatId) continue;
    for (size_t i = k.ran; i < k.calls.size(); ++i) again |= k.calls[i].args == args;
    if (k.turn && k.turn == turn.turn && !k.ran && k.calls.size() < kMaxTogether && fromOutside(k) == afterOutside(turn)) same = &k;
  }
  return same;
}

void KeptCalls::begin(KeptCall& k, const TurnCtx& turn, const std::string& tool) {
  k.state = KeptState::Waiting;
  k.id.clear();
  for (int i = 0; i < 8; ++i) k.id += "abcdefghijkmnpqrstuvwxyz23456789"[host_.random() & 31];
  k.tool = tool;
  k.chat = turn.chatId;
  const std::string list = afterOutside(turn) ? std::string() : host_.otherList(tool);
  k.by = afterOutside(turn) ? (turn.outsideBy ? turn.outsideBy : "?") : list.empty() ? list : "*" + list;
  k.sum = host_.listSum(tool);
  k.calls.clear();
  k.turn = turn.turn;
  k.ran = 0;
  k.at = host_.now();
  k.ended = 0;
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
  begin(*place, turn, call.name);
  const Keep done = put(*place, one);
  if (done != Keep::Kept) readSlot(size_t(place - all_));   // the one that ended there
  return done;
}

const KeptCall* KeptCalls::find(const std::string& id) const {
  for (const KeptCall& k : all_)
    if (k.state != KeptState::Free && k.id == id) return &k;
  return nullptr;
}

bool KeptCalls::mayHaveRun(const std::string& id) const {
  const KeptCall* const k = find(id);
  return k && (k->ran || k->state == KeptState::Running || k->state == KeptState::Unknown);
}

void KeptCalls::waiting(std::vector<AskThing>& out) {
  tidy();
  for (const KeptCall& k : all_) {
    if (k.state != KeptState::Waiting) continue;
    AskThing& t = out.emplace_back();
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
  }
}

std::string KeptCalls::show(const std::string& id) const {
  const KeptCall* k = find(id);
  return k && k->state == KeptState::Waiting ? words(*k, 0) : std::string();
}

// Is the next call of the card still what he saw? If not, `line` says so, and the card ends: for good (Failed), or for a new one.
bool KeptCalls::asShown(KeptCall& k, std::string& line) {
  if (host_.listSum(k.tool) != k.sum) {
    k.state = KeptState::Failed;
    line += "Nothing was sent: the app's tools changed since this was written. Ask the assistant again if you still want it.";
    return false;
  }
  if (!orch::mcp::serverOf(k.tool).empty()) return true;
  KeptOne& one = k.calls[k.ran];
  const KeptFact now = host_.fact(k.tool, one.args);
  if (now.sum == one.sum && now.shown == one.about) return true;
  one.about = now.shown, one.sum = now.sum;   // the desk closes this card for it, and opens one with the new words
  k.state = KeptState::Waiting;               // the call before it may have run: this one did not
  (void)store(k);
  line += "Nothing was sent: what it is about changed after you saw this card. A new card follows.";
  return false;
}

static std::string doneLine(const KeptCall& k, const std::string& answer) {
  const std::string line = k.calls.size() > 1 ? askSay("All %u are done.", unsigned(k.calls.size())) : "Done.";
  return k.tool == "share_file" ? line + " " + askLine(answer, 600) : line;   // the link
}

// A change in an app that was written after outside content: Safety counts it (rails.h dispatchAfterOutside). No tool of the
// device's own: to it that would be another origin of what it makes.
static bool countsAfterOutside(const KeptCall& k) { return fromOutside(k) && !orch::mcp::serverOf(k.tool).empty(); }

// One call, as the tool is to take it: his yes does not change what its words were written after.
static KeptRun runOne(KeptHost& host, const KeptCall& k, const std::string& args) {
  const DispatchTaint taint(true, nullptr, nullptr, countsAfterOutside(k));   // a text to another person says so there
  return host.run(k, args);
}

// The calls of one card, one after the other. "Nothing was sent" is said only where nothing left the device.
bool KeptCalls::runAll(KeptCall& k, std::string& line, std::string& answer) {
  const unsigned all = k.calls.size();
  for (; k.ran < all; ++k.ran) {
    line.clear();
    if (all > 1) askAdd(line, "%u of %u are done. ", unsigned(k.ran), all);
    const KeptOne& one = k.calls[k.ran];
    KeptRun r;
    r.text = host_.closed(k, one.args);
    if (r.text.empty() && !asShown(k, line)) return k.state == KeptState::Failed;
    k.state = KeptState::Running;
    if (r.text.empty()) {
      if (store(k)) r = runOne(host_, k, one.args);
      else r.text = "it couldn't be written down first";   // never out before the file says so
    }
    if (!r.sent) {
      k.state = KeptState::Waiting;
      (void)store(k);
      askAdd(line, "Nothing was sent, and it still waits: %s.", askLine(r.text, 300).c_str());
      return false;
    }
    if (!r.text.empty()) answer += (answer.empty() ? "" : "\n\n") + r.text;
    if (r.answered && r.ok) continue;
    k.state = r.answered ? KeptState::Failed : KeptState::Unknown;
    askAdd(line, r.answered ? "It didn't work: %s" : "No clear answer came. It may have gone through: check before you repeat it.{ (%s)}", askLine(r.text, 300).c_str());
    return true;
  }
  k.state = KeptState::Done;
  line = doneLine(k, answer);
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
