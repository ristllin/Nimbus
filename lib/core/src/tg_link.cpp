// tg_link - see nimbus/net/tg_link.h.
#include "nimbus/net/tg_link.h"

#include <ArduinoJson.h>
#include <strings.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace nimbus::net {

namespace {

// "bytes a-b/total" or "bytes */total".
void contentRange(const char* v, LinkHead& h) {
  while (*v == ' ') ++v;
  if (strncasecmp(v, "bytes", 5)) return;
  v += 5;
  while (*v == ' ') ++v;
  if (*v != '*') h.rangeStart = atoll(v);
  const char* slash = std::strchr(v, '/');
  if (slash && slash[1] != '*') h.rangeTotal = atoll(slash + 1);
}

void headLine(const char* line, LinkHead& h) {
  if (!strncasecmp(line, "Content-Length:", 15)) h.length = atoll(line + 15);
  else if (!strncasecmp(line, "Content-Range:", 14)) contentRange(line + 14, h);
  else if (!strncasecmp(line, "Connection:", 11)) h.close = std::strstr(line, "close") != nullptr;
  else if (!strncasecmp(line, "Transfer-Encoding:", 18)) h.chunked = std::strstr(line, "chunked") != nullptr;
}

}  // namespace

bool linkPathSafe(const std::string& s) {
  if (s.empty() || s.size() > 200) return false;
  return std::all_of(s.begin(), s.end(), [](char c) {
    return std::isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-' || c == '/';
  });
}

// One header line; what is past `cap` is read and dropped, so a long header leaves no tail to be read as the next line.
int TgLink::line(char* buf, int cap, uint32_t waitMs) {
  int i = 0, n = 0;
  uint8_t c = 0;
  while ((n = s_.recv(&c, 1, waitMs)) == 1 && c != '\n')
    if (c != '\r' && i < cap - 1) buf[i++] = (char)c;
  buf[i] = 0;
  silent_ = n == 0;
  return i;
}

// The final one: a 1xx before it is only a word that it comes (RFC 9110 15.2). No three digits, no answer: a line cut
// inside its number says nothing.
LinkHead TgLink::head(uint32_t waitMs) {
  char buf[160];
  for (int heads = 0; heads < 4; ++heads) {
    LinkHead h;
    if (line(buf, sizeof buf, waitMs) == 0) return h;
    const char* sp = std::strchr(buf, ' ');
    h.status = sp ? std::atoi(sp + 1) : 0;
    if (h.status < 100 || h.status > 599) break;
    for (int i = 0; i < 64 && line(buf, sizeof buf, waitMs) > 0; ++i) headLine(buf, h);
    if (h.status > 199) return h;
  }
  return LinkHead{};
}

LinkHead TgLink::get(const char* where, const char* token, const char* what, const char* name, const LinkAsk& how) {
  end();
  said_ = false;
  bodyMs_ = how.bodyMs();
  LinkHead h;
  bool old = false;   // HTTP/1.0, for a server that answers in chunks: its body then ends with the session
  for (int t = 0; t < 3; ++t) {
    char ask[480], range[48] = "";
    if (how.from) std::snprintf(range, sizeof range, "Range: bytes=%llu-\r\n", (unsigned long long)how.from);
    const int n = std::snprintf(ask, sizeof ask, "GET %s%s%s%s HTTP/1.%d\r\nHost: api.telegram.org\r\nConnection: %s\r\n%s\r\n",
                                where, token, what, name, old ? 0 : 1, old ? "close" : "keep-alive", range);
    const bool kept = s_.up();
    if (n >= (int)sizeof ask || (!kept && !s_.connect())) return LinkHead{};
    silent_ = false;
    h = s_.send(ask, (size_t)n) ? head(how.headMs) : LinkHead{};
    const bool again = h.status ? h.chunked && !old : kept && !(how.hint && silent_);
    if (!again) break;
    old = old || h.chunked;
    s_.close();
  }
  return begin(h);
}

// What the head says about the body: how long it is, and whether the session outlives it.
LinkHead TgLink::begin(LinkHead h) {
  if (h.chunked) h.status = 0;   // no body this link can read
  close_ = h.close || h.length < 0;
  left_ = h.status ? h.length : 0;
  if (!h.status || (left_ == 0 && close_)) s_.close();
  return h;
}

// The status alone is the proof that a message arrived, whatever comes of the body.
void TgLink::answered(TgSendSeen& seen) {
  said_ = true;
  const LinkHead h = head(kLinkSaidMs);
  seen.status = h.status;
  begin(h);
}

int TgLink::read(uint8_t* buf, size_t cap) {
  if (left_ == 0) return 0;
  const int n = s_.recv(buf, left_ > 0 ? std::min<size_t>(cap, (size_t)left_) : cap, said_ ? kLinkSaidMs : bodyMs_);
  if (n > 0) {
    if (left_ > 0) left_ -= n;
    if (left_ == 0 && close_) s_.close();
    return n;
  }
  const bool whole = n < 0 && left_ < 0;
  left_ = 0;
  s_.close();
  return whole ? 0 : -1;
}

// The rest of a body nobody wants: a short one (an error's words) is read away, else the session goes with it.
void TgLink::end() {
  uint8_t b[64];
  if (left_ > 0 && left_ <= (said_ ? kLinkSaidRestMax : kLinkRestMax))
    while (read(b, sizeof b) > 0) {
    }
  if (left_ == 0) return;
  left_ = 0;
  s_.close();
}

// Telegram refuses files over 20 MB here; its other 400s ("wrong file_id or the file is temporarily unavailable") may
// pass, so only "too big" is final.
bool LinkSource::resolve(const std::string& fileId, tgarc::OpenResult& r) {
  const LinkHead h = link_.get("/bot", token_.c_str(), "/getFile?file_id=", fileId.c_str());
  char body[1024];
  int at = 0;
  for (int n = 1; n > 0 && at < (int)sizeof body - 1; at += n) n = std::max(0, link_.read((uint8_t*)body + at, sizeof body - 1 - at));
  body[at] = 0;
  link_.end();
  ArduinoJson::Allocator* a = tgarc::jsonAllocator();
  JsonDocument d = a ? JsonDocument(a) : JsonDocument();
  deserializeJson(d, (const char*)body);
  path_ = d["result"]["file_path"] | "";
  if (h.status == 200 && linkPathSafe(path_)) {
    pathFor_ = fileId;
    return true;
  }
  pathFor_.clear();
  r.err = d["description"] | (h.status ? "getFile refused" : "connect failed");
  r.permanent = h.status == 400 && r.err.find("too big") != std::string::npos;
  return false;
}

// From `resumeAt` when the server agrees. A 206 must start exactly there (RFC 9110 15.3.7) or the file starts over; a 416
// whose total is what is already held means the file is complete.
tgarc::OpenResult LinkSource::open(const std::string& fileId, uint64_t resumeAt) {
  tgarc::OpenResult r;
  if (!linkPathSafe(fileId)) {
    r.permanent = true;
    r.err = "unsafe file id";
    return r;
  }
  if (pathFor_ != fileId && !resolve(fileId, r)) return r;
  LinkHead h = file(resumeAt);
  if (resumeAt && h.status == 416 && h.rangeTotal == (int64_t)resumeAt) {
    h.status = 206;
    h.length = 0;
    link_.end();
  } else if (resumeAt && (h.status == 416 || (h.status == 206 && h.rangeStart != (int64_t)resumeAt))) {
    h = file(0);
  }
  r.ok = h.status == 200 || h.status == 206;
  r.resumed = h.status == 206;
  r.total = h.length;
  if (r.ok) return r;
  link_.end();
  if (h.status == 404) pathFor_.clear();   // the link expired: getFile again next time
  char why[32];
  std::snprintf(why, sizeof why, "download status %d", h.status);
  r.err = why;
  return r;
}

}  // namespace nimbus::net
