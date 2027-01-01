#pragma once
#include <arpa/inet.h>
#include <curl/curl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "daemon_http.h"   // testProviderBase: the stand-in of a test rig
#include "nimbus/orch/mcp_client.h"   // ErrorKind

// public_https - the only way from a Virtual Nimbus to a tool server a person named, and to that server's sign-in pages
// (lane E2-SIGN1).
//
// The address comes from a person, or from a document such a server sent, and this process runs inside our cluster. So
// nothing but the public internet may be reached from here:
//   * https on port 443 only, a host name with a dot in it, no address literal, no user and password in the address;
//   * the address that is really connected is checked, in curl's own socket callback and on every connection: whatever a
//     name resolves to, the first time or the second, a private, loopback, link-local, metadata or other special address
//     gets no socket;
//   * no proxy from the environment, and no redirect is followed here: the caller sees it, and each hop is a request of its
//     own with all of these checks (fetchDocument: GET of a public document only, never with a token).
// One connection per request, and the certificate is checked as curl does by default.
//
// Tests: a rig with a stand-in for every service (daemon_http.h testProviderBase, its own gate) gets each request there
// after the checks of the address; PublicHttps::Test lets a test answer for the name service and see each verdict.
namespace nimbusd {

// ---- which addresses are public ------------------------------------------------------------------
namespace pubaddr {

struct Net4 {
  uint32_t net;
  int bits;
};

// Host byte order. The special-purpose table of IPv4 (RFC 6890 and its updates), multicast and the reserved rest.
inline bool v4(uint32_t a) {
  static constexpr Net4 kNot[] = {
      {0x00000000u, 8},    // this network
      {0x0A000000u, 8},    // private
      {0x64400000u, 10},   // carrier-grade NAT (and where clouds put internal services)
      {0x7F000000u, 8},    // loopback
      {0xA9FE0000u, 16},   // link-local, the metadata service
      {0xAC100000u, 12},   // private
      {0xC0000000u, 24},   // protocol assignments
      {0xC0000200u, 24},   // documentation
      {0xC0586300u, 24},   // 6to4 relay
      {0xC0A80000u, 16},   // private
      {0xC6120000u, 15},   // benchmarking
      {0xC6336400u, 24},   // documentation
      {0xCB007100u, 24},   // documentation
      {0xE0000000u, 4},    // multicast
      {0xF0000000u, 4},    // reserved, broadcast
  };
  for (const Net4& n : kNot)
    if ((a >> (32 - n.bits)) == (n.net >> (32 - n.bits))) return false;
  return true;
}

inline uint32_t be32(const uint8_t* p) {
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | uint32_t(p[3]);
}

// Only global unicast (2000::/3) is public; inside it, the special blocks are not, and a form that carries an IPv4 address
// is as public as that address. NAT64 (64:ff9b::/96) is outside 2000::/3 and allowed for a public IPv4 address only.
inline bool v6(const uint8_t a[16]) {
  static constexpr uint8_t kNat64[12] = {0x00, 0x64, 0xFF, 0x9B, 0, 0, 0, 0, 0, 0, 0, 0};
  if (std::memcmp(a, kNat64, sizeof kNat64) == 0) return v4(be32(a + 12));
  if ((a[0] & 0xE0) != 0x20) return false;
  if (a[0] == 0x20 && a[1] == 0x02) return v4(be32(a + 2));                                // 6to4
  if (a[0] == 0x20 && a[1] == 0x01 && a[2] < 0x02) return false;                           // 2001::/23: Teredo, ORCHID, benchmark
  if (a[0] == 0x20 && a[1] == 0x01 && a[2] == 0x0D && a[3] == 0xB8) return false;          // documentation
  if (a[0] == 0x3F && a[1] == 0xFF && (a[2] & 0xF0) == 0) return false;                    // documentation (3fff::/20)
  return true;
}

inline bool isPublic(const sockaddr* sa, size_t len) {
  if (!sa) return false;
  if (sa->sa_family == AF_INET && len >= sizeof(sockaddr_in)) {
    sockaddr_in in;
    std::memcpy(&in, sa, sizeof in);
    return ntohs(in.sin_port) == 443 && v4(ntohl(in.sin_addr.s_addr));
  }
  if (sa->sa_family == AF_INET6 && len >= sizeof(sockaddr_in6)) {
    sockaddr_in6 in;
    std::memcpy(&in, sa, sizeof in);
    return ntohs(in.sin6_port) == 443 && v6(in.sin6_addr.s6_addr);
  }
  return false;
}

}  // namespace pubaddr

// ---- an address a person or a document gave --------------------------------------------------------
// Read by curl's own parser, the one that connects later: there is no second opinion on what the host is.
struct PublicUrl {
  bool ok = false;
  std::string host;     // lower case, no dot at its end
  std::string target;   // path and query, "/" at least

  std::string text() const { return "https://" + host + target; }
  std::string origin() const { return "https://" + host; }

  static PublicUrl parse(const std::string& url) {
    PublicUrl out;
    Parts p;
    if (!split(url, p) || p.scheme != "https" || !p.user.empty() || !p.password.empty() || (!p.port.empty() && p.port != "443")) return out;
    for (char& c : p.host)
      if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    if (!p.host.empty() && p.host.back() == '.') p.host.pop_back();
    if (!publicName(p.host)) return out;
    out.ok = true;
    out.host = p.host;
    out.target = (p.path.empty() ? std::string("/") : p.path) + (p.query.empty() ? std::string() : "?" + p.query);
    return out;
  }
  struct Parts {
    std::string scheme, user, password, port, host, path, query;
  };
  static bool split(const std::string& url, Parts& p) {
    if (url.empty() || url.size() > kMax) return false;
    for (unsigned char c : url)
      if (c <= 0x20 || c == 0x7F || c == '\\') return false;
    CURLU* u = curl_url();
    const bool read = u && curl_url_set(u, CURLUPART_URL, url.c_str(), 0) == CURLUE_OK;
    if (read) {
      part(u, CURLUPART_SCHEME, p.scheme);
      part(u, CURLUPART_USER, p.user);
      part(u, CURLUPART_PASSWORD, p.password);
      part(u, CURLUPART_PORT, p.port);
      part(u, CURLUPART_HOST, p.host);
      part(u, CURLUPART_PATH, p.path);
      part(u, CURLUPART_QUERY, p.query);
    }
    curl_url_cleanup(u);
    return read;
  }

  // A name of the public name service: letters, digits, hyphens, at least one dot, no address in any spelling (the last
  // label of one is a number, 0x7f included) and none of the names that only mean something inside a network.
  static bool publicName(const std::string& h) {
    if (h.size() > 253 || h.find('.') == std::string::npos || !labels(h)) return false;
    const std::string last = h.substr(h.rfind('.') + 1);
    if (last[0] >= '0' && last[0] <= '9') return false;
    for (const char* inside : {"localhost", "local", "internal", "intranet", "lan", "home", "corp", "private", "svc",
                               "cluster", "localdomain", "arpa", "onion", "test", "invalid", "example"})
      if (last == inside) return false;
    return true;
  }
  // 1 to 63 letters, digits and hyphens between the dots.
  static bool labels(const std::string& h) {
    size_t label = 0;
    for (char c : h) {
      const bool letter = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
      if (c == '.' ? label == 0 : !letter) return false;
      label = c == '.' ? 0 : label + 1;
      if (label > 63) return false;
    }
    return label != 0;
  }

 private:
  static constexpr size_t kMax = 2048;
  static void part(CURLU* u, CURLUPart what, std::string& out) {
    char* p = nullptr;
    if (curl_url_get(u, what, &p, 0) == CURLUE_OK && p) out = p;
    if (p) curl_free(p);
  }
};

// ---- one exchange ----------------------------------------------------------------------------------
struct PublicRequest {
  std::string method = "GET";
  std::string url;
  std::vector<std::pair<std::string, std::string>> headers;
  std::string body;
  uint32_t timeoutMs = 8000;
  size_t maxBody = 160 * 1024;   // as the device holds (src/agent/connectors.cpp kMaxBodyBytes)
  const std::atomic<bool>* stop = nullptr;   // ends the exchange while it runs
  // Asked as the body grows: is the answer whole? Yes ends the exchange well (an event stream may stay open behind it).
  std::function<bool(const std::string& contentType, const std::string& body)> whole;
};

struct PublicResponse {
  int status = 0;   // 0: no answer; `kind` says why. An answer that was cut keeps its status and what came of its body
  std::string body;
  std::string contentType, session, wwwAuthenticate, location;
  nimbus::orch::mcp::ErrorKind kind = nimbus::orch::mcp::ErrorKind::None;
  bool sent = false;       // the request went out, its answer may still be missing
  bool notPublic = false;  // refused here: the address, or what its name resolves to, is not on the public internet
};

class PublicHttps {
 public:
  // For tests only, set in the test's own process.
  struct Test {
    std::vector<std::string> resolve;   // curl's "name:443:address[,address]": the name service's answer
    std::function<void(const sockaddr*, size_t, bool allowed)> verdict;   // each address curl wanted a socket for
    bool noSockets = false;             // a public address gets none either: no test reaches the internet
  };
  static Test& test() {
    static Test t;
    return t;
  }

  PublicHttps() {
    static const bool once = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;   // for the life of the process
    (void)once;
  }

  void exec(const PublicRequest& q, PublicResponse& r) const {
    using EK = nimbus::orch::mcp::ErrorKind;
    r = PublicResponse{};
    const PublicUrl u = PublicUrl::parse(q.url);
    CURL* h = u.ok ? curl_easy_init() : nullptr;
    if (!h) {
      r.notPublic = !u.ok;
      r.kind = EK::Connect;
      return;
    }
    Exchange x{&r, &q};
    curl_slist* hdrs = headersOf(q);
    const std::string& rig = testProviderBase();
    const std::string url = rig.empty() ? u.text() : rig + "/" + u.host + u.target;
    curl_easy_setopt(h, CURLOPT_URL, url.c_str());
    curl_easy_setopt(h, CURLOPT_PROXY, "");   // none, whatever the environment says
    curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(h, CURLOPT_FRESH_CONNECT, 1L);
    curl_easy_setopt(h, CURLOPT_FORBID_REUSE, 1L);
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h, CURLOPT_TIMEOUT_MS, long(q.timeoutMs));
    curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT_MS, long(q.timeoutMs < 8000 ? q.timeoutMs : 8000));
    curl_easy_setopt(h, CURLOPT_HTTPHEADER, hdrs);
    asked(h, q);
    curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, &PublicHttps::onBody);
    curl_easy_setopt(h, CURLOPT_WRITEDATA, &x);
    curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, &PublicHttps::onHeader);
    curl_easy_setopt(h, CURLOPT_HEADERDATA, &x);
    curl_slist* names = nullptr;
    if (rig.empty()) {
      onlyHttps(h);
      curl_easy_setopt(h, CURLOPT_OPENSOCKETFUNCTION, &PublicHttps::onSocket);
      curl_easy_setopt(h, CURLOPT_OPENSOCKETDATA, &x);
      for (const std::string& line : test().resolve) names = curl_slist_append(names, line.c_str());
      if (names) curl_easy_setopt(h, CURLOPT_RESOLVE, names);
    }
    const CURLcode rc = curl_easy_perform(h);
    long status = 0;
    curl_off_t pre = 0;
    curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &status);
    r.sent = curl_easy_getinfo(h, CURLINFO_PRETRANSFER_TIME_T, &pre) != CURLE_OK || pre > 0;
    curl_easy_cleanup(h);
    curl_slist_free_all(hdrs);
    curl_slist_free_all(names);
    r.status = int(status);
    if (x.tooLarge) r.kind = EK::TooLarge;
    else if (rc != CURLE_OK && !x.whole) r.kind = r.sent ? EK::Timeout : EK::Connect;
    r.notPublic = rc != CURLE_OK && !r.sent && x.refused;
  }

  // A public document (what a server and its sign-in service say of themselves): a GET that carries no secret, and up to
  // three redirects, each one a request of its own with every check again.
  void fetchDocument(const std::string& url, PublicResponse& r, const std::atomic<bool>* stop = nullptr) const {
    PublicRequest q;
    q.stop = stop;
    q.url = url;
    q.headers = {{"Accept", "application/json"}};
    for (int hop = 0;; ++hop) {
      exec(q, r);
      const bool moved = r.status == 301 || r.status == 302 || r.status == 303 || r.status == 307 || r.status == 308;
      if (!moved || hop == 3) return;
      const std::string to = against(q.url, r.location);
      if (to.empty()) return;
      q.url = to;
    }
  }

  // `location` read against the address that sent it ("" when curl cannot).
  static std::string against(const std::string& base, const std::string& location) {
    std::string out;
    CURLU* u = location.empty() ? nullptr : curl_url();
    if (!u) return out;
    char* p = nullptr;
    if (curl_url_set(u, CURLUPART_URL, base.c_str(), 0) == CURLUE_OK &&
        curl_url_set(u, CURLUPART_URL, location.c_str(), 0) == CURLUE_OK &&
        curl_url_get(u, CURLUPART_URL, &p, 0) == CURLUE_OK && p)
      out = p;
    if (p) curl_free(p);
    curl_url_cleanup(u);
    return out;
  }

 private:
  struct Exchange {
    PublicResponse* r;
    const PublicRequest* q;
    bool tooLarge = false;
    bool whole = false;   // ended here: the answer was all there
    bool refused = false;
  };

  static curl_slist* headersOf(const PublicRequest& q) {
    curl_slist* out = curl_slist_append(nullptr, "Expect:");
    for (const auto& h : q.headers) {
      const std::string line = h.first + ": " + h.second;
      if (line.find_first_of("\r\n") == std::string::npos) out = curl_slist_append(out, line.c_str());
    }
    return out;
  }

  // The body of a POST, and who may cut the request short.
  static void asked(CURL* h, const PublicRequest& q) {
    if (q.stop) {
      curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
      curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, &PublicHttps::onProgress);
      curl_easy_setopt(h, CURLOPT_XFERINFODATA, const_cast<std::atomic<bool>*>(q.stop));
    }
    if (q.method != "POST") return;
    curl_easy_setopt(h, CURLOPT_POST, 1L);
    curl_easy_setopt(h, CURLOPT_POSTFIELDS, q.body.data());
    curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE, long(q.body.size()));
  }

  static void onlyHttps(CURL* h) {
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, "https");
#else
    curl_easy_setopt(h, CURLOPT_PROTOCOLS, long(CURLPROTO_HTTPS));
#endif
  }

  static curl_socket_t onSocket(void* ud, curlsocktype purpose, curl_sockaddr* a) {
    auto* x = static_cast<Exchange*>(ud);
    const bool allowed = purpose == CURLSOCKTYPE_IPCXN && pubaddr::isPublic(&a->addr, a->addrlen);
    if (test().verdict) test().verdict(&a->addr, a->addrlen, allowed);
    if (!allowed) x->refused = true;
    if (!allowed || test().noSockets) return CURL_SOCKET_BAD;
    return ::socket(a->family, a->socktype, a->protocol);
  }

  static int onProgress(void* ud, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return static_cast<const std::atomic<bool>*>(ud)->load() ? 1 : 0;
  }

  static size_t onBody(char* p, size_t size, size_t n, void* ud) {
    auto* x = static_cast<Exchange*>(ud);
    if (x->r->body.size() + size * n > x->q->maxBody) {
      x->tooLarge = true;
      return 0;
    }
    x->r->body.append(p, size * n);
    x->whole = x->q->whole && x->q->whole(x->r->contentType, x->r->body);
    return x->whole ? 0 : size * n;
  }

  static size_t onHeader(char* p, size_t size, size_t n, void* ud) {
    auto* x = static_cast<Exchange*>(ud);
    std::string line(p, size * n);
    line.erase(line.find_last_not_of(" \t\r\n") + 1);
    const size_t colon = line.find(':');
    if (colon == std::string::npos) return size * n;
    std::string name = line.substr(0, colon);
    for (char& c : name)
      if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    const size_t from = line.find_first_not_of(" \t", colon + 1);
    const std::string value = from == std::string::npos ? std::string() : line.substr(from);
    if (name == "content-type") x->r->contentType = value;
    else if (name == "mcp-session-id") x->r->session = value;
    else if (name == "www-authenticate" && x->r->wwwAuthenticate.empty()) x->r->wwwAuthenticate = value;
    else if (name == "location") x->r->location = value;
    return size * n;
  }
};

}  // namespace nimbusd
