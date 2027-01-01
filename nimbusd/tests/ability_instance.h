#pragma once
// A whole Virtual Nimbus on engine 2 for the tests of what it does beside the chat (lane E2-HST1: pictures, voice), over
// the daemon's own parts and offline: a scripted head, an injected transport for everything else. No key is real.
#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../../test/support/fake_http.h"
#include "../../test/support/scripted_provider/scripted_provider.h"
#include "engine2_route.h"
#include "nimbus/orch/provider_park.h"
#include "reply_buffer.h"
#include "test_util.h"
#include "web_api.h"

namespace ndtest {

inline bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }
inline size_t count(const std::string& s, const std::string& what) {
  size_t n = 0;
  for (size_t at = s.find(what); at != std::string::npos; at = s.find(what, at + what.size())) ++n;
  return n;
}
inline harness_test::Exchange answer(const char* host, const std::string& path, int status, const std::string& body) {
  harness_test::Exchange e;
  e.expectHost = host;
  e.expectPathContains = path;
  e.status = status;
  e.body = body;
  return e;
}

// A header of a request, "" when it has none of that name.
inline std::string headerOf(const agent::HttpRequest& r, const char* name) {
  for (const auto& h : r.headers)
    if (h.first == name) return h.second;
  return "";
}
// What a paid request over Cumulo tells it: end after so many ms ("" on an own key, which knows no such header).
inline std::string deadlineOf(const agent::HttpRequest& r) { return headerOf(r, "x-cumulo-deadline-ms"); }
// Cumulo's answer at that moment: nothing is charged.
inline const char* timedOut() { return "{\"error\":\"provider_timeout\",\"reason\":\"provider_timeout\",\"charged\":false,\"retryable\":true}"; }

// The stored name of a picture without the six signs that are its own (nimbus/orch/own_name.h): "images/cat.jpg".
inline std::string plain(std::string s) {
  const auto sign = [](char c) { return (c >= '0' && c <= '9') || (c >= 'b' && c <= 'z' && !std::strchr("eioul", c)); };
  for (size_t p = s.find('-'); p != std::string::npos; p = s.find('-', p + 1)) {
    size_t e = p + 1;
    while (e < s.size() && sign(s[e])) ++e;
    if (e == p + 7 && (!s.compare(e, 4, ".jpg") || !s.compare(e, 4, ".png"))) s.erase(p, 7);
  }
  return s;
}

struct AbilityInst {
  std::string dir;
  struct Http : harness_test::FakeHttpTransport {
    std::string slowPath;   // how long each request to it takes on the test clock
    int takesS = 0;
    std::function<void(const std::string& path)> during;   // while each request is out
    std::string stopPath;   // the daemon is told to stop during a request to it, which ends the wait for the answer
    bool exec(const agent::HttpRequest& q, agent::HttpResponse& out, std::string& err) override {
      if (during) during(q.path);
      if (!stopPath.empty() && has(q.path, stopPath)) {
        seen.push_back(q);
        nimbusd::gDaemonStop.store(true);
        return err = "no response", false;
      }
      // Cumulo's list, while it is not known, is asked for with each message (E2-DAY1): a script names it only where it matters.
      const bool scripted = idx < script.size() && has(script[idx].expectPathContains, "/router/abilities");
      if (has(q.path, "/router/abilities") && !scripted) {
        seen.push_back(q);
        return err = "no response", false;
      }
      const bool ok = FakeHttpTransport::exec(q, out, err);
      if (q.maxResponseBytes && out.body.size() >= q.maxResponseBytes) {   // as daemon_http.h's onWrite
        out.body.resize(q.maxResponseBytes);
        out.tooLong = true;
      }
      if (takesS && has(q.path, slowPath)) nimbusd::vclock::advance(takesS);
      return ok;
    }
  } http;
  std::unique_ptr<nimbusd::NimbusdRig> rig;
  nimbusd::ReplyBuffer replies;
  std::unique_ptr<nimbusd::EngineThread> eng;
  std::unique_ptr<nimbusd::WebApi> api;
  harness_test::scripted::ScriptedProvider model{harness_test::scripted::Dialect::Anthropic};
  std::unique_ptr<nimbusd::Engine2Host> host;
  std::string head = "anthropic", headModel = "claude-haiku-5-5";   // whose model answers, read at every turn
  nimbusd::HostedLoops* loops = nullptr;                    // its routines, set before again(); null: none
  std::string started;                                      // why engine 2 did not start ("" = it did)
  std::vector<std::pair<std::string, std::string>> signs;   // what the chats saw of a running turn
  std::vector<std::string> uploads;                         // "chat kind name" of each file sent to Telegram
  std::vector<std::string> uploaded;                        // and its bytes
  bool takesUploads = true;                                 // Telegram accepts them
  bool silentUploads = false;                               // it takes them, and its answer is lost
  int uploadSec = 0;                                        // and how long each takes, by the test clock

  // `env`: the one key it has ("" none). `wire`: the instance's own transport instead of `http` (to a stand-in on this
  // machine: testProviderBase()).
  explicit AbilityInst(const std::string& tag, const char* env = "CUMULO_API_KEY", bool wire = false) : dir(scratchDir(tag)) {
    rmTree(dir);
    clearEnv();
    if (*env) setenv(env, "cumulo_sk_test_ability", 1);
    begin(wire);
  }
  // The daemon ends and starts again over the same volume, or over a `copy` of it: what a kill at that moment left.
  void again(bool wire = false, const std::string& copy = std::string()) {
    eng->stop();
    host.reset();
    api.reset();
    eng.reset();
    rig.reset();
    if (!copy.empty()) {
      rmTree(dir);
      (void)std::rename(copy.c_str(), dir.c_str());
    }
    begin(wire);
  }
  void begin(bool wire) {
    nimbus::orch::providerPark().clear();
    nimbusd::Config cfg;
    nimbusd::NimbusdRig::Options opt;
    opt.dataDir = dir;
    opt.embeddings = false;
    opt.embedDims = 64;
    opt.engine = 2;
    rig.reset(new nimbusd::NimbusdRig(cfg, opt, wire ? nullptr : &http));
    meter() = {0, ""};
    counts() = 0;
    limitAt() = 0;
    nimbus::orch::installSeamMeter(+[](nimbus::orch::SpendSeam seam, const char* provider, const nimbus::orch::TurnSpend&, uint64_t micro) {
      using S = nimbus::orch::SpendSeam;
      if (seam != S::ImageGen && seam != S::Stt && seam != S::Tts) return;
      meter() = {meter().first + 1, provider};
      counts() = micro;
    });
    nimbus::orch::installSpendFreeze(+[] { return limitAt() && meter().first >= limitAt(); });
    eng.reset(new nimbusd::EngineThread(rig.get()));
    api.reset(new nimbusd::WebApi(rig.get(), eng.get(), &replies));
    const auto deliver = [this](const std::string& chat, const std::string& t) {
      replies.push("assistant", t, chat, eng->currentWebTurn());
    };
    rig->setDeliver(deliver);
    host.reset(new nimbusd::Engine2Host(options(deliver)));
    started = host->start();
    eng->setEngine2(nimbusd::engine2Route(*rig, *host, deliver));
  }
  ~AbilityInst() {
    eng->stop();
    nimbus::orch::installSpendFreeze(nullptr);
    rmTree(dir);
  }
  AbilityInst(const AbilityInst&) = delete;
  AbilityInst& operator=(const AbilityInst&) = delete;

  // Cumulo's model list and its list of abilities, read as at a start.
  std::string models = "{\"object\":\"list\",\"data\":[{\"id\":\"openai/gpt-5.6\",\"object\":\"model\",\"owned_by\":\"openai\"}]}";
  void list(int status, const std::string& abilities) {
    http.script.push_back(answer(nimbusd::kCumuloHost, "/router/models", 200, models));
    http.script.push_back(answer(nimbusd::kCumuloHost, "/router/abilities", status, abilities));
    (void)rig->verifyProvider("cumulo");
  }
  void told() {   // the message that names the price has its time
    for (int k = 0; k < 3; ++k) {
      nimbusd::vclock::advance(30);
      rig->spendTick();
    }
  }
  // As the page does: a read that finds the instance busy (503) is asked again.
  nimbusd::ApiResp call(const std::string& m, const std::string& path, const std::string& body = "") {
    nimbusd::ApiResp out;
    for (int k = 0; k < 500; ++k) {
      out = nimbusd::ApiResp();
      if (!api->handle(m, path, body, out)) out.status = 404;
      if (m != "GET" || out.status != 503) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return out;
  }
  size_t sentTo(const std::string& path) const {
    size_t n = 0;
    for (const auto& r : http.seen) n += has(r.path, path);
    return n;
  }
  const agent::HttpRequest& lastTo(const std::string& path) const {
    for (size_t i = http.seen.size(); i-- > 0;)
      if (has(http.seen[i].path, path)) return http.seen[i];
    static const agent::HttpRequest none;
    return none;
  }
  std::string ring() const { return replies.sinceJsonArray(0); }
  // How many paid calls beside the chat the instance's limits heard of, and whose the last one was.
  static int counted() { return meter().first; }
  // What the last one counted, in millionths of a dollar; 0: by the tokens it named.
  static uint64_t& counts() {
    static uint64_t micro;
    return micro;
  }
  static std::pair<int, std::string>& meter() {
    static std::pair<int, std::string> m;
    return m;
  }
  // From this many counted calls on, paid calls are paused (0: never).
  static int& limitAt() {
    static int n = 0;
    return n;
  }

 private:
  static void clearEnv() {
    for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY", "TAVILY_API_KEY", "CUMULO_API_KEY",
                          "Z_AI_TOKEN", "TELEGRAM_BOT_TOKEN", "NIMBUSD_TG_CHAT_ID"})
      unsetenv(k);
  }
  nimbusd::Engine2Options options(const nimbusd::Engine2Deliver& deliver) {
    nimbusd::Engine2Options eo;
    eo.dataDir = dir;
    eo.files = &rig->files();
    eo.head = [this] { return head; };
    eo.model = [this] { return headModel; };
    eo.photoDir = rig->photoDir();
    eo.summarizerModel = [] { return std::string("claude-haiku-5-5"); };
    eo.key = [] { return std::string("sk-fake-ability"); };
    eo.utcOffsetMin = [](uint32_t) { return 0; };
    eo.dayStartMin = [] { return uint16_t(240); };
    eo.deliver = deliver;
    eo.transport = &model;
    eo.loops = loops;
    eo.webSearch = rig->webSearchDeps();
    eo.paused = [] { return nimbus::orch::spendFrozen(); };
    eo.roleOf = [this](const std::string& chat) { return rig->telegramAccess().roleOf(chat); };
    eo.captureRow = [this](const std::string& chat, const char* role, const std::string& text, const std::string& tags) {
      return rig->captureEngine2Row(chat, role, text, tags);
    };
    eo.turnProgress = [this](const std::string& chat, bool typing, const std::string& line) {
      signs.push_back({chat, typing ? "typing" : line});
    };
    eo.send.allowed = [this](const std::string& chat) { return rig->telegramAccess().roleOf(chat) != nimbus::orch::Role::Unknown; };
    eo.send.media = [this](const std::string& chat, const std::string& kind, const std::string& name, const std::string& bytes,
                           const std::string&) {
      uploads.push_back(chat + " " + kind + " " + name);
      uploaded.push_back(bytes);
      nimbusd::vclock::advance(uploadSec);
      using nimbus::net::TgSend;
      return silentUploads ? TgSend::Unconfirmed : takesUploads ? TgSend::Ok : TgSend::Refused;
    };
    nimbusd::bindEngine2Memory(*rig, eo);
    return eo;
  }
};

}  // namespace ndtest
