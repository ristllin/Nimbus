// tg_link - see nimbus/net/tg_link.h.
#include "nimbus/net/tg_link.h"

#include <ArduinoJson.h>
#include <strings.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

namespace nimbus::net {

namespace {

// HTTP/1.0 (`old`) for a server that answers in chunks: its body then ends with the session.
std::string request(const std::string& path, uint64_t from, bool old) {
  std::string s = "GET " + path + (old ? " HTTP/1.0\r\n" : " HTTP/1.1\r\n") + "Host: api.telegram.org\r\nConnection: " +
                  (old ? "close" : "keep-alive") + "\r\n";
  if (from) s += "Range: bytes=" + std::to_string(from) + "-\r\n";
  return s + "\r\n";
}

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
int TgLink::line(char* buf, int cap) {
  int i = 0;
  uint8_t c = 0;
  while (s_.recv(&c, 1, kLinkHeadMs) == 1 && c != '\n')
    if (c != '\r' && i < cap - 1) buf[i++] = (char)c;
  buf[i] = 0;
  return i;
}

LinkHead TgLink::head() {
  LinkHead h;
  char buf[160];
  if (line(buf, sizeof buf) == 0) return h;
  const char* sp = std::strchr(buf, ' ');
  h.status = sp ? std::atoi(sp + 1) : 0;
  for (int i = 0; i < 64 && line(buf, sizeof buf) > 0; ++i) headLine(buf, h);
  return h;
}

LinkHead TgLink::get(const std::string& path, uint64_t from) {
  end();
  LinkHead h;
  bool old = false;
  for (int t = 0; t < 3; ++t) {
    const bool kept = s_.up();
    if (!kept && !s_.connect()) return LinkHead{};
    h = s_.send(request(path, from, old)) ? head() : LinkHead{};
    const bool again = h.status ? h.chunked && !old : kept;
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

int TgLink::read(uint8_t* buf, size_t cap) {
  if (left_ == 0) return 0;
  const int n = s_.recv(buf, left_ > 0 ? std::min<size_t>(cap, (size_t)left_) : cap, kLinkBodyMs);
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
  while (left_ > 0 && left_ <= 1024 && read(b, sizeof b) > 0) {
  }
  if (left_ == 0) return;
  left_ = 0;
  s_.close();
}

// Telegram refuses files over 20 MB here; its other 400s ("wrong file_id or the file is temporarily unavailable") may
// pass, so only "too big" is final.
bool LinkSource::resolve(const std::string& fileId, tgarc::OpenResult& r) {
  const LinkHead h = link_.get("/bot" + token_ + "/getFile?file_id=" + fileId);
  std::string body;
  char buf[256];
  for (int n = 1; n > 0 && body.size() < 2048;)
    if ((n = link_.read((uint8_t*)buf, sizeof buf)) > 0) body.append(buf, (size_t)n);
  link_.end();
  ArduinoJson::Allocator* a = tgarc::jsonAllocator();
  JsonDocument d = a ? JsonDocument(a) : JsonDocument();
  deserializeJson(d, body);
  const char* path = d["result"]["file_path"] | "";
  if (h.status == 200 && (d["ok"] | false) && linkPathSafe(path)) {
    pathFor_ = fileId;
    path_ = path;
    return true;
  }
  const char* why = d["description"] | "";
  r.permanent = h.status == 400 && std::strstr(why, "too big");
  r.err = !h.status ? "connect failed" : *why ? std::string(why) : "getFile status " + std::to_string(h.status);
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
  const std::string path = "/file/bot" + token_ + "/" + path_;
  LinkHead h = link_.get(path, resumeAt);
  if (resumeAt && h.status == 416 && h.rangeTotal == (int64_t)resumeAt) {
    link_.end();
    r.ok = r.resumed = true;
    r.total = 0;
    return r;
  }
  if (resumeAt && (h.status == 416 || (h.status == 206 && h.rangeStart != (int64_t)resumeAt))) h = link_.get(path);
  r.ok = h.status == 200 || h.status == 206;
  if (r.ok) {
    r.resumed = h.status == 206;
    r.total = h.length;
    return r;
  }
  link_.end();
  if (h.status == 404) pathFor_.clear();   // the link expired: getFile again next time
  r.err = h.status ? "download status " + std::to_string(h.status) : "connect failed";
  return r;
}

}  // namespace nimbus::net
