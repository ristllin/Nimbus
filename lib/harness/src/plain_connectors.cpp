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
  void put(char c) {
    switch (st_) {
      case St::Str:
        if (c == '"') {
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
        } else if (c == '\\') {
          st_ = St::Esc;
        } else {
          emit(&c, 1);
        }
        return;
      case St::Esc: {
        st_ = St::Str;
        const char* from = "\"\\/bfnrt";
        const char* to = "\"\\/\b\f\n\r\t";
        const char* at = std::strchr(from, c);
        if (c == 'u') {
          st_ = St::Uni;
          uni_ = 0;
          uniLeft_ = 4;
        } else if (at && c) {
          emit(&to[at - from], 1);
        } else {
          failed_ = true;
        }
        return;
      }
      case St::Uni: {
        int v = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
        if (v < 0) {
          failed_ = true;
          return;
        }
        uni_ = (uni_ << 4) | (uint32_t)v;
        if (--uniLeft_) return;
        st_ = St::Str;
        if (uni_ >= 0xD800 && uni_ < 0xDC00) {
          high_ = uni_;
        } else if (uni_ >= 0xDC00 && uni_ < 0xE000 && high_) {
          code(0x10000 + ((high_ - 0xD800) << 10) + (uni_ - 0xDC00));
          high_ = 0;
        } else {
          code(uni_);
          high_ = 0;
        }
        return;
      }
      case St::Lit:
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || c == '.' || c == '-' || c == '+' || c == 'E') {
          if (lit_.size() < 32) lit_ += c;
          return;
        }
        sink_.onScalar(*this, lit_);
        endValue();
        st_ = St::Value;
        break;   // c is structural: read below
      default: break;
    }
    if (c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == ',' || c == ':') return;
    if (c == '{' || c == '[') return open(c == '[');
    if (c == '}' || c == ']') return close(c == ']');
    if (c == '"') {
      isKey_ = !over_ && !stack_.empty() && !stack_.back().array && stack_.back().expectKey;
      if (isKey_) {
        stack_.back().expectKey = false;   // the value comes next
        chunk_.clear();
      } else {
        beginValue();
        sink_.onStrBegin(*this);
      }
      st_ = St::Str;
      return;
    }
    if ((c >= '0' && c <= '9') || c == '-' || c == 't' || c == 'f' || c == 'n') {
      beginValue();
      lit_.assign(1, c);
      st_ = St::Lit;
      return;
    }
    failed_ = true;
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
    const std::string& m = s.member();
    if (d == 2 && m == "name") target(&cur.name, 64, nullptr);
    else if (d == 2 && m == "description") target(&cur.desc, descMax, &cur.descCut);
    else if (d == 4 && s.keyAt(2) == "inputSchema" && s.keyAt(3) == "required") target(&scratch, 64, nullptr);
    else if (d == 5 && inProps(s) && m == "type") target(&param.type, 24, nullptr);
    else if (d == 7 && inProps(s) && s.keyAt(5) == "anyOf" && m == "type") target(&scratch, 24, nullptr);
    else if (d == 5 && inProps(s) && m == "description" && wantThis()) target(&param.desc, kConnectorParamDescMax, &param.descCut);
    else if ((d == 6 && inProps(s) && s.keyAt(5) == "enum") || (d == 8 && inProps(s) && s.keyAt(7) == "enum"))
      target(&scratch, 32, nullptr);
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
    if (d == 5 && inProps(s)) {
      param.name = f.key;
      if (cur.params.size() < kConnectorParamsMax) cur.params.push_back(param);
      else cur.paramsCut = true;
      param = Param();
    } else if (d == 2 && !f.array && s.arrayAt(0)) {
      ++listed;
      if (cur.readOnly) ++readOnly;
      for (auto& p : cur.params)
        p.required = std::find(cur.required.begin(), cur.required.end(), p.name) != cur.required.end();
      if (!want.empty() && cur.name != want)
        for (auto& p : cur.params) p.desc.clear();   // only the asked tool's parameter descriptions are kept
      if (rows.size() < orch::kRegMaxToolsPerConnector && !cur.name.empty()) rows.push_back(std::move(cur));
      cur = ToolRow();
    }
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

void DiscoveryExtras::finish(int status, bool complete, orch::ConnectorRegistry& r) {
  const Kind k = cur_;
  cur_ = Kind::None;
  std::shared_ptr<Readers> rd;
  rd.swap(rd_);
  if (k == Kind::None || !rd) return;
  if (k == Kind::Whoami) {
    whoami_ = false;
    const bool ok = status == 200 && complete && !rd->whoJs.failed() && rd->whoJs.done() && rd->who.sawRoot;
    r.orgName = ok ? orch::regClip(oneLine(rd->who.org), orch::kRegMaxOrgName) : std::string();
    r.workspaceName = ok ? orch::regClip(oneLine(rd->who.ws), orch::kRegMaxOrgName) : std::string();
    return;
  }
  if (checks_.empty()) return;
  const Ask a = checks_.front();
  if (k == Kind::Tools) {
    const bool ok = status == 200 && complete && !rd->toolsJs.failed() && rd->toolsJs.done() && rd->tools.sawArray;
    if (ok) {
      std::vector<orch::ConnectorToolMark> marks;
      for (const auto& t : rd->tools.rows) {
        bool noArgs = t.required.empty();
        for (const auto& p : t.params) noArgs = noArgs && !p.required;
        marks.push_back({t.name, t.readOnly, noArgs});
      }
      (void)orch::setToolMarks(r, a.connector, marks, rd->tools.listed, rd->tools.readOnly);
    } else {
      checks_.erase(checks_.begin());   // no tools: the check is given up; the page's button asks again
    }
    return;   // the check itself goes on the next pass
  }
  checks_.erase(checks_.begin());
  orch::DiscoveredConnector* c = r.find(a.connector);
  if (!c) return;
  for (auto& acct : c->accounts) {
    if (acct.cred != a.cred) continue;
    if (status == 200 && complete && !rd->callJs.failed() && rd->callJs.done() && rd->call.sawContent) {
      acct.state = rd->call.isError ? orch::AccountState::ToolError : orch::AccountState::Answers;
      acct.note = rd->call.isError ? orch::regClip(oneLine(rd->call.shown), orch::kRegMaxNote) : std::string();
    } else if (status == 401 || status == 403) {   // the account's sign-in (12 Dec): its state, the key unmarked
      acct.state = orch::AccountState::ToolError;
      acct.note = orch::regClip(oneLine(rd->errBody), orch::kRegMaxNote);
    }
  }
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
  if (lister) listTools(call, turn, out);
  else callTool(call, turn, out);
  return true;
}

bool ConnectorTools::exchange(const std::string& method, const std::string& path, const std::string& body,
                              const std::function<void(const char*, size_t)>& onBody, int& status, HeaderList& rate,
                              bool& timedOut) {
  const ConnectorIo& io = d_.io;
  status = 0;
  timedOut = false;
  const uint32_t deadline = io.nowMs() + kConnectorCallDeadlineMs;
  if (!io.open || !io.open(method, path, body, deadline)) {
    timedOut = (int32_t)(io.nowMs() - deadline) >= 0;
    return false;
  }
  if (io.pace) io.pace();   // one tick after the request (the E2-Z72 rule)
  uint32_t lastPace = io.nowMs();
  HeadSplit head;
  char buf[1024];
  bool closed = false;
  while (true) {
    if ((int32_t)(io.nowMs() - deadline) >= 0) {
      timedOut = true;
      break;
    }
    const int r = io.read(buf, sizeof buf);
    if (r < 0) {
      closed = true;
      break;
    }
    if (r > 0) head.feed(buf, (size_t)r, onBody);
    else if (io.idle) io.idle();
    if (io.pace && (r > 0 || (uint32_t)(io.nowMs() - lastPace) >= kConnectorPaceGapMs)) {   // chunk boundaries
      io.pace();
      lastPace = io.nowMs();
    }
  }
  io.close();
  status = head.inBody ? head.status : 0;
  rate = head.rate;
  return closed && head.inBody;
}

void ConnectorTools::listTools(const ToolCall& call, const TurnCtx& turn, ToolOutput& out) {
  (void)turn;
  JsonDocument a;
  if (deserializeJson(a, call.argsJson) || !a.is<JsonObject>()) a.to<JsonObject>();
  const std::string name = argString(a.as<JsonObjectConst>(), "connector");
  const std::string want = argString(a.as<JsonObjectConst>(), "tool");
  orch::ConnectorRegistry reg;
  if (!d_.snapshot || !d_.snapshot(reg)) {
    if (d_.requestSweep) d_.requestSweep();
    return refuse(out, tr::kConnOtherKey);
  }
  const orch::DiscoveredConnector* c = connectorOf(reg, name);
  if (!c) return refuse(out, tr::kConnUnknown + foundNames(reg));
  ToolsReader rd;
  rd.want = want;
  JsonStream js(rd);
  int status = 0;
  HeaderList rate;
  bool timedOut = false;
  const bool whole = exchange("GET", "/v1/connectors/" + orch::pathSegment(c->name) + "/tools", std::string(),
                              [&js](const char* p, size_t n) { js.feed(p, n); }, status, rate, timedOut);
  if (d_.noteHeaders && !rate.empty()) d_.noteHeaders(rate);
  if (d_.log) d_.log("connector_tools " + safeName(c->name) + " -> " + std::to_string(status));
  if (!whole || status != 200 || js.failed() || !js.done() || !rd.sawArray) {
    if (status && status != 200) return refuse(out, tr::kConnHttp + std::to_string(status) + tr::kConnNoRetry);
    return refuse(out, status == 0 && !timedOut ? tr::kConnBusy : tr::kConnTimeout);
  }
  std::vector<orch::ConnectorToolMark> marks;
  for (const auto& t : rd.rows) {
    bool noArgs = true;
    for (const auto& p : t.params) noArgs = noArgs && !p.required;
    noArgs = noArgs && t.required.empty();
    marks.push_back({t.name, t.readOnly, noArgs});
  }
  const std::string conn = c->name;
  if (d_.update)
    d_.update([&](orch::ConnectorRegistry& r) { (void)orch::setToolMarks(r, conn, marks, rd.listed, rd.readOnly); });
  // The device's part: names, marks, parameters; the provider's descriptions after it, fenced.
  std::string own = safeName(conn) + ": " + accountsLine(*c) + "\n" + tr::kConnTools + "\n";
  std::string descs;
  for (const auto& t : rd.rows) {
    if (!want.empty() && t.name != want) continue;
    std::string line = "- " + safeName(t.name) + (t.readOnly ? tr::kConnRo : tr::kConnChanges) + ":";
    for (const auto& p : t.params)
      line += " " + safeName(p.name) + " " + safeName(p.type.empty() ? std::string("any") : p.type) + (p.required ? "*" : "");
    if (t.paramsCut) line += " ...";
    if (own.size() + line.size() + 1 > kConnectorListMax / 2) break;
    own += line + "\n";
    std::string d = safeName(t.name) + ": " + oneLine(t.desc) + (t.descCut ? "..." : "");
    if (!want.empty())
      for (const auto& p : t.params) {
        d += "\n  " + safeName(p.name) + ": " + oneLine(p.desc) + (p.descCut ? "..." : "");
        for (size_t i = 0; i < p.oneOf.size(); ++i) d += (i ? "|" : " [") + oneLine(p.oneOf[i]) + (i + 1 == p.oneOf.size() ? "]" : "");
      }
    if (descs.size() + d.size() + 1 > kConnectorListMax / 2) break;
    descs += (descs.empty() ? "" : "\n") + d;
  }
  if (want.empty() && rd.listed > rd.rows.size())
    own += std::to_string(rd.listed - rd.rows.size()) + tr::kConnMoreTools + "\n";
  if (!want.empty() && descs.empty()) return refuse(out, tr::kConnNoTool);
  out.text = own + agent::fenceOutsideContent(descs);
  out.outside = true;   // the descriptions were written by a third party
}

void ConnectorTools::callTool(const ToolCall& call, const TurnCtx& turn, ToolOutput& out) {
  JsonDocument a;
  if (deserializeJson(a, call.argsJson) || !a.is<JsonObject>()) a.to<JsonObject>();
  JsonObjectConst args = a.as<JsonObjectConst>();
  const std::string name = argString(args, "connector"), tool = argString(args, "tool"),
                    account = argString(args, "account");
  // (b) the connector and the account, in a registry of the key stored now.
  orch::ConnectorRegistry reg;
  if (!d_.snapshot || !d_.snapshot(reg)) {
    if (d_.requestSweep) d_.requestSweep();
    return refuse(out, tr::kConnOtherKey);
  }
  const orch::DiscoveredConnector* c = connectorOf(reg, name);
  if (!c) return refuse(out, tr::kConnUnknown + foundNames(reg));
  const orch::DiscoveredAccount* acct = nullptr;
  for (const auto& x : c->accounts)
    if (x.cred == account) acct = &x;
  if (!acct && account.empty() && c->accounts.size() == 1) acct = &c->accounts[0];
  if (!acct) return refuse(out, tr::kConnPick + accountsLine(*c).substr(std::strlen(tr::kConnAccounts)));
  // (c) the provider's read-only mark; never by the tool's name. Tools never read: refused, sent to the lister
  // (the tools answer is up to 127 KB and the call's own up to 600 KB: one request a tool call keeps each within
  // its 20 s deadline).
  if (c->marks.empty()) return refuse(out, tr::kConnUnread);
  const orch::ConnectorToolMark* m = c->mark(tool);
  if (!m) return refuse(out, std::string(tr::kConnNoTool) + (c->marksCut ? std::string(";") + tr::kConnMoreTools : std::string()));
  if (!m->readOnly) return refuse(out, tr::kConnChanging);
  // (d) consent: the head this turn really uses, not the stored pin.
  if (turnHeadProvider(turn) != kConnectorProvider && !reg.shareOtherHeads) return refuse(out, tr::kConnConsent);
  // (e) money: the monthly spend ceiling and the provider's own monthly limit.
  if (!orch::paidCallAllowed(orch::SpendSeam::Wire)) return refuse(out, orch::kSpendFrozenError);
  if (d_.overBudget && d_.overBudget(kConnectorProvider)) return refuse(out, tr::kConnLimitMonth);
  // (f) the request: the path from the registry's entries, the arguments as the head gave them (one object).
  JsonVariantConst given = args["arguments"];
  std::string argJson = "{}";
  if (!given.isNull()) {
    if (!given.is<JsonObjectConst>()) return refuse(out, tr::kConnArgs);
    argJson.clear();
    serializeJson(given, argJson);
    if (argJson.size() > kConnectorArgsMax) return refuse(out, tr::kConnArgs);
  }
  const std::string path = "/v1/connectors/" + orch::pathSegment(c->name) + "/tools/" + orch::pathSegment(m->name) +
                           "/call?credentials_name=" + orch::pathSegment(acct->cred);
  CallReader rd;
  JsonStream js(rd);
  std::string errBody;   // a non-200 answer's first bytes, as the provider gave them
  int status = 0;
  bool timedOut = false;
  HeaderList rate;
  const bool whole = exchange(
      "POST", path, "{\"arguments\":" + argJson + "}",
      [&](const char* p, size_t n) {
        js.feed(p, n);
        if (errBody.size() < kConnectorErrorMax) errBody.append(p, std::min(n, kConnectorErrorMax - errBody.size()));
      },
      status, rate, timedOut);
  last_.status = status;
  last_.rateHeaders = rate;
  last_.peakHeld = std::max(rd.peak, errBody.size());
  if (d_.noteHeaders && !rate.empty()) d_.noteHeaders(rate);
  if (d_.log)
    d_.log("connector_call " + safeName(c->name) + "/" + safeName(m->name) + " -> " + std::to_string(status) + ", " +
           std::to_string(rd.items) + " items");
  const std::string conn = c->name, cred = acct->cred;
  auto setState = [&](orch::AccountState st, const std::string& note) {
    if (!d_.update) return;
    d_.update([&](orch::ConnectorRegistry& r) {
      if (orch::DiscoveredConnector* rc = r.find(conn))
        for (auto& x : rc->accounts)
          if (x.cred == cred) {
            x.state = st;
            x.note = orch::regClip(oneLine(note), orch::kRegMaxNote);
          }
    });
  };
  // (g) the answer, by structure.
  if (status == 200 && whole && !js.failed() && js.done() && rd.sawContent) {
    last_.whole = true;
    last_.isError = rd.isError;
    last_.leftOut = rd.leftOut;
    if (rd.isError) {
      setState(orch::AccountState::ToolError, rd.shown);
      out.text = std::string(tr::kConnToolError) + "\n" + agent::fenceOutsideContent(clipUtf8(rd.shown, kConnectorErrorMax));
      out.isError = true;
    } else {
      setState(orch::AccountState::Answers, std::string());
      out.text = agent::fenceOutsideContent(rd.shown);
      if (rd.leftOut) out.text += "\n[" + std::to_string(rd.leftOut) + tr::kConnLeft;
    }
    out.outside = true;
    out.connector = kConnectorProvider;
    last_.text = out.text;
    return;
  }
  const std::string http = tr::kConnHttp + std::to_string(status);
  const std::string said = errBody.empty() ? std::string() : "\n" + agent::fenceOutsideContent(clipUtf8(oneLine(errBody), kConnectorErrorMax));
  if (status == 401 || status == 403) {   // the account's sign-in, as the 12 Dec probe saw: the key is not marked
    setState(orch::AccountState::ToolError, errBody);
    refuse(out, http + tr::kConnKeyKept + said);
    out.outside = !said.empty();
  } else if (status == 404) {
    if (d_.update)
      d_.update([&](orch::ConnectorRegistry& r) {
        if (orch::DiscoveredConnector* rc = r.find(conn)) rc->stale = true;
      });
    if (d_.requestSweep) d_.requestSweep();
    refuse(out, http + tr::kConnStale);
  } else if (status == 429) {
    std::string wait;
    for (const auto& h : rate)
      if (h.first == "retry-after") wait = tr::kConnWait + safeName(h.second);
    refuse(out, http + tr::kConnWindow + rateLimitSlug(rateLimitFromHeaders(rate)) + wait);
  } else if (status > 0 && status != 200) {
    refuse(out, http + tr::kConnNoRetry + said);
    out.outside = !said.empty();
  } else {
    refuse(out, status == 0 && !timedOut ? std::string(tr::kConnBusy) : std::string(tr::kConnTimeout));
  }
  last_.text = out.text;
}

}  // namespace plain
}  // namespace agent
