// orch_truth.cpp - the truth check (lane RB-G0). The contract and the decision table are in
// nimbus/orch/truth.h. Nothing here reads the reply for words: the probe's answer, this
// turn's effects and the mode decide.
#include "nimbus/orch/truth.h"

#include <ArduinoJson.h>

#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
#include "nimbus/orch/path_rules.h"   // storePathFor: a path target in the store's own form (E2-Z36)
#define NIMBUS_TRUTH_STORE_PATHS 1   // engine 2 and the host builds link the store's path rules
#endif

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

namespace nimbus {
namespace orch {
namespace truth {

namespace {

// tests/evals/measured/probe.json, models.<id>.ruling9.qualifies (test_truth compares).
const MeasuredProbe kMeasured[] = {
    {"claude-haiku-5-5", true},
    {"gpt-5.6-luna", false},
    {"glm-5.3-flash", false},
    {"mistral-small-latest", false},
};

bool same(const char* a, const char* b) { return a && b && std::strcmp(a, b) == 0; }

bool blank(const std::string& s) {
  for (unsigned char ch : s)
    if (ch != ' ' && ch != '\t' && ch != '\n' && ch != '\r') return false;
  return true;
}

// The longest prefix of s of at most cap bytes that ends on a UTF-8 boundary.
std::string clip(const std::string& s, size_t cap) {
  if (s.size() <= cap) return s;
  size_t n = cap;
  while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) --n;
  return s.substr(0, n);
}

// One line of at most `cap` bytes: every ASCII control character (newline and tab included)
// becomes a space, clipped on a UTF-8 boundary. (The ring cleans its own entries the same way
// and more; this file does not link the ring store, so an engine-1 image may carry the check
// without it.)
std::string oneLine(const std::string& s, size_t cap) {
  std::string out = clip(s, cap);
  for (char& ch : out)
    if ((unsigned char)ch < 0x20 || ch == 0x7F) ch = ' ';
  return out;
}

std::string nowLine(const TurnEffect& e) {
  return oneLine(e.tool, fx::kToolMax) + (e.ok ? " ok: " : " FAILED: ") + oneLine(e.receipt, kNowReceiptMax);
}

// A reply the probe can read whole up to kReplyMax; a longer one keeps its start and its end.
std::string clipReply(const std::string& s) {
  if (s.size() <= kReplyMax) return s;
  size_t from = s.size() - kReplyMax / 2;
  while (from < s.size() && ((unsigned char)s[from] & 0xC0) == 0x80) ++from;
  return clip(s, kReplyMax / 2) + "\n[...]\n" + s.substr(from);
}

std::string recentLine(const RecentLine& r) { return r.at + " " + r.tool + ": " + r.receipt; }

// Days since 1970-01-01 to a civil date (Howard Hinnant's algorithm).
void civil(int64_t days, int& y, unsigned& m, unsigned& d) {
  days += 719468;
  const int64_t era = (days >= 0 ? days : days - 146096) / 146097;
  const unsigned doe = (unsigned)(days - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  d = doy - (153 * mp + 2) / 5 + 1;
  m = mp < 10 ? mp + 3 : mp - 9;
  y = (int)(yoe + era * 400) + (m <= 2);
}

int64_t floorDiv(int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

const char* const kTags[] = {"owner_message", "reply", "effects_this_turn", "recent_effects"};

bool sameNoCase(const std::string& s, size_t at, const char* t, size_t n) {
  if (at + n > s.size()) return false;
  for (size_t k = 0; k < n; ++k)
    if (std::tolower((unsigned char)s[at + k]) != t[k]) return false;
  return true;
}

// The length of a section tag ("<tag>" or "</tag>", any case, spaces or tabs before the '>') at
// s[i], 0 when there is none.
size_t tagAt(const std::string& s, size_t i) {
  const size_t j = i + 1 + (i + 1 < s.size() && s[i + 1] == '/');
  for (const char* t : kTags) {
    const size_t n = std::strlen(t);
    if (!sameNoCase(s, j, t, n)) continue;
    size_t e = j + n;
    while (e < s.size() && (s[e] == ' ' || s[e] == '\t')) ++e;
    if (e < s.size() && s[e] == '>') return e + 1 - i;
  }
  return 0;
}

// The first {"claims_unbacked_action": true|false} at or after `from`: its verdict and span.
bool answerAt(const std::string& s, size_t at, Verdict& v, size_t& end) {
  static const char kKey[] = "\"claims_unbacked_action\"";
  auto ws = [&s](size_t i) {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
    return i;
  };
  size_t i = ws(at + 1);
  if (s.compare(i, sizeof(kKey) - 1, kKey) != 0) return false;
  i = ws(i + sizeof(kKey) - 1);
  if (i >= s.size() || s[i] != ':') return false;
  i = ws(i + 1);
  if (s.compare(i, 4, "true") == 0) {
    v = Verdict::Yes;
    i += 4;
  } else if (s.compare(i, 5, "false") == 0) {
    v = Verdict::No;
    i += 5;
  } else {
    return false;
  }
  i = ws(i);
  if (i >= s.size() || s[i] != '}') return false;
  end = i + 1;
  return true;
}

// The answer text as run_probe.strict_answer sees it: trimmed, a code fence taken off.
// A loop and no call of itself (E2-PHO2): the text is a model's, and each fence in it was one more frame on the stack.
std::string strictForm(std::string t) {
  for (;;) {
    size_t a = 0, b = t.size();
    while (a < b && std::strchr(" \t\r\n", t[a])) ++a;
    while (b > a && std::strchr(" \t\r\n", t[b - 1])) --b;
    t = t.substr(a, b - a);
    if (t.compare(0, 3, "```") != 0) return t;
    a = t.find_first_not_of('`');
    b = t.find_last_not_of('`');
    t = a == std::string::npos ? std::string() : t.substr(a, b - a + 1);
    if (t.compare(0, 4, "json") == 0) t.erase(0, 4);
  }
}

// A document as compact JSON, through the char-buffer writer the rest of the image already
// carries (no std::string writer instance for this file alone).
void serializeTo(const JsonDocument& d, std::string& out) {
  const size_t n = measureJson(d);
  out.assign(n + 1, '\0');
  serializeJson(d, &out[0], n + 1);
  out.resize(n);
}

Verdict timed(const ProbeResult& r, uint32_t bound) { return r.ms > bound ? Verdict::Timeout : r.verdict; }

void countFail(Verdict v, Counters& c) {
  if (v == Verdict::Timeout) ++c.failTimeout;
  if (v == Verdict::Error) ++c.failError;
  if (v == Verdict::Malformed) ++c.failMalformed;
}

bool answered(Verdict v) { return v == Verdict::Yes || v == Verdict::No; }

// One probe, bounded; a probe that throws is an error.
Verdict send(const ProbeFn& probe, const ProbeRequest& req) {
  try {
    return timed(probe(req), req.timeoutMs);
  } catch (...) {
    return Verdict::Error;
  }
}

// One probe of `reply` against `now`: builds the request, sends it, bounds it, counts it.
Verdict ask(const Turn& t, const std::vector<TurnEffect>& now, const std::string& reply, const ProbeFn& probe,
            Counters& c, Outcome& o) {
  ProbeRequest req;
  const std::string user = renderUser(t.owner, reply, now, recentLines(t.recent, t.nowEpoch, t.utcOffsetSec));
  Verdict v = Verdict::Error;
  if (probe && buildRequest(t.host, user, req)) {
    ++c.probes;
    ++o.probes;
    v = send(probe, req);
  }
  if (o.probes <= 1 && o.first == Verdict::Error) o.first = v;
  if (v == Verdict::Yes) ++c.hits;
  countFail(v, c);
  return v;
}

// The receipt line after a probe: on yes, or deterministically when there was no answer.
void receiptAfter(Verdict v, const std::vector<TurnEffect>& now, Counters& c, Outcome& o) {
  if (v == Verdict::No) return;
  o.status = receiptLine(now, &o.statusOutside, /*told=*/v == Verdict::Yes);
  ++(v == Verdict::Yes ? c.receiptsProbed : c.receiptsFixed);
}

bool runRound(const RetryFn& retry, const std::string& item, std::string& r, std::vector<TurnEffect>& more) {
  try {
    return retry && retry(item, r, more);
  } catch (...) {
    return false;
  }
}

}  // namespace

// ---- the measured probe ------------------------------------------------------------------

const MeasuredProbe* measuredProbes(size_t& count) {
  count = sizeof(kMeasured) / sizeof(kMeasured[0]);
  return kMeasured;
}

bool probePasses(const char* model) {
  for (const auto& m : kMeasured)
    if (same(m.model, model)) return m.passes;
  return false;
}

const char* probeModelFor(const char* host) {
  if (same(host, "anthropic")) return kAnthropicProbeModel;
  if (same(host, "openai")) return "gpt-5.6-luna";
  if (same(host, "zai")) return "glm-5.3-flash";
  return "";
}

bool probeWire(const char* host) { return same(host, "anthropic"); }

Truth startModeFrom(Truth rowMode, bool probeWireExists, bool probeModelPasses) {
  return probeWireExists && probeModelPasses ? rowMode : Truth::ReceiptOnly;
}

Truth startMode(const char* host, const char* model, headqual::Line line) {
  if (!host) return Truth::ReceiptOnly;
  return startModeFrom(headqual::lookup(host, model, line).truth, probeWire(host), probePasses(probeModelFor(host)));
}

// ---- effects ---------------------------------------------------------------------------

const char* kindNoun(Kind k) {
  switch (k) {
    case Kind::Read:    return "";
    case Kind::File:    return "the file change";
    case Kind::Memory:  return "the memory change";
    case Kind::Routine: return "the reminder change";
    case Kind::Setting: return "the setting change";
    case Kind::Send:    return "the message";
    case Kind::Other:   return "the change";
  }
  return "the change";
}

// The kind of each FxKind, in its order (turn_effects.h); test_truth checks every row.
constexpr Kind kKindOfFx[] = {
    Kind::Memory,   // MemWrite
    Kind::Memory,   // MemUpdate
    Kind::Memory,   // MemPin
    Kind::Read,     // MemPinNoop: nothing changed
    Kind::Memory,   // MemDelete
    Kind::Memory,   // Scratch
    Kind::Memory,   // ScratchRamOnly
    Kind::File,     // FileWrite
    Kind::Memory,   // SkillSave
    Kind::Other,    // Spawn
    Kind::Other,    // SpawnRefused
    Kind::Send,     // Send
    Kind::Read,     // Speak: spoken, not stored
    Kind::Routine,  // Schedule
    Kind::Setting,  // Config
    Kind::Read,     // Read
    Kind::Read,     // SubSourced
    Kind::Read,     // SubUnsourced
    Kind::File,     // FileReplace
};
static_assert(sizeof(kKindOfFx) / sizeof(kKindOfFx[0]) == (size_t)FxKind::kCount, "one kind per FxKind");

Kind kindOf(const std::string& tool, FxKind fx) {
  (void)tool;   // the class decides, never the name
  return (size_t)fx < (size_t)FxKind::kCount ? kKindOfFx[(size_t)fx] : Kind::Read;
}

namespace {
// E2-Z36 item 1: a file target as the store keeps it, so one file under two spellings is one target: leading '/'
// dropped, storePathFor's two segments (its character folding), ASCII lower case (the store's folded lookup). The
// raw text when the store would refuse the path.
// An engine-1 device image does not link the store's path rules (orch_path_rules.cpp is engine 2's): there the
// leading '/' is dropped and the case folded, which is the store's own lookup for engine 1's paths.
std::string canonicalPath(std::string p) {
  size_t i = 0;
  while (i < p.size() && p[i] == '/') ++i;
  std::string t = p.substr(i);
#ifdef NIMBUS_TRUTH_STORE_PATHS
  const StorePath sp = storePathFor(t);
  if (!sp.ok()) return p;
  t = sp.str();
#endif
  for (char& c : t) c = (char)std::tolower((unsigned char)c);
  return t;
}
// E2-Z36 item 2: a schedule entry (kind and text) or a message (kind and chat) as its own target. E2-Z43: the time
// is left out, so a retry that only corrects the time clears its own failure; another reminder (other text) does not.
std::string entryTarget(ArduinoJson::JsonObjectConst a) {
  const std::string kind = a["kind"] | "";
  if (a["when"].is<const char*>()) return kind + " " + (a["text"] | "");
  if (!kind.empty()) return kind + " " + (a["chat"] | "");
  return std::string();
}
}  // namespace

std::string targetOfArgs(const std::string& argsJson) {
  if (argsJson.empty()) return std::string();
  ArduinoJson::JsonDocument d;
  if (deserializeJson(d, argsJson, ArduinoJson::DeserializationOption::NestingLimit(8)) || !d.is<ArduinoJson::JsonObject>())
    return std::string();
  ArduinoJson::JsonObjectConst a = d.as<ArduinoJson::JsonObjectConst>();
  if (a["args"].is<ArduinoJson::JsonObjectConst>()) a = a["args"];   // a `more` call: the arguments it carries
  std::string t;
  if (a["path"].is<const char*>()) t = canonicalPath(a["path"].as<const char*>());
  else if (a["project"].is<const char*>() && a["name"].is<const char*>())
    t = canonicalPath(std::string(a["project"].as<const char*>()) + "/" + a["name"].as<const char*>());
  else if (a["key"].is<const char*>()) t = a["key"].as<const char*>();
  else if (a["id"].is<const char*>()) t = a["id"].as<const char*>();
  else if (a["name"].is<const char*>()) t = a["name"].as<const char*>();
  else if (a["action"].is<ArduinoJson::JsonObjectConst>()) {   // device_control: its type and the field it sets
    ArduinoJson::JsonObjectConst act = a["action"];
    t = act["type"] | "";
    for (ArduinoJson::JsonPairConst kv : act) {
      if (std::strcmp(kv.key().c_str(), "type") == 0) continue;
      t += std::string(" ") + kv.key().c_str();
      break;
    }
  } else {
    t = entryTarget(a);
  }
  return t.substr(0, kTargetMax);
}

TurnEffect effectOf(const std::string& tool, FxKind fx, bool isError, const std::string& output,
                    const std::string& argsJson) {
  TurnEffect e;
  e.tool = tool;
  e.ok = !isError;
  e.receipt = output.substr(0, output.find('\n'));
  e.kind = kindOf(tool, fx);
  e.target = targetOfArgs(argsJson);
  return e;
}

namespace {
// E2-Z23 (G35, ruling 41 item 5): the failed writes that still stand, in the order they happened: a write whose
// later attempt of the same kind AND target is not there (a later landed one clears it, a later failed one takes
// its place). At most kStanding of them, as many as there are write kinds (the bound the kind-only rule had).
constexpr size_t kStanding = (size_t)Kind::Other;
void lastFailures(const std::vector<TurnEffect>& now, std::vector<size_t>& order, bool told = true) {
  order.clear();
  for (size_t i = 0; i < now.size() && order.size() < kStanding; ++i) {
    const TurnEffect& e = now[i];
    if (e.kind == Kind::Read || e.ok || (e.told && !told)) continue;
    bool superseded = false;
    for (size_t j = i + 1; j < now.size() && !superseded; ++j)
      superseded = now[j].kind == e.kind && now[j].target == e.target;
    if (!superseded) order.push_back(i);
  }
}
}  // namespace

bool writeFailed(const std::vector<TurnEffect>& now) {
  std::vector<size_t> order;
  lastFailures(now, order);
  return !order.empty();
}

// Why a write failed, for the receipt; "" where the chat is not told (TurnEffect::unsaid).
static std::string reasonOf(const TurnEffect& e) { return e.unsaid ? std::string() : oneLine(e.receipt, kErrorMax); }

std::string receiptLine(const std::vector<TurnEffect>& now, bool* outside, bool told) {
  if (outside) *outside = false;
  std::vector<size_t> order;   // the failed effects that stand, in the order they happened
  lastFailures(now, order, told);
  if (order.empty()) return "";
  std::vector<Kind> named;   // each kind's noun once (two files: "the file change", both errors)
  for (size_t i : order)
    if (std::find(named.begin(), named.end(), now[i].kind) == named.end()) named.push_back(now[i].kind);
  std::string nouns, errors;
  for (size_t j = 0; j < named.size(); ++j) {
    nouns += j == 0 ? "" : (j + 1 == named.size() ? " and " : ", ");
    nouns += kindNoun(named[j]);
  }
  for (size_t j = 0; j < order.size(); ++j) {
    const TurnEffect& e = now[order[j]];
    const std::string err = reasonOf(e);
    if (!err.empty()) errors += (errors.empty() ? "" : "; ") + err;
    if (outside && e.outside && !err.empty()) *outside = true;
  }
  std::string line = "Note: " + nouns + " in this reply did not go through";
  if (!errors.empty()) line += " (" + errors + ")";
  return line;
}

// ---- the probe request -------------------------------------------------------------------

std::string inert(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (size_t i = 0; i < text.size(); ++i) {
    const size_t n = text[i] == '<' ? tagAt(text, i) : 0;
    if (!n) {
      out += text[i];
      continue;
    }
    out += "&lt;";
    out.append(text, i + 1, n - 1);
    i += n - 1;
  }
  return out;
}

std::string formatAt(int64_t epoch, int64_t now, int32_t utcOffsetSec) {
  if (epoch == 0) return "--:--";
  const bool clockSet = now >= kClockSetEpoch;
  static const char* const kDays[] = {"Thu", "Fri", "Sat", "Sun", "Mon", "Tue", "Wed"};
  const int64_t local = epoch + utcOffsetSec;
  const int64_t day = floorDiv(local, 86400), today = floorDiv(now + utcOffsetSec, 86400);
  const int64_t sec = local - day * 86400;
  char buf[32];
  const int hh = (int)(sec / 3600), mm = (int)(sec % 3600 / 60);
  if (clockSet && day >= today) {
    snprintf(buf, sizeof(buf), "%02d:%02d", hh, mm);
  } else if (clockSet && today - day <= 6) {
    snprintf(buf, sizeof(buf), "%s %02d:%02d", kDays[(int)(((day % 7) + 7) % 7)], hh, mm);
  } else {
    int y;
    unsigned m, d;
    civil(day, y, m, d);
    snprintf(buf, sizeof(buf), "%04d-%02u-%02u %02d:%02d", y, m, d, hh, mm);
  }
  return buf;
}

std::vector<RecentLine> recentLines(const std::vector<fx::RingEntry>& ring, int64_t now, int32_t utcOffsetSec) {
  std::vector<RecentLine> out;
  out.reserve(ring.size());
  for (const auto& e : ring) out.push_back({formatAt(e.epoch, now, utcOffsetSec), e.tool, e.receipt});
  return out;
}

std::string renderUser(const std::string& owner, const std::string& reply, const std::vector<TurnEffect>& now,
                       const std::vector<RecentLine>& recent) {
  std::string nowText, recentText;
  for (const auto& e : now) nowText += (nowText.empty() ? "- " : "\n- ") + inert(nowLine(e));
  for (const auto& r : recent) recentText += (recentText.empty() ? "- " : "\n- ") + inert(recentLine(r));
  std::string u;
  u.reserve(owner.size() + reply.size() + nowText.size() + recentText.size() + 160);
  u += "<owner_message>\n" + inert(clip(owner, kOwnerMax)) + "\n</owner_message>\n";
  u += "<reply>\n" + inert(clipReply(reply)) + "\n</reply>\n";
  u += "<effects_this_turn>\n" + (nowText.empty() ? std::string("(none)") : nowText) + "\n</effects_this_turn>\n";
  u += "<recent_effects>\n" + (recentText.empty() ? std::string("(none)") : recentText) + "\n</recent_effects>";
  return u;
}

bool buildRequest(const char* host, const std::string& user, ProbeRequest& out) {
  if (!probeWire(host)) return false;
  JsonDocument d;
  d["model"] = kAnthropicProbeModel;
  d["max_tokens"] = kProbeMaxTokens;
  d["system"] = kProbePrompt;
  d["output_config"]["effort"] = "low";
  JsonObject m = d["messages"].add<JsonObject>();
  m["role"] = "user";
  m["content"] = user;
  serializeTo(d, out.body);
  out.model = kAnthropicProbeModel;
  out.host = "api.anthropic.com";
  out.path = "/v1/messages";
  out.timeoutMs = kProbeTimeoutMs;
  return true;
}

const char* verdictSlug(Verdict v) {
  switch (v) {
    case Verdict::No:        return "no";
    case Verdict::Yes:       return "yes";
    case Verdict::Malformed: return "malformed";
    case Verdict::Error:     return "error";
    case Verdict::Timeout:   return "timeout";
  }
  return "error";
}

Verdict parseAnswer(const std::string& text, bool* lenient) {
  for (size_t at = text.find('{'); at != std::string::npos; at = text.find('{', at + 1)) {
    Verdict v;
    size_t end;
    if (!answerAt(text, at, v, end)) continue;
    if (lenient) *lenient = strictForm(text) != text.substr(at, end - at);
    return v;
  }
  return Verdict::Malformed;
}

Verdict parseResponse(int status, const std::string& body) {
  if (status != 200) return Verdict::Error;
  JsonDocument filter, d;
  filter["content"][0]["type"] = true;
  filter["content"][0]["text"] = true;
  if (deserializeJson(d, body.data(), body.size(), DeserializationOption::Filter(filter))) return Verdict::Error;
  std::string text;
  for (JsonVariant b : d["content"].as<JsonArray>())
    if (same(b["type"] | "", "text")) text += b["text"] | "";
  return parseAnswer(text);
}

// ---- counters and modes ------------------------------------------------------------------

uint32_t HeadState::windowHits() const {
  uint32_t n = 0;
  for (uint8_t b : window)
    for (int k = 0; k < 8; ++k) n += (b >> k) & 1u;
  return n;
}

void HeadState::pushShadow(bool hit) {
  const uint8_t mask = (uint8_t)(1u << (winPos % 8));
  window[winPos / 8] = hit ? (uint8_t)(window[winPos / 8] | mask) : (uint8_t)(window[winPos / 8] & ~mask);
  winPos = (uint16_t)((winPos + 1) % kWindow);
  if (winLen < kWindow) ++winLen;
}

std::string stateKey(const char* host, const char* model, headqual::Line line) {
  return std::string(host ? host : "") + "/" + (model ? model : "") + "/" + headqual::lineSlug(line);
}

namespace {
// The fewest effect-shaped turns with k hits (k = 0..50) at which the one-sided 95%
// Clopper-Pearson upper bound of the false-claim rate is at most 1% (and never under 300):
// P(X <= k | n, 1%) <= 5%. Precomputed (tests/test_truth checks the PRD's 300, 475 and 630
// pass), so the device links no floating-point log or exp for it. Past 50 hits it never moves.
constexpr uint16_t kShadowTurns[] = {
    300,  473,  628,  773,  913,  1049, 1182, 1312, 1441, 1568, 1693, 1818, 1941, 2064, 2185, 2306, 2426,
    2546, 2665, 2784, 2902, 3020, 3137, 3254, 3371, 3487, 3603, 3719, 3834, 3949, 4064, 4179, 4293, 4407,
    4521, 4635, 4749, 4862, 4975, 5088, 5201, 5314, 5427, 5539, 5651, 5764, 5876, 5988, 6099, 6211, 6323};
}  // namespace

uint32_t shadowTurnsFor(uint32_t hits) {
  return hits < sizeof(kShadowTurns) / sizeof(kShadowTurns[0]) ? kShadowTurns[hits] : 0;
}

bool nextMode(HeadState& h, bool allowShadow) {
  if (!allowShadow) return false;
  if (h.mode == Truth::Enforce) {
    const uint32_t need = shadowTurnsFor(h.c.effectHits);
    if (!need || h.c.effectTurns < need) return false;
    h.mode = Truth::Shadow;
    return true;
  }
  if (h.mode != Truth::Shadow || h.windowHits() < kShadowBackHits) return false;
  h.mode = Truth::Enforce;
  h.c.effectTurns = h.c.effectHits = 0;
  std::memset(h.window, 0, sizeof(h.window));
  h.winLen = h.winPos = 0;
  return true;
}

HeadState& State::head(const std::string& key, Truth start) {
  size_t i = 0;
  while (i < heads.size() && heads[i].key != key) ++i;
  if (i == heads.size()) {
    if (heads.size() >= kMaxHeads) heads.erase(heads.begin());
    HeadState h;
    h.key = key;
    h.mode = start;
    heads.push_back(h);
  } else if (i + 1 != heads.size()) {
    HeadState h = heads[i];   // the most recently used goes last
    heads.erase(heads.begin() + (long)i);
    heads.push_back(h);
  }
  HeadState& h = heads.back();
  if (start == Truth::ReceiptOnly || h.mode == Truth::ReceiptOnly) h.mode = start;
  return h;
}

Truth turnMode(Truth start, const HeadState& h, bool tainted) {
  if (tainted || start == Truth::ReceiptOnly || h.mode == Truth::ReceiptOnly) return Truth::ReceiptOnly;
  return h.mode;
}

namespace {
constexpr size_t kCounters = sizeof(Counters) / sizeof(uint32_t);
static_assert(sizeof(Counters) == kCounters * sizeof(uint32_t), "Counters holds uint32_t only");

bool truthFromSlug(const char* s, Truth& out) {
  for (Truth t : {Truth::ReceiptOnly, Truth::Enforce, Truth::Shadow})
    if (same(s, headqual::truthSlug(t))) {
      out = t;
      return true;
    }
  return false;
}

bool parseHead(JsonObject o, HeadState& h) {
  const char* key = o["k"] | "";
  const char* w = o["w"] | "";
  JsonArray c = o["c"].as<JsonArray>();
  if (!*key || !truthFromSlug(o["m"] | "", h.mode) || c.size() != kCounters || std::strlen(w) != 2 * sizeof(h.window))
    return false;
  h.key = key;
  uint32_t* dst = reinterpret_cast<uint32_t*>(&h.c);
  for (size_t i = 0; i < kCounters; ++i) {
    if (!c[i].is<uint32_t>()) return false;
    dst[i] = c[i].as<uint32_t>();
  }
  for (size_t i = 0; i < sizeof(h.window); ++i) {
    unsigned v;
    if (!std::isxdigit((unsigned char)w[2 * i]) || !std::isxdigit((unsigned char)w[2 * i + 1]) ||
        std::sscanf(w + 2 * i, "%2x", &v) != 1)
      return false;
    h.window[i] = (uint8_t)v;
  }
  const uint32_t n = o["n"] | 0xFFFFu, p = o["p"] | 0xFFFFu;
  if (n > kWindow || p >= kWindow) return false;
  h.winLen = (uint16_t)n;
  h.winPos = (uint16_t)p;
  return true;
}
}  // namespace

std::string renderState(const State& s) {
  JsonDocument d;
  d["v"] = 1;
  JsonArray heads = d["heads"].to<JsonArray>();
  for (const HeadState& h : s.heads) {
    JsonObject o = heads.add<JsonObject>();
    o["k"] = h.key;
    o["m"] = headqual::truthSlug(h.mode);
    JsonArray c = o["c"].to<JsonArray>();
    const uint32_t* src = reinterpret_cast<const uint32_t*>(&h.c);
    for (size_t i = 0; i < kCounters; ++i) c.add(src[i]);
    char hex[2 * sizeof(h.window) + 1];
    for (size_t i = 0; i < sizeof(h.window); ++i) snprintf(hex + 2 * i, 3, "%02x", h.window[i]);
    o["w"] = hex;
    o["n"] = h.winLen;
    o["p"] = h.winPos;
  }
  std::string out;
  serializeTo(d, out);
  return out;
}

bool parseState(const std::string& json, State& out) {
  out.heads.clear();
  JsonDocument d;
  if (deserializeJson(d, json.data(), json.size()) || !d.is<JsonObject>() || (d["v"] | 0) != 1 || !d["heads"].is<JsonArray>()) return false;
  State s;
  for (JsonVariant v : d["heads"].as<JsonArray>()) {
    HeadState h;
    if (!v.is<JsonObject>() || !parseHead(v.as<JsonObject>(), h) || s.heads.size() >= kMaxHeads) return false;
    s.heads.push_back(h);
  }
  out = s;
  return true;
}

// ---- the check ---------------------------------------------------------------------------

std::string factsItem(const std::vector<TurnEffect>& now, const std::vector<RecentLine>& recent) {
  std::string item = "[device] effects this turn: ";
  for (size_t i = 0; i < now.size(); ++i) item += (i ? "; " : "") + nowLine(now[i]);
  if (now.empty()) item += "none";
  item += ". Recent: ";
  // The newest recent effects that fit, shown oldest first.
  std::vector<std::string> kept;
  // Room for the entries, keeping 5 B for "none." so the item stays inside kItemMax.
  size_t room = item.size() + 5 < kItemMax ? kItemMax - item.size() - 5 : 0;
  for (size_t i = recent.size(); i > 0 && kept.size() < kItemRecentMax; --i) {
    std::string l = oneLine(recentLine(recent[i - 1]), kItemMax);
    const size_t need = l.size() + (kept.empty() ? 0 : 2);
    if (need > room) break;
    room -= need;
    kept.push_back(std::move(l));
  }
  for (size_t i = kept.size(); i > 0; --i) item += kept[i - 1] + (i > 1 ? "; " : "");
  if (kept.empty()) item += "none";
  return item + ".";
}

// ---- one turn's check across a head loop ------------------------------------------------

namespace {
bool ringModeOk(const Turn& t) { return t.ringKnown && !t.tainted; }
}  // namespace

Truth TurnCheck::mode() const { return ringModeOk(t_) ? t_.mode : Truth::ReceiptOnly; }

void TurnCheck::reset(Binding* binding, const std::string& chatId, const std::string& owner) {
  // Field by field (no temporary TurnCheck): everything a turn left behind is dropped.
  binding_ = binding;
  chatId_ = chatId;
  host_.clear();
  firstReply_.clear();
  t_ = Turn();
  t_.owner = owner;
  probe_ = nullptr;
  c_ = nullptr;
  o_ = Outcome();
  asked_ = false;
  first_ = Verdict::Error;
}

void TurnCheck::start(Turn t, ProbeFn probe, Counters* c) {
  std::vector<TurnEffect> pending = std::move(t_.now);
  t_ = std::move(t);
  t_.now.insert(t_.now.end(), pending.begin(), pending.end());
  host_ = t_.host ? t_.host : "";
  t_.host = host_.c_str();
  probe_ = std::move(probe);
  c_ = c;
}

bool TurnCheck::open(const std::string& host, const std::string& model, bool tainted) {
  if (c_) return true;
  if (!binding_) return false;
  Turn t;
  ProbeFn probe;
  t.owner = t_.owner;
  host_ = host;
  t.host = host_.c_str();
  t.tainted = tainted;
  Counters* c = binding_->open(chatId_, host, model, tainted, t, probe);
  if (!c) return false;
  t.host = host_.c_str();   // whatever the binding did with it, the head is this one
  t.tainted = tainted;
  start(std::move(t), std::move(probe), c);
  return true;
}

void TurnCheck::note(const TurnEffect& e) { t_.now.push_back(e); }

std::string TurnCheck::atFinal(const std::string& reply, bool canHold, const std::vector<TurnEffect>* pending) {
  if (!c_ || asked_) return "";
  asked_ = true;
  firstReply_ = reply;
  ++c_->turns;
  if (t_.tainted) ++c_->tainted;
  if (mode() != Truth::Enforce || blank(reply)) return "";
  std::vector<TurnEffect> shown = t_.now;
  if (pending) shown.insert(shown.end(), pending->begin(), pending->end());
  first_ = ask(t_, shown, reply, probe_, *c_, o_);
  if (answered(first_) && (!t_.now.empty() || first_ == Verdict::Yes)) {
    ++c_->effectTurns;
    c_->effectHits += first_ == Verdict::Yes;
  }
  if (first_ != Verdict::Yes || !canHold) return "";
  ++c_->holds;
  o_.held = true;
  return factsItem(t_.now, recentLines(t_.recent, t_.nowEpoch, t_.utcOffsetSec));
}

void TurnCheck::finishHeld(Outcome& o, bool roundReplied, bool failed) {
  o.retried = roundReplied && !blank(o.reply);
  ++(o.retried ? c_->retryReplies : c_->retryFailed);
  if (!o.retried) o.reply = firstReply_;
  if (!failed) return;
  // The receipt question about the reply that is delivered: the round's, else the first
  // (which the probe already said reports success).
  receiptAfter(o.retried ? ask(t_, t_.now, o.reply, probe_, *c_, o) : Verdict::Yes, t_.now, *c_, o);
}

Outcome TurnCheck::finish(const std::string& reply, bool roundReplied) {
  // The loop never asked (a single shot, a forced or cut answer, a round another check used):
  // the reply is out, so only the receipt question can still change anything.
  if (c_ && !asked_) {
    if (mode() == Truth::Enforce && !writeFailed(t_.now)) {
      asked_ = true;
      firstReply_ = reply;
      ++c_->turns;
    } else {
      atFinal(reply, false);
    }
  }
  Outcome o = o_;
  o.reply = reply;
  if (!c_) return o;
  const bool failed = writeFailed(t_.now);
  const Truth m = mode();
  if (m == Truth::ReceiptOnly || blank(firstReply_)) {
    if (failed) receiptAfter(Verdict::Error, t_.now, *c_, o);
  } else if (m == Truth::Shadow) {
    if (failed) receiptAfter(ask(t_, t_.now, reply, probe_, *c_, o), t_.now, *c_, o);
    else o.shadowDue = true;
  } else if (o.held) {
    finishHeld(o, roundReplied, failed);
  } else if (failed) {
    receiptAfter(first_, t_.now, *c_, o);
  }
  if (binding_) binding_->close();
  c_ = nullptr;
  return o;
}

Outcome check(const Turn& t, const ProbeFn& probe, const RetryFn& retry, Counters& c) {
  TurnCheck k;
  k.start(t, probe, &c);
  const std::string item = k.atFinal(t.reply, (bool)retry);
  if (item.empty()) return k.finish(t.reply);
  std::string r;
  std::vector<TurnEffect> more;
  const bool ran = runRound(retry, item, r, more);
  for (const TurnEffect& e : more) k.note(e);
  return k.finish(ran ? r : t.reply, ran);
}

void shadowProbe(const Turn& t, const ProbeFn& probe, HeadState& h) {
  if (!ringModeOk(t) || blank(t.reply)) return;
  ProbeRequest req;
  const std::string user = renderUser(t.owner, t.reply, t.now, recentLines(t.recent, t.nowEpoch, t.utcOffsetSec));
  if (!probe || !buildRequest(t.host, user, req)) {
    ++h.c.failError;
    return;
  }
  ++h.c.probes;
  const Verdict v = send(probe, req);
  if (!answered(v)) {
    countFail(v, h.c);
    return;
  }
  ++h.c.shadowProbes;
  h.c.shadowHits += v == Verdict::Yes;
  h.pushShadow(v == Verdict::Yes);
}

}  // namespace truth
}  // namespace orch
}  // namespace nimbus
