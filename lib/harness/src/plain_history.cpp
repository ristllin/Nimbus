// plain/history.h - the engine-2 tools search and view (lane E2-SRCH).
#include "nimbus/harness/plain/history.h"

#include <ArduinoJson.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <new>

#include "nimbus/harness/log.h"
#include "nimbus/harness/plain/rails.h"     // itemOutside - the rails' item rule
#include "nimbus/harness/plain/request.h"   // toolDecl, declSchema
#include "nimbus/harness/plain/texts.h"
#include "nimbus/orch/action_rules.h"     // actionRefusal - the tools' rows
#include "nimbus/orch/loops.h"              // daysFromCivil
#include "nimbus/orch/tx/digest.h"          // spanIdsPrefixed (E2-Z59)
#include "nimbus/orch/tx/old_engine.h"      // rowIdNumber, rowIdString
#include "nimbus/orch/tx/rules.h"           // photoWhen
#include "nimbus/utf8.h"

namespace agent {
namespace plain {

namespace tx = nimbus::orch::tx;
namespace R = texts::tool_results;
using ArduinoJson::JsonObjectConst;

namespace {

constexpr char kSearch[] = "search";
constexpr char kView[] = "view";
constexpr char kNotes[] = "notes";
constexpr char kHistory[] = "history";
constexpr char kFiles[] = "files";
constexpr char kMemories[] = "memories";

ToolOutput fail(const std::string& why) {
  ToolOutput o;
  o.isError = true;
  o.text = why;
  return o;
}
ToolOutput ok(std::string text) {
  ToolOutput o;
  o.text = std::move(text);
  return o;
}

std::string str(JsonObjectConst a, const char* k) {
  return a[k].is<const char*>() ? std::string(a[k].as<const char*>()) : std::string();
}

// A local date "YYYY-MM-DD" or date and time "YYYY-MM-DD HH:MM" as its parts; false: not that form.
struct LocalTime {
  int y = 0, m = 0, d = 0, hh = 0, mm = 0;
  bool withTime = false;
};
bool parseParts(const std::string& s, LocalTime& t) {
  char tail = 0;
  const int n = std::sscanf(s.c_str(), "%4d-%2d-%2d %2d:%2d%c", &t.y, &t.m, &t.d, &t.hh, &t.mm, &tail);
  t.withTime = n == 5 && s.size() == 16;
  if (!(n == 3 && s.size() == 10) && !t.withTime) return false;
  if (!t.withTime) t.hh = t.mm = 0;
  const bool date = t.y >= 2000 && t.y <= 2100 && t.m >= 1 && t.m <= 12 && t.d >= 1 && t.d <= 31;
  return date && t.hh >= 0 && t.hh <= 23 && t.mm >= 0 && t.mm <= 59;
}

// That local time in epoch seconds: the first second of the day (or minute), or with `end` its last.
bool parseLocal(const std::string& s, bool end, int16_t tzMin, uint64_t& out) {
  LocalTime t;
  if (!parseParts(s, t)) return false;
  int64_t local = int64_t(nimbus::orch::daysFromCivil(t.y, unsigned(t.m), unsigned(t.d))) * 86400 + t.hh * 3600 +
                  t.mm * 60;
  if (end) local += t.withTime ? 59 : 86399;
  const int64_t utc = local - int64_t(tzMin) * 60;
  if (utc <= 0) return false;
  out = uint64_t(utc);
  return true;
}

std::string whenOf(uint64_t t, int16_t tz) {
  std::string w;
  if (!t || !tx::photoWhen(t, tz, w).ok()) w.clear();
  return w;
}
// An earlier-engine row's time, known to the hour only: "Tue 17 Nov 2026 13:xx".
std::string hourOf(uint64_t t, int16_t tz) {
  std::string w = whenOf(t, tz);
  if (w.size() > 3 && w[w.size() - 3] == ':') w.replace(w.size() - 2, 2, "xx");
  return w;
}

// What was outside content when it was stored: the rails' item rule, and a summary written inside a
// data frame (a summary of a turn that read outside content).
bool storedOutside(const tx::Item& it) {
  namespace S = texts::summarizer;
  return itemOutside(it) || (it.kind == tx::ItemKind::Digest && it.x.find(S::kFrameOpen) != std::string::npos);
}

// Text from outside content, shown inside the data frame; text inside it cannot open or close it ('<'
// before "data" or "/data" becomes '(', as plain_compact.cpp's summary lines).
std::string framed(const std::string& s) {
  namespace S = texts::summarizer;
  std::string out = s;
  for (size_t i = 0; i < out.size(); ++i) {
    if (out[i] != '<') continue;
    size_t j = i + 1;
    while (j < out.size() && (out[j] == '/' || out[j] == ' ')) ++j;
    if (j + 4 <= out.size() && (out.compare(j, 4, "data") == 0 || out.compare(j, 4, "DATA") == 0)) out[i] = '(';
  }
  return std::string(S::kFrameOpen) + out + S::kFrameClose;
}

const char* sourceWord(tx::HitSource s) {
  switch (s) {
    case tx::HitSource::Person:
    case tx::HitSource::OldPerson: return R::kSrcPerson;
    case tx::HitSource::Assistant:
    case tx::HitSource::OldAssistant: return R::kSrcAssistant;
    case tx::HitSource::Device: return R::kSrcDevice;
    case tx::HitSource::Summary: return R::kSrcSummary;
    case tx::HitSource::Tool: return "";
  }
  return "";
}

// The start of a UTF-8 character at or before `i`.
// "r12 Tue 17 Nov 2026 13:02 web_search result, outside content"
std::string label(const std::string& id, const std::string& when, tx::HitSource src, const std::string& tool,
                  bool outside, bool cleared = false) {
  std::string s = id;
  if (!when.empty()) s += " " + when;
  s += " ";
  if (src == tx::HitSource::Tool) s += tool + R::kSrcResult;
  else s += sourceWord(src);
  if (src == tx::HitSource::OldPerson || src == tx::HitSource::OldAssistant) s += R::kSrcEarlier;
  if (cleared) s += R::kSrcCleared;
  if (outside) s += R::kSrcOutside;
  return s;
}

// E2-ALB1: a day row engine 2 wrote itself (`held`) is never called the earlier engine's.
tx::HitSource shownSource(tx::HitSource s, bool held) {
  if (held && s == tx::HitSource::OldPerson) return tx::HitSource::Person;
  return held && s == tx::HitSource::OldAssistant ? tx::HitSource::Assistant : s;
}

// One device-log line per call: what it read off the card and what it answered. `what` is the id
// viewed or the scope searched, `hits` the hits (or 1 for a view that answered), `more` a remainder.
struct CallLog {
  const char* tool;
  std::string what;
  size_t hits;
  bool more;
  const char* st;
};
void logCall(const TurnCtx& t, const tx::ReadStats& c, size_t outBytes, const CallLog& l) {
  hlog::logf("e2: %s chat=%s %s hits=%u more=%d st=%s reads=%u bytes=%u cardMs=%u longestMs=%u out=%u", l.tool,
             t.chatKey.c_str(), l.what.c_str(), (unsigned)l.hits, int(l.more), l.st, (unsigned)c.reads,
             (unsigned)c.bytes, (unsigned)c.totalMs, (unsigned)c.longestMs, (unsigned)outBytes);
}

// What a stored item is, as a hit or a view names it; whether view opens it (it holds text).
tx::HitSource sourceOfItem(tx::ItemKind k) {
  switch (k) {
    case tx::ItemKind::User: return tx::HitSource::Person;
    case tx::ItemKind::Assistant: return tx::HitSource::Assistant;
    case tx::ItemKind::DeviceNote: return tx::HitSource::Device;
    case tx::ItemKind::Digest: return tx::HitSource::Summary;
    default: return tx::HitSource::Tool;
  }
}
bool opensAsText(tx::ItemKind k) {
  return k == tx::ItemKind::User || k == tx::ItemKind::Assistant || k == tx::ItemKind::DeviceNote ||
         k == tx::ItemKind::Digest || k == tx::ItemKind::Result || k == tx::ItemKind::Call;
}

// limit as read_file takes it: the floor and the cap (ruling 95).
size_t pageLimit(JsonObjectConst a) {
  if (!a["limit"].is<long long>()) return kViewPageMax;
  const long long v = a["limit"].as<long long>();
  return size_t(std::max<long long>((long long)kViewPageFloor, std::min<long long>((long long)kViewPageMax, v)));
}
bool pageOffset(JsonObjectConst a, size_t& off) {
  off = 0;
  if (a["offset"].isNull()) return true;
  if (!a["offset"].is<long long>() || a["offset"].as<long long>() < 0) return false;
  off = size_t(a["offset"].as<long long>());
  return true;
}

// The page of a text and its remainder line; `bodyLen` is the page's own length in the text (the shown
// body may be framed).
std::string page(const std::string& head, const std::string& shown, size_t offset, size_t total, size_t bodyLen) {
  std::string s = head + R::kBytes + "\n" + shown;
  const size_t end = offset + bodyLen;
  if (end < total) s += R::kViewNext + std::to_string(end) + " (" + std::to_string(total - end) + R::kViewMore + ")";
  return s;
}

// Who may read the turn's conversation: the action rules' row for the tool (an approved caller, never
// the LAN), and a person who is not the owner reads only the chat their namespace names. "" when the
// turn may read, else the one line that says why not.
std::string refusalFor(const std::string& tool, const TurnCtx& t) {
  if (!t.who || !tx::chatKeyOk(t.chatKey)) return R::kNotInTurn;
  const bool unattended = t.trigger != Trigger::Owner && t.trigger != Trigger::Console;
  const std::string why = nimbus::orch::actionRefusal(tool, nimbus::orch::actionCaller(*t.who, unattended, t.chatId));
  if (!why.empty()) return why;
  if (t.who->owner || t.who->ns == "chat:" + t.chatId) return std::string();
  return R::kNotInTurn;
}

// E2-CFIX2: the conversations of one chat. /clear moves the chat to "<chat>_c<g>" and keeps every
// earlier one ("<chat>" is 0); search reads them all, newest first, and an earlier one's ids and cursors
// carry its number ("c<g>r<q>", "c<g>:<cursor>"). The turn's own number; false: a key of another form.
bool generationOf(const TurnCtx& t, uint32_t& g) {
  g = 0;
  if (t.chatKey == t.chatId) return true;
  const std::string pre = t.chatId + "_c";
  if (t.chatId.empty() || t.chatKey.compare(0, pre.size(), pre) != 0) return false;
  const std::string n = t.chatKey.substr(pre.size());
  if (n.empty() || n.size() > 9 || n.find_first_not_of("0123456789") != std::string::npos) return false;
  g = uint32_t(std::stoul(n));
  return g > 0;
}
std::string keyOfGeneration(const TurnCtx& t, uint32_t g) {
  return g ? t.chatId + "_c" + std::to_string(g) : t.chatId;
}
// "c<g>" then `sep` at `at`: the number (below the turn's own) and the text after it; false: not that form.
bool earlierRef(const TurnCtx& t, const std::string& s, char sep, uint32_t& g, std::string& rest) {
  uint32_t cur = 0;
  const size_t end = s.find(sep);
  if (s.size() < 3 || s[0] != 'c' || end == std::string::npos || end < 2 || end > 10 || !generationOf(t, cur))
    return false;
  const std::string n = s.substr(1, end - 1);
  if (n.find_first_not_of("0123456789") != std::string::npos) return false;
  g = uint32_t(std::stoul(n));
  rest = s.substr(sep == ':' ? end + 1 : end);
  return g != cur;   // E2-CARD1: a closed one above the turn's own too (a carried one, plain/flash_carry.h)
}

// Lane E2-CARD1 (CUM-1037): the highest closed conversation above the turn's own (`cur` when none). Only the flash
// carry puts one there, at the next numbers in a row, when the card's own conversation is the chat's first one (which
// cannot move: the import runs there); a folder that cannot be listed ends the run.
constexpr uint32_t kAboveProbe = 256;   // as /clear's free-number probe (chat_commands.h kGenerationProbe)
uint32_t closedAbove(nimbus::orch::tx::TxFiles& f, const TurnCtx& t, bool chained, uint32_t cur) {
  uint32_t top = cur;
  if (!chained) return top;
  for (std::vector<std::string> names; top - cur < kAboveProbe && top < UINT32_MAX; names.clear()) {
    if (!f.list(std::string(tx::kTxRoot) + "/" + keyOfGeneration(t, top + 1), names) || names.empty()) break;
    ++top;
  }
  return top;
}

// The conversation a search reads after `g`, newest first: the turn's own (`cur`) and each before it down to the
// first, then the closed ones above it (`top` down); false: the chat's last.
bool nextConversation(uint32_t& g, uint32_t cur, uint32_t top) {
  if (g > cur + 1 || (g > 0 && g <= cur)) return --g, true;
  if (g != 0 || top == cur) return false;
  g = top;
  return true;
}

// One hit's line: its label (a cleared conversation's id starts with 'c'; after a /clear the earlier
// engine's rows are of a cleared conversation too), then its excerpt, framed when outside content.
std::string hitLine(const tx::SearchHit& h, const std::string& when, bool afterClear) {
  const std::string ex = (h.cutBefore ? R::kCutMark : "") + h.excerpt + (h.cutAfter ? R::kCutMark : "");
  const bool old = h.source == tx::HitSource::OldPerson || h.source == tx::HitSource::OldAssistant;
  return label(h.id, when, shownSource(h.source, h.held), h.tool, h.outside, h.id[0] == 'c' || (old && afterClear)) + ": " +
         (h.outside ? framed(ex) : ex) + "\n";
}

// After the hits: the further matches and their dates, how far the reading went, the cursor, or the end.
// `when` names an instant in its own zone.
template <typename When>
std::string restText(const tx::SearchOutcome& o, const When& when) {
  // Round 3: a call that read no stamped line (it went on with the old rows' /clear scan) says only that older rows
  // are unread ("older unread", kSearchBefore's own words), never "searched to" an empty date.
  const std::string readTo =
      o.readFromT ? R::kSearchMore + when(o.readFromT) + R::kSearchBefore : std::string(R::kSearchBefore + 2);
  if (!o.further) return o.complete ? std::string(R::kSearchEnd) : readTo + R::kBeforeEq + o.next;
  std::string text = std::to_string(o.further) + R::kSearchFurther;
  if (o.furtherFromT) text += ", " + when(o.furtherFromT) + R::kSearchTo + when(o.furtherToT);
  if (!o.complete) text += "\n" + readTo;   // the cursor below reaches the older part after these
  return o.next.empty() ? text : text + R::kBeforeEq + o.next;
}

// One conversation's search into the page: its hits (an earlier conversation's ids under `pre`, "c<g>"),
// the card it read, and its rest; its cursor under the same prefix.
void absorb(tx::SearchOutcome& all, tx::SearchOutcome& o, const std::string& pre) {
  for (tx::SearchHit& h : o.hits) {
    if (!pre.empty() && h.id[0] == 'r') h.id = pre + h.id;
    all.hits.push_back(std::move(h));
  }
  all.card.reads += o.card.reads;
  all.card.bytes += o.card.bytes;
  all.card.totalMs += o.card.totalMs;
  all.card.longestMs = std::max(all.card.longestMs, o.card.longestMs);
  all.oldRead = all.oldRead || o.oldRead;
  all.unreadBulk += o.unreadBulk;
  all.held = all.held || o.held;
  all.withheldRead = all.withheldRead || o.withheldRead;   // lane E2-C2
  all.card.gaps += o.card.gaps;
  for (uint8_t i = 0; i < o.gapCount && all.gapCount < tx::kSearchGapsMax; ++i) all.gaps[all.gapCount++] = o.gaps[i];
  all.further = o.further;
  all.furtherFromT = o.furtherFromT;
  all.furtherToT = o.furtherToT;
  all.readFromT = o.readFromT;
  all.readToT = o.readToT;
  all.complete = o.complete;
  all.next = o.next.empty() ? std::string() : (pre.empty() ? o.next : pre + ":" + o.next);
}

// The page is full or the window's card budget is spent: the next call starts at conversation `g`.
bool pageEnds(tx::SearchOutcome& all, uint32_t g, size_t maxHits, const tx::SearchLimits& lim, bool timeSpent) {
  const bool spent = timeSpent || all.card.bytes >= lim.windowBytes || all.card.totalMs >= lim.cardMs;
  if (all.hits.size() < maxHits && !spent) return false;
  all.complete = false;
  all.next = "c" + std::to_string(g) + ":";
  return true;
}

}  // namespace

std::string viewedPhoto(const std::string& toolName, const std::string& text) {
  const size_t pre = sizeof(R::kViewPhoto) - 1, suf = sizeof(R::kViewPhotoShown) - 1;
  if (toolName != kView || text.size() < pre + 2 + suf || text.compare(0, pre, R::kViewPhoto) != 0 ||
      text.compare(text.size() - suf, suf, R::kViewPhotoShown) != 0)
    return std::string();
  const std::string ref = text.substr(pre, text.find_first_of(" :", pre) - pre);   // "p<ref>", then its time or ':'
  return ref.size() > 1 && ref[0] == 'p' ? ref : std::string();
}

namespace {
// G38: memory.edit's arguments checked, then engine 1's handler's answer as it gave it.
nimbus::orch::ToolResult memoryEditCall(const decltype(HistoryDeps::memoryEdit)& edit, JsonObjectConst a,
                                        const nimbus::orch::Principal& who) {
  if (!who.owner || !who.perms().manageTenants) return nimbus::orch::ToolResult::fail(R::kMemOwnerOnly);
  const std::string op = a["op"] | "", id = a["id"] | "", text = a["text"] | "";
  static const char* const kOps[] = {"delete", "pin", "unpin", "replace", "restore", "archive"};
  bool known = false;
  for (const char* o : kOps) known = known || op == o;
  // E2-Z21 (G38): archive lists the cold archive (with text: searches it) and needs no id.
  const bool needsId = op != "archive";
  if (!known || (needsId && id.empty()) || (op == "replace" && text.empty()))
    return nimbus::orch::ToolResult::fail(R::kMemBadArgs);
  std::string out;
  return edit(who, op, id, text, out) ? nimbus::orch::ToolResult::ok(out) : nimbus::orch::ToolResult::fail(out);
}
}  // namespace

void HistoryTools::registerInto(nimbus::orch::ToolRegistry& reg) const {
  // Reached only through answer(): any other route (the LAN, a direct dispatch) has no turn.
  const auto refuse = [](JsonObjectConst, const nimbus::orch::Principal&) {
    return nimbus::orch::ToolResult::fail(R::kNotInTurn);
  };
  if (const auto* d = toolDecl(kSearch)) reg.add("search", d->description, refuse, declSchema(*d, false));
  if (const auto* d = toolDecl(kView)) reg.add("view", d->description, refuse, declSchema(*d, false));
  const auto* m = toolDecl("memory.edit");
  if (!m || !d_.memoryEdit) return;
  const auto edit = d_.memoryEdit;
  reg.add("memory.edit", m->description, [edit](JsonObjectConst a, const nimbus::orch::Principal& who) {
    return memoryEditCall(edit, a, who);
  }, declSchema(*m, false));
  reg.setAdminOnly("memory.edit");
}

bool HistoryTools::answer(const ToolCall& call, const TurnCtx& turn, ToolOutput& out) {
  if (call.name != kSearch && call.name != kView) return false;
  card_ = tx::ReadStats{};
  ArduinoJson::JsonDocument args;
  (void)deserializeJson(args, call.argsJson, ArduinoJson::DeserializationOption::NestingLimit(8));
  const JsonObjectConst a = args.as<JsonObjectConst>();
  const std::string why = d_.files ? refusalFor(call.name, turn) : std::string(R::kNotInTurn);
  if (!why.empty()) out = fail(why);
  else out = call.name == kSearch ? search(call, turn, a) : view(call, turn, a);
  out.id = call.id;
  out.name = call.name;
  return true;
}

tx::OldRows* HistoryTools::oldFor(const TurnCtx& turn) const {
  // A chat's first conversation (its own key) holds what the import left behind; a later one reads
  // them as part of that cleared conversation (E2-CFIX2).
  uint32_t g = 0;
  if (!d_.oldRows || !generationOf(turn, g)) return nullptr;
  return d_.oldRows(turn.chatId);
}

// The history query of a search call; false: an argument is not valid.
bool HistoryTools::askOf(const TurnCtx& turn, JsonObjectConst a, tx::SearchAsk& ask) const {
  ask.query = str(a, "query");
  ask.before = str(a, "before");
  uint32_t g = 0;
  std::string inner;   // an earlier conversation's cursor is checked without its "c<g>:" (E2-CFIX2)
  const std::string own = earlier(turn, ask.before, ':', g, inner) ? inner : ask.before;
  ask.openTurn = turn.turn;
  const int16_t zone = tz(turn.startedAt);
  const std::string from = str(a, "from"), to = str(a, "to");
  if (!from.empty() && !parseLocal(from, false, zone, ask.fromT)) return false;
  if (!to.empty() && !parseLocal(to, true, zone, ask.toT)) return false;
  return tx::cursorOk(own) && !(ask.fromT && ask.toT && ask.fromT > ask.toT);
}

// Lane E2-Z73 (PC-0577): a span of the earlier engine's rows the card would not give back, named by the rows read
// around it, from existing literals only: "<when> to <when> (earlier engine) results unreadable" ("..." for a side
// with no row read). The hits found around it stand.
std::string HistoryTools::gapLine(const tx::SearchOutcome::Gap& g) const {
  std::string s = g.fromT ? hourOf(g.fromT, tz(g.fromT)) : std::string(R::kCutMark);   // hour stamps
  s += R::kSearchTo;
  s += g.toT ? hourOf(g.toT, tz(g.toT)) : std::string(R::kCutMark);
  s += R::kSrcEarlier;
  s += R::kSearchUnread;
  s += '\n';
  return s;
}

// The hits, best first, then the rest: how many more matches the window holds and their dates, or
// how far the reading went and that older parts were not read, with the cursor; or that it reached
// the start of the range.
// `afterClear`: the turn runs after a /clear, so the earlier engine's rows are of a cleared conversation.
std::string HistoryTools::answerText(const tx::SearchOutcome& o, const tx::Status& st, bool afterClear) const {
  std::string text;
  if (!st.ok()) return R::kCardStopped + o.next;   // nothing above it claims absence (ruling 116)
  for (const tx::SearchHit& h : o.hits) {
    const int16_t zone = h.hasTz ? h.tzMinutes : tz(h.t);
    text += hitLine(h, h.hourOnly ? hourOf(h.t, zone) : whenOf(h.t, zone), afterClear);
  }
  // E2-Z75 (PC-0578): a continued window that waits on the earlier engine's /clear scan returns nothing and its own
  // cursor: no "no match" (its matches are not known yet), only that older rows are unread.
  if (o.held && o.hits.empty()) return std::string(R::kSearchBefore + 2) + R::kBeforeEq + o.next;
  if (o.hits.empty()) text += std::string(R::kSearchNone) + "\n";
  if (o.unreadBulk) text += std::to_string(o.unreadBulk) + R::kSearchUnread + "\n";
  for (uint8_t i = 0; i < o.gapCount; ++i) text += gapLine(o.gaps[i]);   // one line a span (round 3)
  return text + restText(o, [this](uint64_t t) { return whenOf(t, tz(t)); });
}

// Lane E2-C2 (ruling 158 A1): a connector's stored answer (its provider `cp`) this turn's head may not get.
bool HistoryTools::connectorHeld(const std::string& cp, const TurnCtx& turn) const {
  return !cp.empty() && !(d_.connectorShown && d_.connectorShown(cp, turn));
}

// Lane E2-C2 round 3: one fixed line, the same whatever the query, when the range read held a connector's answer this
// turn's head may not get (never searched).
// E2-C2: the provider whose connector's answer the hits show, which holds the turn's fail-over; of two marks the tighter one,
// a provider's own (E2-MCT1).
static std::string shownFrom(const std::vector<tx::SearchHit>& hits) {
  std::string cp;
  for (const tx::SearchHit& h : hits)
    if (!h.cp.empty() && !tx::ranThere(cp)) cp = h.cp;
  return cp;
}

// view's answer in place of one: another provider's connector gave it (E2-MCT1), or connector_call did and this read was
// not made (lane E2-C8, ruling 188).
static std::string heldLine(const std::string& cp) {
  if (tx::ranThere(cp)) return R::kRanElsewhere;
  return std::string(R::kConnNot) + R::kConnConsent + R::kConnNotMade;
}

// Lane E2-MCT1: the owner's switch opens connector_call's answers only, so where no such answer was held, only one another
// provider's connector gave, the line has its own words.
std::string HistoryTools::withheldLine(bool held) const {
  return held ? "\n" + std::string(R::kSrcConnHeld) + (heldOwn_ ? R::kConnConsent : R::kRanElsewhere) + "]" : std::string();
}


ToolOutput HistoryTools::search(const ToolCall&, const TurnCtx& turn, JsonObjectConst a) {
  const std::string query = str(a, "query");
  if (tx::queryWords(query).empty()) return fail(R::kSearchNoWords);
  const std::string scope = str(a, "scope");
  if (scope == kNotes) return searchNotes(turn, a, query);
  if (scope == kFiles && d_.fileSearch) return searchFiles(turn, a, query);
  if (scope == kMemories && d_.memories) return searchMemories(turn, query);
  tx::SearchAsk ask;
  if ((!scope.empty() && scope != kHistory) || !askOf(turn, a, ask)) return fail(R::kSearchBadArgs);
  uint32_t g = 0;
  const bool chained = generationOf(turn, g);
  std::string inner;
  if (earlier(turn, ask.before, ':', g, inner)) ask.before = inner;
  tx::SearchOutcome o;
  heldOwn_ = false;
  const uint32_t t0 = nowMs();
  tx::Status st = searchFrom(turn, chained, g, ask, o, d_.limits.wallMs);
  st = readOn(turn, chained, ask, t0, o, st);
  card_ = o.card;
  ToolOutput out = ok(answerText(o, st, turn.chatKey != turn.chatId) + withheldLine(o.withheldRead));
  out.connector = shownFrom(o.hits);
  out.isError = !st.ok() && o.hits.empty();
  // An excerpt of outside content is outside content.
  out.outside = std::any_of(o.hits.begin(), o.hits.end(), [](const tx::SearchHit& h) { return h.outside; });
  logCall(turn, card_, out.text.size(),
          CallLog{kSearch, o.oldRead ? "history+old" : kHistory, o.hits.size(), !o.next.empty(), tx::errSlug(st.err)});
  return out;
}

namespace {
// Lane E2-SRCH3: one more window `o` of a call that reads on, into the call's outcome `all`: the card it read, its
// unreadable spans and unread payloads added; the dates read widened; its hits, rest and cursor taken.
void readOnInto(tx::SearchOutcome& all, tx::SearchOutcome& o) {
  tx::ReadStats card = all.card;
  card.reads += o.card.reads;
  card.bytes += o.card.bytes;
  card.totalMs += o.card.totalMs;
  card.longestMs = std::max(card.longestMs, o.card.longestMs);
  card.gaps += o.card.gaps;
  const uint64_t fromT = all.readFromT && (!o.readFromT || all.readFromT < o.readFromT) ? all.readFromT : o.readFromT;
  const uint64_t toT = std::max(all.readToT, o.readToT);
  const bool oldRead = all.oldRead || o.oldRead, withheld = all.withheldRead || o.withheldRead;
  const uint32_t unreadBulk = all.unreadBulk + o.unreadBulk;
  all = std::move(o);
  all.card = card;
  all.readFromT = fromT;
  all.readToT = toT;
  all.oldRead = oldRead;
  all.withheldRead = withheld;
  all.unreadBulk = unreadBulk;
}
// The call has its answer: a failure, a hit, the start reached, an unreadable span named, or its total spent.
bool readOnEnds(const tx::SearchOutcome& all, const tx::Status& st, uint32_t spent, uint32_t totalMs) {
  return !st.ok() || !all.hits.empty() || all.next.empty() || all.gapCount || spent >= totalMs;
}
// What is left of a window's wall after `spent` (at least 1 ms); 0: no wall.
uint32_t wallLeft(uint32_t wallMs, uint32_t spent) {
  return wallMs ? std::max<uint32_t>(1, wallMs - std::min(wallMs, spent)) : 0;
}
}  // namespace

bool HistoryTools::earlier(const TurnCtx& turn, const std::string& s, char sep, uint32_t& g, std::string& rest) const {
  uint32_t cur = 0, n = 0;
  std::string after;
  if (!earlierRef(turn, s, sep, n, after) || !generationOf(turn, cur)) return false;
  if (n > cur && n > closedAbove(*d_.files, turn, true, cur)) return false;   // review F6: never walked up to
  g = n;
  rest = after;
  return true;
}

// The conversation and its own cursor a cursor handed out names (an earlier one's "c<g>:" taken off); false: not one
// this tool hands out.
bool HistoryTools::cursorAt(const TurnCtx& turn, bool chained, const std::string& cursor, uint32_t& g,
                            std::string& own) const {
  g = 0;
  if (chained) (void)generationOf(turn, g);
  std::string inner;
  own = earlier(turn, cursor, ':', g, inner) ? inner : cursor;
  return tx::cursorOk(own);
}

// Lane E2-SRCH3: a history search that has found nothing and has more to read reads on by itself (the model did not
// page on after "no match" with a cursor, and a fact 18 days back went unanswered on the classic): window after
// window from the cursor, each within the per-window wall and paced between them, until a window finds something,
// the range is read to its start, or the call's total (SearchLimits::totalMs, from `t0`) has passed. It stops at an
// unreadable span too (the answer names every span it met) and on a window that read nothing. The answer the model
// reads is the last window's, over everything the call read: its hits, or "searched to the start", or how far it
// went with the cursor, in the words the tool always uses.
tx::Status HistoryTools::readOn(const TurnCtx& turn, bool chained, tx::SearchAsk ask, uint32_t t0,
                                tx::SearchOutcome& all, tx::Status st) {
  if (!d_.limits.totalMs || !d_.limits.wallMs || !d_.nowMs) return st;
  for (;;) {
    const uint32_t spent = d_.nowMs() - t0;
    uint32_t g = 0;
    if (readOnEnds(all, st, spent, d_.limits.totalMs) || !cursorAt(turn, chained, all.next, g, ask.before)) return st;
    if (d_.pace) d_.pace();   // between windows too: the tasks below this one finish what they hold
    tx::SearchOutcome o;
    st = searchFrom(turn, chained, g, ask, o, std::min(d_.limits.wallMs, d_.limits.totalMs - spent));
    // Progress is what the window read, never its cursor alone: a window that spends its wall on the /clear catch-up
    // (the memo moves) hands back the cursor it was given (review search-1).
    const bool moved = o.card.reads > 0 || o.next != all.next || !o.hits.empty();
    readOnInto(all, o);
    if (!moved) return st;
  }
}

// The history scope from conversation `g` (with `ask.before` its own cursor) to the chat's first one,
// newest first, then the closed ones above the turn's own (E2-CARD1, nextConversation): each conversation's hits
// fill the page in turn; a page that stops inside a conversation
// or between two hands a cursor that names where (E2-CFIX2). `chained` false: the turn's key alone.
tx::Status HistoryTools::searchFrom(const TurnCtx& turn, bool chained, uint32_t g, tx::SearchAsk ask,
                                    tx::SearchOutcome& all, uint32_t wallMs) {
  uint32_t cur = 0;
  if (chained) (void)generationOf(turn, cur);
  const uint32_t top = closedAbove(*d_.files, turn, chained, cur);
  const size_t maxHits = d_.limits.maxHits;
  all = tx::SearchOutcome{};
  // Closing round (review claim 6): one wall budget for the whole call, however many conversations it goes through.
  const uint32_t t0 = d_.nowMs ? d_.nowMs() : 0;
  const auto spentMs = [&] { return d_.nowMs ? d_.nowMs() - t0 : 0u; };
  for (;;) {
    const bool own = !chained || g == cur;
    tx::SearchDeps sd = depsFor(turn, own, g, maxHits - all.hits.size(), wallLeft(wallMs, spentMs()));
    if (!own) sd.idPrefix = "c" + std::to_string(g);   // E2-Z59 (ruling 144): its summary matched and cut as shown
    if (!own) ask.openTurn = 0;   // the open turn is the new conversation's
    tx::SearchOutcome o;
    const tx::Status st = tx::search(sd, ask, o);
    keepRecord(sd);
    absorb(all, o, own ? std::string() : "c" + std::to_string(g));
    if (!st.ok() || !o.next.empty() || !chained || !nextConversation(g, cur, top)) return st;
    ask.before.clear();
    if (pageEnds(all, g, maxHits, d_.limits, wallMs && spentMs() >= wallMs)) return st;
  }
}

// Lane E2-Z75 (rulings 156 and 157): the search's read reached the chat's newest row and the record needs writing
// (see tx::Scan::clearScan): it is written; a refused write is tried again after the next call (the memo knows).
void HistoryTools::keepRecord(tx::SearchDeps& sd) {
  if (!sd.clears || !sd.clears->dirty || !d_.files) return;
  tx::ClearMemo& m = *sd.clears;
  if (!tx::writeOldRecord(*d_.files, sd.chatKey, tx::OldRecord{m.bnd, m.lastClear, m.unseen, m.seen}).ok()) return;
  m.dirty = m.changed = false;
  m.rows = 0;
}

// One conversation's search deps: what is left of the call's budget (closing round) and its memos.
tx::SearchDeps HistoryTools::depsFor(const TurnCtx& turn, bool own, uint32_t g, size_t hitsLeft, uint32_t wallMs) {
  tx::SearchDeps sd;
  sd.files = d_.files;
  sd.chatKey = own ? turn.chatKey : keyOfGeneration(turn, g);
  sd.old = sd.chatKey == turn.chatId ? oldFor(turn) : nullptr;   // the first conversation's
  sd.nowMs = d_.nowMs;
  sd.limits = d_.limits;
  sd.limits.maxHits = hitsLeft;
  sd.limits.wallMs = wallMs;   // what is left of this window's wall (closing round); 0: none
  sd.pace = d_.pace;
  if (sd.old) {   // round 3: a slot only for the conversation with old rows (the only one that uses it)
    Memos& memo = memosFor(sd.chatKey);   // E2-Z72: the mirrored rows and the /clear rows, read once then appended
    sd.mirror = &memo.mirror;
    sd.clears = &memo.clears;
  }
  sd.itemOutside = storedOutside;
  sd.unsearched = texts::device_notes::kClosedHere;
  sd.oldText = oldRowText;
  // E2-C2 round 3: the deps live only inside this call, while `turn` does: no copy of the turn is kept.
  sd.withheld = [this, t = &turn](const tx::Item& it) {
    const bool held = connectorHeld(it.cp, *t);
    heldOwn_ = heldOwn_ || (held && !tx::ranThere(it.cp));
    return held;
  };
  return sd;
}

HistoryTools::Memos& HistoryTools::memosFor(const std::string& chatKey) {
  for (Memos& m : memos_)
    if (m.mirror.chatKey == chatKey) return m;
  Memos& m = memos_[memoNext_];
  memoNext_ = uint8_t((memoNext_ + 1) % 2);
  m.mirror.read.clear();
  m.clears = tx::ClearMemo{};
  m.mirror.chatKey = chatKey;
  return m;
}

ToolOutput HistoryTools::searchNotes(const TurnCtx& turn, JsonObjectConst a, const std::string& query) {
  const std::string before = str(a, "before");
  size_t start = 0;
  if (!before.empty()) {
    if (before.size() < 2 || before[0] != 'n' || before.find_first_not_of("0123456789", 1) != std::string::npos ||
        before.size() > 8)
      return fail(R::kSearchBadArgs);
    start = size_t(std::stoul(before.substr(1)));
  }
  std::vector<nimbus::orch::notes::Note> notes;
  if (d_.notes && !d_.notes(*turn.who, notes)) return fail(R::kCardStopped + before);
  const std::vector<std::string> words = tx::queryWords(query);
  std::string text;
  size_t shown = 0, i = start;
  for (; i < notes.size() && shown < kNotesPerPage; ++i) {
    const std::string line = nimbus::orch::notes::formatLine(notes[i]);
    if (!tx::matchesAll(line, words)) continue;
    text += R::kSrcNote + line + "\n";
    ++shown;
  }
  if (!shown) text += std::string(R::kSearchNone) + "\n";
  size_t rest = 0;
  for (size_t j = i; j < notes.size(); ++j) rest += tx::matchesAll(nimbus::orch::notes::formatLine(notes[j]), words);
  const bool more = rest > 0;
  text += more ? std::to_string(rest) + R::kSearchFurther + R::kBeforeEq + "n" + std::to_string(i)
               : std::string(R::kSearchEnd);
  logCall(turn, card_, text.size(), CallLog{kSearch, kNotes, shown, more, "ok"});
  return ok(std::move(text));
}

// Scope files (lane E2-P-MEM): engine 1's files.search scan and rank (FileSearch), eight files a page in
// the form of the other scopes, a file of outside content framed; then the cursor, or how far the scan
// read (the newest files first), or that it read them all.
// G95 (E2-Z8): the files search, in one project when the call names one (engine 1's files.search project).
bool HistoryTools::filesFound(const TurnCtx& turn, const std::string& project, const std::string& query,
                              FileSearch& found) const {
  if (!project.empty() && d_.fileSearchIn) return d_.fileSearchIn(*turn.who, query, project, found);
  return d_.fileSearch(*turn.who, query, found);
}

namespace {
// "f<n>", the hits already shown ("" = none of them).
bool fileCursor(const std::string& before, size_t& start) {
  if (before.empty()) return true;
  if (before.size() < 2 || before.size() > 8 || before[0] != 'f' || before.find_first_not_of("0123456789", 1) != std::string::npos)
    return false;
  start = size_t(std::stoul(before.substr(1)));
  return true;
}
// Lane E2-SAY1: the files the scan could not search, the first of them by name.
std::string notRead(const FileSearch& found) {
  if (!found.unread) return std::string();
  const size_t more = found.unread - std::min(found.unread, nimbus::orch::kFileSearchNamed);
  return R::kSearchNotRead + found.unreadNames + (more ? " +" + std::to_string(more) : std::string());
}
}  // namespace

ToolOutput HistoryTools::searchFiles(const TurnCtx& turn, JsonObjectConst a, const std::string& query) {
  const std::string before = str(a, "before");
  size_t start = 0;
  if (!fileCursor(before, start)) return fail(R::kSearchBadArgs);
  FileSearch found;
  if (!filesFound(turn, str(a, "project"), query, found)) return fail(R::kCardStopped + before);
  std::string text;
  bool outside = false;
  size_t i = start;
  for (; i < found.hits.size() && i < start + kFilesPerPage; ++i) {
    const FileHit& h = found.hits[i];
    const std::string ex = R::kCutMark + h.excerpt + R::kCutMark;
    const bool from = h.outside || outsideFolder(h.path);
    text += R::kSrcFile + h.path + ": " + (from ? framed(ex) : ex) + "\n";
    outside = outside || from;
  }
  if (i == start) text += std::string(R::kSearchNone) + "\n";
  const size_t rest = found.hits.size() > i ? found.hits.size() - i : 0;
  if (rest) text += std::to_string(rest) + R::kSearchFurther + R::kBeforeEq + "f" + std::to_string(i);
  else if (found.scanned < found.candidates)
    text += R::kSearchMore + whenOf(found.oldestT, tz(found.oldestT)) + R::kSearchBefore;
  else text += R::kSearchEnd;
  text += notRead(found);
  logCall(turn, card_, text.size(), CallLog{kSearch, kFiles, i - start, rest > 0, "ok"});
  ToolOutput out = ok(std::move(text));
  out.outside = outside;   // an excerpt of outside content is outside content
  return out;
}

// Scope memories (lane E2-P-MEM): engine 1's memory.search answer, whole and read only.
ToolOutput HistoryTools::searchMemories(const TurnCtx& turn, const std::string& query) {
  nimbus::orch::ToolResult r = d_.memories(*turn.who, query);
  std::string& text = r.success ? r.output : r.error;
  logCall(turn, card_, text.size(), CallLog{kSearch, kMemories, r.success ? size_t(1) : size_t(0), false, r.success ? "ok" : "fail"});
  ToolOutput out = r.success ? ok(std::move(text)) : fail(text);
  out.account = r.code == nimbus::orch::kToolCodeAccount;
  if (out.account) out.others = std::move(r.success ? r.error : r.output);
  return out;
}

ToolOutput HistoryTools::view(const ToolCall&, const TurnCtx& turn, JsonObjectConst a) {
  const std::string id = str(a, "id");
  size_t offset = 0;
  if (id.size() < 2 || !pageOffset(a, offset)) return fail(R::kViewBadId);
  const size_t limit = pageLimit(a);
  if (id[0] == 'p') return viewPhoto(turn, id);
  const std::string digits = id.substr(1);
  const bool num = digits.size() <= 19 && digits.find_first_not_of("0123456789") == std::string::npos;
  if (id[0] == 'r' && num) return viewItem(turn, std::stoull(digits), offset, limit);
  if (id[0] == 'm' && tx::rowIdNumber(id)) return viewOld(turn, tx::rowIdNumber(id), offset, limit);
  uint32_t g = 0;
  std::string rest;
  if (earlier(turn, id, 'r', g, rest) && rest.size() > 1 && rest.size() <= 20 &&
      rest.find_first_not_of("0123456789", 1) == std::string::npos) {
    TurnCtx earlier = turn;
    earlier.chatKey = keyOfGeneration(turn, g);
    return viewItem(earlier, std::stoull(rest.substr(1)), offset, limit, "c" + std::to_string(g));
  }
  return fail(R::kViewBadId);
}

namespace {
// E2-Z59 (ruling 144): a closed conversation's summary is paged from its text as shown (the whole text prefixed
// first, then the page is cut from it).
// Round five: the page never opens or ends inside a prefixed id ("c0r52"): its start backs off to the id's start,
// and an id its end would cut is left to the next page.
void showClosedSummary(tx::Item& it, const std::string& cleared, tx::TextPage& page) {
  if (cleared.empty() || it.kind != tx::ItemKind::Digest) return;
  it.x = tx::spanIdsPrefixed(it.x, cleared);
  page.offset = tx::shownIdStart(it.x, page.offset, cleared);
  const size_t end = tx::shownIdStart(it.x, page.offset + page.limit, cleared);
  if (end > page.offset) page.limit = end - page.offset;
}
// E2-Z59: why an id opens nothing: its words left the tier (a live conversation's summary keeps what it said; a
// closed one may have no summary); its stored words cannot be read (a torn segment sits before the first readable
// one: it may have left or sit there, round five); else not in this conversation.
std::string notFoundLine(tx::ItemGone gone, bool live) {
  if (gone == tx::ItemGone::Unreadable) return R::kViewUnreadable;
  if (gone != tx::ItemGone::Left) return R::kViewNoItem;
  std::string line = R::kViewLeft;
  if (live) line += R::kViewLeftKept;
  return line;
}
}  // namespace

namespace {
// An assistant text is outside when its turn holds outside content (the rest keep their stored class).
tx::Status assistantOutside(tx::TxFiles& files, const TurnCtx& turn, const tx::Item& it, bool& outside) {
  if (outside || it.kind != tx::ItemKind::Assistant) return tx::Status::success();
  return tx::turnHoldsOutside(files, turn.chatKey, it.turn, storedOutside, outside);
}
}  // namespace

namespace {
// An owner message may be an earlier-engine row's (Item::m).
std::string shownText(const tx::Item& it, const std::string& body) { return it.m ? oldRowText(body) : body; }
}  // namespace

ToolOutput HistoryTools::viewItem(const TurnCtx& turn, uint64_t q, size_t offset, size_t limit,
                                  const std::string& cleared) {
  tx::ReadOnlyCounted files(*d_.files, d_.nowMs, card_);
  tx::Item it;
  tx::ItemGone gone = tx::ItemGone::No;   // E2-Z59: why a stored id opens nothing (a true line for each case)
  tx::Status st = q ? tx::findItem(files, turn.chatKey, q, it, &gone) : tx::Status::fail(tx::Err::NotFound, "view");
  if (st.err == tx::Err::NotFound || (st.ok() && !opensAsText(it.kind)))
    return fail(notFoundLine(st.ok() ? tx::ItemGone::No : gone, cleared.empty()));
  std::string body;
  size_t total = 0;
  tx::TextPage pg{offset, limit};
  if (st.ok()) {
    if (it.kind != tx::ItemKind::Result) it.cp.clear();   // E2-MCT1: a call and its arguments are read by any model
    if (connectorHeld(it.cp, turn)) return fail(heldLine(it.cp));   // E2-C2 (ruling 158 A1): this head may not get it
    showClosedSummary(it, cleared, pg);
  }
  offset = pg.offset;
  if (st.ok()) st = tx::itemText(files, turn.chatKey, it, pg, body, total);
  if (st.err == tx::Err::NotFound) return fail(R::kViewGone);
  // Outside when stored, whatever page is asked: the item's own class, or an assistant text of a turn
  // that holds outside content.
  bool outside = storedOutside(it);
  if (st.ok()) st = assistantOutside(files, turn, it, outside);
  if (!st.ok()) return fail(std::string(R::kCardStopped));
  const std::string when = whenOf(it.t, it.kind == tx::ItemKind::User ? it.tzMinutes : tz(it.t));
  const std::string id = cleared + "r" + std::to_string(q);
  const std::string shown = shownText(it, body);
  ToolOutput out = ok(page(label(id, when, sourceOfItem(it.kind), it.n, outside, !cleared.empty()) + " " +
                               std::to_string(total),
                           outside ? framed(shown) : shown, offset, total, body.size()));
  out.outside = outside;   // outside content keeps its class when it comes back
  out.connector = it.cp;   // E2-C2: shown again, it holds the turn's fail-over as a fresh answer does
  logCall(turn, card_, out.text.size(), CallLog{kView, id, 1, offset + body.size() < total, "ok"});
  return out;
}

namespace {
// An earlier-engine row by id (the forward read, which reaches the cold region too); `found` false: none.
tx::Status rowById(tx::OldRows& old, uint64_t id, tx::DayRow& out, bool& found, tx::ReadStats& stats) {
  std::vector<tx::DayRow> rows;
  bool end = false;
  const tx::Status st = old.read(id - 1, 0, 1, rows, end, stats);
  found = st.ok() && !rows.empty() && rows[0].id == id;
  if (found) out = rows[0];
  return st;
}
// A /clear row (ev:clear) after `id`: the person cleared that row.
tx::Status clearedAfter(tx::OldRows& old, uint64_t id, bool& cleared, tx::ReadStats& stats) {
  cleared = false;
  std::vector<tx::DayRow> rows;
  bool end = false;
  tx::Status st;
  const uint64_t bytes0 = stats.bytes;
  for (uint64_t after = id; st.ok() && !end && !cleared;) {
    rows.clear();
    st = old.read(after, 0, tx::kOldPageRows, rows, end, stats);
    for (const tx::DayRow& n : rows) cleared = cleared || n.clearBoundary;
    if (rows.empty()) break;
    if (rows.back().id <= after || stats.bytes - bytes0 > tx::kSearchWindowBytes || stats.totalMs > tx::kSearchCardMs)
      return tx::Status::fail(tx::Err::Io, "plain::clearedAfter.bound");   // not read through: never "not cleared"
    after = rows.back().id;
  }
  return st;
}
}  // namespace

// An earlier-engine row of this chat by id, and none from before the chat's newest earlier-engine
// /clear: a row tagged ev:clear after it means the person cleared it.
ToolOutput HistoryTools::viewOld(const TurnCtx& turn, uint64_t row, size_t offset, size_t limit) {
  tx::OldRows* old = oldFor(turn);
  if (!old) return fail(R::kViewNoItem);
  tx::DayRow r;
  bool found = false, cleared = false;
  tx::Status st = rowById(*old, row, r, found, card_);
  r.text = oldRowText(r.text);
  if (st.ok() && found) st = clearedAfter(*old, row, cleared, card_);
  if (!st.ok()) return fail(std::string(R::kCardStopped));
  const bool conversation = r.role == tx::RowRole::Owner || r.role == tx::RowRole::Assistant;
  if (!found || cleared || r.ours || !conversation) return fail(R::kViewNoItem);
  const bool outside = r.role == tx::RowRole::Assistant || r.photo ||   // its class is not known: fail closed
                       inputOutside(Trigger::Owner, r.text, {});        // a forwarded message (E2-SML2 Y2)
  const tx::HitSource src = r.role == tx::RowRole::Owner ? tx::HitSource::OldPerson : tx::HitSource::OldAssistant;
  const std::string body = offset < r.text.size() ? r.text.substr(offset, limit) : std::string();
  const bool afterClear = turn.chatKey != turn.chatId;   // the rows belong to the chat's first conversation
  const std::string head = label(tx::rowIdString(row), hourOf(r.t, tz(r.t)), shownSource(src, r.held), "", outside, afterClear) + " " +
                           std::to_string(r.text.size());
  ToolOutput out = ok(page(head, outside ? framed(body) : body, offset, r.text.size(), body.size()));
  out.outside = outside;
  logCall(turn, card_, out.text.size(), CallLog{kView, tx::rowIdString(row), 1, offset + body.size() < r.text.size(), "ok"});
  return out;
}

namespace {
// Lane E2-MOV1: the newest row of one photo among the earlier engine's rows, read oldest first, that no /clear follows.
struct OldPhoto {
  std::string hash;   // the content hash of its file
  tx::DayRow row;
  bool found = false;
  void page(std::vector<tx::DayRow>& rows) {
    for (tx::DayRow& r : rows) {
      const bool same = r.photo && !r.ours && r.photoFile == hash;
      found = !r.clearBoundary && (found || same);
      if (same) row = std::move(r);
    }
  }
};
bool budgetSpent(const tx::ReadStats& now, const tx::ReadStats& was) {
  return now.bytes - was.bytes > tx::kSearchWindowBytes || now.totalMs - was.totalMs > tx::kSearchCardMs;
}
bool scanStopped(const tx::Status& st) {
  return st.err == tx::Err::TooLarge && std::string(st.where) == "tx::findPhoto.budget";
}
}  // namespace

// A photo the earlier engine was sent in this conversation is a row of its own that names its file. The row decides, never
// a label in a text: a person can type one. Only rows after the chat's last /clear count: with the chat's record the
// reading starts there and goes on past what the record knows; without it, from the first row.
tx::Status HistoryTools::oldPhoto(const TurnCtx& turn, const std::string& hash, std::string& when, bool& found) {
  tx::OldRows* old = turn.chatKey == turn.chatId ? oldFor(turn) : nullptr;   // the first conversation holds them
  if (!old) return tx::Status::success();
  tx::OldRecord rec;
  if (!tx::readOldRecord(*d_.files, turn.chatKey, rec) || rec.unseen) rec = tx::OldRecord{};
  OldPhoto photo;
  photo.hash = hash;
  const tx::ReadStats was = card_;
  std::vector<tx::DayRow> rows;
  bool end = false;
  for (uint64_t after = rec.clr; !end;) {
    rows.clear();
    const tx::Status st = old->read(after, 0, tx::kOldPageRows, rows, end, card_);
    if (!st.ok()) return st;
    if (rows.empty()) break;
    const uint64_t last = rows.back().id;
    if (last <= after || budgetSpent(card_, was))
      return tx::Status::fail(tx::Err::Io, "plain::oldPhoto.bound");   // not read through: never "not cleared"
    photo.page(rows);
    after = photo.found ? std::max(last, rec.seen) : last;
    if (d_.pace) d_.pace();
  }
  found = photo.found;
  if (found) when = hourOf(photo.row.t, tz(photo.row.t));
  return tx::Status::success();
}

// The photo `ref` of this conversation: when it was sent. scanStopped: how far back the reading went is in `scan`.
// Its note: its reading, where a later turn's line shows only the start of it (lane E2-SAY1).
tx::Status HistoryTools::photoSent(const TurnCtx& turn, const std::string& ref, SentPhoto& p, tx::PhotoScan& scan) {
  tx::ReadOnlyCounted files(*d_.files, d_.nowMs, card_);
  tx::Item owner;
  scan.nowMs = d_.nowMs;
  const tx::Status st = tx::findPhoto(files, turn.chatKey, ref, owner, p.found, scan);
  if (p.found) p.when = whenOf(owner.t, owner.tzMinutes);
  for (tx::Part& part : owner.parts)
    if (part.ref == ref && part.note.size() > tx::kPhotoNoteMax) p.note = "\n" + tx::photoNoteShown(part.note, true);
  p.outside = !p.note.empty() && storedOutside(owner);
  if (p.found || (!st.ok() && !scanStopped(st))) return st;
  const tx::Status old = oldPhoto(turn, ref.substr(1), p.when, p.found);
  return p.found || st.ok() ? old : st;
}

ToolOutput HistoryTools::viewPhoto(const TurnCtx& turn, const std::string& ref) {
  if (ref.size() > 17 || ref.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyz", 1) != std::string::npos)
    return fail(R::kViewBadId);
  SentPhoto p;
  tx::PhotoScan scan;
  const tx::Status st = photoSent(turn, ref, p, scan);
  if (scanStopped(st))   // the true reason
    return fail(R::kViewPhoto + ref + " " + R::kSearchMore + whenOf(scan.readFromT, tz(scan.readFromT)) +
                R::kSearchBefore);
  if (!st.ok()) return fail(std::string(R::kCardStopped));
  if (!p.found) return fail(R::kViewNoItem);
  const std::string head = R::kViewPhoto + ref + (p.when.empty() ? std::string() : " " + p.when) + p.note;
  const bool shown = d_.photoReadable && d_.photoReadable(ref);
  logCall(turn, card_, head.size(), CallLog{kView, ref, shown ? size_t(1) : size_t(0), false, shown ? "ok" : "unread"});
  ToolOutput out = shown ? ok(head + R::kViewPhotoShown) : fail(head + R::kViewPhotoUnread);
  out.outside = p.outside;
  return out;
}

}  // namespace plain
}  // namespace agent
