// The calls that wait for the owner's tap (plain/kept_calls.h, lane E2-ASK2).
#include "nimbus/harness/plain/kept_calls.h"

#include <ArduinoJson.h>

#include <algorithm>
#include <cctype>
#include <cstdio>

#include "nimbus/harness/plain/texts.h"
#include "nimbus/orch/file_aids.h"     // join, Num
#include "nimbus/orch/mcp_client.h"   // serverOf

namespace agent {
namespace plain {

namespace {

namespace orch = nimbus::orch;
constexpr size_t kCardMax = 3000;    // of a card's own words: one message with what stands around them
constexpr size_t kValueHead = 300;   // of each value while the card shows only the beginning

using orch::aids::detail::join;
using orch::aids::detail::Num;

std::string cut(const std::string& s, size_t max) {
  if (s.size() <= max) return s;
  size_t n = max;
  while (n && ((unsigned char)s[n] & 0xC0) == 0x80) --n;
  return s.substr(0, n) + "...";
}

// One call's arguments, a line each. `max`: of one value (0: whole).
std::string argLines(const std::string& json, size_t max) {
  ArduinoJson::JsonDocument d;
  if (deserializeJson(d, json.empty() ? std::string("{}") : json, ArduinoJson::DeserializationOption::NestingLimit(64)) ||
      !d.is<ArduinoJson::JsonObjectConst>())
    return keptValue(json) + "\n";
  std::string out;
  for (ArduinoJson::JsonPairConst kv : d.as<ArduinoJson::JsonObjectConst>()) {
    std::string v;
    if (kv.value().is<const char*>()) v = kv.value().as<std::string>();
    else serializeJson(kv.value(), v);
    v = keptValue(v);
    out += join({keptValue(kv.key().c_str()), ": ", max ? cut(v, max) : v, "\n"});
  }
  return out.empty() ? "(nothing else)\n" : out;
}

std::string callLines(const KeptCall& k, size_t max) {
  std::string out;
  for (size_t i = k.ran; i < k.args.size(); ++i) {
    if (k.args.size() - k.ran > 1) out += join({Num(i - k.ran + 1), " of ", Num(k.args.size() - k.ran), "\n"});
    out += argLines(k.args[i], max);
    std::string id;
    if (i < k.about.size() && !k.about[i].empty()) out += join({"The app says: ", keptValue(k.about[i]), "\n"});
    else if (orch::mcp::serverOf(k.tool).size() && onlyIds(k.args[i], id))
      out += "The app gets only this number. What it stands for can't be shown.\n";
  }
  out.pop_back();
  return out;
}

// What brought the outside text in, in his words.
std::string sourceWords(const std::string& by) {
  if (by == "web_search") return "a web search";
  if (by == "read_file" || by == "search" || by == "view") return "a file or a message from someone else";
  const size_t two = by.find("__");   // an app's tool that ran at the AI provider
  if (two != std::string::npos && two) return keptValue(join({by.substr(0, two), ": ", by.substr(two + 2)}));
  return orch::mcp::serverOf(by).empty() ? keptValue(by) : keptTitle(by);
}

std::string head(const KeptCall& k) {
  const bool named = !k.by.empty() && k.by != "?";
  return join({"The assistant wants to do this. ",
               k.by.empty() ? "For an hour after a question like this, every change asks"   // no outside text before this one
                            : "It read something from outside first",
               named ? ": " : "", named ? sourceWords(k.by) : std::string(), ".\n\n", keptTitle(k.tool), "\n"});
}

constexpr char kFileHead[] = "call 1";

std::string blobOf(const KeptCall& k) {
  std::string out = askFields({kFileHead, Num(unsigned(k.state)), k.id, k.tool, k.chat, k.by, k.sum, Num(k.ran), Num(k.at), Num(k.ended)});
  if (k.state != KeptState::Waiting && k.state != KeptState::Running) return out;   // one that ended keeps no words
  for (size_t i = 0; i < k.args.size(); ++i) out += askFields({k.args[i], i < k.about.size() ? k.about[i] : std::string()});
  return out;
}

bool fromBlob(const std::string& blob, KeptCall& k) {
  AskFields f{blob};
  const bool ours = f.text() == kFileHead;
  const unsigned s = (unsigned)f.number();
  k.id = f.text(), k.tool = f.text(), k.chat = f.text(), k.by = f.text(), k.sum = f.text();
  k.ran = (size_t)f.number(), k.at = f.number(), k.ended = f.number();
  while (f.more()) {
    k.args.push_back(f.text());
    k.about.push_back(f.text());
  }
  if (!ours || !f.ok || s == 0 || s > unsigned(KeptState::Dropped) || k.id.empty() || k.tool.empty()) return false;
  k.state = KeptState(s);
  return k.state != KeptState::Waiting || k.ran < k.args.size();
}

size_t bytesOf(const KeptCall& k) {
  size_t n = 0;
  for (const std::string& a : k.args) n += a.size();
  for (const std::string& a : k.about) n += a.size();
  return n;
}

}  // namespace

std::string keptTitle(const std::string& tool) {
  const std::string server = orch::mcp::serverOf(tool);
  if (!server.empty()) return keptValue(join({server, ": ", tool.substr(server.size() + 5)}));
  if (tool == "send") return "Send to another chat";
  if (tool == "share_file") return "Share a file by link (whoever has the link can open it)";
  if (tool == "agent_start") return "Start a helper with this task";
  return keptValue(tool);
}

std::string keptOutcome(const KeptCall& k, uint32_t n, const std::string& clock, const std::string& answer, const std::string& file) {
  namespace words = texts::device_notes;
  const int what = k.state == KeptState::Done ? 0 : k.state == KeptState::Failed ? 1 : k.state == KeptState::Unknown ? 2 : 3;
  std::string out = join({words::kKeptNumber, Num(n), ", ", askLine(k.tool, 120)});
  if (k.args.size() > 1) out += join({" (", Num(k.ran), "/", Num(k.args.size()), ")"});
  out += join({": ", words::kKept[what], clock.empty() ? "" : ", ", clock});
  if (answer.empty()) return out;
  const bool own = orch::mcp::serverOf(k.tool).empty();   // the device's own words
  return join({out, own ? words::kKeptResult : file.empty() ? words::kKeptNoAnswer : words::kKeptAnswer, own ? askLine(answer, 400) : file});
}

std::string keptValue(const std::string& text) {
  std::string out;
  for (size_t i = 0; i < text.size();) {
    const unsigned char c = (unsigned char)text[i];
    const size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
    uint32_t cp = len == 1 ? c : c & (0xFFu >> (len + 1));
    bool whole = i + len <= text.size() && (len > 1 || c < 0x80);
    for (size_t k = 1; whole && k < len; ++k) {
      whole = ((unsigned char)text[i + k] & 0xC0) == 0x80;
      cp = cp << 6 | ((unsigned char)text[i + k] & 0x3F);
    }
    const size_t from = i;
    i += whole ? len : 1;
    if (!whole) {
      out += "?";
      continue;
    }
    if (cp == '\n' || cp == 0x2028 || cp == 0x2029) {
      out += "\xE2\x8F\x8E ";   // a sign for the line break
      continue;
    }
    if (cp == '\r') continue;
    if (cp == '\t') cp = ' ';
    // What is not seen, or turns what is: control marks, soft hyphen, zero width and direction marks, tags, fillers.
    const bool unseen = cp < 0x20 || (cp >= 0x7F && cp < 0xA0) || cp == 0xAD || cp == 0x61C || cp == 0x180E || (cp >= 0x200B && cp <= 0x200F) ||
                        (cp >= 0x202A && cp <= 0x202E) || (cp >= 0x2060 && cp <= 0x206F) || cp == 0xFEFF || cp == 0x3164 || cp == 0xFFA0 ||
                        (cp >= 0xE0000 && cp <= 0xE0FFF);
    if (!unseen) {
      if (cp == ' ') out += ' ';
      else out.append(text, from, len);
      continue;
    }
    char sign[16];
    std::snprintf(sign, sizeof sign, "[U+%04lX]", (unsigned long)cp);
    out += sign;
  }
  return out;
}

bool onlyIds(const std::string& argsJson, std::string& id) {
  ArduinoJson::JsonDocument d;
  id.clear();
  if (deserializeJson(d, argsJson) || !d.is<ArduinoJson::JsonObjectConst>()) return false;
  for (ArduinoJson::JsonPairConst kv : d.as<ArduinoJson::JsonObjectConst>()) {
    std::string key = kv.key().c_str(), v;
    if (kv.value().is<const char*>()) v = kv.value().as<std::string>();
    else serializeJson(kv.value(), v);
    for (char& c : key) c = (char)std::tolower((unsigned char)c);
    const bool named = key.size() >= 2 && (key.compare(key.size() - 2, 2, "id") == 0 || (key.size() > 2 && key.compare(key.size() - 3, 3, "ids") == 0));
    if (!named || v.find(' ') != std::string::npos) return false;
    if (id.empty()) id = v;
  }
  return !id.empty();
}

std::string entryWith(const std::string& text, const std::string& id) {
  constexpr size_t kMax = 500;
  if (id.size() < 3) return std::string();   // a small number stands everywhere
  const size_t at = text.find(id);
  if (at == std::string::npos) return std::string();
  // The object around it, when the answer is JSON and that is short; else its line.
  size_t from = at, depth = 0;
  while (from > 0 && at - from < kMax) {
    const char c = text[--from];
    if (c == '}') ++depth;
    if (c == '{' && depth-- == 0) break;
  }
  if (text[from] == '{') {
    size_t to = from;
    int open = 0;
    do {
      if (text[to] == '{') ++open;
      if (text[to] == '}') --open;
    } while (++to < text.size() && open > 0 && to - from < 4 * kMax);
    if (open == 0) return cut(text.substr(from, to - from), kMax);
  }
  const size_t start = text.rfind('\n', at);
  const size_t a = start == std::string::npos ? 0 : start + 1, end = text.find('\n', at);
  return cut(text.substr(a, end == std::string::npos ? std::string::npos : end - a), kMax);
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

KeptCalls::Keep KeptCalls::keep(const TurnCtx& turn, const ToolCall& call, const std::string& about) {
  const std::string args = call.argsJson.empty() ? std::string("{}") : call.argsJson;
  KeptCall* same = nullptr;   // the card this message's calls of this tool share
  for (KeptCall& k : all_) {
    if (k.state != KeptState::Waiting || k.tool != call.name || k.chat != turn.chatId) continue;
    if (std::find(k.args.begin() + (std::ptrdiff_t)k.ran, k.args.end(), args) != k.args.end()) return Keep::Same;
    if (k.turn && k.turn == turn.turn && !k.ran && k.args.size() < kMaxTogether && bytesOf(k) + args.size() + about.size() <= kMaxBytes) same = &k;
  }
  if (args.size() + about.size() > kMaxBytes) return Keep::TooLong;
  if (same) {
    same->args.push_back(args);
    same->about.push_back(about);
    if (store(*same)) return Keep::Kept;
    same->args.pop_back();
    same->about.pop_back();
    return Keep::NotStored;
  }
  KeptCall* const place = room();
  if (!place) return Keep::Full;
  KeptCall was = std::move(*place);
  *place = KeptCall();
  place->state = KeptState::Waiting;
  for (int i = 0; i < 8; ++i) place->id += "abcdefghijkmnpqrstuvwxyz23456789"[host_.random() & 31];
  place->tool = call.name;
  place->chat = turn.chatId;
  place->by = !turn.outsideBefore && turn.trigger != Trigger::AgentResult ? "" : turn.outsideBy.empty() ? "?" : turn.outsideBy;
  place->sum = host_.listSum(call.name);
  place->args.push_back(args);
  place->about.push_back(about);
  place->turn = turn.turn;
  place->at = host_.now();
  if (store(*place)) return Keep::Kept;
  *place = std::move(was);
  return Keep::NotStored;
}

const KeptCall* KeptCalls::find(const std::string& id) const {
  for (const KeptCall& k : all_)
    if (k.state != KeptState::Free && k.id == id) return &k;
  return nullptr;
}

const KeptCall* KeptCalls::earlierOf(const KeptCall& k) const {
  const KeptCall* out = nullptr;
  for (const KeptCall& o : all_)
    if (&o != &k && o.state == KeptState::Waiting && o.tool == k.tool && o.at < k.at && (!out || o.at > out->at)) out = &o;
  return out;
}

void KeptCalls::waiting(std::vector<AskThing>& out) {
  const KeptCall* order[kSlots];   // the oldest first
  size_t n = 0;
  const uint64_t now = host_.now();
  for (KeptCall& k : all_) {
    if (k.state != KeptState::Waiting) continue;
    if (now && k.at && now > k.at + kLifeS) {
      k.state = KeptState::Failed;
      k.ended = now;
      (void)store(k);
      continue;
    }
    size_t at = n++;
    for (; at && order[at - 1]->at > k.at; --at) order[at] = order[at - 1];
    order[at] = &k;
  }
  for (size_t i = 0; i < n; ++i) {
    const KeptCall* const k = order[i];
    AskThing t;
    t.kind = AskKind::Call;
    t.id = k->id;
    t.chat = k->chat;
    t.body = join({k->tool, "\n", k->chat, "\n", k->sum, "\n", Num(k->ran)});
    for (const std::string& a : k->args) t.body += join({"\n", Num(a.size()), ":", a});
    t.buttons = nimbus::net::kTgRun;
    const std::string top = head(*k);
    t.text = join({top, callLines(*k, 0)});
    if (t.text.size() > kCardMax) {
      t.partly = true;
      t.text = cut(join({top, callLines(*k, kValueHead)}), kCardMax);
      t.text += "\n\nThis is only the beginning. Tap Show to read all of it; then you can run it.";
    }
    if (const KeptCall* e = earlierOf(*k)) {
      t.earlier = e->id;
      t.buttons |= nimbus::net::kTgInstead;
    }
    out.push_back(std::move(t));
  }
}

std::string KeptCalls::show(const std::string& id) const {
  const KeptCall* k = find(id);
  return k && k->state == KeptState::Waiting ? join({keptTitle(k->tool), "\n", callLines(*k, 0)}) : std::string();
}

bool KeptCalls::runAll(KeptCall& k, std::string& line, std::string& answer) {
  const size_t all = k.args.size();
  const auto tell = [&](std::string_view what, std::string_view why) {
    const std::string reached = all > 1 ? join({Num(k.ran), " of ", Num(all), " are done. "}) : std::string();
    line = join({reached, what, why});
  };
  while (k.ran < all) {
    std::string why = host_.closed(k, k.args[k.ran]);
    if (why.empty() && host_.listSum(k.tool) != k.sum) why = "the app's tools changed since it was written";
    k.state = KeptState::Running;
    if (why.empty() && !store(k)) why = "it couldn't be written down first";   // never out before the file says so
    KeptRun r;
    if (why.empty()) {
      r = host_.run(k, k.args[k.ran]);
      if (!r.sent) why = r.text;
    }
    if (!why.empty()) {
      k.state = KeptState::Waiting;
      (void)store(k);
      tell("Nothing was sent, and it still waits: ", askLine(why, 300) + ".");
      return false;
    }
    if (!r.text.empty()) answer += join({answer.empty() ? "" : "\n\n", r.text});
    if (!r.answered || !r.ok) {
      k.state = r.answered ? KeptState::Failed : KeptState::Unknown;
      if (r.answered) tell("It didn't work: ", askLine(r.text, 300));
      else tell("No answer came. It may have gone through: check before you repeat it.", "");
      return true;
    }
    ++k.ran;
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

bool KeptCalls::pressed(const std::string& tool) const {
  const std::string server = orch::mcp::serverOf(tool);
  for (const KeptCall& k : all_)
    if (k.state != KeptState::Free && !server.empty() && orch::mcp::serverOf(k.tool) == server && lately(k.at)) return true;
  return false;
}

bool KeptCalls::droppedLately() const {
  for (const KeptCall& k : all_)
    if (k.state == KeptState::Dropped && lately(k.ended)) return true;
  return false;
}

}  // namespace plain
}  // namespace agent
