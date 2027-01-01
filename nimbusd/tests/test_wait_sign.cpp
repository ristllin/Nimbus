// test_wait_sign - lane E2-HST1: the typing sign of a Telegram chat while a picture is made (up to 90 seconds). Offline
// and on this machine's loopback alone.
//   (a) a request without a callback sets the same curl options as before, in the same order;
//   (b) the callback runs while the answer is awaited, and only a stop of the daemon ends the exchange;
//   (c) the sign: every four seconds, two seconds at most, a failed one never ends the request and is logged once;
//   (d) a whole instance and a stand-in for every service: only the Telegram chat that asked gets signs, a sign that is
//       never answered costs the picture nothing but time;
//   (e) a Stop while a picture is made: the wait ends, what may have been billed counts, no message is lost.
#include <curl/curl.h>
#include <fcntl.h>
#include <unistd.h>

#include <functional>
#include <string>
#include <utility>
#include <vector>

static std::vector<std::pair<int, std::string>> gOptions;   // every option set, in order; a number's value too
static std::string shownOption(long v) { return std::to_string(v); }
template <class T>
static std::string shownOption(const T&) { return "-"; }
template <class T>
static CURLcode setOption(CURL* h, CURLoption o, T v) {
  gOptions.push_back({int(o), shownOption(v)});
  return (curl_easy_setopt)(h, o, v);
}
#undef curl_easy_setopt
#define curl_easy_setopt(h, o, v) setOption(h, o, v)
#include "daemon_http.h"
#undef curl_easy_setopt

#include <dirent.h>

#include "../../test/support/fake_http.h"
#include "ability_instance.h"
#include "hosted_paid.h"
#include "loopback_server.h"
#include "telegram.h"
#include "test_util.h"

namespace {

using nimbusd::DaemonHttpTransport;
using nimbusd::WaitSign;

agent::HttpRequest post(int port, uint32_t timeoutMs = 5000) {
  agent::HttpRequest r;
  r.method = "POST";
  r.host = "127.0.0.1";
  r.port = uint16_t(port);
  r.tls = false;
  r.path = "/v1/images/generations";
  r.headers.push_back({"Content-Type", "application/json"});
  r.body = "{\"prompt\":\"a fig\"}";
  r.timeoutMs = timeoutMs;
  return r;
}

// What `run` writes to the daemon's log.
std::string stderrOf(const std::function<void()>& run) {
  const std::string file = ndtest::scratchDir("wait-sign") + ".log";
  std::fflush(stderr);
  const int kept = dup(2), to = open(file.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0600);
  dup2(to, 2);
  run();
  std::fflush(stderr);
  dup2(kept, 2);
  close(kept);
  close(to);
  std::string out;
  (void)nimbusd::fsutil::readFile(file, out);
  std::remove(file.c_str());
  return out;
}

void caseOptions(ndtest::Ctx& c) {
  std::printf("  (a) the options of a request nobody watches\n");
  DaemonHttpTransport t;
  agent::HttpResponse out;
  std::string err;
  const int port = ndtest::closedLoopbackPort();
  gOptions.clear();
  (void)t.exec(post(port), out, err);
  const auto plain = gOptions;
  // As v6.4.1 set them (daemon_http.h at 87ce9ab83).
  const std::vector<std::pair<int, std::string>> before = {
      {CURLOPT_URL, "-"}, {CURLOPT_HTTPHEADER, "-"}, {CURLOPT_TIMEOUT_MS, "5000"}, {CURLOPT_CONNECTTIMEOUT_MS, "15000"},
      {CURLOPT_WRITEFUNCTION, "-"}, {CURLOPT_WRITEDATA, "-"}, {CURLOPT_NOSIGNAL, "1"}, {CURLOPT_TCP_KEEPALIVE, "1"},
      {CURLOPT_FOLLOWLOCATION, "0"}, {CURLOPT_FRESH_CONNECT, "1"}, {CURLOPT_POST, "1"}, {CURLOPT_POSTFIELDS, "-"},
      {CURLOPT_POSTFIELDSIZE, "18"}};
  c.ok(plain == before, "the same options with the same values, in the same order (" + std::to_string(plain.size()) + ")");
  gOptions.clear();
  (void)t.execWaiting(post(port), out, err, [] { return true; });
  auto watched = gOptions;
  c.eqi((long)watched.size(), (long)before.size() + 3, "a watched one sets three more");
  watched.resize(before.size());
  c.ok(watched == before, "after the same ones");
  gOptions.clear();
  (void)t.exec(post(port), out, err);
  c.ok(gOptions == before, "and leaves nothing behind for the next request on the same handle");
}

void caseWaiting(ndtest::Ctx& c) {
  std::printf("  (b) while the answer is awaited\n");
  DaemonHttpTransport t;
  agent::HttpResponse out;
  std::string err;
  int calls = 0;
  {
    ndtest::CannedServer srv({""}, 2500);
    const auto count = [&calls] { return ++calls > 0; };
    c.ok(!t.execWaiting(post(srv.port()), out, err, count) && calls >= 2, "called while the server is silent: " + std::to_string(calls));
  }
  {
    ndtest::CannedServer srv({ndtest::response("HTTP/1.1 200 OK", {}, "{\"ok\":1}")});
    c.ok(t.execWaiting(post(srv.port()), out, err, [] { return true; }) && out.status == 200 && out.body == "{\"ok\":1}", "the answer is the same");
  }
  {
    ndtest::CannedServer srv({""}, 1500);
    const uint64_t start = nimbusd::vclock::steadyMs();
    int asked = 0;
    c.ok(!t.execWaiting(post(srv.port(), 9000), out, err, [&asked] { return ++asked < 3; }) && out.status == 0, "a stop ends it");
    c.ok(nimbusd::vclock::steadyMs() - start < 5000, "long before its own limit");
    c.ok(err.find(": no response") != std::string::npos || err.find("connect failed") != std::string::npos, "in the words of a cut exchange, so what may have been billed counts: " + err);
  }
}

void caseSign(ndtest::Ctx& c) {
  std::printf("  (c) the sign\n");
  int sent = 0;
  bool stop = false;
  std::string why;
  WaitSign s([&] { ++sent; return why; }, [&stop] { return stop; });
  c.ok(s() && sent == 0, "not at once: the turn showed one just before");
  for (int k = 0; k < 89; ++k) {
    nimbusd::vclock::advance(1);
    if (!s()) c.ok(false, "it goes on");
  }
  c.eqi(sent, 22, "over 89 seconds: one every four");
  why = "HTTP 429";
  const std::string log = stderrOf([&] {
    for (int k = 0; k < 40; ++k) {
      nimbusd::vclock::advance(1);
      if (!s()) c.ok(false, "a failed sign ends nothing");
    }
  });
  c.eqi(sent, 32, "a failed one is tried again at its time, never faster");
  const std::string line = "the typing sign was not sent: HTTP 429";
  c.ok(log.find(line) != std::string::npos && log.find(line) == log.rfind(line), "and is logged once: " + log);
  stop = true;
  c.ok(!s() && sent == 32, "the daemon stops: the request ends, no sign goes out");
  int slow = 0;
  WaitSign held([&slow] { ++slow; nimbusd::vclock::advance(4); return std::string(); }, nullptr);
  nimbusd::vclock::advance(4);
  c.ok(held() && held() && slow == 1, "after a sign that took its time the next one waits its four seconds too");

  // Two seconds at most, on Telegram's wire.
  harness_test::FakeHttpTransport http;
  nimbusd::TelegramChannel ch("1:TEST", &http, "");
  std::string err;
  (void)ch.sendChatAction("555", "typing", err, WaitSign::kLimitMs);
  c.ok(http.seen.size() == 1 && http.seen[0].timeoutMs == 2000 && http.seen[0].path == "/bot1:TEST/sendChatAction", "its limit is on the request");
  DaemonHttpTransport own;
  ndtest::CannedServer silent({""}, 4000);
  agent::HttpResponse out;
  const uint64_t start = nimbusd::vclock::steadyMs();
  (void)own.exec(post(silent.port(), WaitSign::kLimitMs), out, err);
  const uint64_t took = nimbusd::vclock::steadyMs() - start;
  c.ok(took >= 1900 && took < 3500, "a server that never answers holds it for two seconds: " + std::to_string(took));
}

// Every service of an instance on this machine: each request on a thread of its own. A path that is not told an answer
// is held until the instance gives up.
class StandIn {
 public:
  using Answer = std::function<std::string(const std::string& path, const std::string& body)>;   // "" = held
  explicit StandIn(Answer a) : answer_(std::move(a)) {
    fd_ = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof at;
    if (bind(fd_, (sockaddr*)&at, sizeof at) != 0 || listen(fd_, 8) != 0 || getsockname(fd_, (sockaddr*)&at, &len) != 0) return;
    nimbusd::testProviderBase() = "http://127.0.0.1:" + std::to_string(ntohs(at.sin_port));
    door_ = std::thread([this] { serve(); });
  }
  ~StandIn() {
    stop_ = true;
    if (door_.joinable()) door_.join();
    for (auto& t : each_) t.join();
    close(fd_);
    nimbusd::testProviderBase().clear();
  }
  // The bodies of the requests to a path, in the order they came.
  std::vector<std::string> sent(const std::string& path) const {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<std::string> out;
    for (const auto& s : seen_)
      if (ndtest::has(s.first, path)) out.push_back(s.second);
    return out;
  }
  bool waitFor(const std::string& path, size_t n, int ms) const {
    for (int k = 0; k < ms / 20 && sent(path).size() < n; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    return sent(path).size() >= n;
  }

 private:
  void serve() {
    while (!stop_) {
      pollfd p{fd_, POLLIN, 0};
      if (poll(&p, 1, 25) <= 0) continue;
      const int c = accept(fd_, nullptr, nullptr);
      if (c >= 0) each_.emplace_back([this, c] { one(c); });
    }
  }
  // More bytes into `buf`; false when the instance has gone or the test is over.
  bool more(int c, std::string& buf) const {
    while (!stop_) {
      pollfd p{c, POLLIN, 0};
      if (poll(&p, 1, 25) <= 0) continue;
      char chunk[4096];
      const ssize_t got = recv(c, chunk, sizeof chunk, 0);
      if (got <= 0) return false;
      buf.append(chunk, size_t(got));
      return true;
    }
    return false;
  }
  void one(int c) {
    std::string buf;
    while (ndtest::requestSize(buf) == std::string::npos || buf.size() < ndtest::requestSize(buf))
      if (!more(c, buf)) return (void)close(c);
    const std::string path = buf.substr(0, buf.find("\r\n")), body = buf.substr(buf.find("\r\n\r\n") + 4);
    {
      std::lock_guard<std::mutex> lk(mu_);
      seen_.push_back({path, body});
    }
    const std::string out = answer_(path, body);
    while (out.empty() && more(c, buf)) {}
    (void)send(c, out.data(), out.size(), 0);
    close(c);
  }

  Answer answer_;
  std::atomic<bool> stop_{false};
  mutable std::mutex mu_;
  std::vector<std::pair<std::string, std::string>> seen_;
  std::vector<std::thread> each_;
  std::thread door_;
  int fd_ = -1;
};

const char kImages[] = "/api.openai.com/v1/images/generations";
const char kSign[] = "/api.telegram.org/bot1:TEST/sendChatAction";

std::string pictureAnswer() {
  const std::string jpeg = std::string("\xFF\xD8\xFF\xE0", 4) + std::string(300, 'j') + std::string("\xFF\xD9", 2);
  std::string b64;
  for (size_t i = 0; i < agent::base64Len(jpeg.size()); ++i)
    b64 += agent::detail::b64At(reinterpret_cast<const uint8_t*>(jpeg.data()), jpeg.size(), i);
  return ndtest::response("HTTP/1.1 200 OK", {"Content-Type: application/json"}, "{\"data\":[{\"b64_json\":\"" + b64 + "\"}]}");
}

// An instance on the wire, with an own OpenAI key, a bot and two Telegram chats.
struct Inst : ndtest::AbilityInst {
  explicit Inst(const std::string& tag) : AbilityInst(tag, "OPENAI_API_KEY", /*wire=*/true) {
    setenv("TELEGRAM_BOT_TOKEN", "1:TEST", 1);
    std::string err;
    for (const char* chat : {"555", "777"}) (void)rig->telegramAccess().approve(chat, "", err);
    (void)rig->telegramAccess().setRole("555", nimbus::orch::Role::Admin, err);
    told();
  }
  void asksForPicture() {
    model.push(harness_test::scripted::call("more", "{\"name\":\"image_generate\",\"args\":{\"prompt\":\"a fig\",\"path\":\"images/fig.jpg\"}}"));
    model.push(harness_test::scripted::say("Done."));
  }
  std::string turn(const std::string& chat) {
    asksForPicture();
    (void)host->say(chat, "draw a fig", chat == "owner" ? "web" : "tg");
    return ndtest::plain(model.last().body);
  }
};

void caseWhoseChat(ndtest::Ctx& c) {
  std::printf("  (d) whose chat shows it\n");
  std::atomic<bool> silentSign{false};
  StandIn* all = nullptr;
  StandIn srv([&](const std::string& path, const std::string&) -> std::string {
    if (ndtest::has(path, kSign)) return silentSign ? "" : ndtest::response("HTTP/1.1 200 OK", {}, "{\"ok\":true}");
    if (!ndtest::has(path, kImages)) return ndtest::response("HTTP/1.1 404 Not Found", {}, "{}");
    nimbusd::vclock::advance(5);   // the time of a next sign
    const size_t n = all->sent(kSign).size();
    (void)all->waitFor(kSign, n + 1, 2500);
    if (silentSign) std::this_thread::sleep_for(std::chrono::milliseconds(500));
    return pictureAnswer();
  });
  all = &srv;
  Inst i("wait-d");
  c.ok(ndtest::has(i.turn("777"), "saved images/fig.jpg"), "a picture for a member's chat");
  std::vector<std::string> signs = srv.sent(kSign);
  c.ok(signs.size() == 1 && ndtest::has(signs[0], "\"chat_id\":777") && ndtest::has(signs[0], "\"action\":\"typing\""),
       "one sign while it was made, in that chat, through the stand-in: " + (signs.empty() ? std::string("none") : signs[0]));
  c.ok(ndtest::has(i.turn("owner"), "saved images/fig.jpg") && srv.sent(kSign).size() == 1, "none for the web chat");
  silentSign = true;
  const auto start = std::chrono::steady_clock::now();
  const std::string log = stderrOf([&] { c.ok(ndtest::has(i.turn("555"), "saved images/fig.jpg"), "a sign that is never answered: the picture is there"); });
  const long tookMs = (long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
  c.ok(tookMs < 6000, "and is not kept waiting for longer than two seconds: " + std::to_string(tookMs) + " ms");
  signs = srv.sent(kSign);
  c.ok(signs.size() == 2 && ndtest::has(signs[1], "\"chat_id\":555"), "it went to the chat that asked");
  c.eqi((long)srv.sent(kImages).size(), 3, "and no picture was asked for twice");
  c.eqi((long)ndtest::count(log, "the typing sign was not sent"), 1, "logged once");
}

// A spoken reply holds the turn as a picture does, so its chat shows the same sign while the sound is made.
void caseSpoken(ndtest::Ctx& c) {
  std::printf("  (d) and while a reply is spoken\n");
  StandIn* all = nullptr;
  StandIn srv([&](const std::string& path, const std::string&) -> std::string {
    if (ndtest::has(path, kSign)) return ndtest::response("HTTP/1.1 200 OK", {}, "{\"ok\":true}");
    if (!ndtest::has(path, "/api.openai.com/v1/chat/completions")) return ndtest::response("HTTP/1.1 404 Not Found", {}, "{}");
    nimbusd::vclock::advance(5);   // the time of a next sign
    (void)all->waitFor(kSign, all->sent(kSign).size() + 1, 2500);
    std::string mp3;
    for (int i = 0; i < 60; ++i) mp3 += std::string("\xFF\xFB\x90\x00", 4) + std::string(413, '\x11');
    std::string sound;
    for (size_t i = 0; i < agent::base64Len(mp3.size()); ++i)
      sound += agent::detail::b64At(reinterpret_cast<const uint8_t*>(mp3.data()), mp3.size(), i);
    return ndtest::response("HTTP/1.1 200 OK", {"Content-Type: application/json"},
                            "{\"choices\":[{\"message\":{\"audio\":{\"data\":\"" + sound + "\"}}}]}");
  });
  all = &srv;
  Inst i("wait-d2");
  i.eng->start();
  c.eqi(i.call("POST", "/api/orch", "ttsOn=1").status, 200, "spoken replies are switched on");
  i.eng->stop();
  i.model.push(harness_test::scripted::call("send", "{\"kind\":\"voice\",\"text\":\"The figs want water today, about two liters each.\"}"));
  i.model.push(harness_test::scripted::say("Done."));
  (void)i.host->say("555", "tell me", "tg");
  const std::vector<std::string> signs = srv.sent(kSign);
  c.ok(i.uploads == std::vector<std::string>{"555 voice voice-reply.mp3"}, "the note is sent: " + i.model.last().body);
  c.ok(signs.size() == 1 && ndtest::has(signs[0], "\"chat_id\":555"), "one sign while it was made, in that chat");
}

std::vector<std::string> filesIn(const std::string& dir) {
  std::vector<std::string> out;
  DIR* d = opendir(dir.c_str());
  while (struct dirent* e = d ? readdir(d) : nullptr)
    if (e->d_name[0] != '.') out.push_back(std::string(e->d_name).substr(std::string(e->d_name).find('.')));
  if (d) closedir(d);
  std::sort(out.begin(), out.end());
  return out;
}

void caseStop(ndtest::Ctx& c) {
  std::printf("  (e) a Stop while a picture is made\n");
  StandIn srv([](const std::string& path, const std::string&) {
    return ndtest::has(path, kImages) ? std::string() : ndtest::response("HTTP/1.1 200 OK", {}, "{\"ok\":true}");
  });
  Inst i("wait-e");
  const std::string waiting = i.dir + "/waiting";
  const std::vector<std::string> running = {".json", ".turn"}, one = {".json"}, none;
  i.eng->keepWaitingIn(waiting);
  i.asksForPicture();
  i.eng->start();
  (void)i.eng->postMessage("555", "draw a fig");
  c.ok(srv.waitFor(kImages, 1, 5000), "the picture is asked for");
  c.ok(filesIn(waiting) == running, "its message is still on the volume, marked as begun: a kill now tells the person at the next start");
  (void)i.eng->postMessage("777", "good morning");
  const uint64_t start = nimbusd::vclock::steadyMs();
  nimbusd::gDaemonStop.store(true);   // what the signal handler does
  i.eng->stop();
  const uint64_t took = nimbusd::vclock::steadyMs() - start;
  c.ok(took < 5000, "the wait ends at once, not after 90 seconds: " + std::to_string(took) + " ms");
  c.ok(srv.sent(kImages).size() == 1 && i.counted() == 1, "nothing is asked again, and the picture that may have been made counts");
  c.ok(ndtest::has(i.model.last().body, "no answer in time") && ndtest::has(i.ring(), "Done."), "the person has the answer of that turn");
  c.ok(filesIn(waiting) == one, "the message behind it waits on the volume");
  nimbusd::gDaemonStop.store(false);
  i.model.push(harness_test::scripted::say("Good morning, Sam."));
  i.eng.reset(new nimbusd::EngineThread(i.rig.get()));
  i.eng->setEngine2(nimbusd::engine2Route(*i.rig, *i.host, [&i](const std::string& chat, const std::string& t) { i.replies.push("assistant", t, chat); }));
  i.eng->keepWaitingIn(waiting);
  i.eng->start();
  i.eng->resumeWaiting();
  (void)i.eng->dispatchRead([] { return std::string("done"); }).get();
  i.eng->stop();
  c.ok(ndtest::count(i.ring(), "Good morning, Sam.") == 1 && filesIn(waiting) == none, "and is answered once, after the next start");
}

}  // namespace

int main() {
  ndtest::Ctx c;
  c.suite = "the typing sign while a paid request is out";
  std::printf("=== %s ===\n", c.suite);
  setenv("NIMBUSD_TEST_CLOCK", "1", 1);
  caseOptions(c);
  caseWaiting(c);
  caseSign(c);
  caseWhoseChat(c);
  caseSpoken(c);
  caseStop(c);
  std::printf("%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
