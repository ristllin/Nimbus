// Lane E2-C2: the connector line and the two connector tools (plain/connectors.h; rulings 152 and 153).
// Every model-facing word comes from plain/texts.h; this file joins, bounds and fences.
#include "nimbus/harness/plain/connectors.h"

#include <ArduinoJson.h>

#include <algorithm>
#include <cstring>

#include "nimbus/harness/jobs.h"   // fenceOutsideContent: the one outside-content fence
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
      for (const auto& a : c.accounts) one.labels.push_back(accountLabel(a));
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

std::vector<HandCard> workingCards(const std::vector<orch::ConnectorInfo>& list,
                                   const std::function<bool(const std::string& provider)>& keyed) {
  std::vector<HandCard> out;
  for (const auto& c : list)
    if (c.enabled && c.kind != "builtin" && c.auth == 1 && keyed && keyed(c.prov))
      out.push_back({c.name, c.prov});
  return out;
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
  std::string text;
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

std::string foundEntry(const FoundConnector& c) {
  std::string e = safeName(c.name) + " (";
  for (size_t i = 0; i < c.labels.size(); ++i) e += (i ? ", \"" : "\"") + c.labels[i] + "\"";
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
  }
  return out;
}

std::string turnHeadProvider(const TurnCtx& turn) { return turn.host; }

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

// ---- a streaming JSON reader for the provider's answers ------------------------------------------------
// It walks JSON fed in arbitrary chunks and hands each string's bytes on as they arrive (a 280 KB text is never
// held), each other scalar whole (short), and each container's close. The path is the chain of member keys.
namespace {

class JsonStream {
 public:
  struct Frame {
    bool array = false;
    bool expectKey = false;
    std::string key;      // the member key that named this container ("" in an array)
    std::string member;   // an object's member being read
  };
  struct Sink {
    virtual void onStrBegin(const JsonStream&) {}
    virtual void onStrBytes(const JsonStream&, const char*, size_t) {}
    virtual void onStrEnd(const JsonStream&) {}
    virtual void onScalar(const JsonStream&, const std::string&) {}
    virtual void onClose(const JsonStream&, const Frame&) {}

   protected:
    ~Sink() = default;
  };
  static constexpr size_t kMaxDepth = 16;
  explicit JsonStream(Sink& s) : sink_(s) {}
  void feed(const char* p, size_t n) {
    for (size_t i = 0; i < n && !failed_; ++i) put(p[i]);
    flush();
  }
  bool failed() const { return failed_; }
  bool done() const { return done_; }
  size_t depth() const { return stack_.size() + over_; }
  // frame(i).key, "" past the stored frames.
  const std::string& keyAt(size_t i) const { return i < stack_.size() ? stack_[i].key : empty_; }
  bool arrayAt(size_t i) const { return i < stack_.size() && stack_[i].array; }
  // The member key of the value being read ("" in an array or past the stored frames).
  const std::string& member() const {
    return (over_ || stack_.empty() || stack_.back().array) ? empty_ : stack_.back().member;
  }

 private:
  enum class St : uint8_t { Value, Str, Esc, Uni, Lit };
  void flush() {
    if (!chunk_.empty() && !isKey_) sink_.onStrBytes(*this, chunk_.data(), chunk_.size());
    if (!isKey_) chunk_.clear();
  }
  void emit(const char* p, size_t n) {
    if (isKey_) {
      if (chunk_.size() + n <= 64) chunk_.append(p, n);
      return;
    }
    chunk_.append(p, n);
    if (chunk_.size() >= 256) flush();
  }
  void code(uint32_t cp) {
    char b[4];
    size_t n = 0;
    if (cp < 0x80) b[n++] = (char)cp;
    else if (cp < 0x800) {
      b[n++] = (char)(0xC0 | (cp >> 6));
      b[n++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
      b[n++] = (char)(0xE0 | (cp >> 12));
      b[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
      b[n++] = (char)(0x80 | (cp & 0x3F));
    } else {
      b[n++] = (char)(0xF0 | (cp >> 18));
      b[n++] = (char)(0x80 | ((cp >> 12) & 0x3F));
      b[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
      b[n++] = (char)(0x80 | (cp & 0x3F));
    }
    emit(b, n);
  }
  void beginValue() {
    if (done_) failed_ = true;
  }
  void endValue() {
    if (stack_.empty() && !over_) done_ = true;
    else if (!over_ && !stack_.back().array) stack_.back().expectKey = true;   // a member's value ended
  }
  void open(bool array) {
    beginValue();
    if (stack_.size() >= kMaxDepth || over_) {
      ++over_;
      return;
    }
    Frame f;
    f.array = array;
    f.expectKey = !array;
    f.key = (!stack_.empty() && !stack_.back().array) ? stack_.back().member : std::string();
    stack_.push_back(std::move(f));
  }
  void close(bool array) {
    if (over_) {
      --over_;
      if (!over_) endValue();
      return;
    }
    if (stack_.empty() || stack_.back().array != array) {
      failed_ = true;
      return;
    }
    const Frame f = stack_.back();
    sink_.onClose(*this, f);
    stack_.pop_back();
    endValue();
  }
  void endString() {
    flush();
    if (isKey_) {
      if (!over_ && !stack_.empty()) stack_.back().member = chunk_;
      chunk_.clear();
    } else {
      sink_.onStrEnd(*this);
      endValue();
    }
    isKey_ = false;
    st_ = St::Value;
  }
  void putStr(char c) {
    if (c == '"') endString();
    else if (c == '\\') st_ = St::Esc;
    else emit(&c, 1);
  }
  void putEsc(char c) {
    static const char kFrom[] = "\"\\/bfnrt";
    static const char kTo[] = "\"\\/\b\f\n\r\t";
    const char* at = c ? std::strchr(kFrom, c) : nullptr;
    st_ = St::Str;
    if (c == 'u') {
      st_ = St::Uni;
      uni_ = 0;
      uniLeft_ = 4;
    } else if (at) {
      emit(&kTo[at - kFrom], 1);
    } else {
      failed_ = true;
    }
  }
  static int hexOf(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
  }
  void putUni(char c) {
    const int v = hexOf(c);
    if (v < 0) {
      failed_ = true;
      return;
    }
    uni_ = (uni_ << 4) | (uint32_t)v;
    if (--uniLeft_) return;
    st_ = St::Str;
    if (uni_ >= 0xD800 && uni_ < 0xDC00) {
      high_ = uni_;
      return;
    }
    if (uni_ >= 0xDC00 && uni_ < 0xE000 && high_) code(0x10000 + ((high_ - 0xD800) << 10) + (uni_ - 0xDC00));
    else code(uni_);
    high_ = 0;
  }
  static bool litChar(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || c == '.' || c == '-' || c == '+' || c == 'E';
  }
  // A literal's next byte; false when the literal ended (the byte is then read as structure).
  bool putLit(char c) {
    if (litChar(c)) {
      if (lit_.size() < 32) lit_ += c;
      return true;
    }
    sink_.onScalar(*this, lit_);
    endValue();
    st_ = St::Value;
    return false;
  }
  void beginString() {
    isKey_ = !over_ && !stack_.empty() && !stack_.back().array && stack_.back().expectKey;
    if (isKey_) {
      stack_.back().expectKey = false;   // the value comes next
      chunk_.clear();
    } else {
      beginValue();
      sink_.onStrBegin(*this);
    }
    st_ = St::Str;
  }
  static bool skipped(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == ',' || c == ':'; }
  static bool litStart(char c) { return (c >= '0' && c <= '9') || c == '-' || c == 't' || c == 'f' || c == 'n'; }
  void putValue(char c) {
    if (skipped(c)) return;
    if (c == '{' || c == '[') return open(c == '[');
    if (c == '}' || c == ']') return close(c == ']');
    if (c == '"') return beginString();
    if (litStart(c)) {
      beginValue();
      lit_.assign(1, c);
      st_ = St::Lit;
      return;
    }
    failed_ = true;
  }
  void put(char c) {
    switch (st_) {
      case St::Str: return putStr(c);
      case St::Esc: return putEsc(c);
      case St::Uni: return putUni(c);
      case St::Lit:
        if (putLit(c)) return;
        break;   // the literal ended: c is structure
      default: break;
    }
    putValue(c);
  }
  Sink& sink_;
  std::vector<Frame> stack_;
  size_t over_ = 0;
  St st_ = St::Value;
  bool isKey_ = false;
  bool failed_ = false;
  bool done_ = false;
  std::string chunk_, lit_, empty_;
  uint32_t uni_ = 0, high_ = 0;
  int uniLeft_ = 0;
};

// ---- the tools answer: [{name, description, inputSchema{properties, required}, annotations{readOnlyHint}}]
struct Param {
  std::string name, type, desc;
  std::vector<std::string> oneOf;
  bool required = false;
  bool descCut = false;
};
struct ToolRow {
  std::string name, desc;
  bool descCut = false;
  bool readOnly = false;
  std::vector<Param> params;
  std::vector<std::string> required;
  bool paramsCut = false;
};

struct ToolsReader : JsonStream::Sink {
  std::string want;          // one tool's full parameters ("" none)
  size_t descMax = kConnectorDescMax;
  std::vector<ToolRow> rows;   // bounded at kRegMaxToolsPerConnector (names and marks kept for every tool)
  size_t listed = 0;
  int readOnly = 0;
  ToolRow cur;
  Param param;
  std::string* into = nullptr;   // the string being collected
  size_t intoMax = 0;
  bool* intoCut = nullptr;
  std::string scratch;
  bool sawArray = false;

  static bool isType(const std::string& t) { return t != "null"; }
  // Where the value at the stream's position belongs.
  void onStrBegin(const JsonStream& s) override {
    into = nullptr;
    const size_t d = s.depth();
    if (d == 2) return toolField(s.member());
    if (d == 4 && s.keyAt(2) == "inputSchema" && s.keyAt(3) == "required") return target(&scratch, 64, nullptr);
    if (inProps(s)) paramField(s, d);
  }
  void toolField(const std::string& m) {
    if (m == "name") target(&cur.name, 64, nullptr);
    else if (m == "description") target(&cur.desc, descMax, &cur.descCut);
  }
  void paramField(const JsonStream& s, size_t d) {
    const std::string& m = s.member();
    const bool enumValue = (d == 6 && s.keyAt(5) == "enum") || (d == 8 && s.keyAt(7) == "enum");
    if (d == 5 && m == "type") target(&param.type, 24, nullptr);
    else if (d == 7 && s.keyAt(5) == "anyOf" && m == "type") target(&scratch, 24, nullptr);
    else if (d == 5 && m == "description" && wantThis()) target(&param.desc, kConnectorParamDescMax, &param.descCut);
    else if (enumValue) target(&scratch, 32, nullptr);
  }
  static bool inProps(const JsonStream& s) { return s.keyAt(2) == "inputSchema" && s.keyAt(3) == "properties"; }
  bool wantThis() const { return !want.empty(); }   // kept for every tool while one is asked for (name order)
  void target(std::string* to, size_t max, bool* cut) {
    into = to;
    intoMax = max;
    intoCut = cut;
    into->clear();
  }
  void onStrBytes(const JsonStream&, const char* p, size_t n) override {
    if (!into) return;
    const size_t room = into->size() < intoMax + 1 ? intoMax + 1 - into->size() : 0;
    into->append(p, n < room ? n : room);
  }
  void onStrEnd(const JsonStream& s) override {
    if (!into) return;
    if (into->size() > intoMax) {
      *into = clipUtf8(*into, intoMax);
      if (intoCut) *intoCut = true;
    }
    const size_t d = s.depth();
    if (into == &scratch) {
      if (d == 4) cur.required.push_back(scratch);
      else if (d == 7 && isType(scratch) && param.type.empty()) param.type = scratch;
      else if ((d == 6 || d == 8) && param.oneOf.size() < 8) param.oneOf.push_back(scratch);
    }
    into = nullptr;
  }
  void onScalar(const JsonStream& s, const std::string& v) override {
    if (s.depth() == 3 && s.keyAt(2) == "annotations" && s.member() == "readOnlyHint") cur.readOnly = v == "true";
  }
  void onClose(const JsonStream& s, const JsonStream::Frame& f) override {
    const size_t d = s.depth();   // the closing frame is the last one
    if (d == 1 && f.array) sawArray = true;
    if (d == 5 && inProps(s)) closeParam(f.key);
    else if (d == 2 && !f.array && s.arrayAt(0)) closeTool();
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
struct CallReader : JsonStream::Sink {
  size_t cap = kConnectorResultMax;
  std::string shown;     // whole items in order (the first one cut at a UTF-8 boundary when alone too long)
  std::string cur;       // the item being read, at most what may still be shown (+1 to see it overflow)
  size_t curBytes = 0;   // the item's text bytes, all of them
  size_t dataBytes = 0;  // an image's, a sound's or a resource's bytes (never kept)
  std::string type;
  bool inText = false;
  bool stopped = false;  // an item did not fit: the rest is counted only
  size_t items = 0;
  size_t leftOut = 0;
  size_t peak = 0;
  bool isError = false;
  bool sawContent = false;

  static bool inItem(const JsonStream& s) { return s.keyAt(1) == "content" && s.arrayAt(1); }
  void onStrBegin(const JsonStream& s) override {
    inText = false;
    if (s.depth() == 3 && inItem(s) && s.member() == "text") inText = true;
    if (s.depth() == 3 && inItem(s) && s.member() == "type") type.clear();
  }
  void onStrBytes(const JsonStream& s, const char* p, size_t n) override {
    if (s.depth() == 3 && inItem(s) && s.member() == "type") {
      if (type.size() < 24) type.append(p, std::min(n, (size_t)24 - type.size()));
      return;
    }
    if (inText) {
      curBytes += n;
      const size_t limit = stopped ? 0 : cap - std::min(cap, shown.size()) + 1;
      if (cur.size() < limit) cur.append(p, std::min(n, limit - cur.size()));
      peak = std::max(peak, shown.size() + cur.size());
      return;
    }
    const std::string& m = s.member();
    const bool payload = (s.depth() == 3 && m == "data") || (s.depth() == 4 && s.keyAt(3) == "resource" && (m == "blob" || m == "text"));
    if (payload && inItem(s)) dataBytes += n;   // an image's, a sound's or a resource's bytes: counted, never kept
  }
  void onStrEnd(const JsonStream&) override { inText = false; }
  void onScalar(const JsonStream& s, const std::string& v) override {
    if (s.depth() == 3 && s.keyAt(1) == "metadata" && s.keyAt(2) == "mcp_meta" && s.member() == "isError")
      isError = v == "true";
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
  void onClose(const JsonStream& s, const JsonStream::Frame& f) override {
    if (s.depth() == 2 && f.array && f.key == "content") sawContent = true;
    if (!(s.depth() == 3 && inItem(s) && !f.array)) return;
    if (!curBytes && type != "text") {
      std::string kind = safeName(type.empty() ? std::string("item") : type);
      const std::string mark = std::string(tr::kConnHidden) + kind + ", " + std::to_string(dataBytes) + " B]";
      add(mark, mark.size());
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
const orch::DiscoveredConnector* connectorOf(const orch::ConnectorRegistry& r, const std::string& name) {
  const orch::DiscoveredConnector* c = r.find(name);
  return c && !c->accounts.empty() && c->active ? c : nullptr;   // an inactive connector is not offered
}

std::string argString(JsonObjectConst a, const char* k) {
  JsonVariantConst v = a[k];
  return v.is<const char*>() ? std::string(v.as<const char*>()) : std::string();
}

// GET /v1/whoami: {organization:{name, ...}, workspace:{name, ...}, ...}; only the two names are read.
struct WhoamiReader : JsonStream::Sink {
  std::string org, ws, *into = nullptr;
  bool sawRoot = false;
  void onStrBegin(const JsonStream& s) override {
    into = nullptr;
    if (s.depth() != 2 || s.member() != "name") return;
    if (s.keyAt(1) == "organization") into = &org;
    else if (s.keyAt(1) == "workspace") into = &ws;
    if (into) into->clear();
  }
  void onStrBytes(const JsonStream&, const char* p, size_t n) override {
    if (into && into->size() < orch::kRegMaxOrgName + 4) into->append(p, std::min(n, orch::kRegMaxOrgName + 4 - into->size()));
  }
  void onStrEnd(const JsonStream&) override { into = nullptr; }
  void onClose(const JsonStream& s, const JsonStream::Frame& f) override {
    if (s.depth() == 1 && !f.array) sawRoot = true;
  }
};

}  // namespace

// ---- the discovery sweep's extra requests ------------------------------------------------------------------
struct DiscoveryExtras::Readers {
  ToolsReader tools;
  CallReader call;
  WhoamiReader who;
  JsonStream toolsJs{tools}, callJs{call}, whoJs{who};
  std::string errBody;
};

bool DiscoveryExtras::askCheck(const orch::ConnectorRegistry& r, const std::string& connector, const std::string& cred) {
  const orch::DiscoveredConnector* c = r.find(connector);
  bool known = false;
  if (c && c->active)
    for (const auto& a : c->accounts) known = known || a.cred == cred;
  if (!known) return false;
  for (const Ask& a : checks_)
    if (a.connector == connector && a.cred == cred) return true;
  if (checks_.size() < 8) checks_.push_back({connector, cred});
  return true;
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
      checks_.erase(checks_.begin());
      continue;
    }
    if (c->marks.empty()) {
      cur_ = Kind::Tools;
      out = {"GET", "/v1/connectors/" + orch::pathSegment(c->name) + "/tools", std::string()};
      return true;
    }
    tool_ = orch::checkTool(*c);
    if (tool_.empty()) {   // no read-only tool that needs no argument: it stays "not checked" (the page says why)
      checks_.erase(checks_.begin());
      continue;
    }
    cur_ = Kind::Check;
    out = {"POST",
           "/v1/connectors/" + orch::pathSegment(c->name) + "/tools/" + orch::pathSegment(tool_) +
               "/call?credentials_name=" + orch::pathSegment(a.cred),
           "{\"arguments\":{}}"};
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
std::vector<orch::ConnectorToolMark> marksOf(const ToolsReader& rd) {
  std::vector<orch::ConnectorToolMark> marks;
  for (const auto& t : rd.rows) {
    bool noArgs = t.required.empty();
    for (const auto& p : t.params) noArgs = noArgs && !p.required;
    marks.push_back({t.name, t.readOnly, noArgs});
  }
  return marks;
}

bool whole(int status, bool complete, const JsonStream& js) { return status == 200 && complete && !js.failed() && js.done(); }

// A check's answer: "answers" or "tool error" by the mark; a 401 or 403 is the account's sign-in (12 Dec).
void checkAnswered(orch::DiscoveredAccount& acct, int status, bool ok, const CallReader& call, const std::string& errBody) {
  if (ok) {
    acct.state = call.isError ? orch::AccountState::ToolError : orch::AccountState::Answers;
    acct.note = call.isError ? orch::regClip(oneLine(call.shown), orch::kRegMaxNote) : std::string();
  } else if (status == 401 || status == 403) {
    acct.state = orch::AccountState::ToolError;
    acct.note = orch::regClip(oneLine(errBody), orch::kRegMaxNote);
  }
}

}  // namespace

void DiscoveryExtras::finish(int status, bool complete, orch::ConnectorRegistry& r) {
  const Kind k = cur_;
  cur_ = Kind::None;
  std::shared_ptr<Readers> rd;
  rd.swap(rd_);
  if (k == Kind::None || !rd) return;
  if (k == Kind::Whoami) {
    whoami_ = false;
    const bool ok = whole(status, complete, rd->whoJs) && rd->who.sawRoot;
    r.orgName = ok ? orch::regClip(oneLine(rd->who.org), orch::kRegMaxOrgName) : std::string();
    r.workspaceName = ok ? orch::regClip(oneLine(rd->who.ws), orch::kRegMaxOrgName) : std::string();
    return;
  }
  if (checks_.empty()) return;
  const Ask a = checks_.front();
  if (k == Kind::Tools) {   // the check itself goes on the next pass; no tools: given up (the button asks again)
    if (whole(status, complete, rd->toolsJs) && rd->tools.sawArray)
      (void)orch::setToolMarks(r, a.connector, marksOf(rd->tools), rd->tools.listed, rd->tools.readOnly);
    else
      checks_.erase(checks_.begin());
    return;
  }
  checks_.erase(checks_.begin());
  orch::DiscoveredConnector* c = r.find(a.connector);
  const bool ok = whole(status, complete, rd->callJs) && rd->call.sawContent;
  if (c)
    for (auto& acct : c->accounts)
      if (acct.cred == a.cred) checkAnswered(acct, status, ok, rd->call, rd->errBody);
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

// (c) the provider's read-only mark, never the tool's name ("" when the tool may run).
std::string markRefusal(const orch::DiscoveredConnector& c, const std::string& tool) {
  const orch::ConnectorToolMark* m = c.mark(tool);
  if (c.marks.empty()) return tr::kConnUnread;
  if (!m) return std::string(tr::kConnNoTool) + (c.marksCut ? std::string(";") + tr::kConnMoreTools : std::string());
  return m->readOnly ? std::string() : std::string(tr::kConnChanging);
}

// The account a call names, or the only one; null when there are several and none (or an unknown one) is named.
const orch::DiscoveredAccount* pickAccount(const orch::DiscoveredConnector& c, const std::string& account) {
  for (const auto& x : c.accounts)
    if (x.cred == account) return &x;
  return account.empty() && c.accounts.size() == 1 ? &c.accounts[0] : nullptr;
}

std::string failureLine(int status, bool timedOut) {
  if (status > 0 && status != 200) return tr::kConnHttp + std::to_string(status) + tr::kConnNoRetry;
  return status == 200 || timedOut ? tr::kConnTimeout : tr::kConnBusy;
}

}  // namespace

ConnectorTools::Sent ConnectorTools::exchange(const ConnectorRequest& q,
                                              const std::function<void(const char*, size_t)>& onBody) {
  const ConnectorIo& io = d_.io;
  Sent s;
  const uint32_t deadline = io.nowMs() + kConnectorCallDeadlineMs;
  if (!io.open || !io.open(q.method, q.path, q.body, deadline)) {
    s.timedOut = (int32_t)(io.nowMs() - deadline) >= 0;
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

void ConnectorTools::note(const Sent& s, const std::string& line) {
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
  JsonStream js(rd);
  const Sent s = exchange({"GET", "/v1/connectors/" + orch::pathSegment(c->name) + "/tools", std::string()},
                          [&js](const char* p, size_t n) { js.feed(p, n); });
  note(s, "connector_tools " + safeName(c->name));
  if (!whole(s.status, s.whole, js) || !rd.sawArray) return refuse(out, failureLine(s.status, s.timedOut));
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
  if (!mayGo) why = tr::kConnConsent;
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

void ConnectorTools::setAccount(const std::string& conn, const std::string& cred, orch::AccountState st,
                                const std::string& providerText) {
  if (!d_.update) return;
  d_.update([&](orch::ConnectorRegistry& r) {
    if (orch::DiscoveredConnector* rc = r.find(conn))
      for (auto& x : rc->accounts)
        if (x.cred == cred) {
          x.state = st;
          x.note = orch::regClip(oneLine(providerText), orch::kRegMaxNote);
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
    setAccount(conn, cred, orch::AccountState::ToolError, errBody);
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
    return refuse(out, failureLine(s.status, s.timedOut));
  }
  out.outside = !said.empty();   // the provider's own words are outside text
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
  const bool mayGo = turnHeadProvider(turn) == kConnectorProvider || reg.shareOtherHeads;
  const std::string why = admitted(*c, tool, mayGo, args["arguments"], argJson);
  if (!why.empty()) return refuse(out, why);
  const std::string conn = c->name, cred = acct->cred, toolName = c->mark(tool)->name;   // the path: registry entries
  CallReader rd;
  JsonStream js(rd);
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
  note(s, "connector_call " + safeName(conn) + "/" + safeName(toolName) + ", " + std::to_string(rd.items) + " items");
  if (!(whole(s.status, s.whole, js) && rd.sawContent)) {
    failed(s, errBody, conn, cred, out);
    last_.text = out.text;
    return;
  }
  answered(rd.isError, rd.shown, rd.leftOut, conn, cred, out);
}

// (g) a whole 200: the content items in order, bounded; the tool error by its mark.
void ConnectorTools::answered(bool isError, const std::string& shown, size_t leftOut, const std::string& conn,
                              const std::string& cred, ToolOutput& out) {
  last_.whole = true;
  last_.isError = isError;
  last_.leftOut = leftOut;
  setAccount(conn, cred, isError ? orch::AccountState::ToolError : orch::AccountState::Answers,
             isError ? shown : std::string());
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
