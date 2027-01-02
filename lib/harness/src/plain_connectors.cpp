// Lane E2-C2: the connector line and the two connector tools (plain/connectors.h; rulings 152 and 153).
// Every model-facing word comes from plain/texts.h; this file joins, bounds and fences.
#include "nimbus/harness/plain/connectors.h"

#include <ArduinoJson.h>

#include <algorithm>
#include <cctype>
#include <cstring>

#include "nimbus/harness/jobs.h"   // fenceOutsideContent: the one outside-content fence
#include "nimbus/harness/plain/exchange.h"   // providerOfHost (ruling 158 A2)
#include "nimbus/harness/plain/texts.h"
#include "nimbus/harness/rate_limit.h"   // the window of a 429, from its headers
#include "nimbus/orch/connector_discovery.h"   // pathSegment
#include "nimbus/orch/connector_grant.h"
#include "nimbus/orch/spend_ceiling.h"         // paidCallAllowed, kSpendFrozenError
#include "nimbus/orch/tool_registry.h"         // Principal

namespace agent {
namespace plain {

namespace orch = nimbus::orch;
namespace td = texts::tool_descriptions;
namespace tr = texts::tool_results;

namespace {

// Cut at most `max` bytes, never inside a UTF-8 character.
std::string clipUtf8(const std::string& s, size_t max) {
  if (s.size() <= max) return s;
  size_t n = max;
  while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) n--;
  return s.substr(0, n);
}

// One line: control bytes and the Unicode line breaks (NEL, U+2028, U+2029) become spaces.
std::string oneLine(const std::string& in) {
  std::string out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.size(); i++) {
    const unsigned char c = static_cast<unsigned char>(in[i]);
    if (c == 0xC2 && i + 1 < in.size() && static_cast<unsigned char>(in[i + 1]) == 0x85) {
      out += ' ';
      i += 1;
    } else if (c == 0xE2 && i + 2 < in.size() && static_cast<unsigned char>(in[i + 1]) == 0x80 &&
               (static_cast<unsigned char>(in[i + 2]) | 1) == 0xA9) {
      out += ' ';
      i += 2;
    } else {
      out += (c < 0x20 || c == 0x7F) ? ' ' : in[i];
    }
  }
  return out;
}

}  // namespace

// ---- the line -------------------------------------------------------------------------------------------

bool ConnectorFacts::hasAccount() const {
  for (const auto& c : found)
    if (!c.labels.empty()) return true;
  return false;
}

std::string accountLabel(const orch::DiscoveredAccount& a) {
  std::string s = oneLine(a.title.empty() ? a.cred : a.title);
  for (char& c : s)
    if (c == '"' || c == '\\') c = '\'';
  const size_t from = s.find_first_not_of(' ');
  s = from == std::string::npos ? std::string() : s.substr(from);
  return clipUtf8(s, kConnectorLabelMax);
}

std::string safeName(const std::string& s) {
  std::string out;
  for (char c : s) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                    c == '-' || c == '.';
    if (ok) out += c;
    if (out.size() >= 48) break;
  }
  return out;
}

ConnectorFacts connectorFacts(const orch::ConnectorRegistry* finished, FoundState state, std::vector<HandCard> cards) {
  ConnectorFacts f;
  f.state = state;
  if (finished && state == FoundState::Finished)
    for (const auto& c : finished->connectors) {
      if (c.accounts.empty() || !c.active) continue;   // no account, or listed inactive: not reachable, not named
      FoundConnector one;
      one.name = c.name;
      for (const auto& a : c.accounts) {
        one.labels.push_back(accountLabel(a));
        one.names.push_back(safeName(a.cred));
      }
      f.found.push_back(std::move(one));
    }
  auto lower = [](std::string v) {
    for (char& ch : v) ch = (char)std::tolower((unsigned char)ch);
    return v;
  };
  for (auto& card : cards) {
    bool named = false;
    for (const auto& c : f.found) named = named || lower(c.name) == lower(card.name);
    if (!named) f.cards.push_back(std::move(card));
  }
  return f;
}

namespace {
constexpr const char* kHelperHosts[] = {"openai", "anthropic", "mistral"};   // the providers whose requests carry connectors

bool helperGets(const orch::ConnectorInfo& c, const std::string& provider) {
  const bool secret = c.hasToken || c.hasOauth;
  if (provider == "mistral")   // a Studio connector by its name; an unknown one is ignored there without a word
    return orch::isMistralStudioConnector(c) && c.enabled && c.workspace != orch::ConnectorInfo::Workspace::NotListed;
  if (c.hasOauth && !c.hasToken && c.auth == 0) return false;   // its last sign-in failed
  if (provider == "anthropic" && secret) return false;
  return orch::onProviderWire(c, provider.c_str(), secret ? "given" : "");
}

HelperNamed::Is cardIs(const orch::ConnectorInfo& c, const std::string& at) {
  using Is = HelperNamed::Is;
  if (!c.enabled) return Is::Off;
  if (!at.empty()) return Is::Connector;
  if (c.deviceDialed && !c.approved) return Is::Waits;
  if (c.deviceDialed || (!c.url.empty() && !orch::urlRoutableToProviderHead(c.url))) return Is::Here;
  const bool token = c.prov == "anthropic" && (c.hasToken || c.hasOauth);   // the provider refuses it, not the sign-in
  return token ? Is::Connector : Is::NoSignIn;
}

// The same name but for case and the characters between letters and digits ("Work Cal", "work_cal", "work-cal").
bool sameName(const std::string& a, const std::string& b) {
  size_t i = 0, j = 0;
  for (;;) {
    while (i < a.size() && !std::isalnum((unsigned char)a[i])) ++i;
    while (j < b.size() && !std::isalnum((unsigned char)b[j])) ++j;
    if (i == a.size() || j == b.size()) return i == a.size() && j == b.size();
    if (std::tolower((unsigned char)a[i++]) != std::tolower((unsigned char)b[j++])) return false;
  }
}
}  // namespace

std::string helpersAt(const orch::ConnectorInfo& c) {
  std::string at;
  for (const char* p : kHelperHosts)
    if (helperGets(c, p)) at += (at.empty() ? "" : ",") + std::string(p);
  return at;
}

std::vector<HandCard> workingCards(const std::vector<orch::ConnectorInfo>& list,
                                   const std::function<bool(const std::string& provider)>& keyed) {
  std::vector<HandCard> out;
  for (const auto& c : list)
    for (const char* p : kHelperHosts)
      if (keyed && keyed(p) && helperGets(c, p)) {
        out.push_back({c.name, p});
        break;
      }
  return out;
}

std::vector<std::string> refusedApps(const std::vector<orch::ConnectorInfo>& list) {
  std::vector<std::string> out;
  for (const auto& c : list)
    if (c.enabled && c.auth == 0 && (!c.deviceDialed || c.approved)) out.push_back(c.name);
  return out;
}

HelperNamed helperNamed(const std::string& name, const std::vector<orch::ConnectorInfo>& cards, const SkillMeta* skill,
                        const std::vector<FoundConnector>& found) {
  using Is = HelperNamed::Is;
  HelperNamed n;
  const orch::ConnectorInfo* c = orch::connectorNamed(cards, name);
  if (c && c->kind != "builtin") {
    n.token = c->hasToken || c->hasOauth;
    n.at = helpersAt(*c);
    n.is = cardIs(*c, n.at);
    if (n.goes()) return n;
  }
  if (skill && skill->approved && skill->inject != "context") return n.is = Is::Skill, n;
  if (n.is != Is::Nothing) return n;
  if (skill) return n.is = skill->approved ? Is::SkillOwnTurns : Is::SkillWaits, n;
  for (const FoundConnector& f : found)
    if (sameName(f.name, name)) n.is = Is::CallOnly;
  return n;
}

FoundState foundState(const orch::ConnectorRegistry& current, const orch::ConnectorRegistry* finished,
                      const std::string& keyTag) {
  if (keyTag.empty()) return FoundState::NoKey;
  if (finished && !finished->keyTag.empty() && finished->keyTag != keyTag) return FoundState::KeyChanged;
  if (!current.keyTag.empty() && current.keyTag != keyTag) return FoundState::KeyChanged;
  if (current.phase == orch::SweepPhase::Idle && current.stopped == orch::kStoppedKeyRefused) return FoundState::KeyRefused;
  if (finished && finished->refreshed) return FoundState::Finished;
  if (current.phase != orch::SweepPhase::Idle) return FoundState::Running;
  return FoundState::NotRun;
}

namespace {

// Entries joined while they fit `room`; the count of the rest after. `room` shrinks as entries are added.
struct Entries {
  size_t room;
  std::string text{};
  size_t left = 0;
  void add(const std::string& e) {
    const size_t n = (text.empty() ? 1 : 2) + e.size();
    if (left || n > room) {
      ++left;
      return;
    }
    text += (text.empty() ? " " : ", ") + e;
    room -= n;
  }
};

// Lane E2-C6: each account as "label" = the name the call takes, or that name alone when the two are one.
std::string foundEntry(const FoundConnector& c) {
  std::string e = safeName(c.name) + " (";
  for (size_t i = 0; i < c.labels.size(); ++i) {   // connectorFacts gives each label its name
    const std::string& n = c.names[i];
    const bool one = n.empty() || sameName(c.labels[i], n);
    e += i ? ", \"" : "\"";
    e += one && !n.empty() ? n : c.labels[i];
    e += '"';
    if (!one) e += " = " + n;
  }
  return e + ")";
}

std::string stateWords(FoundState s) {
  switch (s) {
    case FoundState::NotRun: return td::kConnNotYet;
    case FoundState::Running: return td::kConnNow;
    case FoundState::KeyRefused: return td::kConnRefused;
    case FoundState::KeyChanged: return td::kConnChanged;
    default: return std::string();
  }
}

}  // namespace

std::string connectorLine(const ConnectorFacts& f, bool toolsOffered, bool cardsReachable) {
  std::string out;
  size_t room = kConnectorLineMax;
  const std::string state = stateWords(f.state);
  if (!state.empty()) out += std::string(td::kConnLead) + state;
  if (f.state == FoundState::Finished && toolsOffered && !f.found.empty()) {
    Entries e{room};
    for (const auto& c : f.found) e.add(foundEntry(c));
    out += std::string(td::kConnFound) + e.text;
    if (e.left) out += "; " + std::to_string(e.left) + td::kConnMore;
    out += ".";
    room = e.room;
  }
  if (cardsReachable && !f.cards.empty()) {
    Entries e{room};
    for (const auto& c : f.cards) e.add(safeName(c.name) + " (" + safeName(c.provider) + ")");
    out += std::string(td::kConnCards) + e.text;
    if (e.left) out += "; " + std::to_string(e.left) + td::kConnMore;
    out += ".";
    room = e.room;
  }
  if (!f.refused.empty()) {
    Entries e{room};
    for (const std::string& n : f.refused) e.add(safeName(n));
    out += std::string(td::kConnSignIn) + e.text;
    if (e.left) out += "; " + std::to_string(e.left) + td::kConnMore;
    out += ".";
  }
  return out;
}

std::string turnHeadProvider(const TurnCtx& turn) { return providerOfHost(turn); }

bool connectorAnswerShown(const std::string& provider, const TurnCtx& turn,
                          const std::function<bool(const std::string& provider)>& share) {
  if (turnHeadProvider(turn) == provider) return true;
  return !orch::tx::ranThere(provider) && share && share(provider);   // the switch is for connector_call's (E2-MCT1)
}

orch::ToolHandler connectorRegistryHandler() {
  return [](JsonObjectConst, const orch::Principal&) {
    return orch::ToolResult::fail(std::string(tr::kConnNot) + tr::kConnOwner);
  };
}

bool ConnectorTools::ownerTurn(const TurnCtx& turn) {
  if (!turn.who || !turn.who->owner || !personTrigger(turn.trigger)) return false;
  return orch::connectorGrantFor(*turn.who) == orch::ConnectorGrant::Owner &&
         orch::currentConnectorGrant() == orch::ConnectorGrant::Owner;
}

// ---- the provider's answers, read with the discovery job's streaming scanner (nimbus/orch JsonScan) -------
// Each scalar arrives with its member key; a string the reader wants in parts (an answer's text, a payload it only
// counts) arrives in pieces, never held whole. depth() is the number of open containers around the value.
namespace {

using orch::JsonScan;

const std::string& keyOf(const JsonScan& s, int i) {
  static const std::string kNone;
  return i >= 0 && i < s.depth() ? s.frame(i).key : kNone;
}
bool arrayAt(const JsonScan& s, int i) { return i >= 0 && i < s.depth() && s.frame(i).array; }
bool scanWhole(int status, bool complete, const JsonScan& js) { return status == 200 && complete && !js.failed() && js.done(); }

// ---- the tools answer: [{name, description, inputSchema{properties, required}, annotations{readOnlyHint}}]
struct Param {
  std::string name, type, desc;
  std::vector<std::string> oneOf;
  bool required = false;
  bool descCut = false;
};
struct ToolRow {
  std::string name, desc;
  bool nameWhole = true;   // the provider's whole name (a clipped one is never kept as a mark)
  bool descCut = false;
  bool readOnly = false;
  std::vector<Param> params;
  std::vector<std::string> required;
  bool paramsCut = false;
};

std::string cutTo(const std::string& t, size_t max, bool clipped, bool* cut) {
  if (cut) *cut = clipped || t.size() > max;
  return clipUtf8(t, max);
}

// The one reader of a connector's tools answer (connector_tools and the page's Check).
struct ToolsReader : JsonScan::Sink {
  std::string want;          // one tool's full parameters ("" none)
  std::vector<ToolRow> rows;   // bounded at kRegMaxToolsPerConnector
  size_t listed = 0;
  int readOnly = 0;
  ToolRow cur;
  Param param;
  bool sawArray = false;

  static bool inProps(const JsonScan& s) { return keyOf(s, 2) == "inputSchema" && keyOf(s, 3) == "properties"; }
  void onValue(const JsonScan& s, const std::string& key, const std::string& t, bool isStr, bool clipped) override {
    const int d = s.depth();
    if (d == 2 && isStr) return toolField(key, t, clipped);
    if (d == 3 && keyOf(s, 2) == "annotations" && key == "readOnlyHint") cur.readOnly = !isStr && t == "true";
    else if (d == 4 && isStr && keyOf(s, 2) == "inputSchema" && keyOf(s, 3) == "required") cur.required.push_back(t);
    else if (isStr && inProps(s)) paramField(s, d, key, t, clipped);
  }
  void toolField(const std::string& key, const std::string& t, bool clipped) {
    if (key == "name") {
      cur.name = t;
      cur.nameWhole = !clipped;
    } else if (key == "description") {
      cur.desc = cutTo(t, kConnectorDescMax, clipped, &cur.descCut);
    }
  }
  static bool enumValue(const JsonScan& s, int d) {
    return (d == 6 && keyOf(s, 5) == "enum") || (d == 8 && keyOf(s, 7) == "enum");
  }
  // A type inside anyOf names the parameter's type unless it is the null branch.
  static bool anyOfType(const JsonScan& s, int d, const std::string& key, const std::string& t) {
    return d == 7 && keyOf(s, 5) == "anyOf" && key == "type" && t != "null";
  }
  void paramField(const JsonScan& s, int d, const std::string& key, const std::string& t, bool clipped) {
    if ((d == 5 && key == "type") || (anyOfType(s, d, key, t) && param.type.empty())) param.type = clipUtf8(t, 24);
    else if (d == 5 && key == "description" && !want.empty()) param.desc = cutTo(t, kConnectorParamDescMax, clipped, &param.descCut);
    else if (enumValue(s, d) && param.oneOf.size() < 8) param.oneOf.push_back(clipUtf8(t, 32));
  }
  void onClose(const JsonScan& s) override {
    const int d = s.depth();   // the closing frame is frame(d - 1)
    if (d == 1 && arrayAt(s, 0)) sawArray = true;
    if (d == 5 && inProps(s)) closeParam(s.frame(4).key);
    else if (d == 2 && !arrayAt(s, 1) && arrayAt(s, 0)) closeTool();
  }
  void closeParam(const std::string& name) {
    param.name = name;
    if (cur.params.size() < kConnectorParamsMax) cur.params.push_back(param);
    else cur.paramsCut = true;
    param = Param();
  }
  void closeTool() {
    ++listed;
    if (cur.readOnly) ++readOnly;
    const bool keepDescs = want.empty() || cur.name == want;   // only the asked tool's parameter descriptions
    for (auto& p : cur.params) {
      p.required = std::find(cur.required.begin(), cur.required.end(), p.name) != cur.required.end();
      if (!keepDescs) p.desc.clear();
    }
    if (rows.size() < orch::kRegMaxToolsPerConnector && !cur.name.empty()) rows.push_back(std::move(cur));
    cur = ToolRow();
  }
};

// ---- the call answer: {content:[{type, text | data | resource{...}}], metadata:{mcp_meta:{isError}}} -------
struct CallReader : JsonScan::Sink {
  size_t cap = kConnectorResultMax;
  std::string shown;     // whole items in order (the first one cut at a UTF-8 boundary when alone too long)
  std::string cur;       // the item being read, at most what may still be shown (+1 to see it overflow)
  size_t curBytes = 0;   // the item's text bytes, all of them
  size_t dataBytes = 0;  // an image's, a sound's or a resource's bytes (never kept)
  std::string type;
  bool stopped = false;  // an item did not fit: the rest is counted only
  size_t items = 0;
  size_t leftOut = 0;
  size_t peak = 0;
  bool isError = false;
  bool sawContent = false;
  // Lane E2-C6: metadata.mcp_meta.structuredContent's shape: its members (or elements), how many are arrays and
  // objects (lane E2-C8), the last array's length, the one being counted; kind 1 an array, 2 an object.
  int scKind = 0;
  size_t scTop = 0, scArrays = 0, scObjects = 0, scLen = 0, scCur = 0;

  static bool inItem(const JsonScan& s) { return keyOf(s, 1) == "content" && arrayAt(s, 1); }
  static bool inStructured(const JsonScan& s) {
    return keyOf(s, 1) == "metadata" && keyOf(s, 2) == "mcp_meta" && keyOf(s, 3) == "structuredContent";
  }
  // One value or container inside the structured content ends at `d` (the depth around it, itself included).
  void structuredEnds(const JsonScan& s, int d) {
    if (d == 4) ++scTop;
    else if (d == 5 && arrayAt(s, 4)) ++scCur;
  }
  // The entries the structured content holds when it is one array or an object whose one member is an array; -1 not.
  long entries() const {
    if (scKind == 1) return (long)scTop;
    return scKind == 2 && scArrays == 1 && scObjects == 0 ? (long)scLen : -1;   // lane E2-C8: scalars beside it
  }
  bool streams(const JsonScan& s, const std::string& key) override {
    if (!inItem(s)) return false;
    if (s.depth() == 3) return key == "text" || key == "data";
    return s.depth() == 4 && keyOf(s, 3) == "resource" && (key == "blob" || key == "text");
  }
  void onPart(const JsonScan& s, const std::string& key, const char* p, size_t n) override {
    if (s.depth() != 3 || key != "text") {
      dataBytes += n;   // a payload: counted, never kept
      return;
    }
    curBytes += n;
    const size_t limit = stopped ? 0 : cap - std::min(cap, shown.size()) + 1;
    if (cur.size() < limit) cur.append(p, std::min(n, limit - cur.size()));
    peak = std::max(peak, shown.size() + cur.size());
  }
  void onValue(const JsonScan& s, const std::string& key, const std::string& t, bool isStr, bool) override {
    if (s.depth() == 3 && inItem(s) && key == "type" && isStr) type = clipUtf8(t, 24);
    if (s.depth() == 3 && keyOf(s, 1) == "metadata" && keyOf(s, 2) == "mcp_meta" && key == "isError")
      isError = !isStr && t == "true";
    if (s.depth() >= 4 && inStructured(s)) structuredEnds(s, s.depth());
  }
  void closeStructured(const JsonScan& s) {
    const int d = s.depth();   // the closing container is frame(d - 1)
    if (d == 4) scKind = arrayAt(s, 3) ? 1 : 2;
    if (d == 5 && arrayAt(s, 4)) {
      ++scArrays;
      scLen = scCur;
      scCur = 0;
    } else if (d == 5) {
      ++scObjects;   // an object member: the content is not a plain list (lane E2-C8)
    }
    if (d >= 5) structuredEnds(s, d - 1);
  }
  void add(const std::string& piece, size_t pieceBytes) {
    const size_t sep = shown.empty() ? 0 : 1;
    if (!stopped && shown.size() + sep + piece.size() <= cap && piece.size() == pieceBytes) {
      shown += (sep ? "\n" : "") + piece;
    } else if (!stopped && items == 0) {   // the first item alone is too long: cut at a UTF-8 boundary
      shown = clipUtf8(piece, cap);
      leftOut += pieceBytes - shown.size();
      stopped = true;
    } else {
      leftOut += pieceBytes;
      stopped = true;
    }
  }
  void onClose(const JsonScan& s) override {
    if (s.depth() >= 4 && inStructured(s)) closeStructured(s);
    if (s.depth() == 2 && arrayAt(s, 1) && keyOf(s, 1) == "content") sawContent = true;
    if (!(s.depth() == 3 && inItem(s) && !arrayAt(s, 2))) return;
    if (!curBytes && type != "text") {
      const std::string mark = std::string(tr::kConnHidden) + safeName(type.empty() ? std::string("item") : type) + ", " +
                               std::to_string(dataBytes) + " B]";
      if (stopped) leftOut += dataBytes;   // past the cap: the item's real size is what was left out
      else add(mark, mark.size());
    } else {
      add(cur, curBytes);
    }
    ++items;
    cur.clear();
    curBytes = dataBytes = 0;
    type.clear();
  }
};

// The answer's HTTP head, split from the body as bytes arrive; the x-ratelimit-* and retry-after headers kept.
struct HeadSplit {
  std::string head;
  bool inBody = false;
  int status = 0;
  HeaderList rate;
  void parse() {
    size_t at = head.find("\r\n");
    const std::string first = head.substr(0, at);
    const size_t sp = first.find(' ');
    status = sp == std::string::npos ? 0 : std::atoi(first.c_str() + sp + 1);
    while (at != std::string::npos && at + 2 < head.size()) {
      const size_t from = at + 2;
      at = head.find("\r\n", from);
      const std::string line = head.substr(from, at == std::string::npos ? std::string::npos : at - from);
      const size_t colon = line.find(':');
      if (colon == std::string::npos) continue;
      std::string name = line.substr(0, colon);
      for (char& c : name) c = (char)std::tolower((unsigned char)c);
      if (name.rfind("x-ratelimit", 0) != 0 && name != "retry-after") continue;
      std::string value = line.substr(colon + 1);
      value.erase(0, value.find_first_not_of(' '));
      if (rate.size() < 16) rate.push_back({name.substr(0, 64), value.substr(0, 32)});
    }
  }
  // Bytes of the answer: the body part goes to `body`.
  void feed(const char* p, size_t n, const std::function<void(const char*, size_t)>& body) {
    if (inBody) return body(p, n);
    for (size_t i = 0; i < n; ++i) {
      if (head.size() < 8192) head += p[i];
      if (head.size() >= 4 && head.compare(head.size() - 4, 4, "\r\n\r\n") == 0) {
        inBody = true;
        parse();
        if (i + 1 < n) body(p + i + 1, n - i - 1);
        return;
      }
    }
  }
};

void refuse(ToolOutput& out, const std::string& why) {
  out.text = std::string(tr::kConnNot) + why;
  out.isError = true;
}

std::string accountsLine(const orch::DiscoveredConnector& c) {
  std::string s = tr::kConnAccounts;
  for (size_t i = 0; i < c.accounts.size(); ++i)
    s += (i ? ", \"" : "\"") + accountLabel(c.accounts[i]) + "\" = " + safeName(c.accounts[i].cred);
  return s;
}

std::string foundNames(const orch::ConnectorRegistry& r) {
  std::string s;
  for (const auto& c : r.connectors)
    if (!c.accounts.empty() && c.active) s += (s.empty() ? "" : ", ") + safeName(c.name);
  return s;
}

// The connector named by the call, when the registry has it with an account.
// One entry by its name, or by the shown form of it (safeName) when exactly one entry shows that way: the name a
// model is shown always resolves back (ruling 158 A6, outside-text-and-injection:0).
template <class T, class NameOf>
const T* byShownName(const std::vector<T>& all, const std::string& asked, NameOf nameOf) {
  const T* shown = nullptr;
  size_t matches = 0;
  for (const T& x : all) {
    if (nameOf(x) == asked) return &x;
    if (safeName(nameOf(x)) == asked) {
      shown = &x;
      ++matches;
    }
  }
  return matches == 1 ? shown : nullptr;
}

const orch::DiscoveredConnector* connectorOf(const orch::ConnectorRegistry& r, const std::string& name) {
  const orch::DiscoveredConnector* c =
      byShownName(r.connectors, name, [](const orch::DiscoveredConnector& x) { return x.name; });
  return c && !c->accounts.empty() && c->active ? c : nullptr;   // an inactive connector is not offered
}

std::string argString(JsonObjectConst a, const char* k) {
  JsonVariantConst v = a[k];
  return v.is<const char*>() ? std::string(v.as<const char*>()) : std::string();
}

// GET /v1/whoami: {organization:{name, ...}, workspace:{name, ...}, ...}; only the two names are read.
struct WhoamiReader : JsonScan::Sink {
  std::string org, ws;
  bool sawRoot = false;
  void onValue(const JsonScan& s, const std::string& key, const std::string& t, bool isStr, bool) override {
    if (s.depth() != 2 || key != "name" || !isStr) return;
    if (keyOf(s, 1) == "organization") org = t;
    else if (keyOf(s, 1) == "workspace") ws = t;
  }
  void onClose(const JsonScan& s) override {
    if (s.depth() == 1 && !arrayAt(s, 0)) sawRoot = true;
  }
};

}  // namespace

// ---- the discovery sweep's extra requests ------------------------------------------------------------------
struct DiscoveryExtras::Readers {
  ToolsReader tools;
  CallReader call;
  WhoamiReader who;
  JsonScan toolsJs{tools}, callJs{call}, whoJs{who};
  std::string errBody;
};

namespace {
// The checking flag the page reads (ruling 158 B6): set while an account's Check is queued or running. The stored end
// stays until this check's own result exists (lane E2-Z79): the page hides the lines while it runs.
void markChecking(orch::ConnectorRegistry& r, const std::string& connector, const std::string& cred) {
  if (orch::DiscoveredConnector* c = r.find(connector))
    for (auto& a : c->accounts)
      if (a.cred == cred) a.checking = true;   // the stored end stays until this check's own result exists
}
}  // namespace

bool DiscoveryExtras::askCheck(orch::ConnectorRegistry& r, const std::string& connector, const std::string& cred) {
  const orch::DiscoveredConnector* c = r.find(connector);
  bool known = false;
  if (c && c->active)
    for (const auto& a : c->accounts) known = known || a.cred == cred;
  if (!known) return false;
  markChecking(r, connector, cred);
  for (const Ask& a : checks_)
    if (a.connector == connector && a.cred == cred) return true;
  if (checks_.size() < 8) checks_.push_back({connector, cred});
  return true;
}

void DiscoveryExtras::dropCheck(orch::ConnectorRegistry& r) {
  if (!checks_.empty()) endAsk(r, 0, 0);
}

// One ask ends: its account's checking flag clears; an end with no verdict (`miss`) says why and leaves no older
// state standing.
void DiscoveryExtras::endAsk(orch::ConnectorRegistry& r, size_t i, uint16_t miss) {
  if (orch::DiscoveredConnector* c = r.find(checks_[i].connector))
    for (auto& a : c->accounts)
      if (a.cred == checks_[i].cred) {
        a.checking = false;
        if (miss) a.end = miss, a.state = orch::AccountState::NotChecked, a.note.clear();
      }
  checks_.erase(checks_.begin() + (std::ptrdiff_t)i);
}

void DiscoveryExtras::endChecks(orch::ConnectorRegistry& r, const std::string& connector, uint16_t miss) {
  for (size_t i = checks_.size(); i-- > 0;)
    if (checks_[i].connector == connector) endAsk(r, i, miss);
}

bool DiscoveryExtras::checking(const std::string& connector, const std::string& cred) const {
  for (const Ask& a : checks_)
    if (a.connector == connector && a.cred == cred) return true;
  return false;
}

bool DiscoveryExtras::next(orch::ConnectorRegistry& r, Request& out) {
  cur_ = Kind::None;
  if (whoami_) {
    cur_ = Kind::Whoami;
    out = {"GET", "/v1/whoami", std::string()};
    return true;
  }
  while (!checks_.empty()) {
    const Ask& a = checks_.front();
    const orch::DiscoveredConnector* c = r.find(a.connector);
    if (!c) {
      dropCheck(r);
      continue;
    }
    if (!c->marksRead) {   // lane E2-C6: read once; a read list with nothing to run is never asked again
      cur_ = Kind::Tools;
      out = {"GET", "/v1/connectors/" + orch::pathSegment(c->name) + "/tools", std::string()};
      return true;
    }
    tool_ = orch::checkTool(*c);
    if (tool_.empty()) {   // no read-only tool that needs no argument: it stays "not checked" (the page says why)
      dropCheck(r);
      continue;
    }
    cur_ = Kind::Check;
    out = {"POST",
           "/v1/connectors/" + orch::pathSegment(c->name) + "/tools/" + orch::pathSegment(tool_) +
               "/call?credentials_name=" + orch::pathSegment(a.cred),
           "{\"arguments\":{}}", kCheckReadMs, kCheckReadMax};   // its answer is scanned, never kept
    return true;
  }
  return false;
}

void DiscoveryExtras::begin() {
  rd_ = std::make_shared<Readers>();
  rd_->call.cap = orch::kRegMaxNote;   // only the error mark and a tool error's first words are kept
}

void DiscoveryExtras::feed(const char* p, size_t n) {
  if (!rd_) return;
  switch (cur_) {
    case Kind::Whoami: rd_->whoJs.feed(p, n); break;
    case Kind::Tools: rd_->toolsJs.feed(p, n); break;
    case Kind::Check:
      rd_->callJs.feed(p, n);
      if (rd_->errBody.size() < orch::kRegMaxNote) rd_->errBody.append(p, std::min(n, orch::kRegMaxNote - rd_->errBody.size()));
      break;
    default: break;
  }
}

namespace {

// Each tool's mark from a tools answer: read-only by the provider's mark, "no argument" when nothing is required.
// Lane E2-C6: a tool that takes no parameter at all comes first (the Check runs the first one it may), then the rest
// in the provider's order.
std::vector<orch::ConnectorToolMark> marksOf(const ToolsReader& rd) {
  std::vector<orch::ConnectorToolMark> marks;
  for (int bare = 1; bare >= 0; --bare)
    for (const auto& t : rd.rows) {
      bool noArgs = t.required.empty();
      for (const auto& p : t.params) noArgs = noArgs && !p.required;
      const bool none = noArgs && t.params.empty() && !t.paramsCut;
      if (t.nameWhole && none == (bare == 1)) marks.push_back({t.name, t.readOnly, noArgs});   // a clipped name: none
    }
  return marks;
}

bool whole(int status, bool complete, const JsonScan& js) { return scanWhole(status, complete, js); }

// A check's answer: "answers" or "tool error" by the mark; a 401 or 403 is the account's sign-in (12 Dec).
// Lane E2-C6: the provider's words: a JSON object with exactly one member that is a string is that string (a
// {"detail": "..."} body), anything else the text as it came; one line, bounded.
struct OneString : JsonScan::Sink {
  size_t members = 0;
  bool str = false, object = false;
  std::string text;
  void onValue(const JsonScan& s, const std::string&, const std::string& t, bool isStr, bool clipped) override {
    if (s.depth() != 1) return;
    ++members;
    str = isStr && !clipped;
    text = t;
  }
  void onClose(const JsonScan& s) override {
    if (s.depth() == 2) ++members, str = false;   // a member that is an object or an array
    if (s.depth() == 1) object = !s.frame(0).array;
  }
};
std::string providerWords(const std::string& t) {
  OneString one;
  JsonScan js(one);
  js.feed(t.data(), t.size());
  const bool single = js.done() && !js.failed() && one.object && one.members == 1 && one.str;
  return orch::regClip(oneLine(single ? one.text : t), orch::kRegMaxNote);
}

void checkAnswered(orch::DiscoveredAccount& acct, int status, bool ok, const CallReader& call, const std::string& errBody) {
  acct.end = ok ? 200 : (uint16_t)status;   // lane E2-Z79: the page says how it ended
  if (ok) {
    acct.state = call.isError ? orch::AccountState::ToolError : orch::AccountState::Answers;
    acct.note = call.isError ? providerWords(call.shown) : std::string();
  } else if (status == 401 || status == 403) {
    acct.state = orch::AccountState::ToolError;
    acct.note = providerWords(errBody);
  }
}

// Lane E2-C6: why a request gave no verdict: the status a whole answer came with, else 1 (no whole answer: a
// timeout, a dropped connection, a cut body).
uint16_t missOf(int status, bool complete, uint16_t base = 0) {
  return complete && status > 0 ? (uint16_t)(base + status) : 1;
}

}  // namespace

void DiscoveryExtras::finish(int status, bool complete, orch::ConnectorRegistry& r) {
  const Kind k = cur_;
  cur_ = Kind::None;
  std::shared_ptr<Readers> rd;
  rd.swap(rd_);
  if (k == Kind::None || !rd) return;
  if (k == Kind::Whoami) return finishWhoami(*rd, status, complete, r);
  if (checks_.empty()) return;
  if (k == Kind::Tools) return finishTools(*rd, status, complete, r);
  const bool ok = whole(status, complete, rd->callJs) && rd->call.sawContent;
  if (!ok && status != 401 && status != 403) return endAsk(r, 0, missOf(status, complete));   // lane E2-C6
  const Ask a = checks_.front();
  dropCheck(r);
  if (orch::DiscoveredConnector* c = r.find(a.connector))
    for (auto& acct : c->accounts)
      if (acct.cred == a.cred) checkAnswered(acct, status, ok, rd->call, rd->errBody);
}

void DiscoveryExtras::finishWhoami(Readers& rd, int status, bool complete, orch::ConnectorRegistry& r) {
  whoami_ = false;
  r.noteKeyAnswer(status);   // lane E2-Z79: a 200 is an accepted key, a 401 a refused one
  const bool ok = whole(status, complete, rd.whoJs) && rd.who.sawRoot;
  r.orgName = ok ? orch::regClip(oneLine(rd.who.org), orch::kRegMaxOrgName) : std::string();
  r.workspaceName = ok ? orch::regClip(oneLine(rd.who.ws), orch::kRegMaxOrgName) : std::string();
}

// A check's tools answer: the check itself goes on the next pass when there is a tool it can run; otherwise it
// ends (ruling 158 A5) and the page says why.
void DiscoveryExtras::finishTools(Readers& rd, int status, bool complete, orch::ConnectorRegistry& r) {
  const std::string conn = checks_.front().connector;
  if (status == 200) r.accepted = true;   // a tools read's 401 is that connector's sign-in, never the key (ruling 178)
  const bool read = whole(status, complete, rd.toolsJs) && rd.tools.sawArray &&
                    orch::setToolMarks(r, conn, marksOf(rd.tools), rd.tools.listed, rd.tools.readOnly);
  const orch::DiscoveredConnector* c = r.find(conn);
  if (!read) endChecks(r, conn, missOf(status, complete, orch::kEndTools));   // one tools read for all of its asks
  else if (!c || orch::checkTool(*c).empty()) endChecks(r, conn, 0);
}

// ---- the two tools ------------------------------------------------------------------------------------------

bool ConnectorTools::answer(const ToolCall& call, const TurnCtx& turn, ToolOutput& out) {
  const bool lister = call.name == kConnectorToolsName, caller = call.name == kConnectorCallName;
  if (!lister && !caller) return false;
  out = ToolOutput{};
  out.id = call.id;
  out.name = call.name;
  last_ = CallAnswer{};
  if (!ownerTurn(turn)) {   // (a): never in another turn's list, and refused anyway
    refuse(out, tr::kConnOwner);
    return true;
  }
  if (lister) listTools(call, out);
  else callTool(call, turn, out);
  return true;
}

namespace {

// The answer's bytes until it closes (true) or the deadline passes; a pace at every chunk and at least every
// kConnectorPaceGapMs while waiting.
bool readLoop(const ConnectorIo& io, uint32_t deadline, HeadSplit& head,
              const std::function<void(const char*, size_t)>& onBody, bool& timedOut) {
  uint32_t lastPace = io.nowMs();
  char buf[1024];
  for (;;) {
    if ((int32_t)(io.nowMs() - deadline) >= 0) {
      timedOut = true;
      return false;
    }
    const int r = io.read(buf, sizeof buf);
    if (r < 0) return true;
    if (r > 0) head.feed(buf, (size_t)r, onBody);
    else if (io.idle) io.idle();
    if (io.pace && (r > 0 || (uint32_t)(io.nowMs() - lastPace) >= kConnectorPaceGapMs)) {
      io.pace();
      lastPace = io.nowMs();
    }
  }
}

// connector_tools' line for one tool: its name, ro or changes, its parameters (* required).
std::string toolLine(const ToolRow& t) {
  std::string line = "- " + safeName(t.name) + (t.readOnly ? tr::kConnRo : tr::kConnChanges) + ":";
  for (const auto& p : t.params)
    line += " " + safeName(p.name) + " " + safeName(p.type.empty() ? std::string("any") : p.type) + (p.required ? "*" : "");
  return t.paramsCut ? line + " ..." : line;
}

// The provider's words for one tool (outside text, fenced by the caller); with `full`, each parameter's too.
std::string toolWords(const ToolRow& t, bool full) {
  std::string d = safeName(t.name) + ": " + oneLine(t.desc) + (t.descCut ? "..." : "");
  if (!full) return d;
  for (const auto& p : t.params) {
    d += "\n  " + safeName(p.name) + ": " + oneLine(p.desc) + (p.descCut ? "..." : "");
    for (size_t i = 0; i < p.oneOf.size(); ++i)
      d += (i ? "|" : " [") + oneLine(p.oneOf[i]) + (i + 1 == p.oneOf.size() ? "]" : "");
  }
  return d;
}

// Not a whole answer: another status by its number; a 200 cut short or the deadline: no answer in time; else the
// connection (no slot, no connect).
// connector_tools' answer: the device's part (names, marks, parameters), then the provider's descriptions fenced.
void renderTools(const orch::DiscoveredConnector& c, const ToolsReader& rd, const std::string& want, ToolOutput& out) {
  std::string own = safeName(c.name) + ": " + accountsLine(c) + "\n" + tr::kConnTools + "\n", descs;
  for (const auto& t : rd.rows) {
    if (!want.empty() && t.name != want) continue;
    const std::string line = toolLine(t), d = toolWords(t, !want.empty());
    if (own.size() + line.size() + 1 > kConnectorListMax / 2 || descs.size() + d.size() + 1 > kConnectorListMax / 2) break;
    own += line + "\n";
    descs += (descs.empty() ? "" : "\n") + d;
  }
  if (want.empty() && rd.listed > rd.rows.size()) own += std::to_string(rd.listed - rd.rows.size()) + tr::kConnMoreTools + "\n";
  if (!want.empty() && descs.empty()) return refuse(out, tr::kConnNoTool);
  out.text = own + agent::fenceOutsideContent(descs);
  out.outside = true;   // the descriptions were written by a third party
}

// (c) only a tool the registry holds as read-only runs, on its exact whole name ("" when it may run). The registry
// keeps no other tool, so a changing tool, a name over the bound or a tool past a full store is never held.
std::string markRefusal(const orch::DiscoveredConnector& c, const std::string& tool) {
  if (!c.marksRead) return tr::kConnUnread;
  if (c.mark(tool)) return std::string();
  return c.marksFull ? tr::kConnFull : tr::kConnNotHeld;
}

// The account a call names, or the only one; null when there are several and none (or an unknown one) is named.
const orch::DiscoveredAccount* pickAccount(const orch::DiscoveredConnector& c, const std::string& account) {
  if (account.empty()) return c.accounts.size() == 1 ? &c.accounts[0] : nullptr;
  return byShownName(c.accounts, account, [](const orch::DiscoveredAccount& x) { return x.cred; });
}

std::string failureLine(int status, bool timedOut, bool noConnect = false) {
  if (status > 0 && status != 200) return tr::kConnHttp + std::to_string(status) + tr::kConnNoRetry;
  if (status == 200 || timedOut) return tr::kConnTimeout;
  return noConnect ? tr::kConnNoConnect : tr::kConnBusy;
}

}  // namespace

ConnectorTools::Sent ConnectorTools::exchange(const ConnectorRequest& q,
                                              const std::function<void(const char*, size_t)>& onBody) {
  const ConnectorIo& io = d_.io;
  Sent s;
  const uint32_t deadline = io.nowMs() + kConnectorCallDeadlineMs;
  const ConnectorOpen opened = io.open ? io.open(q.method, q.path, q.body, deadline) : ConnectorOpen::Busy;
  if (opened != ConnectorOpen::Sent) {
    s.timedOut = (int32_t)(io.nowMs() - deadline) >= 0;
    s.noConnect = opened == ConnectorOpen::NoConnect;
    return s;
  }
  if (io.pace) io.pace();   // one tick after the request (the E2-Z72 rule)
  HeadSplit head;
  const bool closed = readLoop(io, deadline, head, onBody, s.timedOut);
  io.close();
  s.status = head.inBody ? head.status : 0;
  s.rate = head.rate;
  s.whole = closed && head.inBody;
  return s;
}

void ConnectorTools::log(const Sent& s, const std::string& line) {
  if (d_.noteHeaders && !s.rate.empty()) d_.noteHeaders(s.rate);
  if (d_.log) d_.log(line + " -> " + std::to_string(s.status));   // statuses and counts only, never content
}

const orch::DiscoveredConnector* ConnectorTools::resolve(const std::string& name, orch::ConnectorRegistry& reg,
                                                         ToolOutput& out) {
  if (!d_.snapshot || !d_.snapshot(reg)) {
    if (d_.requestSweep) d_.requestSweep();
    refuse(out, tr::kConnOtherKey);
    return nullptr;
  }
  const orch::DiscoveredConnector* c = connectorOf(reg, name);
  if (!c) refuse(out, tr::kConnUnknown + foundNames(reg));
  return c;
}

void ConnectorTools::listTools(const ToolCall& call, ToolOutput& out) {
  JsonDocument a;
  if (deserializeJson(a, call.argsJson) || !a.is<JsonObject>()) a.to<JsonObject>();
  const std::string want = argString(a.as<JsonObjectConst>(), "tool");
  orch::ConnectorRegistry reg;
  const orch::DiscoveredConnector* c = resolve(argString(a.as<JsonObjectConst>(), "connector"), reg, out);
  if (!c) return;
  ToolsReader rd;
  rd.want = want;
  JsonScan js(rd);
  const Sent s = exchange({"GET", "/v1/connectors/" + orch::pathSegment(c->name) + "/tools", std::string()},
                          [&js](const char* p, size_t n) { js.feed(p, n); });
  log(s, "connector_tools " + safeName(c->name));
  if (!whole(s.status, s.whole, js) || !rd.sawArray) return refuse(out, failureLine(s.status, s.timedOut, s.noConnect));
  const std::string conn = c->name;
  const std::vector<orch::ConnectorToolMark> marks = marksOf(rd);
  if (d_.update)
    d_.update([&](orch::ConnectorRegistry& r) { (void)orch::setToolMarks(r, conn, marks, rd.listed, rd.readOnly); });
  renderTools(*c, rd, want, out);
}

// (c) the provider's read-only mark, never the tool's name. Tools never read: refused, sent to the lister (the tools
// answer is up to 127 KB and the call's own up to 600 KB: one request a tool call keeps each within its deadline).
// (d) consent: the head this turn really uses, not the stored pin. (e) the spend ceiling and the monthly limit.
// (f) the arguments as the head gave them: one object under kConnectorArgsMax.
std::string ConnectorTools::admitted(const orch::DiscoveredConnector& c, const std::string& tool, bool mayGo,
                                     JsonVariantConst given, std::string& argJson) {
  std::string why = markRefusal(c, tool);
  if (!why.empty()) return why;
  if (!mayGo) why = std::string(tr::kConnConsent) + tr::kConnNotMade;   // lane E2-C8 (ruling 188)
  else if (!orch::paidCallAllowed(orch::SpendSeam::Wire)) why = orch::kSpendFrozenError;
  else if (d_.overBudget && d_.overBudget(kConnectorProvider)) why = tr::kConnLimitMonth;
  else if (!given.isNull() && !given.is<JsonObjectConst>()) why = tr::kConnArgs;
  if (why.empty()) {
    argJson = "{}";
    if (!given.isNull()) {
      argJson.clear();
      serializeJson(given, argJson);
    }
    if (argJson.size() > kConnectorArgsMax) why = tr::kConnArgs;
  }
  return why;
}

// The state, no words (only the page's Check keeps the provider's words), and how this call ended.
void ConnectorTools::setAccount(const std::string& conn, const std::string& cred, orch::AccountState st, uint16_t end) {
  if (!d_.update) return;
  d_.update([&](orch::ConnectorRegistry& r) {
    if (orch::DiscoveredConnector* rc = r.find(conn))
      for (auto& x : rc->accounts)
        if (x.cred == cred) {
          x.state = st;
          x.note.clear();
          x.end = end;
        }
  });
}

// (g) every answer but a whole 200, by its status.
void ConnectorTools::failed(const Sent& s, const std::string& errBody, const std::string& conn, const std::string& cred,
                            ToolOutput& out) {
  const std::string http = tr::kConnHttp + std::to_string(s.status);
  const std::string said =
      errBody.empty() ? std::string() : "\n" + agent::fenceOutsideContent(clipUtf8(oneLine(errBody), kConnectorErrorMax));
  if (s.status == 401 || s.status == 403) {   // the account's sign-in, as the 12 Dec probe saw: the key is not marked
    setAccount(conn, cred, orch::AccountState::ToolError, (uint16_t)s.status);
    refuse(out, http + tr::kConnKeyKept + said);
  } else if (s.status == 404) {
    if (d_.update)
      d_.update([&](orch::ConnectorRegistry& r) {
        if (orch::DiscoveredConnector* rc = r.find(conn)) rc->stale = true;
      });
    if (d_.requestSweep) d_.requestSweep();
    return refuse(out, http + tr::kConnStale);
  } else if (s.status == 429) {
    std::string wait;
    for (const auto& h : s.rate)
      if (h.first == "retry-after") wait = tr::kConnWait + safeName(h.second);
    return refuse(out, http + tr::kConnWindow + rateLimitSlug(rateLimitFromHeaders(s.rate)) + wait);
  } else if (s.status > 0 && s.status != 200) {
    refuse(out, failureLine(s.status, false) + said);
  } else {
    return refuse(out, failureLine(s.status, s.timedOut, s.noConnect));
  }
  out.outside = !said.empty();   // the provider's own words are outside text
  if (out.outside) out.connector = kConnectorProvider;   // ... from the connector's provider: the fail-over guard
}

void ConnectorTools::callTool(const ToolCall& call, const TurnCtx& turn, ToolOutput& out) {
  JsonDocument a;
  if (deserializeJson(a, call.argsJson) || !a.is<JsonObject>()) a.to<JsonObject>();
  JsonObjectConst args = a.as<JsonObjectConst>();
  const std::string tool = argString(args, "tool"), account = argString(args, "account");
  orch::ConnectorRegistry reg;
  const orch::DiscoveredConnector* c = resolve(argString(args, "connector"), reg, out);
  if (!c) return;
  const orch::DiscoveredAccount* acct = pickAccount(*c, account);   // (b) the account: named, or the only one
  if (!acct) return refuse(out, tr::kConnPick + accountsLine(*c).substr(std::strlen(tr::kConnAccounts)));
  std::string argJson;   // (d) the head this turn really uses (a fall-back changes it), not the stored pin
  const auto mayGo = [&] { return connectorAnswerShown(kConnectorProvider, turn, [&reg](const std::string&) { return reg.shareOtherHeads; }); };
  const std::string why = admitted(*c, tool, mayGo(), args["arguments"], argJson);
  if (!why.empty()) return refuse(out, why);
  const std::string conn = c->name, cred = acct->cred, toolName = c->mark(tool)->name;   // the path: registry entries
  CallReader rd;
  JsonScan js(rd);
  std::string errBody;   // a non-200 answer's first bytes, as the provider gave them
  const Sent s = exchange({"POST",
                           "/v1/connectors/" + orch::pathSegment(conn) + "/tools/" + orch::pathSegment(toolName) +
                               "/call?credentials_name=" + orch::pathSegment(cred),
                           "{\"arguments\":" + argJson + "}"},
                          [&](const char* p, size_t n) {
                            js.feed(p, n);
                            if (errBody.size() < kConnectorErrorMax)
                              errBody.append(p, std::min(n, kConnectorErrorMax - errBody.size()));
                          });
  last_.status = s.status;
  last_.rateHeaders = s.rate;
  last_.peakHeld = std::max(rd.peak, errBody.size());
  log(s, "connector_call " + safeName(conn) + "/" + safeName(toolName) + ", " + std::to_string(rd.items) + " items");
  (void)d_.snapshot(reg);   // lane E2-FBK1: he may have turned the switch off while the answer was on its way
  if (s.status && !mayGo()) {
    out.text = tr::kConnDropped;
    out.isError = true;
    return;
  }
  if (!(whole(s.status, s.whole, js) && rd.sawContent)) {
    failed(s, errBody, conn, cred, out);
    last_.text = out.text;
    return;
  }
  answered(rd.isError, rd.shown, rd.leftOut, conn, cred, out);
  if (rd.isError || rd.entries() < 0) return;
  out.text = std::to_string(rd.entries()) + tr::kConnEntries + out.text;   // lane E2-C6 (PC-0585)
  last_.text = out.text;
}

// (g) a whole 200: the content items in order, bounded; the tool error by its mark.
void ConnectorTools::answered(bool isError, const std::string& shown, size_t leftOut, const std::string& conn,
                              const std::string& cred, ToolOutput& out) {
  last_.whole = true;
  last_.isError = isError;
  last_.leftOut = leftOut;
  // Only the state: a call's tool error can echo the owner's words, so its text stays in the conversation
  // alone (ruling 158 A6, outside-text-and-injection:1); the page's Check keeps its own text.
  setAccount(conn, cred, isError ? orch::AccountState::ToolError : orch::AccountState::Answers, 200);
  if (isError) {
    out.text = std::string(tr::kConnToolError) + "\n" + agent::fenceOutsideContent(clipUtf8(shown, kConnectorErrorMax));
    out.isError = true;
  } else {
    out.text = agent::fenceOutsideContent(shown);
    if (leftOut) out.text += "\n[" + std::to_string(leftOut) + tr::kConnLeft;
  }
  out.outside = true;
  out.connector = kConnectorProvider;
  last_.text = out.text;
}

}  // namespace plain
}  // namespace agent
