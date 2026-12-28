// test_http_waits - offline (T2): what the daemon's HTTP server does with a request that comes in pieces, stops or is cut off
// (ruling 716). A body that did not come whole is never acted on, and a connection holds the one HTTP thread no longer than
// http_control.h says. In real time, so it runs for about half a minute. Run it on Linux and on macOS: only Linux gives an
// accepted socket the receive time of the listening one.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <future>
#include <string>
#include <thread>
#include <vector>

#include "engine_thread.h"
#include "http_control.h"
#include "reply_buffer.h"
#include "rig.h"
#include "test_util.h"

using namespace nimbusd;

namespace {

const char kToken[] = "s3kret-web-token";
const char kCut[] = R"(400 {"ok":false,"error":"Only part of this arrived, so nothing was done with it. Try again."})";

int msSince(std::chrono::steady_clock::time_point t) {
  return (int)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t).count();
}

struct Part {
  int afterMs;
  std::string bytes;
};
struct Heard {
  std::string answer;   // status and body; "" = the connection was closed without a word
  int ms = 0;           // from the connection to its end
};
enum class Then { Waits, HangsUp };

std::string statusAndBody(const std::string& out) {
  const size_t sp = out.find(' '), body = out.find("\r\n\r\n");
  return sp == std::string::npos || body == std::string::npos ? out : out.substr(sp + 1, 3) + " " + out.substr(body + 4);
}

// One connection: each part after its wait, then the sender waits for the answer, or hangs up its side first.
Heard talk(int port, const std::vector<Part>& parts, Then then = Then::Waits) {
  Heard h;
  sockaddr_in to{};
  to.sin_family = AF_INET;
  to.sin_port = htons((uint16_t)port);
  to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  const auto t0 = std::chrono::steady_clock::now();
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  const timeval most{20, 0};
  if (fd >= 0) setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &most, sizeof most);
  if (fd < 0 || ::connect(fd, (sockaddr*)&to, sizeof to) != 0) {
    h.answer = "no connection";
  } else {
    for (const Part& p : parts) {
      std::this_thread::sleep_for(std::chrono::milliseconds(p.afterMs));
      if (::send(fd, p.bytes.data(), p.bytes.size(), 0) < 0) break;   // the server closed it
    }
    if (then == Then::HangsUp) ::shutdown(fd, SHUT_WR);
    std::string out;
    char buf[4096];
    for (ssize_t n; (n = ::recv(fd, buf, sizeof buf, 0)) > 0;) out.append(buf, (size_t)n);
    h.answer = statusAndBody(out);
  }
  if (fd >= 0) ::close(fd);
  h.ms = msSince(t0);
  return h;
}

std::string post(const std::string& path, const std::string& type, size_t length) {
  return "POST " + path + " HTTP/1.0\r\nContent-Type: " + type + "\r\nX-Nimbus-Token: " + kToken + "\r\nContent-Length: " + std::to_string(length) + "\r\n\r\n";
}

struct Instance {
  std::string dir = ndtest::scratchDir("waits");
  Config cfg;
  NimbusdRig rig;
  EngineThread eng;
  ReplyBuffer replies;
  HttpControl http;
  int port = -1;
  Instance() : rig(cfg, options(dir)), eng(&rig), http(&eng, "127.0.0.1", 0, kToken, &replies, &rig) {
    eng.start();
    port = http.start();
  }
  ~Instance() {
    http.stop();
    eng.stop();
    ndtest::rmTree(dir);
  }
  static NimbusdRig::Options options(const std::string& dir) {
    ndtest::rmTree(dir);
    NimbusdRig::Options o;
    o.dataDir = dir + "/data";
    o.embeddings = false;
    o.embedDims = 64;
    o.devName = "Kitchen";
    return o;
  }
  bool store(const std::string& name, const std::string& bytes) {
    std::string err;
    return rig.files().put("home", name, bytes, err);
  }
  std::string file(const std::string& project, const std::string& name) {
    std::string got;
    return rig.files().fetch(project, name, got) ? got : std::string("none");
  }
  std::string said() { return replies.sinceJsonArray(0); }
};

struct Request {
  std::string head, body;
};
Request uploadOf(const std::string& bytes) {
  const std::string b = "----WebKitFormBoundaryN1mbusWaits";
  Request r;
  r.body = "--" + b + "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"plan.txt\"\r\nContent-Type: text/plain\r\n\r\n" + bytes + "\r\n--" + b + "--\r\n";
  r.head = post("/api/files/upload?project=chat&name=plan.txt", "multipart/form-data; boundary=" + b, r.body.size());
  return r;
}
Request formOf(const std::string& path, const std::string& body) { return {post(path, "application/x-www-form-urlencoded", body.size()), body}; }

// The first `keep` bytes of the body, then the sender hangs up.
Heard cutAt(int port, const Request& r, size_t keep) { return talk(port, {{0, r.head + r.body.substr(0, keep)}}, Then::HangsUp); }

void caseCut(ndtest::Ctx& c, Instance& i) {
  std::printf("  (a) a sender that hangs up in the middle of the body\n");
  const Request file = uploadOf(std::string(60000, 'x'));
  for (const size_t keep : {size_t(0), size_t(30000), file.body.size() - 1}) {
    c.eq(cutAt(i.port, file, keep).answer, kCut, "a file, " + std::to_string(keep) + " bytes of it");
    c.ok(i.file("chat", "plan.txt") == "none", "no part of it is stored");
  }
  const std::string text = R"({"chat_id":"owner","text":"Delete the old photos, but keep the ones of 2026"})";
  const Request message{post("/api/message", "application/json", text.size()), text};
  c.eq(cutAt(i.port, message, text.find(", but")).answer, kCut, "a message");
  c.ok(i.said().find("Delete the old photos") == std::string::npos, "half of it is no message: " + i.said());
  c.eq(cutAt(i.port, formOf("/api/config", "devName=Living+room"), 14).answer, kCut, "a setting");
  c.eq(i.rig.settings().devName, "Kitchen", "half a name is not taken");
  c.ok(i.store("trip", "The list.") && i.store("trip-2024", "An old one."), "two files");
  const std::string rm = "project=home&name=trip-2024";
  c.eq(cutAt(i.port, formOf("/api/files/rm", rm), rm.size() - 5).answer, kCut, "a deletion");
  c.eq(i.file("home", "trip"), "The list.", "and no other file is deleted for it");
  const std::string call = R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})";
  c.eq(cutAt(i.port, {post("/mcp", "application/json", call.size()), call}, call.size() - 1).answer, kCut, "a tool call");
}

void caseStall(ndtest::Ctx& c, Instance& i) {
  std::printf("  (b) a sender that stops for a while and goes on\n");
  const std::string bytes(60000, 'x');
  const Request file = uploadOf(bytes);
  const std::vector<Part> parts = {{0, file.head}, {1200, file.body.substr(0, 30000)}, {9000, file.body.substr(30000)}};
  Heard h = talk(i.port, parts);
  if (h.answer.rfind("503 ", 0) == 0) h = talk(i.port, parts);   // the engine was busy: asked again, as the answer says
  c.ok(h.answer.rfind("200 ", 0) == 0, "a file with 1.2 s after its head and 9 s in its middle: " + h.answer);
  c.ok(i.file("chat", "plan.txt") == bytes, "is stored whole: " + std::to_string(i.file("chat", "plan.txt").size()) + " bytes");
  const std::string text = R"({"chat_id":"owner","text":"Water the plants, not the cactus"})";
  c.eq(talk(i.port, {{0, post("/api/message", "application/json", text.size()) + text.substr(0, 45)}, {1200, text.substr(45)}}).answer,
       R"(202 {"queued":true})", "a message");
  c.ok(i.said().find("Water the plants, not the cactus") != std::string::npos, "is taken whole: " + i.said());
  c.eq(talk(i.port, {{0, "GET /hea"}, {1500, "lthz HTTP/1.0\r\n"}, {1500, "\r\n"}}).answer, "200 ok", "and a head in three pieces");
}

void caseHeldUp(ndtest::Ctx& c, Instance& i) {
  std::printf("  (c) how long one connection holds up the others\n");
  auto silent = std::async(std::launch::async, [&i] { return talk(i.port, {}); });
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  const Heard next = talk(i.port, {{0, "GET /healthz HTTP/1.0\r\n\r\n"}});
  const Heard first = silent.get();
  c.ok(next.answer == "200 ok" && next.ms < 4000, "one opened ahead, with nothing sent: the next is answered after " + std::to_string(next.ms) + " ms");
  c.ok(first.answer.empty() && first.ms >= 900 && first.ms < 4000, "and it is closed without a word after " + std::to_string(first.ms) + " ms");

  std::vector<Part> drip(1, {0, "GET /healthz HTTP/1.0\r\nX-Slow: "});
  drip.resize(16, {600, "a"});
  const Heard slow = talk(i.port, drip);
  c.ok(slow.answer.empty() && slow.ms >= 4900, "a head that does not end is closed, though its bytes keep coming: " + slow.answer);
  // What the sender sees of the end depends on its next byte; the server's side of it is the next connection's wait.
  auto dripping = std::async(std::launch::async, [&i, &drip] { return talk(i.port, drip); });
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  const Heard after = talk(i.port, {{0, "GET /healthz HTTP/1.0\r\n\r\n"}});
  (void)dripping.get();
  c.ok(after.answer == "200 ok" && after.ms >= 4000 && after.ms < 8000, "after 5 s: the next is answered after " + std::to_string(after.ms) + " ms");

  const Request file = uploadOf(std::string(60000, 'x'));
  i.rig.files().remove("chat", "plan.txt");
  const Heard stopped = talk(i.port, {{0, file.head + file.body.substr(0, 30000)}});
  c.eq(stopped.answer, kCut, "a body that stops");
  c.ok(stopped.ms >= 9900 && stopped.ms < 14000, "is given up after 10 s: " + std::to_string(stopped.ms) + " ms");
  c.ok(i.file("chat", "plan.txt") == "none", "and no part of it is stored");
}

void caseWrap(ndtest::Ctx& c) {
  std::printf("  (e) the 32-bit clock starts again at 0 after 49.7 days\n");
  for (const uint32_t from : {0u, 0xFFFFFFFFu - 2000u, 0xFFFFFFFFu}) {
    const HttpWait w{10000, from};
    const auto at = [&](uint32_t later) { return w.overAt(from + later); };
    c.ok(!at(0) && !at(2000) && !at(2001) && !at(9999), "a wait from " + std::to_string(from) + " on is not cut short");
    c.ok(at(10000) && at(10001) && at(3600000), "and ends in time");
  }
}

void caseStop(ndtest::Ctx& c, Instance& i) {
  std::printf("  (d) the daemon stops while a body is still to come\n");
  const std::string text = R"({"chat_id":"owner","text":"Book the table, but only for two"})";
  auto cut = std::async(std::launch::async, [&] { return talk(i.port, {{0, post("/api/message", "application/json", text.size()) + text.substr(0, 42)}}); });
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  const auto t0 = std::chrono::steady_clock::now();
  i.http.stop();
  const int ms = msSince(t0);
  (void)cut.get();
  c.ok(ms < 3000, "it does not wait for the rest: " + std::to_string(ms) + " ms");
  c.ok(i.said().find("Book the table") == std::string::npos, "and takes no half of it");
}

}  // namespace

int main() {
  std::signal(SIGPIPE, SIG_IGN);   // as main.cpp has it
  std::printf("=== the daemon's HTTP server and a request that does not come whole (T2, offline, loopback) ===\n");
  for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY", "TAVILY_API_KEY"}) unsetenv(k);
  ndtest::Ctx c;
  {
    Instance i;
    c.ok(i.port > 0, "the server is up");
    caseCut(c, i);
    caseStall(c, i);
    caseHeldUp(c, i);
    caseStop(c, i);
  }
  caseWrap(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  std::printf("%s\n", c.failures ? "FAILED" : "PASSED");
  return c.failures ? 1 : 0;
}
