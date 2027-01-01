// test_public_https - lane E2-SIGN1: what may be reached from a Virtual Nimbus for a tool server somebody named, and what
// may not. Offline: the name service's answers are the test's own (PublicHttps::Test), and no socket to a public address is
// ever made (noSockets).
#include <netinet/in.h>

#include <cstdlib>
#include <string>
#include <vector>

#include "loopback_server.h"
#include "public_https.h"
#include "test_util.h"

using nimbusd::PublicHttps;
using nimbusd::PublicRequest;
using nimbusd::PublicResponse;
using nimbusd::PublicUrl;

namespace {

bool open4(const char* text, int port = 443) {
  sockaddr_in in{};
  in.sin_family = AF_INET;
  in.sin_port = htons(uint16_t(port));
  inet_pton(AF_INET, text, &in.sin_addr);
  return nimbusd::pubaddr::isPublic(reinterpret_cast<const sockaddr*>(&in), sizeof in);
}
bool open6(const char* text, int port = 443) {
  sockaddr_in6 in{};
  in.sin6_family = AF_INET6;
  in.sin6_port = htons(uint16_t(port));
  inet_pton(AF_INET6, text, &in.sin6_addr);
  return nimbusd::pubaddr::isPublic(reinterpret_cast<const sockaddr*>(&in), sizeof in);
}

void addresses(ndtest::Ctx& t) {
  for (const char* a : {"0.0.0.0", "0.1.2.3", "10.0.0.1", "10.255.255.255", "100.64.0.1", "100.127.255.254", "127.0.0.1",
                        "127.255.0.9", "169.254.169.254", "169.254.0.1", "172.16.0.1", "172.31.255.255", "192.0.0.170",
                        "192.0.2.5", "192.88.99.1", "192.168.0.1", "192.168.255.255", "198.18.0.1", "198.19.255.1",
                        "198.51.100.7", "203.0.113.9", "224.0.0.251", "239.1.1.1", "240.0.0.1", "255.255.255.255"})
    t.ok(!open4(a), std::string("no socket to ") + a);
  for (const char* a : {"1.1.1.1", "9.255.255.255", "11.0.0.0", "100.63.255.255", "100.128.0.0", "126.255.255.255",
                        "128.0.0.1", "169.253.255.255", "169.255.0.0", "172.15.255.255", "172.32.0.0", "192.0.1.1",
                        "192.167.255.255", "192.169.0.0", "198.17.255.255", "198.20.0.0", "223.255.255.255"})
    t.ok(open4(a), std::string("public: ") + a);
  for (const char* a : {"::", "::1", "::ffff:127.0.0.1", "::ffff:10.0.0.1", "::ffff:169.254.169.254", "::ffff:1.1.1.1",
                        "::127.0.0.1", "fc00::1", "fd00:ec2::254", "fdff::1", "fe80::1", "fec0::1", "ff02::1",
                        "2001::1", "2001:10::1", "2001:db8::1", "3fff::1", "2002:7f00:1::", "2002:a00:1::1",
                        "2002:a9fe:a9fe::", "64:ff9b::a9fe:a9fe", "64:ff9b::7f00:1", "64:ff9b::a00:1", "64:ff9b:1::1",
                        "100::1", "5f00::1", "4000::1"})
    t.ok(!open6(a), std::string("no socket to ") + a);
  for (const char* a : {"2606:4700:4700::1111", "2a00:1450:4001::200e", "2001:4860:4860::8888", "2002:101:101::1",
                        "64:ff9b::101:101"})
    t.ok(open6(a), std::string("public: ") + a);
  t.ok(!open4("1.1.1.1", 80) && !open4("1.1.1.1", 8443) && !open6("2606:4700:4700::1111", 22), "only port 443");
  sockaddr other{};
  other.sa_family = AF_UNIX;
  t.ok(!nimbusd::pubaddr::isPublic(&other, sizeof other) && !nimbusd::pubaddr::isPublic(nullptr, 0), "no other kind of socket");
}

void names(ndtest::Ctx& t) {
  for (const char* u :
       {"http://tools.service.com/mcp", "ftp://tools.service.com/", "file:///etc/passwd", "gopher://tools.service.com/",
        "https://", "", "tools.service.com/mcp", "//tools.service.com/mcp", "https://localhost/", "https://LOCALHOST./",
        "https://a.localhost/", "https://kubernetes.default.svc/", "https://kubernetes.default.svc.cluster.local/",
        "https://metadata.google.internal/computeMetadata/v1/", "https://metadata/", "https://router.lan/",
        "https://printer.home.arpa/", "https://127.0.0.1/", "https://127.1/", "https://2130706433/", "https://0x7f000001/",
        "https://0x7f.0.0.1/", "https://0177.0.0.1/", "https://017700000001/", "https://1.1.1.1/", "https://[::1]/",
        "https://[::ffff:7f00:1]/", "https://[2606:4700:4700::1111]/", "https://tools.service.com:8443/mcp",
        "https://tools.service.com:80/", "https://me@tools.service.com/", "https://me:pw@tools.service.com/",
        "https://tools.service.com@10.0.0.1/", "https://tools.service.com\\@10.0.0.1/", "https://tools.service.com/ a",
        "https://tools.service.com/\r\nHost: x", "https://tools..com/", "https://.service.com/", "javascript:alert(1)"})
    t.ok(!PublicUrl::parse(u).ok, std::string("not taken: ") + u);
  PublicUrl u = PublicUrl::parse("https://Tools.Service.com:443/mcp/v1?a=b#part");
  t.ok(u.ok, "a public address is taken");
  t.eq(u.text(), "https://tools.service.com/mcp/v1?a=b", "... in one spelling, without its fragment");
  t.eq(PublicUrl::parse("https://tools.service.com").text(), "https://tools.service.com/", "no path is the root");
  t.ok(!PublicUrl::parse("https://tools.service.com/" + std::string(3000, 'a')).ok, "an endless address is not taken");
}

// What the name service says is not believed: the address of the socket is looked at.
void resolved(ndtest::Ctx& t) {
  struct Seen {
    int asked = 0, allowed = 0;
  } seen;
  PublicHttps::Test& test = PublicHttps::test();
  test.noSockets = true;
  test.verdict = [&seen](const sockaddr*, size_t, bool allowed) {
    seen.asked++;
    seen.allowed += allowed ? 1 : 0;
  };
  const PublicHttps http;
  PublicRequest q;
  PublicResponse r;
  q.url = "https://tools.service.com/mcp";
  q.timeoutMs = 3000;
  for (const char* inside : {"10.0.0.1", "127.0.0.1", "169.254.169.254", "192.168.1.1", "100.100.100.200", "[::1]",
                             "[fd00:ec2::254]", "[::ffff:10.0.0.1]", "127.0.0.1,10.1.1.1,169.254.169.254"}) {
    seen = Seen{};
    test.resolve = {std::string("tools.service.com:443:") + inside};
    http.exec(q, r);
    t.ok(seen.asked > 0 && seen.allowed == 0, std::string("a public name that means ") + inside + " gets no socket");
    t.ok(r.status == 0 && r.notPublic && !r.sent, "... nothing was sent, and the caller knows why");
  }
  // The first answer is public, the second is not: every request is checked where it connects.
  seen = Seen{};
  test.resolve = {"tools.service.com:443:1.1.1.1"};
  http.exec(q, r);
  t.ok(seen.allowed == 1 && !r.notPublic, "the first answer is public: a socket would be made");
  seen = Seen{};
  test.resolve = {"tools.service.com:443:10.0.0.1"};
  http.exec(q, r);
  t.ok(seen.asked == 1 && seen.allowed == 0 && r.notPublic, "the second one is not: none is");
  // No proxy from the environment: it would be asked for everything, and connect inside for us.
  ::setenv("https_proxy", "http://127.0.0.1:9", 1);
  ::setenv("ALL_PROXY", "http://127.0.0.1:9", 1);
  seen = Seen{};
  test.resolve = {"tools.service.com:443:1.1.1.1"};
  http.exec(q, r);
  t.ok(seen.asked == 1 && seen.allowed == 1, "a proxy in the environment is not used");
  ::unsetenv("https_proxy");
  ::unsetenv("ALL_PROXY");
  // An address that is refused never gets to the name service.
  seen = Seen{};
  q.url = "https://169.254.169.254/latest/meta-data/";
  http.exec(q, r);
  t.ok(seen.asked == 0 && r.notPublic && r.status == 0, "an address literal is refused before anything is asked");
  test = PublicHttps::Test{};
}

std::string moved(const std::string& to) { return ndtest::response("HTTP/1.1 302 Found", {"Location: " + to}, ""); }

void redirects(ndtest::Ctx& t) {
  const std::string doc = ndtest::response("HTTP/1.1 200 OK", {"Content-Type: application/json"}, "{\"a\":1}");
  const PublicHttps http;
  PublicResponse r;
  {
    ndtest::CannedServer s({moved("/two"), moved("https://other.service.com/three"), doc});
    nimbusd::testProviderBase() = "http://127.0.0.1:" + std::to_string(s.port());
    http.fetchDocument("https://tools.service.com/one", r);
    s.join();
    t.ok(r.status == 200 && r.body == "{\"a\":1}", "a document that moved is found");
    t.ok(s.requestLines().size() == 3 && s.requestLines()[1].find("/tools.service.com/two") != std::string::npos &&
             s.requestLines()[2].find("/other.service.com/three") != std::string::npos,
         "... each hop is a request of its own");
  }
  for (const char* to : {"http://tools.service.com/", "https://10.0.0.1/", "https://metadata.google.internal/",
                         "https://localhost/", "file:///etc/passwd", "https://tools.service.com:8080/"}) {
    ndtest::CannedServer s({moved(to)});
    nimbusd::testProviderBase() = "http://127.0.0.1:" + std::to_string(s.port());
    http.fetchDocument("https://tools.service.com/one", r);
    s.join();
    t.ok(r.status == 0 && r.notPublic && s.requestLines().size() == 1, std::string("not followed to ") + to);
  }
  {
    ndtest::CannedServer s({moved("/1"), moved("/2"), moved("/3"), moved("/4")});
    nimbusd::testProviderBase() = "http://127.0.0.1:" + std::to_string(s.port());
    http.fetchDocument("https://tools.service.com/0", r);
    s.join();
    t.ok(r.status == 302 && s.requestLines().size() == 4, "a circle ends after three");
  }
  {   // a request that carries something is never sent on
    ndtest::CannedServer s({moved("https://other.service.com/")});
    nimbusd::testProviderBase() = "http://127.0.0.1:" + std::to_string(s.port());
    PublicRequest q;
    q.method = "POST";
    q.url = "https://tools.service.com/mcp";
    q.headers = {{"Authorization", "Bearer made-up"}, {"X-Bad", "a\r\nInjected: 1"}};
    q.body = "{}";
    http.exec(q, r);
    s.join();
    t.ok(r.status == 302 && s.requestLines().size() == 1, "a request with a token follows no redirect");
  }
  {
    ndtest::CannedServer s({ndtest::response("HTTP/1.1 200 OK", {"Mcp-Session-Id: abc", "WWW-Authenticate: Bearer x=\"y\""},
                                             std::string(5000, 'x'))});
    nimbusd::testProviderBase() = "http://127.0.0.1:" + std::to_string(s.port());
    PublicRequest q;
    q.url = "https://tools.service.com/mcp";
    q.maxBody = 4000;
    http.exec(q, r);
    s.join();
    t.ok(r.kind == nimbus::orch::mcp::ErrorKind::TooLarge && r.body.size() <= 4000, "an answer past the limit is cut off and says so");
    t.ok(r.session == "abc" && r.wwwAuthenticate == "Bearer x=\"y\"", "the headers the client reads");
  }
  nimbusd::testProviderBase().clear();
}

}  // namespace

int main() {
  ndtest::Ctx t;
  t.suite = "public_https";
  addresses(t);
  names(t);
  resolved(t);
  redirects(t);
  std::printf("%s: %d checks, %d failures\n", t.suite, t.checks, t.failures);
  return t.failures ? 1 : 0;
}
