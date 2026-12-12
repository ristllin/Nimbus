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

constexpr char kMagic[] = "NCR1";

void splitTabs(const std::string& line, std::vector<std::string>& out) {
  out.clear();
  size_t from = 0;
  for (;;) {
    const size_t t = line.find('\t', from);
    out.push_back(line.substr(from, t == std::string::npos ? std::string::npos : t - from));
    if (t == std::string::npos) return;
    from = t + 1;
  }
}

long toLong(const std::string& s) { return std::strtol(s.c_str(), nullptr, 10); }

std::string connectorLine(const DiscoveredConnector& c) {
  return "C\t" + c.name + "\t" + c.id + "\t" + c.title + "\t" + c.protocol + "\t" + c.visibility + "\t" +
         (c.checked ? "1" : "0") + "\t" + std::to_string(c.tools) + "\t" + std::to_string(c.readOnly) + "\n";
}

std::string accountLine(const DiscoveredAccount& a) {
  return std::string("A\t") + a.cred + "\t" + a.title + "\t" + a.scope + "\t" + (a.isDefault ? "1" : "0") + "\t" +
         std::to_string((int)a.state) + "\t" + a.handle + "\t" + a.note + "\n";
}

bool parseConnector(const std::vector<std::string>& f, DiscoveredConnector& c) {
  if (f.size() != 9 || f[1].empty()) return false;
  c.name = regClip(f[1], kRegMaxField);
  c.id = regClip(f[2], kRegMaxField);
  c.title = regClip(f[3], kRegMaxField);
  c.protocol = regClip(f[4], kRegMaxField);
  c.visibility = regClip(f[5], kRegMaxField);
  c.checked = f[6] == "1";
  c.tools = (int)toLong(f[7]);
  c.readOnly = (int)toLong(f[8]);
  return true;
}

bool parseAccount(const std::vector<std::string>& f, DiscoveredAccount& a) {
  if (f.size() != 8 || f[1].empty() || f[3].size() != 1) return false;
  a.cred = regClip(f[1], kRegMaxField);
  a.title = regClip(f[2], kRegMaxField);
  a.scope = f[3][0];
  a.isDefault = f[4] == "1";
  const long st = toLong(f[5]);
  a.state = st == 1 ? AccountState::Answers : st == 2 ? AccountState::ToolError : AccountState::NotChecked;
  a.handle = regClip(f[6], kRegMaxField);
  a.note = regClip(f[7], kRegMaxNote);
  return true;
}

void jsonStr(std::string& out, const std::string& s) {
  out += '"';
  for (unsigned char c : s) {
    if (c == '"' || c == '\\') {
      out += '\\';
      out += (char)c;
    } else if (c < 0x20) {
      char b[8];
      std::snprintf(b, sizeof b, "\\u%04x", c);
      out += b;
    } else {
      out += (char)c;
    }
  }
  out += '"';
}

const char* scopeWord(char s) { return s == 'w' ? "workspace" : s == 'o' ? "organization" : "user"; }

}  // namespace

std::string dumpRegistry(const ConnectorRegistry& r) {
  std::string out = std::string(kMagic) + "\t" + r.provider + "\t" + r.keyTag + "\t" + std::to_string(r.refreshed) +
                    "\t" + std::to_string((int)r.phase) + "\t" + std::to_string(r.at) + "\t" + r.stopped + "\n";
  for (const auto& c : r.connectors) {
    std::string block = connectorLine(c);
    for (const auto& a : c.accounts) block += accountLine(a);
    if (out.size() + block.size() > kRegistryMaxBytes) break;   // bounded: the rest is left out
    out += block;
  }
  return out;
}

bool loadRegistry(const std::string& text, const std::string& keyTag, ConnectorRegistry& out) {
  out = ConnectorRegistry();
  out.keyTag = keyTag;
  if (text.empty() || text.size() > kRegistryMaxBytes) return false;
  ConnectorRegistry r;
  std::vector<std::string> f;
  size_t from = 0;
  bool first = true;
  size_t accounts = 0;
  while (from < text.size()) {
    const size_t nl = text.find('\n', from);
    if (nl == std::string::npos) return false;   // torn: every record ends its line
    splitTabs(text.substr(from, nl - from), f);
    from = nl + 1;
    if (first) {
      if (f.size() != 7 || f[0] != kMagic || f[2] != keyTag) return false;
      r.provider = f[1];
      r.keyTag = f[2];
      r.refreshed = (uint64_t)std::strtoull(f[3].c_str(), nullptr, 10);
      const long ph = toLong(f[4]);
      r.phase = ph == 1 ? SweepPhase::List : ph == 2 ? SweepPhase::Credentials : SweepPhase::Idle;
      r.at = (uint16_t)toLong(f[5]);
      r.stopped = regClip(f[6], kRegMaxField);
      first = false;
      continue;
    }
    if (f[0] == "C") {
      if (r.connectors.size() >= kRegMaxConnectors) return false;
      DiscoveredConnector c;
      if (!parseConnector(f, c)) return false;
      r.connectors.push_back(std::move(c));
    } else if (f[0] == "A") {
      DiscoveredAccount a;
      if (r.connectors.empty() || !parseAccount(f, a)) return false;
      if (r.connectors.back().accounts.size() >= kRegMaxAccountsPerConnector || ++accounts > kRegMaxAccounts)
        return false;
      r.connectors.back().accounts.push_back(std::move(a));
    } else {
      return false;
    }
  }
  if (first) return false;
  out = std::move(r);
  return true;
}

std::string registryJson(const ConnectorRegistry& r, bool checking) {
  std::string j = "{\"provider\":";
  jsonStr(j, r.provider);
  j += ",\"checking\":";
  j += checking ? "true" : "false";
  j += ",\"phase\":";
  j += r.phase == SweepPhase::List ? "\"list\"" : r.phase == SweepPhase::Credentials ? "\"accounts\"" : "\"idle\"";
  j += ",\"checked\":" + std::to_string(r.checkedCount()) + ",\"total\":" + std::to_string(r.connectors.size()) +
       ",\"connected\":" + std::to_string(r.connectedCount()) + ",\"accounts\":" + std::to_string(r.accountCount()) +
       ",\"refreshed\":" + std::to_string(r.refreshed) + ",\"stopped\":";
  jsonStr(j, r.stopped);
  j += ",\"connectors\":[";
  bool firstC = true;
  for (const auto& c : r.connectors) {
    if (!firstC) j += ',';
    firstC = false;
    j += "{\"name\":";
    jsonStr(j, c.name);
    j += ",\"title\":";
    jsonStr(j, c.title);
    j += ",\"protocol\":";
    jsonStr(j, c.protocol);
    j += ",\"visibility\":";
    jsonStr(j, c.visibility);
    j += ",\"checked\":";
    j += c.checked ? "true" : "false";
    j += ",\"tools\":" + std::to_string(c.tools) + ",\"readOnly\":" + std::to_string(c.readOnly) + ",\"accounts\":[";
    bool firstA = true;
    for (const auto& a : c.accounts) {
      if (!firstA) j += ',';
      firstA = false;
      j += "{\"cred\":";
      jsonStr(j, a.cred);
      j += ",\"title\":";
      jsonStr(j, a.title);
      j += ",\"scope\":\"";
      j += scopeWord(a.scope);
      j += "\",\"default\":";
      j += a.isDefault ? "true" : "false";
      j += ",\"state\":\"";
      j += accountStateWords(a.state);
      j += "\",\"handle\":";
      jsonStr(j, a.handle);
      j += ",\"note\":";
      jsonStr(j, a.note);
      j += '}';
    }
    j += "]}";
  }
  j += "]}";
  return j;
}

// ---- the streaming scanner ----------------------------------------------------------------------

void JsonScan::reset() {
  stack_.clear();
  memberKey_.clear();
  expectKey_.clear();
  st_ = St::Value;
  strIsKey_ = clipped_ = failed_ = done_ = false;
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
  Frame f;
  f.array = array;
  if (!stack_.empty() && !stack_.back().array) f.key = memberKey_.back();
  stack_.push_back(f);
  memberKey_.emplace_back();
  expectKey_.push_back(!array);
}

void JsonScan::endContainer(bool array) {
  if (stack_.empty() || stack_.back().array != array) {
    failed_ = true;   // a closer that does not match its opener
    return;
  }
  if (onClose_) onClose_(*this);
  stack_.pop_back();
  memberKey_.pop_back();
  expectKey_.pop_back();
  if (stack_.empty()) done_ = true;
}

void JsonScan::endScalar(bool isString) {
  if (stack_.empty()) {   // a bare scalar root
    if (onValue_) onValue_(*this, std::string(), buf_, isString, clipped_);
    done_ = true;
  } else if (isString && strIsKey_) {
    memberKey_.back() = buf_;
    expectKey_.back() = false;
  } else {
    if (!stack_.back().array && memberKey_.back().empty()) {
      failed_ = true;   // a value with no key inside an object
      return;
    }
    if (onValue_) onValue_(*this, stack_.back().array ? std::string() : memberKey_.back(), buf_, isString, clipped_);
  }
  buf_.clear();
  clipped_ = false;
  st_ = St::Value;
}

void JsonScan::put(char c) {
  switch (st_) {
    case St::Str:
      if (c == '"') {
        endScalar(true);
      } else if (c == '\\') {
        st_ = St::Esc;
      } else {
        const size_t cap = strIsKey_ ? kMaxKey : kMaxStr;
        if (buf_.size() < cap) buf_ += c;
        else clipped_ = true;
      }
      return;
    case St::Esc: {
      st_ = St::Str;
      char out = 0;
      switch (c) {
        case 'n': out = '\n'; break;
        case 't': out = '\t'; break;
        case 'r': out = '\r'; break;
        case 'b': out = '\b'; break;
        case 'f': out = '\f'; break;
        case 'u':
          st_ = St::Uni;
          uni_ = 0;
          uniLeft_ = 4;
          return;
        default: out = c; break;   // \" \\ \/
      }
      appendCode((unsigned char)out);
      return;
    }
    case St::Uni: {
      int v = -1;
      if (c >= '0' && c <= '9') v = c - '0';
      else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
      else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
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
      if (uni_ >= 0xDC00 && uni_ < 0xE000 && highSurrogate_) {
        appendCode(0x10000 + ((highSurrogate_ - 0xD800) << 10) + (uni_ - 0xDC00));
      } else {
        appendCode(uni_);
      }
      highSurrogate_ = 0;
      return;
    }
    case St::Lit:
      if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || c == '-' || c == '+' || c == '.' || c == 'E') {
        if (buf_.size() < 32) buf_ += c;
        return;
      }
      endScalar(false);
      if (failed_) return;
      break;   // the delimiter is read below
    case St::Value:
      break;
  }
  if (c == ' ' || c == '\n' || c == '\r' || c == '\t') return;
  if (done_) {
    failed_ = true;
    return;
  }
  switch (c) {
    case '{': beginContainer(false); return;
    case '[': beginContainer(true); return;
    case '}': endContainer(false); return;
    case ']': endContainer(true); return;
    case ',':
      if (stack_.empty()) {
        failed_ = true;
      } else if (!stack_.back().array) {
        memberKey_.back().clear();
        expectKey_.back() = true;
      }
      return;
    case ':':
      if (stack_.empty() || stack_.back().array || memberKey_.back().empty()) failed_ = true;
      return;
    case '"':
      st_ = St::Str;
      strIsKey_ = !stack_.empty() && !stack_.back().array && expectKey_.back();
      buf_.clear();
      clipped_ = false;
      return;
    default:
      if ((c >= '0' && c <= '9') || c == '-' || c == 't' || c == 'f' || c == 'n') {
        if (!stack_.empty() && !stack_.back().array && expectKey_.back()) {
          failed_ = true;   // a key must be a string
          return;
        }
        st_ = St::Lit;
        strIsKey_ = false;
        buf_.assign(1, c);
        return;
      }
      failed_ = true;
  }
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
      scan_([this](const JsonScan& s, const std::string& k, const std::string& t, bool isStr, bool clipped) {
              onValue(s, k, t, isStr, clipped);
            },
            [this](const JsonScan& s) { onClose(s); }) {}

void DiscoveryJob::start() {
  if (reg_.phase != SweepPhase::Idle) return;   // a running sweep goes on
  reg_.phase = SweepPhase::List;
  reg_.at = 0;
  reg_.stopped.clear();
  cursor_.clear();
  staged_.clear();
  failures_ = 0;
}

void DiscoveryJob::resume() {
  if (reg_.phase == SweepPhase::List) {   // RAM-only progress: begin the list again
    cursor_.clear();
    staged_.clear();
  } else if (reg_.phase == SweepPhase::Credentials && reg_.at >= reg_.connectors.size()) {
    reg_.phase = SweepPhase::Idle;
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
void DiscoveryJob::onValue(const JsonScan& s, const std::string& key, const std::string& text, bool isString,
                           bool clipped) {
  const int d = s.depth();
  switch (current()) {
    case Ask::List:
      if (d == 3 && s.keyAt(1, "items") && !s.frame(2).array && isString) {
        if (key == "name") item_.name = regClip(text, kRegMaxField);
        else if (key == "id") item_.id = regClip(text, kRegMaxField);
        else if (key == "protocol") item_.protocol = regClip(text, kRegMaxField);
        else if (key == "visibility") item_.visibility = regClip(text, kRegMaxField);
      } else if (d == 5 && s.keyAt(1, "items") && s.keyAt(3, "locale") && s.keyAt(4, "name") && key == "en" &&
                 isString) {
        item_.title = regClip(text, kRegMaxField);
      } else if (d == 2 && s.keyAt(1, "pagination") && key == "next_cursor") {
        nextCursor_ = isString ? text : std::string();
        cursorClipped_ = clipped;
      }
      return;
    case Ask::Credentials:
      if (d == 3 && s.keyAt(1, "credentials") && !s.frame(2).array) {
        if (key == "name" && isString) acct_.cred = regClip(text, kRegMaxField);
        else if (key == "title" && isString) acct_.title = regClip(text, kRegMaxField);
        else if (key == "is_default") acct_.isDefault = !isString && text == "true";
      }
      return;
    case Ask::Tools:
      if (d == 3 && s.frame(0).array && s.keyAt(2, "annotations") && key == "readOnlyHint" && !isString &&
          text == "true")
        ++readOnlyCount_;
      return;
    default:
      return;
  }
}

void DiscoveryJob::onClose(const JsonScan& s) {
  const int d = s.depth();
  switch (current()) {
    case Ask::List:
      if (d == 2 && s.keyAt(1, "items") && s.frame(1).array) sawShape_ = true;
      if (d == 3 && s.keyAt(1, "items") && !s.frame(2).array) {
        if (!item_.name.empty() && staged_.size() + answer_.size() < kRegMaxConnectors) answer_.push_back(item_);
        item_ = DiscoveredConnector();
      }
      return;
    case Ask::Credentials:
      if (d == 2 && s.keyAt(1, "credentials") && s.frame(1).array) sawShape_ = true;
      if (d == 3 && s.keyAt(1, "credentials") && !s.frame(2).array) {
        acct_.scope = kScopes[scope_][0];
        if (!acct_.cred.empty() && found_.size() + answerAccts_.size() < kRegMaxAccountsPerConnector)
          answerAccts_.push_back(acct_);
        acct_ = DiscoveredAccount();
      }
      return;
    case Ask::Tools:
      if (d == 1 && s.frame(0).array) sawShape_ = true;
      if (d == 2 && s.frame(0).array && !s.frame(1).array) ++toolCount_;
      return;
    default:
      return;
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
  if (status == 401) return stop("key refused");
  if (++failures_ >= kDiscoveryMaxFailures) {
    if (current() == Ask::Tools) {   // a connector's tools: give that ask up, the sweep goes on
      toolsWanted_.erase(toolsWanted_.begin());
      failures_ = 0;
      return Step::Advanced;
    }
    return stop(status == 429 ? "rate limited" : "no answer");
  }
  return Step::Retry;
}

DiscoveryJob::Step DiscoveryJob::finish(int status, bool complete, uint64_t nowEpoch) {
  const Ask ask = current();
  if (ask == Ask::None) return Step::Done;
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
  // Only a whole page counts: a page cut short and asked again never adds an item twice.
  for (auto& c : answer_) staged_.push_back(std::move(c));
  answer_.clear();
  if (!nextCursor_.empty() && nextCursor_ != cursor_ && staged_.size() < kRegMaxConnectors) {
    cursor_ = nextCursor_;
    return Step::Advanced;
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
    }
    c.checked = false;
  }
  reg_.connectors.swap(fresh);
  cursor_.clear();
  reg_.phase = SweepPhase::Credentials;
  reg_.at = 0;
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
      }
  size_t others = reg_.accountCount() - c.accounts.size();
  if (others + found_.size() > kRegMaxAccounts)
    found_.resize(others >= kRegMaxAccounts ? 0 : kRegMaxAccounts - others);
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
  return running() ? Step::Advanced : Step::Done;
}

void workspaceFromRegistry(const ConnectorRegistry& r, MistralWorkspace& ws) {
  ws = MistralWorkspace();
  ws.probed = true;
  ws.listed = "\n";
  ws.signedIn = "\n";
  for (const auto& c : r.connectors) {
    ws.listed += c.name + "\n";
    if (!c.id.empty()) ws.listed += c.id + "\n";
    if (c.accounts.empty()) continue;
    ws.signedIn += c.name + "\n";
    if (!c.id.empty()) ws.signedIn += c.id + "\n";
  }
}

}  // namespace orch
}  // namespace nimbus
