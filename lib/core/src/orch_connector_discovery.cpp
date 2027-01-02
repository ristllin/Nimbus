// Lane E2-C1: the connector registry and the resumable discovery job (connector_registry.h,
// connector_discovery.h). Portable: no Arduino, no clock, no network.
#include "nimbus/orch/connector_discovery.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "nimbus/orch/connectors_wire.h"

namespace nimbus {
namespace orch {

// ---- the registry -----------------------------------------------------------------------------

const char* accountStateWords(AccountState s) {
  switch (s) {
    case AccountState::Answers: return "answers";
    case AccountState::ToolError: return "tool error";
    default: return "not checked";
  }
}

size_t ConnectorRegistry::accountCount() const {
  size_t n = 0;
  for (const auto& c : connectors) n += c.accounts.size();
  return n;
}

size_t ConnectorRegistry::connectedCount() const {
  size_t n = 0;
  for (const auto& c : connectors) n += c.accounts.empty() ? 0 : 1;
  return n;
}

size_t ConnectorRegistry::checkedCount() const {
  size_t n = 0;
  for (const auto& c : connectors) n += c.checked ? 1 : 0;
  return n;
}

const DiscoveredConnector* ConnectorRegistry::find(const std::string& name) const {
  for (const auto& c : connectors)
    if (c.name == name) return &c;
  return nullptr;
}

std::string regClip(const std::string& s, size_t max) {
  size_t n = s.size() <= max ? s.size() : max;
  if (n < s.size())
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;   // not mid-character
  std::string out = s.substr(0, n);
  for (char& c : out)
    if (c == '\t' || c == '\n' || c == '\r') c = ' ';
  return out;
}

namespace {

void jsonStr(std::string& out, const char* key, const std::string& s) {
  out += '"';
  out += key;
  out += "\":\"";
  for (unsigned char c : s) {
    if (c == '"' || c == '\\') {
      out += '\\';
      out += (char)c;
    } else if (c < 0x20) {
      out += ' ';   // regClip already keeps control characters out
    } else {
      out += (char)c;
    }
  }
  out += "\",";
}

void jsonNum(std::string& out, const char* key, long long v) {
  char b[48];
  std::snprintf(b, sizeof b, "\"%s\":%lld,", key, v);
  out += b;
}

void jsonBool(std::string& out, const char* key, bool v) {
  out += '"';
  out += key;
  out += v ? "\":true," : "\":false,";
}

void closeWith(std::string& out, char c) {
  if (!out.empty() && out.back() == ',') out.back() = c;
  else out += c;
}

const char* const kPhaseWords[3] = {"idle", "list", "accounts"};
const char* scopeWord(char s) { return s == 'w' ? "workspace" : s == 'o' ? "organization" : "user"; }

std::string accountJson(const DiscoveredAccount& a, bool forFile) {
  std::string j = "{";
  jsonStr(j, "cred", a.cred);
  jsonStr(j, "title", a.title);
  jsonStr(j, "scope", scopeWord(a.scope));
  jsonBool(j, "default", a.isDefault);
  jsonStr(j, "state", accountStateWords(a.state));
  jsonStr(j, "handle", a.handle);
  jsonStr(j, "note", a.note);
  if (!forFile && a.checking) jsonBool(j, "checking", true);   // lane E2-C2: served while a Check is queued
  if (a.end) jsonNum(j, "end", a.end);   // lane E2-C6, E2-Z79: how the last Check ended
  closeWith(j, '}');
  return j;
}

std::string connectorJson(const DiscoveredConnector& c, bool forFile) {
  std::string j = "{";
  jsonStr(j, "name", c.name);
  jsonStr(j, "id", c.id);
  jsonStr(j, "title", c.title);
  jsonStr(j, "protocol", c.protocol);
  jsonStr(j, "visibility", c.visibility);
  jsonBool(j, "checked", c.checked);
  jsonBool(j, "signedIn", c.signedIn);
  jsonBool(j, "active", c.active);
  jsonNum(j, "tools", c.tools);
  jsonNum(j, "readOnly", c.readOnly);
  j += "\"accounts\":[";
  for (const auto& a : c.accounts) j += accountJson(a, forFile) + ",";
  closeWith(j, ']');
  // Lane E2-C2: the tools' marks (name, read-only, takes no required argument) and the stale mark.
  if (c.marksRead || !c.marks.empty() || c.marksCut || c.stale) {
    j += ",";
    jsonBool(j, "marksCut", c.marksCut);
    jsonBool(j, "marksRead", c.marksRead);
    jsonBool(j, "marksFull", c.marksFull);
    jsonBool(j, "stale", c.stale);
    j += "\"marks\":[";
    for (const auto& m : c.marks) {
      j += "{";
      jsonStr(j, "name", m.name);
      jsonBool(j, "ro", m.readOnly);
      jsonBool(j, "noArgs", m.noArgs);
      closeWith(j, '}');
      j += ",";
    }
    closeWith(j, ']');
  }
  j += '}';
  return j;
}


}  // namespace

std::string shareAsWished(std::string served, uint8_t wish) {
  if (!wish) return served;
  // A quote inside a name or a title is escaped: the key is found as itself only.
  const std::string is = wish == 1 ? "\"share\":true" : "\"share\":false", was = wish == 1 ? "\"share\":false" : "\"share\":true";
  const size_t at = served.find(was);
  if (at != std::string::npos) served.replace(at, was.size(), is);
  return served;
}

std::string registryJson(const ConnectorRegistry& r, bool forFile) {
  std::string j = "{";
  if (forFile) {
    jsonStr(j, "tag", r.keyTag);
    jsonNum(j, "at", r.at);
  }
  jsonStr(j, "provider", r.provider);
  jsonStr(j, "phase", kPhaseWords[(int)r.phase < 3 ? (int)r.phase : 0]);
  jsonNum(j, "checked", (long long)r.checkedCount());
  jsonNum(j, "total", (long long)r.connectors.size());
  jsonNum(j, "connected", (long long)r.connectedCount());
  jsonNum(j, "accounts", (long long)r.accountCount());
  jsonNum(j, "refreshed", (long long)r.refreshed);
  jsonStr(j, "stopped", r.stopped);
  jsonBool(j, "cut", r.cut);
  jsonBool(j, "share", r.shareOtherHeads);   // lane E2-C2: the consent switch
  if (r.accepted) jsonBool(j, "accepted", true);   // lane E2-Z79
  jsonStr(j, "org", r.orgName);              // lane E2-C2 section D
  jsonStr(j, "workspace", r.workspaceName);
  j += "\"connectors\":[";
  for (const auto& c : r.connectors) {
    std::string one = connectorJson(c, forFile);
    if (j.size() + one.size() + 4 > kRegistryMaxBytes) break;   // bounded: the rest is left out
    j += one + ",";
  }
  closeWith(j, ']');
  j += '}';
  return j;
}

namespace {
SweepPhase phaseOf(const std::string& v) {
  if (v == "list") return SweepPhase::List;
  return v == "accounts" ? SweepPhase::Credentials : SweepPhase::Idle;
}
AccountState stateOf(const std::string& v) {
  if (v == "answers") return AccountState::Answers;
  return v == "tool error" ? AccountState::ToolError : AccountState::NotChecked;
}
// Set the string field named `k` of `fields` (a nullptr-ended table) to `v`; true when one matched.
struct StrField {
  const char* key;
  std::string* to;
  size_t max;
};
bool setField(const StrField* fields, const std::string& k, const std::string& v) {
  for (const StrField* f = fields; f->key; ++f)
    if (k == f->key) {
      *f->to = regClip(v, f->max);
      return true;
    }
  return false;
}

// Reads a stored file back (registryJson(r, true)) with the scanner the answers use.
struct FileReader : JsonScan::Sink {
  ConnectorRegistry r;
  DiscoveredConnector cur;
  DiscoveredAccount acct;
  ConnectorToolMark mk;
  size_t marks = 0;
  std::string tag;
  bool tagSeen = false;
  size_t accounts = 0;
  void onTop(const std::string& k, const std::string& v) {
    const StrField f[] = {{"provider", &r.provider, kRegMaxField}, {"stopped", &r.stopped, kRegMaxField},
                          {"org", &r.orgName, kRegMaxOrgName}, {"workspace", &r.workspaceName, kRegMaxOrgName},
                          {nullptr, nullptr, 0}};
    if (setField(f, k, v)) return;
    if (k == "tag") {
      tag = v;
      tagSeen = true;
    } else if (k == "phase") {
      r.phase = phaseOf(v);
    } else if (k == "at") {
      r.at = (uint16_t)std::strtol(v.c_str(), nullptr, 10);
    } else if (k == "refreshed") {
      r.refreshed = std::strtoull(v.c_str(), nullptr, 10);
    } else if (k == "cut") {
      r.cut = v == "true";
    } else if (k == "share") {
      r.shareOtherHeads = v == "true";
    } else if (k == "accepted") {
      r.accepted = v == "true";
    }
  }
  void onConnector(const std::string& k, const std::string& v, bool isStr) {
    const StrField f[] = {{"name", &cur.name, kRegMaxField}, {"id", &cur.id, kRegMaxField},
                          {"title", &cur.title, kRegMaxField}, {"protocol", &cur.protocol, kRegMaxField},
                          {"visibility", &cur.visibility, kRegMaxField}, {nullptr, nullptr, 0}};
    if (setField(f, k, v)) return;
    if (k == "checked") cur.checked = !isStr && v == "true";
    else if (k == "signedIn") cur.signedIn = !isStr && v == "true";
    else if (k == "active") cur.active = isStr || v != "false";
    else if (k == "tools") cur.tools = (int)std::strtol(v.c_str(), nullptr, 10);
    else if (k == "readOnly") cur.readOnly = (int)std::strtol(v.c_str(), nullptr, 10);
    else onMarkFlag(k, !isStr && v == "true");
  }
  // Lane E2-C2: the tool marks' flags of a connector.
  void onMarkFlag(const std::string& k, bool on) {
    static const struct {
      const char* key;
      bool DiscoveredConnector::*field;
    } kFlags[] = {{"marksCut", &DiscoveredConnector::marksCut},
                  {"marksRead", &DiscoveredConnector::marksRead},
                  {"marksFull", &DiscoveredConnector::marksFull},
                  {"stale", &DiscoveredConnector::stale}};
    for (const auto& f : kFlags)
      if (k == f.key) cur.*(f.field) = on;
  }
  // Lane E2-C2: a stored mark is kept only as it was written: a read-only tool's whole name, within the bounds.
  bool keepMark() const {
    return !mk.name.empty() && mk.readOnly && cur.marks.size() < kRegMaxToolsPerConnector && marks < kRegMaxToolMarks;
  }
  void onMark(const std::string& k, const std::string& v, bool isStr) {
    if (k == "name" && isStr) mk.name = v.size() <= kRegMaxToolName ? v : std::string();   // whole or not at all
    else if (k == "ro") mk.readOnly = !isStr && v == "true";
    else if (k == "noArgs") mk.noArgs = !isStr && v == "true";
  }
  void onAccount(const std::string& k, const std::string& v, bool isStr) {
    const StrField f[] = {{"cred", &acct.cred, kRegMaxField}, {"title", &acct.title, kRegMaxField},
                          {"handle", &acct.handle, kRegMaxField}, {"note", &acct.note, kRegMaxNote},
                          {nullptr, nullptr, 0}};
    if (setField(f, k, v)) return;
    if (k == "scope") acct.scope = v.empty() ? 'u' : v[0];
    else if (k == "default") acct.isDefault = !isStr && v == "true";
    else if (k == "state") acct.state = stateOf(v);
    else if (k == "end") acct.end = (uint16_t)std::strtoul(v.c_str(), nullptr, 10);   // lane E2-Z79
  }
  void onValue(const JsonScan& sc, const std::string& k, const std::string& v, bool isStr, bool) override {
    const int d = sc.depth();
    if (d == 1) onTop(k, v);
    else if (d == 3 && sc.keyAt(1, "connectors")) onConnector(k, v, isStr);
    else if (d == 5 && sc.keyAt(3, "accounts")) onAccount(k, v, isStr);
    else if (d == 5 && sc.keyAt(3, "marks")) onMark(k, v, isStr);
  }
  void onClose(const JsonScan& sc) override {
    const int d = sc.depth();
    if (d == 5 && sc.keyAt(3, "accounts")) {
      if (!acct.cred.empty() && cur.accounts.size() < kRegMaxAccountsPerConnector && accounts < kRegMaxAccounts) {
        cur.accounts.push_back(acct);
        ++accounts;
      }
      acct = DiscoveredAccount();
    } else if (d == 5 && sc.keyAt(3, "marks")) {
      if (keepMark()) {
        cur.marks.push_back(mk);
        ++marks;
      }
      mk = ConnectorToolMark();
    } else if (d == 3 && sc.keyAt(1, "connectors")) {
      if (!cur.name.empty() && r.connectors.size() < kRegMaxConnectors) r.connectors.push_back(std::move(cur));
      cur = DiscoveredConnector();
    }
  }
};
}  // namespace

bool loadRegistry(const std::string& text, const std::string& keyTag, ConnectorRegistry& out) {
  out = ConnectorRegistry();
  out.keyTag = keyTag;
  if (text.empty() || text.size() > kRegistryMaxBytes) return false;
  FileReader fr;
  JsonScan scan(fr);
  scan.feed(text.data(), text.size());
  if (!scan.done() || scan.failed() || !fr.tagSeen || fr.tag != keyTag) return false;   // torn, or another key's
  fr.r.keyTag = keyTag;
  out = std::move(fr.r);
  return true;
}

// ---- the streaming scanner ----------------------------------------------------------------------

void JsonScan::reset() {
  stack_.clear();
  overDepth_ = 0;
  st_ = St::Value;
  strIsKey_ = clipped_ = failed_ = done_ = streaming_ = false;
  buf_.clear();
  uni_ = 0;
  uniLeft_ = 0;
  highSurrogate_ = 0;
}

void JsonScan::feed(const char* p, size_t n) {
  for (size_t i = 0; i < n && !failed_; ++i) put(p[i]);
}

void JsonScan::appendCode(uint32_t cp) {
  char b[4];
  size_t n = 0;
  if (cp < 0x80) {
    b[n++] = (char)cp;
  } else if (cp < 0x800) {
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
  const size_t cap = strIsKey_ ? kMaxKey : kMaxStr;
  if (streaming_) {
    buf_.append(b, n);
    if (buf_.size() >= kPart) flushPart();
    return;
  }
  if (buf_.size() + n > cap) {
    clipped_ = true;
    return;
  }
  buf_.append(b, n);
}

void JsonScan::beginContainer(bool array) {
  if (done_) {
    failed_ = true;
    return;
  }
  if (overDepth_ > 0 || stack_.size() >= (size_t)kMaxDepth) {   // walked, not stored
    ++overDepth_;
    return;
  }
  Frame f;
  f.array = array;
  f.expectKey = !array;
  if (!stack_.empty() && !stack_.back().array) f.key = stack_.back().member;
  stack_.push_back(std::move(f));
}

void JsonScan::endContainer(bool array) {
  if (overDepth_ > 0) {
    --overDepth_;
    return;
  }
  if (stack_.empty() || stack_.back().array != array) {
    failed_ = true;   // a closer that does not match its opener
    return;
  }
  sink_.onClose(*this);
  stack_.pop_back();
  if (stack_.empty()) done_ = true;
}

void JsonScan::endScalar(bool isString) {
  if (overDepth_ > 0) {   // a value too deep to place: skipped, never given to a lower frame
    buf_.clear();
    clipped_ = false;
    st_ = St::Value;
    return;
  }
  if (streaming_) flushPart();   // lane E2-C2: the last piece, then an empty value
  streaming_ = false;
  if (stack_.empty()) {   // a bare scalar root
    sink_.onValue(*this, std::string(), buf_, isString, clipped_);
    done_ = true;
  } else if (isString && strIsKey_) {
    stack_.back().member = buf_;
    stack_.back().expectKey = false;
    stack_.back().haveMember = true;
  } else {
    if (!stack_.back().array && !stack_.back().haveMember) {
      failed_ = true;   // a value with no key inside an object
      return;
    }
    sink_.onValue(*this, stack_.back().array ? std::string() : stack_.back().member, buf_, isString, clipped_);
  }
  buf_.clear();
  clipped_ = false;
  st_ = St::Value;
}

namespace {
bool isSpace(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; }
bool isLitChar(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || c == '-' || c == '+' || c == '.' || c == 'E';
}
bool startsLit(char c) { return (c >= '0' && c <= '9') || c == '-' || c == 't' || c == 'f' || c == 'n'; }
int hexValue(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}
char escaped(char c) {
  switch (c) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case 'b': return '\b';
    case 'f': return '\f';
    default: return c;   // \" \\ \/
  }
}
}  // namespace

// Lane E2-C2: a streamed string's decoded bytes so far go to the sink.
void JsonScan::flushPart() {
  if (buf_.empty()) return;
  sink_.onPart(*this, stack_.back().array ? std::string() : stack_.back().member, buf_.data(), buf_.size());
  buf_.clear();
}

void JsonScan::putString(char c) {
  if (c == '"') {
    endScalar(true);
  } else if (c == '\\') {
    st_ = St::Esc;
  } else if (streaming_) {
    buf_ += c;
    if (buf_.size() >= kPart) flushPart();
  } else if (buf_.size() < (strIsKey_ ? kMaxKey : kMaxStr)) {
    buf_ += c;
  } else {
    clipped_ = true;
  }
}

void JsonScan::putEscape(char c) {
  st_ = St::Str;
  if (c != 'u') {
    appendCode((unsigned char)escaped(c));
    return;
  }
  st_ = St::Uni;
  uni_ = 0;
  uniLeft_ = 4;
}

void JsonScan::putUnicode(char c) {
  const int v = hexValue(c);
  if (v < 0) {
    failed_ = true;
    return;
  }
  uni_ = (uni_ << 4) | (uint32_t)v;
  if (--uniLeft_ > 0) return;
  st_ = St::Str;
  if (uni_ >= 0xD800 && uni_ < 0xDC00) {
    highSurrogate_ = uni_;
    return;
  }
  const bool low = uni_ >= 0xDC00 && uni_ < 0xE000 && highSurrogate_;
  appendCode(low ? 0x10000 + ((highSurrogate_ - 0xD800) << 10) + (uni_ - 0xDC00) : uni_);
  highSurrogate_ = 0;
}

void JsonScan::putComma() {
  if (overDepth_ > 0) return;
  if (stack_.empty()) {
    failed_ = true;
  } else if (!stack_.back().array) {
    stack_.back().member.clear();
    stack_.back().expectKey = true;
    stack_.back().haveMember = false;
  }
}

void JsonScan::beginString() {
  st_ = St::Str;
  strIsKey_ = overDepth_ == 0 && !stack_.empty() && !stack_.back().array && stack_.back().expectKey;
  buf_.clear();
  clipped_ = false;
  streaming_ = !strIsKey_ && overDepth_ == 0 && !stack_.empty() &&
               (stack_.back().array || stack_.back().haveMember) &&
               sink_.streams(*this, stack_.back().array ? std::string() : stack_.back().member);
}

void JsonScan::beginLiteral(char c) {
  if (!startsLit(c) || (overDepth_ == 0 && !stack_.empty() && !stack_.back().array && stack_.back().expectKey)) {
    failed_ = true;   // not JSON, or a key that is not a string
    return;
  }
  st_ = St::Lit;
  strIsKey_ = false;
  buf_.assign(1, c);
}

void JsonScan::putStructural(char c) {
  if (isSpace(c)) return;
  if (done_) {
    failed_ = true;
    return;
  }
  switch (c) {
    case '{': beginContainer(false); return;
    case '[': beginContainer(true); return;
    case '}': endContainer(false); return;
    case ']': endContainer(true); return;
    case ',': putComma(); return;
    case ':':
      if (overDepth_ > 0) return;
      if (stack_.empty() || stack_.back().array || !stack_.back().haveMember) failed_ = true;
      return;
    case '"': beginString(); return;
    default: beginLiteral(c);
  }
}

void JsonScan::put(char c) {
  switch (st_) {
    case St::Str: putString(c); return;
    case St::Esc: putEscape(c); return;
    case St::Uni: putUnicode(c); return;
    case St::Lit:
      if (isLitChar(c)) {
        if (buf_.size() < 32) buf_ += c;
        return;
      }
      endScalar(false);
      if (failed_) return;
      break;   // the delimiter is read below
    case St::Value:
      break;
  }
  putStructural(c);
}

// ---- one HTTP answer --------------------------------------------------------------------------

void HttpAnswer::feed(const char* p, size_t n) {
  size_t i = 0;
  while (!inBody_ && i < n) {
    head_ += p[i++];
    if (head_.size() > 8192) head_.erase(0, head_.size() - 4);   // only the end marker matters past the status
    if (!status_ && head_.size() >= 12 && head_.back() == '\n' && head_.compare(0, 5, "HTTP/") == 0) {
      const size_t sp = head_.find(' ');
      status_ = sp == std::string::npos ? -2 : std::atoi(head_.c_str() + sp + 1);
    }
    const size_t hs = head_.size();
    if (hs >= 4 && head_.compare(hs - 4, 4, "\r\n\r\n") == 0) inBody_ = true;
  }
  if (inBody_ && i < n && onBody_) onBody_(p + i, n - i);
}

// ---- the job ----------------------------------------------------------------------------------

std::string pathSegment(const std::string& s) {
  static const char* hex = "0123456789ABCDEF";
  std::string out;
  for (unsigned char c : s) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' ||
        c == '-') {
      out += (char)c;
    } else {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 15];
    }
  }
  return out;
}

static const char* const kScopes[3] = {"user", "workspace", "organization"};

DiscoveryJob::DiscoveryJob(ConnectorRegistry& reg)
    : reg_(reg),
      scan_(*this) {}

void DiscoveryJob::start() {
  if (reg_.phase != SweepPhase::Idle) return;   // a running sweep goes on
  reg_.phase = SweepPhase::List;
  reg_.at = 0;
  reg_.stopped.clear();
  cursor_.clear();
  staged_.clear();
  failures_ = 0;
  pages_ = 0;
  cut_ = false;
}

void DiscoveryJob::resume() {
  if (reg_.phase == SweepPhase::List) {   // RAM-only progress: begin the list again
    cursor_.clear();
    staged_.clear();
    pages_ = 0;
  } else if (reg_.phase == SweepPhase::Credentials && reg_.at >= reg_.connectors.size()) {
    reg_.phase = SweepPhase::Idle;
  } else if (reg_.phase == SweepPhase::Credentials) {
    cut_ = reg_.cut;   // what the list found before the restart
  }
  scope_ = 0;
  found_.clear();
  failures_ = 0;
}

void DiscoveryJob::abandon() {
  reg_.phase = SweepPhase::Idle;
  reg_.at = 0;
  cursor_.clear();
  staged_.clear();
  found_.clear();
  toolsWanted_.clear();
  scope_ = 0;
  failures_ = 0;
}

void DiscoveryJob::askTools(const std::string& connector) {
  for (const auto& w : toolsWanted_)
    if (w == connector) return;
  if (toolsWanted_.size() < 4 && reg_.find(connector)) toolsWanted_.push_back(connector);
}

DiscoveryJob::Ask DiscoveryJob::current() const {
  if (!toolsWanted_.empty()) return Ask::Tools;   // asked for by a turn: before the sweep
  if (reg_.phase == SweepPhase::List) return Ask::List;
  if (reg_.phase == SweepPhase::Credentials && reg_.at < reg_.connectors.size()) return Ask::Credentials;
  return Ask::None;
}

bool DiscoveryJob::next(std::string& path) const {
  switch (current()) {
    case Ask::Tools:
      path = "/v1/connectors/" + pathSegment(toolsWanted_.front()) + "/tools";
      return true;
    case Ask::List:
      path = "/v1/connectors?page_size=" + std::to_string(kListPageSize);
      if (!cursor_.empty()) path += "&cursor=" + pathSegment(cursor_);
      return true;
    case Ask::Credentials:
      path = "/v1/connectors/" + pathSegment(reg_.connectors[reg_.at].name) + "/" + kScopes[scope_] + "/credentials";
      return true;
    default:
      return false;
  }
}

void DiscoveryJob::begin() {
  scan_.reset();
  sawShape_ = false;
  nextCursor_.clear();
  cursorClipped_ = false;
  item_ = DiscoveredConnector();
  acct_ = DiscoveredAccount();
  toolCount_ = 0;
  readOnlyCount_ = 0;
  answer_.clear();
  answerAccts_.clear();
}

void DiscoveryJob::feed(const char* p, size_t n) { scan_.feed(p, n); }

// The values each answer is read for; everything else streams past unheld.
//   list:        {items:[{name,id,protocol,visibility,locale:{name:{en}}}], pagination:{next_cursor}}
//   credentials: {credentials:[{name,title,is_default}]}
//   tools:       [{name, annotations:{readOnlyHint}}]
// A list item's literal fields: Mistral's sign-in hint and its active mark.
void DiscoveryJob::onListFlag(const std::string& key, const std::string& text) {
  if (key == "is_authenticated") item_.signedIn = text == "true";
  else if (key == "active") item_.active = text != "false";
}

void DiscoveryJob::onListValue(const JsonScan& s, const std::string& key, const std::string& text, bool isString,
                               bool clipped) {
  const int d = s.depth();
  if (d == 2 && s.keyAt(1, "pagination") && key == "next_cursor") {
    nextCursor_ = isString ? text : std::string();
    cursorClipped_ = clipped;
    return;
  }
  if (!s.keyAt(1, "items")) return;
  if (!isString) {
    if (d == 3) onListFlag(key, text);
    return;
  }
  if (d == 3 && !s.frame(2).array) {
    // Lane E2-C6: the item's own title first; its locale.name.en only while it has none (either order).
    const StrField f[] = {{"name", &item_.name, kRegMaxField}, {"id", &item_.id, kRegMaxField},
                          {"protocol", &item_.protocol, kRegMaxField}, {"visibility", &item_.visibility, kRegMaxField},
                          {"title", &item_.title, kRegMaxField}, {nullptr, nullptr, 0}};
    setField(f, key, text);
  } else if (d == 5 && s.keyAt(3, "locale") && s.keyAt(4, "name") && key == "en" && item_.title.empty()) {
    item_.title = regClip(text, kRegMaxField);
  }
}

void DiscoveryJob::onCredentialValue(const JsonScan& s, const std::string& key, const std::string& text,
                                     bool isString) {
  if (s.depth() != 3 || !s.keyAt(1, "credentials") || s.frame(2).array) return;
  if (key == "is_default") {
    acct_.isDefault = !isString && text == "true";
    return;
  }
  if (!isString) return;
  const StrField f[] = {{"name", &acct_.cred, kRegMaxField}, {"title", &acct_.title, kRegMaxField}, {nullptr, nullptr, 0}};
  setField(f, key, text);
}

// The values each answer is read for; everything else streams past unheld.
//   list:        {items:[{name,id,protocol,visibility,locale:{name:{en}}}], pagination:{next_cursor}}
//   credentials: {credentials:[{name,title,is_default}]}
//   tools:       [{name, annotations:{readOnlyHint}}]
void DiscoveryJob::onValue(const JsonScan& s, const std::string& key, const std::string& text, bool isString,
                           bool clipped) {
  switch (current()) {
    case Ask::List: onListValue(s, key, text, isString, clipped); return;
    case Ask::Credentials: onCredentialValue(s, key, text, isString); return;
    case Ask::Tools:
      if (s.depth() == 3 && s.frame(0).array && s.keyAt(2, "annotations") && key == "readOnlyHint" && !isString &&
          text == "true")
        ++readOnlyCount_;
      return;
    default: return;
  }
}

bool DiscoveryJob::seenName(const std::string& name) const {
  for (const auto& c : staged_)
    if (c.name == name) return true;
  for (const auto& c : answer_)
    if (c.name == name) return true;
  return false;
}

void DiscoveryJob::onListClose(const JsonScan& s) {
  const int d = s.depth();
  if (!s.keyAt(1, "items")) return;
  if (d == 2 && s.frame(1).array) sawShape_ = true;
  if (d != 3 || s.frame(2).array) return;
  if (!item_.name.empty() && !seenName(item_.name)) {
    if (staged_.size() + answer_.size() < kRegMaxConnectors) answer_.push_back(item_);
    else cut_ = true;
  }
  item_ = DiscoveredConnector();
}

void DiscoveryJob::onCredentialClose(const JsonScan& s) {
  const int d = s.depth();
  if (!s.keyAt(1, "credentials")) return;
  if (d == 2 && s.frame(1).array) sawShape_ = true;
  if (d != 3 || s.frame(2).array) return;
  acct_.scope = kScopes[scope_][0];
  if (!acct_.cred.empty() && found_.size() + answerAccts_.size() < kRegMaxAccountsPerConnector)
    answerAccts_.push_back(acct_);
  else if (!acct_.cred.empty())
    cut_ = reg_.cut = true;
  acct_ = DiscoveredAccount();
}

void DiscoveryJob::onClose(const JsonScan& s) {
  switch (current()) {
    case Ask::List: onListClose(s); return;
    case Ask::Credentials: onCredentialClose(s); return;
    case Ask::Tools:
      if (s.depth() == 1 && s.frame(0).array) sawShape_ = true;
      if (s.depth() == 2 && s.frame(0).array && !s.frame(1).array) ++toolCount_;
      return;
    default: return;
  }
}

DiscoveryJob::Step DiscoveryJob::stop(const char* why) {
  reg_.stopped = why;
  reg_.phase = SweepPhase::Idle;
  reg_.at = 0;
  cursor_.clear();
  staged_.clear();
  found_.clear();
  toolsWanted_.clear();
  scope_ = 0;
  failures_ = 0;
  return Step::Stopped;
}

DiscoveryJob::Step DiscoveryJob::fail(int status, bool complete) {
  (void)complete;
  if (status == kYielded) return Step::Retry;   // given up for a turn: asked again, no try spent
  // Ruling 178: a tools read's 401 is that connector's sign-in, final (no retries): that ask is given up at once.
  const bool toolsRefused = current() == Ask::Tools && status == 401;
  if (status == 401 && !toolsRefused) return stop("key refused");
  if (toolsRefused || ++failures_ >= kDiscoveryMaxFailures) {
    if (current() == Ask::Tools) {   // a connector's tools: give that ask up, the sweep goes on
      toolsWanted_.erase(toolsWanted_.begin());
      failures_ = 0;
      return running() ? Step::Advanced : Step::Done;
    }
    return stop(status == 429 ? "rate limited" : "no answer");
  }
  return Step::Retry;
}

DiscoveryJob::Step DiscoveryJob::finish(int status, bool complete, uint64_t nowEpoch) {
  const Ask ask = current();
  if (ask == Ask::None) return Step::Done;
  if (ask != Ask::Tools) reg_.noteKeyAnswer(status);   // lane E2-Z79: a 200 is an accepted key, a 401 a refused one
  else if (status == 200) reg_.accepted = true;         // a tools read's 401 is that connector's (ruling 178)
  const bool whole = status == 200 && complete && scan_.done() && !scan_.failed() && sawShape_;
  // A scope the key may not read answers 403 or 404: that scope holds no account it can use.
  if (ask == Ask::Credentials && complete && (status == 403 || status == 404)) {
    failures_ = 0;
    answerAccts_.clear();
    return finishCredentials(nowEpoch);
  }
  if (!whole) return fail(status, complete);
  failures_ = 0;
  if (ask == Ask::Tools) return finishTools();
  if (ask == Ask::List) return finishList(nowEpoch);
  return finishCredentials(nowEpoch);
}

DiscoveryJob::Step DiscoveryJob::finishTools() {
  const std::string name = toolsWanted_.front();
  toolsWanted_.erase(toolsWanted_.begin());
  for (auto& c : reg_.connectors)
    if (c.name == name) {
      c.tools = toolCount_;
      c.readOnly = readOnlyCount_;
    }
  return running() ? Step::Advanced : Step::Done;
}

DiscoveryJob::Step DiscoveryJob::finishList(uint64_t nowEpoch) {
  if (cursorClipped_) return stop("no answer");   // a cursor cut short would page wrongly
  if (!nextCursor_.empty() && nextCursor_ == cursor_) return stop("no answer");   // a stuck cursor: keep the last list
  // Only a whole page counts: a page cut short and asked again never adds an item twice.
  for (auto& c : answer_) staged_.push_back(std::move(c));
  answer_.clear();
  if (!nextCursor_.empty() && nextCursor_ != cursor_) {
    if (staged_.size() >= kRegMaxConnectors) {
      cut_ = true;   // more pages than the registry keeps
    } else {
      // A cursor that cycles (or a list that never ends) stops with a reason.
      if (++pages_ > int(kRegMaxConnectors) / kListPageSize + 2) return stop("no answer");
      cursor_ = nextCursor_;
      return Step::Advanced;
    }
  }
  // The list is whole: it replaces the last one. A connector seen before keeps its accounts
  // and tools until this sweep reads them again; every connector waits for its accounts.
  std::vector<DiscoveredConnector> fresh;
  fresh.swap(staged_);
  for (auto& c : fresh) {
    if (const DiscoveredConnector* old = reg_.find(c.name)) {
      c.accounts = old->accounts;
      c.tools = old->tools;
      c.readOnly = old->readOnly;
      c.marks = old->marks;   // lane E2-C2: a connector's tools stay known across sweeps
      c.marksCut = old->marksCut;
      c.marksRead = old->marksRead;
      c.marksFull = old->marksFull;
    }
    c.checked = false;
  }
  reg_.connectors.swap(fresh);
  cursor_.clear();
  reg_.phase = SweepPhase::Credentials;
  reg_.at = 0;
  reg_.cut = cut_;   // saved with the phase, so a restart keeps it
  scope_ = 0;
  found_.clear();
  if (reg_.connectors.empty()) return endSweep(nowEpoch);
  return Step::Advanced;
}

void DiscoveryJob::mergeAccounts(DiscoveredConnector& c) {
  // What a later lane learned about an account (state, handle, the provider's text) stays with
  // it across sweeps; an account no longer listed drops out.
  for (auto& a : found_)
    for (const auto& old : c.accounts)
      if (old.cred == a.cred && old.scope == a.scope) {
        a.state = old.state;
        a.handle = old.handle;
        a.note = old.note;
        a.checking = old.checking;   // lane E2-C6: a Check queued during the sweep keeps its flag
        a.end = old.end;
      }
  // The cap counts the accounts this sweep has read so far, never the last sweep's.
  size_t others = 0;
  for (size_t i = 0; i < reg_.at; ++i) others += reg_.connectors[i].accounts.size();
  if (others + found_.size() > kRegMaxAccounts) {
    found_.resize(others >= kRegMaxAccounts ? 0 : kRegMaxAccounts - others);
    cut_ = reg_.cut = true;
  }
  c.accounts.swap(found_);
  found_.clear();
}

DiscoveryJob::Step DiscoveryJob::finishCredentials(uint64_t nowEpoch) {
  for (auto& a : answerAccts_) found_.push_back(std::move(a));
  answerAccts_.clear();
  if (++scope_ < 3) return Step::Advanced;
  DiscoveredConnector& c = reg_.connectors[reg_.at];
  mergeAccounts(c);
  c.checked = true;
  scope_ = 0;
  if (++reg_.at < reg_.connectors.size()) return Step::Advanced;
  return endSweep(nowEpoch);
}

DiscoveryJob::Step DiscoveryJob::endSweep(uint64_t nowEpoch) {
  reg_.phase = SweepPhase::Idle;
  reg_.at = 0;
  reg_.refreshed = nowEpoch;
  reg_.stopped.clear();
  reg_.cut = cut_;
  return running() ? Step::Advanced : Step::Done;
}

void workspaceFromRegistry(const ConnectorRegistry& r, MistralWorkspace& ws) {
  ws = MistralWorkspace();
  ws.probed = true;
  ws.listed = "\n";
  ws.signedIn = "\n";
  for (const auto& c : r.connectors) {
    if (!c.active) continue;   // listed as inactive: not usable, as parseMistralWorkspaceConnectors rules
    ws.listed += c.name + "\n";
    if (!c.id.empty()) ws.listed += c.id + "\n";
    if (!c.signedIn) continue;   // Mistral's own hint, as the single probe read it (connectors_wire.h)
    ws.signedIn += c.name + "\n";
    if (!c.id.empty()) ws.signedIn += c.id + "\n";
  }
}

}  // namespace orch
}  // namespace nimbus
